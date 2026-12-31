/*
 * WinShengKeys.c - Mainline-grade Zero-Polling Interrupt-Driven Physical Buttons
 * HIDClass Minidriver for Xiaomi Pad 6S Pro (sheng, SM8550 / PMK8550 + PM8550).
 *
 * Hardware (verified against UniXNU-sheng ButtonProbe.cpp & sm8550-xiaomi-sheng.dts):
 *   - SPMI Arbiter v7:
 *       CORE   = 0x0C400000 (0x3000)
 *       CNFG   = 0x0C42D000 (0x4000)
 *       OBSRVR = 0x0C440000 (read-only)
 *       CHNLS  = 0x0C500000 (owner EE=0 write channels + per-APID IRQ regs)
 *       INTR   = 0x0C4C0000 (owner EE=0 accumulated interrupt status words)
 *   - PDC v3.2 = 0x0B220000 (0x2000): pin 1 -> GIC SPI 481 (ACPI GSIV 513 / 0x201)
 *   - PMK8550 PON_HLOS (SID 0, PPID 0x013): bit 7 = Power, bit 6 = Volume Down
 *   - PM8550  GPIO 6   (SID 1, PPID 0x18D): bit 0 = Volume Up (active low)
 *
 * Architecture:
 *   - ZERO polling! Connects ACPI GSIV 513 via IoConnectInterruptEx.
 *   - ISR acknowledges SPMI arbiter + peripheral latched IRQ, queues DPC -> WorkItem.
 *   - WorkItem reads real-time status via SPMI Observer and completes HID READ_REPORT IRP.
 *   - Standard Windows HID Collections:
 *       Report ID 1: Consumer Control (Vol Up 0xE9, Vol Down 0xEA)
 *       Report ID 2: Generic Desktop System Control (System Power Down 0x81)
 *   - Write-through log: C:\Users\Public\winsheng_keys.log
 */
#include "win_hid_irq.h"
#include "sm8550_mmio.h"
#include "win_file_log.h"
#include "sheng_keys_map.h"

#ifndef STATUS_ACCESS_DENIED
#define STATUS_ACCESS_DENIED    ((NTSTATUS)0xC0000022L)
#endif
#ifndef KEY_READ
#define KEY_READ                0x00020019U
#define KEY_WRITE               0x00020006U
#endif
#ifndef REG_OPTION_NON_VOLATILE
#define REG_OPTION_NON_VOLATILE 0x00000000U
#endif
#ifndef REG_BINARY
#define REG_BINARY              3U
#define REG_DWORD               4U
#endif

typedef struct _SK_SECURITY_SUBJECT_CONTEXT {
    PVOID ClientToken;
    ULONG ImpersonationLevel;
    ULONG Pad0;
    PVOID PrimaryToken;
    PVOID ProcessAuditId;
} SK_SECURITY_SUBJECT_CONTEXT;

typedef struct _SK_LUID {
    ULONG LowPart;
    LONG  HighPart;
} SK_LUID;

typedef struct _SK_KEY_VALUE_PARTIAL_INFORMATION {
    ULONG TitleIndex;
    ULONG Type;
    ULONG DataLength;
    UCHAR Data[1];
} SK_KEY_VALUE_PARTIAL_INFORMATION;

DLLIMPORT VOID     NTAPI SeCaptureSubjectContext(SK_SECURITY_SUBJECT_CONTEXT *SubjectContext);
DLLIMPORT VOID     NTAPI SeLockSubjectContext(SK_SECURITY_SUBJECT_CONTEXT *SubjectContext);
DLLIMPORT VOID     NTAPI SeUnlockSubjectContext(SK_SECURITY_SUBJECT_CONTEXT *SubjectContext);
DLLIMPORT VOID     NTAPI SeReleaseSubjectContext(SK_SECURITY_SUBJECT_CONTEXT *SubjectContext);
DLLIMPORT BOOLEAN  NTAPI SeTokenIsAdmin(PVOID Token);
DLLIMPORT BOOLEAN  NTAPI SeSinglePrivilegeCheck(SK_LUID PrivilegeValue, UCHAR PreviousMode);
DLLIMPORT NTSTATUS NTAPI ZwOpenKey(PHANDLE KeyHandle, ULONG DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes);
DLLIMPORT NTSTATUS NTAPI ZwCreateKey(PHANDLE KeyHandle, ULONG DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, ULONG TitleIndex, PUNICODE_STRING Class, ULONG CreateOptions, PULONG Disposition);
DLLIMPORT NTSTATUS NTAPI ZwQueryValueKey(HANDLE KeyHandle, PUNICODE_STRING ValueName, ULONG KeyValueInformationClass, PVOID KeyValueInformation, ULONG Length, PULONG ResultLength);
DLLIMPORT NTSTATUS NTAPI ZwSetValueKey(HANDLE KeyHandle, PUNICODE_STRING ValueName, ULONG TitleIndex, ULONG Type, PVOID Data, ULONG DataSize);
DLLIMPORT NTSTATUS NTAPI KeWaitForMultipleObjects(ULONG Count, PVOID Object[], ULONG WaitType, ULONG WaitReason, int8_t WaitMode, BOOLEAN Alertable, PLARGE_INTEGER Timeout, PVOID WaitBlockArray);

static BOOLEAN sk_caller_is_admin_or_system(PIRP Irp) {
    if (Irp && Irp->RequestorMode == 0 /* KernelMode */) return TRUE;
    SK_SECURITY_SUBJECT_CONTEXT sc;
    sk_zero(&sc, (uint32_t)sizeof(sc));
    SeCaptureSubjectContext(&sc);
    SeLockSubjectContext(&sc);
    PVOID tok = sc.ClientToken ? sc.ClientToken : sc.PrimaryToken;
    BOOLEAN ok = tok ? SeTokenIsAdmin(tok) : FALSE;
    SeUnlockSubjectContext(&sc);
    SeReleaseSubjectContext(&sc);
    if (!ok) {
        SK_LUID tcb = { 7U /* SE_TCB_PRIVILEGE */, 0 };
        ok = SeSinglePrivilegeCheck(tcb, 1 /* UserMode */);
    }
    return ok;
}

static uint64_t sk_now_ms(void) {
    LARGE_INTEGER freq = { 0 };
    LARGE_INTEGER ctr = KeQueryPerformanceCounter(&freq);
    if (freq.QuadPart <= 0) return 0ULL;
    return ((uint64_t)ctr.QuadPart * 1000ULL) / (uint64_t)freq.QuadPart;
}

typedef struct _SK_PKT_BATCH {
    uint8_t data[16][SK_MAX_REPORT_BYTES];
    uint8_t lens[16];
    uint8_t count;
} SK_PKT_BATCH;

static void sk_batch_emit(void *ctx, const uint8_t *pkt, uint8_t len) {
    SK_PKT_BATCH *b = (SK_PKT_BATCH *)ctx;
    if (!b || b->count >= 16U || len > SK_MAX_REPORT_BYTES) return;
    for (uint8_t i = 0; i < len; i++) b->data[b->count][i] = pkt[i];
    b->lens[b->count] = len;
    b->count++;
}

#define KEYS_VENDOR_ID      0x2717U /* Xiaomi */
#define KEYS_PRODUCT_ID     0x5850U /* Sheng Keys */

#define PA_SPMI_CORE        0x0C400000ULL
#define PA_SPMI_CNFG        0x0C42D000ULL
#define PA_SPMI_OBSRVR      0x0C440000ULL
#define PA_SPMI_INTR        0x0C4C0000ULL
#define PA_SPMI_CHNLS       0x0C500000ULL
#define PA_PDC              0x0B220000ULL

#define SPMI_FEATURES       0x0004U
#define SPMI_APID_MAP       0x2000U
#define SPMI_OBS_STRIDE     0x0020U
#define SPMI_CHNL_STRIDE    0x1000U
#define SPMI_ACC_ENABLE     0x0100U
#define SPMI_IRQ_STATUS     0x0104U
#define SPMI_IRQ_CLEAR      0x0108U

#define PPID_PON_HLOS       0x013U
#define PPID_PM8550_GPIO6   0x18DU
#define BIT_POWER           (1U << 7)
#define BIT_RESIN_VOLDN     (1U << 6)
#define BIT_GPIO_VOLUP      (1U << 0)

#define REG_RT_STS          0x10U
#define REG_SET_TYPE        0x11U
#define REG_POL_HIGH        0x12U
#define REG_POL_LOW         0x13U
#define REG_LATCHED_CLR     0x14U
#define REG_EN_SET          0x15U

#define PDC_PIN             1U
#define PDC_VERSION         0x1000U
#define PDC_IRQ_CFG         0x0110U
#define PDC_ENABLE_BANK     0x0010U

#define MASK_VOL_UP         (1U << 0)
#define MASK_VOL_DOWN       (1U << 1)
#define MASK_POWER          (1U << 2)

static const uint8_t g_KeysReportDesc[] = {
    /* Collection 1: Consumer Control (Volume Up / Down) */
    0x05, 0x0C,       /* Usage Page (Consumer) */
    0x09, 0x01,       /* Usage (Consumer Control) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, 0x01,       /*   Report ID (1) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x25, 0x01,       /*   Logical Maximum (1) */
    0x75, 0x01,       /*   Report Size (1) */
    0x95, 0x02,       /*   Report Count (2) */
    0x09, 0xE9,       /*   Usage (Volume Increment) */
    0x09, 0xEA,       /*   Usage (Volume Decrement) */
    0x81, 0x02,       /*   Input (Data, Var, Abs) */
    0x75, 0x06,       /*   Report Size (6) */
    0x95, 0x01,       /*   Report Count (1) */
    0x81, 0x03,       /*   Input (Const) */
    0xC0,             /* End Collection */

    /* Collection 2: System Control (Power Down 0x81 / Sleep 0x82 / Wake Up 0x83) */
    0x05, 0x01,       /* Usage Page (Generic Desktop) */
    0x09, 0x80,       /* Usage (System Control) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, 0x02,       /*   Report ID (2) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x25, 0x01,       /*   Logical Maximum (1) */
    0x75, 0x01,       /*   Report Size (1) */
    0x95, 0x03,       /*   Report Count (3) */
    0x09, 0x81,       /*   Usage (System Power Down) */
    0x09, 0x82,       /*   Usage (System Sleep - Hall Lid Close) */
    0x09, 0x83,       /*   Usage (System Wake Up - Hall Lid Open) */
    0x81, 0x02,       /*   Input (Data, Var, Abs) */
    0x75, 0x05,       /*   Report Size (5) */
    0x95, 0x01,       /*   Report Count (1) */
    0x81, 0x03,       /*   Input (Const) */
    0xC0,             /* End Collection */

    /* Collection 3: Keyboard (Report ID 3, 9 bytes: [3, mods, 0, k0..k5]) */
    0x05, 0x01,       /* Usage Page (Generic Desktop) */
    0x09, 0x06,       /* Usage (Keyboard) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, 0x03,       /*   Report ID (3) */
    0x05, 0x07,       /*   Usage Page (Keyboard/Keypad) */
    0x19, 0xE0,       /*   Usage Minimum (LeftControl) */
    0x29, 0xE7,       /*   Usage Maximum (Right GUI) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x25, 0x01,       /*   Logical Maximum (1) */
    0x75, 0x01,       /*   Report Size (1) */
    0x95, 0x08,       /*   Report Count (8) */
    0x81, 0x02,       /*   Input (Data, Var, Abs) */
    0x75, 0x08,       /*   Report Size (8) */
    0x95, 0x01,       /*   Report Count (1) */
    0x81, 0x03,       /*   Input (Const) */
    0x05, 0x07,       /*   Usage Page (Keyboard/Keypad) */
    0x19, 0x00,       /*   Usage Minimum (0x00) */
    0x29, 0xE7,       /*   Usage Maximum (0xE7) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x26, 0xE7, 0x00, /*   Logical Maximum (0xE7) */
    0x75, 0x08,       /*   Report Size (8) */
    0x95, 0x06,       /*   Report Count (6) */
    0x81, 0x00,       /*   Input (Data, Array, Abs) */
    0xC0,             /* End Collection */

    /* Collection 4: Vendor-Defined Action Events (Report ID 4, 3 bytes: [4, idLo, idHi]) */
    0x06, 0x00, 0xFF, /* Usage Page (Vendor Defined 0xFF00) */
    0x09, 0x01,       /* Usage (0x01) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, 0x04,       /*   Report ID (4) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x26, 0xFF, 0x00, /*   Logical Maximum (255) */
    0x75, 0x08,       /*   Report Size (8) */
    0x95, 0x02,       /*   Report Count (2) */
    0x09, 0x01,       /*   Usage (0x01) */
    0x81, 0x02,       /*   Input (Data, Var, Abs) */
    0xC0,             /* End Collection */

    /* Collection 5: Extended Consumer Control (Report ID 5, 3 bytes: [5, usageLo, usageHi]) */
    0x05, 0x0C,       /* Usage Page (Consumer) */
    0x09, 0x01,       /* Usage (Consumer Control) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, 0x05,       /*   Report ID (5) */
    0x19, 0x00,       /*   Usage Minimum (0x0000) */
    0x2A, 0xFF, 0x03, /*   Usage Maximum (0x03FF) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x26, 0xFF, 0x03, /*   Logical Maximum (0x03FF) */
    0x75, 0x10,       /*   Report Size (16) */
    0x95, 0x01,       /*   Report Count (1) */
    0x81, 0x00,       /*   Input (Data, Array, Abs) */
    0xC0,             /* End Collection */

    /* Collection 6: HID Mouse (Report ID 6, 4 bytes: [6, buttons, dx, dy]) */
    0x05, 0x01,       /* Usage Page (Generic Desktop) */
    0x09, 0x02,       /* Usage (Mouse) */
    0xA1, 0x01,       /* Collection (Application) */
    0x09, 0x01,       /*   Usage (Pointer) */
    0xA1, 0x00,       /*   Collection (Physical) */
    0x85, 0x06,       /*     Report ID (6) */
    0x05, 0x09,       /*     Usage Page (Button) */
    0x19, 0x01,       /*     Usage Minimum (Button 1 / Left) */
    0x29, 0x03,       /*     Usage Maximum (Button 3 / Middle) */
    0x15, 0x00,       /*     Logical Minimum (0) */
    0x25, 0x01,       /*     Logical Maximum (1) */
    0x75, 0x01,       /*     Report Size (1) */
    0x95, 0x03,       /*     Report Count (3) */
    0x81, 0x02,       /*     Input (Data, Var, Abs) */
    0x75, 0x05,       /*     Report Size (5) */
    0x95, 0x01,       /*     Report Count (1) */
    0x81, 0x03,       /*     Input (Const) */
    0x05, 0x01,       /*     Usage Page (Generic Desktop) */
    0x09, 0x30,       /*     Usage (X) */
    0x09, 0x31,       /*     Usage (Y) */
    0x15, 0x81,       /*     Logical Minimum (-127) */
    0x25, 0x7F,       /*     Logical Maximum (127) */
    0x75, 0x08,       /*     Report Size (8) */
    0x95, 0x02,       /*     Report Count (2) */
    0x81, 0x06,       /*     Input (Data, Var, Rel) */
    0xC0,             /*   End Collection */
    0xC0,             /* End Collection */

    /* Collection 7: Portable Device Control (Report ID 7 -> inbox buttonconverter.sys -> 4s hold SlideToShutDown) */
    0x05, 0x01,       /* Usage Page (Generic Desktop) */
    0x09, 0x0D,       /* Usage (Portable Device Control) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, 0x07,       /*   Report ID (7) */
    0x05, 0x01,       /*   Usage Page (Generic Desktop) */
    0x09, 0x81,       /*   Usage (System Power Down) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x25, 0x01,       /*   Logical Maximum (1) */
    0x75, 0x01,       /*   Report Size (1) */
    0x95, 0x01,       /*   Report Count (1) */
    0x81, 0x02,       /*   Input (Data, Var, Abs) */
    0x75, 0x07,       /*   Report Size (7) */
    0x95, 0x01,       /*   Report Count (1) */
    0x81, 0x03,       /*   Input (Const) */
    0xC0              /* End Collection */
};

static const HID_DESCRIPTOR g_KeysHidDesc = {
    sizeof(HID_DESCRIPTOR), 0x21, 0x0100, 0x00, 0x01,
    { { 0x22, (USHORT)sizeof(g_KeysReportDesc) } }
};

typedef struct _KEYS_EXT {
    volatile void *core_va;
    volatile void *cnfg_va;
    volatile void *obs_va;
    volatile void *intr_va;
    volatile void *chn_va;
    volatile void *pdc_va;
    size_t         obs_sz;
    size_t         chn_sz;
    uint32_t       apids;
    int            pon_apid;
    int            gpio_apid;
    uint32_t       last_mask;
    uint32_t       spurious;
    uint32_t       irq_count;
    PKINTERRUPT    irq_obj;
    KDPC           irq_dpc;
    PIO_WORKITEM   work_item;
    HID_READ_SLOT  read;
    EX_RUNDOWN_REF rundown;
    volatile LONG  work_queued;
    volatile LONG  stopping;
    volatile LONG  resume_pending;
    volatile ULONG isr_latched_pon;
    volatile ULONG isr_latched_gpio;
    volatile ULONG isr_clr_pon;
    volatile ULONG isr_clr_gpio;
    uint32_t       pdc_ver;
    KEVENT         stop_ev;
    KEVENT         wake_ev;
    PVOID          wd_thread;
    uint8_t        pending_ring[16][SK_MAX_REPORT_BYTES];
    uint8_t        pending_len[16];
    volatile ULONG pending_head;
    volatile ULONG pending_tail;
    KSPIN_LOCK     pending_lock;
    KSPIN_LOCK     cfg_lock;
    SHENGKEYS_RUNTIME rt;
    SHENGKEYS_STATUS  status;
    PCALLBACK_OBJECT hall_cb_obj;
    PVOID          hall_cb_reg;
    LONG           last_lid_closed;
} KEYS_EXT;

static PDEVICE_OBJECT volatile   g_KeysCtrlDev       = NULL;
static KEYS_EXT *volatile        g_KeysActiveExt     = NULL;
static KSPIN_LOCK                g_KeysGlobalLock;
static UNICODE_STRING            g_KeysCtrlSymLink;
static BOOLEAN                   g_KeysCtrlSymLinked = FALSE;
static PDRIVER_DISPATCH          g_HidCreateDispatch = NULL;
static PDRIVER_DISPATCH          g_HidCloseDispatch  = NULL;
static PDRIVER_DISPATCH          g_HidDevCtrlDispatch = NULL;
static VOID                    (*g_HidUnload)(PDRIVER_OBJECT) = NULL;

static KEYS_EXT *get_ext(PDEVICE_OBJECT Dev) {
    HID_DEVICE_EXTENSION *h = (HID_DEVICE_EXTENSION *)Dev->DeviceExtension;
    return (KEYS_EXT *)h->MiniDeviceExtension;
}

static volatile void *kmap(uint64_t pa, size_t sz) {
    PHYSICAL_ADDRESS p = { .QuadPart = (LONGLONG)pa };
    return MmMapIoSpace(p, sz, MmNonCached);
}

static BOOLEAN spmi_obs_read8(KEYS_EXT *ext, int apid, uint8_t reg, uint8_t *out) {
    uint32_t off = (uint32_t)apid * SPMI_OBS_STRIDE;
    /* Opcode 1 = EXT_READL, reg at bits 4..11, byte_cnt=0 (1 byte) */
    mmio_write32(ext->obs_va, off + 0x00U, (1U << 27) | ((uint32_t)reg << 4));
    for (uint32_t i = 0; i < 1000U; i++) {
        uint32_t st = mmio_read32(ext->obs_va, off + 0x08U);
        if (st & 1U) {
            if (st & 0xFEU) return FALSE;
            *out = (uint8_t)(mmio_read32(ext->obs_va, off + 0x18U) & 0xFFU);
            return TRUE;
        }
        KeStallExecutionProcessor(5);
    }
    return FALSE;
}

static BOOLEAN spmi_chn_write8(KEYS_EXT *ext, int apid, uint8_t reg, uint8_t val) {
    uint32_t off = (uint32_t)apid * SPMI_CHNL_STRIDE;
    mmio_write32(ext->chn_va, off + 0x10U, (uint32_t)val);
    /* Opcode 0 = EXT_WRITEL */
    mmio_write32(ext->chn_va, off + 0x00U, ((uint32_t)reg << 4));
    for (uint32_t i = 0; i < 1000U; i++) {
        uint32_t st = mmio_read32(ext->chn_va, off + 0x08U);
        if (st & 1U) return (st & 0xFEU) == 0U;
        KeStallExecutionProcessor(5);
    }
    return FALSE;
}

static int spmi_find_apid(KEYS_EXT *ext, uint32_t ppid) {
    int found = -1;
    for (uint32_t i = 0; i < ext->apids; i++) {
        uint32_t map = mmio_read32(ext->core_va, SPMI_APID_MAP + 4U * i);
        if (!map || ((map >> 8) & 0xFFFU) != ppid) continue;
        BOOLEAN irq_owner = ((map >> 24) & 1U) != 0U;
        uint32_t owner = mmio_read32(ext->cnfg_va, 4U * i) & 7U;
        if (irq_owner && owner == 0U) found = (int)i;
    }
    return found;
}

static BOOLEAN arm_peripheral(KEYS_EXT *ext, int apid, uint8_t bits) {
    for (int attempt = 0; attempt < 4; attempt++) {
        uint8_t type = 0, hi = 0, lo = 0;
        if (spmi_obs_read8(ext, apid, REG_SET_TYPE, &type) &&
            spmi_obs_read8(ext, apid, REG_POL_HIGH, &hi) &&
            spmi_obs_read8(ext, apid, REG_POL_LOW, &lo) &&
            spmi_chn_write8(ext, apid, REG_SET_TYPE, (uint8_t)(type | bits)) &&
            spmi_chn_write8(ext, apid, REG_POL_HIGH, (uint8_t)(hi | bits)) &&
            spmi_chn_write8(ext, apid, REG_POL_LOW, (uint8_t)(lo | bits)) &&
            spmi_chn_write8(ext, apid, REG_LATCHED_CLR, bits) &&
            spmi_chn_write8(ext, apid, REG_EN_SET, bits)) {
            mmio_write32(ext->chn_va, (uint32_t)apid * SPMI_CHNL_STRIDE + SPMI_ACC_ENABLE, 1U);
            return TRUE;
        }
        ws_sleep_ms(25);
    }
    return FALSE;
}

static uint32_t read_pressed_mask(KEYS_EXT *ext) {
    uint8_t pon = 0, gpio = 0xFFU;
    uint32_t mask = 0;
    if (ext->pon_apid >= 0 && spmi_obs_read8(ext, ext->pon_apid, REG_RT_STS, &pon)) {
        if (pon & BIT_POWER) mask |= MASK_POWER;
        if (pon & BIT_RESIN_VOLDN) mask |= MASK_VOL_DOWN;
    }
    if (ext->gpio_apid >= 0 && spmi_obs_read8(ext, ext->gpio_apid, REG_RT_STS, &gpio)) {
        if ((gpio & BIT_GPIO_VOLUP) == 0U) mask |= MASK_VOL_UP;
    }
    return mask;
}

static void emit_report_ex(KEYS_EXT *ext, const uint8_t *pkt, uint8_t len) {
    if (!ext || !pkt || len == 0U || len > SK_MAX_REPORT_BYTES) return;
    PIRP irp = hid_take_read(&ext->read, FALSE);
    if (irp) {
        PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(irp);
        ULONG out_len = sl->Parameters.DeviceIoControl.OutputBufferLength;
        if (irp->UserBuffer && out_len >= len) {
            for (uint8_t i = 0; i < len; i++) ((uint8_t *)irp->UserBuffer)[i] = pkt[i];
            hid_complete_irp(irp, STATUS_SUCCESS, len);
        } else {
            hid_complete_irp(irp, STATUS_BUFFER_TOO_SMALL, 0);
        }
    } else {
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ext->pending_lock);
        ULONG next = (ext->pending_head + 1U) & 15U;
        if (next != ext->pending_tail) {
            for (uint8_t i = 0; i < len; i++) ext->pending_ring[ext->pending_head][i] = pkt[i];
            ext->pending_len[ext->pending_head] = len;
            ext->pending_head = next;
        }
        KeReleaseSpinLock(&ext->pending_lock, irql);
    }
}

static void emit_report(KEYS_EXT *ext, uint8_t report_id, uint8_t bits) {
    uint8_t pkt[2] = { report_id, bits };
    emit_report_ex(ext, pkt, 2U);
}

static void emit_batch(KEYS_EXT *ext, const SK_PKT_BATCH *b) {
    for (uint8_t i = 0; i < b->count; i++) {
        /* Give inbox buttonconverter.sys a crisp 25ms make->break pulse on short-tap Power replay */
        if (i > 0U &&
            b->lens[i - 1U] == 2U && b->data[i - 1U][0] == SK_RID_PORTABLE_PWR && b->data[i - 1U][1] == 1U &&
            b->lens[i] == 2U && b->data[i][0] == SK_RID_PORTABLE_PWR && b->data[i][1] == 0U) {
            ws_sleep_ms(25U);
        }
        emit_report_ex(ext, b->data[i], b->lens[i]);
    }
}

static NTSTATUS sk_reg_read_dword(HANDLE hk, const WCHAR *name, ULONG *out, BOOLEAN *found) {
    UNICODE_STRING uv;
    UCHAR buf[64];
    ULONG rlen = 0U;
    *found = FALSE;
    RtlInitUnicodeString(&uv, name);
    NTSTATUS st = ZwQueryValueKey(hk, &uv, 2U /* KeyValuePartialInformation */, buf, sizeof(buf), &rlen);
    if ((uint32_t)st == 0xC0000034U /* STATUS_OBJECT_NAME_NOT_FOUND */) return STATUS_SUCCESS;
    if (!NT_SUCCESS(st)) return st;
    SK_KEY_VALUE_PARTIAL_INFORMATION *kv = (SK_KEY_VALUE_PARTIAL_INFORMATION *)buf;
    if (kv->Type != REG_DWORD || kv->DataLength < sizeof(ULONG)) return STATUS_INVALID_PARAMETER;
    *out = *(const ULONG *)kv->Data;
    *found = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS sk_reg_read_action(HANDLE hk, const WCHAR *name, SHENGKEYS_KEY_ACTION *out, BOOLEAN *found) {
    UNICODE_STRING uv;
    UCHAR buf[64];
    ULONG rlen = 0U;
    *found = FALSE;
    RtlInitUnicodeString(&uv, name);
    NTSTATUS st = ZwQueryValueKey(hk, &uv, 2U /* KeyValuePartialInformation */, buf, sizeof(buf), &rlen);
    if ((uint32_t)st == 0xC0000034U) return STATUS_SUCCESS;
    if (!NT_SUCCESS(st)) return st;
    SK_KEY_VALUE_PARTIAL_INFORMATION *kv = (SK_KEY_VALUE_PARTIAL_INFORMATION *)buf;
    if (kv->Type != REG_BINARY || kv->DataLength != sizeof(SHENGKEYS_KEY_ACTION)) return STATUS_INVALID_PARAMETER;
    const uint8_t *s = kv->Data;
    uint8_t *d = (uint8_t *)out;
    for (uint32_t i = 0; i < sizeof(SHENGKEYS_KEY_ACTION); i++) d[i] = s[i];
    *found = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS sk_load_config_from_registry(SHENGKEYS_KEYMAP_CONFIG *outCfg, uint32_t *outSource, uint32_t *outFallbackReason) {
    SHENGKEYS_KEYMAP_CONFIG cfg;
    shengkeys_default_config(&cfg);
    *outSource = SK_SRC_DEFAULT_FALLBACK;
    *outFallbackReason = SK_FALLBACK_REG_MISSING;

    UNICODE_STRING uk;
    OBJECT_ATTRIBUTES oa;
    HANDLE hk = NULL;
    RtlInitUnicodeString(&uk, SHENGKEYS_PARAMS_REG_PATH);
    InitializeObjectAttributes(&oa, &uk, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS st = ZwOpenKey(&hk, KEY_READ, &oa);
    if ((uint32_t)st == 0xC0000034U) {
        *outCfg = cfg;
        return STATUS_SUCCESS;
    }
    if (!NT_SUCCESS(st)) {
        *outFallbackReason = SK_FALLBACK_REG_READ_ERROR;
        *outCfg = cfg;
        return st;
    }

    BOOLEAN anyFound = FALSE, f = FALSE;
    ULONG dw = 0U;
    st = sk_reg_read_dword(hk, L"EnableLongPress", &dw, &f);
    if (!NT_SUCCESS(st)) goto fail_invalid;
    if (f) { cfg.EnableLongPress = dw; anyFound = TRUE; }
    st = sk_reg_read_dword(hk, L"LongPressMs", &dw, &f);
    if (!NT_SUCCESS(st)) goto fail_invalid;
    if (f) { cfg.LongPressMs = dw; anyFound = TRUE; }
    st = sk_reg_read_action(hk, L"VolUpShort", &cfg.VolUpShort, &f);
    if (!NT_SUCCESS(st)) goto fail_invalid;
    if (f) anyFound = TRUE;
    st = sk_reg_read_action(hk, L"VolUpLong", &cfg.VolUpLong, &f);
    if (!NT_SUCCESS(st)) goto fail_invalid;
    if (f) anyFound = TRUE;
    st = sk_reg_read_action(hk, L"VolDownShort", &cfg.VolDownShort, &f);
    if (!NT_SUCCESS(st)) goto fail_invalid;
    if (f) anyFound = TRUE;
    st = sk_reg_read_action(hk, L"VolDownLong", &cfg.VolDownLong, &f);
    if (!NT_SUCCESS(st)) goto fail_invalid;
    if (f) anyFound = TRUE;
    ZwClose(hk);

    if (!anyFound) {
        *outSource = SK_SRC_DEFAULT_FALLBACK;
        *outFallbackReason = SK_FALLBACK_REG_MISSING;
        *outCfg = cfg;
        return STATUS_SUCCESS;
    }
    if (shengkeys_validate_config(&cfg) != 0) {
        shengkeys_default_config(outCfg);
        *outSource = SK_SRC_DEFAULT_FALLBACK;
        *outFallbackReason = SK_FALLBACK_REG_INVALID;
        return STATUS_INVALID_PARAMETER;
    }
    *outSource = SK_SRC_REGISTRY;
    *outFallbackReason = SK_FALLBACK_NONE;
    *outCfg = cfg;
    return STATUS_SUCCESS;

fail_invalid:
    ZwClose(hk);
    shengkeys_default_config(outCfg);
    *outSource = SK_SRC_DEFAULT_FALLBACK;
    *outFallbackReason = (st == STATUS_INVALID_PARAMETER) ? SK_FALLBACK_REG_INVALID : SK_FALLBACK_REG_READ_ERROR;
    return st;
}

static NTSTATUS sk_persist_config_to_registry(const SHENGKEYS_KEYMAP_CONFIG *cfg) {
    UNICODE_STRING uk, uv;
    OBJECT_ATTRIBUTES oa;
    HANDLE hk = NULL;
    ULONG disp = 0U;
    RtlInitUnicodeString(&uk, SHENGKEYS_PARAMS_REG_PATH);
    InitializeObjectAttributes(&oa, &uk, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS st = ZwCreateKey(&hk, KEY_WRITE, &oa, 0U, NULL, REG_OPTION_NON_VOLATILE, &disp);
    if (!NT_SUCCESS(st)) return st;

    ULONG en = cfg->EnableLongPress, lp = cfg->LongPressMs;
    RtlInitUnicodeString(&uv, L"EnableLongPress");
    st = ZwSetValueKey(hk, &uv, 0U, REG_DWORD, &en, sizeof(ULONG));
    if (NT_SUCCESS(st)) { RtlInitUnicodeString(&uv, L"LongPressMs"); st = ZwSetValueKey(hk, &uv, 0U, REG_DWORD, &lp, sizeof(ULONG)); }
    if (NT_SUCCESS(st)) { RtlInitUnicodeString(&uv, L"VolUpShort"); st = ZwSetValueKey(hk, &uv, 0U, REG_BINARY, (PVOID)&cfg->VolUpShort, sizeof(SHENGKEYS_KEY_ACTION)); }
    if (NT_SUCCESS(st)) { RtlInitUnicodeString(&uv, L"VolUpLong"); st = ZwSetValueKey(hk, &uv, 0U, REG_BINARY, (PVOID)&cfg->VolUpLong, sizeof(SHENGKEYS_KEY_ACTION)); }
    if (NT_SUCCESS(st)) { RtlInitUnicodeString(&uv, L"VolDownShort"); st = ZwSetValueKey(hk, &uv, 0U, REG_BINARY, (PVOID)&cfg->VolDownShort, sizeof(SHENGKEYS_KEY_ACTION)); }
    if (NT_SUCCESS(st)) { RtlInitUnicodeString(&uv, L"VolDownLong"); st = ZwSetValueKey(hk, &uv, 0U, REG_BINARY, (PVOID)&cfg->VolDownLong, sizeof(SHENGKEYS_KEY_ACTION)); }
    ZwClose(hk);
    return st;
}

static NTSTATUS sk_load_power_combos_from_registry(SHENGKEYS_POWER_COMBO_CONFIG *outPc) {
    SHENGKEYS_POWER_COMBO_CONFIG pc;
    shengkeys_default_power_combos(&pc);

    UNICODE_STRING uk;
    OBJECT_ATTRIBUTES oa;
    HANDLE hk = NULL;
    RtlInitUnicodeString(&uk, SHENGKEYS_PARAMS_REG_PATH);
    InitializeObjectAttributes(&oa, &uk, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS st = ZwOpenKey(&hk, KEY_READ, &oa);
    if ((uint32_t)st == 0xC0000034U) {
        *outPc = pc;
        return STATUS_SUCCESS;
    }
    if (!NT_SUCCESS(st)) {
        *outPc = pc;
        return st;
    }

    BOOLEAN anyFound = FALSE, f = FALSE;
    ULONG dw = 0U;
    st = sk_reg_read_dword(hk, L"EnablePowerCombos", &dw, &f);
    if (!NT_SUCCESS(st)) goto fail_pc;
    if (f) { pc.EnablePowerCombos = dw; anyFound = TRUE; }
    st = sk_reg_read_dword(hk, L"ChordWindowMs", &dw, &f);
    if (!NT_SUCCESS(st)) goto fail_pc;
    if (f) { pc.ChordWindowMs = dw; anyFound = TRUE; }
    st = sk_reg_read_action(hk, L"PowerVolUp", &pc.PowerVolUp, &f);
    if (!NT_SUCCESS(st)) goto fail_pc;
    if (f) anyFound = TRUE;
    st = sk_reg_read_action(hk, L"PowerVolDown", &pc.PowerVolDown, &f);
    if (!NT_SUCCESS(st)) goto fail_pc;
    if (f) anyFound = TRUE;
    ZwClose(hk);

    if (!anyFound) {
        *outPc = pc;
        return STATUS_SUCCESS;
    }
    if (shengkeys_validate_power_combos(&pc) != 0) {
        shengkeys_default_power_combos(outPc);
        return STATUS_INVALID_PARAMETER;
    }
    *outPc = pc;
    return STATUS_SUCCESS;

fail_pc:
    ZwClose(hk);
    shengkeys_default_power_combos(outPc);
    return st;
}

static NTSTATUS sk_persist_power_combos_to_registry(const SHENGKEYS_POWER_COMBO_CONFIG *pc) {
    UNICODE_STRING uk, uv;
    OBJECT_ATTRIBUTES oa;
    HANDLE hk = NULL;
    ULONG disp = 0U;
    RtlInitUnicodeString(&uk, SHENGKEYS_PARAMS_REG_PATH);
    InitializeObjectAttributes(&oa, &uk, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS st = ZwCreateKey(&hk, KEY_WRITE, &oa, 0U, NULL, REG_OPTION_NON_VOLATILE, &disp);
    if (!NT_SUCCESS(st)) return st;

    ULONG en = pc->EnablePowerCombos, cw = pc->ChordWindowMs;
    RtlInitUnicodeString(&uv, L"EnablePowerCombos");
    st = ZwSetValueKey(hk, &uv, 0U, REG_DWORD, &en, sizeof(ULONG));
    if (NT_SUCCESS(st)) { RtlInitUnicodeString(&uv, L"ChordWindowMs"); st = ZwSetValueKey(hk, &uv, 0U, REG_DWORD, &cw, sizeof(ULONG)); }
    if (NT_SUCCESS(st)) { RtlInitUnicodeString(&uv, L"PowerVolUp"); st = ZwSetValueKey(hk, &uv, 0U, REG_BINARY, (PVOID)&pc->PowerVolUp, sizeof(SHENGKEYS_KEY_ACTION)); }
    if (NT_SUCCESS(st)) { RtlInitUnicodeString(&uv, L"PowerVolDown"); st = ZwSetValueKey(hk, &uv, 0U, REG_BINARY, (PVOID)&pc->PowerVolDown, sizeof(SHENGKEYS_KEY_ACTION)); }
    ZwClose(hk);
    return st;
}

static void sk_apply_power_combos(KEYS_EXT *ext, const SHENGKEYS_POWER_COMBO_CONFIG *newPc) {
    SK_PKT_BATCH batch;
    batch.count = 0U;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ext->cfg_lock);
    sk_rt_swap_power_combos(&ext->rt, newPc, sk_batch_emit, &batch);
    ext->status.AppliedGeneration++;
    ext->status.ActiveHidCapabilities = SK_CAP_ALL;
    KeReleaseSpinLock(&ext->cfg_lock, irql);
    emit_batch(ext, &batch);
    KeSetEvent(&ext->wake_ev, 0, FALSE);
}

static void sk_apply_config(KEYS_EXT *ext, const SHENGKEYS_KEYMAP_CONFIG *newCfg, uint32_t source, uint32_t fallbackReason, NTSTATUS loadStatus) {
    SK_PKT_BATCH batch;
    batch.count = 0U;
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ext->cfg_lock);
    sk_rt_swap_config(&ext->rt, newCfg, sk_batch_emit, &batch);
    ext->status.Version = SHENGKEYS_CFG_VERSION;
    ext->status.Size = (uint32_t)sizeof(SHENGKEYS_STATUS);
    ext->status.AppliedGeneration++;
    ext->status.LastLoadStatus = (uint32_t)loadStatus;
    ext->status.ActiveHidCapabilities = SK_CAP_ALL;
    ext->status.Source = source;
    ext->status.FallbackReason = fallbackReason;
    ext->status.Reserved = 0U;
    KeReleaseSpinLock(&ext->cfg_lock, irql);
    emit_batch(ext, &batch);
    KeSetEvent(&ext->wake_ev, 0, FALSE);
}

static void keys_rearm_pdc(KEYS_EXT *ext) {
    if (!ext->pdc_va) return;
    if (ext->pdc_ver >= 0x30200U) {
        mmio_write32(ext->pdc_va, PDC_IRQ_CFG + 4U * PDC_PIN, (1U << 3) | 4U);
    } else {
        mmio_write32(ext->pdc_va, PDC_IRQ_CFG + 4U * PDC_PIN, 4U);
        uint32_t en = mmio_read32(ext->pdc_va, PDC_ENABLE_BANK);
        mmio_write32(ext->pdc_va, PDC_ENABLE_BANK, en | (1U << PDC_PIN));
    }
}

static void keys_rearm_all(KEYS_EXT *ext, const char *reason) {
    if (ext->pon_apid >= 0) {
        (void)arm_peripheral(ext, ext->pon_apid, BIT_POWER | BIT_RESIN_VOLDN);
    }
    if (ext->gpio_apid >= 0) {
        (void)arm_peripheral(ext, ext->gpio_apid, BIT_GPIO_VOLUP);
    }
    keys_rearm_pdc(ext);
    ext->last_mask = read_pressed_mask(ext);
    ws_log_write(L"\\??\\C:\\Users\\Public\\winsheng_keys.log", reason);
}

static VOID KeysWorkRoutine(PDEVICE_OBJECT Dev, PVOID Ctx) {
    (void)Dev;
    KEYS_EXT *ext = (KEYS_EXT *)Ctx;

    if (__atomic_exchange_n(&ext->resume_pending, 0, __ATOMIC_ACQ_REL) != 0) {
        keys_rearm_all(ext, "KeysRecover: re-armed PON+GPIO6+PDC\r\n");
    }

    /* Clear latched SPMI peripheral IRQs at PASSIVE_LEVEL (never spin 5ms inside DIRQL ISR!) */
    ULONG lpon      = __atomic_exchange_n(&ext->isr_latched_pon, 0U, __ATOMIC_ACQ_REL);
    ULONG lgpio     = __atomic_exchange_n(&ext->isr_latched_gpio, 0U, __ATOMIC_ACQ_REL);
    ULONG lpon_clr  = __atomic_exchange_n(&ext->isr_clr_pon, 0U, __ATOMIC_ACQ_REL);
    ULONG lgpio_clr = __atomic_exchange_n(&ext->isr_clr_gpio, 0U, __ATOMIC_ACQ_REL);
    if (lpon_clr && ext->pon_apid >= 0) {
        for (int tries = 0; tries < 3; tries++) {
            if (spmi_chn_write8(ext, ext->pon_apid, REG_LATCHED_CLR, (uint8_t)lpon_clr)) break;
            ws_sleep_ms(2);
        }
        mmio_write32(ext->chn_va, (uint32_t)ext->pon_apid * SPMI_CHNL_STRIDE + SPMI_ACC_ENABLE, 1U);
    }
    if (lgpio_clr && ext->gpio_apid >= 0) {
        for (int tries = 0; tries < 3; tries++) {
            if (spmi_chn_write8(ext, ext->gpio_apid, REG_LATCHED_CLR, (uint8_t)lgpio_clr)) break;
            ws_sleep_ms(2);
        }
        mmio_write32(ext->chn_va, (uint32_t)ext->gpio_apid * SPMI_CHNL_STRIDE + SPMI_ACC_ENABLE, 1U);
    }

    uint32_t cur = read_pressed_mask(ext);
    uint32_t prev = ext->last_mask;
    uint64_t now = sk_now_ms();
    SK_PKT_BATCH batch;
    batch.count = 0U;
    BOOLEAN needWake = FALSE;

    BOOLEAN tap_pwr = ((lpon & BIT_POWER) != 0U) && !(prev & MASK_POWER) && !(cur & MASK_POWER);
    BOOLEAN tap_vu  = ((lgpio & BIT_GPIO_VOLUP) != 0U) && !(prev & MASK_VOL_UP) && !(cur & MASK_VOL_UP);
    BOOLEAN tap_vd  = ((lpon & BIT_RESIN_VOLDN) != 0U) && !(prev & MASK_VOL_DOWN) && !(cur & MASK_VOL_DOWN);

    if (cur != prev || tap_pwr || tap_vu || tap_vd) {
        ext->last_mask = cur;
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ext->cfg_lock);
        /*
         * 1. Rising edges first (Power before Volume): ensures simultaneous or cross-edge
         *    Power+Volume transitions always overlap and trigger the chord instead of sleeping.
         */
        if ((cur & MASK_POWER) && !(prev & MASK_POWER)) {
            sk_rt_on_power_edge(&ext->rt, 1, now, sk_batch_emit, &batch);
        }
        if ((cur & MASK_VOL_UP) && !(prev & MASK_VOL_UP)) {
            sk_rt_on_edge(&ext->rt, SK_BTN_VOL_UP, 1, now, sk_batch_emit, &batch);
        }
        if ((cur & MASK_VOL_DOWN) && !(prev & MASK_VOL_DOWN)) {
            sk_rt_on_edge(&ext->rt, SK_BTN_VOL_DOWN, 1, now, sk_batch_emit, &batch);
        }
        /*
         * 2. Brief taps that already released before WorkItem ran: dispatch all presses
         *    before all releases so ultra-fast Power+Volume chords never emit Power sleep.
         */
        if (tap_pwr) sk_rt_on_power_edge(&ext->rt, 1, now, sk_batch_emit, &batch);
        if (tap_vu)  sk_rt_on_edge(&ext->rt, SK_BTN_VOL_UP, 1, now, sk_batch_emit, &batch);
        if (tap_vd)  sk_rt_on_edge(&ext->rt, SK_BTN_VOL_DOWN, 1, now, sk_batch_emit, &batch);
        if (tap_vu)  sk_rt_on_edge(&ext->rt, SK_BTN_VOL_UP, 0, now, sk_batch_emit, &batch);
        if (tap_vd)  sk_rt_on_edge(&ext->rt, SK_BTN_VOL_DOWN, 0, now, sk_batch_emit, &batch);
        if (tap_pwr) sk_rt_on_power_edge(&ext->rt, 0, now, sk_batch_emit, &batch);
        /*
         * 3. Falling edges last (Volume before Power).
         */
        if (!(cur & MASK_VOL_UP) && (prev & MASK_VOL_UP)) {
            sk_rt_on_edge(&ext->rt, SK_BTN_VOL_UP, 0, now, sk_batch_emit, &batch);
        }
        if (!(cur & MASK_VOL_DOWN) && (prev & MASK_VOL_DOWN)) {
            sk_rt_on_edge(&ext->rt, SK_BTN_VOL_DOWN, 0, now, sk_batch_emit, &batch);
        }
        if (!(cur & MASK_POWER) && (prev & MASK_POWER)) {
            sk_rt_on_power_edge(&ext->rt, 0, now, sk_batch_emit, &batch);
        }
        needWake = (sk_rt_next_deadline_ms(&ext->rt) != 0ULL);
        KeReleaseSpinLock(&ext->cfg_lock, irql);
        emit_batch(ext, &batch);
    }
    if (needWake) {
        KeSetEvent(&ext->wake_ev, 0, FALSE);
    }

    /* Clear work_queued ONLY after all SPMI writes complete (prevents concurrent re-entry on same work_item!) */
    __atomic_store_n(&ext->work_queued, 0, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&ext->stopping, __ATOMIC_ACQUIRE) == 0 &&
        (__atomic_load_n(&ext->isr_clr_pon, __ATOMIC_ACQUIRE) != 0U ||
         __atomic_load_n(&ext->isr_clr_gpio, __ATOMIC_ACQUIRE) != 0U ||
         __atomic_load_n(&ext->resume_pending, __ATOMIC_ACQUIRE) != 0)) {
        KeInsertQueueDpc(&ext->irq_dpc, NULL, NULL);
    }
    ExReleaseRundownProtection(&ext->rundown);
}

static VOID NTAPI KeysWatchdogThread(PVOID Context) {
    KEYS_EXT *ext = (KEYS_EXT *)Context;
    PVOID waitObjs[2] = { &ext->stop_ev, &ext->wake_ev };
    uint64_t nextHealthMs = sk_now_ms() + 4000ULL;
    while (__atomic_load_n(&ext->stopping, __ATOMIC_ACQUIRE) == 0) {
        uint64_t now = sk_now_ms();
        uint64_t lpDeadline = 0ULL;
        SK_PKT_BATCH batch;
        batch.count = 0U;

        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ext->cfg_lock);
        sk_rt_tick(&ext->rt, now, sk_batch_emit, &batch);
        lpDeadline = sk_rt_next_deadline_ms(&ext->rt);
        KeReleaseSpinLock(&ext->cfg_lock, irql);
        if (batch.count > 0U) emit_batch(ext, &batch);

        uint64_t waitMs = (nextHealthMs > now) ? (nextHealthMs - now) : 0ULL;
        if (lpDeadline != 0ULL) {
            uint64_t rem = (lpDeadline > now) ? (lpDeadline - now) : 1ULL;
            if (rem < waitMs) waitMs = rem;
        }
        if (waitMs > 4000ULL) waitMs = 4000ULL;
        if (waitMs < 1ULL) waitMs = 1ULL;

        LARGE_INTEGER interval;
        interval.QuadPart = -((LONGLONG)waitMs * 10000LL);
        NTSTATUS wt = KeWaitForMultipleObjects(2U, waitObjs, 1U /*WaitAny*/, Executive, KernelMode, FALSE, &interval, NULL);
        if (wt == STATUS_SUCCESS || __atomic_load_n(&ext->stopping, __ATOMIC_ACQUIRE) != 0)
            break;

        now = sk_now_ms();
        if (now < nextHealthMs) continue;
        nextHealthMs = now + 4000ULL;
        if (!ext->chn_va || !ext->pdc_va || !ext->irq_obj)
            continue;
        if (__atomic_load_n(&ext->work_queued, __ATOMIC_ACQUIRE) != 0)
            continue;
        BOOLEAN need_rearm = FALSE;
        if (ext->pon_apid >= 0 &&
            (mmio_read32(ext->chn_va, (uint32_t)ext->pon_apid * SPMI_CHNL_STRIDE + SPMI_ACC_ENABLE) & 1U) == 0U) {
            need_rearm = TRUE;
        }
        if (ext->gpio_apid >= 0 &&
            (mmio_read32(ext->chn_va, (uint32_t)ext->gpio_apid * SPMI_CHNL_STRIDE + SPMI_ACC_ENABLE) & 1U) == 0U) {
            need_rearm = TRUE;
        }
        if (ext->pdc_ver >= 0x30200U) {
            uint32_t pcfg = mmio_read32(ext->pdc_va, PDC_IRQ_CFG + 4U * PDC_PIN);
            if ((pcfg & 0xFU) != ((1U << 3) | 4U)) need_rearm = TRUE;
        } else {
            uint32_t pen = mmio_read32(ext->pdc_va, PDC_ENABLE_BANK);
            if ((pen & (1U << PDC_PIN)) == 0U) need_rearm = TRUE;
        }
        if (need_rearm) {
            __atomic_store_n(&ext->resume_pending, 1, __ATOMIC_RELEASE);
            KeInsertQueueDpc(&ext->irq_dpc, NULL, NULL);
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID KeysDpc(PKDPC Dpc, PVOID Ctx, PVOID A1, PVOID A2) {
    (void)Dpc; (void)A1; (void)A2;
    PDEVICE_OBJECT dev = (PDEVICE_OBJECT)Ctx;
    KEYS_EXT *ext = get_ext(dev);
    if (__atomic_exchange_n(&ext->work_queued, 1, __ATOMIC_ACQ_REL) == 0) {
        if (ExAcquireRundownProtection(&ext->rundown)) {
            IoQueueWorkItem(ext->work_item, KeysWorkRoutine, CriticalWorkQueue, ext);
        } else {
            __atomic_store_n(&ext->work_queued, 0, __ATOMIC_RELEASE);
        }
    }
}

static BOOLEAN KeysIsr(PKINTERRUPT Interrupt, PVOID ServiceContext) {
    (void)Interrupt;
    PDEVICE_OBJECT dev = (PDEVICE_OBJECT)ServiceContext;
    KEYS_EXT *ext = get_ext(dev);
    BOOLEAN ours = FALSE;

    for (uint32_t w = 0; w * 32U < ext->apids; w++) {
        uint32_t pending = mmio_read32(ext->intr_va, 4U * w);
        while (pending) {
            uint32_t bit = (uint32_t)__builtin_ctz(pending);
            int apid = (int)(w * 32U + bit);
            pending &= pending - 1U;
            uint32_t off = (uint32_t)apid * SPMI_CHNL_STRIDE;
            if (apid != ext->pon_apid && apid != ext->gpio_apid) {
                /* Mask only the unrelated stray APID — never kill PDC pin 1 permanently! */
                mmio_write32(ext->chn_va, off + SPMI_ACC_ENABLE, 0U);
                mmio_write32(ext->chn_va, off + SPMI_IRQ_CLEAR, 0xFFU);
                continue;
            }
            uint32_t st = mmio_read32(ext->chn_va, off + SPMI_IRQ_STATUS);
            /* Mask APID in DIRQL and defer SPMI peripheral write (REG_LATCHED_CLR) to CriticalWorkQueue */
            mmio_write32(ext->chn_va, off + SPMI_ACC_ENABLE, 0U);
            mmio_write32(ext->chn_va, off + SPMI_IRQ_CLEAR, st ? st : 0xFFU);
            if (apid == ext->pon_apid) {
                __atomic_fetch_or(&ext->isr_clr_pon, st ? st : (BIT_POWER | BIT_RESIN_VOLDN), __ATOMIC_RELEASE);
                if (st) __atomic_fetch_or(&ext->isr_latched_pon, st, __ATOMIC_RELEASE);
            } else if (apid == ext->gpio_apid) {
                __atomic_fetch_or(&ext->isr_clr_gpio, st ? st : BIT_GPIO_VOLUP, __ATOMIC_RELEASE);
                if (st) __atomic_fetch_or(&ext->isr_latched_gpio, st, __ATOMIC_RELEASE);
            }
            ours = TRUE;
        }
    }
    if (!ours) {
        return FALSE;
    }
    ext->spurious = 0;
    ext->irq_count++;
    KeInsertQueueDpc(&ext->irq_dpc, NULL, NULL);
    return TRUE;
}


static VOID KeysHallCallback(PVOID CallbackContext, PVOID Argument1, PVOID Argument2) {
    (void)Argument2;
    KEYS_EXT *ext = (KEYS_EXT *)CallbackContext;
    if (!ext) return;
    ULONG mask = (ULONG)(uintptr_t)Argument1;
    LONG closed = (mask & 1U) ? 1 : 0;
    LONG prev = __atomic_exchange_n(&ext->last_lid_closed, closed, __ATOMIC_ACQ_REL);
    if (prev < 0) return; /* initial state broadcast */
    if (closed != prev) {
        /* Bit 1 (0x02) = System Sleep on lid close; Bit 2 (0x04) = System Wake Up on lid open */
        uint8_t bit = closed ? 0x02U : 0x04U;
        emit_report(ext, 2U, bit);
        emit_report(ext, 2U, 0x00U);
    }
}

static NTSTATUS KeysStart(PDEVICE_OBJECT Dev, PDEVICE_OBJECT Pdo, KEYS_EXT *ext) {
    ws_log_write(L"\\??\\C:\\Users\\Public\\winsheng_keys.log", "KeysStart: begin\r\n");
    ext->pon_apid = -1;
    ext->gpio_apid = -1;
    ext->core_va = kmap(PA_SPMI_CORE, 0x3000U);
    ext->cnfg_va = kmap(PA_SPMI_CNFG, 0x4000U);
    ext->intr_va = kmap(PA_SPMI_INTR, 0x1000U);
    ext->pdc_va  = kmap(PA_PDC, 0x2000U);
    if (!ext->core_va || !ext->cnfg_va || !ext->intr_va || !ext->pdc_va) {
        ws_log_write(L"\\??\\C:\\Users\\Public\\winsheng_keys.log", "KeysStart: FAIL map base\r\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    uint32_t ver = mmio_read32(ext->core_va, 0x00U);
    ext->apids = mmio_read32(ext->core_va, SPMI_FEATURES) & 0x7FFU;
    if (ver < 0x70000000U || ext->apids == 0U || ext->apids > 1024U) {
        ws_log_write(L"\\??\\C:\\Users\\Public\\winsheng_keys.log", "KeysStart: FAIL spmi version/apids\r\n");
        return STATUS_DEVICE_NOT_READY;
    }

    ext->obs_sz = ((size_t)SPMI_OBS_STRIDE * ext->apids + 0xFFFU) & ~(size_t)0xFFFU;
    ext->chn_sz = (size_t)SPMI_CHNL_STRIDE * ext->apids;
    ext->obs_va = kmap(PA_SPMI_OBSRVR, ext->obs_sz);
    ext->chn_va = kmap(PA_SPMI_CHNLS, ext->chn_sz);
    if (!ext->obs_va || !ext->chn_va) {
        ws_log_write(L"\\??\\C:\\Users\\Public\\winsheng_keys.log", "KeysStart: FAIL map obs/chn\r\n");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    ext->pon_apid  = spmi_find_apid(ext, PPID_PON_HLOS);
    ext->gpio_apid = spmi_find_apid(ext, PPID_PM8550_GPIO6);
    if (ext->pon_apid < 0) {
        ws_log_write(L"\\??\\C:\\Users\\Public\\winsheng_keys.log", "KeysStart: FAIL pon_apid not found\r\n");
        return STATUS_DEVICE_NOT_READY;
    }

    if (!arm_peripheral(ext, ext->pon_apid, BIT_POWER | BIT_RESIN_VOLDN)) {
        ws_log_write(L"\\??\\C:\\Users\\Public\\winsheng_keys.log", "KeysStart: FAIL arm PON\r\n");
        return STATUS_DEVICE_NOT_READY;
    }
    if (ext->gpio_apid >= 0) {
        (void)arm_peripheral(ext, ext->gpio_apid, BIT_GPIO_VOLUP);
    }

    ext->pdc_ver = mmio_read32(ext->pdc_va, PDC_VERSION);
    keys_rearm_pdc(ext);

    ext->last_mask = read_pressed_mask(ext);
    KeInitializeSpinLock(&ext->pending_lock);
    KeInitializeSpinLock(&ext->cfg_lock);
    KeInitializeEvent(&ext->wake_ev, 1 /*SynchronizationEvent*/, FALSE);
    sk_rt_init(&ext->rt);
    ext->status.Version = SHENGKEYS_CFG_VERSION;
    ext->status.Size = (uint32_t)sizeof(SHENGKEYS_STATUS);
    ext->status.ActiveHidCapabilities = SK_CAP_ALL;
    ext->pending_head = 0;
    ext->pending_tail = 0;
    {
        SHENGKEYS_KEYMAP_CONFIG regCfg;
        SHENGKEYS_POWER_COMBO_CONFIG regPc;
        uint32_t src = SK_SRC_DEFAULT_FALLBACK, reason = SK_FALLBACK_REG_MISSING;
        NTSTATUS lst = sk_load_config_from_registry(&regCfg, &src, &reason);
        (void)sk_load_power_combos_from_registry(&regPc);
        sk_apply_config(ext, &regCfg, src, reason, lst);
        sk_apply_power_combos(ext, &regPc);
    }
    ExInitializeRundownProtection(&ext->rundown);
    KeInitializeDpc(&ext->irq_dpc, KeysDpc, Dev);
    ext->work_item = IoAllocateWorkItem(Dev);
    if (!ext->work_item) return STATUS_INSUFFICIENT_RESOURCES;

    IO_CONNECT_INTERRUPT_PARAMETERS p;
    for (size_t i = 0; i < sizeof(p); i++) ((uint8_t *)&p)[i] = 0;
    p.Version = CONNECT_LINE_BASED;
    p.LineBased.PhysicalDeviceObject = Pdo;
    p.LineBased.InterruptObject = &ext->irq_obj;
    p.LineBased.ServiceRoutine = KeysIsr;
    p.LineBased.ServiceContext = Dev;
    NTSTATUS st = IoConnectInterruptEx(&p);
    if (!NT_SUCCESS(st)) {
        ws_log_write(L"\\??\\C:\\Users\\Public\\winsheng_keys.log", "KeysStart: FAIL IoConnectInterruptEx\r\n");
        return st;
    }
    ext->last_lid_closed = 0; /* Boot with lid open so first real lid-close is never dropped! */
    {
        static const WCHAR cb_name[] = L"\\Callback\\ShengHallState";
        UNICODE_STRING u; OBJECT_ATTRIBUTES oa;
        RtlInitUnicodeString(&u, cb_name);
        InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
        if (NT_SUCCESS(ExCreateCallback(&ext->hall_cb_obj, &oa, TRUE, TRUE)) && ext->hall_cb_obj) {
            ext->hall_cb_reg = ExRegisterCallback(ext->hall_cb_obj, KeysHallCallback, ext);
        }
    }
    hid_enable_read(&ext->read);
    {
        KIRQL girql = KeAcquireSpinLockRaiseToDpc(&g_KeysGlobalLock);
        g_KeysActiveExt = ext;
        KeReleaseSpinLock(&g_KeysGlobalLock, girql);
    }
    KeInitializeEvent(&ext->stop_ev, NotificationEvent, FALSE);
    HANDLE th = NULL;
    if (NT_SUCCESS(PsCreateSystemThread(&th, 0x001FFFFFUL, NULL, NULL, NULL, KeysWatchdogThread, ext)) && th) {
        (void)ObReferenceObjectByHandle(th, 0x001FFFFFUL, NULL, KernelMode, &ext->wd_thread, NULL);
        ZwClose(th);
    }
    ws_log_write(L"\\??\\C:\\Users\\Public\\winsheng_keys.log", "KeysStart v2.4.2.0: OK PDC SPI 481 + Hall Lid + HID Kbd/Vendor/ExtCons/Mouse + PortablePwr(SlideToShutDown) + BiDir PowerCombos\r\n");
    return STATUS_SUCCESS;
}

static VOID KeysStop(KEYS_EXT *ext) {
    {
        KIRQL girql = KeAcquireSpinLockRaiseToDpc(&g_KeysGlobalLock);
        if (g_KeysActiveExt == ext) g_KeysActiveExt = NULL;
        KeReleaseSpinLock(&g_KeysGlobalLock, girql);
    }
    __atomic_store_n(&ext->stopping, 1, __ATOMIC_RELEASE);
    if (ext->wd_thread) {
        KeSetEvent(&ext->stop_ev, 0, FALSE);
        KeSetEvent(&ext->wake_ev, 0, FALSE);
        (void)KeWaitForSingleObject(ext->wd_thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(ext->wd_thread);
        ext->wd_thread = NULL;
    }
    if (ext->hall_cb_reg) { ExUnregisterCallback(ext->hall_cb_reg); ext->hall_cb_reg = NULL; }
    if (ext->hall_cb_obj) { ObDereferenceObject(ext->hall_cb_obj); ext->hall_cb_obj = NULL; }
    if (ext->irq_obj) {
        IO_DISCONNECT_INTERRUPT_PARAMETERS d = { CONNECT_LINE_BASED, { ext->irq_obj } };
        IoDisconnectInterruptEx(&d);
        ext->irq_obj = NULL;
    }
    if (ext->work_item) {
        ExWaitForRundownProtectionRelease(&ext->rundown);
        IoFreeWorkItem(ext->work_item);
        ext->work_item = NULL;
    }
    PIRP pending = hid_take_read(&ext->read, TRUE);
    if (pending) hid_complete_irp(pending, STATUS_CANCELLED, 0);
    if (ext->chn_va)  { MmUnmapIoSpace((PVOID)ext->chn_va, ext->chn_sz); ext->chn_va = NULL; }
    if (ext->obs_va)  { MmUnmapIoSpace((PVOID)ext->obs_va, ext->obs_sz); ext->obs_va = NULL; }
    if (ext->pdc_va)  { MmUnmapIoSpace((PVOID)ext->pdc_va, 0x2000U); ext->pdc_va = NULL; }
    if (ext->intr_va) { MmUnmapIoSpace((PVOID)ext->intr_va, 0x1000U); ext->intr_va = NULL; }
    if (ext->cnfg_va) { MmUnmapIoSpace((PVOID)ext->cnfg_va, 0x4000U); ext->cnfg_va = NULL; }
    if (ext->core_va) { MmUnmapIoSpace((PVOID)ext->core_va, 0x3000U); ext->core_va = NULL; }
}

static NTSTATUS KeysInternalIoctl(PDEVICE_OBJECT Dev, PIRP Irp) {
    if (Dev == g_KeysCtrlDev) {
        hid_complete_irp(Irp, STATUS_INVALID_DEVICE_REQUEST, 0U);
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    KEYS_EXT *ext = get_ext(Dev);
    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = sl->Parameters.DeviceIoControl.IoControlCode;
    ULONG out_len = sl->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID buf = Irp->UserBuffer;
    NTSTATUS st = STATUS_SUCCESS;
    ULONG_PTR info = 0;

    switch (code) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
        if (out_len < sizeof(g_KeysHidDesc) || !buf) st = STATUS_BUFFER_TOO_SMALL;
        else { *(HID_DESCRIPTOR *)buf = g_KeysHidDesc; info = sizeof(g_KeysHidDesc); }
        break;
    case IOCTL_HID_GET_REPORT_DESCRIPTOR:
        if (out_len < sizeof(g_KeysReportDesc) || !buf) st = STATUS_BUFFER_TOO_SMALL;
        else {
            for (size_t i = 0; i < sizeof(g_KeysReportDesc); i++) ((uint8_t *)buf)[i] = g_KeysReportDesc[i];
            info = sizeof(g_KeysReportDesc);
        }
        break;
    case IOCTL_HID_GET_DEVICE_ATTRIBUTES:
        if (out_len < sizeof(HID_DEVICE_ATTRIBUTES) || !buf) st = STATUS_BUFFER_TOO_SMALL;
        else {
            HID_DEVICE_ATTRIBUTES *a = (HID_DEVICE_ATTRIBUTES *)buf;
            a->Size = sizeof(*a); a->VendorID = KEYS_VENDOR_ID; a->ProductID = KEYS_PRODUCT_ID; a->VersionNumber = 0x0100;
            info = sizeof(*a);
        }
        break;
    case IOCTL_HID_READ_REPORT: {
        uint8_t pkt[SK_MAX_REPORT_BYTES];
        uint8_t plen = 0U;
        BOOLEAN has = FALSE;
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ext->pending_lock);
        if (ext->pending_tail != ext->pending_head) {
            plen = ext->pending_len[ext->pending_tail];
            for (uint8_t i = 0; i < plen; i++) pkt[i] = ext->pending_ring[ext->pending_tail][i];
            ext->pending_tail = (ext->pending_tail + 1U) & 15U;
            has = TRUE;
        }
        KeReleaseSpinLock(&ext->pending_lock, irql);
        if (has) {
            if (out_len < plen || !buf) {
                st = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            for (uint8_t i = 0; i < plen; i++) ((uint8_t *)buf)[i] = pkt[i];
            hid_complete_irp(Irp, STATUS_SUCCESS, plen);
            return STATUS_SUCCESS;
        }
        return hid_queue_read(&ext->read, Irp);
    }
    default:
        st = STATUS_NOT_SUPPORTED;
        break;
    }
    Irp->IoStatus.Status = st;
    Irp->IoStatus.Information = info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return st;
}

static NTSTATUS KeysPnp(PDEVICE_OBJECT Dev, PIRP Irp) {
    if (Dev == g_KeysCtrlDev) {
        hid_complete_irp(Irp, STATUS_INVALID_DEVICE_REQUEST, 0U);
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    KEYS_EXT *ext = get_ext(Dev);
    HID_DEVICE_EXTENSION *h = (HID_DEVICE_EXTENSION *)Dev->DeviceExtension;
    UCHAR minor = IoGetCurrentIrpStackLocation(Irp)->MinorFunction;

    if (minor == IRP_MN_START_DEVICE) {
        NTSTATUS st = STATUS_UNSUCCESSFUL;
        if (IoForwardIrpSynchronously(h->NextDeviceObject, Irp)) {
            st = Irp->IoStatus.Status;
            if (NT_SUCCESS(st)) st = KeysStart(Dev, h->PhysicalDeviceObject, ext);
        }
        Irp->IoStatus.Status = st;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return st;
    }
    if (minor == IRP_MN_STOP_DEVICE || minor == IRP_MN_REMOVE_DEVICE || minor == IRP_MN_SURPRISE_REMOVAL) {
        KeysStop(ext);
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(h->NextDeviceObject, Irp);
}

static NTSTATUS KeysAddDevice(PDRIVER_OBJECT Drv, PDEVICE_OBJECT Fdo) {
    (void)Drv;
    KEYS_EXT *ext = get_ext(Fdo);
    for (size_t i = 0; i < sizeof(*ext); i++) ((uint8_t *)ext)[i] = 0;
    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static NTSTATUS KeysPower(PDEVICE_OBJECT Dev, PIRP Irp) {
    if (Dev == g_KeysCtrlDev) {
        PoStartNextPowerIrp(Irp);
        hid_complete_irp(Irp, STATUS_SUCCESS, 0U);
        return STATUS_SUCCESS;
    }
    HID_DEVICE_EXTENSION *h = (HID_DEVICE_EXTENSION *)Dev->DeviceExtension;
    KEYS_EXT *ext = get_ext(Dev);
    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(Irp);
    if (sl->MinorFunction == IRP_MN_SET_POWER &&
        sl->Parameters.Power.Type == DevicePowerState &&
        sl->Parameters.Power.State == PowerDeviceD0 &&
        ext && ext->irq_obj && ext->chn_va && ext->pdc_va) {
        __atomic_store_n(&ext->resume_pending, 1, __ATOMIC_RELEASE);
        KeInsertQueueDpc(&ext->irq_dpc, NULL, NULL);
    }
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(h->NextDeviceObject, Irp);
}

static NTSTATUS KeysPassThrough(PDEVICE_OBJECT Dev, PIRP Irp) {
    if (Dev == g_KeysCtrlDev) {
        PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(Irp);
        NTSTATUS st = (sl->MajorFunction == IRP_MJ_CREATE ||
                       sl->MajorFunction == IRP_MJ_CLOSE ||
                       sl->MajorFunction == 0x12U /* IRP_MJ_CLEANUP */)
                      ? STATUS_SUCCESS : STATUS_INVALID_DEVICE_REQUEST;
        hid_complete_irp(Irp, st, 0U);
        return st;
    }
    HID_DEVICE_EXTENSION *h = (HID_DEVICE_EXTENSION *)Dev->DeviceExtension;
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(h->NextDeviceObject, Irp);
}

static NTSTATUS KeysCtrlDispatch(PDEVICE_OBJECT Dev, PIRP Irp) {
    (void)Dev;
    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS st = STATUS_SUCCESS;
    ULONG_PTR info = 0U;

    if (sl->MajorFunction == IRP_MJ_CREATE ||
        sl->MajorFunction == IRP_MJ_CLOSE ||
        sl->MajorFunction == 0x12U /* IRP_MJ_CLEANUP */) {
        hid_complete_irp(Irp, STATUS_SUCCESS, 0U);
        return STATUS_SUCCESS;
    }

    KIRQL girql = KeAcquireSpinLockRaiseToDpc(&g_KeysGlobalLock);
    KEYS_EXT *ext = g_KeysActiveExt;
    if (!ext || !ExAcquireRundownProtection(&ext->rundown)) {
        KeReleaseSpinLock(&g_KeysGlobalLock, girql);
        hid_complete_irp(Irp, STATUS_DEVICE_NOT_READY, 0U);
        return STATUS_DEVICE_NOT_READY;
    }
    KeReleaseSpinLock(&g_KeysGlobalLock, girql);

    ULONG code = sl->Parameters.DeviceIoControl.IoControlCode;
    ULONG inLen = sl->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = sl->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID sbuf = Irp->AssociatedIrp.SystemBuffer;

    if (code == IOCTL_SHENGKEYS_GET_STATUS) {
        if (outLen < sizeof(SHENGKEYS_STATUS) || !sbuf) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ext->cfg_lock);
            *(SHENGKEYS_STATUS *)sbuf = ext->status;
            KeReleaseSpinLock(&ext->cfg_lock, irql);
            info = sizeof(SHENGKEYS_STATUS);
        }
    } else if (code == IOCTL_SHENGKEYS_GET_CONFIG) {
        if (outLen < sizeof(SHENGKEYS_KEYMAP_CONFIG) || !sbuf) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ext->cfg_lock);
            *(SHENGKEYS_KEYMAP_CONFIG *)sbuf = ext->rt.cfg;
            KeReleaseSpinLock(&ext->cfg_lock, irql);
            info = sizeof(SHENGKEYS_KEYMAP_CONFIG);
        }
    } else if (code == IOCTL_SHENGKEYS_SET_CONFIG) {
        if (!sk_caller_is_admin_or_system(Irp)) {
            st = STATUS_ACCESS_DENIED;
        } else if (inLen < sizeof(SHENGKEYS_KEYMAP_CONFIG) || !sbuf) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            SHENGKEYS_KEYMAP_CONFIG inCfg = *(const SHENGKEYS_KEYMAP_CONFIG *)sbuf;
            if (shengkeys_validate_config(&inCfg) != 0) {
                st = STATUS_INVALID_PARAMETER;
            } else {
                uint32_t src = SK_SRC_IOCTL_OVERRIDE;
                if (inCfg.Flags & SK_CFG_FLAG_PERSIST_REGISTRY) {
                    st = sk_persist_config_to_registry(&inCfg);
                    if (NT_SUCCESS(st)) src = SK_SRC_REGISTRY;
                }
                if (NT_SUCCESS(st)) {
                    sk_apply_config(ext, &inCfg, src, SK_FALLBACK_NONE, STATUS_SUCCESS);
                    if (outLen >= sizeof(SHENGKEYS_STATUS)) {
                        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ext->cfg_lock);
                        *(SHENGKEYS_STATUS *)sbuf = ext->status;
                        KeReleaseSpinLock(&ext->cfg_lock, irql);
                        info = sizeof(SHENGKEYS_STATUS);
                    }
                }
            }
        }
    } else if (code == IOCTL_SHENGKEYS_RELOAD_CONFIG) {
        if (!sk_caller_is_admin_or_system(Irp)) {
            st = STATUS_ACCESS_DENIED;
        } else {
            SHENGKEYS_KEYMAP_CONFIG regCfg;
            SHENGKEYS_POWER_COMBO_CONFIG regPc;
            uint32_t src = SK_SRC_DEFAULT_FALLBACK, reason = SK_FALLBACK_REG_MISSING;
            NTSTATUS lst = sk_load_config_from_registry(&regCfg, &src, &reason);
            (void)sk_load_power_combos_from_registry(&regPc);
            sk_apply_config(ext, &regCfg, src, reason, lst);
            sk_apply_power_combos(ext, &regPc);
            if (outLen >= sizeof(SHENGKEYS_STATUS)) {
                KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ext->cfg_lock);
                *(SHENGKEYS_STATUS *)sbuf = ext->status;
                KeReleaseSpinLock(&ext->cfg_lock, irql);
                info = sizeof(SHENGKEYS_STATUS);
            }
        }
    } else if (code == IOCTL_SHENGKEYS_GET_POWER_COMBOS) {
        if (outLen < sizeof(SHENGKEYS_POWER_COMBO_CONFIG) || !sbuf) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ext->cfg_lock);
            *(SHENGKEYS_POWER_COMBO_CONFIG *)sbuf = ext->rt.pwr_cfg;
            KeReleaseSpinLock(&ext->cfg_lock, irql);
            info = sizeof(SHENGKEYS_POWER_COMBO_CONFIG);
        }
    } else if (code == IOCTL_SHENGKEYS_SET_POWER_COMBOS) {
        if (!sk_caller_is_admin_or_system(Irp)) {
            st = STATUS_ACCESS_DENIED;
        } else if (inLen < sizeof(SHENGKEYS_POWER_COMBO_CONFIG) || !sbuf) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            SHENGKEYS_POWER_COMBO_CONFIG inPc = *(const SHENGKEYS_POWER_COMBO_CONFIG *)sbuf;
            if (shengkeys_validate_power_combos(&inPc) != 0) {
                st = STATUS_INVALID_PARAMETER;
            } else {
                if (inPc.Flags & SK_CFG_FLAG_PERSIST_REGISTRY) {
                    st = sk_persist_power_combos_to_registry(&inPc);
                }
                if (NT_SUCCESS(st)) {
                    sk_apply_power_combos(ext, &inPc);
                    if (outLen >= sizeof(SHENGKEYS_STATUS)) {
                        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ext->cfg_lock);
                        *(SHENGKEYS_STATUS *)sbuf = ext->status;
                        KeReleaseSpinLock(&ext->cfg_lock, irql);
                        info = sizeof(SHENGKEYS_STATUS);
                    }
                }
            }
        }
    } else {
        st = STATUS_INVALID_DEVICE_REQUEST;
    }

    ExReleaseRundownProtection(&ext->rundown);
    hid_complete_irp(Irp, st, info);
    return st;
}

static NTSTATUS KeysCreateHook(PDEVICE_OBJECT Dev, PIRP Irp) {
    if (Dev == g_KeysCtrlDev) return KeysCtrlDispatch(Dev, Irp);
    return g_HidCreateDispatch ? g_HidCreateDispatch(Dev, Irp) : KeysPassThrough(Dev, Irp);
}

static NTSTATUS KeysCloseHook(PDEVICE_OBJECT Dev, PIRP Irp) {
    if (Dev == g_KeysCtrlDev) return KeysCtrlDispatch(Dev, Irp);
    return g_HidCloseDispatch ? g_HidCloseDispatch(Dev, Irp) : KeysPassThrough(Dev, Irp);
}

static NTSTATUS KeysDevCtrlHook(PDEVICE_OBJECT Dev, PIRP Irp) {
    if (Dev == g_KeysCtrlDev) return KeysCtrlDispatch(Dev, Irp);
    return g_HidDevCtrlDispatch ? g_HidDevCtrlDispatch(Dev, Irp) : KeysPassThrough(Dev, Irp);
}

static VOID KeysUnload(PDRIVER_OBJECT Drv) {
    PDEVICE_OBJECT ctrl = g_KeysCtrlDev;
    g_KeysCtrlDev = NULL;
    if (g_KeysCtrlSymLinked) {
        (void)IoDeleteSymbolicLink(&g_KeysCtrlSymLink);
        g_KeysCtrlSymLinked = FALSE;
    }
    if (ctrl) IoDeleteDevice(ctrl);
    if (g_HidUnload) g_HidUnload(Drv);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING RegPath) {
    KeInitializeSpinLock(&g_KeysGlobalLock);
    Drv->DriverUnload = KeysUnload;
    Drv->DriverExtension->AddDevice = KeysAddDevice;
    for (int i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) Drv->MajorFunction[i] = KeysPassThrough;
    Drv->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = KeysInternalIoctl;
    Drv->MajorFunction[IRP_MJ_POWER] = KeysPower;
    Drv->MajorFunction[IRP_MJ_PNP] = KeysPnp;

    HID_MINIDRIVER_REGISTRATION reg;
    for (size_t i = 0; i < sizeof(reg); i++) ((uint8_t *)&reg)[i] = 0;
    reg.Revision = 1U;
    reg.DriverObject = Drv;
    reg.RegistryPath = RegPath;
    reg.DeviceExtensionSize = sizeof(KEYS_EXT);
    reg.DevicesArePolled = FALSE;
    NTSTATUS st = HidRegisterMinidriver(&reg);
    if (!NT_SUCCESS(st)) return st;

    g_HidCreateDispatch  = Drv->MajorFunction[IRP_MJ_CREATE];
    g_HidCloseDispatch   = Drv->MajorFunction[IRP_MJ_CLOSE];
    g_HidDevCtrlDispatch = Drv->MajorFunction[IRP_MJ_DEVICE_CONTROL];
    g_HidUnload          = Drv->DriverUnload;
    Drv->MajorFunction[IRP_MJ_CREATE]         = KeysCreateHook;
    Drv->MajorFunction[IRP_MJ_CLOSE]          = KeysCloseHook;
    Drv->MajorFunction[0x12U /* IRP_MJ_CLEANUP */] = KeysPassThrough;
    Drv->MajorFunction[IRP_MJ_DEVICE_CONTROL] = KeysDevCtrlHook;
    Drv->DriverUnload                         = KeysUnload;

    UNICODE_STRING devName;
    RtlInitUnicodeString(&devName, SHENGKEYS_CTRL_DEV_NAME);
    RtlInitUnicodeString(&g_KeysCtrlSymLink, SHENGKEYS_CTRL_SYMLINK);
    PDEVICE_OBJECT ctrl = NULL;
    if (NT_SUCCESS(IoCreateDevice(Drv, 0U, &devName, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &ctrl)) && ctrl) {
        if (NT_SUCCESS(IoCreateSymbolicLink(&g_KeysCtrlSymLink, &devName))) {
            g_KeysCtrlSymLinked = TRUE;
            ctrl->Flags |= 0x00000004U; /* DO_BUFFERED_IO */
            ctrl->Flags &= ~DO_DEVICE_INITIALIZING;
            g_KeysCtrlDev = ctrl;
        } else {
            IoDeleteDevice(ctrl);
        }
    }
    return STATUS_SUCCESS;
}

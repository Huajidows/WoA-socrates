/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * GoodixFod.c - WDM WBDI fingerprint driver for Redmi K60 Pro (socrates,
 * SM8550, Goodix gfsocrates optical under-display sensor).
 *
 * Exposes GUID_DEVINTERFACE_BIOMETRIC_READER to WbioSrvc, handles the standard
 * WBDI IOCTLs and the vendor IOCTL_BFP_* commands used by GoodixFodEngine.dll
 * (WBF Engine Adapter).  The Goodix TA / QTEE / sensor / file-service core is
 * shared with the standalone probe driver (GoodixFodCore.h).
 */
#include "GoodixFodCore.h"
#include "GoodixFod.h"
#include "GoodixFodAbi.h"

#define SOC_VERSION "0.4.1"
#define SOC_POOL_TAG 0x42574653U /* 'SFWB' */
#define IRP_MJ_CLEANUP 0x12U
#ifndef SL_PENDING_RETURNED
#define SL_PENDING_RETURNED 0x01U
#endif

#define SOC_CAPTURE_TIMEOUT_MS 25000U
#define SOC_FOD_TRIGGER_POLL_MS 20U
#define SOC_AUTH_OP_ID         0x534F435241544553ULL /* "SOCRATES" */

/* Additional WDM ntoskrnl imports missing from the minimal header. */
DLLIMPORT VOID     NTAPI IoAcquireCancelSpinLock(PKIRQL);
DLLIMPORT VOID     NTAPI IoReleaseCancelSpinLock(KIRQL);
DLLIMPORT NTSTATUS NTAPI IoCreateSystemThread(PVOID, PHANDLE, ULONG, POBJECT_ATTRIBUTES,
                                              HANDLE, PVOID, PKSTART_ROUTINE, PVOID);
DLLIMPORT BOOLEAN  NTAPI IoForwardIrpSynchronously(PDEVICE_OBJECT, PIRP);
DLLIMPORT NTSTATUS NTAPI IoRegisterDeviceInterface(PDEVICE_OBJECT, const WS_GUID *,
                                                   PUNICODE_STRING, PUNICODE_STRING);
DLLIMPORT NTSTATUS NTAPI IoSetDeviceInterfaceState(PUNICODE_STRING, BOOLEAN);
DLLIMPORT void     NTAPI RtlFreeUnicodeString(PUNICODE_STRING);

_Static_assert(offsetof(IRP, CancelRoutine) == 0x68, "ARM64 IRP cancellation ABI");

typedef struct _SOC_DEV_EXT {
    PDEVICE_OBJECT    fdo;
    PDEVICE_OBJECT    pdo;
    PDEVICE_OBJECT    lower_dev;
    UNICODE_STRING    iface_name;
    BOOLEAN           iface_registered;
    BOOLEAN           started;
    volatile LONG     removing;

    KSPIN_LOCK        state_lock;
    KEVENT            session_gate;
    KEVENT            capture_exit;
    volatile LONG     capture_in_flight;
    volatile LONG     cancel_flag;

    PVOID             capture_owner;
    PVOID             enroll_owner;
    BOOLEAN           enroll_active;
    BOOLEAN           enroll_complete;
    BOOLEAN           has_capture;
    BOOLEAN           capture_was_auth;

    uint32_t          group;
    uint32_t          finger_count;
    uint32_t          nonce_seq;
    uint64_t          last_cap_tick;

    BFP_CAPTURE_TOKEN last_token;
    uint32_t          last_enroll_rem;
    uint32_t          last_enroll_fid;
    uint32_t          last_enroll_group;
    uint32_t          last_enroll_status;
    uint32_t          last_reject_detail;

    uint32_t          last_match_fid;
    uint32_t          last_match_group;
    uint32_t          last_match_status;
    BOOLEAN           last_match_success;
} SOC_DEV_EXT;

static LARGE_INTEGER g_soc_qpc_freq;
static BOOLEAN       g_soc_session_active;

static uint64_t soc_now_ms(void) {
    if (!g_soc_qpc_freq.QuadPart) (void)KeQueryPerformanceCounter(&g_soc_qpc_freq);
    LARGE_INTEGER now = KeQueryPerformanceCounter(NULL);
    uint64_t f = (uint64_t)g_soc_qpc_freq.QuadPart;
    if (!f) return 0;
    uint64_t n = (uint64_t)now.QuadPart;
    return (n / f) * 1000ULL + ((n % f) * 1000ULL) / f;
}

static void soc_copy_ascii_utf16(uint16_t *dst, size_t max_chars, const char *src) {
    size_t i = 0;
    if (!dst || !max_chars) return;
    while (src && src[i] && i + 1 < max_chars) {
        dst[i] = (uint16_t)(uint8_t)src[i];
        ++i;
    }
    dst[i] = 0;
}

static NTSTATUS soc_ioctl_result(PIRP irp, NTSTATUS status, ULONG_PTR bytes) {
    irp->IoStatus.Information = bytes;
    return status;
}

static NTSTATUS soc_complete_irp(PIRP irp, NTSTATUS status, ULONG_PTR info) {
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = info;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

/* ---------------------------------------------------- FOD illumination state */

static PDEVICE_OBJECT       g_fod_dev;
static KSPIN_LOCK           g_fod_lock;
static GOODIX_FOD_STATE   g_fod_state;
static LONG                 g_fod_trigger;   /* set by TRIGGER, consumed by the capture worker */
static volatile LONG        g_fod_down;      /* 1 while finger is on FOD target (TRIGGER..CANCEL) */
static volatile LONG        g_sensor_needs_recover; /* set on D0 resume to re-vote ldob9 / check chip */
static uint64_t             g_last_ldob9_ms; /* last timestamp ldob9 3.3V was actively voted */

static void soc_fod_publish(uint32_t armed, uint32_t purpose, uint32_t feedback,
                            int32_t err, uint32_t rem, uint32_t fid) {
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_fod_lock);
    g_fod_state.seq++;
    g_fod_state.armed = armed;
    g_fod_state.purpose = purpose;
    g_fod_state.feedback = feedback;
    g_fod_state.last_err = err;
    g_fod_state.samples_rem = rem;
    g_fod_state.matched_fid = fid;
    KeReleaseSpinLock(&g_fod_lock, irql);
}

/* (Re)arm a capture: publish ARMED and drop any stale trigger.  Called when a
 * CAPTURE_DATA request starts and after each rejected sample; the worker then
 * sleeps in soc_fod_wait_trigger() until the overlay sees a finger down. */
static void soc_fod_arm(uint32_t purpose, int32_t err, uint32_t rem) {
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_fod_lock);
    g_fod_trigger = 0;
    g_fod_state.seq++;
    g_fod_state.armed = 1U;
    g_fod_state.purpose = purpose;
    g_fod_state.feedback = GOODIX_FOD_FB_ARMED;
    g_fod_state.last_err = err;
    g_fod_state.samples_rem = rem;
    g_fod_state.matched_fid = 0U;
    KeReleaseSpinLock(&g_fod_lock, irql);
}

static NTSTATUS soc_fod_dispatch_ioctl(PIRP irp) {
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
    ULONG in_len = sp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG out_len = sp->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID buf = irp->AssociatedIrp.SystemBuffer;
    if (code == IOCTL_GOODIX_FOD_GET_STATE) {
        if (!buf || out_len < sizeof(GOODIX_FOD_STATE))
            return soc_complete_irp(irp, STATUS_BUFFER_TOO_SMALL, 0);
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_fod_lock);
        GOODIX_FOD_STATE st = g_fod_state;
        KeReleaseSpinLock(&g_fod_lock, irql);
        memcpy(buf, &st, sizeof(st));
        return soc_complete_irp(irp, STATUS_SUCCESS, sizeof(st));
    }
    if (code == IOCTL_GOODIX_FOD_TRIGGER) {
        GOODIX_FOD_TRIGGER_IN tin;
        LONG ok;
        uint32_t cur_seq, cur_fb;
        if (!buf || in_len < sizeof(GOODIX_FOD_TRIGGER_IN))
            return soc_complete_irp(irp, STATUS_BUFFER_TOO_SMALL, 0);
        memcpy(&tin, buf, sizeof(tin));
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_fod_lock);
        ok = (g_fod_state.armed != 0U &&
              g_fod_state.feedback == GOODIX_FOD_FB_ARMED &&
              g_fod_trigger == 0 &&
              (tin.seq == 0U || tin.seq == g_fod_state.seq));
        if (ok) {
            g_fod_trigger = 1;
            __atomic_store_n(&g_fod_down, 1, __ATOMIC_RELEASE);
        }
        cur_seq = g_fod_state.seq;
        cur_fb = g_fod_state.feedback;
        KeReleaseSpinLock(&g_fod_lock, irql);
        if (ok)
            p_log_kv("WBDI: FOD trigger ok seq/cur=", tin.seq, cur_seq);
        else
            p_log_kv("WBDI: FOD trigger rejected feedback/cur=", cur_fb,
                     ((uint64_t)cur_seq << 32) | tin.seq);
        return soc_complete_irp(irp, ok ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL, 0);
    }
    if (code == IOCTL_GOODIX_FOD_CANCEL) {
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_fod_lock);
        LONG had = g_fod_trigger;
        g_fod_trigger = 0;
        __atomic_store_n(&g_fod_down, 0, __ATOMIC_RELEASE);
        KeReleaseSpinLock(&g_fod_lock, irql);
        if (had) p_log("WBDI: FOD trigger cancelled on finger-up\r\n");
        return soc_complete_irp(irp, STATUS_SUCCESS, 0);
    }
    return soc_complete_irp(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
}

static NTSTATUS soc_fod_create_device(PDRIVER_OBJECT drv) {
    UNICODE_STRING dev_name, dos_name;
    PDEVICE_OBJECT dev = NULL;
    RtlInitUnicodeString(&dev_name, GOODIX_FOD_CTRL_DEVICE_NAME);
    RtlInitUnicodeString(&dos_name, GOODIX_FOD_CTRL_DOS_NAME);
    NTSTATUS st = IoCreateDevice(drv, 0, &dev_name, FILE_DEVICE_GOODIX_FOD, 0, FALSE, &dev);
    if (!NT_SUCCESS(st)) return st;
    dev->Flags |= DO_BUFFERED_IO;
    st = IoCreateSymbolicLink(&dos_name, &dev_name);
    if (!NT_SUCCESS(st)) {
        IoDeleteDevice(dev);
        return st;
    }
    dev->Flags &= ~DO_DEVICE_INITIALIZING;
    g_fod_dev = dev;
    return STATUS_SUCCESS;
}

static void soc_fod_destroy_device(void) {
    if (!g_fod_dev) return;
    UNICODE_STRING dos_name;
    RtlInitUnicodeString(&dos_name, GOODIX_FOD_CTRL_DOS_NAME);
    (void)IoDeleteSymbolicLink(&dos_name);
    IoDeleteDevice(g_fod_dev);
    g_fod_dev = NULL;
}

static void soc_session_enter(SOC_DEV_EXT *ext) {
    KeWaitForSingleObject(&ext->session_gate, Executive, KernelMode, FALSE, NULL);
}

static void soc_session_leave(SOC_DEV_EXT *ext) {
    KeSetEvent(&ext->session_gate, IO_NO_INCREMENT, FALSE);
}

/* ---------------------------------------------------------------- sensors */

static int soc_sensor_wake_once(void) {
    uint8_t *pl = (uint8_t *)g.payload.va;
    if (!pl) return -1;
    memset(pl, 0, 32U);
    *(uint32_t *)(pl + 4) = 1002U;
    *(uint32_t *)(pl + 8) = 9U;
    int rc = p_send_struct(32U);
    uint32_t st = *(uint32_t *)(pl + 0x0c);
    if (rc != 0 || st != 0U) {
        p_log_kv("WBDI: sensor wake(9) FAIL rc/st=", rc, st);
        return -1;
    }
    uint32_t wk = *(uint32_t *)(pl + 0x1c);
    if (wk != 0U) {
        memset(pl, 0, 28U);
        *(uint32_t *)(pl + 4) = 1002U;
        *(uint32_t *)(pl + 8) = 13U;
        rc = p_send_struct(28U);
        st = *(uint32_t *)(pl + 0x0c);
        if (rc != 0 || st != 0U) {
            p_log_kv("WBDI: sensor wake(13) FAIL rc/st=", rc, st);
            return -1;
        }
    }
    return 0;
}

static void soc_sensor_hw_pulse(void) {
    (void)p_enable_ldob9();
    if (g.tlmm) {
        sm8550_gpio_write(g.tlmm, P_GPIO_RESET, FALSE);
        ws_sleep_ms(5);
        sm8550_gpio_write(g.tlmm, P_GPIO_RESET, TRUE);
        ws_sleep_ms(12);
    }
}

static int soc_sensor_recover(BOOLEAN full_reinit) {
    uint8_t *pl = (uint8_t *)g.payload.va;
    if (!pl) return -1;
    p_log_kv("WBDI: sensor recover start full=", full_reinit ? 1 : 0, 0);
    soc_sensor_hw_pulse();
    if (!full_reinit) {
        int rc = p_cmd(1002U, 13U, 28U, 0U, FALSE, NULL, "WBDI: recover(1002,13) rc=");
        uint32_t st = *(uint32_t *)(pl + 0x0c);
        return (rc == 0 && st == 0U) ? 0 : -1;
    }
    (void)p_cmd(1002U, 9U, 32U, 0U, FALSE, NULL, "WBDI: recover(1002,9) rc=");
    (void)p_cmd(1002U, 0U, 28U, 0U, FALSE, NULL, "WBDI: recover(1002,0) rc=");
    (void)p_cmd(1002U, 1U, 44U, 0U, FALSE, NULL, "WBDI: recover(1002,1) rc=");
    memset(pl, 0, 760U);
    *(uint32_t *)(pl + 4) = 1002U;
    *(uint32_t *)(pl + 8) = 2U;
    int rc = p_send_struct(760U);
    uint32_t st = *(uint32_t *)(pl + 0x0c);
    p_log_kv("WBDI: recover(1002,2) rc/st=", rc, st);
    if (rc == 0 && st == 0U) {
        uint8_t cfg[464];
        memcpy(cfg, pl + 0x20, sizeof(cfg));
        *(uint32_t *)(cfg + 0x184) = 5U;
        memset(pl, 0, 496U);
        *(uint32_t *)(pl + 4) = 1002U;
        *(uint32_t *)(pl + 8) = 6U;
        memcpy(pl + 0x20, cfg, sizeof(cfg));
        rc = p_send_struct(496U);
        st = *(uint32_t *)(pl + 0x0c);
        p_log_kv("WBDI: recover(1002,6) rc/st=", rc, st);
    }
    (void)p_cmd(1002U, 8U, 28U, 0U, FALSE, NULL, "WBDI: recover(1002,8) rc=");
    (void)p_cmd(1002U, 13U, 28U, 0U, FALSE, NULL, "WBDI: recover(1002,13) rc=");
    return (rc == 0 && st == 0U) ? 0 : -1;
}

static int soc_sensor_wake(void) {
    uint64_t now = soc_now_ms();
    if (__atomic_exchange_n(&g_sensor_needs_recover, 0, __ATOMIC_ACQ_REL) != 0 ||
        g_last_ldob9_ms == 0ULL || (now - g_last_ldob9_ms) >= 3000ULL) {
        if (p_enable_ldob9()) g_last_ldob9_ms = now;
    }
    if (soc_sensor_wake_once() == 0) return 0;
    (void)soc_sensor_recover(FALSE);
    if (soc_sensor_wake_once() == 0) return 0;
    (void)soc_sensor_recover(TRUE);
    return soc_sensor_wake_once();
}

static int soc_sensor_set_expo(void) {
    uint8_t *pl = (uint8_t *)g.payload.va;
    if (!pl) return -1;
    memset(pl, 0, 28U);
    *(uint32_t *)(pl + 4) = 1002U;
    *(uint32_t *)(pl + 8) = 14U;
    *(uint8_t *)(pl + 0x10) = 0U;
    int rc = p_send_struct(28U);
    uint32_t st = *(uint32_t *)(pl + 0x0c);
    if (rc != 0 || st != 0U) {
        p_log_kv("WBDI: sensor setExpo FAIL rc/st=", rc, st);
        return -1;
    }
    return 0;
}

static int soc_sensor_capture_once(uint32_t mode, uint32_t retry) {
    uint8_t *pl = (uint8_t *)g.payload.va;
    if (!pl) return -1;
    memset(pl, 0, 40U);
    *(uint32_t *)(pl + 4) = 1002U;
    *(uint32_t *)(pl + 8) = 3U;
    *(uint32_t *)(pl + 0x1c) = retry;
    *(uint32_t *)(pl + 0x20) = mode;
    int rc = p_send_struct(40U);
    uint32_t st = *(uint32_t *)(pl + 0x0c);
    if (rc != 0 || st != 0U) {
        p_log_kv("WBDI: sensor capture FAIL rc/st=", rc, ((uint64_t)mode << 32) | st);
        return -1;
    }
    return 0;
}

static int soc_sensor_capture(uint32_t mode, uint32_t retry) {
    if (soc_sensor_capture_once(mode, retry) == 0) return 0;
    /* Hardware/SPI capture failed (e.g. post-standby rail drop or MCU wedge): recover and retry once. */
    (void)soc_sensor_recover(TRUE);
    if (soc_sensor_wake_once() != 0) return -1;
    (void)soc_sensor_set_expo();
    return soc_sensor_capture_once(mode, retry);
}

static void soc_sensor_sleep(void) {
    uint8_t *pl = (uint8_t *)g.payload.va;
    if (!pl) return;
    memset(pl, 0, 28U);
    *(uint32_t *)(pl + 4) = 1002U;
    *(uint32_t *)(pl + 8) = 8U;
    (void)p_send_struct(28U);
}

static int soc_sensor_stop(void) {
    uint8_t *pl = (uint8_t *)g.payload.va;
    if (!pl) return -1;
    memset(pl, 0, 28U);
    *(uint32_t *)(pl + 4) = 1002U;
    *(uint32_t *)(pl + 8) = 11U;
    int rc = p_send_struct(28U);
    return (rc == 0 && *(uint32_t *)(pl + 0x0c) == 0U) ? 0 : -1;
}

/* ------------------------------------------------------------- TA helpers */

static int soc_ta_cancel(void) {
    uint8_t *pl = (uint8_t *)g.payload.va;
    if (!pl) return -1;
    memset(pl, 0, 28U);
    *(uint32_t *)(pl + 4) = 1000U;
    *(uint32_t *)(pl + 8) = 8U;
    int rc = p_send_struct(28U);
    uint32_t st = *(uint32_t *)(pl + 0x0c);
    p_log_kv("WBDI: cmd(1000,8 cancel) rc=", rc, ((uint64_t)st << 32) | st);
    return (rc == 0 && st == 0U) ? 0 : -1;
}

/* Run one ALGO enroll on the image just captured.  Returns send rc and fills
 * the TA status / remaining / finger id from the 48-byte response. */
static int soc_algo_enroll(uint32_t *status, uint32_t *remaining, uint32_t *fid) {
    uint8_t *pl = (uint8_t *)g.payload.va;
    memset(pl, 0, 48U);
    *(uint32_t *)(pl + 4) = 1001U;
    *(uint32_t *)(pl + 8) = 1U;
    int rc = p_send_struct(48U);
    *status = *(uint32_t *)(pl + 0x0c);
    if (remaining) *remaining = *(uint16_t *)(pl + 0x28);
    if (fid) *fid = *(uint32_t *)(pl + 0x20);
    return rc;
}

/* Run one ALGO authenticate on the captured image.  The request mirrors
 * FingerprintCore::onAuthDownEvt/SZAlgo::authImage (authType=1, mode 2 was
 * used for the capture). */
static int soc_algo_auth(uint32_t retry, uint32_t *status, uint32_t *a1c,
                         uint32_t *a28, uint32_t *a30, uint64_t *a2c) {
    uint8_t *pl = (uint8_t *)g.payload.va;
    memset(pl, 0, 160U);
    *(uint32_t *)(pl + 4) = 1001U;
    *(uint32_t *)(pl + 8) = 2U;
    *(uint32_t *)(pl + 0x1c) = retry;
    *(uint32_t *)(pl + 0x24) = 1U;      /* authType = 1 (HAL default) */
    *(uint8_t *)(pl + 0x3c) = 0U;
    *(uint32_t *)(pl + 0x55) = 0x02000000U;
    *(int32_t *)(pl + 0x90) = -1000;
    *(int32_t *)(pl + 0x94) = -1000;
    int rc = p_send_struct(160U);
    *status = *(uint32_t *)(pl + 0x0c);
    if (a1c) *a1c = *(uint32_t *)(pl + 0x1c);
    if (a28) *a28 = *(uint32_t *)(pl + 0x28);
    if (a30) *a30 = *(uint32_t *)(pl + 0x30);
    if (a2c) memcpy(a2c, pl + 0x2c, 8U);
    return rc;
}

static int soc_auth_arm(SOC_DEV_EXT *ext) {
    uint8_t *pl = (uint8_t *)g.payload.va;
    memset(pl, 0, 48U);
    *(uint32_t *)(pl + 4) = 1000U;
    *(uint32_t *)(pl + 8) = 1U;
    *(uint32_t *)(pl + 0x1c) = ext->group;
    memcpy(pl + 0x20, &(uint64_t){ SOC_AUTH_OP_ID }, 8U);
    int rc = p_send_struct(48U);
    uint32_t st = *(uint32_t *)(pl + 0x0c);
    p_log_kv("WBDI: AUTH arm rc=", rc, ((uint64_t)st << 32) | st);
    return (rc == 0 && st == 0U) ? 0 : -1;
}

static void soc_auth_end(uint32_t status, uint32_t a30, uint32_t retry) {
    uint8_t *pl = (uint8_t *)g.payload.va;
    memset(pl, 0, 48U);
    *(uint32_t *)(pl + 4) = 1000U;
    *(uint32_t *)(pl + 8) = 17U;
    *(uint32_t *)(pl + 0x1c) = status;
    *(uint32_t *)(pl + 0x20) = a30;
    *(uint32_t *)(pl + 0x24) = retry;
    int rc = p_send_struct(48U);
    uint32_t st = *(uint32_t *)(pl + 0x0c);
    p_log_kv("WBDI: authEnd status/rc=", status, ((uint64_t)st << 32) | (uint32_t)rc);
}

static void soc_auth_finish(uint32_t status, uint32_t a30, uint32_t retry) {
    soc_auth_end(status, a30, retry);
    (void)soc_sensor_stop();
    soc_sensor_sleep();
}

/* ------------------------------------------------------------ capture */

static VOID soc_cancel_irp(PDEVICE_OBJECT dev, PIRP irp) {
    SOC_DEV_EXT *ext = (SOC_DEV_EXT *)dev->DeviceExtension;
    __atomic_store_n(&ext->cancel_flag, 1, __ATOMIC_RELEASE);
    IoReleaseCancelSpinLock(irp->CancelIrql);
}

static void soc_cancel_capture(SOC_DEV_EXT *ext) {
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ext->state_lock);
    __atomic_store_n(&ext->cancel_flag, 1, __ATOMIC_RELEASE);
    KeReleaseSpinLock(&ext->state_lock, irql);
    while (__atomic_load_n(&ext->capture_in_flight, __ATOMIC_ACQUIRE) != 0)
        KeWaitForSingleObject(&ext->capture_exit, Executive, KernelMode, FALSE, NULL);
    ext->capture_owner = NULL;
    ext->has_capture = FALSE;
    memset(&ext->last_token, 0, sizeof(ext->last_token));
}

static int soc_discard_enrollment(SOC_DEV_EXT *ext) {
    if (__atomic_load_n(&ext->capture_in_flight, __ATOMIC_ACQUIRE) != 0)
        soc_cancel_capture(ext);
    int rc = 0;
    if (ext->enroll_active) rc = soc_ta_cancel();
    ext->enroll_active = FALSE;
    ext->enroll_complete = FALSE;
    ext->enroll_owner = NULL;
    ext->has_capture = FALSE;
    memset(&ext->last_token, 0, sizeof(ext->last_token));
    return rc;
}

static BOOLEAN soc_cancelled(SOC_DEV_EXT *ext, PIRP irp) {
    return __atomic_load_n(&ext->cancel_flag, __ATOMIC_ACQUIRE) != 0 || irp->Cancel;
}

/* Wait for the overlay's TRIGGER, polling every 20 ms so IRP cancellation and
 * the 25 s deadline still work.  Returns 1 on trigger (state -> CAPTURING),
 * -7 if the IRP was cancelled, -2 on timeout.  The white FOD light is already
 * on: the overlay waited 60 ms after finger-down before sending TRIGGER. */
static int soc_fod_wait_trigger(SOC_DEV_EXT *ext, PIRP irp, uint32_t purpose, uint64_t deadline) {
    for (;;) {
        if (soc_cancelled(ext, irp)) return -7;
        if (deadline != 0ULL && soc_now_ms() >= deadline) return -2;
        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&g_fod_lock);
        if (g_fod_trigger) {
            g_fod_trigger = 0;
            g_fod_state.seq++;
            g_fod_state.armed = 1U;
            g_fod_state.purpose = purpose;
            g_fod_state.feedback = GOODIX_FOD_FB_CAPTURING;
            KeReleaseSpinLock(&g_fod_lock, irql);
            return 1;
        }
        KeReleaseSpinLock(&g_fod_lock, irql);
        ws_sleep_ms(SOC_FOD_TRIGGER_POLL_MS);
    }
}

/* Build the 104-byte vendor capture BIR inside WS_WINBIO_CAPTURE_DATA. */
static void soc_fill_bir(PVOID buf, ULONG needed, uint8_t purpose, uint8_t flags,
                         BFP_CAPTURE_TOKEN *token) {
    WS_WINBIO_CAPTURE_DATA *out = (WS_WINBIO_CAPTURE_DATA *)buf;
    memset(out, 0, needed);
    out->PayloadSize = needed;
    out->WinBioHresult = WS_S_OK;
    out->SensorStatus = WINBIO_SENSOR_ACCEPT;
    out->CaptureDataSize = (uint32_t)sizeof(BFP_CAPTURE_BIR);
    BFP_CAPTURE_BIR *cb = (BFP_CAPTURE_BIR *)out->CaptureDataBytes;
    cb->Bir.HeaderBlock.Offset = (uint32_t)offsetof(BFP_CAPTURE_BIR, Header);
    cb->Bir.HeaderBlock.Size = (uint32_t)sizeof(WS_WINBIO_BIR_HEADER);
    cb->Bir.StandardDataBlock.Offset = (uint32_t)offsetof(BFP_CAPTURE_BIR, Token);
    cb->Bir.StandardDataBlock.Size = (uint32_t)sizeof(BFP_CAPTURE_TOKEN);
    cb->Header.ValidFields = WINBIO_BIR_FIELD_BIOMETRIC_TYPE |
        WINBIO_BIR_FIELD_BIOMETRIC_SUBTYPE | WINBIO_BIR_FIELD_CBEFF_HEADER_VERSION |
        WINBIO_BIR_FIELD_PATRON_HEADER_VERSION | WINBIO_BIR_FIELD_BIOMETRIC_PURPOSE |
        WINBIO_BIR_FIELD_QUALITY;
    cb->Header.HeaderVersion = 0x11;
    cb->Header.PatronHeaderVersion = 0x11;
    cb->Header.DataFlags = flags;
    cb->Header.Type = WINBIO_TYPE_FINGERPRINT;
    cb->Header.Subtype = WINBIO_SUBTYPE_NO_INFORMATION;
    cb->Header.Purpose = purpose;
    cb->Header.DataQuality = 100;
    cb->Header.BiometricDataFormat.Owner = 0;
    cb->Header.BiometricDataFormat.Type = 0;
    cb->Token = *token;
    cb->Token.Purpose = purpose;
}

static void soc_make_token(SOC_DEV_EXT *ext, uint8_t purpose, BFP_CAPTURE_TOKEN *tok) {
    memset(tok, 0, sizeof(*tok));
    tok->PayloadSize = (uint32_t)sizeof(*tok);
    tok->Purpose = purpose;
    tok->Nonce = kBfpCaptureFormat;
    ext->nonce_seq++;
    tok->Nonce.Data1 ^= ext->nonce_seq;
    tok->Nonce.Data2 ^= (uint16_t)(ext->last_cap_tick & 0xFFFFULL);
}

/* Capture worker.  It owns the IRP until it clears the cancel routine and
 * completes the request.  Enroll captures loop until the TA accepts a sample;
 * auth captures loop until a match, a definitive NOT_MATCH, lockout or timeout. */
static VOID soc_capture_worker(PVOID Context) {
    PIRP irp = (PIRP)Context;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    SOC_DEV_EXT *ext = (SOC_DEV_EXT *)sp->DeviceObject->DeviceExtension;
    ULONG in_len = sp->Parameters.DeviceIoControl.InputBufferLength;
    PVOID buf = irp->AssociatedIrp.SystemBuffer;
    ULONG needed = (ULONG)(offsetof(WS_WINBIO_CAPTURE_DATA, CaptureDataBytes) + sizeof(BFP_CAPTURE_BIR));
    uint8_t purpose = ext->enroll_active ? WINBIO_PURPOSE_ENROLL : WINBIO_PURPOSE_IDENTIFY;
    uint8_t flags = WINBIO_DATA_FLAG_RAW;
    BOOLEAN is_enroll = ext->enroll_active;
    int result = -2; /* timeout / bad capture */
    uint32_t result_fid = 0, result_group = 0, result_status = 0, result_rem = 0;
    uint32_t res_a30 = 0;
    uint64_t deadline;

    if (in_len >= sizeof(WS_WINBIO_CAPTURE_PARAMETERS) && buf) {
        WS_WINBIO_CAPTURE_PARAMETERS *cp = (WS_WINBIO_CAPTURE_PARAMETERS *)buf;
        if (cp->PayloadSize >= sizeof(*cp) && cp->PayloadSize <= in_len) {
            purpose = cp->Purpose;
            flags = cp->Flags;
        }
    }

    p_log_kv("WBDI: CAPTURE start enroll=", is_enroll ? 1 : 0, purpose);
    p_log_kv("WBDI: CAPTURE flags=", flags, 0);
    if ((purpose & (WINBIO_PURPOSE_ENROLL | WINBIO_PURPOSE_ENROLL_FOR_VERIFICATION |
                    WINBIO_PURPOSE_ENROLL_FOR_IDENTIFICATION)) != 0U && !is_enroll)
        p_log("WBDI: CAPTURE purpose has ENROLL bits but enroll_active=0\r\n");
    deadline = soc_now_ms() + SOC_CAPTURE_TIMEOUT_MS;

    if (is_enroll) {
        uint32_t last_st = 0, last_rem = 0;
        soc_fod_arm(purpose, 0, ext->last_enroll_rem);
        for (;;) {
            int wt = soc_fod_wait_trigger(ext, irp, purpose, deadline);
            if (wt != 1) { result = wt; break; }
            if (soc_sensor_wake() == 0) {
                BOOLEAN accepted = FALSE;
                BOOLEAN fatal = FALSE;
                (void)soc_sensor_set_expo();
                for (uint32_t eretry = 0U; eretry < 2U; eretry++) {
                    if (eretry > 0U && __atomic_load_n(&g_fod_down, __ATOMIC_ACQUIRE) == 0) break;
                    if (soc_cancelled(ext, irp) || soc_now_ms() >= deadline) break;
                    if (soc_sensor_capture(1U, eretry) != 0) break;
                    uint32_t ast = 0, rem = 0, fid = 0;
                    int arc = soc_algo_enroll(&ast, &rem, &fid);
                    last_st = ast; last_rem = rem;
                    result_status = ast;
                    p_log_kv("WBDI: enroll try status/rem=", ast, ((uint64_t)fid << 32) | rem);
                    if (ast == 0x490U) {
                        p_log("WBDI: enroll session asked for cancel (0x490); restarting\r\n");
                        (void)p_enroll_restart(ext->group);
                        break;
                    } else if (arc == 0 && ast == 0U) {
                        result = 0;
                        result_fid = fid;
                        result_group = ext->group;
                        result_rem = rem;
                        p_log_kv("WBDI: enroll sample accepted fid/rem=", fid, rem);
                        accepted = TRUE;
                        break;
                    } else if (ast == 1007U) {
                        p_log("WBDI: enroll failed: finger group full (1007)\r\n");
                        result = -4;
                        fatal = TRUE;
                        break;
                    } else if (ast != 1011U && ast != 1013U && ast != 1014U && ast != 1137U) {
                        break;
                    }
                }
                soc_sensor_sleep();
                if (accepted || fatal) break;
            }
            soc_fod_arm(purpose, (int32_t)last_st, last_rem);
        }
    } else if (ext->finger_count == 0U) {
        /* No enrolled template: Windows Hello sends an IDENTIFY capture just to
         * probe the sensor.  The old blind loop discovered "no template" from
         * the TA's 1004 on its first (blind) image; waiting for a finger here
         * would stall Windows Hello Set up for 25 s. */
        p_log("WBDI: AUTH no enrolled template (finger_count=0) -> NOT_MATCH\r\n");
        result = 1;
        result_status = 1004U;
        result_fid = 0;
        result_group = ext->group;
    } else {
        int arm = soc_auth_arm(ext);
        uint32_t retry = 0, last_st = 0;
        if (arm != 0) {
            result = -5;
        } else {
            soc_fod_arm(purpose, 0, 0);
            for (;;) {
                int wt = soc_fod_wait_trigger(ext, irp, purpose, 0ULL);
                if (wt != 1) { result = wt; break; }
                uint64_t attempt_dl = soc_now_ms() + 10000ULL;
                if (soc_sensor_wake() == 0) {
                    BOOLEAN done = FALSE;
                    (void)soc_sensor_set_expo();
                    for (uint32_t aretry = 0U; aretry < 2U; aretry++) {
                        if (aretry > 0U && __atomic_load_n(&g_fod_down, __ATOMIC_ACQUIRE) == 0) break;
                        if (soc_cancelled(ext, irp) || soc_now_ms() >= attempt_dl) break;
                        if (soc_sensor_capture(2U, retry) != 0) break;
                        uint32_t ast = 0, a1c = 0, a28 = 0, a30 = 0;
                        uint64_t a2c = 0;
                        int arc = soc_algo_auth(retry, &ast, &a1c, &a28, &a30, &a2c);
                        last_st = ast;
                        result_status = ast;
                        res_a30 = a30;
                        p_log_kv("WBDI: auth try status/retry=", ast, retry);
                        if (arc == 0 && ast == 0U) {
                            p_log_kv("WBDI: AUTH MATCH fid/group=", a30,
                                     (uint64_t)(uint32_t)(a2c & 0xFFFFFFFFULL));
                            /* postAuthenticate {1000,12} */
                            {
                                uint8_t *pl = (uint8_t *)g.payload.va;
                                memset(pl, 0, 48U);
                                *(uint32_t *)(pl + 4) = 1000U;
                                *(uint32_t *)(pl + 8) = 12U;
                                *(uint32_t *)(pl + 0x1c) = a1c;
                                *(uint32_t *)(pl + 0x20) = a28;
                                memcpy(pl + 0x24, &a2c, 8U);
                                int pc = p_send_struct(48U);
                                p_log_kv("WBDI: postAuthenticate rc=", pc,
                                         ((uint64_t)*(uint32_t *)(pl + 0x0c) << 32) | *(uint32_t *)(pl + 0x0c));
                            }
                            soc_auth_finish(0U, a30, retry);
                            p_state_flush_all("after_auth");
                            result = 0;
                            result_fid = a30;
                            result_group = (uint32_t)(a2c & 0xFFFFFFFFULL);
                            result_status = 0;
                            done = TRUE;
                            break;
                        }
                        if (arc == 0 && (ast == 1008U || ast == 1004U)) {
                            if (ast == 1004U)
                                p_log("WBDI: AUTH no enrolled template (1004 BAD_PARAMS) -> NOT_MATCH\r\n");
                            else
                                p_log_kv("WBDI: AUTH NOT_MATCH fid/status=", a30, ast);
                            soc_auth_finish(ast, a30, retry);
                            result = 1;
                            result_fid = 0;
                            result_group = ext->group;
                            result_status = ast;
                            done = TRUE;
                            break;
                        }
                        if (ast == 0x493U || ast == 0x494U) {
                            p_log_kv("WBDI: AUTH lockout status=", ast, 0);
                            soc_auth_finish(ast, a30, retry);
                            result = -6;
                            result_status = ast;
                            done = TRUE;
                            break;
                        }
                        retry++;
                        if (ast != 1011U && ast != 1013U && ast != 1014U && ast != 1137U) break;
                    }
                    if (!done) soc_sensor_sleep();
                    if (done) break;
                }
                if (retry >= 200U) { result = -2; break; }
                soc_fod_arm(purpose, (int32_t)last_st, 0);
            }
            if (arm == 0 && result != 0 && result != 1 && result != -6)
                soc_auth_finish(last_st ? last_st : 1004U, res_a30, retry);
        }
        p_log_kv("WBDI: AUTH result=", result, result_status);
    }

    /* Detach the cancel routine and decide whether the IRP was cancelled. */
    {
        KIRQL cancel_irql;
        BFP_CAPTURE_TOKEN tok;
        BOOLEAN capture_ok = FALSE;
        memset(&tok, 0, sizeof(tok));
        IoAcquireCancelSpinLock(&cancel_irql);
        __atomic_exchange_n(&irp->CancelRoutine, NULL, __ATOMIC_SEQ_CST);
        BOOLEAN cancelled = irp->Cancel;
        IoReleaseCancelSpinLock(cancel_irql);
        if (cancelled) result = -7;

        KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ext->state_lock);
        if (result == -7) {
            ext->has_capture = FALSE;
            memset(&ext->last_token, 0, sizeof(ext->last_token));
        } else if (result == 0 || result == 1) {
            ext->last_cap_tick = KeQueryPerformanceCounter(NULL).QuadPart;
            soc_make_token(ext, purpose, &tok);
            ext->last_token = tok;
            ext->has_capture = TRUE;
            capture_ok = TRUE;
            ext->capture_was_auth = !is_enroll;
            if (is_enroll) {
                ext->last_enroll_rem = (result == 0) ? result_rem : 0;
                ext->last_enroll_fid = result_fid;
                ext->last_enroll_group = result_group;
                ext->last_enroll_status = result_status;
                ext->last_reject_detail = result_status ? (uint32_t)WINBIO_FP_POOR_QUALITY : 0;
            } else {
                ext->last_match_fid = result_fid;
                ext->last_match_group = result_group;
                ext->last_match_status = result_status;
                ext->last_match_success = (result == 0);
            }
        } else {
            ext->has_capture = FALSE;
            memset(&ext->last_token, 0, sizeof(ext->last_token));
            if (is_enroll) { ext->last_enroll_status = result_status; }
            else { ext->last_match_success = FALSE; ext->last_match_status = result_status; }
        }
        __atomic_store_n(&ext->capture_in_flight, 0, __ATOMIC_RELEASE);
        KeSetEvent(&ext->capture_exit, IO_NO_INCREMENT, FALSE);
        KeReleaseSpinLock(&ext->state_lock, irql);

        {
            uint32_t fb;
            if (result == -7) {
                fb = GOODIX_FOD_FB_IDLE;
            } else if (result == 0) {
                fb = is_enroll
                    ? ((result_rem == 0U) ? GOODIX_FOD_FB_ENROLL_DONE : GOODIX_FOD_FB_OK)
                    : GOODIX_FOD_FB_MATCHED;
            } else if (result == 1) {
                fb = GOODIX_FOD_FB_NO_MATCH;
            } else {
                fb = GOODIX_FOD_FB_RETRY;
            }
            soc_fod_publish(0, purpose, fb, (int32_t)result_status,
                            is_enroll ? result_rem : 0U, result_fid);
        }

        WS_WINBIO_CAPTURE_DATA *out = (WS_WINBIO_CAPTURE_DATA *)buf;
        memset(out, 0, needed);
        out->PayloadSize = needed;
        if (capture_ok) {
            soc_fill_bir(buf, needed, purpose, flags, &tok);
        } else {
            BOOLEAN silent_cancel = (result == -7) || (result == -2 && result_status == 0U);
            out->WinBioHresult = silent_cancel ? WS_WINBIO_E_CANCELED : WS_WINBIO_E_BAD_CAPTURE;
            out->SensorStatus = silent_cancel ? WINBIO_SENSOR_READY : WINBIO_SENSOR_REJECT;
            out->RejectDetail = WINBIO_FP_POOR_QUALITY;
        }
        soc_complete_irp(irp, cancelled ? STATUS_CANCELLED : STATUS_SUCCESS,
                         cancelled ? 0 : needed);
    }
}

/* ------------------------------------------------------------- WBDI IOCTLs */

static NTSTATUS soc_start_capture(SOC_DEV_EXT *ext, PIRP irp) {
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&ext->state_lock);
    if (!ext->started || __atomic_load_n(&ext->removing, __ATOMIC_ACQUIRE)) {
        KeReleaseSpinLock(&ext->state_lock, irql);
        return soc_ioctl_result(irp, STATUS_NO_SUCH_DEVICE, 0);
    }
    if (__atomic_load_n(&ext->capture_in_flight, __ATOMIC_ACQUIRE)) {
        KeReleaseSpinLock(&ext->state_lock, irql);
        return STATUS_DEVICE_BUSY;
    }
    ext->capture_owner = IoGetCurrentIrpStackLocation(irp)->FileObject;
    ext->has_capture = FALSE;
    memset(&ext->last_token, 0, sizeof(ext->last_token));
    ext->last_match_success = FALSE;
    __atomic_store_n(&ext->cancel_flag, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&ext->capture_in_flight, 1, __ATOMIC_RELEASE);
    KeReleaseSpinLock(&ext->state_lock, irql);

    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    IoAcquireCancelSpinLock(&irql);
    if (irp->Cancel) {
        IoReleaseCancelSpinLock(irql);
        __atomic_store_n(&ext->capture_in_flight, 0, __ATOMIC_RELEASE);
        KeSetEvent(&ext->capture_exit, IO_NO_INCREMENT, FALSE);
        soc_fod_publish(0, 0, GOODIX_FOD_FB_IDLE, 0, 0, 0);
        return soc_ioctl_result(irp, STATUS_CANCELLED, 0);
    }
    __atomic_exchange_n(&irp->CancelRoutine, (PVOID)soc_cancel_irp, __ATOMIC_SEQ_CST);
    sp->Control |= SL_PENDING_RETURNED;
    IoReleaseCancelSpinLock(irql);

    HANDLE thread = NULL;
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS st = IoCreateSystemThread(ext->fdo, &thread, SYNCHRONIZE, &oa, NULL, NULL,
                                       soc_capture_worker, irp);
    if (NT_SUCCESS(st)) {
        ZwClose(thread);
        return STATUS_PENDING;
    }
    IoAcquireCancelSpinLock(&irql);
    __atomic_exchange_n(&irp->CancelRoutine, NULL, __ATOMIC_SEQ_CST);
    IoReleaseCancelSpinLock(irql);
    __atomic_store_n(&ext->capture_in_flight, 0, __ATOMIC_RELEASE);
    KeSetEvent(&ext->capture_exit, IO_NO_INCREMENT, FALSE);
    soc_fod_publish(0, 0, GOODIX_FOD_FB_IDLE, 0, 0, 0);
    return soc_ioctl_result(irp, st, 0);
}

/* BIO {1000,7} enumerate: +0x1c=count, +0x20+4*i=gid[], +0x48+4*i=fid[]. */
static int soc_ta_enumerate(BFP_ENUMERATE_OUT *out) {
    uint8_t *pl = (uint8_t *)g.payload.va;
    int rc = p_cmd(1000U, 7U, 112U, 0U, FALSE, NULL, "WBDI: cmd(1000,7 enumerate) rc=");
    uint32_t st = *(uint32_t *)(pl + 0x0c);
    out->GfError = st;
    if (rc != 0 || st != 0U) return -1;
    uint32_t count = *(uint32_t *)(pl + 0x1c);
    if (count > BFP_MAX_ENUM_FINGERS) {
        p_log_kv("WBDI: enumerate count out of range=", count, 0);
        return -1;
    }
    out->Count = count;
    if (count != 0U) {
        memcpy(out->Gids, pl + 0x20, count * sizeof(uint32_t));
        memcpy(out->Fids, pl + 0x48, count * sizeof(uint32_t));
    }
    return 0;
}

static NTSTATUS soc_dispatch_ioctl_inner(SOC_DEV_EXT *ext, PIRP irp) {
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
    ULONG in_len = sp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG out_len = sp->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID buf = irp->AssociatedIrp.SystemBuffer;

    switch (code) {
    case IOCTL_BIOMETRIC_GET_ATTRIBUTES: {
        if (out_len < sizeof(uint32_t)) return soc_ioctl_result(irp, STATUS_BUFFER_TOO_SMALL, 0);
        uint32_t needed = (uint32_t)sizeof(WS_WINBIO_SENSOR_ATTRIBUTES);
        if (out_len < needed) {
            memcpy(buf, &needed, sizeof(needed));
            return soc_ioctl_result(irp, STATUS_SUCCESS, sizeof(needed));
        }
        WS_WINBIO_SENSOR_ATTRIBUTES *a = (WS_WINBIO_SENSOR_ATTRIBUTES *)buf;
        memset(a, 0, sizeof(*a));
        a->PayloadSize = needed;
        a->WinBioHresult = WS_S_OK;
        a->WinBioVersion.MajorVersion = 1;
        a->WinBioVersion.MinorVersion = 0;
        a->SensorType = WINBIO_TYPE_FINGERPRINT;
        a->SensorSubType = 2; /* WINBIO_FP_SENSOR_SUBTYPE_TOUCH */
        a->Capabilities = WINBIO_CAPABILITY_SENSOR | WINBIO_CAPABILITY_PROCESSING;
        soc_copy_ascii_utf16(a->ManufacturerName, WINBIO_MAX_STRING_LEN, "Xiaomi / Goodix");
        soc_copy_ascii_utf16(a->ModelName, WINBIO_MAX_STRING_LEN, "gfsocrates FOD (Redmi K60 Pro)");
        soc_copy_ascii_utf16(a->SerialNumber, WINBIO_MAX_STRING_LEN, "SOCRATES-FOD-001");
        a->FirmwareVersion.MajorVersion = 1;
        a->FirmwareVersion.MinorVersion = 0;
        a->SupportedFormatEntries = 1;
        a->SupportedFormat[0].Owner = 0;
        a->SupportedFormat[0].Type = 0;
        return soc_ioctl_result(irp, STATUS_SUCCESS, needed);
    }

    case IOCTL_BIOMETRIC_RESET: {
        if (out_len < sizeof(uint32_t)) return soc_ioctl_result(irp, STATUS_BUFFER_TOO_SMALL, 0);
        WS_WINBIO_BLANK_PAYLOAD *reply = (WS_WINBIO_BLANK_PAYLOAD *)buf;
        if (out_len < sizeof(*reply)) {
            uint32_t needed = (uint32_t)sizeof(*reply);
            memcpy(buf, &needed, sizeof(needed));
            return soc_ioctl_result(irp, STATUS_SUCCESS, sizeof(needed));
        }
        soc_cancel_capture(ext);
        (void)soc_discard_enrollment(ext);
        ext->last_match_success = FALSE;
        reply->PayloadSize = (uint32_t)sizeof(*reply);
        reply->WinBioHresult = ext->started ? WS_S_OK : WS_WINBIO_E_DEVICE_FAILURE;
        return soc_ioctl_result(irp, STATUS_SUCCESS, sizeof(*reply));
    }

    case IOCTL_BIOMETRIC_CALIBRATE: {
        if (out_len < sizeof(uint32_t)) return soc_ioctl_result(irp, STATUS_BUFFER_TOO_SMALL, 0);
        uint32_t needed = (uint32_t)sizeof(WS_WINBIO_CALIBRATION_INFO);
        if (out_len < needed) {
            memcpy(buf, &needed, sizeof(needed));
            return soc_ioctl_result(irp, STATUS_SUCCESS, sizeof(needed));
        }
        WS_WINBIO_CALIBRATION_INFO *c = (WS_WINBIO_CALIBRATION_INFO *)buf;
        memset(c, 0, sizeof(*c));
        c->PayloadSize = needed;
        c->WinBioHresult = WS_S_OK;
        return soc_ioctl_result(irp, STATUS_SUCCESS, needed);
    }

    case IOCTL_BIOMETRIC_GET_SENSOR_STATUS: {
        if (out_len < sizeof(uint32_t)) return soc_ioctl_result(irp, STATUS_BUFFER_TOO_SMALL, 0);
        uint32_t needed = (uint32_t)sizeof(WS_WINBIO_DIAGNOSTICS);
        if (out_len < needed) {
            memcpy(buf, &needed, sizeof(needed));
            return soc_ioctl_result(irp, STATUS_SUCCESS, sizeof(needed));
        }
        WS_WINBIO_DIAGNOSTICS *d = (WS_WINBIO_DIAGNOSTICS *)buf;
        memset(d, 0, sizeof(*d));
        d->PayloadSize = needed;
        d->WinBioHresult = WS_S_OK;
        d->SensorStatus = ext->started ? WINBIO_SENSOR_READY : WINBIO_SENSOR_FAILURE;
        return soc_ioctl_result(irp, STATUS_SUCCESS, needed);
    }

    case IOCTL_BIOMETRIC_CAPTURE_DATA: {
        ULONG needed = (ULONG)(offsetof(WS_WINBIO_CAPTURE_DATA, CaptureDataBytes) +
                               sizeof(BFP_CAPTURE_BIR));
        if (out_len < sizeof(uint32_t)) return soc_ioctl_result(irp, STATUS_BUFFER_TOO_SMALL, 0);
        if (out_len < needed) {
            uint32_t n = (uint32_t)needed;
            memcpy(buf, &n, sizeof(n));
            return soc_ioctl_result(irp, STATUS_SUCCESS, sizeof(n));
        }
        if (__atomic_load_n(&ext->capture_in_flight, __ATOMIC_ACQUIRE) != 0) {
            WS_WINBIO_CAPTURE_DATA *busy = (WS_WINBIO_CAPTURE_DATA *)buf;
            memset(busy, 0, needed);
            busy->PayloadSize = (uint32_t)needed;
            busy->WinBioHresult = WS_WINBIO_E_DATA_COLLECTION_IN_PROGRESS;
            busy->SensorStatus = WINBIO_SENSOR_BUSY;
            return soc_ioctl_result(irp, STATUS_SUCCESS, needed);
        }
        return soc_start_capture(ext, irp);
    }

    case IOCTL_BFP_GET_SENSOR_INFO: {
        if (out_len < sizeof(BFP_SENSOR_INFO)) return soc_ioctl_result(irp, STATUS_BUFFER_TOO_SMALL, 0);
        BFP_SENSOR_INFO *si = (BFP_SENSOR_INFO *)buf;
        memset(si, 0, sizeof(*si));
        si->PayloadSize = (uint32_t)sizeof(*si);
        si->Width = 80;
        si->Height = 208;
        si->MaxEnrollments = SOC_MAX_FINGERS;
        return soc_ioctl_result(irp, STATUS_SUCCESS, sizeof(*si));
    }

    case IOCTL_BFP_BEGIN_ENROLL: {
        if (__atomic_load_n(&ext->capture_in_flight, __ATOMIC_ACQUIRE) != 0)
            soc_cancel_capture(ext);
        if (ext->enroll_active) (void)soc_discard_enrollment(ext);
        if (ext->enroll_complete) {
            ext->enroll_complete = FALSE;
            ext->enroll_active = FALSE;
            ext->enroll_owner = NULL;
        }
        memset(&ext->last_token, 0, sizeof(ext->last_token));
        ext->has_capture = FALSE;
        int rc = p_enroll_restart(ext->group);
        p_log_kv("WBDI: BEGIN_ENROLL rc=", rc, ext->group);
        if (rc != 0) return soc_ioctl_result(irp, STATUS_UNSUCCESSFUL, 0);
        ext->enroll_active = TRUE;
        ext->enroll_complete = FALSE;
        ext->enroll_owner = sp->FileObject;
        ext->last_enroll_rem = BFP_ENROLL_SAMPLES;
        ext->last_enroll_fid = 0;
        ext->last_enroll_group = ext->group;
        ext->last_enroll_status = 0;
        ext->last_reject_detail = 0;
        return soc_ioctl_result(irp, STATUS_SUCCESS, 0);
    }

    case IOCTL_BFP_ENUMERATE: {
        if (out_len < sizeof(BFP_ENUMERATE_OUT))
            return soc_ioctl_result(irp, STATUS_BUFFER_TOO_SMALL, 0);
        if (__atomic_load_n(&ext->capture_in_flight, __ATOMIC_ACQUIRE) != 0 || ext->enroll_active)
            return soc_ioctl_result(irp, STATUS_DEVICE_BUSY, 0);
        BFP_ENUMERATE_OUT *out = (BFP_ENUMERATE_OUT *)buf;
        memset(out, 0, sizeof(*out));
        out->PayloadSize = (uint32_t)sizeof(*out);
        out->WinBioHresult = WS_WINBIO_E_DEVICE_FAILURE;
        int rc = soc_ta_enumerate(out);
        if (rc == 0) {
            ext->finger_count = out->Count;
            out->WinBioHresult = WS_S_OK;
        }
        p_log_kv("WBDI: ENUMERATE count/hr=", out->Count, out->WinBioHresult);
        return soc_ioctl_result(irp, STATUS_SUCCESS, sizeof(*out));
    }

    case IOCTL_BFP_REMOVE_FINGER: {
        if (in_len < sizeof(BFP_REMOVE_FINGER_IN) || out_len < sizeof(BFP_REMOVE_FINGER_OUT))
            return soc_ioctl_result(irp, STATUS_BUFFER_TOO_SMALL, 0);
        if (__atomic_load_n(&ext->capture_in_flight, __ATOMIC_ACQUIRE) != 0 || ext->enroll_active)
            return soc_ioctl_result(irp, STATUS_DEVICE_BUSY, 0);
        BFP_REMOVE_FINGER_IN *in = (BFP_REMOVE_FINGER_IN *)buf;
        if (in->PayloadSize != sizeof(BFP_REMOVE_FINGER_IN) || in->FingerId == 0U)
            return soc_ioctl_result(irp, STATUS_INVALID_PARAMETER, 0);
        uint32_t gid = in->GroupId;
        uint32_t fid = in->FingerId;
        BFP_REMOVE_FINGER_OUT *out = (BFP_REMOVE_FINGER_OUT *)buf;
        memset(out, 0, sizeof(*out));
        out->PayloadSize = (uint32_t)sizeof(*out);
        out->WinBioHresult = WS_WINBIO_E_DEVICE_FAILURE;
        uint8_t *pl = (uint8_t *)g.payload.va;
        memset(pl, 0, 120U);
        *(uint32_t *)(pl + 4) = 1000U;
        *(uint32_t *)(pl + 8) = 6U;
        *(uint32_t *)(pl + 0x1c) = gid;
        *(uint32_t *)(pl + 0x20) = fid;
        int rc = p_send_struct(120U);
        uint32_t st = *(uint32_t *)(pl + 0x0c);
        out->GfError = st;
        p_log_kv("WBDI: REMOVE gid/fid=", gid, fid);
        p_log_kv("WBDI: REMOVE rc=", rc, ((uint64_t)st << 32) | st);
        if (rc == 0 && st == 0U) {
            if (ext->finger_count != 0U) ext->finger_count--;
            out->WinBioHresult = WS_S_OK;
            p_state_flush_all("after_remove");
        }
        return soc_ioctl_result(irp, STATUS_SUCCESS, sizeof(*out));
    }

    case IOCTL_BFP_UPDATE_ENROLL: {
        if (out_len < sizeof(BFP_ENROLL_STATUS))
            return soc_ioctl_result(irp, STATUS_BUFFER_TOO_SMALL, 0);
        BFP_ENROLL_STATUS *st = (BFP_ENROLL_STATUS *)buf;
        memset(st, 0, sizeof(*st));
        st->PayloadSize = (uint32_t)sizeof(*st);
        st->WinBioHresult = WS_WINBIO_E_INVALID_DEVICE_STATE;
        int valid = ext->enroll_active && !ext->enroll_complete &&
                    ext->enroll_owner == sp->FileObject && ext->has_capture &&
                    ext->capture_owner == sp->FileObject &&
                    __atomic_load_n(&ext->capture_in_flight, __ATOMIC_ACQUIRE) == 0;
        if (valid) {
            st->Remaining = ext->last_enroll_rem;
            st->TemplateId = ext->last_enroll_fid;
            st->FingerId = ext->last_enroll_fid;
            st->RejectDetail = ext->last_reject_detail;
            if (ext->last_enroll_rem == 0U) {
                ext->enroll_complete = TRUE;
                st->WinBioHresult = WS_S_OK;
            } else {
                st->WinBioHresult = WS_WINBIO_I_MORE_DATA;
            }
            ext->has_capture = FALSE;
            memset(&ext->last_token, 0, sizeof(ext->last_token));
        }
        p_log_kv("WBDI: UPDATE_ENROLL hr/rem=", st->WinBioHresult, st->Remaining);
        return soc_ioctl_result(irp, STATUS_SUCCESS, sizeof(*st));
    }

    case IOCTL_BFP_COMMIT_ENROLL: {
        ULONG total = (ULONG)(sizeof(BFP_ENROLL_COMMIT) + sizeof(SOC_ENROLL_MARKER));
        if (out_len < total) return soc_ioctl_result(irp, STATUS_BUFFER_TOO_SMALL, 0);
        if (!ext->enroll_active || !ext->enroll_complete ||
            ext->enroll_owner != sp->FileObject ||
            __atomic_load_n(&ext->capture_in_flight, __ATOMIC_ACQUIRE) != 0)
            return soc_ioctl_result(irp, STATUS_DEVICE_NOT_READY, 0);
        uint32_t fid = ext->last_enroll_fid;
        uint32_t grp = ext->last_enroll_group ? ext->last_enroll_group : ext->group;
        if (!fid) return soc_ioctl_result(irp, STATUS_UNSUCCESSFUL, 0);
        uint8_t *pl = (uint8_t *)g.payload.va;
        memset(pl, 0, 36U);
        *(uint32_t *)(pl + 4) = 1000U;
        *(uint32_t *)(pl + 8) = 9U;
        *(uint32_t *)(pl + 0x1c) = grp;
        *(uint32_t *)(pl + 0x20) = fid;
        int src = p_send_struct(36U);
        uint32_t sst = *(uint32_t *)(pl + 0x0c);
        p_log_kv("WBDI: COMMIT saveTemplates rc=", src, ((uint64_t)sst << 32) | sst);
        if (src != 0 || sst != 0U) return soc_ioctl_result(irp, STATUS_UNSUCCESSFUL, 0);
        memset(pl, 0, 28U);
        *(uint32_t *)(pl + 4) = 1000U;
        *(uint32_t *)(pl + 8) = 4U;
        int prc = p_send_struct(28U);
        p_log_kv("WBDI: COMMIT postEnroll rc=", prc,
                 ((uint64_t)*(uint32_t *)(pl + 0x0c) << 32) | *(uint32_t *)(pl + 0x0c));
        p_state_flush_all("after_save");
        ext->finger_count++;
        ext->enroll_active = FALSE;
        ext->enroll_complete = FALSE;
        ext->enroll_owner = NULL;
        ext->has_capture = FALSE;
        memset(&ext->last_token, 0, sizeof(ext->last_token));
        BFP_ENROLL_COMMIT *cm = (BFP_ENROLL_COMMIT *)buf;
        memset(cm, 0, total);
        cm->PayloadSize = total;
        cm->TemplateId = fid;
        cm->FingerId = fid;
        cm->DatabaseBytes = (uint32_t)sizeof(SOC_ENROLL_MARKER);
        SOC_ENROLL_MARKER *mk = (SOC_ENROLL_MARKER *)(cm + 1);
        mk->Magic = SOC_ENROLL_MAGIC;
        mk->Group = grp;
        mk->FingerId = fid;
        mk->Version = SOC_ENROLL_VERSION;
        p_log_kv("WBDI: COMMIT fid/bytes=", fid, total);
        return soc_ioctl_result(irp, STATUS_SUCCESS, total);
    }

    case IOCTL_BFP_DISCARD_ENROLL: {
        int rc = soc_discard_enrollment(ext);
        ext->enroll_owner = NULL;
        p_log_kv("WBDI: DISCARD_ENROLL rc=", rc, 0);
        return soc_ioctl_result(irp, rc ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS, 0);
    }

    case IOCTL_BFP_VALIDATE_CAPTURE: {
        if (in_len != sizeof(BFP_CAPTURE_TOKEN))
            return soc_ioctl_result(irp, STATUS_INVALID_PARAMETER, 0);
        if (__atomic_load_n(&ext->capture_in_flight, __ATOMIC_ACQUIRE) != 0 ||
            ext->capture_owner != sp->FileObject || !ext->has_capture)
            return soc_ioctl_result(irp, STATUS_INVALID_PARAMETER, 0);
        BFP_CAPTURE_TOKEN *tok = (BFP_CAPTURE_TOKEN *)buf;
        if (memcmp(tok, &ext->last_token, sizeof(*tok)) != 0)
            return soc_ioctl_result(irp, STATUS_INVALID_PARAMETER, 0);
        return soc_ioctl_result(irp, STATUS_SUCCESS, 0);
    }

    case IOCTL_BFP_IDENTIFY: {
        if (in_len < sizeof(BFP_MATCH_REQUEST) || out_len < sizeof(BFP_IDENTIFY_RESULT))
            return soc_ioctl_result(irp, STATUS_BUFFER_TOO_SMALL, 0);
        if (__atomic_load_n(&ext->capture_in_flight, __ATOMIC_ACQUIRE) != 0 ||
            ext->capture_owner != sp->FileObject || !ext->has_capture)
            return soc_ioctl_result(irp, STATUS_INVALID_PARAMETER, 0);

        uint8_t *in_copy = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, in_len, SOC_POOL_TAG);
        if (!in_copy) return soc_ioctl_result(irp, STATUS_INSUFFICIENT_RESOURCES, 0);
        memcpy(in_copy, buf, in_len);
        BFP_MATCH_REQUEST *req = (BFP_MATCH_REQUEST *)in_copy;
        if (memcmp(&req->Token, &ext->last_token, sizeof(BFP_CAPTURE_TOKEN)) != 0) {
            ExFreePoolWithTag(in_copy, SOC_POOL_TAG);
            return soc_ioctl_result(irp, STATUS_INVALID_PARAMETER, 0);
        }
        uint32_t valid_fids[BFP_MAX_CANDIDATES];
        uint32_t valid_cnt = 0;
        uint32_t off = (uint32_t)sizeof(BFP_MATCH_REQUEST);
        for (uint32_t idx = 0; idx < req->CandidateCount && off <= in_len &&
             (in_len - off) >= sizeof(BFP_MATCH_CANDIDATE); ++idx) {
            BFP_MATCH_CANDIDATE cand;
            memcpy(&cand, in_copy + off, sizeof(cand));
            off += (uint32_t)sizeof(cand);
            if (cand.DatabaseBytes > (in_len - off)) break;
            if (valid_cnt < BFP_MAX_CANDIDATES) valid_fids[valid_cnt++] = cand.FingerId;
            off += cand.DatabaseBytes;
        }
        BFP_IDENTIFY_RESULT res;
        memset(&res, 0, sizeof(res));
        res.PayloadSize = (uint32_t)sizeof(res);
        if (ext->capture_was_auth && ext->last_match_success) {
            for (uint32_t idx = 0; idx < valid_cnt; ++idx) {
                if (valid_fids[idx] == ext->last_match_fid) {
                    res.Matched = 1;
                    res.FingerId = ext->last_match_fid;
                    res.TemplateId = ext->last_match_fid;
                    res.CandidateIndex = idx;
                    break;
                }
            }
        }
        p_log_kv("WBDI: IDENTIFY candidates/matched=", valid_cnt, res.Matched);
        ext->has_capture = FALSE;
        memset(&ext->last_token, 0, sizeof(ext->last_token));
        ExFreePoolWithTag(in_copy, SOC_POOL_TAG);
        memcpy(buf, &res, sizeof(res));
        return soc_ioctl_result(irp, STATUS_SUCCESS, sizeof(res));
    }

    default:
        return soc_ioctl_result(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    }
}

static NTSTATUS soc_dispatch_ioctl(PDEVICE_OBJECT dev, PIRP irp) {
    if (dev == g_fod_dev) return soc_fod_dispatch_ioctl(irp);
    SOC_DEV_EXT *ext = (SOC_DEV_EXT *)dev->DeviceExtension;
    if (!ext->started || __atomic_load_n(&ext->removing, __ATOMIC_ACQUIRE))
        return soc_complete_irp(irp, STATUS_NO_SUCH_DEVICE, 0);
    soc_session_enter(ext);
    NTSTATUS st = soc_dispatch_ioctl_inner(ext, irp);
    soc_session_leave(ext);
    if (st != STATUS_PENDING) {
        PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
        BOOLEAN marked = (sp->Control & SL_PENDING_RETURNED) != 0;
        ULONG_PTR info = irp->IoStatus.Information;
        soc_complete_irp(irp, st, info);
        if (marked) st = STATUS_PENDING;
    }
    return st;
}

/* ---------------------------------------------------------- PnP / lifetime */

static NTSTATUS soc_dispatch_create_close(PDEVICE_OBJECT dev, PIRP irp) {
    if (dev == g_fod_dev) return soc_complete_irp(irp, STATUS_SUCCESS, 0);
    SOC_DEV_EXT *ext = (SOC_DEV_EXT *)dev->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    if (sp->MajorFunction == IRP_MJ_CREATE) {
        if (__atomic_load_n(&ext->removing, __ATOMIC_ACQUIRE))
            return soc_complete_irp(irp, STATUS_NO_SUCH_DEVICE, 0);
        return soc_complete_irp(irp, STATUS_SUCCESS, 0);
    }
    if (sp->MajorFunction == IRP_MJ_CLEANUP) {
        soc_session_enter(ext);
        PVOID fo = sp->FileObject;
        if (ext->capture_owner == (PVOID)fo) {
            if (__atomic_load_n(&ext->capture_in_flight, __ATOMIC_ACQUIRE) != 0)
                soc_cancel_capture(ext);
            ext->has_capture = FALSE;
            memset(&ext->last_token, 0, sizeof(ext->last_token));
            ext->capture_owner = NULL;
        }
        if (ext->enroll_owner == (PVOID)fo) {
            (void)soc_discard_enrollment(ext);
            ext->enroll_owner = NULL;
        }
        soc_session_leave(ext);
    }
    return soc_complete_irp(irp, STATUS_SUCCESS, 0);
}

static NTSTATUS soc_dispatch_power(PDEVICE_OBJECT dev, PIRP irp) {
    if (dev == g_fod_dev) {
        PoStartNextPowerIrp(irp);
        return soc_complete_irp(irp, STATUS_SUCCESS, 0);
    }
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    if (sp->MinorFunction == 2U /* IRP_MN_SET_POWER */ &&
        sp->Parameters.Power.Type == 1U /* DevicePowerState */ &&
        sp->Parameters.Power.State == 1U /* PowerDeviceD0 */) {
        __atomic_store_n(&g_sensor_needs_recover, 1, __ATOMIC_RELEASE);
    }
    SOC_DEV_EXT *ext = (SOC_DEV_EXT *)dev->DeviceExtension;
    PoStartNextPowerIrp(irp);
    IoSkipCurrentIrpStackLocation(irp);
    return PoCallDriver(ext->lower_dev, irp);
}

static VOID soc_cleanup_session(void) {
    if (g_soc_session_active) {
        p_cleanup();
        g_soc_session_active = FALSE;
    }
}

static NTSTATUS soc_dispatch_pnp(PDEVICE_OBJECT dev, PIRP irp) {
    if (dev == g_fod_dev) return soc_complete_irp(irp, STATUS_SUCCESS, 0);
    SOC_DEV_EXT *ext = (SOC_DEV_EXT *)dev->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    UCHAR minor = sp->MinorFunction;

    if (minor == IRP_MN_START_DEVICE) {
        NTSTATUS fwd = IoForwardIrpSynchronously(ext->lower_dev, irp)
                         ? irp->IoStatus.Status : STATUS_UNSUCCESSFUL;
        if (NT_SUCCESS(fwd)) {
            uint32_t group = 0, count = 0, fid = 0;
            soc_session_enter(ext);
            BOOLEAN ok = p_session_up(&group, &count, &fid);
            ext->group = group;
            ext->finger_count = count;
            p_log_kv("WBDI: START session up=", ok ? 1 : 0,
                     ((uint64_t)count << 32) | group);
            if (ok) {
                ext->started = TRUE;
                g_soc_session_active = TRUE;
                ext->enroll_active = FALSE;
                ext->enroll_complete = FALSE;
                ext->has_capture = FALSE;
                ext->capture_owner = NULL;
                ext->enroll_owner = NULL;
                __atomic_store_n(&ext->capture_in_flight, 0, __ATOMIC_RELEASE);
                __atomic_store_n(&ext->cancel_flag, 0, __ATOMIC_RELEASE);
                memset(&ext->last_token, 0, sizeof(ext->last_token));
                if (ext->iface_registered)
                    (void)IoSetDeviceInterfaceState(&ext->iface_name, TRUE);
            } else {
                ext->started = FALSE;
                p_cleanup();
            }
            soc_session_leave(ext);
            if (!ok) fwd = STATUS_UNSUCCESSFUL;
        }
        soc_complete_irp(irp, fwd, irp->IoStatus.Information);
        return fwd;
    }

    if (minor == IRP_MN_STOP_DEVICE || minor == IRP_MN_SURPRISE_REMOVAL ||
        minor == IRP_MN_REMOVE_DEVICE) {
        if (ext->iface_registered)
            (void)IoSetDeviceInterfaceState(&ext->iface_name, FALSE);
        if (minor != IRP_MN_STOP_DEVICE)
            __atomic_store_n(&ext->removing, 1, __ATOMIC_RELEASE);
        soc_session_enter(ext);
        ext->started = FALSE;
        __atomic_store_n(&ext->cancel_flag, 1, __ATOMIC_RELEASE);
        if (__atomic_load_n(&ext->capture_in_flight, __ATOMIC_ACQUIRE) != 0)
            soc_cancel_capture(ext);
        soc_cleanup_session();
        soc_session_leave(ext);
        if (minor == IRP_MN_REMOVE_DEVICE) {
            if (ext->iface_registered) {
                RtlFreeUnicodeString(&ext->iface_name);
                ext->iface_registered = FALSE;
            }
            IoSkipCurrentIrpStackLocation(irp);
            NTSTATUS st = IoCallDriver(ext->lower_dev, irp);
            IoDetachDevice(ext->lower_dev);
            IoDeleteDevice(dev);
            return st;
        }
    }

    IoSkipCurrentIrpStackLocation(irp);
    return IoCallDriver(ext->lower_dev, irp);
}

static NTSTATUS soc_add_device(PDRIVER_OBJECT drv, PDEVICE_OBJECT pdo) {
    PDEVICE_OBJECT fdo = NULL;
    NTSTATUS st = IoCreateDevice(drv, sizeof(SOC_DEV_EXT), NULL, FILE_DEVICE_BIOMETRIC,
                                 FILE_DEVICE_SECURE_OPEN, FALSE, &fdo);
    if (!NT_SUCCESS(st)) return st;
    SOC_DEV_EXT *ext = (SOC_DEV_EXT *)fdo->DeviceExtension;
    memset(ext, 0, sizeof(*ext));
    KeInitializeSpinLock(&ext->state_lock);
    KeInitializeEvent(&ext->session_gate, SynchronizationEvent, TRUE);
    KeInitializeEvent(&ext->capture_exit, SynchronizationEvent, FALSE);
    ext->fdo = fdo;
    ext->pdo = pdo;
    ext->lower_dev = IoAttachDeviceToDeviceStack(fdo, pdo);
    if (!ext->lower_dev) {
        IoDeleteDevice(fdo);
        return STATUS_NO_SUCH_DEVICE;
    }
    NTSTATUS ist = IoRegisterDeviceInterface(pdo, &kGuidDevInterfaceBiometricReader, NULL,
                                             &ext->iface_name);
    if (NT_SUCCESS(ist)) {
        ext->iface_registered = TRUE;
    } else {
        p_log_kv("WBDI: IoRegisterDeviceInterface failed st=", ist, 0);
    }
    fdo->Flags |= DO_BUFFERED_IO | DO_POWER_PAGABLE;
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    p_log_kv("WBDI: add_device iface=", ext->iface_registered ? 1 : 0, 0);
    return STATUS_SUCCESS;
}

static VOID soc_driver_unload(PDRIVER_OBJECT drv) {
    (void)drv;
    p_log("WBDI: driver unload\r\n");
    soc_fod_destroy_device();
    p_cleanup();
    g_soc_session_active = FALSE;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg_path) {
    (void)reg_path;
    p_log("=== GoodixFod " SOC_VERSION " DriverEntry ===\r\n");
    KeInitializeSpinLock(&g_fod_lock);
    memset(&g_fod_state, 0, sizeof(g_fod_state));
    g_fod_trigger = 0;
    drv->DriverExtension->AddDevice = soc_add_device;
    drv->DriverUnload = soc_driver_unload;
    drv->MajorFunction[IRP_MJ_CREATE] = soc_dispatch_create_close;
    drv->MajorFunction[IRP_MJ_CLOSE] = soc_dispatch_create_close;
    drv->MajorFunction[IRP_MJ_CLEANUP] = soc_dispatch_create_close;
    drv->MajorFunction[IRP_MJ_DEVICE_CONTROL] = soc_dispatch_ioctl;
    drv->MajorFunction[IRP_MJ_PNP] = soc_dispatch_pnp;
    drv->MajorFunction[IRP_MJ_POWER] = soc_dispatch_power;
    {
        NTSTATUS fst = soc_fod_create_device(drv);
        p_log_kv("WBDI: FOD control device st=", fst, 0);
    }
    return STATUS_SUCCESS;
}

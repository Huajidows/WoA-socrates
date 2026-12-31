/*
 * GoodixBerlinTouch.c - Interrupt-Driven Goodix GT9916 (Berlin-D) GENI SPI
 * Multi-Touch HIDClass Minidriver for Redmi K60 Pro (socrates, SM8550, 14400x32000).
 *
 * Hardware verified from live socrates.dts:
 *   - Bus:   QUPv3_1 SE4 SPI @ 0x00A90000 (wrapper 0x00AC0000, SMMU SID 0xA3)
 *   - Pins:  GPIO 44 (MISO), 45 (MOSI), 46 (CLK), 47 (CS0) [func 1, 6mA]
 *   - Reset: GPIO 24 (active-low hardware RST_N)
 *   - IRQ:   GPIO 25 (falling edge, pull-up, TLMM summary GSIV 0xF0 / 240)
 *   - SPI:   GSIV 0x185 / 389 (GIC_SPI 357), Mode 0, 8 MHz (max 15 MHz)
 *   - Power: RPMh ldob12 (pm_humu_l12, 1800 mV IOVDD) + ldob14 (pm_humu_l14, 3200 mV AVDD)
 *   - Panel: 1440x3200 (logical 0..14399 x 0..31999, physical 69.5mm x 154.5mm)
 *
 * Protocol follows mainline Linux drivers/input/touchscreen/goodix_berlin_{spi,core}.c.
 */
#include "win_hid_irq.h"
#include "sm8550_mmio.h"
#include "sm8550_tlmm.h"
#include "sm8550_qup_clocks.h"
#include "win_file_log.h"
#include "GeniSpi.h"
#include "SmmuBypass.h"
#include "TouchBoard.h"
#include "goodix_touch_ctrl.h"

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
#ifndef REG_DWORD
#define REG_DWORD               4U
#endif
#ifndef FILE_DEVICE_UNKNOWN
#define FILE_DEVICE_UNKNOWN     0x00000022U
#endif
#ifndef FILE_DEVICE_SECURE_OPEN
#define FILE_DEVICE_SECURE_OPEN 0x00000100U
#endif
#ifndef IO_NO_INCREMENT
#define IO_NO_INCREMENT         0
#endif

typedef struct _GDX_LUID {
    ULONG LowPart;
    LONG  HighPart;
} GDX_LUID;

typedef struct _GDX_SECURITY_SUBJECT_CONTEXT {
    PVOID ClientToken;
    ULONG ImpersonationLevel;
    PVOID PrimaryToken;
    PVOID ProcessAuditId;
} GDX_SECURITY_SUBJECT_CONTEXT;

typedef struct _GDX_KEY_VALUE_PARTIAL_INFORMATION {
    ULONG TitleIndex;
    ULONG Type;
    ULONG DataLength;
    UCHAR Data[1];
} GDX_KEY_VALUE_PARTIAL_INFORMATION;

DLLIMPORT VOID     NTAPI SeCaptureSubjectContext(GDX_SECURITY_SUBJECT_CONTEXT *SubjectContext);
DLLIMPORT VOID     NTAPI SeLockSubjectContext(GDX_SECURITY_SUBJECT_CONTEXT *SubjectContext);
DLLIMPORT VOID     NTAPI SeUnlockSubjectContext(GDX_SECURITY_SUBJECT_CONTEXT *SubjectContext);
DLLIMPORT VOID     NTAPI SeReleaseSubjectContext(GDX_SECURITY_SUBJECT_CONTEXT *SubjectContext);
DLLIMPORT BOOLEAN  NTAPI SeTokenIsAdmin(PVOID Token);
DLLIMPORT BOOLEAN  NTAPI SeSinglePrivilegeCheck(GDX_LUID PrivilegeValue, UCHAR PreviousMode);
DLLIMPORT NTSTATUS NTAPI ZwOpenKey(PHANDLE KeyHandle, ULONG DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes);
DLLIMPORT NTSTATUS NTAPI ZwCreateKey(PHANDLE KeyHandle, ULONG DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, ULONG TitleIndex, PUNICODE_STRING Class, ULONG CreateOptions, PULONG Disposition);
DLLIMPORT NTSTATUS NTAPI ZwQueryValueKey(HANDLE KeyHandle, PUNICODE_STRING ValueName, ULONG KeyValueInformationClass, PVOID KeyValueInformation, ULONG Length, PULONG ResultLength);
DLLIMPORT NTSTATUS NTAPI ZwSetValueKey(HANDLE KeyHandle, PUNICODE_STRING ValueName, ULONG TitleIndex, ULONG Type, PVOID Data, ULONG DataSize);
DLLIMPORT VOID     NTAPI PoSetSystemState(ULONG Flags);
DLLIMPORT NTSTATUS NTAPI PoUnregisterPowerSettingCallback(PVOID Handle);

/* GUID_CONSOLE_DISPLAY_STATE = {6fe69556-704a-47a0-8f24-c28d936fda47} */
static const uint8_t kGdxGuidConsoleDisplayState[16] = {
    0x56, 0x95, 0xE6, 0x6F, 0x4A, 0x70, 0xA0, 0x47,
    0x8F, 0x24, 0xC2, 0x8D, 0x93, 0x6F, 0xDA, 0x47
};

#define GDX_GESTURE_EVENT           0x20U
#define GDX_GESTURE_CMD             0xA6U
#define GDX_GESTURE_DOUBLE_TAP      0xCCU
#define GDX_GESTURE_FOD_DOWN        0x46U
#define GDX_GESTURE_FOD_UP          0x55U
#define GDX_GESTURE_SINGLE_TAP      0x4CU
#define GDX_REPORT_ID_WAKE          0x04U
#define GDX_ES_SYSTEM_REQUIRED      0x00000001UL
#define GDX_ES_DISPLAY_REQUIRED     0x00000002UL

#define GDX_LOG_PATH                L"\\??\\C:\\Users\\Public\\socrates_touch.log"
#define GDX_DMA_BYTES               (16U * 1024U)
#define GDX_WRAPPER_SIZE            0x2000U
#define GDX_SPI_HZ                  8000000U   /* Conservative 8 MHz (DTS max 15 MHz) */

#define GDX_GPIO_RESET              24U
#define GDX_GPIO_IRQ                25U
#define GDX_GSIV_TLMM               240U       /* 0xF0 */
#define GDX_GSIV_QUP1_SE4           389U       /* 0x185 = GIC_SPI 357 + 32 */
#define GDX_RPMH_TCS_INDEX          2U
#define GDX_RPMH_TCS_STRIDE         672U

/* Goodix Berlin SPI & Register Protocol (mainline goodix_berlin_{spi,core}.c) */
#define GDX_SPI_WRITE_FLAG          0xF0U
#define GDX_SPI_READ_FLAG           0xF1U
#define GDX_BOOTOPTION_ADDR         0x10000U
#define GDX_DEV_CONFIRM_VAL         0xAAU

#define GDX_FW_VER_ADDR_D           0x10014U
#define GDX_IC_INFO_ADDR_D          0x10070U
#define GDX_DUMMY_LEN_D             3U

#define GDX_FW_VER_ADDR_A           0x1000CU
#define GDX_IC_INFO_ADDR_A          0x10068U
#define GDX_DUMMY_LEN_A             4U

#define GDX_IC_INFO_MAX_LEN         1024U
#define GDX_MAX_TOUCH               10U
#define GDX_TOUCH_EVENT             0x80U
#define GDX_REQUEST_EVENT           0x40U
#define GDX_REQUEST_CODE_RESET      3U
#define GDX_POINT_TYPE_STYLUS_HOVER 1U
#define GDX_POINT_TYPE_STYLUS       3U

#define GDX_HEADER_SIZE             8U
#define GDX_TOUCH_SIZE              8U
#define GDX_CHECKSUM_SIZE           2U
#define GDX_EVENT_HEAD_READ_LEN     (GDX_HEADER_SIZE + 2U * GDX_TOUCH_SIZE + GDX_CHECKSUM_SIZE) /* 26 */
#define GDX_EVENT_MAX_LEN           (GDX_HEADER_SIZE + GDX_MAX_TOUCH * GDX_TOUCH_SIZE + GDX_CHECKSUM_SIZE) /* 90 */

/* Panel coordinate bounds (socrates.dts: 0x3840 x 0x7d00 = 14400 x 32000) */
#define GDX_MAX_X                   14399U     /* 0x383F */
#define GDX_MAX_Y                   31999U     /* 0x7CFF */

/* HID identity & report IDs */
#define GDX_VENDOR_ID               0x27C6U    /* Goodix */
#define GDX_PRODUCT_ID              0x9916U    /* GT9916 */
#define GDX_REPORT_ID_TOUCH         0x01U
#define GDX_REPORT_ID_MAX_CNT       0x02U
#define GDX_REPORT_ID_THQA          0x03U
#define IO_KEYBOARD_INCREMENT       6

#pragma pack(push, 1)
typedef struct _GDX_HID_CONTACT {
    uint8_t  flags;         /* bit 0 = tip switch, bit 1 = in-range, bit 2 = confidence */
    uint8_t  contact_id;
    uint16_t x;             /* 0 .. 14399 */
    uint16_t y;             /* 0 .. 31999 */
} GDX_HID_CONTACT;

typedef struct _GDX_HID_TOUCH_REPORT {
    uint8_t         report_id;
    GDX_HID_CONTACT contacts[GDX_MAX_TOUCH];
    uint16_t        scan_time;      /* 100 us units */
    uint8_t         contact_count;  /* 0 .. 10 */
} GDX_HID_TOUCH_REPORT;

typedef struct _GDX_FW_VERSION {
    uint8_t  rom_pid[6];
    uint8_t  rom_vid[3];
    uint8_t  rom_vid_reserved;
    uint8_t  patch_pid[8];
    uint8_t  patch_vid[4];
    uint8_t  patch_vid_reserved;
    uint8_t  sensor_id;
    uint8_t  reserved[2];
    uint16_t checksum;
} GDX_FW_VERSION;

typedef struct _GDX_IC_INFO_VERSION {
    uint8_t  info_customer_id;
    uint8_t  info_version_id;
    uint8_t  ic_die_id;
    uint8_t  ic_version_id;
    uint32_t config_id;
    uint8_t  config_version;
    uint8_t  frame_data_customer_id;
    uint8_t  frame_data_version_id;
    uint8_t  touch_data_customer_id;
    uint8_t  touch_data_version_id;
    uint8_t  reserved[3];
} GDX_IC_INFO_VERSION;

typedef struct _GDX_IC_INFO_FEATURE {
    uint16_t freqhop_feature;
    uint16_t calibration_feature;
    uint16_t gesture_feature;
    uint16_t side_touch_feature;
    uint16_t stylus_feature;
} GDX_IC_INFO_FEATURE;

typedef struct _GDX_IC_INFO_MISC {
    uint32_t cmd_addr;
    uint16_t cmd_max_len;
    uint32_t cmd_reply_addr;
    uint16_t cmd_reply_len;
    uint32_t fw_state_addr;
    uint16_t fw_state_len;
    uint32_t fw_buffer_addr;
    uint16_t fw_buffer_max_len;
    uint32_t frame_data_addr;
    uint16_t frame_data_head_len;
    uint16_t fw_attr_len;
    uint16_t fw_log_len;
    uint8_t  pack_max_num;
    uint8_t  pack_compress_version;
    uint16_t stylus_struct_len;
    uint16_t mutual_struct_len;
    uint16_t self_struct_len;
    uint16_t noise_struct_len;
    uint32_t touch_data_addr;
    uint16_t touch_data_head_len;
    uint16_t point_struct_len;
} GDX_IC_INFO_MISC;

typedef struct _GDX_RAW_HEADER {
    uint8_t  status;
    uint8_t  reserved1;
    uint8_t  request_type;
    uint8_t  reserved2[3];
    uint16_t checksum;
} GDX_RAW_HEADER;

typedef struct _GDX_RAW_TOUCH {
    uint8_t  status;
    uint8_t  reserved;
    uint16_t x;
    uint16_t y;
    uint16_t w;
} GDX_RAW_TOUCH;
#pragma pack(pop)

_Static_assert(sizeof(GDX_HID_TOUCH_REPORT) == 64U, "GDX_HID_TOUCH_REPORT size mismatch");
_Static_assert(sizeof(GDX_FW_VERSION) == 28U, "GDX_FW_VERSION size mismatch");
_Static_assert(sizeof(GDX_IC_INFO_VERSION) == 16U, "GDX_IC_INFO_VERSION size mismatch");
_Static_assert(sizeof(GDX_IC_INFO_FEATURE) == 10U, "GDX_IC_INFO_FEATURE size mismatch");
_Static_assert(sizeof(GDX_RAW_HEADER) == 8U, "GDX_RAW_HEADER size mismatch");
_Static_assert(sizeof(GDX_RAW_TOUCH) == 8U, "GDX_RAW_TOUCH size mismatch");

static const uint8_t g_GdxThqaBlob[256] = {
    0xFC, 0x28, 0xFE, 0x84, 0x40, 0xCB, 0x9A, 0x87, 0x0D, 0xBE, 0x57, 0x3C, 0xB6, 0x70, 0x09, 0x88,
    0x07, 0x97, 0x2D, 0x2B, 0xE3, 0x38, 0x34, 0xB6, 0x6C, 0xED, 0xB0, 0xF7, 0xE5, 0x9C, 0xF6, 0xC2,
    0x2E, 0x84, 0x1B, 0xE8, 0xB4, 0x51, 0x78, 0x43, 0x1F, 0x28, 0x4B, 0x7C, 0x2D, 0x53, 0xAF, 0xFC,
    0x47, 0x70, 0x1B, 0x59, 0x6F, 0x74, 0x43, 0xC4, 0xF3, 0x47, 0x18, 0x53, 0x1A, 0xA2, 0xA1, 0x71,
    0xC7, 0x95, 0x0E, 0x31, 0x55, 0x21, 0xD3, 0xB5, 0x1E, 0xE9, 0x0C, 0xBA, 0xEC, 0xB8, 0x89, 0x19,
    0x3E, 0xB3, 0xAF, 0x75, 0x81, 0x9D, 0x53, 0xB9, 0x41, 0x57, 0xF4, 0x6D, 0x39, 0x25, 0x29, 0x7C,
    0x87, 0xD9, 0xB4, 0x98, 0x45, 0x7D, 0xA7, 0x26, 0x9C, 0x65, 0x3B, 0x85, 0x68, 0x89, 0xD7, 0x3B,
    0xBD, 0xFF, 0x14, 0x67, 0xF2, 0x2B, 0xF0, 0x2A, 0x41, 0x54, 0xF0, 0xFD, 0x2C, 0x66, 0x7C, 0xF8,
    0xC0, 0x8F, 0x33, 0x13, 0x03, 0xF1, 0xD3, 0xC1, 0x0B, 0x89, 0xD9, 0x1B, 0x62, 0xCD, 0x51, 0xB7,
    0x80, 0xB8, 0xAF, 0x3A, 0x10, 0xC1, 0x8A, 0x5B, 0xE8, 0x8A, 0x56, 0xF0, 0x8C, 0xAA, 0xFA, 0x35,
    0xE9, 0x42, 0xC4, 0xD8, 0x55, 0xC3, 0x38, 0xCC, 0x2B, 0x53, 0x5C, 0x69, 0x52, 0xD5, 0xC8, 0x73,
    0x02, 0x38, 0x7C, 0x73, 0xB6, 0x41, 0xE7, 0xFF, 0x05, 0xD8, 0x2B, 0x79, 0x9A, 0xE2, 0x34, 0x60,
    0x8F, 0xA3, 0x32, 0x1F, 0x09, 0x78, 0x62, 0xBC, 0x80, 0xE3, 0x0F, 0xBD, 0x65, 0x20, 0x08, 0x13,
    0xC1, 0xE2, 0xEE, 0x53, 0x2D, 0x86, 0x7E, 0xA7, 0x5A, 0xC5, 0xD3, 0x7D, 0x98, 0xBE, 0x31, 0x48,
    0x1F, 0xFB, 0xDA, 0xAF, 0xA2, 0xA8, 0x6A, 0x89, 0xD6, 0xBF, 0xF2, 0xD3, 0x32, 0x2A, 0x9A, 0xE4,
    0xCF, 0x17, 0xB7, 0xB8, 0xF4, 0xE1, 0x33, 0x08, 0x24, 0x8B, 0xC4, 0x43, 0xA5, 0xE5, 0x24, 0xC2
};

/* Finger contact descriptor: X 0..14399 (69.5mm = 695 = 0x02B7), Y 0..31999 (154.5mm = 1545 = 0x0609) */
#define GDX_HID_FINGER_ITEM \
    0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02, \
    0x09, 0x42, 0x15, 0x00, 0x25, 0x01, 0x35, 0x00, 0x45, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02, \
    0x09, 0x32, 0x81, 0x02, \
    0x09, 0x47, 0x81, 0x02, \
    0x75, 0x05, 0x95, 0x01, 0x81, 0x03, \
    0x09, 0x51, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x35, 0x00, 0x46, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02, \
    0x05, 0x01, 0x55, 0x0E, 0x65, 0x11, /* Generic Desktop, UnitExp -2, SI Linear (0.1 mm) */ \
    0x09, 0x30, 0x15, 0x00, 0x26, 0x3F, 0x38, 0x35, 0x00, 0x46, 0xB7, 0x02, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02, \
    0x09, 0x31, 0x15, 0x00, 0x26, 0xFF, 0x7C, 0x35, 0x00, 0x46, 0x09, 0x06, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02, \
    0x55, 0x00, 0x65, 0x00, \
    0xC0

static const uint8_t g_GdxHidReportDesc[] = {
    0x05, 0x0D,             /* Usage Page (Digitizers) */
    0x09, 0x04,             /* Usage (Touch Screen) */
    0xA1, 0x01,             /* Collection (Application) */
    0x85, GDX_REPORT_ID_TOUCH,
    GDX_HID_FINGER_ITEM, GDX_HID_FINGER_ITEM, GDX_HID_FINGER_ITEM, GDX_HID_FINGER_ITEM, GDX_HID_FINGER_ITEM,
    GDX_HID_FINGER_ITEM, GDX_HID_FINGER_ITEM, GDX_HID_FINGER_ITEM, GDX_HID_FINGER_ITEM, GDX_HID_FINGER_ITEM,
    0x05, 0x0D,             /*   Usage Page (Digitizers) */
    0x55, 0x0C,             /*   Unit Exponent (-4 => 100 us) */
    0x66, 0x01, 0x10,       /*   Unit (Seconds) */
    0x47, 0xFF, 0xFF, 0x00, 0x00,
    0x27, 0xFF, 0xFF, 0x00, 0x00,
    0x75, 0x10, 0x95, 0x01,
    0x09, 0x56,             /*   Usage (Scan Time) */
    0x81, 0x02,
    0x55, 0x00, 0x65, 0x00,
    0x09, 0x54,             /*   Usage (Contact Count) */
    0x15, 0x00, 0x25, GDX_MAX_TOUCH,
    0x35, 0x00, 0x45, GDX_MAX_TOUCH,
    0x75, 0x08, 0x95, 0x01,
    0x81, 0x02,
    /* Feature Report 0x02: Contact Count Maximum */
    0x85, GDX_REPORT_ID_MAX_CNT,
    0x09, 0x55,
    0x15, 0x00, 0x25, GDX_MAX_TOUCH,
    0x75, 0x08, 0x95, 0x01,
    0xB1, 0x02,
    /* Feature Report 0x03: Windows Touchscreen THQA Blob */
    0x85, GDX_REPORT_ID_THQA,
    0x06, 0x00, 0xFF,
    0x09, 0xC5,
    0x15, 0x00, 0x26, 0xFF, 0x00,
    0x75, 0x08, 0x96, 0x00, 0x01,
    0xB1, 0x02,
    0xC0,
    /* Collection 2: System Control (Report ID 0x04, System Power Down 0x81 - emitted ONLY while display_off) */
    0x05, 0x01,             /* Usage Page (Generic Desktop) */
    0x09, 0x80,             /* Usage (System Control) */
    0xA1, 0x01,             /* Collection (Application) */
    0x85, GDX_REPORT_ID_WAKE,
    0x15, 0x00,
    0x25, 0x01,
    0x75, 0x01,
    0x95, 0x01,
    0x09, 0x81,             /*   Usage (System Power Down - Modern Standby wake) */
    0x81, 0x02,             /*   Input (Data, Var, Abs) */
    0x75, 0x07,
    0x95, 0x01,
    0x81, 0x03,             /*   Input (Const) */
    0xC0
};

static const HID_DESCRIPTOR g_GdxHidDesc = {
    sizeof(HID_DESCRIPTOR), 0x21, 0x0100, 0x00, 0x01,
    { { 0x22, (USHORT)sizeof(g_GdxHidReportDesc) } }
};

typedef struct _GDX_SLOT_STATE {
    BOOLEAN  active;
    uint16_t x;
    uint16_t y;
} GDX_SLOT_STATE;

typedef struct _GDX_DEV_EXT {
    volatile void *gcc_va;
    volatile void *tlmm_va;
    volatile void *gicd_va;
    volatile void *spi_va;
    volatile void *wrapper_va;
    uint8_t       *dma_buffer;
    uint8_t       *tx_buf;
    uint8_t       *rx_buf;
    struct geni_spi spi;
    PKINTERRUPT    irq_obj;
    ULONG          irq_conn_ver;
    PKINTERRUPT    spi_irq_obj;
    KDPC           irq_dpc;
    KDPC           spi_dpc;
    KEVENT         input_ev;
    KEVENT         spi_done_ev;
    KEVENT         stop_ev;
    PVOID          input_thread;
    PVOID          wd_thread;
    HID_READ_SLOT  read;
    /* Goodix Berlin runtime parameters */
    uint32_t       dummy_len;
    uint32_t       fw_ver_addr;
    uint32_t       ic_info_addr;
    uint32_t       touch_data_addr;
    uint32_t       cmd_addr;
    GDX_FW_VERSION fw_ver;
    GDX_SLOT_STATE slots[GDX_MAX_TOUCH];
    /* State & telemetry */
    volatile LONG  stopping;
    volatile LONG  in_d3;
    volatile LONG  release_pending;
    volatile ULONG irq_count;
    volatile ULONG spi_irq_count;
    volatile ULONG frame_count;
    volatile ULONG touch_reports_sent;
    volatile ULONG csum_err_count;
    volatile ULONG spi_err_count;
    volatile ULONG gic_heal_count;
    uint32_t       saved_gic_prio;
    uint32_t       saved_spi_gic_prio;
    /* v1.1.0 Double-Tap & FOD-Zone Wake + sideband control */
    EX_RUNDOWN_REF rundown;
    PVOID          disp_reg;
    volatile LONG  display_off;
    volatile LONG  gesture_active;
    volatile LONG  enter_gesture_pending;
    volatile LONG  exit_gesture_pending;
    volatile LONG  double_tap_wake;
    volatile LONG  fod_zone_wake;
    volatile LONG  last_gesture_cmd_ok;
    volatile ULONG double_tap_wake_count;
    volatile ULONG fod_wake_count;
    volatile ULONG last_gesture_code;
    volatile ULONG gesture_cmd_fail_count;
    volatile ULONG applied_generation;
    uint64_t       last_wake_ms;
    uint64_t       gesture_enter_ms;
    uint64_t       fod_first_ms;
    uint32_t       fod_frames;
    uint8_t        fod_woke;
} GDX_DEV_EXT;

static KSPIN_LOCK        g_GdxGlobalLock;
static GDX_DEV_EXT      *g_GdxActiveExt = NULL;
static PDEVICE_OBJECT    g_GdxCtrlDev = NULL;
static UNICODE_STRING    g_GdxCtrlSymLink;
static BOOLEAN           g_GdxCtrlSymLinked = FALSE;
static PDRIVER_DISPATCH  g_GdxHidCreate = NULL;
static PDRIVER_DISPATCH  g_GdxHidClose = NULL;
static PDRIVER_DISPATCH  g_GdxHidCleanup = NULL;
static PDRIVER_DISPATCH  g_GdxHidDevCtrl = NULL;
static PDRIVER_UNLOAD    g_GdxHidUnload = NULL;

static uint64_t gdx_now_ms(void) {
    LARGE_INTEGER freq = { 0 };
    LARGE_INTEGER ctr = KeQueryPerformanceCounter(&freq);
    if (freq.QuadPart <= 0) return 0ULL;
    return ((uint64_t)ctr.QuadPart * 1000ULL) / (uint64_t)freq.QuadPart;
}

static BOOLEAN gdx_caller_is_admin_or_system(PIRP Irp) {
    if (Irp && Irp->RequestorMode == 0 /* KernelMode */) return TRUE;
    GDX_SECURITY_SUBJECT_CONTEXT sc;
    for (size_t i = 0; i < sizeof(sc); ++i) ((uint8_t *)&sc)[i] = 0;
    SeCaptureSubjectContext(&sc);
    SeLockSubjectContext(&sc);
    PVOID tok = sc.ClientToken ? sc.ClientToken : sc.PrimaryToken;
    BOOLEAN ok = tok ? SeTokenIsAdmin(tok) : FALSE;
    SeUnlockSubjectContext(&sc);
    SeReleaseSubjectContext(&sc);
    if (!ok) {
        GDX_LUID tcb = { 7U /* SE_TCB_PRIVILEGE */, 0 };
        ok = SeSinglePrivilegeCheck(tcb, 1 /* UserMode */);
    }
    return ok;
}

static BOOLEAN gdx_reg_read_dword(HANDLE hk, const WCHAR *name, uint32_t *outVal) {
    UNICODE_STRING vn;
    RtlInitUnicodeString(&vn, name);
    uint8_t buf[32];
    ULONG resLen = 0U;
    NTSTATUS st = ZwQueryValueKey(hk, &vn, 2U /* KeyValuePartialInformation */, buf, sizeof(buf), &resLen);
    if (!NT_SUCCESS(st)) return FALSE;
    GDX_KEY_VALUE_PARTIAL_INFORMATION *info = (GDX_KEY_VALUE_PARTIAL_INFORMATION *)buf;
    if (info->Type != REG_DWORD || info->DataLength < sizeof(uint32_t)) return FALSE;
    uint32_t v = 0U;
    for (unsigned i = 0; i < 4U; ++i) v |= ((uint32_t)info->Data[i] << (i * 8U));
    *outVal = v;
    return TRUE;
}

static void gdx_load_wake_config_from_registry(GDX_DEV_EXT *ext) {
    UNICODE_STRING kp;
    RtlInitUnicodeString(&kp, GOODIX_TOUCH_REG_PARAMS_PATH);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &kp, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    HANDLE hk = NULL;
    uint32_t dt = 0U, fod = 0U;
    if (NT_SUCCESS(ZwOpenKey(&hk, KEY_READ, &oa)) && hk) {
        uint32_t v = 0U;
        if (gdx_reg_read_dword(hk, L"DoubleTapWake", &v) && v <= 1U) dt = v;
        if (gdx_reg_read_dword(hk, L"FodZoneWake", &v) && v <= 1U) fod = v;
        ZwClose(hk);
    }
    __atomic_store_n(&ext->double_tap_wake, (LONG)dt, __ATOMIC_RELEASE);
    __atomic_store_n(&ext->fod_zone_wake, (LONG)fod, __ATOMIC_RELEASE);
}

static NTSTATUS gdx_persist_wake_config(uint32_t dt, uint32_t fod) {
    UNICODE_STRING kp;
    RtlInitUnicodeString(&kp, GOODIX_TOUCH_REG_PARAMS_PATH);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &kp, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    HANDLE hk = NULL;
    ULONG disp = 0U;
    NTSTATUS st = ZwCreateKey(&hk, KEY_WRITE, &oa, 0U, NULL, REG_OPTION_NON_VOLATILE, &disp);
    if (!NT_SUCCESS(st) || !hk) return st;
    UNICODE_STRING nDt, nFod;
    RtlInitUnicodeString(&nDt, L"DoubleTapWake");
    RtlInitUnicodeString(&nFod, L"FodZoneWake");
    st = ZwSetValueKey(hk, &nDt, 0U, REG_DWORD, &dt, sizeof(dt));
    if (NT_SUCCESS(st)) {
        st = ZwSetValueKey(hk, &nFod, 0U, REG_DWORD, &fod, sizeof(fod));
    }
    ZwClose(hk);
    return st;
}

static GDX_DEV_EXT *get_ext(PDEVICE_OBJECT Dev) {
    HID_DEVICE_EXTENSION *h = (HID_DEVICE_EXTENSION *)Dev->DeviceExtension;
    return (GDX_DEV_EXT *)h->MiniDeviceExtension;
}

static volatile void *gdx_map(uint64_t pa, size_t sz) {
    PHYSICAL_ADDRESS p = { .QuadPart = (LONGLONG)pa };
    return MmMapIoSpace(p, sz, MmNonCached);
}

static uint32_t gdx_reg_read(void *ctx, unsigned off) { return mmio_read32(ctx, off); }
static void gdx_reg_write(void *ctx, unsigned off, uint32_t val) { mmio_write32(ctx, off, val); }
static void gdx_delay_us(void *ctx, unsigned us) { (void)ctx; KeStallExecutionProcessor(us); }

static void gdx_sleep_us(void *ctx, unsigned us) {
    (void)ctx;
    LARGE_INTEGER li;
    li.QuadPart = -(LONGLONG)us * 10LL;
    (void)KeDelayExecutionThread(KernelMode, FALSE, &li);
}

static void gdx_log_hex_bytes(const char *prefix, const uint8_t *buf, size_t len) {
    char line[256];
    size_t pos = 0;
    ws_append_str(line, sizeof(line), &pos, prefix);
    static const char kHex[] = "0123456789ABCDEF";
    for (size_t i = 0; i < len && pos + 4U < sizeof(line); ++i) {
        line[pos++] = kHex[(buf[i] >> 4) & 0xFU];
        line[pos++] = kHex[buf[i] & 0xFU];
        line[pos++] = ' ';
    }
    ws_append_str(line, sizeof(line), &pos, "\r\n");
    ws_log_write(GDX_LOG_PATH, line);
}

/* ---- RPMh VRM Power Rail Voting (ldob12 1.8V IOVDD + ldob14 3.2V AVDD) ---- */
static uint16_t gdx_le16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t gdx_le32(const uint8_t *p) { return (uint32_t)gdx_le16(p) | ((uint32_t)gdx_le16(p + 2) << 16); }

static uint32_t gdx_cmd_db_find(const uint8_t *db, size_t bytes, const char *name) {
    if (bytes < 144U || gdx_le32(db + 4) != 0x0c0330dbU) return 0U;
    uint8_t id[8] = {0};
    for (int i = 0; i < 8 && name[i]; i++) id[i] = (uint8_t)name[i];
    for (int s = 0; s < 8; s++) {
        const uint8_t *sl = db + 8 + 16 * s;
        if (!gdx_le16(sl)) break;
        size_t heads = 144U + gdx_le16(sl + 2);
        size_t count = gdx_le16(sl + 6);
        if (heads + count * 24U > bytes) return 0U;
        for (size_t e = 0; e < count; e++) {
            const uint8_t *en = db + heads + 24U * e;
            int eq = 1;
            for (int k = 0; k < 8; k++) if (en[k] != id[k]) { eq = 0; break; }
            if (eq) return gdx_le32(en + 16);
        }
    }
    return 0U;
}

static void gdx_rpmh_send_tcs2(volatile void *rsc, uint32_t drv_major, uint32_t addr, uint32_t val) {
    uint32_t tcs_base = 0x0D00U + GDX_RPMH_TCS_INDEX * GDX_RPMH_TCS_STRIDE;
    uint32_t irq_bit  = (1U << GDX_RPMH_TCS_INDEX);
    uint32_t wait     = tcs_base + ((drv_major >= 3U) ? 0x20U : 0x10U);
    uint32_t ctrl     = tcs_base + ((drv_major >= 3U) ? 0x24U : 0x14U);
    uint32_t cmden    = tcs_base + ((drv_major >= 3U) ? 0x2CU : 0x1CU);
    uint32_t msgid    = tcs_base + ((drv_major >= 3U) ? 0x34U : 0x30U);
    uint32_t caddr    = tcs_base + ((drv_major >= 3U) ? 0x38U : 0x34U);
    uint32_t cdata    = tcs_base + ((drv_major >= 3U) ? 0x3CU : 0x38U);

    mmio_write32(rsc, ctrl, 0U);
    mmio_write32(rsc, 0x0D08U, irq_bit);
    mmio_write32(rsc, msgid, 8U | (1U << 8) | (1U << 16));
    mmio_write32(rsc, caddr, addr);
    mmio_write32(rsc, cdata, val);
    mmio_write32(rsc, wait, 1U);
    mmio_write32(rsc, cmden, 1U);
    mmio_write32(rsc, ctrl, 1U << 16);
    mmio_write32(rsc, ctrl, (1U << 16) | (1U << 24));
    ws_sleep_ms(2U);
    mmio_write32(rsc, 0x0D08U, irq_bit);
    mmio_write32(rsc, ctrl, 0U);
    mmio_write32(rsc, cmden, 0U);
}

static uint32_t gdx_vote_touch_rails(void) {
    volatile void *cdb = gdx_map(SM8550_PA_CMD_DB, 0x20000U);
    volatile void *rsc = gdx_map(SM8550_PA_APPS_RSC, 0x3000U);
    uint32_t mask = 0U;
    if (cdb && rsc) {
        uint8_t *copy = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 0x20000U, 0x43584447U);
        if (copy) {
            for (uint32_t o = 0; o < 0x20000U; o += 4U) {
                uint32_t w = mmio_read32(cdb, o);
                copy[o + 0] = (uint8_t)(w & 0xFFU);
                copy[o + 1] = (uint8_t)((w >> 8) & 0xFFU);
                copy[o + 2] = (uint8_t)((w >> 16) & 0xFFU);
                copy[o + 3] = (uint8_t)((w >> 24) & 0xFFU);
            }
            uint32_t drv_major = (mmio_read32(rsc, 0U) >> 16) & 0xFFU;
            mmio_write32(rsc, 0x0D00U, mmio_read32(rsc, 0x0D00U) | (1U << GDX_RPMH_TCS_INDEX));

            /* IOVDD first: pm_humu_l12 = ldob12 @ 1800 mV, settle 5 ms */
            uint32_t a12 = gdx_cmd_db_find(copy, 0x20000U, "ldob12");
            if (a12) {
                gdx_rpmh_send_tcs2(rsc, drv_major, a12 + 8U, 7U);
                gdx_rpmh_send_tcs2(rsc, drv_major, a12,      1800U);
                gdx_rpmh_send_tcs2(rsc, drv_major, a12 + 4U, 1U);
                mask |= 1U;
            }
            ws_sleep_ms(5U);

            /* AVDD second: pm_humu_l14 = ldob14 @ 3200 mV, settle 15 ms */
            uint32_t a14 = gdx_cmd_db_find(copy, 0x20000U, "ldob14");
            if (a14) {
                gdx_rpmh_send_tcs2(rsc, drv_major, a14 + 8U, 7U);
                gdx_rpmh_send_tcs2(rsc, drv_major, a14,      3200U);
                gdx_rpmh_send_tcs2(rsc, drv_major, a14 + 4U, 1U);
                mask |= 2U;
            }
            ws_sleep_ms(15U);
            ExFreePoolWithTag(copy, 0x43584447U);
        }
    }
    if (rsc) MmUnmapIoSpace((PVOID)rsc, 0x3000U);
    if (cdb) MmUnmapIoSpace((PVOID)cdb, 0x20000U);
    return mask;
}

/* ---- GENI SPI DMA & IRQ Plumbing ---- */
static void gdx_spi_irq_arm(void *ctx) {
    GDX_DEV_EXT *ext = (GDX_DEV_EXT *)ctx;
    LARGE_INTEGER zero = { .QuadPart = 0 };
    (void)KeWaitForSingleObject(&ext->spi_done_ev, Executive, KernelMode, FALSE, &zero);
}

static int gdx_spi_irq_wait(void *ctx, unsigned timeout_ms) {
    GDX_DEV_EXT *ext = (GDX_DEV_EXT *)ctx;
    LARGE_INTEGER timeout;
    timeout.QuadPart = -(LONGLONG)timeout_ms * 10000LL;
    NTSTATUS st = KeWaitForSingleObject(&ext->spi_done_ev, Executive, KernelMode, FALSE, &timeout);
    return st == STATUS_SUCCESS ? 0 : GENI_ERR_TIMEOUT;
}

static VOID GdxSpiDpc(PKDPC Dpc, PVOID DeferredContext, PVOID Arg1, PVOID Arg2) {
    (void)Dpc; (void)Arg1; (void)Arg2;
    GDX_DEV_EXT *ext = (GDX_DEV_EXT *)DeferredContext;
    KeSetEvent(&ext->spi_done_ev, IO_KEYBOARD_INCREMENT, FALSE);
}

static BOOLEAN GdxSpiIsr(PKINTERRUPT Interrupt, PVOID ServiceContext) {
    (void)Interrupt;
    GDX_DEV_EXT *ext = (GDX_DEV_EXT *)ServiceContext;
    int rc = geni_spi_handle_irq(&ext->spi);
    if (rc > 0) {
        __atomic_fetch_add(&ext->spi_irq_count, 1U, __ATOMIC_RELAXED);
        if (rc == 2) KeInsertQueueDpc(&ext->spi_dpc, NULL, NULL);
    }
    return TRUE;
}

static void gdx_cache_range(void *p, size_t len, int op) {
    uint64_t ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    size_t line = (size_t)4U << ((ctr >> 16) & 15U);
    uintptr_t a = (uintptr_t)p & ~(line - 1U);
    uintptr_t end = (uintptr_t)p + len;
    for (; a < end; a += line) {
        if (op == 0)      __asm__ volatile("dc cvac, %0"  :: "r"(a) : "memory");
        else if (op == 1) __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
        else              __asm__ volatile("dc ivac, %0"  :: "r"(a) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}
static void gdx_dma_clean(void *ctx, void *p, size_t len)       { (void)ctx; gdx_cache_range(p, len, 0); }
static void gdx_dma_clean_inval(void *ctx, void *p, size_t len) { (void)ctx; gdx_cache_range(p, len, 1); }
static void gdx_dma_inval(void *ctx, void *p, size_t len)       { (void)ctx; gdx_cache_range(p, len, 2); }

static BOOLEAN gdx_prepare_dma(GDX_DEV_EXT *ext) {
    PHYSICAL_ADDRESS zero = { .QuadPart = 0 };
    PHYSICAL_ADDRESS highest = { .QuadPart = 0xFFFFFFFFLL };
    ext->dma_buffer = (uint8_t *)MmAllocateContiguousMemorySpecifyCache(
        2U * GDX_DMA_BYTES, zero, highest, zero, MmCached);
    if (!ext->dma_buffer) return FALSE;

    uint64_t phys = (uint64_t)MmGetPhysicalAddress(ext->dma_buffer).QuadPart;
    volatile void *smmu = gdx_map(TB_APPS_SMMU_BASE, TB_APPS_SMMU_SIZE);
    if (!phys || !smmu) {
        if (smmu) MmUnmapIoSpace((PVOID)smmu, TB_APPS_SMMU_SIZE);
        return FALSE;
    }

    struct smmu_io io = { (void *)smmu, gdx_reg_read, gdx_reg_write };
    struct smmu_plan plan = smmu_plan_bypass(&io, TB_QUP_SMMU_SID, phys, 2U * GDX_DMA_BYTES);
    const char *err = smmu_configure_bypass(&io, &plan, TB_QUP_SMMU_SID);
    MmUnmapIoSpace((PVOID)smmu, TB_APPS_SMMU_SIZE);
    if (err) {
        ws_log_write(GDX_LOG_PATH, "gdx_prepare_dma: smmu_configure_bypass FAIL\r\n");
        return FALSE;
    }

    ext->spi.use_dma = 1;
    ext->spi.dma.ctx = ext;
    ext->spi.dma.tx_virt = ext->dma_buffer;
    ext->spi.dma.rx_virt = ext->dma_buffer + GDX_DMA_BYTES;
    ext->spi.dma.tx_phys = phys;
    ext->spi.dma.rx_phys = phys + GDX_DMA_BYTES;
    ext->spi.dma.size = GDX_DMA_BYTES;
    ext->spi.dma.clean = gdx_dma_clean;
    ext->spi.dma.clean_inval = gdx_dma_clean_inval;
    ext->spi.dma.inval = gdx_dma_inval;
    return TRUE;
}

static BOOLEAN gdx_reinit_spi_hw(GDX_DEV_EXT *ext) {
    if (!ext->spi_va || !ext->wrapper_va || !ext->gcc_va) return FALSE;
    if (geni_spi_init(&ext->spi)) return FALSE;
    uint64_t rates[TB_DFS_LEVELS];
    for (unsigned l = 0; l < TB_DFS_LEVELS; ++l) {
        uint32_t cfg = mmio_read32(ext->gcc_va, TB_S4_RCG + TB_RCG_PERF_CFG(l));
        uint32_t m   = mmio_read32(ext->gcc_va, TB_S4_RCG + TB_RCG_PERF_M(l));
        uint32_t n   = mmio_read32(ext->gcc_va, TB_S4_RCG + TB_RCG_PERF_N(l));
        rates[l] = tb_dfs_level_hz(cfg, m, n);
    }
    struct tb_clock_choice choice = {0};
    return tb_choose_clock(rates, TB_DFS_LEVELS, ext->spi.oversampling, GDX_SPI_HZ, &choice) == 0
        && geni_spi_set_clock(&ext->spi, GDX_SPI_HZ, (unsigned)choice.sclk_hz, choice.level) == 0
        && geni_spi_setup(&ext->spi, TB_SPI_MODE, 0) == 0;
}

static BOOLEAN gdx_prepare_spi(GDX_DEV_EXT *ext) {
    ext->spi_va = gdx_map(TB_SE_BASE, TB_SE_SIZE);
    ext->wrapper_va = gdx_map(TB_QUP_WRAPPER_BASE, GDX_WRAPPER_SIZE);
    if (!ext->spi_va || !ext->wrapper_va) return FALSE;

    for (size_t k = 0; k < sizeof(ext->spi); k++) ((volatile uint8_t *)&ext->spi)[k] = 0;
    ext->spi.se = (struct geni_io){ (void *)ext->spi_va, gdx_reg_read, gdx_reg_write, gdx_delay_us };
    ext->spi.wrapper = (struct geni_io){ (void *)ext->wrapper_va, gdx_reg_read, gdx_reg_write, gdx_delay_us };
    ext->spi.poll_limit = 100000;
    ext->spi.poll_only = 1;
    if (geni_spi_read_info(&ext->spi) || ext->spi.info.protocol != GENI_PROTO_SPI) {
        char line[128]; size_t pos = 0;
        ws_append_str(line, sizeof(line), &pos, "gdx_prepare_spi: bad GENI proto=");
        ws_append_u64(line, sizeof(line), &pos, ext->spi.info.protocol, 0);
        ws_append_str(line, sizeof(line), &pos, "\r\n");
        ws_log_write(GDX_LOG_PATH, line);
        return FALSE;
    }
    if (ext->spi.info.fifo_disabled && !gdx_prepare_dma(ext)) {
        ws_log_write(GDX_LOG_PATH, "gdx_prepare_spi: fifo_disabled & DMA init failed\r\n");
        return FALSE;
    }
    return gdx_reinit_spi_hw(ext);
}

/* ---- Goodix Berlin SPI Read/Write Helpers ---- */
static int gdx_spi_read(GDX_DEV_EXT *ext, uint32_t addr, uint8_t *out, size_t len) {
    size_t prefix = 5U + ext->dummy_len;
    size_t total = prefix + len;
    if (!ext->tx_buf || !ext->rx_buf || total > 2048U) return -1;

    ext->tx_buf[0] = GDX_SPI_READ_FLAG;
    ext->tx_buf[1] = (uint8_t)((addr >> 24) & 0xFFU);
    ext->tx_buf[2] = (uint8_t)((addr >> 16) & 0xFFU);
    ext->tx_buf[3] = (uint8_t)((addr >> 8) & 0xFFU);
    ext->tx_buf[4] = (uint8_t)(addr & 0xFFU);
    for (size_t i = 0; i < ext->dummy_len; ++i) ext->tx_buf[5U + i] = 0xFFU;
    for (size_t i = 0; i < len; ++i) ext->tx_buf[prefix + i] = 0x00U;

    int rc = geni_spi_transfer(&ext->spi, ext->tx_buf, ext->rx_buf, total, 0);
    if (rc != 0) {
        __atomic_fetch_add(&ext->spi_err_count, 1U, __ATOMIC_RELAXED);
        return rc;
    }
    for (size_t i = 0; i < len; ++i) out[i] = ext->rx_buf[prefix + i];
    return 0;
}

static int gdx_spi_write(GDX_DEV_EXT *ext, uint32_t addr, const uint8_t *data, size_t len) {
    size_t total = 5U + len;
    if (!ext->tx_buf || total > 2048U) return -1;

    ext->tx_buf[0] = GDX_SPI_WRITE_FLAG;
    ext->tx_buf[1] = (uint8_t)((addr >> 24) & 0xFFU);
    ext->tx_buf[2] = (uint8_t)((addr >> 16) & 0xFFU);
    ext->tx_buf[3] = (uint8_t)((addr >> 8) & 0xFFU);
    ext->tx_buf[4] = (uint8_t)(addr & 0xFFU);
    for (size_t i = 0; i < len; ++i) ext->tx_buf[5U + i] = data[i];

    int rc = geni_spi_transfer(&ext->spi, ext->tx_buf, NULL, total, 0);
    if (rc != 0) {
        __atomic_fetch_add(&ext->spi_err_count, 1U, __ATOMIC_RELAXED);
    }
    return rc;
}

static BOOLEAN gdx_checksum_valid(const uint8_t *data, size_t size) {
    if (size < GDX_CHECKSUM_SIZE) return FALSE;
    uint32_t sum = 0U;
    for (size_t i = 0; i < size - GDX_CHECKSUM_SIZE; ++i) sum += data[i];
    uint16_t expected = gdx_le16(&data[size - GDX_CHECKSUM_SIZE]);
    return ((uint16_t)sum) == expected;
}

static BOOLEAN gdx_is_dummy_data(const uint8_t *data, size_t size) {
    for (size_t i = 0; i < size; ++i) {
        if (data[i] > 0x00U && data[i] < 0xFFU) return FALSE;
    }
    return TRUE;
}

static BOOLEAN gdx_dev_confirm(GDX_DEV_EXT *ext) {
    uint8_t tx[8], rx[8];
    for (int i = 0; i < 8; ++i) tx[i] = GDX_DEV_CONFIRM_VAL;
    for (int retry = 0; retry < 4; ++retry) {
        if (gdx_spi_write(ext, GDX_BOOTOPTION_ADDR, tx, sizeof(tx)) != 0) return FALSE;
        for (int i = 0; i < 8; ++i) rx[i] = 0;
        if (gdx_spi_read(ext, GDX_BOOTOPTION_ADDR, rx, sizeof(rx)) != 0) return FALSE;
        BOOLEAN match = TRUE;
        for (int i = 0; i < 8; ++i) if (rx[i] != GDX_DEV_CONFIRM_VAL) { match = FALSE; break; }
        if (match) return TRUE;
        ws_sleep_ms(5U);
    }
    gdx_log_hex_bytes("dev_confirm RX mismatch: ", rx, sizeof(rx));
    return FALSE;
}

static void gdx_hw_reset(GDX_DEV_EXT *ext) {
    /* GPIO 24 is hardware RST_N (active-low): drive LOW 10 ms, then HIGH */
    sm8550_gpio_cfg(ext->tlmm_va, GDX_GPIO_RESET, 0U, 2U, TLMM_PULL_NONE, TRUE);
    sm8550_gpio_write(ext->tlmm_va, GDX_GPIO_RESET, FALSE);
    ws_sleep_ms(10U);
    sm8550_gpio_write(ext->tlmm_va, GDX_GPIO_RESET, TRUE);
    ws_sleep_ms(5U);
}

static BOOLEAN gdx_parse_ic_info(GDX_DEV_EXT *ext, const uint8_t *data, uint16_t length) {
    size_t off = 0U;
    off += sizeof(uint16_t);                    /* length */
    off += sizeof(GDX_IC_INFO_VERSION);         /* 16 */
    off += sizeof(GDX_IC_INFO_FEATURE);         /* 10 */
    off += 4U;                                  /* drv_num, sen_num, button_num, force_num */
    if (off >= length) return FALSE;

    for (int p = 0; p < 5; ++p) {
        uint8_t num = data[off++];
        off += (size_t)num * sizeof(uint16_t);
        if (off >= length) return FALSE;
    }
    if (off + sizeof(GDX_IC_INFO_MISC) > length) return FALSE;

    const GDX_IC_INFO_MISC *misc = (const GDX_IC_INFO_MISC *)&data[off];
    ext->cmd_addr = misc->cmd_addr;
    ext->touch_data_addr = misc->touch_data_addr;
    return ext->touch_data_addr != 0U;
}

static BOOLEAN gdx_read_ic_info(GDX_DEV_EXT *ext) {
    uint8_t *buf = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, GDX_IC_INFO_MAX_LEN, 0x49584447U);
    if (!buf) return FALSE;

    BOOLEAN ok = FALSE;
    for (int attempt = 0; attempt < 5 && !ok; ++attempt) {
        uint8_t len_raw[2] = {0, 0};
        if (gdx_spi_read(ext, ext->ic_info_addr, len_raw, 2U) != 0) {
            ws_sleep_ms(25U);
            continue;
        }
        uint16_t length = gdx_le16(len_raw);
        if (length < 64U || length >= GDX_IC_INFO_MAX_LEN) {
            char line[128]; size_t pos = 0;
            ws_append_str(line, sizeof(line), &pos, "ic_info bad len=0x");
            ws_append_u64(line, sizeof(line), &pos, length, 1);
            ws_append_str(line, sizeof(line), &pos, "\r\n");
            ws_log_write(GDX_LOG_PATH, line);
            ws_sleep_ms(25U);
            continue;
        }
        if (gdx_spi_read(ext, ext->ic_info_addr, buf, length) != 0) {
            ws_sleep_ms(25U);
            continue;
        }
        if (gdx_is_dummy_data(buf, length)) {
            ws_log_write(GDX_LOG_PATH, "ic_info dummy data\r\n");
            ws_sleep_ms(25U);
            continue;
        }
        if (!gdx_checksum_valid(buf, length)) {
            ws_log_write(GDX_LOG_PATH, "ic_info checksum error\r\n");
            gdx_log_hex_bytes("ic_info head: ", buf, 32U);
            ws_sleep_ms(25U);
            continue;
        }
        if (gdx_parse_ic_info(ext, buf, length)) {
            char line[160]; size_t pos = 0;
            ws_append_str(line, sizeof(line), &pos, "ic_info OK len=");
            ws_append_u64(line, sizeof(line), &pos, length, 0);
            ws_append_str(line, sizeof(line), &pos, " touch_addr=0x");
            ws_append_u64(line, sizeof(line), &pos, ext->touch_data_addr, 1);
            ws_append_str(line, sizeof(line), &pos, " cmd_addr=0x");
            ws_append_u64(line, sizeof(line), &pos, ext->cmd_addr, 1);
            ws_append_str(line, sizeof(line), &pos, "\r\n");
            ws_log_write(GDX_LOG_PATH, line);
            ok = TRUE;
        }
    }
    ExFreePoolWithTag(buf, 0x49584447U);
    return ok;
}

/* Goodix Berlin command protocol (verified from K60 Pro goodix_core.ko: brl_send_cmd / goodix_htc_enable) */
static BOOLEAN gdx_send_cmd(GDX_DEV_EXT *ext, uint8_t cmd_id, uint8_t data0) {
    if (!ext->cmd_addr) return FALSE;
    uint8_t tx[16];
    uint8_t rx[16];
    for (int i = 0; i < 16; ++i) tx[i] = 0U;
    tx[2] = 0x05U; /* len = 5 (len + cmd + data0 + csum16) */
    tx[3] = cmd_id;
    tx[4] = data0;
    uint16_t csum = (uint16_t)(tx[2] + tx[3] + tx[4]);
    tx[5] = (uint8_t)(csum & 0xFFU);
    tx[6] = (uint8_t)((csum >> 8) & 0xFFU);

    uint8_t last_ack = 0U;
    for (int retry = 0; retry < 6; ++retry) {
        if (gdx_spi_write(ext, ext->cmd_addr, tx, 16U) != 0) {
            ws_sleep_ms(2U);
            continue;
        }
        for (int poll = 0; poll < 8; ++poll) {
            ws_sleep_ms(2U);
            for (int k = 0; k < 16; ++k) rx[k] = 0U;
            if (gdx_spi_read(ext, ext->cmd_addr, rx, 16U) != 0) continue;
            last_ack = rx[1];
            if (last_ack == 0x80U) {
                char line[128]; size_t pos = 0;
                ws_append_str(line, sizeof(line), &pos, "cmd 0x");
                ws_append_u64(line, sizeof(line), &pos, cmd_id, 1);
                ws_append_str(line, sizeof(line), &pos, "(0x");
                ws_append_u64(line, sizeof(line), &pos, data0, 1);
                ws_append_str(line, sizeof(line), &pos, ") OK ack=0x80\r\n");
                ws_log_write(GDX_LOG_PATH, line);
                return TRUE;
            }
            if (last_ack == 0x03U) {
                ws_sleep_ms(10U);
                break;
            }
        }
    }
    char line[128]; size_t pos = 0;
    ws_append_str(line, sizeof(line), &pos, "cmd 0x");
    ws_append_u64(line, sizeof(line), &pos, cmd_id, 1);
    ws_append_str(line, sizeof(line), &pos, "(0x");
    ws_append_u64(line, sizeof(line), &pos, data0, 1);
    ws_append_str(line, sizeof(line), &pos, ") FAIL last_ack=0x");
    ws_append_u64(line, sizeof(line), &pos, last_ack, 1);
    ws_append_str(line, sizeof(line), &pos, "\r\n");
    ws_log_write(GDX_LOG_PATH, line);
    return FALSE;
}

static BOOLEAN gdx_send_cmd2(GDX_DEV_EXT *ext, uint8_t cmd_id, uint8_t data0, uint8_t data1) {
    if (!ext->cmd_addr) return FALSE;
    uint8_t tx[16];
    uint8_t rx[16];
    for (int i = 0; i < 16; ++i) tx[i] = 0U;
    tx[2] = 0x06U; /* len = 6 (len + cmd + data0 + data1 + csum16) */
    tx[3] = cmd_id;
    tx[4] = data0;
    tx[5] = data1;
    uint16_t csum = (uint16_t)(tx[2] + tx[3] + tx[4] + tx[5]);
    tx[6] = (uint8_t)(csum & 0xFFU);
    tx[7] = (uint8_t)((csum >> 8) & 0xFFU);

    uint8_t last_ack = 0U;
    for (int retry = 0; retry < 6; ++retry) {
        if (gdx_spi_write(ext, ext->cmd_addr, tx, 16U) != 0) {
            ws_sleep_ms(2U);
            continue;
        }
        for (int poll = 0; poll < 8; ++poll) {
            ws_sleep_ms(2U);
            for (int k = 0; k < 16; ++k) rx[k] = 0U;
            if (gdx_spi_read(ext, ext->cmd_addr, rx, 16U) != 0) continue;
            last_ack = rx[1];
            if (last_ack == 0x80U) {
                char line[128]; size_t pos = 0;
                ws_append_str(line, sizeof(line), &pos, "cmd2 0x");
                ws_append_u64(line, sizeof(line), &pos, cmd_id, 1);
                ws_append_str(line, sizeof(line), &pos, "(0x");
                ws_append_u64(line, sizeof(line), &pos, data0, 1);
                ws_append_str(line, sizeof(line), &pos, ",0x");
                ws_append_u64(line, sizeof(line), &pos, data1, 1);
                ws_append_str(line, sizeof(line), &pos, ") OK ack=0x80\r\n");
                ws_log_write(GDX_LOG_PATH, line);
                return TRUE;
            }
            if (last_ack == 0x03U) {
                ws_sleep_ms(10U);
                break;
            }
        }
    }
    char line[128]; size_t pos = 0;
    ws_append_str(line, sizeof(line), &pos, "cmd2 0x");
    ws_append_u64(line, sizeof(line), &pos, cmd_id, 1);
    ws_append_str(line, sizeof(line), &pos, "(0x");
    ws_append_u64(line, sizeof(line), &pos, data0, 1);
    ws_append_str(line, sizeof(line), &pos, ",0x");
    ws_append_u64(line, sizeof(line), &pos, data1, 1);
    ws_append_str(line, sizeof(line), &pos, ") FAIL last_ack=0x");
    ws_append_u64(line, sizeof(line), &pos, last_ack, 1);
    ws_append_str(line, sizeof(line), &pos, "\r\n");
    ws_log_write(GDX_LOG_PATH, line);
    return FALSE;
}

static void gdx_enable_coord_mode(GDX_DEV_EXT *ext) {
    /* Exact inverse of goodix_htc_enable(1): disable THP raw frames (0x90, 0x00), enable coord mode (0x91, 0x81) */
    (void)gdx_send_cmd(ext, 0x90U, 0x00U);
    ws_sleep_ms(5U);
    (void)gdx_send_cmd(ext, 0x91U, 0x81U);
    ws_sleep_ms(5U);
    uint8_t zero = 0U;
    (void)gdx_spi_write(ext, ext->touch_data_addr, &zero, 1U);
}

static BOOLEAN gdx_probe_ic(GDX_DEV_EXT *ext) {
    /* Try Berlin-D (GT9916: dummy=3, fw=0x10014, ic_info=0x10070) first, fallback Berlin-A (dummy=4) */
    ext->dummy_len    = GDX_DUMMY_LEN_D;
    ext->fw_ver_addr  = GDX_FW_VER_ADDR_D;
    ext->ic_info_addr = GDX_IC_INFO_ADDR_D;

    gdx_hw_reset(ext);
    BOOLEAN confirmed = gdx_dev_confirm(ext);
    if (!confirmed) {
        ws_log_write(GDX_LOG_PATH, "Berlin-D dev_confirm failed; trying Berlin-A (dummy=4)\r\n");
        ext->dummy_len    = GDX_DUMMY_LEN_A;
        ext->fw_ver_addr  = GDX_FW_VER_ADDR_A;
        ext->ic_info_addr = GDX_IC_INFO_ADDR_A;
        gdx_hw_reset(ext);
        confirmed = gdx_dev_confirm(ext);
        if (!confirmed) {
            /* Restore Berlin-D defaults and wait 100ms in case IC was already booting */
            ext->dummy_len    = GDX_DUMMY_LEN_D;
            ext->fw_ver_addr  = GDX_FW_VER_ADDR_D;
            ext->ic_info_addr = GDX_IC_INFO_ADDR_D;
        }
    }
    /* Vendor waits 100 ms for onboard flash firmware to finish booting */
    ws_sleep_ms(110U);

    if (gdx_spi_read(ext, ext->fw_ver_addr, (uint8_t *)&ext->fw_ver, sizeof(ext->fw_ver)) == 0) {
        BOOLEAN fw_ok = gdx_checksum_valid((const uint8_t *)&ext->fw_ver, sizeof(ext->fw_ver));
        char line[160]; size_t pos = 0;
        ws_append_str(line, sizeof(line), &pos, "fw_ver csum=");
        ws_append_u64(line, sizeof(line), &pos, fw_ok ? 1U : 0U, 0);
        ws_append_str(line, sizeof(line), &pos, " dummy=");
        ws_append_u64(line, sizeof(line), &pos, ext->dummy_len, 0);
        ws_append_str(line, sizeof(line), &pos, " sensor=");
        ws_append_u64(line, sizeof(line), &pos, ext->fw_ver.sensor_id, 0);
        ws_append_str(line, sizeof(line), &pos, " rom=");
        for (int i = 0; i < 6 && pos + 2U < sizeof(line); ++i) {
            char c = (char)ext->fw_ver.rom_pid[i];
            line[pos++] = (c >= 0x20 && c <= 0x7E) ? c : '.';
        }
        ws_append_str(line, sizeof(line), &pos, " patch=");
        for (int i = 0; i < 8 && pos + 2U < sizeof(line); ++i) {
            char c = (char)ext->fw_ver.patch_pid[i];
            line[pos++] = (c >= 0x20 && c <= 0x7E) ? c : '.';
        }
        ws_append_str(line, sizeof(line), &pos, "\r\n");
        ws_log_write(GDX_LOG_PATH, line);
    }

    if (!gdx_read_ic_info(ext)) {
        /* Try switching dummy length once more if ic_info failed */
        ext->dummy_len    = (ext->dummy_len == GDX_DUMMY_LEN_D) ? GDX_DUMMY_LEN_A : GDX_DUMMY_LEN_D;
        ext->ic_info_addr = (ext->dummy_len == GDX_DUMMY_LEN_D) ? GDX_IC_INFO_ADDR_D : GDX_IC_INFO_ADDR_A;
        if (!gdx_read_ic_info(ext)) {
            ws_log_write(GDX_LOG_PATH, "gdx_probe_ic: FAILED to read valid ic_info\r\n");
            return FALSE;
        }
    }

    /* Switch Xiaomi GT9916R from default THP raw-frame mode into native on-chip Coordinate Mode */
    gdx_enable_coord_mode(ext);
    return TRUE;
}

/* ---- HID Report Emission ---- */
static BOOLEAN gdx_submit_raw_report(GDX_DEV_EXT *ext, const uint8_t *pkt, size_t len) {
    PIRP irp = hid_take_read(&ext->read, FALSE);
    if (!irp) return FALSE;
    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(irp);
    ULONG out_len = sl->Parameters.DeviceIoControl.OutputBufferLength;
    if (irp->UserBuffer && out_len >= len) {
        uint8_t *dst = (uint8_t *)irp->UserBuffer;
        for (size_t i = 0; i < len; ++i) dst[i] = pkt[i];
        hid_complete_irp(irp, STATUS_SUCCESS, len);
        return TRUE;
    }
    hid_complete_irp(irp, STATUS_BUFFER_TOO_SMALL, 0);
    return FALSE;
}

static void gdx_emit_system_wake(GDX_DEV_EXT *ext, uint8_t gesture_code) {
    /* Strictly emit System Power Down (0x81) ONLY while display is OFF to wake Modern Standby */
    if (!__atomic_load_n(&ext->display_off, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&ext->in_d3, __ATOMIC_ACQUIRE)) {
        return;
    }
    uint64_t now = gdx_now_ms();
    if (ext->last_wake_ms != 0ULL && now >= ext->last_wake_ms && (now - ext->last_wake_ms) < 1500ULL) {
        return;
    }
    ext->last_wake_ms = now;
    if (gesture_code == GDX_GESTURE_DOUBLE_TAP) {
        __atomic_fetch_add(&ext->double_tap_wake_count, 1U, __ATOMIC_RELAXED);
    } else if (gesture_code == GDX_GESTURE_FOD_DOWN) {
        __atomic_fetch_add(&ext->fod_wake_count, 1U, __ATOMIC_RELAXED);
    }
    uint8_t press[2] = { GDX_REPORT_ID_WAKE, 0x01U };
    uint8_t rel[2]   = { GDX_REPORT_ID_WAKE, 0x00U };
    BOOLEAN hid_ok = gdx_submit_raw_report(ext, press, sizeof(press));
    if (hid_ok) {
        ws_sleep_ms(30U);
        (void)gdx_submit_raw_report(ext, rel, sizeof(rel));
    }
    PoSetSystemState(GDX_ES_SYSTEM_REQUIRED | GDX_ES_DISPLAY_REQUIRED);
    {
        char line[128]; size_t pos = 0;
        ws_append_str(line, sizeof(line), &pos, "Wake emitted gesture=0x");
        ws_append_u64(line, sizeof(line), &pos, gesture_code, 1);
        ws_append_str(line, sizeof(line), &pos, " hid=");
        ws_append_u64(line, sizeof(line), &pos, hid_ok ? 1U : 0U, 0);
        ws_append_str(line, sizeof(line), &pos, "\r\n");
        ws_log_write(GDX_LOG_PATH, line);
    }
}

static void gdx_submit_hid_report(GDX_DEV_EXT *ext, const GDX_HID_TOUCH_REPORT *rep) {
    PIRP irp = hid_take_read(&ext->read, FALSE);
    if (!irp) return;
    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(irp);
    ULONG out_len = sl->Parameters.DeviceIoControl.OutputBufferLength;
    if (irp->UserBuffer && out_len >= sizeof(*rep)) {
        uint8_t *dst = (uint8_t *)irp->UserBuffer;
        const uint8_t *src = (const uint8_t *)rep;
        for (size_t i = 0; i < sizeof(*rep); ++i) dst[i] = src[i];
        hid_complete_irp(irp, STATUS_SUCCESS, sizeof(*rep));
        __atomic_fetch_add(&ext->touch_reports_sent, 1U, __ATOMIC_RELAXED);
    } else {
        hid_complete_irp(irp, STATUS_BUFFER_TOO_SMALL, 0);
    }
}

static void gdx_release_all_contacts(GDX_DEV_EXT *ext) {
    GDX_HID_TOUCH_REPORT rep;
    for (size_t i = 0; i < sizeof(rep); ++i) ((uint8_t *)&rep)[i] = 0;
    rep.report_id = GDX_REPORT_ID_TOUCH;
    uint8_t out_n = 0U;
    for (uint8_t id = 0; id < GDX_MAX_TOUCH; ++id) {
        if (ext->slots[id].active) {
            rep.contacts[out_n].flags = 0x04U; /* Confidence=1, Tip=0, InRange=0 */
            rep.contacts[out_n].contact_id = id;
            rep.contacts[out_n].x = ext->slots[id].x;
            rep.contacts[out_n].y = ext->slots[id].y;
            out_n++;
            ext->slots[id].active = FALSE;
        }
    }
    if (out_n > 0U) {
        rep.scan_time = hid_scan_time_100us();
        rep.contact_count = out_n;
        gdx_submit_hid_report(ext, &rep);
    }
}

static void gdx_process_event(GDX_DEV_EXT *ext) {
    uint8_t ev[GDX_EVENT_MAX_LEN];
    if (gdx_spi_read(ext, ext->touch_data_addr, ev, GDX_EVENT_HEAD_READ_LEN) != 0) {
        return;
    }

    const GDX_RAW_HEADER *hdr = (const GDX_RAW_HEADER *)ev;
    if (hdr->status == 0U) return;

    if (!gdx_checksum_valid(ev, GDX_HEADER_SIZE)) {
        __atomic_fetch_add(&ext->csum_err_count, 1U, __ATOMIC_RELAXED);
        uint8_t z = 0U;
        (void)gdx_spi_write(ext, ext->touch_data_addr, &z, 1U);
        return;
    }

    if (hdr->status & GDX_TOUCH_EVENT) {
        uint8_t touch_num = hdr->request_type & 0x0FU;
        if (touch_num <= GDX_MAX_TOUCH) {
            BOOLEAN ok = TRUE;
            if (touch_num > 2U) {
                size_t extra_off = 2U * GDX_TOUCH_SIZE + GDX_CHECKSUM_SIZE; /* 18 */
                size_t extra_len = (size_t)(touch_num - 2U) * GDX_TOUCH_SIZE;
                if (gdx_spi_read(ext, ext->touch_data_addr + GDX_HEADER_SIZE + (uint32_t)extra_off,
                                 &ev[GDX_HEADER_SIZE + extra_off], extra_len) != 0) {
                    ok = FALSE;
                }
            }
            if (ok && touch_num > 0U) {
                size_t data_len = (size_t)touch_num * GDX_TOUCH_SIZE + GDX_CHECKSUM_SIZE;
                if (!gdx_checksum_valid(&ev[GDX_HEADER_SIZE], data_len)) {
                    __atomic_fetch_add(&ext->csum_err_count, 1U, __ATOMIC_RELAXED);
                    ok = FALSE;
                }
            }
            if (ok) {
                GDX_SLOT_STATE cur[GDX_MAX_TOUCH];
                for (uint8_t id = 0; id < GDX_MAX_TOUCH; ++id) cur[id].active = FALSE;

                const GDX_RAW_TOUCH *pts = (const GDX_RAW_TOUCH *)&ev[GDX_HEADER_SIZE];
                for (uint8_t i = 0; i < touch_num; ++i) {
                    uint8_t type = pts[i].status & 0x0FU;
                    if (type == GDX_POINT_TYPE_STYLUS || type == GDX_POINT_TYPE_STYLUS_HOVER) continue;
                    uint8_t id = (pts[i].status >> 4) & 0x0FU;
                    if (id >= GDX_MAX_TOUCH) continue;
                    uint16_t x = pts[i].x;
                    uint16_t y = pts[i].y;
                    if (x > GDX_MAX_X) x = GDX_MAX_X;
                    if (y > GDX_MAX_Y) y = GDX_MAX_Y;
                    cur[id].active = TRUE;
                    cur[id].x = x;
                    cur[id].y = y;
                }

                /* Build Windows parallel HID touch report: active + newly-lifted contacts */
                GDX_HID_TOUCH_REPORT rep;
                for (size_t i = 0; i < sizeof(rep); ++i) ((uint8_t *)&rep)[i] = 0;
                rep.report_id = GDX_REPORT_ID_TOUCH;
                uint8_t out_n = 0U;

                for (uint8_t id = 0; id < GDX_MAX_TOUCH; ++id) {
                    if (cur[id].active) {
                        rep.contacts[out_n].flags = 0x07U; /* Tip=1, InRange=1, Confidence=1 */
                        rep.contacts[out_n].contact_id = id;
                        rep.contacts[out_n].x = cur[id].x;
                        rep.contacts[out_n].y = cur[id].y;
                        out_n++;
                        ext->slots[id] = cur[id];
                    } else if (ext->slots[id].active) {
                        rep.contacts[out_n].flags = 0x04U; /* Tip=0, InRange=0, Confidence=1 (lift) */
                        rep.contacts[out_n].contact_id = id;
                        rep.contacts[out_n].x = ext->slots[id].x;
                        rep.contacts[out_n].y = ext->slots[id].y;
                        out_n++;
                        ext->slots[id].active = FALSE;
                    }
                }

                ULONG fc = __atomic_fetch_add(&ext->frame_count, 1U, __ATOMIC_RELAXED) + 1U;
                if (fc <= 5U && out_n > 0U) {
                    char line[160]; size_t pos = 0;
                    ws_append_str(line, sizeof(line), &pos, "Touch frame#");
                    ws_append_u64(line, sizeof(line), &pos, fc, 0);
                    ws_append_str(line, sizeof(line), &pos, " n=");
                    ws_append_u64(line, sizeof(line), &pos, out_n, 0);
                    ws_append_str(line, sizeof(line), &pos, " id=");
                    ws_append_u64(line, sizeof(line), &pos, rep.contacts[0].contact_id, 0);
                    ws_append_str(line, sizeof(line), &pos, " fl=");
                    ws_append_u64(line, sizeof(line), &pos, rep.contacts[0].flags, 1);
                    ws_append_str(line, sizeof(line), &pos, " x=");
                    ws_append_u64(line, sizeof(line), &pos, rep.contacts[0].x, 0);
                    ws_append_str(line, sizeof(line), &pos, " y=");
                    ws_append_u64(line, sizeof(line), &pos, rep.contacts[0].y, 0);
                    ws_append_str(line, sizeof(line), &pos, "\r\n");
                    ws_log_write(GDX_LOG_PATH, line);
                }

                if (out_n > 0U) {
                    rep.scan_time = hid_scan_time_100us();
                    rep.contact_count = out_n;
                    gdx_submit_hid_report(ext, &rep);
                }
            }
        }
    }

    if ((hdr->status & GDX_REQUEST_EVENT) && hdr->request_type == GDX_REQUEST_CODE_RESET) {
        ws_log_write(GDX_LOG_PATH, "Goodix requested HW reset\r\n");
        gdx_release_all_contacts(ext);
        gdx_hw_reset(ext);
        ws_sleep_ms(110U);
        gdx_enable_coord_mode(ext);
    }

    /* Always clear event status byte so IC can signal next frame */
    uint8_t zero = 0U;
    (void)gdx_spi_write(ext, ext->touch_data_addr, &zero, 1U);
}

static void gdx_enter_gesture_mode(GDX_DEV_EXT *ext) {
    if (__atomic_load_n(&ext->gesture_active, __ATOMIC_ACQUIRE)) return;
    BOOLEAN dt  = (__atomic_load_n(&ext->double_tap_wake, __ATOMIC_ACQUIRE) != 0);
    BOOLEAN fod = (__atomic_load_n(&ext->fod_zone_wake, __ATOMIC_ACQUIRE) != 0);
    if (!dt && !fod) return;

    gdx_release_all_contacts(ext);
    /* Xiaomi SM8550 GT9916 brl_gesture(): cmd 0xA6, len 6, data0=(dt?0x00:0x80), data1=(fod?0x00:0x10) */
    uint8_t d0 = dt  ? 0x00U : 0x80U;
    uint8_t d1 = fod ? 0x00U : 0x10U;
    BOOLEAN ok = gdx_send_cmd2(ext, GDX_GESTURE_CMD, d0, d1);
    uint8_t z = 0U;
    (void)gdx_spi_write(ext, ext->touch_data_addr, &z, 1U);
    __atomic_store_n(&ext->last_gesture_cmd_ok, ok ? 1 : 0, __ATOMIC_RELEASE);
    if (ok) {
        ext->gesture_enter_ms = gdx_now_ms();
        ext->fod_first_ms = 0ULL; ext->fod_frames = 0U; ext->fod_woke = 0U;
        __atomic_store_n(&ext->gesture_active, 1, __ATOMIC_RELEASE);
        if (ext->tlmm_va && ext->irq_obj) {
            (void)sm8550_tlmm_mask_stray_irqs(ext->tlmm_va, NULL, NULL);
            sm8550_gpio_intr_arm(ext->tlmm_va, GDX_GPIO_IRQ, 2U, TRUE);
        }
    } else {
        __atomic_fetch_add(&ext->gesture_cmd_fail_count, 1U, __ATOMIC_RELAXED);
    }
}

static void gdx_exit_gesture_mode(GDX_DEV_EXT *ext) {
    if (!__atomic_exchange_n(&ext->gesture_active, 0, __ATOMIC_ACQ_REL)) return;
    ext->fod_first_ms = 0ULL; ext->fod_frames = 0U; ext->fod_woke = 0U;
    /* Xiaomi GT9916 brl_resume(): HW reset + 110 ms + coord mode */
    gdx_hw_reset(ext);
    ws_sleep_ms(110U);
    gdx_enable_coord_mode(ext);
    if (ext->tlmm_va && ext->irq_obj) {
        (void)sm8550_tlmm_mask_stray_irqs(ext->tlmm_va, NULL, NULL);
        sm8550_gpio_intr_arm(ext->tlmm_va, GDX_GPIO_IRQ, 2U, TRUE);
    }
    ws_log_write(GDX_LOG_PATH, "Exited gesture mode -> coord mode restored\r\n");
}

static void gdx_process_gesture_event(GDX_DEV_EXT *ext) {
    uint8_t ev[20];
    for (int i = 0; i < 20; ++i) ev[i] = 0U;
    if (gdx_spi_read(ext, ext->touch_data_addr, ev, 18U) != 0) return;

    uint8_t status = ev[0];
    uint8_t gtype  = ev[4];
    uint8_t z = 0U;
    (void)gdx_spi_write(ext, ext->touch_data_addr, &z, 1U);

    if (status == 0U) return;
    if (!gdx_checksum_valid(ev, GDX_HEADER_SIZE)) {
        __atomic_fetch_add(&ext->csum_err_count, 1U, __ATOMIC_RELAXED);
        return;
    }
    if (status & GDX_GESTURE_EVENT) {
        uint16_t fodx = (uint16_t)((uint16_t)ev[8] | ((uint16_t)ev[9] << 8));
        uint16_t fody = (uint16_t)((uint16_t)ev[10] | ((uint16_t)ev[11] << 8));
        uint8_t  area = ev[12];
        __atomic_store_n(&ext->last_gesture_code, (ULONG)gtype, __ATOMIC_RELEASE);
        BOOLEAN dt  = (__atomic_load_n(&ext->double_tap_wake, __ATOMIC_ACQUIRE) != 0);
        BOOLEAN fod = (__atomic_load_n(&ext->fod_zone_wake, __ATOMIC_ACQUIRE) != 0);
        if (gtype == GDX_GESTURE_DOUBLE_TAP) {
            ext->fod_first_ms = 0ULL; ext->fod_frames = 0U; ext->fod_woke = 0U;
            ws_log_write(GDX_LOG_PATH, "Gesture IRQ type=0xCC (double-tap)\r\n");
            if (dt) gdx_emit_system_wake(ext, gtype);
        } else if (gtype == GDX_GESTURE_FOD_UP) {
            ext->fod_first_ms = 0ULL; ext->fod_frames = 0U; ext->fod_woke = 0U;
        } else if (gtype == GDX_GESTURE_FOD_DOWN && fod) {
            uint64_t now = gdx_now_ms();
            BOOLEAN settled = (ext->gesture_enter_ms == 0ULL || now < ext->gesture_enter_ms || (now - ext->gesture_enter_ms) >= 800ULL);
            /* Real socrates GT9916R FOD area is 6..9 (center ~7200,28820 in 14400x32000 space). */
            BOOLEAN valid_fod = ((status & 0x08U) != 0U &&
                                 fodx >= 4000U && fodx <= 10400U &&
                                 fody >= 24500U && fody <= 31800U &&
                                 area >= 4U);
            if (!settled || !valid_fod) {
                ext->fod_first_ms = 0ULL; ext->fod_frames = 0U; ext->fod_woke = 0U;
            } else {
                if (ext->fod_frames == 0U || (now >= ext->fod_first_ms && (now - ext->fod_first_ms) > 500ULL && !ext->fod_woke)) {
                    ext->fod_first_ms = now;
                    ext->fod_frames = 1U;
                    ext->fod_woke = 0U;
                    char line[160]; size_t pos = 0;
                    ws_append_str(line, sizeof(line), &pos, "Gesture FOD down x=");
                    ws_append_u64(line, sizeof(line), &pos, fodx, 0);
                    ws_append_str(line, sizeof(line), &pos, " y=");
                    ws_append_u64(line, sizeof(line), &pos, fody, 0);
                    ws_append_str(line, sizeof(line), &pos, " area=");
                    ws_append_u64(line, sizeof(line), &pos, area, 0);
                    ws_append_str(line, sizeof(line), &pos, "\r\n");
                    ws_log_write(GDX_LOG_PATH, line);
                } else {
                    ext->fod_frames++;
                }
                /* Sustained >= 3 frames & >= 60ms without 0x55 lift -> real FOD press, wake immediately! */
                if (!ext->fod_woke && ext->fod_frames >= 3U &&
                    now >= ext->fod_first_ms && (now - ext->fod_first_ms) >= 60ULL) {
                    ext->fod_woke = 1U;
                    gdx_emit_system_wake(ext, gtype);
                }
            }
        }
    }
}

/* ---- Threads & Interrupts ---- */
static VOID NTAPI GdxInputThread(PVOID Context) {
    GDX_DEV_EXT *ext = (GDX_DEV_EXT *)Context;
    while (!__atomic_load_n(&ext->stopping, __ATOMIC_ACQUIRE)) {
        (void)KeWaitForSingleObject(&ext->input_ev, Executive, KernelMode, FALSE, NULL);
        if (__atomic_load_n(&ext->stopping, __ATOMIC_ACQUIRE)) break;
        if (__atomic_exchange_n(&ext->release_pending, 0, __ATOMIC_ACQ_REL)) {
            gdx_release_all_contacts(ext);
        }
        if (__atomic_exchange_n(&ext->exit_gesture_pending, 0, __ATOMIC_ACQ_REL)) {
            gdx_exit_gesture_mode(ext);
        }
        if (__atomic_exchange_n(&ext->enter_gesture_pending, 0, __ATOMIC_ACQ_REL)) {
            if (__atomic_load_n(&ext->display_off, __ATOMIC_ACQUIRE) ||
                __atomic_load_n(&ext->in_d3, __ATOMIC_ACQUIRE)) {
                gdx_enter_gesture_mode(ext);
            }
        }
        if (__atomic_load_n(&ext->gesture_active, __ATOMIC_ACQUIRE)) {
            for (int burst = 0; burst < 4; ++burst) {
                if (__atomic_load_n(&ext->stopping, __ATOMIC_ACQUIRE)) break;
                if (!__atomic_load_n(&ext->gesture_active, __ATOMIC_ACQUIRE)) break;
                gdx_process_gesture_event(ext);
                if (!ext->tlmm_va || sm8550_gpio_read(ext->tlmm_va, GDX_GPIO_IRQ)) break;
            }
            continue;
        }
        if (__atomic_load_n(&ext->in_d3, __ATOMIC_ACQUIRE) ||
            __atomic_load_n(&ext->display_off, __ATOMIC_ACQUIRE)) continue;

        /* Drain frame (and any back-to-back frame while IRQ pin stays LOW) */
        for (int burst = 0; burst < 4; ++burst) {
            if (__atomic_load_n(&ext->stopping, __ATOMIC_ACQUIRE)) break;
            gdx_process_event(ext);
            if (!ext->tlmm_va || sm8550_gpio_read(ext->tlmm_va, GDX_GPIO_IRQ)) break;
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID NTAPI GdxWatchdogThread(PVOID Context) {
    GDX_DEV_EXT *ext = (GDX_DEV_EXT *)Context;
    LARGE_INTEGER wait2s = { .QuadPart = -20000000LL };
    BOOLEAN first_diag = FALSE;
    while (!__atomic_load_n(&ext->stopping, __ATOMIC_ACQUIRE)) {
        (void)KeWaitForSingleObject(&ext->stop_ev, Executive, KernelMode, FALSE, &wait2s);
        if (__atomic_load_n(&ext->stopping, __ATOMIC_ACQUIRE)) break;
        if (__atomic_load_n(&ext->in_d3, __ATOMIC_ACQUIRE)) continue;

        if (!first_diag) {
            first_diag = TRUE;
            char line[160]; size_t pos = 0;
            ws_append_str(line, sizeof(line), &pos, "WD+2s: irq=");
            ws_append_u64(line, sizeof(line), &pos, __atomic_load_n(&ext->irq_count, __ATOMIC_RELAXED), 0);
            ws_append_str(line, sizeof(line), &pos, " frames=");
            ws_append_u64(line, sizeof(line), &pos, __atomic_load_n(&ext->frame_count, __ATOMIC_RELAXED), 0);
            ws_append_str(line, sizeof(line), &pos, " spi_irq=");
            ws_append_u64(line, sizeof(line), &pos, __atomic_load_n(&ext->spi_irq_count, __ATOMIC_RELAXED), 0);
            ws_append_str(line, sizeof(line), &pos, " spi_err=");
            ws_append_u64(line, sizeof(line), &pos, __atomic_load_n(&ext->spi_err_count, __ATOMIC_RELAXED), 0);
            ws_append_str(line, sizeof(line), &pos, " csum_err=");
            ws_append_u64(line, sizeof(line), &pos, __atomic_load_n(&ext->csum_err_count, __ATOMIC_RELAXED), 0);
            ws_append_str(line, sizeof(line), &pos, " gpio25=");
            ws_append_u64(line, sizeof(line), &pos, sm8550_gpio_read(ext->tlmm_va, GDX_GPIO_IRQ) ? 1U : 0U, 0);
            ws_append_str(line, sizeof(line), &pos, "\r\n");
            ws_log_write(GDX_LOG_PATH, line);
        }

        if (ext->gicd_va) {
            SM8550_GIC_SPI_INFO gi;
            if (sm8550_gic_spi_info(ext->gicd_va, GDX_GSIV_TLMM, &gi)) {
                if (gi.en == 0U || (gi.pend == 1U && gi.act == 0U)) {
                    (void)sm8550_tlmm_mask_stray_irqs(ext->tlmm_va, NULL, NULL);
                    sm8550_gic_spi_heal_stuck(ext->gicd_va, GDX_GSIV_TLMM, ext->saved_gic_prio);
                    __atomic_fetch_add(&ext->gic_heal_count, 1U, __ATOMIC_RELAXED);
                }
            }
            if (ext->spi_irq_obj && sm8550_gic_spi_info(ext->gicd_va, GDX_GSIV_QUP1_SE4, &gi)) {
                if (gi.en == 0U || (gi.pend == 1U && gi.act == 0U)) {
                    sm8550_gic_spi_heal_stuck(ext->gicd_va, GDX_GSIV_QUP1_SE4, ext->saved_spi_gic_prio);
                }
            }
        }
        /* If IRQ pin is stuck LOW (missed edge), kick the input thread to drain & clear */
        if (ext->tlmm_va && !sm8550_gpio_read(ext->tlmm_va, GDX_GPIO_IRQ)) {
            KeSetEvent(&ext->input_ev, IO_KEYBOARD_INCREMENT, FALSE);
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID GdxIrqDpc(PKDPC Dpc, PVOID DeferredContext, PVOID Arg1, PVOID Arg2) {
    (void)Dpc; (void)Arg1; (void)Arg2;
    GDX_DEV_EXT *ext = get_ext((PDEVICE_OBJECT)DeferredContext);
    if (__atomic_load_n(&ext->stopping, __ATOMIC_ACQUIRE) == 0) {
        KeSetEvent(&ext->input_ev, IO_KEYBOARD_INCREMENT, FALSE);
    }
}

static BOOLEAN GdxIsr(PKINTERRUPT Interrupt, PVOID ServiceContext) {
    (void)Interrupt;
    PDEVICE_OBJECT dev = (PDEVICE_OBJECT)ServiceContext;
    GDX_DEV_EXT *ext = get_ext(dev);
    if (!sm8550_gpio_intr_pending(ext->tlmm_va, GDX_GPIO_IRQ)) {
        if (sm8550_tlmm_isr_defend_stray(ext->tlmm_va, NULL, NULL, NULL)) {
            return TRUE;
        }
        return FALSE;
    }
    sm8550_gpio_intr_clear(ext->tlmm_va, GDX_GPIO_IRQ);
    __atomic_fetch_add(&ext->irq_count, 1U, __ATOMIC_RELAXED);
    if (__atomic_load_n(&ext->in_d3, __ATOMIC_ACQUIRE) && !__atomic_load_n(&ext->gesture_active, __ATOMIC_ACQUIRE)) return TRUE;
    KeInsertQueueDpc(&ext->irq_dpc, NULL, NULL);
    return TRUE;
}

/* ---- HIDClass & PnP Dispatch ---- */
static NTSTATUS GdxInternalIoctl(PDEVICE_OBJECT Dev, PIRP Irp) {
    GDX_DEV_EXT *ext = get_ext(Dev);
    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = sl->Parameters.DeviceIoControl.IoControlCode;
    ULONG out_len = sl->Parameters.DeviceIoControl.OutputBufferLength;
    NTSTATUS st = STATUS_NOT_SUPPORTED;
    ULONG_PTR info = 0;

    if (code == IOCTL_HID_GET_DEVICE_DESCRIPTOR && Irp->UserBuffer && out_len >= sizeof(g_GdxHidDesc)) {
        *(HID_DESCRIPTOR *)Irp->UserBuffer = g_GdxHidDesc;
        st = STATUS_SUCCESS; info = sizeof(g_GdxHidDesc);
    } else if (code == IOCTL_HID_GET_REPORT_DESCRIPTOR && Irp->UserBuffer && out_len >= sizeof(g_GdxHidReportDesc)) {
        uint8_t *dst = (uint8_t *)Irp->UserBuffer;
        for (size_t i = 0; i < sizeof(g_GdxHidReportDesc); ++i) dst[i] = g_GdxHidReportDesc[i];
        st = STATUS_SUCCESS; info = sizeof(g_GdxHidReportDesc);
    } else if (code == IOCTL_HID_GET_DEVICE_ATTRIBUTES && Irp->UserBuffer && out_len >= sizeof(HID_DEVICE_ATTRIBUTES)) {
        HID_DEVICE_ATTRIBUTES *a = (HID_DEVICE_ATTRIBUTES *)Irp->UserBuffer;
        a->Size = sizeof(HID_DEVICE_ATTRIBUTES);
        a->VendorID = GDX_VENDOR_ID;
        a->ProductID = GDX_PRODUCT_ID;
        a->VersionNumber = 0x0100;
        st = STATUS_SUCCESS; info = sizeof(HID_DEVICE_ATTRIBUTES);
    } else if (code == IOCTL_HID_GET_FEATURE && Irp->UserBuffer) {
        HID_XFER_PACKET *pkt = (HID_XFER_PACKET *)Irp->UserBuffer;
        if ((pkt->reportId == GDX_REPORT_ID_MAX_CNT || pkt->reportId == GDX_REPORT_ID_TOUCH) &&
            pkt->reportBuffer && pkt->reportBufferLen >= 2U) {
            pkt->reportBuffer[0] = pkt->reportId;
            pkt->reportBuffer[1] = GDX_MAX_TOUCH;
            st = STATUS_SUCCESS; info = 2U;
        } else if (pkt->reportId == GDX_REPORT_ID_THQA &&
                   pkt->reportBuffer && pkt->reportBufferLen >= (1U + sizeof(g_GdxThqaBlob))) {
            pkt->reportBuffer[0] = GDX_REPORT_ID_THQA;
            for (size_t i = 0; i < sizeof(g_GdxThqaBlob); ++i) pkt->reportBuffer[1U + i] = g_GdxThqaBlob[i];
            st = STATUS_SUCCESS; info = 1U + sizeof(g_GdxThqaBlob);
        }
    } else if (code == IOCTL_HID_READ_REPORT) {
        return hid_queue_read(&ext->read, Irp);
    }

    hid_complete_irp(Irp, st, info);
    return st;
}

typedef struct __attribute__((packed)) _GDX_CM_PARTIAL_DESC {
    uint8_t  Type;
    uint8_t  ShareDisposition;
    uint16_t Flags;
    union {
        struct { uint32_t Level; uint32_t Vector; uint64_t Affinity; } Interrupt;
        uint8_t Raw[16];
    } u;
} GDX_CM_PARTIAL_DESC;

typedef struct __attribute__((packed)) _GDX_CM_FULL_DESC {
    uint32_t InterfaceType;
    uint32_t BusNumber;
    uint16_t Version;
    uint16_t Revision;
    uint32_t Count;
    GDX_CM_PARTIAL_DESC Descs[1];
} GDX_CM_FULL_DESC;

typedef struct __attribute__((packed)) _GDX_CM_RES_LIST {
    uint32_t Count;
    GDX_CM_FULL_DESC List[1];
} GDX_CM_RES_LIST;

static NTSTATUS NTAPI GdxDisplayStateCb(const void *SettingGuid, PVOID Value, ULONG ValueLength, PVOID Context) {
    (void)SettingGuid;
    GDX_DEV_EXT *ext = (GDX_DEV_EXT *)Context;
    if (!ext || !Value || ValueLength < sizeof(ULONG)) return STATUS_SUCCESS;
    ULONG state = *(const ULONG *)Value;
    if (state == 0U) {
        __atomic_store_n(&ext->display_off, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&ext->release_pending, 1, __ATOMIC_RELEASE);
        if (__atomic_load_n(&ext->double_tap_wake, __ATOMIC_ACQUIRE) ||
            __atomic_load_n(&ext->fod_zone_wake, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&ext->enter_gesture_pending, 1, __ATOMIC_RELEASE);
            if (ext->input_thread) KeSetEvent(&ext->input_ev, IO_NO_INCREMENT, FALSE);
        }
    } else {
        __atomic_store_n(&ext->display_off, 0, __ATOMIC_RELEASE);
        if (__atomic_load_n(&ext->gesture_active, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&ext->exit_gesture_pending, 1, __ATOMIC_RELEASE);
            if (ext->input_thread) KeSetEvent(&ext->input_ev, IO_NO_INCREMENT, FALSE);
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS GdxStart(PDEVICE_OBJECT Dev, PDEVICE_OBJECT Pdo, GDX_DEV_EXT *ext, const GDX_CM_RES_LIST *trans) {
    ws_log_write(GDX_LOG_PATH, "=== GoodixBerlinTouch v1.0.0 Start (Redmi K60 Pro GT9916 SPI) ===\r\n");

    uint32_t rails = gdx_vote_touch_rails();
    {
        char line[96]; size_t pos = 0;
        ws_append_str(line, sizeof(line), &pos, "RPMh rails mask=0x");
        ws_append_u64(line, sizeof(line), &pos, rails, 1);
        ws_append_str(line, sizeof(line), &pos, " (bit0=ldob12_1v8 bit1=ldob14_3v2)\r\n");
        ws_log_write(GDX_LOG_PATH, line);
    }

    static const uint32_t halts[] = {
        SM8550_GCC_QUP1_CORE2X_CBCR, SM8550_GCC_QUP1_CORE_CBCR,
        SM8550_GCC_QUP1_M_AHB_CBCR, SM8550_GCC_QUP1_S_AHB_CBCR, SM8550_GCC_QUP1_S4_CBCR
    };
    const uint32_t vote = SM8550_GCC_QUP1_CORE_2X_BIT | SM8550_GCC_QUP1_CORE_BIT |
                          SM8550_GCC_QUP1_M_AHB_BIT | SM8550_GCC_QUP1_S_AHB_BIT | SM8550_GCC_QUP1_S4_BIT;

    ext->gcc_va  = gdx_map(SM8550_PA_GCC, 0x60000U);
    ext->tlmm_va = gdx_map(SM8550_PA_TLMM, SM8550_SZ_TLMM);
    ext->gicd_va = gdx_map(SM8550_PA_GICD, SM8550_SZ_GICD);
    if (!ext->tlmm_va || !geni_vote_clocks(ext->gcc_va, SM8550_GCC_VOTE_1, vote, halts, 5)) {
        ws_log_write(GDX_LOG_PATH, "GdxStart: FAIL clocks/tlmm\r\n");
        return STATUS_DEVICE_NOT_READY;
    }

    /* Disable GPIO 25 IRQ during probe, configure SPI4 pins & IRQ pull-up (matches socrates.dts mi_ts_active) */
    sm8550_gpio_intr_arm(ext->tlmm_va, GDX_GPIO_IRQ, 2U, FALSE);
    for (uint32_t pin = TB_GPIO_SPI_MISO; pin <= TB_GPIO_SPI_CS; ++pin) {
        sm8550_gpio_cfg(ext->tlmm_va, pin, TB_FUNC_QUP1_SE4, TB_DRIVE_6MA, TLMM_PULL_NONE, FALSE);
    }
    sm8550_gpio_cfg(ext->tlmm_va, GDX_GPIO_IRQ, 0U, 0U, TLMM_PULL_UP, FALSE);

    ext->tx_buf = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 2048U, 0x54584447U);
    ext->rx_buf = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 2048U, 0x52584447U);
    if (!ext->tx_buf || !ext->rx_buf) return STATUS_INSUFFICIENT_RESOURCES;

    if (!gdx_prepare_spi(ext)) {
        ws_log_write(GDX_LOG_PATH, "GdxStart: FAIL spi/dma\r\n");
        return STATUS_DEVICE_NOT_READY;
    }

    if (!gdx_probe_ic(ext)) {
        ws_log_write(GDX_LOG_PATH, "GdxStart: FAIL probe_ic\r\n");
        return STATUS_DEVICE_NOT_READY;
    }

    KeInitializeDpc(&ext->irq_dpc, GdxIrqDpc, Dev);
    KeInitializeDpc(&ext->spi_dpc, GdxSpiDpc, ext);
    KeInitializeEvent(&ext->input_ev, SynchronizationEvent, FALSE);
    KeInitializeEvent(&ext->spi_done_ev, SynchronizationEvent, FALSE);
    KeInitializeEvent(&ext->stop_ev, NotificationEvent, FALSE);
    __atomic_store_n(&ext->stopping, 0, __ATOMIC_RELEASE);

    /* Connect ACPI Translated interrupts: IRQ #0 = GSIV 0xF0 (TLMM), IRQ #1 = GSIV 0x185 (QUP1 SE4) */
    NTSTATUS status = STATUS_UNSUCCESSFUL;
    ULONG irq_found = 0U;
    if (trans && trans->Count >= 1U) {
        ULONG cnt = trans->List[0].Count;
        if (cnt > 16U) cnt = 16U;
        for (ULONG i = 0; i < cnt && irq_found < 2U; ++i) {
            if (trans->List[0].Descs[i].Type != 2U) continue;
            const GDX_CM_PARTIAL_DESC *d = &trans->List[0].Descs[i];
            IO_CONNECT_INTERRUPT_PARAMETERS p;
            for (size_t k = 0; k < sizeof(p); ++k) ((volatile uint8_t *)&p)[k] = 0;
            p.Version = CONNECT_FULLY_SPECIFIED;
            p.FullySpecified.PhysicalDeviceObject = Pdo;
            p.FullySpecified.SynchronizeIrql = (KIRQL)d->u.Interrupt.Level;
            p.FullySpecified.ShareVector = (d->ShareDisposition == 3U) ? TRUE : FALSE;
            p.FullySpecified.Vector = d->u.Interrupt.Vector;
            p.FullySpecified.Irql = (KIRQL)d->u.Interrupt.Level;
            p.FullySpecified.InterruptMode = (d->Flags & 1U) ? 1U : 0U;
            p.FullySpecified.ProcessorEnableMask = (KAFFINITY)d->u.Interrupt.Affinity;
            if (irq_found == 0U) {
                p.FullySpecified.InterruptObject = &ext->irq_obj;
                p.FullySpecified.ServiceRoutine = GdxIsr;
                p.FullySpecified.ServiceContext = Dev;
                status = IoConnectInterruptEx(&p);
                if (NT_SUCCESS(status)) ext->irq_conn_ver = CONNECT_FULLY_SPECIFIED;
            } else {
                p.FullySpecified.InterruptObject = &ext->spi_irq_obj;
                p.FullySpecified.ServiceRoutine = GdxSpiIsr;
                p.FullySpecified.ServiceContext = ext;
                if (!NT_SUCCESS(IoConnectInterruptEx(&p))) ext->spi_irq_obj = NULL;
            }
            irq_found++;
        }
    }
    if (!ext->irq_obj) {
        IO_CONNECT_INTERRUPT_PARAMETERS conn;
        for (size_t k = 0; k < sizeof(conn); ++k) ((volatile uint8_t *)&conn)[k] = 0;
        conn.Version = CONNECT_LINE_BASED;
        conn.LineBased.PhysicalDeviceObject = Pdo;
        conn.LineBased.InterruptObject = &ext->irq_obj;
        conn.LineBased.ServiceRoutine = GdxIsr;
        conn.LineBased.ServiceContext = Dev;
        status = IoConnectInterruptEx(&conn);
        if (NT_SUCCESS(status)) ext->irq_conn_ver = CONNECT_LINE_BASED;
    }

    ext->spi.irq_ctx = ext;
    ext->spi.sleep_us = gdx_sleep_us;
    if (ext->spi_irq_obj) {
        if (ext->gicd_va) {
            SM8550_GIC_SPI_INFO sgi;
            if (sm8550_gic_spi_info(ext->gicd_va, GDX_GSIV_QUP1_SE4, &sgi) &&
                sgi.en == 1U && sgi.prio > 0U && sgi.prio < 0xF0U) {
                ext->saved_spi_gic_prio = sgi.prio;
            }
        }
        ext->spi.irq_arm = gdx_spi_irq_arm;
        ext->spi.irq_wait = gdx_spi_irq_wait;
        geni_spi_set_irq_mode(&ext->spi, 1);
    } else {
        geni_spi_set_irq_mode(&ext->spi, 0);
    }

    if (!NT_SUCCESS(status)) {
        ws_log_write(GDX_LOG_PATH, "GdxStart: FAIL IoConnectInterruptEx\r\n");
        return status;
    }

    if (ext->gicd_va) {
        SM8550_GIC_SPI_INFO gi;
        if (sm8550_gic_spi_info(ext->gicd_va, GDX_GSIV_TLMM, &gi) &&
            gi.en == 1U && gi.prio > 0U && gi.prio < 0xF0U) {
            ext->saved_gic_prio = gi.prio;
        }
    }

    HANDLE ith = NULL;
    NTSTATUS ist = PsCreateSystemThread(&ith, 0x001FFFFFUL, NULL, NULL, NULL, GdxInputThread, ext);
    if (!NT_SUCCESS(ist) || !ith) return STATUS_INSUFFICIENT_RESOURCES;
    (void)ObReferenceObjectByHandle(ith, 0x001FFFFFUL, NULL, KernelMode, &ext->input_thread, NULL);
    ZwClose(ith);

    (void)sm8550_tlmm_mask_stray_irqs(ext->tlmm_va, NULL, NULL);
    hid_enable_read(&ext->read);

    /* Arm GPIO 25 falling-edge (detect=2, matches socrates.dts goodix,irq-flags = 0x02) */
    sm8550_gpio_intr_arm(ext->tlmm_va, GDX_GPIO_IRQ, 2U, TRUE);
    if (!sm8550_gpio_read(ext->tlmm_va, GDX_GPIO_IRQ)) {
        KeInsertQueueDpc(&ext->irq_dpc, NULL, NULL);
    }

    HANDLE wth = NULL;
    if (NT_SUCCESS(PsCreateSystemThread(&wth, 0x001FFFFFUL, NULL, NULL, NULL, GdxWatchdogThread, ext)) && wth) {
        (void)ObReferenceObjectByHandle(wth, 0x001FFFFFUL, NULL, KernelMode, &ext->wd_thread, NULL);
        ZwClose(wth);
    }

    gdx_load_wake_config_from_registry(ext);
    ExInitializeRundownProtection(&ext->rundown);
    {
        KIRQL girql = KeAcquireSpinLockRaiseToDpc(&g_GdxGlobalLock);
        g_GdxActiveExt = ext;
        KeReleaseSpinLock(&g_GdxGlobalLock, girql);
    }
    (void)PoRegisterPowerSettingCallback(Dev, kGdxGuidConsoleDisplayState, GdxDisplayStateCb, ext, &ext->disp_reg);

    ws_log_write(GDX_LOG_PATH, "GdxStart: READY v1.1.0 (falling-edge IRQ + gesture wake ctrl)\r\n");
    return STATUS_SUCCESS;
}

static VOID GdxStop(GDX_DEV_EXT *ext) {
    {
        KIRQL girql = KeAcquireSpinLockRaiseToDpc(&g_GdxGlobalLock);
        if (g_GdxActiveExt == ext) g_GdxActiveExt = NULL;
        KeReleaseSpinLock(&g_GdxGlobalLock, girql);
    }
    if (ext->disp_reg) {
        (void)PoUnregisterPowerSettingCallback(ext->disp_reg);
        ext->disp_reg = NULL;
    }
    ExWaitForRundownProtectionRelease(&ext->rundown);
    __atomic_store_n(&ext->stopping, 1, __ATOMIC_RELEASE);
    if (ext->wd_thread) {
        KeSetEvent(&ext->stop_ev, 0, FALSE);
        (void)KeWaitForSingleObject(ext->wd_thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(ext->wd_thread);
        ext->wd_thread = NULL;
    }
    hid_stop_reads(&ext->read, STATUS_DEVICE_NOT_READY);
    if (ext->irq_obj) {
        if (ext->tlmm_va) sm8550_gpio_intr_arm(ext->tlmm_va, GDX_GPIO_IRQ, 2U, FALSE);
        IO_DISCONNECT_INTERRUPT_PARAMETERS conn = {
            ext->irq_conn_ver ? ext->irq_conn_ver : CONNECT_LINE_BASED, { ext->irq_obj }
        };
        IoDisconnectInterruptEx(&conn);
        ext->irq_obj = NULL;
    }
    KeRemoveQueueDpc(&ext->irq_dpc);
    KeFlushQueuedDpcs();
    if (ext->input_thread) {
        KeSetEvent(&ext->input_ev, 0, FALSE);
        (void)KeWaitForSingleObject(ext->input_thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(ext->input_thread);
        ext->input_thread = NULL;
    }
    if (ext->spi_irq_obj) {
        geni_spi_set_irq_mode(&ext->spi, 0);
        IO_DISCONNECT_INTERRUPT_PARAMETERS sconn = { CONNECT_FULLY_SPECIFIED, { ext->spi_irq_obj } };
        IoDisconnectInterruptEx(&sconn);
        ext->spi_irq_obj = NULL;
    }
    KeRemoveQueueDpc(&ext->spi_dpc);
    KeFlushQueuedDpcs();
    if (ext->tx_buf) { ExFreePoolWithTag(ext->tx_buf, 0x54584447U); ext->tx_buf = NULL; }
    if (ext->rx_buf) { ExFreePoolWithTag(ext->rx_buf, 0x52584447U); ext->rx_buf = NULL; }
    if (ext->dma_buffer) {
        MmFreeContiguousMemorySpecifyCache(ext->dma_buffer, 2U * GDX_DMA_BYTES, MmCached);
        ext->dma_buffer = NULL;
    }
    if (ext->spi_va)     { MmUnmapIoSpace((PVOID)ext->spi_va, TB_SE_SIZE); ext->spi_va = NULL; }
    if (ext->wrapper_va) { MmUnmapIoSpace((PVOID)ext->wrapper_va, GDX_WRAPPER_SIZE); ext->wrapper_va = NULL; }
    if (ext->gicd_va)    { MmUnmapIoSpace((PVOID)ext->gicd_va, SM8550_SZ_GICD); ext->gicd_va = NULL; }
    if (ext->tlmm_va)    { MmUnmapIoSpace((PVOID)ext->tlmm_va, SM8550_SZ_TLMM); ext->tlmm_va = NULL; }
    if (ext->gcc_va)     { MmUnmapIoSpace((PVOID)ext->gcc_va, 0x60000U); ext->gcc_va = NULL; }
}

static NTSTATUS GdxPnp(PDEVICE_OBJECT Dev, PIRP Irp) {
    if (Dev == g_GdxCtrlDev) {
        hid_complete_irp(Irp, STATUS_SUCCESS, 0U);
        return STATUS_SUCCESS;
    }
    GDX_DEV_EXT *ext = get_ext(Dev);
    HID_DEVICE_EXTENSION *h = (HID_DEVICE_EXTENSION *)Dev->DeviceExtension;
    UCHAR minor = IoGetCurrentIrpStackLocation(Irp)->MinorFunction;

    if (minor == IRP_MN_START_DEVICE) {
        const GDX_CM_RES_LIST *trans = (const GDX_CM_RES_LIST *)IoGetCurrentIrpStackLocation(Irp)->Parameters.Others.Argument2;
        NTSTATUS st = STATUS_INSUFFICIENT_RESOURCES;
        if (IoForwardIrpSynchronously(h->NextDeviceObject, Irp)) {
            st = Irp->IoStatus.Status;
            if (NT_SUCCESS(st)) st = GdxStart(Dev, h->PhysicalDeviceObject, ext, trans);
        }
        if (!NT_SUCCESS(st)) GdxStop(ext);
        hid_complete_irp(Irp, st, 0);
        return st;
    }
    if (minor == IRP_MN_STOP_DEVICE || minor == IRP_MN_SURPRISE_REMOVAL || minor == IRP_MN_REMOVE_DEVICE) {
        GdxStop(ext);
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(h->NextDeviceObject, Irp);
}

static NTSTATUS GdxPower(PDEVICE_OBJECT Dev, PIRP Irp) {
    if (Dev == g_GdxCtrlDev) {
        PoStartNextPowerIrp(Irp);
        hid_complete_irp(Irp, STATUS_SUCCESS, 0U);
        return STATUS_SUCCESS;
    }
    HID_DEVICE_EXTENSION *h = (HID_DEVICE_EXTENSION *)Dev->DeviceExtension;
    GDX_DEV_EXT *ext = get_ext(Dev);
    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(Irp);
    if (sl->MinorFunction == IRP_MN_SET_POWER && sl->Parameters.Power.Type == DevicePowerState) {
        if (sl->Parameters.Power.State != PowerDeviceD0) {
            BOOLEAN want_wake = (__atomic_load_n(&ext->double_tap_wake, __ATOMIC_ACQUIRE) != 0) ||
                                (__atomic_load_n(&ext->fod_zone_wake, __ATOMIC_ACQUIRE) != 0);
            __atomic_store_n(&ext->in_d3, 1, __ATOMIC_RELEASE);
            __atomic_store_n(&ext->release_pending, 1, __ATOMIC_RELEASE);
            if (want_wake) {
                __atomic_store_n(&ext->enter_gesture_pending, 1, __ATOMIC_RELEASE);
                if (ext->input_thread) KeSetEvent(&ext->input_ev, IO_NO_INCREMENT, FALSE);
            } else {
                if (ext->tlmm_va) sm8550_gpio_intr_arm(ext->tlmm_va, GDX_GPIO_IRQ, 2U, FALSE);
                if (ext->irq_obj) KeInsertQueueDpc(&ext->irq_dpc, NULL, NULL);
            }
        } else {
            __atomic_store_n(&ext->in_d3, 0, __ATOMIC_RELEASE);
            if (__atomic_load_n(&ext->gesture_active, __ATOMIC_ACQUIRE)) {
                __atomic_store_n(&ext->exit_gesture_pending, 1, __ATOMIC_RELEASE);
                if (ext->input_thread) KeSetEvent(&ext->input_ev, IO_NO_INCREMENT, FALSE);
            } else if (ext->tlmm_va && ext->irq_obj) {
                (void)sm8550_tlmm_mask_stray_irqs(ext->tlmm_va, NULL, NULL);
                sm8550_gpio_intr_arm(ext->tlmm_va, GDX_GPIO_IRQ, 2U, TRUE);
                if (!sm8550_gpio_read(ext->tlmm_va, GDX_GPIO_IRQ)) {
                    KeInsertQueueDpc(&ext->irq_dpc, NULL, NULL);
                }
            }
        }
    }
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(h->NextDeviceObject, Irp);
}

static NTSTATUS GdxAddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT Fdo) {
    (void)DriverObject;
    GDX_DEV_EXT *ext = get_ext(Fdo);
    for (size_t i = 0; i < sizeof(*ext); ++i) ((uint8_t *)ext)[i] = 0;
    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static void gdx_fill_status(GDX_DEV_EXT *ext, GOODIX_TOUCH_STATUS *out) {
    for (size_t i = 0; i < sizeof(*out); ++i) ((uint8_t *)out)[i] = 0;
    out->Version = GOODIX_TOUCH_ABI_VERSION;
    out->Size = (uint32_t)sizeof(GOODIX_TOUCH_STATUS);
    out->Capabilities = GOODIX_TOUCH_CAP_DOUBLE_TAP | GOODIX_TOUCH_CAP_FOD_ZONE | GOODIX_TOUCH_CAP_HID_WAKE;
    uint32_t af = 0U;
    if (__atomic_load_n(&ext->display_off, __ATOMIC_ACQUIRE))        af |= GOODIX_TOUCH_ACT_DISPLAY_OFF;
    if (__atomic_load_n(&ext->in_d3, __ATOMIC_ACQUIRE))              af |= GOODIX_TOUCH_ACT_IN_D3;
    if (__atomic_load_n(&ext->gesture_active, __ATOMIC_ACQUIRE))     af |= GOODIX_TOUCH_ACT_GESTURE_MODE;
    if (__atomic_load_n(&ext->last_gesture_cmd_ok, __ATOMIC_ACQUIRE))af |= GOODIX_TOUCH_ACT_LAST_CMD_OK;
    out->ActiveFlags = af;
    out->DoubleTapWake = (uint32_t)__atomic_load_n(&ext->double_tap_wake, __ATOMIC_ACQUIRE);
    out->FodZoneWake   = (uint32_t)__atomic_load_n(&ext->fod_zone_wake, __ATOMIC_ACQUIRE);
    out->DoubleTapWakeCount  = __atomic_load_n(&ext->double_tap_wake_count, __ATOMIC_RELAXED);
    out->FodWakeCount        = __atomic_load_n(&ext->fod_wake_count, __ATOMIC_RELAXED);
    out->LastGestureCode     = __atomic_load_n(&ext->last_gesture_code, __ATOMIC_RELAXED);
    out->GestureCmdFailCount = __atomic_load_n(&ext->gesture_cmd_fail_count, __ATOMIC_RELAXED);
    out->AppliedGeneration   = __atomic_load_n(&ext->applied_generation, __ATOMIC_RELAXED);
}

static NTSTATUS GdxCtrlDispatch(PDEVICE_OBJECT Dev, PIRP Irp) {
    (void)Dev;
    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(Irp);
    if (sl->MajorFunction == IRP_MJ_CREATE ||
        sl->MajorFunction == IRP_MJ_CLOSE ||
        sl->MajorFunction == 0x12U /* IRP_MJ_CLEANUP */) {
        hid_complete_irp(Irp, STATUS_SUCCESS, 0U);
        return STATUS_SUCCESS;
    }

    KIRQL girql = KeAcquireSpinLockRaiseToDpc(&g_GdxGlobalLock);
    GDX_DEV_EXT *ext = g_GdxActiveExt;
    if (!ext || !ExAcquireRundownProtection(&ext->rundown)) {
        KeReleaseSpinLock(&g_GdxGlobalLock, girql);
        hid_complete_irp(Irp, STATUS_DEVICE_NOT_READY, 0U);
        return STATUS_DEVICE_NOT_READY;
    }
    KeReleaseSpinLock(&g_GdxGlobalLock, girql);

    NTSTATUS st = STATUS_SUCCESS;
    ULONG_PTR info = 0U;
    ULONG code = sl->Parameters.DeviceIoControl.IoControlCode;
    ULONG inLen = sl->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = sl->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID sbuf = Irp->AssociatedIrp.SystemBuffer;

    if (code == IOCTL_GOODIX_TOUCH_GET_STATUS) {
        if (!sbuf || outLen < sizeof(GOODIX_TOUCH_STATUS)) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            gdx_fill_status(ext, (GOODIX_TOUCH_STATUS *)sbuf);
            info = sizeof(GOODIX_TOUCH_STATUS);
        }
    } else if (code == IOCTL_GOODIX_TOUCH_GET_CONFIG) {
        if (!sbuf || outLen < sizeof(GOODIX_TOUCH_WAKE_CONFIG)) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            GOODIX_TOUCH_WAKE_CONFIG *cfg = (GOODIX_TOUCH_WAKE_CONFIG *)sbuf;
            cfg->Version = GOODIX_TOUCH_ABI_VERSION;
            cfg->Size = (uint32_t)sizeof(GOODIX_TOUCH_WAKE_CONFIG);
            cfg->DoubleTapWake = (uint32_t)__atomic_load_n(&ext->double_tap_wake, __ATOMIC_ACQUIRE);
            cfg->FodZoneWake   = (uint32_t)__atomic_load_n(&ext->fod_zone_wake, __ATOMIC_ACQUIRE);
            cfg->Flags = 0U;
            cfg->Reserved = 0U;
            info = sizeof(GOODIX_TOUCH_WAKE_CONFIG);
        }
    } else if (code == IOCTL_GOODIX_TOUCH_SET_CONFIG) {
        if (!gdx_caller_is_admin_or_system(Irp)) {
            st = STATUS_ACCESS_DENIED;
        } else if (!sbuf || inLen < sizeof(GOODIX_TOUCH_WAKE_CONFIG)) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            GOODIX_TOUCH_WAKE_CONFIG inCfg = *(const GOODIX_TOUCH_WAKE_CONFIG *)sbuf;
            if (inCfg.Version != GOODIX_TOUCH_ABI_VERSION ||
                inCfg.Size != sizeof(GOODIX_TOUCH_WAKE_CONFIG) ||
                inCfg.DoubleTapWake > 1U || inCfg.FodZoneWake > 1U ||
                (inCfg.Flags & ~GOODIX_TOUCH_CFG_PERSIST) != 0U ||
                inCfg.Reserved != 0U) {
                st = STATUS_INVALID_PARAMETER;
            } else {
                if (inCfg.Flags & GOODIX_TOUCH_CFG_PERSIST) {
                    st = gdx_persist_wake_config(inCfg.DoubleTapWake, inCfg.FodZoneWake);
                }
                if (NT_SUCCESS(st)) {
                    __atomic_store_n(&ext->double_tap_wake, (LONG)inCfg.DoubleTapWake, __ATOMIC_RELEASE);
                    __atomic_store_n(&ext->fod_zone_wake, (LONG)inCfg.FodZoneWake, __ATOMIC_RELEASE);
                    __atomic_fetch_add(&ext->applied_generation, 1U, __ATOMIC_RELAXED);
                    if (outLen >= sizeof(GOODIX_TOUCH_STATUS)) {
                        gdx_fill_status(ext, (GOODIX_TOUCH_STATUS *)sbuf);
                        info = sizeof(GOODIX_TOUCH_STATUS);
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

static NTSTATUS GdxCreateHook(PDEVICE_OBJECT Dev, PIRP Irp) {
    if (Dev == g_GdxCtrlDev) return GdxCtrlDispatch(Dev, Irp);
    return g_GdxHidCreate ? g_GdxHidCreate(Dev, Irp) : STATUS_INVALID_DEVICE_REQUEST;
}

static NTSTATUS GdxCloseHook(PDEVICE_OBJECT Dev, PIRP Irp) {
    if (Dev == g_GdxCtrlDev) return GdxCtrlDispatch(Dev, Irp);
    return g_GdxHidClose ? g_GdxHidClose(Dev, Irp) : STATUS_INVALID_DEVICE_REQUEST;
}

static NTSTATUS GdxCleanupHook(PDEVICE_OBJECT Dev, PIRP Irp) {
    if (Dev == g_GdxCtrlDev) return GdxCtrlDispatch(Dev, Irp);
    return g_GdxHidCleanup ? g_GdxHidCleanup(Dev, Irp) : STATUS_INVALID_DEVICE_REQUEST;
}

static NTSTATUS GdxDevCtrlHook(PDEVICE_OBJECT Dev, PIRP Irp) {
    if (Dev == g_GdxCtrlDev) return GdxCtrlDispatch(Dev, Irp);
    return g_GdxHidDevCtrl ? g_GdxHidDevCtrl(Dev, Irp) : STATUS_INVALID_DEVICE_REQUEST;
}

static NTSTATUS GdxPassThrough(PDEVICE_OBJECT Dev, PIRP Irp) {
    if (Dev == g_GdxCtrlDev) {
        PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(Irp);
        NTSTATUS st = (sl->MajorFunction == IRP_MJ_CREATE ||
                       sl->MajorFunction == IRP_MJ_CLOSE ||
                       sl->MajorFunction == 0x12U)
                      ? STATUS_SUCCESS : STATUS_INVALID_DEVICE_REQUEST;
        hid_complete_irp(Irp, st, 0U);
        return st;
    }
    HID_DEVICE_EXTENSION *h = (HID_DEVICE_EXTENSION *)Dev->DeviceExtension;
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(h->NextDeviceObject, Irp);
}

static VOID GdxUnload(PDRIVER_OBJECT DriverObject) {
    PDEVICE_OBJECT ctrl = g_GdxCtrlDev;
    g_GdxCtrlDev = NULL;
    if (g_GdxCtrlSymLinked) {
        (void)IoDeleteSymbolicLink(&g_GdxCtrlSymLink);
        g_GdxCtrlSymLinked = FALSE;
    }
    if (ctrl) IoDeleteDevice(ctrl);
    if (g_GdxHidUnload) g_GdxHidUnload(DriverObject);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    KeInitializeSpinLock(&g_GdxGlobalLock);
    DriverObject->DriverUnload = GdxUnload;
    DriverObject->DriverExtension->AddDevice = GdxAddDevice;
    for (int i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; ++i) DriverObject->MajorFunction[i] = GdxPassThrough;
    DriverObject->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = GdxInternalIoctl;
    DriverObject->MajorFunction[IRP_MJ_POWER] = GdxPower;
    DriverObject->MajorFunction[IRP_MJ_PNP] = GdxPnp;

    HID_MINIDRIVER_REGISTRATION reg = { 1, DriverObject, RegistryPath, sizeof(GDX_DEV_EXT), FALSE, {0} };
    NTSTATUS st = HidRegisterMinidriver(&reg);
    if (!NT_SUCCESS(st)) return st;

    g_GdxHidCreate  = DriverObject->MajorFunction[IRP_MJ_CREATE];
    g_GdxHidClose   = DriverObject->MajorFunction[IRP_MJ_CLOSE];
    g_GdxHidCleanup = DriverObject->MajorFunction[0x12U /* IRP_MJ_CLEANUP */];
    g_GdxHidDevCtrl = DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL];
    g_GdxHidUnload  = DriverObject->DriverUnload;
    DriverObject->MajorFunction[IRP_MJ_CREATE]          = GdxCreateHook;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]           = GdxCloseHook;
    DriverObject->MajorFunction[0x12U /* CLEANUP */]    = GdxCleanupHook;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL]  = GdxDevCtrlHook;
    DriverObject->DriverUnload                          = GdxUnload;

    UNICODE_STRING devName;
    RtlInitUnicodeString(&devName, GOODIX_TOUCH_CTRL_DEV_NAME);
    RtlInitUnicodeString(&g_GdxCtrlSymLink, GOODIX_TOUCH_CTRL_SYMLINK);
    PDEVICE_OBJECT ctrl = NULL;
    if (NT_SUCCESS(IoCreateDevice(DriverObject, 0U, &devName, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &ctrl)) && ctrl) {
        if (NT_SUCCESS(IoCreateSymbolicLink(&g_GdxCtrlSymLink, &devName))) {
            g_GdxCtrlSymLinked = TRUE;
            ctrl->Flags |= DO_BUFFERED_IO;
            ctrl->Flags &= ~DO_DEVICE_INITIALIZING;
            g_GdxCtrlDev = ctrl;
        } else {
            IoDeleteDevice(ctrl);
        }
    }
    return STATUS_SUCCESS;
}

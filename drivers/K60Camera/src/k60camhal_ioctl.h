#pragma once
/*
 * k60camhal_ioctl.h - Shared Kernel/User ABI for Redmi K60 Pro (SM8550) Camera HAL
 * Used by K60CamHal.sys, k60camhal_cli.exe, and K60CamSource.dll (Win11 MF Virtual Camera).
 */
#include <stdint.h>

#define K60HAL_DEVICE_NAME      L"\\Device\\K60CamHal"
#define K60HAL_SYMLINK_NAME     L"\\DosDevices\\K60CamHal"
#define K60HAL_USER_PATH        "\\\\.\\K60CamHal"

/* METHOD_BUFFERED = 0, METHOD_OUT_DIRECT = 2 */
#define K60HAL_CTL_BUF(fn)      ((0x00000022U << 16) | (0U << 14) | ((fn) << 2) | 0U)
#define K60HAL_CTL_OUT(fn)      ((0x00000022U << 16) | (0U << 14) | ((fn) << 2) | 2U)

#define IOCTL_K60HAL_GET_CAPS     K60HAL_CTL_BUF(0x900) /* Query all 4 sensor specs */
#define IOCTL_K60HAL_START_STREAM K60HAL_CTL_BUF(0x901) /* Power on sensor & start 3-buf ring DMA */
#define IOCTL_K60HAL_STOP_STREAM  K60HAL_CTL_BUF(0x902) /* Stop DMA & safely power down sensor */
#define IOCTL_K60HAL_GET_STATUS   K60HAL_CTL_BUF(0x903) /* Query streaming stats, fps, smmu, VCM status */
#define IOCTL_K60HAL_SET_CTRL     K60HAL_CTL_BUF(0x904) /* Update exposure, gain, focus (non-blocking) */
#define IOCTL_K60HAL_WAIT_FRAME   K60HAL_CTL_OUT(0x905) /* Wait for next RAW10 frame (OUT_DIRECT: hdr + payload) */
#define IOCTL_K60HAL_VCM_PROBE    K60HAL_CTL_BUF(0x906) /* Read/test IMX800 DW9825A VCM actuator regs */
#define IOCTL_K60HAL_FLASH_CTRL   K60HAL_CTL_BUF(0x907) /* PM8550 SPMI Flash/Torch LED probe & safe control */

/* Flash LED modes */
#define K60HAL_FLASH_OFF          0U
#define K60HAL_FLASH_TORCH        1U    /* Continuous low-current fill light (<= 300 mA) */
#define K60HAL_FLASH_STROBE       2U    /* High-current timed strobe (<= 1000 mA, HW safety timer <= 1000 ms) */
#define K60HAL_FLASH_PROBE        0xFFU /* Read-only SPMI probe (never writes any PMIC register) */

/* Sensor IDs */
#define K60CAM_SENSOR_IMX800      0U  /* Rear Main 50MP (12.6MP 4096x3072 / 1920x1080, 3-trio C-PHY, DW9825A AF) */
#define K60CAM_SENSOR_OV16A1Q     1U  /* Front 16MP (4MP 2304x1728, 4-lane D-PHY) */
#define K60CAM_SENSOR_OV08D10     2U  /* Rear Ultra-Wide 8MP (3264x2448 / 2560x1920, 2-lane D-PHY) */
#define K60CAM_SENSOR_OV02B10     3U  /* Rear Macro 2MP (1600x1200, 1-lane D-PHY) */
#define K60CAM_SENSOR_COUNT       4U

/* Bayer orders */
#define K60CAM_BAYER_BGGR         0U
#define K60CAM_BAYER_GBRG         1U
#define K60CAM_BAYER_GRBG         2U
#define K60CAM_BAYER_RGGB         3U

/* Start stream flags */
#define K60HAL_START_ALT_MODE     (1U << 0) /* IMX800: 1920x1080; OV08D10: 2560x1920 */
#define K60HAL_START_TEST_PATTERN (1U << 1)
#define K60HAL_START_NO_VCM       (1U << 2) /* Skip DW9825A VCM init on IMX800 */

/* Control dirty mask */
#define K60HAL_CTRL_EXPOSURE      (1U << 0) /* exp_lines */
#define K60HAL_CTRL_GAIN          (1U << 1) /* gain_x256 (256 = 1.0x) */
#define K60HAL_CTRL_FOCUS         (1U << 2) /* focus_pos (0..1023, IMX800 DW9825A) */

typedef struct {
    uint32_t sensor_id;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t frame_bytes;
    uint32_t bayer_order;
    uint32_t black_level;
    uint32_t fps_num;
    uint32_t min_exp_lines;
    uint32_t max_exp_lines;
    uint32_t default_exp_lines;
    uint32_t min_gain_x256;
    uint32_t max_gain_x256;
    uint32_t default_gain_x256;
    uint32_t has_vcm;
    uint32_t max_focus_pos;
    uint32_t mount_angle;     /* Degrees CW to upright in landscape/portrait */
    uint32_t is_front;
    char     name[32];
} K60HAL_SENSOR_CAP;

typedef struct {
    uint32_t version;         /* 0x00010000 */
    uint32_t sensor_count;
    K60HAL_SENSOR_CAP sensors[K60CAM_SENSOR_COUNT];
} K60HAL_CAPS;

typedef struct {
    uint32_t sensor_id;
    uint32_t flags;
    uint32_t settle_cnt;      /* 0 = auto default */
    uint32_t reserved;
} K60HAL_START_REQ;

typedef struct {
    uint32_t mask;            /* K60HAL_CTRL_* bitmask */
    uint32_t exp_lines;       /* Sensor coarse integration lines */
    uint32_t gain_x256;       /* Linear gain * 256 (256 = 1.0x) */
    uint32_t focus_pos;       /* VCM DAC position 0..1023 */
} K60HAL_CTRL_REQ;

typedef struct {
    uint32_t last_seq;        /* Wait until frame_seq > last_seq (0 = return latest immediately if ready) */
    uint32_t timeout_ms;      /* Max wait in ms (clamped 1..5000) */
} K60HAL_WAIT_REQ;

/* Prepended to the output buffer of IOCTL_K60HAL_WAIT_FRAME (64 bytes, 16-byte aligned) */
typedef struct {
    uint32_t magic;           /* 'K60F' = 0x4630364B */
    uint32_t sensor_id;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t payload_bytes;
    uint32_t frame_seq;
    uint32_t exp_lines;
    uint32_t gain_x256;
    uint32_t focus_pos;
    uint32_t bayer_order;
    uint32_t black_level;
    uint64_t qpc_timestamp;
    uint64_t qpc_freq;
} K60HAL_FRAME_HDR;

typedef struct {
    uint32_t streaming;
    uint32_t sensor_id;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t frame_bytes;
    uint32_t frame_seq;
    uint32_t sof_count;
    uint32_t drop_count;
    uint32_t exp_lines;
    uint32_t gain_x256;
    uint32_t focus_pos;
    uint32_t vcm_ok;
    uint32_t cci_err_count;
    uint32_t smmu_gfsr;
    uint32_t last_rx_irq;
    uint32_t last_rdi_irq;
    uint32_t last_error;
    uint32_t ring_slots;
    uint64_t dma_pa0;
} K60HAL_STATUS;

typedef struct {
    uint32_t vcm_present;
    uint32_t init_ok;
    uint32_t write_ok;
    uint32_t read_ok;
    uint8_t  regs_before[8];
    uint8_t  regs_after[8];
    uint32_t test_pos;
    uint32_t last_cci_st;
} K60HAL_VCM_PROBE_OUT;

typedef struct {
    uint32_t mode;            /* K60HAL_FLASH_OFF / TORCH / STROBE / PROBE */
    uint32_t current_ma;      /* Desired current in mA (clamped safely in kernel) */
    uint32_t timeout_ms;      /* HW safety timer for STROBE in ms (clamped 50..1000) */
    uint32_t reserved;
} K60HAL_FLASH_REQ;

typedef struct {
    uint32_t ok;
    uint32_t spmi_version;
    uint32_t apid;
    uint32_t write_ee;
    uint32_t last_status;
    uint8_t  rev;
    uint8_t  type;            /* Expect 0x18 */
    uint8_t  subtype;         /* Expect 0x07 (MVFLASH_4CH) */
    uint8_t  status1;
    uint8_t  status2;
    uint8_t  module_en;
    uint8_t  chan_en;
    uint8_t  itarget0;
} K60HAL_FLASH_OUT;

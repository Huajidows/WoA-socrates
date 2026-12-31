#ifndef GOODIX_TOUCH_CTRL_H
#define GOODIX_TOUCH_CTRL_H

#include <stdint.h>

#define GOODIX_TOUCH_CTRL_DEV_NAME     L"\\Device\\GoodixTouch"
#define GOODIX_TOUCH_CTRL_SYMLINK      L"\\DosDevices\\GoodixTouch"
#define GOODIX_TOUCH_CTRL_USER_PATH    L"\\\\.\\GoodixTouch"
#define GOODIX_TOUCH_REG_PARAMS_PATH   L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\GoodixBerlinTouch\\Parameters"

#define FILE_DEVICE_GOODIX_TOUCH       0x8004U
/* METHOD_BUFFERED=0, FILE_READ_ACCESS=1, FILE_WRITE_ACCESS=2 */
#define IOCTL_GOODIX_TOUCH_GET_STATUS  ((0x8004U << 16) | (1U << 14) | (0x800U << 2) | 0U) /* 0x80046000 */
#define IOCTL_GOODIX_TOUCH_GET_CONFIG  ((0x8004U << 16) | (1U << 14) | (0x801U << 2) | 0U) /* 0x80046004 */
#define IOCTL_GOODIX_TOUCH_SET_CONFIG  ((0x8004U << 16) | (2U << 14) | (0x802U << 2) | 0U) /* 0x8004A008 */

#define GOODIX_TOUCH_ABI_VERSION       1U
#define GOODIX_TOUCH_CFG_PERSIST       (1U << 0)

#define GOODIX_TOUCH_CAP_DOUBLE_TAP    (1U << 0)
#define GOODIX_TOUCH_CAP_FOD_ZONE      (1U << 1)
#define GOODIX_TOUCH_CAP_HID_WAKE      (1U << 2)

#define GOODIX_TOUCH_ACT_DISPLAY_OFF   (1U << 0)
#define GOODIX_TOUCH_ACT_IN_D3         (1U << 1)
#define GOODIX_TOUCH_ACT_GESTURE_MODE  (1U << 2)
#define GOODIX_TOUCH_ACT_LAST_CMD_OK   (1U << 3)

typedef struct _GOODIX_TOUCH_WAKE_CONFIG {
    uint32_t Version;        /* 1 */
    uint32_t Size;           /* 24 */
    uint32_t DoubleTapWake;  /* 0/1 */
    uint32_t FodZoneWake;    /* 0/1 */
    uint32_t Flags;          /* bit0=PersistToRegistry */
    uint32_t Reserved;       /* 0 */
} GOODIX_TOUCH_WAKE_CONFIG;

typedef struct _GOODIX_TOUCH_STATUS {
    uint32_t Version;             /* 1 */
    uint32_t Size;                /* 48 */
    uint32_t Capabilities;        /* 0x07 */
    uint32_t ActiveFlags;         /* bit0=DisplayOff, bit1=InD3, bit2=GestureMode, bit3=LastCmdOk */
    uint32_t DoubleTapWake;       /* 0/1 */
    uint32_t FodZoneWake;         /* 0/1 */
    uint32_t DoubleTapWakeCount;
    uint32_t FodWakeCount;
    uint32_t LastGestureCode;     /* 0xCC=DoubleTap, 0x46=FodDown, 0x4C=SingleTap, 0x55=FodUp */
    uint32_t GestureCmdFailCount;
    uint32_t AppliedGeneration;
    uint32_t Reserved;            /* 0 */
} GOODIX_TOUCH_STATUS;

_Static_assert(sizeof(GOODIX_TOUCH_WAKE_CONFIG) == 24U, "GOODIX_TOUCH_WAKE_CONFIG must be 24 bytes");
_Static_assert(sizeof(GOODIX_TOUCH_STATUS) == 48U, "GOODIX_TOUCH_STATUS must be 48 bytes");

#endif /* GOODIX_TOUCH_CTRL_H */

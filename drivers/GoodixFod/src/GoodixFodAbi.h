/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * GoodixFodAbi.h - small shared ABI between GoodixFod.sys and
 * GoodixFodOverlay.exe (the under-display optical fingerprint illumination
 * helper).
 *
 * Adapted from the working spacewar-fingerprint FOD-overlay design
 * (https://github.com/frost-1256/spacewar-fingerprint, MIT).  The Windows
 * Hello framework has no API for "light up the screen above the optical
 * sensor"; instead the WBDI driver publishes the current capture state on a
 * separate non-exclusive control device and a LocalSystem service shows a
 * pure-white spot above the lock screen / Settings while Windows Hello is
 * collecting a fingerprint.
 */
#pragma once
#include <stdint.h>

#ifndef CTL_CODE
#define CTL_CODE(DeviceType, Function, Method, Access) \
    (((uint32_t)(DeviceType) << 16) | ((uint32_t)(Access) << 14) | \
     ((uint32_t)(Function) << 2) | (uint32_t)(Method))
#endif
#ifndef METHOD_BUFFERED
#define METHOD_BUFFERED 0u
#endif
#ifndef FILE_READ_ACCESS
#define FILE_READ_ACCESS 0x0001u
#endif
#ifndef FILE_WRITE_ACCESS
#define FILE_WRITE_ACCESS 0x0002u
#endif
#ifndef FILE_ANY_ACCESS
#define FILE_ANY_ACCESS 0u
#endif

/* Control device exposed by GoodixFod.sys for GoodixFodOverlay.exe.
 * Non-exclusive: WbioSrvc keeps its own exclusive WBDI handle. */
#define GOODIX_FOD_CTRL_DEVICE_NAME L"\\Device\\GoodixFodCtrl"
#define GOODIX_FOD_CTRL_DOS_NAME    L"\\DosDevices\\GoodixFodCtrl"
#define GOODIX_FOD_CTRL_USER_PATH   L"\\\\.\\GoodixFodCtrl"

#define FILE_DEVICE_GOODIX_FOD      0x8F12u

#define IOCTL_GOODIX_FOD_GET_STATE \
    CTL_CODE(FILE_DEVICE_GOODIX_FOD, 0x800u, METHOD_BUFFERED, FILE_READ_ACCESS)

/* 0.3.0: finger-down trigger handshake (same idea as the reference driver's
 * IOCTL_SPFP_FOD_TRIGGER).  The driver arms a capture and waits; the overlay
 * shows the dark target, lights the pure-white spot as soon as the finger
 * touches it, waits 60 ms for the panel to settle, then sends TRIGGER with
 * the seq of the ARMED state it saw.  The driver captures exactly one image
 * for that press.  CANCEL on finger-up clears a trigger that the worker has
 * not consumed yet (early lift).  FILE_ANY_ACCESS: the overlay's handle is
 * opened GENERIC_READ; these controls expose no data. */
#define IOCTL_GOODIX_FOD_TRIGGER \
    CTL_CODE(FILE_DEVICE_GOODIX_FOD, 0x801u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_GOODIX_FOD_CANCEL \
    CTL_CODE(FILE_DEVICE_GOODIX_FOD, 0x802u, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* FOD feedback states (displayed by the overlay). */
#define GOODIX_FOD_FB_IDLE         0u
#define GOODIX_FOD_FB_ARMED        1u
#define GOODIX_FOD_FB_CAPTURING    2u
#define GOODIX_FOD_FB_OK           3u
#define GOODIX_FOD_FB_RETRY        4u
#define GOODIX_FOD_FB_NO_MATCH     5u
#define GOODIX_FOD_FB_MATCHED      6u
#define GOODIX_FOD_FB_ENROLL_DONE  7u

/* WINBIO_BIR_PURPOSE values (kept here so the overlay need not include winbio headers). */
#define GOODIX_FOD_PURPOSE_VERIFY                 0x01u
#define GOODIX_FOD_PURPOSE_IDENTIFY               0x02u
#define GOODIX_FOD_PURPOSE_ENROLL                 0x04u
#define GOODIX_FOD_PURPOSE_ENROLL_FOR_VERIFICATION 0x08u
#define GOODIX_FOD_PURPOSE_ENROLL_FOR_IDENTIFICATION 0x10u

#define GOODIX_FOD_ENROLL_SAMPLES  15u

#pragma pack(push, 4)
typedef struct _GOODIX_FOD_TRIGGER_IN {
    uint32_t seq;      /* seq of the ARMED state the overlay saw; 0 = current */
    uint32_t reserved;
} GOODIX_FOD_TRIGGER_IN;

typedef struct _GOODIX_FOD_STATE {
    uint32_t seq;          /* incremented on every published state change */
    uint32_t armed;        /* 1 = IOCTL_BIOMETRIC_CAPTURE_DATA is pending */
    uint32_t purpose;      /* WINBIO_BIR_PURPOSE of the pending capture */
    uint32_t feedback;     /* GOODIX_FOD_FB_* */
    int32_t  last_err;     /* Goodix TA status of the last capture */
    uint32_t samples_rem;  /* remaining enrollment samples (TA value) */
    uint32_t matched_fid;  /* non-zero on match / accepted enrollment */
    uint32_t reserved;
} GOODIX_FOD_STATE;
#pragma pack(pop)

#if defined(__cplusplus)
static_assert(sizeof(GOODIX_FOD_STATE) == 32, "GOODIX_FOD_STATE size");
static_assert(sizeof(GOODIX_FOD_TRIGGER_IN) == 8, "GOODIX_FOD_TRIGGER_IN size");
#endif

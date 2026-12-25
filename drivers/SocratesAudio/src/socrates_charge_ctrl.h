#ifndef SOCRATES_CHARGE_CTRL_H
#define SOCRATES_CHARGE_CTRL_H

#include <stdint.h>
#include "winsheng_battmgr_ipc.h"

/*
 * Pure-C control-panel ABI & validation helpers for \\.\SocratesCharge
 * (hosted as a secure side-channel control device inside QcomAudio.sys v2.5.0.0).
 */

#define SOCRATES_CHARGE_DEV_NAME    L"\\Device\\SocratesCharge"
#define SOCRATES_CHARGE_SYMLINK     L"\\DosDevices\\SocratesCharge"
#define SOCRATES_CHARGE_SDDL        L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GR;;;BU)"

#define IOCTL_SOCRATES_CHARGE_GET_TELEMETRY     0x80016000U /* CTL_CODE(0x8001, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS) */
#define IOCTL_SOCRATES_CHARGE_GET_POLICY        0x80016004U /* CTL_CODE(0x8001, 0x801, METHOD_BUFFERED, FILE_READ_ACCESS) */
#define IOCTL_SOCRATES_CHARGE_SET_POLICY        0x8001A008U /* CTL_CODE(0x8001, 0x802, METHOD_BUFFERED, FILE_WRITE_ACCESS) */
#define IOCTL_SOCRATES_CHARGE_RELOAD_CONFIG     0x8001A00CU /* CTL_CODE(0x8001, 0x803, METHOD_BUFFERED, FILE_WRITE_ACCESS) */
#define IOCTL_SOCRATES_CHARGE_GET_TELEMETRY_EX  0x80016010U /* CTL_CODE(0x8001, 0x804, METHOD_BUFFERED, FILE_READ_ACCESS) */

#define SOCRATES_CHARGE_VERSION                 1U
#define SOCRATES_CHARGE_LIMIT_MIN_PCT           60U
#define SOCRATES_CHARGE_LIMIT_MAX_PCT           95U

/* SOCRATES_CHARGE_TELEMETRY.ChargingState */
#define SOCRATES_CHG_STATE_UNKNOWN              0U
#define SOCRATES_CHG_STATE_DISCHARGING          1U
#define SOCRATES_CHG_STATE_CHARGING             2U
#define SOCRATES_CHG_STATE_FULL                 3U
#define SOCRATES_CHG_STATE_LIMIT_HELD           4U
#define SOCRATES_CHG_STATE_ERROR                5U

/* SOCRATES_CHARGE_TELEMETRY.Flags */
#define SOCRATES_CHG_FLAG_BATTMGR_READY         (1U << 0)
#define SOCRATES_CHG_FLAG_THERMAL_FOLDBACK      (1U << 1)
#define SOCRATES_CHG_FLAG_FAULT                 (1U << 2)
#define SOCRATES_CHG_FLAG_POWER_VALID           (1U << 3)
#define SOCRATES_CHG_FLAG_POLICY_PENDING        (1U << 4)
#define SOCRATES_CHG_FLAG_USB_ONLINE            (1U << 5)
#define SOCRATES_CHG_FLAG_FORCE_BYPASS_ACTIVE   (1U << 6)
#define SOCRATES_CHG_FLAG_SUPPORTS_FORCE_BYPASS (1U << 7)

/* SOCRATES_CHARGE_POLICY.Flags */
#define SOCRATES_CHG_POL_PERSIST_REGISTRY       (1U << 0)
#define SOCRATES_CHG_POL_APPLY_IMMEDIATELY      (1U << 1)
#define SOCRATES_CHG_POL_FORCE_BYPASS           (1U << 2)

#define SOCRATES_FORCE_BYPASS_MIN_SAFE_SOC      5U

typedef struct _SOCRATES_CHARGE_TELEMETRY {
    uint32_t Version;              /* 1 */
    uint32_t Size;                 /* 64 */
    int64_t  Timestamp100ns;       /* KeQuerySystemTimePrecise (FILETIME UTC 100ns) */
    uint32_t CapacityPct;          /* 0..100, 0xFFFFFFFF = unknown */
    uint32_t VoltageMv;            /* mV */
    int32_t  CurrentMa;            /* mA (+ = charging, - = discharging) */
    int32_t  PowerMw;              /* mW (+ = charging, - = discharging) */
    int32_t  TempDeciC;            /* 0.1 C */
    uint32_t ChargingState;        /* SOCRATES_CHG_STATE_* */
    uint32_t FreePpsActive;        /* 0/1: unlocked by FreePPS */
    uint32_t FreePpsNegotiatedMv;  /* USB VBUS voltage mV */
    uint32_t FreePpsNegotiatedMa;  /* USB bus current mA */
    uint32_t ChargeLimitPctActive; /* 0 (disabled) or 60..95 */
    uint32_t FreePpsEnabledConfig; /* 0/1 */
    uint32_t Flags;                /* SOCRATES_CHG_FLAG_* */
} SOCRATES_CHARGE_TELEMETRY;

typedef struct _SOCRATES_CHARGE_TELEMETRY_EX {
    SOCRATES_CHARGE_TELEMETRY Base;
    uint32_t UsbType;              /* WINSHENG_USB_TYPE_* */
    uint32_t RealType;             /* XM_BATT_REAL_TYPE (0x07) */
    uint32_t PowerMaxW;            /* W */
    uint32_t PdVerified;           /* XM_BATT_PD_VERIFED (0x18) */
    uint32_t FastchgMode;          /* XM_BATT_FASTCHGMODE (0x2b) */
    uint32_t SmartChgRaw;          /* XM_PROP_SMART_CHG (0x70) */
    uint32_t ChargeInhibited;      /* 1 when smart_chg bypass holding */
    uint32_t Health;               /* BATT_HEALTH (1=Good, 2=Overheat, ...) */
    uint32_t SohPercent;           /* 1..100, 0=unknown */
    uint32_t AppliedSeq;           /* increments on every policy application */
} SOCRATES_CHARGE_TELEMETRY_EX;

typedef struct _SOCRATES_CHARGE_POLICY {
    uint32_t Version;              /* 1 */
    uint32_t Size;                 /* 24 */
    uint32_t FreePpsEnable;        /* 0 or 1 */
    uint32_t ChargeLimitPct;       /* 0 (disabled/100%) or 60..95 */
    uint32_t Flags;                /* SOCRATES_CHG_POL_* */
    uint32_t Reserved;             /* 0 */
} SOCRATES_CHARGE_POLICY;

_Static_assert(sizeof(SOCRATES_CHARGE_TELEMETRY) == 64U, "SOCRATES_CHARGE_TELEMETRY must be 64 bytes");
_Static_assert(sizeof(SOCRATES_CHARGE_POLICY) == 24U, "SOCRATES_CHARGE_POLICY must be 24 bytes");
_Static_assert(sizeof(SOCRATES_CHARGE_TELEMETRY_EX) == 104U, "SOCRATES_CHARGE_TELEMETRY_EX must be 104 bytes");

/* Valid ChargeLimitPct: 0 (disabled / charge to 100%) OR 60..95 inclusive. */
static inline int socrates_charge_limit_valid(uint32_t pct) {
    return (pct == 0U || (pct >= SOCRATES_CHARGE_LIMIT_MIN_PCT && pct <= SOCRATES_CHARGE_LIMIT_MAX_PCT)) ? 1 : 0;
}

static inline int socrates_charge_policy_validate(const SOCRATES_CHARGE_POLICY *pol) {
    if (!pol) return -1;
    if (pol->Version != SOCRATES_CHARGE_VERSION || pol->Size != (uint32_t)sizeof(SOCRATES_CHARGE_POLICY)) {
        return -1;
    }
    if (pol->FreePpsEnable > 1U) return -1;
    if (!socrates_charge_limit_valid(pol->ChargeLimitPct)) return -1;
    if ((pol->Flags & ~(SOCRATES_CHG_POL_PERSIST_REGISTRY |
                        SOCRATES_CHG_POL_APPLY_IMMEDIATELY |
                        SOCRATES_CHG_POL_FORCE_BYPASS)) != 0U) {
        return -1;
    }
    return 0;
}

static inline uint32_t socrates_charge_map_state(const WINSHENG_BATTMGR_SNAPSHOT *snap, int fault) {
    if (fault) return SOCRATES_CHG_STATE_ERROR;
    if (!snap) return SOCRATES_CHG_STATE_UNKNOWN;
    if (snap->ChargeInhibited != 0U) return SOCRATES_CHG_STATE_LIMIT_HELD;
    switch (snap->BattStatus) {
    case WINSHENG_PSY_STATUS_CHARGING:     return SOCRATES_CHG_STATE_CHARGING;
    case WINSHENG_PSY_STATUS_DISCHARGING:  return SOCRATES_CHG_STATE_DISCHARGING;
    case WINSHENG_PSY_STATUS_NOT_CHARGING: return SOCRATES_CHG_STATE_DISCHARGING;
    case WINSHENG_PSY_STATUS_FULL:         return SOCRATES_CHG_STATE_FULL;
    default:                               return SOCRATES_CHG_STATE_UNKNOWN;
    }
}

static inline void socrates_charge_build_telemetry_ex(
    const WINSHENG_BATTMGR_SNAPSHOT *snap,
    int has_snap,
    int64_t timestamp_100ns,
    uint32_t active_limit_pct,
    uint32_t active_freepps_cfg,
    uint32_t active_freepps_unlocked,
    int policy_pending,
    int fault,
    int force_bypass_active,
    uint32_t applied_seq,
    SOCRATES_CHARGE_TELEMETRY_EX *out)
{
    for (uint32_t i = 0; i < sizeof(*out); i++) ((uint8_t *)out)[i] = 0;
    out->Base.Version = SOCRATES_CHARGE_VERSION;
    out->Base.Size = (uint32_t)sizeof(SOCRATES_CHARGE_TELEMETRY);
    out->Base.Timestamp100ns = timestamp_100ns;
    out->Base.CapacityPct = 0xFFFFFFFFU;
    out->Base.ChargeLimitPctActive = active_limit_pct;
    out->Base.FreePpsEnabledConfig = active_freepps_cfg ? 1U : 0U;
    out->Base.FreePpsActive = active_freepps_unlocked ? 1U : 0U;
    out->AppliedSeq = applied_seq;

    uint32_t flags = SOCRATES_CHG_FLAG_SUPPORTS_FORCE_BYPASS;
    if (fault) flags |= SOCRATES_CHG_FLAG_FAULT;
    if (policy_pending) flags |= SOCRATES_CHG_FLAG_POLICY_PENDING;
    if (force_bypass_active) flags |= SOCRATES_CHG_FLAG_FORCE_BYPASS_ACTIVE;

    if (has_snap && snap) {
        flags |= SOCRATES_CHG_FLAG_BATTMGR_READY;
        if (snap->ValidMask & WINSHENG_BM_VALID_SOC) out->Base.CapacityPct = snap->Percent;
        if (snap->ValidMask & WINSHENG_BM_VALID_VOLT) out->Base.VoltageMv = snap->VoltageMv;
        if (snap->ValidMask & WINSHENG_BM_VALID_CURR) out->Base.CurrentMa = snap->CurrentMa;
        if ((snap->ValidMask & (WINSHENG_BM_VALID_VOLT | WINSHENG_BM_VALID_CURR)) ==
            (WINSHENG_BM_VALID_VOLT | WINSHENG_BM_VALID_CURR)) {
            int64_t mw = ((int64_t)snap->VoltageMv * (int64_t)snap->CurrentMa) / 1000LL;
            out->Base.PowerMw = (int32_t)mw;
            flags |= SOCRATES_CHG_FLAG_POWER_VALID;
        }
        if (snap->ValidMask & WINSHENG_BM_VALID_TEMP) out->Base.TempDeciC = snap->TempC_x100 / 10;
        if (snap->UsbOnline != 0U) {
            flags |= SOCRATES_CHG_FLAG_USB_ONLINE;
            out->Base.FreePpsNegotiatedMv = snap->UsbVoltageMv;
            out->Base.FreePpsNegotiatedMa = snap->UsbCurrentMa;
        }
        if (snap->Health == 2U /* POWER_SUPPLY_HEALTH_OVERHEAT */) {
            flags |= SOCRATES_CHG_FLAG_THERMAL_FOLDBACK;
        }
        out->Base.ChargingState = socrates_charge_map_state(snap, fault);
        out->UsbType = snap->UsbType;
        out->RealType = snap->RealType;
        out->PowerMaxW = snap->PowerMaxW;
        out->PdVerified = snap->PdVerified;
        out->FastchgMode = snap->FastchgMode;
        out->SmartChgRaw = snap->SmartChgRaw;
        out->ChargeInhibited = snap->ChargeInhibited;
        out->Health = snap->Health;
        out->SohPercent = snap->SohPercent;
    } else if (fault) {
        out->Base.ChargingState = SOCRATES_CHG_STATE_ERROR;
    }

    out->Base.Flags = flags;
}

#endif /* SOCRATES_CHARGE_CTRL_H */

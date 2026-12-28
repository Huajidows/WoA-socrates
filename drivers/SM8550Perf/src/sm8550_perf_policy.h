#ifndef SM8550_PERF_POLICY_H
#define SM8550_PERF_POLICY_H

#include <stdint.h>

/*
 * Pure-C control-panel ABI & thermal/power-mode policy engine for SM8550Perf.sys v2.3.0.0.
 * Shared identically between the Windows ARM64 kernel driver and host unit tests.
 */

/* Legacy IOCTLs (preserved byte-for-byte) */
#define IOCTL_PERF_GET_STATUS           0x80002000U
#define IOCTL_PERF_SET_CEILING          0x80002004U
#define IOCTL_PERF_GET_SLEEP_STATS      0x80002008U
/* 0x8000200C reserved/unused */
#define IOCTL_PERF_GET_GIC_SPI          0x80002010U
#define IOCTL_PERF_GET_MSI_HEAL_COUNT   0x80002014U

/* New Control-Panel IOCTLs (METHOD_BUFFERED) */
#define IOCTL_PERF_GET_THERMAL_POLICY   0x80006014U /* CTL_CODE(0x8000, 0x805, METHOD_BUFFERED, FILE_READ_ACCESS) */
#define IOCTL_PERF_SET_THERMAL_POLICY   0x8000A018U /* CTL_CODE(0x8000, 0x806, METHOD_BUFFERED, FILE_WRITE_ACCESS) */
#define IOCTL_PERF_GET_EXT_STATUS       0x8000601CU /* CTL_CODE(0x8000, 0x807, METHOD_BUFFERED, FILE_READ_ACCESS) */

/* Normalized Effective Power Mode IDs */
#define PERF_PWR_MODE_SAVER             0U
#define PERF_PWR_MODE_BALANCED          1U
#define PERF_PWR_MODE_PERFORMANCE       2U
#define PERF_PWR_MODE_COUNT             3U

/* Windows PO_EFFECTIVE_POWER_MODE enum values (wdm.h) */
#define PERF_PO_EPM_BATTERY_SAVER       0
#define PERF_PO_EPM_BETTER_BATTERY      1
#define PERF_PO_EPM_BALANCED            2
#define PERF_PO_EPM_HIGH_PERF           3
#define PERF_PO_EPM_MAX_PERF            4
#define PERF_PO_EPM_GAME_MODE           5
#define PERF_PO_EPM_MIXED_REALITY       6

/* Safety limits (0.1 degC units; thermal protection can never be disabled) */
#define PERF_THERM_VERSION              1U
#define PERF_THERM_MIN_DECIC            650U   /* 65.0 C */
#define PERF_THERM_MAX_DECIC            1020U  /* 102.0 C */
#define PERF_THERM_MIN_GAP_DECIC        20U    /* hard >= soft + 2.0 C */
#define PERF_THERM_MAX_SOFT_DECIC       (PERF_THERM_MAX_DECIC - PERF_THERM_MIN_GAP_DECIC) /* 1000 */
#define PERF_THERM_HYST_MC              2000   /* 2.0 C hysteresis */

#define PERF_THERM_FLAG_APPLY_OVERRIDE  (1U << 0)
#define PERF_THERM_FLAG_RESET_DEFAULT   (1U << 1)
#define PERF_THERM_FLAG_DRIVER_READONLY (1U << 2)

#define PERF_CEILING_MIN_PCT            20U
#define PERF_CEILING_MAX_PCT            100U

#define PERF_TEMP_UNAVAILABLE           ((int32_t)0x80000000U)

#define PERF_EXT_FLAG_GPU_TEMP_VALID    (1U << 0)
#define PERF_EXT_FLAG_OVERRIDE_ACTIVE   (1U << 1)
#define PERF_EXT_FLAG_WDT_ARMED         (1U << 2)
#define PERF_EXT_FLAG_LOW_POWER_STATE   (1U << 3)
#define PERF_EXT_FLAG_EPM_REGISTERED    (1U << 4)

typedef struct _PERF_THERMAL_POLICY {
    uint32_t Version;           /* 1 */
    uint32_t Size;              /* 32 */
    uint32_t PowerModeId;       /* 0=PowerSaver, 1=Balanced, 2=Performance */
    uint32_t CpuSoftLimitDeciC; /* 0.1 C */
    uint32_t CpuHardLimitDeciC; /* 0.1 C */
    uint32_t MinAllowedDeciC;   /* 650 (65.0 C) */
    uint32_t MaxAllowedDeciC;   /* 1020 (102.0 C) */
    uint32_t Flags;             /* bit0=ApplyOverride/OverrideActive, bit1=ResetToDefault, bit2=DriverReadOnly */
} PERF_THERMAL_POLICY;

typedef struct _PERF_EXT_STATUS_OUT {
    uint32_t Version;               /* 1 */
    uint32_t Size;                  /* 112 */
    uint32_t EffectivePowerMode;    /* 0=PowerSaver, 1=Balanced, 2=Performance */
    uint32_t RawEffectivePowerMode; /* Windows PO_EFFECTIVE_POWER_MODE enum value */
    uint32_t UserCeilingPct;        /* 20..100 */
    uint32_t AppliedCeilingPct;     /* 20..100 */
    int32_t  CpuMaxTempMc;          /* millidegrees C */
    int32_t  GpuMaxTempMc;          /* TSENS2 sensors 1..8 peak (mC), PERF_TEMP_UNAVAILABLE if invalid */
    uint32_t ThermalZone;           /* 0=normal, 1=soft trip active, 2=hard trip active */
    uint32_t ActiveSoftLimitDeciC;  /* 0.1 C */
    uint32_t ActiveHardLimitDeciC;  /* 0.1 C */
    uint32_t Flags;                 /* PERF_EXT_FLAG_* */
    uint32_t ClusterUtilPct[4];     /* D0=L3, D1=Silver, D2=Gold, D3=Prime */
    uint32_t ClusterFreqKhz[4];     /* D0..D3 current voted frequency (kHz) */
    uint32_t ClusterCoolState[4];   /* D0..D3 cooling step */
    int32_t  ClusterTempMc[4];      /* D0..D3 peak TSENS temperature (mC) */
} PERF_EXT_STATUS_OUT;

_Static_assert(sizeof(PERF_THERMAL_POLICY) == 32U, "PERF_THERMAL_POLICY must be 32 bytes");
_Static_assert(sizeof(PERF_EXT_STATUS_OUT) == 112U, "PERF_EXT_STATUS_OUT must be 112 bytes");

typedef struct _PERF_MODE_OVERRIDE {
    uint8_t  active;
    uint8_t  pad[3];
    uint32_t soft_deci_c;
    uint32_t hard_deci_c;
} PERF_MODE_OVERRIDE;

typedef struct _PERF_POLICY_STATE {
    uint32_t           active_mode;     /* PERF_PWR_MODE_* */
    int32_t            raw_mode;        /* PO_EFFECTIVE_POWER_MODE */
    PERF_MODE_OVERRIDE overrides[PERF_PWR_MODE_COUNT];
} PERF_POLICY_STATE;

static inline uint32_t perf_map_po_epm_to_profile(int32_t raw_mode) {
    switch (raw_mode) {
    case PERF_PO_EPM_BATTERY_SAVER:
    case PERF_PO_EPM_BETTER_BATTERY:
        return PERF_PWR_MODE_SAVER;
    case PERF_PO_EPM_HIGH_PERF:
    case PERF_PO_EPM_MAX_PERF:
    case PERF_PO_EPM_GAME_MODE:
    case PERF_PO_EPM_MIXED_REALITY:
        return PERF_PWR_MODE_PERFORMANCE;
    case PERF_PO_EPM_BALANCED:
    default:
        return PERF_PWR_MODE_BALANCED;
    }
}

static inline void perf_default_limits_for_mode(uint32_t mode, uint32_t *out_soft_deci, uint32_t *out_hard_deci) {
    uint32_t soft = 900U, hard = 950U;
    if (mode == PERF_PWR_MODE_SAVER) {
        soft = 800U; hard = 850U;
    } else if (mode == PERF_PWR_MODE_PERFORMANCE) {
        soft = 950U; hard = 1000U;
    }
    if (out_soft_deci) *out_soft_deci = soft;
    if (out_hard_deci) *out_hard_deci = hard;
}

static inline void perf_policy_init(PERF_POLICY_STATE *st) {
    for (uint32_t i = 0; i < sizeof(*st); i++) ((uint8_t *)st)[i] = 0;
    st->active_mode = PERF_PWR_MODE_BALANCED;
    st->raw_mode = PERF_PO_EPM_BALANCED;
}

static inline void perf_policy_get(const PERF_POLICY_STATE *st, uint32_t mode, PERF_THERMAL_POLICY *out) {
    for (uint32_t i = 0; i < sizeof(*out); i++) ((uint8_t *)out)[i] = 0;
    if (mode >= PERF_PWR_MODE_COUNT) mode = st->active_mode;
    uint32_t soft = 0, hard = 0;
    uint32_t flags = 0;
    if (st->overrides[mode].active) {
        soft = st->overrides[mode].soft_deci_c;
        hard = st->overrides[mode].hard_deci_c;
        flags |= PERF_THERM_FLAG_APPLY_OVERRIDE;
    } else {
        perf_default_limits_for_mode(mode, &soft, &hard);
    }
    out->Version = PERF_THERM_VERSION;
    out->Size = (uint32_t)sizeof(PERF_THERMAL_POLICY);
    out->PowerModeId = mode;
    out->CpuSoftLimitDeciC = soft;
    out->CpuHardLimitDeciC = hard;
    out->MinAllowedDeciC = PERF_THERM_MIN_DECIC;
    out->MaxAllowedDeciC = PERF_THERM_MAX_DECIC;
    out->Flags = flags;
}

/* Returns 0 on success, -1 on invalid parameter */
static inline int perf_policy_apply(PERF_POLICY_STATE *st, const PERF_THERMAL_POLICY *in, PERF_THERMAL_POLICY *out) {
    if (!st || !in) return -1;
    if (in->Version != PERF_THERM_VERSION || in->Size != (uint32_t)sizeof(PERF_THERMAL_POLICY)) return -1;
    if (in->PowerModeId >= PERF_PWR_MODE_COUNT) return -1;
    /* Reject conflicting apply + reset flags */
    uint32_t req = in->Flags & (PERF_THERM_FLAG_APPLY_OVERRIDE | PERF_THERM_FLAG_RESET_DEFAULT);
    if (req == (PERF_THERM_FLAG_APPLY_OVERRIDE | PERF_THERM_FLAG_RESET_DEFAULT) || req == 0U) return -1;

    uint32_t m = in->PowerModeId;
    if (req & PERF_THERM_FLAG_RESET_DEFAULT) {
        st->overrides[m].active = 0U;
        st->overrides[m].soft_deci_c = 0U;
        st->overrides[m].hard_deci_c = 0U;
    } else {
        if (in->CpuSoftLimitDeciC < PERF_THERM_MIN_DECIC || in->CpuSoftLimitDeciC > PERF_THERM_MAX_SOFT_DECIC) {
            return -1;
        }
        if (in->CpuHardLimitDeciC > PERF_THERM_MAX_DECIC ||
            in->CpuHardLimitDeciC < (in->CpuSoftLimitDeciC + PERF_THERM_MIN_GAP_DECIC)) {
            return -1;
        }
        st->overrides[m].active = 1U;
        st->overrides[m].soft_deci_c = in->CpuSoftLimitDeciC;
        st->overrides[m].hard_deci_c = in->CpuHardLimitDeciC;
    }
    if (out) perf_policy_get(st, m, out);
    return 0;
}

static inline void perf_policy_active_limits_mc(const PERF_POLICY_STATE *st, int32_t *out_soft_mc, int32_t *out_hard_mc) {
    uint32_t soft = 0, hard = 0;
    if (st->overrides[st->active_mode].active) {
        soft = st->overrides[st->active_mode].soft_deci_c;
        hard = st->overrides[st->active_mode].hard_deci_c;
    } else {
        perf_default_limits_for_mode(st->active_mode, &soft, &hard);
    }
    if (soft < PERF_THERM_MIN_DECIC) soft = PERF_THERM_MIN_DECIC;
    if (soft > PERF_THERM_MAX_SOFT_DECIC) soft = PERF_THERM_MAX_SOFT_DECIC;
    if (hard < soft + PERF_THERM_MIN_GAP_DECIC) hard = soft + PERF_THERM_MIN_GAP_DECIC;
    if (hard > PERF_THERM_MAX_DECIC) hard = PERF_THERM_MAX_DECIC;
    if (out_soft_mc) *out_soft_mc = (int32_t)(soft * 100U);
    if (out_hard_mc) *out_hard_mc = (int32_t)(hard * 100U);
}

#endif /* SM8550_PERF_POLICY_H */

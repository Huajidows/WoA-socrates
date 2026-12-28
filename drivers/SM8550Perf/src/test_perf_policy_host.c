#include <assert.h>
#include <stdio.h>
#include "sm8550_perf_policy.h"

int main(void) {
    PERF_POLICY_STATE st;
    PERF_THERMAL_POLICY p, out;

    /* ABI checks */
    assert(sizeof(PERF_THERMAL_POLICY) == 32U);
    assert(sizeof(PERF_EXT_STATUS_OUT) == 112U);

    perf_policy_init(&st);
    assert(st.active_mode == PERF_PWR_MODE_BALANCED);
    assert(perf_map_po_epm_to_profile(PERF_PO_EPM_BATTERY_SAVER) == PERF_PWR_MODE_SAVER);
    assert(perf_map_po_epm_to_profile(PERF_PO_EPM_BETTER_BATTERY) == PERF_PWR_MODE_SAVER);
    assert(perf_map_po_epm_to_profile(PERF_PO_EPM_BALANCED) == PERF_PWR_MODE_BALANCED);
    assert(perf_map_po_epm_to_profile(PERF_PO_EPM_HIGH_PERF) == PERF_PWR_MODE_PERFORMANCE);
    assert(perf_map_po_epm_to_profile(PERF_PO_EPM_MAX_PERF) == PERF_PWR_MODE_PERFORMANCE);
    assert(perf_map_po_epm_to_profile(PERF_PO_EPM_GAME_MODE) == PERF_PWR_MODE_PERFORMANCE);
    assert(perf_map_po_epm_to_profile(PERF_PO_EPM_MIXED_REALITY) == PERF_PWR_MODE_PERFORMANCE);

    /* Defaults */
    int32_t s_mc = 0, h_mc = 0;
    perf_policy_active_limits_mc(&st, &s_mc, &h_mc);
    assert(s_mc == 90000 && h_mc == 95000);

    st.active_mode = PERF_PWR_MODE_SAVER;
    perf_policy_active_limits_mc(&st, &s_mc, &h_mc);
    assert(s_mc == 80000 && h_mc == 85000);

    st.active_mode = PERF_PWR_MODE_PERFORMANCE;
    perf_policy_active_limits_mc(&st, &s_mc, &h_mc);
    assert(s_mc == 95000 && h_mc == 100000);

    /* Override Balanced only; switching modes preserves override without clobbering Saver/Perf */
    p.Version = 1U; p.Size = 32U; p.PowerModeId = PERF_PWR_MODE_BALANCED;
    p.CpuSoftLimitDeciC = 860U; p.CpuHardLimitDeciC = 920U;
    p.MinAllowedDeciC = 0U; p.MaxAllowedDeciC = 0U;
    p.Flags = PERF_THERM_FLAG_APPLY_OVERRIDE;
    assert(perf_policy_apply(&st, &p, &out) == 0);
    assert(out.CpuSoftLimitDeciC == 860U && out.CpuHardLimitDeciC == 920U);
    assert(out.Flags & PERF_THERM_FLAG_APPLY_OVERRIDE);
    assert(out.MinAllowedDeciC == 650U && out.MaxAllowedDeciC == 1020U);

    st.active_mode = PERF_PWR_MODE_BALANCED;
    perf_policy_active_limits_mc(&st, &s_mc, &h_mc);
    assert(s_mc == 86000 && h_mc == 92000);

    st.active_mode = PERF_PWR_MODE_PERFORMANCE;
    perf_policy_active_limits_mc(&st, &s_mc, &h_mc);
    assert(s_mc == 95000 && h_mc == 100000);

    /* Reject invalid values */
    p.CpuSoftLimitDeciC = 640U; p.CpuHardLimitDeciC = 900U;
    assert(perf_policy_apply(&st, &p, &out) == -1); /* below min */
    p.CpuSoftLimitDeciC = 900U; p.CpuHardLimitDeciC = 1030U;
    assert(perf_policy_apply(&st, &p, &out) == -1); /* above max */
    p.CpuSoftLimitDeciC = 900U; p.CpuHardLimitDeciC = 910U;
    assert(perf_policy_apply(&st, &p, &out) == -1); /* gap < 20 */
    p.CpuSoftLimitDeciC = 1005U; p.CpuHardLimitDeciC = 1020U;
    assert(perf_policy_apply(&st, &p, &out) == -1); /* soft > max_soft */
    p.CpuSoftLimitDeciC = 860U; p.CpuHardLimitDeciC = 920U;
    p.PowerModeId = 3U;
    assert(perf_policy_apply(&st, &p, &out) == -1); /* invalid mode */
    p.PowerModeId = 1U; p.Flags = 0U;
    assert(perf_policy_apply(&st, &p, &out) == -1); /* missing flag */
    p.Flags = PERF_THERM_FLAG_APPLY_OVERRIDE | PERF_THERM_FLAG_RESET_DEFAULT;
    assert(perf_policy_apply(&st, &p, &out) == -1); /* conflicting flags */
    p.Version = 2U; p.Flags = PERF_THERM_FLAG_APPLY_OVERRIDE;
    assert(perf_policy_apply(&st, &p, &out) == -1); /* bad version */

    /* Reset Balanced back to default */
    p.Version = 1U; p.Size = 32U; p.PowerModeId = PERF_PWR_MODE_BALANCED;
    p.Flags = PERF_THERM_FLAG_RESET_DEFAULT;
    assert(perf_policy_apply(&st, &p, &out) == 0);
    assert(out.CpuSoftLimitDeciC == 900U && out.CpuHardLimitDeciC == 950U);
    assert((out.Flags & PERF_THERM_FLAG_APPLY_OVERRIDE) == 0U);

    printf("[OK] SM8550Perf policy host tests passed\n");
    return 0;
}

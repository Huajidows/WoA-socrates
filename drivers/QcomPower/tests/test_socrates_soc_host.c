#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#define SOCRATES_AUDIO 1
#define SOCRATES_ADSP_ONLY 0
#include "qcom_battmgr_mipps.h"
#include "qcompower_rate.h"

int main(void) {
    /* 1. Full charge: BATT_CAPACITY=10000 (100%), FG1_RSOC=95, FG1_RM/FCC=5921/6222 -> must report 100% (stock HyperOS parity) */
    assert(bm_compute_socrates_percent(95U, 1, 10000U, 1, 5921000U, 6222000U, 1) == 100U);

    /* 2. Heavy discharge: BATT_CAPACITY=5400 (54%), FG1_RSOC=49 -> must report 54% (matches stock HyperOS UI SOC) */
    assert(bm_compute_socrates_percent(49U, 1, 5400U, 1, 2976000U, 6095000U, 1) == 54U);

    /* 3. BATT_CAPACITY rounding: 7450 -> 75%, 7449 -> 74% */
    assert(bm_compute_socrates_percent(70U, 1, 7450U, 1, 4344000U, 6222000U, 1) == 75U);
    assert(bm_compute_socrates_percent(70U, 1, 7449U, 1, 4344000U, 6222000U, 1) == 74U);

    /* 4. BATT_CAPACITY unavailable -> fallback to FG1_RSOC (both 0..100 and 0.01% scaled) */
    assert(bm_compute_socrates_percent(51U, 1, 0U, 0, 3133000U, 6095000U, 1) == 51U);
    assert(bm_compute_socrates_percent(5860U, 1, 0U, 0, 3500000U, 6095000U, 1) == 59U);

    /* 5. Both unavailable -> fallback to FG1_RM/FCC */
    assert(bm_compute_socrates_percent(0U, 0, 0U, 0, 3608000U, 6095000U, 1) == 59U);

    /* 6. Single-cell socrates QcomPower interpolation: anchors on Percent, bounded to +/-8% */
    {
        QCOMPWR_ENERGY_INTERP itp;
        memset(&itp, 0, sizeof(itp));
        WINSHENG_BATTMGR_SNAPSHOT s;
        memset(&s, 0, sizeof(s));
        s.ValidMask  = WINSHENG_BM_VALID_SOC | WINSHENG_BM_VALID_FG12 | WINSHENG_BM_VALID_USB |
                       WINSHENG_BM_VALID_STATUS | WINSHENG_BM_VALID_CURR;
        s.Percent    = 80U;
        s.Fg1RmMah   = 4791000U;
        s.Fg1FccMah  = 6222000U;
        s.Fg2RmMah   = 0U;
        s.Fg2FccMah  = 0U;
        s.FullMah    = 6222U;
        s.UsbOnline  = 0U;
        s.BattStatus = WINSHENG_PSY_STATUS_DISCHARGING;
        s.CurrentMa  = -3000;

        uint32_t full_mwh = 24079U;
        uint32_t rem_raw  = (uint32_t)(((uint64_t)full_mwh * 80ULL + 50ULL) / 100ULL);
        uint32_t pct = 0U;

        uint32_t r0 = qcompower_interp_remaining_mwh(&itp, &s, rem_raw, full_mwh, 4000U, 5000ULL, &pct);
        assert(r0 == rem_raw && pct == 80U);

        /* Under 1 hour of -12W with frozen ADSP, clamps cleanly at -8% (72%) */
        s.Fg1RmMah = 4371000U;
        uint32_t r = r0;
        for (int i = 0; i < 60; i++) {
            r = qcompower_interp_remaining_mwh(&itp, &s, rem_raw, full_mwh, 4000U, 60000ULL, &pct);
        }
        assert(pct == 72U);

        /* Re-anchors cleanly when Percent updates */
        s.Percent = 79U;
        rem_raw = (uint32_t)(((uint64_t)full_mwh * 79ULL + 50ULL) / 100ULL);
        r = qcompower_interp_remaining_mwh(&itp, &s, rem_raw, full_mwh, 4000U, 5000ULL, &pct);
        assert(r == rem_raw && pct == 79U && itp.accum_uwh == 0);
    }

    printf("PASS: test_socrates_soc_host v2.5.4 (BATT_CAPACITY primary + RSOC fallback + +/-8%% bound)\n");
    return 0;
}

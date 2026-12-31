/*
 * qcompower_rate.h - Pure C power-state & charge/discharge rate calculation
 * for QcomPower.sys (Windows battc.sys miniclass ABI).
 *
 * Portable across Windows ARM64 kernel builds and host ASan/UBSan unit tests.
 */
#ifndef QCOMPOWER_RATE_H
#define QCOMPOWER_RATE_H

#include <stdint.h>
#include "winsheng_battmgr_ipc.h"

#define QCOMPWR_BATTERY_UNKNOWN_RATE    ((int32_t)0x80000000U)
#define QCOMPWR_BATTERY_POWER_ON_LINE   0x00000001U
#define QCOMPWR_BATTERY_DISCHARGING     0x00000002U
#define QCOMPWR_BATTERY_CHARGING        0x00000004U
#define QCOMPWR_BATTERY_CRITICAL        0x00000008U

static inline void qcompower_compute_ps_and_rate(
    const WINSHENG_BATTMGR_SNAPSHOT *snap,
    uint32_t prev_ps,
    uint32_t pct,
    uint32_t volt_mv,
    uint32_t *out_ps,
    int32_t *out_rate_mw)
{
    int32_t rate_mw = QCOMPWR_BATTERY_UNKNOWN_RATE;
    if (snap->ValidMask & WINSHENG_BM_VALID_CURR) {
        int64_t mw = ((int64_t)volt_mv * (int64_t)snap->CurrentMa) / 1000LL;
        if (mw > 200000LL) mw = 200000LL;
        if (mw < -200000LL) mw = -200000LL;
        rate_mw = (int32_t)mw;
    }

    uint32_t ps = prev_ps;
    if (snap->ValidMask & (WINSHENG_BM_VALID_USB | WINSHENG_BM_VALID_STATUS)) {
        int usb_online = (snap->ValidMask & WINSHENG_BM_VALID_USB) ? (snap->UsbOnline != 0U)
                       : (snap->BattStatus == WINSHENG_PSY_STATUS_CHARGING ||
                          snap->BattStatus == WINSHENG_PSY_STATUS_FULL);
        if (usb_online) {
            uint32_t adapter = (snap->RealType != 0U) ? snap->RealType
                             : (snap->UsbAdapType != 0U) ? snap->UsbAdapType
                             : snap->UsbType;
            int weak_sdp_drain = (adapter == WINSHENG_USB_TYPE_SDP &&
                                  (snap->ValidMask & WINSHENG_BM_VALID_CURR) &&
                                  snap->CurrentMa < -50);
            ps = QCOMPWR_BATTERY_POWER_ON_LINE;
            if (snap->ChargeInhibited != 0U) {
                /* Opt-in SM8550 smart_chg (0x70) limit or ForceBypass active:
                 * report plugged-in, not charging, Rate = 0 so Windows removes charging bolt. */
                rate_mw = 0;
            } else if (snap->BattStatus == WINSHENG_PSY_STATUS_FULL || pct >= 100U) {
                /* Full on AC/USB: BATTERY_POWER_ON_LINE only */
            } else if (snap->BattStatus == WINSHENG_PSY_STATUS_NOT_CHARGING && pct >= 98U) {
                /* Top-off complete: BATTERY_POWER_ON_LINE only */
            } else if (weak_sdp_drain) {
                /* Weak 500 mA computer SDP port with net battery discharge (< -50 mA):
                 * report plugged-in (POWER_ON_LINE) without falsely asserting BATTERY_CHARGING. */
            } else {
                /* Plugged in and below full: report BATTERY_CHARGING so Windows
                 * shows the charging bolt even under brief high boot/load draw on 5V USB. */
                ps |= QCOMPWR_BATTERY_CHARGING;
            }
        } else {
            ps = QCOMPWR_BATTERY_DISCHARGING;
            if (pct <= 2U || (pct <= 4U && volt_mv >= 2500U && volt_mv < 3400U)) {
                ps |= QCOMPWR_BATTERY_CRITICAL;
            }
        }
    }

    /* Windows Battery Miniclass contract: never report a negative RateMw together with
     * BATTERY_CHARGING (contradictory state confuses Power Manager / Taskbar). Preserve
     * BATTERY_UNKNOWN_RATE (0x80000000) when current telemetry is not present. */
    if ((ps & QCOMPWR_BATTERY_CHARGING) && rate_mw != QCOMPWR_BATTERY_UNKNOWN_RATE && rate_mw < 0) {
        rate_mw = 0;
    }

    if (out_ps) *out_ps = ps;
    if (out_rate_mw) *out_rate_mw = rate_mw;
}


typedef struct _QCOMPWR_ENERGY_INTERP {
    uint8_t  initialized;
    uint8_t  using_fg12;
    uint8_t  last_usb_online;
    uint8_t  last_inhibited;
    uint32_t anchor_fg1_rm;
    uint32_t anchor_fg2_rm;
    uint32_t anchor_pct;
    uint32_t anchor_raw_rem_mwh;
    uint32_t anchor_full_mwh;
    int64_t  accum_uwh;
} QCOMPWR_ENERGY_INTERP;

/*
 * Real-time Coulomb/Energy integration between slow ADSP Fuel Gauge refreshes.
 * On socrates SM8550 ADSP, FG1_RM/CAPACITY/TEMP can pause several minutes while
 * VoltNow and CurrNow update every 5 s. Integrates live RateMw * dt in uWh when
 * the ADSP FG reading is unchanged, and re-anchors cleanly whenever ADSP updates.
 */
static inline uint32_t qcompower_interp_remaining_mwh(
    QCOMPWR_ENERGY_INTERP *st,
    const WINSHENG_BATTMGR_SNAPSHOT *snap,
    uint32_t raw_rem_mwh,
    uint32_t full_mwh,
    uint32_t volt_mv,
    uint64_t dt_ms,
    uint32_t *out_pct)
{
    /* Dual-cell (sheng) anchors on FG1+FG2 RM; single-cell (socrates) anchors strictly on snap->Percent (FG1_RSOC). */
    uint8_t has_fg12 = ((snap->ValidMask & WINSHENG_BM_VALID_FG12) &&
                        snap->Fg2FccMah > 0U &&
                        ((uint64_t)snap->Fg1FccMah + (uint64_t)snap->Fg2FccMah) > 0ULL) ? 1U : 0U;
    uint8_t usb_online = (snap->ValidMask & WINSHENG_BM_VALID_USB)
                       ? (snap->UsbOnline != 0U ? 1U : 0U)
                       : ((snap->BattStatus == WINSHENG_PSY_STATUS_CHARGING ||
                           snap->BattStatus == WINSHENG_PSY_STATUS_FULL) ? 1U : 0U);
    uint8_t inhibited = (snap->ChargeInhibited != 0U) ? 1U : 0U;

    int fg_changed = has_fg12
                   ? (snap->Fg1RmMah != st->anchor_fg1_rm || snap->Fg2RmMah != st->anchor_fg2_rm)
                   : (snap->Percent != st->anchor_pct);

    if (!st->initialized ||
        full_mwh != st->anchor_full_mwh ||
        has_fg12 != st->using_fg12 ||
        usb_online != st->last_usb_online ||
        inhibited != st->last_inhibited ||
        fg_changed) {
        st->initialized        = 1U;
        st->using_fg12         = has_fg12;
        st->last_usb_online    = usb_online;
        st->last_inhibited     = inhibited;
        st->anchor_fg1_rm      = snap->Fg1RmMah;
        st->anchor_fg2_rm      = snap->Fg2RmMah;
        st->anchor_pct         = snap->Percent;
        st->anchor_raw_rem_mwh = (raw_rem_mwh <= full_mwh) ? raw_rem_mwh : full_mwh;
        st->anchor_full_mwh    = full_mwh;
        st->accum_uwh          = 0;

        uint32_t pct = (full_mwh > 0U)
                     ? (uint32_t)(((uint64_t)st->anchor_raw_rem_mwh * 100ULL + full_mwh / 2ULL) / full_mwh)
                     : snap->Percent;
        if (pct > 100U) pct = 100U;
        if (out_pct) *out_pct = pct;
        return st->anchor_raw_rem_mwh;
    }

    if (dt_ms > 60000ULL) dt_ms = 60000ULL;

    if (dt_ms > 0ULL && (snap->ValidMask & WINSHENG_BM_VALID_CURR) &&
        volt_mv >= 2500U && volt_mv <= 10000U) {
        int64_t signed_mw = ((int64_t)volt_mv * (int64_t)snap->CurrentMa) / 1000LL;
        if (signed_mw > 200000LL)  signed_mw = 200000LL;
        if (signed_mw < -200000LL) signed_mw = -200000LL;

        int can_discharge = ((!usb_online || snap->BattStatus == WINSHENG_PSY_STATUS_DISCHARGING) && signed_mw < -100);
        int can_charge    = (usb_online && !snap->ChargeInhibited &&
                             snap->BattStatus == WINSHENG_PSY_STATUS_CHARGING && signed_mw > 100);
        if (can_discharge || can_charge) {
            st->accum_uwh += (signed_mw * (int64_t)dt_ms) / 3600LL;
        }
    }

    /* Single-cell socrates: bound smoothing to +/-8% (was +/-25%) so heavy 12W burn never stalls while preventing runaway drift. */
    int64_t max_dev_uwh = has_fg12 ? ((int64_t)full_mwh * 250LL) : ((int64_t)full_mwh * 80LL);
    if (st->accum_uwh < -max_dev_uwh) st->accum_uwh = -max_dev_uwh;
    if (st->accum_uwh >  max_dev_uwh) st->accum_uwh =  max_dev_uwh;

    int64_t est_uwh = (int64_t)st->anchor_raw_rem_mwh * 1000LL + st->accum_uwh;
    if (st->accum_uwh < 0) {
        uint32_t safe_floor_mwh = (full_mwh >= 2000U) ? (full_mwh / 20U) : 100U;
        int64_t min_uwh = (st->anchor_raw_rem_mwh > safe_floor_mwh) ? ((int64_t)safe_floor_mwh * 1000LL) : 0LL;
        if (est_uwh < min_uwh) {
            est_uwh = min_uwh;
            st->accum_uwh = est_uwh - (int64_t)st->anchor_raw_rem_mwh * 1000LL;
        }
    } else if (st->accum_uwh > 0) {
        uint32_t safe_ceil_mwh = (full_mwh * 99U) / 100U;
        int64_t max_uwh = (st->anchor_raw_rem_mwh < safe_ceil_mwh) ? ((int64_t)safe_ceil_mwh * 1000LL) : ((int64_t)full_mwh * 1000LL);
        if (est_uwh > max_uwh) {
            est_uwh = max_uwh;
            st->accum_uwh = est_uwh - (int64_t)st->anchor_raw_rem_mwh * 1000LL;
        }
    }
    if (est_uwh < 0) est_uwh = 0;

    uint32_t rem_mwh = (uint32_t)((est_uwh + 500LL) / 1000LL);
    if (rem_mwh > full_mwh) rem_mwh = full_mwh;

    uint32_t pct = (full_mwh > 0U)
                 ? (uint32_t)(((uint64_t)rem_mwh * 100ULL + full_mwh / 2ULL) / full_mwh)
                 : snap->Percent;
    if (pct > 100U) pct = 100U;
    if (out_pct) *out_pct = pct;
    return rem_mwh;
}

#endif /* QCOMPOWER_RATE_H */

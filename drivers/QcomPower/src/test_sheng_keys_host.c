#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "sheng_keys_map.h"

typedef struct {
    uint8_t pkts[64][9];
    uint8_t lens[64];
    int     count;
} EMIT_LOG;

static void cap_emit(void *ctx, const uint8_t *pkt, uint8_t len) {
    EMIT_LOG *l = (EMIT_LOG *)ctx;
    assert(l->count < 64 && len <= 9);
    memcpy(l->pkts[l->count], pkt, len);
    l->lens[l->count] = len;
    l->count++;
}

int main(void) {
    assert(sizeof(SHENGKEYS_KEY_ACTION) == 16U);
    assert(sizeof(SHENGKEYS_KEYMAP_CONFIG) == 88U);
    assert(sizeof(SHENGKEYS_POWER_COMBO_CONFIG) == 56U);
    assert(sizeof(SHENGKEYS_STATUS) == 32U);
    assert(SK_CAP_ALL == 0x3FU);

    SHENGKEYS_RUNTIME rt;
    EMIT_LOG log;
    sk_rt_init(&rt);
    memset(&log, 0, sizeof(log));

    /* 1. Default Volume Up/Down immediate press/release on Report ID 1 */
    sk_rt_on_edge(&rt, SK_BTN_VOL_UP, 1, 100, cap_emit, &log);
    assert(log.count == 1 && log.lens[0] == 2 && log.pkts[0][0] == 1 && log.pkts[0][1] == 0x01);
    sk_rt_on_edge(&rt, SK_BTN_VOL_UP, 0, 150, cap_emit, &log);
    assert(log.count == 2 && log.pkts[1][0] == 1 && log.pkts[1][1] == 0x00);

    /* 2. Existing keyboard/vendor/ext-consumer validation & long-press */
    SHENGKEYS_KEYMAP_CONFIG cfg;
    shengkeys_default_config(&cfg);
    cfg.EnableLongPress = 1U;
    cfg.LongPressMs = 500U;
    cfg.VolUpShort.ActionType = SK_ACTION_KEYBOARD_COMBO;
    cfg.VolUpShort.UsagePage = 0x07U;
    cfg.VolUpShort.UsageId = 0x4BU; /* PageUp */
    cfg.VolUpShort.AllowRepeat = 1U;
    cfg.VolUpLong.ActionType = SK_ACTION_VENDOR_EVENT;
    cfg.VolUpLong.VendorActionId = 1U; /* CyclePowerMode */
    cfg.VolUpLong.AllowRepeat = 0U;
    cfg.VolDownShort.ActionType = SK_ACTION_CONSUMER_USAGE;
    cfg.VolDownShort.UsagePage = 0x0CU;
    cfg.VolDownShort.UsageId = 0xCDU; /* Play/Pause */
    cfg.VolDownLong.ActionType = SK_ACTION_KEYBOARD_COMBO;
    cfg.VolDownLong.UsagePage = 0x07U;
    cfg.VolDownLong.UsageId = 0x06U; /* 'C' */
    cfg.VolDownLong.Modifiers = 0x01U; /* LCtrl */
    cfg.VolDownLong.AllowRepeat = 0U;
    assert(shengkeys_validate_config(&cfg) == 0);

    SHENGKEYS_KEYMAP_CONFIG bad = cfg;
    bad.LongPressMs = 200U; assert(shengkeys_validate_config(&bad) == -1);
    bad = cfg; bad.LongPressMs = 2000U; assert(shengkeys_validate_config(&bad) == -1);
    bad = cfg; bad.VolUpLong.VendorActionId = 0U; assert(shengkeys_validate_config(&bad) == -1);
    bad = cfg; bad.VolDownShort.UsageId = 0x0400U; assert(shengkeys_validate_config(&bad) == -1);
    bad = cfg; bad.VolUpShort.ActionType = 9U; assert(shengkeys_validate_config(&bad) == -1);

    /* 3. Mouse HID (Report ID 6): hold-to-drag, click pulse, release_all, and invalid UsageId */
    SHENGKEYS_KEYMAP_CONFIG mcfg;
    shengkeys_default_config(&mcfg);
    mcfg.VolUpShort.ActionType = SK_ACTION_MOUSE_BUTTON;
    mcfg.VolUpShort.UsagePage = 0x09U;
    mcfg.VolUpShort.UsageId = 1U; /* Left */
    mcfg.VolUpShort.AllowRepeat = 1U; /* Hold to drag */
    mcfg.VolDownShort.ActionType = SK_ACTION_MOUSE_BUTTON;
    mcfg.VolDownShort.UsagePage = 0x09U;
    mcfg.VolDownShort.UsageId = 2U; /* Right */
    mcfg.VolDownShort.AllowRepeat = 0U; /* Click pulse */
    assert(shengkeys_validate_config(&mcfg) == 0);

    /* Reject out-of-range mouse UsageId (0 and 8) and bad UsagePage */
    bad = mcfg; bad.VolUpShort.UsageId = 0U; assert(shengkeys_validate_config(&bad) == -1);
    bad = mcfg; bad.VolUpShort.UsageId = 8U; assert(shengkeys_validate_config(&bad) == -1);
    bad = mcfg; bad.VolUpShort.UsagePage = 0x07U; assert(shengkeys_validate_config(&bad) == -1);

    memset(&log, 0, sizeof(log));
    sk_rt_swap_config(&rt, &mcfg, cap_emit, &log);
    assert(log.count == 0);

    /* VolUp hold-to-drag: press -> [6,1,0,0], release -> [6,0,0,0] */
    sk_rt_on_edge(&rt, SK_BTN_VOL_UP, 1, 1000, cap_emit, &log);
    assert(log.count == 1 && log.lens[0] == 4 && log.pkts[0][0] == 6 && log.pkts[0][1] == 1 && log.pkts[0][2] == 0 && log.pkts[0][3] == 0);
    sk_rt_on_edge(&rt, SK_BTN_VOL_UP, 0, 1300, cap_emit, &log);
    assert(log.count == 2 && log.lens[1] == 4 && log.pkts[1][0] == 6 && log.pkts[1][1] == 0);

    /* VolDown click pulse: press -> [6,2,0,0] immediately followed by [6,0,0,0] */
    memset(&log, 0, sizeof(log));
    sk_rt_on_edge(&rt, SK_BTN_VOL_DOWN, 1, 1500, cap_emit, &log);
    assert(log.count == 2);
    assert(log.lens[0] == 4 && log.pkts[0][0] == 6 && log.pkts[0][1] == 2);
    assert(log.lens[1] == 4 && log.pkts[1][0] == 6 && log.pkts[1][1] == 0);
    sk_rt_on_edge(&rt, SK_BTN_VOL_DOWN, 0, 1600, cap_emit, &log);
    assert(log.count == 2);

    /* Hot-swap / sk_rt_release_all while Left mouse button held -> MUST force emit [6,0,0,0] */
    memset(&log, 0, sizeof(log));
    sk_rt_on_edge(&rt, SK_BTN_VOL_UP, 1, 2000, cap_emit, &log);
    assert(log.count == 1 && log.pkts[0][0] == 6 && log.pkts[0][1] == 1);
    sk_rt_release_all(&rt, cap_emit, &log);
    assert(log.count == 2 && log.lens[1] == 4 && log.pkts[1][0] == 6 && log.pkts[1][1] == 0);

    /* 4. Power + Volume Native Combos (4 core paths + validation) */
    SHENGKEYS_KEYMAP_CONFIG defCfg;
    shengkeys_default_config(&defCfg);
    sk_rt_swap_config(&rt, &defCfg, cap_emit, &log);

    /* Path A: EnablePowerCombos == 0 -> immediate passthrough [2,1] / [2,0] */
    memset(&log, 0, sizeof(log));
    sk_rt_on_power_edge(&rt, 1, 3000, cap_emit, &log);
    assert(log.count == 1 && log.lens[0] == 2 && log.pkts[0][0] == 2 && log.pkts[0][1] == 1);
    sk_rt_on_power_edge(&rt, 0, 3100, cap_emit, &log);
    assert(log.count == 2 && log.lens[1] == 2 && log.pkts[1][0] == 2 && log.pkts[1][1] == 0);

    /* Configure Power+VolUp = Vendor ToggleMouseKeyMode (3), Power+VolDown = Win+Shift+S (screenshot) */
    SHENGKEYS_POWER_COMBO_CONFIG pc;
    shengkeys_default_power_combos(&pc);
    pc.EnablePowerCombos = 1U;
    pc.ChordWindowMs = 320U;
    pc.PowerVolUp.ActionType = SK_ACTION_VENDOR_EVENT;
    pc.PowerVolUp.VendorActionId = 3U; /* ToggleMouseKeyMode */
    pc.PowerVolDown.ActionType = SK_ACTION_KEYBOARD_COMBO;
    pc.PowerVolDown.UsagePage = 0x07U;
    pc.PowerVolDown.UsageId = 0x16U; /* 'S' */
    pc.PowerVolDown.Modifiers = 0x0AU; /* LShift|LWin */
    assert(shengkeys_validate_power_combos(&pc) == 0);

    SHENGKEYS_POWER_COMBO_CONFIG badPc = pc;
    badPc.ChordWindowMs = 100U; assert(shengkeys_validate_power_combos(&badPc) == -1);
    badPc = pc; badPc.ChordWindowMs = 700U; assert(shengkeys_validate_power_combos(&badPc) == -1);
    badPc = pc; badPc.EnablePowerCombos = 2U; assert(shengkeys_validate_power_combos(&badPc) == -1);
    badPc = pc; badPc.PowerVolUp.VendorActionId = 0U; assert(shengkeys_validate_power_combos(&badPc) == -1);

    sk_rt_swap_power_combos(&rt, &pc, cap_emit, &log);

    /* Path B: Power + VolUp inside window -> swallows Power (ZERO [2,1]!), fires Vendor(3) pulse */
    memset(&log, 0, sizeof(log));
    sk_rt_on_power_edge(&rt, 1, 4000, cap_emit, &log);
    assert(log.count == 0 && sk_rt_next_deadline_ms(&rt) == 4320ULL);
    sk_rt_on_edge(&rt, SK_BTN_VOL_UP, 1, 4120, cap_emit, &log);
    assert(log.count == 2);
    assert(log.lens[0] == 3 && log.pkts[0][0] == 4 && log.pkts[0][1] == 3 && log.pkts[0][2] == 0);
    assert(log.lens[1] == 3 && log.pkts[1][0] == 4 && log.pkts[1][1] == 0 && log.pkts[1][2] == 0);
    assert(sk_rt_next_deadline_ms(&rt) == 0ULL);
    /* Repeat tap of VolUp while Power still held is swallowed */
    sk_rt_on_edge(&rt, SK_BTN_VOL_UP, 0, 4180, cap_emit, &log);
    sk_rt_on_edge(&rt, SK_BTN_VOL_UP, 1, 4220, cap_emit, &log);
    sk_rt_on_edge(&rt, SK_BTN_VOL_UP, 0, 4260, cap_emit, &log);
    sk_rt_tick(&rt, 5000, cap_emit, &log); /* must NOT emit [2,1] even after window passes! */
    sk_rt_on_power_edge(&rt, 0, 5100, cap_emit, &log);
    assert(log.count == 2); /* zero Power reports, zero Volume reports! */

    /* Path B2: Power released BEFORE VolDown released -> VolDown release also cleanly swallowed */
    memset(&log, 0, sizeof(log));
    sk_rt_on_power_edge(&rt, 1, 6000, cap_emit, &log);
    sk_rt_on_edge(&rt, SK_BTN_VOL_DOWN, 1, 6050, cap_emit, &log);
    assert(log.count == 2 && log.pkts[0][0] == 3 && log.pkts[0][1] == 0x0A && log.pkts[0][3] == 0x16);
    assert(log.pkts[1][0] == 3 && log.pkts[1][1] == 0x00 && log.pkts[1][3] == 0x00);
    sk_rt_on_power_edge(&rt, 0, 6100, cap_emit, &log);
    sk_rt_on_edge(&rt, SK_BTN_VOL_DOWN, 0, 6150, cap_emit, &log);
    assert(log.count == 2);

    /* Path C: Power short tap (< 320ms) without Vol -> replays [2,1] + [2,0] for normal screen-off */
    memset(&log, 0, sizeof(log));
    sk_rt_on_power_edge(&rt, 1, 7000, cap_emit, &log);
    assert(log.count == 0);
    sk_rt_on_power_edge(&rt, 0, 7180, cap_emit, &log);
    assert(log.count == 2);
    assert(log.lens[0] == 2 && log.pkts[0][0] == 2 && log.pkts[0][1] == 1);
    assert(log.lens[1] == 2 && log.pkts[1][0] == 2 && log.pkts[1][1] == 0);

    /* Path D: Power long hold (> 320ms) without Vol -> passes [2,1] on timeout, [2,0] on release */
    memset(&log, 0, sizeof(log));
    sk_rt_on_power_edge(&rt, 1, 8000, cap_emit, &log);
    sk_rt_tick(&rt, 8319, cap_emit, &log);
    assert(log.count == 0);
    sk_rt_tick(&rt, 8320, cap_emit, &log);
    assert(log.count == 1 && log.lens[0] == 2 && log.pkts[0][0] == 2 && log.pkts[0][1] == 1);
    sk_rt_on_power_edge(&rt, 0, 9500, cap_emit, &log);
    assert(log.count == 2 && log.lens[1] == 2 && log.pkts[1][0] == 2 && log.pkts[1][1] == 0);

    /* Path E: sk_rt_release_all while Power in passthrough -> releases [2,0] cleanly */
    memset(&log, 0, sizeof(log));
    sk_rt_on_power_edge(&rt, 1, 10000, cap_emit, &log);
    sk_rt_tick(&rt, 10400, cap_emit, &log);
    assert(log.count == 1 && log.pkts[0][0] == 2 && log.pkts[0][1] == 1);
    sk_rt_release_all(&rt, cap_emit, &log);
    assert(log.count == 2 && log.pkts[1][0] == 2 && log.pkts[1][1] == 0);

    printf("[OK] ShengKeys v2.4.0.0 Mouse + PowerCombos + Keymap host tests passed\n");
    return 0;
}

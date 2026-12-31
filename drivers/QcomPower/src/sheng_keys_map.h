#ifndef SHENG_KEYS_MAP_H
#define SHENG_KEYS_MAP_H

#include <stdint.h>

/*
 * Pure-C keymap ABI, validator, HID Mouse, Portable Device Control (SlideToShutDown)
 * & bidirectional Power+Volume chord state machine for ShengKeys.sys v2.4.2.0
 * (100% backward-compatible with v2.3.1.0 / v2.4.0.0 / v2.4.1.0).
 * Zero polling when idle; safe atomic hot-reload with guaranteed force-release (no stuck keys).
 */

#define SHENGKEYS_CTRL_DEV_NAME         L"\\Device\\ShengKeysCtrl"
#define SHENGKEYS_CTRL_SYMLINK          L"\\DosDevices\\ShengKeys"
#define SHENGKEYS_CTRL_SDDL             L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GR;;;BU)"
#define SHENGKEYS_PARAMS_REG_PATH       L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\ShengKeys\\Parameters"

#define IOCTL_SHENGKEYS_GET_STATUS      0x80026000U /* CTL_CODE(0x8002, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS) */
#define IOCTL_SHENGKEYS_SET_CONFIG      0x8002A004U /* CTL_CODE(0x8002, 0x801, METHOD_BUFFERED, FILE_WRITE_ACCESS) */
#define IOCTL_SHENGKEYS_GET_CONFIG      0x80026008U /* CTL_CODE(0x8002, 0x802, METHOD_BUFFERED, FILE_READ_ACCESS) */
#define IOCTL_SHENGKEYS_RELOAD_CONFIG   0x8002A00CU /* CTL_CODE(0x8002, 0x803, METHOD_BUFFERED, FILE_WRITE_ACCESS) */
#define IOCTL_SHENGKEYS_GET_POWER_COMBOS 0x80026010U /* CTL_CODE(0x8002, 0x804, METHOD_BUFFERED, FILE_READ_ACCESS) */
#define IOCTL_SHENGKEYS_SET_POWER_COMBOS 0x8002A014U /* CTL_CODE(0x8002, 0x805, METHOD_BUFFERED, FILE_WRITE_ACCESS) */

#define SHENGKEYS_CFG_VERSION           1U
#define SHENGKEYS_LONG_PRESS_MIN_MS     250U
#define SHENGKEYS_LONG_PRESS_MAX_MS     1500U
#define SHENGKEYS_LONG_PRESS_DEFAULT_MS 500U

#define SHENGKEYS_CHORD_MIN_MS          150U
#define SHENGKEYS_CHORD_MAX_MS          600U
#define SHENGKEYS_CHORD_DEFAULT_MS      320U

/* ActionType */
#define SK_ACTION_DEFAULT_VOLUME        0U
#define SK_ACTION_CONSUMER_USAGE        1U
#define SK_ACTION_KEYBOARD_COMBO        2U
#define SK_ACTION_VENDOR_EVENT          3U
#define SK_ACTION_DISABLED              4U
#define SK_ACTION_MOUSE_BUTTON          5U

/* Config flags */
#define SK_CFG_FLAG_PERSIST_REGISTRY    (1U << 0)

/* Status ActiveHidCapabilities */
#define SK_CAP_CONSUMER                 (1U << 0)
#define SK_CAP_KEYBOARD                 (1U << 1)
#define SK_CAP_VENDOR_EVENT             (1U << 2)
#define SK_CAP_EXT_CONSUMER             (1U << 3)
#define SK_CAP_MOUSE                    (1U << 4)
#define SK_CAP_POWER_COMBOS             (1U << 5)
#define SK_CAP_ALL                      (SK_CAP_CONSUMER | SK_CAP_KEYBOARD | SK_CAP_VENDOR_EVENT | \
                                         SK_CAP_EXT_CONSUMER | SK_CAP_MOUSE | SK_CAP_POWER_COMBOS)

/* Status Source */
#define SK_SRC_DEFAULT_FALLBACK         0U
#define SK_SRC_REGISTRY                 1U
#define SK_SRC_IOCTL_OVERRIDE           2U

/* FallbackReason */
#define SK_FALLBACK_NONE                0U
#define SK_FALLBACK_REG_MISSING         1U
#define SK_FALLBACK_REG_INVALID         2U
#define SK_FALLBACK_REG_READ_ERROR      3U

/* Physical volume buttons + virtual combo slot */
#define SK_BTN_VOL_UP                   0U
#define SK_BTN_VOL_DOWN                 1U
#define SK_BTN_COUNT                    2U
#define SK_SLOT_COMBO                   2U
#define SK_HELD_SLOTS                   3U

/* HID Report IDs (Report ID 1..5 preserved identically from ShengKeys v2.3.1.0!) */
#define SK_RID_CONSUMER_VOL             1U /* 2 bytes: [1, volBits] */
#define SK_RID_SYSTEM_CTRL              2U /* 2 bytes: [2, pwr/sleep/wakeBits] */
#define SK_RID_KEYBOARD                 3U /* 9 bytes: [3, mods, 0, k0..k5] */
#define SK_RID_VENDOR                   4U /* 3 bytes: [4, actionLo, actionHi] */
#define SK_RID_CONSUMER_EXT             5U /* 3 bytes: [5, usageLo, usageHi] */
#define SK_RID_MOUSE                    6U /* 4 bytes: [6, buttons, dx, dy] */
#define SK_RID_PORTABLE_PWR             7U /* 2 bytes: [7, pwrBit] -> inbox buttonconverter.sys (4s SlideToShutDown) */
#define SK_MAX_REPORT_BYTES             9U

typedef struct _SHENGKEYS_KEY_ACTION {
    uint32_t ActionType;     /* SK_ACTION_* */
    uint16_t UsagePage;      /* 0x0C Consumer, 0x07 Keyboard, 0x09 Mouse Button (0 allowed as default) */
    uint16_t UsageId;        /* Consumer: 1..0x03FF; Keyboard: <=0xE7; Mouse: 1..7 bitmask */
    uint8_t  Modifiers;      /* bit0=LCtrl..bit7=RWin */
    uint8_t  AllowRepeat;    /* 0/1 (for Mouse: 1=hold-to-drag, 0=click pulse) */
    uint16_t VendorActionId; /* 1=CyclePowerMode, 2=ToggleControlCenter, 3=ToggleMouseKeyMode */
    uint32_t Reserved;       /* 0 */
} SHENGKEYS_KEY_ACTION;

typedef struct _SHENGKEYS_KEYMAP_CONFIG {
    uint32_t             Version;         /* 1 */
    uint32_t             Size;            /* 88 */
    uint32_t             EnableLongPress; /* 0/1 */
    uint32_t             LongPressMs;     /* 250..1500 */
    SHENGKEYS_KEY_ACTION VolUpShort;
    SHENGKEYS_KEY_ACTION VolUpLong;
    SHENGKEYS_KEY_ACTION VolDownShort;
    SHENGKEYS_KEY_ACTION VolDownLong;
    uint32_t             Flags;           /* bit0=PersistToRegistry */
    uint32_t             Reserved;        /* 0 */
} SHENGKEYS_KEYMAP_CONFIG;

typedef struct _SHENGKEYS_POWER_COMBO_CONFIG {
    uint32_t             Version;           /* 1 */
    uint32_t             Size;              /* 56 */
    uint32_t             EnablePowerCombos; /* 0/1 */
    uint32_t             ChordWindowMs;     /* 150..600, default 320 */
    SHENGKEYS_KEY_ACTION PowerVolUp;        /* 16 B */
    SHENGKEYS_KEY_ACTION PowerVolDown;      /* 16 B */
    uint32_t             Flags;             /* bit0=PersistToRegistry */
    uint32_t             Reserved;          /* 0 */
} SHENGKEYS_POWER_COMBO_CONFIG;

typedef struct _SHENGKEYS_STATUS {
    uint32_t Version;               /* 1 */
    uint32_t Size;                  /* 32 */
    uint32_t AppliedGeneration;
    uint32_t LastLoadStatus;        /* NTSTATUS */
    uint32_t ActiveHidCapabilities; /* SK_CAP_* (0x3F in v2.4.0.0) */
    uint32_t Source;                /* SK_SRC_* */
    uint32_t FallbackReason;        /* SK_FALLBACK_* */
    uint32_t Reserved;              /* 0 */
} SHENGKEYS_STATUS;

_Static_assert(sizeof(SHENGKEYS_KEY_ACTION) == 16U, "SHENGKEYS_KEY_ACTION must be 16 bytes");
_Static_assert(sizeof(SHENGKEYS_KEYMAP_CONFIG) == 88U, "SHENGKEYS_KEYMAP_CONFIG must be 88 bytes");
_Static_assert(sizeof(SHENGKEYS_POWER_COMBO_CONFIG) == 56U, "SHENGKEYS_POWER_COMBO_CONFIG must be 56 bytes");
_Static_assert(sizeof(SHENGKEYS_STATUS) == 32U, "SHENGKEYS_STATUS must be 32 bytes");

static inline void sk_zero(void *p, uint32_t n) {
    uint8_t *b = (uint8_t *)p;
    for (uint32_t i = 0; i < n; i++) b[i] = 0;
}

static inline void shengkeys_default_config(SHENGKEYS_KEYMAP_CONFIG *cfg) {
    sk_zero(cfg, (uint32_t)sizeof(*cfg));
    cfg->Version = SHENGKEYS_CFG_VERSION;
    cfg->Size = (uint32_t)sizeof(SHENGKEYS_KEYMAP_CONFIG);
    cfg->EnableLongPress = 0U;
    cfg->LongPressMs = SHENGKEYS_LONG_PRESS_DEFAULT_MS;
    cfg->VolUpShort.ActionType = SK_ACTION_DEFAULT_VOLUME;
    cfg->VolUpShort.AllowRepeat = 1U;
    cfg->VolUpLong.ActionType = SK_ACTION_DEFAULT_VOLUME;
    cfg->VolUpLong.AllowRepeat = 1U;
    cfg->VolDownShort.ActionType = SK_ACTION_DEFAULT_VOLUME;
    cfg->VolDownShort.AllowRepeat = 1U;
    cfg->VolDownLong.ActionType = SK_ACTION_DEFAULT_VOLUME;
    cfg->VolDownLong.AllowRepeat = 1U;
}

static inline void shengkeys_default_power_combos(SHENGKEYS_POWER_COMBO_CONFIG *pc) {
    sk_zero(pc, (uint32_t)sizeof(*pc));
    pc->Version = SHENGKEYS_CFG_VERSION;
    pc->Size = (uint32_t)sizeof(SHENGKEYS_POWER_COMBO_CONFIG);
    pc->EnablePowerCombos = 0U;
    pc->ChordWindowMs = SHENGKEYS_CHORD_DEFAULT_MS;
    pc->PowerVolUp.ActionType = SK_ACTION_DISABLED;
    pc->PowerVolDown.ActionType = SK_ACTION_DISABLED;
}

static inline int shengkeys_validate_action(const SHENGKEYS_KEY_ACTION *a) {
    if (!a) return -1;
    if (a->AllowRepeat > 1U) return -1;
    switch (a->ActionType) {
    case SK_ACTION_DEFAULT_VOLUME:
    case SK_ACTION_DISABLED:
        return 0;
    case SK_ACTION_CONSUMER_USAGE:
        if (a->UsagePage != 0U && a->UsagePage != 0x0CU) return -1;
        if (a->UsageId == 0U || a->UsageId > 0x03FFU) return -1;
        return 0;
    case SK_ACTION_KEYBOARD_COMBO:
        if (a->UsagePage != 0U && a->UsagePage != 0x07U && a->UsagePage != 0x01U) return -1;
        if (a->UsageId > 0xE7U) return -1;
        if (a->UsageId == 0U && a->Modifiers == 0U) return -1;
        return 0;
    case SK_ACTION_VENDOR_EVENT:
        if (a->VendorActionId == 0U) return -1;
        return 0;
    case SK_ACTION_MOUSE_BUTTON:
        if (a->UsagePage != 0U && a->UsagePage != 0x09U) return -1;
        if (a->UsageId == 0U || a->UsageId > 7U) return -1;
        return 0;
    default:
        return -1;
    }
}

static inline int shengkeys_validate_config(const SHENGKEYS_KEYMAP_CONFIG *cfg) {
    if (!cfg) return -1;
    if (cfg->Version != SHENGKEYS_CFG_VERSION || cfg->Size != (uint32_t)sizeof(SHENGKEYS_KEYMAP_CONFIG)) {
        return -1;
    }
    if (cfg->EnableLongPress > 1U) return -1;
    if (cfg->LongPressMs < SHENGKEYS_LONG_PRESS_MIN_MS || cfg->LongPressMs > SHENGKEYS_LONG_PRESS_MAX_MS) {
        return -1;
    }
    if ((cfg->Flags & ~SK_CFG_FLAG_PERSIST_REGISTRY) != 0U) return -1;
    if (shengkeys_validate_action(&cfg->VolUpShort) != 0) return -1;
    if (shengkeys_validate_action(&cfg->VolUpLong) != 0) return -1;
    if (shengkeys_validate_action(&cfg->VolDownShort) != 0) return -1;
    if (shengkeys_validate_action(&cfg->VolDownLong) != 0) return -1;
    return 0;
}

static inline int shengkeys_validate_power_combos(const SHENGKEYS_POWER_COMBO_CONFIG *pc) {
    if (!pc) return -1;
    if (pc->Version != SHENGKEYS_CFG_VERSION || pc->Size != (uint32_t)sizeof(SHENGKEYS_POWER_COMBO_CONFIG)) {
        return -1;
    }
    if (pc->EnablePowerCombos > 1U) return -1;
    if (pc->ChordWindowMs < SHENGKEYS_CHORD_MIN_MS || pc->ChordWindowMs > SHENGKEYS_CHORD_MAX_MS) {
        return -1;
    }
    if ((pc->Flags & ~SK_CFG_FLAG_PERSIST_REGISTRY) != 0U) return -1;
    if (shengkeys_validate_action(&pc->PowerVolUp) != 0) return -1;
    if (shengkeys_validate_action(&pc->PowerVolDown) != 0) return -1;
    return 0;
}

typedef void (*SK_EMIT_FN)(void *ctx, const uint8_t *pkt, uint8_t len);

#define SK_PHASE_IDLE           0U
#define SK_PHASE_WAIT_LONG      1U
#define SK_PHASE_SHORT_HELD     2U
#define SK_PHASE_LONG_HELD      3U

#define SK_PWR_IDLE             0U
#define SK_PWR_WAIT_CHORD       1U
#define SK_PWR_PASSTHROUGH      2U
#define SK_PWR_CHORD_CONSUMED   3U

typedef struct _SK_ACTIVE_OUT {
    uint8_t  type; /* SK_ACTION_* or 0xFF if none */
    uint8_t  mods;
    uint16_t usage;
    uint16_t vendor_id;
    uint8_t  vol_bit_override; /* for combo slot default-volume pulse */
} SK_ACTIVE_OUT;

typedef struct _SHENGKEYS_RUNTIME {
    SHENGKEYS_KEYMAP_CONFIG      cfg;
    SHENGKEYS_POWER_COMBO_CONFIG pwr_cfg;
    uint8_t       phys_down[SK_BTN_COUNT];
    uint8_t       phase[SK_BTN_COUNT];
    uint8_t       vol_swallowed[SK_BTN_COUNT];
    uint64_t      deadline_ms[SK_BTN_COUNT];
    SK_ACTIVE_OUT held[SK_HELD_SLOTS];
    uint8_t       pwr_down;
    uint8_t       pwr_phase;
    uint8_t       last_vol_btn;
    uint64_t      pwr_deadline_ms;
    uint8_t       last_vol_bits;
    uint8_t       last_kbd_mods;
    uint8_t       last_kbd_keys[6];
    uint16_t      last_ext_consumer;
    uint16_t      last_vendor_id;
    uint8_t       last_mouse_buttons;
} SHENGKEYS_RUNTIME;

static inline void sk_rt_init(SHENGKEYS_RUNTIME *rt) {
    sk_zero(rt, (uint32_t)sizeof(*rt));
    shengkeys_default_config(&rt->cfg);
    shengkeys_default_power_combos(&rt->pwr_cfg);
    for (uint32_t s = 0; s < SK_HELD_SLOTS; s++) rt->held[s].type = 0xFFU;
}

static inline const SHENGKEYS_KEY_ACTION *sk_get_action(const SHENGKEYS_KEYMAP_CONFIG *cfg, uint32_t btn, int is_long) {
    if (btn == SK_BTN_VOL_UP) {
        return is_long ? &cfg->VolUpLong : &cfg->VolUpShort;
    }
    return is_long ? &cfg->VolDownLong : &cfg->VolDownShort;
}

static inline void sk_sync_reports(SHENGKEYS_RUNTIME *rt, SK_EMIT_FN emit, void *ctx) {
    uint8_t vol_bits = 0U;
    uint8_t kbd_mods = 0U;
    uint8_t kbd_keys[6] = { 0, 0, 0, 0, 0, 0 };
    uint8_t kbd_cnt = 0U;
    uint16_t ext_cons = 0U;
    uint16_t vendor_id = 0U;
    uint8_t mouse_btns = 0U;

    for (uint32_t b = 0; b < SK_HELD_SLOTS; b++) {
        if (rt->held[b].type == SK_ACTION_DEFAULT_VOLUME) {
            if (b < SK_BTN_COUNT) vol_bits |= (uint8_t)(1U << b);
            else vol_bits |= rt->held[b].vol_bit_override;
        } else if (rt->held[b].type == SK_ACTION_KEYBOARD_COMBO) {
            kbd_mods |= rt->held[b].mods;
            if (rt->held[b].usage != 0U && kbd_cnt < 6U) {
                uint8_t u = (uint8_t)rt->held[b].usage;
                int dup = 0;
                for (uint8_t k = 0; k < kbd_cnt; k++) if (kbd_keys[k] == u) dup = 1;
                if (!dup) kbd_keys[kbd_cnt++] = u;
            }
        } else if (rt->held[b].type == SK_ACTION_CONSUMER_USAGE) {
            ext_cons = rt->held[b].usage;
        } else if (rt->held[b].type == SK_ACTION_VENDOR_EVENT) {
            vendor_id = rt->held[b].vendor_id;
        } else if (rt->held[b].type == SK_ACTION_MOUSE_BUTTON) {
            mouse_btns |= (uint8_t)(rt->held[b].usage & 0x07U);
        }
    }

    if (vol_bits != rt->last_vol_bits) {
        rt->last_vol_bits = vol_bits;
        uint8_t pkt[2] = { SK_RID_CONSUMER_VOL, vol_bits };
        if (emit) emit(ctx, pkt, sizeof(pkt));
    }

    int kbd_chg = (kbd_mods != rt->last_kbd_mods);
    for (uint32_t k = 0; k < 6U; k++) {
        if (kbd_keys[k] != rt->last_kbd_keys[k]) kbd_chg = 1;
    }
    if (kbd_chg) {
        rt->last_kbd_mods = kbd_mods;
        uint8_t pkt[9] = { SK_RID_KEYBOARD, kbd_mods, 0, 0, 0, 0, 0, 0, 0 };
        for (uint32_t k = 0; k < 6U; k++) {
            rt->last_kbd_keys[k] = kbd_keys[k];
            pkt[3 + k] = kbd_keys[k];
        }
        if (emit) emit(ctx, pkt, sizeof(pkt));
    }

    if (ext_cons != rt->last_ext_consumer) {
        rt->last_ext_consumer = ext_cons;
        uint8_t pkt[3] = { SK_RID_CONSUMER_EXT, (uint8_t)(ext_cons & 0xFFU), (uint8_t)(ext_cons >> 8) };
        if (emit) emit(ctx, pkt, sizeof(pkt));
    }

    if (vendor_id != rt->last_vendor_id) {
        rt->last_vendor_id = vendor_id;
        uint8_t pkt[3] = { SK_RID_VENDOR, (uint8_t)(vendor_id & 0xFFU), (uint8_t)(vendor_id >> 8) };
        if (emit) emit(ctx, pkt, sizeof(pkt));
    }

    if (mouse_btns != rt->last_mouse_buttons) {
        rt->last_mouse_buttons = mouse_btns;
        uint8_t pkt[4] = { SK_RID_MOUSE, mouse_btns, 0, 0 };
        if (emit) emit(ctx, pkt, sizeof(pkt));
    }
}

static inline void sk_fire_pulse(SHENGKEYS_RUNTIME *rt, uint32_t slot, const SHENGKEYS_KEY_ACTION *act, uint8_t vol_bit_ovr, SK_EMIT_FN emit, void *ctx) {
    if (!act || act->ActionType == SK_ACTION_DISABLED || slot >= SK_HELD_SLOTS) return;
    rt->held[slot].type = (uint8_t)act->ActionType;
    rt->held[slot].mods = act->Modifiers;
    rt->held[slot].usage = act->UsageId;
    rt->held[slot].vendor_id = act->VendorActionId;
    rt->held[slot].vol_bit_override = vol_bit_ovr;
    sk_sync_reports(rt, emit, ctx);
    rt->held[slot].type = 0xFFU;
    rt->held[slot].mods = 0U;
    rt->held[slot].usage = 0U;
    rt->held[slot].vendor_id = 0U;
    rt->held[slot].vol_bit_override = 0U;
    sk_sync_reports(rt, emit, ctx);
}

static inline void sk_press_action(SHENGKEYS_RUNTIME *rt, uint32_t btn, const SHENGKEYS_KEY_ACTION *act, SK_EMIT_FN emit, void *ctx) {
    if (!act || act->ActionType == SK_ACTION_DISABLED || btn >= SK_BTN_COUNT) return;
    if (act->ActionType == SK_ACTION_VENDOR_EVENT ||
        (act->ActionType == SK_ACTION_KEYBOARD_COMBO && !act->AllowRepeat) ||
        (act->ActionType == SK_ACTION_MOUSE_BUTTON && !act->AllowRepeat)) {
        sk_fire_pulse(rt, btn, act, (uint8_t)(1U << btn), emit, ctx);
        return;
    }
    rt->held[btn].type = (uint8_t)act->ActionType;
    rt->held[btn].mods = act->Modifiers;
    rt->held[btn].usage = act->UsageId;
    rt->held[btn].vendor_id = act->VendorActionId;
    rt->held[btn].vol_bit_override = (uint8_t)(1U << btn);
    sk_sync_reports(rt, emit, ctx);
}

static inline void sk_release_btn(SHENGKEYS_RUNTIME *rt, uint32_t btn, SK_EMIT_FN emit, void *ctx) {
    if (btn < SK_BTN_COUNT && rt->held[btn].type != 0xFFU) {
        rt->held[btn].type = 0xFFU;
        rt->held[btn].mods = 0U;
        rt->held[btn].usage = 0U;
        rt->held[btn].vendor_id = 0U;
        rt->held[btn].vol_bit_override = 0U;
        sk_sync_reports(rt, emit, ctx);
    }
}

static inline void sk_emit_power_report(uint8_t down, SK_EMIT_FN emit, void *ctx) {
    uint8_t pkt[2] = { SK_RID_PORTABLE_PWR, down ? 1U : 0U };
    if (emit) emit(ctx, pkt, sizeof(pkt));
}

static inline void sk_rt_on_power_edge(SHENGKEYS_RUNTIME *rt, int pressed, uint64_t now_ms, SK_EMIT_FN emit, void *ctx) {
    if (!rt) return;
    int p = pressed ? 1 : 0;
    if (p == (int)rt->pwr_down) return;
    rt->pwr_down = (uint8_t)p;

    if (p) {
        if (!rt->pwr_cfg.EnablePowerCombos) {
            rt->pwr_phase = SK_PWR_PASSTHROUGH;
            rt->pwr_deadline_ms = 0ULL;
            sk_emit_power_report(1U, emit, ctx);
        } else if (rt->phys_down[SK_BTN_VOL_UP] || rt->phys_down[SK_BTN_VOL_DOWN]) {
            /*
             * Bidirectional chord: Volume was pressed FIRST and is still held when Power goes down.
             * Cancel/release held volume action(s), swallow Power (never emit [2,1] screen-off!),
             * and immediately fire the matching Power+Volume combo pulse.
             */
            uint32_t btn;
            if (rt->phys_down[SK_BTN_VOL_UP] && rt->phys_down[SK_BTN_VOL_DOWN]) {
                btn = (rt->last_vol_btn < SK_BTN_COUNT) ? (uint32_t)rt->last_vol_btn : SK_BTN_VOL_DOWN;
            } else {
                btn = rt->phys_down[SK_BTN_VOL_UP] ? SK_BTN_VOL_UP : SK_BTN_VOL_DOWN;
            }
            for (uint32_t b = 0; b < SK_BTN_COUNT; b++) {
                if (rt->phys_down[b]) {
                    rt->phase[b] = SK_PHASE_IDLE;
                    rt->deadline_ms[b] = 0ULL;
                    rt->vol_swallowed[b] = 1U;
                    sk_release_btn(rt, b, emit, ctx);
                }
            }
            rt->pwr_phase = SK_PWR_CHORD_CONSUMED;
            rt->pwr_deadline_ms = 0ULL;
            const SHENGKEYS_KEY_ACTION *act = (btn == SK_BTN_VOL_UP)
                ? &rt->pwr_cfg.PowerVolUp
                : &rt->pwr_cfg.PowerVolDown;
            sk_fire_pulse(rt, SK_SLOT_COMBO, act, (uint8_t)(1U << btn), emit, ctx);
        } else {
            rt->pwr_phase = SK_PWR_WAIT_CHORD;
            rt->pwr_deadline_ms = now_ms + (uint64_t)rt->pwr_cfg.ChordWindowMs;
        }
    } else {
        uint8_t ph = rt->pwr_phase;
        rt->pwr_phase = SK_PWR_IDLE;
        rt->pwr_deadline_ms = 0ULL;
        if (ph == SK_PWR_WAIT_CHORD) {
            /* Short tap within chord window -> replay normal lock/sleep tap */
            sk_emit_power_report(1U, emit, ctx);
            sk_emit_power_report(0U, emit, ctx);
        } else if (ph == SK_PWR_PASSTHROUGH) {
            sk_emit_power_report(0U, emit, ctx);
        }
        /* SK_PWR_CHORD_CONSUMED: Power was swallowed by chord -> emit nothing! */
    }
}

static inline void sk_rt_on_edge(SHENGKEYS_RUNTIME *rt, uint32_t btn, int pressed, uint64_t now_ms, SK_EMIT_FN emit, void *ctx) {
    if (!rt || btn >= SK_BTN_COUNT) return;
    int p = pressed ? 1 : 0;
    if (p == (int)rt->phys_down[btn]) return;
    rt->phys_down[btn] = (uint8_t)p;

    if (p) {
        rt->last_vol_btn = (uint8_t)btn;
        /* Intercept Power + Volume chord before touching normal volume mapping */
        if (rt->pwr_cfg.EnablePowerCombos && rt->pwr_down) {
            if (rt->pwr_phase == SK_PWR_WAIT_CHORD) {
                rt->pwr_phase = SK_PWR_CHORD_CONSUMED;
                rt->pwr_deadline_ms = 0ULL;
                rt->vol_swallowed[btn] = 1U;
                const SHENGKEYS_KEY_ACTION *act = (btn == SK_BTN_VOL_UP)
                    ? &rt->pwr_cfg.PowerVolUp
                    : &rt->pwr_cfg.PowerVolDown;
                sk_fire_pulse(rt, SK_SLOT_COMBO, act, (uint8_t)(1U << btn), emit, ctx);
                return;
            } else if (rt->pwr_phase == SK_PWR_CHORD_CONSUMED) {
                /* Ignore repeat edges while Power remains held after chord triggered */
                rt->vol_swallowed[btn] = 1U;
                return;
            }
        }
        if (!rt->cfg.EnableLongPress) {
            rt->phase[btn] = SK_PHASE_SHORT_HELD;
            sk_press_action(rt, btn, sk_get_action(&rt->cfg, btn, 0), emit, ctx);
        } else {
            rt->phase[btn] = SK_PHASE_WAIT_LONG;
            rt->deadline_ms[btn] = now_ms + (uint64_t)rt->cfg.LongPressMs;
        }
    } else {
        if (rt->vol_swallowed[btn]) {
            rt->vol_swallowed[btn] = 0U;
            return;
        }
        uint8_t ph = rt->phase[btn];
        rt->phase[btn] = SK_PHASE_IDLE;
        rt->deadline_ms[btn] = 0ULL;
        if (ph == SK_PHASE_WAIT_LONG) {
            sk_fire_pulse(rt, btn, sk_get_action(&rt->cfg, btn, 0), (uint8_t)(1U << btn), emit, ctx);
        } else {
            sk_release_btn(rt, btn, emit, ctx);
        }
    }
}

static inline void sk_rt_tick(SHENGKEYS_RUNTIME *rt, uint64_t now_ms, SK_EMIT_FN emit, void *ctx) {
    if (!rt) return;
    if (rt->pwr_phase == SK_PWR_WAIT_CHORD && rt->pwr_deadline_ms != 0ULL && now_ms >= rt->pwr_deadline_ms) {
        rt->pwr_phase = SK_PWR_PASSTHROUGH;
        rt->pwr_deadline_ms = 0ULL;
        sk_emit_power_report(1U, emit, ctx);
    }
    for (uint32_t b = 0; b < SK_BTN_COUNT; b++) {
        if (rt->phase[b] == SK_PHASE_WAIT_LONG && rt->deadline_ms[b] != 0ULL && now_ms >= rt->deadline_ms[b]) {
            rt->phase[b] = SK_PHASE_LONG_HELD;
            rt->deadline_ms[b] = 0ULL;
            sk_press_action(rt, b, sk_get_action(&rt->cfg, b, 1), emit, ctx);
        }
    }
}

static inline void sk_rt_release_all(SHENGKEYS_RUNTIME *rt, SK_EMIT_FN emit, void *ctx) {
    if (!rt) return;
    if (rt->pwr_phase == SK_PWR_PASSTHROUGH) {
        sk_emit_power_report(0U, emit, ctx);
    }
    rt->pwr_down = 0U;
    rt->pwr_phase = SK_PWR_IDLE;
    rt->last_vol_btn = 0U;
    rt->pwr_deadline_ms = 0ULL;
    for (uint32_t b = 0; b < SK_BTN_COUNT; b++) {
        rt->phase[b] = SK_PHASE_IDLE;
        rt->deadline_ms[b] = 0ULL;
        rt->phys_down[b] = 0U;
        rt->vol_swallowed[b] = 0U;
    }
    for (uint32_t s = 0; s < SK_HELD_SLOTS; s++) {
        rt->held[s].type = 0xFFU;
        rt->held[s].mods = 0U;
        rt->held[s].usage = 0U;
        rt->held[s].vendor_id = 0U;
        rt->held[s].vol_bit_override = 0U;
    }
    sk_sync_reports(rt, emit, ctx);
}

static inline void sk_rt_swap_config(SHENGKEYS_RUNTIME *rt, const SHENGKEYS_KEYMAP_CONFIG *new_cfg, SK_EMIT_FN emit, void *ctx) {
    sk_rt_release_all(rt, emit, ctx);
    rt->cfg = *new_cfg;
}

static inline void sk_rt_swap_power_combos(SHENGKEYS_RUNTIME *rt, const SHENGKEYS_POWER_COMBO_CONFIG *new_pc, SK_EMIT_FN emit, void *ctx) {
    sk_rt_release_all(rt, emit, ctx);
    rt->pwr_cfg = *new_pc;
}

static inline uint64_t sk_rt_next_deadline_ms(const SHENGKEYS_RUNTIME *rt) {
    uint64_t best = 0ULL;
    if (rt->pwr_phase == SK_PWR_WAIT_CHORD && rt->pwr_deadline_ms != 0ULL) {
        best = rt->pwr_deadline_ms;
    }
    for (uint32_t b = 0; b < SK_BTN_COUNT; b++) {
        if (rt->phase[b] == SK_PHASE_WAIT_LONG && rt->deadline_ms[b] != 0ULL) {
            if (best == 0ULL || rt->deadline_ms[b] < best) best = rt->deadline_ms[b];
        }
    }
    return best;
}

#endif /* SHENG_KEYS_MAP_H */

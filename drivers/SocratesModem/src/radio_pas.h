#ifndef SOCRATES_RADIO_PAS_H
#define SOCRATES_RADIO_PAS_H
#include <stddef.h>
#include <stdint.h>
#include "radio_scm.h"

/*
 * Freestanding C11 MPSS PIL/PAS, CMD_DB ARC lookup, DSM exclusive assignment,
 * AOSS QMP message, and bring-up/teardown lifecycle state machine for Redmi K60 Pro
 * (socrates, SM8550).
 *
 * Verified against:
 *   - out/SocratesModem/pas-v6/qcom_q6v5_pas.ko (setup_mpss_dsm_mem, adsp_start, adsp_stop)
 *   - out/SocratesModem/radio_report.json (MPSS 0x8a800000/0x10800000, DTB 0x9b000000/0x80000, DSM 0xd4d00000/0x3300000)
 *   - SocratesAudio/src/qcom_aud_hw.c (CMD_DB @ 0x81C60000, PAS arginfo 0x82 / 0x03 / 0x01)
 */

#define RADIO_CMD_DB_BASE          0x81c60000ULL
#define RADIO_CMD_DB_BYTES         0x20000u
#define RADIO_CMD_DB_MAGIC         0x0c0330dbu

#define RADIO_MPSS_FW_BASE         0x8a800000ULL
#define RADIO_MPSS_FW_BYTES        0x10800000ULL
#define RADIO_MPSS_DTB_BASE        0x9b000000ULL
#define RADIO_MPSS_DTB_BYTES       0x80000ULL
#define RADIO_MPSS_DSM_BASE        0xd4d00000ULL
#define RADIO_MPSS_DSM_BYTES       0x3300000ULL

#define RADIO_QMP_MODEM_ON         "{class: image, res: load_state, name: modem, val: on}"
#define RADIO_QMP_MODEM_OFF        "{class: image, res: load_state, name: modem, val: off}"

#define RADIO_PAS_INIT_ARGINFO     0x82u /* 2 args: VAL (pas_id), RW (meta_pa) */
#define RADIO_PAS_MEM_ARGINFO      0x03u /* 3 args: VAL, VAL, VAL */
#define RADIO_PAS_ONE_ARGINFO      0x01u /* 1 arg:  VAL */

typedef struct {
    uint32_t addr;
    uint32_t num_vlvls;
    uint16_t vlvls[16];
} radio_cmddb_arc;

static inline uint16_t radio_pas_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t radio_pas_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Matches QcomAudio CmdDbLookupArc() layout on SM8550 (0x81C60000, size 0x20000). */
static inline int radio_cmddb_lookup_arc(const uint8_t *db, size_t db_bytes,
                                         const char *name, radio_cmddb_arc *out)
{
    if (!db || !name || !out || db_bytes < 144u) return 0;
    out->addr = 0u;
    out->num_vlvls = 0u;
    for (unsigned i = 0; i < 16u; ++i) out->vlvls[i] = 0u;
    if (radio_pas_le32(db + 4u) != RADIO_CMD_DB_MAGIC) return 0;

    size_t nlen = 0u;
    while (nlen < 8u && name[nlen] != '\0') ++nlen;
    if (nlen == 0u || name[nlen] != '\0') return 0;

    for (unsigned s = 0u; s < 8u; ++s) {
        const uint8_t *r = db + 8u + 16u * s;
        uint16_t slv  = radio_pas_le16(r + 0u);
        uint16_t ho   = radio_pas_le16(r + 2u);
        uint16_t doff = radio_pas_le16(r + 4u);
        uint16_t cnt  = radio_pas_le16(r + 6u);
        if (slv == 0u) break;
        size_t hdr_start = 144u + (size_t)ho;
        if (hdr_start > db_bytes || (size_t)cnt > (db_bytes - hdr_start) / 24u) break;
        for (unsigned j = 0u; j < cnt; ++j) {
            const uint8_t *e = db + hdr_start + 24u * j;
            int match = 1;
            for (unsigned k = 0u; k < 8u; ++k) {
                uint8_t want = (k < nlen) ? (uint8_t)name[k] : 0u;
                if (e[k] != want) { match = 0; break; }
            }
            if (!match) continue;
            out->addr = radio_pas_le32(e + 16u);
            uint16_t alen = radio_pas_le16(e + 20u);
            uint16_t aoff = radio_pas_le16(e + 22u);
            size_t abs_off = 144u + (size_t)doff + (size_t)aoff;
            if (alen >= 2u && abs_off <= db_bytes && (size_t)alen <= db_bytes - abs_off) {
                uint32_t max16 = (uint32_t)alen >> 1;
                if (max16 > 16u) max16 = 16u;
                for (uint32_t idx = 0u; idx < max16; ++idx) {
                    uint16_t v = radio_pas_le16(db + abs_off + 2u * idx);
                    out->vlvls[idx] = v;
                    if (idx > 0u && out->vlvls[idx - 1u] != 0u && v == 0u) break;
                    out->num_vlvls = idx + 1u;
                }
            }
            return out->addr != 0u;
        }
    }
    return 0;
}

static inline uint32_t radio_cmddb_find_arc_idx(const radio_cmddb_arc *arc, uint16_t min_vlvl)
{
    if (!arc || arc->num_vlvls == 0u) return 0u;
    for (uint32_t i = 0u; i < arc->num_vlvls; ++i) {
        if (arc->vlvls[i] >= min_vlvl) return i;
    }
    for (uint32_t i = arc->num_vlvls; i > 0u; --i) {
        if (arc->vlvls[i - 1u] != 0u) return i - 1u;
    }
    return 0u;
}

static inline int radio_pas_build_init_image(uint32_t pas_id, uint64_t meta_pa, radio_scm_regs *out)
{
    if (!out || !meta_pa || (meta_pa & 0xfffULL) != 0ULL) return 0;
    radio_scm_zero_regs(out);
    out->x[0] = radio_scm_fnid64(RADIO_SCM_SVC_PIL, RADIO_SCM_CMD_PAS_INIT_IMAGE);
    out->x[1] = RADIO_PAS_INIT_ARGINFO;
    out->x[2] = (uint64_t)pas_id;
    out->x[3] = meta_pa;
    return 1;
}

static inline int radio_pas_build_mem_setup(uint32_t pas_id, uint64_t phys_addr,
                                            uint64_t length, radio_scm_regs *out)
{
    if (!out || !length || (phys_addr & 0xfffULL) != 0ULL || (length & 0xfffULL) != 0ULL) return 0;
    if (phys_addr > UINT64_MAX - length) return 0;
    radio_scm_zero_regs(out);
    out->x[0] = radio_scm_fnid64(RADIO_SCM_SVC_PIL, RADIO_SCM_CMD_PAS_MEM_SETUP);
    out->x[1] = RADIO_PAS_MEM_ARGINFO;
    out->x[2] = (uint64_t)pas_id;
    out->x[3] = phys_addr;
    out->x[4] = length;
    return 1;
}

static inline int radio_pas_build_auth_reset(uint32_t pas_id, radio_scm_regs *out)
{
    if (!out) return 0;
    radio_scm_zero_regs(out);
    out->x[0] = radio_scm_fnid64(RADIO_SCM_SVC_PIL, RADIO_SCM_CMD_PAS_AUTH_RESET);
    out->x[1] = RADIO_PAS_ONE_ARGINFO;
    out->x[2] = (uint64_t)pas_id;
    return 1;
}

static inline int radio_pas_build_shutdown(uint32_t pas_id, radio_scm_regs *out)
{
    if (!out) return 0;
    radio_scm_zero_regs(out);
    out->x[0] = radio_scm_fnid64(RADIO_SCM_SVC_PIL, RADIO_SCM_CMD_PAS_SHUTDOWN);
    out->x[1] = RADIO_PAS_ONE_ARGINFO;
    out->x[2] = (uint64_t)pas_id;
    return 1;
}

/* Matches qcom_q6v5_pas.ko setup_mpss_dsm_mem (0x9bc): exclusive {HLOS(3)} -> {MSS_MSA(15): RW(6)}. */
static inline int radio_pas_plan_mpss_dsm(radio_scm_memprot_region *region,
                                          uint32_t src_vms[1],
                                          radio_scm_dest_vm_perm dst[1])
{
    if (!region || !src_vms || !dst) return 0;
    region->addr = RADIO_MPSS_DSM_BASE;
    region->size = RADIO_MPSS_DSM_BYTES;
    src_vms[0] = RADIO_VMID_HLOS;
    dst[0].vm = RADIO_VMID_MSS_MSA;
    dst[0].perm = RADIO_PERM_RW;
    dst[0].ctx = 0ULL;
    dst[0].ctx_size = 0u;
    dst[0].pad = 0u;
    return 1;
}

enum radio_mpss_stage {
    RADIO_MPSS_OFF = 0,
    RADIO_MPSS_RMTFS_SHARED = 1,
    RADIO_MPSS_DSM_READY = 2,
    RADIO_MPSS_POWER_VOTED = 3,
    RADIO_MPSS_DTB_AUTHED = 4,
    RADIO_MPSS_FW_AUTHED = 5,
    RADIO_MPSS_RUNNING = 6
};

typedef struct {
    enum radio_mpss_stage stage;
    enum radio_scm_owner_state rmtfs_owner;
    int dsm_assigned;
    int proxy_votes_held;
    int qmp_on;
    int dtb_active;
    int fw_active;
} radio_mpss_lifecycle;

static inline void radio_mpss_init(radio_mpss_lifecycle *lc)
{
    lc->stage = RADIO_MPSS_OFF;
    lc->rmtfs_owner = RADIO_OWN_HLOS;
    lc->dsm_assigned = 0;
    lc->proxy_votes_held = 0;
    lc->qmp_on = 0;
    lc->dtb_active = 0;
    lc->fw_active = 0;
}

/* Enforce strictly ordered startup prerequisites. */
static inline int radio_mpss_advance(radio_mpss_lifecycle *lc, enum radio_mpss_stage next)
{
    if (!lc) return 0;
    if (next == RADIO_MPSS_RMTFS_SHARED && lc->stage == RADIO_MPSS_OFF) {
        lc->rmtfs_owner = RADIO_OWN_SHARED_MSS;
        lc->stage = next;
        return 1;
    }
    if (next == RADIO_MPSS_DSM_READY && lc->stage == RADIO_MPSS_RMTFS_SHARED) {
        lc->dsm_assigned = 1;
        lc->stage = next;
        return 1;
    }
    if (next == RADIO_MPSS_POWER_VOTED && lc->stage == RADIO_MPSS_DSM_READY) {
        lc->proxy_votes_held = 1;
        lc->qmp_on = 1;
        lc->stage = next;
        return 1;
    }
    if (next == RADIO_MPSS_DTB_AUTHED && lc->stage == RADIO_MPSS_POWER_VOTED) {
        lc->dtb_active = 1;
        lc->stage = next;
        return 1;
    }
    if (next == RADIO_MPSS_FW_AUTHED && lc->stage == RADIO_MPSS_DTB_AUTHED) {
        lc->fw_active = 1;
        lc->stage = next;
        return 1;
    }
    if (next == RADIO_MPSS_RUNNING && lc->stage == RADIO_MPSS_FW_AUTHED) {
        lc->proxy_votes_held = 0; /* released on SMP2P handover */
        lc->stage = next;
        return 1;
    }
    return 0;
}

/*
 * Computes safe teardown actions from any startup stage.
 * RMTFS window may ONLY be reclaimed after MPSS FW + DTB are shut down.
 */
enum radio_mpss_teardown_bits {
    RADIO_TD_SHUTDOWN_FW    = 1u << 0,
    RADIO_TD_SHUTDOWN_DTB   = 1u << 1,
    RADIO_TD_QMP_OFF        = 1u << 2,
    RADIO_TD_RELEASE_PROXIES = 1u << 3,
    RADIO_TD_RECLAIM_RMTFS  = 1u << 4
};

static inline uint32_t radio_mpss_teardown_plan(const radio_mpss_lifecycle *lc)
{
    if (!lc) return 0u;
    uint32_t bits = 0u;
    if (lc->fw_active) bits |= RADIO_TD_SHUTDOWN_FW;
    if (lc->dtb_active) bits |= RADIO_TD_SHUTDOWN_DTB;
    if (lc->qmp_on) bits |= RADIO_TD_QMP_OFF;
    if (lc->proxy_votes_held) bits |= RADIO_TD_RELEASE_PROXIES;
    if (lc->rmtfs_owner == RADIO_OWN_SHARED_MSS) bits |= RADIO_TD_RECLAIM_RMTFS;
    return bits;
}

#endif

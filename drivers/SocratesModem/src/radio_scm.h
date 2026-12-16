#ifndef SOCRATES_RADIO_SCM_H
#define SOCRATES_RADIO_SCM_H
#include <stddef.h>
#include <stdint.h>

/*
 * Verified against Redmi K60 Pro (socrates, SM8550) running modules:
 *   - qcom-scm.ko     (Build ID 3092cc0b1dedcd91e2211ba4c4f5d48514b4da70)
 *   - secure_buffer.ko(Build ID 2451f787c12ecc82f28031ab6883a15f37daa5f7)
 *   - msm_sharedmem.ko(Build ID 9e1dca060d2098b6d132338c079fa8b59cb79a2c)
 *   - QcomAudio ScmCall64 (Yielding AArch64 SIP SMC64: 0x42000000 | svc<<8 | cmd)
 *
 * Pure freestanding C11 encoder, capability-probe logic, and ownership/reclaim
 * state machine. Does not emit SMC instructions directly; callers inject a
 * transport callback (or host mock).
 */

#define RADIO_SCM_OWNER_SIP            2u
#define RADIO_SCM_SVC_PIL              0x02u
#define RADIO_SCM_SVC_INFO             0x06u
#define RADIO_SCM_SVC_MP               0x0cu

#define RADIO_SCM_CMD_PAS_INIT_IMAGE   0x01u
#define RADIO_SCM_CMD_PAS_MEM_SETUP    0x02u
#define RADIO_SCM_CMD_PAS_AUTH_RESET   0x05u
#define RADIO_SCM_CMD_PAS_SHUTDOWN     0x06u
#define RADIO_SCM_CMD_PAS_IS_SUPPORTED 0x07u

#define RADIO_SCM_CMD_INFO_IS_AVAIL    0x01u

#define RADIO_SCM_CMD_MP_ASSIGN        0x16u
#define RADIO_SCM_CMD_MP_SHM_ENABLE    0x1cu
#define RADIO_SCM_CMD_MP_SHM_DELETE    0x1du
#define RADIO_SCM_CMD_MP_SHM_CREATE    0x1eu

#define RADIO_SCM_MP_ASSIGN_ARGINFO    0x1117u /* 7 args: RW,VAL,RO,VAL,RO,VAL,VAL */

#define RADIO_SCM_PAS_ADSP             1u
#define RADIO_SCM_PAS_MODEM            4u
#define RADIO_SCM_PAS_ADSP_DTB         0x24u
#define RADIO_SCM_PAS_MODEM_DTB        0x26u

#define RADIO_VMID_HLOS                3u
#define RADIO_VMID_MSS_MSA             15u
#define RADIO_PERM_RW                  6u /* PERM_READ (4) | PERM_WRITE (2) */

#define RADIO_SCM_PAGE_BYTES           4096u
#define RADIO_SCM_MAX_RMTFS_BYTES      0x280000u
#define RADIO_SCM_MAX_BATCH_BYTES      0x200000u /* batched_hyp_assign 2 MiB limit */
#define RADIO_SCM_MAX_DEST_BYTES       4096u     /* hyp_assign_table 1-page limit */

#define RADIO_SCM_INTERRUPTED          1ULL
#define RADIO_SCM_V2_EBUSY             ((uint64_t)(int64_t)-12)

static inline uint64_t radio_scm_fnid64(uint32_t svc, uint32_t cmd)
{
    return 0x42000000ULL | ((uint64_t)(svc & 0xffu) << 8) | (uint64_t)(cmd & 0xffu);
}

static inline uint64_t radio_scm_avail_arg(uint32_t svc, uint32_t cmd)
{
    return 0x02000000ULL | ((uint64_t)(svc & 0xffu) << 8) | (uint64_t)(cmd & 0xffu);
}

/* Matches batched_hyp_assign stp x8, x10, [x9] (16 bytes per region). */
typedef struct {
    uint64_t addr;
    uint64_t size;
} radio_scm_memprot_region;

/* Matches hyp_assign_table dest_vm_and_perm_info (24 bytes per destination VM). */
typedef struct {
    uint32_t vm;
    uint32_t perm;
    uint64_t ctx;
    uint32_t ctx_size;
    uint32_t pad;
} radio_scm_dest_vm_perm;

/* Matches __scm_smc_call 56-byte AArch64 extended-args buffer (args[3..9]). */
typedef struct {
    uint64_t args[7];
} radio_scm_ext_args;

typedef struct {
    uint64_t x[8];
} radio_scm_regs;

_Static_assert(sizeof(radio_scm_memprot_region) == 16, "memprot_info ABI size");
_Static_assert(offsetof(radio_scm_memprot_region, size) == 8, "memprot_info size offset");
_Static_assert(sizeof(radio_scm_dest_vm_perm) == 24, "dest_vm_and_perm_info ABI size");
_Static_assert(offsetof(radio_scm_dest_vm_perm, perm) == 4, "dest perm offset");
_Static_assert(offsetof(radio_scm_dest_vm_perm, ctx) == 8, "dest ctx offset");
_Static_assert(offsetof(radio_scm_dest_vm_perm, ctx_size) == 16, "dest ctx_size offset");
_Static_assert(sizeof(radio_scm_ext_args) == 56, "extended SMC arg buffer ABI size");
_Static_assert(sizeof(radio_scm_regs) == 64, "SMC register block size");

enum radio_scm_status {
    RADIO_SCM_OK = 0,
    RADIO_SCM_ERR_INVALID = 1,
    RADIO_SCM_ERR_FIRMWARE = 2,
    RADIO_SCM_ERR_BUSY = 3,
    RADIO_SCM_ERR_TIMEOUT = 4
};

/* Bit indices for read-only ProbeV11 capability discovery (IS_CALL_AVAIL). */
enum radio_scm_avail_bits {
    RADIO_SCM_AVAIL_MP_ASSIGN      = 1u << 0,
    RADIO_SCM_AVAIL_SHM_ENABLE     = 1u << 1,
    RADIO_SCM_AVAIL_SHM_DELETE     = 1u << 2,
    RADIO_SCM_AVAIL_SHM_CREATE     = 1u << 3,
    RADIO_SCM_AVAIL_PAS_INIT       = 1u << 4,
    RADIO_SCM_AVAIL_PAS_MEM_SETUP  = 1u << 5,
    RADIO_SCM_AVAIL_PAS_AUTH_RESET = 1u << 6,
    RADIO_SCM_AVAIL_PAS_SHUTDOWN   = 1u << 7,
    RADIO_SCM_AVAIL_PAS_SUPPORTED  = 1u << 8
};

/* Bit indices for read-only PAS_IS_SUPPORTED queries. */
enum radio_scm_pas_bits {
    RADIO_SCM_PAS_BIT_ADSP      = 1u << 0,
    RADIO_SCM_PAS_BIT_ADSP_DTB  = 1u << 1,
    RADIO_SCM_PAS_BIT_MODEM     = 1u << 2,
    RADIO_SCM_PAS_BIT_MODEM_DTB = 1u << 3
};

typedef struct {
    uint32_t avail_mask;
    uint32_t pas_mask;
    uint32_t query_errors;
} radio_scm_caps;

typedef void (*radio_scm_transport_fn)(void *ctx, radio_scm_regs *regs);

static inline void radio_scm_zero_regs(radio_scm_regs *r)
{
    for (unsigned i = 0; i < 8u; ++i) r->x[i] = 0ULL;
}

static inline int radio_scm_build_is_call_avail(uint32_t svc, uint32_t cmd, radio_scm_regs *out)
{
    if (!out || svc > 0xffu || cmd > 0xffu) return 0;
    radio_scm_zero_regs(out);
    out->x[0] = radio_scm_fnid64(RADIO_SCM_SVC_INFO, RADIO_SCM_CMD_INFO_IS_AVAIL);
    out->x[1] = 1ULL; /* 1 VAL arg */
    out->x[2] = radio_scm_avail_arg(svc, cmd);
    return 1;
}

static inline int radio_scm_build_pas_supported(uint32_t pas_id, radio_scm_regs *out)
{
    if (!out) return 0;
    radio_scm_zero_regs(out);
    out->x[0] = radio_scm_fnid64(RADIO_SCM_SVC_PIL, RADIO_SCM_CMD_PAS_IS_SUPPORTED);
    out->x[1] = 1ULL; /* 1 VAL arg */
    out->x[2] = (uint64_t)pas_id;
    return 1;
}

/*
 * Encodes QCOM_SCM_MP_ASSIGN (svc=0x0c, cmd=0x16, arginfo=0x1117, 7 args).
 * Caller must DMA-clean mem_pa, src_pa, dst_pa, and ext_pa before SMC.
 */
static inline int radio_scm_build_mp_assign(
    uint64_t mem_pa, uint64_t mem_sz,
    uint64_t src_pa, uint64_t src_sz,
    uint64_t dst_pa, uint64_t dst_sz,
    uint64_t ext_pa,
    radio_scm_ext_args *ext_out,
    radio_scm_regs *regs_out)
{
    if (!ext_out || !regs_out) return 0;
    if (!mem_pa || !src_pa || !dst_pa || !ext_pa) return 0;
    if ((mem_pa & 7ULL) || (src_pa & 3ULL) || (dst_pa & 7ULL) || (ext_pa & 7ULL)) return 0;
    if (!mem_sz || (mem_sz % sizeof(radio_scm_memprot_region)) != 0ULL) return 0;
    if (!src_sz || (src_sz % sizeof(uint32_t)) != 0ULL) return 0;
    if (!dst_sz || (dst_sz % sizeof(radio_scm_dest_vm_perm)) != 0ULL || dst_sz > RADIO_SCM_MAX_DEST_BYTES)
        return 0;

    for (unsigned i = 0; i < 7u; ++i) ext_out->args[i] = 0ULL;
    ext_out->args[0] = src_sz;
    ext_out->args[1] = dst_pa;
    ext_out->args[2] = dst_sz;
    ext_out->args[3] = 0ULL; /* reserved arg6 */

    radio_scm_zero_regs(regs_out);
    regs_out->x[0] = radio_scm_fnid64(RADIO_SCM_SVC_MP, RADIO_SCM_CMD_MP_ASSIGN);
    regs_out->x[1] = RADIO_SCM_MP_ASSIGN_ARGINFO;
    regs_out->x[2] = mem_pa;
    regs_out->x[3] = mem_sz;
    regs_out->x[4] = src_pa;
    regs_out->x[5] = ext_pa;
    return 1;
}

static inline int radio_scm_valid_rmtfs_span(uint64_t phys_addr, uint64_t length)
{
    if (!length || length > RADIO_SCM_MAX_RMTFS_BYTES) return 0;
    if ((phys_addr & (RADIO_SCM_PAGE_BYTES - 1ULL)) != 0ULL) return 0;
    if ((length & (RADIO_SCM_PAGE_BYTES - 1ULL)) != 0ULL) return 0;
    if (phys_addr > 0x100000000ULL - length) return 0; /* below 4 GiB */
    return 1;
}

/* Forward share matching msm_sharedmem.ko (client 1, no qcom,vm-nav-path). */
static inline int radio_scm_plan_rmtfs_share(
    uint64_t phys_addr, uint64_t length,
    radio_scm_memprot_region *region,
    uint32_t src_vms[1],
    radio_scm_dest_vm_perm dst[2])
{
    if (!region || !src_vms || !dst) return 0;
    if (!radio_scm_valid_rmtfs_span(phys_addr, length)) return 0;
    region->addr = phys_addr;
    region->size = length;
    src_vms[0] = RADIO_VMID_HLOS;
    dst[0].vm = RADIO_VMID_HLOS;
    dst[0].perm = RADIO_PERM_RW;
    dst[0].ctx = 0ULL;
    dst[0].ctx_size = 0u;
    dst[0].pad = 0u;
    dst[1].vm = RADIO_VMID_MSS_MSA;
    dst[1].perm = RADIO_PERM_RW;
    dst[1].ctx = 0ULL;
    dst[1].ctx_size = 0u;
    dst[1].pad = 0u;
    return 1;
}

/* Mandatory inverse reclaim required before freeing Windows pages. */
static inline int radio_scm_plan_rmtfs_reclaim(
    uint64_t phys_addr, uint64_t length,
    radio_scm_memprot_region *region,
    uint32_t src_vms[2],
    radio_scm_dest_vm_perm dst[1])
{
    if (!region || !src_vms || !dst) return 0;
    if (!radio_scm_valid_rmtfs_span(phys_addr, length)) return 0;
    region->addr = phys_addr;
    region->size = length;
    src_vms[0] = RADIO_VMID_HLOS;
    src_vms[1] = RADIO_VMID_MSS_MSA;
    dst[0].vm = RADIO_VMID_HLOS;
    dst[0].perm = RADIO_PERM_RW;
    dst[0].ctx = 0ULL;
    dst[0].ctx_size = 0u;
    dst[0].pad = 0u;
    return 1;
}

/*
 * Executes one SCM call with QCOM_SCM_INTERRUPTED (r0==1, preserve x6) and
 * QCOM_SCM_V2_EBUSY (r0==-12) handling.
 */
static inline int radio_scm_exec(
    radio_scm_transport_fn fn, void *ctx,
    radio_scm_regs *regs,
    uint32_t max_resumes, uint32_t max_busy_retries)
{
    if (!fn || !regs || !max_resumes) return RADIO_SCM_ERR_INVALID;
    const radio_scm_regs initial = *regs;
    uint32_t busy = 0u;
    for (uint32_t iter = 0u; iter < max_resumes; ++iter) {
        fn(ctx, regs);
        if (regs->x[0] == RADIO_SCM_INTERRUPTED) {
            regs->x[0] = RADIO_SCM_INTERRUPTED; /* preserve x6 session handle */
            continue;
        }
        if (regs->x[0] == RADIO_SCM_V2_EBUSY) {
            if (busy >= max_busy_retries) return RADIO_SCM_ERR_BUSY;
            ++busy;
            *regs = initial;
            continue;
        }
        return regs->x[0] == 0ULL ? RADIO_SCM_OK : RADIO_SCM_ERR_FIRMWARE;
    }
    return RADIO_SCM_ERR_TIMEOUT;
}

/* Read-only capability discovery: queries IS_CALL_AVAIL and PAS_IS_SUPPORTED only. */
static inline int radio_scm_probe_caps(
    radio_scm_transport_fn fn, void *ctx, radio_scm_caps *caps)
{
    static const struct { uint32_t svc, cmd, bit; } avail_table[] = {
        { RADIO_SCM_SVC_MP,  RADIO_SCM_CMD_MP_ASSIGN,        RADIO_SCM_AVAIL_MP_ASSIGN },
        { RADIO_SCM_SVC_MP,  RADIO_SCM_CMD_MP_SHM_ENABLE,    RADIO_SCM_AVAIL_SHM_ENABLE },
        { RADIO_SCM_SVC_MP,  RADIO_SCM_CMD_MP_SHM_DELETE,    RADIO_SCM_AVAIL_SHM_DELETE },
        { RADIO_SCM_SVC_MP,  RADIO_SCM_CMD_MP_SHM_CREATE,    RADIO_SCM_AVAIL_SHM_CREATE },
        { RADIO_SCM_SVC_PIL, RADIO_SCM_CMD_PAS_INIT_IMAGE,   RADIO_SCM_AVAIL_PAS_INIT },
        { RADIO_SCM_SVC_PIL, RADIO_SCM_CMD_PAS_MEM_SETUP,    RADIO_SCM_AVAIL_PAS_MEM_SETUP },
        { RADIO_SCM_SVC_PIL, RADIO_SCM_CMD_PAS_AUTH_RESET,   RADIO_SCM_AVAIL_PAS_AUTH_RESET },
        { RADIO_SCM_SVC_PIL, RADIO_SCM_CMD_PAS_SHUTDOWN,     RADIO_SCM_AVAIL_PAS_SHUTDOWN },
        { RADIO_SCM_SVC_PIL, RADIO_SCM_CMD_PAS_IS_SUPPORTED, RADIO_SCM_AVAIL_PAS_SUPPORTED }
    };
    static const struct { uint32_t pas_id, bit; } pas_table[] = {
        { RADIO_SCM_PAS_ADSP,      RADIO_SCM_PAS_BIT_ADSP },
        { RADIO_SCM_PAS_ADSP_DTB,  RADIO_SCM_PAS_BIT_ADSP_DTB },
        { RADIO_SCM_PAS_MODEM,     RADIO_SCM_PAS_BIT_MODEM },
        { RADIO_SCM_PAS_MODEM_DTB, RADIO_SCM_PAS_BIT_MODEM_DTB }
    };
    if (!fn || !caps) return 0;
    caps->avail_mask = 0u;
    caps->pas_mask = 0u;
    caps->query_errors = 0u;
    for (size_t i = 0; i < sizeof(avail_table) / sizeof(avail_table[0]); ++i) {
        radio_scm_regs r;
        if (!radio_scm_build_is_call_avail(avail_table[i].svc, avail_table[i].cmd, &r)) return 0;
        if (radio_scm_exec(fn, ctx, &r, 64u, 4u) == RADIO_SCM_OK) {
            if (r.x[1] != 0ULL) caps->avail_mask |= avail_table[i].bit;
        } else {
            ++caps->query_errors;
        }
    }
    if (caps->avail_mask & RADIO_SCM_AVAIL_PAS_SUPPORTED) {
        for (size_t i = 0; i < sizeof(pas_table) / sizeof(pas_table[0]); ++i) {
            radio_scm_regs r;
            if (!radio_scm_build_pas_supported(pas_table[i].pas_id, &r)) return 0;
            if (radio_scm_exec(fn, ctx, &r, 64u, 4u) == RADIO_SCM_OK) {
                if (r.x[1] != 0ULL) caps->pas_mask |= pas_table[i].bit;
            } else {
                ++caps->query_errors;
            }
        }
    }
    return 1;
}

/*
 * Explicit page-ownership state machine enforcing safe Windows page teardown.
 * Pages may ONLY be freed back to Windows when state == RADIO_OWN_HLOS.
 */
enum radio_scm_owner_state {
    RADIO_OWN_HLOS = 0,
    RADIO_OWN_SHARED_MSS = 1,
    RADIO_OWN_STRANDED = 2
};

static inline int radio_scm_can_free_window(enum radio_scm_owner_state state)
{
    return state == RADIO_OWN_HLOS;
}

static inline enum radio_scm_owner_state radio_scm_after_share(
    enum radio_scm_owner_state current, int ok, int partial_batches_committed)
{
    if (current != RADIO_OWN_HLOS) return RADIO_OWN_STRANDED;
    if (ok) return RADIO_OWN_SHARED_MSS;
    return partial_batches_committed ? RADIO_OWN_STRANDED : RADIO_OWN_HLOS;
}

static inline enum radio_scm_owner_state radio_scm_after_reclaim(
    enum radio_scm_owner_state current, int ok)
{
    if (current == RADIO_OWN_HLOS) return RADIO_OWN_HLOS;
    if (current == RADIO_OWN_SHARED_MSS && ok) return RADIO_OWN_HLOS;
    return RADIO_OWN_STRANDED;
}

/*
 * Single cache-line-aligned descriptor page for QCOM_SCM_MP_ASSIGN.
 * All four buffers sit on distinct 64-byte cache lines inside one 4 KiB page.
 */
typedef struct {
    radio_scm_memprot_region region;
    uint8_t pad0[64 - sizeof(radio_scm_memprot_region)];
    uint32_t src_vms[2];
    uint8_t pad1[64 - sizeof(uint32_t) * 2];
    radio_scm_dest_vm_perm dst[2];
    uint8_t pad2[64 - sizeof(radio_scm_dest_vm_perm) * 2];
    radio_scm_ext_args ext;
    uint8_t pad3[64 - sizeof(radio_scm_ext_args)];
} radio_scm_assign_scratch;

_Static_assert(sizeof(radio_scm_assign_scratch) == 256, "assign scratch size");
_Static_assert(offsetof(radio_scm_assign_scratch, src_vms) == 64, "src_vms cacheline offset");
_Static_assert(offsetof(radio_scm_assign_scratch, dst) == 128, "dst cacheline offset");
_Static_assert(offsetof(radio_scm_assign_scratch, ext) == 192, "ext cacheline offset");

typedef void (*radio_scm_clean_fn)(void *ctx, const void *va, size_t bytes);

enum radio_scm_roundtrip_bits {
    RADIO_SCM_RT_SHARE_CALLED   = 1u << 0,
    RADIO_SCM_RT_SHARE_OK       = 1u << 1,
    RADIO_SCM_RT_RECLAIM_CALLED = 1u << 2,
    RADIO_SCM_RT_RECLAIM_OK     = 1u << 3,
    RADIO_SCM_RT_CANARY_OK      = 1u << 4
};

typedef struct {
    uint32_t step_mask;
    uint32_t owner_state;
    uint32_t share_r0;
    uint32_t share_r1;
    uint32_t reclaim_r0;
    uint32_t reclaim_r1;
} radio_scm_roundtrip_result;

/*
 * Executes an isolated share ({HLOS} -> {HLOS:RW, MSS_MSA:RW}) followed by
 * mandatory reclaim ({HLOS, MSS_MSA} -> {HLOS:RW}) on a private scratch span.
 * Caller must ONLY free the target pages if radio_scm_can_free_window(out->owner_state).
 */
static inline int radio_scm_roundtrip_page(
    radio_scm_transport_fn fn, void *ctx,
    radio_scm_clean_fn clean_fn, void *clean_ctx,
    uint64_t target_pa, uint64_t target_len,
    radio_scm_assign_scratch *buf, uint64_t buf_pa,
    int (*canary_check_fn)(void *canary_ctx), void *canary_ctx,
    radio_scm_roundtrip_result *out)
{
    if (!fn || !buf || !out) return 0;
    if (!radio_scm_valid_rmtfs_span(target_pa, target_len)) return 0;
    if (!buf_pa || (buf_pa & 63ULL) != 0ULL || buf_pa > 0x100000000ULL - sizeof(*buf)) return 0;

    out->step_mask = 0u;
    out->owner_state = (uint32_t)RADIO_OWN_HLOS;
    out->share_r0 = 0u;
    out->share_r1 = 0u;
    out->reclaim_r0 = 0u;
    out->reclaim_r1 = 0u;

    /* Step 1: Forward share {HLOS} -> {HLOS:RW, MSS_MSA:RW}. */
    radio_scm_regs r;
    if (!radio_scm_plan_rmtfs_share(target_pa, target_len, &buf->region, buf->src_vms, buf->dst))
        return 0;
    buf->src_vms[1] = 0u;
    if (!radio_scm_build_mp_assign(
            buf_pa + offsetof(radio_scm_assign_scratch, region), sizeof(buf->region),
            buf_pa + offsetof(radio_scm_assign_scratch, src_vms), sizeof(uint32_t) * 1u,
            buf_pa + offsetof(radio_scm_assign_scratch, dst), sizeof(radio_scm_dest_vm_perm) * 2u,
            buf_pa + offsetof(radio_scm_assign_scratch, ext), &buf->ext, &r))
        return 0;
    if (clean_fn) clean_fn(clean_ctx, buf, sizeof(*buf));

    out->step_mask |= RADIO_SCM_RT_SHARE_CALLED;
    int rc = radio_scm_exec(fn, ctx, &r, 10000u, 8u);
    out->share_r0 = (uint32_t)r.x[0];
    out->share_r1 = (uint32_t)r.x[1];
    int share_ok = (rc == RADIO_SCM_OK && r.x[1] == 0ULL);
    enum radio_scm_owner_state st = radio_scm_after_share(RADIO_OWN_HLOS, share_ok, 0);
    out->owner_state = (uint32_t)st;
    if (!share_ok) return 1;
    out->step_mask |= RADIO_SCM_RT_SHARE_OK;

    int canary_shared = canary_check_fn ? canary_check_fn(canary_ctx) : 1;

    /* Step 2: Mandatory inverse reclaim {HLOS, MSS_MSA} -> {HLOS:RW}. */
    if (!radio_scm_plan_rmtfs_reclaim(target_pa, target_len, &buf->region, buf->src_vms, buf->dst))
        return 0;
    if (!radio_scm_build_mp_assign(
            buf_pa + offsetof(radio_scm_assign_scratch, region), sizeof(buf->region),
            buf_pa + offsetof(radio_scm_assign_scratch, src_vms), sizeof(uint32_t) * 2u,
            buf_pa + offsetof(radio_scm_assign_scratch, dst), sizeof(radio_scm_dest_vm_perm) * 1u,
            buf_pa + offsetof(radio_scm_assign_scratch, ext), &buf->ext, &r))
        return 0;
    if (clean_fn) clean_fn(clean_ctx, buf, sizeof(*buf));

    out->step_mask |= RADIO_SCM_RT_RECLAIM_CALLED;
    rc = radio_scm_exec(fn, ctx, &r, 10000u, 8u);
    out->reclaim_r0 = (uint32_t)r.x[0];
    out->reclaim_r1 = (uint32_t)r.x[1];
    int reclaim_ok = (rc == RADIO_SCM_OK && r.x[1] == 0ULL);
    st = radio_scm_after_reclaim(st, reclaim_ok);
    out->owner_state = (uint32_t)st;
    if (reclaim_ok) {
        out->step_mask |= RADIO_SCM_RT_RECLAIM_OK;
        int canary_reclaimed = canary_check_fn ? canary_check_fn(canary_ctx) : 1;
        if (canary_shared && canary_reclaimed)
            out->step_mask |= RADIO_SCM_RT_CANARY_OK;
    }
    return 1;
}

#endif

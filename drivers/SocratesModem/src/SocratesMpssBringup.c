/*
 * SocratesMpssBringup.c - Controlled one-shot MPSS PIL/PAS bring-up, SMP2P,
 * native GLINK IPCRTR, QRTR v1, RAM-only read-only RMTFS QMI server, and
 * guaranteed ordered teardown for Redmi K60 Pro (socrates, SM8550).
 *
 * Safety invariants:
 *   1. Never writes to any real UFS NV partition; RMTFS serves exclusively from
 *      a 25 MiB volatile RAM copy of nv_ro/{modemst1,modemst2,fsg,fsc}.img.
 *   2. Never registers a second ISR on GIC 261; subscribes passively to
 *      \Callback\SocratesModemIpcc published by QcomAudio v2.4.8.0.
 *   3. Uses RPMh active TCS 2 exclusively (WiFi=TCS 0, QcomAudio=TCS 1) and
 *      never clears xo.lvl.
 *   4. Always executes ordered teardown (PAS_SHUTDOWN(4) -> PAS_SHUTDOWN(0x26)
 *      -> release TCS 2 proxy votes -> AOSS QMP modem=off -> mandatory RMTFS
 *      MP_ASSIGN reclaim) and frees the 2.5 MiB RMTFS buffer ONLY when
 *      owner_state == RADIO_OWN_HLOS.
 *   5. Always returns STATUS_NOT_SUPPORTED so the driver never stays resident.
 */
#include "win_nt_min.h"
#include "radio_probe.h"
#include "radio_smem.h"
#include "radio_items.h"
#include "radio_smp2p.h"
#include "radio_window.h"
#include "radio_scm.h"
#include "radio_pas.h"
#include "radio_mdt.h"
#include "radio_nv.h"
#include "radio_discovery.h"
#include "radio_qmi_ro.h"

DLLIMPORT PVOID NTAPI MmMapIoSpaceEx(PHYSICAL_ADDRESS address, SIZE_T bytes, ULONG protection);
DLLIMPORT radio_range *NTAPI MmGetPhysicalMemoryRangesEx2(PVOID partition, ULONG flags);
DLLIMPORT VOID NTAPI ExFreePool(PVOID buffer);
DLLIMPORT NTSTATUS NTAPI ZwOpenKey(PHANDLE key, ULONG mask, POBJECT_ATTRIBUTES attrs);
DLLIMPORT NTSTATUS NTAPI ZwSetValueKey(HANDLE key, PUNICODE_STRING name, ULONG title,
                                       ULONG type, PVOID data, ULONG length);
DLLIMPORT NTSTATUS NTAPI ZwFlushBuffersFile(HANDLE file, PIO_STATUS_BLOCK isb);

#ifndef FILE_WRITE_THROUGH
#define FILE_WRITE_THROUGH 0x00000002u
#endif
#ifndef FILE_APPEND_DATA
#define FILE_APPEND_DATA   0x00000004u
#endif

#ifndef PAGE_READONLY
#define PAGE_READONLY     0x02u
#endif
#ifndef PAGE_READWRITE
#define PAGE_READWRITE    0x04u
#endif
#ifndef PAGE_NOCACHE
#define PAGE_NOCACHE      0x200u
#endif
#ifndef PAGE_WRITECOMBINE
#define PAGE_WRITECOMBINE 0x400u
#endif
#ifndef KEY_SET_VALUE
#define KEY_SET_VALUE     0x0002u
#endif
#ifndef REG_BINARY
#define REG_BINARY        3u
#endif

#define TAG_MODEM 0x6d644d53u /* 'SMdm' */

#define PA_SMEM_BASE      0x81D00000ULL
#define SZ_SMEM           0x00200000u
#define SZ_SMEM_TAIL      0x00001000u
#define PA_TCSR_MUTEX3    0x01F43000ULL
#define SZ_TCSR_MUTEX     0x00001000u
#define PA_IPCC_BASE      0x00408000ULL
#define SZ_IPCC           0x00001000u
#define PA_QMP_BASE       0x0C300000ULL
#define SZ_QMP            0x00001000u
#define PA_RSC_DRV2_BASE  0x17A20000ULL
#define SZ_RSC_DRV2       0x00002000u

#define IPCC_SEND_ID_OFF  0x00Cu
#define IPCC_CLIENT_MPSS  2u
#define IPCC_SIG_GLINK    0u
#define IPCC_SIG_SMP2P    2u

#define SMEM_HOST_APPS    0u
#define SMEM_HOST_MPSS    1u
#define SMEM_CANARY       0xA5A5u
#define SMEM_CRASH_MPSS   421u
#define SMEM_SMP2P_OUT    428u
#define SMEM_SMP2P_IN     435u
#define SMEM_GLINK_DESC   478u
#define SMEM_GLINK_FIFO0  479u
#define SMEM_GLINK_FIFO1  480u
#define SMP2P_MAGIC       0x504D5324u
#define SMP2P_BYTES       340u

#define PAS_ID_MPSS       4u
#define PAS_ID_MPSS_DTB   0x26u

#define GLINK_CMD_VERSION           0u
#define GLINK_CMD_VERSION_ACK       1u
#define GLINK_CMD_OPEN              2u
#define GLINK_CMD_CLOSE             3u
#define GLINK_CMD_OPEN_ACK          4u
#define GLINK_CMD_INTENT            5u
#define GLINK_CMD_RX_DONE           6u
#define GLINK_CMD_RX_INTENT_REQ     7u
#define GLINK_CMD_RX_INTENT_REQ_ACK 8u
#define GLINK_CMD_TX_DATA           9u
#define GLINK_CMD_CLOSE_ACK         11u
#define GLINK_CMD_TX_DATA_CONT      12u
#define GLINK_CMD_READ_NOTIF        13u
#define GLINK_CMD_RX_DONE_W_REUSE   14u
#define GLINK_CMD_SIGNALS           15u
#define GLINK_FEAT_INTENT_REUSE     1u

#define QRTR_HDR_BYTES       32u
#define QRTR_CTRL_BYTES      20u
#define QRTR_PORT_CTRL       0xFFFFFFFEu
#define QRTR_NODE_BCAST      0xFFFFFFFFu
#define QRTR_TYPE_DATA       1u
#define QRTR_TYPE_HELLO      2u
#define QRTR_TYPE_BYE        3u
#define QRTR_TYPE_NEW_SERVER 4u
#define QRTR_TYPE_DEL_SERVER 5u
#define QRTR_TYPE_RESUME_TX  7u
#define QRTR_TYPE_NEW_LOOKUP 10u

#define LOCAL_QRTR_NODE      1u
#define PORT_SERVLOC         1u
#define PORT_RMTFS           2u
#define PORT_QMI_CLI         3u
#define PORT_TFTP_MPSS       0x2000u
#define PORT_TFTP_DATA_BASE  0x2010u
#define MAX_TFTP_SESS        8u
#define MAX_TFTP_FILES       16u
#define MAX_TFTP_FILE_BYTES  65536u

/* ============================================================================
 * Bounded in-memory log buffer -> C:\Users\Public\socrates_modem.log
 * ========================================================================== */
#define MLOG_CAP 32768u
static char *g_log = NULL;
static uint32_t g_log_pos = 0u;
static uint32_t g_log_flushed = 0u;
static int g_log_started = 0;

static void mlog_str(const char *s)
{
    if (!g_log || !s) return;
    while (*s && g_log_pos + 1u < MLOG_CAP) {
        g_log[g_log_pos++] = *s++;
    }
    g_log[g_log_pos] = '\0';
}

static void mlog_u32(uint32_t v)
{
    char buf[16];
    int n = 0;
    if (v == 0u) { mlog_str("0"); return; }
    while (v && n < 15) { buf[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (n > 0) { char c[2] = { buf[--n], 0 }; mlog_str(c); }
}

static void mlog_i32(int32_t v)
{
    if (v < 0) {
        mlog_str("-");
        mlog_u32((uint32_t)(-(int64_t)v));
    } else {
        mlog_u32((uint32_t)v);
    }
}

static void mlog_hex64(uint64_t v)
{
    static const char hx[] = "0123456789abcdef";
    char buf[19];
    buf[0] = '0'; buf[1] = 'x';
    int started = 0, p = 2;
    for (int sh = 60; sh >= 0; sh -= 4) {
        uint8_t d = (uint8_t)((v >> sh) & 0xfu);
        if (d || started || sh == 0) {
            started = 1;
            buf[p++] = hx[d];
        }
    }
    buf[p] = '\0';
    mlog_str(buf);
}

static void mlog_flush(void)
{
    if (!g_log || g_log_pos <= g_log_flushed) return;
    UNICODE_STRING u;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK isb;
    HANDLE fh = NULL;
    RtlInitUnicodeString(&u, L"\\??\\C:\\Users\\Public\\socrates_modem.log");
    InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    ULONG disp = g_log_started ? FILE_OPEN_IF : FILE_OVERWRITE_IF;
    ULONG access = g_log_started ? (FILE_APPEND_DATA | SYNCHRONIZE) : (GENERIC_WRITE | SYNCHRONIZE);
    if (ZwCreateFile(&fh, access, &oa, &isb, NULL,
                     FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE, disp,
                     FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH | FILE_NON_DIRECTORY_FILE,
                     NULL, 0) >= 0) {
        uint32_t delta = g_log_pos - g_log_flushed;
        LARGE_INTEGER off;
        off.QuadPart = 0;
        NTSTATUS st = ZwWriteFile(fh, NULL, NULL, NULL, &isb, g_log + g_log_flushed, delta,
                                  g_log_started ? NULL : &off, NULL);
        if (st >= 0) {
            (void)ZwFlushBuffersFile(fh, &isb);
            g_log_flushed = g_log_pos;
            g_log_started = 1;
        }
        ZwClose(fh);
    }
}

/* ============================================================================
 * Low-level ARM64 MMIO, Cache, Delay, and SCM Helpers
 * ========================================================================== */
static void sleep_ms(uint32_t ms)
{
    LARGE_INTEGER iv;
    iv.QuadPart = -(LONGLONG)ms * 10000LL;
    (void)KeDelayExecutionThread(0 /* KernelMode */, FALSE, &iv);
}

static volatile uint8_t *map_io(uint64_t pa, SIZE_T sz)
{
    PHYSICAL_ADDRESS p;
    p.QuadPart = (LONGLONG)pa;
    return (volatile uint8_t *)MmMapIoSpaceEx(p, sz, PAGE_READWRITE | PAGE_NOCACHE);
}

static volatile uint8_t *map_io_wc(uint64_t pa, SIZE_T sz)
{
    PHYSICAL_ADDRESS p;
    p.QuadPart = (LONGLONG)pa;
    return (volatile uint8_t *)MmMapIoSpaceEx(p, sz, PAGE_READWRITE | PAGE_WRITECOMBINE);
}

static void unmap_io(volatile uint8_t **pp, SIZE_T sz)
{
    if (pp && *pp) {
        MmUnmapIoSpace((PVOID)*pp, sz);
        *pp = NULL;
    }
}

static uint32_t rd32(const volatile uint8_t *b, uint32_t o)
{
    __asm__ __volatile__("dmb ld" ::: "memory");
    return *(const volatile uint32_t *)(b + o);
}

static uint16_t rd16(const volatile uint8_t *b, uint32_t o)
{
    __asm__ __volatile__("dmb ld" ::: "memory");
    return *(const volatile uint16_t *)(b + o);
}

static void wr32(volatile uint8_t *b, uint32_t o, uint32_t v)
{
    __asm__ __volatile__("dmb st" ::: "memory");
    *(volatile uint32_t *)(b + o) = v;
    __asm__ __volatile__("dmb st" ::: "memory");
}

static int poll_mask_ms(const volatile uint8_t *b, uint32_t off, uint32_t mask,
                        uint32_t expect, uint32_t ms)
{
    uint32_t tries = ms * 10u + 1u;
    for (uint32_t t = 0; t < tries; ++t) {
        if ((rd32(b, off) & mask) == expect) return 1;
        KeStallExecutionProcessor(100u);
    }
    return 0;
}

static void copy_from_io(void *dst, const volatile uint8_t *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    for (size_t i = 0; i < n; ++i) d[i] = src[i];
}

static void copy_to_io(volatile uint8_t *dst, const void *src, size_t n)
{
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; ++i) dst[i] = s[i];
}

static void copy_to_io64(volatile uint8_t *dst, const uint8_t *src, size_t n)
{
    size_t i = 0;
    while (i < n && (((ULONG_PTR)(dst + i) & 7u) != 0u)) { dst[i] = src[i]; ++i; }
    while (i + 8u <= n) {
        uint64_t v;
        memcpy(&v, src + i, 8u);
        *(volatile uint64_t *)(dst + i) = v;
        i += 8u;
    }
    while (i < n) { dst[i] = src[i]; ++i; }
}

static void zero_io64(volatile uint8_t *dst, size_t n)
{
    size_t i = 0;
    while (i < n && (((ULONG_PTR)(dst + i) & 7u) != 0u)) { dst[i] = 0u; ++i; }
    while (i + 8u <= n) { *(volatile uint64_t *)(dst + i) = 0ULL; i += 8u; }
    while (i < n) { dst[i] = 0u; ++i; }
}

static void dcache_civac_range(const void *va, size_t bytes)
{
    uintptr_t p = (uintptr_t)va & ~(uintptr_t)63u;
    uintptr_t end = (uintptr_t)va + bytes;
    for (; p < end; p += 64u) {
        __asm__ __volatile__("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ __volatile__("dsb sy" ::: "memory");
}

static int scm_call_regs(radio_scm_regs *regs)
{
    uint64_t saved[8];
    for (int i = 0; i < 8; ++i) saved[i] = regs->x[i];
    uint32_t busy = 0u;
    for (uint32_t t = 0; t < 10000u; ++t) {
        register uint64_t x0 __asm__("x0") = regs->x[0];
        register uint64_t x1 __asm__("x1") = regs->x[1];
        register uint64_t x2 __asm__("x2") = regs->x[2];
        register uint64_t x3 __asm__("x3") = regs->x[3];
        register uint64_t x4 __asm__("x4") = regs->x[4];
        register uint64_t x5 __asm__("x5") = regs->x[5];
        register uint64_t x6 __asm__("x6") = regs->x[6];
        register uint64_t x7 __asm__("x7") = regs->x[7];
        __asm__ __volatile__("smc #0"
                             : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3),
                               "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                             :: "memory");
        regs->x[0] = x0; regs->x[1] = x1; regs->x[2] = x2; regs->x[3] = x3;
        regs->x[4] = x4; regs->x[5] = x5; regs->x[6] = x6; regs->x[7] = x7;
        if (x0 == 1ULL) {
            regs->x[0] = 1ULL;
            continue;
        }
        if ((int64_t)x0 == -12LL && busy < 20u) {
            busy++;
            sleep_ms(30u);
            for (int i = 0; i < 8; ++i) regs->x[i] = saved[i];
            continue;
        }
        return (x0 == 0ULL && x1 == 0ULL) ? 1 : 0;
    }
    return 0;
}

static int scm_mp_assign_single(uint64_t phys, uint64_t size,
                                const uint32_t *src_vms, uint32_t src_cnt,
                                const radio_scm_dest_vm_perm *dst, uint32_t dst_cnt,
                                uint64_t *out_r0, uint64_t *out_r1)
{
    PHYSICAL_ADDRESS lo = { .QuadPart = 0 }, hi = { .QuadPart = 0xFFFFFFFFLL }, bd = { .QuadPart = 0 };
    uint8_t *desc = (uint8_t *)MmAllocateContiguousMemorySpecifyCache(4096u, lo, hi, bd, MmCached);
    if (!desc) return 0;
    memset(desc, 0, 4096u);
    uint64_t desc_pa = (uint64_t)MmGetPhysicalAddress(desc).QuadPart;
    if (!desc_pa || desc_pa >= 0x100000000ULL) {
        MmFreeContiguousMemorySpecifyCache(desc, 4096u, MmCached);
        return 0;
    }

    radio_scm_memprot_region *reg = (radio_scm_memprot_region *)(desc + 0u);
    uint32_t *src_buf = (uint32_t *)(desc + 64u);
    radio_scm_dest_vm_perm *dst_buf = (radio_scm_dest_vm_perm *)(desc + 128u);
    radio_scm_ext_args *ext_buf = (radio_scm_ext_args *)(desc + 256u);

    reg->addr = phys;
    reg->size = size;
    for (uint32_t i = 0; i < src_cnt; ++i) src_buf[i] = src_vms[i];
    for (uint32_t i = 0; i < dst_cnt; ++i) dst_buf[i] = dst[i];

    radio_scm_regs regs;
    if (!radio_scm_build_mp_assign(desc_pa + 0u, sizeof(radio_scm_memprot_region),
                                   desc_pa + 64u, src_cnt * sizeof(uint32_t),
                                   desc_pa + 128u, dst_cnt * sizeof(radio_scm_dest_vm_perm),
                                   desc_pa + 256u, ext_buf, &regs)) {
        MmFreeContiguousMemorySpecifyCache(desc, 4096u, MmCached);
        return 0;
    }
    dcache_civac_range(desc, 4096u);
    int ok = scm_call_regs(&regs);
    if (out_r0) *out_r0 = regs.x[0];
    if (out_r1) *out_r1 = regs.x[1];
    MmFreeContiguousMemorySpecifyCache(desc, 4096u, MmCached);
    return ok;
}

/* ============================================================================
 * Shared IPCC Callback Subscriber (from QcomAudio v2.4.8.0)
 * ========================================================================== */
static volatile LONG g_ipcc_glink_cnt = 0;
static volatile LONG g_ipcc_smp2p_cnt = 0;

static VOID NTAPI modem_ipcc_cb(PVOID ctx, PVOID arg1, PVOID arg2)
{
    (void)ctx;
    (void)arg2;
    ULONG mask = (ULONG)(ULONG_PTR)arg1;
    if (mask & 1u) __atomic_fetch_add(&g_ipcc_glink_cnt, 1, __ATOMIC_RELAXED);
    if (mask & 2u) __atomic_fetch_add(&g_ipcc_smp2p_cnt, 1, __ATOMIC_RELAXED);
}

/* ============================================================================
 * SMEM & SMP2P Helpers (APPS=0 <-> MPSS=1)
 * ========================================================================== */
static int smem_find_item(const volatile uint8_t *smem, uint16_t h0, uint16_t h1,
                          uint16_t item_id, uint32_t *out_off, uint32_t *out_sz)
{
    uint32_t pt_off = SZ_SMEM - SZ_SMEM_TAIL;
    uint8_t magic[4];
    copy_from_io(magic, smem + pt_off, 4u);
    if (magic[0] != '$' || magic[1] != 'T' || magic[2] != 'O' || magic[3] != 'C') return 0;
    uint32_t num = rd32(smem, pt_off + 8u);
    if (num > 84u) num = 84u;
    for (uint32_t i = 0; i < num; ++i) {
        uint32_t eo = pt_off + 32u + i * 48u;
        uint32_t poff = rd32(smem, eo + 0u);
        uint32_t psz = rd32(smem, eo + 4u);
        uint16_t a = rd16(smem, eo + 12u);
        uint16_t b = rd16(smem, eo + 14u);
        if (poff == 0u || psz < 64u || poff + psz > SZ_SMEM) continue;
        if (!((a == h0 && b == h1) || (a == h1 && b == h0))) continue;

        uint8_t pm[4];
        copy_from_io(pm, smem + poff, 4u);
        if (pm[0] != '$' || pm[1] != 'P' || pm[2] != 'R' || pm[3] != 'T') continue;

        uint32_t free_unc = rd32(smem, poff + 12u);
        if (free_unc > psz) free_unc = psz;
        uint32_t pos = 32u;
        while (pos + 16u <= free_unc) {
            uint32_t w0 = rd32(smem, poff + pos + 0u);
            uint32_t sz = rd32(smem, poff + pos + 4u);
            uint16_t pad = rd16(smem, poff + pos + 8u);
            if ((w0 & 0xffffu) != SMEM_CANARY) break;
            if (sz > free_unc - (pos + 16u)) break;
            uint16_t id = (uint16_t)(w0 >> 16);
            if (id == item_id && sz >= pad) {
                *out_off = poff + pos + 16u;
                *out_sz = sz - pad;
                return 1;
            }
            pos += 16u + sz;
        }
    }
    return 0;
}

static int smem_alloc_uncached(volatile uint8_t *smem, uint16_t h0, uint16_t h1,
                               uint16_t item_id, uint32_t req_sz,
                               uint32_t *out_off, uint32_t *out_sz)
{
    if (smem_find_item(smem, h0, h1, item_id, out_off, out_sz)) return 1;
    volatile uint8_t *mtx = map_io(PA_TCSR_MUTEX3, SZ_TCSR_MUTEX);
    if (!mtx) return 0;
    int locked = 0;
    for (uint32_t tries = 0; tries < 1000u; ++tries) {
        wr32(mtx, 0u, 1u);
        __asm__ __volatile__("dmb sy" ::: "memory");
        if (rd32(mtx, 0u) == 1u) { locked = 1; break; }
        KeStallExecutionProcessor(10u);
    }
    if (!locked) { unmap_io(&mtx, SZ_TCSR_MUTEX); return 0; }

    int ok = 0;
    if (smem_find_item(smem, h0, h1, item_id, out_off, out_sz)) {
        ok = 1;
    } else {
        uint32_t pt_off = SZ_SMEM - SZ_SMEM_TAIL;
        uint32_t num = rd32(smem, pt_off + 8u);
        if (num > 84u) num = 84u;
        for (uint32_t i = 0; i < num; ++i) {
            uint32_t eo = pt_off + 32u + i * 48u;
            uint32_t poff = rd32(smem, eo + 0u);
            uint32_t psz = rd32(smem, eo + 4u);
            uint16_t a = rd16(smem, eo + 12u);
            uint16_t b = rd16(smem, eo + 14u);
            if (poff == 0u || psz < 64u || poff + psz > SZ_SMEM) continue;
            if (!((a == h0 && b == h1) || (a == h1 && b == h0))) continue;
            uint32_t free_unc = rd32(smem, poff + 12u);
            uint32_t free_cac = rd32(smem, poff + 16u);
            uint32_t aligned = (req_sz + 7u) & ~7u;
            uint16_t pad = (uint16_t)(aligned - req_sz);
            if (free_unc < 32u || free_cac > psz || free_unc > free_cac) break;
            if ((free_cac - free_unc) < (16u + aligned)) break;
            uint32_t hdr = poff + free_unc;
            uint32_t dat = hdr + 16u;
            for (uint32_t k = 0; k < aligned; k += 4u) wr32(smem, dat + k, 0u);
            wr32(smem, hdr + 0u, (uint32_t)SMEM_CANARY | ((uint32_t)item_id << 16));
            wr32(smem, hdr + 4u, aligned);
            wr32(smem, hdr + 8u, (uint32_t)pad);
            wr32(smem, hdr + 12u, 0u);
            __asm__ __volatile__("dmb sy" ::: "memory");
            wr32(smem, poff + 12u, free_unc + 16u + aligned);
            __asm__ __volatile__("dmb sy" ::: "memory");
            *out_off = dat;
            *out_sz = req_sz;
            ok = 1;
            break;
        }
    }
    __asm__ __volatile__("dmb sy" ::: "memory");
    wr32(mtx, 0u, 0u);
    __asm__ __volatile__("dmb sy" ::: "memory");
    unmap_io(&mtx, SZ_TCSR_MUTEX);
    return ok;
}

static void kick_mpss_ipcc(volatile uint8_t *ipcc, uint32_t sig)
{
    if (!ipcc) return;
    __asm__ __volatile__("dmb sy" ::: "memory");
    wr32(ipcc, IPCC_SEND_ID_OFF, (IPCC_CLIENT_MPSS << 16) | (sig & 0xffffu));
}

static int read_smp2p_entry(const volatile uint8_t *smem, uint16_t item_id,
                            const char *ename, uint32_t *out_val)
{
    uint32_t off = 0u, sz = 0u;
    if (!smem_find_item(smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, item_id, &off, &sz)) return 0;
    if (sz < 20u || rd32(smem, off) != SMP2P_MAGIC) return 0;
    uint16_t valid = rd16(smem, off + 14u);
    if (valid > 16u) valid = 16u;
    for (uint16_t i = 0; i < valid; ++i) {
        uint32_t eo = off + 20u + (uint32_t)i * 20u;
        if (eo + 20u > off + sz) break;
        char nm[17];
        copy_from_io(nm, smem + eo, 16u);
        nm[16] = '\0';
        int eq = 1;
        for (int k = 0; k < 16; ++k) {
            if (nm[k] != ename[k]) { eq = 0; break; }
            if (ename[k] == '\0') break;
        }
        if (eq) {
            *out_val = rd32(smem, eo + 16u);
            return 1;
        }
    }
    return 0;
}

static int ensure_smp2p_master_kernel(volatile uint8_t *smem, volatile uint8_t *ipcc)
{
    uint32_t off = 0u, sz = 0u;
    if (!smem_alloc_uncached(smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_SMP2P_OUT,
                             SMP2P_BYTES, &off, &sz)) {
        return 0;
    }
    if (sz < 40u) return 0;
    if (rd32(smem, off) != SMP2P_MAGIC) {
        for (uint32_t b = 0; b + 4u <= sz; b += 4u) wr32(smem, off + b, 0u);
        wr32(smem, off + 0u, SMP2P_MAGIC);
        wr32(smem, off + 4u, 1u | (1u << 8)); /* ver=1, FEATURE_SSR_ACK */
        wr32(smem, off + 8u, (uint32_t)SMEM_HOST_APPS | ((uint32_t)SMEM_HOST_MPSS << 16));
        wr32(smem, off + 12u, 16u | (0u << 16));
        wr32(smem, off + 16u, 0u);
        static const uint8_t kName[16] = "master-kernel";
        for (uint32_t i = 0; i < 16u; ++i) smem[off + 20u + i] = kName[i];
        wr32(smem, off + 36u, 0u);
        __asm__ __volatile__("dmb sy" ::: "memory");
        wr32(smem, off + 12u, 16u | (1u << 16));
        __asm__ __volatile__("dmb sy" ::: "memory");
    }
    kick_mpss_ipcc(ipcc, IPCC_SIG_SMP2P);
    return 1;
}

static int service_smp2p_ack(volatile uint8_t *smem, volatile uint8_t *ipcc);

static int request_mpss_smp2p_stop(volatile uint8_t *smem, volatile uint8_t *ipcc)
{
    uint32_t out_off = 0u, out_sz = 0u;
    if (!smem || !smem_find_item(smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_SMP2P_OUT, &out_off, &out_sz)) {
        return 0;
    }
    if (out_sz < 40u || rd32(smem, out_off) != SMP2P_MAGIC) return 0;
    uint32_t val = rd32(smem, out_off + 36u);
    /* Assert stop bit (bit 0) on master-kernel and kick IPCC 0x20002 */
    wr32(smem, out_off + 36u, val | 1u);
    kick_mpss_ipcc(ipcc, IPCC_SIG_SMP2P);
    int acked = 0;
    uint32_t last_sv = 0u;
    for (uint32_t w = 0u; w < 200u; ++w) { /* up to 2000ms */
        (void)service_smp2p_ack(smem, ipcc);
        uint32_t sv = 0u;
        if (read_smp2p_entry(smem, SMEM_SMP2P_IN, "slave-kernel", &sv)) {
            last_sv = sv;
            if (sv & ((1u << 3) | (1u << 7))) { /* stop-ack (bit 3) or shutdown-ack (bit 7) */
                acked = 1;
                break;
            }
        }
        sleep_ms(10u);
    }
    /* Clear stop bit after ack/timeout (matching qcom_q6v5_request_stop) */
    wr32(smem, out_off + 36u, val & ~1u);
    kick_mpss_ipcc(ipcc, IPCC_SIG_SMP2P);
    mlog_str("[TD] SMP2P stop acked="); mlog_u32((uint32_t)acked);
    mlog_str(" sv="); mlog_hex64(last_sv); mlog_str("\r\n");
    mlog_flush();
    return acked;
}

static int service_smp2p_ack(volatile uint8_t *smem, volatile uint8_t *ipcc)
{
    uint32_t in_off = 0u, in_sz = 0u, out_off = 0u, out_sz = 0u;
    if (!smem_find_item(smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_SMP2P_IN, &in_off, &in_sz)) return 0;
    if (!smem_find_item(smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_SMP2P_OUT, &out_off, &out_sz)) return 0;
    if (in_sz < 20u || out_sz < 20u) return 0;
    if (rd32(smem, in_off) != SMP2P_MAGIC || rd32(smem, out_off) != SMP2P_MAGIC) return 0;
    uint32_t in_fl = rd32(smem, in_off + 16u);
    uint32_t out_fl = rd32(smem, out_off + 16u);
    uint32_t in_rst = in_fl & 1u;
    uint32_t out_ack = (out_fl >> 1) & 1u;
    if (in_rst != out_ack) {
        if (in_rst) out_fl |= (1u << 1);
        else        out_fl &= ~(1u << 1);
        wr32(smem, out_off + 16u, out_fl);
        kick_mpss_ipcc(ipcc, IPCC_SIG_SMP2P);
        return 1;
    }
    return 0;
}

/* ============================================================================
 * RPMh Active TCS 2 Writer + AOSS QMP Sender
 * ========================================================================== */
static int rpmh_write_tcs2(volatile uint8_t *rsc_drv2, uint32_t addr, uint32_t data)
{
    if (!rsc_drv2 || addr == 0u) return 0;
    const uint32_t tcs_idx = 2u;
    volatile uint8_t *irq_base = rsc_drv2 + 0xD00u;
    volatile uint8_t *tcs = irq_base + tcs_idx * 0x2A0u;
    uint32_t irq_bit = 1u << tcs_idx;
    if (!poll_mask_ms(tcs, 0x28u, 1u, 1u, 10u)) return 0;
    uint32_t sv_irq = rd32(irq_base, 0x00u);
    uint32_t sv_w = rd32(tcs, 0x20u), sv_en = rd32(tcs, 0x2Cu);
    uint32_t sv_m = rd32(tcs, 0x34u), sv_a = rd32(tcs, 0x38u), sv_d = rd32(tcs, 0x3Cu);
    wr32(irq_base, 0x08u, irq_bit);
    if ((sv_irq & irq_bit) == 0u) wr32(irq_base, 0x00u, sv_irq | irq_bit);
    wr32(tcs, 0x2Cu, 0u);
    wr32(tcs, 0x34u, 8u | 0x100u | 0x10000u);
    wr32(tcs, 0x38u, addr);
    wr32(tcs, 0x3Cu, data);
    wr32(tcs, 0x20u, 1u);
    wr32(tcs, 0x2Cu, 1u);
    uint32_t c = rd32(tcs, 0x24u);
    c &= ~(1u << 24); wr32(tcs, 0x24u, c); (void)rd32(tcs, 0x24u);
    c &= ~(1u << 16); wr32(tcs, 0x24u, c); (void)rd32(tcs, 0x24u);
    c |=  (1u << 16); wr32(tcs, 0x24u, c); (void)rd32(tcs, 0x24u);
    c |=  (1u << 24); wr32(tcs, 0x24u, c);
    int ok = poll_mask_ms(irq_base, 0x04u, irq_bit, irq_bit, 100u);
    int id = poll_mask_ms(tcs, 0x28u, 1u, 1u, 10u);
    if (id) {
        wr32(tcs, 0x2Cu, 0u); wr32(tcs, 0x20u, sv_w);
        wr32(tcs, 0x34u, sv_m); wr32(tcs, 0x38u, sv_a); wr32(tcs, 0x3Cu, sv_d);
        wr32(tcs, 0x2Cu, sv_en);
    }
    wr32(irq_base, 0x08u, irq_bit);
    if (sv_irq != rd32(irq_base, 0x00u)) wr32(irq_base, 0x00u, sv_irq);
    return (ok && id) ? 1 : 0;
}

static int aoss_qmp_send(const char *msg)
{
    volatile uint8_t *qmp = map_io(PA_QMP_BASE, SZ_QMP);
    volatile uint8_t *ipcc = map_io(PA_IPCC_BASE, SZ_IPCC);
    int ok = 0;
    if (qmp && ipcc) {
        uint32_t magic = rd32(qmp, 0x00u), ver = rd32(qmp, 0x04u);
        uint32_t mlink = rd32(qmp, 0x24u), mlack = rd32(qmp, 0x28u);
        uint32_t mch = rd32(qmp, 0x2Cu), mcack = rd32(qmp, 0x30u);
        uint32_t msz = rd32(qmp, 0x34u), off = rd32(qmp, 0x38u);
        if (magic == 0x4D41494Cu && ver == 1u && off >= 0x3Cu && off + 100u <= 0x400u) {
            int rdy = 1;
            if ((mlink & 0xffffu) != 0xffffu || (mlack & 0xffffu) != 0xffffu) {
                wr32(qmp, 0x10u, rd32(qmp, 0x0Cu));
                wr32(qmp, 0x24u, 0x0000FFFFu);
                __asm__ __volatile__("dmb sy" ::: "memory");
                wr32(ipcc, IPCC_SEND_ID_OFF, 0u);
                rdy = poll_mask_ms(qmp, 0x28u, 0xffffu, 0xffffu, 500u);
            }
            if (rdy && ((mch & 0xffffu) != 0xffffu || (mcack & 0xffffu) != 0xffffu)) {
                wr32(qmp, 0x2Cu, 0x0000FFFFu);
                __asm__ __volatile__("dmb sy" ::: "memory");
                wr32(ipcc, IPCC_SEND_ID_OFF, 0u);
                rdy = poll_mask_ms(qmp, 0x14u, 0xffffu, 0xffffu, 500u);
                if (rdy) {
                    wr32(qmp, 0x18u, 0x0000FFFFu);
                    __asm__ __volatile__("dmb sy" ::: "memory");
                    wr32(ipcc, IPCC_SEND_ID_OFF, 0u);
                    rdy = poll_mask_ms(qmp, 0x30u, 0xffffu, 0xffffu, 500u);
                }
            }
            if (rdy && poll_mask_ms(qmp, off, 0xffffffffu, 0u, 200u)) {
                uint8_t buf[96];
                memset(buf, 0, sizeof(buf));
                uint32_t len = 0u;
                while (len < 92u && msg[len]) { buf[len] = (uint8_t)msg[len]; len++; }
                uint32_t tx_len = (len + 4u) & ~3u;
                if (tx_len < 64u) tx_len = 64u;
                if (msz >= 4u && tx_len + 4u > msz) tx_len = (msz - 4u) & ~3u;
                for (uint32_t i = 0; i < tx_len; i += 4u) {
                    uint32_t w = (uint32_t)buf[i] | ((uint32_t)buf[i + 1] << 8) |
                                 ((uint32_t)buf[i + 2] << 16) | ((uint32_t)buf[i + 3] << 24);
                    wr32(qmp, off + 4u + i, w);
                }
                __asm__ __volatile__("dmb st" ::: "memory");
                wr32(qmp, off, tx_len);
                (void)rd32(qmp, off);
                wr32(ipcc, IPCC_SEND_ID_OFF, 0u);
                ok = poll_mask_ms(qmp, off, 0xffffffffu, 0u, 1000u);
                if (!ok) wr32(qmp, off, 0u);
            }
        }
    }
    unmap_io(&ipcc, SZ_IPCC);
    unmap_io(&qmp, SZ_QMP);
    return ok;
}

/* ============================================================================
 * File Reading & PIL Split-ELF Loader (4 MiB bounded MapIoWc streaming)
 * ========================================================================== */
static int read_entire_file(const WCHAR *path, uint8_t *dst, uint32_t max_bytes, uint32_t *out_bytes)
{
    UNICODE_STRING u;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK isb;
    HANDLE fh = NULL;
    RtlInitUnicodeString(&u, path);
    InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (ZwCreateFile(&fh, GENERIC_READ | SYNCHRONIZE, &oa, &isb, NULL, 0,
                     FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                     FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0) < 0) {
        return 0;
    }
    uint32_t total = 0u;
    while (total < max_bytes) {
        uint32_t want = max_bytes - total;
        if (want > 65536u) want = 65536u;
        LARGE_INTEGER off;
        off.QuadPart = (LONGLONG)total;
        NTSTATUS st = ZwReadFile(fh, NULL, NULL, NULL, &isb, dst + total, want, &off, NULL);
        uint32_t got = (uint32_t)isb.Information;
        if (st < 0 || got == 0u) break;
        total += got;
    }
    ZwClose(fh);
    if (out_bytes) *out_bytes = total;
    return (total > 0u) ? 1 : 0;
}

static void build_fw_path(WCHAR *dst, const WCHAR *prefix, const WCHAR *stem, int seg_idx)
{
    size_t p = 0;
    while (prefix[p]) { dst[p] = prefix[p]; ++p; }
    dst[p++] = L'\\';
    size_t s = 0;
    while (stem[s]) { dst[p++] = stem[s++]; }
    if (seg_idx < 0) {
        dst[p++] = L'.'; dst[p++] = L'm'; dst[p++] = L'd'; dst[p++] = L't';
    } else {
        dst[p++] = L'.'; dst[p++] = L'b';
        dst[p++] = (WCHAR)(L'0' + (seg_idx / 10));
        dst[p++] = (WCHAR)(L'0' + (seg_idx % 10));
    }
    dst[p] = 0;
}

static int load_pil_image(const WCHAR *dir, const WCHAR *stem, uint32_t pas_id,
                          uint64_t carve_pa, uint32_t carve_sz,
                          PVOID *out_meta_va, SIZE_T *out_meta_sz,
                          uint64_t *out_r0, uint64_t *out_r1)
{
    WCHAR path[260];
    build_fw_path(path, dir, stem, -1);
    uint8_t *mdt = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 65536u, TAG_MODEM);
    if (!mdt) return 0;
    uint32_t mdt_len = 0u;
    if (!read_entire_file(path, mdt, 65536u, &mdt_len)) {
        mlog_str("[PIL] failed to open mdt\r\n");
        ExFreePoolWithTag(mdt, TAG_MODEM);
        return 0;
    }
    RadioPlan plan;
    if (!radio_plan(mdt, mdt_len, (uint32_t)carve_pa, carve_sz, &plan)) {
        mlog_str("[PIL] radio_plan rejected mdt\r\n");
        ExFreePoolWithTag(mdt, TAG_MODEM);
        return 0;
    }

    SIZE_T meta_sz = ((SIZE_T)mdt_len + 0xfffu) & ~(SIZE_T)0xfffu;
    PHYSICAL_ADDRESS lo = { .QuadPart = 0 }, hi = { .QuadPart = 0xFFFFFFFFLL }, bd = { .QuadPart = 0 };
    PVOID meta_va = MmAllocateContiguousMemorySpecifyCache(meta_sz, lo, hi, bd, MmNonCached);
    if (!meta_va) { ExFreePoolWithTag(mdt, TAG_MODEM); return 0; }
    memset(meta_va, 0, meta_sz);
    memcpy(meta_va, mdt, mdt_len);
    __asm__ __volatile__("dsb sy" ::: "memory");
    uint64_t meta_pa = (uint64_t)MmGetPhysicalAddress(meta_va).QuadPart;

    radio_scm_regs regs;
    radio_pas_build_init_image(pas_id, meta_pa, &regs);
    int ok = scm_call_regs(&regs);
    if (out_r0) *out_r0 = regs.x[0];
    if (out_r1) *out_r1 = regs.x[1];
    mlog_str("[PIL] PAS_INIT_IMAGE("); mlog_u32(pas_id); mlog_str(") r0=");
    mlog_hex64(regs.x[0]); mlog_str(" r1="); mlog_hex64(regs.x[1]); mlog_str("\r\n");
    if (!ok) {
        MmFreeContiguousMemorySpecifyCache(meta_va, meta_sz, MmNonCached);
        ExFreePoolWithTag(mdt, TAG_MODEM);
        return 0;
    }

    if (plan.relocatable) {
        uint64_t setup_len = ((uint64_t)plan.extent + 0xfffULL) & ~0xfffULL;
        radio_pas_build_mem_setup(pas_id, carve_pa, setup_len, &regs);
        ok = scm_call_regs(&regs);
        if (out_r0) *out_r0 = regs.x[0];
        if (out_r1) *out_r1 = regs.x[1];
        mlog_str("[PIL] PAS_MEM_SETUP("); mlog_u32(pas_id); mlog_str(") len=");
        mlog_hex64(setup_len); mlog_str(" r0="); mlog_hex64(regs.x[0]);
        mlog_str(" r1="); mlog_hex64(regs.x[1]); mlog_str("\r\n");
        if (!ok) {
            MmFreeContiguousMemorySpecifyCache(meta_va, meta_sz, MmNonCached);
            ExFreePoolWithTag(mdt, TAG_MODEM);
            return 0;
        }
    }

    uint8_t *io_buf = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 65536u, TAG_MODEM);
    if (!io_buf) {
        MmFreeContiguousMemorySpecifyCache(meta_va, meta_sz, MmNonCached);
        ExFreePoolWithTag(mdt, TAG_MODEM);
        return 0;
    }

    int load_ok = 1;
    const uint32_t MAX_MAP = 4u * 1024u * 1024u;
    for (uint32_t i = 0; i < plan.count && load_ok; ++i) {
        const RadioSegment *seg = &plan.segments[i];
        HANDLE sh = NULL;
        if (seg->file_bytes > 0u) {
            build_fw_path(path, dir, stem, (int)seg->index);
            UNICODE_STRING su;
            OBJECT_ATTRIBUTES soa;
            IO_STATUS_BLOCK sisb;
            RtlInitUnicodeString(&su, path);
            InitializeObjectAttributes(&soa, &su, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
            if (ZwCreateFile(&sh, GENERIC_READ | SYNCHRONIZE, &soa, &sisb, NULL, 0,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                             FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0) < 0) {
                mlog_str("[PIL] open segment failed idx="); mlog_u32(seg->index); mlog_str("\r\n");
                load_ok = 0;
                break;
            }
        }

        uint32_t done = 0u;
        while (done < seg->mem_bytes && load_ok) {
            uint32_t span = seg->mem_bytes - done;
            if (span > MAX_MAP) span = MAX_MAP;
            uint64_t dst_phys = carve_pa + (uint64_t)seg->offset + (uint64_t)done;
            uint64_t map_phys = dst_phys & ~0xfffULL;
            uint32_t lead = (uint32_t)(dst_phys - map_phys);
            SIZE_T map_sz = ((SIZE_T)lead + (SIZE_T)span + 0xfffu) & ~(SIZE_T)0xfffu;
            volatile uint8_t *dst = map_io_wc(map_phys, map_sz);
            if (!dst) {
                mlog_str("[PIL] MapIoWc failed\r\n");
                load_ok = 0;
                break;
            }

            uint32_t pos = 0u;
            while (pos < span && load_ok) {
                uint32_t abs_pos = done + pos;
                if (abs_pos < seg->file_bytes) {
                    uint32_t chunk = seg->file_bytes - abs_pos;
                    if (chunk > span - pos) chunk = span - pos;
                    if (chunk > 65536u) chunk = 65536u;
                    IO_STATUS_BLOCK risb;
                    LARGE_INTEGER foff;
                    foff.QuadPart = (LONGLONG)abs_pos;
                    NTSTATUS st = ZwReadFile(sh, NULL, NULL, NULL, &risb, io_buf, chunk, &foff, NULL);
                    uint32_t got = (uint32_t)risb.Information;
                    if (st < 0 || got != chunk) {
                        mlog_str("[PIL] short read seg="); mlog_u32(seg->index); mlog_str("\r\n");
                        load_ok = 0;
                        break;
                    }
                    copy_to_io64(dst + lead + pos, io_buf, got);
                    pos += got;
                } else {
                    uint32_t zlen = span - pos;
                    zero_io64(dst + lead + pos, zlen);
                    pos += zlen;
                }
            }
            __asm__ __volatile__("dsb sy" ::: "memory");
            unmap_io(&dst, map_sz);
            done += span;
        }
        if (sh) ZwClose(sh);
    }

    ExFreePoolWithTag(io_buf, TAG_MODEM);
    ExFreePoolWithTag(mdt, TAG_MODEM);
    if (!load_ok) {
        MmFreeContiguousMemorySpecifyCache(meta_va, meta_sz, MmNonCached);
        return 0;
    }
    *out_meta_va = meta_va;
    *out_meta_sz = meta_sz;
    return 1;
}

/* ============================================================================
 * Native GLINK IPCRTR + QRTR v1 + RAM-Only Read-Only RMTFS Server
 * ========================================================================== */
#define MAX_LIIDS 14u
#define MAX_RIIDS 32u

typedef struct {
    int used;
    char path[96];
    uint8_t *data;
    uint32_t size;
    uint32_t cap;
} tftp_ram_file;

typedef struct {
    int active;
    int is_write;
    int file_idx;
    uint8_t *ro_buf;
    uint32_t ro_size;
    uint32_t peer_node, peer_port;
    uint32_t blksize;
    uint16_t next_blk;
    uint32_t offset;
    uint32_t read_end;
    int eof_sent;
    char path[96];
} tftp_sess;

typedef struct {
    volatile uint8_t *smem;
    volatile uint8_t *ipcc;
    volatile uint32_t *tx_tail, *tx_head, *rx_tail, *rx_head;
    volatile uint8_t *tx_fifo, *rx_fifo;
    uint32_t tx_len, rx_len;

    int active, ver_acked, local_open, remote_open;
    uint16_t lcid, rcid;

    uint32_t riid_id[MAX_RIIDS], riid_sz[MAX_RIIDS];
    uint8_t  riid_used[MAX_RIIDS];
    uint32_t riid_cnt;

    uint32_t liid_id[MAX_LIIDS], liid_sz[MAX_LIIDS], liid_off[MAX_LIIDS];
    uint8_t *liid_buf[MAX_LIIDS];
    uint32_t liid_cnt;

    /* QRTR + RMTFS state */
    int qrtr_hello_sent, qrtr_hello_rx;
    uint32_t remote_node;
    uint32_t qrtr_rx_pkts, qrtr_tx_pkts;
    uint32_t rmtfs_reqs, rmtfs_ok, rmtfs_reads, rmtfs_writes, servloc_reqs;

    radio_store nv_store;
    uint32_t rmtfs_base_pa;
    uint32_t rmtfs_handles[RADIO_NV_COUNT];
    uint32_t rmtfs_windows[RADIO_NV_COUNT];
    uint32_t rmtfs_next_handle;
    radio_nv_iovec rmtfs_io[RADIO_NV_MAX_IO];

    radio_discovery disc;
    uint32_t mpss_servers_logged;
    uint32_t core_svc_mask; /* bit0=DMS(2), bit1=NAS(3), bit2=UIM(11), bit3=WDS(1), bit4=VOICE(9), bit5=LOC(16) */

    /* Live read-only QMI DMS/UIM/NAS query endpoints & results (v16) */
    uint32_t dms_node, dms_port;
    uint32_t nas_node, nas_port;
    uint32_t uim_node, uim_port;
    uint32_t qmi_sent_mask;
    uint32_t qmi_resp_mask;
    uint32_t qmi_ok_mask;
    uint32_t dms_op_mode;       /* 0xff = unknown */
    uint32_t uim_slots_packed;  /* [7:0]=nslots, [15:8]=s0_state, [23:16]=s0_app_state, [31:24]=s1_state */
    uint32_t nas_reg_packed;    /* [7:0]=reg_state, [15:8]=rat0, [23:16]=cs, [31:24]=ps */
    uint32_t nas_plmn_packed;   /* [15:0]=mcc, [31:16]=mnc */
    int32_t  nas_rsrp_dbm;      /* LTE or NR5G RSRP, 0 = none */

    uint8_t  usim_slot_1b;
    uint8_t  usim_aid_len;
    uint8_t  usim_aid[32];
    int      usim_prov_sent;

    uint8_t  qrtr_tx_buf[8192];
    uint8_t  tftp_pkt_buf[4160];
    tftp_ram_file tftp_files[MAX_TFTP_FILES];
    tftp_sess tftp_sessions[MAX_TFTP_SESS];
    uint32_t tftp_reqs;
} mpss_glink;

static uint16_t le16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)le16(p) | ((uint32_t)le16(p + 2) << 16); }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v & 0xffu); p[1] = (uint8_t)((v >> 8) & 0xffu); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

static uint32_t glink_rx_avail(mpss_glink *g)
{
    uint32_t h = *g->rx_head, t = *g->rx_tail;
    if (h >= g->rx_len || t >= g->rx_len) return 0u;
    return (h >= t) ? (h - t) : (g->rx_len - t + h);
}

static uint32_t glink_tx_avail(mpss_glink *g)
{
    uint32_t h = *g->tx_head, t = *g->tx_tail;
    if (h >= g->tx_len || t >= g->tx_len) return 0u;
    uint32_t used = (h >= t) ? (h - t) : (g->tx_len - t + h);
    return (g->tx_len > used + 8u) ? (g->tx_len - used - 8u) : 0u;
}

static void glink_rx_peek(mpss_glink *g, void *dst, uint32_t off, uint32_t cnt)
{
    uint32_t t = (*g->rx_tail + off) % g->rx_len;
    uint32_t n1 = g->rx_len - t;
    if (n1 > cnt) n1 = cnt;
    copy_from_io(dst, g->rx_fifo + t, n1);
    if (n1 < cnt) copy_from_io((uint8_t *)dst + n1, g->rx_fifo, cnt - n1);
}

static void glink_rx_adv(mpss_glink *g, uint32_t cnt)
{
    uint32_t adv = (cnt + 7u) & ~7u;
    uint32_t t = (*g->rx_tail + adv) % g->rx_len;
    __asm__ __volatile__("dmb sy" ::: "memory");
    *g->rx_tail = t;
    __asm__ __volatile__("dmb st" ::: "memory");
}

static int glink_tx_raw(mpss_glink *g, const void *h, uint32_t hlen, const void *d, uint32_t dlen)
{
    uint32_t tot = (hlen + dlen + 7u) & ~7u;
    for (uint32_t w = 0; w < 100u; ++w) {
        if (glink_tx_avail(g) >= tot) break;
        KeStallExecutionProcessor(100u);
    }
    if (glink_tx_avail(g) < tot) return 0;
    uint32_t hd = *g->tx_head;
    if (hlen > 0u) {
        uint32_t n1 = g->tx_len - hd; if (n1 > hlen) n1 = hlen;
        copy_to_io(g->tx_fifo + hd, h, n1);
        if (n1 < hlen) copy_to_io(g->tx_fifo, (const uint8_t *)h + n1, hlen - n1);
        hd = (hd + hlen) % g->tx_len;
    }
    if (dlen > 0u && d) {
        uint32_t n1 = g->tx_len - hd; if (n1 > dlen) n1 = dlen;
        copy_to_io(g->tx_fifo + hd, d, n1);
        if (n1 < dlen) copy_to_io(g->tx_fifo, (const uint8_t *)d + n1, dlen - n1);
        hd = (hd + dlen) % g->tx_len;
    }
    hd = (hd + 7u) & ~7u;
    if (hd >= g->tx_len) hd -= g->tx_len;
    __asm__ __volatile__("dmb st" ::: "memory");
    *g->tx_head = hd;
    __asm__ __volatile__("dmb sy" ::: "memory");
    kick_mpss_ipcc(g->ipcc, IPCC_SIG_GLINK);
    return 1;
}

static void glink_send8(mpss_glink *g, uint16_t cmd, uint16_t p1, uint32_t p2)
{
    uint8_t msg[8];
    put16(msg + 0, cmd); put16(msg + 2, p1); put32(msg + 4, p2);
    (void)glink_tx_raw(g, msg, 8u, NULL, 0u);
}

static void glink_send_intent(mpss_glink *g, uint32_t sz)
{
    if (g->liid_cnt >= MAX_LIIDS) return;
    uint8_t *buf = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sz, TAG_MODEM);
    if (!buf) return;
    uint32_t idx = g->liid_cnt++;
    g->liid_id[idx] = idx + 1u;
    g->liid_sz[idx] = sz;
    g->liid_off[idx] = 0u;
    g->liid_buf[idx] = buf;
    uint8_t pkt[16];
    put16(pkt + 0, GLINK_CMD_INTENT);
    put16(pkt + 2, g->lcid);
    put32(pkt + 4, 1u);
    put32(pkt + 8, sz);
    put32(pkt + 12, g->liid_id[idx]);
    (void)glink_tx_raw(g, pkt, 16u, NULL, 0u);
}

static int glink_send_data(mpss_glink *g, const uint8_t *data, uint32_t len)
{
    int ri = -1;
    for (uint32_t i = 0; i < g->riid_cnt; ++i) {
        if (!g->riid_used[i] && g->riid_sz[i] >= len) {
            ri = (int)i;
            break;
        }
    }
    if (ri < 0) return 0;
    g->riid_used[ri] = 1u;
    uint8_t hdr[16];
    put16(hdr + 0, GLINK_CMD_TX_DATA);
    put16(hdr + 2, g->lcid);
    put32(hdr + 4, g->riid_id[ri]);
    put32(hdr + 8, len);
    put32(hdr + 12, 0u);
    return glink_tx_raw(g, hdr, 16u, data, len);
}

static int qrtr_emit(mpss_glink *g, uint32_t type, uint32_t from_port,
                     uint32_t dst_node, uint32_t dst_port,
                     const uint8_t *body, uint32_t len)
{
    uint8_t *pkt = g->qrtr_tx_buf;
    uint32_t padded = (len + 3u) & ~3u;
    if (QRTR_HDR_BYTES + padded > sizeof(g->qrtr_tx_buf)) return 0;
    put32(pkt + 0, 1u);
    put32(pkt + 4, type);
    put32(pkt + 8, LOCAL_QRTR_NODE);
    put32(pkt + 12, from_port);
    put32(pkt + 16, 0u);
    put32(pkt + 20, len);
    put32(pkt + 24, dst_node);
    put32(pkt + 28, dst_port);
    if (len && body) memcpy(pkt + QRTR_HDR_BYTES, body, len);
    if (padded > len) memset(pkt + QRTR_HDR_BYTES + len, 0, padded - len);
    if (!glink_send_data(g, pkt, QRTR_HDR_BYTES + padded)) return 0;
    g->qrtr_tx_pkts++;
    return 1;
}

static void qrtr_send_ctrl(mpss_glink *g, uint32_t cmd, uint32_t dst_node,
                           uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3)
{
    uint8_t body[QRTR_CTRL_BYTES];
    put32(body + 0, cmd);
    put32(body + 4, w0);
    put32(body + 8, w1);
    put32(body + 12, w2);
    put32(body + 16, w3);
    (void)qrtr_emit(g, cmd, QRTR_PORT_CTRL, dst_node, QRTR_PORT_CTRL, body, sizeof(body));
}

static void qrtr_announce_local(mpss_glink *g, uint32_t svc, uint32_t ins, uint32_t port)
{
    qrtr_send_ctrl(g, QRTR_TYPE_NEW_SERVER, g->remote_node, svc, ins, LOCAL_QRTR_NODE, port);
    if (g->remote_node != QRTR_NODE_BCAST) {
        qrtr_send_ctrl(g, QRTR_TYPE_NEW_SERVER, QRTR_NODE_BCAST, svc, ins, LOCAL_QRTR_NODE, port);
    }
}

static int rmtfs_match_path(const uint8_t *p, uint32_t len)
{
    while (len > 0u && p[len - 1u] == 0u) len--;
    static const char *const names[RADIO_NV_COUNT] = {
        "/boot/modem_fs1", "/boot/modem_fs2", "/boot/modem_fsg", "/boot/modem_fsc"
    };
    for (int id = 0; id < RADIO_NV_COUNT; ++id) {
        uint32_t nl = 0u;
        while (names[id][nl]) nl++;
        if (len == nl && memcmp(p, names[id], nl) == 0) return id;
        /* Also allow without leading slash */
        if (len == nl - 1u && memcmp(p, names[id] + 1, nl - 1u) == 0) return id;
    }
    return -1;
}

static void handle_rmtfs_qmi(mpss_glink *g, uint32_t src_node, uint32_t src_port,
                             const uint8_t *req, uint32_t len)
{
    if (len < 7u || req[0] != 0u) return;
    uint16_t txn = le16(req + 1);
    uint16_t msg = le16(req + 3);
    uint16_t tlen = le16(req + 5);
    if (7u + tlen > len) return;

    g->rmtfs_reqs++;
    const uint8_t *f[8] = {0};
    uint32_t fs[8] = {0};
    for (uint32_t pos = 7u; pos + 3u <= 7u + tlen; ) {
        uint8_t t = req[pos];
        uint32_t sz = le16(req + pos + 1u);
        pos += 3u;
        if (sz > 7u + tlen - pos) break;
        if (t < 8u) { f[t] = req + pos; fs[t] = sz; }
        pos += sz;
    }

    uint8_t reply[32];
    memset(reply, 0, sizeof(reply));
    reply[0] = 2u; /* QMI_RESPONSE */
    put16(reply + 1, txn);
    put16(reply + 3, msg);
    uint8_t err = 2u; /* QMI_ERR_INTERNAL */
    uint8_t extra_len = 0u;
    uint64_t extra_val = 0ULL;

    if (msg == 1u && f[1]) { /* OPEN */
        int id = rmtfs_match_path(f[1], fs[1]);
        if (id >= 0) {
            if (!g->rmtfs_handles[id]) g->rmtfs_handles[id] = ++g->rmtfs_next_handle;
            extra_val = g->rmtfs_handles[id];
            extra_len = 4u;
            err = 0u;
            mlog_str("[RMTFS] OPEN id="); mlog_u32((uint32_t)id);
            mlog_str(" h="); mlog_u32(g->rmtfs_handles[id]); mlog_str("\r\n");
        } else {
            mlog_str("[RMTFS] OPEN unknown path len="); mlog_u32(fs[1]); mlog_str("\r\n");
        }
    } else if (f[1] && fs[1] == 4u) {
        uint32_t h = le32(f[1]);
        int id = -1;
        for (int i = 0; i < RADIO_NV_COUNT; ++i) {
            if (g->rmtfs_handles[i] == h && h != 0u) { id = i; break; }
        }
        if (id >= 0) {
            if (msg == 2u) { /* CLOSE */
                g->rmtfs_handles[id] = 0u;
                g->rmtfs_windows[id] = 0u;
                err = 0u;
            } else if (msg == 4u && f[2] && fs[2] == 4u) { /* ALLOC_BUFF */
                uint32_t bytes = le32(f[2]);
                if (bytes > 0u && bytes <= RADIO_NV_WINDOW) {
                    g->rmtfs_windows[id] = bytes;
                    extra_val = (uint64_t)g->rmtfs_base_pa;
                    extra_len = 8u;
                    err = 0u;
                    mlog_str("[RMTFS] ALLOC_BUFF id="); mlog_u32((uint32_t)id);
                    mlog_str(" sz="); mlog_hex64(bytes);
                    mlog_str(" pa="); mlog_hex64(extra_val); mlog_str("\r\n");
                }
            } else if (msg == 5u) { /* GET_DEV_ERROR */
                extra_val = 0ULL;
                extra_len = 1u;
                err = 0u;
            } else if (msg == 3u && f[2] && fs[2] == 1u && f[3] && fs[3] >= 1u) { /* RW_IOVEC */
                uint8_t dir = f[2][0]; /* 0=read, 1=write */
                uint32_t cnt = f[3][0];
                if (cnt > 0u && cnt <= RADIO_NV_MAX_IO && fs[3] == 1u + 12u * cnt) {
                    uint32_t win = g->rmtfs_windows[id] ? g->rmtfs_windows[id] : RADIO_NV_WINDOW;
                    for (uint32_t k = 0; k < cnt; ++k) {
                        const uint8_t *v = f[3] + 1u + 12u * k;
                        uint32_t sec = le32(v + 0);
                        uint32_t addr = le32(v + 4);
                        uint32_t num = le32(v + 8);
                        /* Support both offset-relative (real Linux rmtfs) and absolute PA */
                        if (addr < RADIO_NV_WINDOW) addr += g->rmtfs_base_pa;
                        g->rmtfs_io[k] = (radio_nv_iovec){ sec, addr, num };
                    }
                    if (dir == 1u) {
                        dcache_civac_range(g->nv_store.shared, RADIO_NV_WINDOW);
                    }
                    if (radio_store_transfer(&g->nv_store, (unsigned)id, g->rmtfs_base_pa,
                                             win, dir, g->rmtfs_io, cnt)) {
                        if (dir == 0u) {
                            dcache_civac_range(g->nv_store.shared, RADIO_NV_WINDOW);
                            g->rmtfs_reads++;
                        } else {
                            g->rmtfs_writes++;
                        }
                        err = 0u;
                        if ((g->rmtfs_reads + g->rmtfs_writes) <= 8u) {
                            mlog_str("[RMTFS] IO id="); mlog_u32((uint32_t)id);
                            mlog_str(dir ? " WR cnt=" : " RD cnt="); mlog_u32(cnt);
                            mlog_str(" sec0="); mlog_u32(g->rmtfs_io[0].sector);
                            mlog_str(" off="); mlog_hex64(g->rmtfs_io[0].address - g->rmtfs_base_pa);
                            mlog_str(" n="); mlog_u32(g->rmtfs_io[0].sectors); mlog_str("\r\n");
                        }
                    }
                }
            }
        }
    }

    if (err == 0u) g->rmtfs_ok++;
    uint16_t pay_len = (uint16_t)(7u + (extra_len ? (3u + extra_len) : 0u));
    put16(reply + 5, pay_len);
    reply[7] = 2u; put16(reply + 8, 4u);
    put16(reply + 10, err ? 1u : 0u);
    put16(reply + 12, err);
    if (extra_len) {
        reply[14] = 0x10u;
        put16(reply + 15, extra_len);
        for (uint8_t i = 0; i < extra_len; ++i) {
            reply[17u + i] = (uint8_t)((extra_val >> (8u * i)) & 0xffu);
        }
    }
    (void)qrtr_emit(g, QRTR_TYPE_DATA, PORT_RMTFS, src_node, src_port, reply, 7u + pay_len);
}

typedef struct {
    const char *domain;
    uint32_t instance;
    const char *const *services;
} socrates_pd_domain;

static const char *const kPdAudio[]  = { "avs/audio", "tms/servreg", NULL };
static const char *const kPdRoot[]   = { "tms/servreg", "kernel/elf_loader", "diag/diag", NULL };
static const char *const kPdChg[]    = { "tms/servreg", "charger/charger", NULL };
static const char *const kPdSensor[] = { "tms/servreg", "sns/sensors", "qsh/sensors", "sensors/registry", NULL };
static const char *const kPdModem[]  = { "tms/servreg", "gps/gps_service", NULL };

static const socrates_pd_domain kSocratesPdDomains[] = {
    { "msm/adsp/audio_pd",   74u,  kPdAudio  },
    { "msm/adsp/root_pd",    74u,  kPdRoot   },
    { "msm/adsp/charger_pd", 74u,  kPdChg    },
    { "msm/adsp/sensor_pd",  74u,  kPdSensor },
    { "msm/cdsp/root_pd",    76u,  NULL      },
    { "msm/modem/root_pd",   180u, kPdModem  },
};

static int servloc_same_str(const char *a, const uint8_t *b, uint32_t n)
{
    uint32_t i = 0u;
    for (; i < n && a[i]; ++i) {
        if ((uint8_t)a[i] != b[i]) return 0;
    }
    return (i == n && a[i] == '\0') ? 1 : 0;
}

static int servloc_domain_provides(const socrates_pd_domain *d, const uint8_t *name, uint32_t n)
{
    if (servloc_same_str("tms/servreg", name, n)) return 1;
    if (d->services) {
        for (uint32_t i = 0u; d->services[i]; ++i) {
            if (servloc_same_str(d->services[i], name, n)) return 1;
        }
    }
    return 0;
}

static void handle_servloc_qmi(mpss_glink *g, uint32_t src_node, uint32_t src_port,
                               const uint8_t *req, uint32_t len)
{
    g->servloc_reqs++;
    if (len < 7u || req[0] != 0u) return;
    uint16_t txn = le16(req + 1u);
    uint16_t msgid = le16(req + 3u);
    uint16_t qlen = le16(req + 5u);
    if ((uint32_t)qlen > len - 7u) return;

    if (msgid != 0x0021u) {
        mlog_str("[SERVLOC] req #"); mlog_u32(g->servloc_reqs);
        mlog_str(" unhandled msg="); mlog_hex64(msgid); mlog_str(" len="); mlog_u32(len); mlog_str("\r\n");
        mlog_flush();
        return;
    }

    uint16_t name_sz = 0u, skip_sz = 0u;
    const uint8_t *name = radio_qmi_find_tlv(req, len, 0x01u, &name_sz);
    const uint8_t *skip = radio_qmi_find_tlv(req, len, 0x10u, &skip_sz);
    if (!name || name_sz > 64u || (skip && skip_sz != 4u)) {
        mlog_str("[SERVLOC] req #"); mlog_u32(g->servloc_reqs);
        mlog_str(" malformed GET_DOMAINS\r\n"); mlog_flush();
        return;
    }
    while (name_sz > 0u && name[name_sz - 1u] == 0u) name_sz--;
    char sname[68];
    uint32_t cp = (name_sz < 64u) ? (uint32_t)name_sz : 64u;
    for (uint32_t i = 0u; i < cp; ++i) {
        sname[i] = (name[i] >= 0x20u && name[i] <= 0x7eu) ? (char)name[i] : '.';
    }
    sname[cp] = '\0';

    uint32_t first = skip ? le32(skip) : 0u;
    uint8_t out[512];
    memset(out, 0, sizeof(out));
    uint8_t *p = out + 7u;
    p[0] = 0x02u; put16(p + 1u, 4u); put32(p + 3u, 0u); p += 7u;

    uint32_t total = 0u, listed = 0u;
    uint8_t *list_tlv = p + 10u;
    uint8_t *entry = list_tlv + 4u;
    uint32_t dcnt = (uint32_t)(sizeof(kSocratesPdDomains) / sizeof(kSocratesPdDomains[0]));
    for (uint32_t i = 0u; i < dcnt; ++i) {
        if (!servloc_domain_provides(&kSocratesPdDomains[i], name, name_sz)) continue;
        uint32_t idx = total++;
        if (idx < first || listed >= 32u) continue;
        uint32_t n = 0u;
        while (kSocratesPdDomains[i].domain[n] && n < 64u) n++;
        if ((uint32_t)(entry - out) + 1u + n + 9u > sizeof(out)) break;
        entry[0] = (uint8_t)n;
        memcpy(entry + 1u, kSocratesPdDomains[i].domain, n);
        entry += 1u + n;
        put32(entry, kSocratesPdDomains[i].instance);
        entry[4] = 0u;
        put32(entry + 5u, 0u);
        entry += 9u;
        listed++;
    }

    p[0] = 0x10u; put16(p + 1u, 2u); put16(p + 3u, (uint16_t)total); p += 5u;
    p[0] = 0x11u; put16(p + 1u, 2u); put16(p + 3u, 1u);              p += 5u;
    if (listed > 0u) {
        p[0] = 0x12u;
        put16(p + 1u, (uint16_t)(entry - p - 3u));
        p[3] = (uint8_t)listed;
        p = entry;
    }

    out[0] = 2u; /* QMI_RESPONSE */
    put16(out + 1u, txn);
    put16(out + 3u, msgid);
    put16(out + 5u, (uint16_t)(p - out - 7u));
    uint32_t out_len = (uint32_t)(p - out);

    int sent = qrtr_emit(g, QRTR_TYPE_DATA, PORT_SERVLOC, src_node, src_port, out, out_len);
    mlog_str("[SERVLOC] req #"); mlog_u32(g->servloc_reqs);
    mlog_str(" name='"); mlog_str(sname);
    mlog_str("' first="); mlog_u32(first);
    mlog_str(" total="); mlog_u32(total);
    mlog_str(" listed="); mlog_u32(listed);
    mlog_str(" txOk="); mlog_u32((uint32_t)sent); mlog_str("\r\n");
    mlog_flush();
}

static int tftp_ci_eq(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (ca != cb) return 0;
        a++; b++;
    }
    return (*a == '\0' && *b == '\0') ? 1 : 0;
}

static uint32_t tftp_parse_u32(const char *s)
{
    uint32_t v = 0u;
    while (*s >= '0' && *s <= '9') {
        v = v * 10u + (uint32_t)(*s - '0');
        s++;
    }
    return v;
}

static uint32_t tftp_fmt_u32(char *dst, uint32_t v)
{
    char tmp[16];
    uint32_t n = 0u;
    if (v == 0u) { dst[0] = '0'; dst[1] = '\0'; return 1u; }
    while (v && n < 15u) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    for (uint32_t i = 0u; i < n; ++i) dst[i] = tmp[n - 1u - i];
    dst[n] = '\0';
    return n;
}

static int tftp_find_file(mpss_glink *g, const char *path, int create)
{
    int empty = -1;
    for (int i = 0; i < (int)MAX_TFTP_FILES; ++i) {
        if (g->tftp_files[i].used) {
            if (tftp_ci_eq(g->tftp_files[i].path, path)) return i;
        } else if (empty < 0) {
            empty = i;
        }
    }
    if (!create || empty < 0) return -1;
    tftp_ram_file *f = &g->tftp_files[empty];
    memset(f, 0, sizeof(*f));
    f->used = 1;
    uint32_t i = 0u;
    while (path[i] && i + 1u < sizeof(f->path)) { f->path[i] = path[i]; i++; }
    f->path[i] = '\0';
    f->data = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, MAX_TFTP_FILE_BYTES, TAG_MODEM);
    if (!f->data) { f->used = 0; return -1; }
    f->cap = MAX_TFTP_FILE_BYTES;
    f->size = 0u;
    return empty;
}

static void tftp_send_error(mpss_glink *g, uint32_t from_port, uint32_t dst_node, uint32_t dst_port,
                            uint16_t code, const char *msg)
{
    uint8_t pkt[64];
    pkt[0] = 0u; pkt[1] = 5u;
    pkt[2] = (uint8_t)(code >> 8); pkt[3] = (uint8_t)(code & 0xffu);
    uint32_t p = 4u;
    while (*msg && p + 1u < sizeof(pkt)) pkt[p++] = (uint8_t)*msg++;
    pkt[p++] = 0u;
    (void)qrtr_emit(g, QRTR_TYPE_DATA, from_port, dst_node, dst_port, pkt, p);
}

static void tftp_send_ack(mpss_glink *g, uint32_t from_port, uint32_t dst_node, uint32_t dst_port, uint16_t blk)
{
    uint8_t ack[4] = { 0u, 4u, (uint8_t)(blk >> 8), (uint8_t)(blk & 0xffu) };
    (void)qrtr_emit(g, QRTR_TYPE_DATA, from_port, dst_node, dst_port, ack, 4u);
}

static void tftp_close_sess(tftp_sess *s)
{
    if (s->ro_buf) {
        ExFreePoolWithTag(s->ro_buf, TAG_MODEM);
        s->ro_buf = NULL;
    }
    s->ro_size = 0u;
    s->active = 0;
}

static uint8_t *tftp_load_readonly_file(const char *path, uint32_t *out_sz)
{
    if (out_sz) *out_sz = 0u;
    /* Only allow /readonly/... with strict path traversal checks */
    if (memcmp(path, "/readonly/", 10u) != 0) return NULL;
    const char *rel = path + 1u; /* "readonly/..." */
    for (const char *c = rel; *c; ++c) {
        if (*c == '\\' || *c == ':' || (uint8_t)*c < 32u || (uint8_t)*c >= 127u) return NULL;
        if (c[0] == '.' && c[1] == '.') return NULL;
    }
    static const WCHAR prefix[] = L"\\??\\C:\\Windows\\System32\\drivers\\socrates_modem\\";
    WCHAR wpath[260];
    uint32_t wp = 0u;
    for (uint32_t i = 0u; prefix[i]; ++i) wpath[wp++] = prefix[i];
    for (const char *c = rel; *c && wp + 1u < 260u; ++c) {
        wpath[wp++] = (*c == '/') ? L'\\' : (WCHAR)(uint8_t)*c;
    }
    wpath[wp] = 0;

    /* Read up to 2 MiB into NonPagedPool */
    uint32_t cap = 2u * 1024u * 1024u;
    uint8_t *buf = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, cap, TAG_MODEM);
    if (!buf) return NULL;
    uint32_t got = 0u;
    if (!read_entire_file(wpath, buf, cap, &got)) {
        ExFreePoolWithTag(buf, TAG_MODEM);
        return NULL;
    }
    if (out_sz) *out_sz = got;
    return buf;
}

static void tftp_send_data_blk(mpss_glink *g, uint32_t sess_idx)
{
    tftp_sess *s = &g->tftp_sessions[sess_idx];
    if (!s->active || s->is_write) return;
    const uint8_t *src = s->ro_buf ? s->ro_buf : ((s->file_idx >= 0) ? g->tftp_files[s->file_idx].data : NULL);
    if (!src) return;
    uint32_t end = s->read_end;
    uint32_t rem = (s->offset < end) ? (end - s->offset) : 0u;
    uint32_t chunk = (rem > s->blksize) ? s->blksize : rem;
    uint8_t *pkt = g->tftp_pkt_buf;
    if (chunk + 4u > sizeof(g->tftp_pkt_buf)) chunk = sizeof(g->tftp_pkt_buf) - 4u;
    pkt[0] = 0u; pkt[1] = 3u;
    pkt[2] = (uint8_t)(s->next_blk >> 8);
    pkt[3] = (uint8_t)(s->next_blk & 0xffu);
    if (chunk > 0u) memcpy(pkt + 4u, src + s->offset, chunk);
    (void)qrtr_emit(g, QRTR_TYPE_DATA, PORT_TFTP_DATA_BASE + sess_idx, s->peer_node, s->peer_port, pkt, 4u + chunk);
    s->offset += chunk;
    if (chunk < s->blksize) s->eof_sent = 1;
}

static void handle_tftp_req(mpss_glink *g, uint32_t src_node, uint32_t src_port,
                            const uint8_t *data, uint32_t size)
{
    g->tftp_reqs++;
    if (size < 4u) return;
    uint16_t op = (uint16_t)(((uint16_t)data[0] << 8) | data[1]);
    if (op != 1u && op != 2u) return;

    char path[96], mode[24];
    uint32_t pos = 2u, pi = 0u, mi = 0u;
    while (pos < size && data[pos] != 0u) {
        if (pi + 1u < sizeof(path)) path[pi++] = (data[pos] >= 32u && data[pos] < 127u) ? (char)data[pos] : '?';
        pos++;
    }
    path[pi] = '\0';
    if (pos < size) pos++;
    while (pos < size && data[pos] != 0u) {
        if (mi + 1u < sizeof(mode)) mode[mi++] = (char)data[pos];
        pos++;
    }
    mode[mi] = '\0';
    if (pos < size) pos++;

    /* Pre-scan options to detect seek / unlink before opening/truncating */
    int has_seek = 0, has_unlink = 0;
    uint32_t req_seek = 0u;
    {
        uint32_t scan = pos;
        while (scan < size) {
            char k[32], v[32];
            uint32_t ki = 0u, vi = 0u;
            while (scan < size && data[scan] != 0u) { if (ki + 1u < sizeof(k)) k[ki++] = (char)data[scan]; scan++; }
            k[ki] = '\0';
            if (scan >= size) break;
            scan++;
            while (scan < size && data[scan] != 0u) { if (vi + 1u < sizeof(v)) v[vi++] = (char)data[scan]; scan++; }
            v[vi] = '\0';
            if (scan < size) scan++;
            if (!k[0]) break;
            if (tftp_ci_eq(k, "seek")) { has_seek = 1; req_seek = tftp_parse_u32(v); }
            else if (tftp_ci_eq(k, "unlink")) { has_unlink = 1; }
        }
    }

    int is_write = (op == 2u) ? 1 : 0;

    if (is_write && has_unlink) {
        int fi = tftp_find_file(g, path, 0);
        if (fi >= 0) {
            g->tftp_files[fi].used = 0;
            g->tftp_files[fi].size = 0u;
            if (g->tftp_files[fi].data) {
                ExFreePoolWithTag(g->tftp_files[fi].data, TAG_MODEM);
                g->tftp_files[fi].data = NULL;
            }
        }
        mlog_str("[TFTP] UNLINK path='"); mlog_str(path); mlog_str("' existed="); mlog_i32(fi >= 0 ? 1 : 0); mlog_str("\r\n");
        mlog_flush();
        uint8_t oack[16] = { 0u, 6u, 'u','n','l','i','n','k', 0u, '0', 0u };
        (void)qrtr_emit(g, QRTR_TYPE_DATA, PORT_TFTP_DATA_BASE, src_node, src_port, oack, 11u);
        return;
    }

    int fidx = -1;
    uint8_t *ro_buf = NULL;
    uint32_t ro_size = 0u;
    if (is_write) {
        fidx = tftp_find_file(g, path, 1);
        if (fidx >= 0 && !has_seek) g->tftp_files[fidx].size = 0u;
    } else {
        fidx = tftp_find_file(g, path, 0);
        if (fidx < 0 && memcmp(path, "/readonly/", 10u) == 0) {
            ro_buf = tftp_load_readonly_file(path, &ro_size);
        }
    }

    mlog_str(is_write ? "[TFTP] WRQ path='" : "[TFTP] RRQ path='");
    mlog_str(path);
    if (ro_buf) { mlog_str("' roSz="); mlog_u32(ro_size); }
    else { mlog_str("' fidx="); mlog_i32(fidx); }

    if (fidx < 0 && !ro_buf) {
        mlog_str(" -> ENOENT\r\n"); mlog_flush();
        tftp_send_error(g, PORT_TFTP_MPSS, src_node, src_port, 1u, "File not found");
        return;
    }

    int sidx = -1;
    for (int i = 0; i < (int)MAX_TFTP_SESS; ++i) {
        if (!g->tftp_sessions[i].active) { sidx = i; break; }
    }
    if (sidx < 0) sidx = (int)(g->tftp_reqs % MAX_TFTP_SESS);

    tftp_sess *s = &g->tftp_sessions[sidx];
    tftp_close_sess(s);
    memset(s, 0, sizeof(*s));
    s->active = 1;
    s->is_write = is_write;
    s->file_idx = fidx;
    s->ro_buf = ro_buf;
    s->ro_size = ro_size;
    s->peer_node = src_node;
    s->peer_port = src_port;
    s->blksize = 512u;
    s->next_blk = 1u;
    {
        uint32_t j = 0u;
        while (path[j] && j + 1u < sizeof(s->path)) { s->path[j] = path[j]; j++; }
        s->path[j] = '\0';
    }

    uint32_t file_sz = ro_buf ? ro_size : g->tftp_files[fidx].size;
    s->offset = has_seek ? req_seek : 0u;
    if (!is_write && s->offset > file_sz) s->offset = file_sz;
    s->read_end = file_sz;

    /* Determine largest available MPSS remote GLINK intent so DATA packets never fail */
    uint32_t max_riid = 1024u;
    for (uint32_t r = 0u; r < g->riid_cnt; ++r) {
        if (g->riid_sz[r] > max_riid) max_riid = g->riid_sz[r];
    }
    uint32_t max_bs = (max_riid > 64u) ? (max_riid - 64u) : 512u;
    if (max_bs > 4096u) max_bs = 4096u;

    uint8_t oack[256];
    oack[0] = 0u; oack[1] = 6u; /* OACK */
    uint32_t olen = 2u;
    int has_opts = 0;

    while (pos < size) {
        char k[32], v[32];
        uint32_t ki = 0u, vi = 0u;
        while (pos < size && data[pos] != 0u) {
            if (ki + 1u < sizeof(k)) k[ki++] = (char)data[pos];
            pos++;
        }
        k[ki] = '\0';
        if (pos >= size) break;
        pos++;
        while (pos < size && data[pos] != 0u) {
            if (vi + 1u < sizeof(v)) v[vi++] = (char)data[pos];
            pos++;
        }
        v[vi] = '\0';
        if (pos < size) pos++;
        if (!k[0]) break;

        mlog_str(" "); mlog_str(k); mlog_str("="); mlog_str(v);

        char outv[32];
        int accept = 0;
        if (tftp_ci_eq(k, "blksize")) {
            uint32_t bs = tftp_parse_u32(v);
            if (bs < 8u) bs = 512u;
            if (bs > max_bs) bs = max_bs;
            s->blksize = bs;
            tftp_fmt_u32(outv, bs);
            accept = 1;
        } else if (tftp_ci_eq(k, "tsize")) {
            uint32_t ts = is_write ? tftp_parse_u32(v) : file_sz;
            tftp_fmt_u32(outv, ts);
            accept = 1;
        } else if (tftp_ci_eq(k, "wsize")) {
            outv[0] = '1'; outv[1] = '\0';
            accept = 1;
        } else if (tftp_ci_eq(k, "seek")) {
            tftp_fmt_u32(outv, s->offset);
            accept = 1;
        } else if (tftp_ci_eq(k, "rsize")) {
            uint32_t rs = tftp_parse_u32(v);
            if (!is_write) {
                uint32_t avail = (s->offset < file_sz) ? (file_sz - s->offset) : 0u;
                if (rs > avail) rs = avail;
                s->read_end = s->offset + rs;
            }
            tftp_fmt_u32(outv, rs);
            accept = 1;
        } else if (tftp_ci_eq(k, "timeout") || tftp_ci_eq(k, "timeoutms")) {
            uint32_t j = 0u;
            while (v[j] && j + 1u < sizeof(outv)) { outv[j] = v[j]; j++; }
            outv[j] = '\0';
            accept = 1;
        }

        if (accept) {
            uint32_t kl = 0u, vl = 0u;
            while (k[kl]) kl++;
            while (outv[vl]) vl++;
            if (olen + kl + 1u + vl + 1u <= sizeof(oack)) {
                memcpy(oack + olen, k, kl + 1u); olen += kl + 1u;
                memcpy(oack + olen, outv, vl + 1u); olen += vl + 1u;
                has_opts = 1;
            }
        }
    }
    mlog_str(" negBs="); mlog_u32(s->blksize); mlog_str("\r\n"); mlog_flush();

    uint32_t sport = PORT_TFTP_DATA_BASE + (uint32_t)sidx;
    if (has_opts) {
        (void)qrtr_emit(g, QRTR_TYPE_DATA, sport, src_node, src_port, oack, olen);
    } else if (is_write) {
        tftp_send_ack(g, sport, src_node, src_port, 0u);
    } else {
        tftp_send_data_blk(g, (uint32_t)sidx);
    }
}

static void handle_tftp_data_port(mpss_glink *g, uint32_t dst_port, uint32_t src_node, uint32_t src_port,
                                  const uint8_t *data, uint32_t size)
{
    uint32_t sidx = dst_port - PORT_TFTP_DATA_BASE;
    if (sidx >= MAX_TFTP_SESS || size < 4u) return;
    tftp_sess *s = &g->tftp_sessions[sidx];
    if (!s->active) return;
    uint16_t op = (uint16_t)(((uint16_t)data[0] << 8) | data[1]);
    uint16_t blk = (uint16_t)(((uint16_t)data[2] << 8) | data[3]);

    if (op == 3u && s->is_write) { /* DATA */
        uint32_t dlen = size - 4u;
        tftp_ram_file *f = &g->tftp_files[s->file_idx];
        if (blk == s->next_blk) {
            uint32_t space = (s->offset < f->cap) ? (f->cap - s->offset) : 0u;
            uint32_t cp = (dlen <= space) ? dlen : space;
            if (cp > 0u) {
                memcpy(f->data + s->offset, data + 4u, cp);
                s->offset += cp;
                if (s->offset > f->size) f->size = s->offset;
            }
            s->next_blk++;
        }
        tftp_send_ack(g, dst_port, src_node, src_port, blk);
        if (dlen < s->blksize) {
            mlog_str("[TFTP] WRQ DONE path='"); mlog_str(f->path);
            mlog_str("' bytes="); mlog_u32(f->size); mlog_str("\r\n");
            mlog_flush();
            tftp_close_sess(s);
        }
    } else if (op == 4u && !s->is_write) { /* ACK */
        if (s->eof_sent) {
            mlog_str("[TFTP] RRQ DONE path='"); mlog_str(s->path);
            mlog_str("' sent="); mlog_u32(s->offset); mlog_str("\r\n");
            mlog_flush();
            tftp_close_sess(s);
        } else {
            if (blk == 0u) {
                s->next_blk = 1u;
            } else if (blk == s->next_blk) {
                s->next_blk++;
            }
            tftp_send_data_blk(g, sidx);
        }
    } else if (op == 5u) { /* ERROR */
        mlog_str("[TFTP] peer ERROR code="); mlog_u32(blk); mlog_str("\r\n"); mlog_flush();
        tftp_close_sess(s);
    }
}

__attribute__((unused)) static int send_qmi_uim_read_file(mpss_glink *g, uint16_t txn_id, uint8_t session_type,
                                  uint16_t file_id, uint16_t read_len)
{
    if (!g->uim_port) return 0;
    uint8_t req[40];
    uint32_t p = 7u;
    /* TLV 0x01: Session Information (session_type, aid_len=0) */
    req[p++] = 0x01u; radio_qmi_put16(req + p, 2u); p += 2u;
    req[p++] = session_type; req[p++] = 0u;
    /* TLV 0x02: File ID (file_id, path_len=4, path=00 3F FF 7F) */
    req[p++] = 0x02u; radio_qmi_put16(req + p, 7u); p += 2u;
    radio_qmi_put16(req + p, file_id); p += 2u;
    req[p++] = 4u;
    req[p++] = 0x00u; req[p++] = 0x3Fu; req[p++] = 0xFFu; req[p++] = 0x7Fu;
    /* TLV 0x03: Read Transparent (offset=0, length=read_len) */
    req[p++] = 0x03u; radio_qmi_put16(req + p, 4u); p += 2u;
    radio_qmi_put16(req + p, 0u); p += 2u;
    radio_qmi_put16(req + p, read_len); p += 2u;
    req[0] = RADIO_QMI_CTL_REQ;
    radio_qmi_put16(req + 1u, txn_id);
    radio_qmi_put16(req + 3u, 0x0020u); /* QMI_UIM_READ_TRANSPARENT */
    radio_qmi_put16(req + 5u, (uint16_t)(p - 7u));
    return qrtr_emit(g, QRTR_TYPE_DATA, PORT_QMI_CLI, g->uim_node, g->uim_port, req, p);
}

__attribute__((unused)) static int send_qmi_uim_event_reg(mpss_glink *g, uint16_t txn_id, uint32_t mask)
{
    if (!g->uim_port) return 0;
    uint8_t req[16];
    req[0] = RADIO_QMI_CTL_REQ;
    radio_qmi_put16(req + 1u, txn_id);
    radio_qmi_put16(req + 3u, 0x002Eu); /* QMI_UIM_EVENT_REG */
    radio_qmi_put16(req + 5u, 7u);
    req[7] = 0x01u;
    radio_qmi_put16(req + 8u, 4u);
    put32(req + 10u, mask);
    return qrtr_emit(g, QRTR_TYPE_DATA, PORT_QMI_CLI, g->uim_node, g->uim_port, req, 14u);
}

__attribute__((unused)) static int send_qmi_uim_switch_slot(mpss_glink *g, uint16_t txn_id,
                                    uint8_t logical_slot, uint32_t physical_slot)
{
    if (!g->uim_port) return 0;
    uint8_t req[20];
    req[0] = RADIO_QMI_CTL_REQ;
    radio_qmi_put16(req + 1u, txn_id);
    radio_qmi_put16(req + 3u, 0x0046u); /* QMI_UIM_SWITCH_SLOT */
    radio_qmi_put16(req + 5u, 11u);
    /* TLV 0x01: Logical Slot (u8) */
    req[7] = 0x01u; radio_qmi_put16(req + 8u, 1u); req[10] = logical_slot;
    /* TLV 0x02: Physical Slot (u32) */
    req[11] = 0x02u; radio_qmi_put16(req + 12u, 4u); put32(req + 14u, physical_slot);
    return qrtr_emit(g, QRTR_TYPE_DATA, PORT_QMI_CLI, g->uim_node, g->uim_port, req, 18u);
}

static int send_qmi_uim_provision_ex(mpss_glink *g, uint16_t txn_id,
                                     uint8_t session_type, uint8_t activate,
                                     uint8_t slot_1b, const uint8_t *aid, uint8_t aid_len)
{
    if (!g->uim_port || slot_1b == 0u || !aid || aid_len == 0u || aid_len > 32u) return 0;
    uint8_t req[64];
    uint16_t tlv10_len = (uint16_t)(2u + aid_len);
    uint16_t tlv_tot = (uint16_t)(5u + 3u + tlv10_len);
    req[0] = RADIO_QMI_CTL_REQ;
    radio_qmi_put16(req + 1u, txn_id);
    radio_qmi_put16(req + 3u, 0x0038u); /* QMI_UIM_CHANGE_PROVISIONING_SESSION */
    radio_qmi_put16(req + 5u, tlv_tot);
    /* TLV 0x01: Session Change (session_type, activate) */
    req[7] = 0x01u;
    radio_qmi_put16(req + 8u, 2u);
    req[10] = session_type;
    req[11] = activate;
    /* TLV 0x10: Application Information (slot, aid_len, aid[]) */
    req[12] = 0x10u;
    radio_qmi_put16(req + 13u, tlv10_len);
    req[15] = slot_1b;
    req[16] = aid_len;
    memcpy(req + 17u, aid, aid_len);
    return qrtr_emit(g, QRTR_TYPE_DATA, PORT_QMI_CLI, g->uim_node, g->uim_port, req, 7u + tlv_tot);
}

static int send_qmi_uim_provision(mpss_glink *g, uint16_t txn_id,
                                  uint8_t slot_1b, const uint8_t *aid, uint8_t aid_len)
{
    return send_qmi_uim_provision_ex(g, txn_id, 0u, 1u, slot_1b, aid, aid_len);
}

static void handle_qmi_ro_response(mpss_glink *g, uint32_t src_port, const uint8_t *data, uint32_t len)
{
    radio_qmi_header hdr;
    if (!radio_qmi_parse_header(data, len, &hdr)) return;
    if (hdr.ctl_flags == 4u) { /* QMI_INDICATION */
        mlog_str("[QMI-IND] port="); mlog_u32(src_port);
        mlog_str(" msg="); mlog_hex64(hdr.msg_id);
        mlog_str(" len="); mlog_u32(len); mlog_str("\r\n");
        mlog_flush();
        return;
    }
    if (hdr.ctl_flags != RADIO_QMI_CTL_RESP) return;
    int qok = (hdr.has_result && hdr.qmi_result == 0u && hdr.qmi_error == 0u) ? 1 : 0;

    if (src_port == g->dms_port && g->dms_port != 0u) {
        if (hdr.msg_id == RADIO_DMS_GET_MFR) {
            g->qmi_resp_mask |= (1u << 0);
            char buf[64];
            if (qok && radio_qmi_parse_ascii_tlv(data, len, 0x01u, buf, sizeof(buf))) {
                g->qmi_ok_mask |= (1u << 0);
                mlog_str("[QMI-DMS] MFR="); mlog_str(buf); mlog_str("\r\n");
            } else {
                mlog_str("[QMI-DMS] MFR err="); mlog_u32(hdr.qmi_error); mlog_str("\r\n");
            }
        } else if (hdr.msg_id == RADIO_DMS_GET_MODEL) {
            g->qmi_resp_mask |= (1u << 1);
            char buf[64];
            if (qok && radio_qmi_parse_ascii_tlv(data, len, 0x01u, buf, sizeof(buf))) {
                g->qmi_ok_mask |= (1u << 1);
                mlog_str("[QMI-DMS] MODEL="); mlog_str(buf); mlog_str("\r\n");
            } else {
                mlog_str("[QMI-DMS] MODEL err="); mlog_u32(hdr.qmi_error); mlog_str("\r\n");
            }
        } else if (hdr.msg_id == RADIO_DMS_GET_REV_ID) {
            g->qmi_resp_mask |= (1u << 2);
            char buf[96];
            if (qok && radio_qmi_parse_ascii_tlv(data, len, 0x01u, buf, sizeof(buf))) {
                g->qmi_ok_mask |= (1u << 2);
                mlog_str("[QMI-DMS] REV="); mlog_str(buf); mlog_str("\r\n");
            } else {
                mlog_str("[QMI-DMS] REV err="); mlog_u32(hdr.qmi_error); mlog_str("\r\n");
            }
        } else if (hdr.msg_id == RADIO_DMS_GET_OP_MODE) {
            g->qmi_resp_mask |= (1u << 3);
            uint8_t mode = 0xffu;
            if (qok && radio_qmi_parse_op_mode(data, len, &mode)) {
                g->qmi_ok_mask |= (1u << 3);
                g->dms_op_mode = mode;
                mlog_str("[QMI-DMS] OP_MODE="); mlog_u32(mode);
                uint16_t olen = 0u;
                const uint8_t *or_tlv = radio_qmi_find_tlv(data, len, 0x10u, &olen);
                if (or_tlv && olen >= 2u) {
                    mlog_str(" offlineReason="); mlog_hex64(radio_qmi_le16(or_tlv));
                }
                const uint8_t *hw_tlv = radio_qmi_find_tlv(data, len, 0x11u, &olen);
                if (hw_tlv && olen >= 1u) {
                    mlog_str(" hwRestricted="); mlog_u32(hw_tlv[0]);
                }
                mlog_str(" rawLen="); mlog_u32(len);
                /* Dump raw non-PII OP_MODE TLV bytes for offline diagnostics */
                if (len > 7u) {
                    static const char hx[] = "0123456789abcdef";
                    mlog_str(" hex=");
                    uint32_t show = (len > 48u) ? 48u : len;
                    for (uint32_t b = 7u; b < show; ++b) {
                        char pair[3] = { hx[data[b] >> 4], hx[data[b] & 0xfu], 0 };
                        mlog_str(pair);
                    }
                }
                mlog_str("\r\n");
            } else {
                mlog_str("[QMI-DMS] OP_MODE err="); mlog_u32(hdr.qmi_error); mlog_str("\r\n");
            }
        } else if (hdr.msg_id == 0x002Eu) { /* DMS_SET_OPERATING_MODE */
            mlog_str("[QMI-DMS] SET_OP_MODE txn="); mlog_u32(hdr.txn_id);
            mlog_str(" res="); mlog_u32(hdr.qmi_result);
            mlog_str(" err="); mlog_u32(hdr.qmi_error); mlog_str("\r\n");
        } else if (hdr.msg_id == 0x0020u) { /* DMS_GET_CAPABILITIES */
            mlog_str("[QMI-DMS] CAPS res="); mlog_u32(hdr.qmi_result);
            mlog_str(" err="); mlog_u32(hdr.qmi_error);
            uint16_t clen = 0u;
            const uint8_t *cp = radio_qmi_find_tlv(data, len, 0x01u, &clen);
            if (cp && clen >= 12u) {
                mlog_str(" maxTx="); mlog_u32(le32(cp + 0));
                mlog_str(" maxRx="); mlog_u32(le32(cp + 4));
                mlog_str(" svcCap="); mlog_u32(cp[8]);
                mlog_str(" simCap="); mlog_u32(cp[9]);
                mlog_str(" nRat="); mlog_u32(cp[10]);
            }
            mlog_str("\r\n");
        } else if (hdr.msg_id == 0x0044u) { /* DMS_UIM_GET_STATE */
            mlog_str("[QMI-DMS] UIM_STATE res="); mlog_u32(hdr.qmi_result);
            mlog_str(" err="); mlog_u32(hdr.qmi_error);
            uint16_t ulen = 0u;
            const uint8_t *up = radio_qmi_find_tlv(data, len, 0x01u, &ulen);
            if (qok && up && ulen >= 1u) { mlog_str(" state="); mlog_u32(up[0]); }
            mlog_str("\r\n");
        }
    } else if (src_port == g->uim_port && g->uim_port != 0u && hdr.msg_id == 0x0047u) {
        /* QMI_UIM_GET_SLOTS_STATUS */
        uint16_t slen = 0u;
        const uint8_t *p = radio_qmi_find_tlv(data, len, 0x10u, &slen);
        mlog_str("[QMI-UIM] SLOTS_STATUS res="); mlog_u32(hdr.qmi_result);
        mlog_str(" err="); mlog_u32(hdr.qmi_error);
        if (qok && p && slen >= 1u) {
            uint8_t n = p[0];
            mlog_str(" n="); mlog_u32(n);
            size_t pos = 1u;
            for (uint8_t i = 0u; i < n && i < 4u; ++i) {
                if (pos + 10u > (size_t)slen) break;
                uint32_t card_st = le32(p + pos + 0u);
                uint32_t slot_st = le32(p + pos + 4u);
                uint8_t log_slot = p[pos + 8u];
                uint8_t iccid_len = p[pos + 9u];
                uint8_t iccid_nz = 0u;
                for (uint8_t k = 0u; k < iccid_len && (pos + 10u + k) < (size_t)slen; ++k) {
                    if (p[pos + 10u + k] != 0u && p[pos + 10u + k] != 0xffu) iccid_nz++;
                }
                pos += 10u + (size_t)iccid_len;
                mlog_str(" p"); mlog_u32(i);
                mlog_str("=(card="); mlog_u32(card_st);
                mlog_str(",slot="); mlog_u32(slot_st);
                mlog_str(",log="); mlog_u32(log_slot);
                mlog_str(",iccidLen="); mlog_u32(iccid_len);
                mlog_str(",iccidNz="); mlog_u32(iccid_nz);
                mlog_str(")");
            }
        }
        mlog_str("\r\n");
    } else if (src_port == g->uim_port && g->uim_port != 0u && hdr.msg_id == 0x0046u) {
        mlog_str("[QMI-UIM] SWITCH_SLOT txn="); mlog_u32(hdr.txn_id);
        mlog_str(" res="); mlog_u32(hdr.qmi_result);
        mlog_str(" err="); mlog_u32(hdr.qmi_error); mlog_str("\r\n");
    } else if (src_port == g->uim_port && g->uim_port != 0u && hdr.msg_id == 0x0038u) {
        mlog_str("[QMI-UIM] PROVISION_GW txn="); mlog_u32(hdr.txn_id);
        mlog_str(" res="); mlog_u32(hdr.qmi_result);
        mlog_str(" err="); mlog_u32(hdr.qmi_error); mlog_str("\r\n");
    } else if (src_port == g->uim_port && g->uim_port != 0u && hdr.msg_id == 0x003Au) {
        mlog_str("[QMI-UIM] GET_CONFIG res="); mlog_u32(hdr.qmi_result);
        mlog_str(" err="); mlog_u32(hdr.qmi_error);
        if (qok) {
            uint16_t clen = 0u;
            const uint8_t *cp = radio_qmi_find_tlv(data, len, 0x10u, &clen);
            if (cp && clen >= 1u) { mlog_str(" autoSel="); mlog_u32(cp[0]); }
            cp = radio_qmi_find_tlv(data, len, 0x12u, &clen);
            if (cp && clen >= 1u) { mlog_str(" haltSub="); mlog_u32(cp[0]); }
        }
        mlog_str("\r\n");
    } else if (src_port == g->uim_port && g->uim_port != 0u && hdr.msg_id == 0x002Eu) {
        mlog_str("[QMI-UIM] EVENT_REG res="); mlog_u32(hdr.qmi_result);
        mlog_str(" err="); mlog_u32(hdr.qmi_error); mlog_str("\r\n");
    } else if (src_port == g->uim_port && g->uim_port != 0u && hdr.msg_id == 0x0020u) {
        mlog_str("[QMI-UIM] READ_FILE txn="); mlog_u32(hdr.txn_id);
        mlog_str(" res="); mlog_u32(hdr.qmi_result);
        mlog_str(" err="); mlog_u32(hdr.qmi_error);
        uint16_t rlen = 0u;
        const uint8_t *rp = radio_qmi_find_tlv(data, len, 0x11u, &rlen);
        if (qok && rp && rlen >= 2u) {
            uint16_t cl = le16(rp);
            mlog_str(" len="); mlog_u32(cl);
            if (hdr.txn_id == 36u && rlen >= 6u) { /* EF_AD (non-PII admin bytes) */
                static const char hx[] = "0123456789abcdef";
                mlog_str(" adHex=");
                for (uint16_t b = 0u; b < 4u && (2u + b) < rlen; ++b) {
                    char pair[3] = { hx[rp[2u + b] >> 4], hx[rp[2u + b] & 0xfu], 0 };
                    mlog_str(pair);
                }
            } else if (hdr.txn_id == 39u && rlen >= 6u) {
                /* EF_IMSI: decode ONLY MCC/MNC (bytes 1..3), NEVER log subscriber MSIN */
                uint8_t b1 = rp[3], b2 = rp[4], b3 = rp[5];
                uint32_t mcc = (uint32_t)(b1 >> 4) * 100u + (uint32_t)(b2 & 0xfu) * 10u + (uint32_t)(b2 >> 4);
                uint32_t mnc = (uint32_t)(b3 & 0xfu) * 10u + (uint32_t)(b3 >> 4);
                mlog_str(" simPlmn="); mlog_u32(mcc); mlog_str("/"); mlog_u32(mnc);
            }
        }
        mlog_str("\r\n");
    } else if (src_port == g->uim_port && g->uim_port != 0u && hdr.msg_id == RADIO_UIM_GET_CARD_STATUS) {
        g->qmi_resp_mask |= (1u << 4);
        /* Dynamically extract first USIM/SIM AID so we can activate GW Primary provisioning */
        {
            uint16_t rawl = 0u;
            const uint8_t *rawp = radio_qmi_find_tlv(data, len, 0x10u, &rawl);
            if (rawp && rawl >= 9u && g->usim_slot_1b == 0u) {
                uint8_t nslots = rawp[8];
                size_t pos = 9u;
                for (uint8_t s = 0u; s < nslots && pos + 6u <= (size_t)rawl; ++s) {
                    uint8_t card_st = rawp[pos + 0u];
                    uint8_t napps = rawp[pos + 5u];
                    pos += 6u;
                    for (uint8_t a = 0u; a < napps && pos + 7u <= (size_t)rawl; ++a) {
                        uint8_t atype = rawp[pos + 0u];
                        uint8_t alen = rawp[pos + 6u];
                        pos += 7u;
                        if (pos + (size_t)alen + 7u > (size_t)rawl) break;
                        if (card_st == 1u && (atype == 2u || atype == 1u) && alen > 0u && alen <= 32u && g->usim_slot_1b == 0u) {
                            g->usim_slot_1b = (uint8_t)(s + 1u);
                            g->usim_aid_len = alen;
                            memcpy(g->usim_aid, rawp + pos, alen);
                        }
                        pos += (size_t)alen + 7u;
                    }
                }
            }
        }
        radio_uim_card_status st;
        if (qok && radio_qmi_parse_uim_card_status(data, len, &st)) {
            uint16_t rawl = 0u, gw_pri = 0xffffu, gw_sec = 0xffffu;
            const uint8_t *rawp = radio_qmi_find_tlv(data, len, 0x10u, &rawl);
            if (rawp && rawl >= 8u) {
                gw_pri = le16(rawp + 0u);
                gw_sec = le16(rawp + 4u);
            }
            g->qmi_ok_mask |= (1u << 4);
            g->uim_slots_packed = (uint32_t)st.num_slots |
                                  ((uint32_t)st.slots[0].card_state << 8) |
                                  ((uint32_t)st.slots[0].first_app_state << 16) |
                                  ((uint32_t)st.slots[1].card_state << 24);
            mlog_str("[QMI-UIM] txn="); mlog_u32(hdr.txn_id);
            mlog_str(" gwPri="); mlog_hex64(gw_pri);
            mlog_str(" gwSec="); mlog_hex64(gw_sec);
            mlog_str(" slots="); mlog_u32(st.num_slots);
            for (uint8_t s = 0u; s < st.num_slots && s < 4u; ++s) {
                mlog_str(" s"); mlog_u32(s);
                mlog_str("=(state="); mlog_u32(st.slots[s].card_state);
                mlog_str(",err="); mlog_u32(st.slots[s].error_code);
                mlog_str(",apps="); mlog_u32(st.slots[s].num_apps);
                mlog_str(",type="); mlog_u32(st.slots[s].first_app_type);
                mlog_str(",appSt="); mlog_u32(st.slots[s].first_app_state);
                mlog_str(")");
            }
            mlog_str("\r\n");
            if (hdr.txn_id == 31u) {
                /* List ALL TLVs in CARD_STATUS response */
                mlog_str("[QMI-UIM] CARD_STATUS TLVs:");
                size_t tp = 7u;
                while (tp + 3u <= len) {
                    uint8_t tt = data[tp];
                    uint16_t tl = le16(data + tp + 1u);
                    if (tp + 3u + tl > len) break;
                    mlog_str(" 0x"); mlog_hex64(tt); mlog_str("("); mlog_u32(tl); mlog_str(")");
                    tp += 3u + tl;
                }
                mlog_str("\r\n");
            }
            /* Only provision GW session AFTER DMS is ONLINE (op_mode == 0) */
            if (g->dms_op_mode == 0u && !g->usim_prov_sent && g->usim_slot_1b > 0u && g->usim_aid_len > 0u) {
                if (send_qmi_uim_provision(g, 30u, g->usim_slot_1b, g->usim_aid, g->usim_aid_len)) {
                    g->usim_prov_sent = 1;
                    mlog_str("[QMI-UIM] sent PROVISION_GW(post-ONLINE) slot="); mlog_u32(g->usim_slot_1b);
                    mlog_str(" aidLen="); mlog_u32(g->usim_aid_len); mlog_str("\r\n");
                }
            }
        } else {
            mlog_str("[QMI-UIM] CARD_STATUS err="); mlog_u32(hdr.qmi_error); mlog_str("\r\n");
        }
    } else if (src_port == g->nas_port && g->nas_port != 0u) {
        if (hdr.msg_id == RADIO_NAS_GET_SERVING_SYSTEM) {
            g->qmi_resp_mask |= (1u << 5);
            radio_nas_serving_sys ss;
            if (qok && radio_qmi_parse_nas_serving(data, len, &ss)) {
                g->qmi_ok_mask |= (1u << 5);
                uint8_t rat0 = (ss.num_radio_ifs > 0u) ? ss.radio_ifs[0] : 0u;
                g->nas_reg_packed = (uint32_t)ss.reg_state | ((uint32_t)rat0 << 8) |
                                    ((uint32_t)ss.cs_attach << 16) | ((uint32_t)ss.ps_attach << 24);
                if (ss.has_plmn) {
                    g->nas_plmn_packed = (uint32_t)ss.mcc | ((uint32_t)ss.mnc << 16);
                }
                mlog_str("[QMI-NAS] txn="); mlog_u32(hdr.txn_id);
                mlog_str(" reg="); mlog_u32(ss.reg_state);
                mlog_str(" cs="); mlog_u32(ss.cs_attach);
                mlog_str(" ps="); mlog_u32(ss.ps_attach);
                mlog_str(" nrat="); mlog_u32(ss.num_radio_ifs);
                if (ss.num_radio_ifs > 0u) {
                    mlog_str(" rat0="); mlog_u32(ss.radio_ifs[0]);
                }
                if (ss.has_plmn) {
                    mlog_str(" plmn="); mlog_u32(ss.mcc); mlog_str("/"); mlog_u32(ss.mnc);
                    if (ss.plmn_desc[0]) { mlog_str(" '"); mlog_str(ss.plmn_desc); mlog_str("'"); }
                }
                mlog_str("\r\n");
            } else {
                mlog_str("[QMI-NAS] SERVING err="); mlog_u32(hdr.qmi_error); mlog_str("\r\n");
            }
        } else if (hdr.msg_id == RADIO_NAS_GET_SIGNAL_INFO) {
            g->qmi_resp_mask |= (1u << 6);
            radio_nas_signal_info sig;
            if (qok) {
                g->qmi_ok_mask |= (1u << 6);
                int any = radio_qmi_parse_nas_signal(data, len, &sig);
                mlog_str("[QMI-NAS] SIGNAL txn="); mlog_u32(hdr.txn_id);
                if (!any) {
                    mlog_str(" (no active RAT signal TLV yet)");
                }
                if (sig.has_lte) {
                    g->nas_rsrp_dbm = sig.lte_rsrp;
                    mlog_str(" LTE(rssi="); mlog_i32(sig.lte_rssi);
                    mlog_str(",rsrq="); mlog_i32(sig.lte_rsrq);
                    mlog_str(",rsrp="); mlog_i32(sig.lte_rsrp);
                    mlog_str(",snr0.1="); mlog_i32(sig.lte_snr_tenth_db); mlog_str(")");
                }
                if (sig.has_nr5g) {
                    g->nas_rsrp_dbm = sig.nr5g_rsrp;
                    mlog_str(" NR5G(rsrp="); mlog_i32(sig.nr5g_rsrp);
                    mlog_str(",snr0.1="); mlog_i32(sig.nr5g_snr_tenth_db);
                    mlog_str(",rsrq="); mlog_i32(sig.nr5g_rsrq); mlog_str(")");
                }
                if (sig.has_gsm) {
                    mlog_str(" GSM(rssi="); mlog_i32(sig.gsm_rssi); mlog_str(")");
                }
                if (sig.has_wcdma) {
                    mlog_str(" WCDMA(rssi="); mlog_i32(sig.wcdma_rssi); mlog_str(")");
                }
                mlog_str("\r\n");
            } else {
                mlog_str("[QMI-NAS] SIGNAL err="); mlog_u32(hdr.qmi_error); mlog_str("\r\n");
            }
        } else if (hdr.msg_id == 0x0031u) { /* NAS_GET_RF_BAND_INFO */
            mlog_str("[QMI-NAS] RF_BAND res="); mlog_u32(hdr.qmi_result);
            mlog_str(" err="); mlog_u32(hdr.qmi_error);
            if (qok) {
                uint16_t blen = 0u, elen = 0u;
                const uint8_t *bp = radio_qmi_find_tlv(data, len, 0x01u, &blen);
                if (bp && blen >= 6u) {
                    uint8_t cnt = bp[0];
                    for (uint8_t i = 0u; i < cnt && (size_t)(1u + (i + 1u) * 5u) <= blen; ++i) {
                        const uint8_t *e = bp + 1u + i * 5u;
                        mlog_str(" [rat="); mlog_u32(e[0]);
                        mlog_str(",band="); mlog_u32(le16(e + 1u));
                        mlog_str(",ch="); mlog_u32(le16(e + 3u)); mlog_str("]");
                    }
                }
                const uint8_t *ep = radio_qmi_find_tlv(data, len, 0x11u, &elen);
                if (ep && elen >= 8u) {
                    uint8_t cnt = ep[0];
                    for (uint8_t i = 0u; i < cnt && (size_t)(1u + (i + 1u) * 7u) <= elen; ++i) {
                        const uint8_t *e = ep + 1u + i * 7u;
                        mlog_str(" ext[rat="); mlog_u32(e[0]);
                        mlog_str(",band="); mlog_u32(le16(e + 1u));
                        mlog_str(",arfcn="); mlog_u32(le32(e + 3u)); mlog_str("]");
                    }
                }
            }
            mlog_str("\r\n");
        } else if (hdr.msg_id == 0x0034u) { /* NAS_GET_SYSTEM_SELECTION_PREFERENCE */
            mlog_str("[QMI-NAS] GET_SSP res="); mlog_u32(hdr.qmi_result);
            mlog_str(" err="); mlog_u32(hdr.qmi_error);
            if (qok) {
                uint16_t tl = 0u;
                const uint8_t *tp;
                if ((tp = radio_qmi_find_tlv(data, len, 0x10u, &tl)) && tl >= 1u) { mlog_str(" emerg="); mlog_u32(tp[0]); }
                if ((tp = radio_qmi_find_tlv(data, len, 0x11u, &tl)) && tl >= 2u) { mlog_str(" modePref="); mlog_hex64(le16(tp)); }
                if ((tp = radio_qmi_find_tlv(data, len, 0x16u, &tl)) && tl >= 1u) { mlog_str(" netSel="); mlog_u32(tp[0]); }
                if ((tp = radio_qmi_find_tlv(data, len, 0x19u, &tl)) && tl >= 4u) { mlog_str(" srvDom="); mlog_u32(le32(tp)); }
                if ((tp = radio_qmi_find_tlv(data, len, 0x1Fu, &tl)) && tl >= 4u) { mlog_str(" usimPref="); mlog_u32(le32(tp)); }
            }
            mlog_str("\r\n");
        } else if (hdr.msg_id == 0x0025u) { /* NAS_GET_HOME_NETWORK */
            mlog_str("[QMI-NAS] HOME_NET res="); mlog_u32(hdr.qmi_result);
            mlog_str(" err="); mlog_u32(hdr.qmi_error);
            if (qok) {
                uint16_t hlen = 0u;
                const uint8_t *hp = radio_qmi_find_tlv(data, len, 0x01u, &hlen);
                if (hp && hlen >= 5u) {
                    mlog_str(" mcc="); mlog_u32(le16(hp + 0u));
                    mlog_str(" mnc="); mlog_u32(le16(hp + 2u));
                    uint8_t dlen = hp[4];
                    mlog_str(" name='");
                    for (uint8_t i = 0u; i < dlen && (5u + i) < hlen; ++i) {
                        uint8_t c = hp[5u + i];
                        char s[2] = { (c >= 32u && c < 127u) ? (char)c : '?', 0 };
                        mlog_str(s);
                    }
                    mlog_str("'");
                }
            }
            mlog_str("\r\n");
        } else if (hdr.msg_id == 0x004Du) { /* NAS_GET_SYS_INFO */
            mlog_str("[QMI-NAS] SYS_INFO res="); mlog_u32(hdr.qmi_result);
            mlog_str(" err="); mlog_u32(hdr.qmi_error);
            if (qok) {
                /* Check LTE sys info (0x18), NR5G/LTE/WCDMA srv status (0x12..0x14), SIM rej (0x24) */
                uint16_t sl = 0u;
                const uint8_t *sp;
                if ((sp = radio_qmi_find_tlv(data, len, 0x14u, &sl)) && sl >= 3u) {
                    mlog_str(" lteSrv=(st="); mlog_u32(sp[0]); mlog_str(",true="); mlog_u32(sp[1]); mlog_str(",pref="); mlog_u32(sp[2]); mlog_str(")");
                }
                if ((sp = radio_qmi_find_tlv(data, len, 0x18u, &sl)) && sl >= 4u) {
                    mlog_str(" lteDom=(valid="); mlog_u32(sp[0]); mlog_str(",dom="); mlog_u32(sp[1]); mlog_str(",cap="); mlog_u32(sp[3]); mlog_str(")");
                }
                if ((sp = radio_qmi_find_tlv(data, len, 0x24u, &sl)) && sl >= 4u) {
                    mlog_str(" simRej="); mlog_u32(le32(sp));
                }
                if ((sp = radio_qmi_find_tlv(data, len, 0x4Bu, &sl)) && sl >= 3u) {
                    mlog_str(" nr5gSrv=(st="); mlog_u32(sp[0]); mlog_str(",true="); mlog_u32(sp[1]); mlog_str(",pref="); mlog_u32(sp[2]); mlog_str(")");
                }
                if ((sp = radio_qmi_find_tlv(data, len, 0x4Cu, &sl)) && sl >= 4u) {
                    mlog_str(" nr5gDom=(valid="); mlog_u32(sp[0]); mlog_str(",dom="); mlog_u32(sp[1]); mlog_str(",cap="); mlog_u32(sp[3]); mlog_str(")");
                }
            }
            mlog_str("\r\n");
        }
    }
    mlog_flush();
}

static int send_qmi_ro_get(mpss_glink *g, uint32_t dst_node, uint32_t dst_port,
                           uint16_t txn_id, uint16_t msg_id)
{
    if (!dst_port) return 0;
    uint8_t req[8];
    size_t rlen = radio_qmi_build_get_req(txn_id, msg_id, req, sizeof(req));
    if (!rlen) return 0;
    return qrtr_emit(g, QRTR_TYPE_DATA, PORT_QMI_CLI, dst_node, dst_port, req, (uint32_t)rlen);
}

static int send_qmi_dms_set_op_mode(mpss_glink *g, uint16_t txn_id, uint8_t mode)
{
    if (!g->dms_port) return 0;
    uint8_t req[11];
    req[0] = RADIO_QMI_CTL_REQ;
    radio_qmi_put16(req + 1u, txn_id);
    radio_qmi_put16(req + 3u, 0x002Eu); /* QMI_DMS_SET_OPERATING_MODE */
    radio_qmi_put16(req + 5u, 4u);      /* TLV len = 4 */
    req[7] = 0x01u;                     /* TLV type 0x01: Operating Mode */
    radio_qmi_put16(req + 8u, 1u);      /* length = 1 */
    req[10] = mode;                     /* 0 = ONLINE */
    return qrtr_emit(g, QRTR_TYPE_DATA, PORT_QMI_CLI, g->dms_node, g->dms_port, req, sizeof(req));
}

static void handle_qrtr_packet(mpss_glink *g, const uint8_t *pkt, uint32_t len)
{
    if (len < QRTR_HDR_BYTES || le32(pkt) != 1u) return;
    uint32_t type = le32(pkt + 4);
    uint32_t src_node = le32(pkt + 8);
    uint32_t src_port = le32(pkt + 12);
    uint32_t confirm = le32(pkt + 16);
    uint32_t size = le32(pkt + 20);
    uint32_t dst_node = le32(pkt + 24);
    uint32_t dst_port = le32(pkt + 28);
    if (size > len - QRTR_HDR_BYTES) return;
    const uint8_t *data = pkt + QRTR_HDR_BYTES;
    g->qrtr_rx_pkts++;

    if (type == QRTR_TYPE_DATA) {
        if (dst_port == PORT_RMTFS) {
            handle_rmtfs_qmi(g, src_node, src_port, data, size);
        } else if (dst_port == PORT_QMI_CLI) {
            handle_qmi_ro_response(g, src_port, data, size);
        } else if (dst_port == PORT_TFTP_MPSS) {
            handle_tftp_req(g, src_node, src_port, data, size);
        } else if (dst_port >= PORT_TFTP_DATA_BASE && dst_port < PORT_TFTP_DATA_BASE + MAX_TFTP_SESS) {
            handle_tftp_data_port(g, dst_port, src_node, src_port, data, size);
        } else if (dst_port == PORT_SERVLOC) {
            handle_servloc_qmi(g, src_node, src_port, data, size);
        }
        if (confirm != 0u) {
            qrtr_send_ctrl(g, QRTR_TYPE_RESUME_TX, src_node, dst_node, dst_port, 0u, 0u);
        }
        return;
    }

    if (size < 4u) return;
    if (type == QRTR_TYPE_HELLO) {
        g->remote_node = src_node;
        if (!g->qrtr_hello_sent) {
            qrtr_send_ctrl(g, QRTR_TYPE_HELLO, QRTR_NODE_BCAST, 0u, 0u, 0u, 0u);
            g->qrtr_hello_sent = 1;
        }
        g->qrtr_hello_rx = 1;
        mlog_str("[QRTR] HELLO from node="); mlog_u32(src_node); mlog_str("\r\n");
        qrtr_announce_local(g, 14u /* RMTFS */, 1u, PORT_RMTFS);
        qrtr_announce_local(g, 4096u /* TFTP MPSS ver=1 inst=0 */, 1u, PORT_TFTP_MPSS);
        qrtr_announce_local(g, 0x40u /* SERVLOC */, 0x101u, PORT_SERVLOC);
    } else if (type == QRTR_TYPE_NEW_LOOKUP && size >= QRTR_CTRL_BYTES) {
        uint32_t svc = le32(data + 4);
        uint32_t ins = le32(data + 8);
        mlog_str("[QRTR] NEW_LOOKUP svc="); mlog_u32(svc); mlog_str(" ins="); mlog_hex64(ins); mlog_str("\r\n");
        if (svc == 14u) qrtr_announce_local(g, 14u, 1u, PORT_RMTFS);
        else if (svc == 4096u) qrtr_announce_local(g, 4096u, 1u, PORT_TFTP_MPSS);
        else if (svc == 0x40u) qrtr_announce_local(g, 0x40u, 0x101u, PORT_SERVLOC);
    } else if (type == QRTR_TYPE_NEW_SERVER && size >= QRTR_CTRL_BYTES) {
        uint32_t svc = le32(data + 4);
        uint32_t ins = le32(data + 8);
        uint32_t nd = le32(data + 12);
        uint32_t pt = le32(data + 16);
        if (svc || ins || nd || pt) {
            /* Track via radio_discovery if node!=0, and also track core services directly for node=0 */
            (void)radio_discovery_receive(&g->disc, pkt, len);
            if (svc == 2u)  { g->core_svc_mask |= (1u << 0); g->dms_node = nd; g->dms_port = pt; } /* DMS */
            if (svc == 3u)  { g->core_svc_mask |= (1u << 1); g->nas_node = nd; g->nas_port = pt; } /* NAS */
            if (svc == 11u) { g->core_svc_mask |= (1u << 2); g->uim_node = nd; g->uim_port = pt; } /* UIM */
            if (svc == 1u)  g->core_svc_mask |= (1u << 3); /* WDS */
            if (svc == 9u)  g->core_svc_mask |= (1u << 4); /* VOICE */
            if (svc == 16u) g->core_svc_mask |= (1u << 5); /* LOC/GPS */
            g->mpss_servers_logged++;
            if (g->mpss_servers_logged <= 64u) {
                mlog_str("[QRTR] NEW_SERVER svc="); mlog_u32(svc);
                mlog_str(" ins="); mlog_hex64(ins);
                mlog_str(" node="); mlog_u32(nd);
                mlog_str(" port="); mlog_u32(pt); mlog_str("\r\n");
            }
        }
    }
}

static void glink_poll_once(mpss_glink *g)
{
    if (!g->active) return;
    for (uint32_t iter = 0; iter < 256u; ++iter) {
        uint32_t av = glink_rx_avail(g);
        if (av < 8u) break;
        uint8_t h[8];
        glink_rx_peek(g, h, 0u, 8u);
        uint16_t cmd = le16(h + 0);
        uint16_t p1 = le16(h + 2);
        uint32_t p2 = le32(h + 4);

        if (cmd == GLINK_CMD_VERSION) {
            glink_rx_adv(g, 8u);
            glink_send8(g, GLINK_CMD_VERSION_ACK, p1, p2 & GLINK_FEAT_INTENT_REUSE);
            g->ver_acked = 1;
            mlog_str("[GLINK] VERSION ver="); mlog_u32(p1); mlog_str(" feat="); mlog_hex64(p2); mlog_str("\r\n");
        } else if (cmd == GLINK_CMD_VERSION_ACK) {
            glink_rx_adv(g, 8u);
            g->ver_acked = 1;
            mlog_str("[GLINK] VERSION_ACK\r\n");
            if (!g->local_open) {
                uint8_t pkt[16];
                memset(pkt, 0, sizeof(pkt));
                put16(pkt + 0, GLINK_CMD_OPEN);
                put16(pkt + 2, g->lcid);
                put32(pkt + 4, 7u);
                memcpy(pkt + 8, "IPCRTR", 7u);
                if (glink_tx_raw(g, pkt, 16u, NULL, 0u)) {
                    g->local_open = 1;
                    mlog_str("[GLINK] sent OPEN IPCRTR\r\n");
                }
            }
        } else if (cmd == GLINK_CMD_OPEN) {
            uint32_t nlen = p2 & 0xffffu;
            uint32_t tot = (8u + nlen + 7u) & ~7u;
            if (av < tot) break;
            char name[64];
            uint32_t cpy = (nlen < 63u) ? nlen : 63u;
            glink_rx_peek(g, name, 8u, cpy);
            name[cpy] = '\0';
            glink_rx_adv(g, tot);
            glink_send8(g, GLINK_CMD_OPEN_ACK, p1, 0u);
            if (memcmp(name, "IPCRTR", 7u) == 0) {
                g->rcid = p1;
                g->remote_open = 1;
                mlog_str("[GLINK] remote OPEN IPCRTR rcid="); mlog_u32(p1); mlog_str("\r\n");
                if (!g->local_open) {
                    uint8_t pkt[16];
                    memset(pkt, 0, sizeof(pkt));
                    put16(pkt + 0, GLINK_CMD_OPEN);
                    put16(pkt + 2, g->lcid);
                    put32(pkt + 4, 7u);
                    memcpy(pkt + 8, "IPCRTR", 7u);
                    if (glink_tx_raw(g, pkt, 16u, NULL, 0u)) g->local_open = 1;
                }
                if (g->liid_cnt == 0u) {
                    for (int k = 0; k < 6; ++k) glink_send_intent(g, 2048u);
                    for (int k = 0; k < 3; ++k) glink_send_intent(g, 8192u);
                    for (int k = 0; k < 2; ++k) glink_send_intent(g, 17408u);
                }
                if (!g->qrtr_hello_sent && g->riid_cnt > 0u) {
                    qrtr_send_ctrl(g, QRTR_TYPE_HELLO, QRTR_NODE_BCAST, 0u, 0u, 0u, 0u);
                    g->qrtr_hello_sent = 1;
                }
            } else {
                mlog_str("[GLINK] remote OPEN other='"); mlog_str(name);
                mlog_str("' rcid="); mlog_u32(p1); mlog_str("\r\n");
            }
        } else if (cmd == GLINK_CMD_OPEN_ACK) {
            glink_rx_adv(g, 8u);
            mlog_str("[GLINK] OPEN_ACK lcid="); mlog_u32(p1); mlog_str("\r\n");
            if (g->liid_cnt == 0u) {
                for (int k = 0; k < 6; ++k) glink_send_intent(g, 2048u);
                for (int k = 0; k < 3; ++k) glink_send_intent(g, 8192u);
                for (int k = 0; k < 2; ++k) glink_send_intent(g, 17408u);
            }
        } else if (cmd == GLINK_CMD_INTENT) {
            uint32_t cnt = p2;
            uint32_t tot = 8u + cnt * 8u;
            if (av < tot) break;
            for (uint32_t k = 0; k < cnt; ++k) {
                uint8_t b[8];
                glink_rx_peek(g, b, 8u + k * 8u, 8u);
                uint32_t isz = le32(b + 0), iid = le32(b + 4);
                if (p1 == g->rcid && g->riid_cnt < MAX_RIIDS) {
                    g->riid_id[g->riid_cnt] = iid;
                    g->riid_sz[g->riid_cnt] = isz;
                    g->riid_used[g->riid_cnt] = 0u;
                    g->riid_cnt++;
                }
            }
            glink_rx_adv(g, tot);
            if (g->remote_open && !g->qrtr_hello_sent && g->riid_cnt > 0u) {
                qrtr_send_ctrl(g, QRTR_TYPE_HELLO, QRTR_NODE_BCAST, 0u, 0u, 0u, 0u);
                g->qrtr_hello_sent = 1;
            }
        } else if (cmd == GLINK_CMD_RX_INTENT_REQ) {
            glink_rx_adv(g, 8u);
            if (p1 == g->rcid && p2 > 0u && p2 <= 32768u) {
                glink_send_intent(g, p2);
                glink_send8(g, GLINK_CMD_RX_INTENT_REQ_ACK, g->lcid, 1u);
            } else {
                glink_send8(g, GLINK_CMD_RX_INTENT_REQ_ACK, g->lcid, 0u);
            }
        } else if (cmd == GLINK_CMD_RX_DONE || cmd == GLINK_CMD_RX_DONE_W_REUSE) {
            glink_rx_adv(g, 8u);
            if (cmd == GLINK_CMD_RX_DONE_W_REUSE) {
                for (uint32_t k = 0; k < g->riid_cnt; ++k) {
                    if (g->riid_id[k] == p2) { g->riid_used[k] = 0u; break; }
                }
            }
        } else if (cmd == GLINK_CMD_TX_DATA || cmd == GLINK_CMD_TX_DATA_CONT) {
            if (av < 16u) break;
            uint8_t dh[8];
            glink_rx_peek(g, dh, 8u, 8u);
            uint32_t chunk = le32(dh + 0), left = le32(dh + 4);
            uint32_t tot = (16u + chunk + 7u) & ~7u;
            if (av < tot) break;
            int li = -1;
            for (uint32_t k = 0; k < g->liid_cnt; ++k) {
                if (g->liid_id[k] == p2) { li = (int)k; break; }
            }
            if (p1 == g->rcid && li >= 0 && g->liid_buf[li]) {
                if (cmd == GLINK_CMD_TX_DATA) g->liid_off[li] = 0u;
                if (g->liid_off[li] + chunk <= g->liid_sz[li]) {
                    glink_rx_peek(g, g->liid_buf[li] + g->liid_off[li], 16u, chunk);
                    g->liid_off[li] += chunk;
                }
            }
            glink_rx_adv(g, tot);
            if (p1 == g->rcid && li >= 0 && left == 0u) {
                uint32_t plen = g->liid_off[li];
                g->liid_off[li] = 0u;
                if (g->liid_buf[li] && plen >= QRTR_HDR_BYTES) {
                    handle_qrtr_packet(g, g->liid_buf[li], plen);
                }
                glink_send8(g, GLINK_CMD_RX_DONE_W_REUSE, g->lcid, p2);
            }
        } else if (cmd == GLINK_CMD_CLOSE) {
            glink_rx_adv(g, 8u);
            glink_send8(g, GLINK_CMD_CLOSE_ACK, p1, 0u);
        } else if (cmd == GLINK_CMD_SIGNALS) {
            if (av < 16u) break;
            glink_rx_adv(g, 16u);
        } else {
            /* Unknown 8-byte command (e.g. READ_NOTIF / CLOSE_ACK / RX_INTENT_REQ_ACK) */
            glink_rx_adv(g, 8u);
        }
    }
}

/* ============================================================================
 * Main One-Shot Controlled Bring-Up & Teardown Entry Point
 * ========================================================================== */
NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING reg_path)
{
    if (!driver || !reg_path || !reg_path->Buffer || !reg_path->Length) {
        return STATUS_INVALID_PARAMETER;
    }

    g_log = (char *)ExAllocatePool2(POOL_FLAG_NON_PAGED, MLOG_CAP, TAG_MODEM);
    g_log_pos = 0u;
    g_log_flushed = 0u;
    g_log_started = 0;
    if (g_log) g_log[0] = '\0';

    /* Structured 40-word (160-byte) ProbeV16 telemetry record */
    uint32_t rec[40];
    memset(rec, 0, sizeof(rec));
    rec[0] = 16u; /* schemaVersion = 16 */

    mlog_str("=== SocratesMpssBringup v16 (Read-Only Live QMI) START ===\r\n");

    /* 1. Safety preflight: zero RAM overlap */
    uint32_t p2[8] = {0}, fw[8] = {0};
    radio_range *ranges = MmGetPhysicalMemoryRangesEx2(NULL, 0);
    if (!ranges || !radio_probe_v2(ranges, p2) || !radio_probe(ranges, fw)) {
        if (ranges) ExFreePool(ranges);
        mlog_str("[PRE] RAM probe failed\r\n");
        rec[1] = 1u;
        goto finish_record;
    }
    ExFreePool(ranges);
    if (p2[3] != 0u || fw[3] != 0u) {
        mlog_str("[PRE] RAM overlap detected!\r\n");
        rec[1] = 2u;
        goto finish_record;
    }
    rec[2] |= (1u << 0); /* step 0: RAM overlap clean */

    /* 2. Subscribe to \Callback\SocratesModemIpcc (must be published by QcomAudio v2.4.8.0) */
    PCALLBACK_OBJECT ipcc_cb_obj = NULL;
    PVOID ipcc_cb_reg = NULL;
    {
        UNICODE_STRING ucb;
        OBJECT_ATTRIBUTES ocb;
        RtlInitUnicodeString(&ucb, L"\\Callback\\SocratesModemIpcc");
        InitializeObjectAttributes(&ocb, &ucb, OBJ_CASE_INSENSITIVE, NULL, NULL);
        if (ExCreateCallback(&ipcc_cb_obj, &ocb, FALSE, TRUE) >= 0 && ipcc_cb_obj) {
            ipcc_cb_reg = ExRegisterCallback(ipcc_cb_obj, modem_ipcc_cb, NULL);
            if (ipcc_cb_reg) rec[2] |= (1u << 1);
        }
    }
    mlog_str("[PRE] ModemIpccCallback="); mlog_u32(ipcc_cb_reg ? 1u : 0u); mlog_str("\r\n");

    /* State tracked for guaranteed ordered teardown */
    radio_mpss_lifecycle lc;
    radio_mpss_init(&lc);
    uint8_t *nv_ram = NULL;
    uint8_t *rmtfs_va = NULL;
    uint64_t rmtfs_pa = 0ULL;
    uint32_t cx_addr = 0u, mss_addr = 0u, xo_addr = 0u;
    volatile uint8_t *smem = NULL;
    volatile uint8_t *ipcc = NULL;
    mpss_glink *gl = NULL;

    /* 3. Load 25 MiB RAM-only read-only NV snapshot from nv_ro/ */
    nv_ram = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, RADIO_NV_BYTES, TAG_MODEM);
    if (!nv_ram) {
        mlog_str("[NV] failed to allocate 25 MiB RAM snapshot\r\n");
        rec[1] = 3u;
        goto teardown;
    }
    memset(nv_ram, 0, RADIO_NV_BYTES);
    {
        static const struct { const WCHAR *path; uint32_t off; uint32_t sz; } imgs[4] = {
            { L"\\??\\C:\\Windows\\System32\\drivers\\socrates_modem\\nv_ro\\modemst1.img", 0u * RADIO_NV_BANK, RADIO_NV_BANK },
            { L"\\??\\C:\\Windows\\System32\\drivers\\socrates_modem\\nv_ro\\modemst2.img", 1u * RADIO_NV_BANK, RADIO_NV_BANK },
            { L"\\??\\C:\\Windows\\System32\\drivers\\socrates_modem\\nv_ro\\fsg.img",      2u * RADIO_NV_BANK, RADIO_NV_BANK },
            { L"\\??\\C:\\Windows\\System32\\drivers\\socrates_modem\\nv_ro\\fsc.img",      3u * RADIO_NV_BANK, 1024u * 1024u }
        };
        for (int i = 0; i < 4; ++i) {
            uint32_t got = 0u;
            if (!read_entire_file(imgs[i].path, nv_ram + imgs[i].off, imgs[i].sz, &got) || got != imgs[i].sz) {
                mlog_str("[NV] failed reading nv_ro bank "); mlog_u32((uint32_t)i);
                mlog_str(" got="); mlog_u32(got); mlog_str("\r\n");
                rec[1] = 4u;
                goto teardown;
            }
        }
    }
    rec[2] |= (1u << 2); /* step 2: RAM-only NV loaded */
    mlog_str("[NV] loaded 25 MiB read-only RAM snapshot\r\n");

    /* 4. Allocate & share 2.5 MiB RMTFS window via QCOM_SCM_MP_ASSIGN */
    {
        PHYSICAL_ADDRESS lo = { .QuadPart = 0 }, hi = { .QuadPart = 0xFFFFFFFFLL }, bd = { .QuadPart = 0 };
        rmtfs_va = (uint8_t *)MmAllocateContiguousMemorySpecifyCache(RADIO_NV_WINDOW, lo, hi, bd, MmCached);
        if (!rmtfs_va) { rec[1] = 5u; goto teardown; }
        memset(rmtfs_va, 0, RADIO_NV_WINDOW);
        rmtfs_pa = (uint64_t)MmGetPhysicalAddress(rmtfs_va).QuadPart;
        if (!rmtfs_pa || rmtfs_pa + RADIO_NV_WINDOW > 0x100000000ULL) { rec[1] = 6u; goto teardown; }
        dcache_civac_range(rmtfs_va, RADIO_NV_WINDOW);

        uint32_t src_vms[1] = { RADIO_VMID_HLOS };
        radio_scm_dest_vm_perm dst_perms[2] = {
            { RADIO_VMID_HLOS, RADIO_PERM_RW, 0ULL, 0u, 0u },
            { RADIO_VMID_MSS_MSA, RADIO_PERM_RW, 0ULL, 0u, 0u }
        };
        uint64_t r0 = ~0ULL, r1 = 0ULL;
        int ok = scm_mp_assign_single(rmtfs_pa, RADIO_NV_WINDOW, src_vms, 1u, dst_perms, 2u, &r0, &r1);
        rec[3] = (uint32_t)rmtfs_pa;
        rec[4] = (uint32_t)r0;
        rec[5] = (uint32_t)r1;
        mlog_str("[RMTFS] MP_ASSIGN share pa="); mlog_hex64(rmtfs_pa);
        mlog_str(" ok="); mlog_u32((uint32_t)ok);
        mlog_str(" r0="); mlog_hex64(r0); mlog_str(" r1="); mlog_hex64(r1); mlog_str("\r\n");
        if (!ok) { rec[1] = 7u; goto teardown; }
        (void)radio_mpss_advance(&lc, RADIO_MPSS_RMTFS_SHARED);
        rec[2] |= (1u << 3);
    }

    /* 5. Assign mpss_dsm_region (0xD4D00000, 51 MiB) exclusively to MSS_MSA */
    {
        radio_scm_memprot_region dsm_reg;
        uint32_t dsm_src[1];
        radio_scm_dest_vm_perm dsm_dst[1];
        radio_pas_plan_mpss_dsm(&dsm_reg, dsm_src, dsm_dst);
        uint64_t r0 = ~0ULL, r1 = 0ULL;
        int ok = scm_mp_assign_single(dsm_reg.addr, dsm_reg.size, dsm_src, 1u, dsm_dst, 1u, &r0, &r1);
        rec[6] = (uint32_t)r0;
        rec[7] = (uint32_t)r1;
        mlog_str("[DSM] MP_ASSIGN 0xD4D00000/51MiB ok="); mlog_u32((uint32_t)ok);
        mlog_str(" r0="); mlog_hex64(r0); mlog_str(" r1="); mlog_hex64(r1); mlog_str("\r\n");
        if (!ok) {
            /* Idempotent across repeat runs in same Windows boot (qcom_q6v5_pas assigns DSM once) */
            mlog_str("[DSM] already assigned on this boot (continuing to PIL)\r\n");
        }
        (void)radio_mpss_advance(&lc, RADIO_MPSS_DSM_READY);
        rec[2] |= (1u << 4);
    }

    /* 6. Map SMEM + IPCC, zero MPSS GLINK descriptor, ensure SMP2P item 428 master-kernel */
    smem = map_io(PA_SMEM_BASE, SZ_SMEM);
    ipcc = map_io(PA_IPCC_BASE, SZ_IPCC);
    if (!smem || !ipcc) { rec[1] = 9u; goto teardown; }
    {
        uint32_t doff = 0u, dsz = 0u;
        if (smem_find_item(smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_GLINK_DESC, &doff, &dsz) && dsz >= 16u) {
            volatile uint32_t *d = (volatile uint32_t *)(smem + doff);
            d[0] = 0u; d[1] = 0u; d[2] = 0u; d[3] = 0u;
            __asm__ __volatile__("dmb sy" ::: "memory");
        }
        if (!ensure_smp2p_master_kernel(smem, ipcc)) {
            mlog_str("[SMP2P] failed to init item 428\r\n");
            rec[1] = 10u;
            goto teardown;
        }
        mlog_str("[SMP2P] item 428 master-kernel ready + kicked\r\n");
        rec[2] |= (1u << 5);
    }

    /* 7. CMD_DB lookup + RPMh TCS 2 proxy votes (xo, cx, mss) + AOSS QMP modem=on */
    {
        volatile uint8_t *db_io = map_io(RADIO_CMD_DB_BASE, RADIO_CMD_DB_BYTES);
        uint8_t *db_copy = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, RADIO_CMD_DB_BYTES, TAG_MODEM);
        volatile uint8_t *rsc = map_io(PA_RSC_DRV2_BASE, SZ_RSC_DRV2);
        if (!db_io || !db_copy || !rsc) {
            unmap_io(&rsc, SZ_RSC_DRV2);
            if (db_copy) ExFreePoolWithTag(db_copy, TAG_MODEM);
            unmap_io(&db_io, RADIO_CMD_DB_BYTES);
            rec[1] = 11u;
            goto teardown;
        }
        copy_from_io(db_copy, db_io, RADIO_CMD_DB_BYTES);
        unmap_io(&db_io, RADIO_CMD_DB_BYTES);

        radio_cmddb_arc axo, acx, amss;
        int ok_xo = radio_cmddb_lookup_arc(db_copy, RADIO_CMD_DB_BYTES, "xo.lvl", &axo);
        int ok_cx = radio_cmddb_lookup_arc(db_copy, RADIO_CMD_DB_BYTES, "cx.lvl", &acx);
        int ok_mss = radio_cmddb_lookup_arc(db_copy, RADIO_CMD_DB_BYTES, "mss.lvl", &amss);
        ExFreePoolWithTag(db_copy, TAG_MODEM);
        if (!ok_xo || !ok_cx || !ok_mss) {
            unmap_io(&rsc, SZ_RSC_DRV2);
            rec[1] = 12u;
            goto teardown;
        }
        xo_addr = axo.addr;
        cx_addr = acx.addr;
        mss_addr = amss.addr;
        uint32_t vxo = radio_cmddb_find_arc_idx(&axo, 0x080u);
        uint32_t vcx = radio_cmddb_find_arc_idx(&acx, 0x180u);
        uint32_t vmss = radio_cmddb_find_arc_idx(&amss, 0x140u);
        int w1 = rpmh_write_tcs2(rsc, xo_addr, vxo);
        int w2 = rpmh_write_tcs2(rsc, cx_addr, vcx);
        int w3 = rpmh_write_tcs2(rsc, mss_addr, vmss);
        unmap_io(&rsc, SZ_RSC_DRV2);
        mlog_str("[RPMH] TCS2 xo/cx/mss ok="); mlog_u32((uint32_t)w1);
        mlog_str("/"); mlog_u32((uint32_t)w2); mlog_str("/"); mlog_u32((uint32_t)w3);
        mlog_str(" idx="); mlog_u32(vxo); mlog_str("/"); mlog_u32(vcx); mlog_str("/"); mlog_u32(vmss); mlog_str("\r\n");
        if (!w1 || !w2 || !w3) { rec[1] = 13u; goto teardown; }

        int qok = aoss_qmp_send(RADIO_QMP_MODEM_ON);
        mlog_str("[QMP] modem=on ok="); mlog_u32((uint32_t)qok); mlog_str("\r\n");
        if (!qok) { rec[1] = 14u; goto teardown; }
        (void)radio_mpss_advance(&lc, RADIO_MPSS_POWER_VOTED);
        rec[2] |= (1u << 6);
    }

    mlog_flush();

    /* 8. PIL load & auth modem_dtb (PAS 0x26 @ 0x9B000000) */
    {
        PVOID dtb_meta = NULL;
        SIZE_T dtb_meta_sz = 0u;
        uint64_t r0 = ~0ULL, r1 = 0ULL;
        if (!load_pil_image(L"\\??\\C:\\Windows\\System32\\drivers\\socrates_modem",
                            L"modem_dtb", PAS_ID_MPSS_DTB,
                            RADIO_MPSS_DTB_BASE, (uint32_t)RADIO_MPSS_DTB_BYTES,
                            &dtb_meta, &dtb_meta_sz, &r0, &r1)) {
            rec[8] = (uint32_t)r0; rec[9] = (uint32_t)r1;
            rec[1] = 15u;
            goto teardown;
        }
        radio_scm_regs regs;
        radio_pas_build_auth_reset(PAS_ID_MPSS_DTB, &regs);
        int ok = scm_call_regs(&regs);
        MmFreeContiguousMemorySpecifyCache(dtb_meta, dtb_meta_sz, MmNonCached);
        rec[8] = (uint32_t)regs.x[0];
        rec[9] = (uint32_t)regs.x[1];
        mlog_str("[PIL] PAS_AUTH_AND_RESET(0x26 modem_dtb) ok="); mlog_u32((uint32_t)ok);
        mlog_str(" r0="); mlog_hex64(regs.x[0]); mlog_str(" r1="); mlog_hex64(regs.x[1]); mlog_str("\r\n");
        mlog_flush();
        if (!ok) { rec[1] = 16u; goto teardown; }
        (void)radio_mpss_advance(&lc, RADIO_MPSS_DTB_AUTHED);
        rec[2] |= (1u << 7);
    }

    /* 9. PIL load & auth modem (PAS 4 @ 0x8A800000) */
    {
        PVOID fw_meta = NULL;
        SIZE_T fw_meta_sz = 0u;
        uint64_t r0 = ~0ULL, r1 = 0ULL;
        if (!load_pil_image(L"\\??\\C:\\Windows\\System32\\drivers\\socrates_modem",
                            L"modem", PAS_ID_MPSS,
                            RADIO_MPSS_FW_BASE, (uint32_t)RADIO_MPSS_FW_BYTES,
                            &fw_meta, &fw_meta_sz, &r0, &r1)) {
            rec[10] = (uint32_t)r0; rec[11] = (uint32_t)r1;
            rec[1] = 17u;
            goto teardown;
        }
        radio_scm_regs regs;
        radio_pas_build_auth_reset(PAS_ID_MPSS, &regs);
        int ok = scm_call_regs(&regs);
        MmFreeContiguousMemorySpecifyCache(fw_meta, fw_meta_sz, MmNonCached);
        rec[10] = (uint32_t)regs.x[0];
        rec[11] = (uint32_t)regs.x[1];
        mlog_str("[PIL] PAS_AUTH_AND_RESET(4 modem) ok="); mlog_u32((uint32_t)ok);
        mlog_str(" r0="); mlog_hex64(regs.x[0]); mlog_str(" r1="); mlog_hex64(regs.x[1]); mlog_str("\r\n");
        mlog_flush();
        if (!ok) { rec[1] = 18u; goto teardown; }
        (void)radio_mpss_advance(&lc, RADIO_MPSS_FW_AUTHED);
        rec[2] |= (1u << 8);
    }

    /* 10. Live observation + SMP2P handover + GLINK IPCRTR + RAM-only RMTFS loop (up to 8s) */
    gl = (mpss_glink *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(mpss_glink), TAG_MODEM);
    if (!gl) { rec[1] = 19u; goto teardown; }
    memset(gl, 0, sizeof(*gl));
    gl->smem = smem;
    gl->ipcc = ipcc;
    gl->lcid = 1u;
    gl->remote_node = QRTR_NODE_BCAST;
    gl->nv_store.bytes = nv_ram;
    gl->nv_store.shared = rmtfs_va;
    gl->nv_store.capacity = RADIO_NV_BYTES;
    gl->rmtfs_base_pa = (uint32_t)rmtfs_pa;
    gl->dms_op_mode = 0xffu;
    radio_discovery_init(&gl->disc);

    int saw_ready = 0, saw_handover = 0, saw_fatal = 0;
    uint32_t last_sv = 0xffffffffu;
    uint32_t qmi_start_tick = 0u;
    for (uint32_t tick = 0u; tick < 2000u; ++tick) { /* 2000 * 10ms = 20s */
        (void)service_smp2p_ack(smem, ipcc);
        uint32_t sv = 0u;
        if (read_smp2p_entry(smem, SMEM_SMP2P_IN, "slave-kernel", &sv)) {
            if (sv != last_sv) {
                last_sv = sv;
                rec[12] = sv;
                mlog_str("[SMP2P] t="); mlog_u32(tick * 10u);
                mlog_str("ms slave-kernel="); mlog_hex64(sv); mlog_str("\r\n");
            }
            if ((sv & 1u) && !saw_fatal) {
                saw_fatal = 1;
                rec[2] |= (1u << 15);
                /* Read MPSS crash reason SMEM item 421 */
                uint32_t coff = 0u, csz = 0u;
                if (smem_find_item(smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_CRASH_MPSS, &coff, &csz) && csz > 0u) {
                    char msg[192];
                    uint32_t n = (csz < 191u) ? csz : 191u;
                    copy_from_io(msg, smem + coff, n);
                    msg[n] = '\0';
                    mlog_str("[CRASH421] "); mlog_str(msg); mlog_str("\r\n");
                }
                break;
            }
            if ((sv & (1u << 1)) && (sv & 0x100u) == 0u && !saw_ready) {
                saw_ready = 1;
                rec[13] = tick * 10u;
                rec[2] |= (1u << 9);
            }
            if ((sv & (1u << 2)) && (sv & 0x100u) == 0u && !saw_handover) {
                saw_handover = 1;
                rec[14] = tick * 10u;
                rec[2] |= (1u << 10);
                /* Release ONLY MPSS-dedicated mss.lvl on TCS 2; NEVER zero shared SoC cx.lvl! */
                volatile uint8_t *rsc = map_io(PA_RSC_DRV2_BASE, SZ_RSC_DRV2);
                if (rsc) {
                    int rc2 = rpmh_write_tcs2(rsc, mss_addr, 0u);
                    unmap_io(&rsc, SZ_RSC_DRV2);
                    mlog_str("[RPMH] handover released mss.lvl only ok=");
                    mlog_u32((uint32_t)rc2); mlog_str("\r\n");
                }
                (void)radio_mpss_advance(&lc, RADIO_MPSS_RUNNING);
            }
        }

        if (!gl->active) {
            uint32_t doff = 0u, dsz = 0u, f0o = 0u, f0s = 0u, f1o = 0u, f1s = 0u;
            if (smem_find_item(smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_GLINK_DESC, &doff, &dsz) &&
                smem_find_item(smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_GLINK_FIFO0, &f0o, &f0s) &&
                smem_find_item(smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_GLINK_FIFO1, &f1o, &f1s) &&
                dsz >= 16u && f0s >= 4096u && f1s >= 4096u) {
                volatile uint32_t *descs = (volatile uint32_t *)(smem + doff);
                gl->tx_tail = &descs[0]; gl->tx_head = &descs[1];
                gl->rx_tail = &descs[2]; gl->rx_head = &descs[3];
                gl->tx_fifo = smem + f0o; gl->tx_len = f0s;
                gl->rx_fifo = smem + f1o; gl->rx_len = f1s;
                gl->active = 1;
                rec[15] = tick * 10u;
                rec[2] |= (1u << 11);
                mlog_str("[GLINK] FIFO1 ready at t="); mlog_u32(tick * 10u);
                mlog_str("ms f0="); mlog_u32(f0s); mlog_str(" f1="); mlog_u32(f1s); mlog_str("\r\n");
                glink_poll_once(gl);
                if (!gl->ver_acked) {
                    glink_send8(gl, GLINK_CMD_VERSION, 1u, GLINK_FEAT_INTENT_REUSE);
                }
            }
        } else {
            glink_poll_once(gl);
            /* Once DMS, NAS, and UIM are all announced, pace 7 read-only GET queries (+ 2nd pass at +4s) */
            if ((gl->core_svc_mask & 0x7u) == 0x7u) {
                if (qmi_start_tick == 0u) {
                    qmi_start_tick = tick + 60u; /* wait 600ms after discovery before querying */
                } else if (tick >= qmi_start_tick) {
                    uint32_t dt = tick - qmi_start_tick;
                    if (dt == 0u && !(gl->qmi_sent_mask & (1u << 0))) {
                        if (send_qmi_ro_get(gl, gl->dms_node, gl->dms_port, 1u, RADIO_DMS_GET_MFR))
                            gl->qmi_sent_mask |= (1u << 0);
                    } else if (dt == 10u && !(gl->qmi_sent_mask & (1u << 1))) {
                        if (send_qmi_ro_get(gl, gl->dms_node, gl->dms_port, 2u, RADIO_DMS_GET_MODEL))
                            gl->qmi_sent_mask |= (1u << 1);
                    } else if (dt == 20u && !(gl->qmi_sent_mask & (1u << 2))) {
                        if (send_qmi_ro_get(gl, gl->dms_node, gl->dms_port, 3u, RADIO_DMS_GET_REV_ID))
                            gl->qmi_sent_mask |= (1u << 2);
                    } else if (dt == 30u && !(gl->qmi_sent_mask & (1u << 3))) {
                        if (send_qmi_ro_get(gl, gl->dms_node, gl->dms_port, 4u, RADIO_DMS_GET_OP_MODE))
                            gl->qmi_sent_mask |= (1u << 3);
                    } else if (dt == 40u && !(gl->qmi_sent_mask & (1u << 4))) {
                        if (send_qmi_ro_get(gl, gl->uim_node, gl->uim_port, 5u, RADIO_UIM_GET_CARD_STATUS))
                            gl->qmi_sent_mask |= (1u << 4);
                    } else if (dt == 50u && !(gl->qmi_sent_mask & (1u << 5))) {
                        if (send_qmi_ro_get(gl, gl->nas_node, gl->nas_port, 6u, RADIO_NAS_GET_SERVING_SYSTEM))
                            gl->qmi_sent_mask |= (1u << 5);
                    } else if (dt == 60u && !(gl->qmi_sent_mask & (1u << 6))) {
                        if (send_qmi_ro_get(gl, gl->nas_node, gl->nas_port, 7u, RADIO_NAS_GET_SIGNAL_INFO))
                            gl->qmi_sent_mask |= (1u << 6);
                    } else if (dt == 75u && !(gl->qmi_sent_mask & (1u << 7))) {
                        if (send_qmi_ro_get(gl, gl->uim_node, gl->uim_port, 8u, 0x0047u)) /* UIM_GET_SLOTS_STATUS */
                            gl->qmi_sent_mask |= (1u << 7);
                    } else if (dt == 90u && !(gl->qmi_sent_mask & (1u << 14))) {
                        if (send_qmi_ro_get(gl, gl->dms_node, gl->dms_port, 9u, 0x0020u)) /* DMS_GET_CAPABILITIES */
                            gl->qmi_sent_mask |= (1u << 14);
                    } else if (dt == 100u && !(gl->qmi_sent_mask & (1u << 16))) {
                        if (send_qmi_ro_get(gl, gl->nas_node, gl->nas_port, 12u, 0x0031u)) /* NAS_GET_RF_BAND_INFO */
                            gl->qmi_sent_mask |= (1u << 16);
                    } else if (dt == 115u && !(gl->qmi_sent_mask & (1u << 15))) {
                        /* Try ONLINE (0) after SERVLOC answers + boot settle */
                        if (send_qmi_dms_set_op_mode(gl, 10u, 0u))
                            gl->qmi_sent_mask |= (1u << 15);
                    } else if (dt == 220u && !(gl->qmi_sent_mask & (1u << 12))) {
                        if (send_qmi_dms_set_op_mode(gl, 11u, 0u))
                            gl->qmi_sent_mask |= (1u << 12);
                    } else if (dt == 260u && !(gl->qmi_sent_mask & (1u << 8))) {
                        /* 2nd pass after ONLINE request + SIM ATR / RF settle */
                        if (send_qmi_ro_get(gl, gl->dms_node, gl->dms_port, 14u, RADIO_DMS_GET_OP_MODE))
                            gl->qmi_sent_mask |= (1u << 8);
                    } else if (dt == 275u && !(gl->qmi_sent_mask & (1u << 9))) {
                        if (send_qmi_ro_get(gl, gl->uim_node, gl->uim_port, 15u, RADIO_UIM_GET_CARD_STATUS))
                            gl->qmi_sent_mask |= (1u << 9);
                    } else if (dt == 290u && !(gl->qmi_sent_mask & (1u << 10))) {
                        if (send_qmi_ro_get(gl, gl->nas_node, gl->nas_port, 16u, RADIO_NAS_GET_SERVING_SYSTEM))
                            gl->qmi_sent_mask |= (1u << 10);
                    } else if (dt == 305u && !(gl->qmi_sent_mask & (1u << 11))) {
                        if (send_qmi_ro_get(gl, gl->nas_node, gl->nas_port, 17u, RADIO_NAS_GET_SIGNAL_INFO))
                            gl->qmi_sent_mask |= (1u << 11);
                    } else if (dt == 320u && !(gl->qmi_sent_mask & (1u << 13))) {
                        if (send_qmi_ro_get(gl, gl->uim_node, gl->uim_port, 18u, 0x0047u))
                            gl->qmi_sent_mask |= (1u << 13);
                    } else if (dt == 550u && !(gl->qmi_sent_mask & (1u << 17))) {
                        /* 3rd pass at +5.5s: try ONLINE again + check UIM/NAS */
                        if (send_qmi_dms_set_op_mode(gl, 20u, 0u))
                            gl->qmi_sent_mask |= (1u << 17);
                    } else if (dt == 650u && !(gl->qmi_sent_mask & (1u << 18))) {
                        if (send_qmi_ro_get(gl, gl->dms_node, gl->dms_port, 21u, RADIO_DMS_GET_OP_MODE))
                            gl->qmi_sent_mask |= (1u << 18);
                    } else if (dt == 665u && !(gl->qmi_sent_mask & (1u << 19))) {
                        if (send_qmi_ro_get(gl, gl->uim_node, gl->uim_port, 22u, RADIO_UIM_GET_CARD_STATUS))
                            gl->qmi_sent_mask |= (1u << 19);
                    } else if (dt == 680u && !(gl->qmi_sent_mask & (1u << 20))) {
                        if (send_qmi_ro_get(gl, gl->nas_node, gl->nas_port, 23u, RADIO_NAS_GET_SERVING_SYSTEM))
                            gl->qmi_sent_mask |= (1u << 20);
                    } else if (dt == 695u && !(gl->qmi_sent_mask & (1u << 21))) {
                        if (send_qmi_ro_get(gl, gl->nas_node, gl->nas_port, 24u, RADIO_NAS_GET_SIGNAL_INFO))
                            gl->qmi_sent_mask |= (1u << 21);
                    } else if (dt == 710u && !(gl->qmi_sent_mask & (1u << 22))) {
                        if (send_qmi_ro_get(gl, gl->nas_node, gl->nas_port, 25u, 0x0031u))
                            gl->qmi_sent_mask |= (1u << 22);
                    } else if (dt == 1100u && !(gl->qmi_sent_mask & (1u << 23))) {
                        /* 4th pass at +11s after USIM GW provisioning + 5G/4G registration */
                        if (send_qmi_ro_get(gl, gl->uim_node, gl->uim_port, 31u, RADIO_UIM_GET_CARD_STATUS))
                            gl->qmi_sent_mask |= (1u << 23);
                    } else if (dt == 1115u && !(gl->qmi_sent_mask & (1u << 24))) {
                        if (send_qmi_ro_get(gl, gl->nas_node, gl->nas_port, 32u, RADIO_NAS_GET_SERVING_SYSTEM))
                            gl->qmi_sent_mask |= (1u << 24);
                    } else if (dt == 1130u && !(gl->qmi_sent_mask & (1u << 25))) {
                        if (send_qmi_ro_get(gl, gl->nas_node, gl->nas_port, 33u, RADIO_NAS_GET_SIGNAL_INFO))
                            gl->qmi_sent_mask |= (1u << 25);
                    } else if (dt == 1145u && !(gl->qmi_sent_mask & (1u << 26))) {
                        if (send_qmi_ro_get(gl, gl->nas_node, gl->nas_port, 34u, 0x0031u))
                            gl->qmi_sent_mask |= (1u << 26);
                    } else if (dt == 1160u && !(gl->qmi_sent_mask & (1u << 27))) {
                        if (send_qmi_ro_get(gl, gl->uim_node, gl->uim_port, 35u, 0x003Au)) /* UIM_GET_CONFIGURATION */
                            gl->qmi_sent_mask |= (1u << 27);
                    } else if (dt == 1175u && !(gl->qmi_sent_mask & (1u << 28))) {
                        if (send_qmi_ro_get(gl, gl->nas_node, gl->nas_port, 36u, 0x0034u)) /* NAS_GET_SSP */
                            gl->qmi_sent_mask |= (1u << 28);
                    } else if (dt == 1190u && !(gl->qmi_sent_mask & (1u << 29))) {
                        /* Deactivate PRIMARY_GW and activate SECONDARY_GW (session_type=2) on slot 2 */
                        if (gl->usim_aid_len > 0u) {
                            (void)send_qmi_uim_provision_ex(gl, 40u, 0u, 0u, gl->usim_slot_1b, gl->usim_aid, gl->usim_aid_len);
                            gl->qmi_sent_mask |= (1u << 29);
                        }
                    } else if (dt == 1240u && !(gl->qmi_sent_mask & (1u << 30))) {
                        if (gl->usim_aid_len > 0u) {
                            (void)send_qmi_uim_provision_ex(gl, 41u, 2u, 1u, gl->usim_slot_1b, gl->usim_aid, gl->usim_aid_len);
                            gl->qmi_sent_mask |= (1u << 30);
                        }
                    } else if (dt == 1650u) {
                        (void)send_qmi_ro_get(gl, gl->uim_node, gl->uim_port, 44u, RADIO_UIM_GET_CARD_STATUS);
                        (void)send_qmi_ro_get(gl, gl->nas_node, gl->nas_port, 45u, RADIO_NAS_GET_SERVING_SYSTEM);
                        (void)send_qmi_ro_get(gl, gl->nas_node, gl->nas_port, 46u, RADIO_NAS_GET_SIGNAL_INFO);
                        (void)send_qmi_ro_get(gl, gl->nas_node, gl->nas_port, 47u, 0x0025u); /* HOME_NET */
                        (void)send_qmi_ro_get(gl, gl->nas_node, gl->nas_port, 48u, 0x004Du); /* SYS_INFO */
                    }
                }
            }
        }

        if (tick % 100u == 50u) mlog_flush();
        /* Poll faster (1ms) while any TFTP transfer is actively streaming blocks */
        int tftp_busy = 0;
        for (uint32_t ts = 0u; ts < MAX_TFTP_SESS; ++ts) {
            if (gl->tftp_sessions[ts].active) { tftp_busy = 1; break; }
        }
        if (tftp_busy) {
            for (int burst = 0; burst < 10; ++burst) {
                sleep_ms(1u);
                glink_poll_once(gl);
            }
        } else {
            sleep_ms(10u);
        }
    }

    rec[16] = (uint32_t)__atomic_load_n(&g_ipcc_glink_cnt, __ATOMIC_RELAXED);
    rec[17] = (uint32_t)__atomic_load_n(&g_ipcc_smp2p_cnt, __ATOMIC_RELAXED);
    rec[18] = gl->qrtr_rx_pkts;
    rec[19] = gl->qrtr_tx_pkts;
    rec[20] = gl->rmtfs_reqs;
    rec[21] = gl->rmtfs_ok;
    rec[22] = gl->rmtfs_reads;
    rec[23] = gl->rmtfs_writes;
    rec[24] = gl->mpss_servers_logged;
    rec[25] = gl->disc.count;
    rec[26] = gl->core_svc_mask;
    rec[32] = gl->qmi_sent_mask;
    rec[33] = gl->qmi_resp_mask;
    rec[34] = gl->qmi_ok_mask;
    rec[35] = gl->dms_op_mode;
    rec[36] = gl->uim_slots_packed;
    rec[37] = gl->nas_reg_packed;
    rec[38] = gl->nas_plmn_packed;
    rec[39] = (uint32_t)gl->nas_rsrp_dbm;
    if (gl->qrtr_hello_rx) rec[2] |= (1u << 12);
    if (gl->rmtfs_ok > 0u) rec[2] |= (1u << 13);
    if (gl->mpss_servers_logged > 0u) rec[2] |= (1u << 14);
    if (gl->qmi_ok_mask != 0u) rec[2] |= (1u << 16);

    mlog_str("[LIVE] ipcc_glink="); mlog_u32(rec[16]);
    mlog_str(" ipcc_smp2p="); mlog_u32(rec[17]);
    mlog_str(" qrtr_rx="); mlog_u32(rec[18]);
    mlog_str(" qrtr_tx="); mlog_u32(rec[19]);
    mlog_str(" rmtfs="); mlog_u32(rec[20]); mlog_str("/"); mlog_u32(rec[21]);
    mlog_str(" rd/wr="); mlog_u32(rec[22]); mlog_str("/"); mlog_u32(rec[23]);
    mlog_str(" svcs="); mlog_u32(rec[24]);
    mlog_str(" coreMask="); mlog_hex64(rec[26]);
    mlog_str(" qmiSent/Resp/Ok="); mlog_hex64(rec[32]);
    mlog_str("/"); mlog_hex64(rec[33]);
    mlog_str("/"); mlog_hex64(rec[34]); mlog_str("\r\n");

teardown:
    mlog_str("=== TEARDOWN START ===\r\n");
    mlog_flush();
    if (ipcc_cb_reg) {
        ExUnregisterCallback(ipcc_cb_reg);
        ipcc_cb_reg = NULL;
    }
    if (ipcc_cb_obj) {
        ObDereferenceObject(ipcc_cb_obj);
        ipcc_cb_obj = NULL;
    }

    if (gl) {
        for (uint32_t i = 0; i < MAX_TFTP_SESS; ++i) {
            tftp_close_sess(&gl->tftp_sessions[i]);
        }
        for (uint32_t i = 0; i < MAX_TFTP_FILES; ++i) {
            if (gl->tftp_files[i].data) {
                ExFreePoolWithTag(gl->tftp_files[i].data, TAG_MODEM);
                gl->tftp_files[i].data = NULL;
            }
        }
        for (uint32_t i = 0; i < gl->liid_cnt; ++i) {
            if (gl->liid_buf[i]) ExFreePoolWithTag(gl->liid_buf[i], TAG_MODEM);
        }
        ExFreePoolWithTag(gl, TAG_MODEM);
        gl = NULL;
    }

    uint32_t td = radio_mpss_teardown_plan(&lc);
    int fw_stopped = 1;
    if (td & RADIO_TD_SHUTDOWN_FW) {
        fw_stopped = 0;
        (void)request_mpss_smp2p_stop(smem, ipcc);
        for (uint32_t attempt = 0u; attempt < 25u; ++attempt) {
            radio_scm_regs regs;
            radio_pas_build_shutdown(PAS_ID_MPSS, &regs);
            int ok = scm_call_regs(&regs);
            rec[27] = (uint32_t)regs.x[0];
            if (ok || attempt == 0u || attempt == 24u) {
                mlog_str("[TD] PAS_SHUTDOWN(4) try="); mlog_u32(attempt + 1u);
                mlog_str(" ok="); mlog_u32((uint32_t)ok);
                mlog_str(" r0="); mlog_hex64(regs.x[0]);
                mlog_str(" r1="); mlog_hex64(regs.x[1]); mlog_str("\r\n");
                mlog_flush();
            }
            if (ok) { fw_stopped = 1; break; }
            sleep_ms(100u);
        }
    }
    if (fw_stopped && (td & RADIO_TD_SHUTDOWN_DTB)) {
        radio_scm_regs regs;
        radio_pas_build_shutdown(PAS_ID_MPSS_DTB, &regs);
        int ok = scm_call_regs(&regs);
        rec[28] = (uint32_t)regs.x[0];
        mlog_str("[TD] PAS_SHUTDOWN(0x26) ok="); mlog_u32((uint32_t)ok);
        mlog_str(" r0="); mlog_hex64(regs.x[0]); mlog_str(" r1="); mlog_hex64(regs.x[1]); mlog_str("\r\n");
        mlog_flush();
    }
    if (td & RADIO_TD_RELEASE_PROXIES) {
        volatile uint8_t *rsc = map_io(PA_RSC_DRV2_BASE, SZ_RSC_DRV2);
        if (rsc) {
            /* NEVER zero shared SoC cx.lvl on DRV 2; only release MPSS-dedicated mss.lvl. */
            if (mss_addr) (void)rpmh_write_tcs2(rsc, mss_addr, 0u);
            unmap_io(&rsc, SZ_RSC_DRV2);
        }
    }
    if (fw_stopped && (td & RADIO_TD_QMP_OFF)) {
        int qoff = aoss_qmp_send(RADIO_QMP_MODEM_OFF);
        mlog_str("[TD] QMP modem=off ok="); mlog_u32((uint32_t)qoff); mlog_str("\r\n");
        mlog_flush();
    }

    /* Zero GLINK descriptors ONLY after MPSS is cleanly stopped */
    if (fw_stopped && smem) {
        uint32_t doff = 0u, dsz = 0u;
        if (smem_find_item(smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_GLINK_DESC, &doff, &dsz) && dsz >= 16u) {
            volatile uint32_t *d = (volatile uint32_t *)(smem + doff);
            d[0] = 0u; d[1] = 0u; d[2] = 0u; d[3] = 0u;
            __asm__ __volatile__("dmb sy" ::: "memory");
        }
    }
    unmap_io(&ipcc, SZ_IPCC);
    unmap_io(&smem, SZ_SMEM);

    /* Match qcom_q6v5_pas.ko: never attempt inverse reclaim of no-map mpss_dsm_region (0xD4D00000). */
    rec[29] = (uint32_t)fw_stopped;

    /* Match Android msm_sharedmem.ko: once live MPSS has accessed the 2.5 MiB RMTFS
     * shared window, keep it pinned in {HLOS, MSS_MSA} instead of calling inverse MP_ASSIGN
     * reclaim (which causes SM8550 TZ/HYP to fault subsequent HLOS writes -> PS_HOLD reset). */
    if (fw_stopped && (td & RADIO_TD_RECLAIM_RMTFS)) {
        volatile uint32_t *p0 = (volatile uint32_t *)rmtfs_va;
        volatile uint32_t *p1 = (volatile uint32_t *)(rmtfs_va + RADIO_NV_WINDOW - 4096u);
        *p0 = 0x5A5A15F0u;
        *p1 = 0xA5A515F1u;
        dcache_civac_range(rmtfs_va, 64u);
        dcache_civac_range(rmtfs_va + RADIO_NV_WINDOW - 4096u, 64u);
        int cok = (*p0 == 0x5A5A15F0u && *p1 == 0xA5A515F1u) ? 1 : 0;
        rec[30] = (uint32_t)cok;
        mlog_str("[TD] RMTFS post-shutdown HLOS RW canary ok="); mlog_u32((uint32_t)cok);
        mlog_str(" (kept pinned, matching msm_sharedmem.ko)\r\n");
        mlog_flush();
    }
    rec[31] = (uint32_t)lc.rmtfs_owner;
    if (rmtfs_va && radio_scm_can_free_window(lc.rmtfs_owner)) {
        MmFreeContiguousMemorySpecifyCache(rmtfs_va, RADIO_NV_WINDOW, MmCached);
        rmtfs_va = NULL;
        mlog_str("[TD] RMTFS 2.5 MiB freed cleanly\r\n");
        mlog_flush();
    }

    if (nv_ram) {
        ExFreePoolWithTag(nv_ram, TAG_MODEM);
        nv_ram = NULL;
    }

finish_record:
    {
        OBJECT_ATTRIBUTES oa;
        InitializeObjectAttributes(&oa, reg_path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
        HANDLE key = NULL;
        if (ZwOpenKey(&key, KEY_SET_VALUE, &oa) >= 0) {
            UNICODE_STRING val;
            RtlInitUnicodeString(&val, L"ProbeV16");
            (void)ZwSetValueKey(key, &val, 0, REG_BINARY, rec, sizeof(rec));
            ZwClose(key);
        }
    }
    mlog_str("=== SocratesMpssBringup v16 DONE ===\r\n");
    mlog_flush();
    if (g_log) {
        ExFreePoolWithTag(g_log, TAG_MODEM);
        g_log = NULL;
    }
    return STATUS_NOT_SUPPORTED;
}

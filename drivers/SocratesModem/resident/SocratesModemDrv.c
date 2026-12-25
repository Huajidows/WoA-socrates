/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * SocratesModemDrv.c - Persistent Resident Windows 11 ARM64 WDM Baseband Driver
 * for Redmi K60 Pro (socrates, SM8550 / Snapdragon X70).
 *
 * Verified hardware invariants preserved:
 *   1. Passive IPCC subscription via \Callback\SocratesModemIpcc (QcomAudio v2.4.8.0)
 *      signaling a KEVENT (zero polling latency, no duplicate GIC 261 ISR).
 *   2. RPMh active TCS 2 exclusively; NEVER writes cx.lvl = 0 on shared DRV 2.
 *   3. 100% volatile RAM-only RMTFS (25 MiB snapshot) + RAM /readwrite TFTP
 *      + read-only /readonly TFTP (serves 900_0_0.mbn RF card & mcfg digests).
 *      Zero writes to real UFS NV partitions.
 *   4. Single 2.5 MiB RMTFS shared window kept pinned in {HLOS, MSS_MSA} once
 *      live MPSS has accessed it (matching Android msm_sharedmem.ko; avoids
 *      SM8550 TZ post-reclaim HLOS write fault).
 *   5. Ordered zero-reset teardown on DriverUnload and IRP_MJ_SHUTDOWN.
 *   6. Exposes \\.\SocratesModem IOCTLs for live status and raw QMI over QRTR
 *      to any of the 52 MPSS QMI services (WDS, DMS, NAS, UIM, LOC/GPS, IPA).
 */

#include <ntddk.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "radio_smem.h"
#include "radio_items.h"
#include "radio_smp2p.h"
#include "radio_scm.h"
#include "radio_pas.h"
#include "radio_mdt.h"
#include "radio_nv.h"
#include "radio_qmi_ro.h"
#include "socrates_modem_ioctl.h"
#include "socrates_net_bridge.h"

extern VOID  QcomSmcCall(ULONGLONG Regs[8]);
extern ULONG QcomMmioRd32(const volatile VOID *Addr);
extern VOID  QcomMmioWr32(volatile VOID *Addr, ULONG Val);
extern VOID  QcomMmioWr64(volatile VOID *Addr, ULONGLONG Val);

#define TAG_MODEM 'mdMS'

/* SM8550 / socrates verified physical addresses */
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
#define PAS_ID_IPA        15u

#define PA_APPS_SMMU      0x15000000ULL
#define SZ_APPS_SMMU      0x00100000u
#define PA_IPA_REG        0x03F40000ULL
#define SZ_IPA_REG        0x00010000u
#define PA_IPA_SHARED     0x03F50000ULL
#define SZ_IPA_SHARED     0x00005000u
#define PA_IPA_GSI        0x03E04000ULL
#define SZ_IPA_GSI        0x000FC000u
#define PA_IPA_FW_BASE    0x9B080000ULL
#define SZ_IPA_FW         0x00010000u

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
#define PORT_QMI_USER        4u
#define PORT_IPA_SRV         5u
#define PORT_IPA_CLI         6u
#define PORT_TFTP_MPSS       0x2000u
#define PORT_TFTP_DATA_BASE  0x2010u

#define MAX_LIIDS            14u
#define MAX_RIIDS            32u
#define MAX_TFTP_SESS        8u
#define MAX_TFTP_FILES       16u
#define MAX_TFTP_FILE_BYTES  65536u
#define MAX_QRTR_SVCS        64u

/* ============================================================================
 * Minimal ring log -> C:\Users\Public\socrates_modem_drv.log
 * ========================================================================== */
#define MLOG_CAP 32768u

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
    uint32_t svc;
    uint32_t ins;
    uint32_t node;
    uint32_t port;
} qrtr_svc_entry;

typedef struct _SOCRATES_MODEM_CTX {
    PDEVICE_OBJECT dev_obj;
    KSPIN_LOCK status_lock;
    FAST_MUTEX xfer_mutex;

    KEVENT ipcc_event;
    KEVENT stop_event;
    KEVENT cmd_event;
    KEVENT xfer_done_event;

    PKTHREAD worker_thread;
    volatile LONG stop_flag;
    volatile LONG torn_down;

    PCALLBACK_OBJECT ipcc_cb_obj;
    PVOID ipcc_cb_reg;
    volatile LONG ipcc_glink_cnt;
    volatile LONG ipcc_smp2p_cnt;

    /* Hardware mappings & lifetime resources */
    volatile uint8_t *smem;
    volatile uint8_t *ipcc;
    uint8_t *nv_ram;
    uint8_t *rmtfs_va;
    uint64_t rmtfs_pa;
    uint32_t xo_addr, cx_addr, mss_addr;
    radio_mpss_lifecycle lc;

    /* GLINK IPCRTR state */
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

    /* QRTR + RMTFS + TFTP state */
    int qrtr_hello_sent, qrtr_hello_rx;
    uint32_t remote_node;
    uint32_t qrtr_rx_pkts, qrtr_tx_pkts;
    uint32_t rmtfs_reqs, rmtfs_ok, rmtfs_reads, rmtfs_writes;
    uint32_t servloc_reqs, tftp_reqs;

    radio_store nv_store;
    uint32_t rmtfs_base_pa;
    uint32_t rmtfs_handles[RADIO_NV_COUNT];
    uint32_t rmtfs_windows[RADIO_NV_COUNT];
    uint32_t rmtfs_next_handle;
    radio_nv_iovec rmtfs_io[RADIO_NV_MAX_IO];

    qrtr_svc_entry svcs[MAX_QRTR_SVCS];
    uint32_t svc_count;
    uint32_t core_svc_mask;
    uint32_t dms_node, dms_port;
    uint32_t nas_node, nas_port;
    uint32_t uim_node, uim_port;

    uint8_t  usim_slot_1b;
    uint8_t  usim_aid_len;
    uint8_t  usim_aid[32];
    int      usim_prov_sent;
    uint32_t selected_slot_idx; /* 0 = SIM 1, 1 = SIM 2, 0xFF = auto */
    uint8_t  user_pinned_slot;
    uint8_t  provisioned_slot_1b;
    uint8_t  slot_present[2];
    uint8_t  slot_app_state[2];
    uint8_t  slot_aid_len[2];
    uint8_t  slot_aid[2][32];
    volatile LONG slot_switch_pending;
    int      online_sent;
    int      ipa_early_started;
    uint16_t cli_txn;

    uint8_t  qrtr_tx_buf[8192];
    uint8_t  tftp_pkt_buf[4160];
    tftp_ram_file tftp_files[MAX_TFTP_FILES];
    tftp_sess tftp_sessions[MAX_TFTP_SESS];

    /* Pending user-mode QMI xfer slot (serialized by xfer_mutex) */
    int      xfer_pending;
    uint32_t xfer_dst_node;
    uint32_t xfer_dst_port;
    uint16_t xfer_expect_txn;
    uint16_t xfer_expect_msg;
    uint32_t xfer_tx_len;
    uint8_t  xfer_tx_buf[SOCRATES_QMI_MAX_PAYLOAD];
    int      xfer_rx_ready;
    uint32_t xfer_rx_len;
    uint8_t  xfer_rx_buf[SOCRATES_QMI_MAX_PAYLOAD];
    int      xfer_tx_ok;

    /* Pending op-mode override from IOCTL */
    volatile LONG pending_op_mode; /* -1 = none, else 0..5 */

    /* Live status snapshot */
    LARGE_INTEGER boot_time_100ns;
    SOCRATES_MODEM_STATUS status;

    /* IPA v5.5 + APPS SMMU (0x4A0/0x4A2) state */
    volatile uint8_t *ipa_smmu;
    int      ipa_smmu_active;
    uint32_t ipa_smmu_pg_sz;
    uint32_t ipa_smmu_cb_base;
    uint32_t ipa_smmu_cb_idx;
    uint32_t ipa_smmu_s0, ipa_smmu_s1;
    uint32_t ipa_smmu_orig_s2cr0, ipa_smmu_orig_s2cr1;
    volatile uint8_t *ipa_reg;
    volatile uint8_t *ipa_shared;
    volatile uint8_t *ipa_gsi;
    uint32_t ipa_ip0_addr;
    volatile LONG ipa_busy;
    SOCRATES_IPA_STATUS ipa_st;
    struct _SOCRATES_IPA_ENGINE *ipa;

    /* Bridge to SocratesNet.sys (NDIS 6.30 WirelessWan miniport) */
    KSPIN_LOCK net_bridge_lock;
    PCALLBACK_OBJECT net_cb_obj;
    PVOID net_cb_reg;
    SOCRATES_NET_RX_FN net_rx_fn;
    void *net_rx_ctx;
    volatile LONG net_rx_in_flight;

    /* WWAN control plane state (serialized by PASSIVE_LEVEL KMUTEX so ZwCreateFile/IPA PIL works) */
    KMUTEX wwan_mutex;
    volatile LONG wwan_txn;
    uint32_t wwan_radio_sw_on;
    uint32_t wwan_dpm_opened;
    uint32_t wwan_data_connected;
    uint32_t wwan_pkt_handle;
    uint32_t wwan_ipv4;
    uint32_t wwan_mask;
    uint32_t wwan_gw;
    uint32_t wwan_dns1;
    uint32_t wwan_dns2;
    uint32_t wwan_mtu;

    /* File log buffer */
    char *log_buf;
    uint32_t log_pos;
    uint32_t log_flushed;
    int log_started;
} SOCRATES_MODEM_CTX;

static SOCRATES_MODEM_CTX *g_ctx = NULL;

/* ============================================================================
 * Logging Helpers
 * ========================================================================== */
static void mlog_str(SOCRATES_MODEM_CTX *c, const char *s)
{
    if (!c || !c->log_buf || !s) return;
    while (*s && c->log_pos + 1u < MLOG_CAP) {
        c->log_buf[c->log_pos++] = *s++;
    }
    c->log_buf[c->log_pos] = '\0';
}

static void mlog_u32(SOCRATES_MODEM_CTX *c, uint32_t v)
{
    char buf[16];
    int n = 0;
    if (v == 0u) { mlog_str(c, "0"); return; }
    while (v && n < 15) { buf[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (n > 0) { char ch[2] = { buf[--n], 0 }; mlog_str(c, ch); }
}

static void mlog_i32(SOCRATES_MODEM_CTX *c, int32_t v)
{
    if (v < 0) { mlog_str(c, "-"); mlog_u32(c, (uint32_t)(-(int64_t)v)); }
    else { mlog_u32(c, (uint32_t)v); }
}

static void mlog_hex64(SOCRATES_MODEM_CTX *c, uint64_t v)
{
    static const char hx[] = "0123456789abcdef";
    char buf[19];
    buf[0] = '0'; buf[1] = 'x';
    int started = 0, p = 2;
    for (int sh = 60; sh >= 0; sh -= 4) {
        uint8_t d = (uint8_t)((v >> sh) & 0xfu);
        if (d || started || sh == 0) { started = 1; buf[p++] = hx[d]; }
    }
    buf[p] = '\0';
    mlog_str(c, buf);
}

static void mlog_flush(SOCRATES_MODEM_CTX *c)
{
    if (!c || !c->log_buf || c->log_pos <= c->log_flushed) return;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    UNICODE_STRING u;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK isb;
    HANDLE fh = NULL;
    RtlInitUnicodeString(&u, L"\\??\\C:\\Users\\Public\\socrates_modem_drv.log");
    InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    ULONG disp = c->log_started ? FILE_OPEN_IF : FILE_OVERWRITE_IF;
    ULONG access = c->log_started ? (FILE_APPEND_DATA | SYNCHRONIZE) : (GENERIC_WRITE | SYNCHRONIZE);
    if (NT_SUCCESS(ZwCreateFile(&fh, access, &oa, &isb, NULL,
                                FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE, disp,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH | FILE_NON_DIRECTORY_FILE,
                                NULL, 0))) {
        uint32_t delta = c->log_pos - c->log_flushed;
        LARGE_INTEGER off;
        off.QuadPart = 0;
        NTSTATUS st = ZwWriteFile(fh, NULL, NULL, NULL, &isb, c->log_buf + c->log_flushed, delta,
                                  c->log_started ? NULL : &off, NULL);
        if (NT_SUCCESS(st)) {
            c->log_flushed = c->log_pos;
            c->log_started = 1;
        }
        ZwClose(fh);
    }
}

/* ============================================================================
 * Low-level ARM64 MMIO, Cache, Delay, and SCM Helpers
 * ========================================================================== */
static uint16_t le16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)le16(p) | ((uint32_t)le16(p + 2) << 16); }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v & 0xffu); p[1] = (uint8_t)((v >> 8) & 0xffu); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

static void sleep_ms(uint32_t ms)
{
    LARGE_INTEGER iv;
    iv.QuadPart = -(LONGLONG)ms * 10000LL;
    (void)KeDelayExecutionThread(KernelMode, FALSE, &iv);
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

static void unmap_io(volatile uint8_t **va, SIZE_T sz)
{
    if (va && *va) {
        MmUnmapIoSpace((PVOID)(*va), sz);
        *va = NULL;
    }
}

static uint32_t rd32(const volatile uint8_t *b, uint32_t off)
{
    return (uint32_t)QcomMmioRd32((const volatile VOID *)(b + off));
}

static void wr32(volatile uint8_t *b, uint32_t off, uint32_t v)
{
    QcomMmioWr32((volatile VOID *)(b + off), v);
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

static void copy_to_io64(volatile uint8_t *dst, const void *src, size_t n)
{
    size_t i = 0;
    const uint8_t *s = (const uint8_t *)src;
    if (((uintptr_t)dst & 7u) == 0u && ((uintptr_t)s & 7u) == 0u) {
        volatile uint64_t *d64 = (volatile uint64_t *)dst;
        const uint64_t *s64 = (const uint64_t *)s;
        for (; i + 8u <= n; i += 8u) d64[i >> 3] = s64[i >> 3];
    }
    for (; i < n; ++i) dst[i] = s[i];
}

static void zero_io64(volatile uint8_t *dst, size_t n)
{
    size_t i = 0;
    if (((uintptr_t)dst & 7u) == 0u) {
        volatile uint64_t *d64 = (volatile uint64_t *)dst;
        for (; i + 8u <= n; i += 8u) d64[i >> 3] = 0ULL;
    }
    for (; i < n; ++i) dst[i] = 0u;
}

static void dcache_civac_range(const void *va, size_t len)
{
    uintptr_t p = ((uintptr_t)va) & ~(uintptr_t)63u;
    uintptr_t end = (uintptr_t)va + len;
    __asm__ __volatile__("dsb sy" ::: "memory");
    for (; p < end; p += 64u) {
        __asm__ __volatile__("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ __volatile__("dsb sy" ::: "memory");
}

static int scm_call_regs(radio_scm_regs *regs)
{
    ULONGLONG saved[8];
    for (int i = 0; i < 8; ++i) saved[i] = regs->x[i];
    uint32_t busy = 0u;
    for (uint32_t iter = 0u; iter < 10000u; ++iter) {
        ULONGLONG r[8];
        for (int i = 0; i < 8; ++i) r[i] = regs->x[i];
        QcomSmcCall(r);
        for (int i = 0; i < 8; ++i) regs->x[i] = r[i];
        if (r[0] == RADIO_SCM_INTERRUPTED) {
            regs->x[0] = RADIO_SCM_INTERRUPTED;
            continue;
        }
        if ((int64_t)r[0] == -12LL && busy < 20u) {
            busy++;
            sleep_ms(30u);
            for (int i = 0; i < 8; ++i) regs->x[i] = saved[i];
            continue;
        }
        return (r[0] == 0ULL && r[1] == 0ULL) ? 1 : 0;
    }
    return 0;
}

/* ============================================================================
 * IPCC Callback, SMEM, SMP2P, RPMh TCS 2, AOSS QMP
 * ========================================================================== */
static VOID NTAPI ModemIpccCallback(PVOID ctx, PVOID arg1, PVOID arg2)
{
    SOCRATES_MODEM_CTX *c = (SOCRATES_MODEM_CTX *)ctx;
    ULONG mask = (ULONG)(ULONG_PTR)arg1;
    (void)arg2;
    if (!c) return;
    if (mask & 1u) InterlockedIncrement(&c->ipcc_glink_cnt);
    if (mask & 2u) InterlockedIncrement(&c->ipcc_smp2p_cnt);
    KeSetEvent(&c->ipcc_event, IO_NO_INCREMENT, FALSE);
}

static void ipcc_ring_mpss(volatile uint8_t *ipcc, uint32_t sig)
{
    if (!ipcc) return;
    __asm__ __volatile__("dmb sy" ::: "memory");
    wr32(ipcc, IPCC_SEND_ID_OFF, (IPCC_CLIENT_MPSS << 16) | (sig & 0xffffu));
}

static int smem_find_ptable(const volatile uint8_t *smem, uint16_t h0, uint16_t h1,
                            uint32_t *out_off, uint32_t *out_sz)
{
    uint8_t tail[SZ_SMEM_TAIL];
    copy_from_io(tail, smem + (SZ_SMEM - SZ_SMEM_TAIL), SZ_SMEM_TAIL);
    radio_smem_partition part;
    if (!radio_smem_find_partition(tail, SZ_SMEM_TAIL, SZ_SMEM, h0, h1, &part)) return 0;
    if (part.offset >= SZ_SMEM || part.size > SZ_SMEM - part.offset) return 0;
    *out_off = part.offset;
    *out_sz = part.size;
    return 1;
}

static int smem_find_item(const volatile uint8_t *smem, uint16_t h0, uint16_t h1,
                          uint16_t item_id, uint32_t *out_off, uint32_t *out_sz)
{
    uint32_t poff = 0u, psz = 0u;
    if (!smem_find_ptable(smem, h0, h1, &poff, &psz)) return 0;
    uint8_t pm[4];
    copy_from_io(pm, smem + poff, 4u);
    if (pm[0] != '$' || pm[1] != 'P' || pm[2] != 'R' || pm[3] != 'T') return 0;
    uint32_t free_uncached = rd32(smem, poff + 12u);
    if (free_uncached > psz) free_uncached = psz;
    uint32_t cur = 32u;
    for (uint32_t n = 0u; n < 256u && cur + 16u <= free_uncached; ++n) {
        uint32_t w0 = rd32(smem, poff + cur + 0u);
        uint32_t sz = rd32(smem, poff + cur + 4u);
        uint32_t w2 = rd32(smem, poff + cur + 8u);
        uint16_t canary = (uint16_t)(w0 & 0xffffu);
        uint16_t id = (uint16_t)(w0 >> 16);
        uint16_t pad_d = (uint16_t)(w2 & 0xffffu);
        uint16_t pad_h = (uint16_t)(w2 >> 16);
        if (canary != SMEM_CANARY || sz > free_uncached - (cur + 16u + pad_h)) break;
        if (id == item_id) {
            *out_off = poff + cur + 16u + pad_h;
            *out_sz = (sz >= pad_d) ? (sz - pad_d) : sz;
            return 1;
        }
        cur += 16u + pad_h + sz;
    }
    return 0;
}

static int smem_alloc_item(volatile uint8_t *smem, uint16_t h0, uint16_t h1,
                           uint16_t item_id, uint32_t req_sz,
                           uint32_t *out_off, uint32_t *out_sz)
{
    if (smem_find_item(smem, h0, h1, item_id, out_off, out_sz)) return 1;
    uint32_t poff = 0u, psz = 0u;
    if (!smem_find_ptable(smem, h0, h1, &poff, &psz)) return 0;

    volatile uint8_t *mtx = map_io(PA_TCSR_MUTEX3, SZ_TCSR_MUTEX);
    if (!mtx) return 0;
    int locked = 0;
    for (int t = 0; t < 2000; ++t) {
        wr32(mtx, 0u, 1u);
        __asm__ __volatile__("dmb sy" ::: "memory");
        if (rd32(mtx, 0u) == 1u) { locked = 1; break; }
        KeStallExecutionProcessor(5u);
    }
    if (!locked) { unmap_io(&mtx, SZ_TCSR_MUTEX); return 0; }

    int ok = 0;
    if (smem_find_item(smem, h0, h1, item_id, out_off, out_sz)) {
        ok = 1;
    } else {
        uint32_t fu = rd32(smem, poff + 12u);
        uint32_t fc = rd32(smem, poff + 16u);
        uint32_t aligned = (req_sz + 7u) & ~7u;
        uint16_t pad_d = (uint16_t)(aligned - req_sz);
        if (fu >= 32u && fc <= psz && fu <= fc && (fc - fu) >= (16u + aligned)) {
            for (uint32_t i = 0; i < aligned; i += 4u) wr32(smem, poff + fu + 16u + i, 0u);
            wr32(smem, poff + fu + 0u, (uint32_t)SMEM_CANARY | ((uint32_t)item_id << 16));
            wr32(smem, poff + fu + 4u, aligned);
            wr32(smem, poff + fu + 8u, (uint32_t)pad_d);
            wr32(smem, poff + fu + 12u, 0u);
            __asm__ __volatile__("dmb sy" ::: "memory");
            wr32(smem, poff + 12u, fu + 16u + aligned);
            __asm__ __volatile__("dmb sy" ::: "memory");
            *out_off = poff + fu + 16u;
            *out_sz = req_sz;
            ok = 1;
        }
    }
    __asm__ __volatile__("dmb sy" ::: "memory");
    wr32(mtx, 0u, 0u);
    __asm__ __volatile__("dmb sy" ::: "memory");
    unmap_io(&mtx, SZ_TCSR_MUTEX);
    return ok;
}

static int init_mpss_smp2p_out(volatile uint8_t *smem, volatile uint8_t *ipcc)
{
    uint32_t off = 0u, sz = 0u;
    if (!smem_alloc_item(smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_SMP2P_OUT, SMP2P_BYTES, &off, &sz))
        return 0;
    if (sz < 64u) return 0;
    if (rd32(smem, off + 0u) != SMP2P_MAGIC) {
        for (uint32_t i = 0; i < SMP2P_BYTES; i += 4u) wr32(smem, off + i, 0u);
        wr32(smem, off + 0u, SMP2P_MAGIC);
        wr32(smem, off + 4u, 1u | (1u << 8)); /* ver=1, FEATURE_SSR_ACK(bit 8) */
        wr32(smem, off + 8u, (uint32_t)SMEM_HOST_APPS | ((uint32_t)SMEM_HOST_MPSS << 16));
        wr32(smem, off + 12u, 16u);
        wr32(smem, off + 16u, 0u);
    }
    uint32_t cnt = (rd32(smem, off + 12u) >> 16) & 0xffffu;
    int found = 0;
    for (uint32_t i = 0; i < cnt && i < 16u; ++i) {
        char nm[16];
        copy_from_io(nm, smem + off + 20u + i * 20u, 16u);
        if (memcmp(nm, "master-kernel\0", 14u) == 0) {
            wr32(smem, off + 20u + i * 20u + 16u, 0u);
            found = 1;
            break;
        }
    }
    if (!found && cnt < 16u) {
        uint32_t eoff = off + 20u + cnt * 20u;
        char nm[16];
        memset(nm, 0, sizeof(nm));
        memcpy(nm, "master-kernel", 13u);
        copy_to_io(smem + eoff, nm, 16u);
        wr32(smem, eoff + 16u, 0u);
        cnt++;
        wr32(smem, off + 12u, 16u | (cnt << 16));
    }
    /* Also ensure "ipa" entry exists for IPA clock-query handshake (bit0=valid, bit1=enabled) */
    int found_ipa = 0;
    for (uint32_t i = 0; i < cnt && i < 16u; ++i) {
        char nm[16];
        copy_from_io(nm, smem + off + 20u + i * 20u, 16u);
        if (memcmp(nm, "ipa\0", 4u) == 0) {
            wr32(smem, off + 20u + i * 20u + 16u, 0u);
            found_ipa = 1;
            break;
        }
    }
    if (!found_ipa && cnt < 16u) {
        uint32_t eoff = off + 20u + cnt * 20u;
        char nm[16];
        memset(nm, 0, sizeof(nm));
        memcpy(nm, "ipa", 3u);
        copy_to_io(smem + eoff, nm, 16u);
        wr32(smem, eoff + 16u, 0u);
        cnt++;
        wr32(smem, off + 12u, 16u | (cnt << 16));
    }
    ipcc_ring_mpss(ipcc, IPCC_SIG_SMP2P);
    return 1;
}

static int read_smp2p_entry(const volatile uint8_t *smem, uint16_t item_id,
                            const char *entry_name, uint32_t *out_val)
{
    uint32_t off = 0u, sz = 0u;
    if (!smem_find_item(smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, item_id, &off, &sz)) return 0;
    if (sz < 20u || rd32(smem, off + 0u) != SMP2P_MAGIC) return 0;
    uint32_t cnt = (rd32(smem, off + 12u) >> 16) & 0xffffu;
    size_t nlen = strlen(entry_name);
    for (uint32_t i = 0; i < cnt && i < 16u && (20u + (i + 1u) * 20u) <= sz; ++i) {
        char nm[17];
        copy_from_io(nm, smem + off + 20u + i * 20u, 16u);
        nm[16] = '\0';
        if (memcmp(nm, entry_name, nlen + 1u) == 0) {
            *out_val = rd32(smem, off + 20u + i * 20u + 16u);
            return 1;
        }
    }
    return 0;
}

static void service_smp2p_ack(volatile uint8_t *smem, volatile uint8_t *ipcc)
{
    uint32_t in_off = 0u, in_sz = 0u, out_off = 0u, out_sz = 0u;
    if (!smem_find_item(smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_SMP2P_IN, &in_off, &in_sz)) return;
    if (!smem_find_item(smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_SMP2P_OUT, &out_off, &out_sz)) return;
    if (rd32(smem, in_off) != SMP2P_MAGIC || rd32(smem, out_off) != SMP2P_MAGIC) return;
    uint32_t in_flags = rd32(smem, in_off + 16u);
    uint32_t out_flags = rd32(smem, out_off + 16u);
    if ((in_flags & 1u) != ((out_flags >> 1) & 1u)) {
        out_flags ^= 2u;
        wr32(smem, out_off + 16u, out_flags);
        ipcc_ring_mpss(ipcc, IPCC_SIG_SMP2P);
    }
}

static int request_mpss_smp2p_stop(SOCRATES_MODEM_CTX *c)
{
    if (!c->smem || !c->ipcc) return 0;
    uint32_t off = 0u, sz = 0u;
    if (!smem_find_item(c->smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_SMP2P_OUT, &off, &sz)) return 0;
    if (sz < 40u || rd32(c->smem, off) != SMP2P_MAGIC) return 0;
    uint32_t val = rd32(c->smem, off + 36u);
    wr32(c->smem, off + 36u, val | 1u);
    ipcc_ring_mpss(c->ipcc, IPCC_SIG_SMP2P);
    int acked = 0;
    uint32_t last_sv = 0u;
    for (uint32_t w = 0u; w < 200u; ++w) {
        service_smp2p_ack(c->smem, c->ipcc);
        uint32_t sv = 0u;
        if (read_smp2p_entry(c->smem, SMEM_SMP2P_IN, "slave-kernel", &sv)) {
            last_sv = sv;
            if ((sv & (1u << 3)) || (sv & (1u << 7))) {
                acked = 1;
                break;
            }
        }
        sleep_ms(10u);
    }
    wr32(c->smem, off + 36u, val & ~1u);
    ipcc_ring_mpss(c->ipcc, IPCC_SIG_SMP2P);
    mlog_str(c, "[TD] SMP2P stop acked="); mlog_u32(c, (uint32_t)acked);
    mlog_str(c, " sv="); mlog_hex64(c, last_sv); mlog_str(c, "\r\n");
    mlog_flush(c);
    return acked;
}

static int poll_mask_ms(const volatile uint8_t *base, uint32_t off,
                        uint32_t mask, uint32_t expect, uint32_t max_ms)
{
    for (uint32_t i = 0u; i <= max_ms; ++i) {
        if ((rd32(base, off) & mask) == expect) return 1;
        if (i < max_ms) sleep_ms(1u);
    }
    return 0;
}

#include "socrates_ipa.h"

static int modem_bridge_ctrl_fn(void *modem_ctx, uint32_t cmd, SOCRATES_WWAN_STATE *state);

static int modem_bridge_tx_fn(void *modem_ctx, uint8_t mux_id, const uint8_t *ip_pkt, uint32_t ip_len)
{
    SOCRATES_MODEM_CTX *c = (SOCRATES_MODEM_CTX *)modem_ctx;
    if (!c || !c->ipa || !c->ipa->gsi_ready || !c->wwan_radio_sw_on) return 0;
    return ipa_send_qmap_tx(c->ipa_gsi, c->ipa, &c->ipa_st, mux_id, ip_pkt, ip_len);
}

static int modem_bridge_rx_dispatch(void *ctx, uint8_t mux_id, const uint8_t *ip_pkt, uint32_t ip_len)
{
    SOCRATES_MODEM_CTX *c = (SOCRATES_MODEM_CTX *)ctx;
    if (!c) return 0;
    KIRQL irql;
    KeAcquireSpinLock(&c->net_bridge_lock, &irql);
    SOCRATES_NET_RX_FN rx_fn = c->net_rx_fn;
    void *net_ctx = c->net_rx_ctx;
    if (rx_fn && net_ctx) InterlockedIncrement(&c->net_rx_in_flight);
    KeReleaseSpinLock(&c->net_bridge_lock, irql);
    if (!rx_fn || !net_ctx) return 0;
    rx_fn(net_ctx, mux_id, ip_pkt, ip_len);
    InterlockedDecrement(&c->net_rx_in_flight);
    return 1;
}

static VOID modem_net_bridge_cb(PVOID CallbackContext, PVOID Argument1, PVOID Argument2)
{
    UNREFERENCED_PARAMETER(Argument2);
    SOCRATES_MODEM_CTX *c = (SOCRATES_MODEM_CTX *)CallbackContext;
    SOCRATES_NET_BRIDGE_MSG *msg = (SOCRATES_NET_BRIDGE_MSG *)Argument1;
    if (!c || !msg || msg->magic != SOCRATES_NET_BRIDGE_MAGIC) return;

    if (msg->op == SOCRATES_NET_OP_ATTACH) {
        KIRQL irql;
        KeAcquireSpinLock(&c->net_bridge_lock, &irql);
        c->net_rx_fn = msg->rx_fn;
        c->net_rx_ctx = msg->net_ctx;
        KeReleaseSpinLock(&c->net_bridge_lock, irql);
        msg->tx_fn = modem_bridge_tx_fn;
        msg->ctrl_fn = modem_bridge_ctrl_fn;
        msg->modem_ctx = c;
        msg->attached = 1u;
        mlog_str(c, "[NET] SocratesNet attached to IPA data bridge\r\n");
        mlog_flush(c);
    } else if (msg->op == SOCRATES_NET_OP_DETACH) {
        KIRQL irql;
        KeAcquireSpinLock(&c->net_bridge_lock, &irql);
        if (c->net_rx_ctx == msg->net_ctx) {
            c->net_rx_fn = NULL;
            c->net_rx_ctx = NULL;
        }
        KeReleaseSpinLock(&c->net_bridge_lock, irql);
        while (InterlockedCompareExchange(&c->net_rx_in_flight, 0, 0) > 0) {
            YieldProcessor();
        }
        mlog_str(c, "[NET] SocratesNet detached from IPA data bridge\r\n");
        mlog_flush(c);
    }
}

static void modem_net_bridge_init(SOCRATES_MODEM_CTX *c)
{
    UNICODE_STRING cb_name;
    OBJECT_ATTRIBUTES oa;
    RtlInitUnicodeString(&cb_name, SOCRATES_NET_CALLBACK_NAME);
    InitializeObjectAttributes(&oa, &cb_name, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    if (!NT_SUCCESS(ExCreateCallback(&c->net_cb_obj, &oa, TRUE, TRUE))) {
        InitializeObjectAttributes(&oa, &cb_name, OBJ_CASE_INSENSITIVE, NULL, NULL);
        if (!NT_SUCCESS(ExCreateCallback(&c->net_cb_obj, &oa, TRUE, TRUE))) return;
    }
    c->net_cb_reg = ExRegisterCallback(c->net_cb_obj, modem_net_bridge_cb, c);

    SOCRATES_NET_BRIDGE_MSG msg;
    memset(&msg, 0, sizeof(msg));
    msg.magic = SOCRATES_NET_BRIDGE_MAGIC;
    msg.op = SOCRATES_NET_OP_MODEM_UP;
    msg.tx_fn = modem_bridge_tx_fn;
    msg.ctrl_fn = modem_bridge_ctrl_fn;
    msg.modem_ctx = c;
    ExNotifyCallback(c->net_cb_obj, &msg, NULL);
    if (msg.attached && msg.rx_fn && msg.net_ctx) {
        KIRQL irql;
        KeAcquireSpinLock(&c->net_bridge_lock, &irql);
        c->net_rx_fn = msg.rx_fn;
        c->net_rx_ctx = msg.net_ctx;
        KeReleaseSpinLock(&c->net_bridge_lock, irql);
        mlog_str(c, "[NET] bound existing SocratesNet adapter\r\n");
    }
}

static void modem_net_bridge_teardown(SOCRATES_MODEM_CTX *c)
{
    if (c->net_cb_obj) {
        SOCRATES_NET_BRIDGE_MSG msg;
        memset(&msg, 0, sizeof(msg));
        msg.magic = SOCRATES_NET_BRIDGE_MAGIC;
        msg.op = SOCRATES_NET_OP_MODEM_DOWN;
        msg.modem_ctx = c;
        ExNotifyCallback(c->net_cb_obj, &msg, NULL);
    }
    KIRQL irql;
    KeAcquireSpinLock(&c->net_bridge_lock, &irql);
    c->net_rx_fn = NULL;
    c->net_rx_ctx = NULL;
    KeReleaseSpinLock(&c->net_bridge_lock, irql);
    while (InterlockedCompareExchange(&c->net_rx_in_flight, 0, 0) > 0) {
        YieldProcessor();
    }
    if (c->net_cb_reg) { ExUnregisterCallback(c->net_cb_reg); c->net_cb_reg = NULL; }
    if (c->net_cb_obj) { ObDereferenceObject(c->net_cb_obj); c->net_cb_obj = NULL; }
}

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

static int do_mp_assign(uint64_t addr, uint64_t size,
                        const uint32_t *src_vms, uint32_t src_cnt,
                        const radio_scm_dest_vm_perm *dst, uint32_t dst_cnt,
                        uint64_t *out_r0, uint64_t *out_r1)
{
    PHYSICAL_ADDRESS lo = { .QuadPart = 0 }, hi = { .QuadPart = 0xFFFFFFFFLL }, bd = { .QuadPart = 0 };
    uint8_t *scratch = (uint8_t *)MmAllocateContiguousMemorySpecifyCache(4096u, lo, hi, bd, MmCached);
    if (!scratch) return 0;
    memset(scratch, 0, 4096u);
    uint64_t base_pa = (uint64_t)MmGetPhysicalAddress(scratch).QuadPart;

    radio_scm_memprot_region *reg = (radio_scm_memprot_region *)(scratch + 0u);
    uint32_t *src_b = (uint32_t *)(scratch + 64u);
    radio_scm_dest_vm_perm *dst_b = (radio_scm_dest_vm_perm *)(scratch + 128u);
    radio_scm_ext_args *ext = (radio_scm_ext_args *)(scratch + 256u);

    reg->addr = addr;
    reg->size = size;
    for (uint32_t i = 0; i < src_cnt; ++i) src_b[i] = src_vms[i];
    for (uint32_t i = 0; i < dst_cnt; ++i) dst_b[i] = dst[i];

    radio_scm_regs regs;
    if (!radio_scm_build_mp_assign(base_pa + 0u, sizeof(*reg),
                                   base_pa + 64u, src_cnt * sizeof(uint32_t),
                                   base_pa + 128u, dst_cnt * sizeof(*dst),
                                   base_pa + 256u, ext, &regs)) {
        MmFreeContiguousMemorySpecifyCache(scratch, 4096u, MmCached);
        return 0;
    }
    dcache_civac_range(scratch, 512u);
    int ok = scm_call_regs(&regs);
    if (out_r0) *out_r0 = regs.x[0];
    if (out_r1) *out_r1 = regs.x[1];
    MmFreeContiguousMemorySpecifyCache(scratch, 4096u, MmCached);
    return ok;
}

/* ============================================================================
 * File Reading & PIL Split-ELF Loader
 * ========================================================================== */
static int read_entire_file(const WCHAR *path, uint8_t *dst, uint32_t max_bytes, uint32_t *out_bytes)
{
    UNICODE_STRING u;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK isb;
    HANDLE fh = NULL;
    RtlInitUnicodeString(&u, path);
    InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&fh, GENERIC_READ | SYNCHRONIZE, &oa, &isb, NULL, 0,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                                 FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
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
        if (!NT_SUCCESS(st) || got == 0u) break;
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

static int load_pil_image(SOCRATES_MODEM_CTX *c, const WCHAR *dir, const WCHAR *stem,
                          uint32_t pas_id, uint64_t carve_pa, uint32_t carve_sz,
                          PVOID *out_meta_va, SIZE_T *out_meta_sz)
{
    WCHAR path[260];
    build_fw_path(path, dir, stem, -1);
    uint8_t *mdt = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 65536u, TAG_MODEM);
    if (!mdt) return 0;
    uint32_t mdt_len = 0u;
    if (!read_entire_file(path, mdt, 65536u, &mdt_len)) {
        ExFreePoolWithTag(mdt, TAG_MODEM);
        return 0;
    }
    RadioPlan plan;
    if (!radio_plan(mdt, mdt_len, (uint32_t)carve_pa, carve_sz, &plan)) {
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
    mlog_str(c, "[PIL] INIT("); mlog_u32(c, pas_id); mlog_str(c, ") r0="); mlog_hex64(c, regs.x[0]); mlog_str(c, "\r\n");
    if (!ok) {
        MmFreeContiguousMemorySpecifyCache(meta_va, meta_sz, MmNonCached);
        ExFreePoolWithTag(mdt, TAG_MODEM);
        return 0;
    }

    if (plan.relocatable) {
        uint64_t setup_len = ((uint64_t)plan.extent + 0xfffULL) & ~0xfffULL;
        radio_pas_build_mem_setup(pas_id, carve_pa, setup_len, &regs);
        ok = scm_call_regs(&regs);
        if (!ok) {
            MmFreeContiguousMemorySpecifyCache(meta_va, meta_sz, MmNonCached);
            ExFreePoolWithTag(mdt, TAG_MODEM);
            return 0;
        }
    }

    uint8_t *io_buf = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 262144u, TAG_MODEM);
    if (!io_buf) {
        MmFreeContiguousMemorySpecifyCache(meta_va, meta_sz, MmNonCached);
        ExFreePoolWithTag(mdt, TAG_MODEM);
        return 0;
    }

    int load_ok = 1;
    for (uint32_t i = 0; i < plan.count && load_ok; ++i) {
        RadioSegment *seg = &plan.segments[i];
        HANDLE sh = NULL;
        if (seg->file_bytes > 0u) {
            build_fw_path(path, dir, stem, (int)seg->index);
            UNICODE_STRING u;
            OBJECT_ATTRIBUTES oa;
            IO_STATUS_BLOCK isb;
            RtlInitUnicodeString(&u, path);
            InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
            if (!NT_SUCCESS(ZwCreateFile(&sh, GENERIC_READ | SYNCHRONIZE, &oa, &isb, NULL, 0,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                                         FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
                load_ok = 0;
                break;
            }
        }
        uint32_t done = 0u;
        while (done < seg->mem_bytes && load_ok) {
            uint32_t span = seg->mem_bytes - done;
            if (span > 0x400000u) span = 0x400000u;
            uint64_t cur_pa = carve_pa + (uint64_t)seg->offset + (uint64_t)done;
            uint64_t map_pa = cur_pa & ~0xfffULL;
            uint32_t lead = (uint32_t)(cur_pa - map_pa);
            SIZE_T map_sz = ((SIZE_T)lead + (SIZE_T)span + 0xfffu) & ~(SIZE_T)0xfffu;
            volatile uint8_t *dst = map_io_wc(map_pa, map_sz);
            if (!dst) { load_ok = 0; break; }

            uint32_t pos = 0u;
            while (pos < span) {
                uint32_t seg_off = done + pos;
                if (seg_off < seg->file_bytes) {
                    uint32_t want = seg->file_bytes - seg_off;
                    if (want > span - pos) want = span - pos;
                    if (want > 262144u) want = 262144u;
                    IO_STATUS_BLOCK isb;
                    LARGE_INTEGER foff;
                    foff.QuadPart = (LONGLONG)seg_off;
                    NTSTATUS st = ZwReadFile(sh, NULL, NULL, NULL, &isb, io_buf, want, &foff, NULL);
                    uint32_t got = (uint32_t)isb.Information;
                    if (!NT_SUCCESS(st) || got == 0u) { load_ok = 0; break; }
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
 * GLINK IPCRTR + QRTR v1 Transport
 * ========================================================================== */
static uint32_t glink_rx_avail(SOCRATES_MODEM_CTX *c)
{
    uint32_t h = *c->rx_head, t = *c->rx_tail;
    if (h >= c->rx_len || t >= c->rx_len) return 0u;
    return (h >= t) ? (h - t) : (c->rx_len - t + h);
}

static void glink_rx_peek(SOCRATES_MODEM_CTX *c, void *dst, uint32_t off, uint32_t n)
{
    uint32_t pos = (*c->rx_tail + off) % c->rx_len;
    uint8_t *d = (uint8_t *)dst;
    uint32_t first = c->rx_len - pos;
    if (first > n) first = n;
    copy_from_io(d, c->rx_fifo + pos, first);
    if (n > first) copy_from_io(d + first, c->rx_fifo, n - first);
}

static void glink_rx_adv(SOCRATES_MODEM_CTX *c, uint32_t n)
{
    uint32_t t = (*c->rx_tail + n) % c->rx_len;
    __asm__ __volatile__("dmb sy" ::: "memory");
    *c->rx_tail = t;
    __asm__ __volatile__("dmb sy" ::: "memory");
    ipcc_ring_mpss(c->ipcc, IPCC_SIG_GLINK);
}

static int glink_tx_raw(SOCRATES_MODEM_CTX *c, const void *h, uint32_t hl,
                        const void *p, uint32_t pl)
{
    uint32_t pad = (8u - ((hl + pl) & 7u)) & 7u;
    uint32_t tot = hl + pl + pad;
    uint32_t head = *c->tx_head, tail = *c->tx_tail;
    if (head >= c->tx_len || tail >= c->tx_len) return 0;
    uint32_t used = (head >= tail) ? (head - tail) : (c->tx_len - tail + head);
    if (tot + 8u >= c->tx_len - used) return 0;
    uint32_t pos = head;
    const uint8_t *parts[2] = { (const uint8_t *)h, (const uint8_t *)p };
    uint32_t lens[2] = { hl, pl };
    for (int k = 0; k < 2; ++k) {
        if (!parts[k] || !lens[k]) continue;
        uint32_t f = c->tx_len - pos;
        if (f > lens[k]) f = lens[k];
        copy_to_io(c->tx_fifo + pos, parts[k], f);
        pos = (pos + f) % c->tx_len;
        if (lens[k] > f) {
            copy_to_io(c->tx_fifo + pos, parts[k] + f, lens[k] - f);
            pos = (pos + (lens[k] - f)) % c->tx_len;
        }
    }
    for (uint32_t z = 0; z < pad; ++z) {
        c->tx_fifo[pos] = 0u;
        pos = (pos + 1u) % c->tx_len;
    }
    __asm__ __volatile__("dmb sy" ::: "memory");
    *c->tx_head = pos;
    __asm__ __volatile__("dmb sy" ::: "memory");
    ipcc_ring_mpss(c->ipcc, IPCC_SIG_GLINK);
    return 1;
}

static void glink_send8(SOCRATES_MODEM_CTX *c, uint16_t cmd, uint16_t p1, uint32_t p2)
{
    uint8_t b[8];
    put16(b + 0, cmd); put16(b + 2, p1); put32(b + 4, p2);
    (void)glink_tx_raw(c, b, 8u, NULL, 0u);
}

static void glink_send_intent(SOCRATES_MODEM_CTX *c, uint32_t sz)
{
    if (c->liid_cnt >= MAX_LIIDS) return;
    uint8_t *buf = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sz, TAG_MODEM);
    if (!buf) return;
    uint32_t idx = c->liid_cnt++;
    c->liid_id[idx] = idx + 1u;
    c->liid_sz[idx] = sz;
    c->liid_off[idx] = 0u;
    c->liid_buf[idx] = buf;
    uint8_t pkt[16];
    put16(pkt + 0, GLINK_CMD_INTENT);
    put16(pkt + 2, c->lcid);
    put32(pkt + 4, 1u);
    put32(pkt + 8, sz);
    put32(pkt + 12, c->liid_id[idx]);
    (void)glink_tx_raw(c, pkt, 16u, NULL, 0u);
}

static int glink_send_data(SOCRATES_MODEM_CTX *c, const uint8_t *data, uint32_t len)
{
    int ri = -1;
    for (uint32_t i = 0; i < c->riid_cnt; ++i) {
        if (!c->riid_used[i] && c->riid_sz[i] >= len) { ri = (int)i; break; }
    }
    if (ri < 0) return 0;
    c->riid_used[ri] = 1u;
    uint8_t hdr[16];
    put16(hdr + 0, GLINK_CMD_TX_DATA);
    put16(hdr + 2, c->lcid);
    put32(hdr + 4, c->riid_id[ri]);
    put32(hdr + 8, len);
    put32(hdr + 12, 0u);
    return glink_tx_raw(c, hdr, 16u, data, len);
}

static int qrtr_emit(SOCRATES_MODEM_CTX *c, uint32_t type, uint32_t from_port,
                     uint32_t dst_node, uint32_t dst_port,
                     const uint8_t *body, uint32_t len)
{
    uint8_t *pkt = c->qrtr_tx_buf;
    uint32_t padded = (len + 3u) & ~3u;
    if (QRTR_HDR_BYTES + padded > sizeof(c->qrtr_tx_buf)) return 0;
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
    if (!glink_send_data(c, pkt, QRTR_HDR_BYTES + padded)) return 0;
    c->qrtr_tx_pkts++;
    return 1;
}

static void qrtr_send_ctrl(SOCRATES_MODEM_CTX *c, uint32_t cmd, uint32_t dst_node,
                           uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3)
{
    uint8_t body[QRTR_CTRL_BYTES];
    put32(body + 0, cmd); put32(body + 4, w0); put32(body + 8, w1);
    put32(body + 12, w2); put32(body + 16, w3);
    (void)qrtr_emit(c, cmd, QRTR_PORT_CTRL, dst_node, QRTR_PORT_CTRL, body, sizeof(body));
}

static void qrtr_announce_local(SOCRATES_MODEM_CTX *c, uint32_t svc, uint32_t ins, uint32_t port)
{
    qrtr_send_ctrl(c, QRTR_TYPE_NEW_SERVER, c->remote_node, svc, ins, LOCAL_QRTR_NODE, port);
    if (c->remote_node != QRTR_NODE_BCAST) {
        qrtr_send_ctrl(c, QRTR_TYPE_NEW_SERVER, QRTR_NODE_BCAST, svc, ins, LOCAL_QRTR_NODE, port);
    }
}

/* ============================================================================
 * RAM-Only RMTFS (14), SERVLOC (0x40), and RAM+/readonly TFTP (4096) Servers
 * ========================================================================== */
static int rmtfs_match_path(const uint8_t *p, uint32_t len)
{
    while (len > 0u && p[len - 1u] == 0u) len--;
    static const char *const names[RADIO_NV_COUNT] = {
        "/boot/modem_fs1", "/boot/modem_fs2", "/boot/modem_fsg", "/boot/modem_fsc"
    };
    for (int id = 0; id < RADIO_NV_COUNT; ++id) {
        uint32_t nl = (uint32_t)strlen(names[id]);
        if (len == nl && memcmp(p, names[id], nl) == 0) return id;
        if (len == nl - 1u && memcmp(p, names[id] + 1, nl - 1u) == 0) return id;
    }
    return -1;
}

static void handle_rmtfs_qmi(SOCRATES_MODEM_CTX *c, uint32_t src_node, uint32_t src_port,
                             const uint8_t *req, uint32_t len)
{
    if (len < 7u || req[0] != 0u) return;
    uint16_t txn = le16(req + 1), msg = le16(req + 3), tlen = le16(req + 5);
    if (7u + tlen > len) return;
    c->rmtfs_reqs++;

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
    reply[0] = 2u; put16(reply + 1, txn); put16(reply + 3, msg);
    uint8_t err = 2u, extra_len = 0u;
    uint64_t extra_val = 0ULL;

    if (msg == 1u && f[1]) {
        int id = rmtfs_match_path(f[1], fs[1]);
        if (id >= 0) {
            if (!c->rmtfs_handles[id]) c->rmtfs_handles[id] = ++c->rmtfs_next_handle;
            extra_val = c->rmtfs_handles[id];
            extra_len = 4u;
            err = 0u;
        }
    } else if (f[1] && fs[1] == 4u) {
        uint32_t h = le32(f[1]);
        int id = -1;
        for (int i = 0; i < RADIO_NV_COUNT; ++i) {
            if (c->rmtfs_handles[i] == h && h != 0u) { id = i; break; }
        }
        if (id >= 0) {
            if (msg == 2u) {
                c->rmtfs_handles[id] = 0u; c->rmtfs_windows[id] = 0u; err = 0u;
            } else if (msg == 4u && f[2] && fs[2] == 4u) {
                uint32_t bytes = le32(f[2]);
                if (bytes > 0u && bytes <= RADIO_NV_WINDOW) {
                    c->rmtfs_windows[id] = bytes;
                    extra_val = (uint64_t)c->rmtfs_base_pa;
                    extra_len = 8u;
                    err = 0u;
                }
            } else if (msg == 5u) {
                extra_val = 0ULL; extra_len = 1u; err = 0u;
            } else if (msg == 3u && f[2] && fs[2] == 1u && f[3] && fs[3] >= 1u) {
                uint8_t dir = f[2][0];
                uint32_t cnt = f[3][0];
                if (cnt > 0u && cnt <= RADIO_NV_MAX_IO && fs[3] == 1u + 12u * cnt) {
                    uint32_t win = c->rmtfs_windows[id] ? c->rmtfs_windows[id] : RADIO_NV_WINDOW;
                    for (uint32_t k = 0; k < cnt; ++k) {
                        const uint8_t *v = f[3] + 1u + 12u * k;
                        uint32_t sec = le32(v + 0), addr = le32(v + 4), num = le32(v + 8);
                        if (addr < RADIO_NV_WINDOW) addr += c->rmtfs_base_pa;
                        c->rmtfs_io[k] = (radio_nv_iovec){ sec, addr, num };
                    }
                    if (dir == 1u) dcache_civac_range(c->nv_store.shared, RADIO_NV_WINDOW);
                    if (radio_store_transfer(&c->nv_store, (unsigned)id, c->rmtfs_base_pa,
                                             win, dir, c->rmtfs_io, cnt)) {
                        if (dir == 0u) {
                            dcache_civac_range(c->nv_store.shared, RADIO_NV_WINDOW);
                            c->rmtfs_reads++;
                        } else {
                            c->rmtfs_writes++;
                        }
                        err = 0u;
                    }
                }
            }
        }
    }

    if (err == 0u) c->rmtfs_ok++;
    uint16_t pay_len = (uint16_t)(7u + (extra_len ? (3u + extra_len) : 0u));
    put16(reply + 5, pay_len);
    reply[7] = 2u; put16(reply + 8, 4u);
    put16(reply + 10, err ? 1u : 0u); put16(reply + 12, err);
    if (extra_len) {
        reply[14] = 0x10u; put16(reply + 15, extra_len);
        for (uint8_t i = 0; i < extra_len; ++i) reply[17u + i] = (uint8_t)((extra_val >> (8u * i)) & 0xffu);
    }
    (void)qrtr_emit(c, QRTR_TYPE_DATA, PORT_RMTFS, src_node, src_port, reply, 7u + pay_len);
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
    for (; i < n && a[i]; ++i) if ((uint8_t)a[i] != b[i]) return 0;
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

static void handle_servloc_qmi(SOCRATES_MODEM_CTX *c, uint32_t src_node, uint32_t src_port,
                               const uint8_t *req, uint32_t len)
{
    c->servloc_reqs++;
    if (len < 7u || req[0] != 0u) return;
    uint16_t txn = le16(req + 1u), msgid = le16(req + 3u), qlen = le16(req + 5u);
    if (msgid != 0x0021u || (uint32_t)qlen > len - 7u) return;

    uint16_t name_sz = 0u, skip_sz = 0u;
    const uint8_t *name = radio_qmi_find_tlv(req, len, 0x01u, &name_sz);
    const uint8_t *skip = radio_qmi_find_tlv(req, len, 0x10u, &skip_sz);
    if (!name || name_sz > 64u || (skip && skip_sz != 4u)) return;
    while (name_sz > 0u && name[name_sz - 1u] == 0u) name_sz--;

    uint32_t first = skip ? le32(skip) : 0u;
    uint8_t out[512];
    memset(out, 0, sizeof(out));
    uint8_t *p = out + 7u;
    p[0] = 0x02u; put16(p + 1u, 4u); put32(p + 3u, 0u); p += 7u;

    uint32_t total = 0u, listed = 0u;
    uint8_t *entry = p + 14u;
    uint32_t dcnt = (uint32_t)(sizeof(kSocratesPdDomains) / sizeof(kSocratesPdDomains[0]));
    for (uint32_t i = 0u; i < dcnt; ++i) {
        if (!servloc_domain_provides(&kSocratesPdDomains[i], name, name_sz)) continue;
        uint32_t idx = total++;
        if (idx < first || listed >= 32u) continue;
        uint32_t n = (uint32_t)strlen(kSocratesPdDomains[i].domain);
        if (n > 64u) n = 64u;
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
        p[0] = 0x12u; put16(p + 1u, (uint16_t)(entry - p - 3u)); p[3] = (uint8_t)listed;
        p = entry;
    }
    out[0] = 2u; put16(out + 1u, txn); put16(out + 3u, msgid); put16(out + 5u, (uint16_t)(p - out - 7u));
    (void)qrtr_emit(c, QRTR_TYPE_DATA, PORT_SERVLOC, src_node, src_port, out, (uint32_t)(p - out));
}

/* TFTP Server */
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
    while (*s >= '0' && *s <= '9') { v = v * 10u + (uint32_t)(*s - '0'); s++; }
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

static int tftp_find_file(SOCRATES_MODEM_CTX *c, const char *path, int create)
{
    int empty = -1;
    for (int i = 0; i < (int)MAX_TFTP_FILES; ++i) {
        if (c->tftp_files[i].used) {
            if (tftp_ci_eq(c->tftp_files[i].path, path)) return i;
        } else if (empty < 0) empty = i;
    }
    if (!create || empty < 0) return -1;
    tftp_ram_file *f = &c->tftp_files[empty];
    memset(f, 0, sizeof(*f));
    f->used = 1;
    uint32_t i = 0u;
    while (path[i] && i + 1u < sizeof(f->path)) { f->path[i] = path[i]; i++; }
    f->path[i] = '\0';
    f->data = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, MAX_TFTP_FILE_BYTES, TAG_MODEM);
    if (!f->data) { f->used = 0; return -1; }
    f->cap = MAX_TFTP_FILE_BYTES;
    return empty;
}

static void tftp_close_sess(tftp_sess *s)
{
    if (s->ro_buf) { ExFreePoolWithTag(s->ro_buf, TAG_MODEM); s->ro_buf = NULL; }
    s->ro_size = 0u;
    s->active = 0;
}

static uint8_t *tftp_load_readonly_file(const char *path, uint32_t *out_sz)
{
    if (out_sz) *out_sz = 0u;
    if (memcmp(path, "/readonly/", 10u) != 0) return NULL;
    const char *rel = path + 1u;
    for (const char *p = rel; *p; ++p) {
        if (*p == '\\' || *p == ':' || (uint8_t)*p < 32u || (uint8_t)*p >= 127u) return NULL;
        if (p[0] == '.' && p[1] == '.') return NULL;
    }
    static const WCHAR prefix[] = L"\\??\\C:\\Windows\\System32\\drivers\\socrates_modem\\";
    WCHAR wpath[260];
    uint32_t wp = 0u;
    for (uint32_t i = 0u; prefix[i]; ++i) wpath[wp++] = prefix[i];
    for (const char *p = rel; *p && wp + 1u < 260u; ++p) {
        wpath[wp++] = (*p == '/') ? L'\\' : (WCHAR)(uint8_t)*p;
    }
    wpath[wp] = 0;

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

static void tftp_send_error(SOCRATES_MODEM_CTX *c, uint32_t from_port, uint32_t dst_node,
                            uint32_t dst_port, uint16_t code, const char *msg)
{
    uint8_t pkt[64];
    pkt[0] = 0u; pkt[1] = 5u; pkt[2] = (uint8_t)(code >> 8); pkt[3] = (uint8_t)(code & 0xffu);
    uint32_t p = 4u;
    while (*msg && p + 1u < sizeof(pkt)) pkt[p++] = (uint8_t)*msg++;
    pkt[p++] = 0u;
    (void)qrtr_emit(c, QRTR_TYPE_DATA, from_port, dst_node, dst_port, pkt, p);
}

static void tftp_send_ack(SOCRATES_MODEM_CTX *c, uint32_t from_port, uint32_t dst_node,
                          uint32_t dst_port, uint16_t blk)
{
    uint8_t ack[4] = { 0u, 4u, (uint8_t)(blk >> 8), (uint8_t)(blk & 0xffu) };
    (void)qrtr_emit(c, QRTR_TYPE_DATA, from_port, dst_node, dst_port, ack, 4u);
}

static void tftp_send_data_blk(SOCRATES_MODEM_CTX *c, uint32_t sess_idx)
{
    tftp_sess *s = &c->tftp_sessions[sess_idx];
    if (!s->active || s->is_write) return;
    const uint8_t *src = s->ro_buf ? s->ro_buf : ((s->file_idx >= 0) ? c->tftp_files[s->file_idx].data : NULL);
    if (!src) return;
    uint32_t rem = (s->offset < s->read_end) ? (s->read_end - s->offset) : 0u;
    uint32_t chunk = (rem > s->blksize) ? s->blksize : rem;
    uint8_t *pkt = c->tftp_pkt_buf;
    if (chunk + 4u > sizeof(c->tftp_pkt_buf)) chunk = sizeof(c->tftp_pkt_buf) - 4u;
    pkt[0] = 0u; pkt[1] = 3u;
    pkt[2] = (uint8_t)(s->next_blk >> 8); pkt[3] = (uint8_t)(s->next_blk & 0xffu);
    if (chunk > 0u) memcpy(pkt + 4u, src + s->offset, chunk);
    (void)qrtr_emit(c, QRTR_TYPE_DATA, PORT_TFTP_DATA_BASE + sess_idx, s->peer_node, s->peer_port, pkt, 4u + chunk);
    s->offset += chunk;
    if (chunk < s->blksize) s->eof_sent = 1;
}

static void handle_tftp_req(SOCRATES_MODEM_CTX *c, uint32_t src_node, uint32_t src_port,
                            const uint8_t *data, uint32_t size)
{
    c->tftp_reqs++;
    if (size < 4u) return;
    uint16_t op = (uint16_t)(((uint16_t)data[0] << 8) | data[1]);
    if (op != 1u && op != 2u) return;

    char path[96];
    uint32_t pos = 2u, pi = 0u;
    while (pos < size && data[pos] != 0u) {
        if (pi + 1u < sizeof(path)) path[pi++] = (data[pos] >= 32u && data[pos] < 127u) ? (char)data[pos] : '?';
        pos++;
    }
    path[pi] = '\0';
    if (pos < size) pos++;
    while (pos < size && data[pos] != 0u) pos++;
    if (pos < size) pos++;

    int has_seek = 0, has_unlink = 0;
    uint32_t req_seek = 0u;
    for (uint32_t scan = pos; scan < size; ) {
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

    int is_write = (op == 2u) ? 1 : 0;
    if (is_write && has_unlink) {
        int fi = tftp_find_file(c, path, 0);
        if (fi >= 0) {
            for (uint32_t si = 0u; si < MAX_TFTP_SESS; ++si) {
                if (c->tftp_sessions[si].active && c->tftp_sessions[si].file_idx == fi) {
                    tftp_close_sess(&c->tftp_sessions[si]);
                }
            }
            c->tftp_files[fi].used = 0; c->tftp_files[fi].size = 0u; c->tftp_files[fi].cap = 0u;
            if (c->tftp_files[fi].data) { ExFreePoolWithTag(c->tftp_files[fi].data, TAG_MODEM); c->tftp_files[fi].data = NULL; }
        }
        uint8_t oack[16] = { 0u, 6u, 'u','n','l','i','n','k', 0u, '0', 0u };
        (void)qrtr_emit(c, QRTR_TYPE_DATA, PORT_TFTP_DATA_BASE, src_node, src_port, oack, 11u);
        return;
    }

    int fidx = -1;
    uint8_t *ro_buf = NULL;
    uint32_t ro_size = 0u;
    if (is_write) {
        fidx = tftp_find_file(c, path, 1);
        if (fidx >= 0 && !has_seek) c->tftp_files[fidx].size = 0u;
    } else {
        fidx = tftp_find_file(c, path, 0);
        if (fidx < 0 && memcmp(path, "/readonly/", 10u) == 0) {
            ro_buf = tftp_load_readonly_file(path, &ro_size);
        }
    }
    if (fidx < 0 && !ro_buf) {
        tftp_send_error(c, PORT_TFTP_MPSS, src_node, src_port, 1u, "File not found");
        return;
    }

    int sidx = -1;
    for (int i = 0; i < (int)MAX_TFTP_SESS; ++i) if (!c->tftp_sessions[i].active) { sidx = i; break; }
    if (sidx < 0) sidx = (int)(c->tftp_reqs % MAX_TFTP_SESS);
    tftp_sess *s = &c->tftp_sessions[sidx];
    tftp_close_sess(s);
    memset(s, 0, sizeof(*s));
    s->active = 1; s->is_write = is_write; s->file_idx = fidx;
    s->ro_buf = ro_buf; s->ro_size = ro_size;
    s->peer_node = src_node; s->peer_port = src_port;
    s->blksize = 512u; s->next_blk = 1u;
    {
        uint32_t j = 0u;
        while (path[j] && j + 1u < sizeof(s->path)) { s->path[j] = path[j]; j++; }
        s->path[j] = '\0';
    }
    uint32_t file_sz = ro_buf ? ro_size : c->tftp_files[fidx].size;
    s->offset = has_seek ? req_seek : 0u;
    if (!is_write && s->offset > file_sz) s->offset = file_sz;
    s->read_end = file_sz;

    uint32_t max_riid = 1024u;
    for (uint32_t r = 0u; r < c->riid_cnt; ++r) if (c->riid_sz[r] > max_riid) max_riid = c->riid_sz[r];
    uint32_t max_bs = (max_riid > 64u) ? (max_riid - 64u) : 512u;
    if (max_bs > 4096u) max_bs = 4096u;

    uint8_t oack[256];
    oack[0] = 0u; oack[1] = 6u;
    uint32_t olen = 2u;
    int has_opts = 0;
    while (pos < size) {
        char k[32], v[32], outv[32];
        uint32_t ki = 0u, vi = 0u;
        while (pos < size && data[pos] != 0u) { if (ki + 1u < sizeof(k)) k[ki++] = (char)data[pos]; pos++; }
        k[ki] = '\0';
        if (pos >= size) break;
        pos++;
        while (pos < size && data[pos] != 0u) { if (vi + 1u < sizeof(v)) v[vi++] = (char)data[pos]; pos++; }
        v[vi] = '\0';
        if (pos < size) pos++;
        if (!k[0]) break;
        int accept = 0;
        if (tftp_ci_eq(k, "blksize")) {
            uint32_t bs = tftp_parse_u32(v);
            if (bs < 8u) bs = 512u;
            if (bs > max_bs) bs = max_bs;
            s->blksize = bs; tftp_fmt_u32(outv, bs); accept = 1;
        } else if (tftp_ci_eq(k, "tsize")) {
            tftp_fmt_u32(outv, is_write ? tftp_parse_u32(v) : file_sz); accept = 1;
        } else if (tftp_ci_eq(k, "wsize")) {
            outv[0] = '1'; outv[1] = '\0'; accept = 1;
        } else if (tftp_ci_eq(k, "seek")) {
            tftp_fmt_u32(outv, s->offset); accept = 1;
        } else if (tftp_ci_eq(k, "rsize")) {
            uint32_t rs = tftp_parse_u32(v);
            if (!is_write) {
                uint32_t avail = (s->offset < file_sz) ? (file_sz - s->offset) : 0u;
                if (rs > avail) rs = avail;
                s->read_end = s->offset + rs;
            }
            tftp_fmt_u32(outv, rs); accept = 1;
        } else if (tftp_ci_eq(k, "timeout") || tftp_ci_eq(k, "timeoutms")) {
            uint32_t j = 0u;
            while (v[j] && j + 1u < sizeof(outv)) { outv[j] = v[j]; j++; }
            outv[j] = '\0'; accept = 1;
        }
        if (accept) {
            uint32_t kl = (uint32_t)strlen(k), vl = (uint32_t)strlen(outv);
            if (olen + kl + 1u + vl + 1u <= sizeof(oack)) {
                memcpy(oack + olen, k, kl + 1u); olen += kl + 1u;
                memcpy(oack + olen, outv, vl + 1u); olen += vl + 1u;
                has_opts = 1;
            }
        }
    }
    uint32_t sport = PORT_TFTP_DATA_BASE + (uint32_t)sidx;
    if (has_opts) (void)qrtr_emit(c, QRTR_TYPE_DATA, sport, src_node, src_port, oack, olen);
    else if (is_write) tftp_send_ack(c, sport, src_node, src_port, 0u);
    else tftp_send_data_blk(c, (uint32_t)sidx);
}

static void handle_tftp_data_port(SOCRATES_MODEM_CTX *c, uint32_t dst_port, uint32_t src_node,
                                  uint32_t src_port, const uint8_t *data, uint32_t size)
{
    uint32_t sidx = dst_port - PORT_TFTP_DATA_BASE;
    if (sidx >= MAX_TFTP_SESS || size < 4u) return;
    tftp_sess *s = &c->tftp_sessions[sidx];
    if (!s->active) return;
    uint16_t op = (uint16_t)(((uint16_t)data[0] << 8) | data[1]);
    uint16_t blk = (uint16_t)(((uint16_t)data[2] << 8) | data[3]);
    if (op == 3u && s->is_write) {
        uint32_t dlen = size - 4u;
        if (s->file_idx < 0 || s->file_idx >= (int)MAX_TFTP_FILES) {
            tftp_close_sess(s);
            return;
        }
        tftp_ram_file *f = &c->tftp_files[s->file_idx];
        if (blk == s->next_blk) {
            uint32_t space = (f->data && s->offset < f->cap) ? (f->cap - s->offset) : 0u;
            uint32_t cp = (dlen <= space) ? dlen : space;
            if (cp > 0u && f->data) {
                memcpy(f->data + s->offset, data + 4u, cp);
                s->offset += cp;
                if (s->offset > f->size) f->size = s->offset;
            }
            s->next_blk++;
        }
        tftp_send_ack(c, dst_port, src_node, src_port, blk);
        if (dlen < s->blksize) tftp_close_sess(s);
    } else if (op == 4u && !s->is_write) {
        if (s->eof_sent) tftp_close_sess(s);
        else {
            if (blk == 0u) s->next_blk = 1u;
            else if (blk == s->next_blk) s->next_blk++;
            tftp_send_data_blk(c, sidx);
        }
    } else if (op == 5u) {
        tftp_close_sess(s);
    }
}

/* ============================================================================
 * QMI Control Client (DMS / UIM / NAS) + User-Mode QMI Bridge
 * ========================================================================== */
static int send_qmi_get(SOCRATES_MODEM_CTX *c, uint32_t dst_node, uint32_t dst_port, uint16_t msg_id)
{
    if (!dst_port) return 0;
    uint8_t req[8];
    uint16_t txn = ++c->cli_txn;
    if (txn == 0u) txn = ++c->cli_txn;
    size_t rlen = radio_qmi_build_get_req(txn, msg_id, req, sizeof(req));
    return rlen ? qrtr_emit(c, QRTR_TYPE_DATA, PORT_QMI_CLI, dst_node, dst_port, req, (uint32_t)rlen) : 0;
}

static int send_qmi_dms_set_op_mode(SOCRATES_MODEM_CTX *c, uint8_t mode)
{
    if (!c->dms_port) return 0;
    uint8_t req[11];
    uint16_t txn = ++c->cli_txn;
    if (txn == 0u) txn = ++c->cli_txn;
    req[0] = RADIO_QMI_CTL_REQ;
    radio_qmi_put16(req + 1u, txn);
    radio_qmi_put16(req + 3u, 0x002Eu);
    radio_qmi_put16(req + 5u, 4u);
    req[7] = 0x01u; radio_qmi_put16(req + 8u, 1u); req[10] = mode;
    return qrtr_emit(c, QRTR_TYPE_DATA, PORT_QMI_CLI, c->dms_node, c->dms_port, req, sizeof(req));
}

static int send_qmi_uim_deprovision_gw(SOCRATES_MODEM_CTX *c)
{
    if (!c->uim_port) return 0;
    uint8_t req[16];
    uint16_t txn = ++c->cli_txn;
    if (txn == 0u) txn = ++c->cli_txn;
    req[0] = RADIO_QMI_CTL_REQ;
    radio_qmi_put16(req + 1u, txn);
    radio_qmi_put16(req + 3u, 0x0038u);
    radio_qmi_put16(req + 5u, 5u);
    req[7] = 0x01u; radio_qmi_put16(req + 8u, 2u); req[10] = 0u; req[11] = 0u; /* PRIMARY_GW, deactivate */
    return qrtr_emit(c, QRTR_TYPE_DATA, PORT_QMI_CLI, c->uim_node, c->uim_port, req, 12u);
}

static int send_qmi_uim_provision_gw(SOCRATES_MODEM_CTX *c, uint8_t slot_1b,
                                     const uint8_t *aid, uint8_t aid_len)
{
    if (!c->uim_port || !slot_1b || !aid || !aid_len || aid_len > 32u) return 0;
    uint8_t req[64];
    uint16_t txn = ++c->cli_txn;
    if (txn == 0u) txn = ++c->cli_txn;
    uint16_t tlv10_len = (uint16_t)(2u + aid_len);
    uint16_t tlv_tot = (uint16_t)(5u + 3u + tlv10_len);
    req[0] = RADIO_QMI_CTL_REQ;
    radio_qmi_put16(req + 1u, txn);
    radio_qmi_put16(req + 3u, 0x0038u);
    radio_qmi_put16(req + 5u, tlv_tot);
    req[7] = 0x01u; radio_qmi_put16(req + 8u, 2u); req[10] = 0u; req[11] = 1u;
    req[12] = 0x10u; radio_qmi_put16(req + 13u, tlv10_len);
    req[15] = slot_1b; req[16] = aid_len;
    memcpy(req + 17u, aid, aid_len);
    return qrtr_emit(c, QRTR_TYPE_DATA, PORT_QMI_CLI, c->uim_node, c->uim_port, req, 7u + tlv_tot);
}

static void handle_qmi_cli_rx(SOCRATES_MODEM_CTX *c, uint32_t src_port, const uint8_t *data, uint32_t len)
{
    radio_qmi_header hdr;
    if (!radio_qmi_parse_header(data, len, &hdr) || hdr.ctl_flags != RADIO_QMI_CTL_RESP) return;
    int qok = (hdr.has_result && hdr.qmi_result == 0u && hdr.qmi_error == 0u) ? 1 : 0;

    KIRQL irql;
    KeAcquireSpinLock(&c->status_lock, &irql);
    if (src_port == c->dms_port && c->dms_port != 0u) {
        if (hdr.msg_id == RADIO_DMS_GET_REV_ID && qok) {
            (void)radio_qmi_parse_ascii_tlv(data, len, 0x01u, c->status.dms_rev, sizeof(c->status.dms_rev));
        } else if (hdr.msg_id == RADIO_DMS_GET_OP_MODE && qok) {
            uint8_t mode = 0xffu;
            if (radio_qmi_parse_op_mode(data, len, &mode)) {
                c->status.dms_op_mode = mode;
                if (mode == 0u && c->status.state < 1u) c->status.state = 1u;
            }
        }
    } else if (src_port == c->uim_port && c->uim_port != 0u && hdr.msg_id == RADIO_UIM_GET_CARD_STATUS && qok) {
        uint16_t rawl = 0u;
        const uint8_t *rawp = radio_qmi_find_tlv(data, len, 0x10u, &rawl);
        if (rawp && rawl >= 9u) {
            c->status.uim_gw_pri = le16(rawp + 0u);
            uint8_t nslots = rawp[8];
            c->slot_present[0] = 0u; c->slot_present[1] = 0u;
            c->slot_app_state[0] = 0u; c->slot_app_state[1] = 0u;
            c->slot_aid_len[0] = 0u; c->slot_aid_len[1] = 0u;
            size_t pos = 9u;
            for (uint8_t s = 0u; s < nslots && pos + 6u <= (size_t)rawl; ++s) {
                uint8_t card_st = rawp[pos + 0u], napps = rawp[pos + 5u];
                pos += 6u;
                if (s < 2u && card_st == 1u) c->slot_present[s] = 1u;
                for (uint8_t a = 0u; a < napps && pos + 7u <= (size_t)rawl; ++a) {
                    uint8_t atype = rawp[pos + 0u], astate = rawp[pos + 1u], alen = rawp[pos + 6u];
                    pos += 7u;
                    if (pos + (size_t)alen + 7u > (size_t)rawl) break;
                    if (s < 2u && card_st == 1u && (atype == 2u || atype == 1u) && alen > 0u && alen <= 32u && c->slot_aid_len[s] == 0u) {
                        c->slot_app_state[s] = astate;
                        c->slot_aid_len[s] = alen;
                        memcpy(c->slot_aid[s], rawp + pos, alen);
                    }
                    pos += (size_t)alen + 7u;
                }
            }
        }
        radio_uim_card_status st;
        if (radio_qmi_parse_uim_card_status(data, len, &st)) {
            c->status.uim_num_slots = (st.num_slots >= 2u) ? st.num_slots : 2u;
            if (c->selected_slot_idx >= 2u) {
                if (c->slot_present[0]) c->selected_slot_idx = 0u;
                else if (c->slot_present[1]) c->selected_slot_idx = 1u;
                else c->selected_slot_idx = 0u;
            } else if (!c->user_pinned_slot && !c->slot_present[c->selected_slot_idx]) {
                uint32_t other = c->selected_slot_idx ^ 1u;
                if (c->slot_present[other]) c->selected_slot_idx = other;
            }
            uint32_t sel = c->selected_slot_idx;
            c->status.uim_active_slot = sel + 1u;
            if (sel < st.num_slots && st.slots[sel].card_state == 1u) {
                c->status.uim_card_state = st.slots[sel].card_state;
                c->status.uim_app_type = st.slots[sel].first_app_type;
                c->status.uim_app_state = st.slots[sel].first_app_state;
                c->slot_app_state[sel] = st.slots[sel].first_app_state;
            } else {
                c->status.uim_card_state = 0u;
                c->status.uim_app_type = 0u;
                c->status.uim_app_state = 0u;
                if (c->provisioned_slot_1b == (uint8_t)(sel + 1u)) {
                    c->provisioned_slot_1b = 0u;
                    c->usim_prov_sent = 0;
                }
            }
        }
    } else if (src_port == c->uim_port && c->uim_port != 0u && hdr.msg_id == RADIO_UIM_GET_SLOTS_STATUS && qok) {
        radio_uim_slots_carriers sc;
        if (radio_qmi_parse_uim_slots_carriers(data, len, &sc)) {
            c->status.slot_present_mask = sc.slot_present_mask;
            c->status.slot_carrier_mask = sc.slot_carrier_mask;
            memcpy(c->status.slot_carrier, sc.slot_carrier, sizeof(c->status.slot_carrier));
        }
    } else if (src_port == c->nas_port && c->nas_port != 0u) {
        if (hdr.msg_id == RADIO_NAS_GET_SERVING_SYSTEM && qok) {
            radio_nas_serving_sys ss;
            if (radio_qmi_parse_nas_serving(data, len, &ss)) {
                c->status.nas_reg_state = ss.reg_state;
                c->status.nas_cs_attach = ss.cs_attach;
                c->status.nas_ps_attach = ss.ps_attach;
                c->status.nas_rat = (ss.num_radio_ifs > 0u) ? ss.radio_ifs[0] : 0u;
                if (ss.has_plmn) { c->status.nas_mcc = ss.mcc; c->status.nas_mnc = ss.mnc; }
                if (ss.reg_state == 1u) c->status.state = 2u;
                else if (c->status.dms_op_mode == 0u && c->status.state < 2u) c->status.state = 1u;
            }
        } else if (hdr.msg_id == RADIO_NAS_GET_SIGNAL_INFO && qok) {
            radio_nas_signal_info sig;
            if (radio_qmi_parse_nas_signal(data, len, &sig)) {
                if (sig.has_nr5g && sig.nr5g_rsrp > -200 && sig.nr5g_rsrp < 0) {
                    c->status.nas_rsrp_dbm = sig.nr5g_rsrp;
                    c->status.nas_rsrq_db = sig.nr5g_rsrq;
                    c->status.nas_snr_tenth_db = sig.nr5g_snr_tenth_db;
                } else if (sig.has_lte) {
                    c->status.nas_rsrp_dbm = sig.lte_rsrp;
                    c->status.nas_rsrq_db = sig.lte_rsrq;
                    c->status.nas_snr_tenth_db = sig.lte_snr_tenth_db;
                }
            }
        } else if (hdr.msg_id == 0x0031u && qok) { /* RF_BAND_INFO */
            uint16_t tl = 0u;
            const uint8_t *ep = radio_qmi_find_tlv(data, len, 0x11u, &tl);
            if (ep && tl >= 8u && ep[0] >= 1u) {
                c->status.nas_rf_band = le16(ep + 2u);
                c->status.nas_rf_arfcn = le32(ep + 4u);
            } else {
                const uint8_t *bp = radio_qmi_find_tlv(data, len, 0x01u, &tl);
                if (bp && tl >= 6u && bp[0] >= 1u) {
                    c->status.nas_rf_band = le16(bp + 2u);
                    c->status.nas_rf_arfcn = le16(bp + 4u);
                }
            }
        } else if (hdr.msg_id == 0x0025u && qok) { /* HOME_NETWORK */
            uint16_t hlen = 0u;
            const uint8_t *hp = radio_qmi_find_tlv(data, len, 0x01u, &hlen);
            if (hp && hlen >= 5u) {
                uint8_t dlen = hp[4];
                uint32_t w = 0u;
                for (uint8_t i = 0u; i < dlen && (5u + i) < hlen && w + 1u < sizeof(c->status.home_net_name); ++i) {
                    uint8_t ch = hp[5u + i];
                    c->status.home_net_name[w++] = (ch >= 32u && ch < 127u) ? (char)ch : '?';
                }
                c->status.home_net_name[w] = '\0';
            }
        }
    }
    KeReleaseSpinLock(&c->status_lock, irql);

    /* Auto-provision GW Primary for selected slot (race-free 2-step: deprovision old -> provision new) */
    if (src_port == c->uim_port && hdr.msg_id == RADIO_UIM_GET_CARD_STATUS &&
        c->status.dms_op_mode == 0u && c->selected_slot_idx < 2u) {
        uint32_t sel = c->selected_slot_idx;
        uint8_t target_1b = (uint8_t)(sel + 1u);
        uint16_t want_gw_pri_slot = (uint16_t)(sel & 0xFFu);
        uint16_t cur_gw_pri = c->status.uim_gw_pri;
        if (cur_gw_pri != 0xffffu && (cur_gw_pri >> 8) != want_gw_pri_slot) {
            /* Step 1: Deprovision wrong slot first; next poll will see 0xffff and provision target */
            (void)send_qmi_uim_deprovision_gw(c);
            c->provisioned_slot_1b = 0u;
            c->usim_prov_sent = 0;
            mlog_str(c, "[UIM] DEPROVISION_GW old_gw_pri="); mlog_hex64(c, cur_gw_pri); mlog_str(c, "\r\n");
            mlog_flush(c);
        } else if (cur_gw_pri == 0xffffu && c->slot_present[sel] && c->slot_aid_len[sel] > 0u) {
            /* Step 2: Provision target slot */
            if (send_qmi_uim_provision_gw(c, target_1b, c->slot_aid[sel], c->slot_aid_len[sel])) {
                c->usim_slot_1b = target_1b;
                c->provisioned_slot_1b = target_1b;
                c->usim_prov_sent = 1;
                mlog_str(c, "[UIM] PROVISION_GW slot="); mlog_u32(c, target_1b); mlog_str(c, "\r\n");
                mlog_flush(c);
            }
        }
    }
}

static void ipa_qmi_put_u32_tlv(uint8_t *buf, uint32_t *pos, uint8_t type, uint32_t val)
{
    buf[(*pos)++] = type;
    put16(buf + *pos, 4u); *pos += 2u;
    put32(buf + *pos, val); *pos += 4u;
}

static void ipa_qmi_put_pair_tlv(uint8_t *buf, uint32_t *pos, uint8_t type, uint32_t a, uint32_t b)
{
    buf[(*pos)++] = type;
    put16(buf + *pos, 8u); *pos += 2u;
    put32(buf + *pos, a); *pos += 4u;
    put32(buf + *pos, b); *pos += 4u;
}

static void ipa_qmi_maybe_finish(SOCRATES_MODEM_CTX *c)
{
    SOCRATES_IPA_ENGINE *ipa = c->ipa;
    if (!ipa) return;
    if (!ipa->qmi_modem_ready || !ipa->qmi_uc_ready) return;
    if (ipa->qmi_ind_requested && !ipa->qmi_ind_sent && ipa->qmi_ind_port) {
        uint8_t ind[14];
        ind[0] = 0x04u; /* QMI_INDICATION */
        put16(ind + 1, 1u);
        put16(ind + 3, 0x0022u); /* IPA_QMI_INIT_COMPLETE */
        put16(ind + 5, 7u);
        ind[7] = 0x02u; put16(ind + 8, 4u); put16(ind + 10, 0u); put16(ind + 12, 0u);
        if (qrtr_emit(c, QRTR_TYPE_DATA, PORT_IPA_SRV, ipa->qmi_ind_node, ipa->qmi_ind_port, ind, 14u)) {
            ipa->qmi_ind_sent = 1;
            c->ipa_st.step_mask |= (1u << 11);
            mlog_str(c, "[IPA-QMI] sent INIT_COMPLETE indication (0x0022)\r\n");
            mlog_flush(c);
        }
    }
}

static void ipa_qmi_send_init_driver(SOCRATES_MODEM_CTX *c)
{
    SOCRATES_IPA_ENGINE *ipa = c->ipa;
    if (!ipa || ipa->qmi_init_sent) return;
    uint32_t dst_node = 0u, dst_port = 0u;
    for (uint32_t i = 0; i < c->svc_count; ++i) {
        if (c->svcs[i].svc == 0x31u && c->svcs[i].node != LOCAL_QRTR_NODE) {
            dst_node = c->svcs[i].node;
            dst_port = c->svcs[i].port;
            break;
        }
    }
    if (!dst_port) return;
    ipa->qmi_modem_node = dst_node;
    ipa->qmi_modem_port = dst_port;

    uint32_t mo = ipa->mem_offset;
    uint8_t msg[256];
    uint32_t p = 7u;
    ipa_qmi_put_u32_tlv(msg, &p, 0x10u, 3u);                                  /* MSM_ANDROID */
    ipa_qmi_put_pair_tlv(msg, &p, 0x11u, mo + 0x1708u, mo + 0x1708u + 0x240u - 1u); /* MODEM_HEADER */
    ipa_qmi_put_pair_tlv(msg, &p, 0x12u, mo + 0x1528u, 10u);                  /* V4_ROUTE (modem_route_count-1=10) */
    ipa_qmi_put_pair_tlv(msg, &p, 0x13u, mo + 0x1668u, 10u);                  /* V6_ROUTE */
    ipa_qmi_put_u32_tlv(msg, &p, 0x14u, mo + 0x1308u);                        /* V4_FILTER */
    ipa_qmi_put_u32_tlv(msg, &p, 0x15u, mo + 0x1408u);                        /* V6_FILTER */
    ipa_qmi_put_pair_tlv(msg, &p, 0x16u, mo + 0x3898u, 0x0d48u);              /* MODEM mem range */
    ipa_qmi_put_u32_tlv(msg, &p, 0x17u, IPA_EP_MODEM_RX);                     /* ctrl_comm_dest_end_pt = 23 */
    msg[p++] = 0x18u; put16(msg + p, 1u); p += 2u; msg[p++] = (c->ipa_st.gsi_status_before & 1u) ? 1u : 0u; /* skip_uc_load */
    ipa_qmi_put_pair_tlv(msg, &p, 0x19u, mo + 0x1b40u, mo + 0x1b40u + 0x0b20u - 1u); /* MODEM_PROC_CTX */
    ipa_qmi_put_pair_tlv(msg, &p, 0x1Bu, mo + 0x1488u, 10u);                  /* V4_HASH_ROUTE */
    ipa_qmi_put_pair_tlv(msg, &p, 0x1Cu, mo + 0x15c8u, 10u);                  /* V6_HASH_ROUTE */
    ipa_qmi_put_u32_tlv(msg, &p, 0x1Du, mo + 0x1288u);                        /* V4_HASH_FILTER */
    ipa_qmi_put_u32_tlv(msg, &p, 0x1Eu, mo + 0x1388u);                        /* V6_HASH_FILTER */
    ipa_qmi_put_u32_tlv(msg, &p, 0x1Fu, mo + 0x2868u);                        /* STATS_QUOTA_MODEM */
    ipa_qmi_put_u32_tlv(msg, &p, 0x20u, mo + 0x0060u);                        /* STATS_QUOTA_SIZE */
    ipa_qmi_put_u32_tlv(msg, &p, 0x21u, mo + 0x3870u);                        /* STATS_DROP */
    ipa_qmi_put_u32_tlv(msg, &p, 0x22u, mo + 0x0020u);                        /* STATS_DROP_SIZE */

    ipa->qmi_init_txn = ++c->cli_txn;
    msg[0] = 0x00u; /* QMI_REQUEST */
    put16(msg + 1, ipa->qmi_init_txn);
    put16(msg + 3, 0x0021u); /* IPA_QMI_INIT_DRIVER */
    put16(msg + 5, (uint16_t)(p - 7u));
    if (qrtr_emit(c, QRTR_TYPE_DATA, PORT_IPA_CLI, dst_node, dst_port, msg, p)) {
        ipa->qmi_init_sent = 1;
        mlog_str(c, "[IPA-QMI] sent INIT_DRIVER (0x0021) len="); mlog_u32(c, p); mlog_str(c, "\r\n");
    }
}

static void handle_ipa_srv_qmi(SOCRATES_MODEM_CTX *c, uint32_t src_node, uint32_t src_port,
                               const uint8_t *data, uint32_t size)
{
    if (!c->ipa || size < 7u) return;
    uint16_t txn = le16(data + 1u), mid = le16(data + 3u);
    if (mid != 0x0020u && mid != 0x0035u) {
        /* Match Linux mainline drivers/net/ipa/ipa_qmi.c + qmi_interface.c:
         * only 0x0020 (INDICATION_REGISTER) and 0x0035 (DRIVER_INIT_COMPLETE) are handled. */
        mlog_str(c, "[IPA-QMI] srv rx unhandled msg="); mlog_hex64(c, mid);
        mlog_str(c, " len="); mlog_u32(c, size);
        mlog_str(c, " b7="); mlog_hex64(c, (size >= 15u) ? *(const uint64_t *)(data + 7u) : 0ULL);
        mlog_str(c, "\r\n");
        mlog_flush(c);
        return;
    }
    uint8_t rsp[14];
    rsp[0] = 0x02u; put16(rsp + 1, txn); put16(rsp + 3, mid); put16(rsp + 5, 7u);
    rsp[7] = 0x02u; put16(rsp + 8, 4u); put16(rsp + 10, 0u); put16(rsp + 12, 0u);
    (void)qrtr_emit(c, QRTR_TYPE_DATA, PORT_IPA_SRV, src_node, src_port, rsp, 14u);

    mlog_str(c, "[IPA-QMI] srv rx msg="); mlog_hex64(c, mid); mlog_str(c, " -> replied OK\r\n");
    if (mid == 0x0020u) { /* IPA_QMI_INDICATION_REGISTER */
        c->ipa->qmi_ind_requested = 1;
        c->ipa->qmi_ind_node = src_node;
        c->ipa->qmi_ind_port = src_port;
    } else if (mid == 0x0035u) { /* IPA_QMI_DRIVER_INIT_COMPLETE */
        c->ipa->qmi_uc_ready = 1;
        c->ipa_st.step_mask |= (1u << 10);
    }
    ipa_qmi_maybe_finish(c);
}

static void handle_ipa_cli_qmi(SOCRATES_MODEM_CTX *c, const uint8_t *data, uint32_t size)
{
    if (!c->ipa || size < 14u) return;
    uint16_t mid = le16(data + 3u);
    if (mid == 0x0021u) {
        uint16_t res = 1u, err = 0xffffu;
        uint32_t pos = 7u, end = 7u + le16(data + 5u);
        if (end > size) end = size;
        while (pos + 3u <= end) {
            uint8_t t = data[pos];
            uint16_t l = le16(data + pos + 1u);
            pos += 3u;
            if (pos + l > end) break;
            if (t == 0x02u && l >= 4u) { res = le16(data + pos); err = le16(data + pos + 2u); }
            pos += l;
        }
        mlog_str(c, "[IPA-QMI] INIT_DRIVER rsp res="); mlog_u32(c, res);
        mlog_str(c, " err="); mlog_u32(c, err); mlog_str(c, "\r\n");
        mlog_flush(c);
        if (res == 0u && err == 0u) {
            c->ipa->qmi_modem_ready = 1;
            c->ipa_st.step_mask |= (1u << 9);
            ipa_qmi_maybe_finish(c);
        }
    }
}

static void handle_qrtr_packet(SOCRATES_MODEM_CTX *c, const uint8_t *pkt, uint32_t len)
{
    if (len < QRTR_HDR_BYTES || le32(pkt) != 1u) return;
    uint32_t type = le32(pkt + 4), src_node = le32(pkt + 8), src_port = le32(pkt + 12);
    uint32_t confirm = le32(pkt + 16), size = le32(pkt + 20);
    uint32_t dst_node = le32(pkt + 24), dst_port = le32(pkt + 28);
    if (size > len - QRTR_HDR_BYTES) return;
    const uint8_t *data = pkt + QRTR_HDR_BYTES;
    c->qrtr_rx_pkts++;

    if (type == QRTR_TYPE_DATA) {
        if (dst_port == PORT_RMTFS) {
            handle_rmtfs_qmi(c, src_node, src_port, data, size);
        } else if (dst_port == PORT_SERVLOC) {
            handle_servloc_qmi(c, src_node, src_port, data, size);
        } else if (dst_port == PORT_TFTP_MPSS) {
            handle_tftp_req(c, src_node, src_port, data, size);
        } else if (dst_port >= PORT_TFTP_DATA_BASE && dst_port < PORT_TFTP_DATA_BASE + MAX_TFTP_SESS) {
            handle_tftp_data_port(c, dst_port, src_node, src_port, data, size);
        } else if (dst_port == PORT_QMI_CLI) {
            handle_qmi_cli_rx(c, src_port, data, size);
        } else if (dst_port == PORT_IPA_SRV) {
            handle_ipa_srv_qmi(c, src_node, src_port, data, size);
        } else if (dst_port == PORT_IPA_CLI) {
            handle_ipa_cli_qmi(c, data, size);
        } else if (dst_port == PORT_QMI_USER) {
            if (c->xfer_pending && size >= 7u && data[0] == RADIO_QMI_CTL_RESP &&
                le16(data + 1u) == c->xfer_expect_txn && le16(data + 3u) == c->xfer_expect_msg) {
                uint32_t cp = (size <= SOCRATES_QMI_MAX_PAYLOAD) ? size : SOCRATES_QMI_MAX_PAYLOAD;
                memcpy(c->xfer_rx_buf, data, cp);
                c->xfer_rx_len = cp;
                c->xfer_rx_ready = 1;
                c->xfer_pending = 0;
                KeSetEvent(&c->xfer_done_event, IO_NO_INCREMENT, FALSE);
            } else if (size >= 7u) {
                mlog_str(c, "[QMI-USR] unsolicited ctl="); mlog_hex64(c, data[0]);
                mlog_str(c, " txn="); mlog_hex64(c, le16(data + 1u));
                mlog_str(c, " msg="); mlog_hex64(c, le16(data + 3u));
                mlog_str(c, " len="); mlog_u32(c, size);
                mlog_str(c, " b7="); mlog_hex64(c, (size >= 15u) ? *(const uint64_t *)(data + 7u) : 0ULL);
                mlog_str(c, "\r\n");
                mlog_flush(c);
            }
        }
        if (confirm != 0u) {
            qrtr_send_ctrl(c, QRTR_TYPE_RESUME_TX, src_node, dst_node, dst_port, 0u, 0u);
        }
        return;
    }

    if (size < 4u) return;
    if (type == QRTR_TYPE_HELLO) {
        c->remote_node = src_node;
        if (!c->qrtr_hello_sent) {
            qrtr_send_ctrl(c, QRTR_TYPE_HELLO, QRTR_NODE_BCAST, 0u, 0u, 0u, 0u);
            c->qrtr_hello_sent = 1;
        }
        c->qrtr_hello_rx = 1;
        qrtr_announce_local(c, 14u, 1u, PORT_RMTFS);
        qrtr_announce_local(c, 4096u, 1u, PORT_TFTP_MPSS);
        qrtr_announce_local(c, 0x40u, 0x101u, PORT_SERVLOC);
        mlog_str(c, "[QRTR] HELLO + announced RMTFS/TFTP/SERVLOC\r\n");
    } else if (type == QRTR_TYPE_NEW_LOOKUP && size >= QRTR_CTRL_BYTES) {
        uint32_t svc = le32(data + 4);
        if (svc == 14u) qrtr_announce_local(c, 14u, 1u, PORT_RMTFS);
        else if (svc == 4096u) qrtr_announce_local(c, 4096u, 1u, PORT_TFTP_MPSS);
        else if (svc == 0x40u) qrtr_announce_local(c, 0x40u, 0x101u, PORT_SERVLOC);
        else if (svc == 0x31u && c->ipa && c->ipa->qmi_srv_announced) qrtr_announce_local(c, 0x31u, 0x101u, PORT_IPA_SRV);
    } else if (type == QRTR_TYPE_NEW_SERVER && size >= QRTR_CTRL_BYTES) {
        uint32_t svc = le32(data + 4), ins = le32(data + 8), nd = le32(data + 12), pt = le32(data + 16);
        if (svc || ins || nd || pt) {
            /* Update or insert in service directory */
            int updated = 0;
            for (uint32_t i = 0; i < c->svc_count; ++i) {
                if (c->svcs[i].svc == svc && c->svcs[i].node == nd && c->svcs[i].port == pt) {
                    c->svcs[i].ins = ins; updated = 1; break;
                }
            }
            if (!updated && c->svc_count < MAX_QRTR_SVCS) {
                c->svcs[c->svc_count++] = (qrtr_svc_entry){ svc, ins, nd, pt };
            }
            if (svc == 2u)  { c->core_svc_mask |= (1u << 0); c->dms_node = nd; c->dms_port = pt; }
            if (svc == 3u)  { c->core_svc_mask |= (1u << 1); c->nas_node = nd; c->nas_port = pt; }
            if (svc == 11u) { c->core_svc_mask |= (1u << 2); c->uim_node = nd; c->uim_port = pt; }
            if (svc == 1u)  c->core_svc_mask |= (1u << 3);
            if (svc == 9u)  c->core_svc_mask |= (1u << 4);
            if (svc == 16u) c->core_svc_mask |= (1u << 5);
            if (svc == 49u) c->core_svc_mask |= (1u << 6);
        }
    }
}

static void ipa_phase1_init(SOCRATES_MODEM_CTX *c);

static VOID ipa_early_init_thread(PVOID ctx)
{
    SOCRATES_MODEM_CTX *c = (SOCRATES_MODEM_CTX *)ctx;
    if (c && (!c->ipa || !c->ipa->gsi_ready)) {
        if (InterlockedCompareExchange(&c->ipa_busy, 1, 0) == 0) {
            ipa_phase1_init(c);
            InterlockedExchange(&c->ipa_busy, 0);
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static void glink_poll_once(SOCRATES_MODEM_CTX *c)
{
    if (!c->active) return;
    for (uint32_t iter = 0; iter < 256u; ++iter) {
        uint32_t av = glink_rx_avail(c);
        if (av < 8u) break;
        uint8_t h[8];
        glink_rx_peek(c, h, 0u, 8u);
        uint16_t cmd = le16(h + 0), p1 = le16(h + 2);
        uint32_t p2 = le32(h + 4);

        if (cmd == GLINK_CMD_VERSION) {
            glink_rx_adv(c, 8u);
            glink_send8(c, GLINK_CMD_VERSION_ACK, p1, p2 & GLINK_FEAT_INTENT_REUSE);
            c->ver_acked = 1;
        } else if (cmd == GLINK_CMD_VERSION_ACK) {
            glink_rx_adv(c, 8u);
            c->ver_acked = 1;
            if (!c->local_open) {
                uint8_t pkt[16];
                memset(pkt, 0, sizeof(pkt));
                put16(pkt + 0, GLINK_CMD_OPEN); put16(pkt + 2, c->lcid); put32(pkt + 4, 7u);
                memcpy(pkt + 8, "IPCRTR", 7u);
                if (glink_tx_raw(c, pkt, 16u, NULL, 0u)) c->local_open = 1;
            }
        } else if (cmd == GLINK_CMD_OPEN) {
            uint32_t nlen = p2 & 0xffffu;
            uint32_t tot = (8u + nlen + 7u) & ~7u;
            if (av < tot) break;
            char name[64];
            uint32_t cpy = (nlen < 63u) ? nlen : 63u;
            glink_rx_peek(c, name, 8u, cpy);
            name[cpy] = '\0';
            glink_rx_adv(c, tot);
            glink_send8(c, GLINK_CMD_OPEN_ACK, p1, 0u);
            if (memcmp(name, "IPCRTR", 7u) == 0) {
                c->rcid = p1; c->remote_open = 1;
                if (!c->local_open) {
                    uint8_t pkt[16];
                    memset(pkt, 0, sizeof(pkt));
                    put16(pkt + 0, GLINK_CMD_OPEN); put16(pkt + 2, c->lcid); put32(pkt + 4, 7u);
                    memcpy(pkt + 8, "IPCRTR", 7u);
                    if (glink_tx_raw(c, pkt, 16u, NULL, 0u)) c->local_open = 1;
                }
                if (c->liid_cnt == 0u) {
                    for (int k = 0; k < 6; ++k) glink_send_intent(c, 2048u);
                    for (int k = 0; k < 3; ++k) glink_send_intent(c, 8192u);
                    for (int k = 0; k < 2; ++k) glink_send_intent(c, 17408u);
                }
                if (!c->qrtr_hello_sent && c->riid_cnt > 0u) {
                    qrtr_send_ctrl(c, QRTR_TYPE_HELLO, QRTR_NODE_BCAST, 0u, 0u, 0u, 0u);
                    c->qrtr_hello_sent = 1;
                }
            }
        } else if (cmd == GLINK_CMD_OPEN_ACK) {
            glink_rx_adv(c, 8u);
            if (c->liid_cnt == 0u) {
                for (int k = 0; k < 6; ++k) glink_send_intent(c, 2048u);
                for (int k = 0; k < 3; ++k) glink_send_intent(c, 8192u);
                for (int k = 0; k < 2; ++k) glink_send_intent(c, 17408u);
            }
        } else if (cmd == GLINK_CMD_INTENT) {
            uint32_t cnt = p2, tot = 8u + cnt * 8u;
            if (av < tot) break;
            for (uint32_t k = 0; k < cnt; ++k) {
                uint8_t b[8];
                glink_rx_peek(c, b, 8u + k * 8u, 8u);
                uint32_t isz = le32(b + 0), iid = le32(b + 4);
                if (p1 == c->rcid && c->riid_cnt < MAX_RIIDS) {
                    c->riid_id[c->riid_cnt] = iid;
                    c->riid_sz[c->riid_cnt] = isz;
                    c->riid_used[c->riid_cnt] = 0u;
                    c->riid_cnt++;
                }
            }
            glink_rx_adv(c, tot);
            if (c->remote_open && c->local_open && !c->qrtr_hello_sent && c->riid_cnt > 0u) {
                qrtr_send_ctrl(c, QRTR_TYPE_HELLO, QRTR_NODE_BCAST, 0u, 0u, 0u, 0u);
                c->qrtr_hello_sent = 1;
            }
        } else if (cmd == GLINK_CMD_RX_DONE || cmd == GLINK_CMD_RX_DONE_W_REUSE) {
            glink_rx_adv(c, 8u);
            for (uint32_t i = 0; i < c->riid_cnt; ++i) {
                if (c->riid_id[i] == p2) {
                    if (cmd == GLINK_CMD_RX_DONE_W_REUSE) c->riid_used[i] = 0u;
                    else { c->riid_id[i] = 0u; c->riid_used[i] = 1u; }
                    break;
                }
            }
        } else if (cmd == GLINK_CMD_RX_INTENT_REQ) {
            glink_rx_adv(c, 8u);
            uint32_t rsz = (p2 < 2048u) ? 2048u : ((p2 > 17408u) ? 17408u : p2);
            if (p1 == c->rcid) glink_send_intent(c, rsz);
            glink_send8(c, GLINK_CMD_RX_INTENT_REQ_ACK, p1, 1u);
        } else if (cmd == GLINK_CMD_TX_DATA || cmd == GLINK_CMD_TX_DATA_CONT) {
            if (av < 16u) break;
            uint8_t d[16];
            glink_rx_peek(c, d, 0u, 16u);
            uint32_t iid = le32(d + 4), chunk = le32(d + 8), left = le32(d + 12);
            uint32_t tot = (16u + chunk + 7u) & ~7u;
            if (tot > c->rx_len) { glink_rx_adv(c, av); break; }
            if (av < tot) break;
            int idx = -1;
            for (uint32_t i = 0; i < c->liid_cnt; ++i) if (c->liid_id[i] == iid) { idx = (int)i; break; }
            if (idx >= 0 && c->liid_buf[idx]) {
                if (cmd == GLINK_CMD_TX_DATA) c->liid_off[idx] = 0u;
                if (c->liid_off[idx] + chunk <= c->liid_sz[idx]) {
                    glink_rx_peek(c, c->liid_buf[idx] + c->liid_off[idx], 16u, chunk);
                    c->liid_off[idx] += chunk;
                }
            }
            glink_rx_adv(c, tot);
            if (left == 0u && idx >= 0 && p1 == c->rcid) {
                uint32_t plen = c->liid_off[idx];
                c->liid_off[idx] = 0u;
                glink_send8(c, GLINK_CMD_RX_DONE_W_REUSE, c->lcid, iid);
                handle_qrtr_packet(c, c->liid_buf[idx], plen);
            }
        } else if (cmd == GLINK_CMD_CLOSE) {
            glink_rx_adv(c, 8u);
            glink_send8(c, GLINK_CMD_CLOSE_ACK, p1, 0u);
        } else if (cmd == GLINK_CMD_SIGNALS || cmd == GLINK_CMD_CLOSE_ACK ||
                   cmd == GLINK_CMD_RX_INTENT_REQ_ACK || cmd == GLINK_CMD_READ_NOTIF) {
            glink_rx_adv(c, (cmd == GLINK_CMD_SIGNALS) ? 12u : 8u);
        } else {
            glink_rx_adv(c, 8u);
        }
    }
}

/* ============================================================================
 * Ordered Zero-Reset MPSS Bring-Up & Teardown
 * ========================================================================== */
static void mpss_teardown(SOCRATES_MODEM_CTX *c)
{
    if (!c || InterlockedExchange(&c->torn_down, 1) != 0) return;
    mlog_str(c, "=== RESIDENT TEARDOWN START ===\r\n");
    mlog_flush(c);

    if (c->ipcc_cb_reg) { ExUnregisterCallback(c->ipcc_cb_reg); c->ipcc_cb_reg = NULL; }
    if (c->ipcc_cb_obj) { ObDereferenceObject(c->ipcc_cb_obj); c->ipcc_cb_obj = NULL; }

    for (uint32_t i = 0; i < MAX_TFTP_SESS; ++i) tftp_close_sess(&c->tftp_sessions[i]);
    for (uint32_t i = 0; i < MAX_TFTP_FILES; ++i) {
        if (c->tftp_files[i].data) { ExFreePoolWithTag(c->tftp_files[i].data, TAG_MODEM); c->tftp_files[i].data = NULL; }
    }
    for (uint32_t i = 0; i < c->liid_cnt; ++i) {
        if (c->liid_buf[i]) { ExFreePoolWithTag(c->liid_buf[i], TAG_MODEM); c->liid_buf[i] = NULL; }
    }

    uint32_t td = radio_mpss_teardown_plan(&c->lc);
    int fw_stopped = 1;
    if (td & RADIO_TD_SHUTDOWN_FW) {
        fw_stopped = 0;
        (void)request_mpss_smp2p_stop(c);
        for (uint32_t attempt = 0u; attempt < 25u; ++attempt) {
            radio_scm_regs regs;
            radio_pas_build_shutdown(PAS_ID_MPSS, &regs);
            if (scm_call_regs(&regs)) {
                fw_stopped = 1;
                mlog_str(c, "[TD] PAS_SHUTDOWN(4) ok try="); mlog_u32(c, attempt + 1u); mlog_str(c, "\r\n");
                mlog_flush(c);
                break;
            }
            sleep_ms(100u);
        }
    }
    if (fw_stopped && (td & RADIO_TD_SHUTDOWN_DTB)) {
        radio_scm_regs regs;
        radio_pas_build_shutdown(PAS_ID_MPSS_DTB, &regs);
        int ok = scm_call_regs(&regs);
        mlog_str(c, "[TD] PAS_SHUTDOWN(0x26) ok="); mlog_u32(c, (uint32_t)ok); mlog_str(c, "\r\n");
        mlog_flush(c);
    }
    if (td & RADIO_TD_RELEASE_PROXIES) {
        volatile uint8_t *rsc = map_io(PA_RSC_DRV2_BASE, SZ_RSC_DRV2);
        if (rsc) {
            if (c->mss_addr) (void)rpmh_write_tcs2(rsc, c->mss_addr, 0u);
            unmap_io(&rsc, SZ_RSC_DRV2);
        }
    }
    if (fw_stopped && (td & RADIO_TD_QMP_OFF)) {
        int qoff = aoss_qmp_send(RADIO_QMP_MODEM_OFF);
        mlog_str(c, "[TD] QMP modem=off ok="); mlog_u32(c, (uint32_t)qoff); mlog_str(c, "\r\n");
        mlog_flush(c);
    }
    if (fw_stopped && c->smem) {
        uint32_t doff = 0u, dsz = 0u;
        if (smem_find_item(c->smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_GLINK_DESC, &doff, &dsz) && dsz >= 16u) {
            volatile uint32_t *d = (volatile uint32_t *)(c->smem + doff);
            d[0] = 0u; d[1] = 0u; d[2] = 0u; d[3] = 0u;
            __asm__ __volatile__("dmb sy" ::: "memory");
        }
    }
    unmap_io(&c->ipcc, SZ_IPCC);
    unmap_io(&c->smem, SZ_SMEM);

    /* Teardown IPA mappings & SMMU identity bypass (never PAS_SHUTDOWN(15), matching Linux) */
    if (c->ipa) {
        ipa_engine_teardown(c->ipa_gsi, c->ipa);
        ExFreePoolWithTag(c->ipa, TAG_MODEM);
        c->ipa = NULL;
    }
    unmap_io(&c->ipa_gsi, SZ_IPA_GSI);
    unmap_io(&c->ipa_shared, SZ_IPA_SHARED);
    unmap_io(&c->ipa_reg, SZ_IPA_REG);
    if (c->ipa_smmu_active && c->ipa_smmu) {
        if (c->ipa_smmu_s0 != 0xffffffffu) {
            wr32(c->ipa_smmu, 0x0800u + 4u * c->ipa_smmu_s0, 0u);
            wr32(c->ipa_smmu, 0x0C00u + 4u * c->ipa_smmu_s0, c->ipa_smmu_orig_s2cr0);
        }
        if (c->ipa_smmu_s1 != 0xffffffffu) {
            wr32(c->ipa_smmu, 0x0800u + 4u * c->ipa_smmu_s1, 0u);
            wr32(c->ipa_smmu, 0x0C00u + 4u * c->ipa_smmu_s1, c->ipa_smmu_orig_s2cr1);
        }
        if (c->ipa_smmu_cb_idx != 0xffffffffu) {
            wr32(c->ipa_smmu, c->ipa_smmu_cb_base + c->ipa_smmu_cb_idx * c->ipa_smmu_pg_sz, 0u);
        }
        if (c->ipa_smmu_s0 != 0xffffffffu || c->ipa_smmu_s1 != 0xffffffffu) {
            wr32(c->ipa_smmu, 0x070u, 0u);
            (void)poll_mask_ms(c->ipa_smmu, 0x074u, 1u, 0u, 10u);
        }
        c->ipa_smmu_active = 0;
    }
    unmap_io(&c->ipa_smmu, SZ_APPS_SMMU);

    /* Keep 2.5 MiB RMTFS window pinned in {HLOS, MSS_MSA} once shared with live MPSS
     * (never inverse-reclaim/free it; matches Android msm_sharedmem.ko). */
    if (c->rmtfs_va && radio_scm_can_free_window(c->lc.rmtfs_owner)) {
        MmFreeContiguousMemorySpecifyCache(c->rmtfs_va, RADIO_NV_WINDOW, MmCached);
        c->rmtfs_va = NULL;
    }
    if (c->nv_ram) { ExFreePoolWithTag(c->nv_ram, TAG_MODEM); c->nv_ram = NULL; }
    mlog_str(c, "=== RESIDENT TEARDOWN DONE ===\r\n");
    mlog_flush(c);
}

static int mpss_boot_sequence(SOCRATES_MODEM_CTX *c)
{
    radio_mpss_init(&c->lc);

    /* 1. Subscribe passive IPCC callback */
    {
        UNICODE_STRING cb_name;
        OBJECT_ATTRIBUTES oa;
        RtlInitUnicodeString(&cb_name, L"\\Callback\\SocratesModemIpcc");
        InitializeObjectAttributes(&oa, &cb_name, OBJ_CASE_INSENSITIVE, NULL, NULL);
        if (NT_SUCCESS(ExCreateCallback(&c->ipcc_cb_obj, &oa, FALSE, TRUE)) && c->ipcc_cb_obj) {
            c->ipcc_cb_reg = ExRegisterCallback(c->ipcc_cb_obj, ModemIpccCallback, c);
        }
        mlog_str(c, "[BOOT] ModemIpccCallback="); mlog_u32(c, c->ipcc_cb_reg ? 1u : 0u); mlog_str(c, "\r\n");
        if (!c->ipcc_cb_reg) return 1;
    }

    /* 2. Load 25 MiB volatile RAM NV snapshot */
    c->nv_ram = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, RADIO_NV_BYTES, TAG_MODEM);
    if (!c->nv_ram) return 2;
    memset(c->nv_ram, 0, RADIO_NV_BYTES);
    {
        static const WCHAR *const nv_paths[RADIO_NV_COUNT] = {
            L"\\??\\C:\\Windows\\System32\\drivers\\socrates_modem\\nv_ro\\modemst1.img",
            L"\\??\\C:\\Windows\\System32\\drivers\\socrates_modem\\nv_ro\\modemst2.img",
            L"\\??\\C:\\Windows\\System32\\drivers\\socrates_modem\\nv_ro\\fsg.img",
            L"\\??\\C:\\Windows\\System32\\drivers\\socrates_modem\\nv_ro\\fsc.img",
        };
        static const uint32_t nv_max[RADIO_NV_COUNT] = {
            RADIO_NV_BANK, RADIO_NV_BANK, RADIO_NV_BANK, 1024u * 1024u
        };
        for (unsigned id = 0; id < RADIO_NV_COUNT; ++id) {
            uint32_t got = 0u;
            if (!read_entire_file(nv_paths[id], c->nv_ram + id * RADIO_NV_BANK, nv_max[id], &got)) return 3;
        }
    }

    /* 3. Allocate & MP_ASSIGN 2.5 MiB RMTFS shared buffer (reuse if already shared across SSR recovery) */
    if (!c->rmtfs_va) {
        PHYSICAL_ADDRESS lo = { .QuadPart = 0 }, hi = { .QuadPart = 0xFFFFFFFFLL }, bd = { .QuadPart = 0 };
        c->rmtfs_va = (uint8_t *)MmAllocateContiguousMemorySpecifyCache(RADIO_NV_WINDOW, lo, hi, bd, MmCached);
        if (!c->rmtfs_va) return 4;
        memset(c->rmtfs_va, 0, RADIO_NV_WINDOW);
        dcache_civac_range(c->rmtfs_va, RADIO_NV_WINDOW);
        c->rmtfs_pa = (uint64_t)MmGetPhysicalAddress(c->rmtfs_va).QuadPart;
        uint32_t src[1] = { RADIO_VMID_HLOS };
        radio_scm_dest_vm_perm dst[2] = {
            { RADIO_VMID_HLOS, RADIO_PERM_RW, 0ULL, 0u, 0u },
            { RADIO_VMID_MSS_MSA, RADIO_PERM_RW, 0ULL, 0u, 0u }
        };
        uint64_t r0 = ~0ULL, r1 = 0ULL;
        int ok = do_mp_assign(c->rmtfs_pa, RADIO_NV_WINDOW, src, 1u, dst, 2u, &r0, &r1);
        mlog_str(c, "[BOOT] RMTFS MP_ASSIGN pa="); mlog_hex64(c, c->rmtfs_pa);
        mlog_str(c, " ok="); mlog_u32(c, (uint32_t)ok); mlog_str(c, "\r\n");
        if (!ok) return 5;
        c->lc.rmtfs_owner = radio_scm_after_share(RADIO_OWN_HLOS, 1, 0);
        (void)radio_mpss_advance(&c->lc, RADIO_MPSS_RMTFS_SHARED);
    } else {
        memset(c->rmtfs_va, 0, RADIO_NV_WINDOW);
        dcache_civac_range(c->rmtfs_va, RADIO_NV_WINDOW);
        c->lc.rmtfs_owner = radio_scm_after_share(RADIO_OWN_HLOS, 1, 0);
        (void)radio_mpss_advance(&c->lc, RADIO_MPSS_RMTFS_SHARED);
        mlog_str(c, "[BOOT] RMTFS reused existing shared pa="); mlog_hex64(c, c->rmtfs_pa); mlog_str(c, "\r\n");
    }

    /* 4. Idempotent mpss_dsm_region (0xD4D00000 / 51 MiB) */
    {
        radio_scm_memprot_region reg;
        uint32_t src[1];
        radio_scm_dest_vm_perm dst[1];
        radio_pas_plan_mpss_dsm(&reg, src, dst);
        uint64_t r0 = ~0ULL, r1 = 0ULL;
        int ok = do_mp_assign(reg.addr, reg.size, src, 1u, dst, 1u, &r0, &r1);
        if (!ok && !(r0 == 0xfffffffffffffffeULL && r1 == 0x19ULL)) return 6;
        (void)radio_mpss_advance(&c->lc, RADIO_MPSS_DSM_READY);
    }

    /* 5. Map SMEM + IPCC + init SMP2P out */
    c->smem = map_io(PA_SMEM_BASE, SZ_SMEM);
    c->ipcc = map_io(PA_IPCC_BASE, SZ_IPCC);
    if (!c->smem || !c->ipcc || !init_mpss_smp2p_out(c->smem, c->ipcc)) return 7;

    /* 6. CMD_DB lookup + RPMh TCS 2 proxy votes + AOSS QMP modem=on */
    {
        volatile uint8_t *db_io = map_io(RADIO_CMD_DB_BASE, RADIO_CMD_DB_BYTES);
        uint8_t *db_copy = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, RADIO_CMD_DB_BYTES, TAG_MODEM);
        volatile uint8_t *rsc = map_io(PA_RSC_DRV2_BASE, SZ_RSC_DRV2);
        if (!db_io || !db_copy || !rsc) {
            unmap_io(&rsc, SZ_RSC_DRV2);
            if (db_copy) ExFreePoolWithTag(db_copy, TAG_MODEM);
            unmap_io(&db_io, RADIO_CMD_DB_BYTES);
            return 8;
        }
        copy_from_io(db_copy, db_io, RADIO_CMD_DB_BYTES);
        unmap_io(&db_io, RADIO_CMD_DB_BYTES);
        radio_cmddb_arc axo, acx, amss;
        int ok = radio_cmddb_lookup_arc(db_copy, RADIO_CMD_DB_BYTES, "xo.lvl", &axo) &&
                 radio_cmddb_lookup_arc(db_copy, RADIO_CMD_DB_BYTES, "cx.lvl", &acx) &&
                 radio_cmddb_lookup_arc(db_copy, RADIO_CMD_DB_BYTES, "mss.lvl", &amss);
        ExFreePoolWithTag(db_copy, TAG_MODEM);
        if (!ok) { unmap_io(&rsc, SZ_RSC_DRV2); return 9; }
        c->xo_addr = axo.addr; c->cx_addr = acx.addr; c->mss_addr = amss.addr;
        int w1 = rpmh_write_tcs2(rsc, c->xo_addr, radio_cmddb_find_arc_idx(&axo, 0x080u));
        int w2 = rpmh_write_tcs2(rsc, c->cx_addr, radio_cmddb_find_arc_idx(&acx, 0x180u));
        int w3 = rpmh_write_tcs2(rsc, c->mss_addr, radio_cmddb_find_arc_idx(&amss, 0x140u));
        unmap_io(&rsc, SZ_RSC_DRV2);
        if (!w1 || !w2 || !w3) return 10;
        if (!aoss_qmp_send(RADIO_QMP_MODEM_ON)) return 11;
        (void)radio_mpss_advance(&c->lc, RADIO_MPSS_POWER_VOTED);
    }

    /* 7. PIL load & auth modem_dtb (PAS 0x26) + modem (PAS 4) */
    {
        PVOID meta = NULL; SIZE_T meta_sz = 0u;
        if (!load_pil_image(c, L"\\??\\C:\\Windows\\System32\\drivers\\socrates_modem",
                            L"modem_dtb", PAS_ID_MPSS_DTB,
                            RADIO_MPSS_DTB_BASE, (uint32_t)RADIO_MPSS_DTB_BYTES, &meta, &meta_sz))
            return 12;
        radio_scm_regs regs;
        radio_pas_build_auth_reset(PAS_ID_MPSS_DTB, &regs);
        int ok = scm_call_regs(&regs);
        MmFreeContiguousMemorySpecifyCache(meta, meta_sz, MmNonCached);
        if (!ok) return 13;
        (void)radio_mpss_advance(&c->lc, RADIO_MPSS_DTB_AUTHED);
    }
    {
        PVOID meta = NULL; SIZE_T meta_sz = 0u;
        if (!load_pil_image(c, L"\\??\\C:\\Windows\\System32\\drivers\\socrates_modem",
                            L"modem", PAS_ID_MPSS,
                            RADIO_MPSS_FW_BASE, (uint32_t)RADIO_MPSS_FW_BYTES, &meta, &meta_sz))
            return 14;
        radio_scm_regs regs;
        radio_pas_build_auth_reset(PAS_ID_MPSS, &regs);
        int ok = scm_call_regs(&regs);
        if (regs.x[0] != RADIO_SCM_INTERRUPTED) {
            MmFreeContiguousMemorySpecifyCache(meta, meta_sz, MmNonCached);
        }
        mlog_str(c, "[PIL] AUTH(4 modem) ok="); mlog_u32(c, (uint32_t)ok);
        mlog_str(c, " r0="); mlog_hex64(c, regs.x[0]);
        mlog_str(c, " r1="); mlog_hex64(c, regs.x[1]); mlog_str(c, "\r\n");
        if (!ok) return 15;
        (void)radio_mpss_advance(&c->lc, RADIO_MPSS_FW_AUTHED);
    }

    c->lcid = 1u;
    c->remote_node = QRTR_NODE_BCAST;
    c->nv_store.bytes = c->nv_ram;
    c->nv_store.shared = c->rmtfs_va;
    c->nv_store.capacity = RADIO_NV_BYTES;
    c->rmtfs_base_pa = (uint32_t)c->rmtfs_pa;
    KeQuerySystemTimePrecise(&c->boot_time_100ns);
    mlog_flush(c);
    return 0;
}

/* ============================================================================
 * Resident Event-Driven Worker Thread
 * ========================================================================== */
static VOID WorkerThreadRoutine(PVOID start_ctx)
{
    SOCRATES_MODEM_CTX *c = (SOCRATES_MODEM_CTX *)start_ctx;
    uint32_t ssr_restarts = 0u;

restart_mpss:;
    int fail = mpss_boot_sequence(c);
    if (fail != 0) {
        KIRQL irql;
        KeAcquireSpinLock(&c->status_lock, &irql);
        c->status.state = 3u;
        c->status.fail_code = (uint32_t)fail;
        KeReleaseSpinLock(&c->status_lock, irql);
        mlog_str(c, "[ERR] boot failed code="); mlog_u32(c, (uint32_t)fail); mlog_str(c, "\r\n");
        mlog_flush(c);
        mpss_teardown(c);
        PsTerminateSystemThread(STATUS_SUCCESS);
        return;
    }

    int saw_handover = 0, initial_queried = 0, smp2p_armed = 0, need_ssr = 0;
    uint32_t last_sv = 0xffffffffu;
    LARGE_INTEGER last_poll = { .QuadPart = 0 };
    LARGE_INTEGER last_flush = { .QuadPart = 0 };
    PVOID wait_objs[3] = { &c->stop_event, &c->ipcc_event, &c->cmd_event };

    while (InterlockedCompareExchange(&c->stop_flag, 0, 0) == 0) {
        int ipa_did_work = 0;
        service_smp2p_ack(c->smem, c->ipcc);
        uint32_t sv = 0u;
        if (read_smp2p_entry(c->smem, SMEM_SMP2P_IN, "slave-kernel", &sv)) {
            if (sv != last_sv) {
                last_sv = sv;
                mlog_str(c, "[SMP2P] slave-kernel="); mlog_hex64(c, sv); mlog_str(c, "\r\n");
            }
            if ((sv & 1u) == 0u) smp2p_armed = 1;
            if (smp2p_armed && (sv & 1u) != 0u) {
                mlog_str(c, "[SMP2P] MPSS FATAL!\r\n");
                sleep_ms(150u);
                static const uint32_t cids[2] = { SMEM_CRASH_MPSS, 611u };
                for (int ci = 0; ci < 2; ++ci) {
                    uint32_t coff = 0u, csz = 0u;
                    if (smem_find_item(c->smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, cids[ci], &coff, &csz) && csz > 0u) {
                        char msg[1024];
                        uint32_t n = (csz < sizeof(msg) - 1u) ? csz : (uint32_t)(sizeof(msg) - 1u);
                        copy_from_io(msg, c->smem + coff, n);
                        msg[n] = '\0';
                        for (uint32_t k = 0; k < n; ++k) if (msg[k] == '\0' || msg[k] < 32 || msg[k] >= 127) msg[k] = ' ';
                        mlog_str(c, "[CRASH"); mlog_u32(c, cids[ci]); mlog_str(c, " sz="); mlog_u32(c, csz); mlog_str(c, "] ");
                        mlog_str(c, msg); mlog_str(c, "\r\n");
                    }
                }
                KIRQL irql;
                KeAcquireSpinLock(&c->status_lock, &irql);
                c->status.state = 3u; c->status.fail_code = 0xFA7A1u;
                c->status.nas_reg_state = 0u; c->status.nas_ps_attach = 0u;
                c->status.uim_app_state = 0u;
                KeReleaseSpinLock(&c->status_lock, irql);
                c->wwan_data_connected = 0u;
                c->wwan_dpm_opened = 0u;
                c->wwan_pkt_handle = 0u;
                c->wwan_ipv4 = 0u;
                mlog_flush(c);
                need_ssr = 1;
                break;
            }
            if ((sv & (1u << 2)) && (sv & 0x100u) == 0u && !saw_handover) {
                saw_handover = 1;
                volatile uint8_t *rsc = map_io(PA_RSC_DRV2_BASE, SZ_RSC_DRV2);
                if (rsc) {
                    (void)rpmh_write_tcs2(rsc, c->mss_addr, 0u);
                    unmap_io(&rsc, SZ_RSC_DRV2);
                }
                (void)radio_mpss_advance(&c->lc, RADIO_MPSS_RUNNING);
                mlog_str(c, "[BOOT] MPSS RUNNING (mss.lvl handed over)\r\n");
            }
        }

        if (!c->active) {
            uint32_t doff = 0u, dsz = 0u, f0o = 0u, f0s = 0u, f1o = 0u, f1s = 0u;
            if (smem_find_item(c->smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_GLINK_DESC, &doff, &dsz) &&
                smem_find_item(c->smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_GLINK_FIFO0, &f0o, &f0s) &&
                smem_find_item(c->smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_GLINK_FIFO1, &f1o, &f1s) &&
                dsz >= 16u && f0s >= 4096u && f1s >= 4096u) {
                volatile uint32_t *descs = (volatile uint32_t *)(c->smem + doff);
                c->tx_tail = &descs[0]; c->tx_head = &descs[1];
                c->rx_tail = &descs[2]; c->rx_head = &descs[3];
                c->tx_fifo = c->smem + f0o; c->tx_len = f0s;
                c->rx_fifo = c->smem + f1o; c->rx_len = f1s;
                c->active = 1;
                glink_poll_once(c);
                if (!c->ver_acked) glink_send8(c, GLINK_CMD_VERSION, 1u, GLINK_FEAT_INTENT_REUSE);
            }
        } else {
            glink_poll_once(c);

            /* Dispatch pending user-mode QMI xfer if queued */
            if (c->xfer_pending && !c->xfer_tx_ok) {
                c->xfer_tx_ok = qrtr_emit(c, QRTR_TYPE_DATA, PORT_QMI_USER,
                                          c->xfer_dst_node, c->xfer_dst_port,
                                          c->xfer_tx_buf, c->xfer_tx_len);
                if (!c->xfer_tx_ok) {
                    c->xfer_pending = 0;
                    KeSetEvent(&c->xfer_done_event, IO_NO_INCREMENT, FALSE);
                }
            }

            /* Dispatch pending IPA QMI handshake & continuous GSI RX polling */
            if (c->ipa) {
                if (InterlockedExchange(&c->ipa->qmi_start_req, 0) != 0) {
                    if (!c->ipa->qmi_srv_announced) {
                        qrtr_announce_local(c, 0x31u, 0x101u, PORT_IPA_SRV);
                        c->ipa->qmi_srv_announced = 1;
                        mlog_str(c, "[IPA-QMI] announced AP server (svc=0x31, ins=1)\r\n");
                    }
                    ipa_qmi_send_init_driver(c);
                } else if (c->ipa->qmi_srv_announced && !c->ipa->qmi_init_sent) {
                    ipa_qmi_send_init_driver(c);
                }
                if (c->ipa->gsi_ready) {
                    for (uint32_t pass = 0u; pass < 32u; ++pass) {
                        if (!ipa_poll_rx_rings(c->ipa_gsi, c->ipa, &c->ipa_st)) break;
                        ipa_did_work = 1;
                    }
                }
            }

            /* Dispatch pending op-mode override from IOCTL */
            LONG req_mode = InterlockedExchange(&c->pending_op_mode, -1);
            if (req_mode >= 0 && req_mode <= 7 && c->dms_port) {
                (void)send_qmi_dms_set_op_mode(c, (uint8_t)req_mode);
            }

            /* Initial bring-up QMI sequence + 5s periodic telemetry refresh */
            if ((c->core_svc_mask & 0x7u) == 0x7u) {
                LARGE_INTEGER now;
                KeQuerySystemTimePrecise(&now);
                LONGLONG since_boot_ms = (now.QuadPart - c->boot_time_100ns.QuadPart) / 10000LL;
                if (!c->ipa_early_started && (c->core_svc_mask & (1u << 6)) != 0u) {
                    c->ipa_early_started = 1;
                    HANDLE th = NULL;
                    if (NT_SUCCESS(PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, ipa_early_init_thread, c))) {
                        ZwClose(th);
                    }
                }
                if (!initial_queried && since_boot_ms >= 800) {
                    initial_queried = 1;
                    (void)send_qmi_get(c, c->dms_node, c->dms_port, RADIO_DMS_GET_REV_ID);
                    (void)send_qmi_get(c, c->dms_node, c->dms_port, RADIO_DMS_GET_OP_MODE);
                    (void)send_qmi_get(c, c->uim_node, c->uim_port, RADIO_UIM_GET_CARD_STATUS);
                    (void)send_qmi_get(c, c->uim_node, c->uim_port, RADIO_UIM_GET_SLOTS_STATUS);
                    last_poll = now;
                } else if (initial_queried && !c->online_sent && since_boot_ms >= 1500) {
                    c->online_sent = 1;
                    (void)send_qmi_dms_set_op_mode(c, 0u); /* ONLINE */
                    mlog_str(c, "[QMI] sent DMS SET_OP_MODE(ONLINE)\r\n");
                } else if (initial_queried && InterlockedExchange(&c->slot_switch_pending, 0) != 0) {
                    if (c->provisioned_slot_1b != 0u) {
                        (void)send_qmi_uim_deprovision_gw(c);
                        c->provisioned_slot_1b = 0u;
                        c->usim_prov_sent = 0;
                    }
                    (void)send_qmi_get(c, c->uim_node, c->uim_port, RADIO_UIM_GET_CARD_STATUS);
                    (void)send_qmi_get(c, c->uim_node, c->uim_port, RADIO_UIM_GET_SLOTS_STATUS);
                    (void)send_qmi_get(c, c->nas_node, c->nas_port, RADIO_NAS_GET_SERVING_SYSTEM);
                    (void)send_qmi_get(c, c->nas_node, c->nas_port, 0x0025u);
                    last_poll = now;
                } else if (initial_queried && ((now.QuadPart - last_poll.QuadPart) / 10000LL) >= 3000) {
                    last_poll = now;
                    (void)send_qmi_get(c, c->dms_node, c->dms_port, RADIO_DMS_GET_OP_MODE);
                    (void)send_qmi_get(c, c->uim_node, c->uim_port, RADIO_UIM_GET_CARD_STATUS);
                    (void)send_qmi_get(c, c->uim_node, c->uim_port, RADIO_UIM_GET_SLOTS_STATUS);
                    (void)send_qmi_get(c, c->nas_node, c->nas_port, RADIO_NAS_GET_SERVING_SYSTEM);
                    (void)send_qmi_get(c, c->nas_node, c->nas_port, RADIO_NAS_GET_SIGNAL_INFO);
                    (void)send_qmi_get(c, c->nas_node, c->nas_port, 0x0031u); /* RF_BAND */
                    (void)send_qmi_get(c, c->nas_node, c->nas_port, 0x0025u); /* HOME_NET */
                }
            }
        }

        /* Refresh transport counters in snapshot */
        {
            LARGE_INTEGER now;
            KeQuerySystemTimePrecise(&now);
            KIRQL irql;
            KeAcquireSpinLock(&c->status_lock, &irql);
            c->status.uptime_ms = (uint32_t)((now.QuadPart - c->boot_time_100ns.QuadPart) / 10000LL);
            c->status.ipcc_glink_irqs = (uint32_t)InterlockedCompareExchange(&c->ipcc_glink_cnt, 0, 0);
            c->status.ipcc_smp2p_irqs = (uint32_t)InterlockedCompareExchange(&c->ipcc_smp2p_cnt, 0, 0);
            c->status.qrtr_rx_pkts = c->qrtr_rx_pkts;
            c->status.qrtr_tx_pkts = c->qrtr_tx_pkts;
            c->status.rmtfs_reqs = c->rmtfs_reqs;
            c->status.rmtfs_ok = c->rmtfs_ok;
            c->status.rmtfs_reads = c->rmtfs_reads;
            c->status.rmtfs_writes = c->rmtfs_writes;
            c->status.tftp_reqs = c->tftp_reqs;
            c->status.servloc_reqs = c->servloc_reqs;
            c->status.mpss_svcs_count = c->svc_count;
            c->status.core_svc_mask = c->core_svc_mask;
            KeReleaseSpinLock(&c->status_lock, irql);
            if (((now.QuadPart - last_flush.QuadPart) / 10000LL) >= 2000) {
                last_flush = now;
                mlog_flush(c);
            }
        }

        /* Wait until IPCC IRQ, IOCTL cmd, stop event, or short poll interval */
        if (ipa_did_work) continue;
        if (c->active && glink_rx_avail(c) >= 8u) continue;
        LARGE_INTEGER timeout;
        timeout.QuadPart = (c->ipa && c->ipa->gsi_ready) ? (-1LL * 10000LL) :
                           ((!c->active) ? (-10LL * 10000LL) : (-100LL * 10000LL));
        (void)KeWaitForMultipleObjects(3u, wait_objs, WaitAny, Executive, KernelMode, FALSE, &timeout, NULL);
    }

    if (need_ssr && ssr_restarts < 3u && InterlockedCompareExchange(&c->stop_flag, 0, 0) == 0) {
        ssr_restarts++;
        mlog_str(c, "[SSR] Auto-recovering MPSS after fatal crash (attempt ");
        mlog_u32(c, ssr_restarts); mlog_str(c, "/3)...\r\n");
        mlog_flush(c);
        mpss_teardown(c);
        /* Reset transient GLINK/QRTR/WWAN state before clean re-boot */
        c->active = 0; c->ver_acked = 0; c->local_open = 0; c->remote_open = 0;
        c->qrtr_hello_sent = 0; c->qrtr_hello_rx = 0; c->rcid = 0; c->liid_cnt = 0; c->riid_cnt = 0;
        c->svc_count = 0; c->core_svc_mask = 0;
        c->dms_node = 0; c->dms_port = 0; c->nas_node = 0; c->nas_port = 0;
        c->uim_node = 0; c->uim_port = 0; c->usim_prov_sent = 0; c->online_sent = 0;
        c->wwan_dpm_opened = 0; c->wwan_data_connected = 0; c->wwan_pkt_handle = 0;
        c->wwan_ipv4 = 0; c->wwan_gw = 0; c->wwan_mask = 0;
        KIRQL irql;
        KeAcquireSpinLock(&c->status_lock, &irql);
        memset(&c->status, 0, sizeof(c->status));
        c->status.version = SOCRATES_MODEM_STATUS_VERSION;
        c->status.dms_op_mode = 0xffu;
        c->status.uim_gw_pri = 0xffffu;
        KeReleaseSpinLock(&c->status_lock, irql);
        sleep_ms(2000u);
        if (InterlockedCompareExchange(&c->stop_flag, 0, 0) == 0) goto restart_mpss;
    }

    mlog_flush(c);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ============================================================================
 * SM8550 IPA v5.5 Phase 1 Bring-Up: IP0 Clock, QMP ipa_pc, APPS SMMU 0x4A0/0x4A2,
 * ipa_fws (PAS 15 @ 0x9B080000), and IPA/GSI Hardware Probe
 * ========================================================================== */
static int ipa_smmu_map_sids(SOCRATES_MODEM_CTX *c, uint32_t sid0, uint32_t sid1)
{
    if (c->ipa_smmu_active) return 1;
    c->ipa_smmu_s0 = 0xffffffffu;
    c->ipa_smmu_s1 = 0xffffffffu;
    c->ipa_smmu_cb_idx = 0xffffffffu;
    c->ipa_smmu = map_io(PA_APPS_SMMU, SZ_APPS_SMMU);
    if (!c->ipa_smmu) return 0;

    uint32_t sidr0 = rd32(c->ipa_smmu, 0x020u);
    uint32_t sidr1 = rd32(c->ipa_smmu, 0x024u);
    if (sidr0 == 0u || sidr0 == 0xffffffffu) { unmap_io(&c->ipa_smmu, SZ_APPS_SMMU); return 0; }
    uint32_t pg_sz = (sidr1 & (1u << 31)) ? 0x10000u : 0x1000u;
    uint32_t num_pg = 1u << (((sidr1 >> 28) & 7u) + 1u);
    uint32_t num_cb = sidr1 & 0xffu;
    uint32_t num_smr = sidr0 & 0xffu;
    if (num_smr > 128u) num_smr = 128u;
    uint32_t cb_base = num_pg * pg_sz;
    if (cb_base + pg_sz > SZ_APPS_SMMU || num_cb < 10u) { unmap_io(&c->ipa_smmu, SZ_APPS_SMMU); return 0; }

    uint32_t cb_used[8] = { 0 };
    uint32_t s0 = 0xffffffffu, s1 = 0xffffffffu;
    int cov0 = 0, cov1 = 0, conflict = 0;
    for (uint32_t i = 0u; i < num_smr; ++i) {
        uint32_t smr = rd32(c->ipa_smmu, 0x0800u + 4u * i);
        uint32_t s2cr = rd32(c->ipa_smmu, 0x0C00u + 4u * i);
        if (smr & 0x80000000u) {
            uint32_t id = smr & 0x7fffu;
            uint32_t mask = (smr >> 16) & 0x7fffu;
            int hit0 = (((sid0 ^ id) & ~mask) == 0u);
            int hit1 = (((sid1 ^ id) & ~mask) == 0u);
            if (hit0 || hit1) {
                uint32_t s2type = (s2cr >> 16) & 3u;
                uint32_t cb = s2cr & 0xffu;
                uint32_t sctlr = (s2type == 0u && cb < num_cb) ? rd32(c->ipa_smmu, cb_base + cb * pg_sz) : 0xffffffffu;
                mlog_str(c, "[IPA-SMMU] existing SMR="); mlog_u32(c, i);
                mlog_str(c, " id="); mlog_hex64(c, id);
                mlog_str(c, " s2type="); mlog_u32(c, s2type);
                mlog_str(c, " cb="); mlog_u32(c, cb);
                mlog_str(c, " sctlr="); mlog_hex64(c, sctlr); mlog_str(c, "\r\n");
                if (s2type == 1u || (s2type == 0u && (sctlr & 1u) == 0u)) {
                    if (hit0) cov0 = 1;
                    if (hit1) cov1 = 1;
                } else {
                    conflict = 1;
                }
            }
            if (((s2cr >> 16) & 3u) == 0u) {
                uint32_t cb = s2cr & 0xffu;
                cb_used[cb >> 5] |= (1u << (cb & 31u));
            }
        } else if (smr == 0u && s2cr == 0x00020000u) {
            if (s0 == 0xffffffffu) s0 = i;
            else if (s1 == 0xffffffffu) s1 = i;
        }
    }
    if (conflict) { unmap_io(&c->ipa_smmu, SZ_APPS_SMMU); return 0; }
    if (cov0 && cov1) {
        c->ipa_smmu_active = 1;
        c->ipa_st.smmu_cb = 0xfffeu;
        c->ipa_st.smmu_gfsr = rd32(c->ipa_smmu, 0x048u);
        return 1;
    }
    if ((!cov0 && s0 == 0xffffffffu) || (!cov1 && ((cov0 ? s0 : s1) == 0xffffffffu))) {
        unmap_io(&c->ipa_smmu, SZ_APPS_SMMU);
        return 0;
    }

    uint32_t cb_idx = 0xffffffffu;
    for (int32_t k = (int32_t)num_cb - 2; k >= 8; --k) {
        uint32_t uc = (uint32_t)k;
        if (cb_base + (uc + 1u) * pg_sz > SZ_APPS_SMMU) continue;
        if (cb_used[uc >> 5] & (1u << (uc & 31u))) continue;
        uint32_t sctlr = rd32(c->ipa_smmu, cb_base + uc * pg_sz + 0x00u);
        uint32_t fsr   = rd32(c->ipa_smmu, cb_base + uc * pg_sz + 0x58u);
        uint32_t cbar  = rd32(c->ipa_smmu, pg_sz + 4u * uc);
        uint32_t cba2r = rd32(c->ipa_smmu, pg_sz + 0x800u + 4u * uc);
        if ((sctlr & 0x61u) == 0u && (fsr & ~0x400u) == 0u &&
            ((cbar == 0u && cba2r == 0u) || (cbar == 0x0001F300u && cba2r == 1u))) {
            cb_idx = uc;
            break;
        }
    }
    if (cb_idx == 0xffffffffu) { unmap_io(&c->ipa_smmu, SZ_APPS_SMMU); return 0; }

    uint32_t cb_off = cb_base + cb_idx * pg_sz;
    c->ipa_smmu_pg_sz = pg_sz;
    c->ipa_smmu_cb_base = cb_base;
    c->ipa_smmu_cb_idx = cb_idx;

    wr32(c->ipa_smmu, cb_off + 0x000u, 0u);
    wr32(c->ipa_smmu, pg_sz + 0x800u + 4u * cb_idx, 0x00000001u);
    wr32(c->ipa_smmu, pg_sz + 0x000u + 4u * cb_idx, 0x0001F300u);
    wr32(c->ipa_smmu, cb_off + 0x010u, 0x00000060u);
    wr32(c->ipa_smmu, cb_off + 0x020u, 0u); wr32(c->ipa_smmu, cb_off + 0x024u, 0u);
    wr32(c->ipa_smmu, cb_off + 0x028u, 0u); wr32(c->ipa_smmu, cb_off + 0x02Cu, 0u);
    wr32(c->ipa_smmu, cb_off + 0x030u, 0x80A000A0u);
    wr32(c->ipa_smmu, cb_off + 0x034u, 0u); wr32(c->ipa_smmu, cb_off + 0x038u, 0u); wr32(c->ipa_smmu, cb_off + 0x03Cu, 0u);
    wr32(c->ipa_smmu, cb_off + 0x000u, 0x0A5F00E0u);

    if (!cov0) {
        c->ipa_smmu_s0 = s0;
        c->ipa_smmu_orig_s2cr0 = rd32(c->ipa_smmu, 0x0C00u + 4u * s0);
        wr32(c->ipa_smmu, 0x0C00u + 4u * s0, cb_idx);
        wr32(c->ipa_smmu, 0x0800u + 4u * s0, 0x80000000u | (sid0 & 0x7fffu));
    }
    if (!cov1) {
        uint32_t u1 = cov0 ? s0 : s1;
        c->ipa_smmu_s1 = u1;
        c->ipa_smmu_orig_s2cr1 = rd32(c->ipa_smmu, 0x0C00u + 4u * u1);
        wr32(c->ipa_smmu, 0x0C00u + 4u * u1, cb_idx);
        wr32(c->ipa_smmu, 0x0800u + 4u * u1, 0x80000000u | (sid1 & 0x7fffu));
    }
    wr32(c->ipa_smmu, 0x070u, 0u);
    (void)poll_mask_ms(c->ipa_smmu, 0x074u, 1u, 0u, 10u);
    c->ipa_smmu_active = 1;
    c->ipa_st.smmu_cb = cb_idx;
    c->ipa_st.smmu_gfsr = rd32(c->ipa_smmu, 0x048u);
    mlog_str(c, "[IPA-SMMU] Identity bypass CB="); mlog_u32(c, cb_idx);
    mlog_str(c, " sGFSR="); mlog_hex64(c, c->ipa_st.smmu_gfsr); mlog_str(c, "\r\n");
    return 1;
}

static void ipa_phase1_init(SOCRATES_MODEM_CTX *c)
{
    SOCRATES_IPA_STATUS *st = &c->ipa_st;
    if (c->ipa && c->ipa->gsi_ready) {
        SOCRATES_IPA_ENGINE *ipa = c->ipa;
        if (ipa->qmi_modem_ready) st->step_mask |= (1u << 9);
        if (ipa->qmi_uc_ready)    st->step_mask |= (1u << 10);
        if (ipa->qmi_ind_sent)    st->step_mask |= (1u << 11);
        st->ok = ((st->step_mask & 0x03FFu) == 0x03FFu) ? 1u : 0u;
        if (c->ipa_gsi && c->ipa_reg) {
            uint32_t aggr   = rd32(c->ipa_reg, 0x0120u); /* STATE_AGGR_ACTIVE */
            uint32_t irqst  = rd32(c->ipa_reg, 0xC008u); /* IPA_IRQ_STTS */
            uint32_t rx_st  = gsi_ch_state(c->ipa_gsi, ipa->ch_rx.ch_id);
            uint32_t tx_st  = gsi_ch_state(c->ipa_gsi, ipa->ch_tx.ch_id);
            uint32_t rx_rp  = ((rd32(c->ipa_gsi, 0x14000u + 0x80u * ipa->ch_rx.ch_id + 0x10u) - (uint32_t)ipa->ch_rx.tre_pa) / 16u) % ipa->ch_rx.count;
            uint32_t tx_rp  = ((rd32(c->ipa_gsi, 0x14000u + 0x80u * ipa->ch_tx.ch_id + 0x10u) - (uint32_t)ipa->ch_tx.tre_pa) / 16u) % ipa->ch_tx.count;
            uint32_t rx_ev  = ((rd32(c->ipa_gsi, 0x1C000u + 0x80u * ipa->ch_rx.ev_id + 0x10u) - (uint32_t)ipa->ch_rx.ev_pa) / 16u) % ipa->ch_rx.count;
            uint32_t tx_ev  = ((rd32(c->ipa_gsi, 0x1C000u + 0x80u * ipa->ch_tx.ev_id + 0x10u) - (uint32_t)ipa->ch_tx.ev_pa) / 16u) % ipa->ch_tx.count;
            uint32_t lan_ev = ((rd32(c->ipa_gsi, 0x1C000u + 0x80u * ipa->ch_lan.ev_id + 0x10u) - (uint32_t)ipa->ch_lan.ev_pa) / 16u) % ipa->ch_lan.count;
            mlog_str(c, "[IPA-DIAG] tx="); mlog_u32(c, st->tx_pkts);
            mlog_str(c, " rx="); mlog_u32(c, st->rx_pkts);
            mlog_str(c, " lan="); mlog_u32(c, st->lan_rx_pkts);
            mlog_str(c, " rawEv="); mlog_u32(c, ipa->rx_raw_ev);
            mlog_str(c, " rawLen="); mlog_u32(c, ipa->rx_raw_len);
            mlog_str(c, " q0="); mlog_hex64(c, ipa->rx_raw_q0);
            mlog_str(c, " lanLen="); mlog_u32(c, ipa->lan_raw_len);
            mlog_str(c, " lanQ0="); mlog_hex64(c, ipa->lan_raw_q0);
            mlog_str(c, " st(tx/rx)="); mlog_u32(c, tx_st); mlog_str(c, "/"); mlog_u32(c, rx_st);
            mlog_str(c, " rp(tx/rx)="); mlog_u32(c, tx_rp); mlog_str(c, "/"); mlog_u32(c, rx_rp);
            mlog_str(c, " ev(tx/rx/lan)="); mlog_u32(c, tx_ev); mlog_str(c, "/"); mlog_u32(c, rx_ev); mlog_str(c, "/"); mlog_u32(c, lan_ev);
            mlog_str(c, " aggr="); mlog_hex64(c, aggr);
            mlog_str(c, " irq="); mlog_hex64(c, irqst);
            mlog_str(c, "\r\n");
            mlog_flush(c);
        }
        return;
    }
    memset(st, 0, sizeof(*st));

    /* 0. Wait up to 10s for MPSS QMI_IPA service (0x31) to announce before touching SMEM 497 */
    for (uint32_t w = 0u; w < 100u; ++w) {
        if (c->core_svc_mask & (1u << 6)) break;
        sleep_ms(100u);
    }
    if ((c->core_svc_mask & (1u << 6)) == 0u) {
        mlog_str(c, "[IPA] MPSS svc 0x31 not yet ready\r\n"); mlog_flush(c);
        st->fail_code = 16u;
        return;
    }

    /* 1. Lookup CMD_DB BCM "IP0" and vote 120 MHz ON via RPMh TCS 2 */
    volatile uint8_t *db_io = map_io(RADIO_CMD_DB_BASE, RADIO_CMD_DB_BYTES);
    uint8_t *db_copy = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, RADIO_CMD_DB_BYTES, TAG_MODEM);
    if (!db_io || !db_copy) {
        unmap_io(&db_io, RADIO_CMD_DB_BYTES);
        if (db_copy) ExFreePoolWithTag(db_copy, TAG_MODEM);
        st->fail_code = 1u;
        return;
    }
    copy_from_io(db_copy, db_io, RADIO_CMD_DB_BYTES);
    unmap_io(&db_io, RADIO_CMD_DB_BYTES);

    radio_cmddb_arc bcm_ip0;
    int got_ip0 = radio_cmddb_lookup_arc(db_copy, RADIO_CMD_DB_BYTES, "IP0", &bcm_ip0);
    ExFreePoolWithTag(db_copy, TAG_MODEM);
    if (!got_ip0 || !bcm_ip0.addr) { st->fail_code = 2u; return; }

    uint32_t unit_khz = (uint32_t)bcm_ip0.vlvls[0] | ((uint32_t)bcm_ip0.vlvls[1] << 16);
    if (unit_khz == 0u) unit_khz = 1000u;
    uint32_t vote_y = 120000u / unit_khz;
    if (vote_y == 0u) vote_y = 1u;
    if (vote_y > 0x3fffu) vote_y = 0x3fffu;
    uint32_t bcm_cmd = (1u << 30) | (1u << 29) | (vote_y & 0x3fffu);

    st->ip0_addr = bcm_ip0.addr;
    st->ip0_unit_khz = unit_khz;
    st->ip0_vote = bcm_cmd;
    c->ipa_ip0_addr = bcm_ip0.addr;

    volatile uint8_t *rsc = map_io(PA_RSC_DRV2_BASE, SZ_RSC_DRV2);
    if (!rsc) { st->fail_code = 3u; return; }
    int ip0_ok = rpmh_write_tcs2(rsc, bcm_ip0.addr, bcm_cmd);
    unmap_io(&rsc, SZ_RSC_DRV2);
    mlog_str(c, "[IPA] IP0 addr="); mlog_hex64(c, bcm_ip0.addr);
    mlog_str(c, " unit_khz="); mlog_u32(c, unit_khz);
    mlog_str(c, " cmd="); mlog_hex64(c, bcm_cmd);
    mlog_str(c, " ok="); mlog_u32(c, (uint32_t)ip0_ok); mlog_str(c, "\r\n");
    mlog_flush(c);
    if (!ip0_ok) { st->fail_code = 4u; return; }
    st->step_mask |= (1u << 0);

    /* 2. Enable IPA power collapse register retention via AOSS QMP */
    int qmp_ok = aoss_qmp_send("{ class: bcm, res: ipa_pc, val: 1 }");
    mlog_str(c, "[IPA] QMP ipa_pc=1 ok="); mlog_u32(c, (uint32_t)qmp_ok); mlog_str(c, "\r\n");
    if (qmp_ok) st->step_mask |= (1u << 1);

    /* 3. APPS SMMU identity bypass for IPA SIDs 0x4A0 and 0x4A2 */
    if (!ipa_smmu_map_sids(c, 0x4A0u, 0x4A2u)) {
        mlog_str(c, "[IPA] SMMU map failed\r\n"); mlog_flush(c);
        st->fail_code = 5u;
        return;
    }
    st->step_mask |= (1u << 2);

    /* 4. Map IPA reg / shared / GSI MMIO and read probe IDs */
    if (!c->ipa_reg) c->ipa_reg = map_io(PA_IPA_REG, SZ_IPA_REG);
    if (!c->ipa_shared) c->ipa_shared = map_io(PA_IPA_SHARED, SZ_IPA_SHARED);
    if (!c->ipa_gsi) c->ipa_gsi = map_io(PA_IPA_GSI, SZ_IPA_GSI);
    if (!c->ipa_reg || !c->ipa_shared || !c->ipa_gsi) {
        st->fail_code = 6u;
        return;
    }
    st->step_mask |= (1u << 3);

    st->flavor_0 = rd32(c->ipa_reg, 0x0000u);
    st->shared_mem_size = rd32(c->ipa_reg, 0x005Cu);
    st->gsi_status_before = rd32(c->ipa_gsi, 0x25000u);
    st->gsi_hw_param_2 = rd32(c->ipa_gsi, 0x25040u);
    st->gsi_hw_param_4 = rd32(c->ipa_gsi, 0x25050u);
    mlog_str(c, "[IPA] FLAVOR0="); mlog_hex64(c, st->flavor_0);
    mlog_str(c, " SHMEM="); mlog_hex64(c, st->shared_mem_size);
    mlog_str(c, " GSI_ST_PRE="); mlog_hex64(c, st->gsi_status_before);
    mlog_str(c, " HWP2="); mlog_hex64(c, st->gsi_hw_param_2);
    mlog_str(c, " HWP4="); mlog_hex64(c, st->gsi_hw_param_4); mlog_str(c, "\r\n");
    mlog_flush(c);

    /* 5. Load & authenticate ipa_fws (PAS 15 @ 0x9B080000, 64 KiB) if GSI not yet enabled */
    if ((st->gsi_status_before & 1u) == 0u) {
        PVOID meta = NULL;
        SIZE_T meta_sz = 0u;
        if (!load_pil_image(c, L"\\??\\C:\\Windows\\System32\\drivers\\socrates_modem",
                            L"ipa_fws", PAS_ID_IPA, PA_IPA_FW_BASE, SZ_IPA_FW, &meta, &meta_sz)) {
            mlog_str(c, "[IPA] load_pil_image(ipa_fws) failed\r\n"); mlog_flush(c);
            st->fail_code = 7u;
            return;
        }
        radio_scm_regs regs;
        radio_pas_build_auth_reset(PAS_ID_IPA, &regs);
        int auth_ok = scm_call_regs(&regs);
        st->pas15_r0 = (uint32_t)regs.x[0];
        st->pas15_r1 = (uint32_t)regs.x[1];
        if (regs.x[0] != RADIO_SCM_INTERRUPTED) {
            MmFreeContiguousMemorySpecifyCache(meta, meta_sz, MmNonCached);
        }
        mlog_str(c, "[IPA] PAS_AUTH_AND_RESET(15 ipa_fws) ok="); mlog_u32(c, (uint32_t)auth_ok);
        mlog_str(c, " r0="); mlog_hex64(c, regs.x[0]);
        mlog_str(c, " r1="); mlog_hex64(c, regs.x[1]); mlog_str(c, "\r\n");
        mlog_flush(c);
        if (!auth_ok) { st->fail_code = 8u; return; }
    }
    st->step_mask |= (1u << 4);

    /* Poll GSI_STATUS.ENABLED */
    (void)poll_mask_ms(c->ipa_gsi, 0x25000u, 1u, 1u, 500u);
    st->gsi_status_after = rd32(c->ipa_gsi, 0x25000u);
    if ((st->gsi_status_after & 1u) == 0u) { st->fail_code = 9u; return; }
    st->step_mask |= (1u << 5);
    mlog_str(c, "[IPA] GSI_ST_POST="); mlog_hex64(c, st->gsi_status_after); mlog_str(c, "\r\n");

    /* 6. Allocate/open SMEM_IPA_FILTER_TABLE (497, 0x9000 B matching SM8550 MPSS) + SMP2P "ipa" power=ON */
    {
        uint32_t foff = 0u, fsz = 0u;
        int ok497 = smem_alloc_item(c->smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, 497u, 0x9000u, &foff, &fsz);
        mlog_str(c, "[IPA] SMEM 497 alloc ok="); mlog_u32(c, (uint32_t)ok497);
        mlog_str(c, " off="); mlog_hex64(c, foff); mlog_str(c, " sz="); mlog_hex64(c, fsz); mlog_str(c, "\r\n");
        /* Update SMP2P "ipa" entry bits: bit0=valid, bit1=clock_enabled */
        uint32_t soff = 0u, ssz = 0u;
        if (smem_find_item(c->smem, SMEM_HOST_APPS, SMEM_HOST_MPSS, SMEM_SMP2P_OUT, &soff, &ssz) && ssz >= 60u) {
            uint32_t cnt = (rd32(c->smem, soff + 12u) >> 16) & 0xffffu;
            for (uint32_t i = 0; i < cnt && i < 16u; ++i) {
                char nm[16];
                copy_from_io(nm, c->smem + soff + 20u + i * 20u, 16u);
                if (memcmp(nm, "ipa\0", 4u) == 0) {
                    wr32(c->smem, soff + 20u + i * 20u + 16u, 3u);
                    ipcc_ring_mpss(c->ipcc, IPCC_SIG_SMP2P);
                    break;
                }
            }
        }
    }

    /* 7. Allocate IPA engine & program IPA v5.5 HW/canaries/resources/endpoints */
    if (!c->ipa) {
        c->ipa = (SOCRATES_IPA_ENGINE *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*c->ipa), TAG_MODEM);
        if (!c->ipa) { st->fail_code = 10u; return; }
        memset(c->ipa, 0, sizeof(*c->ipa));
        KeInitializeSpinLock(&c->ipa->tx_lock);
        KeInitializeSpinLock(&c->ipa->rx_lock);
    }
    SOCRATES_IPA_ENGINE *ipa = c->ipa;
    ipa->net_rx_cb = modem_bridge_rx_dispatch;
    ipa->net_rx_ctx = c;
    if (ipa->gsi_ready) {
        st->step_mask |= 0x1C0u;
        if (ipa->qmi_modem_ready) st->step_mask |= (1u << 9);
        if (ipa->qmi_uc_ready)    st->step_mask |= (1u << 10);
        if (ipa->qmi_ind_sent)    st->step_mask |= (1u << 11);
        st->ok = ((st->step_mask & 0x03FFu) == 0x03FFu) ? 1u : 0u;
        return;
    }

    ipa->mem_offset = 8u * ((st->shared_mem_size >> 16) & 0xFFFFu);
    ipa->mem_size   = 8u * (st->shared_mem_size & 0xFFFFu);
    ipa_hw_program_v55(c->ipa_reg, c->ipa_shared, ipa->mem_offset);
    ipa->hw_ready = 1;
    st->step_mask |= (1u << 6);

    /* 7. Allocate coherent DMA pools & setup 4 GSI channels (12, 13, 11, 1) */
    ipa->zero_va     = (uint8_t *)ipa_alloc_dma(8192u, &ipa->zero_pa);
    ipa->table_va    = (uint64_t *)ipa_alloc_dma(4096u, &ipa->table_pa);
    ipa->cmd_pool_va = (uint8_t *)ipa_alloc_dma(4096u, &ipa->cmd_pool_pa);
    ipa->lan_bufs_va = (uint8_t *)ipa_alloc_dma(IPA_LAN_BUF_CNT * IPA_RX_BUF_SIZE, &ipa->lan_bufs_pa);
    ipa->rx_bufs_va  = (uint8_t *)ipa_alloc_dma(IPA_RX_BUF_CNT * IPA_RX_BUF_SIZE, &ipa->rx_bufs_pa);
    ipa->tx_bufs_va  = (uint8_t *)ipa_alloc_dma(IPA_TX_BUF_CNT * IPA_TX_BUF_SIZE, &ipa->tx_bufs_pa);
    ipa->rx_queue    = (IPA_RX_ITEM *)ExAllocatePool2(POOL_FLAG_NON_PAGED, IPA_RX_QUEUE_CAP * sizeof(IPA_RX_ITEM), TAG_MODEM);
    if (!ipa->zero_va || !ipa->table_va || !ipa->cmd_pool_va ||
        !ipa->lan_bufs_va || !ipa->rx_bufs_va || !ipa->tx_bufs_va || !ipa->rx_queue) {
        st->fail_code = 11u;
        return;
    }
    /* Populate table_va: [0]=zero_rule(0), [1]=filtered(eps 2,5,12,15), [2..20]=table_pa */
    ipa->table_va[0] = 0ULL;
    ipa->table_va[1] = (1ULL << IPA_EP_MODEM_TX) | (1ULL << IPA_EP_MODEM_Q6_5) |
                       (1ULL << IPA_EP_MODEM_AP_TX) | (1ULL << IPA_EP_MODEM_NLO_TX);
    for (uint32_t k = 0u; k < 20u; ++k) ipa->table_va[2u + k] = ipa->table_pa;
    __asm__ __volatile__("dsb sy" ::: "memory");

    /* Disable GSI IRQ delivery (we poll EV_CH_E_CNTXT_4), set INTYPE=IRQ */
    wr32(c->ipa_gsi, 0x25088u, 0u); /* CNTXT_TYPE_IRQ_MSK */
    wr32(c->ipa_gsi, 0x25220u, 1u); /* CNTXT_INTSET */

    if (!gsi_setup_channel(c->ipa_gsi, &ipa->ch_cmd, IPA_CH_CMD_TX, IPA_EV_CMD_TX, IPA_EP_CMD_TX, IPA_CMD_RING_CNT, 20u, 1, 1) ||
        !gsi_setup_channel(c->ipa_gsi, &ipa->ch_lan, IPA_CH_LAN_RX, IPA_EV_LAN_RX, IPA_EP_LAN_RX, IPA_LAN_RING_CNT, 9u, 0, 0) ||
        !gsi_setup_channel(c->ipa_gsi, &ipa->ch_tx,  IPA_CH_MODEM_TX, IPA_EV_MODEM_TX, IPA_EP_MODEM_TX, IPA_TX_RING_CNT, 25u, 1, 0) ||
        !gsi_setup_channel(c->ipa_gsi, &ipa->ch_rx,  IPA_CH_MODEM_RX, IPA_EV_MODEM_RX, IPA_EP_MODEM_RX, IPA_RX_RING_CNT, 9u, 0, 0)) {
        mlog_str(c, "[IPA] gsi_setup_channel failed\r\n"); mlog_flush(c);
        st->fail_code = 12u;
        return;
    }
    if (!gsi_start_channel(c->ipa_gsi, &ipa->ch_cmd)) {
        mlog_str(c, "[IPA] start AP_COMMAND_TX failed\r\n"); mlog_flush(c);
        st->fail_code = 13u;
        return;
    }
    st->step_mask |= (1u << 7);
    mlog_str(c, "[IPA] 4 GSI channels allocated + AP_COMMAND_TX started\r\n");
    mlog_flush(c);

    /* 8. Execute IPA immediate commands: mem_setup + table_setup */
    if (!ipa_run_mem_and_table_setup(c->ipa_reg, c->ipa_gsi, ipa)) {
        mlog_str(c, "[IPA] ipa_run_mem_and_table_setup failed\r\n"); mlog_flush(c);
        ipa_engine_teardown(c->ipa_gsi, ipa);
        st->fail_code = 14u;
        return;
    }
    st->step_mask |= (1u << 8);
    mlog_str(c, "[IPA] mem_setup + table_setup immediate commands OK!\r\n");

    /* 9. Start AP_LAN_RX + default route + AP_MODEM_TX + AP_MODEM_RX + replenish RX rings */
    if (!gsi_start_channel(c->ipa_gsi, &ipa->ch_lan) ||
        !gsi_start_channel(c->ipa_gsi, &ipa->ch_tx) ||
        !gsi_start_channel(c->ipa_gsi, &ipa->ch_rx)) {
        mlog_str(c, "[IPA] start LAN/MODEM channels failed\r\n"); mlog_flush(c);
        st->fail_code = 15u;
        return;
    }
    wr32(c->ipa_reg, 0x0054u, (uint32_t)IPA_EP_LAN_RX | ((uint32_t)IPA_EP_LAN_RX << 8) | (1u << 26) | (1u << 27)); /* ROUTE default pipe + HDR_TABLE + RETAIN_HDR */
    for (uint32_t i = 0u; i < IPA_LAN_BUF_CNT; ++i) {
        ipa_post_rx_buf(c->ipa_gsi, &ipa->ch_lan, ipa->lan_bufs_pa + (uint64_t)i * IPA_RX_BUF_SIZE,
                        (uint16_t)IPA_RX_BUF_SIZE, (i == IPA_LAN_BUF_CNT - 1u));
    }
    for (uint32_t i = 0u; i < IPA_RX_BUF_CNT; ++i) {
        ipa_post_rx_buf(c->ipa_gsi, &ipa->ch_rx, ipa->rx_bufs_pa + (uint64_t)i * IPA_RX_BUF_SIZE,
                        (uint16_t)IPA_RX_BUF_SIZE, (i == IPA_RX_BUF_CNT - 1u));
    }
    ipa->gsi_ready = 1;
    mlog_str(c, "[IPA] all 4 GSI channels RUNNING + 64 RX buffers armed\r\n");
    mlog_flush(c);

    /* 10. Trigger QMI_IPA (0x31) handshake in WorkerThread and wait up to 5s */
    InterlockedExchange(&ipa->qmi_start_req, 1);
    KeSetEvent(&c->cmd_event, IO_NO_INCREMENT, FALSE);
    for (uint32_t w = 0u; w < 500u; ++w) {
        if (ipa->qmi_modem_ready && ipa->qmi_uc_ready && ipa->qmi_ind_sent) break;
        sleep_ms(10u);
    }
    st->ok = ((st->step_mask & 0x03FFu) == 0x03FFu) ? 1u : 0u;
    mlog_str(c, "[IPA] init complete ok="); mlog_u32(c, st->ok);
    mlog_str(c, " stepMask="); mlog_hex64(c, st->step_mask); mlog_str(c, "\r\n");
    mlog_flush(c);
}

/* ============================================================================
 * In-Kernel WWAN Control Plane (called by SocratesNet.sys at PASSIVE_LEVEL)
 * ========================================================================== */
static uint32_t wwan_tlv_add(uint8_t *buf, uint32_t off, uint8_t type, const void *val, uint16_t len)
{
    buf[off] = type;
    buf[off + 1u] = (uint8_t)(len & 0xffu);
    buf[off + 2u] = (uint8_t)(len >> 8);
    if (len > 0u && val) memcpy(buf + off + 3u, val, len);
    return off + 3u + (uint32_t)len;
}

static int modem_qmi_xfer_sync(
    SOCRATES_MODEM_CTX *c,
    uint32_t svc_id,
    uint16_t msg_id,
    const uint8_t *tlvs,
    uint32_t tlv_len,
    uint8_t *rx_out,
    uint32_t *rx_len_out,
    uint32_t timeout_ms,
    uint16_t *qmi_res_out,
    uint16_t *qmi_err_out)
{
    if (rx_len_out) *rx_len_out = 0u;
    if (qmi_res_out) *qmi_res_out = 0xffffu;
    if (qmi_err_out) *qmi_err_out = 0xffffu;
    if (!c || 7u + tlv_len > SOCRATES_QMI_MAX_PAYLOAD) return 0;

    ExAcquireFastMutex(&c->xfer_mutex);
    uint32_t dst_node = 0u, dst_port = 0u;
    for (uint32_t i = 0; i < c->svc_count; ++i) {
        if (c->svcs[i].svc == svc_id) {
            dst_node = c->svcs[i].node;
            dst_port = c->svcs[i].port;
            break;
        }
    }
    if (dst_port == 0u) {
        ExReleaseFastMutex(&c->xfer_mutex);
        return 0;
    }

    uint16_t txn = (uint16_t)(0x4000u | ((uint32_t)InterlockedIncrement(&c->wwan_txn) & 0x3fffu));
    c->xfer_dst_node = dst_node;
    c->xfer_dst_port = dst_port;
    c->xfer_expect_txn = txn;
    c->xfer_expect_msg = msg_id;
    c->xfer_tx_buf[0] = 0x00u; /* REQ */
    c->xfer_tx_buf[1] = (uint8_t)(txn & 0xffu);
    c->xfer_tx_buf[2] = (uint8_t)(txn >> 8);
    c->xfer_tx_buf[3] = (uint8_t)(msg_id & 0xffu);
    c->xfer_tx_buf[4] = (uint8_t)(msg_id >> 8);
    c->xfer_tx_buf[5] = (uint8_t)(tlv_len & 0xffu);
    c->xfer_tx_buf[6] = (uint8_t)(tlv_len >> 8);
    if (tlv_len > 0u && tlvs) memcpy(c->xfer_tx_buf + 7u, tlvs, tlv_len);
    c->xfer_tx_len = 7u + tlv_len;
    c->xfer_rx_len = 0u;
    c->xfer_rx_ready = 0;
    c->xfer_tx_ok = 0;
    KeClearEvent(&c->xfer_done_event);
    c->xfer_pending = 1;
    KeSetEvent(&c->cmd_event, IO_NO_INCREMENT, FALSE);

    LARGE_INTEGER tmo;
    tmo.QuadPart = -(LONGLONG)timeout_ms * 10000LL;
    NTSTATUS ws = KeWaitForSingleObject(&c->xfer_done_event, Executive, KernelMode, FALSE, &tmo);
    c->xfer_pending = 0;

    int ok = 0;
    if (ws == STATUS_SUCCESS && c->xfer_rx_ready && c->xfer_rx_len >= 7u) {
        uint32_t rlen = c->xfer_rx_len;
        if (rx_out && rlen <= SOCRATES_QMI_MAX_PAYLOAD) memcpy(rx_out, c->xfer_rx_buf, rlen);
        if (rx_len_out) *rx_len_out = rlen;
        /* Parse mandatory QMI Result TLV 0x02 */
        uint32_t tlen = le16(c->xfer_rx_buf + 5u);
        uint32_t end = (7u + tlen < rlen) ? (7u + tlen) : rlen;
        for (uint32_t off = 7u; off + 3u <= end; ) {
            uint8_t t = c->xfer_rx_buf[off];
            uint16_t l = le16(c->xfer_rx_buf + off + 1u);
            off += 3u;
            if (off + l > end) break;
            if (t == 0x02u && l >= 4u) {
                uint16_t qr = le16(c->xfer_rx_buf + off);
                uint16_t qe = le16(c->xfer_rx_buf + off + 2u);
                if (qmi_res_out) *qmi_res_out = qr;
                if (qmi_err_out) *qmi_err_out = qe;
                ok = (qr == 0u && qe == 0u) ? 1 : 0;
                break;
            }
            off += l;
        }
    }
    ExReleaseFastMutex(&c->xfer_mutex);
    return ok;
}

static uint32_t modem_read_reg_dword(PCWSTR val_name, uint32_t def_val)
{
    UNICODE_STRING uk, uv;
    OBJECT_ATTRIBUTES oa;
    HANDLE hk = NULL;
    UCHAR kv_buf[64];
    ULONG rlen = 0u;
    uint32_t out = def_val;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !val_name) return out;
    RtlInitUnicodeString(&uk, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\SocratesModem\\Parameters");
    InitializeObjectAttributes(&oa, &uk, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&hk, KEY_READ, &oa))) return out;
    RtlInitUnicodeString(&uv, val_name);
    if (NT_SUCCESS(ZwQueryValueKey(hk, &uv, KeyValuePartialInformation, kv_buf, sizeof(kv_buf), &rlen))) {
        KEY_VALUE_PARTIAL_INFORMATION *kv = (KEY_VALUE_PARTIAL_INFORMATION *)kv_buf;
        if (kv->Type == REG_DWORD && kv->DataLength >= sizeof(ULONG)) {
            ULONG v = 0u;
            memcpy(&v, kv->Data, sizeof(ULONG));
            out = (uint32_t)v;
        }
    }
    ZwClose(hk);
    return out;
}

static void modem_write_reg_dword(PCWSTR val_name, uint32_t val)
{
    UNICODE_STRING uk, uv;
    OBJECT_ATTRIBUTES oa;
    HANDLE hk = NULL;
    ULONG disp = 0u;
    ULONG v = (ULONG)val;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !val_name) return;
    RtlInitUnicodeString(&uk, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\SocratesModem\\Parameters");
    InitializeObjectAttributes(&oa, &uk, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateKey(&hk, KEY_WRITE, &oa, 0u, NULL, REG_OPTION_NON_VOLATILE, &disp))) return;
    RtlInitUnicodeString(&uv, val_name);
    (void)ZwSetValueKey(hk, &uv, 0u, REG_DWORD, &v, sizeof(ULONG));
    ZwClose(hk);
}

static int modem_ascii_ieq(const char *a, size_t alen, const char *b)
{
    if (!a || !b) return 0;
    size_t i = 0u;
    for (; i < alen && b[i] != '\0'; ++i) {
        char ca = a[i], cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + 32);
        if (ca != cb) return 0;
    }
    return (i == alen && b[i] == '\0') ? 1 : 0;
}

static const char *modem_default_apn_for_ctx(SOCRATES_MODEM_CTX *c)
{
    uint32_t mcc = c->status.nas_mcc;
    uint32_t mnc = c->status.nas_mnc;
    if (mcc == 460u) {
        if (mnc == 0u || mnc == 2u || mnc == 4u || mnc == 7u || mnc == 8u) return "cmnet";
        if (mnc == 1u || mnc == 6u || mnc == 9u) return "3gnet";
        if (mnc == 3u || mnc == 5u || mnc == 11u) return "ctnet";
        if (mnc == 15u) return "cbnet";
    }
    uint32_t sel = (c->selected_slot_idx < 2u) ? c->selected_slot_idx : 0u;
    const char *sc = c->status.slot_carrier[sel];
    if (sc[0] == 'C' && sc[1] == 'M' && sc[2] == 'C' && sc[3] == 'C') return "cmnet";
    if (sc[0] == 'C' && sc[1] == 'U' && sc[2] == 'C' && sc[3] == 'C') return "3gnet";
    if (sc[0] == 'C' && sc[1] == 'T' && sc[2] == 'C' && sc[3] == 'C') return "ctnet";
    if (sc[0] == 'C' && sc[1] == 'B' && sc[2] == 'N' && sc[3] == '\0') return "cbnet";
    return NULL;
}

static uint8_t modem_wwan_find_data_profile(SOCRATES_MODEM_CTX *c, uint8_t *rx, const char *want_apn)
{
    if (!want_apn || !want_apn[0]) return 1u;
    uint32_t rlen = 0u;
    uint16_t qr = 0u, qe = 0u;
    if (!modem_qmi_xfer_sync(c, 1u, 0x002Au, NULL, 0u, rx, &rlen, 3000u, &qr, &qe)) {
        return 1u;
    }
    uint16_t list_len = 0u;
    const uint8_t *lp = radio_qmi_find_tlv(rx, rlen, 0x01u, &list_len);
    if (!lp || list_len < 1u) return 1u;

    uint8_t prof_ids[16];
    uint32_t prof_cnt = 0u;
    uint8_t cnt = lp[0];
    size_t pos = 1u;
    for (uint8_t i = 0u; i < cnt && pos + 3u <= (size_t)list_len; ++i) {
        uint8_t ptype = lp[pos + 0u];
        uint8_t pidx  = lp[pos + 1u];
        uint8_t nlen  = lp[pos + 2u];
        pos += 3u;
        if (pos + (size_t)nlen > (size_t)list_len) break;
        pos += (size_t)nlen;
        if (ptype == 0u /* 3GPP */ && pidx > 0u && prof_cnt < 16u) {
            prof_ids[prof_cnt++] = pidx;
        }
    }

    for (uint32_t i = 0u; i < prof_cnt; ++i) {
        uint8_t req_tlv[16];
        uint8_t pid[2] = { 0u /* 3GPP */, prof_ids[i] };
        uint32_t tlen = wwan_tlv_add(req_tlv, 0u, 0x01u, pid, 2u);
        if (!modem_qmi_xfer_sync(c, 1u, 0x002Bu, req_tlv, tlen, rx, &rlen, 3000u, &qr, &qe)) continue;
        uint16_t apn_len = 0u;
        const uint8_t *ap = radio_qmi_find_tlv(rx, rlen, 0x14u, &apn_len);
        if (!ap || apn_len == 0u) continue;
        if (modem_ascii_ieq((const char *)ap, apn_len, "ims") ||
            modem_ascii_ieq((const char *)ap, apn_len, "sos")) {
            continue;
        }
        if (modem_ascii_ieq((const char *)ap, apn_len, want_apn)) {
            return prof_ids[i];
        }
    }
    return 1u;
}

static void modem_wwan_fill_state(SOCRATES_MODEM_CTX *c, SOCRATES_WWAN_STATE *st)
{
    if (!c || !st) return;
    memset(st, 0, sizeof(*st));
    KIRQL irql;
    KeAcquireSpinLock(&c->status_lock, &irql);
    st->modem_online = (c->status.state == 1u || c->status.state == 2u) ? 1u : 0u;
    st->sim_ready = (c->status.uim_app_state == 7u) ? 1u : 0u;
    st->registered = (c->status.nas_reg_state == 1u) ? 1u : 0u;
    st->ps_attached = (c->status.nas_ps_attach == 1u) ? 1u : 0u;
    st->mcc = c->status.nas_mcc;
    st->mnc = c->status.nas_mnc;
    st->rat = c->status.nas_rat;
    st->rsrp_dbm = c->status.nas_rsrp_dbm;
    st->snr_x10 = c->status.nas_snr_tenth_db;
    memcpy(st->home_name, c->status.home_net_name, sizeof(st->home_name) - 1u);
    st->home_name[sizeof(st->home_name) - 1u] = '\0';
    memcpy(st->fw_rev, c->status.dms_rev, sizeof(st->fw_rev) - 1u);
    st->fw_rev[sizeof(st->fw_rev) - 1u] = '\0';
    st->num_slots = 2u;
    st->active_slot_idx = (c->selected_slot_idx < 2u) ? c->selected_slot_idx : 0u;
    st->slot_present[0] = c->slot_present[0];
    st->slot_present[1] = c->slot_present[1];
    st->slot_ready[0] = (c->slot_present[0] && (c->slot_app_state[0] == 7u || c->slot_aid_len[0] > 0u)) ? 1u : 0u;
    st->slot_ready[1] = (c->slot_present[1] && (c->slot_app_state[1] == 7u || c->slot_aid_len[1] > 0u)) ? 1u : 0u;
    memcpy(st->slot_carrier, c->status.slot_carrier, sizeof(st->slot_carrier));
    KeReleaseSpinLock(&c->status_lock, irql);

    st->radio_sw_on = c->wwan_radio_sw_on;
    st->data_connected = c->wwan_data_connected;
    st->ipv4 = c->wwan_ipv4;
    st->mask = c->wwan_mask;
    st->gw = c->wwan_gw;
    st->dns1 = c->wwan_dns1;
    st->dns2 = c->wwan_dns2;
    st->mtu = c->wwan_mtu ? c->wwan_mtu : 1432u;
}

static int modem_wwan_connect_locked(SOCRATES_MODEM_CTX *c, const char *req_apn)
{
    if (c->wwan_data_connected && c->wwan_ipv4 != 0u) return 1;
    if (!c->wwan_radio_sw_on) return 0;

    /* 1. Ensure IPA v5.5 + GSI engine initialized */
    if (!c->ipa || !c->ipa->gsi_ready) {
        if (InterlockedCompareExchange(&c->ipa_busy, 1, 0) != 0) return 0;
        ipa_phase1_init(c);
        InterlockedExchange(&c->ipa_busy, 0);
        if (!c->ipa || !c->ipa->gsi_ready) return 0;
    }

    uint8_t *rx = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, SOCRATES_QMI_MAX_PAYLOAD, TAG_MODEM);
    if (!rx) return 0;
    uint8_t tlvs[128];
    uint32_t tlen = 0u, rlen = 0u;
    uint16_t qr = 0u, qe = 0u;
    int ok = 0;

    /* 2. Open DPM hardware port & configure WDA QMAPv5 + WDS mux/sub/IPv4 once */
    if (!c->wwan_dpm_opened) {
        uint8_t hw[17];
        hw[0] = 1u;
        *(uint32_t *)(hw + 1u) = 4u;  /* EP_TYPE_EMBEDDED */
        *(uint32_t *)(hw + 5u) = 1u;  /* iface 1 */
        *(uint32_t *)(hw + 9u) = 2u;  /* rx_ep = AP_MODEM_TX (2) */
        *(uint32_t *)(hw + 13u) = 24u; /* tx_ep = AP_MODEM_RX (24 on SM8550) */
        tlen = wwan_tlv_add(tlvs, 0u, 0x11u, hw, 17u);
        (void)modem_qmi_xfer_sync(c, 47u, 0x0020u, tlvs, tlen, rx, &rlen, 5000u, &qr, &qe);

        uint32_t u_rawip = 2u, u_qmap5 = 9u, u_dlcnt = 32u, u_dlsz = 32768u;
        uint32_t ep[2] = { 4u, 1u };
        tlen = 0u;
        tlen = wwan_tlv_add(tlvs, tlen, 0x11u, &u_rawip, 4u);
        tlen = wwan_tlv_add(tlvs, tlen, 0x12u, &u_qmap5, 4u);
        tlen = wwan_tlv_add(tlvs, tlen, 0x13u, &u_qmap5, 4u);
        tlen = wwan_tlv_add(tlvs, tlen, 0x15u, &u_dlcnt, 4u);
        tlen = wwan_tlv_add(tlvs, tlen, 0x16u, &u_dlsz, 4u);
        tlen = wwan_tlv_add(tlvs, tlen, 0x17u, ep, 8u);
        (void)modem_qmi_xfer_sync(c, 26u, 0x0020u, tlvs, tlen, rx, &rlen, 5000u, &qr, &qe);

        c->wwan_dpm_opened = 1u;
    }

    /* 3. Canonical QMI WDS sequence for SM8550 MPSS:
     *    BIND_MUX_DATA_PORT (0x00A2) -> BIND_SUBSCRIPTION (0x00AF) -> SET_IP_FAMILY (0x004D) -> START (0x0020, profile)
     *    Note: Both SIM slots provision into GW_PRIMARY, which in WDS_BIND_SUBSCRIPTION (0x00AF) is sub_id=1
     *    (WDS_PRIMARY_SUBS_V01; 0=DONT_CARE). Also match carrier APN profile (e.g. CMCC Profile 3 "CMNET")
     *    because empty Profile 1 on CMCC 5G NR SA can attach IPv6-only (err=14, verbose 2/208).
     *    Never send bare TLV 0x14 (APN) without profile TLV 0x31 on SM8550 (ds_rmnet_meta_sm.c:5622 assert). */
    if (c->status.nas_reg_state != 1u) {
        mlog_str(c, "[WWAN] WDS_START skipped: not registered yet\r\n");
        mlog_flush(c);
        ExFreePoolWithTag(rx, TAG_MODEM);
        return 0;
    }

    const char *want_apn = (req_apn && req_apn[0]) ? req_apn : modem_default_apn_for_ctx(c);
    uint32_t sub_order[2] = { 1u /* WDS_PRIMARY_SUBS */, 0u /* WDS_DONT_CARE fallback */ };
    uint8_t prof_order[2] = { 1u, 1u };
    uint32_t prof_cnt = 1u;

    /* Bind WDS_PRIMARY_SUBS before inspecting 3GPP profile list for carrier APN match */
    {
        uint32_t prim = 1u;
        tlen = wwan_tlv_add(tlvs, 0u, 0x01u, &prim, 4u);
        (void)modem_qmi_xfer_sync(c, 1u, 0x00AFu, tlvs, tlen, rx, &rlen, 3000u, &qr, &qe);
        uint8_t matched = modem_wwan_find_data_profile(c, rx, want_apn);
        if (matched != 1u) {
            prof_order[0] = matched;
            prof_order[1] = 1u;
            prof_cnt = 2u;
        }
    }

    for (uint32_t si = 0u; si < 2u && !ok; ++si) {
        uint32_t sub_id = sub_order[si];
        uint32_t ep[2] = { 4u, 1u };
        uint8_t mux_id = 1u;

        tlen = 0u;
        tlen = wwan_tlv_add(tlvs, tlen, 0x10u, ep, 8u);
        tlen = wwan_tlv_add(tlvs, tlen, 0x11u, &mux_id, 1u);
        (void)modem_qmi_xfer_sync(c, 1u, 0x00A2u, tlvs, tlen, rx, &rlen, 5000u, &qr, &qe);

        tlen = wwan_tlv_add(tlvs, 0u, 0x01u, &sub_id, 4u);
        (void)modem_qmi_xfer_sync(c, 1u, 0x00AFu, tlvs, tlen, rx, &rlen, 5000u, &qr, &qe);

        uint8_t ip4 = 4u;
        tlen = wwan_tlv_add(tlvs, 0u, 0x01u, &ip4, 1u);
        (void)modem_qmi_xfer_sync(c, 1u, 0x004Du, tlvs, tlen, rx, &rlen, 5000u, &qr, &qe);

        for (uint32_t pi = 0u; pi < prof_cnt && !ok; ++pi) {
            uint8_t prof = prof_order[pi];
            tlen = wwan_tlv_add(tlvs, 0u, 0x31u, &prof, 1u);
            int start_ok = modem_qmi_xfer_sync(c, 1u, 0x0020u, tlvs, tlen, rx, &rlen, 25000u, &qr, &qe);
            uint16_t vtype = 0u, vreason = 0u;
            {
                uint16_t vl = 0u;
                const uint8_t *vp = radio_qmi_find_tlv(rx, rlen, 0x11u, &vl);
                if (vp && vl >= 4u) {
                    vtype = le16(vp + 0u);
                    vreason = le16(vp + 2u);
                }
            }
            mlog_str(c, "[WWAN] WDS_START sub="); mlog_u32(c, sub_id);
            mlog_str(c, " prof="); mlog_u32(c, prof);
            mlog_str(c, " ok="); mlog_u32(c, (uint32_t)start_ok);
            mlog_str(c, " res="); mlog_u32(c, qr); mlog_str(c, " err="); mlog_u32(c, qe);
            if (!start_ok && vtype != 0u) {
                mlog_str(c, " vcer="); mlog_u32(c, vtype);
                mlog_str(c, "/"); mlog_u32(c, vreason);
            }
            mlog_str(c, "\r\n");
            if (start_ok || qe == 26u /* ERR_NO_EFFECT: already active */) {
                uint32_t rend = (rlen >= 7u) ? (7u + le16(rx + 5u)) : 0u;
                if (rend > rlen) rend = rlen;
                for (uint32_t off = 7u; off + 3u <= rend; ) {
                    uint8_t t = rx[off];
                    uint16_t l = le16(rx + off + 1u);
                    off += 3u;
                    if (off + l > rend) break;
                    if (t == 0x01u && l >= 4u) {
                        c->wwan_pkt_handle = le32(rx + off);
                        break;
                    }
                    off += l;
                }
                ok = 1;
                break;
            }
            if (qe != 14u) break;
        }
    }

    /* 4. WDS_GET_CURRENT_SETTINGS (IPv4 addr/gw/mask/DNS/MTU) */
    if (ok) {
        uint32_t req_mask = 0x00001F3Fu;
        tlen = wwan_tlv_add(tlvs, 0u, 0x10u, &req_mask, 4u);
        if (modem_qmi_xfer_sync(c, 1u, 0x002Du, tlvs, tlen, rx, &rlen, 5000u, &qr, &qe)) {
            uint32_t rend = (rlen >= 7u) ? (7u + le16(rx + 5u)) : 0u;
            if (rend > rlen) rend = rlen;
            uint32_t ipv4 = 0u, gw = 0u, mask = 0u, dns1 = 0u, dns2 = 0u, mtu = 1432u;
            for (uint32_t off = 7u; off + 3u <= rend; ) {
                uint8_t t = rx[off];
                uint16_t l = le16(rx + off + 1u);
                off += 3u;
                if (off + l > rend) break;
                if (l == 4u) {
                    uint32_t v = le32(rx + off);
                    if (t == 0x1Eu) ipv4 = v;
                    else if (t == 0x20u) gw = v;
                    else if (t == 0x21u) mask = v;
                    else if (t == 0x15u) dns1 = v;
                    else if (t == 0x16u) dns2 = v;
                    else if (t == 0x29u && v >= 576u && v <= 1500u) mtu = v;
                }
                off += l;
            }
            if (ipv4 != 0u) {
                c->wwan_ipv4 = ipv4;
                c->wwan_gw = gw ? gw : ipv4;
                c->wwan_mask = mask ? mask : 0xFFFFFFFCu;
                c->wwan_dns1 = dns1 ? dns1 : 0xDF050505u; /* 223.5.5.5 fallback */
                c->wwan_dns2 = dns2;
                c->wwan_mtu = mtu;
                c->wwan_data_connected = 1u;
                mlog_str(c, "[WWAN] CONNECTED ipv4="); mlog_hex64(c, ipv4);
                mlog_str(c, " gw="); mlog_hex64(c, c->wwan_gw);
                mlog_str(c, " mask="); mlog_hex64(c, c->wwan_mask);
                mlog_str(c, " dns1="); mlog_hex64(c, c->wwan_dns1);
                mlog_str(c, " mtu="); mlog_u32(c, mtu); mlog_str(c, "\r\n");
            } else {
                ok = 0;
            }
        } else {
            ok = 0;
        }
    }

    mlog_flush(c);
    ExFreePoolWithTag(rx, TAG_MODEM);
    return ok;
}

static void modem_wwan_disconnect_locked(SOCRATES_MODEM_CTX *c)
{
    if (c->wwan_data_connected && c->wwan_pkt_handle != 0u) {
        uint8_t tlvs[16];
        uint32_t tlen = wwan_tlv_add(tlvs, 0u, 0x01u, &c->wwan_pkt_handle, 4u);
        uint16_t qr = 0u, qe = 0u;
        int ok = modem_qmi_xfer_sync(c, 1u, 0x0021u, tlvs, tlen, NULL, NULL, 5000u, &qr, &qe);
        mlog_str(c, "[WWAN] WDS_STOP ok="); mlog_u32(c, (uint32_t)ok);
        mlog_str(c, " res="); mlog_u32(c, qr); mlog_str(c, " err="); mlog_u32(c, qe); mlog_str(c, "\r\n");
        mlog_flush(c);
    }
    c->wwan_data_connected = 0u;
    c->wwan_pkt_handle = 0u;
    c->wwan_ipv4 = 0u;
    c->wwan_gw = 0u;
    c->wwan_mask = 0u;
    c->wwan_dns1 = 0u;
    c->wwan_dns2 = 0u;
}

static int modem_bridge_ctrl_fn(void *modem_ctx, uint32_t cmd, SOCRATES_WWAN_STATE *state)
{
    SOCRATES_MODEM_CTX *c = (SOCRATES_MODEM_CTX *)modem_ctx;
    if (!c) return 0;

    if (cmd == SOCRATES_WWAN_CMD_QUERY_STATE) {
        if (state) modem_wwan_fill_state(c, state);
        return 1;
    }
    if (cmd == SOCRATES_WWAN_CMD_CONNECT) {
        char apn_copy[64];
        apn_copy[0] = '\0';
        if (state && state->apn[0]) {
            uint32_t i = 0u;
            while (state->apn[i] && i + 1u < sizeof(apn_copy)) { apn_copy[i] = state->apn[i]; i++; }
            apn_copy[i] = '\0';
        }
        KeWaitForSingleObject(&c->wwan_mutex, Executive, KernelMode, FALSE, NULL);
        int ok = modem_wwan_connect_locked(c, apn_copy);
        if (state) modem_wwan_fill_state(c, state);
        KeReleaseMutex(&c->wwan_mutex, FALSE);
        return ok;
    }
    if (cmd == SOCRATES_WWAN_CMD_DISCONNECT) {
        KeWaitForSingleObject(&c->wwan_mutex, Executive, KernelMode, FALSE, NULL);
        modem_wwan_disconnect_locked(c);
        if (state) modem_wwan_fill_state(c, state);
        KeReleaseMutex(&c->wwan_mutex, FALSE);
        return 1;
    }
    if (cmd == SOCRATES_WWAN_CMD_SET_RADIO) {
        uint32_t on = (state && state->radio_sw_on) ? 1u : 0u;
        KeWaitForSingleObject(&c->wwan_mutex, Executive, KernelMode, FALSE, NULL);
        c->wwan_radio_sw_on = on;
        if (!on) modem_wwan_disconnect_locked(c);
        if (state) modem_wwan_fill_state(c, state);
        KeReleaseMutex(&c->wwan_mutex, FALSE);
        mlog_str(c, "[WWAN] SET_RADIO sw_on="); mlog_u32(c, on); mlog_str(c, "\r\n");
        mlog_flush(c);
        return 1;
    }
    if (cmd == SOCRATES_WWAN_CMD_SELECT_SLOT) {
        uint32_t target = (state && state->active_slot_idx < 2u) ? state->active_slot_idx : 0u;
        KeWaitForSingleObject(&c->wwan_mutex, Executive, KernelMode, FALSE, NULL);
        modem_wwan_disconnect_locked(c);
        KIRQL irql;
        KeAcquireSpinLock(&c->status_lock, &irql);
        c->selected_slot_idx = target;
        c->user_pinned_slot = 1u;
        c->status.uim_active_slot = target + 1u;
        c->status.uim_gw_pri = 0xffffu;
        c->status.uim_app_state = 0u;
        c->status.nas_reg_state = 0u;
        c->status.nas_cs_attach = 0u;
        c->status.nas_ps_attach = 0u;
        c->status.nas_rat = 0u;
        c->status.nas_mcc = 0u;
        c->status.nas_mnc = 0u;
        c->status.nas_rsrp_dbm = 0;
        c->status.home_net_name[0] = '\0';
        KeReleaseSpinLock(&c->status_lock, irql);
        modem_write_reg_dword(L"ActiveSlot", target);
        InterlockedExchange(&c->slot_switch_pending, 1);
        if (state) modem_wwan_fill_state(c, state);
        KeReleaseMutex(&c->wwan_mutex, FALSE);
        mlog_str(c, "[WWAN] SELECT_SLOT idx="); mlog_u32(c, target); mlog_str(c, " (persisted)\r\n");
        mlog_flush(c);
        return 1;
    }
    return 0;
}

/* ============================================================================
 * WDM IRP Dispatchers (Create/Close, DeviceControl, Shutdown, Unload)
 * ========================================================================== */
static NTSTATUS DispatchCreateClose(PDEVICE_OBJECT dev, PIRP irp)
{
    UNREFERENCED_PARAMETER(dev);
    irp->IoStatus.Status = STATUS_SUCCESS;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS DispatchDeviceControl(PDEVICE_OBJECT dev, PIRP irp)
{
    UNREFERENCED_PARAMETER(dev);
    SOCRATES_MODEM_CTX *c = g_ctx;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
    ULONG in_len = sp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG out_len = sp->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID buf = irp->AssociatedIrp.SystemBuffer;
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    if (!c) {
        st = STATUS_DEVICE_NOT_READY;
    } else if (code == IOCTL_SOCRATES_MODEM_GET_STATUS) {
        if (out_len < SOCRATES_MODEM_STATUS_V1_SIZE || !buf) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            ULONG copy_len = (out_len >= sizeof(SOCRATES_MODEM_STATUS))
                                 ? (ULONG)sizeof(SOCRATES_MODEM_STATUS)
                                 : (ULONG)SOCRATES_MODEM_STATUS_V1_SIZE;
            KIRQL irql;
            KeAcquireSpinLock(&c->status_lock, &irql);
            memcpy(buf, &c->status, copy_len);
            KeReleaseSpinLock(&c->status_lock, irql);
            st = STATUS_SUCCESS;
            info = copy_len;
        }
    } else if (code == IOCTL_SOCRATES_MODEM_SET_OP_MODE) {
        if (in_len < sizeof(uint32_t) || !buf) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            uint32_t mode = *(const uint32_t *)buf;
            if (mode > 7u) {
                st = STATUS_INVALID_PARAMETER;
            } else {
                InterlockedExchange(&c->pending_op_mode, (LONG)mode);
                KeSetEvent(&c->cmd_event, IO_NO_INCREMENT, FALSE);
                st = STATUS_SUCCESS;
                info = 0;
            }
        }
    } else if (code == IOCTL_SOCRATES_MODEM_QMI_XFER) {
        if (in_len < sizeof(SOCRATES_QMI_XFER) || out_len < sizeof(SOCRATES_QMI_XFER) || !buf) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            SOCRATES_QMI_XFER *xf = (SOCRATES_QMI_XFER *)buf;
            if (xf->tx_len < 7u || xf->tx_len > SOCRATES_QMI_MAX_PAYLOAD) {
                st = STATUS_INVALID_PARAMETER;
            } else {
                ExAcquireFastMutex(&c->xfer_mutex);
                uint32_t dst_node = 0u, dst_port = 0u;
                for (uint32_t i = 0; i < c->svc_count; ++i) {
                    if (c->svcs[i].svc == xf->service_id) {
                        dst_node = c->svcs[i].node;
                        dst_port = c->svcs[i].port;
                        break;
                    }
                }
                xf->rx_len = 0u;
                if (dst_port == 0u) {
                    xf->status = 1u; /* NO_SVC */
                } else {
                    c->xfer_dst_node = dst_node;
                    c->xfer_dst_port = dst_port;
                    c->xfer_expect_txn = le16(xf->payload + 1u);
                    c->xfer_expect_msg = le16(xf->payload + 3u);
                    c->xfer_tx_len = xf->tx_len;
                    memcpy(c->xfer_tx_buf, xf->payload, xf->tx_len);
                    c->xfer_rx_len = 0u;
                    c->xfer_rx_ready = 0;
                    c->xfer_tx_ok = 0;
                    KeClearEvent(&c->xfer_done_event);
                    c->xfer_pending = 1;
                    KeSetEvent(&c->cmd_event, IO_NO_INCREMENT, FALSE);

                    uint32_t tmo_ms = (xf->timeout_ms > 0u && xf->timeout_ms <= 45000u) ? xf->timeout_ms : 3000u;
                    LARGE_INTEGER tmo;
                    tmo.QuadPart = -(LONGLONG)tmo_ms * 10000LL;
                    NTSTATUS ws = KeWaitForSingleObject(&c->xfer_done_event, Executive, KernelMode, FALSE, &tmo);
                    c->xfer_pending = 0;
                    if (ws == STATUS_SUCCESS && c->xfer_rx_ready) {
                        xf->rx_len = c->xfer_rx_len;
                        memcpy(xf->payload, c->xfer_rx_buf, c->xfer_rx_len);
                        xf->status = 0u; /* OK */
                    } else if (!c->xfer_tx_ok && ws == STATUS_SUCCESS) {
                        xf->status = 2u; /* TX_FAIL */
                    } else {
                        xf->status = 3u; /* TIMEOUT */
                    }
                }
                ExReleaseFastMutex(&c->xfer_mutex);
                st = STATUS_SUCCESS;
                info = sizeof(SOCRATES_QMI_XFER);
            }
        }
    } else if (code == IOCTL_SOCRATES_MODEM_IPA_INIT) {
        if (out_len < sizeof(SOCRATES_IPA_STATUS) || !buf) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else if (InterlockedCompareExchange(&c->ipa_busy, 1, 0) != 0) {
            st = STATUS_DEVICE_BUSY;
        } else {
            ipa_phase1_init(c);
            memcpy(buf, &c->ipa_st, sizeof(SOCRATES_IPA_STATUS));
            InterlockedExchange(&c->ipa_busy, 0);
            st = STATUS_SUCCESS;
            info = sizeof(SOCRATES_IPA_STATUS);
        }
    } else if (code == IOCTL_SOCRATES_MODEM_DATA_TX) {
        if (in_len < sizeof(SOCRATES_DATA_PKT) || out_len < sizeof(SOCRATES_DATA_PKT) || !buf) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            SOCRATES_DATA_PKT *pkt = (SOCRATES_DATA_PKT *)buf;
            if (!c->ipa || !c->ipa->gsi_ready) {
                pkt->status = 1u;
            } else if (pkt->len == 0u || pkt->len > SOCRATES_DATA_MAX_PKT) {
                pkt->status = 3u;
            } else {
                uint8_t mid = (pkt->mux_id > 0u && pkt->mux_id <= 255u) ? (uint8_t)pkt->mux_id : 1u;
                pkt->status = ipa_send_qmap_tx(c->ipa_gsi, c->ipa, &c->ipa_st, mid, pkt->data, pkt->len) ? 0u : 3u;
            }
            st = STATUS_SUCCESS;
            info = sizeof(SOCRATES_DATA_PKT);
        }
    } else if (code == IOCTL_SOCRATES_MODEM_DATA_RX) {
        if (out_len < sizeof(SOCRATES_DATA_PKT) || !buf) {
            st = STATUS_BUFFER_TOO_SMALL;
        } else {
            SOCRATES_DATA_PKT *pkt = (SOCRATES_DATA_PKT *)buf;
            pkt->len = 0u;
            if (!c->ipa || !c->ipa->gsi_ready || !c->ipa->rx_queue) {
                pkt->status = 1u;
            } else {
                ipa_poll_rx_rings(c->ipa_gsi, c->ipa, &c->ipa_st);
                KIRQL irql;
                KeAcquireSpinLock(&c->ipa->rx_lock, &irql);
                if (c->ipa->rx_tail != c->ipa->rx_head) {
                    IPA_RX_ITEM *it = &c->ipa->rx_queue[c->ipa->rx_tail];
                    pkt->mux_id = it->mux_id;
                    pkt->len = it->len;
                    memcpy(pkt->data, it->data, it->len);
                    c->ipa->rx_tail = (c->ipa->rx_tail + 1u) % IPA_RX_QUEUE_CAP;
                    pkt->status = 0u;
                } else {
                    pkt->status = 2u; /* EMPTY */
                }
                KeReleaseSpinLock(&c->ipa->rx_lock, irql);
            }
            st = STATUS_SUCCESS;
            info = sizeof(SOCRATES_DATA_PKT);
        }
    }

    irp->IoStatus.Status = st;
    irp->IoStatus.Information = info;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return st;
}

static void StopResidentDriver(SOCRATES_MODEM_CTX *c)
{
    if (!c) return;
    modem_net_bridge_teardown(c);
    InterlockedExchange(&c->stop_flag, 1);
    KeSetEvent(&c->stop_event, IO_NO_INCREMENT, FALSE);
    if (c->worker_thread) {
        LARGE_INTEGER tmo;
        tmo.QuadPart = -10000LL * 5000LL; /* 5s max */
        (void)KeWaitForSingleObject(c->worker_thread, Executive, KernelMode, FALSE, &tmo);
        ObDereferenceObject(c->worker_thread);
        c->worker_thread = NULL;
    }
    mpss_teardown(c);
}

static NTSTATUS DispatchShutdown(PDEVICE_OBJECT dev, PIRP irp)
{
    UNREFERENCED_PARAMETER(dev);
    if (g_ctx) {
        g_ctx->status.state = 4u;
        StopResidentDriver(g_ctx);
    }
    irp->IoStatus.Status = STATUS_SUCCESS;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static VOID DriverUnload(PDRIVER_OBJECT drv)
{
    UNREFERENCED_PARAMETER(drv);
    SOCRATES_MODEM_CTX *c = g_ctx;
    g_ctx = NULL;
    if (c) {
        StopResidentDriver(c);
        UNICODE_STRING dos;
        RtlInitUnicodeString(&dos, SOCRATES_MODEM_DEV_DOS);
        (void)IoDeleteSymbolicLink(&dos);
        if (c->dev_obj) {
            IoUnregisterShutdownNotification(c->dev_obj);
            IoDeleteDevice(c->dev_obj);
            c->dev_obj = NULL;
        }
        if (c->log_buf) { ExFreePoolWithTag(c->log_buf, TAG_MODEM); c->log_buf = NULL; }
        ExFreePoolWithTag(c, TAG_MODEM);
    }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg_path)
{
    UNREFERENCED_PARAMETER(reg_path);
    SOCRATES_MODEM_CTX *c = (SOCRATES_MODEM_CTX *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*c), TAG_MODEM);
    if (!c) return STATUS_INSUFFICIENT_RESOURCES;
    memset(c, 0, sizeof(*c));
    c->log_buf = (char *)ExAllocatePool2(POOL_FLAG_NON_PAGED, MLOG_CAP, TAG_MODEM);
    if (c->log_buf) c->log_buf[0] = '\0';

    KeInitializeSpinLock(&c->status_lock);
    KeInitializeSpinLock(&c->net_bridge_lock);
    ExInitializeFastMutex(&c->xfer_mutex);
    KeInitializeMutex(&c->wwan_mutex, 0);
    c->wwan_radio_sw_on = 1u;
    c->wwan_mtu = 1432u;
    {
        uint32_t saved_slot = modem_read_reg_dword(L"ActiveSlot", 0xFFu);
        c->selected_slot_idx = (saved_slot < 2u) ? saved_slot : 0xFFu;
    }
    KeInitializeEvent(&c->ipcc_event, SynchronizationEvent, FALSE);
    KeInitializeEvent(&c->stop_event, NotificationEvent, FALSE);
    KeInitializeEvent(&c->cmd_event, SynchronizationEvent, FALSE);
    KeInitializeEvent(&c->xfer_done_event, NotificationEvent, FALSE);
    c->pending_op_mode = -1;
    c->status.version = SOCRATES_MODEM_STATUS_VERSION;
    c->status.dms_op_mode = 0xffu;
    c->status.uim_gw_pri = 0xffffu;

    UNICODE_STRING dev_name, dos_name;
    RtlInitUnicodeString(&dev_name, SOCRATES_MODEM_DEV_NT);
    RtlInitUnicodeString(&dos_name, SOCRATES_MODEM_DEV_DOS);
    NTSTATUS st = IoCreateDevice(drv, 0, &dev_name, FILE_DEVICE_SOCRATES_MODEM,
                                 FILE_DEVICE_SECURE_OPEN, FALSE, &c->dev_obj);
    if (!NT_SUCCESS(st)) {
        if (c->log_buf) ExFreePoolWithTag(c->log_buf, TAG_MODEM);
        ExFreePoolWithTag(c, TAG_MODEM);
        return st;
    }
    st = IoCreateSymbolicLink(&dos_name, &dev_name);
    if (!NT_SUCCESS(st)) {
        IoDeleteDevice(c->dev_obj);
        if (c->log_buf) ExFreePoolWithTag(c->log_buf, TAG_MODEM);
        ExFreePoolWithTag(c, TAG_MODEM);
        return st;
    }
    c->dev_obj->Flags |= DO_BUFFERED_IO;
    c->dev_obj->Flags &= ~DO_DEVICE_INITIALIZING;

    drv->MajorFunction[IRP_MJ_CREATE] = DispatchCreateClose;
    drv->MajorFunction[IRP_MJ_CLOSE] = DispatchCreateClose;
    drv->MajorFunction[IRP_MJ_DEVICE_CONTROL] = DispatchDeviceControl;
    drv->MajorFunction[IRP_MJ_SHUTDOWN] = DispatchShutdown;
    drv->DriverUnload = DriverUnload;
    (void)IoRegisterShutdownNotification(c->dev_obj);

    g_ctx = c;
    modem_net_bridge_init(c);
    mlog_str(c, "=== SocratesModem Resident Driver v1.0 START ===\r\n");
    mlog_flush(c);

    HANDLE th = NULL;
    st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, WorkerThreadRoutine, c);
    if (!NT_SUCCESS(st)) {
        DriverUnload(drv);
        return st;
    }
    (void)ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode,
                                    (PVOID *)&c->worker_thread, NULL);
    ZwClose(th);
    return STATUS_SUCCESS;
}

/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * socrates_ipa.h - SM8550 IPA v5.5 + GSI v5.0 + QMI_IPA (0x31) + QMAPv5 TX/RX
 * engine for resident SocratesModem.sys on Redmi K60 Pro (socrates).
 *
 * Included directly by SocratesModemDrv.c so it shares MMIO, SCM, PIL, QRTR,
 * and logging primitives cleanly.
 */
#ifndef SOCRATES_IPA_H
#define SOCRATES_IPA_H

/* SM8550 (Kailua / socrates) verified IPA v5.5 endpoint / GSI channel map
 * (extracted directly from stock socrates ipam.ko ipa3_ep_mapping[v5_5]):
 *   APPS_CMD_PROD  : ep=14, ch=12 (tlv=20)
 *   APPS_LAN_CONS  : ep=17, ch=14 (tlv=9)   [ep=16/ch=13 is LAN_COAL_CONS]
 *   APPS_WAN_PROD  : ep=2,  ch=11 (tlv=25)
 *   APPS_WAN_CONS  : ep=24, ch=1  (tlv=9)   [ep=23/ch=4  is WAN_COAL_CONS]
 *   Q6_LAN_PROD    : ep=12, ch=0
 *   Q6_LAN_CONS    : ep=22, ch=7            [ep=21/ch=6  is secondary Q6 cons]
 *   Q6_WAN_PROD    : ep=15, ch=2
 *   Q6_PROD_5      : ep=5,  ch=8
 */
#define IPA_CH_CMD_TX       12u
#define IPA_EP_CMD_TX       14u
#define IPA_EV_CMD_TX       0u

#define IPA_CH_LAN_RX       14u
#define IPA_EP_LAN_RX       17u
#define IPA_EV_LAN_RX       1u

#define IPA_CH_MODEM_TX     11u
#define IPA_EP_MODEM_TX     2u
#define IPA_EV_MODEM_TX     2u

#define IPA_CH_MODEM_RX     1u
#define IPA_EP_MODEM_RX     24u
#define IPA_EV_MODEM_RX     3u

#define IPA_EP_MODEM_Q6_5   5u
#define IPA_EP_MODEM_AP_TX  12u
#define IPA_EP_MODEM_AP_RX  22u
#define IPA_EP_MODEM_NLO_TX 15u

#define IPA_CMD_RING_CNT    64u
#define IPA_LAN_RING_CNT    64u
#define IPA_TX_RING_CNT     256u
#define IPA_RX_RING_CNT     256u

#define IPA_LAN_BUF_CNT     16u
#define IPA_RX_BUF_CNT      240u
#define IPA_TX_BUF_CNT      256u
#define IPA_RX_BUF_SIZE     8192u
#define IPA_TX_BUF_SIZE     2048u

#define IPA_RX_QUEUE_CAP    64u

typedef struct _GSI_TRE {
    uint64_t addr;
    uint16_t len_opcode;
    uint16_t reserved;
    uint32_t flags;
} GSI_TRE;

typedef struct _GSI_EVENT {
    uint64_t xfer_ptr;
    uint16_t len;
    uint8_t  reserved1;
    uint8_t  code;
    uint16_t reserved2;
    uint8_t  type;
    uint8_t  chid;
} GSI_EVENT;

typedef struct _GSI_CH_STATE {
    uint32_t ch_id;
    uint32_t ev_id;
    uint32_t ep_id;
    uint32_t count;
    uint32_t tlv_cnt;
    int      toward_ipa;
    int      is_cmd;
    int      started;
    GSI_TRE   *tre_va;
    uint64_t   tre_pa;
    uint32_t   tre_idx;
    GSI_EVENT *ev_va;
    uint64_t   ev_pa;
    uint32_t   ev_idx;
} GSI_CH_STATE;

typedef struct _IPA_RX_ITEM {
    uint32_t mux_id;
    uint32_t len;
    uint8_t  data[SOCRATES_DATA_MAX_PKT];
} IPA_RX_ITEM;

typedef struct _SOCRATES_IPA_ENGINE {
    int      hw_ready;
    int      gsi_ready;
    uint32_t mem_offset;
    uint32_t mem_size;

    uint8_t  *zero_va;
    uint64_t  zero_pa;
    uint64_t *table_va;
    uint64_t  table_pa;
    uint8_t  *cmd_pool_va;
    uint64_t  cmd_pool_pa;
    uint32_t  cmd_pool_idx;

    uint8_t  *lan_bufs_va;
    uint64_t  lan_bufs_pa;
    uint8_t  *rx_bufs_va;
    uint64_t  rx_bufs_pa;
    uint8_t  *tx_bufs_va;
    uint64_t  tx_bufs_pa;
    uint32_t  tx_buf_idx;

    GSI_CH_STATE ch_cmd;
    GSI_CH_STATE ch_lan;
    GSI_CH_STATE ch_tx;
    GSI_CH_STATE ch_rx;

    /* QMI_IPA (0x31) handshake state */
    volatile LONG qmi_start_req;
    int      qmi_srv_announced;
    int      qmi_init_sent;
    int      qmi_modem_ready;
    int      qmi_uc_ready;
    int      qmi_ind_requested;
    int      qmi_ind_sent;
    uint32_t qmi_modem_node;
    uint32_t qmi_modem_port;
    uint32_t qmi_ind_node;
    uint32_t qmi_ind_port;
    uint16_t qmi_init_txn;

    /* In-kernel decoded raw-IP RX ring & TX serialization lock */
    KSPIN_LOCK   tx_lock;
    KSPIN_LOCK   rx_lock;
    uint32_t     rx_head;
    uint32_t     rx_tail;
    IPA_RX_ITEM *rx_queue;

    /* Optional direct NDIS RX delivery callback (SocratesNet.sys); returns 1 if consumed */
    int        (*net_rx_cb)(void *ctx, uint8_t mux_id, const uint8_t *ip_pkt, uint32_t ip_len);
    void        *net_rx_ctx;

    /* Raw GSI RX/LAN debug telemetry */
    uint32_t     rx_raw_ev;
    uint32_t     rx_raw_len;
    uint64_t     rx_raw_q0;
    uint64_t     rx_raw_q1;
    uint32_t     lan_raw_len;
    uint64_t     lan_raw_q0;
} SOCRATES_IPA_ENGINE;

/* SM8550 IPA local memory regions (ipa_data-v5.5.c) */
typedef struct {
    uint32_t offset;
    uint32_t size;
    uint16_t canary_count;
} ipa_mem_region_def;

static const ipa_mem_region_def kIpaV55MemRegions[] = {
    { 0x0000u, 0x1000u, 0u }, /* UC_EVENT_RING */
    { 0x1000u, 0x0080u, 0u }, /* UC_SHARED */
    { 0x1080u, 0x0200u, 0u }, /* UC_INFO */
    { 0x1288u, 0x0078u, 2u }, /* V4_FILTER_HASHED */
    { 0x1308u, 0x0078u, 2u }, /* V4_FILTER */
    { 0x1388u, 0x0078u, 2u }, /* V6_FILTER_HASHED */
    { 0x1408u, 0x0078u, 2u }, /* V6_FILTER */
    { 0x1488u, 0x0098u, 2u }, /* V4_ROUTE_HASHED */
    { 0x1528u, 0x0098u, 2u }, /* V4_ROUTE */
    { 0x15c8u, 0x0098u, 2u }, /* V6_ROUTE_HASHED */
    { 0x1668u, 0x0098u, 2u }, /* V6_ROUTE */
    { 0x1708u, 0x0240u, 2u }, /* MODEM_HEADER */
    { 0x1948u, 0x01e0u, 0u }, /* AP_HEADER */
    { 0x1b40u, 0x0b20u, 2u }, /* MODEM_PROC_CTX */
    { 0x2660u, 0x0200u, 0u }, /* AP_PROC_CTX */
    { 0x2868u, 0x0060u, 2u }, /* STATS_QUOTA_MODEM */
    { 0x28c8u, 0x0048u, 0u }, /* STATS_QUOTA_AP */
    { 0x2910u, 0x03c0u, 0u }, /* STATS_TETHERING */
    { 0x29b8u, 0x0188u, 2u }, /* AP_V4_FILTER */
    { 0x2b40u, 0x0228u, 0u }, /* AP_V6_FILTER */
    { 0x2cd0u, 0x0ba0u, 2u }, /* STATS_FILTER_ROUTE */
    { 0x3870u, 0x0020u, 0u }, /* STATS_DROP */
    { 0x3898u, 0x0d48u, 2u }, /* MODEM */
    { 0x45e0u, 0x0900u, 0u }, /* NAT_TABLE */
    { 0x4ee8u, 0x0100u, 2u }, /* PDN_CONFIG */
};

static PVOID ipa_alloc_dma(SIZE_T bytes, uint64_t *out_pa)
{
    PHYSICAL_ADDRESS lo = { .QuadPart = 0 }, hi = { .QuadPart = 0xFFFFFFFFLL }, bd = { .QuadPart = 0 };
    SIZE_T sz = (bytes + 0xfffu) & ~(SIZE_T)0xfffu;
    PVOID va = MmAllocateContiguousMemorySpecifyCache(sz, lo, hi, bd, MmNonCached);
    if (!va) return NULL;
    memset(va, 0, sz);
    __asm__ __volatile__("dsb sy" ::: "memory");
    if (out_pa) *out_pa = (uint64_t)MmGetPhysicalAddress(va).QuadPart;
    return va;
}

static void ipa_free_dma(PVOID *pva, SIZE_T bytes)
{
    if (pva && *pva) {
        SIZE_T sz = (bytes + 0xfffu) & ~(SIZE_T)0xfffu;
        MmFreeContiguousMemorySpecifyCache(*pva, sz, MmNonCached);
        *pva = NULL;
    }
}

/* GSI v5.0 register helpers (EE_AP = 0) */
static uint32_t gsi_ev_state(volatile uint8_t *gsi, uint32_t ev_id)
{
    return (rd32(gsi, 0x1C000u + 0x80u * ev_id) >> 20) & 0xFu;
}

static uint32_t gsi_ch_state(volatile uint8_t *gsi, uint32_t ch_id)
{
    return (rd32(gsi, 0x14000u + 0x80u * ch_id) >> 20) & 0xFu;
}

static int gsi_ev_cmd(volatile uint8_t *gsi, uint32_t ev_id, uint32_t opcode, uint32_t expect_state)
{
    wr32(gsi, 0x250A4u, ~0u); /* CNTXT_SRC_EV_CH_IRQ_CLR */
    wr32(gsi, 0x25010u, (opcode << 24) | (ev_id & 0xFFu)); /* EV_CH_CMD */
    for (uint32_t w = 0u; w < 200u; ++w) {
        if (gsi_ev_state(gsi, ev_id) == expect_state) return 1;
        sleep_ms(1u);
    }
    return (gsi_ev_state(gsi, ev_id) == expect_state) ? 1 : 0;
}

static int gsi_ch_cmd(volatile uint8_t *gsi, uint32_t ch_id, uint32_t opcode, uint32_t expect_state)
{
    wr32(gsi, 0x25098u, ~0u); /* CNTXT_SRC_CH_IRQ_CLR */
    wr32(gsi, 0x25008u, (opcode << 24) | (ch_id & 0xFFu)); /* CH_CMD */
    for (uint32_t w = 0u; w < 200u; ++w) {
        if (gsi_ch_state(gsi, ch_id) == expect_state) return 1;
        sleep_ms(1u);
    }
    return (gsi_ch_state(gsi, ch_id) == expect_state) ? 1 : 0;
}

static void gsi_ring_ev_db(volatile uint8_t *gsi, GSI_CH_STATE *ch)
{
    uint32_t prev = (ch->ev_idx + ch->count - 1u) % ch->count;
    uint32_t addr = (uint32_t)ch->ev_pa + prev * 16u;
    __asm__ __volatile__("dsb sy" ::: "memory");
    wr32(gsi, 0x24800u + 0x08u * ch->ev_id, addr);
}

static void gsi_ring_ch_db(volatile uint8_t *gsi, GSI_CH_STATE *ch)
{
    uint32_t addr = (uint32_t)ch->tre_pa + (ch->tre_idx % ch->count) * 16u;
    __asm__ __volatile__("dsb sy" ::: "memory");
    wr32(gsi, 0x24000u + 0x08u * ch->ch_id, addr);
}

static int gsi_setup_channel(volatile uint8_t *gsi, GSI_CH_STATE *ch,
                             uint32_t ch_id, uint32_t ev_id, uint32_t ep_id,
                             uint32_t count, uint32_t tlv_cnt, int toward_ipa, int is_cmd)
{
    memset(ch, 0, sizeof(*ch));
    ch->ch_id = ch_id;
    ch->ev_id = ev_id;
    ch->ep_id = ep_id;
    ch->count = count;
    ch->tlv_cnt = tlv_cnt;
    ch->toward_ipa = toward_ipa;
    ch->is_cmd = is_cmd;

    ch->tre_va = (GSI_TRE *)ipa_alloc_dma(count * 16u, &ch->tre_pa);
    ch->ev_va  = (GSI_EVENT *)ipa_alloc_dma(count * 16u, &ch->ev_pa);
    if (!ch->tre_va || !ch->ev_va) return 0;

    /* Reset/dealloc stale state if left over from an earlier run */
    uint32_t cs = gsi_ch_state(gsi, ch_id);
    if (cs == 2u) { (void)gsi_ch_cmd(gsi, ch_id, 2u, 3u); cs = gsi_ch_state(gsi, ch_id); }
    if (cs == 3u || cs == 0xFu) { sleep_ms(2u); (void)gsi_ch_cmd(gsi, ch_id, 9u, 1u); cs = gsi_ch_state(gsi, ch_id); }
    if (cs == 1u) { (void)gsi_ch_cmd(gsi, ch_id, 10u, 0u); }

    uint32_t es = gsi_ev_state(gsi, ev_id);
    if (es == 1u || es == 0xFu) { (void)gsi_ev_cmd(gsi, ev_id, 9u, 1u); (void)gsi_ev_cmd(gsi, ev_id, 10u, 0u); }

    /* Allocate & program event ring */
    if (!gsi_ev_cmd(gsi, ev_id, 0u /* ALLOCATE */, 1u /* ALLOCATED */)) return 0;
    uint32_t eb = 0x1C000u + 0x80u * ev_id;
    wr32(gsi, eb + 0x00u, 2u /* GPI */ | (1u << 7) /* INTYPE */ | (16u << 24));
    wr32(gsi, eb + 0x04u, count * 16u);
    wr32(gsi, eb + 0x08u, (uint32_t)(ch->ev_pa & 0xFFFFFFFFULL));
    wr32(gsi, eb + 0x0Cu, (uint32_t)(ch->ev_pa >> 32));
    wr32(gsi, eb + 0x20u, 32u /* MODT=1ms */ | (1u << 16) /* MODC=1 */);
    wr32(gsi, eb + 0x24u, 0u);
    wr32(gsi, eb + 0x28u, 0u);
    wr32(gsi, eb + 0x2Cu, 0u);
    wr32(gsi, eb + 0x30u, 0u);
    wr32(gsi, eb + 0x34u, 0u);
    ch->ev_idx = 0u;
    gsi_ring_ev_db(gsi, ch);

    /* Allocate & program channel */
    if (!gsi_ch_cmd(gsi, ch_id, 0u /* ALLOCATE */, 1u /* ALLOCATED */)) return 0;
    uint32_t cb = 0x14000u + 0x80u * ch_id;
    uint32_t c0 = 2u /* GPI */ | (toward_ipa ? (1u << 7) : 0u) | (16u << 24);
    wr32(gsi, cb + 0x00u, c0);
    wr32(gsi, cb + 0x04u, (count * 16u) | ((ev_id & 0xFFu) << 24));
    wr32(gsi, cb + 0x08u, (uint32_t)(ch->tre_pa & 0xFFFFFFFFULL));
    wr32(gsi, cb + 0x0Cu, (uint32_t)(ch->tre_pa >> 32));

    uint32_t qos = (is_cmd ? 15u : 0u) | (is_cmd ? 0u : (1u << 10)) /* ESCAPE_BUF_ONLY */ | (1u << 24) /* DB_IN_BYTES */;
    wr32(gsi, cb + 0x48u, qos);

    uint32_t max_tre_bytes = (tlv_cnt > 1u ? (tlv_cnt - 1u) : 1u) * 16u;
    wr32(gsi, cb + 0x4Cu, 0u);
    wr32(gsi, cb + 0x50u, 0u);
    wr32(gsi, cb + 0x54u, (max_tre_bytes & 0xFFFFu) << 16);
    uint32_t s3 = rd32(gsi, cb + 0x58u);
    wr32(gsi, cb + 0x58u, (s3 & 0xFFFFu) | ((32u & 0xFFFFu) << 16));
    ch->tre_idx = 0u;
    return 1;
}

static void gsi_teardown_channel(volatile uint8_t *gsi, GSI_CH_STATE *ch)
{
    if (!ch->tre_va && !ch->ev_va) return;
    if (gsi) {
        if (ch->started) {
            for (int r = 0; r < 10; ++r) {
                if (gsi_ch_cmd(gsi, ch->ch_id, 2u /* STOP */, 3u /* STOPPED */)) break;
                sleep_ms(3u);
            }
            ch->started = 0;
        }
        uint32_t cs = gsi_ch_state(gsi, ch->ch_id);
        if (cs == 3u || cs == 0xFu) { sleep_ms(2u); (void)gsi_ch_cmd(gsi, ch->ch_id, 9u /* RESET */, 1u); cs = gsi_ch_state(gsi, ch->ch_id); }
        if (cs == 1u) { (void)gsi_ch_cmd(gsi, ch->ch_id, 10u /* DEALLOC */, 0u); }
        uint32_t es = gsi_ev_state(gsi, ch->ev_id);
        if (es == 1u || es == 0xFu) { (void)gsi_ev_cmd(gsi, ch->ev_id, 9u, 1u); (void)gsi_ev_cmd(gsi, ch->ev_id, 10u, 0u); }
    }
    ipa_free_dma((PVOID *)&ch->tre_va, ch->count * 16u);
    ipa_free_dma((PVOID *)&ch->ev_va, ch->count * 16u);
}

static int gsi_start_channel(volatile uint8_t *gsi, GSI_CH_STATE *ch)
{
    if (!gsi_ch_cmd(gsi, ch->ch_id, 1u /* START */, 2u /* STARTED */)) return 0;
    ch->started = 1;
    return 1;
}

/* Submit a batch of immediate command TREs on AP_COMMAND_TX (ch 12) and poll EV_CH_E_CNTXT_4 */
static void ipa_cmd_push(SOCRATES_IPA_ENGINE *ipa, uint16_t opcode, const void *payload, uint32_t pay_len, int last)
{
    GSI_CH_STATE *ch = &ipa->ch_cmd;
    uint32_t slot = ipa->cmd_pool_idx++ & 31u;
    uint8_t *dst = ipa->cmd_pool_va + slot * 64u;
    uint64_t pa  = ipa->cmd_pool_pa + slot * 64u;
    memset(dst, 0, 64u);
    memcpy(dst, payload, pay_len);
    __asm__ __volatile__("dsb sy" ::: "memory");

    GSI_TRE *t = &ch->tre_va[ch->tre_idx % ch->count];
    t->addr = pa;
    t->len_opcode = opcode;
    t->reserved = 0u;
    uint32_t fl = (3u << 16); /* GSI_RE_IMMD_CMD */
    if (last) fl |= (1u << 9); /* IEOT (do not set BEI so completion event is generated immediately) */
    else      fl |= (1u << 0); /* CHAIN */
    t->flags = fl;
    ch->tre_idx++;
}

static int ipa_cmd_commit_wait(volatile uint8_t *gsi, SOCRATES_IPA_ENGINE *ipa)
{
    GSI_CH_STATE *ch = &ipa->ch_cmd;
    uint32_t before_ev = ch->ev_idx % ch->count;
    gsi_ring_ch_db(gsi, ch);

    uint32_t rp_reg = 0x1C000u + 0x80u * ch->ev_id + 0x10u; /* EV_CH_E_CNTXT_4 */
    uint32_t ev_lo = (uint32_t)(ch->ev_pa & 0xFFFFFFFFULL);
    for (uint32_t w = 0u; w < 500u; ++w) {
        uint32_t rp = rd32(gsi, rp_reg);
        uint32_t hw_idx = ((rp - ev_lo) / 16u) % ch->count;
        if (hw_idx != before_ev) {
            ch->ev_idx = hw_idx;
            gsi_ring_ev_db(gsi, ch);
            return 1;
        }
        sleep_ms(1u);
    }
    return 0;
}

static void ipa_hw_program_v55(volatile uint8_t *reg, volatile uint8_t *shmem, uint32_t mem_off)
{
    /* 1. COMP_CFG (0x48): GSI_MULTI_INORDER_RD_DIS (BIT7) | GSI_MULTI_INORDER_WR_DIS (BIT8) */
    uint32_t comp = rd32(reg, 0x0048u);
    comp |= (1u << 7) | (1u << 8);
    wr32(reg, 0x0048u, comp);

    /* 2. QSB_MAX_WRITES (0x70) & QSB_MAX_READS (0x74) */
    wr32(reg, 0x0070u, 0u);
    wr32(reg, 0x0074u, 12u | (8u << 4));

    /* 3. Qtime & XO divider (19.2MHz / 192 = 100kHz) */
    wr32(reg, 0x04B0u, 0u);
    wr32(reg, 0x04ACu, (14u << 8) | (24u << 16));
    wr32(reg, 0x04B4u, 3u | (4u << 3) | (5u << 6) | (5u << 9));
    wr32(reg, 0x04B0u, 191u);
    wr32(reg, 0x04B0u, 191u | (1u << 31));

    /* 4. Dynamic clock division debounce */
    wr32(reg, 0x04A8u, 256u);

    /* 5. Write 0xDEADBEEF canaries in IPA local shared memory */
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(kIpaV55MemRegions) / sizeof(kIpaV55MemRegions[0])); ++i) {
        uint16_t cc = kIpaV55MemRegions[i].canary_count;
        uint32_t off = mem_off + kIpaV55MemRegions[i].offset;
        for (uint16_t k = 1u; k <= cc; ++k) {
            if (off >= 4u * k && (off - 4u * k + 4u) <= SZ_IPA_SHARED) {
                wr32(shmem, off - 4u * k, 0xDEADBEEFu);
            }
        }
    }

    /* 6. SRC resource limits (5 types x 3 group-pairs: 01, 23, 45) */
    static const uint32_t src_01[5] = {
        (3u) | (9u << 8) | (4u << 16) | (10u << 24),   /* PKT_CONTEXTS: UL(3,9) DL(4,10) */
        (9u) | (9u << 8) | (12u << 16) | (12u << 24),  /* DESC_LISTS:   UL(9,9) DL(12,12) */
        (9u) | (9u << 8) | (24u << 16) | (24u << 24),  /* DESC_BUFF:    UL(9,9) DL(24,24) */
        (0u) | (63u << 8) | (0u << 16) | (63u << 24),  /* HPS_DMARS:    UL(0,63) DL(0,63) */
        (22u) | (22u << 8) | (16u << 16) | (16u << 24) /* ACK_ENTRIES:  UL(22,22) DL(16,16) */
    };
    static const uint32_t src_45[5] = {
        (1u) | (63u << 8) | (0u << 16) | (63u << 24),  /* URLLC(1,63) U_RX_QC(0,63) */
        (10u) | (10u << 8),
        (20u) | (20u << 8),
        (1u) | (63u << 8) | (0u << 16) | (63u << 24),
        (16u) | (16u << 8)
    };
    for (uint32_t t = 0u; t < 5u; ++t) {
        wr32(reg, 0x0500u + 0x20u * t, src_01[t]);
        wr32(reg, 0x0504u + 0x20u * t, 0u);
        wr32(reg, 0x0508u + 0x20u * t, src_45[t]);
    }

    /* 7. DST resource limits (3 types x 4 group-pairs: 01, 23, 45, 67) */
    static const uint32_t dst_01[3] = {
        (6u) | (6u << 8) | (5u << 16) | (5u << 24),    /* DATA_SECTORS: UL(6,6) DL(5,5) */
        (0u) | (3u << 8) | (0u << 16) | (3u << 24),    /* DPS_DMARS:    UL(0,3) DL(0,3) */
        (0u) | (63u << 8) | (0u << 16) | (63u << 24)   /* ULSO_SEGS:    UL(0,63) DL(0,63) */
    };
    static const uint32_t dst_67[3] = {
        (39u) | (39u << 8),                            /* DRB_IP(39,39) */
        0u,
        0u
    };
    for (uint32_t t = 0u; t < 3u; ++t) {
        wr32(reg, 0x0600u + 0x20u * t, dst_01[t]);
        wr32(reg, 0x0604u + 0x20u * t, 0u);
        wr32(reg, 0x0608u + 0x20u * t, 0u);
        wr32(reg, 0x060Cu + 0x20u * t, dst_67[t]);
    }

    /* 8. Configure the 4 AP endpoints (0x1000 + 0x80 * ep_id) */
    /* EP 14: AP_COMMAND_TX (TX, DMA -> EP 16, SEQ_DMA, SRC_UL=0) */
    {
        uint32_t b = 0x1000u + 0x80u * IPA_EP_CMD_TX;
        wr32(reg, b + 0x08u, 0u);
        wr32(reg, b + 0x0Cu, 0u);
        wr32(reg, b + 0x10u, 0u);
        wr32(reg, b + 0x14u, 0u);
        wr32(reg, b + 0x20u, 3u /* IPA_DMA */ | (IPA_EP_LAN_RX << 4));
        wr32(reg, b + 0x24u, 0u);
        wr32(reg, b + 0x34u, 0u);
        wr32(reg, b + 0x38u, 0u);
        wr32(reg, b + 0x3Cu, 0u /* IPA_SEQ_DMA */);
        wr32(reg, b + 0x40u, 0u);
    }
    /* EP 16: AP_LAN_RX (RX, AGGR generic 6KB/500us, pad_align=2, status_en=1, DST_UL=0) */
    {
        uint32_t b = 0x1000u + 0x80u * IPA_EP_LAN_RX;
        wr32(reg, b + 0x00u, 0u); /* ENDP_INIT_CTRL: suspend=0 */
        wr32(reg, b + 0x08u, 0u);
        wr32(reg, b + 0x10u, 0u);
        wr32(reg, b + 0x14u, (2u << 10));
        wr32(reg, b + 0x18u, 0u);
        wr32(reg, b + 0x24u, 1u | (4u << 2) | (6u << 5) | (5u << 12));
        wr32(reg, b + 0x2Cu, 0u); /* HOL_BLOCK_EN=0 */
        wr32(reg, b + 0x38u, 0u);
        wr32(reg, b + 0x40u, 1u);
    }
    /* EP 2: AP_MODEM_TX (TX, QMAPv5 8B hdr, inline csum, SEQ_2_PASS_SKIP_LAST_UC=4, status->EP 21, SRC_UL=0) */
    {
        uint32_t b = 0x1000u + 0x80u * IPA_EP_MODEM_TX;
        wr32(reg, b + 0x00u, 0u);
        wr32(reg, b + 0x08u, (1u << 1) | (1u << 3)); /* INLINE csum, metadata hdr off = 1 (4B) */
        wr32(reg, b + 0x0Cu, 0u);
        wr32(reg, b + 0x10u, 8u | (1u << 6)); /* HDR_LEN=8, HDR_OFST_METADATA_VALID */
        wr32(reg, b + 0x14u, 1u); /* HDR_ENDIANNESS=BE */
        wr32(reg, b + 0x20u, 0u); /* IPA_BASIC */
        wr32(reg, b + 0x24u, 0u); /* BYPASS_AGGR */
        wr32(reg, b + 0x34u, 0u);
        wr32(reg, b + 0x38u, 0u); /* SRC_UL */
        wr32(reg, b + 0x3Cu, 4u); /* IPA_SEQ_2_PASS_SKIP_LAST_UC */
        wr32(reg, b + 0x40u, 1u | (IPA_EP_MODEM_AP_RX << 1));
    }
    /* EP 23: AP_MODEM_RX (RX, QMAPv5 8B hdr, inline csum, AGGR 6KB/500us + SW_EOF_ACTIVE, DST_DL=1) */
    {
        uint32_t b = 0x1000u + 0x80u * IPA_EP_MODEM_RX;
        wr32(reg, b + 0x00u, 0u); /* ENDP_INIT_CTRL: suspend=0 */
        wr32(reg, b + 0x08u, (1u << 1)); /* INLINE csum */
        wr32(reg, b + 0x10u, 8u | (1u << 6) | (1u << 7) | (1u << 19) | (2u << 20));
        wr32(reg, b + 0x14u, 1u | (1u << 1) | (1u << 3)); /* BE | PAD_VALID | PAYLOAD_INC_PAD */
        wr32(reg, b + 0x18u, 0xFF000000u); /* cpu_to_be32(0x000000FF) */
        wr32(reg, b + 0x24u, 1u | (4u << 2) | (6u << 5) | (5u << 12) | (1u << 23));
        wr32(reg, b + 0x2Cu, 0u); /* HOL_BLOCK_EN=0 */
        wr32(reg, b + 0x38u, 1u); /* DST_DL */
        wr32(reg, b + 0x40u, 0u);
    }

    /* 9. Zero filter cache cfg (eps 2, 5, 12, 15) and router cache cfg (routes 0..18) */
    wr32(reg, 0x1000u + 0x80u * IPA_EP_MODEM_TX + 0x5Cu, 0u);
    wr32(reg, 0x1000u + 0x80u * IPA_EP_MODEM_Q6_5 + 0x5Cu, 0u);
    wr32(reg, 0x1000u + 0x80u * IPA_EP_MODEM_AP_TX + 0x5Cu, 0u);
    wr32(reg, 0x1000u + 0x80u * IPA_EP_MODEM_NLO_TX + 0x5Cu, 0u);
    for (uint32_t r = 0u; r < 19u; ++r) {
        wr32(reg, 0x1000u + 0x80u * r + 0x60u, 0u);
    }
}

static int ipa_run_mem_and_table_setup(volatile uint8_t *reg, volatile uint8_t *gsi, SOCRATES_IPA_ENGINE *ipa)
{
    /* Batch 1 (4 commands): HDR_INIT_LOCAL + zero MODEM_PROC_CTX, AP_PROC_CTX, MODEM */
    {
        uint8_t hdr[16];
        memset(hdr, 0, sizeof(hdr));
        uint64_t za = ipa->zero_pa;
        memcpy(hdr + 0, &za, 8u);
        uint32_t fl = (0x0240u + 0x01e0u) | ((ipa->mem_offset + 0x1708u) << 12);
        put32(hdr + 8, fl);
        ipa_cmd_push(ipa, 0x09u /* IPA_CMD_HDR_INIT_LOCAL */, hdr, 16u, 0);

        static const struct { uint16_t off, sz; } zregs[3] = {
            { 0x1b40u, 0x0b20u }, /* MODEM_PROC_CTX */
            { 0x2660u, 0x0200u }, /* AP_PROC_CTX */
            { 0x3898u, 0x0d48u }, /* MODEM */
        };
        for (int i = 0; i < 3; ++i) {
            uint8_t dm[16];
            memset(dm, 0, sizeof(dm));
            put16(dm + 2, zregs[i].sz);
            put16(dm + 4, (uint16_t)(ipa->mem_offset + zregs[i].off));
            put16(dm + 6, 0u); /* toward_ipa */
            memcpy(dm + 8, &za, 8u);
            ipa_cmd_push(ipa, 0x13u /* IPA_CMD_DMA_SHARED_MEM */, dm, 16u, (i == 2));
        }
        if (!ipa_cmd_commit_wait(gsi, ipa)) return 0;
    }

    /* Program LOCAL_PKT_PROC_CNTXT (0x478) = mem_offset + 0x1b40 */
    wr32(reg, 0x0478u, ipa->mem_offset + 0x1b40u);

    /* Batch 2 (8 commands): V4/V6 routing init + V4/V6 filter init + zero unused filter tail */
    {
        uint64_t route_addr  = ipa->table_pa + 16u; /* skip zero_rule + filter_mask */
        uint64_t filter_addr = ipa->table_pa + 8u;  /* skip zero_rule (starts at filter_mask) */
        uint64_t za = ipa->zero_pa;

        /* IPv4 Route (0x07): nhash=0x1528/0x98, hash=0x1488/0x98 */
        {
            uint8_t p[24]; memset(p, 0, sizeof(p));
            uint64_t fl = (uint64_t)0x98u
                        | ((uint64_t)(ipa->mem_offset + 0x1488u) << 12)
                        | ((uint64_t)0x98u << 28)
                        | ((uint64_t)(ipa->mem_offset + 0x1528u) << 40);
            memcpy(p + 0, &route_addr, 8u);
            memcpy(p + 8, &fl, 8u);
            memcpy(p + 16, &route_addr, 8u);
            ipa_cmd_push(ipa, 0x07u, p, 24u, 0);
        }
        /* IPv6 Route (0x08): nhash=0x1668/0x98, hash=0x15c8/0x98 */
        {
            uint8_t p[24]; memset(p, 0, sizeof(p));
            uint64_t fl = (uint64_t)0x98u
                        | ((uint64_t)(ipa->mem_offset + 0x15c8u) << 12)
                        | ((uint64_t)0x98u << 28)
                        | ((uint64_t)(ipa->mem_offset + 0x1668u) << 40);
            memcpy(p + 0, &route_addr, 8u);
            memcpy(p + 8, &fl, 8u);
            memcpy(p + 16, &route_addr, 8u);
            ipa_cmd_push(ipa, 0x08u, p, 24u, 0);
        }
        /* IPv4 Filter (0x03): count = 1 + 4 (eps 2,5,12,15) = 5 entries = 0x28 bytes; zero remaining 0x50 bytes */
        {
            uint8_t p[24]; memset(p, 0, sizeof(p));
            uint64_t fl = (uint64_t)0x28u
                        | ((uint64_t)(ipa->mem_offset + 0x1288u) << 12)
                        | ((uint64_t)0x28u << 28)
                        | ((uint64_t)(ipa->mem_offset + 0x1308u) << 40);
            memcpy(p + 0, &filter_addr, 8u);
            memcpy(p + 8, &fl, 8u);
            memcpy(p + 16, &filter_addr, 8u);
            ipa_cmd_push(ipa, 0x03u, p, 24u, 0);

            uint8_t dm[16]; memset(dm, 0, sizeof(dm));
            put16(dm + 2, 0x50u); put16(dm + 4, (uint16_t)(ipa->mem_offset + 0x1308u + 0x28u));
            memcpy(dm + 8, &za, 8u);
            ipa_cmd_push(ipa, 0x13u, dm, 16u, 0);

            put16(dm + 4, (uint16_t)(ipa->mem_offset + 0x1288u + 0x28u));
            ipa_cmd_push(ipa, 0x13u, dm, 16u, 0);
        }
        /* IPv6 Filter (0x04): count = 5 entries = 0x28 bytes; zero remaining 0x50 bytes */
        {
            uint8_t p[24]; memset(p, 0, sizeof(p));
            uint64_t fl = (uint64_t)0x28u
                        | ((uint64_t)(ipa->mem_offset + 0x1388u) << 12)
                        | ((uint64_t)0x28u << 28)
                        | ((uint64_t)(ipa->mem_offset + 0x1408u) << 40);
            memcpy(p + 0, &filter_addr, 8u);
            memcpy(p + 8, &fl, 8u);
            memcpy(p + 16, &filter_addr, 8u);
            ipa_cmd_push(ipa, 0x04u, p, 24u, 0);

            uint8_t dm[16]; memset(dm, 0, sizeof(dm));
            put16(dm + 2, 0x50u); put16(dm + 4, (uint16_t)(ipa->mem_offset + 0x1408u + 0x28u));
            memcpy(dm + 8, &za, 8u);
            ipa_cmd_push(ipa, 0x13u, dm, 16u, 0);

            put16(dm + 4, (uint16_t)(ipa->mem_offset + 0x1388u + 0x28u));
            ipa_cmd_push(ipa, 0x13u, dm, 16u, 1);
        }
        if (!ipa_cmd_commit_wait(gsi, ipa)) return 0;
    }

    return 1;
}

static void ipa_post_rx_buf(volatile uint8_t *gsi, GSI_CH_STATE *ch, uint64_t buf_pa, uint16_t len, int ring_db)
{
    GSI_TRE *t = &ch->tre_va[ch->tre_idx % ch->count];
    t->addr = buf_pa;
    t->len_opcode = len;
    t->reserved = 0u;
    t->flags = (2u << 16) /* GSI_RE_XFER */ | (1u << 9) /* IEOT */;
    ch->tre_idx++;
    if (ring_db) gsi_ring_ch_db(gsi, ch);
}

static void ipa_parse_qmap_rx(SOCRATES_IPA_ENGINE *ipa, SOCRATES_IPA_STATUS *st,
                              const uint8_t *buf, uint32_t total_len)
{
    ipa->rx_raw_ev++;
    ipa->rx_raw_len = total_len;
    if (total_len >= 8u)  memcpy(&ipa->rx_raw_q0, buf, 8u);
    if (total_len >= 16u) memcpy(&ipa->rx_raw_q1, buf + 8u, 8u);

    uint32_t off = 0u;
    while (off + 4u <= total_len) {
        uint8_t flags = buf[off + 0u];
        uint8_t mux_id = buf[off + 1u];
        uint16_t pkt_len = ((uint16_t)buf[off + 2u] << 8) | (uint16_t)buf[off + 3u];
        uint32_t hdr_sz = 4u;
        uint32_t pay_len = pkt_len;
        if (flags & 0x40u) {
            hdr_sz = 8u; /* MAP_NEXT_HEADER_FLAG -> v5 csum header */
        } else if (off + 8u < total_len && (buf[off + 4u] & 0xFEu) == 0x04u && ((buf[off + 8u] >> 4) == 4u || (buf[off + 8u] >> 4) == 6u)) {
            hdr_sz = 8u; /* IPA v5.5 8-byte QMAPv5 header even if next_hdr bit not set in byte 0 */
        }
        if (off + hdr_sz + pay_len > total_len) {
            if (hdr_sz == 8u && pay_len >= 4u && off + 4u + pay_len <= total_len) {
                pay_len -= 4u; /* pkt_len included 4B v5 csum header */
            } else {
                break;
            }
        }
        if ((flags & 0x80u) == 0u && pay_len > 0u) { /* Data frame (not MAP cmd) */
            uint8_t pad = flags & 0x3Fu;
            uint32_t ip_len = (pay_len > pad) ? (pay_len - pad) : 0u;
            if (ip_len > 0u && ip_len <= SOCRATES_DATA_MAX_PKT) {
                if (ipa->net_rx_cb && ipa->net_rx_cb(ipa->net_rx_ctx, mux_id, buf + off + hdr_sz, ip_len)) {
                    st->rx_pkts++;
                } else if (ipa->rx_queue) {
                    KIRQL irql;
                    KeAcquireSpinLock(&ipa->rx_lock, &irql);
                    uint32_t next = (ipa->rx_head + 1u) % IPA_RX_QUEUE_CAP;
                    if (next != ipa->rx_tail) {
                        IPA_RX_ITEM *it = &ipa->rx_queue[ipa->rx_head];
                        it->mux_id = mux_id;
                        it->len = ip_len;
                        memcpy(it->data, buf + off + hdr_sz, ip_len);
                        ipa->rx_head = next;
                        st->rx_pkts++;
                    } else {
                        st->rx_q_drops++;
                    }
                    KeReleaseSpinLock(&ipa->rx_lock, irql);
                }
            }
        }
        off += hdr_sz + pay_len;
    }
}

static void ipa_drain_tx_ev_locked(volatile uint8_t *gsi, SOCRATES_IPA_ENGINE *ipa)
{
    GSI_CH_STATE *ch = &ipa->ch_tx;
    uint32_t rp_reg = 0x1C000u + 0x80u * ch->ev_id + 0x10u;
    uint32_t ev_lo = (uint32_t)(ch->ev_pa & 0xFFFFFFFFULL);
    uint32_t hw_idx = ((rd32(gsi, rp_reg) - ev_lo) / 16u) % ch->count;
    if (hw_idx != ch->ev_idx) {
        ch->ev_idx = hw_idx;
        gsi_ring_ev_db(gsi, ch);
    }
}

static int ipa_poll_rx_rings(volatile uint8_t *gsi, SOCRATES_IPA_ENGINE *ipa, SOCRATES_IPA_STATUS *st)
{
    if (!gsi || !ipa->gsi_ready) return 0;
    int did_work = 0;

    /* 1. Drain AP_MODEM_RX (ch 1) */
    {
        GSI_CH_STATE *ch = &ipa->ch_rx;
        uint32_t rp_reg = 0x1C000u + 0x80u * ch->ev_id + 0x10u;
        uint32_t ev_lo = (uint32_t)(ch->ev_pa & 0xFFFFFFFFULL);
        uint32_t hw_idx = ((rd32(gsi, rp_reg) - ev_lo) / 16u) % ch->count;
        int reposted = 0;
        while (ch->ev_idx != hw_idx) {
            GSI_EVENT ev = ch->ev_va[ch->ev_idx];
            uint32_t tre_i = (uint32_t)((ev.xfer_ptr - ch->tre_pa) / 16u) % ch->count;
            uint64_t buf_pa = ch->tre_va[tre_i].addr;
            if (buf_pa >= ipa->rx_bufs_pa && buf_pa < ipa->rx_bufs_pa + (uint64_t)IPA_RX_BUF_CNT * IPA_RX_BUF_SIZE) {
                uint32_t b_off = (uint32_t)(buf_pa - ipa->rx_bufs_pa);
                if (ev.len > 0u && ev.len <= IPA_RX_BUF_SIZE) {
                    ipa_parse_qmap_rx(ipa, st, ipa->rx_bufs_va + b_off, ev.len);
                }
                ipa_post_rx_buf(gsi, ch, buf_pa, (uint16_t)IPA_RX_BUF_SIZE, 0);
                reposted = 1;
                did_work = 1;
            }
            ch->ev_idx = (ch->ev_idx + 1u) % ch->count;
        }
        if (reposted) {
            gsi_ring_ev_db(gsi, ch);
            gsi_ring_ch_db(gsi, ch);
        }
    }

    /* 2. Drain & replenish AP_LAN_RX (ch 14 exception pipe) */
    {
        GSI_CH_STATE *ch = &ipa->ch_lan;
        uint32_t rp_reg = 0x1C000u + 0x80u * ch->ev_id + 0x10u;
        uint32_t ev_lo = (uint32_t)(ch->ev_pa & 0xFFFFFFFFULL);
        uint32_t hw_idx = ((rd32(gsi, rp_reg) - ev_lo) / 16u) % ch->count;
        int reposted = 0;
        while (ch->ev_idx != hw_idx) {
            GSI_EVENT ev = ch->ev_va[ch->ev_idx];
            uint32_t tre_i = (uint32_t)((ev.xfer_ptr - ch->tre_pa) / 16u) % ch->count;
            uint64_t buf_pa = ch->tre_va[tre_i].addr;
            st->lan_rx_pkts++;
            if (buf_pa >= ipa->lan_bufs_pa && buf_pa < ipa->lan_bufs_pa + (uint64_t)IPA_LAN_BUF_CNT * IPA_RX_BUF_SIZE) {
                uint32_t b_off = (uint32_t)(buf_pa - ipa->lan_bufs_pa);
                ipa->lan_raw_len = ev.len;
                if (ev.len >= 8u) memcpy(&ipa->lan_raw_q0, ipa->lan_bufs_va + b_off, 8u);
                ipa_post_rx_buf(gsi, ch, buf_pa, (uint16_t)IPA_RX_BUF_SIZE, 0);
                reposted = 1;
                did_work = 1;
            }
            ch->ev_idx = (ch->ev_idx + 1u) % ch->count;
        }
        if (reposted) {
            gsi_ring_ev_db(gsi, ch);
            gsi_ring_ch_db(gsi, ch);
        }
    }

    /* 3. Advance AP_MODEM_TX (ch 11) event ring doorbell under tx_lock */
    {
        KIRQL irql;
        KeAcquireSpinLock(&ipa->tx_lock, &irql);
        if (ipa->gsi_ready) ipa_drain_tx_ev_locked(gsi, ipa);
        KeReleaseSpinLock(&ipa->tx_lock, irql);
    }
    return did_work;
}

static int ipa_send_qmap_tx(volatile uint8_t *gsi, SOCRATES_IPA_ENGINE *ipa, SOCRATES_IPA_STATUS *st,
                            uint8_t mux_id, const uint8_t *ip_pkt, uint32_t ip_len)
{
    if (!gsi || !ipa || !ipa->gsi_ready || !ipa->tx_bufs_va || ip_len == 0u || ip_len + 8u > IPA_TX_BUF_SIZE) return 0;

    KIRQL irql;
    KeAcquireSpinLock(&ipa->tx_lock, &irql);
    if (!ipa->gsi_ready || !ipa->tx_bufs_va) {
        KeReleaseSpinLock(&ipa->tx_lock, irql);
        return 0;
    }

    /* Always drain completed TX events inline so high-rate upload bursts never overflow GSI */
    ipa_drain_tx_ev_locked(gsi, ipa);

    GSI_CH_STATE *ch = &ipa->ch_tx;
    uint32_t tre_lo = (uint32_t)(ch->tre_pa & 0xFFFFFFFFULL);
    uint32_t hw_rp = ((rd32(gsi, 0x14000u + 0x80u * ch->ch_id + 0x10u) - tre_lo) / 16u) % ch->count;
    uint32_t cur_wp = ch->tre_idx % ch->count;
    uint32_t in_flight_tre = (cur_wp + ch->count - hw_rp) % ch->count;
    uint32_t in_flight_ev  = (cur_wp + ch->count - ch->ev_idx) % ch->count;
    if (in_flight_tre >= ch->count - 8u || in_flight_ev >= ch->count - 8u) {
        st->rx_q_drops++;
        KeReleaseSpinLock(&ipa->tx_lock, irql);
        return 0; /* Backpressure: let TCP pace instead of overflowing GSI ring */
    }

    /* 1:1 buffer slot == TRE index so an in-flight buffer is never overwritten */
    uint32_t slot = cur_wp;
    uint8_t *buf = ipa->tx_bufs_va + slot * IPA_TX_BUF_SIZE;
    uint64_t pa  = ipa->tx_bufs_pa + slot * IPA_TX_BUF_SIZE;

    /* 4B rmnet_map_header + 4B rmnet_map_v5_csum_header + raw IP */
    buf[0] = 0x40u; /* MAP_NEXT_HEADER_FLAG, pad=0, cmd=0 */
    buf[1] = mux_id;
    buf[2] = (uint8_t)((ip_len >> 8) & 0xFFu);
    buf[3] = (uint8_t)(ip_len & 0xFFu);
    buf[4] = (2u << 1); /* RMNET_MAP_HEADER_TYPE_CSUM_OFFLOAD << 1, nxt_hdr=0 */
    buf[5] = 0x00u;     /* software checksum already computed */
    buf[6] = 0x00u;
    buf[7] = 0x00u;
    memcpy(buf + 8u, ip_pkt, ip_len);
    __asm__ __volatile__("dsb sy" ::: "memory");

    GSI_TRE *t = &ch->tre_va[cur_wp];
    t->addr = pa;
    t->len_opcode = (uint16_t)(ip_len + 8u);
    t->reserved = 0u;
    t->flags = (2u << 16) /* GSI_RE_XFER */ | (1u << 9) /* IEOT */;
    ch->tre_idx++;
    gsi_ring_ch_db(gsi, ch);
    st->tx_pkts++;
    KeReleaseSpinLock(&ipa->tx_lock, irql);
    return 1;
}

static void ipa_engine_teardown(volatile uint8_t *gsi, SOCRATES_IPA_ENGINE *ipa)
{
    ipa->gsi_ready = 0;
    ipa->hw_ready = 0;
    gsi_teardown_channel(gsi, &ipa->ch_rx);
    gsi_teardown_channel(gsi, &ipa->ch_tx);
    gsi_teardown_channel(gsi, &ipa->ch_lan);
    gsi_teardown_channel(gsi, &ipa->ch_cmd);

    ipa_free_dma((PVOID *)&ipa->tx_bufs_va, IPA_TX_BUF_CNT * IPA_TX_BUF_SIZE);
    ipa_free_dma((PVOID *)&ipa->rx_bufs_va, IPA_RX_BUF_CNT * IPA_RX_BUF_SIZE);
    ipa_free_dma((PVOID *)&ipa->lan_bufs_va, IPA_LAN_BUF_CNT * IPA_RX_BUF_SIZE);
    ipa_free_dma((PVOID *)&ipa->cmd_pool_va, 4096u);
    ipa_free_dma((PVOID *)&ipa->table_va, 4096u);
    ipa_free_dma((PVOID *)&ipa->zero_va, 8192u);
    if (ipa->rx_queue) { ExFreePoolWithTag(ipa->rx_queue, TAG_MODEM); ipa->rx_queue = NULL; }
}

#endif

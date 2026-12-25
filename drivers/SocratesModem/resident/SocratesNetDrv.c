/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * SocratesNetDrv.c - Windows 11 KMDF 1.33 + NetAdapterCx 2.4 + MbbCx 1.0
 * (MBIMEx 2.0 / 5G NR) Mobile Broadband Driver for Redmi K60 Pro (SM8550).
 *
 * Translates standard MBIM 1.0 + Microsoft MBIMEx 2.0 CIDs to SocratesModem.sys
 * over \Callback\SocratesModemNet, exposing native Windows 11 5G icon, signal
 * bars, carrier name, auto-connect, and native MBIM IP configuration, while
 * streaming raw IPv4/IPv6 frames over NetAdapterCx NET_RING <-> IPA v5.5.
 */

#include <ntddk.h>
#include <wdf.h>
#include <netadaptercx.h>
#include <net/ring.h>
#include <net/ringcollection.h>
#include <net/packet.h>
#include <net/fragment.h>
#include <net/virtualaddress.h>
#include <mbbcx.h>
#include <stdint.h>
#include <string.h>

#include "socrates_net_bridge.h"
#include "socrates_mbim.h"

#define TAG_SNET            'MBBS'
#define SNET_DEFAULT_MTU    1432u
#define SNET_MAX_FRAME      1536u
#define SNET_RX_RING_CAP    512u
#define SNET_MBIM_MAX_MSG   2048u
#define SNET_CMD_Q_CAP      16u
#define SNET_RSP_Q_CAP      32u
#define SNET_LOG_CAP        (32u * 1024u)

typedef struct _SNET_MBIM_SLOT {
    uint32_t len;
    uint8_t  data[SNET_MBIM_MAX_MSG];
} SNET_MBIM_SLOT;

typedef struct _SNET_RX_PKT {
    uint32_t len;
    uint8_t  data[SNET_MAX_FRAME];
} SNET_RX_PKT;

typedef struct _SNET_DEVICE_CTX {
    WDFDEVICE               WdfDevice;
    NETADAPTER              Adapter;

    /* Kernel bridge to SocratesModem.sys */
    KSPIN_LOCK              BridgeLock;
    PCALLBACK_OBJECT        CbObj;
    PVOID                   CbReg;
    SOCRATES_MODEM_TX_FN    TxFn;
    SOCRATES_MODEM_CTRL_FN  CtrlFn;
    void                   *ModemCtx;
    volatile LONG           TxInFlight;
    volatile LONG           CtrlInFlight;

    /* NetAdapterCx RX queue + staging ring */
    KSPIN_LOCK              RxLock;
    NETPACKETQUEUE          RxQueue;
    BOOLEAN                 RxQueueActive;
    BOOLEAN                 RxNotifyEnabled;
    volatile LONG           RxNotifyInFlight;
    volatile LONG64         RxAdvanceCalls;
    volatile LONG64         RxDelivered;
    volatile LONG64         RxNotifyCount;
    volatile LONG64         RxOversizeDrops;
    volatile LONG64         RxBadFragCount;
    volatile LONG64         RxQueueInactiveDrops;
    volatile LONG64         RxStallKicks;
    ULONG                   RxMaxFragCap;
    LONG64                  LastSeenAdvanceCalls;
    ULONG                   StallTicks;
    ULONG                   DiagTicks;
    SNET_RX_PKT            *RxRing;
    uint32_t                RxHead;
    uint32_t                RxTail;

    /* MBIM command/response queues */
    KSPIN_LOCK              CmdLock;
    SNET_MBIM_SLOT         *CmdQ;
    uint32_t                CmdHead;
    uint32_t                CmdTail;

    KSPIN_LOCK              RspLock;
    SNET_MBIM_SLOT         *RspQ;
    uint32_t                RspHead;
    uint32_t                RspTail;
    MBBREQUEST              PendingRxReq;

    /* Worker thread */
    KEVENT                  WorkEvent;
    KEVENT                  StopEvent;
    volatile LONG           Stopping;
    PETHREAD                WorkerThread;

    /* MBIM session state */
    volatile LONG           MbimOpen;
    uint16_t                MbimExtVer; /* 0x0100 or 0x0200 */
    uint32_t                LastSimReady;
    uint32_t                LastRegistered;
    uint32_t                LastPsAttached;
    uint32_t                LastRat;
    uint32_t                LastRssi;
    uint32_t                LastRadioOn;
    uint32_t                LastActiveSlot;
    uint32_t                LastMcc;
    uint32_t                LastMnc;
    uint32_t                LastSlotState[2];

    /* Stats */
    volatile LONG64         TxPackets;
    volatile LONG64         TxBytes;
    volatile LONG64         TxErrors;
    volatile LONG64         RxPackets;
    volatile LONG64         RxBytes;
    volatile LONG64         RxDrops;

    /* Diagnostic log */
    KSPIN_LOCK              LogLock;
    CHAR                   *LogBuf;
    ULONG                   LogPos;
    ULONG                   LogFlushed;
    ULONG                   LogStarted;
} SNET_DEVICE_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(SNET_DEVICE_CTX, SnetGetDeviceCtx)

typedef struct _SNET_ADAPTER_CTX {
    SNET_DEVICE_CTX *Dev;
} SNET_ADAPTER_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(SNET_ADAPTER_CTX, SnetGetAdapterCtx)

typedef struct _SNET_QUEUE_CTX {
    SNET_DEVICE_CTX           *Dev;
    const NET_RING_COLLECTION *Rings;
    NET_EXTENSION              VaExt;
} SNET_QUEUE_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(SNET_QUEUE_CTX, SnetGetQueueCtx)

/* ============================================================================
 * Minimal Diagnostic File Logger
 * ========================================================================== */
static VOID SnetLogStr(SNET_DEVICE_CTX *d, const CHAR *s)
{
    if (!d || !d->LogBuf || !s) return;
    KIRQL irql;
    KeAcquireSpinLock(&d->LogLock, &irql);
    if (d->LogPos >= SNET_LOG_CAP - 1024u && d->LogFlushed >= d->LogPos) {
        d->LogPos = 0u;
        d->LogFlushed = 0u;
    }
    while (*s && d->LogPos + 1u < SNET_LOG_CAP) d->LogBuf[d->LogPos++] = *s++;
    d->LogBuf[d->LogPos] = '\0';
    KeReleaseSpinLock(&d->LogLock, irql);
}

static VOID SnetLogU32(SNET_DEVICE_CTX *d, ULONG v)
{
    CHAR tmp[16], buf[16];
    int n = 0, p = 0;
    if (v == 0) { SnetLogStr(d, "0"); return; }
    while (v && n < 15) { tmp[n++] = (CHAR)('0' + (v % 10u)); v /= 10u; }
    while (n > 0) buf[p++] = tmp[--n];
    buf[p] = '\0';
    SnetLogStr(d, buf);
}

static VOID SnetLogHex(SNET_DEVICE_CTX *d, ULONG v)
{
    static const CHAR hx[] = "0123456789ABCDEF";
    CHAR buf[12];
    buf[0] = '0'; buf[1] = 'x';
    for (int i = 0; i < 8; ++i) buf[2 + i] = hx[(v >> (28 - i * 4)) & 0xFu];
    buf[10] = '\0';
    SnetLogStr(d, buf);
}

static VOID SnetLogFlush(SNET_DEVICE_CTX *d)
{
    if (!d || !d->LogBuf || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    ULONG pos = d->LogPos, fl = d->LogFlushed;
    if (pos <= fl) return;
    UNICODE_STRING u;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK isb;
    HANDLE fh = NULL;
    RtlInitUnicodeString(&u, L"\\??\\C:\\Users\\Public\\socrates_net_mbbcx.log");
    InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    ULONG disp = d->LogStarted ? FILE_OPEN_IF : FILE_OVERWRITE_IF;
    if (NT_SUCCESS(ZwCreateFile(&fh, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &isb, NULL,
                                FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, disp,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0)) && fh) {
        d->LogStarted = 1;
        ZwWriteFile(fh, NULL, NULL, NULL, &isb, d->LogBuf + fl, pos - fl, NULL, NULL);
        ZwClose(fh);
        d->LogFlushed = pos;
        if (pos >= SNET_LOG_CAP - 1024u) {
            KIRQL irql;
            KeAcquireSpinLock(&d->LogLock, &irql);
            if (d->LogFlushed == d->LogPos) {
                d->LogPos = 0u;
                d->LogFlushed = 0u;
                d->LogBuf[0] = '\0';
            }
            KeReleaseSpinLock(&d->LogLock, irql);
        }
    }
}

static VOID SnetLogRxDiag(SNET_DEVICE_CTX *d, const CHAR *tag)
{
    uint32_t head = 0u, tail = 0u, used = 0u;
    BOOLEAN active = FALSE, armed = FALSE, has_q = FALSE;
    KIRQL irql;
    KeAcquireSpinLock(&d->RxLock, &irql);
    head = d->RxHead;
    tail = d->RxTail;
    used = (head + SNET_RX_RING_CAP - tail) % SNET_RX_RING_CAP;
    active = d->RxQueueActive;
    armed = d->RxNotifyEnabled;
    has_q = (d->RxQueue != NULL);
    KeReleaseSpinLock(&d->RxLock, irql);

    SnetLogStr(d, tag);
    SnetLogStr(d, " q="); SnetLogU32(d, has_q ? 1u : 0u);
    SnetLogStr(d, " act="); SnetLogU32(d, active ? 1u : 0u);
    SnetLogStr(d, " arm="); SnetLogU32(d, armed ? 1u : 0u);
    SnetLogStr(d, " used="); SnetLogU32(d, used);
    SnetLogStr(d, " tx="); SnetLogU32(d, (ULONG)d->TxPackets);
    SnetLogStr(d, " rx="); SnetLogU32(d, (ULONG)d->RxPackets);
    SnetLogStr(d, " del="); SnetLogU32(d, (ULONG)d->RxDelivered);
    SnetLogStr(d, " adv="); SnetLogU32(d, (ULONG)d->RxAdvanceCalls);
    SnetLogStr(d, " ntf="); SnetLogU32(d, (ULONG)d->RxNotifyCount);
    SnetLogStr(d, " drp="); SnetLogU32(d, (ULONG)d->RxDrops);
    SnetLogStr(d, " ina="); SnetLogU32(d, (ULONG)d->RxQueueInactiveDrops);
    SnetLogStr(d, " ovs="); SnetLogU32(d, (ULONG)d->RxOversizeDrops);
    SnetLogStr(d, " bfg="); SnetLogU32(d, (ULONG)d->RxBadFragCount);
    SnetLogStr(d, " kick="); SnetLogU32(d, (ULONG)d->RxStallKicks);
    SnetLogStr(d, " fcap="); SnetLogU32(d, d->RxMaxFragCap);
    SnetLogStr(d, "\r\n");
}

/* ============================================================================
 * Carrier / RF Helpers
 * ========================================================================== */
static int SnetEffectivePlmn(const SOCRATES_WWAN_STATE *st, uint32_t *out_mcc, uint32_t *out_mnc)
{
    if (st->mcc != 0u) {
        *out_mcc = st->mcc;
        *out_mnc = st->mnc;
        return 1;
    }
    uint32_t slot = (st->active_slot_idx < 2u) ? st->active_slot_idx : 0u;
    const char *sc = st->slot_carrier[slot];
    if (sc[0] == 'C' && sc[1] == 'M' && sc[2] == 'C' && sc[3] == 'C') { *out_mcc = 460u; *out_mnc = 0u;  return 1; }
    if (sc[0] == 'C' && sc[1] == 'U' && sc[2] == 'C' && sc[3] == 'C') { *out_mcc = 460u; *out_mnc = 1u;  return 1; }
    if (sc[0] == 'C' && sc[1] == 'T' && sc[2] == 'C' && sc[3] == 'C') { *out_mcc = 460u; *out_mnc = 11u; return 1; }
    if (sc[0] == 'C' && sc[1] == 'B' && sc[2] == 'N' && sc[3] == '\0') { *out_mcc = 460u; *out_mnc = 15u; return 1; }
    *out_mcc = 0u;
    *out_mnc = 0u;
    return 0;
}

static void SnetFormatPlmnAscii(char dst[8], uint32_t mcc, uint32_t mnc)
{
    if (mcc == 0u) {
        dst[0] = '\0';
        return;
    }
    dst[0] = (char)('0' + (mcc / 100u) % 10u);
    dst[1] = (char)('0' + (mcc / 10u) % 10u);
    dst[2] = (char)('0' + (mcc % 10u));
    if (mnc < 100u) {
        dst[3] = (char)('0' + (mnc / 10u) % 10u);
        dst[4] = (char)('0' + (mnc % 10u));
        dst[5] = '\0';
    } else {
        dst[3] = (char)('0' + (mnc / 100u) % 10u);
        dst[4] = (char)('0' + (mnc / 10u) % 10u);
        dst[5] = (char)('0' + (mnc % 10u));
        dst[6] = '\0';
    }
}

static void SnetBuildSynthIccid(const SOCRATES_WWAN_STATE *st, uint32_t slot, char dst[24])
{
    /* Strictly synthetic zero-PII 20-digit ICCID using carrier IIN prefix + slot suffix */
    uint32_t mcc = 0u, mnc = 0u;
    const char *iin = "898600";
    if (SnetEffectivePlmn(st, &mcc, &mnc) && mcc == 460u) {
        if (mnc == 1u || mnc == 6u || mnc == 9u) iin = "898601";
        else if (mnc == 3u || mnc == 5u || mnc == 11u) iin = "898611";
        else if (mnc == 15u) iin = "898615";
        else iin = "898600";
    }
    for (uint32_t i = 0u; i < 6u; ++i) dst[i] = iin[i];
    for (uint32_t i = 6u; i < 19u; ++i) dst[i] = '0';
    dst[19] = (slot == 1u) ? '2' : '1';
    dst[20] = '\0';
}

static const char *SnetCarrierName(const SOCRATES_WWAN_STATE *st)
{
    uint32_t mcc = 0u, mnc = 0u;
    if (SnetEffectivePlmn(st, &mcc, &mnc) && mcc == 460u) {
        if (mnc == 1u || mnc == 6u || mnc == 9u) return "China Unicom";
        if (mnc == 0u || mnc == 2u || mnc == 4u || mnc == 7u || mnc == 8u) return "China Mobile";
        if (mnc == 3u || mnc == 5u || mnc == 11u) return "China Telecom";
        if (mnc == 15u) return "China Broadnet";
    }
    if (st->home_name[0]) return st->home_name;
    return "5G Cellular";
}

static const char *SnetDefaultApn(const SOCRATES_WWAN_STATE *st)
{
    uint32_t mcc = 0u, mnc = 0u;
    if (SnetEffectivePlmn(st, &mcc, &mnc) && mcc == 460u) {
        if (mnc == 0u || mnc == 2u || mnc == 4u || mnc == 7u || mnc == 8u) return "cmnet";
        if (mnc == 3u || mnc == 5u || mnc == 11u) return "ctnet";
        if (mnc == 15u) return "cbnet";
        if (mnc == 1u || mnc == 6u || mnc == 9u) return "3gnet";
    }
    return "cmnet";
}

static uint32_t SnetMapRsrpToRssi(int32_t rsrp_dbm, uint32_t registered)
{
    if (!registered) return 99u;
    if (rsrp_dbm == 0) return 24u;
    if (rsrp_dbm <= -125) return 1u;
    if (rsrp_dbm >= -70) return 31u;
    return (uint32_t)((rsrp_dbm + 125) * 30 / 55 + 1);
}

static uint32_t SnetMaskToPrefixLen(uint32_t mask)
{
    uint32_t bits = 0;
    for (int i = 31; i >= 0; --i) {
        if (mask & (1u << i)) bits++;
        else break;
    }
    return (bits > 0u && bits <= 32u) ? bits : 30u;
}

static void SnetPutIpv4Be(uint8_t dst[4], uint32_t h)
{
    dst[0] = (uint8_t)((h >> 24) & 0xFFu);
    dst[1] = (uint8_t)((h >> 16) & 0xFFu);
    dst[2] = (uint8_t)((h >> 8) & 0xFFu);
    dst[3] = (uint8_t)(h & 0xFFu);
}

/* ============================================================================
 * Kernel Bridge to SocratesModem.sys
 * ========================================================================== */
static int SnetCallModemCtrl(SNET_DEVICE_CTX *d, uint32_t cmd, SOCRATES_WWAN_STATE *st)
{
    if (!d || !st) return 0;
    if (cmd == SOCRATES_WWAN_CMD_QUERY_STATE) {
        memset(st, 0, sizeof(*st));
        st->radio_sw_on = 1u;
        st->mtu = SNET_DEFAULT_MTU;
    }

    KIRQL irql;
    KeAcquireSpinLock(&d->BridgeLock, &irql);
    SOCRATES_MODEM_CTRL_FN fn = d->CtrlFn;
    void *mctx = d->ModemCtx;
    if (fn && mctx) InterlockedIncrement(&d->CtrlInFlight);
    KeReleaseSpinLock(&d->BridgeLock, irql);

    if (!fn || !mctx) return 0;
    int ok = fn(mctx, cmd, st);
    InterlockedDecrement(&d->CtrlInFlight);
    return ok;
}

static void SnetRxFromModem(void *net_ctx, uint8_t mux_id, const uint8_t *ip_pkt, uint32_t ip_len)
{
    UNREFERENCED_PARAMETER(mux_id);
    SNET_DEVICE_CTX *d = (SNET_DEVICE_CTX *)net_ctx;
    if (!d || !d->RxRing || !ip_pkt || ip_len < 20u || ip_len > SNET_MAX_FRAME) return;
    if (InterlockedCompareExchange(&d->Stopping, 0, 0)) return;

    uint8_t ver = (ip_pkt[0] >> 4) & 0x0Fu;
    if (ver != 4u && ver != 6u) return;

    NETPACKETQUEUE rxq = NULL;
    KIRQL irql;
    KeAcquireSpinLock(&d->RxLock, &irql);
    if (!d->RxQueueActive || !d->RxQueue) {
        InterlockedIncrement64(&d->RxQueueInactiveDrops);
        KeReleaseSpinLock(&d->RxLock, irql);
        return;
    }
    uint32_t next = (d->RxHead + 1u) % SNET_RX_RING_CAP;
    if (next != d->RxTail) {
        d->RxRing[d->RxHead].len = ip_len;
        memcpy(d->RxRing[d->RxHead].data, ip_pkt, ip_len);
        d->RxHead = next;
        InterlockedIncrement64(&d->RxPackets);
        InterlockedExchangeAdd64(&d->RxBytes, (LONG64)ip_len);
    } else {
        InterlockedIncrement64(&d->RxDrops);
    }
    /* Strict NetAdapterCx one-shot edge-triggered notification contract:
     * only notify when armed, disarm atomically, and guard rxq lifetime via RxNotifyInFlight. */
    if (d->RxNotifyEnabled) {
        d->RxNotifyEnabled = FALSE;
        rxq = d->RxQueue;
        InterlockedIncrement(&d->RxNotifyInFlight);
    }
    KeReleaseSpinLock(&d->RxLock, irql);

    if (rxq) {
        NetRxQueueNotifyMoreReceivedPacketsAvailable(rxq);
        InterlockedIncrement64(&d->RxNotifyCount);
        InterlockedDecrement(&d->RxNotifyInFlight);
    }
}

static VOID SnetBridgeCallback(PVOID CallbackContext, PVOID Argument1, PVOID Argument2)
{
    UNREFERENCED_PARAMETER(Argument2);
    SNET_DEVICE_CTX *d = (SNET_DEVICE_CTX *)CallbackContext;
    SOCRATES_NET_BRIDGE_MSG *msg = (SOCRATES_NET_BRIDGE_MSG *)Argument1;
    if (!d || !msg || msg->magic != SOCRATES_NET_BRIDGE_MAGIC) return;

    if (msg->op == SOCRATES_NET_OP_MODEM_UP) {
        KIRQL irql;
        KeAcquireSpinLock(&d->BridgeLock, &irql);
        d->TxFn = msg->tx_fn;
        d->CtrlFn = msg->ctrl_fn;
        d->ModemCtx = msg->modem_ctx;
        KeReleaseSpinLock(&d->BridgeLock, irql);
        msg->rx_fn = SnetRxFromModem;
        msg->net_ctx = d;
        msg->attached = 1u;
        KeSetEvent(&d->WorkEvent, IO_NO_INCREMENT, FALSE);
    } else if (msg->op == SOCRATES_NET_OP_MODEM_DOWN) {
        KIRQL irql;
        KeAcquireSpinLock(&d->BridgeLock, &irql);
        d->TxFn = NULL;
        d->CtrlFn = NULL;
        d->ModemCtx = NULL;
        KeReleaseSpinLock(&d->BridgeLock, irql);
        while (InterlockedCompareExchange(&d->TxInFlight, 0, 0) > 0 ||
               InterlockedCompareExchange(&d->CtrlInFlight, 0, 0) > 0) {
            YieldProcessor();
        }
        KeSetEvent(&d->WorkEvent, IO_NO_INCREMENT, FALSE);
    }
}

static VOID SnetAttachModem(SNET_DEVICE_CTX *d)
{
    UNICODE_STRING cb_name;
    OBJECT_ATTRIBUTES oa;
    RtlInitUnicodeString(&cb_name, SOCRATES_NET_CALLBACK_NAME);
    InitializeObjectAttributes(&oa, &cb_name, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    if (!NT_SUCCESS(ExCreateCallback(&d->CbObj, &oa, TRUE, TRUE))) {
        InitializeObjectAttributes(&oa, &cb_name, OBJ_CASE_INSENSITIVE, NULL, NULL);
        if (!NT_SUCCESS(ExCreateCallback(&d->CbObj, &oa, TRUE, TRUE))) return;
    }
    d->CbReg = ExRegisterCallback(d->CbObj, SnetBridgeCallback, d);

    SOCRATES_NET_BRIDGE_MSG msg;
    memset(&msg, 0, sizeof(msg));
    msg.magic = SOCRATES_NET_BRIDGE_MAGIC;
    msg.op = SOCRATES_NET_OP_ATTACH;
    msg.rx_fn = SnetRxFromModem;
    msg.net_ctx = d;
    ExNotifyCallback(d->CbObj, &msg, NULL);
    if (msg.attached && msg.tx_fn && msg.modem_ctx) {
        KIRQL irql;
        KeAcquireSpinLock(&d->BridgeLock, &irql);
        d->TxFn = msg.tx_fn;
        d->CtrlFn = msg.ctrl_fn;
        d->ModemCtx = msg.modem_ctx;
        KeReleaseSpinLock(&d->BridgeLock, irql);
    }
}

static VOID SnetDetachModem(SNET_DEVICE_CTX *d)
{
    if (d->CbObj) {
        SOCRATES_NET_BRIDGE_MSG msg;
        memset(&msg, 0, sizeof(msg));
        msg.magic = SOCRATES_NET_BRIDGE_MAGIC;
        msg.op = SOCRATES_NET_OP_DETACH;
        msg.rx_fn = SnetRxFromModem;
        msg.net_ctx = d;
        ExNotifyCallback(d->CbObj, &msg, NULL);
    }
    KIRQL irql;
    KeAcquireSpinLock(&d->BridgeLock, &irql);
    d->TxFn = NULL;
    d->CtrlFn = NULL;
    d->ModemCtx = NULL;
    KeReleaseSpinLock(&d->BridgeLock, irql);
    while (InterlockedCompareExchange(&d->TxInFlight, 0, 0) > 0 ||
           InterlockedCompareExchange(&d->CtrlInFlight, 0, 0) > 0) {
        YieldProcessor();
    }
    if (d->CbReg) { ExUnregisterCallback(d->CbReg); d->CbReg = NULL; }
    if (d->CbObj) { ObDereferenceObject(d->CbObj); d->CbObj = NULL; }
}

/* ============================================================================
 * MBIM Response Delivery Queue
 * ========================================================================== */
static VOID SnetPushMbimMsg(SNET_DEVICE_CTX *d, const uint8_t *msg, uint32_t len)
{
    if (!d || !d->RspQ || !msg || len == 0u || len > SNET_MBIM_MAX_MSG) return;

    MBBREQUEST rx_req = NULL;
    BOOLEAN notify_avail = FALSE;
    KIRQL irql;
    KeAcquireSpinLock(&d->RspLock, &irql);
    if (d->PendingRxReq) {
        rx_req = d->PendingRxReq;
        d->PendingRxReq = NULL;
    } else {
        uint32_t next = (d->RspHead + 1u) % SNET_RSP_Q_CAP;
        if (next != d->RspTail) {
            d->RspQ[d->RspHead].len = len;
            memcpy(d->RspQ[d->RspHead].data, msg, len);
            d->RspHead = next;
            notify_avail = TRUE;
        }
    }
    KeReleaseSpinLock(&d->RspLock, irql);

    if (rx_req) {
        size_t cap = 0;
        PVOID dst = MbbRequestGetBuffer(rx_req, &cap);
        if (dst && cap >= len) {
            memcpy(dst, msg, len);
            MbbRequestCompleteWithInformation(rx_req, STATUS_SUCCESS, len);
        } else {
            MbbRequestCompleteWithInformation(rx_req, STATUS_BUFFER_TOO_SMALL, 0);
        }
    } else if (notify_avail && d->WdfDevice) {
        MbbDeviceResponseAvailable(d->WdfDevice);
    }
}

/* ============================================================================
 * MBIM 1.0 + MBIMEx 2.0 Payload Builders
 * ========================================================================== */
/* Exact 64-byte MBIM_DEVICE_CAPS_INFO header:
 * 0:DeviceType, 4:CellularClass, 8:VoiceClass, 12:SimClass, 16:DataClass,
 * 20:SmsCaps, 24:ControlCaps, 28:MaxSessions, 32:CustomDCOff, 36:CustomDCLen,
 * 40:DevIdOff, 44:DevIdLen, 48:FwOff, 52:FwLen, 56:HwOff, 60:HwLen -> 64 bytes! */
static uint32_t SnetBuildDeviceCapsExact(const SOCRATES_WWAN_STATE *st, uint8_t *buf, uint32_t cap)
{
    memset(buf, 0, 64u);
    uint32_t cur = 64u, off = 0, len = 0;
    mbim_wr32(buf + 0,  1u); /* Embedded */
    mbim_wr32(buf + 4,  1u); /* GSM */
    mbim_wr32(buf + 8,  1u); /* NoVoice */
    mbim_wr32(buf + 12, 2u); /* SimRemovable */
    mbim_wr32(buf + 16, MBIM_DC_5G_NSA | MBIM_DC_LTE | MBIM_DC_UMTS | MBIM_DC_HSDPA | MBIM_DC_HSUPA | MBIM_DC_EDGE | MBIM_DC_GPRS);
    mbim_wr32(buf + 20, 0u);
    mbim_wr32(buf + 24, 0u);
    mbim_wr32(buf + 28, 1u);
    len = mbim_append_ascii_as_utf16(buf, &cur, "860000000000001", cap, &off);
    mbim_wr32(buf + 40, off); mbim_wr32(buf + 44, len);
    const char *fw = st->fw_rev[0] ? st->fw_rev : "MPSS.DE.3.0.KAILUA";
    len = mbim_append_ascii_as_utf16(buf, &cur, fw, cap, &off);
    mbim_wr32(buf + 48, off); mbim_wr32(buf + 52, len);
    len = mbim_append_ascii_as_utf16(buf, &cur, "Snapdragon X70 5G", cap, &off);
    mbim_wr32(buf + 56, off); mbim_wr32(buf + 60, len);
    return cur;
}

static uint32_t SnetBuildReadyStatus(const SOCRATES_WWAN_STATE *st, uint8_t *buf, uint32_t cap)
{
    /* MBIM_SUBSCRIBER_READY_INFO (28B fixed + strings) */
    memset(buf, 0, 28u);
    uint32_t cur = 28u, off = 0, len = 0;
    uint32_t slot = (st->active_slot_idx < 2u) ? st->active_slot_idx : 0u;
    uint32_t mcc = 0u, mnc = 0u;
    int has_plmn = SnetEffectivePlmn(st, &mcc, &mnc);
    int carrier_known = has_plmn || (st->slot_carrier[slot][0] == 'U');
    uint32_t ready_state = !st->slot_present[slot] ? 2u /* SimNotInserted */
                         : ((st->sim_ready && carrier_known) ? 1u /* Initialized */ : 0u /* NotInitialized */);
    mbim_wr32(buf + 0, ready_state);
    if (ready_state == 1u) {
        char plmn[8], sub[20], iccid[24];
        if (!has_plmn) { mcc = 460u; mnc = 0u; }
        SnetFormatPlmnAscii(plmn, mcc, mnc);
        uint32_t p = 0;
        while (plmn[p] && p < 6u) { sub[p] = plmn[p]; p++; }
        while (p < 14u) sub[p++] = '0';
        sub[14] = (slot == 1u) ? '2' : '1';
        sub[15] = '\0';
        len = mbim_append_ascii_as_utf16(buf, &cur, sub, cap, &off);
        mbim_wr32(buf + 4, off); mbim_wr32(buf + 8, len);
        SnetBuildSynthIccid(st, slot, iccid);
        len = mbim_append_ascii_as_utf16(buf, &cur, iccid, cap, &off);
        mbim_wr32(buf + 12, off); mbim_wr32(buf + 16, len);
    }
    mbim_wr32(buf + 20, 0u); /* ReadyInfo */
    mbim_wr32(buf + 24, 0u); /* ElementCount (TNs) */
    return cur;
}

static uint32_t SnetComputeSlotState(const SOCRATES_WWAN_STATE *st, uint32_t slot_id)
{
    if (slot_id >= 2u) return 0u; /* Unknown */
    uint32_t active = (st->active_slot_idx < 2u) ? st->active_slot_idx : 0u;
    if (slot_id == active) {
        if (!st->slot_present[slot_id]) return 3u; /* Empty */
        return st->sim_ready ? 5u /* Active */ : 4u /* NotReady */;
    }
    return st->slot_present[slot_id] ? 2u /* Off (card present, inactive) */ : 1u /* OffEmpty */;
}

static uint32_t SnetBuildSysCaps(const SOCRATES_WWAN_STATE *st, uint8_t *buf)
{
    /* MBIM_MS_SYS_CAPS_INFO (20 bytes) */
    memset(buf, 0, 20u);
    mbim_wr32(buf + 0,  1u); /* NumberOfExecutors */
    mbim_wr32(buf + 4,  (st->num_slots >= 2u) ? 2u : 2u); /* NumberOfSlots */
    mbim_wr32(buf + 8,  1u); /* Concurrency */
    mbim_wr64(buf + 12, 0x534F435241544553ULL); /* ModemId */
    return 20u;
}

static uint32_t SnetBuildDeviceCapsV2(const SOCRATES_WWAN_STATE *st, uint8_t *buf, uint32_t cap)
{
    /* MBIM_MS_DEVICE_CAPS_V2: 64B MBIM_DEVICE_CAPS_INFO + 4B ExecutorIndex = 68B fixed */
    memset(buf, 0, 68u);
    uint32_t cur = 68u, off = 0, len = 0;
    mbim_wr32(buf + 0,  1u); /* Embedded */
    mbim_wr32(buf + 4,  1u); /* GSM */
    mbim_wr32(buf + 8,  1u); /* NoVoice */
    mbim_wr32(buf + 12, 2u); /* SimRemovable */
    mbim_wr32(buf + 16, MBIM_DC_5G_NSA | MBIM_DC_LTE | MBIM_DC_UMTS | MBIM_DC_HSDPA | MBIM_DC_HSUPA | MBIM_DC_EDGE | MBIM_DC_GPRS);
    mbim_wr32(buf + 20, 0u);
    mbim_wr32(buf + 24, 0u);
    mbim_wr32(buf + 28, 1u);
    len = mbim_append_ascii_as_utf16(buf, &cur, "860000000000001", cap, &off);
    mbim_wr32(buf + 40, off); mbim_wr32(buf + 44, len);
    const char *fw = st->fw_rev[0] ? st->fw_rev : "MPSS.DE.3.0.KAILUA";
    len = mbim_append_ascii_as_utf16(buf, &cur, fw, cap, &off);
    mbim_wr32(buf + 48, off); mbim_wr32(buf + 52, len);
    len = mbim_append_ascii_as_utf16(buf, &cur, "Snapdragon X70 5G", cap, &off);
    mbim_wr32(buf + 56, off); mbim_wr32(buf + 60, len);
    mbim_wr32(buf + 64, 0u); /* ExecutorIndex = 0 */
    return cur;
}

static uint32_t SnetBuildSlotMappings(const SOCRATES_WWAN_STATE *st, uint8_t *buf)
{
    /* MBIM_MS_DEVICE_SLOT_MAPPING_INFO: MapCount(4) + OL_PAIR[1](8) + SlotIndex(4) = 16B */
    uint32_t active = (st->active_slot_idx < 2u) ? st->active_slot_idx : 0u;
    mbim_wr32(buf + 0,  1u);     /* MapCount = 1 */
    mbim_wr32(buf + 4,  12u);    /* SlotMapList[0].Offset */
    mbim_wr32(buf + 8,  4u);     /* SlotMapList[0].Size */
    mbim_wr32(buf + 12, active); /* SlotIndex: 0 = SIM 1, 1 = SIM 2 */
    return 16u;
}

static uint32_t SnetBuildSlotInfoStatus(const SOCRATES_WWAN_STATE *st, uint32_t slot_id, uint8_t *buf)
{
    /* MBIM_MS_SLOT_INFO (8 bytes): SlotId + SlotState */
    mbim_wr32(buf + 0, slot_id);
    mbim_wr32(buf + 4, SnetComputeSlotState(st, slot_id));
    return 8u;
}

static uint32_t SnetBuildRadioState(const SOCRATES_WWAN_STATE *st, uint8_t *buf)
{
    mbim_wr32(buf + 0, 1u); /* HwRadioState = ON */
    mbim_wr32(buf + 4, st->radio_sw_on ? 1u : 0u);
    return 8u;
}

static uint32_t SnetBuildProviderStruct(const SOCRATES_WWAN_STATE *st, uint32_t prov_state, uint8_t *buf, uint32_t cap)
{
    /* MBIM_PROVIDER (32B fixed + strings):
     * 0:ProvIdOff, 4:ProvIdLen, 8:ProvState, 12:ProvNameOff, 16:ProvNameLen,
     * 20:CellularClass, 24:Rssi, 28:ErrorRate */
    memset(buf, 0, 32u);
    uint32_t cur = 32u, off = 0, len = 0;
    uint32_t mcc = 0u, mnc = 0u;
    char plmn[8];
    if (SnetEffectivePlmn(st, &mcc, &mnc)) {
        SnetFormatPlmnAscii(plmn, mcc, mnc);
        len = mbim_append_ascii_as_utf16(buf, &cur, plmn, cap, &off);
        mbim_wr32(buf + 0, off); mbim_wr32(buf + 4, len);
        len = mbim_append_ascii_as_utf16(buf, &cur, SnetCarrierName(st), cap, &off);
        mbim_wr32(buf + 12, off); mbim_wr32(buf + 16, len);
    }
    mbim_wr32(buf + 8, prov_state);
    mbim_wr32(buf + 20, 1u); /* GSM */
    mbim_wr32(buf + 24, SnetMapRsrpToRssi(st->rsrp_dbm, st->registered));
    mbim_wr32(buf + 28, 99u);
    return cur;
}

static uint32_t SnetBuildRegisterState(const SNET_DEVICE_CTX *d, const SOCRATES_WWAN_STATE *st, uint8_t *buf, uint32_t cap)
{
    /* MBIM_REGISTRATION_STATE_INFO (48B in v1, 52B in MBIMEx 2.0 with PreferredDataClasses) */
    uint32_t hdr_sz = (d->MbimExtVer >= 0x0200u) ? 52u : 48u;
    memset(buf, 0, hdr_sz);
    uint32_t cur = hdr_sz, off = 0, len = 0;
    mbim_wr32(buf + 0, 0u); /* NwError */
    uint32_t rstate = !st->radio_sw_on ? 1u /* Deregistered */
                    : (st->registered ? 3u /* Home */ : 2u /* Searching */);
    mbim_wr32(buf + 4, rstate);
    mbim_wr32(buf + 8, 1u); /* Automatic */
    mbim_wr32(buf + 12, st->registered ? (MBIM_DC_5G_NSA | MBIM_DC_LTE) : 0u);
    mbim_wr32(buf + 16, 1u); /* GSM */
    if (st->registered) {
        uint32_t mcc = 0u, mnc = 0u;
        if (SnetEffectivePlmn(st, &mcc, &mnc)) {
            char plmn[8];
            SnetFormatPlmnAscii(plmn, mcc, mnc);
            len = mbim_append_ascii_as_utf16(buf, &cur, plmn, cap, &off);
            mbim_wr32(buf + 20, off); mbim_wr32(buf + 24, len);
            len = mbim_append_ascii_as_utf16(buf, &cur, SnetCarrierName(st), cap, &off);
            mbim_wr32(buf + 28, off); mbim_wr32(buf + 32, len);
        }
    }
    mbim_wr32(buf + 44, 2u); /* RegistrationFlag: PacketServiceAutomaticAttach */
    if (hdr_sz >= 52u) {
        mbim_wr32(buf + 48, MBIM_DC_5G_NSA | MBIM_DC_LTE); /* PreferredDataClasses */
    }
    return cur;
}

static uint32_t SnetBuildPacketService(const SNET_DEVICE_CTX *d, const SOCRATES_WWAN_STATE *st, uint8_t *buf)
{
    /* MBIM_PACKET_SERVICE_INFO (28B in v1, 32B in MBIMEx 2.0 with FrequencyRange) */
    uint32_t sz = (d->MbimExtVer >= 0x0200u) ? 32u : 28u;
    memset(buf, 0, sz);
    mbim_wr32(buf + 0, 0u); /* NwError */
    if (st->radio_sw_on && st->registered && st->ps_attached) {
        uint32_t dc = (st->rat == 12u) ? MBIM_DC_5G_NSA : MBIM_DC_LTE;
        mbim_wr32(buf + 4, 2u); /* Attached */
        mbim_wr32(buf + 8, dc);
        mbim_wr64(buf + 12, 500000000ULL);  /* 500 Mbps UL */
        mbim_wr64(buf + 20, 2000000000ULL); /* 2 Gbps DL */
        if (sz >= 32u) {
            mbim_wr32(buf + 28, (st->rat == 12u) ? 1u /* FR1 Sub-6 */ : 0u);
        }
    } else {
        mbim_wr32(buf + 4, 4u); /* Detached */
        mbim_wr32(buf + 8, 0u);
    }
    return sz;
}

static uint32_t SnetBuildSignalState(const SNET_DEVICE_CTX *d, const SOCRATES_WWAN_STATE *st, uint8_t *buf)
{
    uint32_t rssi = st->radio_sw_on ? SnetMapRsrpToRssi(st->rsrp_dbm, st->registered) : 99u;
    if (d->MbimExtVer >= 0x0200u) {
        /* MBIM_SIGNAL_STATE_INFO_V2 (28B fixed + 24B MBIM_RSRP_SNR = 52B) */
        memset(buf, 0, 52u);
        mbim_wr32(buf + 0,  rssi);
        mbim_wr32(buf + 4,  99u);
        mbim_wr32(buf + 8,  10u);
        mbim_wr32(buf + 12, 2u);
        mbim_wr32(buf + 16, 0xFFFFFFFFu);
        mbim_wr32(buf + 20, 28u); /* RsrpSnrOffset */
        mbim_wr32(buf + 24, 24u); /* RsrpSnrSize */
        mbim_wr32(buf + 28, 1u);  /* ElementCount */
        int32_t rsrp_enc = (st->rsrp_dbm < -156) ? 0 : (st->rsrp_dbm > -31 ? 126 : (st->rsrp_dbm + 157));
        int32_t snr_enc  = (st->snr_x10 < -230) ? 0 : (st->snr_x10 > 400 ? 127 : ((st->snr_x10 + 230) / 5));
        mbim_wr32(buf + 32, st->registered ? (uint32_t)rsrp_enc : 127u);
        mbim_wr32(buf + 36, 0xFFFFFFFFu);
        mbim_wr32(buf + 40, st->registered ? (uint32_t)snr_enc : 128u);
        mbim_wr32(buf + 44, 0xFFFFFFFFu);
        mbim_wr32(buf + 48, (st->rat == 12u) ? MBIM_DC_5G_NSA : MBIM_DC_LTE);
        return 52u;
    }
    memset(buf, 0, 20u);
    mbim_wr32(buf + 0,  rssi);
    mbim_wr32(buf + 4,  99u);
    mbim_wr32(buf + 8,  10u);
    mbim_wr32(buf + 12, 2u);
    mbim_wr32(buf + 16, 0xFFFFFFFFu);
    return 20u;
}

static uint32_t SnetBuildConnectInfo(uint32_t sess_id, uint32_t act_state, uint32_t nw_err, uint8_t *buf)
{
    /* MBIM_CONNECT_INFO (36 bytes) */
    memset(buf, 0, 36u);
    mbim_wr32(buf + 0,  sess_id);
    mbim_wr32(buf + 4,  act_state); /* 1=Activated, 3=Deactivated */
    mbim_wr32(buf + 8,  0u);        /* VoiceCallState = None */
    mbim_wr32(buf + 12, 1u);        /* IPType = IPv4 */
    memcpy(buf + 16, kUuidContextInternet, 16u);
    mbim_wr32(buf + 32, nw_err);
    return 36u;
}

static uint32_t SnetBuildIpConfig(uint32_t sess_id, const SOCRATES_WWAN_STATE *st, uint8_t *buf)
{
    /* MBIM_IP_CONFIGURATION_INFO (60B fixed + DataBuffer) */
    memset(buf, 0, 60u);
    mbim_wr32(buf + 0, sess_id);
    if (!st->data_connected || st->ipv4 == 0u) return 60u;

    uint32_t cur = 60u;
    uint32_t dns_cnt = (st->dns1 ? 1u : 0u) + (st->dns2 ? 1u : 0u);
    mbim_wr32(buf + 4, 0x01u | 0x02u | (dns_cnt ? 0x04u : 0u) | 0x08u); /* Addr|GW|DNS|MTU */
    mbim_wr32(buf + 8, 0u); /* IPv6 */

    /* IPv4 Address element (8B: PrefixLen + 4B IPv4) */
    mbim_wr32(buf + 12, 1u);
    mbim_wr32(buf + 16, cur);
    mbim_wr32(buf + cur, SnetMaskToPrefixLen(st->mask));
    SnetPutIpv4Be(buf + cur + 4u, st->ipv4);
    cur += 8u;

    /* IPv4 Gateway (4B) */
    mbim_wr32(buf + 28, cur);
    SnetPutIpv4Be(buf + cur, st->gw ? st->gw : st->ipv4);
    cur += 4u;

    /* IPv4 DNS Servers (4B each) */
    if (dns_cnt > 0u) {
        mbim_wr32(buf + 36, dns_cnt);
        mbim_wr32(buf + 40, cur);
        if (st->dns1) { SnetPutIpv4Be(buf + cur, st->dns1); cur += 4u; }
        if (st->dns2) { SnetPutIpv4Be(buf + cur, st->dns2); cur += 4u; }
    }
    mbim_wr32(buf + 52, st->mtu ? st->mtu : SNET_DEFAULT_MTU);
    return cur;
}

static uint32_t SnetBuildProvisionedContexts(const SOCRATES_WWAN_STATE *st, uint8_t *buf, uint32_t cap)
{
    /* MBIM_PROVISIONED_CONTEXTS_INFO: ElementCount(4) + OL_PAIR[1](8) + MBIM_CONTEXT_ELEMENT */
    memset(buf, 0, 12u);
    mbim_wr32(buf + 0, 1u);
    uint32_t elem_off = 12u;
    uint8_t *e = buf + elem_off;
    /* MBIM_CONTEXT_ELEMENT (52B fixed + strings):
     * 0:ContextId, 4..19:ContextType, 20:AccessOff, 24:AccessLen, 28:UserOff, 32:UserLen,
     * 36:PassOff, 40:PassLen, 44:Compression, 48:AuthProtocol */
    memset(e, 0, 52u);
    uint32_t ecur = 52u, off = 0, len = 0;
    mbim_wr32(e + 0, 1u);
    memcpy(e + 4, kUuidContextInternet, 16u);
    len = mbim_append_ascii_as_utf16(e, &ecur, SnetDefaultApn(st), cap - elem_off, &off);
    mbim_wr32(e + 20, off); mbim_wr32(e + 24, len);
    mbim_wr32(buf + 4, elem_off);
    mbim_wr32(buf + 8, ecur);
    return elem_off + ecur;
}

static uint32_t SnetBuildDeviceServices(uint8_t *buf)
{
    /* Advertise UUID_BASIC_CONNECT + UUID_BASIC_CONNECT_EXT (Multi-SIM + MBIMEx Version) */
    static const uint32_t kBcCids[] = { 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,19,20,21,22,23 };
    static const uint32_t kExtCids[] = { 5, 6, 7, 8, 15 };
    uint32_t bc_sz  = 28u + (uint32_t)sizeof(kBcCids);
    uint32_t ext_sz = 28u + (uint32_t)sizeof(kExtCids);

    mbim_wr32(buf + 0, 2u); /* DeviceServicesCount */
    mbim_wr32(buf + 4, 0u); /* MaxDssSessions */

    uint32_t off0 = 8u + 2u * 8u; /* 24 */
    uint32_t off1 = off0 + bc_sz;
    mbim_wr32(buf + 8,  off0); mbim_wr32(buf + 12, bc_sz);
    mbim_wr32(buf + 16, off1); mbim_wr32(buf + 20, ext_sz);

    uint8_t *s0 = buf + off0;
    memcpy(s0, kUuidBasicConnect, 16u);
    mbim_wr32(s0 + 16, 0u); /* DssPayload */
    mbim_wr32(s0 + 20, 0u); /* MaxDssInstances */
    mbim_wr32(s0 + 24, (uint32_t)(sizeof(kBcCids) / 4u));
    memcpy(s0 + 28, kBcCids, sizeof(kBcCids));

    uint8_t *s1 = buf + off1;
    memcpy(s1, kUuidBasicConnectExt, 16u);
    mbim_wr32(s1 + 16, 0u);
    mbim_wr32(s1 + 20, 0u);
    mbim_wr32(s1 + 24, (uint32_t)(sizeof(kExtCids) / 4u));
    memcpy(s1 + 28, kExtCids, sizeof(kExtCids));

    return off1 + ext_sz;
}

/* ============================================================================
 * MBIM Command Dispatcher & Unsolicited Monitor Worker (PASSIVE_LEVEL)
 * ========================================================================== */
static VOID SnetSendUnsolicited(SNET_DEVICE_CTX *d, const uint8_t uuid[16], uint32_t cid, const uint8_t *info, uint32_t len)
{
    if (!InterlockedCompareExchange(&d->MbimOpen, 0, 0)) return;
    uint8_t frame[SNET_MBIM_MAX_MSG];
    uint32_t flen = mbim_wrap_indicate(frame, sizeof(frame), uuid, cid, info, len);
    if (flen) SnetPushMbimMsg(d, frame, flen);
}

static VOID SnetHandleMbimMessage(SNET_DEVICE_CTX *d, const uint8_t *msg, uint32_t msg_len)
{
    if (msg_len < 12u) return;
    uint32_t mtype = mbim_rd32(msg + 0);
    uint32_t txn   = mbim_rd32(msg + 8);
    uint8_t rsp[SNET_MBIM_MAX_MSG];
    uint8_t info[1536];

    if (mtype == MBIM_OPEN_MSG) {
        InterlockedExchange(&d->MbimOpen, 1);
        d->MbimExtVer = 0x0200u; /* Default MBIMEx 2.0 matching MbbDeviceSetMbimParameters */
        mbim_wr32(rsp + 0,  MBIM_OPEN_DONE);
        mbim_wr32(rsp + 4,  16u);
        mbim_wr32(rsp + 8,  txn);
        mbim_wr32(rsp + 12, MBIM_STATUS_SUCCESS);
        SnetLogStr(d, "[MBIM] OPEN -> OK\r\n");
        SnetPushMbimMsg(d, rsp, 16u);
        return;
    }
    if (mtype == MBIM_CLOSE_MSG) {
        InterlockedExchange(&d->MbimOpen, 0);
        mbim_wr32(rsp + 0,  MBIM_CLOSE_DONE);
        mbim_wr32(rsp + 4,  16u);
        mbim_wr32(rsp + 8,  txn);
        mbim_wr32(rsp + 12, MBIM_STATUS_SUCCESS);
        SnetLogStr(d, "[MBIM] CLOSE -> OK\r\n");
        SnetPushMbimMsg(d, rsp, 16u);
        return;
    }
    if (mtype != MBIM_COMMAND_MSG || msg_len < 48u) return;

    const uint8_t *uuid = msg + 20u;
    uint32_t cid      = mbim_rd32(msg + 36u);
    uint32_t cmd_type = mbim_rd32(msg + 40u);
    uint32_t in_len   = mbim_rd32(msg + 44u);
    const uint8_t *in_buf = (in_len > 0u && 48u + in_len <= msg_len) ? (msg + 48u) : NULL;

    SOCRATES_WWAN_STATE st;
    (void)SnetCallModemCtrl(d, SOCRATES_WWAN_CMD_QUERY_STATE, &st);

    uint32_t status = MBIM_STATUS_SUCCESS;
    uint32_t out_len = 0u;

    if (memcmp(uuid, kUuidBasicConnectExt, 16u) == 0) {
        SnetLogStr(d, "[MBIM EXT] cid="); SnetLogU32(d, cid);
        SnetLogStr(d, " type="); SnetLogU32(d, cmd_type); SnetLogStr(d, "\r\n");
        if (cid == MBIM_CID_MS_VERSION) {
            uint16_t req_ext = (in_buf && in_len >= 4u) ? mbim_rd16(in_buf + 2u) : 0x0200u;
            d->MbimExtVer = (req_ext >= 0x0200u) ? 0x0200u : 0x0100u;
            mbim_wr16(info + 0, 0x0100u);
            mbim_wr16(info + 2, d->MbimExtVer);
            out_len = 4u;
            SnetLogStr(d, "[MBIM] Negotiated MBIMEx="); SnetLogHex(d, d->MbimExtVer); SnetLogStr(d, "\r\n");
        } else if (cid == MBIM_CID_MS_SYS_CAPS) {
            out_len = SnetBuildSysCaps(&st, info);
        } else if (cid == MBIM_CID_MS_DEVICE_CAPS_V2) {
            out_len = SnetBuildDeviceCapsV2(&st, info, sizeof(info));
        } else if (cid == MBIM_CID_MS_DEVICE_SLOT_MAPPINGS) {
            if (cmd_type == MBIM_CMD_SET && in_buf && in_len >= 16u) {
                uint32_t cnt = mbim_rd32(in_buf + 0u);
                uint32_t off = mbim_rd32(in_buf + 4u);
                uint32_t sz  = mbim_rd32(in_buf + 8u);
                if (cnt >= 1u && sz >= 4u && off + 4u <= in_len) {
                    uint32_t req_slot = mbim_rd32(in_buf + off);
                    if (req_slot < 2u) {
                        SnetLogStr(d, "[MBIM] SET_SLOT_MAPPING -> slot="); SnetLogU32(d, req_slot); SnetLogStr(d, "\r\n");
                        st.active_slot_idx = req_slot;
                        (void)SnetCallModemCtrl(d, SOCRATES_WWAN_CMD_SELECT_SLOT, &st);
                    } else {
                        status = MBIM_STATUS_INVALID_PARAMETERS;
                    }
                } else {
                    status = MBIM_STATUS_INVALID_PARAMETERS;
                }
            }
            out_len = SnetBuildSlotMappings(&st, info);
        } else if (cid == MBIM_CID_MS_SLOT_INFO_STATUS) {
            uint32_t req_slot = (in_buf && in_len >= 4u) ? mbim_rd32(in_buf + 0u) : 0u;
            if (req_slot < 2u) {
                out_len = SnetBuildSlotInfoStatus(&st, req_slot, info);
            } else {
                status = MBIM_STATUS_INVALID_PARAMETERS;
            }
        } else {
            status = MBIM_STATUS_NO_DEVICE_SUPPORT;
        }
    } else if (memcmp(uuid, kUuidBasicConnect, 16u) == 0) {
        /* Suppress noisy periodic REGISTER/PACKET/SIGNAL query spam while logging all other CIDs and SETs */
        if (!(cmd_type == MBIM_CMD_QUERY && (cid == MBIM_CID_REGISTER_STATE || cid == MBIM_CID_PACKET_SERVICE || cid == MBIM_CID_SIGNAL_STATE))) {
            SnetLogStr(d, "[MBIM BC] cid="); SnetLogU32(d, cid);
            SnetLogStr(d, " type="); SnetLogU32(d, cmd_type); SnetLogStr(d, "\r\n");
        }
        switch (cid) {
        case MBIM_CID_DEVICE_CAPS:
            out_len = SnetBuildDeviceCapsExact(&st, info, sizeof(info));
            break;
        case MBIM_CID_SUBSCRIBER_READY_STATUS:
            out_len = SnetBuildReadyStatus(&st, info, sizeof(info));
            break;
        case MBIM_CID_RADIO_STATE:
            if (cmd_type == MBIM_CMD_SET && in_buf && in_len >= 4u) {
                st.radio_sw_on = mbim_rd32(in_buf) ? 1u : 0u;
                (void)SnetCallModemCtrl(d, SOCRATES_WWAN_CMD_SET_RADIO, &st);
            }
            out_len = SnetBuildRadioState(&st, info);
            break;
        case MBIM_CID_PIN:
            memset(info, 0, 12u);
            mbim_wr32(info + 8, 0xFFFFFFFFu);
            out_len = 12u;
            break;
        case MBIM_CID_PIN_LIST:
            memset(info, 0, 160u);
            out_len = 160u;
            break;
        case MBIM_CID_HOME_PROVIDER:
            out_len = SnetBuildProviderStruct(&st, 0x01u | (st.registered ? 0x10u : 0u), info, sizeof(info));
            break;
        case MBIM_CID_PREFERRED_PROVIDERS:
            mbim_wr32(info + 0, 0u);
            out_len = 4u;
            break;
        case MBIM_CID_VISIBLE_PROVIDERS: {
            mbim_wr32(info + 0, 1u);
            uint32_t plen = SnetBuildProviderStruct(&st, 0x01u | 0x08u | (st.registered ? 0x10u : 0u), info + 12u, sizeof(info) - 12u);
            mbim_wr32(info + 4, 12u);
            mbim_wr32(info + 8, plen);
            out_len = 12u + plen;
            break;
        }
        case MBIM_CID_REGISTER_STATE:
            out_len = SnetBuildRegisterState(d, &st, info, sizeof(info));
            break;
        case MBIM_CID_PACKET_SERVICE:
            out_len = SnetBuildPacketService(d, &st, info);
            break;
        case MBIM_CID_SIGNAL_STATE:
            out_len = SnetBuildSignalState(d, &st, info);
            break;
        case MBIM_CID_CONNECT: {
            uint32_t sess_id = (in_buf && in_len >= 4u) ? mbim_rd32(in_buf + 0) : 0u;
            if (cmd_type == MBIM_CMD_SET && in_buf && in_len >= 8u) {
                uint32_t act_cmd = mbim_rd32(in_buf + 4);
                if (act_cmd == 1u) { /* Activate */
                    st.apn[0] = '\0';
                    if (in_len >= 16u) {
                        uint32_t aoff = mbim_rd32(in_buf + 8);
                        uint32_t alen = mbim_rd32(in_buf + 12);
                        if (alen >= 2u && aoff + alen <= in_len) {
                            uint32_t chars = alen / 2u;
                            if (chars >= sizeof(st.apn)) chars = sizeof(st.apn) - 1u;
                            for (uint32_t i = 0u; i < chars; ++i) {
                                uint16_t ch = mbim_rd16(in_buf + aoff + i * 2u);
                                st.apn[i] = (ch >= 32u && ch < 127u) ? (char)ch : '\0';
                            }
                            st.apn[chars] = '\0';
                        }
                    }
                    if (!st.apn[0]) {
                        const char *def_apn = SnetDefaultApn(&st);
                        uint32_t i = 0u;
                        while (def_apn[i] && i + 1u < sizeof(st.apn)) { st.apn[i] = def_apn[i]; i++; }
                        st.apn[i] = '\0';
                    }
                    SnetLogStr(d, "[MBIM] CONNECT ACTIVATE sess="); SnetLogU32(d, sess_id);
                    SnetLogStr(d, " apn="); SnetLogStr(d, st.apn); SnetLogStr(d, "\r\n");
                    SnetLogFlush(d);
                    int ok = SnetCallModemCtrl(d, SOCRATES_WWAN_CMD_CONNECT, &st);
                    if (ok && st.data_connected && st.ipv4 != 0u) {
                        SnetLogStr(d, "[MBIM] CONNECT OK ipv4="); SnetLogHex(d, st.ipv4); SnetLogStr(d, "\r\n");
                        out_len = SnetBuildConnectInfo(sess_id, 1u /* Activated */, 0u, info);
                    } else {
                        SnetLogStr(d, "[MBIM] CONNECT FAILED\r\n");
                        status = MBIM_STATUS_FAILURE;
                        out_len = SnetBuildConnectInfo(sess_id, 3u /* Deactivated */, 0u, info);
                    }
                } else { /* Deactivate */
                    SnetLogStr(d, "[MBIM] CONNECT DEACTIVATE sess="); SnetLogU32(d, sess_id); SnetLogStr(d, "\r\n");
                    (void)SnetCallModemCtrl(d, SOCRATES_WWAN_CMD_DISCONNECT, &st);
                    out_len = SnetBuildConnectInfo(sess_id, 3u /* Deactivated */, 0u, info);
                }
            } else {
                out_len = SnetBuildConnectInfo(sess_id, st.data_connected ? 1u : 3u, 0u, info);
            }
            break;
        }
        case MBIM_CID_PROVISIONED_CONTEXTS:
            out_len = SnetBuildProvisionedContexts(&st, info, sizeof(info));
            break;
        case MBIM_CID_IP_CONFIGURATION: {
            uint32_t sess_id = (in_buf && in_len >= 4u) ? mbim_rd32(in_buf + 0) : 0u;
            out_len = SnetBuildIpConfig(sess_id, &st, info);
            SnetLogStr(d, "[MBIM] IP_CONFIG ipv4="); SnetLogHex(d, st.ipv4);
            SnetLogStr(d, " len="); SnetLogU32(d, out_len); SnetLogStr(d, "\r\n");
            break;
        }
        case MBIM_CID_DEVICE_SERVICES:
            out_len = SnetBuildDeviceServices(info);
            break;
        case MBIM_CID_DEVICE_SERVICE_SUBSCRIBE:
            if (in_buf && in_len <= sizeof(info)) {
                memcpy(info, in_buf, in_len);
                out_len = in_len;
            }
            break;
        case MBIM_CID_PACKET_STATISTICS:
            mbim_wr32(info + 0,  (uint32_t)d->RxDrops);
            mbim_wr32(info + 4,  0u);
            mbim_wr64(info + 8,  (uint64_t)d->RxBytes);
            mbim_wr64(info + 16, (uint64_t)d->RxPackets);
            mbim_wr64(info + 24, (uint64_t)d->TxBytes);
            mbim_wr64(info + 32, (uint64_t)d->TxPackets);
            mbim_wr32(info + 40, (uint32_t)d->TxErrors);
            mbim_wr32(info + 44, 0u);
            out_len = 48u;
            break;
        case MBIM_CID_NETWORK_IDLE_HINT:
            mbim_wr32(info + 0, (in_buf && in_len >= 4u) ? mbim_rd32(in_buf) : 0u);
            out_len = 4u;
            break;
        case MBIM_CID_EMERGENCY_MODE:
            mbim_wr32(info + 0, 0u);
            out_len = 4u;
            break;
        case MBIM_CID_IP_PACKET_FILTERS:
            mbim_wr32(info + 0, 0u);
            mbim_wr32(info + 4, 0u);
            out_len = 8u;
            break;
        default:
            status = MBIM_STATUS_NO_DEVICE_SUPPORT;
            break;
        }
    } else {
        status = MBIM_STATUS_NO_DEVICE_SUPPORT;
    }

    uint32_t rlen = mbim_wrap_cmd_done(rsp, sizeof(rsp), txn, uuid, cid, status, info, out_len);
    SnetPushMbimMsg(d, rsp, rlen);
    SnetLogFlush(d);
}

static VOID SnetWorkerRoutine(PVOID ctx)
{
    SNET_DEVICE_CTX *d = (SNET_DEVICE_CTX *)ctx;
    PVOID objs[2] = { &d->StopEvent, &d->WorkEvent };
    SNET_MBIM_SLOT tmp;

    while (!InterlockedCompareExchange(&d->Stopping, 0, 0)) {
        /* 1. Drain all queued MBIM commands */
        for (;;) {
            int got = 0;
            KIRQL irql;
            KeAcquireSpinLock(&d->CmdLock, &irql);
            if (d->CmdTail != d->CmdHead) {
                tmp = d->CmdQ[d->CmdTail];
                d->CmdTail = (d->CmdTail + 1u) % SNET_CMD_Q_CAP;
                got = 1;
            }
            KeReleaseSpinLock(&d->CmdLock, irql);
            if (!got) break;
            SnetHandleMbimMessage(d, tmp.data, tmp.len);
        }

        /* 2. Push unsolicited MBIM indications on modem/SIM/NAS/5G state changes */
        if (InterlockedCompareExchange(&d->MbimOpen, 0, 0)) {
            SOCRATES_WWAN_STATE st;
            if (SnetCallModemCtrl(d, SOCRATES_WWAN_CMD_QUERY_STATE, &st)) {
                uint8_t info[512];
                uint32_t rssi = st.radio_sw_on ? SnetMapRsrpToRssi(st.rsrp_dbm, st.registered) : 99u;
                for (uint32_t s = 0u; s < 2u; ++s) {
                    uint32_t cur_ss = SnetComputeSlotState(&st, s);
                    if (cur_ss != d->LastSlotState[s]) {
                        d->LastSlotState[s] = cur_ss;
                        uint32_t sl = SnetBuildSlotInfoStatus(&st, s, info);
                        SnetSendUnsolicited(d, kUuidBasicConnectExt, MBIM_CID_MS_SLOT_INFO_STATUS, info, sl);
                        SnetLogStr(d, "[MBIM] SLOT_IND slot="); SnetLogU32(d, s);
                        SnetLogStr(d, " state="); SnetLogU32(d, cur_ss); SnetLogStr(d, "\r\n");
                    }
                }
                uint32_t slot = (st.active_slot_idx < 2u) ? st.active_slot_idx : 0u;
                uint32_t cur_mcc = 0u, cur_mnc = 0u;
                int has_plmn = SnetEffectivePlmn(&st, &cur_mcc, &cur_mnc);
                int carrier_known = has_plmn || (st.slot_carrier[slot][0] == 'U');
                uint32_t eff_sim_ready = (st.sim_ready && carrier_known) ? 1u : 0u;
                int plmn_changed = (cur_mcc != d->LastMcc || cur_mnc != d->LastMnc);
                if (eff_sim_ready != d->LastSimReady || st.active_slot_idx != d->LastActiveSlot || (eff_sim_ready && plmn_changed)) {
                    d->LastSimReady = eff_sim_ready;
                    d->LastActiveSlot = st.active_slot_idx;
                    d->LastMcc = cur_mcc;
                    d->LastMnc = cur_mnc;
                    uint32_t l = SnetBuildReadyStatus(&st, info, sizeof(info));
                    SnetSendUnsolicited(d, kUuidBasicConnect, MBIM_CID_SUBSCRIBER_READY_STATUS, info, l);
                }
                if (st.registered != d->LastRegistered || st.radio_sw_on != d->LastRadioOn || (st.registered && plmn_changed)) {
                    d->LastRegistered = st.registered;
                    d->LastRadioOn = st.radio_sw_on;
                    d->LastMcc = cur_mcc;
                    d->LastMnc = cur_mnc;
                    uint32_t l1 = SnetBuildRegisterState(d, &st, info, sizeof(info));
                    SnetSendUnsolicited(d, kUuidBasicConnect, MBIM_CID_REGISTER_STATE, info, l1);
                    uint32_t l2 = SnetBuildPacketService(d, &st, info);
                    SnetSendUnsolicited(d, kUuidBasicConnect, MBIM_CID_PACKET_SERVICE, info, l2);
                    uint32_t l3 = SnetBuildSignalState(d, &st, info);
                    SnetSendUnsolicited(d, kUuidBasicConnect, MBIM_CID_SIGNAL_STATE, info, l3);
                } else if (st.ps_attached != d->LastPsAttached || st.rat != d->LastRat) {
                    d->LastPsAttached = st.ps_attached;
                    d->LastRat = st.rat;
                    uint32_t l2 = SnetBuildPacketService(d, &st, info);
                    SnetSendUnsolicited(d, kUuidBasicConnect, MBIM_CID_PACKET_SERVICE, info, l2);
                }
                if (rssi != d->LastRssi) {
                    d->LastRssi = rssi;
                    uint32_t l3 = SnetBuildSignalState(d, &st, info);
                    SnetSendUnsolicited(d, kUuidBasicConnect, MBIM_CID_SIGNAL_STATE, info, l3);
                }
            }
        }

        /* 3. RX queue stall watchdog & periodic health telemetry */
        {
            NETPACKETQUEUE kick_q = NULL;
            BOOLEAN was_armed = FALSE;
            BOOLEAN has_backlog = FALSE;
            LONG64 adv_now = InterlockedCompareExchange64(&d->RxAdvanceCalls, 0, 0);
            KIRQL irql;
            KeAcquireSpinLock(&d->RxLock, &irql);
            has_backlog = (d->RxQueueActive && d->RxQueue != NULL && d->RxTail != d->RxHead);
            if (has_backlog) {
                if (d->RxNotifyEnabled) {
                    d->RxNotifyEnabled = FALSE;
                    kick_q = d->RxQueue;
                    was_armed = TRUE;
                    InterlockedIncrement(&d->RxNotifyInFlight);
                    d->StallTicks = 0u;
                } else if (adv_now == d->LastSeenAdvanceCalls) {
                    d->StallTicks++;
                    if (d->StallTicks >= 2u) { /* >= ~5s backlog with zero Advance progress */
                        kick_q = d->RxQueue;
                        InterlockedIncrement(&d->RxNotifyInFlight);
                        InterlockedIncrement64(&d->RxStallKicks);
                        d->StallTicks = 0u;
                    }
                } else {
                    d->StallTicks = 0u;
                }
            } else {
                d->StallTicks = 0u;
            }
            d->LastSeenAdvanceCalls = adv_now;
            KeReleaseSpinLock(&d->RxLock, irql);

            if (kick_q) {
                if (!was_armed) SnetLogRxDiag(d, "[RX-STALL-KICK]");
                NetRxQueueNotifyMoreReceivedPacketsAvailable(kick_q);
                InterlockedIncrement64(&d->RxNotifyCount);
                InterlockedDecrement(&d->RxNotifyInFlight);
            }
            d->DiagTicks++;
            if (d->DiagTicks >= 12u) { /* ~30s */
                d->DiagTicks = 0u;
                if (InterlockedCompareExchange(&d->MbimOpen, 0, 0)) {
                    SnetLogRxDiag(d, "[RX-DIAG]");
                }
            }
            SnetLogFlush(d);
        }

        LARGE_INTEGER tmo;
        tmo.QuadPart = -2500LL * 10000LL; /* 2.5s */
        if (KeWaitForMultipleObjects(2, objs, WaitAny, Executive, KernelMode, FALSE, &tmo, NULL) == STATUS_WAIT_0) {
            break;
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ============================================================================
 * MbbCx Device Callbacks
 * ========================================================================== */
static VOID SnetSendMbimFragment(WDFDEVICE Device, MBBREQUEST SendRequest)
{
    SNET_DEVICE_CTX *d = SnetGetDeviceCtx(Device);
    size_t len = 0;
    PVOID buf = MbbRequestGetBuffer(SendRequest, &len);
    if (buf && len > 0 && len <= SNET_MBIM_MAX_MSG && d->CmdQ) {
        KIRQL irql;
        KeAcquireSpinLock(&d->CmdLock, &irql);
        uint32_t next = (d->CmdHead + 1u) % SNET_CMD_Q_CAP;
        if (next != d->CmdTail) {
            d->CmdQ[d->CmdHead].len = (uint32_t)len;
            memcpy(d->CmdQ[d->CmdHead].data, buf, len);
            d->CmdHead = next;
        }
        KeReleaseSpinLock(&d->CmdLock, irql);
        KeSetEvent(&d->WorkEvent, IO_NO_INCREMENT, FALSE);
    }
    MbbRequestComplete(SendRequest, STATUS_SUCCESS);
}

static VOID SnetReceiveMbimFragment(WDFDEVICE Device, MBBREQUEST ReceiveRequest)
{
    SNET_DEVICE_CTX *d = SnetGetDeviceCtx(Device);
    uint8_t local[SNET_MBIM_MAX_MSG];
    uint32_t got_len = 0u;

    KIRQL irql;
    KeAcquireSpinLock(&d->RspLock, &irql);
    if (d->RspTail != d->RspHead) {
        got_len = d->RspQ[d->RspTail].len;
        memcpy(local, d->RspQ[d->RspTail].data, got_len);
        d->RspTail = (d->RspTail + 1u) % SNET_RSP_Q_CAP;
    } else {
        d->PendingRxReq = ReceiveRequest;
    }
    KeReleaseSpinLock(&d->RspLock, irql);

    if (got_len > 0u) {
        size_t cap = 0;
        PVOID dst = MbbRequestGetBuffer(ReceiveRequest, &cap);
        if (dst && cap >= got_len) {
            memcpy(dst, local, got_len);
            MbbRequestCompleteWithInformation(ReceiveRequest, STATUS_SUCCESS, got_len);
        } else {
            MbbRequestCompleteWithInformation(ReceiveRequest, STATUS_BUFFER_TOO_SMALL, 0);
        }
    }
}

static VOID SnetSendDssData(WDFDEVICE Device, DSS_SESSION_ID SessionId, WDFMEMORY Data)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(SessionId);
    MbbDeviceSendDeviceServiceSessionDataComplete(Data, STATUS_NOT_SUPPORTED);
}

/* ============================================================================
 * NetAdapterCx 2.4 Data Path (TX & RX Queues)
 * ========================================================================== */
static VOID SnetTxQueueAdvance(NETPACKETQUEUE TxQueue)
{
    SNET_QUEUE_CTX *qc = SnetGetQueueCtx(TxQueue);
    SNET_DEVICE_CTX *d = qc->Dev;
    NET_RING *pr = NetRingCollectionGetPacketRing(qc->Rings);
    NET_RING *fr = NetRingCollectionGetFragmentRing(qc->Rings);
    uint8_t scratch[SNET_MAX_FRAME];

    UINT32 pi = pr->BeginIndex;
    while (pi != pr->EndIndex) {
        NET_PACKET *pkt = NetRingGetPacketAtIndex(pr, pi);
        if (!pkt->Ignore && pkt->FragmentCount > 0) {
            uint32_t total = 0u;
            for (UINT32 k = 0; k < pkt->FragmentCount; ++k) {
                UINT32 fi = (pkt->FragmentIndex + k) & fr->ElementIndexMask;
                NET_FRAGMENT *frag = NetRingGetFragmentAtIndex(fr, fi);
                NET_FRAGMENT_VIRTUAL_ADDRESS *va = NetExtensionGetFragmentVirtualAddress(&qc->VaExt, fi);
                if (va && va->VirtualAddress && frag->ValidLength > 0 && total + frag->ValidLength <= sizeof(scratch)) {
                    memcpy(scratch + total, (const uint8_t *)va->VirtualAddress + frag->Offset, (size_t)frag->ValidLength);
                    total += (uint32_t)frag->ValidLength;
                }
            }
            if (total >= 20u && ((scratch[0] >> 4) == 4u || (scratch[0] >> 4) == 6u)) {
                KIRQL irql;
                KeAcquireSpinLock(&d->BridgeLock, &irql);
                SOCRATES_MODEM_TX_FN tx_fn = d->TxFn;
                void *mctx = d->ModemCtx;
                if (tx_fn && mctx) InterlockedIncrement(&d->TxInFlight);
                KeReleaseSpinLock(&d->BridgeLock, irql);
                if (tx_fn && mctx) {
                    int ok = tx_fn(mctx, 1u, scratch, total);
                    InterlockedDecrement(&d->TxInFlight);
                    if (ok) {
                        InterlockedIncrement64(&d->TxPackets);
                        InterlockedExchangeAdd64(&d->TxBytes, (LONG64)total);
                    } else {
                        InterlockedIncrement64(&d->TxErrors);
                    }
                }
            }
        }
        pi = NetRingIncrementIndex(pr, pi);
    }
    pr->BeginIndex = pi;
    fr->BeginIndex = fr->EndIndex;
}

static VOID SnetTxQueueSetNotification(NETPACKETQUEUE TxQueue, BOOLEAN Enabled)
{
    UNREFERENCED_PARAMETER(TxQueue);
    UNREFERENCED_PARAMETER(Enabled);
}

static VOID SnetTxQueueCancel(NETPACKETQUEUE TxQueue)
{
    SNET_QUEUE_CTX *qc = SnetGetQueueCtx(TxQueue);
    NET_RING *pr = NetRingCollectionGetPacketRing(qc->Rings);
    NET_RING *fr = NetRingCollectionGetFragmentRing(qc->Rings);
    pr->BeginIndex = pr->EndIndex;
    fr->BeginIndex = fr->EndIndex;
}

static VOID SnetRxQueueStart(NETPACKETQUEUE RxQueue)
{
    SNET_QUEUE_CTX *qc = SnetGetQueueCtx(RxQueue);
    SNET_DEVICE_CTX *d = qc->Dev;
    KIRQL irql;
    KeAcquireSpinLock(&d->RxLock, &irql);
    d->RxHead = 0u;
    d->RxTail = 0u;
    d->RxQueue = RxQueue;
    d->RxQueueActive = TRUE;
    d->RxNotifyEnabled = FALSE;
    d->StallTicks = 0u;
    KeReleaseSpinLock(&d->RxLock, irql);
    SnetLogRxDiag(d, "[RX-START]");
}

static VOID SnetRxQueueStop(NETPACKETQUEUE RxQueue)
{
    SNET_QUEUE_CTX *qc = SnetGetQueueCtx(RxQueue);
    SNET_DEVICE_CTX *d = qc->Dev;
    KIRQL irql;
    KeAcquireSpinLock(&d->RxLock, &irql);
    if (d->RxQueue == RxQueue) {
        d->RxQueueActive = FALSE;
        d->RxNotifyEnabled = FALSE;
        d->RxQueue = NULL;
    }
    KeReleaseSpinLock(&d->RxLock, irql);
    while (InterlockedCompareExchange(&d->RxNotifyInFlight, 0, 0) > 0) {
        YieldProcessor();
    }
    SnetLogRxDiag(d, "[RX-STOP]");
}

static VOID SnetRxQueueAdvance(NETPACKETQUEUE RxQueue)
{
    SNET_QUEUE_CTX *qc = SnetGetQueueCtx(RxQueue);
    SNET_DEVICE_CTX *d = qc->Dev;
    NET_RING *pr = NetRingCollectionGetPacketRing(qc->Rings);
    NET_RING *fr = NetRingCollectionGetFragmentRing(qc->Rings);

    InterlockedIncrement64(&d->RxAdvanceCalls);

    UINT32 pi = pr->BeginIndex;
    UINT32 fi = fr->BeginIndex;

    while (pi != pr->EndIndex && fi != fr->EndIndex) {
        uint32_t plen = 0u;
        int popped = 0;
        NET_FRAGMENT *frag = NetRingGetFragmentAtIndex(fr, fi);
        NET_FRAGMENT_VIRTUAL_ADDRESS *va = NetExtensionGetFragmentVirtualAddress(&qc->VaExt, fi);
        if (frag->Capacity > d->RxMaxFragCap) d->RxMaxFragCap = (ULONG)frag->Capacity;
        if (!va || !va->VirtualAddress || frag->Capacity < 20u) {
            InterlockedIncrement64(&d->RxBadFragCount);
            break;
        }

        KIRQL irql;
        KeAcquireSpinLock(&d->RxLock, &irql);
        if (d->RxTail != d->RxHead) {
            SNET_RX_PKT *src = &d->RxRing[d->RxTail];
            if (src->len <= frag->Capacity) {
                memcpy(va->VirtualAddress, src->data, src->len);
                plen = src->len;
            } else {
                InterlockedIncrement64(&d->RxOversizeDrops);
            }
            d->RxTail = (d->RxTail + 1u) % SNET_RX_RING_CAP;
            popped = 1;
        }
        KeReleaseSpinLock(&d->RxLock, irql);
        if (!popped) break;
        if (plen == 0u) continue;

        uint8_t ver = (((const uint8_t *)va->VirtualAddress)[0] >> 4) & 0x0Fu;
        frag->Offset = 0;
        frag->ValidLength = plen;

        NET_PACKET *pkt = NetRingGetPacketAtIndex(pr, pi);
        pkt->FragmentIndex = fi;
        pkt->FragmentCount = 1;
        pkt->Ignore = 0;
        pkt->Layout.Layer2Type = NetPacketLayer2TypeNull;
        pkt->Layout.Layer3Type = (ver == 6u) ? NetPacketLayer3TypeIPv6UnspecifiedExtensions
                                             : NetPacketLayer3TypeIPv4UnspecifiedOptions;
        pkt->Layout.Layer4Type = NetPacketLayer4TypeUnspecified;

        InterlockedIncrement64(&d->RxDelivered);
        pi = NetRingIncrementIndex(pr, pi);
        fi = NetRingIncrementIndex(fr, fi);
    }

    pr->BeginIndex = pi;
    fr->BeginIndex = fi;
}

static VOID SnetRxQueueSetNotification(NETPACKETQUEUE RxQueue, BOOLEAN Enabled)
{
    SNET_QUEUE_CTX *qc = SnetGetQueueCtx(RxQueue);
    SNET_DEVICE_CTX *d = qc->Dev;
    NETPACKETQUEUE notify_q = NULL;
    KIRQL irql;
    KeAcquireSpinLock(&d->RxLock, &irql);
    if (d->RxQueue == RxQueue && d->RxQueueActive) {
        if (Enabled && d->RxTail != d->RxHead) {
            /* Packet already buffered when NetAdapterCx went idle: consume edge immediately */
            d->RxNotifyEnabled = FALSE;
            notify_q = RxQueue;
            InterlockedIncrement(&d->RxNotifyInFlight);
        } else {
            d->RxNotifyEnabled = Enabled;
        }
    } else {
        d->RxNotifyEnabled = FALSE;
    }
    KeReleaseSpinLock(&d->RxLock, irql);
    if (notify_q) {
        NetRxQueueNotifyMoreReceivedPacketsAvailable(notify_q);
        InterlockedIncrement64(&d->RxNotifyCount);
        InterlockedDecrement(&d->RxNotifyInFlight);
    }
}

static VOID SnetRxQueueCancel(NETPACKETQUEUE RxQueue)
{
    SNET_QUEUE_CTX *qc = SnetGetQueueCtx(RxQueue);
    SNET_DEVICE_CTX *d = qc->Dev;
    KIRQL irql;
    KeAcquireSpinLock(&d->RxLock, &irql);
    if (d->RxQueue == RxQueue) {
        d->RxQueueActive = FALSE;
        d->RxNotifyEnabled = FALSE;
        d->RxQueue = NULL;
    }
    d->RxHead = 0u;
    d->RxTail = 0u;
    KeReleaseSpinLock(&d->RxLock, irql);
    while (InterlockedCompareExchange(&d->RxNotifyInFlight, 0, 0) > 0) {
        YieldProcessor();
    }

    NET_RING *pr = NetRingCollectionGetPacketRing(qc->Rings);
    NET_RING *fr = NetRingCollectionGetFragmentRing(qc->Rings);
    while (pr->BeginIndex != pr->EndIndex) {
        NET_PACKET *pkt = NetRingGetPacketAtIndex(pr, pr->BeginIndex);
        pkt->Ignore = 1;
        pr->BeginIndex = NetRingIncrementIndex(pr, pr->BeginIndex);
    }
    fr->BeginIndex = fr->EndIndex;
    SnetLogRxDiag(d, "[RX-CANCEL]");
}

static NTSTATUS SnetCreateTxQueue(NETADAPTER Adapter, NETTXQUEUE_INIT *TxQueueInit)
{
    SNET_ADAPTER_CTX *ac = SnetGetAdapterCtx(Adapter);
    NET_PACKET_QUEUE_CONFIG cfg;
    NET_PACKET_QUEUE_CONFIG_INIT(&cfg, SnetTxQueueAdvance, SnetTxQueueSetNotification, SnetTxQueueCancel);
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, SNET_QUEUE_CTX);
    NETPACKETQUEUE txq = NULL;
    NTSTATUS st = NetTxQueueCreate(TxQueueInit, &attr, &cfg, &txq);
    if (!NT_SUCCESS(st)) return st;

    SNET_QUEUE_CTX *qc = SnetGetQueueCtx(txq);
    qc->Dev = ac->Dev;
    qc->Rings = NetTxQueueGetRingCollection(txq);
    NET_EXTENSION_QUERY q;
    NET_EXTENSION_QUERY_INIT(&q, NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
                             NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1, NetExtensionTypeFragment);
    NetTxQueueGetExtension(txq, &q, &qc->VaExt);
    return STATUS_SUCCESS;
}

static NTSTATUS SnetCreateRxQueue(NETADAPTER Adapter, NETRXQUEUE_INIT *RxQueueInit)
{
    SNET_ADAPTER_CTX *ac = SnetGetAdapterCtx(Adapter);
    NET_PACKET_QUEUE_CONFIG cfg;
    NET_PACKET_QUEUE_CONFIG_INIT(&cfg, SnetRxQueueAdvance, SnetRxQueueSetNotification, SnetRxQueueCancel);
    cfg.EvtStart = SnetRxQueueStart;
    cfg.EvtStop  = SnetRxQueueStop;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, SNET_QUEUE_CTX);
    NETPACKETQUEUE rxq = NULL;
    NTSTATUS st = NetRxQueueCreate(RxQueueInit, &attr, &cfg, &rxq);
    if (!NT_SUCCESS(st)) return st;

    SNET_QUEUE_CTX *qc = SnetGetQueueCtx(rxq);
    qc->Dev = ac->Dev;
    qc->Rings = NetRxQueueGetRingCollection(rxq);
    NET_EXTENSION_QUERY q;
    NET_EXTENSION_QUERY_INIT(&q, NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
                             NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1, NetExtensionTypeFragment);
    NetRxQueueGetExtension(rxq, &q, &qc->VaExt);

    KIRQL irql;
    KeAcquireSpinLock(&ac->Dev->RxLock, &irql);
    ac->Dev->RxHead = 0u;
    ac->Dev->RxTail = 0u;
    ac->Dev->RxQueue = rxq;
    ac->Dev->RxQueueActive = FALSE;
    ac->Dev->RxNotifyEnabled = FALSE;
    KeReleaseSpinLock(&ac->Dev->RxLock, irql);
    SnetLogRxDiag(ac->Dev, "[RX-CREATE]");
    return STATUS_SUCCESS;
}

static NTSTATUS SnetCreateAdapter(WDFDEVICE Device, NETADAPTER_INIT *AdapterInit)
{
    SNET_DEVICE_CTX *d = SnetGetDeviceCtx(Device);

    NET_ADAPTER_DATAPATH_CALLBACKS dp;
    NET_ADAPTER_DATAPATH_CALLBACKS_INIT(&dp, SnetCreateTxQueue, SnetCreateRxQueue);
    NetAdapterInitSetDatapathCallbacks(AdapterInit, &dp);

    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, SNET_ADAPTER_CTX);
    NETADAPTER adapter = NULL;
    NTSTATUS st = NetAdapterCreate(AdapterInit, &attr, &adapter);
    if (!NT_SUCCESS(st)) return st;

    SnetGetAdapterCtx(adapter)->Dev = d;
    d->Adapter = adapter;

    st = MbbAdapterInitialize(adapter);
    if (!NT_SUCCESS(st)) return st;

    NET_ADAPTER_LINK_LAYER_CAPABILITIES ll;
    NET_ADAPTER_LINK_LAYER_CAPABILITIES_INIT(&ll, 500000000ULL, 2000000000ULL);
    NetAdapterSetLinkLayerCapabilities(adapter, &ll);
    NetAdapterSetLinkLayerMtuSize(adapter, SNET_DEFAULT_MTU);

    NET_ADAPTER_TX_CAPABILITIES tx_caps;
    NET_ADAPTER_TX_CAPABILITIES_INIT(&tx_caps, 1);
    NET_ADAPTER_RX_CAPABILITIES rx_caps;
    NET_ADAPTER_RX_CAPABILITIES_INIT_SYSTEM_MANAGED(&rx_caps, SNET_MAX_FRAME, 1);
    NetAdapterSetDataPathCapabilities(adapter, &tx_caps, &rx_caps);

    return NetAdapterStart(adapter);
}

/* ============================================================================
 * KMDF Device Cleanup & AddDevice & DriverEntry
 * ========================================================================== */
static VOID SnetDeviceCleanup(WDFOBJECT Obj)
{
    SNET_DEVICE_CTX *d = SnetGetDeviceCtx(Obj);
    InterlockedExchange(&d->Stopping, 1);
    SnetDetachModem(d);
    KeSetEvent(&d->StopEvent, IO_NO_INCREMENT, FALSE);

    if (d->WorkerThread) {
        LARGE_INTEGER tmo;
        tmo.QuadPart = -5000LL * 10000LL;
        KeWaitForSingleObject(d->WorkerThread, Executive, KernelMode, FALSE, &tmo);
        ObDereferenceObject(d->WorkerThread);
        d->WorkerThread = NULL;
    }

    while (InterlockedCompareExchange(&d->RxNotifyInFlight, 0, 0) > 0) {
        YieldProcessor();
    }

    KIRQL irql;
    MBBREQUEST pend = NULL;
    KeAcquireSpinLock(&d->RspLock, &irql);
    pend = d->PendingRxReq;
    d->PendingRxReq = NULL;
    KeReleaseSpinLock(&d->RspLock, irql);
    if (pend) MbbRequestCompleteWithInformation(pend, STATUS_CANCELLED, 0);
    if (d->RxRing) { ExFreePoolWithTag(d->RxRing, TAG_SNET); d->RxRing = NULL; }
    if (d->CmdQ)   { ExFreePoolWithTag(d->CmdQ, TAG_SNET); d->CmdQ = NULL; }
    if (d->RspQ)   { ExFreePoolWithTag(d->RspQ, TAG_SNET); d->RspQ = NULL; }
    if (d->LogBuf) { ExFreePoolWithTag(d->LogBuf, TAG_SNET); d->LogBuf = NULL; }
}

static NTSTATUS SnetDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    UNREFERENCED_PARAMETER(Driver);

    NTSTATUS st = NetDeviceInitConfig(DeviceInit);
    if (!NT_SUCCESS(st)) return st;
    st = MbbDeviceInitConfig(DeviceInit);
    if (!NT_SUCCESS(st)) return st;

    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, SNET_DEVICE_CTX);
    attr.EvtCleanupCallback = SnetDeviceCleanup;

    WDFDEVICE dev = NULL;
    st = WdfDeviceCreate(&DeviceInit, &attr, &dev);
    if (!NT_SUCCESS(st)) return st;

    SNET_DEVICE_CTX *d = SnetGetDeviceCtx(dev);
    memset(d, 0, sizeof(*d));
    d->WdfDevice = dev;
    d->MbimExtVer = 0x0200u;
    d->LastRadioOn = 1u;
    d->LastRssi = 99u;
    KeInitializeSpinLock(&d->BridgeLock);
    KeInitializeSpinLock(&d->RxLock);
    KeInitializeSpinLock(&d->CmdLock);
    KeInitializeSpinLock(&d->RspLock);
    KeInitializeSpinLock(&d->LogLock);
    KeInitializeEvent(&d->WorkEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&d->StopEvent, NotificationEvent, FALSE);

    d->RxRing = (SNET_RX_PKT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, SNET_RX_RING_CAP * sizeof(SNET_RX_PKT), TAG_SNET);
    d->CmdQ   = (SNET_MBIM_SLOT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, SNET_CMD_Q_CAP * sizeof(SNET_MBIM_SLOT), TAG_SNET);
    d->RspQ   = (SNET_MBIM_SLOT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, SNET_RSP_Q_CAP * sizeof(SNET_MBIM_SLOT), TAG_SNET);
    d->LogBuf = (CHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, SNET_LOG_CAP, TAG_SNET);
    if (!d->RxRing || !d->CmdQ || !d->RspQ || !d->LogBuf) return STATUS_INSUFFICIENT_RESOURCES;
    d->LogBuf[0] = '\0';

    MBB_DEVICE_CONFIG mbb_cfg;
    MBB_DEVICE_CONFIG_INIT(&mbb_cfg, SnetSendMbimFragment, SnetReceiveMbimFragment, SnetSendDssData, SnetCreateAdapter);
    st = MbbDeviceInitialize(dev, &mbb_cfg);
    if (!NT_SUCCESS(st)) return st;

    MBB_DEVICE_MBIM_PARAMETERS mp;
    MBB_DEVICE_MBIM_PARAMETERS_INIT(&mp, MbbMbimVersion1Dot0Errata, 4096u, MbbMbimExtendedVersion2Dot0);
    MbbDeviceSetMbimParameters(dev, &mp);

    SnetAttachModem(d);

    HANDLE th = NULL;
    st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, SnetWorkerRoutine, d);
    if (!NT_SUCCESS(st)) return st;
    ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&d->WorkerThread, NULL);
    ZwClose(th);

    SnetLogStr(d, "=== SocratesNet MBBCx 1.0 + NetAdapterCx 2.4 + MBIMEx 2.0 v3.0.2.0 START ===\r\n");
    SnetLogFlush(d);
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, SnetDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}

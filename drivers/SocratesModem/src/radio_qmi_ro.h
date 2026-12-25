/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SOCRATES_RADIO_QMI_RO_H
#define SOCRATES_RADIO_QMI_RO_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/*
 * Freestanding C11 read-only QMI request builder and response TLV parser for
 * DMS (2), NAS (3), and UIM (11) over QRTR v1.
 *
 * Strictly read-only GET queries only (no NV writes, no SIM writes, no RF mode
 * changes, no IMEI/IMSI/ICCID retrieval).
 */

#define RADIO_QMI_SVC_DMS               2u
#define RADIO_QMI_SVC_NAS               3u
#define RADIO_QMI_SVC_UIM               11u

#define RADIO_QMI_CTL_REQ               0x00u
#define RADIO_QMI_CTL_RESP              0x02u

/* DMS read-only GET message IDs */
#define RADIO_DMS_GET_MFR               0x0021u
#define RADIO_DMS_GET_MODEL             0x0022u
#define RADIO_DMS_GET_REV_ID            0x0023u
#define RADIO_DMS_GET_OP_MODE           0x002Du

/* UIM read-only GET message IDs */
#define RADIO_UIM_GET_CARD_STATUS       0x002Fu
#define RADIO_UIM_GET_SLOTS_STATUS      0x0047u

/* NAS read-only GET message IDs */
#define RADIO_NAS_GET_SERVING_SYSTEM    0x0024u
#define RADIO_NAS_GET_SIGNAL_INFO       0x004Fu

typedef struct {
    uint8_t  ctl_flags;
    uint16_t txn_id;
    uint16_t msg_id;
    uint16_t tlv_len;
    uint16_t qmi_result; /* 0 = SUCCESS, 1 = FAILURE */
    uint16_t qmi_error;  /* 0 = QMI_ERR_NONE */
    int      has_result;
} radio_qmi_header;

typedef struct {
    uint8_t card_state;  /* 0=ABSENT, 1=PRESENT, 2=ERROR */
    uint8_t error_code;
    uint8_t num_apps;
    uint8_t first_app_type;  /* 1=SIM, 2=USIM, 3=RUIM, 4=CSIM, 5=ISIM */
    uint8_t first_app_state; /* 1=DETECTED, 2=PIN1_REQ, 7=READY */
} radio_uim_slot_info;

typedef struct {
    uint8_t num_slots;
    radio_uim_slot_info slots[4];
} radio_uim_card_status;

typedef struct {
    uint8_t  num_slots;
    uint32_t slot_present_mask; /* bit0=slot1 present, bit1=slot2 present */
    uint32_t slot_carrier_mask; /* bit0=slot1 populated, bit1=slot2 populated */
    char     slot_carrier[2][16]; /* Zero-PII ASCII: CMCC/CUCC/CTCC/CBN/ABSENT/UNKNOWN */
} radio_uim_slots_carriers;

typedef struct {
    uint8_t  reg_state;      /* 0=NOT_REG, 1=REG, 2=SEARCHING, 3=DENIED, 4=UNKNOWN */
    uint8_t  cs_attach;
    uint8_t  ps_attach;
    uint8_t  selected_net;
    uint8_t  num_radio_ifs;
    uint8_t  radio_ifs[8];   /* 4=GSM, 5=UMTS, 8=LTE, 12=5G_NR */
    int      has_plmn;
    uint16_t mcc;
    uint16_t mnc;
    char     plmn_desc[48];
} radio_nas_serving_sys;

typedef struct {
    int     has_lte;
    int8_t  lte_rssi;
    int8_t  lte_rsrq;
    int16_t lte_rsrp;
    int16_t lte_snr_tenth_db;
    int     has_nr5g;
    int16_t nr5g_rsrp;
    int16_t nr5g_snr_tenth_db;
    int16_t nr5g_rsrq;
    int     has_gsm;
    int8_t  gsm_rssi;
    int     has_wcdma;
    int8_t  wcdma_rssi;
} radio_nas_signal_info;

static inline uint16_t radio_qmi_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline void radio_qmi_put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

/* Build a 7-byte empty-body QMI GET request. */
static inline size_t radio_qmi_build_get_req(uint16_t txn_id, uint16_t msg_id,
                                             uint8_t *out, size_t cap)
{
    if (!out || cap < 7u || txn_id == 0u) return 0u;
    out[0] = RADIO_QMI_CTL_REQ;
    radio_qmi_put16(out + 1u, txn_id);
    radio_qmi_put16(out + 3u, msg_id);
    radio_qmi_put16(out + 5u, 0u);
    return 7u;
}

/* Find a TLV by type inside a QMI response buffer (starting at byte 7). */
static inline const uint8_t *radio_qmi_find_tlv(const uint8_t *msg, size_t len,
                                                uint8_t want_type, uint16_t *out_len)
{
    if (!msg || len < 7u) return (const uint8_t *)0;
    uint16_t tlen = radio_qmi_le16(msg + 5u);
    if ((size_t)tlen > len - 7u) return (const uint8_t *)0;
    size_t pos = 7u, end = 7u + (size_t)tlen;
    while (pos + 3u <= end) {
        uint8_t t = msg[pos];
        uint16_t sz = radio_qmi_le16(msg + pos + 1u);
        pos += 3u;
        if ((size_t)sz > end - pos) return (const uint8_t *)0;
        if (t == want_type) {
            if (out_len) *out_len = sz;
            return msg + pos;
        }
        pos += (size_t)sz;
    }
    return (const uint8_t *)0;
}

/* Parse QMI response header and mandatory Result Code TLV (0x02). */
static inline int radio_qmi_parse_header(const uint8_t *msg, size_t len, radio_qmi_header *hdr)
{
    if (!msg || !hdr || len < 7u) return 0;
    memset(hdr, 0, sizeof(*hdr));
    hdr->ctl_flags = msg[0];
    hdr->txn_id = radio_qmi_le16(msg + 1u);
    hdr->msg_id = radio_qmi_le16(msg + 3u);
    hdr->tlv_len = radio_qmi_le16(msg + 5u);
    if ((size_t)hdr->tlv_len > len - 7u) return 0;
    uint16_t rlen = 0u;
    const uint8_t *rtlv = radio_qmi_find_tlv(msg, len, 0x02u, &rlen);
    if (rtlv && rlen == 4u) {
        hdr->has_result = 1;
        hdr->qmi_result = radio_qmi_le16(rtlv + 0u);
        hdr->qmi_error = radio_qmi_le16(rtlv + 2u);
    }
    return 1;
}

/* Extract sanitized printable ASCII string from a TLV (e.g. DMS MFR/MODEL/REV). */
static inline int radio_qmi_parse_ascii_tlv(const uint8_t *msg, size_t len,
                                            uint8_t tlv_type, char *out, size_t cap)
{
    if (!out || cap < 2u) return 0;
    out[0] = '\0';
    uint16_t slen = 0u;
    const uint8_t *p = radio_qmi_find_tlv(msg, len, tlv_type, &slen);
    if (!p || slen == 0u) return 0;
    size_t n = (size_t)slen;
    if (n >= cap) n = cap - 1u;
    size_t w = 0u;
    for (size_t i = 0u; i < n; ++i) {
        uint8_t c = p[i];
        if (c == 0u) break;
        out[w++] = (c >= 32u && c < 127u) ? (char)c : '?';
    }
    out[w] = '\0';
    return 1;
}

/* Parse DMS_GET_OPERATING_MODE (0x002D) TLV 0x01 (u8). */
static inline int radio_qmi_parse_op_mode(const uint8_t *msg, size_t len, uint8_t *out_mode)
{
    if (!out_mode) return 0;
    uint16_t slen = 0u;
    const uint8_t *p = radio_qmi_find_tlv(msg, len, 0x01u, &slen);
    if (!p || slen < 1u) return 0;
    *out_mode = p[0];
    return 1;
}

/* Parse UIM_GET_CARD_STATUS (0x002F) TLV 0x10 safely with strict bounds checks. */
static inline int radio_qmi_parse_uim_card_status(const uint8_t *msg, size_t len,
                                                  radio_uim_card_status *out)
{
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    uint16_t slen = 0u;
    const uint8_t *p = radio_qmi_find_tlv(msg, len, 0x10u, &slen);
    if (!p || slen < 9u) return 0;
    uint8_t nslots = p[8];
    size_t pos = 9u;
    out->num_slots = nslots;
    for (uint8_t s = 0u; s < nslots; ++s) {
        if (pos + 6u > (size_t)slen) return 0;
        uint8_t card_state = p[pos + 0u];
        uint8_t err_code   = p[pos + 4u];
        uint8_t num_apps   = p[pos + 5u];
        pos += 6u;
        uint8_t f_type = 0u, f_state = 0u;
        for (uint8_t a = 0u; a < num_apps; ++a) {
            if (pos + 7u > (size_t)slen) return 0;
            uint8_t atype = p[pos + 0u];
            uint8_t astate = p[pos + 1u];
            uint8_t aid_len = p[pos + 6u];
            pos += 7u;
            if (pos + (size_t)aid_len + 7u > (size_t)slen) return 0;
            /* Skip AID + upin_repl(1) + pin1_state(1) + pin1_ret(1) + puk1_ret(1)
             * + pin2_state(1) + pin2_ret(1) + puk2_ret(1) = aid_len + 7 bytes */
            pos += (size_t)aid_len + 7u;
            if (a == 0u) {
                f_type = atype;
                f_state = astate;
            }
        }
        if (s < 4u) {
            out->slots[s].card_state = card_state;
            out->slots[s].error_code = err_code;
            out->slots[s].num_apps = num_apps;
            out->slots[s].first_app_type = f_type;
            out->slots[s].first_app_state = f_state;
        }
    }
    return 1;
}

/* Parse NAS_GET_SERVING_SYSTEM (0x0024) TLV 0x01 and optional TLV 0x12 (Current PLMN). */
static inline int radio_qmi_parse_nas_serving(const uint8_t *msg, size_t len,
                                              radio_nas_serving_sys *out)
{
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    uint16_t slen = 0u;
    const uint8_t *p = radio_qmi_find_tlv(msg, len, 0x01u, &slen);
    if (!p || slen < 5u) return 0;
    out->reg_state = p[0];
    out->cs_attach = p[1];
    out->ps_attach = p[2];
    out->selected_net = p[3];
    uint8_t nifs = p[4];
    if ((size_t)5u + (size_t)nifs > (size_t)slen) return 0;
    out->num_radio_ifs = (nifs <= 8u) ? nifs : 8u;
    for (uint8_t i = 0u; i < out->num_radio_ifs; ++i) out->radio_ifs[i] = p[5u + i];

    uint16_t plen = 0u;
    const uint8_t *plmn = radio_qmi_find_tlv(msg, len, 0x12u, &plen);
    if (plmn && plen >= 5u) {
        out->has_plmn = 1;
        out->mcc = radio_qmi_le16(plmn + 0u);
        out->mnc = radio_qmi_le16(plmn + 2u);
        uint8_t dlen = plmn[4];
        if ((size_t)5u + (size_t)dlen <= (size_t)plen) {
            size_t n = dlen;
            if (n >= sizeof(out->plmn_desc)) n = sizeof(out->plmn_desc) - 1u;
            size_t w = 0u;
            for (size_t i = 0u; i < n; ++i) {
                uint8_t c = plmn[5u + i];
                if (c == 0u) break;
                out->plmn_desc[w++] = (c >= 32u && c < 127u) ? (char)c : '?';
            }
            out->plmn_desc[w] = '\0';
        }
    }
    return 1;
}

/* Parse NAS_GET_SIGNAL_INFO (0x004F) optional TLVs (0x12 GSM, 0x13 WCDMA, 0x14 LTE, 0x17 NR5G). */
static inline int radio_qmi_parse_nas_signal(const uint8_t *msg, size_t len,
                                             radio_nas_signal_info *out)
{
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    uint16_t slen = 0u;
    const uint8_t *p = (const uint8_t *)0;

    p = radio_qmi_find_tlv(msg, len, 0x14u, &slen); /* LTE: i8 rssi, i8 rsrq, i16 rsrp, i16 snr */
    if (p && slen >= 6u) {
        out->has_lte = 1;
        out->lte_rssi = (int8_t)p[0];
        out->lte_rsrq = (int8_t)p[1];
        out->lte_rsrp = (int16_t)radio_qmi_le16(p + 2u);
        out->lte_snr_tenth_db = (int16_t)radio_qmi_le16(p + 4u);
    }
    p = radio_qmi_find_tlv(msg, len, 0x17u, &slen); /* NR5G: i16 rsrp, i16 snr, optional i16 rsrq */
    if (p && slen >= 4u) {
        out->has_nr5g = 1;
        out->nr5g_rsrp = (int16_t)radio_qmi_le16(p + 0u);
        out->nr5g_snr_tenth_db = (int16_t)radio_qmi_le16(p + 2u);
        if (slen >= 6u) out->nr5g_rsrq = (int16_t)radio_qmi_le16(p + 4u);
    }
    p = radio_qmi_find_tlv(msg, len, 0x12u, &slen); /* GSM: i8 rssi */
    if (p && slen >= 1u) {
        out->has_gsm = 1;
        out->gsm_rssi = (int8_t)p[0];
    }
    p = radio_qmi_find_tlv(msg, len, 0x13u, &slen); /* WCDMA: i8 rssi */
    if (p && slen >= 1u) {
        out->has_wcdma = 1;
        out->wcdma_rssi = (int8_t)p[0];
    }
    return (out->has_lte || out->has_nr5g || out->has_gsm || out->has_wcdma) ? 1 : 0;
}

static inline uint32_t radio_qmi_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void radio_qmi_copy_carrier(char dst[16], const char *src)
{
    size_t i = 0u;
    for (; i < 15u && src[i] != '\0'; ++i) dst[i] = src[i];
    for (; i < 16u; ++i) dst[i] = '\0';
}

/*
 * Map ONLY the first 3 swapped-nibble BCD bytes (6-digit ITU-T E.118 IIN) of an
 * ICCID to a fixed sanitized ASCII carrier token. Never reads past byte 2 and
 * never copies or logs raw ICCID digits (Zero-PII).
 */
static inline const char *radio_qmi_map_iin3_bcd(const uint8_t b[3])
{
    uint8_t d[6];
    for (uint32_t i = 0u; i < 3u; ++i) {
        d[2u * i + 0u] = (uint8_t)(b[i] & 0x0Fu);
        d[2u * i + 1u] = (uint8_t)((b[i] >> 4) & 0x0Fu);
    }
    for (uint32_t i = 0u; i < 6u; ++i) {
        if (d[i] > 9u) return "UNKNOWN";
    }
    uint32_t iin = (uint32_t)d[0] * 100000u + (uint32_t)d[1] * 10000u +
                   (uint32_t)d[2] * 1000u   + (uint32_t)d[3] * 100u +
                   (uint32_t)d[4] * 10u     + (uint32_t)d[5];
    switch (iin) {
    case 898600u: case 898602u: case 898604u: case 898607u: case 898608u:
        return "CMCC";
    case 898601u: case 898606u: case 898609u:
        return "CUCC";
    case 898603u: case 898605u: case 898611u:
        return "CTCC";
    case 898615u:
        return "CBN";
    default:
        return "UNKNOWN";
    }
}

/*
 * Parse UIM_GET_SLOTS_STATUS (0x0047) TLV 0x10 (Physical Slot Status) into
 * sanitized per-slot carrier codes without retaining any ICCID bytes.
 */
static inline int radio_qmi_parse_uim_slots_carriers(const uint8_t *msg, size_t len,
                                                     radio_uim_slots_carriers *out)
{
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    uint16_t slen = 0u;
    const uint8_t *p = radio_qmi_find_tlv(msg, len, 0x10u, &slen);
    if (!p || slen < 1u) return 0;

    uint8_t nslots = p[0];
    size_t pos = 1u;
    out->num_slots = nslots;
    for (uint8_t s = 0u; s < nslots; ++s) {
        if (pos + 10u > (size_t)slen) return 0;
        uint32_t card_st = radio_qmi_le32(p + pos + 0u); /* 0=UNK, 1=ABSENT, 2=PRESENT */
        uint32_t slot_st = radio_qmi_le32(p + pos + 4u); /* 0=INACTIVE, 1=ACTIVE */
        uint8_t  log_sl  = p[pos + 8u];                  /* 1-based logical slot when active */
        uint8_t  ic_len  = p[pos + 9u];
        pos += 10u;
        if (pos + (size_t)ic_len > (size_t)slen) return 0;

        uint32_t idx = (slot_st == 1u && (log_sl == 1u || log_sl == 2u))
                           ? (uint32_t)(log_sl - 1u)
                           : (uint32_t)s;
        if (idx < 2u) {
            out->slot_carrier_mask |= (1u << idx);
            if (card_st == 1u) {
                radio_qmi_copy_carrier(out->slot_carrier[idx], "ABSENT");
            } else if (card_st == 2u) {
                out->slot_present_mask |= (1u << idx);
                if (ic_len >= 3u) {
                    radio_qmi_copy_carrier(out->slot_carrier[idx], radio_qmi_map_iin3_bcd(p + pos));
                } else {
                    radio_qmi_copy_carrier(out->slot_carrier[idx], "UNKNOWN");
                }
            } else {
                radio_qmi_copy_carrier(out->slot_carrier[idx], "UNKNOWN");
            }
        }
        pos += (size_t)ic_len;
    }
    return (out->slot_carrier_mask != 0u) ? 1 : 0;
}

#endif /* SOCRATES_RADIO_QMI_RO_H */

/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * socrates_mbim.h - USB-IF MBIM 1.0 + Microsoft MBIMEx 2.0 wire-protocol
 * encoder/decoder for MbbCx 1.0 SocratesNet.sys (Redmi K60 Pro SM8550 5G).
 */
#ifndef SOCRATES_MBIM_H
#define SOCRATES_MBIM_H

#include <stdint.h>
#include <string.h>

/* MBIM Message Types */
#define MBIM_OPEN_MSG               0x00000001u
#define MBIM_CLOSE_MSG              0x00000002u
#define MBIM_COMMAND_MSG            0x00000003u
#define MBIM_HOST_ERROR_MSG         0x00000004u

#define MBIM_OPEN_DONE              0x80000001u
#define MBIM_CLOSE_DONE             0x80000002u
#define MBIM_COMMAND_DONE           0x80000003u
#define MBIM_FUNCTION_ERROR_MSG     0x80000004u
#define MBIM_INDICATE_STATUS_MSG    0x80000007u

/* MBIM Status Codes */
#define MBIM_STATUS_SUCCESS                 0u
#define MBIM_STATUS_BUSY                    1u
#define MBIM_STATUS_FAILURE                 2u
#define MBIM_STATUS_SIM_NOT_INSERTED        3u
#define MBIM_STATUS_NO_DEVICE_SUPPORT       9u
#define MBIM_STATUS_NOT_INITIALIZED         14u
#define MBIM_STATUS_RADIO_POWER_OFF         20u
#define MBIM_STATUS_INVALID_PARAMETERS      21u
#define MBIM_STATUS_OPERATION_NOT_ALLOWED   25u

/* MBIM Command Types */
#define MBIM_CMD_QUERY              0u
#define MBIM_CMD_SET                1u

/* UUID_BASIC_CONNECT CIDs */
#define MBIM_CID_DEVICE_CAPS                1u
#define MBIM_CID_SUBSCRIBER_READY_STATUS    2u
#define MBIM_CID_RADIO_STATE                3u
#define MBIM_CID_PIN                        4u
#define MBIM_CID_PIN_LIST                   5u
#define MBIM_CID_HOME_PROVIDER              6u
#define MBIM_CID_PREFERRED_PROVIDERS        7u
#define MBIM_CID_VISIBLE_PROVIDERS          8u
#define MBIM_CID_REGISTER_STATE             9u
#define MBIM_CID_PACKET_SERVICE             10u
#define MBIM_CID_SIGNAL_STATE               11u
#define MBIM_CID_CONNECT                    12u
#define MBIM_CID_PROVISIONED_CONTEXTS       13u
#define MBIM_CID_SERVICE_ACTIVATION         14u
#define MBIM_CID_IP_CONFIGURATION           15u
#define MBIM_CID_DEVICE_SERVICES            16u
#define MBIM_CID_DEVICE_SERVICE_SUBSCRIBE   19u
#define MBIM_CID_PACKET_STATISTICS          20u
#define MBIM_CID_NETWORK_IDLE_HINT          21u
#define MBIM_CID_EMERGENCY_MODE             22u
#define MBIM_CID_IP_PACKET_FILTERS          23u
#define MBIM_CID_MULTICARRIER_PROVIDERS     24u

/* UUID_BASIC_CONNECT_EXT (Microsoft MBIMEx) CIDs */
#define MBIM_CID_MS_PROVISIONED_CONTEXT_V2  1u
#define MBIM_CID_MS_NETWORK_BLACKLIST       2u
#define MBIM_CID_MS_LTE_ATTACH_CONFIG       3u
#define MBIM_CID_MS_LTE_ATTACH_STATUS       4u
#define MBIM_CID_MS_SYS_CAPS                5u
#define MBIM_CID_MS_DEVICE_CAPS_V2          6u
#define MBIM_CID_MS_DEVICE_SLOT_MAPPINGS    7u
#define MBIM_CID_MS_SLOT_INFO_STATUS        8u
#define MBIM_CID_MS_PCO                     9u
#define MBIM_CID_MS_DEVICE_RESET            10u
#define MBIM_CID_MS_VERSION                 15u

/* MBIM Data Classes (matching MBIM 1.0 + MBIMEx 2.0 5G) */
#define MBIM_DC_NONE                0x00000000u
#define MBIM_DC_GPRS                0x00000001u
#define MBIM_DC_EDGE                0x00000002u
#define MBIM_DC_UMTS                0x00000004u
#define MBIM_DC_HSDPA               0x00000008u
#define MBIM_DC_HSUPA               0x00000010u
#define MBIM_DC_LTE                 0x00000020u
#define MBIM_DC_5G_NSA              0x00000040u /* WWAN_DATA_CLASS_5G (triggers Win11 5G icon!) */
#define MBIM_DC_5G_SA               0x00000080u

/* Standard MBIM UUIDs (raw 16-byte big-endian per USB-IF MBIM 1.0 Table 10-1) */
static const uint8_t kUuidBasicConnect[16] = {
    0xA2, 0x89, 0xCC, 0x33, 0xBC, 0xBB, 0x8B, 0x4F,
    0xB6, 0xB0, 0x13, 0x3E, 0xC2, 0xAA, 0xE6, 0xDF
};
static const uint8_t kUuidBasicConnectExt[16] = {
    0x3D, 0x01, 0xDC, 0xC5, 0xFE, 0xF5, 0x4D, 0x05,
    0x0D, 0x3A, 0xBE, 0xF7, 0x05, 0x8E, 0x9A, 0xAF
};
static const uint8_t kUuidContextInternet[16] = {
    0x7E, 0x5E, 0x2A, 0x7E, 0x4E, 0x6F, 0x72, 0x72,
    0x73, 0x6B, 0x65, 0x6E, 0x7E, 0x5E, 0x2A, 0x7E
};

static inline uint16_t mbim_rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static inline uint32_t mbim_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void mbim_wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void mbim_wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static inline void mbim_wr64(uint8_t *p, uint64_t v) {
    mbim_wr32(p, (uint32_t)(v & 0xFFFFFFFFULL));
    mbim_wr32(p + 4, (uint32_t)(v >> 32));
}
static inline uint32_t mbim_align4(uint32_t v) { return (v + 3u) & ~3u; }

/* Append UTF-16LE string (without NUL, per MBIM spec) into DataBuffer, returning byte length. */
static inline uint32_t mbim_append_wstr(uint8_t *base, uint32_t *cursor, const uint16_t *wstr, uint32_t max_buf, uint32_t *out_off)
{
    uint32_t n = 0;
    while (wstr && wstr[n]) n++;
    uint32_t bytes = n * 2u;
    if (bytes == 0u || *cursor + bytes > max_buf) {
        *out_off = 0u;
        return 0u;
    }
    *out_off = *cursor;
    memcpy(base + *cursor, wstr, bytes);
    *cursor = mbim_align4(*cursor + bytes);
    return bytes;
}

static inline uint32_t mbim_append_ascii_as_utf16(uint8_t *base, uint32_t *cursor, const char *s, uint32_t max_buf, uint32_t *out_off)
{
    uint32_t n = 0;
    while (s && s[n]) n++;
    uint32_t bytes = n * 2u;
    if (bytes == 0u || *cursor + bytes > max_buf) {
        *out_off = 0u;
        return 0u;
    }
    *out_off = *cursor;
    for (uint32_t i = 0; i < n; ++i) {
        base[*cursor + i * 2u] = (uint8_t)s[i];
        base[*cursor + i * 2u + 1u] = 0u;
    }
    *cursor = mbim_align4(*cursor + bytes);
    return bytes;
}

/* Wrap an InformationBuffer into MBIM_COMMAND_DONE (48B header + info). */
static inline uint32_t mbim_wrap_cmd_done(
    uint8_t *out, uint32_t max_out, uint32_t txn_id,
    const uint8_t uuid[16], uint32_t cid, uint32_t status,
    const uint8_t *info, uint32_t info_len)
{
    if (48u + info_len > max_out) info_len = 0u;
    uint32_t total = 48u + info_len;
    mbim_wr32(out + 0,  MBIM_COMMAND_DONE);
    mbim_wr32(out + 4,  total);
    mbim_wr32(out + 8,  txn_id);
    mbim_wr32(out + 12, 1u); /* TotalFragments */
    mbim_wr32(out + 16, 0u); /* CurrentFragment */
    memcpy(out + 20, uuid, 16u);
    mbim_wr32(out + 36, cid);
    mbim_wr32(out + 40, status);
    mbim_wr32(out + 44, info_len);
    if (info_len > 0u && info) memcpy(out + 48, info, info_len);
    return total;
}

/* Wrap an InformationBuffer into MBIM_INDICATE_STATUS_MSG (44B header + info). */
static inline uint32_t mbim_wrap_indicate(
    uint8_t *out, uint32_t max_out,
    const uint8_t uuid[16], uint32_t cid,
    const uint8_t *info, uint32_t info_len)
{
    if (44u + info_len > max_out) return 0u;
    uint32_t total = 44u + info_len;
    mbim_wr32(out + 0,  MBIM_INDICATE_STATUS_MSG);
    mbim_wr32(out + 4,  total);
    mbim_wr32(out + 8,  0u); /* TransactionId = 0 for unsolicited */
    mbim_wr32(out + 12, 1u);
    mbim_wr32(out + 16, 0u);
    memcpy(out + 20, uuid, 16u);
    mbim_wr32(out + 36, cid);
    mbim_wr32(out + 40, info_len);
    if (info_len > 0u && info) memcpy(out + 44, info, info_len);
    return total;
}

#endif /* SOCRATES_MBIM_H */

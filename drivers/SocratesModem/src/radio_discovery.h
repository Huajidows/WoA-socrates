/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SOCRATES_RADIO_DISCOVERY_H
#define SOCRATES_RADIO_DISCOVERY_H

#include <stddef.h>
#include <stdint.h>

#define RADIO_QRTR_VERSION       1U
#define RADIO_QRTR_BYE           3U
#define RADIO_QRTR_NEW_SERVER    4U
#define RADIO_QRTR_DEL_SERVER    5U
#define RADIO_QRTR_HEADER_SIZE   32U
#define RADIO_QRTR_CONTROL_SIZE  20U

#define RADIO_QMI_SERVICE_DMS    0x02U
#define RADIO_QMI_SERVICE_NAS    0x03U
#define RADIO_QMI_SERVICE_UIM    0x0BU

#define RADIO_DISCOVERY_MAX_SERVERS 32U

typedef struct radio_server {
    uint32_t service;
    uint32_t instance;
    uint32_t node;
    uint32_t port;
} radio_server;

typedef struct radio_discovery {
    radio_server servers[RADIO_DISCOVERY_MAX_SERVERS];
    uint32_t count;
    uint32_t accepted;
    uint32_t malformed;
    uint32_t overflow;
} radio_discovery;

enum radio_discovery_result {
    RADIO_DISCOVERY_IGNORED = 0,
    RADIO_DISCOVERY_UPDATED = 1,
    RADIO_DISCOVERY_MALFORMED = -1
};

static inline uint32_t radio_discovery_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void radio_discovery_init(radio_discovery *state)
{
    uint32_t i;
    if (!state) return;
    state->count = 0U;
    state->accepted = 0U;
    state->malformed = 0U;
    state->overflow = 0U;
    for (i = 0U; i < RADIO_DISCOVERY_MAX_SERVERS; ++i)
        state->servers[i] = (radio_server){0U, 0U, 0U, 0U};
}

static inline int radio_discovery_find(const radio_discovery *state,
                                       uint32_t service,
                                       radio_server *server)
{
    uint32_t i;
    if (!state) return 0;
    for (i = 0U; i < state->count; ++i) {
        if (state->servers[i].service != service) continue;
        if (server) *server = state->servers[i];
        return 1;
    }
    return 0;
}

static inline int radio_discovery_service_available(const radio_discovery *state,
                                                    uint32_t service)
{
    return radio_discovery_find(state, service, (radio_server *)0);
}

static inline int radio_discovery_core_ready(const radio_discovery *state)
{
    return radio_discovery_service_available(state, RADIO_QMI_SERVICE_DMS) &&
           radio_discovery_service_available(state, RADIO_QMI_SERVICE_NAS) &&
           radio_discovery_service_available(state, RADIO_QMI_SERVICE_UIM);
}

static inline void radio_discovery_remove_at(radio_discovery *state, uint32_t at)
{
    state->count--;
    if (at != state->count) state->servers[at] = state->servers[state->count];
    state->servers[state->count] = (radio_server){0U, 0U, 0U, 0U};
}

/*
 * Passively consumes complete QRTR v1 packets. It never generates traffic.
 * Server identity follows QRTR control semantics: a DEL_SERVER matches the
 * announced node/port endpoint. A BYE removes every endpoint on its source node.
 */
static inline int radio_discovery_receive(radio_discovery *state,
                                          const uint8_t *packet,
                                          size_t length)
{
    uint32_t type, payload_size, source_node, command, service, instance, node, port, i;
    int changed = 0;

    if (!state || !packet || length < RADIO_QRTR_HEADER_SIZE ||
        radio_discovery_le32(packet) != RADIO_QRTR_VERSION) {
        if (state) state->malformed++;
        return RADIO_DISCOVERY_MALFORMED;
    }
    type = radio_discovery_le32(packet + 4U);
    source_node = radio_discovery_le32(packet + 8U);
    payload_size = radio_discovery_le32(packet + 20U);
    if ((size_t)payload_size > length - RADIO_QRTR_HEADER_SIZE) {
        state->malformed++;
        return RADIO_DISCOVERY_MALFORMED;
    }

    if (type == RADIO_QRTR_BYE) {
        if (payload_size < 4U ||
            radio_discovery_le32(packet + RADIO_QRTR_HEADER_SIZE) != RADIO_QRTR_BYE) {
            state->malformed++;
            return RADIO_DISCOVERY_MALFORMED;
        }
        for (i = 0U; i < state->count;) {
            if (state->servers[i].node == source_node) {
                radio_discovery_remove_at(state, i);
                changed = 1;
            } else {
                ++i;
            }
        }
        if (changed) state->accepted++;
        return changed ? RADIO_DISCOVERY_UPDATED : RADIO_DISCOVERY_IGNORED;
    }
    if (type != RADIO_QRTR_NEW_SERVER && type != RADIO_QRTR_DEL_SERVER)
        return RADIO_DISCOVERY_IGNORED;
    if (payload_size < RADIO_QRTR_CONTROL_SIZE) {
        state->malformed++;
        return RADIO_DISCOVERY_MALFORMED;
    }

    packet += RADIO_QRTR_HEADER_SIZE;
    command = radio_discovery_le32(packet);
    if (command != type) {
        state->malformed++;
        return RADIO_DISCOVERY_MALFORMED;
    }
    service = radio_discovery_le32(packet + 4U);
    instance = radio_discovery_le32(packet + 8U);
    node = radio_discovery_le32(packet + 12U);
    port = radio_discovery_le32(packet + 16U);
    if ((service | instance | node | port) == 0U)
        return RADIO_DISCOVERY_IGNORED; /* end marker in a server listing */
    if (node == 0U || port == 0U) {
        state->malformed++;
        return RADIO_DISCOVERY_MALFORMED;
    }

    for (i = 0U; i < state->count; ++i) {
        if (state->servers[i].node != node || state->servers[i].port != port) continue;
        if (type == RADIO_QRTR_DEL_SERVER) {
            radio_discovery_remove_at(state, i);
        } else {
            state->servers[i] = (radio_server){service, instance, node, port};
        }
        state->accepted++;
        return RADIO_DISCOVERY_UPDATED;
    }
    if (type == RADIO_QRTR_DEL_SERVER) return RADIO_DISCOVERY_IGNORED;
    if (state->count == RADIO_DISCOVERY_MAX_SERVERS) {
        state->overflow++;
        return RADIO_DISCOVERY_IGNORED;
    }
    state->servers[state->count++] = (radio_server){service, instance, node, port};
    state->accepted++;
    return RADIO_DISCOVERY_UPDATED;
}

#endif

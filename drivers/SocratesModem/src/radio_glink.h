#ifndef SOCRATES_RADIO_GLINK_H
#define SOCRATES_RADIO_GLINK_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define RADIO_GLINK_OPEN          2u
#define RADIO_GLINK_CLOSE         3u
#define RADIO_GLINK_OPEN_ACK      4u
#define RADIO_GLINK_TX_DATA       9u
#define RADIO_GLINK_TX_DATA_CONT 12u

enum radio_glink_result {
    RADIO_GLINK_IGNORED = 0,
    RADIO_GLINK_CONTROL = 1,
    RADIO_GLINK_FRAGMENT = 2,
    RADIO_GLINK_PACKET = 3,
    RADIO_GLINK_MALFORMED = -1,
    RADIO_GLINK_WRONG_CHANNEL = -2
};

typedef struct radio_glink_rx {
    uint8_t *storage;
    uint32_t capacity;
    uint32_t packet_bytes;
    uint32_t expected_left;
    uint32_t local_intent;
    uint32_t active_intent;
    uint16_t local_channel;
    uint16_t remote_channel;
    uint8_t open;
    uint8_t assembling;
} radio_glink_rx;

typedef struct radio_glink_event {
    uint16_t command;
    uint16_t channel;
    uint32_t intent;
    const uint8_t *packet;
    uint32_t packet_bytes;
} radio_glink_event;

static inline uint16_t radio_glink_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t radio_glink_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void radio_glink_reset_packet(radio_glink_rx *rx)
{
    rx->packet_bytes = 0;
    rx->expected_left = 0;
    rx->active_intent = 0;
    rx->assembling = 0;
}

static inline int radio_glink_init(radio_glink_rx *rx, uint16_t local_channel,
                                   uint32_t local_intent, uint8_t *storage,
                                   uint32_t capacity)
{
    if (!rx || !local_channel || !local_intent || !storage || !capacity)
        return 0;
    memset(rx, 0, sizeof(*rx));
    rx->storage = storage;
    rx->capacity = capacity;
    rx->local_channel = local_channel;
    rx->local_intent = local_intent;
    return 1;
}

static inline int radio_glink_zero_padding(const uint8_t *frame, size_t logical,
                                           size_t length)
{
    if (length == logical) return 1;
    if (logical > SIZE_MAX - 7u) return 0;
    if (length != ((logical + 7u) & ~(size_t)7u)) return 0;
    while (logical < length)
        if (frame[logical++] != 0) return 0;
    return 1;
}

/*
 * Consume one complete native GLINK command from an already bounded FIFO copy.
 * A completed packet points at rx->storage and remains valid until the next
 * accepted TX_DATA command. No allocation, MMIO, acknowledgement or FIFO work
 * occurs here.
 */
static inline int radio_glink_receive(radio_glink_rx *rx, const uint8_t *frame,
                                      size_t length, radio_glink_event *event)
{
    static const uint8_t ipcrtr[] = {'I','P','C','R','T','R',0};
    uint16_t command, channel;
    uint32_t parameter;

    if (!rx || !frame || !event || length < 8u) return RADIO_GLINK_MALFORMED;
    memset(event, 0, sizeof(*event));
    command = radio_glink_le16(frame);
    channel = radio_glink_le16(frame + 2);
    parameter = radio_glink_le32(frame + 4);
    event->command = command;
    event->channel = channel;

    if (command == RADIO_GLINK_OPEN) {
        uint32_t name_bytes = parameter & 0xffffu;
        if ((parameter & 0xffff0000u) || !channel || name_bytes != sizeof(ipcrtr) ||
            length < 8u + name_bytes ||
            !radio_glink_zero_padding(frame, 8u + name_bytes, length))
            return RADIO_GLINK_MALFORMED;
        if (memcmp(frame + 8, ipcrtr, sizeof(ipcrtr)) != 0)
            return RADIO_GLINK_IGNORED;
        if (rx->open && rx->remote_channel != channel)
            return RADIO_GLINK_WRONG_CHANNEL;
        rx->remote_channel = channel;
        rx->open = 1;
        radio_glink_reset_packet(rx);
        return RADIO_GLINK_CONTROL;
    }

    if (command == RADIO_GLINK_OPEN_ACK) {
        if (length != 8u || channel != rx->local_channel || parameter)
            return channel == rx->local_channel ? RADIO_GLINK_MALFORMED
                                                : RADIO_GLINK_WRONG_CHANNEL;
        return RADIO_GLINK_CONTROL;
    }

    if (command == RADIO_GLINK_CLOSE) {
        if (length != 8u || parameter)
            return RADIO_GLINK_MALFORMED;
        if (!rx->open || channel != rx->remote_channel)
            return RADIO_GLINK_WRONG_CHANNEL;
        rx->open = 0;
        rx->remote_channel = 0;
        radio_glink_reset_packet(rx);
        return RADIO_GLINK_CONTROL;
    }

    if (command != RADIO_GLINK_TX_DATA &&
        command != RADIO_GLINK_TX_DATA_CONT)
        return RADIO_GLINK_IGNORED;

    if (length < 16u) {
        radio_glink_reset_packet(rx);
        return RADIO_GLINK_MALFORMED;
    }
    if (!rx->open || channel != rx->remote_channel)
        return RADIO_GLINK_WRONG_CHANNEL;

    {
        uint32_t intent = parameter;
        uint32_t chunk = radio_glink_le32(frame + 8);
        uint32_t left = radio_glink_le32(frame + 12);
        uint64_t total = (uint64_t)chunk + (uint64_t)left;
        if (intent != rx->local_intent || !chunk || total > rx->capacity ||
            (uint64_t)chunk + 16u > SIZE_MAX ||
            length < 16u + (size_t)chunk ||
            !radio_glink_zero_padding(frame, 16u + (size_t)chunk, length)) {
            radio_glink_reset_packet(rx);
            return intent == rx->local_intent ? RADIO_GLINK_MALFORMED
                                        : RADIO_GLINK_WRONG_CHANNEL;
        }
        if (command == RADIO_GLINK_TX_DATA) {
            if (rx->assembling) {
                radio_glink_reset_packet(rx);
                return RADIO_GLINK_MALFORMED;
            }
            rx->packet_bytes = 0;
            rx->expected_left = (uint32_t)total;
            rx->active_intent = intent;
            rx->assembling = 1;
        } else if (!rx->assembling || rx->active_intent != intent ||
                   rx->expected_left != total) {
            radio_glink_reset_packet(rx);
            return RADIO_GLINK_MALFORMED;
        }
        if (chunk > rx->capacity - rx->packet_bytes ||
            rx->expected_left != total) {
            radio_glink_reset_packet(rx);
            return RADIO_GLINK_MALFORMED;
        }
        memcpy(rx->storage + rx->packet_bytes, frame + 16, chunk);
        rx->packet_bytes += chunk;
        rx->expected_left = left;
        event->intent = intent;
        if (left) return RADIO_GLINK_FRAGMENT;
        rx->assembling = 0;
        event->packet = rx->storage;
        event->packet_bytes = rx->packet_bytes;
        return RADIO_GLINK_PACKET;
    }
}

#endif

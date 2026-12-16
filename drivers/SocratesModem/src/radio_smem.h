#ifndef SOCRATES_RADIO_SMEM_H
#define SOCRATES_RADIO_SMEM_H
#include <stddef.h>
#include <stdint.h>

#define RADIO_SMEM_TAIL_BYTES 4096u
#define RADIO_SMEM_APPS 0u
#define RADIO_SMEM_MPSS 1u
#define RADIO_SMEM_ADSP 2u

enum radio_smem_result {
    RADIO_SMEM_INVALID = -1,
    RADIO_SMEM_NOT_FOUND = 0,
    RADIO_SMEM_FOUND = 1
};

typedef struct {
    uint32_t offset;
    uint32_t size;
    uint32_t cacheline;
    uint32_t entry;
    uint16_t host0;
    uint16_t host1;
} radio_smem_partition;

static inline uint16_t radio_smem_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t radio_smem_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Parse the SMEM v12 $TOC stored in the final 4 KiB of the SMEM region.
 * The caller supplies the tail bytes separately, so this function never reads
 * partition payloads. Validate the selected pair against every occupied
 * range. Unrelated hosts can use different cache policies. */
static inline int radio_smem_inspect(const uint8_t *tail, size_t tail_bytes,
                                             uint32_t smem_bytes, uint16_t host_a,
                                             uint16_t host_b,
                                             radio_smem_partition *out, uint32_t *reason)
{
    const uint32_t header = 32u, entry_bytes = 48u;
    const uint32_t max_entries = (RADIO_SMEM_TAIL_BYTES - header) / entry_bytes;
    uint32_t found = UINT32_MAX;
    radio_smem_partition candidate = {0};

    *reason=1;
    if (!tail || !out || tail_bytes != RADIO_SMEM_TAIL_BYTES ||
        smem_bytes <= RADIO_SMEM_TAIL_BYTES || host_a == host_b ||
        tail[0] != '$' || tail[1] != 'T' || tail[2] != 'O' || tail[3] != 'C')
        return RADIO_SMEM_INVALID;

    const uint32_t count = radio_smem_le32(tail + 8u);
    *reason=2;
    if (!count || count > max_entries) return RADIO_SMEM_INVALID;
    const uint32_t table_offset = smem_bytes - RADIO_SMEM_TAIL_BYTES;

    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *entry = tail + header + i * entry_bytes;
        const uint32_t offset = radio_smem_le32(entry);
        const uint32_t size = radio_smem_le32(entry + 4u);
        const uint16_t h0 = radio_smem_le16(entry + 12u);
        const uint16_t h1 = radio_smem_le16(entry + 14u);
        const uint32_t cacheline = radio_smem_le32(entry + 16u);

        if (!offset || !size) continue; /* unused or partially initialized slot */
        if (!((h0 == host_a && h1 == host_b) || (h0 == host_b && h1 == host_a)))
            continue;
        *reason=3;
        if (size < 64u || offset >= table_offset ||
            size > table_offset - offset) return RADIO_SMEM_INVALID;
        *reason=4;
        if (cacheline < 16u ||
            cacheline > 1024u || (cacheline & (cacheline - 1u)))
            return RADIO_SMEM_INVALID;

        *reason=5;
        for (uint32_t j = 0; j < count; ++j) {
            if (i == j) continue;
            const uint8_t *prior = tail + header + j * entry_bytes;
            const uint32_t prior_offset = radio_smem_le32(prior);
            const uint32_t prior_size = radio_smem_le32(prior + 4u);
            if (!prior_offset || !prior_size) continue;
            if (offset < (uint64_t)prior_offset + prior_size && prior_offset < offset + size)
                return RADIO_SMEM_INVALID;
        }

        *reason=6;
        if (found != UINT32_MAX) return RADIO_SMEM_INVALID;
        found = i;
        candidate.offset = offset;
        candidate.size = size;
        candidate.cacheline = cacheline;
        candidate.entry = i;
        candidate.host0 = h0;
        candidate.host1 = h1;
    }
    *reason=0;
    if (found == UINT32_MAX) return RADIO_SMEM_NOT_FOUND;
    *out = candidate;
    return RADIO_SMEM_FOUND;
}

static inline int radio_smem_find_partition(const uint8_t *tail,size_t bytes,uint32_t size,
    uint16_t a,uint16_t b,radio_smem_partition *out)
{
    uint32_t reason;
    return radio_smem_inspect(tail,bytes,size,a,b,out,&reason);
}

#endif

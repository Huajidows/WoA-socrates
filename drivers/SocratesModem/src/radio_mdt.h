#ifndef SOCRATES_RADIO_MDT_H
#define SOCRATES_RADIO_MDT_H
#include <stdint.h>
#include <stddef.h>

/* ELF32 split firmware. All addresses are relative offsets in the result.
 * No mappings, PAS calls, or file I/O. Discard the result on failure. */
#define RADIO_MAX_PH 64u
typedef struct {
    uint32_t index, offset, file_bytes, mem_bytes;
} RadioSegment;
typedef struct {
    uint32_t count, extent, relocatable, hash_index, hash_bytes, header_bytes;
    RadioSegment segments[RADIO_MAX_PH];
} RadioPlan;

static inline uint32_t radio_le32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}

static inline int radio_plan(const uint8_t *mdt, size_t len, uint32_t base,
                             uint32_t capacity, RadioPlan *out)
{
    if (!out || !mdt || len < 52 || !capacity || (uint64_t)base+capacity > (1ULL<<32))
        return 0;
    if (radio_le32(mdt)!=0x464c457f || mdt[4]!=1 || mdt[5]!=1 || mdt[6]!=1 ||
        radio_le32(mdt+28)!=52 || radio_le32(mdt+40)!=0x00200034)
        return 0;
    const uint32_t n = radio_le32(mdt+44) & 0xffff;
    if (n < 3 || n > RADIO_MAX_PH || 52 + n*32 > len) return 0;
    out->header_bytes = 52 + n*32;
    out->count = out->extent = out->relocatable = out->hash_index = 0;
    uint32_t low = UINT32_MAX;
    for (uint32_t i=0; i<n; ++i) {
        const uint8_t *p = mdt + 52 + 32*i;
        const uint32_t type=radio_le32(p), flags=radio_le32(p+24), kind=(flags>>24)&7;
        const uint32_t pa=radio_le32(p+12), fs=radio_le32(p+16), ms=radio_le32(p+20);
        if (!i) {
            if (type || kind!=7 || fs!=out->header_bytes) return 0;
        } else if (kind==2) {
            if (type || out->hash_index || !fs || fs!=len-out->header_bytes) return 0;
            out->hash_index=i;
            out->hash_bytes=fs;
        } else {
            if (type!=1 || !ms || fs>ms || (uint64_t)pa+ms>(1ULL<<32)) return 0;
            const uint32_t reloc=(flags>>27)&1;
            if (out->count && reloc!=out->relocatable) return 0;
            out->relocatable=reloc;
            if (pa<low) low=pa;
            RadioSegment *s=&out->segments[out->count++];
            s->index=i;
            s->offset=pa;
            s->file_bytes=fs;
            s->mem_bytes=ms;
        }
    }
    if (!out->count || !out->hash_index) return 0;
    const uint32_t origin=out->relocatable ? low : base;
    for (uint32_t i=0; i<out->count; ++i) {
        RadioSegment *s=&out->segments[i];
        if (s->offset<origin) return 0;
        s->offset-=origin;
        if (s->offset>=capacity || s->mem_bytes>capacity-s->offset) return 0;
        const uint32_t end=s->offset+s->mem_bytes;
        for (uint32_t j=0; j<i; ++j) {
            const RadioSegment *prev=&out->segments[j];
            if (s->offset < prev->offset+prev->mem_bytes && prev->offset<end) return 0;
        }
        if (end>out->extent) out->extent=end;
    }
    return 1;
}
#endif

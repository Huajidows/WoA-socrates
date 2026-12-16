#ifndef SOCRATES_RADIO_NV_H
#define SOCRATES_RADIO_NV_H
#include <stdint.h>
#include <string.h>

#define RADIO_NV_SECTOR 512u
#define RADIO_NV_BANK (8u*1024u*1024u)
#define RADIO_NV_BYTES (3u*RADIO_NV_BANK + 1024u*1024u)
#define RADIO_NV_WINDOW 0x280000u
#define RADIO_NV_MAX_IO 255u
enum radio_nv_id { RADIO_FS1, RADIO_FS2, RADIO_FSG, RADIO_FSC, RADIO_NV_COUNT };

/* The entire backing store is private volatile state. Allocate outside the stack.
 * Serialize requests and decode descriptors into private memory first. */
typedef struct {
    uint8_t bytes[RADIO_NV_BYTES];
    uint8_t shared[RADIO_NV_WINDOW];
} radio_nv;

/* Caller owns both buffers. A synthetic test may provide only a few sectors. */
typedef struct {
    uint8_t *bytes, *shared;
    uint32_t capacity;
} radio_store;

static inline radio_store radio_snapshot(radio_nv *nv)
{
    radio_store view={nv->bytes,nv->shared,RADIO_NV_BYTES};
    return view;
}

typedef struct {
    uint32_t sector, address, sectors;
} radio_nv_iovec;

/* The wire address is an integer in a caller-selected test window, never a pointer. */
static inline int radio_store_transfer(radio_store *nv, unsigned id, uint32_t base,
                                    uint32_t window, unsigned write,
                                    const radio_nv_iovec *vec, uint32_t count)
{
    if (!nv || !nv->bytes || !nv->shared || id >= RADIO_NV_COUNT || !vec || !count || count > RADIO_NV_MAX_IO ||
        write > 1 || !base || !window || window > RADIO_NV_WINDOW ||
        (uint64_t)base + window > (1ULL<<32)) return 0;
    const uint32_t limit = (id == RADIO_FSC ? 1024u*1024u : RADIO_NV_BANK) / RADIO_NV_SECTOR;
    for (uint32_t i=0; i<count; ++i) {
        const radio_nv_iovec *v=&vec[i];
        if (!v->sectors || v->sector >= limit || v->sectors > limit-v->sector ||
            id*RADIO_NV_BANK+(v->sector+v->sectors)*RADIO_NV_SECTOR>nv->capacity ||
            v->address < base || v->address-base >= window ||
            v->sectors > (window-(v->address-base))/RADIO_NV_SECTOR) return 0;
    }
    for (uint32_t i=0; i<count; ++i) {
        const radio_nv_iovec *v=&vec[i];
        uint8_t *storage=nv->bytes + id*RADIO_NV_BANK + v->sector*RADIO_NV_SECTOR;
        uint8_t *ram=nv->shared + (v->address-base);
        size_t bytes=v->sectors*RADIO_NV_SECTOR;
        if (write) memcpy(storage,ram,bytes);
        else memcpy(ram,storage,bytes);
    }
    return 1;
}

static inline int radio_nv_transfer(radio_nv *nv,unsigned id,uint32_t base,uint32_t window,
                                    unsigned write,const radio_nv_iovec *vec,uint32_t count)
{
    if (!nv) return 0;
    radio_store view=radio_snapshot(nv);
    return radio_store_transfer(&view,id,base,window,write,vec,count);
}
#endif

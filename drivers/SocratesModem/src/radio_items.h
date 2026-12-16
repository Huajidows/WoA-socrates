#ifndef SOCRATES_RADIO_ITEMS_H
#define SOCRATES_RADIO_ITEMS_H
#include <stdint.h>

#define MODEM_SMEM_OFFSET 0xeb000u
#define MODEM_SMEM_BYTES  0x7c000u
#define ADSP_SMEM_OFFSET  0x19f000u
#define ADSP_SMEM_BYTES   0x60000u

/* Aligned reads of the v12 partition and allocation headers only.
 * The first output word is the header count, then the five useful sizes. */
static inline int radio_item_record(uint32_t *out,uint32_t key,uint32_t bytes,uint32_t pad,
                                    uint32_t peer,uint32_t offset)
{
    static const uint16_t ids[][5]={{478,479,480,435,428},{478,479,480,443,429}};
    if ((key & 0xffffu)!=0xa5a5u || !bytes || pad>=bytes || out[0]>=512) return 0;
    for (unsigned i=0;i<5;i++) {
        if ((key>>16)!=ids[peer-1][i]) continue;
        if (out[i+1]) return 0;
        out[i+1]=bytes-pad;
        if (!i) out[6]=offset;
        if (i>=3) out[i+4]=offset;
    }
    ++out[0];
    return 1;
}

static inline unsigned radio_items_once(const volatile uint32_t *p,uint32_t size,
                                       uint32_t line,uint32_t peer,uint32_t out[9])
{
    if (!p || size<32 || size%4 || line<16 || line>1024 || (line&(line-1))) return 3;
    uint32_t hosts=p[1];
    if ((peer!=1 && peer!=2) || p[0]!=0x54525024u ||
        (hosts!=(peer<<16) && hosts!=peer) || p[2]!=size) return 3;
    uint32_t low=p[3],high=p[4];
    if (low<32 || low>high || high>size || (low|high)%4) return 3;
    for (uint32_t pos=32;pos<low;) {
        if (low-pos<16) return 4;
        const volatile uint32_t *h=p+pos/4;
        uint32_t key=h[0],bytes=h[1],padding=h[2],before=padding>>16;
        if (before>low-pos-16 || bytes>low-pos-16-before ||
            !radio_item_record(out,key,bytes,padding&0xffffu,peer,pos+16+before)) return 4;
        pos+=16+before+bytes;
        if (pos%4) return 4;
    }
    for (uint32_t pos=size;pos>high;) {
        if (pos-high<line) return 4;
        pos-=line;
        const volatile uint32_t *h=p+pos/4;
        uint32_t key=h[0],bytes=h[1],padding=h[2];
        if (bytes>pos-high || bytes%4 ||
            !radio_item_record(out,key,bytes,padding&0xffffu,peer,pos-bytes))
            return 4;
        pos-=bytes;
    }
    return low==p[3] && high==p[4] ? 0 : 5;
}

static inline unsigned radio_scan_peer(const volatile uint32_t *p,uint32_t size,
                                       uint32_t line,uint32_t peer,uint32_t output[6],uint32_t offsets[3])
{
    uint32_t a[9]={0},b[9]={0};
    unsigned rc=radio_items_once(p,size,line,peer,a);
    if (rc) return rc;
    if (radio_items_once(p,size,line,peer,b)) return 5;
    for (unsigned i=0;i<9;i++) if (a[i]!=b[i]) return 5;
    for (unsigned i=0;i<6;i++) output[i]=a[i];
    if (offsets) for (unsigned i=0;i<3;i++) offsets[i]=a[6+i];
    return 0;
}

static inline unsigned radio_scan(const volatile uint32_t *p,uint32_t size,
                                  uint32_t line,uint32_t output[6],uint32_t *offset)
{
    uint32_t offsets[3];
    unsigned rc=radio_scan_peer(p,size,line,1,output,offsets);
    if (!rc) *offset=offsets[0];
    return rc;
}

static inline unsigned radio_items(const volatile uint32_t *p,uint32_t size,
                                   uint32_t line,uint32_t output[6])
{
    uint32_t offset;
    return radio_scan(p,size,line,output,&offset);
}

/* Only the four control words in item 478. Never dereference either FIFO. */
static inline unsigned radio_indices(const volatile uint32_t *p,uint32_t size,
                                     const uint32_t items[6],uint32_t offset,uint32_t out[4])
{
    if (!items[1]) return 1;
    if (!p || size!=MODEM_SMEM_BYTES || items[1]!=32 || offset<48 ||
        offset%4 || offset>size-32) return 2;
    const volatile uint32_t *desc=p+offset/4;
    uint32_t sample[4];
    for (unsigned i=0;i<4;i++) sample[i]=desc[i];
    for (unsigned i=0;i<4;i++) if (sample[i]!=desc[i]) return 3;
    for (unsigned i=0;i<4;i++) {
        uint32_t limit=items[2+i/2];
        if (sample[i]%8 || (limit ? sample[i]>=limit : sample[i]!=0)) return 4;
    }
    for (unsigned i=0;i<4;i++) out[i]=sample[i];
    return 0;
}
#endif

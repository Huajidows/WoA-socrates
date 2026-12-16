#ifndef SOCRATES_RADIO_SMP2P_H
#define SOCRATES_RADIO_SMP2P_H
#include "radio_items.h"

/* One header and up to 16 entries, each five little-endian words.
 * Only inspect the state word of the exact kernel entry. */
static inline unsigned radio_kernel_entry(const volatile uint32_t *data,
                                          uint32_t peer,unsigned outbound,uint32_t *bits)
{
    static const char names[2][16]={"slave-kernel","master-kernel"};
    uint32_t counts=data[3],valid=counts>>16;
    if (data[0]!=0x504d5324u || (data[1]&255)!=1 ||
        data[2]!=(outbound ? peer<<16 : peer) ||
        (counts&65535)!=16 || valid>16) return 3;
    unsigned found=0;
    for (unsigned i=0;i<valid;i++) {
        const volatile uint32_t *entry=data+5+5*i;
        unsigned j=0;
        for (;j<16;j++) {
            unsigned c=(entry[j/4]>>(8*(j%4)))&255;
            if (c!=(unsigned)names[outbound][j]) break;
            if (!c) {
                if (found) return 6;
                found=1;
                *bits=entry[4] & (outbound ? 1u : 0x8fu);
                break;
            }
        }
    }
    if (counts!=data[3]) return 4;
    return found ? 0 : 5;
}

static inline void radio_handshakes(const volatile uint32_t *page,uint32_t size,uint32_t peer,
                                    const uint32_t sizes[6],const uint32_t offsets[3],
                                    uint32_t out[4])
{
    for (unsigned d=0;d<2;d++) {
        uint32_t off=offsets[1+d],a=0,b=0;
        out[2*d+1]=0;
        out[2*d]=1;
        if (!sizes[4+d]) continue;
        out[2*d]=2;
        if (!page || (peer!=1 && peer!=2) ||
            size!=(peer==1 ? MODEM_SMEM_BYTES : ADSP_SMEM_BYTES) ||
            sizes[4+d]!=340 || off<48 || off%4 || off>size-340) continue;
        unsigned first=radio_kernel_entry(page+off/4,peer,d,&a);
        unsigned second=radio_kernel_entry(page+off/4,peer,d,&b);
        out[2*d]=(first!=second || a!=b) ? 4 : first;
        if (!out[2*d]) out[2*d+1]=a;
    }
}
#endif

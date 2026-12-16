#ifndef SOCRATES_RADIO_PROBE_H
#define SOCRATES_RADIO_PROBE_H
#include <stdint.h>

typedef struct {
    uint64_t base, length;
} radio_range;

static const radio_range radio_targets[]={
    {0x8a800000u,0x10800000u}, /* MPSS */
    {0x9b000000u,0x80000u},    /* MPSS DTB */
    {0x9b080000u,0x10000u},    /* IPA firmware */
    {0x9b090000u,0xa000u},     /* IPA GSI */
    {0xd4d00000u,0x3300000u},  /* MPSS DSM */
    {0xfdd00000u,0x280000u}    /* Android sample only */
};

static inline int radio_check_ranges(const radio_range *ranges,const radio_range *targets,
                                      unsigned total,uint32_t result[8])
{
    uint32_t count=0,mask=0;
    if (!ranges || !result || !targets || total<4 || total>32) return 0;
    for (;count<4096;count++) {
        radio_range r=ranges[count];
        if (!r.length && !r.base) break;
        if (!r.length || r.length>UINT64_MAX-r.base) return 0;
        for (unsigned i=0;i<total;i++) {
            radio_range t=targets[i];
            if (r.base<t.base+t.length && t.base<r.base+r.length) mask|=1u<<i;
        }
    }
    if (!count || count==4096) return 0;
    result[2]=count;
    result[3]=mask;
    for (unsigned i=0;i<4;i++) result[4+i]=(uint32_t)targets[i].base;
    return 1;
}

static inline int radio_probe(const radio_range *ranges,uint32_t result[8])
{
    if (!radio_check_ranges(ranges,radio_targets,6,result)) return 0;
    result[0]=1;
    return 1;
}

static inline int radio_probe_v2(const radio_range *ranges,uint32_t result[8])
{
    static const radio_range ipc[]={
        {0x81d00000,0x200000}, /* SMEM */
        {0x00408000,0x1000},   /* IPCC */
        {0x04080000,0x10000},  /* remoteproc MSS */
        {0x9b2e0000,0x20000},  /* SPU modem shared */
        {0xccd00000,0x280000}, /* UEFI RMTFS descriptor */
        {0xfdd00000,0x280000}  /* Android observation */
    };
    if (!radio_check_ranges(ranges,ipc,6,result)) return 0;
    result[0]=2;
    result[1]=6;
    return 1;
}
#endif

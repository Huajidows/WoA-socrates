#ifndef SOCRATES_RADIO_SELFTEST_H
#define SOCRATES_RADIO_SELFTEST_H
#include "radio_link.h"

typedef struct {
    radio_link link;
    radio_nv nv;
} radio_fixture;

typedef struct {
    radio_link link;
    uint8_t sectors[2*RADIO_NV_SECTOR];
} radio_replay;

/* Synthetic peer and wire addresses only. Each bit requires the previous steps. */
static inline unsigned radio_replay_steps(radio_link *link,radio_store *nv)
{
    radio_output out;
    uint8_t p[72]={0};
    if (!radio_link_init(link,1,3,123,0x40000000u)) return 0;
    radio_frame(p,RADIO_HELLO,3,RADIO_CTRL,1,RADIO_CTRL,20);
    radio_put32(p+32,RADIO_HELLO);
    if (radio_link_dispatch(link,nv,p,52,&out)!=2 || out.sizes[1]!=52 ||
        rmt_u32(out.frames[1]+36)!=RADIO_RMTFS_SERVICE) return 0;
    static const uint8_t open_req[25]={0,1,0,1,0,18,0,1,15,0,
        '/','b','o','o','t','/','m','o','d','e','m','_','f','s','1'};
    radio_frame(p,RADIO_DATA,3,456,1,123,sizeof(open_req));
    memcpy(p+32,open_req,sizeof(open_req));
    if (radio_link_dispatch(link,nv,p,60,&out)!=1 || out.sizes[0]!=56 ||
        rmt_u32(out.frames[0]+49)!=1 || rmt_u32(out.frames[0]+28)!=456) return 1;
    static const uint8_t alloc[]={0,2,0,4,0,14,0,1,4,0,1,0,0,0,2,4,0,0,2,0,0};
    radio_frame(p,RADIO_DATA,3,456,1,123,sizeof(alloc));
    memcpy(p+32,alloc,sizeof(alloc));
    radio_put32(p+32+17,RADIO_NV_WINDOW);
    if (radio_link_dispatch(link,nv,p,56,&out)!=1 || out.sizes[0]!=60 ||
        rmt_u32(out.frames[0]+49)!=link->fs.base || rmt_u32(out.frames[0]+53)) return 3;
    static const uint8_t rw[]={0,3,0,3,0,31,0,1,4,0,1,0,0,0,2,1,0,1,
        3,13,0,1,1,0,0,0,0,0,0,0x40,1,0,0,0,4,1,0,0};
    radio_frame(p,RADIO_DATA,3,456,1,123,sizeof(rw));
    radio_put32(p+16,1);
    memcpy(p+32,rw,sizeof(rw));
    uint32_t offset=RADIO_NV_WINDOW-RADIO_NV_SECTOR;
    uint8_t *tail=nv->shared+offset;
    radio_put32(p+32+26,link->fs.base+offset);
    for (unsigned i=0;i<RADIO_NV_SECTOR;i++) tail[i]=(uint8_t)(i+0x67);
    if (radio_link_dispatch(link,nv,p,sizeof(p),&out)!=2 || rmt_u16(out.frames[0]+42) ||
        rmt_u32(out.frames[1]+32)!=RADIO_RESUME ||
        memcmp(nv->bytes+RADIO_NV_SECTOR,tail,RADIO_NV_SECTOR)) return 7;
    memset(tail,0,RADIO_NV_SECTOR);
    p[49]=0;
    p[33]=4;
    if (radio_link_dispatch(link,nv,p,sizeof(p),&out)!=2 || rmt_u16(out.frames[0]+42) ||
        rmt_u16(out.frames[0]+33)!=4) return 15;
    for (unsigned i=0;i<RADIO_NV_SECTOR;i++) if (tail[i]!=(uint8_t)(i+0x67)) return 15;
    p[49]=1;
    p[33]=5;
    radio_put32(p+32+26,link->fs.base+offset+1);
    memset(tail,0,RADIO_NV_SECTOR);
    if (radio_link_dispatch(link,nv,p,sizeof(p),&out)!=2 || rmt_u16(out.frames[0]+42)!=1)
        return 31;
    for (unsigned i=0;i<RADIO_NV_SECTOR;i++)
        if (nv->bytes[RADIO_NV_SECTOR+i]!=(uint8_t)(i+0x67)) return 31;
    static const uint8_t close_req[]={0,6,0,2,0,7,0,1,4,0,1,0,0,0};
    radio_frame(p,RADIO_DATA,3,456,1,123,sizeof(close_req));
    memcpy(p+32,close_req,sizeof(close_req));
    if (radio_link_dispatch(link,nv,p,48,&out)!=1 || rmt_u16(out.frames[0]+42) ||
        link->fs.handles[0] || link->fs.windows[0]) return 63;
    radio_frame(p,RADIO_DATA,3,456,1,123,sizeof(alloc));
    memcpy(p+32,alloc,sizeof(alloc));
    p[33]=7;
    if (radio_link_dispatch(link,nv,p,56,&out)!=1 || rmt_u16(out.frames[0]+42)!=1)
        return 127;
    return 255;
}

static inline int radio_selftest(radio_fixture *f)
{
    radio_output out;
    uint8_t p[36]={0};
    radio_link *link=&f->link;
    radio_nv *nv=&f->nv;
    radio_store view=radio_snapshot(nv);
    if (radio_replay_steps(link,&view)!=255) return 0;
    radio_frame(p,RADIO_QRTR_BYE,3,RADIO_CTRL,1,RADIO_CTRL,4);
    radio_put32(p+32,RADIO_QRTR_BYE);
    return radio_link_receive(link,nv,p,36,&out)==0 && !link->fs.peer &&
           !nv->bytes[512] && !nv->shared[0];
}
#endif

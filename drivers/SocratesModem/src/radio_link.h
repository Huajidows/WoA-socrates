#ifndef SOCRATES_RADIO_LINK_H
#define SOCRATES_RADIO_LINK_H
#include "radio_discovery.h"
#include "radio_rmtfs.h"

#define RADIO_CTRL 0xfffffffeu
#define RADIO_DATA 1u
#define RADIO_HELLO 2u
#define RADIO_RESUME 7u
#define RADIO_LOOKUP 10u

/* Single serialized QRTR v1 link. No physical addressing or transmit callback.
 * A transport consumes the returned frames in order before another request. */
typedef struct {
    radio_discovery discovery;
    radio_rmtfs fs;
    uint32_t local, port, client;
    int connected;
} radio_link;

typedef struct {
    uint8_t frames[2][60];
    uint32_t sizes[2];
} radio_output;

static inline void radio_put32(uint8_t *p,uint32_t v)
{
    for (unsigned i=0;i<4;i++) p[i]=(uint8_t)(v>>(8*i));
}

static inline void radio_frame(uint8_t *p,uint32_t type,uint32_t from,uint32_t sport,
                               uint32_t to,uint32_t dport,uint32_t size)
{
    radio_put32(p,1);
    radio_put32(p+4,type);
    radio_put32(p+8,from);
    radio_put32(p+12,sport);
    radio_put32(p+16,0);
    radio_put32(p+20,size);
    radio_put32(p+24,to);
    radio_put32(p+28,dport);
}

static inline void radio_control(radio_link *link, radio_output *out, unsigned slot,
                                 uint32_t type, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    uint8_t *p=out->frames[slot];
    radio_frame(p,type,link->local,RADIO_CTRL,link->fs.peer,RADIO_CTRL,20);
    radio_put32(p+32,type);
    radio_put32(p+36,a);
    radio_put32(p+40,b);
    radio_put32(p+44,c);
    radio_put32(p+48,d);
    out->sizes[slot]=52;
}

static inline int radio_link_init(radio_link *link,uint32_t local,uint32_t peer,
                                   uint32_t port,uint32_t window)
{
    if (!link || !local || !peer || local==peer || local==UINT32_MAX || peer==UINT32_MAX ||
        !port || port>=RADIO_CTRL || !window || (uint64_t)window+RADIO_NV_WINDOW>(1ULL<<32))
        return 0;
    memset(link,0,sizeof(*link));
    link->local=local;
    link->port=port;
    link->fs.peer=peer;
    link->fs.base=window;
    return 1;
}

/* Return -1 for malformed/unroutable, otherwise the number of response frames.
 * BYE invalidates the entire session. Supply a fresh snapshot before re-init. */
static inline int radio_link_dispatch(radio_link *link,radio_store *nv,const uint8_t *p,
                                     size_t len,radio_output *out)
{
    if (!out) return -1;
    memset(out,0,sizeof(*out));
    if (!link || !nv || !nv->bytes || !nv->shared || !p || !link->fs.peer || len<32 || rmt_u32(p)!=1 ||
        rmt_u32(p+8)!=link->fs.peer) return -1;
    uint32_t type=rmt_u32(p+4), sport=rmt_u32(p+12), confirm=rmt_u32(p+16);
    uint32_t size=rmt_u32(p+20), dst=rmt_u32(p+24), port=rmt_u32(p+28);
    if (size>65542 || len!=32u+((size+3u)&~3u) || confirm>1) return -1;
    if (type==RADIO_DATA) {
        if (!link->connected || dst!=link->local || port!=link->port ||
            !sport || sport>=RADIO_CTRL || (link->client && sport!=link->client)) return -1;
        uint8_t *ans=out->frames[0];
        size_t n=radio_rmtfs_dispatch(&link->fs,nv,link->fs.peer,p+32,size,ans+32,28);
        if (!n) return -1;
        if (!rmt_u16(ans+42)) link->client=sport;
        radio_frame(ans,RADIO_DATA,link->local,link->port,link->fs.peer,sport,(uint32_t)n);
        out->sizes[0]=32+(((uint32_t)n+3u)&~3u);
        if (!confirm) return 1;
        radio_control(link,out,1,RADIO_RESUME,link->local,link->port,0,0);
        return 2;
    }
    if (sport!=RADIO_CTRL || port!=RADIO_CTRL || (dst!=link->local && dst!=UINT32_MAX) ||
        size<4 || rmt_u32(p+32)!=type) return -1;
    if (type==RADIO_QRTR_BYE) {
        memset(link,0,sizeof(*link));
        memset(nv->bytes,0,nv->capacity);
        memset(nv->shared,0,RADIO_NV_WINDOW);
        return 0;
    }
    if (type==RADIO_HELLO || type==RADIO_LOOKUP) {
        if (type==RADIO_LOOKUP && (!link->connected || size!=20 ||
            rmt_u32(p+36)!=RADIO_RMTFS_SERVICE)) return 0;
        unsigned slot=0;
        if (!link->connected) radio_control(link,out,slot++,RADIO_HELLO,0,0,0,0);
        link->connected=1;
        radio_control(link,out,slot,RADIO_QRTR_NEW_SERVER,RADIO_RMTFS_SERVICE,1,
                      link->local,link->port);
        return (int)slot+1;
    }
    if (!link->connected) return -1;
    if (type==RADIO_QRTR_NEW_SERVER || type==RADIO_QRTR_DEL_SERVER) {
        if (size!=20 || rmt_u32(p+44)!=link->fs.peer) return -1;
        return radio_discovery_receive(&link->discovery,p,len)<0 ? -1 : 0;
    }
    return 0;
}

static inline int radio_link_receive(radio_link *link,radio_nv *nv,const uint8_t *p,
                                     size_t len,radio_output *out)
{
    if (!nv) return -1;
    radio_store view=radio_snapshot(nv);
    return radio_link_dispatch(link,&view,p,len,out);
}
#endif

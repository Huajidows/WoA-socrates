#ifndef SOCRATES_RADIO_TRANSPORT_H
#define SOCRATES_RADIO_TRANSPORT_H
#include "radio_glink.h"
#include "radio_selftest.h"

/* A private FIFO snapshot. Head and tail are byte offsets, one slot stays empty. */
typedef struct {
    const uint8_t *bytes;
    uint32_t size,head,tail;
} radio_ring;

/* Return zero for incomplete, negative for invalid, positive for one frame.
 * This parser deliberately supports only the commands used by IPCRTR replay. */
static inline int radio_ring_next(radio_ring *q,uint8_t *dst,uint32_t capacity)
{
    if (!q || !dst || !q->bytes || q->size<24 || q->size>65536 ||
        ((q->size|q->head|q->tail)&7) || q->head>=q->size || q->tail>=q->size ||
        capacity<16) return -1;
    uint32_t avail=(q->size+q->head-q->tail)%q->size;
    if (!avail) return 0;
    memcpy(dst,q->bytes+q->tail,8);
    uint32_t cmd=radio_glink_le16(dst),header=8,extra=0;
    if (cmd==RADIO_GLINK_OPEN) {
        extra=radio_glink_le16(dst+4);
        if (extra!=7 || radio_glink_le16(dst+6)) return -1;
    } else if (cmd==RADIO_GLINK_TX_DATA || cmd==RADIO_GLINK_TX_DATA_CONT) {
        if (avail<16) return 0;
        header=16;
        memcpy(dst+8,q->bytes+(q->tail+8)%q->size,8);
        extra=radio_glink_le32(dst+8);
        if (!extra || extra>q->size) return -1;
    } else if (cmd!=RADIO_GLINK_CLOSE && cmd!=RADIO_GLINK_OPEN_ACK) return -1;
    uint32_t length=(header+extra+7)&~7u;
    if (length>capacity || length>=q->size) return -1;
    if (length>avail) return 0;
    uint32_t start=(q->tail+header)%q->size;
    uint32_t n=length-header;
    uint32_t first=n<q->size-start ? n : q->size-start;
    if (first) memcpy(dst+header,q->bytes+start,first);
    if (n>first) memcpy(dst+header+first,q->bytes,n-first);
    q->tail=(q->tail+length)%q->size;
    return (int)length;
}

typedef struct {
    radio_replay store;
    uint8_t fifo[16384],packet[2048],scratch[128];
} radio_transport_test;

static inline int radio_next_event(radio_ring *q,radio_glink_rx *rx,
                                   radio_transport_test *t,radio_glink_event *e)
{
    int n=radio_ring_next(q,t->scratch,sizeof(t->scratch));
    return n>0 ? radio_glink_receive(rx,t->scratch,(uint32_t)n,e) : RADIO_GLINK_MALFORMED;
}

/* Synthetic frames only. OPEN ends eight bytes before the FIFO boundary.
 * The next command's 16-byte header straddles the end of the buffer. */
static inline unsigned radio_transport_steps(radio_transport_test *t,radio_store *nv)
{
    radio_glink_rx rx;
    radio_glink_event event;
    radio_output out;
    radio_link *link=&t->store.link;
    uint8_t *b=t->fifo;
    uint32_t size=sizeof(t->fifo);
    radio_ring q={b,size,168,size-24};
    if (!radio_glink_init(&rx,7,2,t->packet,sizeof(t->packet)) ||
        !radio_link_init(link,1,3,123,0x40000000)) return 0;
    memset(b,0,168);
    memset(b+size-24,0,24);
    radio_put32(b+size-24,(11u<<16)|RADIO_GLINK_OPEN);
    radio_put32(b+size-20,7);
    memcpy(b+size-16,"IPCRTR",7);
    if (radio_next_event(&q,&rx,t,&event)!=RADIO_GLINK_CONTROL || !rx.open) return 0;
    radio_put32(b+size-8,(11u<<16)|RADIO_GLINK_TX_DATA);
    radio_put32(b+size-4,2);
    radio_put32(b,52);
    radio_frame(b+8,RADIO_HELLO,3,RADIO_CTRL,1,RADIO_CTRL,20);
    radio_put32(b+40,RADIO_HELLO);
    if (radio_next_event(&q,&rx,t,&event)!=RADIO_GLINK_PACKET || q.tail!=64 ||
        radio_link_dispatch(link,nv,event.packet,event.packet_bytes,&out)!=2 ||
        rmt_u32(out.frames[1]+36)!=RADIO_RMTFS_SERVICE) return 1;
    /* Fragment through the middle of the 32-byte QRTR header. */
    uint8_t request[60]={0};
    const uint8_t open[]={0,1,0,1,0,18,0,1,15,0};
    radio_frame(request,RADIO_DATA,3,456,1,123,25);
    memcpy(request+32,open,sizeof(open));
    memcpy(request+42,"/boot/modem_fs1",15);
    radio_put32(b+64,(11u<<16)|RADIO_GLINK_TX_DATA);
    radio_put32(b+68,2);
    radio_put32(b+72,24);
    radio_put32(b+76,36);
    memcpy(b+80,request,24);
    radio_put32(b+104,(11u<<16)|RADIO_GLINK_TX_DATA_CONT);
    radio_put32(b+108,2);
    radio_put32(b+112,36);
    memcpy(b+120,request+24,36);
    if (radio_next_event(&q,&rx,t,&event)!=RADIO_GLINK_FRAGMENT || event.packet ||
        radio_next_event(&q,&rx,t,&event)!=RADIO_GLINK_PACKET ||
        event.packet_bytes!=sizeof(request) || memcmp(request,event.packet,sizeof(request))) return 3;
    if (radio_link_dispatch(link,nv,event.packet,event.packet_bytes,&out)!=1 ||
        out.sizes[0]!=56 || rmt_u16(out.frames[0]+42) || rmt_u32(out.frames[0]+49)!=1)
        return 7;
    radio_put32(b+160,(11u<<16)|RADIO_GLINK_CLOSE);
    if (radio_next_event(&q,&rx,t,&event)!=RADIO_GLINK_CONTROL || rx.open ||
        rx.assembling || q.head!=q.tail) return 15;
    return 31;
}
#endif

#ifndef SOCRATES_RADIO_RMTFS_H
#define SOCRATES_RADIO_RMTFS_H
#include "radio_nv.h"

#define RADIO_RMTFS_SERVICE 14u
#define RADIO_RMTFS_RESPONSE_MAX 25u

/* Serialized, single-peer, offline QMI service. Base is a simulated bus address.
 * The caller supplies zero-initialized session state and a private snapshot. */
typedef struct {
    uint32_t peer, base, next_handle;
    uint32_t handles[RADIO_NV_COUNT], windows[RADIO_NV_COUNT];
    radio_nv_iovec io[RADIO_NV_MAX_IO];
} radio_rmtfs;

static inline uint32_t rmt_u16(const uint8_t *v)
{
    return v[0] | (uint32_t)v[1]<<8;
}

static inline uint32_t rmt_u32(const uint8_t *v)
{
    return rmt_u16(v) | (rmt_u16(v+2)<<16);
}

static inline int rmt_path(const uint8_t *path, size_t length)
{
    static const char paths[RADIO_NV_COUNT][sizeof("/boot/modem_fs1")]={
        "/boot/modem_fs1","/boot/modem_fs2","/boot/modem_fsg","/boot/modem_fsc"
    };
    if (length!=sizeof(paths[0])-1) return -1;
    for (int id=0;id<RADIO_NV_COUNT;++id)
        if (!memcmp(path,paths[id],length)) return id;
    return -1;
}

/* Accept one complete unpadded service-14 request. Return zero for an unusable
 * envelope. Replies preserve the transaction and message IDs. */
static inline size_t radio_rmtfs_dispatch(radio_rmtfs *s, radio_store *nv, uint32_t peer,
    const uint8_t *req, size_t len, uint8_t *reply, size_t cap)
{
    if (!s || !nv || !s->peer || peer!=s->peer || !s->base ||
        (uint64_t)s->base+RADIO_NV_WINDOW>(1ULL<<32) || !req || !reply ||
        cap<RADIO_RMTFS_RESPONSE_MAX || len<7 || req[0] || rmt_u16(req+5)!=len-7)
        return 0;
    const uint32_t msg=rmt_u16(req+3);
    const uint8_t *field[5]={0};
    uint32_t size[5]={0}, value=0, extra=0, handle=0;
    unsigned id=0;
    uint8_t error=2;
    for (size_t pos=7;pos<len;) {
        if (len-pos<3) goto respond;
        uint8_t type=req[pos];
        uint32_t bytes=rmt_u16(req+pos+1);
        pos+=3;
        if (!type || type>4 || field[type] || !bytes || bytes>len-pos) goto respond;
        field[type]=req+pos;
        size[type]=bytes;
        pos+=bytes;
    }
    if (!size[1] || (msg!=3 && (size[3] || size[4])) ||
        (msg!=3 && msg!=4 && size[2])) goto respond;
    if (msg==1) {
        int path=rmt_path(field[1],size[1]);
        if (path<0) goto respond;
        if (!s->handles[path]) {
            if (s->next_handle==UINT32_MAX) goto respond;
            s->handles[path]=++s->next_handle;
        }
        value=s->handles[path];
        extra=4;
    } else {
        if (size[1]!=4) goto respond;
        handle=rmt_u32(field[1]);
        for (id=0;id<RADIO_NV_COUNT && s->handles[id]!=handle;++id) {}
        if (!handle || id==RADIO_NV_COUNT) goto respond;
        switch (msg) {
        case 2:
            s->handles[id]=s->windows[id]=0;
            break;
        case 3: {
            if (size[2]!=1 || size[4]!=1 || field[4][0]>1 || !size[3]) goto respond;
            uint32_t count=field[3][0];
            if (!count || size[3]!=1+12*count) goto respond;
            for (uint32_t i=0;i<count;++i) {
                const uint8_t *v=field[3]+1+12*i;
                s->io[i]=(radio_nv_iovec){rmt_u32(v),rmt_u32(v+4),rmt_u32(v+8)};
            }
            if (!radio_store_transfer(nv,id,s->base,s->windows[id],field[2][0],s->io,count))
                goto respond;
            break;
        }
        case 4: {
            if (size[2]!=4) goto respond;
            uint32_t bytes=rmt_u32(field[2]);
            if (!bytes || bytes>RADIO_NV_WINDOW) goto respond;
            s->windows[id]=bytes;
            extra=8;
            value=s->base;
            break;
        }
        case 5:
            extra=1;
            break;
        default:
            goto respond;
        }
    }
    error=0;
respond:
    memset(reply,0,RADIO_RMTFS_RESPONSE_MAX);
    reply[0]=2;
    memcpy(reply+1,req+1,4);
    reply[5]=(uint8_t)(7+(extra ? 3+extra : 0));
    reply[7]=2;
    reply[8]=4;
    reply[10]=(error!=0);
    reply[12]=error;
    if (extra) {
        reply[14]=0x10;
        reply[15]=(uint8_t)extra;
        for (uint32_t i=0;i<extra && i<4;++i) reply[17+i]=(uint8_t)(value>>(8*i));
    }
    return 7+reply[5];
}

static inline size_t radio_rmtfs_request(radio_rmtfs *s, radio_nv *nv, uint32_t peer,
    const uint8_t *req, size_t len, uint8_t *reply, size_t cap)
{
    if (!nv) return 0;
    radio_store view=radio_snapshot(nv);
    return radio_rmtfs_dispatch(s,&view,peer,req,len,reply,cap);
}
#endif

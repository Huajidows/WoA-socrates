#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/radio_glink.h"
#include "../src/radio_link.h"
#include "../src/radio_ipcc.h"
#include <stdlib.h>

static void put16(uint8_t *p, uint16_t v)
{
    p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8);
}

static void put32(uint8_t *p, uint32_t v)
{
    for (unsigned i=0;i<4;i++) p[i]=(uint8_t)(v>>(8*i));
}

static size_t data_frame(uint8_t *p, uint16_t command, uint16_t channel,
                         uint32_t intent, const void *data, uint32_t bytes,
                         uint32_t left)
{
    size_t logical=16u+bytes, total=(logical+7u)&~7u;
    memset(p,0,total);
    put16(p,command); put16(p+2,channel); put32(p+4,intent);
    put32(p+8,bytes); put32(p+12,left);
    memcpy(p+16,data,bytes);
    return total;
}

static int fragmented_request(radio_glink_rx *rx,radio_link *link,radio_nv *nv,
                              const uint8_t *packet,uint32_t n,radio_output *out)
{
    uint8_t frame[80];
    radio_glink_event ev;
    size_t bytes=data_frame(frame,RADIO_GLINK_TX_DATA,11,2,packet,19,n-19);
    assert(radio_ipcc_route(131072)==RADIO_MODEM_GLINK);
    assert(radio_glink_receive(rx,frame,bytes,&ev)==RADIO_GLINK_FRAGMENT);
    assert(!ev.packet);
    assert(!(radio_ipcc_route(196608)&RADIO_MODEM_GLINK));
    bytes=data_frame(frame,RADIO_GLINK_TX_DATA_CONT,11,2,packet+19,n-19,0);
    assert(radio_glink_receive(rx,frame,bytes,&ev)==RADIO_GLINK_PACKET);
    return radio_link_receive(link,nv,ev.packet,ev.packet_bytes,out);
}

static void integration(radio_glink_rx *rx)
{
    radio_nv *nv=calloc(1,sizeof(*nv));
    radio_link link;
    radio_output out;
    uint8_t packet[60]={0};
    assert(nv && radio_link_init(&link,1,3,123,0x40000000));
    radio_frame(packet,RADIO_HELLO,3,RADIO_CTRL,1,RADIO_CTRL,20);
    put32(packet+32,RADIO_HELLO);
    assert(fragmented_request(rx,&link,nv,packet,52,&out)==2);
    assert(rmt_u32(out.frames[1]+36)==RADIO_RMTFS_SERVICE);
    const uint8_t open_req[]={0,42,0,1,0,18,0,1,15,0};
    radio_frame(packet,RADIO_DATA,3,456,1,123,25);
    memcpy(packet+32,open_req,sizeof(open_req));
    memcpy(packet+42,"/boot/modem_fs1",15);
    assert(fragmented_request(rx,&link,nv,packet,60,&out)==1);
    assert(out.sizes[0]==56 && rmt_u16(out.frames[0]+33)==42);
    assert(!rmt_u16(out.frames[0]+42) && rmt_u32(out.frames[0]+49)==1);
    free(nv);
}

int main(void)
{
    uint8_t storage[64], frame[80];
    radio_glink_rx rx;
    radio_glink_event event;
    assert(radio_glink_init(&rx,7,2,storage,sizeof(storage)));
    assert(!radio_glink_init(&rx,0,2,storage,sizeof(storage)));
    assert(radio_glink_init(&rx,7,2,storage,sizeof(storage)));

    memset(frame,0,16);
    put16(frame,RADIO_GLINK_OPEN); put16(frame+2,11); put32(frame+4,7);
    memcpy(frame+8,"IPCRTR",7);
    assert(radio_glink_receive(&rx,frame,16,&event)==RADIO_GLINK_CONTROL);
    assert(rx.open && rx.remote_channel==11);
    integration(&rx);
    frame[8]='X';
    assert(radio_glink_receive(&rx,frame,16,&event)==RADIO_GLINK_IGNORED);
    frame[8]='I'; put16(frame+2,12);
    assert(radio_glink_receive(&rx,frame,16,&event)==RADIO_GLINK_WRONG_CHANNEL);
    put16(frame+2,11);

    {
        const uint8_t one[]={1,2,3}, two[]={4,5,6,7};
        size_t length=data_frame(frame,RADIO_GLINK_TX_DATA,11,2,one,3,4);
        assert(radio_glink_receive(&rx,frame,length,&event)==RADIO_GLINK_FRAGMENT);
        assert(rx.packet_bytes==3 && rx.expected_left==4);
        length=data_frame(frame,RADIO_GLINK_TX_DATA_CONT,11,2,two,4,0);
        assert(radio_glink_receive(&rx,frame,length,&event)==RADIO_GLINK_PACKET);
        assert(event.packet_bytes==7 && !memcmp(event.packet,"\1\2\3\4\5\6\7",7));
    }

    {
        size_t length=data_frame(frame,RADIO_GLINK_TX_DATA,11,2,"abc",3,4);
        assert(radio_glink_receive(&rx,frame,length,&event)==RADIO_GLINK_FRAGMENT);
        length=data_frame(frame,RADIO_GLINK_TX_DATA_CONT,11,2,"def",3,0);
        assert(radio_glink_receive(&rx,frame,length,&event)==RADIO_GLINK_MALFORMED);
        assert(!rx.assembling && !rx.packet_bytes);
        assert(radio_glink_receive(&rx,frame,length,&event)==RADIO_GLINK_MALFORMED);
    }

    {
        size_t length=data_frame(frame,RADIO_GLINK_TX_DATA,12,2,"a",1,0);
        assert(radio_glink_receive(&rx,frame,length,&event)==RADIO_GLINK_WRONG_CHANNEL);
        length=data_frame(frame,RADIO_GLINK_TX_DATA,11,3,"a",1,0);
        assert(radio_glink_receive(&rx,frame,length,&event)==RADIO_GLINK_WRONG_CHANNEL);
        assert(!rx.assembling);
        length=data_frame(frame,RADIO_GLINK_TX_DATA,11,2,"a",1,0);
        frame[length-1]=1;
        assert(radio_glink_receive(&rx,frame,length,&event)==RADIO_GLINK_MALFORMED);
        put32(frame+8,65); put32(frame+12,0);
        assert(radio_glink_receive(&rx,frame,length,&event)==RADIO_GLINK_MALFORMED);
        put32(frame+8,UINT32_MAX); put32(frame+12,UINT32_MAX);
        assert(radio_glink_receive(&rx,frame,length,&event)==RADIO_GLINK_MALFORMED);
        length=data_frame(frame,RADIO_GLINK_TX_DATA,11,2,"abc",3,0);
        for (size_t truncated=0;truncated<19;truncated++)
            assert(radio_glink_receive(&rx,frame,truncated,&event)==RADIO_GLINK_MALFORMED);
    }

    {
        size_t length=data_frame(frame,RADIO_GLINK_TX_DATA,11,2,"ab",2,2);
        assert(radio_glink_receive(&rx,frame,length,&event)==RADIO_GLINK_FRAGMENT);
        length=data_frame(frame,RADIO_GLINK_TX_DATA,11,2,"x",1,0);
        assert(radio_glink_receive(&rx,frame,length,&event)==RADIO_GLINK_MALFORMED);
        length=data_frame(frame,RADIO_GLINK_TX_DATA,11,2,"ok",2,0);
        assert(radio_glink_receive(&rx,frame,length,&event)==RADIO_GLINK_PACKET);
        assert(event.packet_bytes==2 && !memcmp(event.packet,"ok",2));
    }

    memset(frame,0,8);
    put16(frame,RADIO_GLINK_OPEN_ACK); put16(frame+2,7);
    assert(radio_glink_receive(&rx,frame,8,&event)==RADIO_GLINK_CONTROL);
    put16(frame+2,8);
    assert(radio_glink_receive(&rx,frame,8,&event)==RADIO_GLINK_WRONG_CHANNEL);
    put16(frame,RADIO_GLINK_CLOSE); put16(frame+2,11);
    assert(radio_glink_receive(&rx,frame,8,&event)==RADIO_GLINK_CONTROL);
    assert(!rx.open && !rx.remote_channel);

    puts("GLINK IPCRTR parser tests passed");
    return 0;
}

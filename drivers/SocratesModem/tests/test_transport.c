#include "../src/radio_transport.h"
#include <assert.h>

static uint8_t ram[RADIO_NV_WINDOW];
static radio_transport_test test;

int main(void)
{
    radio_store view={test.store.sectors,ram,sizeof(test.store.sectors)};
    assert(radio_replay_steps(&test.store.link,&view)==255);
    assert(radio_transport_steps(&test,&view)==31);
    uint8_t b[64]={0},dst[64];
    radio_ring q={b,sizeof(b),40,40};
    assert(!radio_ring_next(&q,dst,sizeof(dst)));
    radio_put32(b+40,RADIO_GLINK_TX_DATA);
    radio_put32(b+48,12);
    memcpy(b+56,"12345678",8);
    memcpy(b,"abcd",4);
    for (uint32_t i=8;i<32;i+=8) {
        q.head=(40+i)%64;
        assert(!radio_ring_next(&q,dst,sizeof(dst)) && q.tail==40);
    }
    q.head=8;
    assert(radio_ring_next(&q,dst,31)<0 && q.tail==40);
    assert(radio_ring_next(&q,dst,sizeof(dst))==32 && q.tail==8);
    assert(!memcmp(dst+16,"12345678abcd",12));
    q.tail=40;
    radio_put32(b+48,UINT32_MAX);
    assert(radio_ring_next(&q,dst,sizeof(dst))<0 && q.tail==40);
    radio_put32(b+48,48);
    assert(radio_ring_next(&q,dst,sizeof(dst))<0 && q.tail==40);
    q.head=7;
    assert(radio_ring_next(&q,dst,sizeof(dst))<0);
    q.head=64;
    assert(radio_ring_next(&q,dst,sizeof(dst))<0);
    return 0;
}

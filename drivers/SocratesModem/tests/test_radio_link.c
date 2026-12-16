#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include "../src/radio_selftest.h"

int main(void)
{
    radio_fixture *f=calloc(1,sizeof(*f));
    assert(f && radio_selftest(f));
    radio_replay test={0};
    radio_store tiny={test.sectors,f->nv.shared,sizeof(test.sectors)};
    assert(radio_replay_steps(&test.link,&tiny)==255);
    tiny.capacity--;
    assert(radio_replay_steps(&test.link,&tiny)==7);
    tiny.capacity++;
    radio_nv_iovec batch[]={{0,4096,1},{2,4096,1}};
    tiny.shared[0]=99;
    assert(!radio_store_transfer(&tiny,0,4096,512,1,batch,2));
    assert(!tiny.bytes[0]);
    assert(!radio_store_transfer(&tiny,1,4096,512,1,batch,1));
    radio_link *link=&f->link;
    radio_output out;
    uint8_t p[52]={0};
    radio_frame(p,RADIO_HELLO,3,RADIO_CTRL,1,RADIO_CTRL,20);
    radio_put32(p+32,RADIO_HELLO);
    assert(radio_link_receive(link,&f->nv,p,52,&out)<0);
    assert(radio_link_init(link,1,3,123,0x40000000));
    for (size_t n=0;n<52;++n) assert(radio_link_receive(link,&f->nv,p,n,&out)<0);
    assert(!link->connected);
    assert(radio_link_receive(link,&f->nv,p,52,&out)==2);
    radio_frame(p,RADIO_QRTR_NEW_SERVER,3,RADIO_CTRL,1,RADIO_CTRL,20);
    radio_put32(p+32,RADIO_QRTR_NEW_SERVER);
    const uint32_t services[]={RADIO_QMI_SERVICE_DMS,RADIO_QMI_SERVICE_NAS,RADIO_QMI_SERVICE_UIM};
    for (unsigned i=0;i<3;++i) {
        radio_put32(p+36,services[i]);
        radio_put32(p+44,3);
        radio_put32(p+48,100+i);
        assert(!radio_link_receive(link,&f->nv,p,52,&out));
    }
    assert(radio_discovery_core_ready(&link->discovery));
    radio_put32(p+44,4);
    assert(radio_link_receive(link,&f->nv,p,52,&out)<0);
    radio_frame(p,RADIO_QRTR_BYE,4,RADIO_CTRL,1,RADIO_CTRL,20);
    radio_put32(p+32,RADIO_QRTR_BYE);
    assert(radio_link_receive(link,&f->nv,p,52,&out)<0 && link->connected);
    radio_put32(p+8,3);
    assert(!radio_link_receive(link,&f->nv,p,52,&out));
    assert(!radio_discovery_core_ready(&link->discovery));
    free(f);
    puts("QRTR and RAM-only RMTFS integration passed");
    return 0;
}

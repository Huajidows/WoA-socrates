#include "../src/radio_smp2p.h"
#include <assert.h>
#include <string.h>

static uint32_t page[MODEM_SMEM_BYTES/4];
static void check_peer(unsigned peer,unsigned bytes)
{
    memset(page,0,sizeof(page));
    page[0]=0x54525024;
    page[1]=peer<<16;
    page[2]=page[4]=bytes;
    page[3]=32;
    uint32_t sizes[6],offsets[3],result[4];
    assert(!radio_scan_peer(page,bytes,64,peer,sizes,offsets));
    radio_handshakes(page,bytes,peer,sizes,offsets,result);
    assert(result[0]==1 && !result[1] && result[2]==1 && !result[3]);
    for (unsigned d=0;d<2;d++) {
        unsigned id=peer==1 ? (d ? 428 : 435) : (d ? 429 : 443);
        uint32_t *item=page+page[3]/4;
        item[0]=(id<<16)|0xa5a5;
        item[1]=344;
        item[2]=4;
        page[3]+=360;
        uint32_t *data=item+4;
        data[0]=0x504d5324;
        data[1]=257;
        data[2]=d ? peer<<16 : peer;
        data[3]=(2u<<16)|16;
        memcpy(data+5,"unrelated",10);
        data[9]=~0u;
        memcpy(data+10,d ? "master-kernel" : "slave-kernel",d ? 14 : 13);
        data[14]=d ? 0x81 : 0x76;
    }
    assert(!radio_scan_peer(page,bytes,64,peer,sizes,offsets));
    assert(offsets[1]==48 && offsets[2]==408);
    radio_handshakes(page,bytes,peer,sizes,offsets,result);
    assert(!result[0] && result[1]==6 && !result[2] && result[3]==1);
    uint32_t *in=page+12;
    in[2]=peer<<16;
    radio_handshakes(page,bytes,peer,sizes,offsets,result);
    assert(result[0]==3 && !result[1]);
    in[2]=peer;
    in[3]=(17u<<16)|16;
    radio_handshakes(page,bytes,peer,sizes,offsets,result);
    assert(result[0]==3);
    in[3]=(1u<<16)|16;
    radio_handshakes(page,bytes,peer,sizes,offsets,result);
    assert(result[0]==5);
    in[3]=(2u<<16)|16;
    memcpy(in+5,in+10,16);
    radio_handshakes(page,bytes,peer,sizes,offsets,result);
    assert(result[0]==6 && !result[1]);
    sizes[4]=339;
    offsets[2]=UINT32_MAX-3;
    radio_handshakes(page,bytes,peer,sizes,offsets,result);
    assert(result[0]==2 && result[2]==2 && !result[1] && !result[3]);
}

int main(void)
{
    check_peer(1,MODEM_SMEM_BYTES);
    check_peer(2,ADSP_SMEM_BYTES);
    return 0;
}

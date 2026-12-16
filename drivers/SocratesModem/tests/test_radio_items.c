#include "../src/radio_items.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint32_t page[1024];
static void item(unsigned pos,unsigned id,unsigned bytes,unsigned pad)
{
    page[pos/4]=(id<<16)|0xa5a5;
    page[pos/4+1]=bytes;
    page[pos/4+2]=pad;
}

int main(void)
{
    uint32_t out[6]={0};
    page[0]=0x54525024;
    page[1]=0x10000;
    page[2]=page[4]=sizeof(page);
    page[3]=32;
    assert(!radio_items(page,4096,64,out) && out[0]==0);
    item(32,478,16,0);
    item(64,479,256,0);
    item(336,480,512,0);
    item(864,435,32,4);
    page[3]=912;
    item(4032,428,64,0);
    page[4]=3968;
    const uint32_t expected[6]={5,16,256,512,28,64};
    assert(!radio_items(page,4096,64,out) && !memcmp(out,expected,sizeof(out)));
    memset(out,0,sizeof(out));
    item(4032,435,64,0);
    assert(radio_items(page,4096,64,out)==4 && !out[0]);
    item(4032,428,UINT32_MAX,0);
    assert(radio_items(page,4096,64,out)==4);
    page[4]=4096;
    item(32,478,UINT32_MAX,0);
    assert(radio_items(page,4096,64,out)==4);
    item(32,478,16,16);
    assert(radio_items(page,4096,64,out)==4);
    page[3]=4128;
    assert(radio_items(page,4096,64,out)==3);
    page[3]=32;
    page[1]=2;
    assert(radio_items(page,4096,64,out)==3);
    page[1]=1;
    assert(!radio_items(page,4096,64,out));
    /* Windows v4 item sizes, synthetic placement and cacheline. */
    static uint32_t sample[MODEM_SMEM_BYTES/4];
    sample[0]=0x54525024;
    sample[1]=0x10000;
    sample[2]=sample[4]=MODEM_SMEM_BYTES;
    sample[3]=32+16+32+16+16384;
    sample[8]=(478u<<16)|0xa5a5;
    sample[9]=32;
    sample[20]=(479u<<16)|0xa5a5;
    sample[21]=16384;
    const uint32_t observed[6]={2,32,16384,0,0,0};
    assert(!radio_items(sample,MODEM_SMEM_BYTES,64,out));
    assert(!memcmp(out,observed,sizeof(out)));
    uint32_t offset=0,indices[4]={0};
    assert(!radio_scan(sample,sizeof(sample),64,out,&offset) && offset==48);
    sample[13]=16376;
    assert(!radio_indices(sample,sizeof(sample),out,offset,indices));
    assert(indices[0]==0 && indices[1]==16376 && !indices[2] && !indices[3]);
    memset(indices,0,sizeof(indices));
    sample[14]=8;
    assert(radio_indices(sample,sizeof(sample),out,offset,indices)==4);
    assert(!indices[1] && !indices[2]);
    sample[14]=0;
    sample[13]=16384;
    assert(radio_indices(sample,sizeof(sample),out,offset,indices)==4);
    sample[13]=4;
    assert(radio_indices(sample,sizeof(sample),out,offset,indices)==4);
    assert(radio_indices(sample,sizeof(sample),out,49,indices)==2);
    assert(radio_indices(sample,sizeof(sample),out,UINT32_MAX-3,indices)==2);
    assert(radio_indices(sample,4096,out,48,indices)==2);
    out[1]=16;
    assert(radio_indices(sample,sizeof(sample),out,48,indices)==2);
    out[1]=0;
    assert(radio_indices(sample,sizeof(sample),out,0,indices)==1);
    /* Cached allocation has its header above the descriptor. */
    sample[3]=32;
    sample[4]=sizeof(sample)-96;
    sample[sample[4]/4+8]=(478u<<16)|0xa5a5;
    sample[sample[4]/4+9]=32;
    assert(!radio_scan(sample,sizeof(sample),64,out,&offset) && offset==sample[4]);
    assert(!radio_indices(sample,sizeof(sample),out,offset,indices));
    memset(page,0,sizeof(page));
    page[0]=0x54525024;
    page[1]=2;
    page[2]=page[4]=sizeof(page);
    page[3]=32+5*48;
    item(32,443,32,0);
    item(80,429,32,4);
    item(128,435,32,8);
    item(176,428,32,12);
    item(224,480,32,0);
    const uint32_t adsp[6]={5,0,0,32,32,28};
    assert(!radio_scan_peer(page,sizeof(page),64,2,out,NULL));
    assert(!memcmp(out,adsp,sizeof(out)));
    assert(radio_scan_peer(page,sizeof(page),64,1,out,NULL)==3);
    assert(radio_scan_peer(page,sizeof(page),64,3,out,NULL)==3);
    page[1]=2u<<16;
    assert(!radio_scan_peer(page,sizeof(page),64,2,out,NULL));
    item(224,443,32,0);
    assert(radio_scan_peer(page,sizeof(page),64,2,out,NULL)==4);
    puts("SMEM item metadata checks passed");
    return 0;
}

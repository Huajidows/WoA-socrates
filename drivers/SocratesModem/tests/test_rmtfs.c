#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "../src/radio_rmtfs.h"

static radio_rmtfs service={.peer=3,.base=0x40000000};
static uint8_t reply[25];
static radio_nv *nv;

static void request(uint8_t *msg,size_t len,int success,size_t expect)
{
    size_t n=radio_rmtfs_request(&service,nv,3,msg,len,reply,sizeof(reply));
    assert(n==expect && n==7+rmt_u16(reply+5));
    assert(reply[0]==2 && !memcmp(reply+1,msg+1,4));
    assert(reply[7]==2 && rmt_u16(reply+8)==4);
    assert(rmt_u16(reply+10)==(unsigned)!success);
    assert(rmt_u16(reply+12)==(success?0u:2u));
}

int main(void)
{
    nv=calloc(1,sizeof(*nv));
    assert(nv);
    uint8_t open[25]={0,0xab,0xcd,1,0,18,0,1,15,0};
    memcpy(open+10,"/boot/modem_fs1",15);
    assert(!radio_rmtfs_request(&service,nv,1,open,sizeof(open),reply,sizeof(reply)));
    assert(!radio_rmtfs_request(&service,nv,3,open,sizeof(open),reply,24));
    assert(!radio_rmtfs_request(&service,nv,3,open,sizeof(open)-1,reply,sizeof(reply)));
    open[24]='9';
    request(open,sizeof(open),0,14);
    open[24]='1';
    request(open,sizeof(open),1,21);
    assert(rmt_u32(reply+17)==1);
    uint8_t rw[]={0,2,0,3,0,31,0, 1,4,0,1,0,0,0, 2,1,0,1,
                  3,13,0,1, 1,0,0,0, 0,0,0,0x40, 1,0,0,0, 4,1,0,0};
    request(rw,sizeof(rw),0,14);
    uint8_t alloc[]={0,4,0,4,0,14,0,1,4,0,1,0,0,0,2,4,0,0,2,0,0};
    alloc[20]=1;
    request(alloc,sizeof(alloc),0,14);
    alloc[20]=0;
    request(alloc,sizeof(alloc),1,25);
    assert(rmt_u32(reply+17)==service.base && rmt_u32(reply+21)==0);
    memset(nv->shared,0x78,512);
    rw[26]=1; /* even one byte past the allocation is rejected */
    request(rw,sizeof(rw),0,14);
    rw[26]=0;
    rw[21]=2;
    request(rw,sizeof(rw),0,14);
    rw[21]=1;
    rw[34]=2;
    request(rw,sizeof(rw),0,14);
    rw[34]=4;
    assert(nv->bytes[512]==0);
    request(rw,sizeof(rw),1,14);
    assert(nv->bytes[512]==0x78 && nv->bytes[1023]==0x78 && nv->bytes[1024]==0);
    memset(nv->shared,0,512);
    rw[17]=0;
    request(rw,sizeof(rw),1,14);
    assert(nv->shared[0]==0x78 && nv->shared[511]==0x78);
    uint8_t status[]={0,6,0,5,0,7,0,1,4,0,1,0,0,0};
    request(status,sizeof(status),1,18);
    assert(reply[17]==0);
    status[3]=2;
    request(status,sizeof(status),1,14);
    request(open,sizeof(open),1,21);
    assert(rmt_u32(reply+17)==2);
    request(alloc,sizeof(alloc),0,14);
    request(rw,sizeof(rw),0,14);
    free(nv);
    puts("RMTFS QMI tests passed");
    return 0;
}

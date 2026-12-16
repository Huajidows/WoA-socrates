#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#endif
#include "../src/radio_nv.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"NV test failed at line %d\n",__LINE__); return 1; } } while (0)

int main(void)
{
#ifdef _WIN32
    CHECK(_setmode(_fileno(stdin), _O_BINARY) != -1);
#endif
    const uint32_t base=0x40000000u, end=base+RADIO_NV_WINDOW;
    radio_nv *nv=calloc(1,sizeof(*nv));
    CHECK(nv);
    CHECK(fread(nv->bytes,1,RADIO_NV_BYTES,stdin)==RADIO_NV_BYTES);
    CHECK(fgetc(stdin)==EOF && !ferror(stdin));
    uint8_t original[2][RADIO_NV_SECTOR];
    for (unsigned id=0; id<RADIO_NV_COUNT; ++id) {
        uint32_t limit=(id==RADIO_FSC ? 1024u*1024u : RADIO_NV_BANK)/RADIO_NV_SECTOR;
        radio_nv_iovec v[2]={{0,base,1},{limit-1,end-RADIO_NV_SECTOR,1}};
        uint8_t *start=nv->bytes+id*RADIO_NV_BANK;
        uint8_t *last=start+(limit-1)*RADIO_NV_SECTOR;
        uint8_t *tail=nv->shared+RADIO_NV_WINDOW-RADIO_NV_SECTOR;
        memcpy(original[0],start,RADIO_NV_SECTOR);
        memcpy(original[1],last,RADIO_NV_SECTOR);
        CHECK(radio_nv_transfer(nv,id,base,RADIO_NV_WINDOW,0,v,2));
        CHECK(!memcmp(nv->shared,original[0],RADIO_NV_SECTOR));
        CHECK(!memcmp(tail,original[1],RADIO_NV_SECTOR));
        nv->shared[0]^=0xff;
        tail[0]^=0x55;
        v[1].sector=limit;
        CHECK(!radio_nv_transfer(nv,id,base,RADIO_NV_WINDOW,1,v,2));
        CHECK(!memcmp(start,original[0],RADIO_NV_SECTOR));
        CHECK(!radio_nv_transfer(nv,id,base,RADIO_NV_WINDOW,0,v,2));
        CHECK(nv->shared[0]!=original[0][0]);
        v[1].sector=limit-1;
        CHECK(radio_nv_transfer(nv,id,base,RADIO_NV_WINDOW,1,v,2));
        CHECK(start[0]==nv->shared[0] && last[0]==tail[0]);
        memset(nv->shared,0,RADIO_NV_WINDOW);
        CHECK(radio_nv_transfer(nv,id,base,RADIO_NV_WINDOW,0,v,2));
        CHECK((unsigned)(nv->shared[0]^original[0][0])==255);
        CHECK((unsigned)(tail[0]^original[1][0])==85);
    }
    radio_nv_iovec bad[]={{0,base-1,1},{0,end-511,1},{0,base,0},
        {UINT32_MAX,base,1},{0,base,UINT32_MAX},{0,UINT32_MAX,1}};
    for (size_t i=0;i<sizeof(bad)/sizeof(bad[0]);i++)
        CHECK(!radio_nv_transfer(nv,0,base,RADIO_NV_WINDOW,1,bad+i,1));
    radio_nv_iovec ok={0,base,1};
    CHECK(!radio_nv_transfer(nv,4,base,RADIO_NV_WINDOW,1,&ok,1));
    CHECK(!radio_nv_transfer(nv,0,base,RADIO_NV_WINDOW,2,&ok,1));
    CHECK(!radio_nv_transfer(nv,0,base,RADIO_NV_WINDOW,1,&ok,256));
    CHECK(!radio_nv_transfer(nv,0,base,RADIO_NV_WINDOW,1,&ok,0));
    CHECK(!radio_nv_transfer(nv,0,base,RADIO_NV_WINDOW+1,1,&ok,1));
    free(nv);
    puts("NV memory replay passed for 4 partitions");
    return 0;
}

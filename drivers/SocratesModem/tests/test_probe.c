#include <assert.h>
#include <stdio.h>
#include "../src/radio_probe.h"
#include "../src/radio_window.h"
int main(void)
{
    uint32_t result[8]={0};
    radio_range r[3]={{0,0},{0,0},{0,0}};
    assert(RADIO_WINDOW_PAGES==640);
    for (unsigned i=0;i<RADIO_WINDOW_PAGES;i++)
        assert(radio_window_page(0xffd80000u,i,0xffd80000u+i*4096u));
    assert(!radio_window_page(0xffd81000u,0,0xffd81000u));
    assert(!radio_window_page(0,0,0));
    assert(!radio_window_page(0x80000001,0,0x80000001));
    assert(!radio_window_page(0x80000000,1,0x80002000));
    assert(!radio_window_page(0x80000000,640,0x80280000));
    assert(!radio_window_page(UINT64_MAX-4095,1,0));
    assert(!radio_probe(r,result));
    r[0]=(radio_range){0x80000000,0xa800000};
    r[1]=(radio_range){0x100000000ULL,0x100000000ULL};
    assert(radio_probe(r,result) && result[2]==2 && result[3]==0);
    assert(result[0]==1 && result[4]==0x8a800000 && result[7]==0x9b090000);
    r[0]=(radio_range){0x9affffff,2};
    assert(radio_probe(r,result) && result[3]==3);
    r[0]=(radio_range){0,0x100000000ULL};
    assert(radio_probe(r,result) && result[3]==63);
    for (unsigned i=0;i<6;i++) {
        r[0]=radio_targets[i];
        assert(radio_probe(r,result) && result[3]==(1u<<i));
    }
    r[0]=(radio_range){UINT64_MAX,1};
    assert(!radio_probe(r,result));
    r[0]=(radio_range){1000,0};
    assert(!radio_probe(r,result));
    puts("Windows RAM range checks passed");
    r[0]=(radio_range){0x408000,0x1000};
    assert(radio_probe_v2(r,result) && result[3]==2 && result[0]==2 && result[1]==6);
    r[0]=(radio_range){0x4080000,0x10000};
    assert(radio_probe_v2(r,result) && result[3]==4);
    r[0]=(radio_range){0x81cfffff,2};
    assert(radio_probe_v2(r,result) && result[3]==1);
    r[0]=(radio_range){0xccd00000,0x280000};
    assert(radio_probe_v2(r,result) && result[3]==16);
    r[0]=(radio_range){0,0x100000000ULL};
    assert(radio_probe_v2(r,result) && result[3]==63);
    return 0;
}

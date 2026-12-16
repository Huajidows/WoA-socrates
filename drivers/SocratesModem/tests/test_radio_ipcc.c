#include <assert.h>
#include <stdio.h>
#include "../src/radio_ipcc.h"

int main(void)
{
    const uint32_t events[]={196608,131072,196608,393216,131074,196610};
    uint32_t pending=0;
    assert(radio_ipcc_route(131072)==RADIO_MODEM_GLINK);
    assert(radio_ipcc_route(131074)==RADIO_MODEM_SMP2P);
    assert(radio_ipcc_route(196608)==RADIO_ADSP_GLINK);
    assert(radio_ipcc_route(196610)==RADIO_ADSP_SMP2P);
    assert(!radio_ipcc_route(393216) && !radio_ipcc_route(UINT32_MAX));
    assert(!radio_ipcc_route(0x20001) && !radio_ipcc_route(0x40000));
    for (size_t i=0;i<sizeof(events)/sizeof(events[0]);++i)
        pending |= radio_ipcc_route(events[i]);
    assert(pending==15);
    puts("IPCC routing passed");
    return 0;
}

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/radio_discovery.h"

static void put32(uint8_t *p, uint32_t v)
{
    p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24);
}

static size_t control(uint8_t *p, uint32_t type, uint32_t src,
                      uint32_t service, uint32_t instance, uint32_t node, uint32_t port)
{
    memset(p, 0, 52);
    put32(p, 1); put32(p+4, type); put32(p+8, src);
    put32(p+12, 0xfffffffeU); put32(p+20, 20);
    put32(p+24, 1); put32(p+28, 0xfffffffeU);
    put32(p+32, type); put32(p+36, service); put32(p+40, instance);
    put32(p+44, node); put32(p+48, port);
    return 52;
}

static size_t bye(uint8_t *p, uint32_t node)
{
    memset(p, 0, 36);
    put32(p, 1); put32(p+4, RADIO_QRTR_BYE); put32(p+8, node);
    put32(p+20, 4); put32(p+32, RADIO_QRTR_BYE);
    return 36;
}

int main(void)
{
    radio_discovery d;
    radio_server s;
    uint8_t p[64];
    size_t n;

    radio_discovery_init(&d);
    assert(!radio_discovery_core_ready(&d));
    n=control(p,4,0,2,0x101,7,0x20);
    assert(radio_discovery_receive(&d,p,n)==RADIO_DISCOVERY_UPDATED);
    n=control(p,4,0,3,0x101,7,0x21);
    assert(radio_discovery_receive(&d,p,n)==RADIO_DISCOVERY_UPDATED);
    n=control(p,4,0,11,0x201,7,0x22);
    assert(radio_discovery_receive(&d,p,n)==RADIO_DISCOVERY_UPDATED);
    assert(radio_discovery_core_ready(&d));
    assert(radio_discovery_find(&d,RADIO_QMI_SERVICE_UIM,&s));
    assert(s.instance==0x201 && s.node==7 && s.port==0x22);

    /* Re-announcement updates an endpoint without adding a duplicate. */
    n=control(p,4,0,2,0x301,7,0x20);
    assert(radio_discovery_receive(&d,p,n)==RADIO_DISCOVERY_UPDATED);
    assert(d.count==3 && radio_discovery_find(&d,2,&s) && s.instance==0x301);

    /* Deletion identity is node/port, as used by Linux QRTR. */
    n=control(p,5,0,0,0,7,0x21);
    assert(radio_discovery_receive(&d,p,n)==RADIO_DISCOVERY_UPDATED);
    assert(!radio_discovery_service_available(&d,RADIO_QMI_SERVICE_NAS));
    assert(!radio_discovery_core_ready(&d));

    /* Unknown packet types are ignored; malformed control frames are rejected. */
    n=control(p,9,0,0,0,0,0);
    assert(radio_discovery_receive(&d,p,n)==RADIO_DISCOVERY_IGNORED);
    n=control(p,4,0,3,1,7,0x23); put32(p+32,5);
    assert(radio_discovery_receive(&d,p,n)==RADIO_DISCOVERY_MALFORMED);
    assert(radio_discovery_receive(&d,p,31)==RADIO_DISCOVERY_MALFORMED);
    put32(p+32,4); put32(p+20,1000);
    assert(radio_discovery_receive(&d,p,n)==RADIO_DISCOVERY_MALFORMED);

    /* A controller listing terminator and deletion of an unknown endpoint are no-ops. */
    n=control(p,4,0,0,0,0,0);
    assert(radio_discovery_receive(&d,p,n)==RADIO_DISCOVERY_IGNORED);
    n=control(p,5,0,2,1,99,99);
    assert(radio_discovery_receive(&d,p,n)==RADIO_DISCOVERY_IGNORED);

    /* BYE is scoped to the source node. */
    n=control(p,4,0,3,1,8,0x30);
    assert(radio_discovery_receive(&d,p,n)==RADIO_DISCOVERY_UPDATED);
    n=bye(p,7); put32(p+32,RADIO_QRTR_NEW_SERVER);
    assert(radio_discovery_receive(&d,p,n)==RADIO_DISCOVERY_MALFORMED && d.count==3);
    n=bye(p,7);
    assert(radio_discovery_receive(&d,p,n)==RADIO_DISCOVERY_UPDATED);
    assert(d.count==1 && radio_discovery_service_available(&d,3));
    n=bye(p,8);
    assert(radio_discovery_receive(&d,p,n)==RADIO_DISCOVERY_UPDATED && d.count==0);

    assert(d.accepted==8);
    assert(d.malformed==4);
    assert(d.overflow==0);
    puts("radio discovery tests passed");
    return 0;
}

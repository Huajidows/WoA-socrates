#ifndef SOCRATES_RADIO_IPCC_H
#define SOCRATES_RADIO_IPCC_H
#include <stdint.h>

/* The sole IPCC owner can batch pending work by destination. Each consumer
 * must drain its FIFO or check its state; a bit is not an event count. */
enum radio_ipcc_work {
    RADIO_MODEM_GLINK=1u,
    RADIO_MODEM_SMP2P=2u,
    RADIO_ADSP_GLINK=4u,
    RADIO_ADSP_SMP2P=8u
};

static inline uint32_t radio_ipcc_route(uint32_t id)
{
    switch (id) {
    case 0x00020000u: return RADIO_MODEM_GLINK;
    case 0x00020002u: return RADIO_MODEM_SMP2P;
    case 0x00030000u: return RADIO_ADSP_GLINK;
    case 0x00030002u: return RADIO_ADSP_SMP2P;
    default: return 0; /* no owner registered here, including CDSP */
    }
}
#endif

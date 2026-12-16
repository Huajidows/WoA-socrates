#ifndef SOCRATES_RADIO_WINDOW_H
#define SOCRATES_RADIO_WINDOW_H
#include <stdint.h>

#define RADIO_PAGE_BYTES 4096u
#define RADIO_WINDOW_BYTES 0x280000u
#define RADIO_WINDOW_PAGES (RADIO_WINDOW_BYTES/RADIO_PAGE_BYTES)

/* Verify CPU physical layout only. This is not a device DMA address. */
static inline int radio_window_page(uint64_t first,uint32_t index,uint64_t current)
{
    return first && !(first % RADIO_PAGE_BYTES) &&
           first <= (UINT64_C(1)<<32)-RADIO_WINDOW_BYTES &&
           index<RADIO_WINDOW_PAGES && current==first+index*RADIO_PAGE_BYTES;
}
#endif

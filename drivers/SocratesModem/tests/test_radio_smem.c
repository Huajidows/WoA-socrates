#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/radio_smem.h"

static uint8_t tail[RADIO_SMEM_TAIL_BYTES];

static void put16(size_t at, uint16_t value)
{
    tail[at] = (uint8_t)value;
    tail[at + 1] = (uint8_t)(value >> 8);
}

static void put32(size_t at, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i) tail[at + i] = (uint8_t)(value >> (8 * i));
}

static void entry(unsigned index, uint32_t offset, uint32_t size,
                  uint16_t host0, uint16_t host1, uint32_t cacheline)
{
    size_t at = 32u + 48u * index;
    put32(at, offset);
    put32(at + 4u, size);
    put16(at + 12u, host0);
    put16(at + 14u, host1);
    put32(at + 16u, cacheline);
}

static void valid_table(void)
{
    memset(tail, 0, sizeof(tail));
    memcpy(tail, "$TOC", 4);
    put32(8, 4);
    entry(0, 0x10000, 0x20000, RADIO_SMEM_APPS, RADIO_SMEM_ADSP, 64);
    entry(1, 0x40000, 0x30000, RADIO_SMEM_MPSS, RADIO_SMEM_APPS, 32);
    entry(3, 0x80000, 0x10000, 5, 6, 128);
}

int main(void)
{
    const uint32_t smem_bytes = 0x200000;
    radio_smem_partition part = {0};
    valid_table();
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes,
                                     RADIO_SMEM_APPS, RADIO_SMEM_MPSS, &part) == RADIO_SMEM_FOUND);
    assert(part.offset == 0x40000 && part.size == 0x30000 && part.cacheline == 32);
    assert(part.entry == 1 && part.host0 == RADIO_SMEM_MPSS && part.host1 == RADIO_SMEM_APPS);
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes,
                                     RADIO_SMEM_APPS, RADIO_SMEM_ADSP, &part) == RADIO_SMEM_FOUND);
    assert(part.offset == 0x10000 && part.entry == 0);
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes, 0, 7, &part) ==
           RADIO_SMEM_NOT_FOUND);

    valid_table(); entry(2, 0xa0000, 0x10000, 0xfffe, 0xfffe, 32);
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes, 0, 1, &part) == RADIO_SMEM_FOUND);
    valid_table(); entry(2, 0, 0x10000, 9, 9, 0);
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes, 0, 1, &part) == RADIO_SMEM_FOUND);
    valid_table(); entry(2, 0xa0000, 0, 9, 9, 0);
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes, 0, 1, &part) == RADIO_SMEM_FOUND);

    assert(radio_smem_find_partition(NULL, sizeof(tail), smem_bytes, 0, 1, &part) == RADIO_SMEM_INVALID);
    assert(radio_smem_find_partition(tail, sizeof(tail) - 1, smem_bytes, 0, 1, &part) == RADIO_SMEM_INVALID);
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes, 1, 1, &part) == RADIO_SMEM_INVALID);

    valid_table(); tail[0] = '!';
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes, 0, 1, &part) == RADIO_SMEM_INVALID);
    valid_table(); put32(8, 85);
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes, 0, 1, &part) == RADIO_SMEM_INVALID);
    valid_table(); entry(1, smem_bytes - RADIO_SMEM_TAIL_BYTES, 64, 0, 1, 32);
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes, 0, 1, &part) == RADIO_SMEM_INVALID);
    valid_table(); entry(1, UINT32_MAX - 31u, 64, 0, 1, 32);
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes, 0, 1, &part) == RADIO_SMEM_INVALID);
    valid_table(); entry(1, 0x40000, 0x30000, 0, 1, 24);
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes, 0, 1, &part) == RADIO_SMEM_INVALID);
    valid_table(); entry(2, 0xa0000, 0x10000, 9, 9, 32);
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes, 0, 1, &part) == RADIO_SMEM_FOUND);
    valid_table(); entry(2, 0xa0000, 0x10000, 5, 6, 0);
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes, 0, 1, &part) == RADIO_SMEM_FOUND);
    valid_table(); entry(2, 0x60000, UINT32_MAX, 5, 6, 0);
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes, 0, 1, &part) == RADIO_SMEM_INVALID);
    valid_table(); entry(2, 0x60000, 0x20000, 8, 9, 32);
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes, 0, 1, &part) == RADIO_SMEM_INVALID);
    valid_table(); entry(2, 0xa0000, 0x10000, 1, 0, 32);
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes, 0, 1, &part) == RADIO_SMEM_INVALID);

    /* Observed v3 offsets and lengths, with synthetic cacheline metadata. */
    valid_table();
    entry(0, 0xeb000, 0x7c000, 0, 1, 64);
    entry(1, 0x19f000, 0x60000, 0, 2, 64);
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes, 0, 1, &part) == RADIO_SMEM_FOUND);
    assert(part.offset == 962560 && part.size == 507904);
    assert(radio_smem_find_partition(tail, sizeof(tail), smem_bytes, 0, 2, &part) == RADIO_SMEM_FOUND);
    assert(part.offset + part.size == smem_bytes - RADIO_SMEM_TAIL_BYTES);
    entry(1, 0x19f000, 0x60001, 0, 2, 64);
    uint32_t reason=0;
    assert(radio_smem_inspect(tail,sizeof(tail),smem_bytes,0,2,&part,&reason)==RADIO_SMEM_INVALID);
    assert(reason==3);
    puts("SMEM partition table tests passed");
    return 0;
}

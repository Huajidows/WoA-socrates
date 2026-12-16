#include "win_nt_min.h"
#include "radio_probe.h"
#include "radio_smem.h"
#include "radio_items.h"
#include "radio_smp2p.h"
#include "radio_window.h"
#include "radio_transport.h"
#include "radio_scm.h"
#include "radio_pas.h"
_Static_assert(RADIO_WINDOW_BYTES==RADIO_NV_WINDOW,"replay window size");

DLLIMPORT PVOID NTAPI MmMapIoSpaceEx(PHYSICAL_ADDRESS address,SIZE_T bytes,ULONG protection);

DLLIMPORT radio_range *NTAPI MmGetPhysicalMemoryRangesEx2(PVOID partition, ULONG flags);
DLLIMPORT VOID NTAPI ExFreePool(PVOID buffer);
DLLIMPORT NTSTATUS NTAPI ZwOpenKey(PHANDLE key, ULONG mask, POBJECT_ATTRIBUTES attrs);
DLLIMPORT NTSTATUS NTAPI ZwSetValueKey(HANDLE key, PUNICODE_STRING name, ULONG title,
                                       ULONG type, PVOID data, ULONG length);
_Static_assert(sizeof(radio_range)==16,"physical memory range layout");
#ifndef PAGE_READONLY
#define PAGE_READONLY 0x02u
#endif
#ifndef PAGE_NOCACHE
#define PAGE_NOCACHE 0x200u
#endif
#define RADIO_DIRECTORY_PROTECT (PAGE_READONLY | PAGE_NOCACHE)
_Static_assert(RADIO_DIRECTORY_PROTECT==0x202u,"SMEM must be read-only and noncached");

/* Fixed read-only mappings. Only inspect MPSS after both directory checks. */
static void radio_directory(uint32_t *result)
{
    uint32_t line[2]={0};
    result[33]=result[35]=result[37]=result[39]=1;
    result[25]=1;
    result[13]=1;
    result[20]=1;
    const uint32_t tag=0x336d5352;
    const uint32_t size=0x200000;
    const uint32_t bytes=RADIO_SMEM_TAIL_BYTES;
    result[8]=1; /* skipped */
    if (result[3] || result[32]) return;
    uint32_t *copy=ExAllocatePool2(POOL_FLAG_NON_PAGED,bytes,tag);
    if (!copy) { result[8]=2; return; }
    PHYSICAL_ADDRESS pa;
    pa.QuadPart=0x81d00000ULL+size-bytes;
    const volatile uint32_t *page=MmMapIoSpaceEx(pa,bytes,RADIO_DIRECTORY_PROTECT);
    if (!page) {
        result[8]=3;
    } else {
        for (unsigned i=0;i<bytes/4;i++) copy[i]=page[i];
        int stable=1;
        for (unsigned i=0;i<bytes/4;i++) if (copy[i]!=page[i]) { stable=0; break; }
        MmUnmapIoSpace((PVOID)page,bytes);
        result[8]=stable ? 0 : 4;
        for (unsigned i=0;stable && i<2;i++) {
            radio_smem_partition part;
            uint32_t reason;
            int status=radio_smem_inspect((const uint8_t *)copy,bytes,size,
                RADIO_SMEM_APPS,i ? RADIO_SMEM_ADSP : RADIO_SMEM_MPSS,&part,&reason);
            if (status==RADIO_SMEM_INVALID) {
                result[8]=5;
                result[9]=result[10]=result[11]=result[12]=0;
                result[9+i*2]=reason;
                break;
            }
            if (status==RADIO_SMEM_FOUND) {
                line[i]=part.cacheline;
                result[9+i*2]=part.offset;
                result[10+i*2]=part.size;
            }
        }
    }
    ExFreePoolWithTag(copy,tag);
    if (result[8] || result[9]!=MODEM_SMEM_OFFSET || result[10]!=MODEM_SMEM_BYTES ||
        result[11]!=ADSP_SMEM_OFFSET || result[12]!=ADSP_SMEM_BYTES) return;
    pa.QuadPart=0x81d00000ULL+MODEM_SMEM_OFFSET;
    page=MmMapIoSpaceEx(pa,MODEM_SMEM_BYTES,RADIO_DIRECTORY_PROTECT);
    if (!page) { result[13]=2; return; }
    uint32_t offsets[3];
    result[13]=radio_scan_peer(page,MODEM_SMEM_BYTES,line[0],RADIO_SMEM_MPSS,result+14,offsets);
    if (!result[13]) {
        result[20]=radio_indices(page,MODEM_SMEM_BYTES,result+14,offsets[0],result+21);
        radio_handshakes(page,MODEM_SMEM_BYTES,RADIO_SMEM_MPSS,result+14,offsets,result+33);
    }
    MmUnmapIoSpace((PVOID)page,MODEM_SMEM_BYTES);
    if (result[13]) return;
    /* ADSP is the live control. Never read its FIFO or GLINK descriptor. */
    pa.QuadPart=0x81d00000ULL+ADSP_SMEM_OFFSET;
    page=MmMapIoSpaceEx(pa,ADSP_SMEM_BYTES,RADIO_DIRECTORY_PROTECT);
    if (!page) { result[25]=2; return; }
    result[25]=radio_scan_peer(page,ADSP_SMEM_BYTES,line[1],RADIO_SMEM_ADSP,result+26,offsets);
    if (!result[25])
        radio_handshakes(page,ADSP_SMEM_BYTES,RADIO_SMEM_ADSP,result+26,offsets,result+37);
    MmUnmapIoSpace((PVOID)page,ADSP_SMEM_BYTES);
}

/* Only locally generated test data. No device sees these pages. */
static void radio_window_check(uint32_t *result)
{
    result[41]=1;
    if (result[3] || result[32] || result[8] || result[13] || result[25]) return;
    PHYSICAL_ADDRESS zero,high;
    zero.QuadPart=0;
    high.QuadPart=0xffffffffULL;
    uint8_t *p=MmAllocateContiguousMemorySpecifyCache(RADIO_WINDOW_BYTES,zero,high,zero,MmCached);
    if (!p) { result[41]=2; return; }
    uint64_t first=(uint64_t)MmGetPhysicalAddress(p).QuadPart;
    for (uint32_t i=0;i<RADIO_WINDOW_PAGES;i++) {
        uint64_t current=(uint64_t)MmGetPhysicalAddress(p+i*RADIO_PAGE_BYTES).QuadPart;
        if (!radio_window_page(first,i,current)) break;
        ++result[42];
    }
    result[41]=result[42]==RADIO_WINDOW_PAGES ? 0 : 3;
    if (!result[41]) {
        const uint32_t tag=0x39724d53;
        radio_transport_test *test=ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(*test),tag);
        if (test) {
            radio_store view={test->store.sectors,p,sizeof(test->store.sectors)};
            result[43]=radio_replay_steps(&test->store.link,&view);
            if (result[43]==255) result[44]=radio_transport_steps(test,&view);
            ExFreePoolWithTag(test,tag);
        }
    }
    MmFreeContiguousMemorySpecifyCache(p,RADIO_WINDOW_BYTES,MmCached);
}

/* Read-only SCM capability discovery (IS_CALL_AVAIL + PAS_IS_SUPPORTED only).
   Never invokes MP_ASSIGN, SHM_BRIDGE, or PAS start/stop. */
static void radio_smc64_transport(void *ctx, radio_scm_regs *r)
{
    (void)ctx;
    register uint64_t x0 __asm__("x0") = r->x[0];
    register uint64_t x1 __asm__("x1") = r->x[1];
    register uint64_t x2 __asm__("x2") = r->x[2];
    register uint64_t x3 __asm__("x3") = r->x[3];
    register uint64_t x4 __asm__("x4") = r->x[4];
    register uint64_t x5 __asm__("x5") = r->x[5];
    register uint64_t x6 __asm__("x6") = r->x[6];
    register uint64_t x7 __asm__("x7") = r->x[7];
    __asm__ volatile("smc #0"
        : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3),
          "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
        :
        : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    r->x[0] = x0; r->x[1] = x1; r->x[2] = x2; r->x[3] = x3;
    r->x[4] = x4; r->x[5] = x5; r->x[6] = x6; r->x[7] = x7;
}

static void radio_dcache_clean(void *ctx, const void *va, size_t bytes)
{
    (void)ctx;
    uintptr_t p = ((uintptr_t)va) & ~(uintptr_t)63u;
    uintptr_t end = (uintptr_t)va + bytes;
    while (p < end) {
        __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
        p += 64u;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static void radio_dcache_clean_inv(const void *va, size_t bytes)
{
    uintptr_t p = ((uintptr_t)va) & ~(uintptr_t)63u;
    uintptr_t end = (uintptr_t)va + bytes;
    while (p < end) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
        p += 64u;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static int radio_window_canary(void *ctx)
{
    uint8_t *base = (uint8_t *)ctx;
    volatile uint32_t *first = (volatile uint32_t *)base;
    volatile uint32_t *last = (volatile uint32_t *)(base + RADIO_WINDOW_BYTES - RADIO_SCM_PAGE_BYTES);
    first[0] = 0x534f4352u;
    first[1] = 0x12a5c301u;
    last[0] = 0x524d5446u;
    last[1] = 0x00280000u;
    __asm__ volatile("dmb sy" ::: "memory");
    return (first[0] == 0x534f4352u && first[1] == 0x12a5c301u &&
            last[0] == 0x524d5446u && last[1] == 0x00280000u);
}

static void radio_scm_check(uint32_t *result)
{
    result[45] = 0u;
    result[46] = 0u;
    result[47] = 0x80000000u; /* skipped */
    result[48] = 0x80000000u; /* assign skipped */
    result[49] = (uint32_t)RADIO_OWN_HLOS;
    result[54] = 0u;
    if (result[3] || result[32] || result[8] || result[13] || result[25] || result[41]) return;
    radio_scm_caps caps;
    if (!radio_scm_probe_caps(radio_smc64_transport, NULL, &caps)) return;
    result[45] = caps.avail_mask;
    result[46] = caps.pas_mask;
    result[47] = caps.query_errors;
    if ((caps.avail_mask & RADIO_SCM_AVAIL_MP_ASSIGN) == 0u) return;

    /* Full 2.5 MiB (640-page) private RMTFS-sized window MP_ASSIGN share + mandatory reclaim. */
    PHYSICAL_ADDRESS zero, high;
    zero.QuadPart = 0;
    high.QuadPart = 0xffffffffULL;
    uint8_t *target = MmAllocateContiguousMemorySpecifyCache(RADIO_WINDOW_BYTES, zero, high, zero, MmCached);
    radio_scm_assign_scratch *desc = (radio_scm_assign_scratch *)MmAllocateContiguousMemorySpecifyCache(
        RADIO_SCM_PAGE_BYTES, zero, high, zero, MmCached);
    if (!target || !desc) {
        if (target) MmFreeContiguousMemorySpecifyCache(target, RADIO_WINDOW_BYTES, MmCached);
        if (desc) MmFreeContiguousMemorySpecifyCache(desc, RADIO_SCM_PAGE_BYTES, MmCached);
        result[48] = 0x40000000u; /* alloc failed */
        return;
    }
    uint64_t target_pa = (uint64_t)MmGetPhysicalAddress(target).QuadPart;
    int contig_ok = 1;
    for (uint32_t i = 0; i < RADIO_WINDOW_PAGES; ++i) {
        uint64_t cur = (uint64_t)MmGetPhysicalAddress(target + i * RADIO_PAGE_BYTES).QuadPart;
        if (!radio_window_page(target_pa, i, cur)) { contig_ok = 0; break; }
    }
    if (!contig_ok) {
        MmFreeContiguousMemorySpecifyCache(desc, RADIO_SCM_PAGE_BYTES, MmCached);
        MmFreeContiguousMemorySpecifyCache(target, RADIO_WINDOW_BYTES, MmCached);
        result[48] = 0x40000000u;
        return;
    }
    for (unsigned i = 0; i < sizeof(*desc); ++i) ((uint8_t *)desc)[i] = 0u;
    uint64_t desc_pa = (uint64_t)MmGetPhysicalAddress(desc).QuadPart;
    radio_dcache_clean_inv(target, RADIO_WINDOW_BYTES);

    radio_scm_roundtrip_result rt;
    if (radio_scm_roundtrip_page(
            radio_smc64_transport, NULL,
            radio_dcache_clean, NULL,
            target_pa, RADIO_WINDOW_BYTES,
            desc, desc_pa,
            radio_window_canary, target,
            &rt)) {
        result[48] = rt.step_mask;
        result[49] = rt.owner_state;
        result[50] = rt.share_r0;
        result[51] = rt.share_r1;
        result[52] = rt.reclaim_r0;
        result[53] = rt.reclaim_r1;
        result[54] = RADIO_WINDOW_BYTES;
    }
    MmFreeContiguousMemorySpecifyCache(desc, RADIO_SCM_PAGE_BYTES, MmCached);
    if (radio_scm_can_free_window((enum radio_scm_owner_state)result[49])) {
        MmFreeContiguousMemorySpecifyCache(target, RADIO_WINDOW_BYTES, MmCached);
    }
}

/* Read-only CMD_DB ARC lookup (xo/cx/mss/lcx/lmx) + QcomAudio shared IPCC callback check. */
static void radio_pas_prep_check(uint32_t *result)
{
    result[55] = 1u; /* skipped */
    if (result[3] || result[32] || result[8] || result[13] || result[25] || result[41]) return;

    const uint32_t tag = 0x62446d43u; /* 'CmDb' */
    uint8_t *copy = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, RADIO_CMD_DB_BYTES, tag);
    if (!copy) { result[55] = 2u; return; }
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)RADIO_CMD_DB_BASE;
    const volatile uint32_t *mm = (const volatile uint32_t *)MmMapIoSpaceEx(
        pa, RADIO_CMD_DB_BYTES, RADIO_DIRECTORY_PROTECT);
    if (!mm) {
        ExFreePoolWithTag(copy, tag);
        result[55] = 3u;
        return;
    }
    uint32_t *dst32 = (uint32_t *)copy;
    for (uint32_t i = 0; i < RADIO_CMD_DB_BYTES / 4u; ++i) dst32[i] = mm[i];
    MmUnmapIoSpace((PVOID)mm, RADIO_CMD_DB_BYTES);

    if (radio_pas_le32(copy + 4u) != RADIO_CMD_DB_MAGIC) {
        ExFreePoolWithTag(copy, tag);
        result[55] = 4u;
        return;
    }

    static const struct { const char *name; uint16_t min_vlvl; } arcs[5] = {
        { "xo.lvl",  0x080u },
        { "cx.lvl",  0x180u },
        { "mss.lvl", 0x180u },
        { "lcx.lvl", 0x180u },
        { "lmx.lvl", 0x180u }
    };
    for (unsigned i = 0; i < 5u; ++i) {
        radio_cmddb_arc arc;
        if (radio_cmddb_lookup_arc(copy, RADIO_CMD_DB_BYTES, arcs[i].name, &arc)) {
            uint32_t idx = radio_cmddb_find_arc_idx(&arc, arcs[i].min_vlvl);
            result[56u + i * 2u] = arc.addr;
            result[57u + i * 2u] = ((arc.num_vlvls & 0xffffu) << 16) | (idx & 0xffffu);
        }
    }
    ExFreePoolWithTag(copy, tag);
    result[55] = 0u;

    /* Probe existence of \\Callback\\SocratesModemIpcc published by QcomAudio v2.4.8.0 (Create=FALSE). */
    UNICODE_STRING cbName;
    OBJECT_ATTRIBUTES cbOa;
    PCALLBACK_OBJECT cbObj = NULL;
    RtlInitUnicodeString(&cbName, L"\\Callback\\SocratesModemIpcc");
    InitializeObjectAttributes(&cbOa, &cbName, OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (ExCreateCallback(&cbObj, &cbOa, FALSE, TRUE) >= 0 && cbObj) {
        result[55] |= 0x100u;
        ObDereferenceObject(cbObj);
    }
}

/* Runs once at PASSIVE_LEVEL. Only the driver's own service key is updated. */
NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    if (!driver || !path || !path->Buffer || !path->Length) return STATUS_INVALID_PARAMETER;
    uint32_t result[66]={0},firmware[8]={0};
    radio_range *ranges=MmGetPhysicalMemoryRangesEx2(NULL,0);
    if (!ranges) return STATUS_INSUFFICIENT_RESOURCES;
    int valid=radio_probe_v2(ranges,result) && radio_probe(ranges,firmware);
    ExFreePool(ranges);
    if (!valid) return STATUS_UNSUCCESSFUL;
    result[0]=14;
    result[32]=firmware[3];
    radio_directory(result);
    radio_window_check(result);
    radio_scm_check(result);
    radio_pas_prep_check(result);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa,path,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,NULL);
    HANDLE key=NULL;
    NTSTATUS status=ZwOpenKey(&key,2u,&oa); /* KEY_SET_VALUE */
    if (status<0) return status;
    UNICODE_STRING name;
    RtlInitUnicodeString(&name,L"ProbeV14");
    status=ZwSetValueKey(key,&name,0,3u,result,sizeof(result)); /* REG_BINARY */
    ZwClose(key);
    if (status<0) return status;
    /* Deliberately decline residency. A complete record and STOPPED are
       both required by the host. No callback or reference escapes. */
    return STATUS_NOT_SUPPORTED;
}

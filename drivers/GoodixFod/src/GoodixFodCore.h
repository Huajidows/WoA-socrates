/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * GoodixFodCore.h - shared Goodix gfsocrates QTEE / TA / sensor / file-service
 * core for the GoodixFod WBDI driver.
 */
#ifndef GOODIX_FOD_CORE_H
#define GOODIX_FOD_CORE_H

/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * This core was originally exercised by a standalone SM8550 QTEE probe for the
 * socrates (Redmi K60 Pro) Goodix FOD trusted application "gfsocrates".
 *
 * It does, in order: TLMM GPIO 40/41 setup, RPMH LDOB9 3.3 V vote, QTEE
 * SHMBridge/SMCInvoke setup, load gfsocrates.elf with QSEEComLoader
 * loadFromRegion, QSEECom_send_cmd({517,2}), then the HAL's 284-byte
 * {1000,10} (BIO) command with the 64-byte QSEECom header. Everything is
 * appended to \SystemRoot\System32\drivers\socrates_fp.log (also written to
 * the kernel debugger via DbgPrint when present).
 *
 * Transport pieces follow SharkyWoA/FpcFingerprint QteeFpc.c; see
 * THIRD-PARTY-NOTICES.txt for attribution and licensing.
 */
#include "win_nt_min.h"
#define WS_LOG_MAX_BYTES (512U * 1024U)
#include "win_file_log.h"
#include "sm8550_mmio.h"
#include "sm8550_tlmm.h"
#include "QcomTeeWire.h"
#include "QcomRpmh.h"

#define P_LOG_PATH        L"\\??\\C:\\Users\\Public\\socrates_fp.log"
#define P_TA_PATH         L"\\SystemRoot\\System32\\drivers\\gfsocrates.elf"
#define P_TA_NAME         "gfsocrates"
#define P_TAG             0x46505353u /* 'SSFP' */

#define P_INBUF_BYTES     (64U * 1024U)
#define P_OUTBUF_BYTES    4096U
#define P_PAYLOAD_BYTES   (2U * 1024U * 1024U)
#define P_CARVEOUT_BYTES  (4U * 1024U * 1024U)
#define P_CMD_DB_BASE     0x81C60000ULL
#define P_CMD_DB_SIZE     0x20000U
#define P_RSC_SIZE        0x10000U
#define P_TCS_INDEX       2U
#define P_TCS_BASE        0xD00U

#define P_MEM_PAYLOAD_ID  (QTEE_OBJ_NS_BIT | 4U)
#define P_MAP_PAYLOAD_ID  (QTEE_OBJ_NS_BIT | 5U)
#define P_MEM_CARVEOUT_ID (QTEE_OBJ_NS_BIT | 6U)
#define P_MAP_CARVEOUT_ID (QTEE_OBJ_NS_BIT | 7U)
#define P_MEM_TA_ID       (QTEE_OBJ_NS_BIT | 8U)
#define P_MAP_TA_ID       (QTEE_OBJ_NS_BIT | 9U)

#define P_QTEE_LOAD_REGION  0U
#define P_QTEE_LOOKUP       2U

#define SCM_INTERRUPTED 1LL
#define SCM_BUSY        (-12LL)
#define P_GPIO_IRQ      40U
#define P_GPIO_RESET    41U

/* keymaster64 / Gatekeeper / RPMB listener (ported from SharkyWoA WinShengFpc) */
#define P_KM_SHARED_BYTES 0xA000U
#define P_KM_RSP_BYTES    0x4000U
#define P_KEYMASTER_GET_VERSION        0x200U
#define P_KEYMASTER_GET_AUTH_TOKEN_KEY 0x205U
#define P_KEYMASTER_SET_VERSION        0x207U
#define P_GATEKEEPER_ENROLL_COMMAND    0x21001U
#define P_GATEKEEPER_VERIFY_COMMAND    0x21002U
#define P_GATEKEEPER_HAT_SIZE          69U
#define P_GK_USER_ID                   0x57534650U /* 'WSFP' */

#define P_RPMB_MEM_ID   (QTEE_OBJ_NS_BIT | 1U)
#define P_RPMB_CBO_ID   (QTEE_OBJ_NS_BIT | 2U)
#define P_RPMB_MAP_ID   (QTEE_OBJ_NS_BIT | 3U)

/* QTEE listener services the Goodix TA needs for its persist files
 * (/mnt/vendor/persist/goodix/cali_data.so etc.).  On Android qseecomd serves
 * these; on Windows we have to serve them ourselves.  Protocols follow
 * wrobelda/goodix-fp-spi-linux docs/03-listener-services.md (listener 10 = plain
 * file service, 28672 = GPFS sealed-object store). */
#define P_FS_SERVICE_ID    0x000aU
#define P_GPFS_SERVICE_ID  0x7000U
#define P_FS_BUF_BYTES     0x5000U     /* listener 10 shared buffer: 20 KiB */
#define P_GPFS_BUF_BYTES   0x7e000U    /* listener 28672 shared buffer: 516096 B */
#define P_GPFS_REQ_HDR_BYTES 272U      /* op+name+offset+length+backup */
#define P_GPFS_WRITE_MAX   (P_GPFS_BUF_BYTES - P_GPFS_REQ_HDR_BYTES) /* 515824 B */
#define P_FS_MEM_ID        (QTEE_OBJ_NS_BIT | 0x10U)
#define P_FS_CBO_ID        (QTEE_OBJ_NS_BIT | 0x11U)
#define P_FS_MAP_ID        (QTEE_OBJ_NS_BIT | 0x12U)
#define P_GPFS_MEM_ID      (QTEE_OBJ_NS_BIT | 0x13U)
#define P_GPFS_CBO_ID      (QTEE_OBJ_NS_BIT | 0x14U)
#define P_GPFS_MAP_ID      (QTEE_OBJ_NS_BIT | 0x15U)

#define P_PERSIST_DIR      L"\\SystemRoot\\System32\\drivers\\goodix_persist\\"
#define P_STATE_DIR        L"\\SystemRoot\\System32\\drivers\\goodix_state\\"
#define P_PERSIST_MAX_FILES 48U
#define P_PERSIST_MAX_FDS   24U
#define P_PERSIST_NAME_MAX  64U

/* v22: state persistence for files written by the TA (fingerprint templates,
 * auth tokens, residue info and updated calibration matrices).  The state
 * directory is created by install-probe.ps1 and loaded before goodix_persist. */
#ifndef DELETE
#define DELETE 0x00010000UL
#endif
#ifndef FILE_DELETE_ON_CLOSE
#define FILE_DELETE_ON_CLOSE 0x00001000UL
#endif

/* Windows Storage RPMB IOCTLs (same as sheng's QteeFpc.c) */
#define IOCTL_STORAGE_QUERY_PROPERTY    0x002D1400UL
#define IOCTL_STORAGE_RPMB_COMMAND      0x002D1C98UL
#define STORAGE_ADAPTER_RPMB_PROPERTY   16UL
#define PROPERTY_STANDARD_QUERY         0UL
#define RPMB_REQ_READ_COUNTER           0x0002U
#define RPMB_REQ_AUTH_DATA_WRITE        0x0003U
#define RPMB_REQ_AUTH_DATA_READ         0x0004U

typedef struct {
    uint32_t PropertyId;
    uint32_t QueryType;
    uint8_t  AdditionalParameters[4];
} P_STORAGE_PROPERTY_QUERY;

typedef struct {
    uint32_t Version;
    uint32_t Size;
    uint32_t SizeInBytes;
    uint32_t MaxReliableWriteSizeInBytes;
    uint32_t FrameFormat;
} P_STORAGE_RPMB_DESCRIPTOR;

typedef struct {
    int64_t  x0;
    uint64_t x1, x2, x3;
} P_SCM_RES;

typedef struct {
    PVOID    va;
    uint64_t pa;
    uint32_t size;
    uint64_t shm_handle;
    BOOLEAN  has_shm;
} P_DMA;

typedef struct {
    P_DMA    in_buf, out_buf, payload, carveout, ta_buf;
    BOOLEAN  shm_probed, shm_enabled;
    uint32_t client_env, app_loader, ta_app;
    uint32_t seq;
    int32_t  last_err;
    uint32_t last_qres;
    uint32_t ldob9_addr;
    volatile uint8_t *tlmm;
} P_STATE;

static P_STATE g;
static uint32_t g_km_app;
static uint8_t *g_km_shared;
static uint8_t *g_km_rsp;
static P_DMA     g_rpmb_buf;
static uint8_t  *g_rpmb_scratch;
static HANDLE    g_rpmb_handle;
static uint32_t  g_rpmb_sectors;
static uint32_t  g_rpmb_rel_wr;
static BOOLEAN   g_rpmb_inited;
static uint32_t  g_rpmb_cbo;
static P_DMA     g_fs_buf, g_gpfs_buf;
static uint32_t  g_fs_handle, g_gpfs_handle;
static BOOLEAN   g_fs_registered;
static uint32_t  g_fs_errno;
static uint32_t  g_fs_log_budget;
static uint8_t   g_gk_handle[256];
static uint32_t  g_gk_handle_len;
static BOOLEAN   g_gk_enrolled;

static void p_log(const char *msg) {
    if (msg && msg[0]) ws_log_write(P_LOG_PATH, msg);
}

static void p_log_kv(const char *prefix, int64_t v1, uint64_t v2) {
    char line[192];
    size_t pos = 0;
    ws_append_str(line, sizeof(line), &pos, prefix);
    ws_append_i64(line, sizeof(line), &pos, v1);
    ws_append_str(line, sizeof(line), &pos, " aux=0x");
    ws_append_u64(line, sizeof(line), &pos, v2, 1);
    ws_append_str(line, sizeof(line), &pos, "\r\n");
    p_log(line);
}

static void p_log_hex(const char *prefix, uint64_t v) {
    char line[128];
    size_t pos = 0;
    ws_append_str(line, sizeof(line), &pos, prefix);
    ws_append_str(line, sizeof(line), &pos, "0x");
    ws_append_u64(line, sizeof(line), &pos, v, 1);
    ws_append_str(line, sizeof(line), &pos, "\r\n");
    p_log(line);
}

static void p_flush(const void *ptr, size_t len) {
    if (!ptr || !len) return;
    uintptr_t addr = (uintptr_t)ptr & ~(uintptr_t)63U;
    uintptr_t end = (uintptr_t)ptr + len;
    for (; addr < end; addr += 64U) __asm__ volatile("dc civac, %0" :: "r"(addr) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

static uint64_t p_day_ms(void) {
    LARGE_INTEGER freq = { .QuadPart = 0 };
    LARGE_INTEGER perf = KeQueryPerformanceCounter(&freq);
    uint64_t tpm = (freq.QuadPart >= 1000LL) ? (uint64_t)(freq.QuadPart / 1000LL) : 19200ULL;
    return ((uint64_t)perf.QuadPart / tpm) % 86400000ULL;
}

/* Full milliseconds since boot (not wrapped at one day): logged so two runs can
 * be compared to tell whether Windows was rebooted between them. */
static uint64_t p_uptime_ms(void) {
    LARGE_INTEGER freq = { .QuadPart = 0 };
    LARGE_INTEGER perf = KeQueryPerformanceCounter(&freq);
    uint64_t tpm = (freq.QuadPart >= 1000LL) ? (uint64_t)(freq.QuadPart / 1000LL) : 19200ULL;
    return (uint64_t)perf.QuadPart / tpm;
}

static P_SCM_RES p_scm(uint32_t fn, uint32_t arginfo, uint64_t a0, uint64_t a1,
                       uint64_t a2, uint64_t a3) {
    P_SCM_RES res = { -1, 0, 0, 0 };
    for (unsigned busy = 0; busy < 24U; ++busy) {
        uint64_t cur_fn = fn;
        uint64_t session = 0ULL;
        for (unsigned intr = 0; intr < 200000U; ++intr) {
            register uint64_t r0 __asm__("x0") = cur_fn;
            register uint64_t r1 __asm__("x1") = arginfo;
            register uint64_t r2 __asm__("x2") = a0;
            register uint64_t r3 __asm__("x3") = a1;
            register uint64_t r4 __asm__("x4") = a2;
            register uint64_t r5 __asm__("x5") = a3;
            register uint64_t r6 __asm__("x6") = session;
            __asm__ volatile(".inst 0xd4000003"
                             : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6)
                             :
                             : "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
            res.x0 = (int64_t)r0; res.x1 = r1; res.x2 = r2; res.x3 = r3;
            if (res.x0 != SCM_INTERRUPTED) break;
            cur_fn = (uint64_t)SCM_INTERRUPTED;
            session = r6;
        }
        if (res.x0 != SCM_BUSY) break;
        ws_sleep_ms(30);
    }
    return res;
}

static BOOLEAN p_alloc(P_DMA *d, uint32_t size) {
    PHYSICAL_ADDRESS lo = { .QuadPart = 0 };
    PHYSICAL_ADDRESS hi32 = { .QuadPart = 0xFFFFFFFFLL };
    PHYSICAL_ADDRESS hi64 = { .QuadPart = 0x7FFFFFFFFFFFFFFFLL };
    PHYSICAL_ADDRESS bound = { .QuadPart = 0 };
    size = (size + 4095U) & ~4095U;
    PVOID va = MmAllocateContiguousMemorySpecifyCache(size, lo, hi32, bound, MmCached);
    if (!va) va = MmAllocateContiguousMemorySpecifyCache(size, lo, hi64, bound, MmCached);
    if (!va) return FALSE;
    PHYSICAL_ADDRESS pa = MmGetPhysicalAddress(va);
    if (!pa.QuadPart || ((uint64_t)pa.QuadPart & 4095ULL)) {
        MmFreeContiguousMemorySpecifyCache(va, size, MmCached);
        return FALSE;
    }
    memset(va, 0, size);
    p_flush(va, size);
    d->va = va; d->pa = (uint64_t)pa.QuadPart; d->size = size;
    d->shm_handle = 0; d->has_shm = FALSE;
    return TRUE;
}

static void p_free(P_DMA *d) {
    if (!d || !d->va) return;
    if (d->has_shm) {
        uint32_t arginfo = qcom_scm_args4(1, QCOM_SCM_ARG_VAL, 0, 0, 0);
        P_SCM_RES sr = p_scm(QCOM_SCM_FN_SHM_DELETE, arginfo, d->shm_handle, 0, 0, 0);
        if (sr.x0 != 0) {
            p_log_kv("shm delete FAIL rc=", sr.x0,
                     ((uint64_t)sr.x2 << 32) | d->shm_handle);
        }
        d->has_shm = FALSE;
    }
    MmFreeContiguousMemorySpecifyCache(d->va, d->size, MmCached);
    memset(d, 0, sizeof(*d));
}

static BOOLEAN p_register_shm(P_DMA *d) {
    if (!g.shm_enabled || d->has_shm) return TRUE;
    uint32_t arginfo = qcom_scm_args4(4, QCOM_SCM_ARG_VAL, QCOM_SCM_ARG_VAL, QCOM_SCM_ARG_VAL, QCOM_SCM_ARG_VAL);
    P_SCM_RES r = p_scm(QCOM_SCM_FN_SHM_CREATE, arginfo,
                        d->pa | QCOM_SCM_PERM_RW, d->pa | QCOM_SCM_PERM_RW,
                        (uint64_t)d->size | (1ULL << QCOM_SHM_BRIDGE_VM_SHIFT), QCOM_SCM_VMID_HLOS);
    if (r.x0 != 0 || r.x1 != 0) {
        g.last_err = (int32_t)(r.x0 ? r.x0 : (int64_t)r.x1);
        return FALSE;
    }
    d->shm_handle = r.x2; d->has_shm = TRUE;
    return TRUE;
}

/* ---- RPMB listener service 0x2000 (for keymaster64's Gatekeeper storage) ---- */
static int p_rpmb_init_device(void) {
    static const WCHAR *const kPaths[] = {
        L"\\??\\Scsi0:", L"\\??\\Scsi1:", L"\\??\\Scsi2:",
        L"\\Device\\RaidPort0", L"\\Device\\RaidPort1", L"\\Device\\RaidPort2",
        L"\\Device\\ScsiPort0", L"\\Device\\ScsiPort1",
    };
    if (g_rpmb_inited && g_rpmb_handle) return 0;

    for (unsigned i = 0; i < sizeof(kPaths) / sizeof(kPaths[0]); ++i) {
        UNICODE_STRING us;
        OBJECT_ATTRIBUTES oa;
        IO_STATUS_BLOCK iosb;
        HANDLE h = NULL;
        RtlInitUnicodeString(&us, kPaths[i]);
        InitializeObjectAttributes(&oa, &us, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
        NTSTATUS st = ZwCreateFile(&h, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE,
                                   &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
        if (!NT_SUCCESS(st)) {
            st = ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE,
                              &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
        }
        if (!NT_SUCCESS(st) || !h) continue;

        P_STORAGE_PROPERTY_QUERY q;
        P_STORAGE_RPMB_DESCRIPTOR desc;
        memset(&q, 0, sizeof(q));
        memset(&desc, 0, sizeof(desc));
        q.PropertyId = STORAGE_ADAPTER_RPMB_PROPERTY;
        q.QueryType = PROPERTY_STANDARD_QUERY;
        st = ZwDeviceIoControlFile(h, NULL, NULL, NULL, &iosb,
                                   IOCTL_STORAGE_QUERY_PROPERTY,
                                   &q, sizeof(q), &desc, sizeof(desc));
        if (!NT_SUCCESS(st) || desc.SizeInBytes < QTEE_RPMB_BLK_SIZE) {
            ZwClose(h);
            continue;
        }

        uint8_t *probe_in = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, QTEE_RPMB_BLK_SIZE * 2U, P_TAG);
        if (!probe_in) { ZwClose(h); return -12; }
        uint8_t *probe_out = probe_in + QTEE_RPMB_BLK_SIZE;
        memset(probe_in, 0, QTEE_RPMB_BLK_SIZE * 2U);
        probe_in[510] = 0x00U;
        probe_in[511] = (uint8_t)RPMB_REQ_READ_COUNTER;
        memset(&iosb, 0, sizeof(iosb));
        st = ZwDeviceIoControlFile(h, NULL, NULL, NULL, &iosb,
                                   IOCTL_STORAGE_RPMB_COMMAND,
                                   probe_in, QTEE_RPMB_BLK_SIZE,
                                   probe_out, QTEE_RPMB_BLK_SIZE);
        ExFreePoolWithTag(probe_in, P_TAG);
        if (NT_SUCCESS(st) && iosb.Information >= QTEE_RPMB_BLK_SIZE) {
            g_rpmb_sectors = desc.SizeInBytes / QTEE_RPMB_BLK_SIZE;
            g_rpmb_rel_wr = desc.MaxReliableWriteSizeInBytes / QTEE_RPMB_BLK_SIZE;
            if (g_rpmb_rel_wr == 0U) g_rpmb_rel_wr = 1U;
            if (g_rpmb_rel_wr > 32U) g_rpmb_rel_wr = 32U;
            g_rpmb_handle = h;
            g_rpmb_inited = TRUE;
            p_log_kv("rpmb_init OK sectors=", g_rpmb_sectors, ((uint64_t)i << 32) | g_rpmb_rel_wr);
            return 0;
        }
        ZwClose(h);
    }
    p_log("rpmb_init FAILED (no Storport RPMB adapter)\r\n");
    return -1;
}

static void p_rpmb_dispatch(void) {
    if (!g_rpmb_buf.va) return;
    p_flush(g_rpmb_buf.va, QTEE_RPMB_BUF_ALLOC);
    uint32_t cmd_id = 0;
    memcpy(&cmd_id, g_rpmb_buf.va, 4U);
    int32_t log_st = 0;
    if (cmd_id == QTEE_RPMB_CMD_INIT) {
        struct qtee_rpmb_init_req req;
        memcpy(&req, g_rpmb_buf.va, sizeof(req));
        int rc = g_rpmb_inited ? 0 : p_rpmb_init_device();
        log_st = rc;
        if (req.version <= 1U) {
            struct qtee_rpmb_init_res_v1 res;
            memset(&res, 0, sizeof(res));
            res.cmd_id = req.cmd_id;
            res.version = 1U;
            res.status = rc;
            res.num_sectors = (rc == 0) ? g_rpmb_sectors : 0U;
            res.rel_wr_count = (rc == 0) ? g_rpmb_rel_wr : 0U;
            memcpy(g_rpmb_buf.va, &res, sizeof(res));
        } else {
            struct qtee_rpmb_init_res_v2 res;
            memset(&res, 0, sizeof(res));
            res.cmd_id = req.cmd_id;
            res.version = 2U;
            res.status = rc;
            res.num_sectors = (rc == 0) ? g_rpmb_sectors : 0U;
            res.rel_wr_count = (rc == 0) ? g_rpmb_rel_wr : 0U;
            res.dev_type = QTEE_RPMB_DEV_UFS;
            memcpy(g_rpmb_buf.va, &res, sizeof(res));
        }
    } else if (cmd_id == QTEE_RPMB_CMD_PARTITION) {
        struct qtee_rpmb_part_req req;
        memcpy(&req, g_rpmb_buf.va, sizeof(req));
        struct qtee_rpmb_part_res res;
        memset(&res, 0, sizeof(res));
        res.cmd_id = req.cmd_id;
        res.status = 0;
        res.num_partitions = 1U;
        res.rsp_buff_offset = sizeof(res);
        memcpy(g_rpmb_buf.va, &res, sizeof(res));
        ((uint8_t *)g_rpmb_buf.va)[sizeof(res)] = 0U;
    } else if (cmd_id == QTEE_RPMB_CMD_READ && g_rpmb_handle && g_rpmb_scratch) {
        struct qtee_rpmb_rw_req req;
        memcpy(&req, g_rpmb_buf.va, sizeof(req));
        struct qtee_rpmb_rw_res res;
        memset(&res, 0, sizeof(res));
        res.cmd_id = req.cmd_id;
        res.res_buff_offset = sizeof(res);
        res.version = req.version;

        int rc = 0;
        const uint32_t rel = g_rpmb_rel_wr ? g_rpmb_rel_wr : 1U;
        const uint32_t blk_cnt = req.num_sectors;
        const uint32_t num_trans = blk_cnt ? ((blk_cnt + rel - 1U) / rel) : 0U;
        const uint32_t req_need = num_trans * QTEE_RPMB_BLK_SIZE;
        const uint32_t rsp_bytes = blk_cnt * QTEE_RPMB_BLK_SIZE;

        if (!blk_cnt || rsp_bytes > QTEE_RPMB_MAX_DATA_LEN ||
            req_need > QTEE_RPMB_MAX_DATA_LEN ||
            req.req_buff_offset > QTEE_RPMB_BUF_ALLOC ||
            req_need > QTEE_RPMB_BUF_ALLOC - req.req_buff_offset ||
            sizeof(res) + rsp_bytes > QTEE_RPMB_BUF_ALLOC) {
            rc = -10;
        }
        if (rc == 0) {
            memcpy(g_rpmb_scratch,
                   (const uint8_t *)g_rpmb_buf.va + req.req_buff_offset,
                   req_need);
            uint8_t *dst = (uint8_t *)g_rpmb_buf.va + sizeof(res);
            uint32_t rem = blk_cnt;
            for (uint32_t i = 0; i < num_trans; ++i) {
                const uint32_t chunk = (rem > rel) ? rel : rem;
                const uint32_t in_bytes = chunk * QTEE_RPMB_BLK_SIZE;
                uint8_t *req_frame = g_rpmb_scratch + i * QTEE_RPMB_BLK_SIZE;
                uint16_t req_type = (uint16_t)(((uint16_t)req_frame[510] << 8) | req_frame[511]);
                if (req_type != RPMB_REQ_READ_COUNTER && req_type != RPMB_REQ_AUTH_DATA_READ) {
                    rc = -13;
                    break;
                }
                IO_STATUS_BLOCK iosb;
                memset(&iosb, 0, sizeof(iosb));
                NTSTATUS st = ZwDeviceIoControlFile(g_rpmb_handle, NULL, NULL, NULL, &iosb,
                                                    IOCTL_STORAGE_RPMB_COMMAND,
                                                    req_frame, QTEE_RPMB_BLK_SIZE,
                                                    dst, in_bytes);
                if (!NT_SUCCESS(st) || iosb.Information < in_bytes) {
                    rc = -11;
                    break;
                }
                dst += in_bytes;
                rem -= chunk;
            }
        }
        res.status = rc;
        res.res_buff_len = (rc == 0) ? rsp_bytes : 0U;
        log_st = rc;
        memcpy(g_rpmb_buf.va, &res, sizeof(res));
    } else if (cmd_id == QTEE_RPMB_CMD_WRITE && g_rpmb_handle && g_rpmb_scratch) {
        struct qtee_rpmb_rw_req req;
        memcpy(&req, g_rpmb_buf.va, sizeof(req));
        struct qtee_rpmb_rw_res res;
        memset(&res, 0, sizeof(res));
        res.cmd_id = req.cmd_id;
        res.res_buff_offset = sizeof(res);
        res.version = req.version;

        int rc = 0;
        uint32_t rel = g_rpmb_rel_wr ? g_rpmb_rel_wr : 1U;
        if (req.rel_wr_count > 0U && req.rel_wr_count < rel) rel = req.rel_wr_count;
        const uint32_t blk_cnt = req.num_sectors;
        const uint32_t req_need = blk_cnt * QTEE_RPMB_BLK_SIZE;

        if (!blk_cnt || req_need > QTEE_RPMB_MAX_DATA_LEN ||
            req.req_buff_offset > QTEE_RPMB_BUF_ALLOC ||
            req_need > QTEE_RPMB_BUF_ALLOC - req.req_buff_offset ||
            sizeof(res) + QTEE_RPMB_BLK_SIZE > QTEE_RPMB_BUF_ALLOC) {
            rc = -10;
        }
        if (rc == 0) {
            memcpy(g_rpmb_scratch,
                   (const uint8_t *)g_rpmb_buf.va + req.req_buff_offset,
                   req_need);
            uint8_t *dst = (uint8_t *)g_rpmb_buf.va + sizeof(res);
            uint32_t done = 0;
            while (done < blk_cnt) {
                const uint32_t chunk = (blk_cnt - done > rel) ? rel : (blk_cnt - done);
                uint8_t *frames = g_rpmb_scratch + done * QTEE_RPMB_BLK_SIZE;
                uint16_t req_type = (uint16_t)(((uint16_t)frames[510] << 8) | frames[511]);
                if (req_type != RPMB_REQ_AUTH_DATA_WRITE) {
                    rc = -13;
                    break;
                }
                IO_STATUS_BLOCK iosb;
                memset(&iosb, 0, sizeof(iosb));
                NTSTATUS st = ZwDeviceIoControlFile(g_rpmb_handle, NULL, NULL, NULL, &iosb,
                                                    IOCTL_STORAGE_RPMB_COMMAND,
                                                    frames, chunk * QTEE_RPMB_BLK_SIZE,
                                                    dst, QTEE_RPMB_BLK_SIZE);
                if (!NT_SUCCESS(st) || iosb.Information < QTEE_RPMB_BLK_SIZE) {
                    rc = -11;
                    break;
                }
                done += chunk;
            }
        }
        res.status = rc;
        res.res_buff_len = (rc == 0) ? QTEE_RPMB_BLK_SIZE : 0U;
        log_st = rc;
        memcpy(g_rpmb_buf.va, &res, sizeof(res));
    } else {
        struct qtee_rpmb_rw_res res;
        memset(&res, 0, sizeof(res));
        res.cmd_id = cmd_id;
        res.status = -1;
        log_st = -1;
        memcpy(g_rpmb_buf.va, &res, sizeof(res));
    }
    p_log_kv("rpmb_dispatch cmd=", cmd_id, (uint32_t)log_st);
    p_flush(g_rpmb_buf.va, QTEE_RPMB_BUF_ALLOC);
}

/* -------------------------------------------------------------------------
 * Persist file store + QTEE listener services 0x0a (plain files) and 0x7000
 * (GPFS sealed objects), needed by the Goodix TA's gf_fts / qsee_fts layer.
 * Files are loaded on demand from System32\drivers\goodix_persist\; writes are
 * kept in non-paged pool for the lifetime of the run.
 * ------------------------------------------------------------------------- */
typedef struct {
    BOOLEAN used;
    BOOLEAN logged;
    BOOLEAN dirty;
    char name[P_PERSIST_NAME_MAX];
    uint8_t *data;
    uint32_t size;
    uint32_t cap;
} P_PFILE;

typedef struct {
    BOOLEAN used;
    int32_t file;
    uint32_t off;
    uint32_t flags;
} P_PFD;

static P_PFILE g_pfiles[P_PERSIST_MAX_FILES];
static P_PFD   g_pfds[P_PERSIST_MAX_FDS];

static void p_log_kvstr(const char *prefix, const char *str, int64_t v1, uint64_t v2);

static char p_lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static BOOLEAN p_name_eq(const char *a, const char *b) {
    while (*a && *b) { if (p_lower(*a) != p_lower(*b)) return FALSE; ++a; ++b; }
    return *a == *b;
}

static void p_basename(const char *path, char *out, size_t cap) {
    const char *b = path;
    for (const char *q = path; *q; ++q) if (*q == '/' || *q == '\\') b = q + 1;
    size_t i = 0;
    while (b[i] && i + 1 < cap) { out[i] = b[i]; ++i; }
    out[i] = 0;
}

static P_PFILE *p_pfile_find(const char *name) {
    for (unsigned i = 0; i < P_PERSIST_MAX_FILES; ++i)
        if (g_pfiles[i].used && p_name_eq(g_pfiles[i].name, name)) return &g_pfiles[i];
    return NULL;
}

static P_PFILE *p_pfile_create(const char *name) {
    for (unsigned i = 0; i < P_PERSIST_MAX_FILES; ++i) {
        if (!g_pfiles[i].used) {
            P_PFILE *f = &g_pfiles[i];
            memset(f, 0, sizeof(*f));
            f->used = TRUE;
            size_t n = 0;
            while (name[n] && n + 1 < sizeof(f->name)) { f->name[n] = name[n]; ++n; }
            f->name[n] = 0;
            return f;
        }
    }
    return NULL;
}

static void p_pfile_free_entry(P_PFILE *f) {
    if (f->data) ExFreePoolWithTag(f->data, P_TAG);
    memset(f, 0, sizeof(*f));
}

static void p_persist_wpath(const char *name, WCHAR *out, size_t cap) {
    static const WCHAR kDir[] = P_PERSIST_DIR;
    size_t i = 0;
    for (const WCHAR *q = kDir; *q && i + 1 < cap; ++q) out[i++] = *q;
    for (const char *q = name; *q && i + 1 < cap; ++q) out[i++] = (WCHAR)(uint8_t)*q;
    out[i] = 0;
}

static void p_state_wpath(const char *name, WCHAR *out, size_t cap) {
    static const WCHAR kDir[] = P_STATE_DIR;
    size_t i = 0;
    for (const WCHAR *q = kDir; *q && i + 1 < cap; ++q) out[i++] = *q;
    for (const char *q = name; *q && i + 1 < cap; ++q) out[i++] = (WCHAR)(uint8_t)*q;
    out[i] = 0;
}

/* Write one whole file to goodix_state\<name>.  Used by p_state_flush_all(). */
static NTSTATUS p_state_write_file(const char *name, const uint8_t *data, uint32_t size) {
    WCHAR wpath[240];
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE h = NULL;
    p_state_wpath(name, wpath, sizeof(wpath) / sizeof(wpath[0]));
    RtlInitUnicodeString(&us, wpath);
    InitializeObjectAttributes(&oa, &us, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS st = ZwCreateFile(&h, GENERIC_WRITE | SYNCHRONIZE, &oa, &iosb, NULL,
                               FILE_ATTRIBUTE_NORMAL, 0, FILE_OVERWRITE_IF,
                               FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH |
                               FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st) || !h) return st;
    uint32_t off = 0;
    while (off < size) {
        ULONG chunk = (size - off) > 65536U ? 65536U : (ULONG)(size - off);
        LARGE_INTEGER bo;
        bo.QuadPart = (LONGLONG)off;
        st = ZwWriteFile(h, NULL, NULL, NULL, &iosb, (PVOID)(data + off), chunk, &bo, NULL);
        if (!NT_SUCCESS(st) || iosb.Information == 0) break;
        off += (uint32_t)iosb.Information;
    }
    if (NT_SUCCESS(st) && size != 0U && off != size) st = STATUS_UNSUCCESSFUL;
    if (NT_SUCCESS(st)) (void)ZwFlushBuffersFile(h, &iosb);
    ZwClose(h);
    return st;
}

static void p_state_delete(const char *name) {
    WCHAR wpath[240];
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE h = NULL;
    p_state_wpath(name, wpath, sizeof(wpath) / sizeof(wpath[0]));
    RtlInitUnicodeString(&us, wpath);
    InitializeObjectAttributes(&oa, &us, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS st = ZwCreateFile(&h, DELETE | SYNCHRONIZE, &oa, &iosb, NULL,
                               FILE_ATTRIBUTE_NORMAL,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT |
                               FILE_DELETE_ON_CLOSE | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (NT_SUCCESS(st) && h) ZwClose(h);
}

/* Find (or load from disk) a persist file by full path or bare name. */
static P_PFILE *p_pfile_get(const char *path) {
    char name[P_PERSIST_NAME_MAX];
    p_basename(path, name, sizeof(name));
    if (!name[0]) return NULL;
    P_PFILE *f = p_pfile_find(name);
    if (f) return f;
    WCHAR wpath[240];
    uint8_t *buf = NULL;
    size_t sz = 0;
    NTSTATUS st;
    p_state_wpath(name, wpath, sizeof(wpath) / sizeof(wpath[0]));
    st = ws_read_file_alloc(wpath, P_TAG, &buf, &sz);
    if (NT_SUCCESS(st) && buf && sz) {
        p_log_kvstr("state load ", name, (int64_t)sz, 0);
    } else {
        p_persist_wpath(name, wpath, sizeof(wpath) / sizeof(wpath[0]));
        st = ws_read_file_alloc(wpath, P_TAG, &buf, &sz);
    }
    if (!NT_SUCCESS(st) || !buf || !sz) return NULL;
    f = p_pfile_create(name);
    if (!f) { ExFreePoolWithTag(buf, P_TAG); return NULL; }
    f->data = buf;
    f->size = (uint32_t)sz;
    f->cap = (uint32_t)sz;
    return f;
}

static BOOLEAN p_pfile_reserve(P_PFILE *f, uint32_t need) {
    if (need <= f->cap) return TRUE;
    uint32_t cap = f->cap ? f->cap : 4096U;
    while (cap < need) cap = (cap > 0x40000000U) ? need : cap * 2U;
    uint8_t *nb = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, cap, P_TAG);
    if (!nb) return FALSE;
    if (f->data && f->size) memcpy(nb, f->data, f->size);
    if (f->data) ExFreePoolWithTag(f->data, P_TAG);
    f->data = nb;
    f->cap = cap;
    return TRUE;
}

static BOOLEAN p_pfile_write(P_PFILE *f, uint32_t off, const uint8_t *src, uint32_t len) {
    if (off > 0x00400000U || len > 0x00400000U || off + len > 0x00800000U) return FALSE;
    if (!p_pfile_reserve(f, off + len)) return FALSE;
    if (len) memcpy(f->data + off, src, len);
    if (off + len > f->size) f->size = off + len;
    f->dirty = TRUE;
    return TRUE;
}

static void p_store_cleanup(void) {
    for (unsigned i = 0; i < P_PERSIST_MAX_FILES; ++i)
        if (g_pfiles[i].used) p_pfile_free_entry(&g_pfiles[i]);
    memset(g_pfds, 0, sizeof(g_pfds));
}

static int32_t p_pfd_open(P_PFILE *f, uint32_t flags) {
    for (unsigned i = 0; i < P_PERSIST_MAX_FDS; ++i) {
        if (!g_pfds[i].used) {
            g_pfds[i].used = TRUE;
            g_pfds[i].file = (int32_t)(f - g_pfiles);
            g_pfds[i].off = 0;
            g_pfds[i].flags = flags;
            if (flags & 0x200U) { f->size = 0; f->dirty = TRUE; } /* O_TRUNC */
            return (int32_t)(i + 3U);
        }
    }
    return -1;
}

static P_PFD *p_pfd_get(int32_t fd) {
    if (fd < 3) return NULL;
    unsigned i = (unsigned)(fd - 3);
    if (i >= P_PERSIST_MAX_FDS || !g_pfds[i].used) return NULL;
    return &g_pfds[i];
}

static void p_log_kvstr(const char *prefix, const char *str, int64_t v1, uint64_t v2) {
    char line[320];
    size_t pos = 0;
    ws_append_str(line, sizeof(line), &pos, prefix);
    ws_append_str(line, sizeof(line), &pos, str ? str : "?");
    ws_append_str(line, sizeof(line), &pos, " v=");
    ws_append_i64(line, sizeof(line), &pos, v1);
    ws_append_str(line, sizeof(line), &pos, " aux=0x");
    ws_append_u64(line, sizeof(line), &pos, v2, 1);
    ws_append_str(line, sizeof(line), &pos, "\r\n");
    p_log(line);
}

static void p_fs_log_budgeted(const char *prefix, const char *path, int64_t v1, uint64_t v2) {
    if (g_fs_log_budget == 0U) return;
    g_fs_log_budget--;
    p_log_kvstr(prefix, path, v1, v2);
}

/* Persist every in-memory file modified by the TA to goodix_state\. */
static void p_state_flush_all(const char *tag) {
    unsigned files = 0, fail = 0;
    uint64_t bytes = 0;
    for (unsigned i = 0; i < P_PERSIST_MAX_FILES; ++i) {
        P_PFILE *f = &g_pfiles[i];
        if (!f->used || !f->dirty) continue;
        files++;
        NTSTATUS st = p_state_write_file(f->name, f->data, f->size);
        if (NT_SUCCESS(st)) {
            f->dirty = FALSE;
            bytes += f->size;
            p_log_kvstr("state write ", f->name, (int64_t)f->size, 0);
        } else {
            fail++;
            p_log_kvstr("state write FAIL ", f->name, (int64_t)f->size,
                        (uint64_t)(uint32_t)st);
        }
    }
    p_log_kvstr("state flush ", tag, (int64_t)files,
                ((uint64_t)fail << 32) | (bytes & 0xFFFFFFFFU));
}

/* listener 10: plain file service (20 KiB shared buffer) */
static void p_fs_dispatch(void) {
    uint8_t *b = (uint8_t *)g_fs_buf.va;
    uint32_t op = 0;
    memcpy(&op, b, 4);
    int32_t res = -1;
    g_fs_errno = 0;
    switch (op) {
    case 0x202: { /* open */
        char path[257];
        memcpy(path, b + 4, 256);
        path[256] = 0;
        uint32_t flags = 0;
        memcpy(&flags, b + 260, 4);
        char base[P_PERSIST_NAME_MAX];
        p_basename(path, base, sizeof(base));
        P_PFILE *f = p_pfile_get(path);
        if (!f && (flags & 0x40U) && base[0]) f = p_pfile_create(base);
        if (!f) {
            res = -1;
            g_fs_errno = 2; /* ENOENT */
            p_fs_log_budgeted("fs open FAIL ", path, (int64_t)flags, 2);
        } else {
            int32_t fd = p_pfd_open(f, flags);
            if (fd < 0) { res = -1; g_fs_errno = 24; /* EMFILE */ }
            else {
                res = fd;
                if (!f->logged) {
                    f->logged = TRUE;
                    p_log_kvstr("fs open OK ", path, (int64_t)flags, (uint64_t)f->size);
                }
            }
        }
        memcpy(b, &op, 4);
        memcpy(b + 4, &res, 4);
        break;
    }
    case 0x207: { /* read: req +4 fd, +8 count; reply +4 data, +20004 bytes */
        int32_t fd = 0; uint32_t count = 0;
        memcpy(&fd, b + 4, 4);
        memcpy(&count, b + 8, 4);
        P_PFD *d = p_pfd_get(fd);
        if (count > 20000U) count = 20000U;
        int32_t n = -1;
        if (!d) { g_fs_errno = 9; }
        else {
            P_PFILE *f = &g_pfiles[d->file];
            if (!f->used) { g_fs_errno = 9; }
            else {
                uint32_t avail = (d->off < f->size) ? (f->size - d->off) : 0U;
                uint32_t rn = (count < avail) ? count : avail;
                if (rn) memcpy(b + 4, f->data + d->off, rn);
                d->off += rn;
                n = (int32_t)rn;
            }
        }
        memcpy(b, &op, 4);
        memcpy(b + 20004, &n, 4);
        break;
    }
    case 0x208: { /* write: req +4 fd, +8 data, +20008 count; reply +4 bytes */
        int32_t fd = 0; uint32_t count = 0;
        memcpy(&fd, b + 4, 4);
        memcpy(&count, b + 20008, 4);
        res = -1;
        P_PFD *d = p_pfd_get(fd);
        if (!d) { g_fs_errno = 9; }
        else if (count > 20000U) { g_fs_errno = 22; }
        else {
            P_PFILE *f = &g_pfiles[d->file];
            if (!p_pfile_write(f, d->off, b + 8, count)) { g_fs_errno = 28; /* ENOSPC */ }
            else { d->off += count; res = (int32_t)count; }
        }
        if (g_fs_log_budget) {
            g_fs_log_budget--;
            p_log_kv("fs write fd=", fd, ((uint64_t)count << 32) | (uint32_t)res);
        }
        memcpy(b, &op, 4);
        memcpy(b + 4, &res, 4);
        break;
    }
    case 0x209: { /* close */
        int32_t fd = 0; memcpy(&fd, b + 4, 4);
        P_PFD *d = p_pfd_get(fd);
        if (d) { memset(d, 0, sizeof(*d)); res = 0; }
        else { g_fs_errno = 9; res = -1; }
        memcpy(b, &op, 4); memcpy(b + 4, &res, 4);
        break;
    }
    case 0x20a: { /* lseek: +4 fd, +8 offset, +12 whence */
        int32_t fd = 0, off = 0; uint32_t whence = 0;
        memcpy(&fd, b + 4, 4); memcpy(&off, b + 8, 4); memcpy(&whence, b + 12, 4);
        P_PFD *d = p_pfd_get(fd);
        if (!d) { g_fs_errno = 9; res = -1; }
        else {
            P_PFILE *f = &g_pfiles[d->file];
            int64_t npos = (whence == 1) ? (int64_t)d->off + off
                          : (whence == 2) ? (int64_t)f->size + off : off;
            if (npos < 0 || npos > 0x7FFFFFFF) { g_fs_errno = 22; res = -1; }
            else { d->off = (uint32_t)npos; res = (int32_t)npos; }
        }
        memcpy(b, &op, 4); memcpy(b + 4, &res, 4);
        break;
    }
    case 0x20c: case 0x213: { /* unlink / remove */
        char path[257]; memcpy(path, b + 4, 256); path[256] = 0;
        P_PFILE *f = p_pfile_get(path);
        if (f) { p_pfile_free_entry(f); res = 0; }
        else { g_fs_errno = 2; res = -1; }
        {
            char rbase[P_PERSIST_NAME_MAX];
            p_basename(path, rbase, sizeof(rbase));
            if (rbase[0]) p_state_delete(rbase);
        }
        p_fs_log_budgeted("fs remove ", path, res, (uint64_t)g_fs_errno);
        memcpy(b, &op, 4); memcpy(b + 4, &res, 4);
        break;
    }
    case 0x216: { /* fsync */
        int32_t fd = 0; memcpy(&fd, b + 4, 4);
        res = p_pfd_get(fd) ? 0 : -1;
        if (res < 0) g_fs_errno = 9;
        memcpy(b, &op, 4); memcpy(b + 4, &res, 4);
        break;
    }
    case 0x21c: { /* get last errno */
        int32_t e = (int32_t)g_fs_errno;
        memcpy(b, &op, 4); memcpy(b + 4, &e, 4);
        break;
    }
    case 0x210: case 0x217: case 0x20e: case 0x20f: case 0x203: case 0x204:
    case 0x205: case 0x206: case 0x20b: case 0x20d: case 0x211: case 0x212:
    case 0x214: case 0x218: case 0x219: case 0x21a: case 0x21b: case 0x21d:
    default:
        p_fs_log_budgeted("fs op(unhandled) ", "", (int64_t)op, 0);
        g_fs_errno = 22;
        memcpy(b, &op, 4);
        res = -1;
        memcpy(b + 4, &res, 4);
        break;
    }
    p_flush(g_fs_buf.va, g_fs_buf.size);
}

/* listener 28672: GPFS sealed-object store (516096-byte shared buffer) */
static void p_gpfs_dispatch(void) {
    uint8_t *b = (uint8_t *)g_gpfs_buf.va;
    uint32_t op = 0;
    memcpy(&op, b, 4);
    int32_t st = 0;
    uint32_t n = 0;
    if (op == 12U) { /* GPFS_VERSION */
        int32_t status = 0;
        uint32_t ver = 2U;
        memcpy(b, &op, 4); memcpy(b + 4, &status, 4); memcpy(b + 8, &ver, 4);
        p_fs_log_budgeted("gpfs version query", "", 2, 0);
        p_flush(g_gpfs_buf.va, g_gpfs_buf.size);
        return;
    }
    char name[257];
    memcpy(name, b + 4, 256);
    name[256] = 0;
    char base[P_PERSIST_NAME_MAX];
    p_basename(name, base, sizeof(base));
    switch (op & 3U) {
    case 0U: { /* read: +260 offset, +264 length; reply +4 st, +8 n, +12 data */
        int32_t off = 0; uint32_t len = 0;
        memcpy(&off, b + 260, 4);
        memcpy(&len, b + 264, 4);
        if (off < 0 || !base[0]) { st = 22; break; }
        P_PFILE *f = p_pfile_get(base);
        if (!f) { st = 2; p_fs_log_budgeted("gpfs read MISS ", name, off, len); break; }
        if (len > 512000U) len = 512000U;
        if (len > P_GPFS_BUF_BYTES - 12U) len = P_GPFS_BUF_BYTES - 12U;
        uint32_t avail = ((uint32_t)off < f->size) ? (f->size - (uint32_t)off) : 0U;
        if (len > avail) len = avail;
        if (len) memcpy(b + 12, f->data + off, len);
        n = len;
        p_fs_log_budgeted("gpfs read ", name, off, ((uint64_t)n << 32) | f->size);
        break;
    }
    case 1U: { /* write: +260 offset, +264 length, +268 backup, +272 data */
        int32_t off = 0; uint32_t len = 0, backup = 0;
        memcpy(&off, b + 260, 4);
        memcpy(&len, b + 264, 4);
        memcpy(&backup, b + 268, 4);
        /* Log every write request BEFORE validation: a rejected write must not
         * disappear silently.  v15 used the 512000-byte READ clamp here, which
         * rejected larger fingerprint-template writes with EINVAL and made the
         * TA report 1037 (GF_ERROR_WRITE_SECURE_OBJECT_FAILED).  The write
         * request can carry up to 516096 - 272 = 515824 bytes. */
        p_fs_log_budgeted("gpfs write req ", name, (int64_t)len,
                          ((uint64_t)(uint32_t)off << 32) | backup);
        if (off < 0 || len > P_GPFS_WRITE_MAX || !base[0]) {
            p_fs_log_budgeted("gpfs write REJECT ", name, (int64_t)len,
                              ((uint64_t)(uint32_t)off << 32) | (uint32_t)P_GPFS_WRITE_MAX);
            st = 22;
            break;
        }
        P_PFILE *f = p_pfile_find(base);
        if (backup && f && f->size) {
            char bak[P_PERSIST_NAME_MAX + 5];
            size_t i = 0;
            while (base[i] && i + 5 < sizeof(bak)) { bak[i] = base[i]; ++i; }
            bak[i] = 0;
            size_t j = i;
            bak[j++] = '.'; bak[j++] = 'b'; bak[j++] = 'a'; bak[j++] = 'k'; bak[j] = 0;
            P_PFILE *bf = p_pfile_find(bak);
            if (!bf) bf = p_pfile_create(bak);
            if (bf) {
                bf->size = 0;
                (void)p_pfile_write(bf, 0, f->data, f->size);
            }
        }
        if (!f) f = p_pfile_create(base);
        if (!f) { st = 28; break; }
        if (!p_pfile_write(f, (uint32_t)off, b + 272, len)) { st = 28; break; }
        n = len;
        p_fs_log_budgeted("gpfs write ", name, off, ((uint64_t)n << 32) | backup);
        break;
    }
    case 2U: { /* delete */
        P_PFILE *f = p_pfile_get(base);
        if (f) { p_pfile_free_entry(f); st = 0; }
        else st = 2;
        if (base[0]) p_state_delete(base);
        p_fs_log_budgeted("gpfs delete ", name, st, 0);
        break;
    }
    default: { /* rename (op 3, 7, 11): old at +4, new at +260 */
        char nname[257];
        memcpy(nname, b + 260, 256);
        nname[256] = 0;
        char nbase[P_PERSIST_NAME_MAX];
        p_basename(nname, nbase, sizeof(nbase));
        P_PFILE *f = p_pfile_get(base);
        if (!f || !nbase[0]) { st = 2; break; }
        P_PFILE *g = p_pfile_find(nbase);
        if (g && g != f) p_pfile_free_entry(g);
        size_t i = 0;
        while (nbase[i] && i + 1 < sizeof(f->name)) { f->name[i] = nbase[i]; ++i; }
        f->name[i] = 0;
        f->dirty = TRUE;
        if (base[0]) p_state_delete(base);
        st = 0;
        p_fs_log_budgeted("gpfs rename ", name, st, 0);
        break;
    }
    }
    memcpy(b, &op, 4);
    memcpy(b + 4, &st, 4);
    memcpy(b + 8, &n, 4);
    p_flush(g_gpfs_buf.va, g_gpfs_buf.size);
}

static int p_invoke(uint32_t cxt, uint32_t op,
                    const struct qtee_buf_desc *ib, unsigned nib,
                    const struct qtee_buf_desc *ob, unsigned nob, uint32_t *ob_sizes,
                    const uint32_t *io, unsigned nio, uint32_t *oo, unsigned noo,
                    uint32_t *qres_out);

/* Open a QTEE listener-registration object and register one service. */
static BOOLEAN p_listener_register_one(uint32_t *handle, uint32_t service, uint32_t cbo_id,
                                       uint32_t mem_id, const char *tag) {
    uint32_t qres = 0;
    if (!*handle) {
        const uint32_t uid = QTEE_UID_REG_LISTENER_CBO;
        const struct qtee_buf_desc ib = { &uid, NULL, sizeof(uid) };
        int rc = p_invoke(g.client_env, QTEE_CLIENT_ENV_OP_OPEN, &ib, 1, NULL, 0, NULL,
                          NULL, 0, handle, 1, &qres);
        p_log_kv("listener cbo open rc=", rc, ((uint64_t)qres << 32) | *handle);
        if (rc != 0 || !*handle) { *handle = 0; return FALSE; }
        p_log_kvstr("listener cbo tag=", tag, *handle, qres);
    }
    const uint32_t svc = service;
    const struct qtee_buf_desc ib2 = { &svc, NULL, sizeof(svc) };
    const uint32_t io[2] = { cbo_id, mem_id };
    qres = 0;
    int rrc = p_invoke(*handle, QTEE_REG_CBO_OP_REGISTER, &ib2, 1, NULL, 0, NULL,
                       io, 2, NULL, 0, &qres);
    p_log_kvstr("listener register ", tag, service, ((uint64_t)qres << 32) | (uint32_t)rrc);
    return rrc == 0;
}

static BOOLEAN p_fs_services_init(void) {
    if (!g.client_env) return FALSE;
    if (!p_alloc(&g_fs_buf, P_FS_BUF_BYTES)) { p_log("alloc fs_buf FAIL\r\n"); return FALSE; }
    if (!p_alloc(&g_gpfs_buf, P_GPFS_BUF_BYTES)) { p_log("alloc gpfs_buf FAIL\r\n"); return FALSE; }
    if (g.shm_enabled && (!p_register_shm(&g_fs_buf) || !p_register_shm(&g_gpfs_buf))) {
        p_log_kv("fs shm register FAIL err=", g.last_err, 0);
        return FALSE;
    }
    g_fs_log_budget = 400U;
    BOOLEAN a = p_listener_register_one(&g_fs_handle, P_FS_SERVICE_ID, P_FS_CBO_ID, P_FS_MEM_ID, "fs");
    BOOLEAN b = p_listener_register_one(&g_gpfs_handle, P_GPFS_SERVICE_ID, P_GPFS_CBO_ID,
                                        P_GPFS_MEM_ID, "gpfs");
    g_fs_registered = a || b;
    p_log_kv("fs services init fs=", a ? 1 : 0, ((uint64_t)(b ? 1 : 0) << 32) | g_fs_registered);
    return g_fs_registered;
}

static void p_callback(void) {
    struct qtee_msg_callback *cb = (struct qtee_msg_callback *)g.out_buf.va;
    const uint32_t cxt = cb->cxt;
    const uint32_t op = cb->op & QTEE_OP_MASK;
    const uint32_t counts = cb->counts;
    const unsigned nib = qtee_num_ib(counts);
    const unsigned nob = qtee_num_ob(counts);
    const unsigned nio = qtee_num_io(counts);
    const unsigned noo = qtee_num_oo(counts);

    uint32_t result = QTEE_MSG_ERROR_INVALID;
    if (op == QTEE_OP_RETAIN || op == QTEE_OP_RELEASE) {
        result = QTEE_MSG_OK;
    } else if (cxt == QTEE_OBJ_PRIMORDIAL) {
        if (op == QTEE_PRIM_OP_MAP_REGION && nob >= 1U && nio >= 1U && noo >= 1U) {
            const uint32_t off = cb->args[nib].b.offset;
            const uint32_t sz = cb->args[nib].b.size;
            const uint32_t mem_obj = cb->args[nib + nob].o;
            P_DMA *dma = NULL; uint32_t map_id = 0;
            if (mem_obj == P_RPMB_MEM_ID)          { dma = &g_rpmb_buf; map_id = P_RPMB_MAP_ID; }
            else if (mem_obj == P_FS_MEM_ID)       { dma = &g_fs_buf;   map_id = P_FS_MAP_ID; }
            else if (mem_obj == P_GPFS_MEM_ID)     { dma = &g_gpfs_buf; map_id = P_GPFS_MAP_ID; }
            else if (mem_obj == P_MEM_PAYLOAD_ID)  { dma = &g.payload;  map_id = P_MAP_PAYLOAD_ID; }
            else if (mem_obj == P_MEM_CARVEOUT_ID) { dma = &g.carveout; map_id = P_MAP_CARVEOUT_ID; }
            else if (mem_obj == P_MEM_TA_ID)       { dma = &g.ta_buf;   map_id = P_MAP_TA_ID; }
            if (dma && dma->va && off <= P_OUTBUF_BYTES &&
                sizeof(struct qtee_mapping_info) <= sz && sz <= P_OUTBUF_BYTES - off) {
                struct qtee_mapping_info info;
                info.paddr = dma->pa;
                info.len = dma->size;
                info.perms = QCOM_SCM_PERM_RW;
                memcpy((uint8_t *)g.out_buf.va + off, &info, sizeof(info));
                cb->args[nib].b.size = sizeof(info);
                cb->args[nib + nob + nio].o = map_id;
                result = QTEE_MSG_OK;
            } else {
                p_log_kv("GoodixFod: MAP_REGION unknown mem=0x", mem_obj, ((uint64_t)cxt << 32) | op);
            }
        } else if (op == QTEE_PRIM_OP_YIELD) {
            ws_sleep_ms(1);
            result = QTEE_MSG_OK;
        } else if (op == QTEE_PRIM_OP_SLEEP) {
            if (nib >= 1U && cb->args[0].b.size >= 4U && cb->args[0].b.offset <= P_OUTBUF_BYTES - 4U) {
                uint32_t ms = 0;
                memcpy(&ms, (const uint8_t *)g.out_buf.va + cb->args[0].b.offset, 4U);
                if (ms > 5000U) ms = 5000U;
                ws_sleep_ms(ms);
                result = QTEE_MSG_OK;
            }
        } else {
            p_log_kv("GoodixFod: prim cb op=", op, cxt);
        }
    } else if (cxt == P_RPMB_CBO_ID) {
        if (op == QTEE_CBO_OP_REQUEST) {
            p_rpmb_dispatch();
            for (unsigned i = 0; i < nob; ++i) {
                const uint32_t off = cb->args[nib + i].b.offset;
                const uint32_t sz = cb->args[nib + i].b.size;
                if (off <= P_OUTBUF_BYTES && sz <= P_OUTBUF_BYTES - off && sz) {
                    memset((uint8_t *)g.out_buf.va + off, 0, sz);
                }
                cb->args[nib + i].b.size = (sz == 4U) ? 4U : 0U;
            }
            for (unsigned i = 0; i < noo; ++i)
                cb->args[nib + nob + nio + i].o = QTEE_OBJ_NULL;
            result = QTEE_MSG_OK;
        } else if (op == QTEE_CBO_OP_WAIT) {
            result = QTEE_MSG_OK;
        }
    } else if (cxt == P_FS_CBO_ID || cxt == P_GPFS_CBO_ID) {
        if (op == QTEE_CBO_OP_REQUEST) {
            if (cxt == P_FS_CBO_ID) p_fs_dispatch();
            else p_gpfs_dispatch();
            for (unsigned i = 0; i < nob; ++i) {
                const uint32_t off = cb->args[nib + i].b.offset;
                const uint32_t sz = cb->args[nib + i].b.size;
                if (off <= P_OUTBUF_BYTES && sz <= P_OUTBUF_BYTES - off && sz) {
                    memset((uint8_t *)g.out_buf.va + off, 0, sz);
                }
                cb->args[nib + i].b.size = (sz == 4U) ? 4U : 0U;
            }
            for (unsigned i = 0; i < noo; ++i)
                cb->args[nib + nob + nio + i].o = QTEE_OBJ_NULL;
            result = QTEE_MSG_OK;
        } else if (op == QTEE_CBO_OP_WAIT) {
            result = QTEE_MSG_OK;
        }
    } else {
        /* Any listener/callback object we did not register: just record it. */
        p_log_kv("GoodixFod: TA callback cxt=0x", cxt, ((uint64_t)op << 32) | counts);
        if (op == QTEE_CBO_OP_WAIT) result = QTEE_MSG_OK;
    }

    if (result != QTEE_MSG_OK) {
        p_log_kv("GoodixFod: unhandled cb cxt=0x", cxt, ((uint64_t)op << 32) | counts);
    }
    cb->result = result;
}

static int p_invoke(uint32_t cxt, uint32_t op,
                    const struct qtee_buf_desc *ib, unsigned nib,
                    const struct qtee_buf_desc *ob, unsigned nob, uint32_t *ob_sizes,
                    const uint32_t *io, unsigned nio, uint32_t *oo, unsigned noo,
                    uint32_t *qres_out) {
    const uint32_t used = qtee_pack_invoke(g.in_buf.va, P_INBUF_BYTES,
                                           cxt, op, ib, nib, ob, nob, io, nio, noo);
    if (!used) return -1;
    const uint32_t in_size = (used + 4095U) & ~4095U;
    memset(g.out_buf.va, 0, P_OUTBUF_BYTES);
    p_flush(g.in_buf.va, in_size);
    p_flush(g.out_buf.va, P_OUTBUF_BYTES);

    const uint32_t inv_args = qcom_scm_args4(4, QCOM_SCM_ARG_RW, QCOM_SCM_ARG_VAL,
                                             QCOM_SCM_ARG_RW, QCOM_SCM_ARG_VAL);
    const uint32_t cb_args = qcom_scm_args4(2, QCOM_SCM_ARG_RW, QCOM_SCM_ARG_VAL, 0, 0);
    P_SCM_RES r = p_scm(QCOM_SCM_FN_QTEE_INVOKE, inv_args,
                        g.in_buf.pa, in_size, g.out_buf.pa, P_OUTBUF_BYTES);
    /* File-service requests arrive as QTEE callbacks: the TA's ~8 MB of
     * calibration objects can take hundreds of listener round trips in a
     * single command.  The old 512 limit was sized for Gatekeeper/RPMB only. */
    for (unsigned iter = 0; iter < 8192U; ++iter) {
        p_flush(g.out_buf.va, P_OUTBUF_BYTES);
        if (r.x0 != 0) { g.last_err = (int32_t)r.x0; return -2; }
        if (r.x1 != QTEE_RES_INBOUND_REQ) {
            p_flush(g.in_buf.va, in_size);
            if (qres_out) *qres_out = (uint32_t)r.x2;
            if (r.x2 != QTEE_MSG_OK) { g.last_qres = (uint32_t)r.x2; return -3; }
            return qtee_unpack_invoke(g.in_buf.va, in_size, ob, nob, ob_sizes, oo, noo) == 0 ? 0 : -4;
        }
        p_callback();
        p_flush(g.out_buf.va, P_OUTBUF_BYTES);
        r = p_scm(QCOM_SCM_FN_QTEE_CB_RSP, cb_args, g.out_buf.pa, P_OUTBUF_BYTES, 0, 0);
    }
    p_log("GoodixFod: callback loop limit reached (8192)\r\n");
    return -5;
}

static BOOLEAN p_rpmb_listener_register(void) {
    uint32_t qres = 0;
    if (!g.client_env) return FALSE;
    if (!g_rpmb_inited || !g_rpmb_handle) (void)p_rpmb_init_device();
    if (!g_rpmb_cbo) {
        const uint32_t uid = QTEE_UID_REG_LISTENER_CBO;
        const struct qtee_buf_desc ib = { &uid, NULL, sizeof(uid) };
        int rc = p_invoke(g.client_env, QTEE_CLIENT_ENV_OP_OPEN, &ib, 1, NULL, 0, NULL,
                          NULL, 0, &g_rpmb_cbo, 1, &qres);
        p_log_kv("rpmb reg_cbo open rc=", rc, ((uint64_t)qres << 32) | g_rpmb_cbo);
        if (rc != 0 || !g_rpmb_cbo) { g_rpmb_cbo = 0; return FALSE; }
    }
    const uint32_t svc = QTEE_RPMB_SERVICE_ID;
    const struct qtee_buf_desc ib2 = { &svc, NULL, sizeof(svc) };
    const uint32_t io[2] = { P_RPMB_CBO_ID, P_RPMB_MEM_ID };
    qres = 0;
    int rrc = p_invoke(g_rpmb_cbo, QTEE_REG_CBO_OP_REGISTER, &ib2, 1, NULL, 0, NULL,
                       io, 2, NULL, 0, &qres);
    p_log_kv("rpmb listener register rc=", rrc, qres);
    return rrc == 0;
}

static BOOLEAN p_release_obj_named(uint32_t *obj, const char *tag);

static void p_rpmb_listener_release(void) {
    (void)p_release_obj_named(&g_rpmb_cbo, "rpmb_cbo");
}

/* keymaster64 raw send (same layout as sheng's km_send / QSEECom_send_cmd) */
static int p_km_send(const void *req, uint32_t req_len, void *rsp, uint32_t rsp_len,
                     uint32_t *rsp_out_len) {
    if (rsp_out_len) *rsp_out_len = 0;
    if (!g_km_app || !g_km_shared) return -22;
    if (req_len >= P_KM_SHARED_BYTES) return -22;
    uint8_t *shared = g_km_shared;
    memset(shared, 0, P_KM_SHARED_BYTES);
    uint32_t rsp_off = (req_len + 3U) & ~3U;
    if (rsp_len > P_KM_SHARED_BYTES - rsp_off) rsp_len = P_KM_SHARED_BYTES - rsp_off;
    memcpy(shared, req, req_len);
    uint8_t *shared_rsp = shared + rsp_off;
    uint32_t is64 = 1U;
    uint8_t empty = 0U;
    const struct qtee_buf_desc ib[4] = {
        { shared, NULL, req_len },
        { shared_rsp, NULL, rsp_len },
        { &empty, NULL, 0U },
        { &is64, NULL, sizeof(is64) },
    };
    const struct qtee_buf_desc ob[2] = {
        { NULL, shared, req_len },
        { NULL, shared_rsp, rsp_len },
    };
    const uint32_t io[4] = { QTEE_OBJ_NULL, QTEE_OBJ_NULL, QTEE_OBJ_NULL, QTEE_OBJ_NULL };
    uint32_t ob_sizes[2] = { 0, 0 };
    uint32_t qres = 0;
    int rc = p_invoke(g_km_app, QTEE_COMPAT_OP_SEND_REQ, ib, 4, ob, 2, ob_sizes,
                      io, 4, NULL, 0, &qres);
    if (rc == 0) {
        uint32_t n = ob_sizes[1] < rsp_len ? ob_sizes[1] : rsp_len;
        if (n && rsp) memcpy(rsp, shared_rsp, n);
        if (rsp_out_len) *rsp_out_len = n;
    }
    return rc;
}

/* ---- minimal CBOR helpers (same encoding as sheng's QteeFpc.c) ---- */
static size_t p_cbor_put_hdr(uint8_t *out, uint8_t major, uint64_t val) {
    uint8_t m = (uint8_t)(major << 5);
    if (val < 24U) { out[0] = (uint8_t)(m | val); return 1; }
    if (val <= 0xFFU) { out[0] = (uint8_t)(m | 24U); out[1] = (uint8_t)val; return 2; }
    if (val <= 0xFFFFU) { out[0] = (uint8_t)(m | 25U); out[1] = (uint8_t)(val >> 8); out[2] = (uint8_t)val; return 3; }
    if (val <= 0xFFFFFFFFULL) {
        out[0] = (uint8_t)(m | 26U);
        out[1] = (uint8_t)(val >> 24); out[2] = (uint8_t)(val >> 16);
        out[3] = (uint8_t)(val >> 8); out[4] = (uint8_t)val;
        return 5;
    }
    out[0] = (uint8_t)(m | 27U);
    for (int i = 0; i < 8; ++i) out[1 + i] = (uint8_t)(val >> (56 - i * 8));
    return 9;
}

static int p_cbor_read_hdr(const uint8_t *buf, size_t len, size_t *pos, uint8_t *major, uint64_t *val) {
    if (*pos >= len) return -1;
    uint8_t b = buf[(*pos)++];
    *major = b >> 5;
    uint8_t ai = b & 0x1FU;
    if (ai < 24U) { *val = ai; return 0; }
    size_t n = (ai == 24U) ? 1 : (ai == 25U) ? 2 : (ai == 26U) ? 4 : (ai == 27U) ? 8 : 0;
    if (!n || *pos + n > len) return -1;
    uint64_t v = 0;
    for (size_t i = 0; i < n; ++i) v = (v << 8) | buf[(*pos)++];
    *val = v;
    return 0;
}

static const uint8_t kGkSecret[32] = {
    0x57,0x53,0x46,0x50,0x43,0x31,0x35,0x35,0x33,0x53,0x48,0x45,0x4E,0x47,0x57,0x49,
    0x4E,0x31,0x31,0x41,0x52,0x4D,0x36,0x34,0x47,0x4B,0x53,0x45,0x43,0x52,0x45,0x54
};

static BOOLEAN p_gk_enroll_handle(void) {
    if (g_gk_enrolled) return TRUE;
    uint8_t req[512];
    memset(req, 0, sizeof(req));
    size_t p = 4;
    uint32_t cmd = P_GATEKEEPER_ENROLL_COMMAND;
    memcpy(req, &cmd, 4U);
    p += p_cbor_put_hdr(req + p, 5, 2);
    p += p_cbor_put_hdr(req + p, 0, 3); p += p_cbor_put_hdr(req + p, 0, P_GK_USER_ID);
    p += p_cbor_put_hdr(req + p, 0, 8); p += p_cbor_put_hdr(req + p, 2, sizeof(kGkSecret));
    memcpy(req + p, kGkSecret, sizeof(kGkSecret)); p += sizeof(kGkSecret);

    uint32_t rsp_len = 0;
    int rc = p_km_send(req, (uint32_t)p, g_km_rsp, P_KM_RSP_BYTES, &rsp_len);
    p_log_kv("gk_enroll rc=", rc, rsp_len);
    if (rc != 0 || rsp_len < 8U) return FALSE;
    int32_t st = 0; uint32_t pay_len = 0;
    memcpy(&st, g_km_rsp, 4U); memcpy(&pay_len, g_km_rsp + 4, 4U);
    p_log_kv("gk_enroll st=", st, ((uint64_t)pay_len << 32) | rsp_len);
    if (st != 0 || pay_len > rsp_len - 8U) return FALSE;

    const uint8_t *b = g_km_rsp + 8;
    size_t pos = 0; uint8_t maj = 0; uint64_t cnt = 0;
    if (p_cbor_read_hdr(b, pay_len, &pos, &maj, &cnt) != 0 || maj != 5) {
        p_log("gk_enroll: bad CBOR map\r\n");
        return FALSE;
    }
    for (uint64_t i = 0; i < cnt; ++i) {
        uint64_t key = 0, val = 0; uint8_t km = 0, vm = 0;
        if (p_cbor_read_hdr(b, pay_len, &pos, &km, &key) != 0) break;
        if (p_cbor_read_hdr(b, pay_len, &pos, &vm, &val) != 0) break;
        if (key == 6 && vm == 2 && val <= sizeof(g_gk_handle) && val <= (uint64_t)(pay_len - pos)) {
            memcpy(g_gk_handle, b + pos, (size_t)val);
            g_gk_handle_len = (uint32_t)val;
            g_gk_enrolled = TRUE;
            break;
        }
        if (vm == 2 || vm == 3) {
            if (val > (uint64_t)(pay_len - pos)) break;
            pos += (size_t)val;
        }
    }
    p_log_kv("gk_enroll handle_len=", g_gk_handle_len, (uint64_t)cnt);
    return g_gk_enrolled;
}

static BOOLEAN p_gk_verify(uint64_t challenge, uint8_t hat[P_GATEKEEPER_HAT_SIZE]) {
    if (!g_gk_enrolled) return FALSE;
    uint8_t req[1024];
    memset(req, 0, sizeof(req));
    size_t p = 4;
    uint32_t cmd = P_GATEKEEPER_VERIFY_COMMAND;
    memcpy(req, &cmd, 4U);
    p += p_cbor_put_hdr(req + p, 5, 4);
    p += p_cbor_put_hdr(req + p, 0, 3); p += p_cbor_put_hdr(req + p, 0, P_GK_USER_ID);
    p += p_cbor_put_hdr(req + p, 0, 4); p += p_cbor_put_hdr(req + p, 0, challenge);
    p += p_cbor_put_hdr(req + p, 0, 6); p += p_cbor_put_hdr(req + p, 2, g_gk_handle_len);
    memcpy(req + p, g_gk_handle, g_gk_handle_len); p += g_gk_handle_len;
    p += p_cbor_put_hdr(req + p, 0, 9); p += p_cbor_put_hdr(req + p, 2, sizeof(kGkSecret));
    memcpy(req + p, kGkSecret, sizeof(kGkSecret)); p += sizeof(kGkSecret);

    uint32_t rsp_len = 0;
    int rc = p_km_send(req, (uint32_t)p, g_km_rsp, P_KM_RSP_BYTES, &rsp_len);
    p_log_kv("gk_verify rc=", rc, rsp_len);
    if (rc != 0 || rsp_len < 8U) return FALSE;
    int32_t st = 0; uint32_t pay_len = 0;
    memcpy(&st, g_km_rsp, 4U); memcpy(&pay_len, g_km_rsp + 4, 4U);
    p_log_kv("gk_verify st=", st, ((uint64_t)pay_len << 32) | rsp_len);
    if (st != 0 || pay_len > rsp_len - 8U) return FALSE;

    uint64_t ver = 0, ch = 0, uid = 0, aid = 0, atype = 0, ts = 0;
    uint8_t hmac[32];
    BOOLEAN got_hmac = FALSE;
    memset(hmac, 0, sizeof(hmac));
    const uint8_t *b = g_km_rsp + 8;
    size_t pos = 0; uint8_t maj = 0; uint64_t cnt = 0;
    if (p_cbor_read_hdr(b, pay_len, &pos, &maj, &cnt) != 0 || maj != 5) {
        p_log("gk_verify: bad CBOR map\r\n");
        return FALSE;
    }
    for (uint64_t i = 0; i < cnt; ++i) {
        uint64_t key = 0, val = 0; uint8_t km = 0, vm = 0;
        if (p_cbor_read_hdr(b, pay_len, &pos, &km, &key) != 0) break;
        if (p_cbor_read_hdr(b, pay_len, &pos, &vm, &val) != 0) break;
        if (vm == 0) {
            if (key == 11) ver = val;
            else if (key == 4) ch = val;
            else if (key == 12) uid = val;
            else if (key == 13) aid = val;
            else if (key == 14) atype = val;
            else if (key == 15) ts = val;
        } else if (vm == 2 || vm == 3) {
            if (val > (uint64_t)(pay_len - pos)) break;
            if (key == 16 && vm == 2 && val == 32U) {
                memcpy(hmac, b + pos, 32U);
                got_hmac = TRUE;
            }
            pos += (size_t)val;
        }
    }
    p_log_kv("gk_verify fields ver/ch=", ver, ch);
    p_log_kv("gk_verify uid/atype=", uid, atype);
    p_log_kv("gk_verify got_hmac=", got_hmac ? 1 : 0, ts);
    if (!got_hmac) return FALSE;

    memset(hat, 0, P_GATEKEEPER_HAT_SIZE);
    hat[0] = (uint8_t)ver;
    memcpy(hat + 1, &ch, 8U);
    memcpy(hat + 9, &uid, 8U);
    memcpy(hat + 17, &aid, 8U);
    uint32_t at32 = (uint32_t)atype;
    memcpy(hat + 25, &at32, 4U);
    memcpy(hat + 29, &ts, 8U);
    memcpy(hat + 37, hmac, 32U);
    return TRUE;
}

static int p_lookup(const char *name, uint32_t *app_out) {
    uint32_t nlen = 0;
    while (name[nlen]) ++nlen;
    uint32_t arch = 0, ob_sz = 0, qres = 0;
    const struct qtee_buf_desc ib[1] = { { name, NULL, nlen } };
    const struct qtee_buf_desc ob[1] = { { NULL, &arch, sizeof(arch) } };
    return p_invoke(g.app_loader, P_QTEE_LOOKUP, ib, 1, ob, 1, &ob_sz, NULL, 0, app_out, 1, &qres);
}

static BOOLEAN p_setup_buffers(void) {
    if (!p_alloc(&g.in_buf, P_INBUF_BYTES))  { p_log("alloc in_buf FAIL\r\n"); return FALSE; }
    if (!p_alloc(&g.out_buf, P_OUTBUF_BYTES)) { p_log("alloc out_buf FAIL\r\n"); return FALSE; }
    if (!p_alloc(&g.payload, P_PAYLOAD_BYTES)) { p_log("alloc payload FAIL\r\n"); return FALSE; }
    if (!p_alloc(&g.carveout, P_CARVEOUT_BYTES)) { p_log("alloc carveout FAIL\r\n"); return FALSE; }
    if (!p_alloc(&g_rpmb_buf, QTEE_RPMB_BUF_ALLOC)) { p_log("alloc rpmb_buf FAIL\r\n"); return FALSE; }
    if (!g_km_shared && !(g_km_shared = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, P_KM_SHARED_BYTES, P_TAG))) {
        p_log("alloc km_shared FAIL\r\n"); return FALSE;
    }
    if (!g_km_rsp && !(g_km_rsp = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, P_KM_RSP_BYTES, P_TAG))) {
        p_log("alloc km_rsp FAIL\r\n"); return FALSE;
    }
    if (!g_rpmb_scratch && !(g_rpmb_scratch = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, QTEE_RPMB_MAX_DATA_LEN, P_TAG))) {
        p_log("alloc rpmb_scratch FAIL\r\n"); return FALSE;
    }
    p_log("DMA buffers OK\r\n");

    if (!g.shm_probed) {
        P_SCM_RES en = p_scm(QCOM_SCM_FN_SHM_ENABLE, 0, 0, 0, 0, 0);
        if (en.x0 != 0) { p_log_kv("shm_enable FAIL x0=", en.x0, 0); return FALSE; }
        g.shm_enabled = (en.x1 != QCOM_SHM_BRIDGE_NOTSUPP) ? TRUE : FALSE;
        g.shm_probed = TRUE;
    }
    p_log_kv("shm_enabled=", g.shm_enabled, 0);
    if (g.shm_enabled) {
        if (!p_register_shm(&g.in_buf) || !p_register_shm(&g.out_buf) ||
            !p_register_shm(&g.payload) || !p_register_shm(&g.carveout) ||
            !p_register_shm(&g_rpmb_buf)) {
            p_log_kv("register_shm FAIL err=", g.last_err, 0);
            return FALSE;
        }
    }
    return TRUE;
}

static BOOLEAN p_open_loader(void) {
    uint32_t qres = 0;
    if (!g.client_env) {
        const uint32_t cred = QTEE_OBJ_NULL;
        if (p_invoke(QTEE_OBJ_ROOT, QTEE_ROOT_OP_REG_WITH_CRED, NULL, 0, NULL, 0, NULL,
                     &cred, 1, &g.client_env, 1, &qres) != 0 || !g.client_env) {
            p_log_kv("client_env FAIL err=", g.last_err, qres);
            return FALSE;
        }
    }
    p_log_kv("client_env=0x", g.client_env, 0);
    if (!g.app_loader) {
        const uint32_t uid = QTEE_UID_QSEECOM_LOADER;
        const struct qtee_buf_desc ib = { &uid, NULL, sizeof(uid) };
        if (p_invoke(g.client_env, QTEE_CLIENT_ENV_OP_OPEN, &ib, 1, NULL, 0, NULL,
                     NULL, 0, &g.app_loader, 1, &qres) != 0 || !g.app_loader) {
            p_log_kv("app_loader FAIL err=", g.last_err, qres);
            return FALSE;
        }
    }
    p_log_kv("app_loader=0x", g.app_loader, 0);
    return TRUE;
}

static BOOLEAN p_load_ta(void) {
    uint32_t qres = 0;
    if (!g.ta_app && p_lookup(P_TA_NAME, &g.ta_app) == 0 && g.ta_app) {
        p_log_kv("TA already loaded app=0x", g.ta_app, 0);
        return TRUE;
    }
    uint8_t *fw = NULL; size_t fw_sz = 0;
    NTSTATUS st = ws_read_file_alloc(P_TA_PATH, P_TAG, &fw, &fw_sz);
    if (!NT_SUCCESS(st) || !fw || !fw_sz) {
        p_log_kv("read gfsocrates.elf FAIL st=0x", st, fw_sz);
        return FALSE;
    }
    p_log_kv("TA file bytes=", (int64_t)fw_sz, 0);
    if (!p_alloc(&g.ta_buf, (uint32_t)fw_sz) || !p_register_shm(&g.ta_buf)) {
        p_log("alloc ta_buf FAIL\r\n");
        ExFreePoolWithTag(fw, P_TAG);
        return FALSE;
    }
    memcpy(g.ta_buf.va, fw, fw_sz);
    p_flush(g.ta_buf.va, g.ta_buf.size);
    ExFreePoolWithTag(fw, P_TAG);

    static const char kName[] = P_TA_NAME;
    const struct qtee_buf_desc ib[1] = { { kName, NULL, sizeof(kName) - 1U } };
    const uint32_t io[1] = { P_MEM_TA_ID };
    int lrc = p_invoke(g.app_loader, P_QTEE_LOAD_REGION, ib, 1, NULL, 0, NULL,
                       io, 1, &g.ta_app, 1, &qres);
    p_log_kv("LOAD_REGION rc=", lrc, ((uint64_t)qres << 32) | qres);
    p_log_kv("LOAD_REGION app=0x", g.ta_app, 0);
    p_free(&g.ta_buf);
    return lrc == 0 && g.ta_app;
}

/* QSEECom_send_modified_cmd(): 64-byte header + payload and carveout fd objects.
 * The HAL passed two ion fds: payload at offset 0 of the header, 4 MiB carveout at
 * offset 0x20 (and its size 4 MiB at header+0x28). */
static int p_send_modified(const uint8_t hdr_in[64], uint32_t *hdr_rsp0, uint32_t *hdr_rsp1,
                           uint32_t *payload_len_out) {
    uint8_t hdr_out0[64], hdr_out1[64];
    memset(hdr_out0, 0, sizeof(hdr_out0));
    memset(hdr_out1, 0, sizeof(hdr_out1));
    uint32_t offsets[4] = { 0U, 0x20U, 0U, 0U };
    uint32_t is64 = 1U;
    const struct qtee_buf_desc ib[4] = {
        { hdr_in, NULL, 64U }, { hdr_in, NULL, 64U },
        { offsets, NULL, sizeof(offsets) }, { &is64, NULL, sizeof(is64) },
    };
    const struct qtee_buf_desc ob[2] = {
        { NULL, hdr_out0, 64U }, { NULL, hdr_out1, 64U },
    };
    uint32_t ob_sizes[2] = { 0, 0 };
    const uint32_t io[4] = { P_MEM_PAYLOAD_ID, P_MEM_CARVEOUT_ID, QTEE_OBJ_NULL, QTEE_OBJ_NULL };
    uint32_t qres = 0;
    int rc = p_invoke(g.ta_app, QTEE_COMPAT_OP_SEND_REQ, ib, 4, ob, 2, ob_sizes,
                      io, 4, NULL, 0, &qres);
    if (hdr_rsp0) memcpy(hdr_rsp0, hdr_out0, 64U);
    if (hdr_rsp1) memcpy(hdr_rsp1, hdr_out1, 64U);
    if (payload_len_out) *payload_len_out = ob_sizes[1];
    return rc;
}

static void p_dump_pl(const char *tag) {
    static const uint32_t offs[] = {0x10,0x14,0x18,0x1c,0x20,0x24,0x28,0x2c,0x30,0x34,
                                    0x38,0x3c,0x40,0x44,0x48,0x4c,0x50,0x58,0x60,0x70,0x80};
    char line[160];
    for (unsigned i = 0; i < sizeof(offs)/sizeof(offs[0]); ++i) {
        size_t pos = 0;
        ws_append_str(line, sizeof(line), &pos, tag);
        ws_append_str(line, sizeof(line), &pos, "[0x");
        ws_append_u64(line, sizeof(line), &pos, offs[i], 1);
        ws_append_str(line, sizeof(line), &pos, "]=0x");
        ws_append_u64(line, sizeof(line), &pos, *(uint32_t *)((uint8_t *)g.payload.va + offs[i]), 1);
        ws_append_str(line, sizeof(line), &pos, "\r\n");
        p_log(line);
    }
}

/* Dump a contiguous range of response dwords.  Used for small responses
 * (algoEnroll 48 B, saveTemplates 36 B) so stale bytes past the command size
 * are not mistaken for response fields. */
static void p_dump_pl_dwords(const char *tag, uint32_t start, uint32_t end) {
    char line[160];
    for (uint32_t off = start; off <= end && off < g.payload.size; off += 4U) {
        size_t pos = 0;
        ws_append_str(line, sizeof(line), &pos, tag);
        ws_append_str(line, sizeof(line), &pos, "[0x");
        ws_append_u64(line, sizeof(line), &pos, off, 1);
        ws_append_str(line, sizeof(line), &pos, "]=0x");
        ws_append_u64(line, sizeof(line), &pos,
                      *(uint32_t *)((uint8_t *)g.payload.va + off), 1);
        ws_append_str(line, sizeof(line), &pos, "\r\n");
        p_log(line);
    }
}

static int p_cmd(uint32_t target, uint32_t cmd, uint32_t len, uint32_t group, int group_valid,
                  const uint8_t *overlay, const char *tag) {
    uint8_t *pl = (uint8_t *)g.payload.va;
    memset(pl, 0, len);
    *(uint32_t *)(pl + 4) = target;
    *(uint32_t *)(pl + 8) = cmd;
    if (group_valid) *(uint32_t *)(pl + 0x1c) = group;
    if (overlay) memcpy(pl + 0x1c, overlay, 256U);
    uint8_t hdr[64];
    memset(hdr, 0, sizeof(hdr));
    *(uint32_t *)(hdr + 0x08) = len;
    *(uint32_t *)(hdr + 0x0c) = ++g.seq;
    *(uint64_t *)(hdr + 0x10) = p_day_ms();
    *(uint32_t *)(hdr + 0x28) = g.carveout.size;
    p_flush(g.payload.va, g.payload.size);
    p_flush(g.carveout.va, g.carveout.size);
    int rc = p_send_modified(hdr, NULL, NULL, NULL);
    uint32_t st = *(uint32_t *)(pl + 0x0c);
    p_log_kv(tag, rc, ((uint64_t)st << 32) | st);
    if (rc != 0) p_log_kv("  last_err/qres=", g.last_err, g.last_qres);
    return rc == 0 && st == 0 ? 0 : -1;
}

static BOOLEAN p_enable_ldob9(void) {
    if (g.ldob9_addr == 0U) {
        PHYSICAL_ADDRESS db_pa = { .QuadPart = (LONGLONG)P_CMD_DB_BASE };
        volatile void *db = MmMapIoSpace(db_pa, P_CMD_DB_SIZE, MmNonCached);
        uint32_t *snap = (uint32_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, P_CMD_DB_SIZE, P_TAG);
        if (!db || !snap) {
            if (db) MmUnmapIoSpace((PVOID)db, P_CMD_DB_SIZE);
            if (snap) ExFreePoolWithTag(snap, P_TAG);
            p_log("cmd-db map/alloc FAIL\r\n");
            return FALSE;
        }
        for (uint32_t i = 0; i < P_CMD_DB_SIZE / 4U; ++i) snap[i] = mmio_read32(db, i * 4U);
        MmUnmapIoSpace((PVOID)db, P_CMD_DB_SIZE);
        QcomRpmhResource rail;
        int frc = qcom_cmd_db_find((const uint8_t *)snap, P_CMD_DB_SIZE, "ldob9", &rail);
        ExFreePoolWithTag(snap, P_TAG);
        if (frc != 0 || rail.address == 0U) { p_log_kv("cmd-db ldob9 FAIL rc=", frc, 0); return FALSE; }
        g.ldob9_addr = rail.address;
        p_log_kv("ldob9 rail addr=0x", rail.address, 0);
    }
    uint32_t rail_addr = g.ldob9_addr;
    PHYSICAL_ADDRESS rsc_pa = { .QuadPart = (LONGLONG)SM8550_PA_APPS_RSC };
    volatile void *rsc_base = MmMapIoSpace(rsc_pa, P_RSC_SIZE, MmNonCached);
    if (!rsc_base) { p_log("apps_rsc map FAIL\r\n"); return FALSE; }
    QcomRscLayout layout = qcom_rsc_layout(mmio_read32(rsc_base, 0));
    volatile void *rsc = (volatile uint8_t *)rsc_base + P_TCS_BASE;
    uint32_t base = P_TCS_INDEX * layout.tcs_stride;
    uint32_t irq = 1U << P_TCS_INDEX;
    BOOLEAN ok = FALSE;
    for (unsigned retry = 0; retry < 40U && !ok; ++retry) {
        if (!(mmio_read32(rsc, base + layout.status) & 1U) ||
            mmio_read32(rsc, base + layout.cmd_enable) != 0) { ws_sleep_ms(5); continue; }
        uint32_t address[3] = { rail_addr + 8U, rail_addr, rail_addr + 4U };
        uint32_t value[3] = { 7U, 3300U, 1U };
        uint32_t irq_en = mmio_read32(rsc, 0);
        mmio_write32(rsc, 0, irq_en | irq);
        QcomRpmhWrite writes[16];
        unsigned cnt = qcom_rpmh_active_request(&layout, P_TCS_INDEX, address, value, 3, writes, 16);
        for (unsigned i = 0; i < cnt; ++i) mmio_write32(rsc, writes[i].offset, writes[i].value);
        for (unsigned a = 0; a < 30U; ++a) {
            if ((mmio_read32(rsc, layout.irq_status) & irq) &&
                (mmio_read32(rsc, base + layout.status) & 1U)) { ok = TRUE; break; }
            ws_sleep_ms(1);
        }
        cnt = qcom_rpmh_finish(&layout, P_TCS_INDEX, writes, 16);
        for (unsigned i = 0; i < cnt; ++i) mmio_write32(rsc, writes[i].offset, writes[i].value);
        mmio_write32(rsc, 0, (mmio_read32(rsc, 0) & ~irq) | (irq_en & irq));
    }
    MmUnmapIoSpace((PVOID)rsc_base, P_RSC_SIZE);
    if (!ok) p_log("RPMH ldob9 3.3V vote FAIL\r\n");
    return ok;
}

static void p_gpio_init(void) {
    PHYSICAL_ADDRESS pa = { .QuadPart = (LONGLONG)SM8550_PA_TLMM };
    g.tlmm = (volatile uint8_t *)MmMapIoSpace(pa, SM8550_SZ_TLMM, MmNonCached);
    if (!g.tlmm) { p_log("TLMM map FAIL\r\n"); return; }
    sm8550_gpio_cfg(g.tlmm, P_GPIO_IRQ, 0U, 0U, TLMM_PULL_DOWN, FALSE);
    sm8550_gpio_cfg(g.tlmm, P_GPIO_RESET, 0U, 0U, TLMM_PULL_NONE, TRUE);
    sm8550_gpio_write(g.tlmm, P_GPIO_RESET, FALSE);
    ws_sleep_ms(5);
    sm8550_gpio_write(g.tlmm, P_GPIO_RESET, TRUE);
    ws_sleep_ms(10);
    p_log_kv("GPIO IRQ level=", sm8550_gpio_read(g.tlmm, P_GPIO_IRQ), 0);
}

/* Release all QTEE objects we created, mirroring sheng's qtee_fpc_reset_session_locked.
 * This lets QTEE destroy the gfsocrates app instance at the end of a probe run instead of
 * leaving a stale/faulted instance for the next run to look up. */
/* Release one QTEE object and log the invoke result.  A failed release is
 * retried once, then reported with its qres so a stale session is visible in
 * the log instead of silently surviving until the next phone reboot. */
static BOOLEAN p_release_obj_named(uint32_t *obj, const char *tag) {
    if (!*obj || !g.in_buf.va || !g.out_buf.va) {
        *obj = 0;
        return FALSE;
    }
    const uint32_t handle = *obj;
    uint32_t qres = 0;
    int rc = p_invoke(handle, QTEE_OP_RELEASE, NULL, 0, NULL, 0, NULL,
                      NULL, 0, NULL, 0, &qres);
    p_log_kvstr("release ", tag, rc, ((uint64_t)qres << 32) | handle);
    if (rc != 0 || qres != 0) {
        ws_sleep_ms(20);
        uint32_t qres2 = 0;
        int rc2 = p_invoke(handle, QTEE_OP_RELEASE, NULL, 0, NULL, 0, NULL,
                           NULL, 0, NULL, 0, &qres2);
        p_log_kvstr("release retry ", tag, rc2, ((uint64_t)qres2 << 32) | handle);
    }
    *obj = 0;
    return TRUE;
}

static void p_release_session(void) {
    if (!g.in_buf.va || !g.out_buf.va) return;
    /* Children first, then the client environment.  Logging each release
     * (with qres) lets the next run prove whether QTEE really let go. */
    BOOLEAN did = p_release_obj_named(&g.ta_app, "ta_app");
    did = p_release_obj_named(&g_km_app, "km_app") || did;
    did = p_release_obj_named(&g.app_loader, "app_loader") || did;
    did = p_release_obj_named(&g_fs_handle, "fs_cbo") || did;
    did = p_release_obj_named(&g_gpfs_handle, "gpfs_cbo") || did;
    did = p_release_obj_named(&g_rpmb_cbo, "rpmb_cbo") || did;
    did = p_release_obj_named(&g.client_env, "client_env") || did;
    if (did) p_log("QTEE session release requested\r\n");
}

static void p_cleanup(void) {
    p_release_session();
    p_store_cleanup();
    if (g.tlmm) { MmUnmapIoSpace((PVOID)g.tlmm, SM8550_SZ_TLMM); g.tlmm = NULL; }
    if (g_rpmb_handle) { ZwClose(g_rpmb_handle); g_rpmb_handle = NULL; }
    g_rpmb_inited = FALSE;
    if (g_km_shared) { ExFreePoolWithTag(g_km_shared, P_TAG); g_km_shared = NULL; }
    if (g_km_rsp) { ExFreePoolWithTag(g_km_rsp, P_TAG); g_km_rsp = NULL; }
    if (g_rpmb_scratch) { ExFreePoolWithTag(g_rpmb_scratch, P_TAG); g_rpmb_scratch = NULL; }
    p_free(&g.ta_buf); p_free(&g.payload); p_free(&g.carveout);
    p_free(&g.in_buf); p_free(&g.out_buf); p_free(&g_rpmb_buf);
    p_free(&g_fs_buf); p_free(&g_gpfs_buf);
}

static int p_send_struct(uint32_t len) {
    uint8_t hdr[64];
    p_flush(g.payload.va, g.payload.size);
    p_flush(g.carveout.va, g.carveout.size);
    memset(hdr, 0, sizeof(hdr));
    *(uint32_t *)(hdr + 0x08) = len;
    *(uint32_t *)(hdr + 0x0c) = ++g.seq;
    *(uint64_t *)(hdr + 0x10) = p_day_ms();
    *(uint32_t *)(hdr + 0x28) = g.carveout.size;
    return p_send_modified(hdr, NULL, NULL, NULL);
}

static BOOLEAN p_enroll_hat(uint64_t nonce, uint8_t hat[P_GATEKEEPER_HAT_SIZE]) {
    BOOLEAN ok = FALSE;
    if (!g_km_app) return FALSE;
    BOOLEAN reg = p_rpmb_listener_register();
    p_log_kv("rpmb listener reg=", reg ? 1 : 0, g_rpmb_cbo);
    if (p_gk_enroll_handle() && p_gk_verify(nonce, hat)) ok = TRUE;
    p_rpmb_listener_release();
    return ok;
}

/* v20: GF_ERROR_NEED_CANCLE_ENROLL (0x490).  The HAL's onEnrollError cancels the
 * session and asks the caller to restart enrollment.  Our probe restarts it in
 * place: BIO {1000,8} cancel -> preEnroll {1000,2} -> Gatekeeper HAT -> enroll
 * {1000,3}.  The preEnroll challenge (and thus the HAT) has a limited lifetime,
 * so a slow/blind-capture enrollment needs this even when the screen stays on. */
static int p_enroll_restart(uint32_t group) {
    uint8_t *pl = (uint8_t *)g.payload.va;
    int rc;
    uint32_t st;
    uint64_t nonce2 = 0;
    uint8_t hat2[P_GATEKEEPER_HAT_SIZE];
    uint8_t token[P_GATEKEEPER_HAT_SIZE];
    BOOLEAN have_hat2 = FALSE;
    memset(hat2, 0, sizeof(hat2));
    memset(token, 0, sizeof(token));

    p_cmd(1000U, 8U, 28U, 0U, FALSE, NULL, "enroll restart: cmd(1000,8 cancel) rc=");
    ws_sleep_ms(50);

    memset(pl, 0, 40U);
    *(uint32_t *)(pl + 4) = 1000U;
    *(uint32_t *)(pl + 8) = 2U;
    rc = p_send_struct(40U);
    st = *(uint32_t *)(pl + 0x0c);
    memcpy(&nonce2, pl + 0x20, 8U);
    p_log_kv("enroll restart: cmd(1000,2 preEnroll) rc=", rc, ((uint64_t)st << 32) | st);
    p_log_hex("enroll restart nonce=", nonce2);
    if (rc != 0 || st != 0) return -1;

    if (g_km_app) have_hat2 = p_enroll_hat(nonce2, hat2);
    p_log_kv("enroll restart HAT available=", have_hat2 ? 1 : 0, 0);
    if (have_hat2) {
        memcpy(token, hat2, P_GATEKEEPER_HAT_SIZE);
    } else {
        token[0] = 1;
        memcpy(token + 1, &nonce2, 8U);
    }

    memset(pl, 0, 108U);
    *(uint32_t *)(pl + 4) = 1000U;
    *(uint32_t *)(pl + 8) = 3U;
    *(uint32_t *)(pl + 0x1c) = group;
    memcpy(pl + 0x21, token, sizeof(token));
    rc = p_send_struct(108U);
    st = *(uint32_t *)(pl + 0x0c);
    p_log_kv("enroll restart: cmd(1000,3 enroll) rc=", rc, ((uint64_t)st << 32) | st);
    if (rc == 0 && st == 1007U)
        p_log("enroll failed: TA finger group full (1007); orphan TA templates still occupy slots\r\n");
    if (rc != 0 || st != 0) return -1;
    return 0;
}

/* v22: send BIO {1000,1} authenticate (48 B: group at +0x1c, 64-bit operation
 * id at +0x20) and log the response.  Used both right after enrollment and on
 * an auth-only run with a persisted template. */
static int p_auth_arm(uint32_t group, uint64_t op_id) {
    uint8_t *pl = (uint8_t *)g.payload.va;
    memset(pl, 0, 48U);
    *(uint32_t *)(pl + 4) = 1000U;
    *(uint32_t *)(pl + 8) = 1U;
    *(uint32_t *)(pl + 0x1c) = group;
    memcpy(pl + 0x20, &op_id, 8U);
    int rc = p_send_struct(48U);
    uint32_t st = *(uint32_t *)(pl + 0x0c);
    p_log_kv("cmd(1000,1 authenticate arm) rc=", rc, ((uint64_t)st << 32) | st);
    p_dump_pl_dwords("authenticate arm rsp", 0x10U, 0x2cU);
    p_log_kv("AUTH op_id/group=", (int64_t)op_id, group);
    if (rc == 0 && st == 0) {
        p_log("=== AUTH TEST PHASE: keep pressing the sensor; the enrolled finger will be matched ===\r\n");
        return 0;
    }
    p_log("auth arm failed; no auth test will run\r\n");
    return -1;
}

/* Initialize the whole QTEE/sensor/keymaster/file-service session and select
 * the active group.  Does NOT enroll or authenticate; returns group + the
 * results of the initial BIO {1000,7} enumerate so callers can detect a
 * persisted template.  On failure the caller should p_cleanup(). */
static BOOLEAN p_session_up(uint32_t *group_out, uint32_t *finger_count_out,
                            uint32_t *finger_id_out)
{
    uint8_t *pl = NULL;
    p_log_kv("ldob9 vote ok=", p_enable_ldob9(), 0);
    p_gpio_init();

    if (!p_setup_buffers()) return FALSE;
    pl = (uint8_t *)g.payload.va;
    if (!pl) { p_log("payload va NULL, abort\r\n"); return FALSE; }
    if (!p_open_loader()) return FALSE;
    /* The Goodix TA reads its calibration/persist files through QTEE listener
     * services 10 (plain files) and 28672 (GPFS sealed objects).  On Android
     * qseecomd provides these; register our own before loading the TA so the
     * files ("base") are available from the very first command. */
    (void)p_fs_services_init();
    if (!p_load_ta()) return FALSE;

    /* 1) keymaster64 is preloaded in QTEE at boot.  The HAL's QSEECom_send_cmd({517,2})
     *    is actually KEYMASTER_GET_AUTH_TOKEN_KEY sent to the keymaster64 TA, not to
     *    gfsocrates!  The 256-byte reply (status/off/len/wrapped key blob) is then fed
     *    to gfsocrates via {1000,10} BIO SET_HMAC_KEY. */
    {
        g_km_app = 0;
        uint32_t km = 0;
        int lrc = p_lookup("keymaster64", &km);
        p_log_kv("lookup keymaster64 rc=", lrc, km);
        if (lrc == 0 && km) g_km_app = km;

        memset(g_km_rsp, 0, 256);
        if (g_km_app) {
            uint8_t req[64];
            uint32_t got = 0;
            memset(req, 0, sizeof(req));
            *(uint32_t *)req = P_KEYMASTER_GET_VERSION;
            int rc = p_km_send(req, 4, g_km_rsp, 1024, &got);
            p_log_kv("km get_version rc=", rc, got);

            memset(req, 0, sizeof(req));
            uint32_t sv[6] = { P_KEYMASTER_SET_VERSION, 4U, 5U, 4U, 5U, 0U };
            memcpy(req, sv, sizeof(sv));
            rc = p_km_send(req, sizeof(sv), g_km_rsp, 1024, &got);
            p_log_kv("km set_version rc=", rc, got);

            memset(req, 0, sizeof(req));
            *(uint32_t *)(req + 0) = P_KEYMASTER_GET_AUTH_TOKEN_KEY;
            *(uint32_t *)(req + 4) = 2U;
            got = 0;
            rc = p_km_send(req, 8, g_km_rsp, 256, &got);
            p_log_kv("km get_auth_token_key rc=", rc, got);
            p_log_kv("  atk st/off=", *(uint32_t *)(g_km_rsp + 0), *(uint32_t *)(g_km_rsp + 4));
            p_log_kv("  atk len/first=", *(uint32_t *)(g_km_rsp + 8), *(uint32_t *)(g_km_rsp + 12));
            {
                unsigned nz = 0;
                for (unsigned i = 0; i < 64U; ++i)
                    if (*(uint32_t *)(g_km_rsp + i * 4U) != 0U) ++nz;
                p_log_kv("  atk nonzero dwords=", nz, 0);
            }
        } else {
            p_log("keymaster64 not found; SET_HMAC_KEY will get a zero blob\r\n");
        }

        /* 2) HAL's 284-byte {1000,10} (BIO SET_HMAC_KEY) -- payload+0x1c = the 256-byte blob */
        g.last_qres = 0;
        int hrc = p_cmd(1000U, 10U, 284U, 0U, FALSE, g_km_rsp, "cmd(1000,10) rc=");
        if (hrc != 0 && g.last_qres != 0) {
            /* A non-zero qres means the QTEE invoke itself failed (not a Goodix status).  Try a
             * clean reference once: release the app object, look it up again and retry. */
            p_log_kv("QTEE invoke failed qres=", (int64_t)(int32_t)g.last_qres, g.last_qres);
            p_log("relookup gfsocrates and retry {1000,10}\r\n");
            (void)p_release_obj_named(&g.ta_app, "ta_app(relookup)");
            uint32_t ta2 = 0;
            int lrc2 = p_lookup(P_TA_NAME, &ta2);
            p_log_kv("relookup gfsocrates rc=", lrc2, ta2);
            if (lrc2 == 0 && ta2) {
                g.ta_app = ta2;
                g.last_qres = 0;
                hrc = p_cmd(1000U, 10U, 284U, 0U, FALSE, g_km_rsp, "cmd(1000,10 retry) rc=");
            }
            if (hrc != 0 && g.last_qres != 0) {
                p_log_kv("QTEE gfsocrates still failing qres=", (int64_t)(int32_t)g.last_qres, g.last_qres);
                p_log("TA instance is stale/faulted: reboot the phone and run the probe again.\r\n");
                p_release_session();
                return FALSE;
            }
        }
    }

    /* 3) HalContext::init order after startTap */
    p_cmd(1002U, 9U, 32U, 0U, FALSE, NULL, "cmd(1002,9 wakeup) rc=");
    p_cmd(1002U, 0U, 28U, 0U, FALSE, NULL, "cmd(1002,0 preDetect) rc=");
    p_cmd(1002U, 1U, 44U, 0U, FALSE, NULL, "cmd(1002,1 detect) rc=");
    {
        /* CustomizedSensor::init -> SZSensor::init sends the 760-byte {1002,2}
         * init request, not the base Sensor class's 112-byte form.  The TA fills
         * the response with the 464-byte sensor config at +0x20. */
        memset(pl, 0, 760U);
        *(uint32_t *)(pl + 4) = 1002U;
        *(uint32_t *)(pl + 8) = 2U;
        int rc = p_send_struct(760U);
        uint32_t st = *(uint32_t *)(pl + 0x0c);
        p_log_kv("cmd(1002,2 sensor init 760) rc=", rc, ((uint64_t)st << 32) | st);
        if (rc == 0 && st == 0) {
            uint8_t cfg[464];
            uint32_t nz = 0;
            memcpy(cfg, pl + 0x20, sizeof(cfg));
            for (unsigned i = 0; i < sizeof(cfg); ++i) if (cfg[i]) nz++;
            p_log_kv("  cfg[0x118]/[0x184]/nz=",
                     *(uint32_t *)(cfg + 0x118),
                     ((uint64_t)*(uint32_t *)(cfg + 0x184) << 32) | nz);
            /* CustomizedSensor::init immediately calls getDisplayType(): it copies
             * the same 464-byte config, sets display_type at +0x184 (from the Android
             * property "display_type"; default 5) and sends the 496-byte {1002,6}. */
            *(uint32_t *)(cfg + 0x184) = 5U;
            memset(pl, 0, 496U);
            *(uint32_t *)(pl + 4) = 1002U;
            *(uint32_t *)(pl + 8) = 6U;
            memcpy(pl + 0x20, cfg, sizeof(cfg));
            rc = p_send_struct(496U);
            st = *(uint32_t *)(pl + 0x0c);
            p_log_kv("cmd(1002,6 displayType=5) rc=", rc, ((uint64_t)st << 32) | st);
            p_log_kv("  display rsp pl[0x138]=", *(uint16_t *)(pl + 0x138), 0);
        }
    }
    p_cmd(1001U, 0U, 36U, 0U, FALSE, NULL, "cmd(1001,0 algo init) rc=");
    {
        memset(pl, 0, 36U);
        *(uint32_t *)(pl + 4) = 1000U;
        *(uint32_t *)(pl + 8) = 11U;
        *(uint32_t *)(pl + 0x1c) = 1U;
        int rc = p_send_struct(36U);
        uint32_t st = *(uint32_t *)(pl + 0x0c);
        p_log_kv("cmd(1000,11 screenState) rc=", rc, ((uint64_t)st << 32) | st);
    }
    p_cmd(1000U, 13U, 28U, 0U, FALSE, NULL, "cmd(1000,13 initFinished) rc=");

    /* Android HalContext::init ends with Sensor::doSleep({1002,8}) and then MsgBus msg 1,
     * which SZSensor::onMessage turns into the 28-byte {1002,13} "hw reset" command. */
    p_cmd(1002U, 8U, 28U, 0U, FALSE, NULL, "cmd(1002,8 sleep) rc=");
    p_log_kv("GPIO after sleep=", sm8550_gpio_read(g.tlmm, P_GPIO_IRQ), 0);
    p_cmd(1002U, 13U, 28U, 0U, FALSE, NULL, "cmd(1002,13 hw reset) rc=");
    p_log_kv("GPIO after hw reset=", sm8550_gpio_read(g.tlmm, P_GPIO_IRQ), 0);

    /* 4) setActiveGroup.  Group 0 already holds Android's fingerprints and the TA
     *    reports GF_ERROR_REACH_FINGERS_UPLIMIT (1007) at enroll when the group is
     *    full (event 0 handler -> gf_fingerlist_is_enroll_allowed).  Use a fresh,
     *    empty group for Windows so the phone's Android templates stay untouched. */
    uint32_t group = 0;
    BOOLEAN group_ok = FALSE;
    {
        static const uint32_t kGroups[] = { 10U, 99U, 1U, 2U, 3U };
        for (unsigned gi = 0; gi < sizeof(kGroups) / sizeof(kGroups[0]); ++gi) {
            char gname[8];
            size_t gp = 0;
            uint32_t gv = kGroups[gi];
            if (gv >= 1000U) continue;
            if (gv >= 100U) gname[gp++] = (char)('0' + gv / 100U);
            if (gv >= 10U) gname[gp++] = (char)('0' + (gv / 10U) % 10U);
            gname[gp++] = (char)('0' + gv % 10U);
            gname[gp] = 0;

            memset(pl, 0, 288U);
            *(uint32_t *)(pl + 4) = 1000U;
            *(uint32_t *)(pl + 8) = 0U;
            *(uint32_t *)(pl + 0x1c) = gv;
            memcpy(pl + 0x20, gname, gp + 1U);
            int rc = p_send_struct(288U);
            uint32_t st = *(uint32_t *)(pl + 0x0c);
            p_log_kv("cmd(1000,0 setActiveGroup g=", gv, ((uint64_t)st << 32) | rc);
            if (rc == 0 && st == 0) { group = gv; group_ok = TRUE; break; }
        }
        p_log_kv("active group=", group, group_ok ? 1 : 0);
        if (!group_ok) { p_log("no usable group; abort\r\n"); return FALSE; }
    }
    /* 4b) v22: enumerate before deciding whether to enroll.  The TA's enumerate
     * response (112 B) is laid out by gf_fpcore_enumerate:
     *   +0x1c = count, +0x20 + 4*i = group array, +0x48 + 4*i = finger id array.
     * A non-empty group here means the saved template was loaded from
     * goodix_state through our file service (setActiveGroup above opened it). */
    p_cmd(1000U, 5U, 40U, 0U, FALSE, NULL, "cmd(1000,5 getAuthId) rc=");
    int enum_rc = p_cmd(1000U, 7U, 112U, 0U, FALSE, NULL, "cmd(1000,7 enumerate) rc=");
    p_dump_pl_dwords("enumerate before pl", 0x10U, 0x6cU);
    uint32_t enum_count = *(uint32_t *)(pl + 0x1c);
    uint32_t enum_group = *(uint32_t *)(pl + 0x20);
    uint32_t enum_fid = *(uint32_t *)(pl + 0x48);
    p_log_kv("enumerate count=", enum_count, 0);
    p_log_kv("enumerate group=", enum_group, enum_fid);
    if (enum_rc != 0 || enum_group != group) {
        enum_count = 0U;
        enum_fid = 0U;
    }
    if (group_out) *group_out = group;
    if (finger_count_out) *finger_count_out = enum_count;
    if (finger_id_out) *finger_id_out = enum_fid;
    return TRUE;
}

#endif /* GOODIX_FOD_CORE_H */

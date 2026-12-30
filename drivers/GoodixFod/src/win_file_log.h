#pragma once
/*
 * win_file_log.h - Freestanding Windows ARM64 kernel file reader & write-through logger.
 * Zero CRT dependencies; safe at PASSIVE_LEVEL for firmware loading and bring-up telemetry.
 */
#include "win_nt_min.h"

static inline size_t ws_strlen(const char *s) {
    size_t n = 0;
    while (s && s[n]) n++;
    return n;
}

static inline void ws_append_str(char *dst, size_t cap, size_t *pos, const char *s) {
    while (s && *s && (*pos + 1U) < cap) dst[(*pos)++] = *s++;
    if (cap) dst[*pos] = '\0';
}

static inline void ws_append_u64(char *dst, size_t cap, size_t *pos, uint64_t v, int hex) {
    char tmp[24];
    int n = 0;
    if (v == 0) {
        tmp[n++] = '0';
    } else if (hex) {
        static const char kHex[] = "0123456789ABCDEF";
        while (v && n < 20) { tmp[n++] = kHex[v & 0xFU]; v >>= 4; }
    } else {
        while (v && n < 20) { tmp[n++] = (char)('0' + (v % 10U)); v /= 10U; }
    }
    while (n > 0 && (*pos + 1U) < cap) dst[(*pos)++] = tmp[--n];
    if (cap) dst[*pos] = '\0';
}

static inline void ws_append_i64(char *dst, size_t cap, size_t *pos, int64_t v) {
    if (v < 0) {
        ws_append_str(dst, cap, pos, "-");
        ws_append_u64(dst, cap, pos, (uint64_t)(-(v + 1)) + 1ULL, 0);
    } else {
        ws_append_u64(dst, cap, pos, (uint64_t)v, 0);
    }
}

#ifndef WS_LOG_MAX_BYTES
#define WS_LOG_MAX_BYTES (64U * 1024U)
#endif

static inline void ws_log_write(const WCHAR *path, const char *msg) {
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE h = NULL;
    ULONG len = (ULONG)ws_strlen(msg);
    if (len == 0U) return;
    RtlInitUnicodeString(&us, path);
    InitializeObjectAttributes(&oa, &us, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    /* 0x00000080UL = FILE_READ_ATTRIBUTES so ZwQueryInformationFile can enforce WS_LOG_MAX_BYTES */
    NTSTATUS st = ZwCreateFile(
        &h, FILE_APPEND_DATA | 0x00000080UL | SYNCHRONIZE, &oa, &iosb, NULL,
        FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
        FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
    if (!NT_SUCCESS(st) || !h) return;
    FILE_STANDARD_INFORMATION fsi;
    for (size_t i = 0; i < sizeof(fsi); i++) ((uint8_t *)&fsi)[i] = 0;
    if (NT_SUCCESS(ZwQueryInformationFile(h, &iosb, &fsi, sizeof(fsi), FileStandardInformation)) &&
        fsi.EndOfFile.QuadPart >= (LONGLONG)WS_LOG_MAX_BYTES) {
        ZwClose(h);
        return;
    }
    ZwWriteFile(h, NULL, NULL, NULL, &iosb, (PVOID)msg, len, NULL, NULL);
    ZwClose(h);
}

static inline NTSTATUS ws_read_file_alloc(const WCHAR *path, ULONG pool_tag, uint8_t **out_buf, size_t *out_size) {
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE h = NULL;
    *out_buf = NULL;
    *out_size = 0;

    RtlInitUnicodeString(&us, path);
    InitializeObjectAttributes(&oa, &us, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS st = ZwCreateFile(
        &h, GENERIC_READ | SYNCHRONIZE, &oa, &iosb, NULL,
        FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
        FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(st)) return st;

    FILE_STANDARD_INFORMATION fsi;
    for (size_t i = 0; i < sizeof(fsi); i++) ((uint8_t *)&fsi)[i] = 0;
    st = ZwQueryInformationFile(h, &iosb, &fsi, sizeof(fsi), FileStandardInformation);
    if (!NT_SUCCESS(st) || fsi.EndOfFile.QuadPart <= 0 || fsi.EndOfFile.QuadPart > (16LL * 1024LL * 1024LL)) {
        ZwClose(h);
        return NT_SUCCESS(st) ? STATUS_UNSUCCESSFUL : st;
    }

    size_t sz = (size_t)fsi.EndOfFile.QuadPart;
    uint8_t *buf = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sz, pool_tag);
    if (!buf) {
        ZwClose(h);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    size_t off = 0;
    while (off < sz) {
        ULONG chunk = (ULONG)((sz - off) > 65536U ? 65536U : (sz - off));
        LARGE_INTEGER bo; bo.QuadPart = (LONGLONG)off;
        st = ZwReadFile(h, NULL, NULL, NULL, &iosb, buf + off, chunk, &bo, NULL);
        if (!NT_SUCCESS(st) || iosb.Information == 0) {
            ExFreePoolWithTag(buf, pool_tag);
            ZwClose(h);
            return NT_SUCCESS(st) ? STATUS_UNSUCCESSFUL : st;
        }
        off += (size_t)iosb.Information;
    }

    ZwClose(h);
    *out_buf = buf;
    *out_size = sz;
    return STATUS_SUCCESS;
}

static inline void ws_sleep_ms(uint32_t ms) {
    LARGE_INTEGER li;
    li.QuadPart = -(LONGLONG)ms * 10000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &li);
}

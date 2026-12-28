#pragma once
/*
 * iris_enc_pack.h - Fast NV12/P010 encoder DMA packing helper (shared by QcomIris.c and host tests).
 * Eliminates full-frame 3.13 MB memset(0) when src_stride == dst_stride (e.g. 1920x1080 -> 1920x1088):
 * performs only 2 bulk plane memcpys (Y + UV) plus tiny vertical padding fills (~22 KB total).
 */
#include <stdint.h>
#include <stddef.h>
#if !defined(IRIS_ENC_PACK_NO_STRING_H)
#include <string.h>
#endif

static inline int iris_pack_yuv_to_dma_fast(
    uint8_t *dst, uint32_t dst_cap, uint32_t dst_stride, uint32_t dst_scanline,
    const uint8_t *src, uint32_t src_bytes, uint32_t width, uint32_t height,
    uint32_t src_stride, uint32_t src_scanline, int is_p010)
{
    if (!dst || !src || width == 0U || height == 0U || (height & 1U)) return -22;
    uint32_t row_bytes = is_p010 ? (width * 2U) : width;
    if (src_stride == 0U) src_stride = row_bytes;
    if (src_scanline == 0U) src_scanline = height;
    if (src_stride < row_bytes || src_scanline < height) return -22;
    if (dst_stride < row_bytes || dst_scanline < height || (dst_scanline & 1U)) return -22;

    uint64_t dst_y_bytes  = (uint64_t)dst_stride * (uint64_t)dst_scanline;
    uint64_t dst_uv_bytes = (uint64_t)dst_stride * (uint64_t)(dst_scanline / 2U);
    uint64_t dst_need     = dst_y_bytes + dst_uv_bytes;
    uint64_t src_uv_off   = (uint64_t)src_stride * (uint64_t)src_scanline;
    uint32_t uv_rows      = height / 2U;
    uint64_t src_need     = src_uv_off + (uint64_t)src_stride * (uint64_t)uv_rows;
    if (dst_need > dst_cap || src_need > src_bytes) return -22;

    /* Fast path 1: exact stride & scanline match -> single bulk copy */
    if (src_stride == dst_stride && src_scanline == dst_scanline && dst_need <= src_bytes) {
        memcpy(dst, src, (size_t)dst_need);
        return 0;
    }

    uint8_t *dst_uv = dst + (size_t)dst_y_bytes;
    const uint8_t *src_uv = src + (size_t)src_uv_off;
    uint32_t dst_uv_rows = dst_scanline / 2U;

    /* Fast path 2: same stride, different scanline (e.g. 1920x1080 -> 1920x1088) -> 2 bulk memcpys! */
    if (src_stride == dst_stride) {
        size_t y_active = (size_t)dst_stride * (size_t)height;
        memcpy(dst, src, y_active);
        if (dst_scanline > height) {
            memset(dst + y_active, 0, (size_t)dst_stride * (size_t)(dst_scanline - height));
        }
        size_t uv_active = (size_t)dst_stride * (size_t)uv_rows;
        memcpy(dst_uv, src_uv, uv_active);
        if (dst_uv_rows > uv_rows) {
            memset(dst_uv + uv_active, 0x80, (size_t)dst_stride * (size_t)(dst_uv_rows - uv_rows));
        }
        return 0;
    }

    /* General path: different stride -> row copies + targeted padding only (NO full-frame memset) */
    uint32_t h_pad = dst_stride - row_bytes;
    for (uint32_t y = 0; y < height; y++) {
        uint8_t *dr = dst + (size_t)y * (size_t)dst_stride;
        memcpy(dr, src + (size_t)y * (size_t)src_stride, row_bytes);
        if (h_pad > 0U) memset(dr + row_bytes, 0, h_pad);
    }
    if (dst_scanline > height) {
        memset(dst + (size_t)height * (size_t)dst_stride, 0,
               (size_t)(dst_scanline - height) * (size_t)dst_stride);
    }
    for (uint32_t y = 0; y < uv_rows; y++) {
        uint8_t *dr = dst_uv + (size_t)y * (size_t)dst_stride;
        memcpy(dr, src_uv + (size_t)y * (size_t)src_stride, row_bytes);
        if (h_pad > 0U) memset(dr + row_bytes, 0x80, h_pad);
    }
    if (dst_uv_rows > uv_rows) {
        memset(dst_uv + (size_t)uv_rows * (size_t)dst_stride, 0x80,
               (size_t)(dst_uv_rows - uv_rows) * (size_t)dst_stride);
    }
    return 0;
}

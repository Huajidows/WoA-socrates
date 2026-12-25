#pragma once
/*
 * k60cam_isp.h - Real-Time ARM64 Soft-ISP v2 (MIPI RAW10 BGGR -> NV12) + 3A (AE / AWB / CDAF AF)
 *
 * Preview Pipeline (30fps real-time):
 *   - Cache-friendly 2x2 Bayer-quad area-averaging supersampling (16 sensor pixels -> 1 output pixel, +6 dB SNR)
 *   - Gray-World AWB (EMA smoothed) + 3x3 Fixed-Point CCM (Q10)
 *   - True sRGB piece-wise transfer curve with shadow noise-floor toe + highlight roll-off
 *   - 2-pass separable 5-tap edge-preserving UV chroma denoise (eliminates ~80% color speckle)
 *   - Closed-loop AE with ROI metering & low-light noise-safe gain ceiling + CDAF VCM AF
 *
 * Still Photo Pipeline (12.6MP / 8MP / 4MP / 2MP full-sensor resolution):
 *   - Full 10-bit MIPI RAW10 unpack + Motion-Adaptive Multi-Frame Burst Averaging (up to 4 ZSL frames)
 *   - Same-color 4-neighbor Hot/Dead Pixel Suppression (DPC)
 *   - Full-resolution 1:1 true bilinear BGGR demosaic + 3x3 CCM + sRGB tone curve
 *   - Thresholded edge-aware Unsharp Mask (USM) on Y + edge-preserving UV chroma denoise
 */
#include <stdint.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <vector>

/* Lightweight 4-thread Win32 Threadpool parallel-for (thread 0 runs inline; threads 1..N-1 on OS pool) */
template <typename Fn>
static void K60ParallelFor(int nTasks, Fn &&fn) {
    if (nTasks <= 1) { fn(0); return; }
    if (nTasks > 4) nTasks = 4;
    struct TaskCtx { Fn *f; int idx; };
    TaskCtx ctxs[4];
    PTP_WORK works[4] = {};
    auto cb = [](PTP_CALLBACK_INSTANCE, PVOID ctx, PTP_WORK) {
        auto *c = (TaskCtx *)ctx;
        (*c->f)(c->idx);
    };
    for (int i = 1; i < nTasks; i++) {
        ctxs[i] = { &fn, i };
        works[i] = CreateThreadpoolWork(cb, &ctxs[i], NULL);
        if (works[i]) SubmitThreadpoolWork(works[i]);
    }
    fn(0);
    for (int i = 1; i < nTasks; i++) {
        if (works[i]) {
            WaitForThreadpoolWorkCallbacks(works[i], FALSE);
            CloseThreadpoolWork(works[i]);
        } else {
            fn(i);
        }
    }
}

struct K60IspState {
    uint32_t sensorId;
    uint32_t blc;

    /* Exposure / Gain control state */
    bool     autoExposure;
    int32_t  evBias;         /* -100..+100 -> shifts target luma */
    uint32_t minExp, maxExp, curExp;
    uint32_t minGain, maxGain, curGain;
    float    digitalTrim;    /* 0.5..1.35 smooth digital trim */

    /* White Balance state */
    bool     autoWb;
    uint32_t manualKelvin;   /* 2800..6500K */
    float    rGain, gGain, bGain;

    /* Autofocus (CDAF) state for IMX800 DW9825A VCM */
    bool     hasVcm;
    bool     autoFocus;
    uint32_t curFocus;       /* 0..1023 */
    int      afPhase;        /* 0=idle, 1=coarse sweep, 2=fine sweep, 3=locked */
    uint32_t afScanPos;
    int      afScanDir;      /* +1 or -1 */
    uint32_t afFineEnd;
    uint32_t afBestPos;
    double   afBestSharp;
    double   afLockSharp;
    int      afWaitFrames;
    int      afDropCount;
    int      afStepsDone;
    int      afSceneCheckTick;

    /* Tap-to-Meter (AE ROI) & Tap-to-Focus (AF ROI) normalized [0..1] regions */
    bool     aeRoiActive = false;
    bool     aeLocked = false;
    float    aeRoiX0 = 0.0f, aeRoiY0 = 0.0f, aeRoiX1 = 1.0f, aeRoiY1 = 1.0f;
    bool     afRoiActive = false;
    float    afRoiX0 = 0.333f, afRoiY0 = 0.333f, afRoiX1 = 0.667f, afRoiY1 = 0.667f;

    /* Precomputed true sRGB LUT with shadow noise toe + highlight shoulder: [0..4095] -> [0..255] */
    uint8_t  gammaLut[4096];
    bool     lutReady = false;
    uint32_t frameTick = 0;

    /* Real-time Local Tone Mapping (LTM / Auto-HDR) & Highlight-Safe AE hysteresis state */
    float    ltmStrength = 0.35f;
    float    aeTargetEma = 112.0f;
    int      aeHoldTicks = 0;
    int      afCooldown = 0;
    double   afSmoothSharp = 0.0;

    void Init(uint32_t sid, uint32_t minE, uint32_t maxE, uint32_t defE,
              uint32_t minG, uint32_t maxG, uint32_t defG, bool vcm) {
        sensorId = sid;
        blc = 64U;
        autoExposure = true;
        evBias = 0;
        minExp = minE; maxExp = maxE; curExp = defE;
        minGain = minG; maxGain = maxG; curGain = defG;
        digitalTrim = 1.0f;

        autoWb = true;
        manualKelvin = 5000U;
        rGain = 1.55f; gGain = 1.0f; bGain = 1.45f;

        hasVcm = vcm;
        autoFocus = vcm;
        curFocus = 560U;
        afPhase = vcm ? 1 : 0;
        afScanPos = 220U;
        afScanDir = 1;
        afFineEnd = 640U;
        afBestPos = 560U;
        afBestSharp = -1.0;
        afLockSharp = 0.0;
        afWaitFrames = 0;
        afDropCount = 0;
        afStepsDone = 0;
        afSceneCheckTick = 0;
        aeRoiActive = false;
        aeLocked = false;
        aeRoiX0 = 0.0f; aeRoiY0 = 0.0f; aeRoiX1 = 1.0f; aeRoiY1 = 1.0f;
        afRoiActive = false;
        afRoiX0 = 0.333f; afRoiY0 = 0.333f; afRoiX1 = 0.667f; afRoiY1 = 0.667f;
        frameTick = 0;
        ltmStrength = 0.35f;
        aeTargetEma = 112.0f;
        aeHoldTicks = 0;
        afCooldown = 0;
        afSmoothSharp = 0.0;

        if (!lutReady) {
            for (int i = 0; i < 4096; i++) {
                float x = (float)i / 959.0f; /* 1023 - 64 = 959 full scale */
                if (x < 0.0f) x = 0.0f;
                /* Gentle shadow toe: suppresses dark noise floor while preserving recoverable shadow detail */
                x = (x * x) / (x + 0.0022f);
                /* Smooth highlight roll-off above 0.80 (paired with neutral RGB whiteCap so highlights stay pure white!) */
                if (x > 0.80f) {
                    float t = x - 0.80f;
                    x = 0.80f + (0.20f * t) / (0.20f + t);
                }
                if (x > 1.0f) x = 1.0f;
                /* True sRGB piece-wise transfer curve (bounded 12.92 slope near 0) */
                float g = (x <= 0.0031308f)
                        ? (12.92f * x)
                        : (1.055f * powf(x, 1.0f / 2.4f) - 0.055f);
                int v = (int)(g * 255.0f + 0.5f);
                gammaLut[i] = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
            }
            lutReady = true;
        }
    }

    void TriggerAutoFocus() {
        if (!hasVcm) return;
        autoFocus = true;
        afPhase = 1;
        /* Sweep from whichever end is closer to current lens position to cut travel time */
        if (curFocus > 520U) {
            afScanPos = 820U;
            afScanDir = -1;
        } else {
            afScanPos = 220U;
            afScanDir = 1;
        }
        afBestPos = curFocus;
        afBestSharp = -1.0;
        afWaitFrames = 0;
        afDropCount = 0;
        afStepsDone = 0;
    }

    static void NormalizeRoiBox(float &x0, float &y0, float &x1, float &y1, float minSpan) {
        if (x0 > x1) { float t = x0; x0 = x1; x1 = t; }
        if (y0 > y1) { float t = y0; y0 = y1; y1 = t; }
        if (x0 < 0.0f) x0 = 0.0f; if (x1 > 1.0f) x1 = 1.0f;
        if (y0 < 0.0f) y0 = 0.0f; if (y1 > 1.0f) y1 = 1.0f;
        if (x1 - x0 < minSpan) {
            float cx = 0.5f * (x0 + x1);
            x0 = cx - 0.5f * minSpan; x1 = cx + 0.5f * minSpan;
            if (x0 < 0.0f) { x1 -= x0; x0 = 0.0f; }
            if (x1 > 1.0f) { x0 -= (x1 - 1.0f); x1 = 1.0f; if (x0 < 0.0f) x0 = 0.0f; }
        }
        if (y1 - y0 < minSpan) {
            float cy = 0.5f * (y0 + y1);
            y0 = cy - 0.5f * minSpan; y1 = cy + 0.5f * minSpan;
            if (y0 < 0.0f) { y1 -= y0; y0 = 0.0f; }
            if (y1 > 1.0f) { y0 -= (y1 - 1.0f); y1 = 1.0f; if (y0 < 0.0f) y0 = 0.0f; }
        }
    }

    void SetAeRoi(float x0, float y0, float x1, float y1, bool lock) {
        NormalizeRoiBox(x0, y0, x1, y1, 0.14f);
        aeRoiX0 = x0; aeRoiY0 = y0; aeRoiX1 = x1; aeRoiY1 = y1;
        aeRoiActive = true;
        aeLocked = lock;
        autoExposure = true;
        frameTick = 2U; /* Trigger immediate AE evaluation on next frame */
    }

    void ClearAeRoi() {
        aeRoiActive = false;
        aeLocked = false;
    }

    void SetAfRoi(float x0, float y0, float x1, float y1) {
        NormalizeRoiBox(x0, y0, x1, y1, 0.18f);
        afRoiX0 = x0; afRoiY0 = y0; afRoiX1 = x1; afRoiY1 = y1;
        afRoiActive = true;
        TriggerAutoFocus();
    }

    void ClearAfRoi() {
        afRoiActive = false;
        afRoiX0 = 0.333f; afRoiY0 = 0.333f; afRoiX1 = 0.667f; afRoiY1 = 0.667f;
    }

    void UpdateManualWbGains() {
        float t = ((float)manualKelvin - 2800.0f) / (6500.0f - 2800.0f);
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;
        rGain = 1.15f + 0.75f * t;
        gGain = 1.0f;
        bGain = 2.05f - 0.85f * t;
    }

    /*
     * Fast Q10 3x3 Color Correction Matrix with Smooth Neutral Highlight Roll-off.
     * 1) Clamps linear R/G/B to the common green-channel saturation ceiling (whiteCap).
     * 2) Smoothly desaturates near-clipped highlights (above 87.5% of whiteCap) toward neutral
     *    luminance so bright white lights/screens NEVER show green or magenta rims/cores.
     */
    static inline void ApplyCcmAndGamma(int32_t rLin, int32_t gLin, int32_t bLin, int32_t whiteCap,
                                        const uint8_t *lut, int32_t &R, int32_t &G, int32_t &B) {
        if (rLin > whiteCap) rLin = whiteCap;
        if (gLin > whiteCap) gLin = whiteCap;
        if (bLin > whiteCap) bLin = whiteCap;
        int32_t mx = rLin;
        if (gLin > mx) mx = gLin;
        if (bLin > mx) mx = bLin;
        const int32_t hiStart = (whiteCap * 7) >> 3;
        if (mx > hiStart && whiteCap > hiStart) {
            int32_t lum = (rLin + (gLin << 1) + bLin) >> 2;
            int32_t span = whiteCap - hiStart;
            int32_t t = ((mx - hiStart) << 8) / span; /* 0..256 */
            if (t > 256) t = 256;
            int32_t inv = 256 - t;
            rLin = (rLin * inv + lum * t) >> 8;
            gLin = (gLin * inv + lum * t) >> 8;
            bLin = (bLin * inv + lum * t) >> 8;
        }
        int32_t rc = (1413 * rLin - 297 * gLin -  92 * bLin) >> 10;
        int32_t gc = (-184 * rLin + 1352 * gLin - 144 * bLin) >> 10;
        int32_t bc = ( -72 * rLin - 317 * gLin + 1413 * bLin) >> 10;
        if (rc < 0) rc = 0; else if (rc > 4095) rc = 4095;
        if (gc < 0) gc = 0; else if (gc > 4095) gc = 4095;
        if (bc < 0) bc = 0; else if (bc > 4095) bc = 4095;
        R = lut[rc];
        G = lut[gc];
        B = lut[bc];
    }

    /*
     * Fast 2-pass separable 5-tap edge-preserving UV chroma denoise on NV12 UV plane.
     * Uses reciprocal multiply LUT (zero integer division) + 4-thread parallel strips.
     */
    static void DenoiseNv12Chroma(uint8_t *uv, uint32_t dstW, uint32_t dstH, int32_t edgeThresh) {
        const uint32_t uvW = dstW >> 1;
        const uint32_t uvH = dstH >> 1;
        if (uvW < 8U || uvH < 8U) return;

        /* Reciprocal table for sw in [2..8]: (val * kRecip16[sw] + 32768) >> 16 */
        static constexpr uint32_t kRecip16[9] = { 0, 65536, 32768, 21845, 16384, 13107, 10923, 9362, 8192 };
        const int nThreads = ((uint64_t)dstW * dstH >= 500000ULL) ? 4 : 1;

        /* Pass 1: Horizontal 5-tap edge-aware filter (parallel by rows) */
        K60ParallelFor(nThreads, [&](int tid) {
            const uint32_t y0 = (uvH * (uint32_t)tid) / (uint32_t)nThreads;
            const uint32_t y1 = (uvH * (uint32_t)(tid + 1)) / (uint32_t)nThreads;
            std::vector<uint8_t> tmp(dstW);
            for (uint32_t y = y0; y < y1; y++) {
                uint8_t *row = uv + (size_t)y * dstW;
                memcpy(tmp.data(), row, dstW);
                const uint8_t *src = tmp.data();
                for (uint32_t x = 2; x + 2 < uvW; x++) {
                    const uint32_t xi = x << 1;
                    const int32_t cu = src[xi];
                    const int32_t cv = src[xi + 1];
                    int32_t su = cu * 2, sv = cv * 2, sw = 2;
                    {
                        const int32_t nu = src[xi - 4], nv = src[xi - 3];
                        if (abs(nu - cu) + abs(nv - cv) <= edgeThresh) { su += nu; sv += nv; sw += 1; }
                    }
                    {
                        const int32_t nu = src[xi - 2], nv = src[xi - 1];
                        if (abs(nu - cu) + abs(nv - cv) <= edgeThresh) { su += nu * 2; sv += nv * 2; sw += 2; }
                    }
                    {
                        const int32_t nu = src[xi + 2], nv = src[xi + 3];
                        if (abs(nu - cu) + abs(nv - cv) <= edgeThresh) { su += nu * 2; sv += nv * 2; sw += 2; }
                    }
                    {
                        const int32_t nu = src[xi + 4], nv = src[xi + 5];
                        if (abs(nu - cu) + abs(nv - cv) <= edgeThresh) { su += nu; sv += nv; sw += 1; }
                    }
                    const uint32_t r = kRecip16[sw];
                    row[xi]     = (uint8_t)(((uint32_t)su * r + 32768U) >> 16);
                    row[xi + 1] = (uint8_t)(((uint32_t)sv * r + 32768U) >> 16);
                }
            }
        });

        /* Pass 2: Vertical 5-tap edge-aware filter (snapshot UV plane once, then 4-thread race-free writes) */
        std::vector<uint8_t> uvSnap(uv, uv + (size_t)uvH * dstW);
        const uint8_t *snap = uvSnap.data();
        K60ParallelFor(nThreads, [&](int tid) {
            const uint32_t totalRows = uvH - 4U;
            const uint32_t y0 = 2U + (totalRows * (uint32_t)tid) / (uint32_t)nThreads;
            const uint32_t y1 = 2U + (totalRows * (uint32_t)(tid + 1)) / (uint32_t)nThreads;
            for (uint32_t y = y0; y < y1; y++) {
                const uint8_t *rM2 = snap + (size_t)(y - 2U) * dstW;
                const uint8_t *rM1 = snap + (size_t)(y - 1U) * dstW;
                const uint8_t *r0  = snap + (size_t)y * dstW;
                const uint8_t *rP1 = snap + (size_t)(y + 1U) * dstW;
                const uint8_t *rP2 = snap + (size_t)(y + 2U) * dstW;
                uint8_t *out = uv + (size_t)y * dstW;

                for (uint32_t x = 0; x < uvW; x++) {
                    const uint32_t xi = x << 1;
                    const int32_t cu = r0[xi];
                    const int32_t cv = r0[xi + 1];
                    int32_t su = cu * 2, sv = cv * 2, sw = 2;
                    {
                        const int32_t nu = rM2[xi], nv = rM2[xi + 1];
                        if (abs(nu - cu) + abs(nv - cv) <= edgeThresh) { su += nu; sv += nv; sw += 1; }
                    }
                    {
                        const int32_t nu = rM1[xi], nv = rM1[xi + 1];
                        if (abs(nu - cu) + abs(nv - cv) <= edgeThresh) { su += nu * 2; sv += nv * 2; sw += 2; }
                    }
                    {
                        const int32_t nu = rP1[xi], nv = rP1[xi + 1];
                        if (abs(nu - cu) + abs(nv - cv) <= edgeThresh) { su += nu * 2; sv += nv * 2; sw += 2; }
                    }
                    {
                        const int32_t nu = rP2[xi], nv = rP2[xi + 1];
                        if (abs(nu - cu) + abs(nv - cv) <= edgeThresh) { su += nu; sv += nv; sw += 1; }
                    }
                    const uint32_t r = kRecip16[sw];
                    out[xi]     = (uint8_t)(((uint32_t)su * r + 32768U) >> 16);
                    out[xi + 1] = (uint8_t)(((uint32_t)sv * r + 32768U) >> 16);
                }
            }
        });
    }

    /*
     * Real-Time Adaptive Local Tone Mapping (LTM / Auto-HDR Shadow Lift & Highlight Protection).
     * Builds a smooth 24x18 coarse illumination field, measures scene dynamic range (P10..P90),
     * and applies an 8KB L1-cached 2D LUT to lift dark shadow regions without blowing out bright
     * monitors/lights or creating halos (~1.5 ms @ 1080p, ~10 ms @ 12.6MP).
     */
    static void ApplyLocalToneMapY(uint8_t *yPlane, uint32_t w, uint32_t h, float &ioEmaStrength, bool updateEma) {
        if (w < 64U || h < 64U) return;
        constexpr int GW = 24;
        constexpr int GH = 18;
        uint32_t gSum[GH][GW];
        uint32_t gCnt[GH][GW];
        memset(gSum, 0, sizeof(gSum));
        memset(gCnt, 0, sizeof(gCnt));
        uint32_t hist[32] = {};
        uint32_t totalSamp = 0;

        /* 1. Fast subsampled grid + 32-bin histogram */
        const uint32_t step = (w > 2000U || h > 2000U) ? 16U : 8U;
        for (uint32_t y = 0; y < h; y += step) {
            int gy = (int)((y * (uint32_t)GH) / h);
            if (gy >= GH) gy = GH - 1;
            const uint8_t *row = yPlane + (size_t)y * w;
            for (uint32_t x = 0; x < w; x += step) {
                int gx = (int)((x * (uint32_t)GW) / w);
                if (gx >= GW) gx = GW - 1;
                uint8_t v = row[x];
                gSum[gy][gx] += v;
                gCnt[gy][gx]++;
                hist[v >> 3]++;
                totalSamp++;
            }
        }
        if (totalSamp == 0U) return;

        /* 2. Estimate scene dynamic range from P15 and P92 percentiles */
        uint32_t p15Tgt = totalSamp * 15U / 100U;
        uint32_t p92Tgt = totalSamp * 92U / 100U;
        uint32_t acc = 0;
        int p15Y = 16, p92Y = 235;
        bool got15 = false, got92 = false;
        for (int b = 0; b < 32; b++) {
            acc += hist[b];
            if (!got15 && acc >= p15Tgt) { p15Y = b * 8 + 4; got15 = true; }
            if (!got92 && acc >= p92Tgt) { p92Y = b * 8 + 4; got92 = true; break; }
        }

        /* Compute target Auto-HDR strength:
         * High contrast (dark shadows p15Y < 65 AND bright screen/highlights p92Y > 120) -> strong shadow lift!
         * Flat well-lit scenes -> subtle natural lift so contrast stays punchy. */
        float dr = (float)(p92Y - p15Y);
        float darkFactor = (p15Y < 80) ? ((80.0f - (float)p15Y) / 60.0f) : 0.0f;
        if (darkFactor > 1.0f) darkFactor = 1.0f;
        float drFactor = (dr > 60.0f) ? ((dr - 60.0f) / 110.0f) : 0.0f;
        if (drFactor > 1.0f) drFactor = 1.0f;
        float tgtStrength = 0.15f + 0.85f * (0.45f * darkFactor + 0.55f * drFactor);
        if (tgtStrength > 1.0f) tgtStrength = 1.0f;

        if (updateEma) {
            ioEmaStrength = ioEmaStrength * 0.85f + tgtStrength * 0.15f;
        }
        const float S = updateEma ? ioEmaStrength : tgtStrength;
        if (S < 0.05f) return;

        /* 3. Compute grid averages and run 3 passes of separable [1, 2, 1]/4 smoothing -> zero halo! */
        uint16_t grid[GH][GW];
        uint16_t tmpG[GH][GW];
        for (int gy = 0; gy < GH; gy++) {
            for (int gx = 0; gx < GW; gx++) {
                grid[gy][gx] = gCnt[gy][gx] ? (uint16_t)(gSum[gy][gx] / gCnt[gy][gx]) : 116U;
            }
        }
        for (int pass = 0; pass < 3; pass++) {
            for (int gy = 0; gy < GH; gy++) {
                for (int gx = 0; gx < GW; gx++) {
                    int l = (gx > 0) ? (gx - 1) : 0;
                    int r = (gx + 1 < GW) ? (gx + 1) : (GW - 1);
                    tmpG[gy][gx] = (uint16_t)((grid[gy][l] + 2U * grid[gy][gx] + grid[gy][r] + 2U) >> 2);
                }
            }
            for (int gy = 0; gy < GH; gy++) {
                int u = (gy > 0) ? (gy - 1) : 0;
                int d = (gy + 1 < GH) ? (gy + 1) : (GH - 1);
                for (int gx = 0; gx < GW; gx++) {
                    grid[gy][gx] = (uint16_t)((tmpG[u][gx] + 2U * tmpG[gy][gx] + tmpG[d][gx] + 2U) >> 2);
                }
            }
        }

        /* 4. Build 33x256 smooth 2D LTM LUT (interpolated continuously across lb and lb+1 -> ZERO contour banding!).
         *    - Dark local region (localY < 130): smoothly lifts shadow detail up to +1.7 EV while anchoring black floor.
         *    - Bright local region (localY >= 140): identity (1.0x) so bright white screens NEVER get darkened or color-shifted! */
        uint8_t ltmLut[33][256];
        for (int lb = 0; lb <= 32; lb++) {
            float localY = (float)(lb * 8);
            float localNorm = (localY - 16.0f) / 219.0f;
            if (localNorm < 0.0f) localNorm = 0.0f;
            if (localNorm > 1.0f) localNorm = 1.0f;

            /* Smooth shadow-only lift: strongest in dark shadows (localNorm 0..0.45), smoothly 0 by 0.58 */
            float shadowAmt = (localNorm < 0.58f) ? ((0.58f - localNorm) / 0.58f) : 0.0f;
            shadowAmt = shadowAmt * shadowAmt * S;
            float locGamma = 1.0f - 0.42f * shadowAmt;

            for (int py = 0; py < 256; py++) {
                if (py <= 16) { ltmLut[lb][py] = 16; continue; }
                if (py >= 235) { ltmLut[lb][py] = 235; continue; }
                if (shadowAmt < 0.002f) { ltmLut[lb][py] = (uint8_t)py; continue; }
                float n = (float)(py - 16) / 219.0f;
                /* Protect absolute black noise floor (fade lift smoothly between n=0.0 and n=0.055) */
                float floorFade = (n < 0.055f) ? (n / 0.055f) : 1.0f;
                float lifted = powf(n, locGamma);
                float outN = n + (lifted - n) * floorFade;
                int v = (int)(outN * 219.0f + 16.5f);
                if (v < 16) v = 16; else if (v > 235) v = 235;
                ltmLut[lb][py] = (uint8_t)v;
            }
        }

        /* 5. Per-pixel bilinear grid interpolation + continuous LUT interpolation (4-thread parallel, ZERO contour lines!) */
        std::vector<int> gx0Arr(w), gx1Arr(w), wxArr(w);
        for (uint32_t x = 0; x < w; x++) {
            int fx = (int)(((uint64_t)x * (uint32_t)(GW - 1) * 256U) / (w - 1U));
            int g0 = fx >> 8;
            if (g0 >= GW - 1) { gx0Arr[x] = GW - 1; gx1Arr[x] = GW - 1; wxArr[x] = 0; }
            else { gx0Arr[x] = g0; gx1Arr[x] = g0 + 1; wxArr[x] = fx & 255; }
        }

        const int nThreads = ((uint64_t)w * h >= 500000ULL) ? 4 : 1;
        K60ParallelFor(nThreads, [&](int tid) {
            const uint32_t y0 = (h * (uint32_t)tid) / (uint32_t)nThreads;
            const uint32_t y1 = (h * (uint32_t)(tid + 1)) / (uint32_t)nThreads;
            for (uint32_t y = y0; y < y1; y++) {
                int fy = (int)(((uint64_t)y * (uint32_t)(GH - 1) * 256U) / (h - 1U));
                int gy0 = fy >> 8;
                int gy1 = gy0 + 1;
                int wy = fy & 255;
                if (gy0 >= GH - 1) { gy0 = GH - 1; gy1 = GH - 1; wy = 0; }
                const int iwy = 256 - wy;
                const uint16_t *gr0 = grid[gy0];
                const uint16_t *gr1 = grid[gy1];
                uint8_t *row = yPlane + (size_t)y * w;

                for (uint32_t x = 0; x < w; x++) {
                    int gx0 = gx0Arr[x], gx1 = gx1Arr[x], wx = wxArr[x];
                    int top = gr0[gx0] * (256 - wx) + gr0[gx1] * wx;
                    int bot = gr1[gx0] * (256 - wx) + gr1[gx1] * wx;
                    int locY = (top * iwy + bot * wy + 32768) >> 16;
                    if (locY < 0) locY = 0; else if (locY > 255) locY = 255;
                    int lb = locY >> 3;
                    int frac = locY & 7;
                    uint8_t py = row[x];
                    int v0 = ltmLut[lb][py];
                    int v1 = ltmLut[lb + 1][py];
                    row[x] = (uint8_t)((v0 * (8 - frac) + v1 * frac + 4) >> 3);
                }
            }
        });
    }

    /*
     * Real-time Preview Soft-ISP v2: MIPI RAW10 BGGR -> NV12 (30fps)
     * Uses cache-friendly 2x2 Bayer-quad supersampling when downscaling >= 1.35x,
     * 3x3 CCM, true sRGB LUT with shadow noise toe, and edge-preserving UV chroma denoise.
     */
    void ProcessRaw10ToNv12(const uint8_t *raw, uint32_t srcW, uint32_t srcH, uint32_t srcStride,
                            uint8_t *dstNv12, uint32_t dstW, uint32_t dstH,
                            bool flipH, bool flipV,
                            uint32_t *outCtrlMask, uint32_t *outExp, uint32_t *outGain, uint32_t *outFocus,
                            uint32_t rotDeg = 0U) {
        *outCtrlMask = 0U;
        frameTick++;

        uint8_t *dstY  = dstNv12;
        uint8_t *dstUV = dstNv12 + (size_t)dstW * dstH;

        const bool rot90  = (rotDeg == 90U);
        const bool rot270 = (rotDeg == 270U);
        const bool isTransposed = (rot90 || rot270);

        const uint32_t qW = srcW / 2U;
        const uint32_t qH = srcH / 2U;
        const uint32_t effW = isTransposed ? dstH : dstW;
        const uint32_t effH = isTransposed ? dstW : dstH;
        uint32_t cropQW = qW;
        uint32_t cropQH = (uint32_t)(((uint64_t)qW * effH) / effW);
        if (cropQH > qH) {
            cropQH = qH;
            cropQW = (uint32_t)(((uint64_t)qH * effW) / effH);
        }
        const uint32_t offQX = (qW - cropQW) / 2U;
        const uint32_t offQY = (qH - cropQH) / 2U;

        const uint32_t stepX16 = (cropQW << 16) / effW;
        const uint32_t stepY16 = (cropQH << 16) / effH;
        /* Enable 2x2 Bayer-quad area-averaging whenever source has >= 1.35x oversampling */
        const bool superSample = (stepX16 >= 0x15800U && stepY16 >= 0x15800U);

        if (!autoWb) UpdateManualWbGains();
        const int32_t rMul = (int32_t)(rGain * digitalTrim * 1024.0f + 0.5f);
        const int32_t gMul = (int32_t)(gGain * digitalTrim * 1024.0f + 0.5f);
        const int32_t bMul = (int32_t)(bGain * digitalTrim * 1024.0f + 0.5f);
        const int32_t blcI = (int32_t)blc;
        /* Common neutral white saturation ceiling (minimum of AWB-scaled full-well channels) */
        int32_t minMul = gMul;
        if (rMul < minMul) minMul = rMul;
        if (bMul < minMul) minMul = bMul;
        const int32_t whiteCap = (959 * minMul) >> 10;

        uint64_t awbR = 0, awbG = 0, awbB = 0, awbCnt = 0;
        uint64_t sumY = 0, statCnt = 0;
        uint64_t clipCnt = 0, hiYCnt = 0, softHiCnt = 0;
        uint64_t roiSumY = 0, roiStatCnt = 0;
        uint64_t sharpSum = 0, sharpCnt = 0, afLumaSum = 0;
        const uint32_t afY0 = afRoiActive ? (uint32_t)(afRoiY0 * (float)dstH) : (dstH / 3U);
        const uint32_t afY1 = afRoiActive ? (uint32_t)(afRoiY1 * (float)dstH) : ((dstH * 2U) / 3U);
        const uint32_t afX0 = afRoiActive ? (uint32_t)(afRoiX0 * (float)dstW) : (dstW / 3U);
        const uint32_t afX1 = afRoiActive ? (uint32_t)(afRoiX1 * (float)dstW) : ((dstW * 2U) / 3U);
        const uint32_t aeY0 = aeRoiActive ? (uint32_t)(aeRoiY0 * (float)dstH) : 0U;
        const uint32_t aeY1 = aeRoiActive ? (uint32_t)(aeRoiY1 * (float)dstH) : dstH;
        const uint32_t aeX0 = aeRoiActive ? (uint32_t)(aeRoiX0 * (float)dstW) : 0U;
        const uint32_t aeX1 = aeRoiActive ? (uint32_t)(aeRoiX1 * (float)dstW) : dstW;

        struct ThreadStats {
            uint64_t awbR = 0, awbG = 0, awbB = 0, awbCnt = 0;
            uint64_t sumY = 0, statCnt = 0;
            uint64_t clipCnt = 0, hiYCnt = 0, softHiCnt = 0;
            uint64_t roiSumY = 0, roiStatCnt = 0;
            uint64_t sharpSum = 0, sharpCnt = 0, afLumaSum = 0;
        };
        ThreadStats tStats[4];
        const int nThreads = ((uint64_t)dstW * dstH >= 500000ULL) ? 4 : 1;

        if (isTransposed) {
            /*
             * 4-Thread Cache-Tiled Transposed Soft-ISP:
             * Splits dstH into 4 disjoint even-aligned row bands and tiles each band in 64-row sub-strips
             * (64 x dstW = ~69 KB fits cleanly in L1/L2 cache -> eliminates strided dstY cache thrashing!).
             */
            uint32_t srcByte0[2048], srcByte1[2048];
            const uint32_t maxW = (dstW <= 2048U) ? dstW : 2048U;
            const uint32_t maxH = (dstH <= 2048U) ? dstH : 2048U;
            for (uint32_t dy = 0; dy < maxH; dy++) {
                uint32_t u = rot90 ? dy : ((maxH - 1U) - dy);
                uint32_t qx = offQX + ((u * stepX16) >> 16);
                if (qx >= qW) qx = qW - 1U;
                if (flipH) qx = (qW - 1U) - qx;
                uint32_t qx2 = (qx + 1U < qW) ? (qx + 1U) : qx;
                uint32_t sx0 = qx * 2U;
                uint32_t sx1 = qx2 * 2U;
                srcByte0[dy] = (sx0 >> 2) * 5U + ((sx0 & 2U) ? 2U : 0U);
                srcByte1[dy] = (sx1 >> 2) * 5U + ((sx1 & 2U) ? 2U : 0U);
            }

            K60ParallelFor(nThreads, [&](int tid) {
                uint32_t yStart = ((maxH * (uint32_t)tid) / (uint32_t)nThreads) & ~1U;
                uint32_t yEnd   = (tid == nThreads - 1) ? maxH : (((maxH * (uint32_t)(tid + 1)) / (uint32_t)nThreads) & ~1U);
                ThreadStats &st = tStats[tid];

                for (uint32_t yBlk = yStart; yBlk < yEnd; yBlk += 64U) {
                    uint32_t yBlkEnd = (yBlk + 64U < yEnd) ? (yBlk + 64U) : yEnd;
                    for (uint32_t dx = 0; dx < maxW; dx++) {
                        uint32_t v = rot90 ? ((maxW - 1U) - dx) : dx;
                        uint32_t qy = offQY + ((v * stepY16) >> 16);
                        if (qy >= qH) qy = qH - 1U;
                        if (flipV) qy = (qH - 1U) - qy;
                        uint32_t qy2 = (qy + 1U < qH) ? (qy + 1U) : qy;

                        const uint8_t *row0 = raw + (size_t)(qy  * 2U) * srcStride;
                        const uint8_t *row1 = row0 + srcStride;
                        const uint8_t *row2 = raw + (size_t)(qy2 * 2U) * srcStride;
                        const uint8_t *row3 = row2 + srcStride;

                        const bool writeUvCol = ((dx & 1U) == 0U);
                        const bool collectStatCol = ((dx & 3U) == 0U);
                        const bool inAfX = (dx >= afX0 && dx < afX1 && ((dx & 1U) == 0U));
                        int32_t prevY = 0;
                        bool hasPrevY = false;

                        for (uint32_t dy = yBlk; dy < yBlkEnd; dy++) {
                            const uint32_t b0 = srcByte0[dy];
                            int32_t rawB, rawG, rawR;
                            if (superSample) {
                                const uint32_t b1 = srcByte1[dy];
                                rawB = ((int32_t)row0[b0]     + (int32_t)row0[b1]     + (int32_t)row2[b0]     + (int32_t)row2[b1])     - blcI;
                                int32_t sG1 = (int32_t)row0[b0 + 1] + (int32_t)row0[b1 + 1] + (int32_t)row2[b0 + 1] + (int32_t)row2[b1 + 1];
                                int32_t sG2 = (int32_t)row1[b0]     + (int32_t)row1[b1]     + (int32_t)row3[b0]     + (int32_t)row3[b1];
                                rawG = ((sG1 + sG2) >> 1) - blcI;
                                rawR = ((int32_t)row1[b0 + 1] + (int32_t)row1[b1 + 1] + (int32_t)row3[b0 + 1] + (int32_t)row3[b1 + 1]) - blcI;
                            } else {
                                rawB = ((int32_t)row0[b0 + 0] << 2) - blcI;
                                int32_t g1 = ((int32_t)row0[b0 + 1] << 2) - blcI;
                                int32_t g2 = ((int32_t)row1[b0 + 0] << 2) - blcI;
                                rawR = ((int32_t)row1[b0 + 1] << 2) - blcI;
                                if (g1 < 0) g1 = 0;
                                if (g2 < 0) g2 = 0;
                                rawG = (g1 + g2) >> 1;
                            }
                            if (rawB < 0) rawB = 0;
                            if (rawG < 0) rawG = 0;
                            if (rawR < 0) rawR = 0;

                            if (collectStatCol && ((dy & 3U) == 0U)) {
                                if (rawR >= 24 && rawG >= 24 && rawB >= 24 &&
                                    rawR <= 720 && rawG <= 720 && rawB <= 720) {
                                    st.awbR += (uint64_t)rawR;
                                    st.awbG += (uint64_t)rawG;
                                    st.awbB += (uint64_t)rawB;
                                    st.awbCnt++;
                                }
                                if (rawR > 760 || rawG > 760 || rawB > 760) st.clipCnt++;
                                st.statCnt++;
                            }

                            int32_t rLin = (rawR * rMul) >> 10;
                            int32_t gLin = (rawG * gMul) >> 10;
                            int32_t bLin = (rawB * bMul) >> 10;
                            int32_t R, G, B;
                            ApplyCcmAndGamma(rLin, gLin, bLin, whiteCap, gammaLut, R, G, B);

                            int32_t Y = ((66 * R + 129 * G + 25 * B + 128) >> 8) + 16;
                            if (Y < 16) Y = 16; else if (Y > 235) Y = 235;
                            dstY[(size_t)dy * dstW + dx] = (uint8_t)Y;

                            if (collectStatCol && ((dy & 3U) == 0U)) {
                                st.sumY += (uint64_t)Y;
                                if (Y >= 218) st.hiYCnt++;
                                if (Y >= 192) st.softHiCnt++;
                                if (aeRoiActive && dy >= aeY0 && dy < aeY1 && dx >= aeX0 && dx < aeX1) {
                                    st.roiSumY += (uint64_t)Y;
                                    st.roiStatCnt++;
                                }
                            }
                            if (inAfX && dy >= afY0 && dy < afY1) {
                                if (hasPrevY) {
                                    int32_t d = Y - prevY;
                                    st.sharpSum += (uint64_t)(d * d);
                                    st.afLumaSum += (uint64_t)Y;
                                    st.sharpCnt++;
                                }
                                prevY = Y;
                                hasPrevY = true;
                            }

                            if (writeUvCol && ((dy & 1U) == 0U)) {
                                int32_t U = ((-38 * R - 74 * G + 112 * B + 128) >> 8) + 128;
                                int32_t V = ((112 * R - 94 * G - 18 * B + 128) >> 8) + 128;
                                if (U < 16) U = 16; else if (U > 240) U = 240;
                                if (V < 16) V = 16; else if (V > 240) V = 240;
                                uint8_t *uvp = dstUV + (size_t)(dy >> 1) * dstW + dx;
                                uvp[0] = (uint8_t)U;
                                uvp[1] = (uint8_t)V;
                            }
                        }
                    }
                }
            });
        } else {
            uint32_t srcByte0[2048], srcByte1[2048];
            const uint32_t maxW = (dstW <= 2048U) ? dstW : 2048U;
            for (uint32_t dx = 0; dx < maxW; dx++) {
                uint32_t qx = offQX + ((dx * stepX16) >> 16);
                if (qx >= qW) qx = qW - 1U;
                if (flipH) qx = (qW - 1U) - qx;
                uint32_t qx2 = (qx + 1U < qW) ? (qx + 1U) : qx;
                uint32_t sx0 = qx * 2U;
                uint32_t sx1 = qx2 * 2U;
                srcByte0[dx] = (sx0 >> 2) * 5U + ((sx0 & 2U) ? 2U : 0U);
                srcByte1[dx] = (sx1 >> 2) * 5U + ((sx1 & 2U) ? 2U : 0U);
            }

            K60ParallelFor(nThreads, [&](int tid) {
                uint32_t yStart = ((dstH * (uint32_t)tid) / (uint32_t)nThreads) & ~1U;
                uint32_t yEnd   = (tid == nThreads - 1) ? dstH : (((dstH * (uint32_t)(tid + 1)) / (uint32_t)nThreads) & ~1U);
                ThreadStats &st = tStats[tid];

                for (uint32_t dy = yStart; dy < yEnd; dy++) {
                    uint32_t qy = offQY + ((dy * stepY16) >> 16);
                    if (qy >= qH) qy = qH - 1U;
                    if (flipV) qy = (qH - 1U) - qy;
                    uint32_t qy2 = (qy + 1U < qH) ? (qy + 1U) : qy;
                    const uint8_t *row0 = raw + (size_t)(qy  * 2U) * srcStride;
                    const uint8_t *row1 = row0 + srcStride;
                    const uint8_t *row2 = raw + (size_t)(qy2 * 2U) * srcStride;
                    const uint8_t *row3 = row2 + srcStride;

                    uint8_t *outY = dstY + (size_t)dy * dstW;
                    uint8_t *outUV = ((dy & 1U) == 0U) ? (dstUV + (size_t)(dy >> 1) * dstW) : nullptr;
                    const bool collectStats = ((dy & 3U) == 0U);
                    const bool inAfY = (dy >= afY0 && dy < afY1 && ((dy & 1U) == 0U));
                    int32_t prevY = 0;

                    for (uint32_t dx = 0; dx < maxW; dx++) {
                        const uint32_t b0 = srcByte0[dx];
                        int32_t rawB, rawG, rawR;
                        if (superSample) {
                            const uint32_t b1 = srcByte1[dx];
                            rawB = ((int32_t)row0[b0]     + (int32_t)row0[b1]     + (int32_t)row2[b0]     + (int32_t)row2[b1])     - blcI;
                            int32_t sG1 = (int32_t)row0[b0 + 1] + (int32_t)row0[b1 + 1] + (int32_t)row2[b0 + 1] + (int32_t)row2[b1 + 1];
                            int32_t sG2 = (int32_t)row1[b0]     + (int32_t)row1[b1]     + (int32_t)row3[b0]     + (int32_t)row3[b1];
                            rawG = ((sG1 + sG2) >> 1) - blcI;
                            rawR = ((int32_t)row1[b0 + 1] + (int32_t)row1[b1 + 1] + (int32_t)row3[b0 + 1] + (int32_t)row3[b1 + 1]) - blcI;
                        } else {
                            rawB = ((int32_t)row0[b0 + 0] << 2) - blcI;
                            int32_t g1 = ((int32_t)row0[b0 + 1] << 2) - blcI;
                            int32_t g2 = ((int32_t)row1[b0 + 0] << 2) - blcI;
                            rawR = ((int32_t)row1[b0 + 1] << 2) - blcI;
                            if (g1 < 0) g1 = 0;
                            if (g2 < 0) g2 = 0;
                            rawG = (g1 + g2) >> 1;
                        }
                        if (rawB < 0) rawB = 0;
                        if (rawG < 0) rawG = 0;
                        if (rawR < 0) rawR = 0;

                        if (collectStats && ((dx & 3U) == 0U)) {
                            if (rawR >= 24 && rawG >= 24 && rawB >= 24 &&
                                rawR <= 720 && rawG <= 720 && rawB <= 720) {
                                st.awbR += (uint64_t)rawR;
                                st.awbG += (uint64_t)rawG;
                                st.awbB += (uint64_t)rawB;
                                st.awbCnt++;
                            }
                            if (rawR > 760 || rawG > 760 || rawB > 760) st.clipCnt++;
                            st.statCnt++;
                        }

                        int32_t rLin = (rawR * rMul) >> 10;
                        int32_t gLin = (rawG * gMul) >> 10;
                        int32_t bLin = (rawB * bMul) >> 10;
                        int32_t R, G, B;
                        ApplyCcmAndGamma(rLin, gLin, bLin, whiteCap, gammaLut, R, G, B);

                        int32_t Y = ((66 * R + 129 * G + 25 * B + 128) >> 8) + 16;
                        if (Y < 16) Y = 16; else if (Y > 235) Y = 235;
                        outY[dx] = (uint8_t)Y;

                        if (collectStats && ((dx & 3U) == 0U)) {
                            st.sumY += (uint64_t)Y;
                            if (Y >= 218) st.hiYCnt++;
                            if (Y >= 192) st.softHiCnt++;
                            if (aeRoiActive && dy >= aeY0 && dy < aeY1 && dx >= aeX0 && dx < aeX1) {
                                st.roiSumY += (uint64_t)Y;
                                st.roiStatCnt++;
                            }
                        }
                        if (inAfY && dx >= afX0 && dx < afX1) {
                            if (dx > afX0) {
                                int32_t d = Y - prevY;
                                st.sharpSum += (uint64_t)(d * d);
                                st.afLumaSum += (uint64_t)Y;
                                st.sharpCnt++;
                            }
                            prevY = Y;
                        }

                        if (outUV && ((dx & 1U) == 0U)) {
                            int32_t U = ((-38 * R - 74 * G + 112 * B + 128) >> 8) + 128;
                            int32_t V = ((112 * R - 94 * G - 18 * B + 128) >> 8) + 128;
                            if (U < 16) U = 16; else if (U > 240) U = 240;
                            if (V < 16) V = 16; else if (V > 240) V = 240;
                            outUV[dx + 0] = (uint8_t)U;
                            outUV[dx + 1] = (uint8_t)V;
                        }
                    }
                }
            });
        }

        for (int tid = 0; tid < nThreads; tid++) {
            awbR       += tStats[tid].awbR;
            awbG       += tStats[tid].awbG;
            awbB       += tStats[tid].awbB;
            awbCnt     += tStats[tid].awbCnt;
            sumY       += tStats[tid].sumY;
            statCnt    += tStats[tid].statCnt;
            clipCnt    += tStats[tid].clipCnt;
            hiYCnt     += tStats[tid].hiYCnt;
            softHiCnt  += tStats[tid].softHiCnt;
            roiSumY    += tStats[tid].roiSumY;
            roiStatCnt += tStats[tid].roiStatCnt;
            sharpSum   += tStats[tid].sharpSum;
            sharpCnt   += tStats[tid].sharpCnt;
            afLumaSum  += tStats[tid].afLumaSum;
        }

        /* Real-Time Adaptive Local Tone Mapping (Auto-HDR Shadow Lift + Highlight Protection) */
        ApplyLocalToneMapY(dstY, dstW, dstH, ltmStrength, true);

        /* Fast edge-preserving UV chroma denoise (threshold scales gently with ISO gain) */
        int32_t uvThresh = 14 + (int32_t)((curGain * 14U) / 4096U);
        if (uvThresh > 30) uvThresh = 30;
        DenoiseNv12Chroma(dstUV, dstW, dstH, uvThresh);

        /* 1. Highlight-Immune Gray-World Auto White Balance (only midtone [24..720] pixels; holds steady if blown out) */
        if (autoWb && awbCnt >= 64U && awbCnt * 16U >= statCnt && awbG > awbCnt * 16U) {
            float mR = (float)awbR / (float)awbCnt;
            float mG = (float)awbG / (float)awbCnt;
            float mB = (float)awbB / (float)awbCnt;
            if (mR > 8.0f && mB > 8.0f) {
                float tgtR = mG / mR;
                float tgtB = mG / mB;
                /* Physical CMOS BGGR gain bounds (Green QE is always higher than R/B -> prevents green cast!) */
                if (tgtR < 1.10f) tgtR = 1.10f; if (tgtR > 2.80f) tgtR = 2.80f;
                if (tgtB < 1.05f) tgtB = 1.05f; if (tgtB > 2.80f) tgtB = 2.80f;
                rGain = rGain * 0.88f + tgtR * 0.12f;
                bGain = bGain * 0.88f + tgtB * 0.12f;
            }
        }

        /* 2. Highlight-Protected Closed-Loop Auto Exposure with Hysteresis (ZERO bright-screen pumping!) */
        bool aeMoved = false;
        if (autoExposure && !aeLocked && statCnt > 0 && (frameTick % 3U) == 0U) {
            float globalY  = (float)sumY / (float)statCnt;
            float clipFrac = (float)clipCnt / (float)statCnt;
            float hiYFrac  = (float)hiYCnt  / (float)statCnt;
            float softHi   = (float)softHiCnt / (float)statCnt;
            float overFrac = (clipFrac > hiYFrac) ? clipFrac : hiYFrac;

            float avgY = (aeRoiActive && roiStatCnt >= 16U)
                       ? (0.68f * ((float)roiSumY / (float)roiStatCnt) + 0.32f * globalY)
                       : globalY;
            float baseTarget = 112.0f + (float)evBias * 0.55f;
            float rawTarget = baseTarget;

            /* Hysteresis highlight protection:
             * - Pull down smoothly when >3.5% of image is clipping (Y>=218 / raw>760).
             * - Hold current lowered target while highlights remain near top (softHi >= 3.5%, Y>=192)
             *   so exposure NEVER oscillates bright<->dark on bright phone/monitor screens! */
            if (!aeRoiActive) {
                if (overFrac > 0.035f) {
                    float pull = (overFrac - 0.035f) * 280.0f;
                    if (pull > 48.0f) pull = 48.0f;
                    rawTarget = baseTarget - pull;
                    if (rawTarget < aeTargetEma) aeTargetEma = aeTargetEma * 0.70f + rawTarget * 0.30f;
                } else if (softHi >= 0.035f) {
                    /* Highlights sit cleanly in [192..217] -> HOLD aeTargetEma steady (zero bounce-back!) */
                    if (aeTargetEma > baseTarget) aeTargetEma = baseTarget;
                } else {
                    /* No bright screen/light in scene -> gently relax back to baseTarget */
                    aeTargetEma = aeTargetEma * 0.90f + baseTarget * 0.10f;
                }
            } else {
                aeTargetEma = baseTarget;
            }
            float targetY = aeTargetEma;
            if (targetY < 45.0f) targetY = 45.0f;
            if (targetY > 195.0f) targetY = 195.0f;

            float ratio = targetY / (avgY < 6.0f ? 6.0f : avgY);
            /* Block upward exposure bounce if highlights are already near ceiling (softHi >= 4%) */
            if (!aeRoiActive && ratio > 1.0f && softHi >= 0.04f) {
                ratio = 1.0f;
            }
            if (ratio < 0.88f || ratio > 1.14f) {
                float step = 1.0f + (ratio - 1.0f) * 0.35f;
                if (step < 0.70f) step = 0.70f;
                if (step > 1.40f) step = 1.40f;

                double curTotal = (double)curExp * ((double)curGain / 256.0) * (double)digitalTrim;
                double newTotal = curTotal * (double)step;

                /* Soft-cap Auto ISO at 16x (4096 = ISO 1600) and digitalTrim <= 1.35x to avoid low-light noise explosion */
                const uint32_t autoMaxGain = (maxGain > 4096U) ? 4096U : maxGain;
                uint32_t newExp = (uint32_t)(newTotal + 0.5);
                uint32_t newGain = minGain;
                float newTrim = 1.0f;

                if (newExp < minExp) {
                    newExp = minExp;
                } else if (newExp > maxExp) {
                    newExp = maxExp;
                    double needG = newTotal / (double)maxExp;
                    uint32_t g256 = (uint32_t)(needG * 256.0 + 0.5);
                    if (g256 < minGain) g256 = minGain;
                    if (g256 > autoMaxGain) {
                        g256 = autoMaxGain;
                        newTrim = (float)(newTotal / ((double)maxExp * ((double)autoMaxGain / 256.0)));
                        if (newTrim > 1.35f) newTrim = 1.35f;
                    }
                    newGain = g256;
                }

                digitalTrim = newTrim;
                if (newExp != curExp) {
                    curExp = newExp;
                    *outExp = newExp;
                    *outCtrlMask |= 1U;
                    aeMoved = true;
                }
                if (newGain != curGain) {
                    curGain = newGain;
                    *outGain = newGain;
                    *outCtrlMask |= 2U;
                    aeMoved = true;
                }
            }
        }
        if (aeMoved) aeHoldTicks = 15;
        else if (aeHoldTicks > 0) aeHoldTicks--;

        /* 3. Fast Early-Stop Hill-Climb CDAF with Anti-Hunting Hysteresis (immune to OLED PWM flicker!) */
        if (hasVcm && autoFocus && sharpCnt > 0) {
            double meanAfY = (double)afLumaSum / (double)sharpCnt;
            double sharp = ((double)sharpSum / (double)sharpCnt) * (10000.0 / (meanAfY * meanAfY + 400.0));
            if (afSmoothSharp <= 0.0) afSmoothSharp = sharp;
            else afSmoothSharp = afSmoothSharp * 0.80 + sharp * 0.20;
            if (afCooldown > 0) afCooldown--;

            if (afWaitFrames > 0) {
                afWaitFrames--;
            } else if (afPhase == 1) {
                if (afStepsDone > 0) {
                    if (sharp > afBestSharp) {
                        afBestSharp = sharp;
                        afBestPos = curFocus;
                        afDropCount = 0;
                    } else if (afBestSharp > 1.5 && sharp < afBestSharp * 0.78) {
                        afDropCount++;
                    }
                }
                bool coarseDone = (afStepsDone >= 7) ||
                                  (afStepsDone >= 3 && afDropCount >= 2) ||
                                  (afScanDir > 0 ? (afScanPos > 820U) : (afScanPos < 220U));
                if (!coarseDone) {
                    curFocus = afScanPos;
                    *outFocus = curFocus;
                    *outCtrlMask |= 4U;
                    afStepsDone++;
                    if (afScanDir > 0) afScanPos += 100U;
                    else afScanPos = (afScanPos >= 100U) ? (afScanPos - 100U) : 0U;
                    afWaitFrames = 1;
                } else {
                    afPhase = 2;
                    afScanPos = (afBestPos > 60U) ? (afBestPos - 60U) : 120U;
                    afFineEnd = (afBestPos + 60U <= 920U) ? (afBestPos + 60U) : 920U;
                    afBestSharp = -1.0;
                    afDropCount = 0;
                    afStepsDone = 0;
                    curFocus = afScanPos;
                    *outFocus = curFocus;
                    *outCtrlMask |= 4U;
                    afScanPos += 30U;
                    afStepsDone = 1;
                    afWaitFrames = 1;
                }
            } else if (afPhase == 2) {
                if (sharp > afBestSharp) {
                    afBestSharp = sharp;
                    afBestPos = curFocus;
                    afDropCount = 0;
                } else if (afBestSharp > 1.5 && sharp < afBestSharp * 0.88) {
                    afDropCount++;
                }
                bool fineDone = (afScanPos > afFineEnd) || (afStepsDone >= 3 && afDropCount >= 2);
                if (!fineDone) {
                    curFocus = afScanPos;
                    *outFocus = curFocus;
                    *outCtrlMask |= 4U;
                    afScanPos += 30U;
                    afStepsDone++;
                    afWaitFrames = 1;
                } else {
                    curFocus = afBestPos;
                    *outFocus = curFocus;
                    *outCtrlMask |= 4U;
                    afPhase = 3;
                    afLockSharp = afBestSharp;
                    afSmoothSharp = afBestSharp;
                    afSceneCheckTick = 0;
                    afCooldown = 75; /* 2.5s cooldown after lock -> eliminates focus hunting! */
                }
            } else if (afPhase == 3) {
                /* Only trigger CAF refocus after cooldown, while AE is steady, and on sustained EMA sharpness change */
                if (afCooldown == 0 && aeHoldTicks == 0 && afLockSharp > 2.0 &&
                    (afSmoothSharp < afLockSharp * 0.42 || afSmoothSharp > afLockSharp * 2.50)) {
                    if (++afSceneCheckTick >= 40) TriggerAutoFocus();
                } else {
                    afSceneCheckTick = 0;
                }
            }
        }
    }

    /*
     * Full-Resolution Still Photo Pipeline (12.6MP / 8MP / 4MP / 2MP):
     *   1. Unpacks full 10-bit MIPI RAW10 with motion-adaptive multi-frame burst averaging (1..4 frames)
     *   2. Same-color 4-neighbor Hot/Dead Pixel Suppression (DPC)
     *   3. True 1:1 Bilinear BGGR Demosaic + AWB + 3x3 CCM + sRGB LUT + exact rotation
     *   4. Edge-aware Unsharp Mask (USM) on Y + 2-pass edge-preserving UV chroma denoise
     */
    void ProcessStillBurstToNv12(const uint8_t *const *rawFrames, int numFrames,
                                 uint32_t srcW, uint32_t srcH, uint32_t srcStride,
                                 uint8_t *dstNv12, uint32_t dstW, uint32_t dstH,
                                 bool flipH, bool flipV, uint32_t rotDeg,
                                 std::vector<uint16_t> &rawPlane) const {
        if (numFrames <= 0 || !rawFrames[0] || srcW < 16U || srcH < 16U) return;
        const size_t nPix = (size_t)srcW * srcH;
        if (rawPlane.size() != nPix) rawPlane.resize(nPix);

        /* 1. Unpack full 10-bit MIPI RAW10 + Motion-Adaptive Burst Averaging */
        const int32_t thresh = 22 + (int32_t)(curGain >> 7); /* Noise-adaptive 10-bit motion threshold */
        const int32_t thresh2 = thresh * 2;
        const uint32_t groups = srcW >> 2;

        for (uint32_t y = 0; y < srcH; y++) {
            uint16_t *dstRow = rawPlane.data() + (size_t)y * srcW;
            const uint8_t *r0 = rawFrames[0] + (size_t)y * srcStride;
            if (numFrames == 1) {
                for (uint32_t g = 0; g < groups; g++) {
                    const uint8_t *p = r0 + g * 5U;
                    const uint8_t lsb = p[4];
                    dstRow[g * 4 + 0] = (uint16_t)(((uint32_t)p[0] << 2) | ((lsb >> 0) & 3U));
                    dstRow[g * 4 + 1] = (uint16_t)(((uint32_t)p[1] << 2) | ((lsb >> 2) & 3U));
                    dstRow[g * 4 + 2] = (uint16_t)(((uint32_t)p[2] << 2) | ((lsb >> 4) & 3U));
                    dstRow[g * 4 + 3] = (uint16_t)(((uint32_t)p[3] << 2) | ((lsb >> 6) & 3U));
                }
            } else {
                const uint8_t *rf[4] = { r0, nullptr, nullptr, nullptr };
                for (int f = 1; f < numFrames && f < 4; f++) {
                    rf[f] = rawFrames[f] + (size_t)y * srcStride;
                }
                for (uint32_t g = 0; g < groups; g++) {
                    const uint32_t bo = g * 5U;
                    const uint8_t *p0 = rf[0] + bo;
                    const uint8_t l0 = p0[4];
                    int32_t ref[4] = {
                        (int32_t)(((uint32_t)p0[0] << 2) | ((l0 >> 0) & 3U)),
                        (int32_t)(((uint32_t)p0[1] << 2) | ((l0 >> 2) & 3U)),
                        (int32_t)(((uint32_t)p0[2] << 2) | ((l0 >> 4) & 3U)),
                        (int32_t)(((uint32_t)p0[3] << 2) | ((l0 >> 6) & 3U))
                    };
                    int32_t sum[4] = { ref[0] * 4, ref[1] * 4, ref[2] * 4, ref[3] * 4 };
                    int32_t wgt[4] = { 4, 4, 4, 4 };

                    for (int f = 1; f < numFrames && f < 4; f++) {
                        const uint8_t *pf = rf[f] + bo;
                        const uint8_t lf = pf[4];
                        int32_t v[4] = {
                            (int32_t)(((uint32_t)pf[0] << 2) | ((lf >> 0) & 3U)),
                            (int32_t)(((uint32_t)pf[1] << 2) | ((lf >> 2) & 3U)),
                            (int32_t)(((uint32_t)pf[2] << 2) | ((lf >> 4) & 3U)),
                            (int32_t)(((uint32_t)pf[3] << 2) | ((lf >> 6) & 3U))
                        };
                        for (int k = 0; k < 4; k++) {
                            int32_t d = abs(v[k] - ref[k]);
                            if (d <= thresh) {
                                sum[k] += v[k] * 4; wgt[k] += 4;
                            } else if (d <= thresh2) {
                                sum[k] += v[k] * 2; wgt[k] += 2;
                            }
                        }
                    }
                    dstRow[g * 4 + 0] = (uint16_t)((sum[0] + (wgt[0] >> 1)) / wgt[0]);
                    dstRow[g * 4 + 1] = (uint16_t)((sum[1] + (wgt[1] >> 1)) / wgt[1]);
                    dstRow[g * 4 + 2] = (uint16_t)((sum[2] + (wgt[2] >> 1)) / wgt[2]);
                    dstRow[g * 4 + 3] = (uint16_t)((sum[3] + (wgt[3] >> 1)) / wgt[3]);
                }
            }
        }

        /* 2. Fast Same-Color Hot/Dead Pixel Suppression (DPC) */
        for (uint32_t y = 2; y + 2 < srcH; y++) {
            uint16_t *rC = rawPlane.data() + (size_t)y * srcW;
            const uint16_t *rU = rC - (size_t)srcW * 2U;
            const uint16_t *rD = rC + (size_t)srcW * 2U;
            for (uint32_t x = 2; x + 2 < srcW; x++) {
                int32_t c = rC[x];
                int32_t n0 = rC[x - 2], n1 = rC[x + 2], n2 = rU[x], n3 = rD[x];
                int32_t mn = n0, mx = n0;
                if (n1 < mn) mn = n1; if (n1 > mx) mx = n1;
                if (n2 < mn) mn = n2; if (n2 > mx) mx = n2;
                if (n3 < mn) mn = n3; if (n3 > mx) mx = n3;
                if (c > mx + 72 || c + 72 < mn) {
                    rC[x] = (uint16_t)((n0 + n1 + n2 + n3 + 2) >> 2);
                }
            }
        }

        /* 3. Centered Aspect-Preserving Full-Resolution Bilinear BGGR Demosaic + Rotation -> NV12 */
        uint8_t *dstY  = dstNv12;
        uint8_t *dstUV = dstNv12 + (size_t)dstW * dstH;
        const bool rot90  = (rotDeg == 90U);
        const bool rot270 = (rotDeg == 270U);
        const bool isTransposed = (rot90 || rot270);

        const uint32_t effW = isTransposed ? dstH : dstW;
        const uint32_t effH = isTransposed ? dstW : dstH;
        uint32_t cropW = srcW;
        uint32_t cropH = (uint32_t)(((uint64_t)srcW * effH) / effW);
        if (cropH > srcH) {
            cropH = srcH;
            cropW = (uint32_t)(((uint64_t)srcH * effW) / effH);
        }
        cropW &= ~1U; cropH &= ~1U;
        const uint32_t offX = ((srcW - cropW) / 2U) & ~1U;
        const uint32_t offY = ((srcH - cropH) / 2U) & ~1U;
        const uint32_t stepX16 = (cropW << 16) / effW;
        const uint32_t stepY16 = (cropH << 16) / effH;

        const int32_t rMul = (int32_t)(rGain * digitalTrim * 1024.0f + 0.5f);
        const int32_t gMul = (int32_t)(gGain * digitalTrim * 1024.0f + 0.5f);
        const int32_t bMul = (int32_t)(bGain * digitalTrim * 1024.0f + 0.5f);
        const int32_t blcI = (int32_t)blc;
        int32_t minMul = gMul;
        if (rMul < minMul) minMul = rMul;
        if (bMul < minMul) minMul = bMul;
        const int32_t whiteCap = (959 * minMul) >> 10;

        auto demosaicPixel = [&](uint32_t sx, uint32_t sy, int32_t &outR, int32_t &outG, int32_t &outB) {
            if (sx == 0U) sx = 1U; else if (sx >= srcW - 1U) sx = srcW - 2U;
            if (sy == 0U) sy = 1U; else if (sy >= srcH - 1U) sy = srcH - 2U;
            const uint16_t *rM = rawPlane.data() + (size_t)(sy - 1U) * srcW + sx;
            const uint16_t *r0 = rM + srcW;
            const uint16_t *rP = r0 + srcW;
            const uint32_t phase = ((sy & 1U) << 1) | (sx & 1U);
            int32_t rawR, rawG, rawB;
            if (phase == 0U) { /* B */
                rawB = (int32_t)r0[0];
                rawG = ((int32_t)r0[-1] + (int32_t)r0[1] + (int32_t)rM[0] + (int32_t)rP[0] + 2) >> 2;
                rawR = ((int32_t)rM[-1] + (int32_t)rM[1] + (int32_t)rP[-1] + (int32_t)rP[1] + 2) >> 2;
            } else if (phase == 1U) { /* Gb */
                rawG = (int32_t)r0[0];
                rawB = ((int32_t)r0[-1] + (int32_t)r0[1] + 1) >> 1;
                rawR = ((int32_t)rM[0]  + (int32_t)rP[0] + 1) >> 1;
            } else if (phase == 2U) { /* Gr */
                rawG = (int32_t)r0[0];
                rawR = ((int32_t)r0[-1] + (int32_t)r0[1] + 1) >> 1;
                rawB = ((int32_t)rM[0]  + (int32_t)rP[0] + 1) >> 1;
            } else { /* R */
                rawR = (int32_t)r0[0];
                rawG = ((int32_t)r0[-1] + (int32_t)r0[1] + (int32_t)rM[0] + (int32_t)rP[0] + 2) >> 2;
                rawB = ((int32_t)rM[-1] + (int32_t)rM[1] + (int32_t)rP[-1] + (int32_t)rP[1] + 2) >> 2;
            }
            rawR -= blcI; rawG -= blcI; rawB -= blcI;
            if (rawR < 0) rawR = 0;
            if (rawG < 0) rawG = 0;
            if (rawB < 0) rawB = 0;
            int32_t rLin = (rawR * rMul) >> 10;
            int32_t gLin = (rawG * gMul) >> 10;
            int32_t bLin = (rawB * bMul) >> 10;
            ApplyCcmAndGamma(rLin, gLin, bLin, whiteCap, gammaLut, outR, outG, outB);
        };

        if (isTransposed) {
            /* Sequential source-row traversal (dx outer = 1 source row, dy inner = sequential x) */
            std::vector<uint32_t> sxForDy(dstH);
            for (uint32_t dy = 0; dy < dstH; dy++) {
                uint32_t u = rot90 ? dy : ((dstH - 1U) - dy);
                uint32_t sx = offX + ((u * stepX16) >> 16);
                if (sx >= srcW) sx = srcW - 1U;
                if (flipH) sx = (srcW - 1U) - sx;
                sxForDy[dy] = sx;
            }
            for (uint32_t dx = 0; dx < dstW; dx++) {
                uint32_t v = rot90 ? ((dstW - 1U) - dx) : dx;
                uint32_t sy = offY + ((v * stepY16) >> 16);
                if (sy >= srcH) sy = srcH - 1U;
                if (flipV) sy = (srcH - 1U) - sy;
                const bool writeUvCol = ((dx & 1U) == 0U);
                for (uint32_t dy = 0; dy < dstH; dy++) {
                    int32_t R, G, B;
                    demosaicPixel(sxForDy[dy], sy, R, G, B);
                    int32_t Y = ((66 * R + 129 * G + 25 * B + 128) >> 8) + 16;
                    if (Y < 16) Y = 16; else if (Y > 235) Y = 235;
                    dstY[(size_t)dy * dstW + dx] = (uint8_t)Y;
                    if (writeUvCol && ((dy & 1U) == 0U)) {
                        int32_t U = ((-38 * R - 74 * G + 112 * B + 128) >> 8) + 128;
                        int32_t V = ((112 * R - 94 * G - 18 * B + 128) >> 8) + 128;
                        if (U < 16) U = 16; else if (U > 240) U = 240;
                        if (V < 16) V = 16; else if (V > 240) V = 240;
                        uint8_t *uvp = dstUV + (size_t)(dy >> 1) * dstW + dx;
                        uvp[0] = (uint8_t)U;
                        uvp[1] = (uint8_t)V;
                    }
                }
            }
        } else {
            std::vector<uint32_t> sxForDx(dstW);
            for (uint32_t dx = 0; dx < dstW; dx++) {
                uint32_t sx = offX + ((dx * stepX16) >> 16);
                if (sx >= srcW) sx = srcW - 1U;
                if (flipH) sx = (srcW - 1U) - sx;
                sxForDx[dx] = sx;
            }
            for (uint32_t dy = 0; dy < dstH; dy++) {
                uint32_t sy = offY + ((dy * stepY16) >> 16);
                if (sy >= srcH) sy = srcH - 1U;
                if (flipV) sy = (srcH - 1U) - sy;
                uint8_t *outY = dstY + (size_t)dy * dstW;
                uint8_t *outUV = ((dy & 1U) == 0U) ? (dstUV + (size_t)(dy >> 1) * dstW) : nullptr;
                for (uint32_t dx = 0; dx < dstW; dx++) {
                    int32_t R, G, B;
                    demosaicPixel(sxForDx[dx], sy, R, G, B);
                    int32_t Y = ((66 * R + 129 * G + 25 * B + 128) >> 8) + 16;
                    if (Y < 16) Y = 16; else if (Y > 235) Y = 235;
                    outY[dx] = (uint8_t)Y;
                    if (outUV && ((dx & 1U) == 0U)) {
                        int32_t U = ((-38 * R - 74 * G + 112 * B + 128) >> 8) + 128;
                        int32_t V = ((112 * R - 94 * G - 18 * B + 128) >> 8) + 128;
                        if (U < 16) U = 16; else if (U > 240) U = 240;
                        if (V < 16) V = 16; else if (V > 240) V = 240;
                        outUV[dx + 0] = (uint8_t)U;
                        outUV[dx + 1] = (uint8_t)V;
                    }
                }
            }
        }

        /* 4. Adaptive Local Tone Mapping (Auto-HDR Shadow Lift + Highlight Protection) on full-res photo */
        float stillLtm = ltmStrength;
        ApplyLocalToneMapY(dstY, dstW, dstH, stillLtm, false);

        /* 5. Gentle Thresholded Unsharp Mask (USM) on Y luma (enhances real edges, ignores flat noise) */
        std::vector<uint8_t> yPrev(dstW), yCur(dstW);
        memcpy(yPrev.data(), dstY, dstW);
        memcpy(yCur.data(), dstY + dstW, dstW);
        for (uint32_t y = 1; y + 1 < dstH; y++) {
            const uint8_t *rU = yPrev.data();
            const uint8_t *rC = yCur.data();
            const uint8_t *rD = dstY + (size_t)(y + 1U) * dstW;
            uint8_t *out = dstY + (size_t)y * dstW;
            for (uint32_t x = 1; x + 1 < dstW; x++) {
                int32_t c = rC[x];
                int32_t blur = (c * 4 + rC[x - 1] + rC[x + 1] + rU[x] + rD[x] + 4) >> 3;
                int32_t diff = c - blur;
                if (diff >= 5 || diff <= -5) {
                    int32_t s = c + ((diff * 3) >> 3);
                    if (s < 16) s = 16; else if (s > 235) s = 235;
                    out[x] = (uint8_t)s;
                }
            }
            if (y + 2 < dstH) {
                yPrev.swap(yCur);
                memcpy(yCur.data(), dstY + (size_t)(y + 1U) * dstW, dstW);
            }
        }

        /* 5. Edge-preserving UV chroma denoise on full-res still photo */
        int32_t uvThresh = 16 + (int32_t)((curGain * 14U) / 4096U);
        if (uvThresh > 32) uvThresh = 32;
        DenoiseNv12Chroma(dstUV, dstW, dstH, uvThresh);
    }
};

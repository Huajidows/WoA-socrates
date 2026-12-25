/*
 * K60CamHal.c - Redmi K60 Pro (socrates, SM8550) Production Multi-Camera Kernel HAL
 *
 * Manages all 4 physical cameras on SM8550 Titan 780 (CSID-Lite0 + IFE-Lite0 RDI WM0):
 *   - Sensor 0: Sony IMX800 (Rear Main 50MP -> 4096x3072 / 1920x1080, 3-trio C-PHY, DW9825A AF)
 *   - Sensor 1: OV16A1Q     (Front 16MP    -> 2304x1728,              4-lane D-PHY)
 *   - Sensor 2: OV08D10     (Rear UW 8MP   -> 3264x2448 / 2560x1920,  2-lane D-PHY)
 *   - Sensor 3: OV02B10     (Rear Macro 2MP-> 1600x1200,              1-lane D-PHY)
 *
 * Features:
 *   - 3-buffer non-cached contiguous DMA ring (zero-tearing continuous 30fps capture)
 *   - Dedicated kernel capture thread with VBlank-synchronized CCI exposure/gain/VCM updates
 *   - METHOD_OUT_DIRECT single-copy WAIT_FRAME IOCTL for low-latency Win11 MF Virtual Camera
 *   - Automatic safe power-down on IRP_MJ_CLOSE and DriverUnload (never leaves sensors hot)
 *   - Hard GPIO whitelist (forbids Audio GPIO 0/1 and TZ GPIO 32..39)
 */
#include <ntddk.h>
#include <stdint.h>
#include "k60camhal_ioctl.h"
#include "k60cam_camss.h"
#include "imx800_factory_regs.h"
#include "ov16a1q_factory_regs.h"
#include "ov08d10_factory_regs.h"
#include "ov02b10_factory_regs.h"

/* ============================================================================
 * Physical Base Addresses & Register Constants
 * ========================================================================== */
#define PA_GCC                      0x00100000ULL
#define SZ_GCC                      0x001F5000U
#define PA_I2C_HUB_SE2              0x00988000ULL
#define PA_I2C_HUB_SE3              0x0098C000ULL
#define SZ_GENI_SE                  0x00004000U
#define PA_CCI0                     0x0AC15000ULL
#define PA_CCI1                     0x0AC16000ULL
#define PA_CCI2                     0x0AC17000ULL
#define SZ_CCI                      0x00001000U
#define PA_CAMCC                    0x0ADE0000ULL
#define SZ_CAMCC                    0x00020000U
#define PA_TLMM                     0x0F100000ULL
#define SZ_TLMM                     0x00300000U
#define PA_APPS_SMMU                0x15000000ULL
#define SZ_APPS_SMMU                0x00100000U
#define PA_APPS_RSC_DRV2            0x17A20000ULL
#define SZ_APPS_RSC                 0x00010000U
#define PA_CMD_DB                   0x81C60000ULL
#define SZ_CMD_DB                   0x00020000U

/* SM8550 SPMI PMIC Arbiter v7 (for PM8550 SID=1 MVFlash 4CH @ 0xEE00) */
#define PA_SPMI_CORE                0x0C400000ULL
#define SZ_SPMI_CORE                0x00003000U
#define PA_SPMI_CNFG                0x0C42D000ULL
#define SZ_SPMI_CNFG                0x00004000U
#define PA_SPMI_OBSRVR              0x0C440000ULL
#define SZ_SPMI_OBSRVR_EE0          0x00008000U
#define PA_SPMI_CHNLS               0x0C500000ULL
#define PM8550_FLASH_PPID           0x1EEU  /* SID=1, Periph=0xEE */

/* GCC */
#define GCC_VOTE_1                  0x52008U
#define GCC_I2C_S_AHB_BIT           (1U << 7)
#define GCC_I2C_CORE_BIT            (1U << 8)
#define GCC_I2C_S2_BIT              (1U << 12)
#define GCC_I2C_S3_BIT              (1U << 13)
#define GCC_QUPV3_I2C_S_AHB_CBCR    0x23140U
#define GCC_QUPV3_I2C_CORE_CBCR     0x23144U
#define GCC_QUPV3_I2C_S2_CBCR       0x1703CU
#define GCC_QUPV3_I2C_S2_RCG        0x17040U
#define GCC_QUPV3_I2C_S3_CBCR       0x17058U
#define GCC_QUPV3_I2C_S3_RCG        0x1705CU
#define GCC_CAMERA_AHB_CBCR         0x26004U
#define GCC_QMIP_CAM_NRT_AHB_CBCR   0x26008U
#define GCC_CAMERA_HF_AXI_CBCR      0x26010U
#define GCC_CAMERA_SF_AXI_CBCR      0x2601CU
#define GCC_CAMERA_XO_CBCR          0x26028U

/* CAMCC */
#define CAMCC_FAST_AHB_RCG          0x10018U
#define CAMCC_SLOW_AHB_RCG          0x10148U
#define CAMCC_CCI0_RCG              0x13900U
#define CAMCC_CCI0_CBCR             0x13A2CU
#define CAMCC_CCI1_RCG              0x13A30U
#define CAMCC_CCI1_CBCR             0x13B5CU
#define CAMCC_CCI2_RCG              0x13B60U
#define CAMCC_CCI2_CBCR             0x13C8CU
#define CAMCC_CPAS_AHB_CBCR         0x13C90U
#define CAMCC_CPAS_FAST_AHB_CBCR    0x13C9CU
#define CAMCC_TITAN_TOP_GDSCR       0x14058U
#define CAMCC_TITAN_TOP_CFG_GDSCR   0x1405CU
#define CAMCC_CORE_AHB_CBCR         0x1406CU
#define CAMCC_GDSC_CLK_CBCR         0x1419CU
#define CAMCC_SLEEP_CLK_CBCR        0x142CCU
#define CAMCC_MCLK0_RCG             0x15000U
#define CAMCC_MCLK0_CBCR            0x1512CU
#define CAMCC_MCLK1_RCG             0x15130U
#define CAMCC_MCLK1_CBCR            0x1525CU
#define CAMCC_MCLK2_RCG             0x15260U
#define CAMCC_MCLK2_CBCR            0x1538CU
#define CAMCC_MCLK3_RCG             0x15390U
#define CAMCC_MCLK3_CBCR            0x154BCU

/* GENI I2C */
#define GENI_FORCE_DEFAULT          0x0020U
#define GENI_OUTPUT_CTRL            0x0024U
#define GENI_CGC_CTRL               0x0028U
#define GENI_STATUS                 0x0040U
#define GENI_SER_M_CLK_CFG          0x0048U
#define GENI_CLK_SEL                0x007CU
#define GENI_BYTE_GRAN              0x0254U
#define GENI_DMA_MODE_EN            0x0258U
#define GENI_TX_PACKING_CFG0        0x0260U
#define GENI_TX_PACKING_CFG1        0x0264U
#define SE_I2C_TX_TRANS_LEN         0x026CU
#define SE_I2C_RX_TRANS_LEN         0x0270U
#define SE_I2C_SCL_COUNTERS         0x0278U
#define GENI_RX_PACKING_CFG0        0x0284U
#define GENI_RX_PACKING_CFG1        0x0288U
#define GENI_M_CMD0                 0x0600U
#define GENI_M_CMD_CTRL             0x0604U
#define GENI_M_IRQ_STATUS           0x0610U
#define GENI_M_IRQ_EN               0x0614U
#define GENI_M_IRQ_CLEAR            0x0618U
#define GENI_S_IRQ_CLEAR            0x0648U
#define GENI_TX_FIFOn               0x0700U
#define GENI_RX_FIFOn               0x0780U
#define GENI_RX_FIFO_STATUS         0x0804U
#define GENI_TX_WATERMARK           0x080CU
#define GENI_RX_WATERMARK           0x0810U
#define SE_GSI_EVENT_EN             0x0E18U
#define SE_IRQ_EN                   0x0E1CU
#define SE_DMA_TX_IRQ_CLR           0x0C44U
#define SE_DMA_RX_IRQ_CLR           0x0D44U
#define GENI_M_CMD_DONE_EN          (1U << 0)
#define GENI_M_CMD_CANCEL_EN        (1U << 4)
#define GENI_M_CMD_ABORT_EN         (1U << 5)
#define GENI_M_ERR_MASK             ((1U << 1) | (1U << 2) | (1U << 3) | (0x3FU << 9))
#define I2C_WRITE_OPCODE            (1U << 27)
#define I2C_READ_OPCODE             (2U << 27)
#define I2C_SLV_ADDR_SHFT           9U
#define I2C_STOP_STRETCH            (1U << 2)

/* WL2866D */
#define WL2866D_ADDR7               0x28U
#define WL2866D_REG_DVDD1           0x03U
#define WL2866D_REG_DVDD2           0x04U
#define WL2866D_REG_AVDD1           0x05U
#define WL2866D_REG_AVDD2           0x06U
#define WL2866D_REG_LDO_EN          0x0EU
#define WL2866D_DVDD_1P2V           0x64U
#define WL2866D_DVDD_1P8V           0xC8U
#define WL2866D_AVDD_2P8V           0x80U

/* DW9825A VCM (IMX800 AF Actuator on CCI0 m0) */
#define DW9825A_ADDR7               0x0CU  /* 8-bit 0x18 */

/* Qualcomm CCI */
#define CCI_HW_VERSION              0x000U
#define CCI_RESET_CMD               0x004U
#define CCI_RESET_CMD_MASK          0x0F73F3F7U
#define CCI_QUEUE_START             0x008U
#define CCI_I2C_Mm_SCL_CTL(m)       (0x100U + 0x100U * (m))
#define CCI_I2C_Mm_SDA_CTL_0(m)     (0x104U + 0x100U * (m))
#define CCI_I2C_Mm_SDA_CTL_1(m)     (0x108U + 0x100U * (m))
#define CCI_I2C_Mm_SDA_CTL_2(m)     (0x10CU + 0x100U * (m))
#define CCI_I2C_Mm_MISC_CTL(m)      (0x110U + 0x100U * (m))
#define CCI_I2C_Mm_READ_DATA(m)     (0x118U + 0x100U * (m))
#define CCI_I2C_Mm_READ_BUF_LEVEL(m) (0x11CU + 0x100U * (m))
#define CCI_I2C_Mm_Qn_EXEC_WORD_CNT(m, q) (0x300U + 0x200U * (m) + 0x100U * (q))
#define CCI_I2C_Mm_Qn_LOAD_DATA(m, q)     (0x310U + 0x200U * (m) + 0x100U * (q))
#define CCI_IRQ_GLOBAL_CLEAR_CMD    0xC00U
#define CCI_IRQ_MASK_0              0xC04U
#define CCI_IRQ_CLEAR_0             0xC08U
#define CCI_IRQ_STATUS_0            0xC0CU
#define CCI_IRQ_M0_RD_DONE          (1U << 0)
#define CCI_IRQ_M0_Q0_REPORT        (1U << 4)
#define CCI_IRQ_M1_RD_DONE          (1U << 12)
#define CCI_IRQ_M1_Q0_REPORT        (1U << 16)
#define CCI_IRQ_RST_DONE_ACK        (1U << 24)
#define CCI_IRQ_M0_ERROR            0x18000EE6U
#define CCI_IRQ_M1_ERROR            0x60EE6000U
#define CCI_CMD_SET_PARAM           1U
#define CCI_CMD_REPORT              8U
#define CCI_CMD_WRITE               9U
#define CCI_CMD_READ                10U
#define CCI_CMD_REPORT_IRQ_EN       (1U << 8)

/* RPMh */
#define CMD_DB_MAGIC                0x0C0330DBU
#define CAM_RPMH_TCS                1U

/* Ring buffer */
#define K60HAL_RING_SLOTS           3U

/* ============================================================================
 * MMIO & Timing Primitives
 * ========================================================================== */
static __forceinline void Barrier(void) { __asm__ volatile("dsb sy" ::: "memory"); }
static void CacheCleanInvRange(const void *va, size_t len) {
    uintptr_t start = (uintptr_t)va & ~(uintptr_t)63U;
    uintptr_t end   = ((uintptr_t)va + len + 63U) & ~(uintptr_t)63U;
    __asm__ volatile("dsb sy" ::: "memory");
    for (uintptr_t p = start; p < end; p += 64U) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}
static __forceinline uint32_t Rd32(volatile uint8_t *base, uint32_t off) {
    Barrier(); uint32_t v = *(volatile uint32_t *)(base + off); Barrier(); return v;
}
static __forceinline void Wr32(volatile uint8_t *base, uint32_t off, uint32_t val) {
    Barrier(); *(volatile uint32_t *)(base + off) = val; Barrier();
}
static volatile uint8_t *MapIo(uint64_t pa, uint32_t sz) {
    PHYSICAL_ADDRESS p; p.QuadPart = (LONGLONG)pa;
    return (volatile uint8_t *)MmMapIoSpace(p, sz, MmNonCached);
}
static void UnmapIo(volatile uint8_t **va, uint32_t sz) {
    if (va && *va) { MmUnmapIoSpace((PVOID)(*va), sz); *va = NULL; }
}
static void SleepMs(uint32_t ms) {
    LARGE_INTEGER interval; interval.QuadPart = -10000LL * (LONGLONG)ms;
    KeDelayExecutionThread(KernelMode, FALSE, &interval);
}
static void SleepUs(uint32_t us) {
    LARGE_INTEGER interval; interval.QuadPart = -10LL * (LONGLONG)us;
    KeDelayExecutionThread(KernelMode, FALSE, &interval);
}
static BOOLEAN PollMaskUs(volatile uint8_t *base, uint32_t off, uint32_t mask, uint32_t expect, uint32_t max_us) {
    for (uint32_t t = 0; t <= max_us; t += 10U) {
        if ((Rd32(base, off) & mask) == expect) return TRUE;
        KeStallExecutionProcessor(10U);
    }
    return ((Rd32(base, off) & mask) == expect);
}

/* ============================================================================
 * Strict Whitelisted TLMM GPIO Helpers (with SM8550 EGPIO support)
 * ========================================================================== */
static BOOLEAN IsCamSafeGpio(uint32_t pin) {
    if (pin <= 1U || (pin >= 32U && pin <= 39U)) return FALSE;
    switch (pin) {
    case 20: case 21: case 22: case 23:
    case 57: case 66: case 73:
    case 74: case 75: case 91:
    case 100: case 101: case 102: case 103:
    case 110: case 111: case 112: case 113: case 114: case 115:
    case 117: case 118: case 119: case 120:
    case 126:
        return TRUE;
    default:
        return FALSE;
    }
}
static void GpioCfgSafe(volatile uint8_t *tlmm, uint32_t pin, uint32_t func, uint32_t drv, uint32_t pull, BOOLEAN oe) {
    if (!tlmm || !IsCamSafeGpio(pin)) return;
    uint32_t cur = Rd32(tlmm, pin * 0x1000U);
    uint32_t eg = (cur & 0x0800U) ? 0x1000U : 0U;
    uint32_t v = eg | (pull & 3U) | ((func & 0xFU) << 2) | ((drv & 7U) << 6) | (oe ? (1U << 9) : 0U);
    Wr32(tlmm, pin * 0x1000U, v);
}
static void GpioWriteSafe(volatile uint8_t *tlmm, uint32_t pin, BOOLEAN high) {
    if (!tlmm || !IsCamSafeGpio(pin)) return;
    uint32_t v = Rd32(tlmm, pin * 0x1000U + 4U);
    if (high) v |= (1U << 1); else v &= ~(1U << 1);
    Wr32(tlmm, pin * 0x1000U + 4U, v);
}

/* ============================================================================
 * RPMh Helper (TCS 1, shared ldob16 vote for IMX800)
 * ========================================================================== */
static uint16_t Le16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t Le32(const uint8_t *p) { return (uint32_t)Le16(p) | ((uint32_t)Le16(p + 2) << 16); }

static BOOLEAN CmdDbFindAddr(const uint8_t *db, size_t bytes, const char *name, uint32_t *outAddr) {
    if (!db || bytes < 144U || Le32(db + 4) != CMD_DB_MAGIC) return FALSE;
    char id[8] = {0};
    for (uint32_t i = 0; i < 8 && name[i]; i++) id[i] = name[i];
    for (uint32_t s = 0; s < 8; s++) {
        const uint8_t *sl = db + 8 + 16 * s;
        if (!Le16(sl)) break;
        size_t heads = 144U + Le16(sl + 2);
        size_t count = Le16(sl + 6);
        if (heads + count * 24U > bytes) return FALSE;
        for (size_t e = 0; e < count; e++) {
            const uint8_t *ent = db + heads + 24 * e;
            BOOLEAN eq = TRUE;
            for (uint32_t i = 0; i < 8; i++) if (ent[i] != (uint8_t)id[i]) { eq = FALSE; break; }
            if (eq) { *outAddr = Le32(ent + 16); return (*outAddr != 0U); }
        }
    }
    return FALSE;
}

static BOOLEAN RpmhSendOne(volatile uint8_t *rsc, uint32_t drv_id, uint32_t addr, uint32_t val) {
    uint32_t major = (drv_id >> 16) & 0xFFU;
    uint32_t base = 0x0D00U + 672U * CAM_RPMH_TCS;
    uint32_t wfc    = (major >= 3U) ? 0x20U : 0x10U;
    uint32_t ctrl   = (major >= 3U) ? 0x24U : 0x14U;
    uint32_t stat   = (major >= 3U) ? 0x28U : 0x18U;
    uint32_t cmd_en = (major >= 3U) ? 0x2CU : 0x1CU;
    uint32_t msgid  = (major >= 3U) ? 0x34U : 0x30U;
    uint32_t caddr  = (major >= 3U) ? 0x38U : 0x34U;
    uint32_t cdata  = (major >= 3U) ? 0x3CU : 0x38U;

    Wr32(rsc, 0x0D00U, Rd32(rsc, 0x0D00U) | (1U << CAM_RPMH_TCS));
    if (!PollMaskUs(rsc, base + stat, 1U, 1U, 5000U)) return FALSE;
    Wr32(rsc, base + ctrl, 0U);
    Wr32(rsc, 0x0D08U, 1U << CAM_RPMH_TCS);
    Wr32(rsc, base + msgid, 8U | (1U << 8) | (1U << 16));
    Wr32(rsc, base + caddr, addr);
    Wr32(rsc, base + cdata, val);
    Wr32(rsc, base + wfc, 1U);
    Wr32(rsc, base + cmd_en, 1U);
    Wr32(rsc, base + ctrl, (1U << 16));
    Wr32(rsc, base + ctrl, (1U << 16) | (1U << 24));
    BOOLEAN ok = PollMaskUs(rsc, base + stat, 1U, 1U, 10000U);
    Wr32(rsc, 0x0D08U, 1U << CAM_RPMH_TCS);
    Wr32(rsc, base + ctrl, 0U);
    Wr32(rsc, base + cmd_en, 0U);
    return ok;
}

static void VoteImx800Ldob16(void) {
    volatile uint8_t *dbw = MapIo(PA_CMD_DB, SZ_CMD_DB);
    volatile uint8_t *rsc = MapIo(PA_APPS_RSC_DRV2, SZ_APPS_RSC);
    uint8_t *dbcopy = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, SZ_CMD_DB, 'dbHK');
    if (dbw && rsc && dbcopy) {
        for (uint32_t off = 0; off < SZ_CMD_DB; off += 4U) {
            uint32_t w = Rd32(dbw, off);
            dbcopy[off + 0] = (uint8_t)(w & 0xFFU);
            dbcopy[off + 1] = (uint8_t)((w >> 8) & 0xFFU);
            dbcopy[off + 2] = (uint8_t)((w >> 16) & 0xFFU);
            dbcopy[off + 3] = (uint8_t)((w >> 24) & 0xFFU);
        }
        uint32_t addr = 0;
        if (CmdDbFindAddr(dbcopy, SZ_CMD_DB, "ldob16", &addr)) {
            uint32_t drv_id = Rd32(rsc, 0x00U);
            (void)RpmhSendOne(rsc, drv_id, addr + 0U, 2800U);
            (void)RpmhSendOne(rsc, drv_id, addr + 4U, 1U);
        }
        SleepMs(2U);
    }
    if (dbcopy) ExFreePoolWithTag(dbcopy, 'dbHK');
    UnmapIo(&rsc, SZ_APPS_RSC);
    UnmapIo(&dbw, SZ_CMD_DB);
}

/* ============================================================================
 * GENI I2C Hub (WL2866D / WL2866D1)
 * ========================================================================== */
static void GeniAbort(volatile uint8_t *se) {
    Wr32(se, GENI_M_CMD_CTRL, (1U << 2));
    if (!PollMaskUs(se, GENI_M_IRQ_STATUS, GENI_M_CMD_CANCEL_EN, GENI_M_CMD_CANCEL_EN, 2000U)) {
        Wr32(se, GENI_M_CMD_CTRL, (1U << 1));
        (void)PollMaskUs(se, GENI_M_IRQ_STATUS, GENI_M_CMD_ABORT_EN, GENI_M_CMD_ABORT_EN, 2000U);
    }
    Wr32(se, GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
}

static BOOLEAN PollCbcrReady(volatile uint8_t *base, uint32_t cbcr_off, BOOLEAN allow_hwcg, uint32_t max_us) {
    for (uint32_t t = 0; t <= max_us; t += 10U) {
        uint32_t v = Rd32(base, cbcr_off);
        if ((v & 0x80000000U) == 0U) return TRUE;
        if (allow_hwcg && (v & 2U) != 0U) return TRUE;
        KeStallExecutionProcessor(10U);
    }
    uint32_t v = Rd32(base, cbcr_off);
    return ((v & 0x80000000U) == 0U) || (allow_hwcg && (v & 2U) != 0U);
}

static BOOLEAN GeniHubInit(volatile uint8_t *gcc, volatile uint8_t *tlmm, volatile uint8_t *se, uint32_t se_idx) {
    uint32_t vote_bit = (se_idx == 2U) ? GCC_I2C_S2_BIT : GCC_I2C_S3_BIT;
    uint32_t se_cbcr  = (se_idx == 2U) ? GCC_QUPV3_I2C_S2_CBCR : GCC_QUPV3_I2C_S3_CBCR;
    uint32_t se_rcg   = (se_idx == 2U) ? GCC_QUPV3_I2C_S2_RCG  : GCC_QUPV3_I2C_S3_RCG;

    if ((Rd32(gcc, se_rcg + 4U) & 0x71FU) != 0U) {
        Wr32(gcc, se_rcg + 4U, 0U);
        Wr32(gcc, se_rcg + 0U, Rd32(gcc, se_rcg + 0U) | 1U);
        (void)PollMaskUs(gcc, se_rcg + 0U, 1U, 0U, 2000U);
    }
    Wr32(gcc, GCC_VOTE_1, Rd32(gcc, GCC_VOTE_1) | GCC_I2C_S_AHB_BIT | GCC_I2C_CORE_BIT | vote_bit);
    if (!PollCbcrReady(gcc, GCC_QUPV3_I2C_S_AHB_CBCR, TRUE, 10000U) ||
        !PollCbcrReady(gcc, GCC_QUPV3_I2C_CORE_CBCR, FALSE, 10000U) ||
        !PollCbcrReady(gcc, se_cbcr, FALSE, 10000U)) return FALSE;

    GpioCfgSafe(tlmm, (se_idx == 2U) ? 20U : 22U, 1U, 0U, 3U, FALSE);
    GpioCfgSafe(tlmm, (se_idx == 2U) ? 21U : 23U, 1U, 0U, 3U, FALSE);
    KeStallExecutionProcessor(50U);

    if (Rd32(se, GENI_STATUS) & 1U) GeniAbort(se);
    Wr32(se, SE_GSI_EVENT_EN, 0U);
    Wr32(se, SE_IRQ_EN, 0U);
    Wr32(se, GENI_M_IRQ_EN, 0U);
    Wr32(se, GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    Wr32(se, GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    Wr32(se, SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
    Wr32(se, SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
    Wr32(se, GENI_CGC_CTRL, Rd32(se, GENI_CGC_CTRL) | 0x7FU);
    Wr32(se, GENI_OUTPUT_CTRL, 0x7FU);
    Wr32(se, GENI_FORCE_DEFAULT, 1U);
    Wr32(se, GENI_DMA_MODE_EN, 0U);
    for (uint32_t d = 0; d < 16U; d++) {
        if ((Rd32(se, GENI_RX_FIFO_STATUS) & 0x01FFFFFFU) == 0U) break;
        (void)Rd32(se, GENI_RX_FIFOn);
    }
    Wr32(se, GENI_BYTE_GRAN, 0U);
    Wr32(se, GENI_TX_PACKING_CFG0, 0x0007F8FEU);
    Wr32(se, GENI_TX_PACKING_CFG1, 0x000FFEFEU);
    Wr32(se, GENI_RX_PACKING_CFG0, 0x0007F8FEU);
    Wr32(se, GENI_RX_PACKING_CFG1, 0x000FFEFEU);
    Wr32(se, GENI_CLK_SEL, 0U);
    Wr32(se, GENI_SER_M_CLK_CFG, (7U << 4) | 1U);
    Wr32(se, SE_I2C_SCL_COUNTERS, (10U << 20) | (11U << 10) | 26U);
    Wr32(se, GENI_TX_WATERMARK, 0U);
    Wr32(se, GENI_RX_WATERMARK, 1U);
    return TRUE;
}

static uint32_t GeniI2cReadReg8(volatile uint8_t *se, uint8_t addr7, uint8_t reg, uint8_t *outVal) {
    Wr32(se, GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    Wr32(se, SE_I2C_TX_TRANS_LEN, 1U);
    Wr32(se, GENI_M_CMD0, I2C_WRITE_OPCODE | ((uint32_t)(addr7 & 0x7FU) << I2C_SLV_ADDR_SHFT) | I2C_STOP_STRETCH);
    Wr32(se, GENI_TX_FIFOn, (uint32_t)reg);
    uint32_t st = 0; BOOLEAN done = FALSE;
    for (uint32_t t = 0; t < 4000U; t++) {
        st = Rd32(se, GENI_M_IRQ_STATUS);
        if (st & (GENI_M_CMD_DONE_EN | GENI_M_ERR_MASK)) { Wr32(se, GENI_M_IRQ_CLEAR, st); done = TRUE; break; }
        KeStallExecutionProcessor(5U);
    }
    if (!done || (st & GENI_M_ERR_MASK)) { GeniAbort(se); return done ? st : 0xE0000010U; }

    Wr32(se, GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    Wr32(se, SE_I2C_RX_TRANS_LEN, 1U);
    Wr32(se, GENI_M_CMD0, I2C_READ_OPCODE | ((uint32_t)(addr7 & 0x7FU) << I2C_SLV_ADDR_SHFT));
    done = FALSE;
    for (uint32_t t = 0; t < 4000U; t++) {
        st = Rd32(se, GENI_M_IRQ_STATUS);
        if (st & (GENI_M_CMD_DONE_EN | GENI_M_ERR_MASK)) { Wr32(se, GENI_M_IRQ_CLEAR, st); done = TRUE; break; }
        KeStallExecutionProcessor(5U);
    }
    if (!done || (st & GENI_M_ERR_MASK)) { GeniAbort(se); return done ? st : 0xE0000020U; }
    if ((Rd32(se, GENI_RX_FIFO_STATUS) & 0x01FFFFFFU) == 0U) return 0xE0000030U;
    *outVal = (uint8_t)(Rd32(se, GENI_RX_FIFOn) & 0xFFU);
    return 0U;
}

static uint32_t GeniI2cWriteReg8(volatile uint8_t *se, uint8_t addr7, uint8_t reg, uint8_t val) {
    Wr32(se, GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    Wr32(se, SE_I2C_TX_TRANS_LEN, 2U);
    Wr32(se, GENI_M_CMD0, I2C_WRITE_OPCODE | ((uint32_t)(addr7 & 0x7FU) << I2C_SLV_ADDR_SHFT));
    Wr32(se, GENI_TX_FIFOn, (uint32_t)reg | ((uint32_t)val << 8));
    uint32_t st = 0; BOOLEAN done = FALSE;
    for (uint32_t t = 0; t < 4000U; t++) {
        st = Rd32(se, GENI_M_IRQ_STATUS);
        if (st & (GENI_M_CMD_DONE_EN | GENI_M_ERR_MASK)) { Wr32(se, GENI_M_IRQ_CLEAR, st); done = TRUE; break; }
        KeStallExecutionProcessor(5U);
    }
    if (!done || (st & GENI_M_ERR_MASK)) { GeniAbort(se); return done ? st : 0xE0000040U; }
    return 0U;
}

static uint32_t Wl2866dMaskEn(volatile uint8_t *se, uint8_t clrMask, uint8_t setMask) {
    uint8_t cur = 0;
    uint32_t rc = GeniI2cReadReg8(se, WL2866D_ADDR7, WL2866D_REG_LDO_EN, &cur);
    if (rc) return rc;
    uint8_t nxt = (uint8_t)((cur & ~clrMask) | setMask);
    return GeniI2cWriteReg8(se, WL2866D_ADDR7, WL2866D_REG_LDO_EN, nxt);
}

/* ============================================================================
 * CAMCC & PLL0 Helpers
 * ========================================================================== */
static BOOLEAN CamccEnableCbcr(volatile uint8_t *base, uint32_t off) {
    Wr32(base, off, Rd32(base, off) | 1U);
    return PollCbcrReady(base, off, TRUE, 10000U);
}
static BOOLEAN CamccSetRcgCfg(volatile uint8_t *camcc, uint32_t cmd_off, uint32_t cfg_val) {
    Wr32(camcc, cmd_off + 4U, cfg_val);
    Wr32(camcc, cmd_off + 0U, Rd32(camcc, cmd_off + 0U) | 1U);
    return PollMaskUs(camcc, cmd_off + 0U, 1U, 0U, 5000U);
}
static BOOLEAN CamccSetRcgXo(volatile uint8_t *camcc, uint32_t cmd_off) {
    return CamccSetRcgCfg(camcc, cmd_off, 0U);
}
static BOOLEAN CamccBringupCore(volatile uint8_t *gcc, volatile uint8_t *camcc) {
    if (!CamccEnableCbcr(gcc, GCC_CAMERA_AHB_CBCR) || !CamccEnableCbcr(gcc, GCC_CAMERA_XO_CBCR)) return FALSE;
    (void)CamccEnableCbcr(gcc, GCC_QMIP_CAM_NRT_AHB_CBCR);
    if (!CamccEnableCbcr(camcc, CAMCC_GDSC_CLK_CBCR) || !CamccEnableCbcr(camcc, CAMCC_SLEEP_CLK_CBCR)) return FALSE;
    uint32_t gdscr = Rd32(camcc, CAMCC_TITAN_TOP_GDSCR);
    if ((gdscr & (1U << 31)) == 0U) {
        Wr32(camcc, CAMCC_TITAN_TOP_GDSCR, gdscr & ~1U);
        if (!PollMaskUs(camcc, CAMCC_TITAN_TOP_GDSCR, (1U << 31), (1U << 31), 20000U)) return FALSE;
    }
    (void)CamccSetRcgXo(camcc, CAMCC_SLOW_AHB_RCG);
    (void)CamccSetRcgXo(camcc, CAMCC_FAST_AHB_RCG);
    return CamccEnableCbcr(camcc, CAMCC_CORE_AHB_CBCR) &&
           CamccEnableCbcr(camcc, CAMCC_CPAS_AHB_CBCR) &&
           CamccEnableCbcr(camcc, CAMCC_CPAS_FAST_AHB_CBCR);
}

static BOOLEAN CamccEnablePll0(volatile uint8_t *camcc) {
    uint32_t mode = Rd32(camcc, CAMCC_PLL0_MODE);
    uint32_t op   = Rd32(camcc, CAMCC_PLL0_OPMODE);
    if ((op & 1U) && (mode & 1U) && (mode & 0x80000000U)) return TRUE;

    Wr32(camcc, CAMCC_PLL0_L_VAL,         0x4444003EU);
    Wr32(camcc, CAMCC_PLL0_ALPHA,         0x00008000U);
    Wr32(camcc, CAMCC_PLL0_CONFIG_CTL,    0x20485699U);
    Wr32(camcc, CAMCC_PLL0_CONFIG_CTL_U,  0x00182261U);
    Wr32(camcc, CAMCC_PLL0_CONFIG_CTL_U1, 0x82AA299CU);
    Wr32(camcc, CAMCC_PLL0_USER_CTL,      0x00008400U);
    Wr32(camcc, CAMCC_PLL0_USER_CTL_U,    0x00000005U);
    Wr32(camcc, CAMCC_PLL0_TEST_CTL,      0x00000000U);
    Wr32(camcc, CAMCC_PLL0_TEST_CTL_U,    0x00000003U);
    Wr32(camcc, CAMCC_PLL0_TEST_CTL_U1,   0x00009000U);
    Wr32(camcc, CAMCC_PLL0_TEST_CTL_U2,   0x00000034U);

    Wr32(camcc, CAMCC_PLL0_MODE, Rd32(camcc, CAMCC_PLL0_MODE) & ~1U);
    Wr32(camcc, CAMCC_PLL0_OPMODE, 0U);
    Wr32(camcc, CAMCC_PLL0_MODE, Rd32(camcc, CAMCC_PLL0_MODE) | (1U << 2));
    KeStallExecutionProcessor(10U);
    Wr32(camcc, CAMCC_PLL0_OPMODE, 1U);
    if (!PollMaskUs(camcc, CAMCC_PLL0_MODE, 0x80000000U, 0x80000000U, 10000U)) return FALSE;
    Wr32(camcc, CAMCC_PLL0_USER_CTL, Rd32(camcc, CAMCC_PLL0_USER_CTL) | 0x7U);
    Wr32(camcc, CAMCC_PLL0_MODE, Rd32(camcc, CAMCC_PLL0_MODE) | 1U);
    return TRUE;
}

static BOOLEAN CamccBringupCamss(volatile uint8_t *gcc, volatile uint8_t *camcc, int csiphy_id) {
    if (!CamccBringupCore(gcc, camcc)) return FALSE;
    if (!CamccEnablePll0(camcc)) return FALSE;
    (void)CamccEnableCbcr(gcc, GCC_CAMERA_HF_AXI_CBCR);
    (void)CamccEnableCbcr(gcc, GCC_CAMERA_SF_AXI_CBCR);
    (void)CamccSetRcgCfg(camcc, CAMCC_SLOW_AHB_RCG,      0x20EU);
    (void)CamccSetRcgCfg(camcc, CAMCC_FAST_AHB_RCG,      0x105U);
    (void)CamccSetRcgCfg(camcc, CAMCC_CAMNOC_AXI_RCG,    0x301U);
    /* Use 480 MHz (PLL0_MAIN 1200 / 2.5 = 0x104) for C-PHY 3-trio IMX800 headroom, 400 MHz (0x105) for D-PHY */
    uint32_t csidCfg = (csiphy_id == 5) ? 0x104U : 0x105U;
    (void)CamccSetRcgCfg(camcc, CAMCC_CPHY_RX_RCG,       csidCfg);
    (void)CamccSetRcgCfg(camcc, CAMCC_IFE_LITE_RCG,      csidCfg);
    (void)CamccSetRcgCfg(camcc, CAMCC_IFE_LITE_CSID_RCG, csidCfg);

    BOOLEAN ok = CamccEnableCbcr(camcc, CAMCC_CAMNOC_AXI_CBCR) &&
                 CamccEnableCbcr(camcc, CAMCC_IFE_LITE_CBCR) &&
                 CamccEnableCbcr(camcc, CAMCC_CPAS_IFE_LITE_CBCR) &&
                 CamccEnableCbcr(camcc, CAMCC_IFE_LITE_CSID_CBCR) &&
                 CamccEnableCbcr(camcc, CAMCC_IFE_LITE_CPHY_RX_CBCR) &&
                 CamccEnableCbcr(camcc, CAMCC_IFE_LITE_AHB_CBCR);
    (void)CamccEnableCbcr(camcc, CAMCC_CAMNOC_DCD_XO_CBCR);
    (void)CamccEnableCbcr(camcc, CAMCC_CSID_CSIPHY_RX_CBCR);
    if (!ok) return FALSE;

    if (csiphy_id == 2) {
        (void)CamccSetRcgCfg(camcc, CAMCC_CSI2PHYTIMER_RCG, 0x301U);
        return CamccEnableCbcr(camcc, CAMCC_CSI2PHYTIMER_CBCR) && CamccEnableCbcr(camcc, CAMCC_CSIPHY2_CBCR);
    } else if (csiphy_id == 3) {
        (void)CamccSetRcgCfg(camcc, CAMCC_CSI3PHYTIMER_RCG, 0x202U);
        return CamccEnableCbcr(camcc, CAMCC_CSI3PHYTIMER_CBCR) && CamccEnableCbcr(camcc, CAMCC_CSIPHY3_CBCR);
    } else if (csiphy_id == 4) {
        (void)CamccSetRcgCfg(camcc, CAMCC_CSI4PHYTIMER_RCG, 0x301U);
        return CamccEnableCbcr(camcc, CAMCC_CSI4PHYTIMER_CBCR) && CamccEnableCbcr(camcc, CAMCC_CSIPHY4_CBCR);
    } else if (csiphy_id == 5) {
        (void)CamccSetRcgCfg(camcc, CAMCC_CSI5PHYTIMER_RCG, 0x301U);
        return CamccEnableCbcr(camcc, CAMCC_CSI5PHYTIMER_CBCR) && CamccEnableCbcr(camcc, CAMCC_CSIPHY5_CBCR);
    }
    return TRUE;
}

/* ============================================================================
 * Qualcomm CCI Master Helpers (19.2 MHz -> 400 kHz Fast Mode for snappy 3A/AF)
 * ========================================================================== */
static BOOLEAN CciInitMaster(volatile uint8_t *cci, uint32_t m) {
    Wr32(cci, CCI_IRQ_MASK_0, 0U);
    Wr32(cci, CCI_IRQ_CLEAR_0, 0xFFFFFFFFU);
    Wr32(cci, CCI_IRQ_GLOBAL_CLEAR_CMD, 1U);
    Wr32(cci, CCI_RESET_CMD, CCI_RESET_CMD_MASK);
    if (!PollMaskUs(cci, CCI_IRQ_STATUS_0, CCI_IRQ_RST_DONE_ACK, CCI_IRQ_RST_DONE_ACK, 20000U)) return FALSE;
    Wr32(cci, CCI_IRQ_CLEAR_0, 0xFFFFFFFFU);
    Wr32(cci, CCI_IRQ_GLOBAL_CLEAR_CMD, 1U);

    /* 100 kHz safe timing at 19.2 MHz */
    Wr32(cci, CCI_I2C_Mm_SCL_CTL(m),   (0x5EU << 16) | 0x5EU);
    Wr32(cci, CCI_I2C_Mm_SDA_CTL_0(m), (0x5EU << 16) | 0x68U);
    Wr32(cci, CCI_I2C_Mm_SDA_CTL_1(m), (0x0CU << 16) | 0x4EU);
    Wr32(cci, CCI_I2C_Mm_SDA_CTL_2(m), 0x6EU);
    Wr32(cci, CCI_I2C_Mm_MISC_CTL(m),  (0U << 9) | (6U << 4) | 3U);
    return TRUE;
}

static BOOLEAN CciWriteBytes(volatile uint8_t *cci, uint32_t m, uint8_t addr7,
                             const uint8_t *data, uint32_t len, uint32_t *outSt) {
    if (len == 0U || len > 12U) return FALSE;
    uint32_t doneBit = (m == 0U) ? CCI_IRQ_M0_Q0_REPORT : CCI_IRQ_M1_Q0_REPORT;
    uint32_t errMask = (m == 0U) ? CCI_IRQ_M0_ERROR     : CCI_IRQ_M1_ERROR;

    Wr32(cci, CCI_IRQ_CLEAR_0, 0xFFFFFFFFU);
    Wr32(cci, CCI_IRQ_GLOBAL_CLEAR_CMD, 1U);
    Wr32(cci, CCI_I2C_Mm_Qn_LOAD_DATA(m, 0U), CCI_CMD_SET_PARAM | ((uint32_t)(addr7 & 0x7FU) << 4));

    uint32_t words[4] = {0, 0, 0, 0};
    uint32_t bpos = 0;
    uint8_t header = (uint8_t)(CCI_CMD_WRITE | ((len & 0xFU) << 4));
    uint8_t stream[16];
    stream[0] = header;
    for (uint32_t i = 0; i < len; i++) stream[1U + i] = data[i];
    bpos = 1U + len;
    uint32_t nWords = (bpos + 3U) / 4U;
    for (uint32_t i = 0; i < bpos; i++) words[i / 4U] |= ((uint32_t)stream[i]) << ((i % 4U) * 8U);
    for (uint32_t w = 0; w < nWords; w++) Wr32(cci, CCI_I2C_Mm_Qn_LOAD_DATA(m, 0U), words[w]);
    Wr32(cci, CCI_I2C_Mm_Qn_LOAD_DATA(m, 0U), CCI_CMD_REPORT | CCI_CMD_REPORT_IRQ_EN);
    Wr32(cci, CCI_I2C_Mm_Qn_EXEC_WORD_CNT(m, 0U), 1U + nWords + 1U);
    Wr32(cci, CCI_QUEUE_START, (1U << (m * 2U)));

    uint32_t st = 0; BOOLEAN ok = FALSE;
    for (uint32_t t = 0; t < 2000U; t++) {
        st = Rd32(cci, CCI_IRQ_STATUS_0);
        if (st & (doneBit | errMask)) {
            Wr32(cci, CCI_IRQ_CLEAR_0, st);
            Wr32(cci, CCI_IRQ_GLOBAL_CLEAR_CMD, 1U);
            ok = ((st & doneBit) != 0U) && ((st & errMask) == 0U);
            break;
        }
        KeStallExecutionProcessor(5U);
    }
    if (outSt) *outSt = st;
    return ok;
}

static BOOLEAN CciReadBytes(volatile uint8_t *cci, uint32_t m, uint8_t addr7,
                            uint8_t *outBuf, uint32_t len, uint32_t *outSt) {
    if (len == 0U || len > 12U) return FALSE;
    uint32_t doneBit = (m == 0U) ? CCI_IRQ_M0_RD_DONE : CCI_IRQ_M1_RD_DONE;
    uint32_t errMask = (m == 0U) ? CCI_IRQ_M0_ERROR   : CCI_IRQ_M1_ERROR;

    /* Drain any leftover words from CCI read FIFO */
    for (uint32_t d = 0; d < 16U; d++) {
        if (Rd32(cci, CCI_I2C_Mm_READ_BUF_LEVEL(m)) == 0U) break;
        (void)Rd32(cci, CCI_I2C_Mm_READ_DATA(m));
    }

    Wr32(cci, CCI_IRQ_CLEAR_0, 0xFFFFFFFFU);
    Wr32(cci, CCI_IRQ_GLOBAL_CLEAR_CMD, 1U);
    Wr32(cci, CCI_I2C_Mm_Qn_LOAD_DATA(m, 0U), CCI_CMD_SET_PARAM | ((uint32_t)(addr7 & 0x7FU) << 4));
    Wr32(cci, CCI_I2C_Mm_Qn_LOAD_DATA(m, 0U), CCI_CMD_READ | ((len & 0x3FFU) << 4));
    Wr32(cci, CCI_I2C_Mm_Qn_EXEC_WORD_CNT(m, 0U), 2U);
    Wr32(cci, CCI_QUEUE_START, (1U << (m * 2U)));

    uint32_t st = 0; BOOLEAN ok = FALSE;
    for (uint32_t t = 0; t < 2000U; t++) {
        st = Rd32(cci, CCI_IRQ_STATUS_0);
        if (st & (doneBit | errMask)) {
            Wr32(cci, CCI_IRQ_CLEAR_0, st);
            Wr32(cci, CCI_IRQ_GLOBAL_CLEAR_CMD, 1U);
            ok = ((st & doneBit) != 0U) && ((st & errMask) == 0U);
            break;
        }
        KeStallExecutionProcessor(5U);
    }
    if (outSt) *outSt = st;
    if (!ok) return FALSE;

    uint32_t wIdx = 0, wVal = 0;
    for (uint32_t i = 0; i < len; i++) {
        if ((i % 4U) == 0U) { wVal = Rd32(cci, CCI_I2C_Mm_READ_DATA(m)); wIdx++; }
        outBuf[i] = (uint8_t)((wVal >> ((i % 4U) * 8U)) & 0xFFU);
    }
    (void)wIdx;
    return TRUE;
}

static BOOLEAN CciWriteRegTable(volatile uint8_t *cci, uint32_t m, uint8_t addr7,
                                BOOLEAN addr16, const CAM_REG_ENTRY *tbl, uint32_t count) {
    uint32_t consec = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint8_t buf[3]; uint32_t len;
        if (addr16) {
            buf[0] = (uint8_t)(tbl[i].reg >> 8);
            buf[1] = (uint8_t)(tbl[i].reg & 0xFFU);
            buf[2] = tbl[i].val;
            len = 3U;
        } else {
            buf[0] = (uint8_t)(tbl[i].reg & 0xFFU);
            buf[1] = tbl[i].val;
            len = 2U;
        }
        uint32_t st = 0;
        if (!CciWriteBytes(cci, m, addr7, buf, len, &st)) {
            if (++consec >= 5U) return FALSE;
        } else {
            consec = 0;
        }
        if (tbl[i].delay_ms) SleepMs(tbl[i].delay_ms);
        else if (addr16 && tbl[i].reg == 0x0103U && tbl[i].val == 0x01U) SleepMs(5U);
    }
    return TRUE;
}

/* ============================================================================
 * DW9825A VCM Actuator Helpers (IMX800 AF on CCI0 m0, 7-bit addr 0x0C)
 * ========================================================================== */
static BOOLEAN Dw9825Init(volatile uint8_t *cci0, uint32_t *outSt) {
    /* Factory activeModeSettings: 0x02=0x40 (3ms), 0x04=0x01 (3ms), 0x00=0x8380, 0x02=0x00 (3ms) */
    uint8_t c1[2] = { 0x02U, 0x40U };
    uint8_t c2[2] = { 0x04U, 0x01U };
    uint8_t c3[3] = { 0x00U, 0x83U, 0x80U };
    uint8_t c4[2] = { 0x02U, 0x00U };
    if (!CciWriteBytes(cci0, 0U, DW9825A_ADDR7, c1, 2U, outSt)) return FALSE;
    SleepMs(3U);
    if (!CciWriteBytes(cci0, 0U, DW9825A_ADDR7, c2, 2U, outSt)) return FALSE;
    SleepMs(3U);
    if (!CciWriteBytes(cci0, 0U, DW9825A_ADDR7, c3, 3U, outSt)) return FALSE;
    if (!CciWriteBytes(cci0, 0U, DW9825A_ADDR7, c4, 2U, outSt)) return FALSE;
    SleepMs(3U);
    return TRUE;
}

static BOOLEAN Dw9825SetPos(volatile uint8_t *cci0, uint32_t pos, uint32_t *outSt) {
    if (pos > 1023U) pos = 1023U;
    /* Verified from imx800_wide.bin registerParam: dataShift = 6 (10-bit DAC left-aligned in 16-bit reg 0x00; 526<<6 = 0x8380!) */
    uint16_t raw = (uint16_t)((pos & 0x3FFU) << 6);
    uint8_t cmd[3] = { 0x00U, (uint8_t)(raw >> 8), (uint8_t)(raw & 0xFFU) };
    return CciWriteBytes(cci0, 0U, DW9825A_ADDR7, cmd, 3U, outSt);
}

static void Dw9825Sleep(volatile uint8_t *cci0) {
    uint8_t cmd[2] = { 0x02U, 0x20U };
    uint32_t st = 0;
    (void)CciWriteBytes(cci0, 0U, DW9825A_ADDR7, cmd, 2U, &st);
}

/* ============================================================================
 * CSIPHY / CSID-Lite0 / VFE-Lite0 Pipeline Helpers
 * ========================================================================== */
static BOOLEAN CsidLite0Reset(volatile uint8_t *csid) {
    Wr32(csid, CSID_TOP_IRQ_CLEAR, 0xFFFFFFFFU);
    Wr32(csid, CSID_BUF_DONE_IRQ_CLEAR, 0xFFFFFFFFU);
    Wr32(csid, CSID_CSI2_RX_IRQ_CLEAR, 0xFFFFFFFFU);
    Wr32(csid, CSID_CSI2_RDIN_IRQ_CLEAR(0), 0xFFFFFFFFU);
    Wr32(csid, CSID_IRQ_CMD, 1U);
    Wr32(csid, CSID_TOP_IRQ_MASK, 1U);
    Wr32(csid, CSID_BUF_DONE_IRQ_MASK, CSID_BUF_DONE_LITE_RDI0);
    Wr32(csid, CSID_RST_CFG, 0x11U);
    Wr32(csid, CSID_RST_CMD, 0x05U);
    BOOLEAN ok = PollMaskUs(csid, CSID_TOP_IRQ_STATUS, 1U, 1U, 20000U);
    Wr32(csid, CSID_TOP_IRQ_CLEAR, Rd32(csid, CSID_TOP_IRQ_STATUS));
    Wr32(csid, CSID_IRQ_CMD, 1U);
    return ok;
}

static void VfeLite0StartWm0(volatile uint8_t *vfe, uint64_t dma_pa, uint32_t stride, uint32_t h) {
    uint32_t alignedStride = (stride + 15U) & ~15U;
    Wr32(vfe, VFEL_BUS_WM_CGC_OVERRIDE, 0x07FFFFFFU);
    Wr32(vfe, VFEL_BUS_WM_TEST_BUS_CTRL, 0U);
    Wr32(vfe, VFEL_BUS_WM_IMAGE_ADDR(0), (uint32_t)(dma_pa >> 8));
    Wr32(vfe, VFEL_BUS_WM_FRAME_INCR(0), (alignedStride * h) >> 8);
    Wr32(vfe, VFEL_BUS_WM_IMAGE_CFG_0(0), 0xFFFFU);
    Wr32(vfe, VFEL_BUS_WM_IMAGE_CFG_2(0), 0xFFFFU);
    Wr32(vfe, VFEL_BUS_WM_PACKER_CFG(0), 0U);
    Wr32(vfe, VFEL_BUS_WM_FRAMEDROP_PER(0), 0U);
    Wr32(vfe, VFEL_BUS_WM_FRAMEDROP_PAT(0), 1U);
    Wr32(vfe, VFEL_BUS_WM_IRQ_SUB_PER(0), 0U);
    Wr32(vfe, VFEL_BUS_WM_IRQ_SUB_PAT(0), 1U);
    Wr32(vfe, VFEL_BUS_WM_MMU_PREFETCH(0), 1U);
    Wr32(vfe, VFEL_BUS_WM_MMU_MAX_OFF(0), 0xFFFFFFFFU);
    Wr32(vfe, VFEL_BUS_WM_CFG(0), 0x00010001U);
}

static void CsidLite0Start(volatile uint8_t *csid, BOOLEAN is_cphy, uint32_t phy_id,
                           uint32_t lane_cnt, uint32_t lane_assign) {
    uint32_t cfg0 = (1U << 6) | (1U << 8) | (0xFU << 12) | (0x2BU << 16);
    Wr32(csid, CSID_RDI_CFG0(0), cfg0);
    Wr32(csid, CSID_RDI_CFG1(0), (1U << 15) | (1U << 10) | (1U << 8) | (1U << 7) | (1U << 6) | (1U << 5));
    Wr32(csid, CSID_RDI_IRQ_SUBS_PER(0), 0U);
    Wr32(csid, CSID_RDI_IRQ_SUBS_PAT(0), 1U);
    Wr32(csid, CSID_RDI_CTRL(0), 0U);
    Wr32(csid, CSID_RDI_CFG0(0), cfg0 | (1U << 31));
    /* Enable Titan 780 CSID-Lite RDI0 hardware overflow/recovery controller (overflow_ctrl_en=1 | mode=0x8) */
    Wr32(csid, CSID_RDI_ERR_RECOVERY_CFG0(0), 0x9U);

    uint32_t rx0 = ((lane_cnt - 1U) & 3U) | ((lane_assign & 0xFFFFU) << 4) | ((phy_id + 1U) << 20);
    if (is_cphy) rx0 |= (1U << 24);
    Wr32(csid, CSID_CSI2_RX_CFG0, rx0);
    Wr32(csid, CSID_CSI2_RX_CFG1, 1U);

    Wr32(csid, CSID_CSI2_RDIN_IRQ_CLEAR(0), 0xFFFFFFFFU);
    Wr32(csid, CSID_BUF_DONE_IRQ_CLEAR, 0xFFFFFFFFU);
    Wr32(csid, CSID_CSI2_RX_IRQ_CLEAR, 0xFFFFFFFFU);
    Wr32(csid, CSID_TOP_IRQ_CLEAR, 0xFFFFFFFFU);
    Wr32(csid, CSID_IRQ_CMD, 1U);

    Wr32(csid, CSID_CSI2_RDIN_IRQ_MASK(0), CSID_RDI_IRQ_SOF | CSID_RDI_IRQ_RUP_DONE);
    Wr32(csid, CSID_TOP_IRQ_MASK, 1U | (1U << 8));
    Wr32(csid, CSID_BUF_DONE_IRQ_MASK, CSID_BUF_DONE_LITE_RDI0);
    Wr32(csid, CSID_RDI_CTRL(0), 1U);
    Wr32(csid, CSID_RUP_AUP_CMD, CSID_RUP_AUP_RDI0);
}

static void CsiphyEnableDphy(volatile uint8_t *phy, uint32_t num_lanes, uint8_t settle_cnt) {
    Wr32(phy, CSIPHY_CMN_CTRL(0), 1U);
    SleepMs(5U);
    Wr32(phy, CSIPHY_CMN_CTRL(0), 0U);
    uint32_t ctrl5 = (1U << 7);
    for (uint32_t i = 0; i < num_lanes && i < 4U; i++) ctrl5 |= (1U << (i * 2U));
    Wr32(phy, CSIPHY_CMN_CTRL(5), ctrl5);
    Wr32(phy, CSIPHY_CMN_CTRL(6), 0x01U);
    Wr32(phy, CSIPHY_CMN_CTRL(7), 0x02U);
    Wr32(phy, CSIPHY_CMN_CTRL(0), 0x00U);
    const uint32_t n = (uint32_t)(sizeof(SM8550_CSIPHY_LANE_REGS) / sizeof(SM8550_CSIPHY_LANE_REGS[0]));
    for (uint32_t i = 0; i < n; i++) {
        uint32_t val = (SM8550_CSIPHY_LANE_REGS[i].ptype == CSIPHY_P_SETTLE_LO)
                       ? (uint32_t)settle_cnt : (uint32_t)SM8550_CSIPHY_LANE_REGS[i].data;
        Wr32(phy, SM8550_CSIPHY_LANE_REGS[i].addr, val);
        if (SM8550_CSIPHY_LANE_REGS[i].delay_us) KeStallExecutionProcessor(SM8550_CSIPHY_LANE_REGS[i].delay_us);
    }
    for (uint32_t i = 11U; i < 22U; i++) Wr32(phy, CSIPHY_CMN_CTRL(i), 0U);
}

static void CsiphyEnableCphy3Trio(volatile uint8_t *phy, uint8_t settle_cnt) {
    Wr32(phy, CSIPHY_CMN_CTRL(0), 0x01U);
    SleepMs(2U);
    Wr32(phy, CSIPHY_CMN_CTRL(5), 0x2AU);
    Wr32(phy, 0x1084U, 0x00U);
    Wr32(phy, 0x108CU, 0x00U);
    KeStallExecutionProcessor(5U);
    Wr32(phy, 0x101CU, 0x7AU);
    Wr32(phy, 0x1018U, 0x01U);
    const uint32_t nd = (uint32_t)(sizeof(SM8550_CSIPHY_3PH_3P0GSPS_REGS) / sizeof(SM8550_CSIPHY_3PH_3P0GSPS_REGS[0]));
    for (uint32_t i = 0; i < nd; i++) {
        uint32_t val = (SM8550_CSIPHY_3PH_3P0GSPS_REGS[i].ptype == CSIPHY_P_SETTLE_LO && settle_cnt != 0U)
                       ? (uint32_t)settle_cnt : (uint32_t)SM8550_CSIPHY_3PH_3P0GSPS_REGS[i].data;
        Wr32(phy, SM8550_CSIPHY_3PH_3P0GSPS_REGS[i].addr, val);
        if (SM8550_CSIPHY_3PH_3P0GSPS_REGS[i].delay_us) KeStallExecutionProcessor(SM8550_CSIPHY_3PH_3P0GSPS_REGS[i].delay_us);
    }
    const uint32_t n3 = (uint32_t)(sizeof(SM8550_CSIPHY_3PH_REGS) / sizeof(SM8550_CSIPHY_3PH_REGS[0]));
    for (uint32_t i = 0; i < n3; i++) {
        Wr32(phy, SM8550_CSIPHY_3PH_REGS[i].addr, (uint32_t)SM8550_CSIPHY_3PH_REGS[i].data);
        if (SM8550_CSIPHY_3PH_REGS[i].delay_us) KeStallExecutionProcessor(SM8550_CSIPHY_3PH_REGS[i].delay_us);
    }
    for (uint32_t i = 11U; i < 22U; i++) Wr32(phy, CSIPHY_CMN_CTRL(i), 0U);
    Wr32(phy, CSIPHY_CMN_CTRL(0), 0x0EU);
    SleepMs(4U);
}

/* ============================================================================
 * Global Streaming State & 3-Buffer DMA Ring
 * ========================================================================== */
typedef struct {
    KMUTEX            halMutex;
    KSPIN_LOCK        ringLock;
    KEVENT            frameEvent;    /* SynchronizationEvent: signaled on new frame */
    KEVENT            stopEvent;     /* NotificationEvent: signaled on stop */
    KEVENT            waitersZeroEvent; /* NotificationEvent: signaled when activeWaiters == 0 */
    LONG              activeWaiters;
    BOOLEAN           timerResRaised;

    BOOLEAN           streaming;
    PFILE_OBJECT      ownerFile;
    uint32_t          sensorId;
    uint32_t          startFlags;
    uint32_t          width;
    uint32_t          height;
    uint32_t          stride;
    uint32_t          frameBytes;
    uint32_t          bayerOrder;
    uint32_t          blackLevel;
    BOOLEAN           vcmActive;
    BOOLEAN           isCphy;
    uint32_t          csiphyId;
    uint32_t          laneCnt;
    uint32_t          laneAssign;

    /* 2-3 contiguous cached DMA buffers (synced via ARM64 dc civac) */
    uint8_t          *ringBuf[K60HAL_RING_SLOTS];
    uint64_t          ringPa[K60HAL_RING_SLOTS];
    uint32_t          ringAllocBytes;
    uint32_t          ringSlots;

    /* Protected by ringLock */
    uint32_t          activeSlot;
    int32_t           nextSlot;
    int32_t           latestSlot;
    int32_t           readingSlot;
    uint32_t          frameSeq;
    uint32_t          sofCount;
    uint32_t          dropCount;
    uint64_t          slotQpc[K60HAL_RING_SLOTS];
    uint32_t          slotExp[K60HAL_RING_SLOTS];
    uint32_t          slotGain[K60HAL_RING_SLOTS];
    uint32_t          slotFocus[K60HAL_RING_SLOTS];

    /* Live & pending 3A/VCM controls */
    uint32_t          curExp;
    uint32_t          curGain;
    uint32_t          curFocus;
    uint32_t          pendingMask;
    uint32_t          pendingExp;
    uint32_t          pendingGain;
    uint32_t          pendingFocus;

    /* Diagnostics */
    uint32_t          cciErrCount;
    uint32_t          lastRxIrq;
    uint32_t          lastRdiIrq;
    uint32_t          lastError;
    BOOLEAN           flashActive;

    /* Mapped MMIO held while streaming */
    volatile uint8_t *gcc;
    volatile uint8_t *camcc;
    volatile uint8_t *tlmm;
    volatile uint8_t *se2;
    volatile uint8_t *se3;
    volatile uint8_t *cci;
    volatile uint8_t *phy;
    volatile uint8_t *csid;
    volatile uint8_t *vfe;
    uint32_t          cciMaster;
    uint8_t           sensorAddr7;
    BOOLEAN           addr16;

    /* Capture worker thread */
    PKTHREAD          workerThread;
    volatile LONG     workerStop;
} K60HAL_CTX;

static K60HAL_CTX     g_Ctx;
static PDEVICE_OBJECT g_DevObj = NULL;

static uint32_t ReadSmmuGfsr(void) {
    volatile uint8_t *smmu = MapIo(PA_APPS_SMMU, SZ_APPS_SMMU);
    if (!smmu) return 0xFFFFFFFFU;
    uint32_t v = Rd32(smmu, 0x48U);
    UnmapIo(&smmu, SZ_APPS_SMMU);
    return v;
}

static void FreeRingBuffers(void) {
    for (uint32_t i = 0; i < K60HAL_RING_SLOTS; i++) {
        if (g_Ctx.ringBuf[i]) {
            MmFreeContiguousMemorySpecifyCache(g_Ctx.ringBuf[i], g_Ctx.ringAllocBytes, MmCached);
            g_Ctx.ringBuf[i] = NULL;
            g_Ctx.ringPa[i] = 0ULL;
        }
    }
    g_Ctx.ringAllocBytes = 0;
    g_Ctx.ringSlots = 0;
}

static BOOLEAN AllocRingBuffers(uint32_t frameBytes) {
    uint32_t allocBytes = (frameBytes + 0xFFFFU) & ~0xFFFFU;
    /* Reuse persistent contiguous <4GB DMA buffers if already >= 2 slots and large enough */
    if (g_Ctx.ringSlots >= 2U && g_Ctx.ringAllocBytes >= allocBytes && g_Ctx.ringBuf[0] && g_Ctx.ringBuf[1]) {
        for (uint32_t i = 0; i < g_Ctx.ringSlots; i++) {
            if (g_Ctx.ringBuf[i]) {
                RtlZeroMemory(g_Ctx.ringBuf[i], allocBytes);
                CacheCleanInvRange(g_Ctx.ringBuf[i], allocBytes);
            }
        }
        return TRUE;
    }

    FreeRingBuffers();
    /* Exact 15 MB (0xF00000) covers IMX800 4096x3072 RAW10 and all smaller sensors without bloating to 16MB */
    uint32_t baseAlloc = (allocBytes < 0x00F00000U) ? 0x00F00000U : allocBytes;
    PHYSICAL_ADDRESS low, boundary;
    low.QuadPart = 0;
    boundary.QuadPart = 0;

    /* SM8550 IFE-Lite0 WM_IMAGE_ADDR stores (PA >> 8) (40-bit), and msm_cam_smmu_ife bypass supports 36-bit PA (< 64 GB).
     * Try < 4 GB first, then < 64 GB so we ALWAYS secure 3-slot triple buffering (mathematically zero tearing!) even
     * after long uptime when < 4 GB physical RAM is fragmented. */
    const uint64_t hiLimits[2] = { 0xFFFFFFFFULL, 0x0FFFFFFFEFFULL };

    for (uint32_t slots = K60HAL_RING_SLOTS; slots >= 1U; slots--) {
        uint32_t sz = (slots >= 2U) ? baseAlloc : allocBytes;
        uint32_t tries[2] = { sz, allocBytes };
        for (int hIdx = 0; hIdx < 2; hIdx++) {
            PHYSICAL_ADDRESS high;
            high.QuadPart = (LONGLONG)hiLimits[hIdx];
            for (int t = 0; t < 2; t++) {
                if (t == 1 && tries[1] == tries[0]) continue;
                uint32_t trySz = tries[t];
                BOOLEAN allOk = TRUE;
                for (uint32_t i = 0; i < slots; i++) {
                    uint8_t *buf = (uint8_t *)MmAllocateContiguousMemorySpecifyCache(trySz, low, high, boundary, MmCached);
                    if (!buf) { allOk = FALSE; break; }
                    PHYSICAL_ADDRESS pa = MmGetPhysicalAddress(buf);
                    if ((pa.QuadPart & 0xFFULL) != 0ULL || (uint64_t)pa.QuadPart > hiLimits[hIdx]) {
                        MmFreeContiguousMemorySpecifyCache(buf, trySz, MmCached);
                        allOk = FALSE;
                        break;
                    }
                    RtlZeroMemory(buf, trySz);
                    CacheCleanInvRange(buf, trySz);
                    g_Ctx.ringBuf[i] = buf;
                    g_Ctx.ringPa[i]  = (uint64_t)pa.QuadPart;
                }
                if (allOk) {
                    g_Ctx.ringAllocBytes = trySz;
                    g_Ctx.ringSlots = slots;
                    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
                               "[K60CamHal] ring alloc OK: slots=%u sz=0x%x pa0=0x%llx\n",
                               slots, trySz, (unsigned long long)g_Ctx.ringPa[0]);
                    return TRUE;
                }
                g_Ctx.ringAllocBytes = trySz;
                FreeRingBuffers();
            }
        }
    }
    return FALSE;
}

/* ============================================================================
 * Per-Sensor Real-Time 3A & VCM Register Application (called on worker thread)
 * ========================================================================== */
static void ApplyPendingControlsOnWorker(void) {
    KIRQL irql;
    uint32_t mask, exp, gain, focus;

    KeAcquireSpinLock(&g_Ctx.ringLock, &irql);
    mask  = g_Ctx.pendingMask;
    exp   = g_Ctx.pendingExp;
    gain  = g_Ctx.pendingGain;
    focus = g_Ctx.pendingFocus;
    g_Ctx.pendingMask = 0;
    KeReleaseSpinLock(&g_Ctx.ringLock, irql);

    if (mask == 0U || !g_Ctx.cci) return;

    BOOLEAN ok = TRUE;
    uint32_t st = 0;

    if (g_Ctx.sensorId == K60CAM_SENSOR_IMX800) {
        if (mask & (K60HAL_CTRL_EXPOSURE | K60HAL_CTRL_GAIN)) {
            uint8_t ghOn[3] = { 0x01U, 0x04U, 0x01U };
            (void)CciWriteBytes(g_Ctx.cci, 0U, 0x10U, ghOn, 3U, &st);
            if (mask & K60HAL_CTRL_EXPOSURE) {
                /* Factory IMX800 margin: frame_length_lines (0x1D3C = 7484) - 48 = 7436 (never exceed to prevent VTS glitch / CCIF_VIOLATION) */
                uint32_t maxE = (g_Ctx.startFlags & K60HAL_START_ALT_MODE) ? 1608U : 7436U;
                if (exp < 16U) exp = 16U;
                if (exp > maxE) exp = maxE;
                uint8_t e1[3] = { 0x02U, 0x02U, (uint8_t)((exp >> 8) & 0xFFU) };
                uint8_t e2[3] = { 0x02U, 0x03U, (uint8_t)(exp & 0xFFU) };
                ok = CciWriteBytes(g_Ctx.cci, 0U, 0x10U, e1, 3U, &st) &&
                     CciWriteBytes(g_Ctx.cci, 0U, 0x10U, e2, 3U, &st) && ok;
                if (ok) g_Ctx.curExp = exp;
            }
            if (mask & K60HAL_CTRL_GAIN) {
                /* Factory formula from imx800_wide.so: reg = 16384 - 16384 / real_gain */
                if (gain < 256U) gain = 256U;
                if (gain > 16384U) gain = 16384U; /* up to 64x */
                uint32_t reg = 16384U - (16384U * 256U) / gain;
                if (reg > 16128U) reg = 16128U;
                uint8_t g1[3] = { 0x02U, 0x04U, (uint8_t)((reg >> 8) & 0xFFU) };
                uint8_t g2[3] = { 0x02U, 0x05U, (uint8_t)(reg & 0xFFU) };
                ok = CciWriteBytes(g_Ctx.cci, 0U, 0x10U, g1, 3U, &st) &&
                     CciWriteBytes(g_Ctx.cci, 0U, 0x10U, g2, 3U, &st) && ok;
                if (ok) g_Ctx.curGain = gain;
            }
            uint8_t ghOff[3] = { 0x01U, 0x04U, 0x00U };
            (void)CciWriteBytes(g_Ctx.cci, 0U, 0x10U, ghOff, 3U, &st);
        }
        if ((mask & K60HAL_CTRL_FOCUS) && g_Ctx.vcmActive) {
            if (focus > 1023U) focus = 1023U;
            if (Dw9825SetPos(g_Ctx.cci, focus, &st)) g_Ctx.curFocus = focus;
            else ok = FALSE;
        }
    } else if (g_Ctx.sensorId == K60CAM_SENSOR_OV16A1Q) {
        if (mask & K60HAL_CTRL_EXPOSURE) {
            if (exp < 8U) exp = 8U;
            if (exp > 3700U) exp = 3700U;
            uint8_t e0[3] = { 0x35U, 0x00U, (uint8_t)((exp >> 16) & 0xFFU) };
            uint8_t e1[3] = { 0x35U, 0x01U, (uint8_t)((exp >> 8)  & 0xFFU) };
            uint8_t e2[3] = { 0x35U, 0x02U, (uint8_t)(exp & 0xFFU) };
            ok = CciWriteBytes(g_Ctx.cci, 0U, 0x10U, e0, 3U, &st) &&
                 CciWriteBytes(g_Ctx.cci, 0U, 0x10U, e1, 3U, &st) &&
                 CciWriteBytes(g_Ctx.cci, 0U, 0x10U, e2, 3U, &st) && ok;
            if (ok) g_Ctx.curExp = exp;
        }
        if (mask & K60HAL_CTRL_GAIN) {
            if (gain < 256U) gain = 256U;
            if (gain > 3968U) gain = 3968U; /* 15.5x = 0x0F80 */
            uint8_t g0[3] = { 0x35U, 0x08U, (uint8_t)((gain >> 8) & 0xFFU) };
            uint8_t g1[3] = { 0x35U, 0x09U, (uint8_t)(gain & 0xFFU) };
            ok = CciWriteBytes(g_Ctx.cci, 0U, 0x10U, g0, 3U, &st) &&
                 CciWriteBytes(g_Ctx.cci, 0U, 0x10U, g1, 3U, &st) && ok;
            if (ok) g_Ctx.curGain = gain;
        }
    } else if (g_Ctx.sensorId == K60CAM_SENSOR_OV08D10) {
        if (mask & (K60HAL_CTRL_EXPOSURE | K60HAL_CTRL_GAIN)) {
            uint8_t pg1[2] = { 0xFDU, 0x01U };
            (void)CciWriteBytes(g_Ctx.cci, 1U, 0x36U, pg1, 2U, &st);
            if (mask & K60HAL_CTRL_EXPOSURE) {
                if (exp < 16U) exp = 16U;
                if (exp > 4800U) exp = 4800U;
                uint8_t e0[2] = { 0x02U, (uint8_t)((exp >> 16) & 0xFFU) };
                uint8_t e1[2] = { 0x03U, (uint8_t)((exp >> 8)  & 0xFFU) };
                uint8_t e2[2] = { 0x04U, (uint8_t)(exp & 0xFFU) };
                ok = CciWriteBytes(g_Ctx.cci, 1U, 0x36U, e0, 2U, &st) &&
                     CciWriteBytes(g_Ctx.cci, 1U, 0x36U, e1, 2U, &st) &&
                     CciWriteBytes(g_Ctx.cci, 1U, 0x36U, e2, 2U, &st) && ok;
                if (ok) g_Ctx.curExp = exp;
            }
            if (mask & K60HAL_CTRL_GAIN) {
                if (gain < 256U) gain = 256U;
                if (gain > 3968U) gain = 3968U;
                uint8_t gReg = (uint8_t)(gain >> 4); /* 0x10=1x .. 0xF8=15.5x */
                uint8_t g0[2] = { 0x24U, gReg };
                ok = CciWriteBytes(g_Ctx.cci, 1U, 0x36U, g0, 2U, &st) && ok;
                if (ok) g_Ctx.curGain = gain;
            }
            uint8_t lat[2] = { 0x01U, 0x01U };
            (void)CciWriteBytes(g_Ctx.cci, 1U, 0x36U, lat, 2U, &st);
        }
    } else if (g_Ctx.sensorId == K60CAM_SENSOR_OV02B10) {
        if (mask & (K60HAL_CTRL_EXPOSURE | K60HAL_CTRL_GAIN)) {
            uint8_t pg1[2] = { 0xFDU, 0x01U };
            (void)CciWriteBytes(g_Ctx.cci, 0U, 0x3CU, pg1, 2U, &st);
            if (mask & K60HAL_CTRL_EXPOSURE) {
                if (exp < 8U) exp = 8U;
                if (exp > 1200U) exp = 1200U;
                uint8_t e0[2] = { 0x0EU, (uint8_t)((exp >> 8) & 0xFFU) };
                uint8_t e1[2] = { 0x0FU, (uint8_t)(exp & 0xFFU) };
                ok = CciWriteBytes(g_Ctx.cci, 0U, 0x3CU, e0, 2U, &st) &&
                     CciWriteBytes(g_Ctx.cci, 0U, 0x3CU, e1, 2U, &st) && ok;
                if (ok) g_Ctx.curExp = exp;
            }
            if (mask & K60HAL_CTRL_GAIN) {
                if (gain < 256U) gain = 256U;
                if (gain > 3968U) gain = 3968U;
                uint8_t g0[2] = { 0x22U, (uint8_t)(gain >> 4) };
                ok = CciWriteBytes(g_Ctx.cci, 0U, 0x3CU, g0, 2U, &st) && ok;
                if (ok) g_Ctx.curGain = gain;
            }
            uint8_t lat[2] = { 0xFEU, 0x02U };
            (void)CciWriteBytes(g_Ctx.cci, 0U, 0x3CU, lat, 2U, &st);
        }
    }

    if (!ok) g_Ctx.cciErrCount++;
}

static void RecoverPipelineOnWorker(BOOLEAN toggleSensor) {
    volatile uint8_t *csid = g_Ctx.csid;
    volatile uint8_t *vfe  = g_Ctx.vfe;
    if (!csid || !vfe) return;

    g_Ctx.dropCount++;
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_WARNING_LEVEL,
               "[K60CamHal] pipeline auto-recovery sensor=%u toggle=%u seq=%u sof=%u rdi=0x%08x\n",
               g_Ctx.sensorId, (uint32_t)toggleSensor, g_Ctx.frameSeq, g_Ctx.sofCount, g_Ctx.lastRdiIrq);

    /* Optional brief sensor stream pause if pure CSID/VFE reset didn't clear stall */
    if (toggleSensor && g_Ctx.cci) {
        uint32_t st = 0;
        if (g_Ctx.sensorId == K60CAM_SENSOR_IMX800 || g_Ctx.sensorId == K60CAM_SENSOR_OV16A1Q) {
            uint8_t off[3] = { 0x01U, 0x00U, 0x00U };
            (void)CciWriteBytes(g_Ctx.cci, 0U, 0x10U, off, 3U, &st);
            SleepMs(5U);
        }
    }

    /* Halt RDI0 & VFE WM0 */
    Wr32(csid, CSID_RDI_CTRL(0), 0U);
    Wr32(csid, CSID_RDI_CFG0(0), Rd32(csid, CSID_RDI_CFG0(0)) & ~(1U << 31));
    Wr32(vfe, VFEL_BUS_WM_CFG(0), 0U);
    SleepMs(2U);

    /* Reset CSID-Lite0 and re-arm VFE-Lite0 WM0 + CSID RDI0 at next clean frame boundary */
    (void)CsidLite0Reset(csid);

    KIRQL irql;
    uint32_t slot = 0;
    KeAcquireSpinLock(&g_Ctx.ringLock, &irql);
    slot = (g_Ctx.activeSlot + 1U) % g_Ctx.ringSlots;
    if ((int32_t)slot == g_Ctx.readingSlot && g_Ctx.ringSlots >= 3U) {
        slot = (slot + 1U) % g_Ctx.ringSlots;
    }
    g_Ctx.activeSlot = slot;
    g_Ctx.nextSlot = -1;
    KeReleaseSpinLock(&g_Ctx.ringLock, irql);

    VfeLite0StartWm0(vfe, g_Ctx.ringPa[slot], g_Ctx.stride, g_Ctx.height);
    CsidLite0Start(csid, g_Ctx.isCphy, g_Ctx.csiphyId, g_Ctx.laneCnt, g_Ctx.laneAssign);

    if (toggleSensor && g_Ctx.cci) {
        uint32_t st = 0;
        if (g_Ctx.sensorId == K60CAM_SENSOR_IMX800 || g_Ctx.sensorId == K60CAM_SENSOR_OV16A1Q) {
            uint8_t on[3] = { 0x01U, 0x00U, 0x01U };
            (void)CciWriteBytes(g_Ctx.cci, 0U, 0x10U, on, 3U, &st);
        }
    }
}

/* ============================================================================
 * Dedicated Kernel Capture Worker Thread (Ping-Pong @ 30fps + Auto-Recovery)
 * ========================================================================== */
static VOID CaptureWorkerRoutine(PVOID Context) {
    UNREFERENCED_PARAMETER(Context);
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);

    uint32_t sofSinceLastDone = 0;
    uint32_t idleTicksNoIrq = 0;
    uint32_t consecRecoveries = 0;

    while (InterlockedCompareExchange(&g_Ctx.workerStop, 0, 0) == 0) {
        volatile uint8_t *csid = g_Ctx.csid;
        volatile uint8_t *vfe  = g_Ctx.vfe;
        if (!csid || !vfe) break;

        uint32_t top = Rd32(csid, CSID_TOP_IRQ_STATUS);
        uint32_t rx  = Rd32(csid, CSID_CSI2_RX_IRQ_STATUS);
        uint32_t rdi = Rd32(csid, CSID_CSI2_RDIN_IRQ_STATUS(0));
        uint32_t bd  = Rd32(csid, CSID_BUF_DONE_IRQ_STATUS);

        if (top | rx | rdi | bd) {
            idleTicksNoIrq = 0;
            /* CRITICAL: ALWAYS write ALL four IRQ_CLEAR regs (0 clears nothing) before CSID_IRQ_CMD=1,
             * because IRQ_CLEAR registers latch their previous value and would otherwise clear a newly
             * arriving BUF_DONE when only SOF was read! */
            Wr32(csid, CSID_TOP_IRQ_CLEAR, top);
            Wr32(csid, CSID_CSI2_RX_IRQ_CLEAR, rx);
            Wr32(csid, CSID_CSI2_RDIN_IRQ_CLEAR(0), rdi);
            Wr32(csid, CSID_BUF_DONE_IRQ_CLEAR, bd);
            Wr32(csid, CSID_IRQ_CMD, 1U);

            if (rx)  g_Ctx.lastRxIrq  |= rx;
            if (rdi) g_Ctx.lastRdiIrq |= rdi;

            /* 1. Handle BUF_DONE first (completion of frame currently in activeSlot) */
            if (bd & CSID_BUF_DONE_LITE_RDI0) {
                sofSinceLastDone = 0;
                consecRecoveries = 0;
                LARGE_INTEGER qpc = KeQueryPerformanceCounter(NULL);
                KIRQL irql;
                KeAcquireSpinLock(&g_Ctx.ringLock, &irql);
                uint32_t doneSlot = g_Ctx.activeSlot;
                g_Ctx.slotQpc[doneSlot]   = (uint64_t)qpc.QuadPart;
                g_Ctx.slotExp[doneSlot]   = g_Ctx.curExp;
                g_Ctx.slotGain[doneSlot]  = g_Ctx.curGain;
                g_Ctx.slotFocus[doneSlot] = g_Ctx.curFocus;
                g_Ctx.latestSlot = (int32_t)doneSlot;
                g_Ctx.frameSeq++;
                KeReleaseSpinLock(&g_Ctx.ringLock, irql);
                KeSetEvent(&g_Ctx.frameEvent, IO_NO_INCREMENT, FALSE);
            }

            /* 2. Detect fatal CSID CCIF_VIOLATION / OVERFLOW immediately and recover in-place */
            if (rdi & CSID_RDI_IRQ_FATAL_ERR_MASK) {
                consecRecoveries++;
                RecoverPipelineOnWorker(consecRecoveries >= 2U);
                sofSinceLastDone = 0;
                continue;
            }

            /* 3. Handle SOF: hardware just latched nextSlot (if armed) and started DMA for a full ~33ms frame.
             *    Arm WM0 + RUP_AUP NOW for the upcoming SOF so we NEVER miss VBlank and NEVER stall! */
            if (rdi & CSID_RDI_IRQ_SOF) {
                g_Ctx.sofCount++;
                sofSinceLastDone++;

                /* Watchdog: if >= 8 consecutive SOFs (~260ms) produced zero BUF_DONE, RDI/WM0 is wedged -> recover */
                if (sofSinceLastDone >= 8U) {
                    consecRecoveries++;
                    RecoverPipelineOnWorker(consecRecoveries >= 2U);
                    sofSinceLastDone = 0;
                    continue;
                }

                KIRQL irql;
                uint32_t cand;
                KeAcquireSpinLock(&g_Ctx.ringLock, &irql);
                if (g_Ctx.nextSlot >= 0) {
                    g_Ctx.activeSlot = (uint32_t)g_Ctx.nextSlot;
                }
                cand = (g_Ctx.activeSlot + 1U) % g_Ctx.ringSlots;
                if ((int32_t)cand == g_Ctx.readingSlot) {
                    if (g_Ctx.ringSlots >= 3U) {
                        cand = (cand + 1U) % g_Ctx.ringSlots;
                    } else if (g_Ctx.ringSlots == 2U) {
                        /* 2-slot mode & reader still copying the other slot: hold activeSlot -> ZERO tearing! */
                        cand = g_Ctx.activeSlot;
                    }
                }
                g_Ctx.nextSlot = (int32_t)cand;
                KeReleaseSpinLock(&g_Ctx.ringLock, irql);

                Wr32(vfe, VFEL_BUS_WM_IMAGE_ADDR(0), (uint32_t)(g_Ctx.ringPa[cand] >> 8));
                Wr32(csid, CSID_RUP_AUP_CMD, CSID_RUP_AUP_RDI0);

                /* Apply queued exposure/gain/VCM updates right after SOF (full frame time available) */
                if (g_Ctx.pendingMask != 0U) ApplyPendingControlsOnWorker();
            }
        } else {
            SleepUs(1000U); /* 1 ms poll (guaranteed 1ms by ExSetTimerResolution) */
            if (++idleTicksNoIrq >= 600U) {
                /* >600ms with neither SOF nor BUF_DONE -> recover sensor + pipeline */
                idleTicksNoIrq = 0;
                consecRecoveries++;
                RecoverPipelineOnWorker(TRUE);
                sofSinceLastDone = 0;
            }
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ============================================================================
 * PM8550 SPMI MVFlash 4CH (SID=1, Periph=0xEE00) Safe Probe & Control
 * Verified against mainline Linux spmi-pmic-arb.c (v7) & leds-qcom-flash.c.
 * ========================================================================== */
static BOOLEAN SpmiFindApidV7(uint16_t ppid, uint32_t *outVer, uint32_t *outApid, uint32_t *outWriteEe) {
    volatile uint8_t *core = MapIo(PA_SPMI_CORE, SZ_SPMI_CORE);
    volatile uint8_t *cnfg = MapIo(PA_SPMI_CNFG, SZ_SPMI_CNFG);
    BOOLEAN found = FALSE;
    if (core && cnfg) {
        uint32_t ver = Rd32(core, 0x0000U);
        if (outVer) *outVer = ver;
        uint32_t cnt0 = Rd32(core, 0x0004U) & 0x7FFU;
        uint32_t cnt1 = Rd32(core, 0x0008U) & 0x7FFU;
        uint32_t total = cnt0 + cnt1;
        if (total > 1024U) total = 1024U;
        for (uint32_t a = 0; a < total; a++) {
            uint32_t ent = Rd32(core, 0x2000U + 4U * a);
            uint16_t ep = (uint16_t)((ent >> 8) & 0xFFFU);
            if (ep == ppid) {
                if (outApid) *outApid = a;
                /* Ownership table is indexed from 0 per bus instance */
                uint32_t localIdx = (a < cnt0) ? a : (a - cnt0);
                if (outWriteEe) *outWriteEe = Rd32(cnfg, 4U * localIdx) & 0x7U;
                found = TRUE;
                break;
            }
        }
    }
    UnmapIo(&cnfg, SZ_SPMI_CNFG);
    UnmapIo(&core, SZ_SPMI_CORE);
    return found;
}

static BOOLEAN SpmiObsRead8(volatile uint8_t *obs, uint32_t apid, uint8_t regOff, uint8_t *outVal, uint32_t *outSt) {
    uint32_t off = 0x20U * apid;
    uint32_t cmd = (1U << 27) | ((uint32_t)regOff << 4); /* PMIC_ARB_OP_EXT_READL, bc=0 (1 byte) */
    Wr32(obs, off + 0x00U, cmd);
    for (uint32_t t = 0; t < 2000U; t++) {
        uint32_t st = Rd32(obs, off + 0x08U);
        if (st & 1U) {
            if (outSt) *outSt = st;
            if ((st & 0xEU) != 0U) return FALSE;
            *outVal = (uint8_t)(Rd32(obs, off + 0x18U) & 0xFFU);
            return TRUE;
        }
        KeStallExecutionProcessor(2U);
    }
    if (outSt) *outSt = 0xDEAD0001U;
    return FALSE;
}

static BOOLEAN SpmiChnlWrite8(volatile uint8_t *chnlPage, uint8_t regOff, uint8_t val, uint32_t *outSt) {
    Wr32(chnlPage, 0x10U, (uint32_t)val); /* PMIC_ARB_WDATA0 */
    uint32_t cmd = (0U << 27) | ((uint32_t)regOff << 4); /* PMIC_ARB_OP_EXT_WRITEL, bc=0 (1 byte) */
    Wr32(chnlPage, 0x00U, cmd);
    for (uint32_t t = 0; t < 2000U; t++) {
        uint32_t st = Rd32(chnlPage, 0x08U);
        if (st & 1U) {
            if (outSt) *outSt = st;
            return ((st & 0xEU) == 0U);
        }
        KeStallExecutionProcessor(2U);
    }
    if (outSt) *outSt = 0xDEAD0002U;
    return FALSE;
}

static void DoFlashCtrlLocked(const K60HAL_FLASH_REQ *req, K60HAL_FLASH_OUT *out) {
    RtlZeroMemory(out, sizeof(*out));
    uint32_t ver = 0, apid = 0xFFFFFFFFU, wee = 0xFFU;
    if (!SpmiFindApidV7(PM8550_FLASH_PPID, &ver, &apid, &wee)) {
        out->spmi_version = ver;
        out->apid = 0xFFFFFFFFU;
        return;
    }
    out->spmi_version = ver;
    out->apid = apid;
    out->write_ee = wee;
    if (apid >= 1024U) return;

    volatile uint8_t *obs = MapIo(PA_SPMI_OBSRVR, SZ_SPMI_OBSRVR_EE0);
    if (!obs) return;

    uint32_t st = 0;
    BOOLEAN rdOk = SpmiObsRead8(obs, apid, 0x00U, &out->rev, &st) &&
                   SpmiObsRead8(obs, apid, 0x04U, &out->type, &st) &&
                   SpmiObsRead8(obs, apid, 0x05U, &out->subtype, &st) &&
                   SpmiObsRead8(obs, apid, 0x06U, &out->status1, &st) &&
                   SpmiObsRead8(obs, apid, 0x07U, &out->status2, &st) &&
                   SpmiObsRead8(obs, apid, 0x46U, &out->module_en, &st) &&
                   SpmiObsRead8(obs, apid, 0x4EU, &out->chan_en, &st) &&
                   SpmiObsRead8(obs, apid, 0x42U, &out->itarget0, &st);
    out->last_status = st;

    if (!rdOk || out->type != 0x18U || out->subtype != 0x07U) {
        UnmapIo(&obs, SZ_SPMI_OBSRVR_EE0);
        return;
    }

    if (req->mode == K60HAL_FLASH_PROBE) {
        out->ok = 1U;
        UnmapIo(&obs, SZ_SPMI_OBSRVR_EE0);
        return;
    }

    /* Only write if APPS EE=0 owns this SPMI APID! */
    if (wee != 0U) {
        out->last_status = 0xE0EE0000U | wee;
        UnmapIo(&obs, SZ_SPMI_OBSRVR_EE0);
        return;
    }

    volatile uint8_t *chnl = MapIo(PA_SPMI_CHNLS + (uint64_t)apid * 0x1000ULL, 0x1000U);
    if (!chnl) {
        UnmapIo(&obs, SZ_SPMI_OBSRVR_EE0);
        return;
    }

    BOOLEAN wrOk = TRUE;
    if (req->mode == K60HAL_FLASH_OFF) {
        wrOk = SpmiChnlWrite8(chnl, 0x4EU, 0x00U, &st) && /* CHAN_EN = 0 */
               SpmiChnlWrite8(chnl, 0x46U, 0x00U, &st);   /* MODULE_EN = 0 */
        g_Ctx.flashActive = FALSE;
    } else if (req->mode == K60HAL_FLASH_TORCH) {
        uint32_t ma = req->current_ma ? req->current_ma : 150U;
        if (ma < 10U) ma = 10U;
        if (ma > 300U) ma = 300U; /* Safe thermal cap for continuous torch */
        uint8_t itarg = (uint8_t)((ma > 5U) ? (ma / 5U - 1U) : 0U);
        if (itarg > 0x7FU) itarg = 0x7FU;
        uint8_t ires = 0;
        (void)SpmiObsRead8(obs, apid, 0x49U, &ires, &st);
        ires |= 0x01U; /* ch0 = 5 mA step (TORCH) */
        wrOk = SpmiChnlWrite8(chnl, 0x4EU, 0x00U, &st) && /* Disable ch first */
               SpmiChnlWrite8(chnl, 0x42U, itarg, &st) && /* ITARGET[0] */
               SpmiChnlWrite8(chnl, 0x49U, ires,  &st) && /* IRESOLUTION ch0=5mA */
               SpmiChnlWrite8(chnl, 0x3EU, 0x00U, &st) && /* CHAN_TIMER[0] disabled for continuous torch */
               SpmiChnlWrite8(chnl, 0x4AU, 0x01U, &st) && /* SW_STROBE, LEVEL, ACTIVE_HIGH */
               SpmiChnlWrite8(chnl, 0x46U, 0x80U, &st) && /* MODULE_EN = 1 */
               SpmiChnlWrite8(chnl, 0x4EU, 0x01U, &st);   /* CHAN_EN ch0 = 1 */
        if (wrOk) g_Ctx.flashActive = TRUE;
    } else if (req->mode == K60HAL_FLASH_STROBE) {
        uint32_t ma = req->current_ma ? req->current_ma : 600U;
        if (ma < 25U) ma = 25U;
        if (ma > 1000U) ma = 1000U; /* Safe flash current cap */
        uint32_t tms = req->timeout_ms ? req->timeout_ms : 400U;
        if (tms < 50U) tms = 50U;
        if (tms > 1000U) tms = 1000U; /* Mandatory HW safety timer <= 1000 ms */
        uint8_t itarg = (uint8_t)(((ma * 1000U) > 12500U) ? ((ma * 1000U) / 12500U - 1U) : 0U);
        if (itarg > 0x7FU) itarg = 0x7FU;
        uint8_t tval = (uint8_t)(0x80U | ((tms / 10U) & 0x7FU));
        uint8_t ires = 0;
        (void)SpmiObsRead8(obs, apid, 0x49U, &ires, &st);
        ires &= ~0x01U; /* ch0 = 12.5 mA step (FLASH) */
        wrOk = SpmiChnlWrite8(chnl, 0x4EU, 0x00U, &st) &&
               SpmiChnlWrite8(chnl, 0x42U, itarg, &st) &&
               SpmiChnlWrite8(chnl, 0x49U, ires,  &st) &&
               SpmiChnlWrite8(chnl, 0x3EU, tval,  &st) && /* HW safety timer enabled! */
               SpmiChnlWrite8(chnl, 0x4AU, 0x01U, &st) &&
               SpmiChnlWrite8(chnl, 0x46U, 0x80U, &st) &&
               SpmiChnlWrite8(chnl, 0x4EU, 0x01U, &st);
        if (wrOk) g_Ctx.flashActive = TRUE;
    }

    out->last_status = st;
    (void)SpmiObsRead8(obs, apid, 0x46U, &out->module_en, &st);
    (void)SpmiObsRead8(obs, apid, 0x4EU, &out->chan_en, &st);
    (void)SpmiObsRead8(obs, apid, 0x42U, &out->itarget0, &st);
    out->ok = wrOk ? 1U : 0U;

    UnmapIo(&chnl, 0x1000U);
    UnmapIo(&obs, SZ_SPMI_OBSRVR_EE0);
}

/* ============================================================================
 * Stop Stream & Safe Hardware Power-Down (caller holds halMutex)
 * ========================================================================== */
static void HalStopStreamLocked(void) {
    /* Always ensure PM8550 flash/torch LED is safely turned off on stop/close/unload */
    if (g_Ctx.flashActive) {
        K60HAL_FLASH_REQ offReq = { K60HAL_FLASH_OFF, 0, 0, 0 };
        K60HAL_FLASH_OUT offOut;
        DoFlashCtrlLocked(&offReq, &offOut);
    }
    /* Signal stop first so any blocked WAIT_FRAME returns immediately */
    KeSetEvent(&g_Ctx.stopEvent, IO_NO_INCREMENT, FALSE);
    InterlockedExchange(&g_Ctx.workerStop, 1);

    if (g_Ctx.workerThread) {
        KeWaitForSingleObject(g_Ctx.workerThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_Ctx.workerThread);
        g_Ctx.workerThread = NULL;
    }

    /* CRITICAL: Wait for all in-flight IOCTL_K60HAL_WAIT_FRAME copies to exit BEFORE freeing ringBufs! */
    KeWaitForSingleObject(&g_Ctx.waitersZeroEvent, Executive, KernelMode, FALSE, NULL);

    if (g_Ctx.timerResRaised) {
        ExSetTimerResolution(10000U, FALSE);
        g_Ctx.timerResRaised = FALSE;
    }

    if (g_Ctx.streaming) {
        /* 1. Sensor Stream OFF & VCM sleep */
        if (g_Ctx.cci) {
            uint32_t st = 0;
            if (g_Ctx.sensorId == K60CAM_SENSOR_IMX800) {
                uint8_t off[3] = { 0x01U, 0x00U, 0x00U };
                (void)CciWriteBytes(g_Ctx.cci, 0U, 0x10U, off, 3U, &st);
                if (g_Ctx.vcmActive) Dw9825Sleep(g_Ctx.cci);
            } else if (g_Ctx.sensorId == K60CAM_SENSOR_OV16A1Q) {
                uint8_t off[3] = { 0x01U, 0x00U, 0x00U };
                (void)CciWriteBytes(g_Ctx.cci, 0U, 0x10U, off, 3U, &st);
            } else if (g_Ctx.sensorId == K60CAM_SENSOR_OV08D10) {
                static const CAM_REG_ENTRY ov08_off[] = {
                    { 0x00FDU, 0x00U, 0U }, { 0x00A0U, 0x00U, 0U },
                    { 0x00C2U, 0x32U, 0U }, { 0x0021U, 0x0FU, 0U },
                };
                (void)CciWriteRegTable(g_Ctx.cci, 1U, 0x36U, FALSE, ov08_off, 4U);
            } else if (g_Ctx.sensorId == K60CAM_SENSOR_OV02B10) {
                static const CAM_REG_ENTRY ov02_off[] = {
                    { 0x00FDU, 0x03U, 0U }, { 0x00C2U, 0x00U, 0U },
                };
                (void)CciWriteRegTable(g_Ctx.cci, 0U, 0x3CU, FALSE, ov02_off, 2U);
            }
            SleepMs(5U);
        }

        /* 2. Stop CSID -> VFE -> CSIPHY */
        if (g_Ctx.csid) {
            Wr32(g_Ctx.csid, CSID_RDI_CTRL(0), 0U);
            Wr32(g_Ctx.csid, CSID_RDI_CFG0(0), Rd32(g_Ctx.csid, CSID_RDI_CFG0(0)) & ~(1U << 31));
            Wr32(g_Ctx.csid, CSID_CSI2_RDIN_IRQ_MASK(0), 0U);
            Wr32(g_Ctx.csid, CSID_BUF_DONE_IRQ_MASK, 0U);
            Wr32(g_Ctx.csid, CSID_TOP_IRQ_MASK, 0U);
        }
        if (g_Ctx.vfe) Wr32(g_Ctx.vfe, VFEL_BUS_WM_CFG(0), 0U);
        if (g_Ctx.phy) {
            Wr32(g_Ctx.phy, CSIPHY_CMN_CTRL(5), 0U);
            Wr32(g_Ctx.phy, CSIPHY_CMN_CTRL(6), 0U);
        }

        /* 3. Power down sensor-specific rails & RESET/MCLK (NEVER disable shared RPMh rails!) */
        if (g_Ctx.sensorId == K60CAM_SENSOR_IMX800) {
            if (g_Ctx.tlmm) GpioWriteSafe(g_Ctx.tlmm, 118U, FALSE);
            if (g_Ctx.vcmActive && g_Ctx.se2) (void)Wl2866dMaskEn(g_Ctx.se2, (1U << 3), 0U);
            if (g_Ctx.se3) (void)Wl2866dMaskEn(g_Ctx.se3, (1U << 0), 0U);
            if (g_Ctx.tlmm) {
                GpioWriteSafe(g_Ctx.tlmm, 73U, FALSE);
                GpioWriteSafe(g_Ctx.tlmm, 66U, FALSE);
                GpioWriteSafe(g_Ctx.tlmm, 57U, FALSE);
            }
            if (g_Ctx.camcc) Wr32(g_Ctx.camcc, CAMCC_MCLK2_CBCR, Rd32(g_Ctx.camcc, CAMCC_MCLK2_CBCR) & ~1U);
        } else if (g_Ctx.sensorId == K60CAM_SENSOR_OV16A1Q) {
            if (g_Ctx.tlmm) GpioWriteSafe(g_Ctx.tlmm, 120U, FALSE);
            if (g_Ctx.camcc) Wr32(g_Ctx.camcc, CAMCC_MCLK0_CBCR, Rd32(g_Ctx.camcc, CAMCC_MCLK0_CBCR) & ~1U);
            if (g_Ctx.se2) (void)Wl2866dMaskEn(g_Ctx.se2, (1U << 0) | (1U << 2), 0U);
            if (g_Ctx.se3) (void)Wl2866dMaskEn(g_Ctx.se3, (1U << 0), 0U);
        } else if (g_Ctx.sensorId == K60CAM_SENSOR_OV08D10) {
            if (g_Ctx.tlmm) GpioWriteSafe(g_Ctx.tlmm, 117U, FALSE);
            if (g_Ctx.camcc) Wr32(g_Ctx.camcc, CAMCC_MCLK1_CBCR, Rd32(g_Ctx.camcc, CAMCC_MCLK1_CBCR) & ~1U);
            if (g_Ctx.se2) (void)Wl2866dMaskEn(g_Ctx.se2, (1U << 1), 0U);
            if (g_Ctx.se3) (void)Wl2866dMaskEn(g_Ctx.se3, (1U << 0) | (1U << 2), 0U);
        } else if (g_Ctx.sensorId == K60CAM_SENSOR_OV02B10) {
            if (g_Ctx.tlmm) GpioWriteSafe(g_Ctx.tlmm, 119U, FALSE);
            if (g_Ctx.camcc) Wr32(g_Ctx.camcc, CAMCC_MCLK3_CBCR, Rd32(g_Ctx.camcc, CAMCC_MCLK3_CBCR) & ~1U);
            if (g_Ctx.se3) (void)Wl2866dMaskEn(g_Ctx.se3, (1U << 1) | (1U << 3), 0U);
        }
    }

    UnmapIo(&g_Ctx.vfe,   SZ_VFE_LITE0);
    UnmapIo(&g_Ctx.csid,  SZ_CSID_LITE0);
    UnmapIo(&g_Ctx.phy,   SZ_CSIPHY);
    UnmapIo(&g_Ctx.cci,   SZ_CCI);
    UnmapIo(&g_Ctx.se3,   SZ_GENI_SE);
    UnmapIo(&g_Ctx.se2,   SZ_GENI_SE);
    UnmapIo(&g_Ctx.tlmm,  SZ_TLMM);
    UnmapIo(&g_Ctx.camcc, SZ_CAMCC);
    UnmapIo(&g_Ctx.gcc,   SZ_GCC);

    /* Keep persistent contiguous <4GB DMA ring buffers across Stop/Start to prevent fragmentation err=1450!
     * Ring buffers are freed cleanly in DriverUnload(). */
    g_Ctx.streaming = FALSE;
    g_Ctx.vcmActive = FALSE;
    g_Ctx.ownerFile = NULL;
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL, "[K60CamHal] stream stopped & powered down\n");
}

/* ============================================================================
 * Start Stream for Any of the 4 Sensors (caller holds halMutex)
 * ========================================================================== */
static NTSTATUS HalStartStreamLocked(const K60HAL_START_REQ *req, PFILE_OBJECT ownerFile) {
    if (req->sensor_id >= K60CAM_SENSOR_COUNT) return STATUS_INVALID_PARAMETER;

    /* Cleanly stop any previous active stream */
    if (g_Ctx.streaming) HalStopStreamLocked();

    const BOOLEAN alt = (req->flags & K60HAL_START_ALT_MODE) != 0U;
    uint32_t W = 0, H = 0, csiphyId = 0, laneCnt = 0, laneAssign = 0;
    uint64_t paCci = 0, paPhy = 0;
    uint8_t settle = (uint8_t)req->settle_cnt;
    BOOLEAN isCphy = FALSE;

    if (req->sensor_id == K60CAM_SENSOR_IMX800) {
        W = alt ? 1920U : 4096U; H = alt ? 1080U : 3072U;
        csiphyId = 5U; paPhy = PA_CSIPHY5; paCci = PA_CCI0;
        isCphy = TRUE; laneCnt = 3U; laneAssign = 0x0210U;
        if (!settle) settle = 0x20U;
        g_Ctx.curExp = alt ? 1200U : 7436U; g_Ctx.curGain = 366U; g_Ctx.curFocus = 512U;
    } else if (req->sensor_id == K60CAM_SENSOR_OV16A1Q) {
        W = 2304U; H = 1728U;
        csiphyId = 4U; paPhy = PA_CSIPHY4; paCci = PA_CCI2;
        isCphy = FALSE; laneCnt = 4U; laneAssign = 0x3210U;
        if (!settle) settle = 0x1DU;
        g_Ctx.curExp = 1800U; g_Ctx.curGain = 256U; g_Ctx.curFocus = 0U;
    } else if (req->sensor_id == K60CAM_SENSOR_OV08D10) {
        W = alt ? 2560U : 3264U; H = alt ? 1920U : 2448U;
        csiphyId = 2U; paPhy = PA_CSIPHY2; paCci = PA_CCI0;
        isCphy = FALSE; laneCnt = 2U; laneAssign = 0x0010U;
        if (!settle) settle = 0x1DU;
        g_Ctx.curExp = 2400U; g_Ctx.curGain = 768U; g_Ctx.curFocus = 0U;
    } else {
        W = 1600U; H = 1200U;
        csiphyId = 3U; paPhy = PA_CSIPHY3; paCci = PA_CCI1;
        isCphy = FALSE; laneCnt = 1U; laneAssign = 0x0000U;
        if (!settle) settle = 0x1FU;
        g_Ctx.curExp = 800U; g_Ctx.curGain = 512U; g_Ctx.curFocus = 0U;
    }

    uint32_t stride = (W * 5U) / 4U;
    uint32_t frameBytes = stride * H;

    g_Ctx.sensorId    = req->sensor_id;
    g_Ctx.startFlags  = req->flags;
    g_Ctx.width       = W;
    g_Ctx.height      = H;
    g_Ctx.stride      = stride;
    g_Ctx.frameBytes  = frameBytes;
    g_Ctx.bayerOrder  = K60CAM_BAYER_BGGR;
    g_Ctx.blackLevel  = 64U;
    g_Ctx.activeSlot  = 0U;
    g_Ctx.nextSlot    = -1;
    g_Ctx.latestSlot  = -1;
    g_Ctx.readingSlot = -1;
    g_Ctx.frameSeq    = 0U;
    g_Ctx.sofCount    = 0U;
    g_Ctx.dropCount   = 0U;
    g_Ctx.pendingMask = 0U;
    g_Ctx.cciErrCount = 0U;
    g_Ctx.lastRxIrq   = 0U;
    g_Ctx.lastRdiIrq  = 0U;
    g_Ctx.lastError   = 0U;
    g_Ctx.vcmActive   = FALSE;
    g_Ctx.isCphy      = isCphy;
    g_Ctx.csiphyId    = csiphyId;
    g_Ctx.laneCnt     = laneCnt;
    g_Ctx.laneAssign  = laneAssign;

    if (!AllocRingBuffers(frameBytes)) {
        g_Ctx.lastError = 0xE001U;
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    g_Ctx.gcc   = MapIo(PA_GCC, SZ_GCC);
    g_Ctx.camcc = MapIo(PA_CAMCC, SZ_CAMCC);
    g_Ctx.tlmm  = MapIo(PA_TLMM, SZ_TLMM);
    g_Ctx.se2   = MapIo(PA_I2C_HUB_SE2, SZ_GENI_SE);
    g_Ctx.se3   = MapIo(PA_I2C_HUB_SE3, SZ_GENI_SE);
    g_Ctx.cci   = MapIo(paCci, SZ_CCI);
    g_Ctx.phy   = MapIo(paPhy, SZ_CSIPHY);
    g_Ctx.csid  = MapIo(PA_CSID_LITE0, SZ_CSID_LITE0);
    g_Ctx.vfe   = MapIo(PA_VFE_LITE0, SZ_VFE_LITE0);
    if (!g_Ctx.gcc || !g_Ctx.camcc || !g_Ctx.tlmm || !g_Ctx.se2 || !g_Ctx.se3 ||
        !g_Ctx.cci || !g_Ctx.phy || !g_Ctx.csid || !g_Ctx.vfe) {
        g_Ctx.lastError = 0xE002U;
        HalStopStreamLocked();
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    if (!GeniHubInit(g_Ctx.gcc, g_Ctx.tlmm, g_Ctx.se3, 3U) ||
        !GeniHubInit(g_Ctx.gcc, g_Ctx.tlmm, g_Ctx.se2, 2U) ||
        !CamccBringupCamss(g_Ctx.gcc, g_Ctx.camcc, (int)csiphyId)) {
        g_Ctx.lastError = 0xE003U;
        HalStopStreamLocked();
        return STATUS_DEVICE_HARDWARE_ERROR;
    }

    /* Mark streaming TRUE so HalStopStreamLocked powers down cleanly on any mid-init error */
    g_Ctx.streaming = TRUE;
    g_Ctx.ownerFile = ownerFile;

    /* Per-sensor power-up, MCLK/RESET/CCI config, and factory init table */
    uint32_t st = 0;
    if (req->sensor_id == K60CAM_SENSOR_IMX800) {
        VoteImx800Ldob16();
        (void)CamccSetRcgXo(g_Ctx.camcc, CAMCC_CCI0_RCG);
        (void)CamccSetRcgXo(g_Ctx.camcc, CAMCC_MCLK2_RCG);
        if (!CamccEnableCbcr(g_Ctx.camcc, CAMCC_CCI0_CBCR) || !CamccEnableCbcr(g_Ctx.camcc, CAMCC_MCLK2_CBCR)) {
            g_Ctx.lastError = 0xE010U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
        }
        GpioWriteSafe(g_Ctx.tlmm, 118U, FALSE); GpioCfgSafe(g_Ctx.tlmm, 118U, 0U, 0U, 0U, TRUE);
        GpioWriteSafe(g_Ctx.tlmm, 57U,  FALSE); GpioCfgSafe(g_Ctx.tlmm, 57U,  0U, 0U, 0U, TRUE);
        GpioWriteSafe(g_Ctx.tlmm, 66U,  FALSE); GpioCfgSafe(g_Ctx.tlmm, 66U,  0U, 0U, 0U, TRUE);
        GpioWriteSafe(g_Ctx.tlmm, 73U,  FALSE); GpioCfgSafe(g_Ctx.tlmm, 73U,  0U, 0U, 0U, TRUE);
        GpioCfgSafe(g_Ctx.tlmm, 102U, 1U, 0U, 0U, FALSE);
        GpioCfgSafe(g_Ctx.tlmm, 110U, 1U, 0U, 3U, FALSE);
        GpioCfgSafe(g_Ctx.tlmm, 111U, 1U, 0U, 3U, FALSE);
        GpioCfgSafe(g_Ctx.tlmm, 126U, 0U, 0U, 0U, TRUE); GpioWriteSafe(g_Ctx.tlmm, 126U, TRUE);
        GpioCfgSafe(g_Ctx.tlmm, 91U,  0U, 0U, 0U, TRUE); GpioWriteSafe(g_Ctx.tlmm, 91U,  TRUE);
        SleepMs(2U);

        GpioWriteSafe(g_Ctx.tlmm, 57U, TRUE); SleepMs(5U);
        GpioWriteSafe(g_Ctx.tlmm, 66U, TRUE);
        GpioWriteSafe(g_Ctx.tlmm, 73U, TRUE);
        if (GeniI2cWriteReg8(g_Ctx.se3, WL2866D_ADDR7, WL2866D_REG_DVDD1, WL2866D_DVDD_1P8V) ||
            Wl2866dMaskEn(g_Ctx.se3, (1U << 0), (1U << 0))) {
            g_Ctx.lastError = 0xE011U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
        }
        /* Power DW9825A VCM (cam_vaf = wl2866d avdd2 = 2.8V) unless NO_VCM */
        if (!(req->flags & K60HAL_START_NO_VCM)) {
            if (!GeniI2cWriteReg8(g_Ctx.se2, WL2866D_ADDR7, WL2866D_REG_AVDD2, WL2866D_AVDD_2P8V) &&
                !Wl2866dMaskEn(g_Ctx.se2, (1U << 3), (1U << 3))) {
                g_Ctx.vcmActive = TRUE;
            }
        }
        SleepMs(2U);
        GpioWriteSafe(g_Ctx.tlmm, 118U, TRUE);
        SleepMs(20U);

        if (!CciInitMaster(g_Ctx.cci, 0U)) { g_Ctx.lastError = 0xE012U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR; }
        if (g_Ctx.vcmActive) {
            if (!Dw9825Init(g_Ctx.cci, &st)) g_Ctx.vcmActive = FALSE;
        }
        if (!CciWriteRegTable(g_Ctx.cci, 0U, 0x10U, TRUE, IMX800_INIT_REGS,
                              (uint32_t)(sizeof(IMX800_INIT_REGS) / sizeof(IMX800_INIT_REGS[0])))) {
            g_Ctx.lastError = 0xE013U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
        }
        if (alt) {
            if (!CciWriteRegTable(g_Ctx.cci, 0U, 0x10U, TRUE, IMX800_MODE4_1920x1080_REGS,
                                  (uint32_t)(sizeof(IMX800_MODE4_1920x1080_REGS) / sizeof(IMX800_MODE4_1920x1080_REGS[0])))) {
                g_Ctx.lastError = 0xE014U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
            }
        } else {
            if (!CciWriteRegTable(g_Ctx.cci, 0U, 0x10U, TRUE, IMX800_MODE1_4096x3072_REGS,
                                  (uint32_t)(sizeof(IMX800_MODE1_4096x3072_REGS) / sizeof(IMX800_MODE1_4096x3072_REGS[0])))) {
                g_Ctx.lastError = 0xE014U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
            }
        }
        if (req->flags & K60HAL_START_TEST_PATTERN) {
            static const CAM_REG_ENTRY tp[] = { { 0x0600U, 0x00U, 0U }, { 0x0601U, 0x02U, 0U } };
            (void)CciWriteRegTable(g_Ctx.cci, 0U, 0x10U, TRUE, tp, 2U);
        }
    } else if (req->sensor_id == K60CAM_SENSOR_OV16A1Q) {
        (void)CamccSetRcgXo(g_Ctx.camcc, CAMCC_CCI2_RCG);
        (void)CamccSetRcgXo(g_Ctx.camcc, CAMCC_MCLK0_RCG);
        if (!CamccEnableCbcr(g_Ctx.camcc, CAMCC_CCI2_CBCR) || !CamccEnableCbcr(g_Ctx.camcc, CAMCC_MCLK0_CBCR)) {
            g_Ctx.lastError = 0xE020U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
        }
        GpioWriteSafe(g_Ctx.tlmm, 120U, FALSE); GpioCfgSafe(g_Ctx.tlmm, 120U, 0U, 0U, 0U, TRUE);
        GpioCfgSafe(g_Ctx.tlmm, 100U, 1U, 0U, 0U, FALSE);
        GpioCfgSafe(g_Ctx.tlmm, 74U,  1U, 0U, 3U, FALSE);
        GpioCfgSafe(g_Ctx.tlmm, 75U,  1U, 0U, 3U, FALSE);
        GpioCfgSafe(g_Ctx.tlmm, 126U, 0U, 0U, 0U, TRUE); GpioWriteSafe(g_Ctx.tlmm, 126U, TRUE);
        GpioCfgSafe(g_Ctx.tlmm, 91U,  0U, 0U, 0U, TRUE); GpioWriteSafe(g_Ctx.tlmm, 91U,  TRUE);
        SleepMs(2U);
        if (GeniI2cWriteReg8(g_Ctx.se3, WL2866D_ADDR7, WL2866D_REG_DVDD1, WL2866D_DVDD_1P8V) ||
            Wl2866dMaskEn(g_Ctx.se3, (1U << 0), (1U << 0)) ||
            GeniI2cWriteReg8(g_Ctx.se2, WL2866D_ADDR7, WL2866D_REG_AVDD1, WL2866D_AVDD_2P8V) ||
            GeniI2cWriteReg8(g_Ctx.se2, WL2866D_ADDR7, WL2866D_REG_DVDD1, WL2866D_DVDD_1P2V) ||
            Wl2866dMaskEn(g_Ctx.se2, (1U << 0) | (1U << 2), (1U << 0) | (1U << 2))) {
            g_Ctx.lastError = 0xE021U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
        }
        SleepMs(5U);
        GpioWriteSafe(g_Ctx.tlmm, 120U, TRUE);
        SleepMs(10U);
        if (!CciInitMaster(g_Ctx.cci, 0U) ||
            !CciWriteRegTable(g_Ctx.cci, 0U, 0x10U, TRUE, OV16A1Q_INIT_REGS,
                              (uint32_t)(sizeof(OV16A1Q_INIT_REGS) / sizeof(OV16A1Q_INIT_REGS[0]))) ||
            !CciWriteRegTable(g_Ctx.cci, 0U, 0x10U, TRUE, OV16A1Q_MODE1_2304x1728_REGS,
                              (uint32_t)(sizeof(OV16A1Q_MODE1_2304x1728_REGS) / sizeof(OV16A1Q_MODE1_2304x1728_REGS[0])))) {
            g_Ctx.lastError = 0xE022U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
        }
        if (req->flags & K60HAL_START_TEST_PATTERN) {
            static const CAM_REG_ENTRY tp[] = { { 0x5081U, 0x80U, 0U } };
            (void)CciWriteRegTable(g_Ctx.cci, 0U, 0x10U, TRUE, tp, 1U);
        }
    } else if (req->sensor_id == K60CAM_SENSOR_OV08D10) {
        (void)CamccSetRcgXo(g_Ctx.camcc, CAMCC_CCI0_RCG);
        (void)CamccSetRcgXo(g_Ctx.camcc, CAMCC_MCLK1_RCG);
        if (!CamccEnableCbcr(g_Ctx.camcc, CAMCC_CCI0_CBCR) || !CamccEnableCbcr(g_Ctx.camcc, CAMCC_MCLK1_CBCR)) {
            g_Ctx.lastError = 0xE030U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
        }
        GpioWriteSafe(g_Ctx.tlmm, 117U, FALSE); GpioCfgSafe(g_Ctx.tlmm, 117U, 0U, 0U, 0U, TRUE);
        GpioCfgSafe(g_Ctx.tlmm, 101U, 1U, 0U, 0U, FALSE);
        GpioCfgSafe(g_Ctx.tlmm, 112U, 1U, 0U, 3U, FALSE);
        GpioCfgSafe(g_Ctx.tlmm, 113U, 1U, 0U, 3U, FALSE);
        GpioCfgSafe(g_Ctx.tlmm, 126U, 0U, 0U, 0U, TRUE); GpioWriteSafe(g_Ctx.tlmm, 126U, TRUE);
        GpioCfgSafe(g_Ctx.tlmm, 91U,  0U, 0U, 0U, TRUE); GpioWriteSafe(g_Ctx.tlmm, 91U,  TRUE);
        SleepMs(2U);
        if (GeniI2cWriteReg8(g_Ctx.se3, WL2866D_ADDR7, WL2866D_REG_DVDD1, WL2866D_DVDD_1P8V) ||
            GeniI2cWriteReg8(g_Ctx.se3, WL2866D_ADDR7, WL2866D_REG_AVDD1, WL2866D_AVDD_2P8V) ||
            Wl2866dMaskEn(g_Ctx.se3, (1U << 0) | (1U << 2), (1U << 0) | (1U << 2)) ||
            GeniI2cWriteReg8(g_Ctx.se2, WL2866D_ADDR7, WL2866D_REG_DVDD2, WL2866D_DVDD_1P2V) ||
            Wl2866dMaskEn(g_Ctx.se2, (1U << 1), (1U << 1))) {
            g_Ctx.lastError = 0xE031U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
        }
        SleepMs(5U);
        GpioWriteSafe(g_Ctx.tlmm, 117U, TRUE);
        SleepMs(10U);
        if (!CciInitMaster(g_Ctx.cci, 1U) ||
            !CciWriteRegTable(g_Ctx.cci, 1U, 0x36U, FALSE, OV08D10_INIT_REGS,
                              (uint32_t)(sizeof(OV08D10_INIT_REGS) / sizeof(OV08D10_INIT_REGS[0])))) {
            g_Ctx.lastError = 0xE032U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
        }
        if (alt) {
            if (!CciWriteRegTable(g_Ctx.cci, 1U, 0x36U, FALSE, OV08D10_MODE2_2560x1920_REGS,
                                  (uint32_t)(sizeof(OV08D10_MODE2_2560x1920_REGS) / sizeof(OV08D10_MODE2_2560x1920_REGS[0])))) {
                g_Ctx.lastError = 0xE033U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
            }
        } else {
            if (!CciWriteRegTable(g_Ctx.cci, 1U, 0x36U, FALSE, OV08D10_MODE0_3264x2448_REGS,
                                  (uint32_t)(sizeof(OV08D10_MODE0_3264x2448_REGS) / sizeof(OV08D10_MODE0_3264x2448_REGS[0])))) {
                g_Ctx.lastError = 0xE033U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
            }
        }
    } else { /* OV02B10 */
        (void)CamccSetRcgXo(g_Ctx.camcc, CAMCC_CCI1_RCG);
        (void)CamccSetRcgXo(g_Ctx.camcc, CAMCC_MCLK3_RCG);
        if (!CamccEnableCbcr(g_Ctx.camcc, CAMCC_CCI1_CBCR) || !CamccEnableCbcr(g_Ctx.camcc, CAMCC_MCLK3_CBCR)) {
            g_Ctx.lastError = 0xE040U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
        }
        GpioWriteSafe(g_Ctx.tlmm, 119U, FALSE); GpioCfgSafe(g_Ctx.tlmm, 119U, 0U, 0U, 0U, TRUE);
        GpioCfgSafe(g_Ctx.tlmm, 103U, 1U, 0U, 0U, FALSE);
        GpioCfgSafe(g_Ctx.tlmm, 114U, 1U, 0U, 3U, FALSE);
        GpioCfgSafe(g_Ctx.tlmm, 115U, 1U, 0U, 3U, FALSE);
        GpioCfgSafe(g_Ctx.tlmm, 126U, 0U, 0U, 0U, TRUE); GpioWriteSafe(g_Ctx.tlmm, 126U, TRUE);
        SleepMs(2U);
        if (GeniI2cWriteReg8(g_Ctx.se3, WL2866D_ADDR7, WL2866D_REG_DVDD2, WL2866D_DVDD_1P8V) ||
            GeniI2cWriteReg8(g_Ctx.se3, WL2866D_ADDR7, WL2866D_REG_AVDD2, WL2866D_AVDD_2P8V) ||
            Wl2866dMaskEn(g_Ctx.se3, (1U << 1) | (1U << 3), (1U << 1) | (1U << 3))) {
            g_Ctx.lastError = 0xE041U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
        }
        SleepMs(5U);
        GpioWriteSafe(g_Ctx.tlmm, 119U, TRUE);
        SleepMs(10U);
        if (!CciInitMaster(g_Ctx.cci, 0U) ||
            !CciWriteRegTable(g_Ctx.cci, 0U, 0x3CU, FALSE, OV02B10_INIT_REGS,
                              (uint32_t)(sizeof(OV02B10_INIT_REGS) / sizeof(OV02B10_INIT_REGS[0])))) {
            g_Ctx.lastError = 0xE042U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
        }
    }

    /* Arm VFE-Lite0 WM0 + CSID-Lite0 + CSIPHY */
    if (!CsidLite0Reset(g_Ctx.csid)) {
        g_Ctx.lastError = 0xE050U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
    }
    VfeLite0StartWm0(g_Ctx.vfe, g_Ctx.ringPa[0], stride, H);
    CsidLite0Start(g_Ctx.csid, isCphy, csiphyId, laneCnt, laneAssign);
    if (isCphy) CsiphyEnableCphy3Trio(g_Ctx.phy, settle);
    else        CsiphyEnableDphy(g_Ctx.phy, laneCnt, settle);
    SleepMs(2U);

    /* Sensor Stream ON */
    BOOLEAN onOk = FALSE;
    if (req->sensor_id == K60CAM_SENSOR_IMX800) {
        static const CAM_REG_ENTRY on[] = { { 0x0101U, 0x03U, 0U }, { 0x0100U, 0x01U, 0U } };
        onOk = CciWriteRegTable(g_Ctx.cci, 0U, 0x10U, TRUE, on, 2U);
    } else if (req->sensor_id == K60CAM_SENSOR_OV16A1Q) {
        uint8_t on[3] = { 0x01U, 0x00U, 0x01U };
        onOk = CciWriteBytes(g_Ctx.cci, 0U, 0x10U, on, 3U, &st);
    } else if (req->sensor_id == K60CAM_SENSOR_OV08D10) {
        static const CAM_REG_ENTRY on[] = {
            { 0x00FDU, 0x00U, 0U }, { 0x00C2U, 0x30U, 0U }, { 0x0021U, 0x0EU, 0U },
            { 0x0021U, 0x00U, 0U }, { 0x00A0U, 0x01U, 0U },
        };
        onOk = CciWriteRegTable(g_Ctx.cci, 1U, 0x36U, FALSE, on, 5U);
    } else {
        static const CAM_REG_ENTRY on[] = { { 0x00FDU, 0x03U, 0U }, { 0x00C2U, 0x01U, 0U } };
        onOk = CciWriteRegTable(g_Ctx.cci, 0U, 0x3CU, FALSE, on, 2U);
    }
    if (!onOk) {
        g_Ctx.lastError = 0xE051U; HalStopStreamLocked(); return STATUS_DEVICE_HARDWARE_ERROR;
    }

    /* Reset events, raise kernel timer resolution to 1ms, and launch dedicated capture worker thread */
    KeClearEvent(&g_Ctx.frameEvent);
    KeClearEvent(&g_Ctx.stopEvent);
    InterlockedExchange(&g_Ctx.workerStop, 0);
    if (!g_Ctx.timerResRaised) {
        ExSetTimerResolution(10000U, TRUE);
        g_Ctx.timerResRaised = TRUE;
    }

    HANDLE thHandle = NULL;
    NTSTATUS thSt = PsCreateSystemThread(&thHandle, THREAD_ALL_ACCESS, NULL, NULL, NULL, CaptureWorkerRoutine, NULL);
    if (!NT_SUCCESS(thSt)) {
        g_Ctx.lastError = 0xE052U; HalStopStreamLocked(); return thSt;
    }
    ObReferenceObjectByHandle(thHandle, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&g_Ctx.workerThread, NULL);
    ZwClose(thHandle);

    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL, "[K60CamHal] started sensor=%u %ux%u vcm=%u\n",
               req->sensor_id, W, H, g_Ctx.vcmActive);
    return STATUS_SUCCESS;
}

/* ============================================================================
 * Standalone DW9825A VCM Probe IOCTL (verifies actuator regs 0x00..0x07)
 * ========================================================================== */
static void DoVcmProbeLocked(uint32_t testPos, K60HAL_VCM_PROBE_OUT *out) {
    RtlZeroMemory(out, sizeof(*out));
    out->test_pos = testPos & 0x3FFU;
    if (g_Ctx.streaming) return; /* Do not interrupt active stream */

    volatile uint8_t *gcc   = MapIo(PA_GCC, SZ_GCC);
    volatile uint8_t *camcc = MapIo(PA_CAMCC, SZ_CAMCC);
    volatile uint8_t *tlmm  = MapIo(PA_TLMM, SZ_TLMM);
    volatile uint8_t *se2   = MapIo(PA_I2C_HUB_SE2, SZ_GENI_SE);
    volatile uint8_t *se3   = MapIo(PA_I2C_HUB_SE3, SZ_GENI_SE);
    volatile uint8_t *cci0  = MapIo(PA_CCI0, SZ_CCI);
    BOOLEAN vioOn = FALSE, vafOn = FALSE;

    if (!gcc || !camcc || !tlmm || !se2 || !se3 || !cci0) goto done;
    if (!GeniHubInit(gcc, tlmm, se3, 3U) || !GeniHubInit(gcc, tlmm, se2, 2U)) goto done;
    if (!CamccBringupCore(gcc, camcc)) goto done;
    (void)CamccSetRcgXo(camcc, CAMCC_CCI0_RCG);
    if (!CamccEnableCbcr(camcc, CAMCC_CCI0_CBCR)) goto done;

    GpioCfgSafe(tlmm, 110U, 1U, 0U, 3U, FALSE);
    GpioCfgSafe(tlmm, 111U, 1U, 0U, 3U, FALSE);
    GpioCfgSafe(tlmm, 126U, 0U, 0U, 0U, TRUE); GpioWriteSafe(tlmm, 126U, TRUE);
    GpioCfgSafe(tlmm, 91U,  0U, 0U, 0U, TRUE); GpioWriteSafe(tlmm, 91U,  TRUE);
    SleepMs(2U);

    if (!GeniI2cWriteReg8(se3, WL2866D_ADDR7, WL2866D_REG_DVDD1, WL2866D_DVDD_1P8V) &&
        !Wl2866dMaskEn(se3, (1U << 0), (1U << 0))) vioOn = TRUE;
    if (!GeniI2cWriteReg8(se2, WL2866D_ADDR7, WL2866D_REG_AVDD2, WL2866D_AVDD_2P8V) &&
        !Wl2866dMaskEn(se2, (1U << 3), (1U << 3))) vafOn = TRUE;
    if (!vioOn || !vafOn) goto done;
    SleepMs(8U);

    if (!CciInitMaster(cci0, 0U)) goto done;

    uint32_t st = 0;
    for (uint8_t r = 0; r < 8U; r++) {
        uint8_t b = 0;
        if (CciWriteBytes(cci0, 0U, DW9825A_ADDR7, &r, 1U, &st) &&
            CciReadBytes(cci0, 0U, DW9825A_ADDR7, &b, 1U, &st)) {
            out->regs_before[r] = b;
            out->vcm_present = 1U;
        }
    }
    out->init_ok  = Dw9825Init(cci0, &st) ? 1U : 0U;
    out->write_ok = Dw9825SetPos(cci0, out->test_pos, &st) ? 1U : 0U;
    SleepMs(5U);
    for (uint8_t r = 0; r < 8U; r++) {
        uint8_t b = 0;
        if (CciWriteBytes(cci0, 0U, DW9825A_ADDR7, &r, 1U, &st) &&
            CciReadBytes(cci0, 0U, DW9825A_ADDR7, &b, 1U, &st)) {
            out->regs_after[r] = b;
            out->read_ok = 1U;
        }
    }
    out->last_cci_st = st;
    Dw9825Sleep(cci0);

done:
    if (vafOn && se2) (void)Wl2866dMaskEn(se2, (1U << 3), 0U);
    if (vioOn && se3) (void)Wl2866dMaskEn(se3, (1U << 0), 0U);
    UnmapIo(&cci0, SZ_CCI);
    UnmapIo(&se3, SZ_GENI_SE);
    UnmapIo(&se2, SZ_GENI_SE);
    UnmapIo(&tlmm, SZ_TLMM);
    UnmapIo(&camcc, SZ_CAMCC);
    UnmapIo(&gcc, SZ_GCC);
}

static void FillCaps(K60HAL_CAPS *caps) {
    RtlZeroMemory(caps, sizeof(*caps));
    caps->version = 0x00010000U;
    caps->sensor_count = K60CAM_SENSOR_COUNT;

    K60HAL_SENSOR_CAP *s0 = &caps->sensors[0];
    s0->sensor_id = K60CAM_SENSOR_IMX800; s0->width = 4096U; s0->height = 3072U;
    s0->stride = 5120U; s0->frame_bytes = 5120U * 3072U;
    s0->bayer_order = K60CAM_BAYER_BGGR; s0->black_level = 64U; s0->fps_num = 30U;
    s0->min_exp_lines = 16U; s0->max_exp_lines = 7436U; s0->default_exp_lines = 7436U;
    s0->min_gain_x256 = 256U; s0->max_gain_x256 = 16384U; s0->default_gain_x256 = 366U;
    s0->has_vcm = 1U; s0->max_focus_pos = 1023U; s0->mount_angle = 90U; s0->is_front = 0U;
    RtlCopyMemory(s0->name, "K60Pro IMX800 Rear", 19);

    K60HAL_SENSOR_CAP *s1 = &caps->sensors[1];
    s1->sensor_id = K60CAM_SENSOR_OV16A1Q; s1->width = 2304U; s1->height = 1728U;
    s1->stride = 2880U; s1->frame_bytes = 2880U * 1728U;
    s1->bayer_order = K60CAM_BAYER_BGGR; s1->black_level = 64U; s1->fps_num = 30U;
    s1->min_exp_lines = 8U; s1->max_exp_lines = 3700U; s1->default_exp_lines = 1800U;
    s1->min_gain_x256 = 256U; s1->max_gain_x256 = 3968U; s1->default_gain_x256 = 256U;
    s1->has_vcm = 0U; s1->max_focus_pos = 0U; s1->mount_angle = 270U; s1->is_front = 1U;
    RtlCopyMemory(s1->name, "K60Pro OV16A1Q Front", 21);

    K60HAL_SENSOR_CAP *s2 = &caps->sensors[2];
    s2->sensor_id = K60CAM_SENSOR_OV08D10; s2->width = 3264U; s2->height = 2448U;
    s2->stride = 4080U; s2->frame_bytes = 4080U * 2448U;
    s2->bayer_order = K60CAM_BAYER_BGGR; s2->black_level = 64U; s2->fps_num = 30U;
    s2->min_exp_lines = 16U; s2->max_exp_lines = 4800U; s2->default_exp_lines = 2400U;
    s2->min_gain_x256 = 256U; s2->max_gain_x256 = 3968U; s2->default_gain_x256 = 768U;
    s2->has_vcm = 0U; s2->max_focus_pos = 0U; s2->mount_angle = 90U; s2->is_front = 0U;
    RtlCopyMemory(s2->name, "K60Pro OV08D10 UW", 18);

    K60HAL_SENSOR_CAP *s3 = &caps->sensors[3];
    s3->sensor_id = K60CAM_SENSOR_OV02B10; s3->width = 1600U; s3->height = 1200U;
    s3->stride = 2000U; s3->frame_bytes = 2000U * 1200U;
    s3->bayer_order = K60CAM_BAYER_BGGR; s3->black_level = 64U; s3->fps_num = 30U;
    s3->min_exp_lines = 8U; s3->max_exp_lines = 1200U; s3->default_exp_lines = 800U;
    s3->min_gain_x256 = 256U; s3->max_gain_x256 = 3968U; s3->default_gain_x256 = 512U;
    s3->has_vcm = 0U; s3->max_focus_pos = 0U; s3->mount_angle = 90U; s3->is_front = 0U;
    RtlCopyMemory(s3->name, "K60Pro OV02B10 Macro", 21);
}

static void FillStatus(K60HAL_STATUS *st) {
    RtlZeroMemory(st, sizeof(*st));
    st->streaming    = g_Ctx.streaming ? 1U : 0U;
    st->sensor_id    = g_Ctx.sensorId;
    st->width        = g_Ctx.width;
    st->height       = g_Ctx.height;
    st->stride       = g_Ctx.stride;
    st->frame_bytes  = g_Ctx.frameBytes;
    st->frame_seq    = g_Ctx.frameSeq;
    st->sof_count    = g_Ctx.sofCount;
    st->drop_count   = g_Ctx.dropCount;
    st->exp_lines    = g_Ctx.curExp;
    st->gain_x256    = g_Ctx.curGain;
    st->focus_pos    = g_Ctx.curFocus;
    st->vcm_ok       = g_Ctx.vcmActive ? 1U : 0U;
    st->cci_err_count= g_Ctx.cciErrCount;
    st->smmu_gfsr    = ReadSmmuGfsr();
    st->last_rx_irq  = g_Ctx.lastRxIrq;
    st->last_rdi_irq = g_Ctx.lastRdiIrq;
    st->last_error   = g_Ctx.lastError;
    st->ring_slots   = g_Ctx.ringSlots;
    st->dma_pa0      = g_Ctx.ringPa[0];
}

/* ============================================================================
 * WDM IRP Dispatchers
 * ========================================================================== */
static NTSTATUS DispatchCreate(PDEVICE_OBJECT DevObj, PIRP Irp) {
    UNREFERENCED_PARAMETER(DevObj);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS DispatchClose(PDEVICE_OBJECT DevObj, PIRP Irp) {
    UNREFERENCED_PARAMETER(DevObj);
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    KeWaitForSingleObject(&g_Ctx.halMutex, Executive, KernelMode, FALSE, NULL);
    if (g_Ctx.streaming && g_Ctx.ownerFile == sp->FileObject) {
        HalStopStreamLocked();
    }
    KeReleaseMutex(&g_Ctx.halMutex, FALSE);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS DispatchIoctl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    UNREFERENCED_PARAMETER(DevObj);
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG code   = sp->Parameters.DeviceIoControl.IoControlCode;
    ULONG inLen  = sp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = sp->Parameters.DeviceIoControl.OutputBufferLength;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG_PTR info = 0;

    switch (code) {
    case IOCTL_K60HAL_GET_CAPS:
        if (outLen < sizeof(K60HAL_CAPS) || !Irp->AssociatedIrp.SystemBuffer) {
            status = STATUS_BUFFER_TOO_SMALL;
        } else {
            FillCaps((K60HAL_CAPS *)Irp->AssociatedIrp.SystemBuffer);
            info = sizeof(K60HAL_CAPS);
        }
        break;

    case IOCTL_K60HAL_GET_STATUS:
        if (outLen < sizeof(K60HAL_STATUS) || !Irp->AssociatedIrp.SystemBuffer) {
            status = STATUS_BUFFER_TOO_SMALL;
        } else {
            FillStatus((K60HAL_STATUS *)Irp->AssociatedIrp.SystemBuffer);
            info = sizeof(K60HAL_STATUS);
        }
        break;

    case IOCTL_K60HAL_START_STREAM:
        if (inLen < sizeof(K60HAL_START_REQ) || !Irp->AssociatedIrp.SystemBuffer) {
            status = STATUS_INVALID_PARAMETER;
        } else {
            K60HAL_START_REQ sreq;
            RtlCopyMemory(&sreq, Irp->AssociatedIrp.SystemBuffer, sizeof(sreq));
            KeWaitForSingleObject(&g_Ctx.halMutex, Executive, KernelMode, FALSE, NULL);
            status = HalStartStreamLocked(&sreq, sp->FileObject);
            if (outLen >= sizeof(K60HAL_STATUS)) {
                FillStatus((K60HAL_STATUS *)Irp->AssociatedIrp.SystemBuffer);
                info = sizeof(K60HAL_STATUS);
            }
            KeReleaseMutex(&g_Ctx.halMutex, FALSE);
        }
        break;

    case IOCTL_K60HAL_STOP_STREAM:
        KeWaitForSingleObject(&g_Ctx.halMutex, Executive, KernelMode, FALSE, NULL);
        HalStopStreamLocked();
        KeReleaseMutex(&g_Ctx.halMutex, FALSE);
        break;

    case IOCTL_K60HAL_SET_CTRL:
        if (inLen < sizeof(K60HAL_CTRL_REQ) || !Irp->AssociatedIrp.SystemBuffer) {
            status = STATUS_INVALID_PARAMETER;
        } else {
            const K60HAL_CTRL_REQ *creq = (const K60HAL_CTRL_REQ *)Irp->AssociatedIrp.SystemBuffer;
            KIRQL irql;
            KeAcquireSpinLock(&g_Ctx.ringLock, &irql);
            if (creq->mask & K60HAL_CTRL_EXPOSURE) { g_Ctx.pendingExp   = creq->exp_lines; g_Ctx.pendingMask |= K60HAL_CTRL_EXPOSURE; }
            if (creq->mask & K60HAL_CTRL_GAIN)     { g_Ctx.pendingGain  = creq->gain_x256; g_Ctx.pendingMask |= K60HAL_CTRL_GAIN; }
            if (creq->mask & K60HAL_CTRL_FOCUS)    { g_Ctx.pendingFocus = creq->focus_pos; g_Ctx.pendingMask |= K60HAL_CTRL_FOCUS; }
            KeReleaseSpinLock(&g_Ctx.ringLock, irql);
        }
        break;

    case IOCTL_K60HAL_VCM_PROBE:
        if (outLen < sizeof(K60HAL_VCM_PROBE_OUT) || !Irp->AssociatedIrp.SystemBuffer) {
            status = STATUS_BUFFER_TOO_SMALL;
        } else {
            uint32_t pos = 512U;
            if (inLen >= sizeof(uint32_t)) pos = *(const uint32_t *)Irp->AssociatedIrp.SystemBuffer;
            KeWaitForSingleObject(&g_Ctx.halMutex, Executive, KernelMode, FALSE, NULL);
            DoVcmProbeLocked(pos, (K60HAL_VCM_PROBE_OUT *)Irp->AssociatedIrp.SystemBuffer);
            KeReleaseMutex(&g_Ctx.halMutex, FALSE);
            info = sizeof(K60HAL_VCM_PROBE_OUT);
        }
        break;

    case IOCTL_K60HAL_FLASH_CTRL:
        if (inLen < sizeof(K60HAL_FLASH_REQ) || outLen < sizeof(K60HAL_FLASH_OUT) || !Irp->AssociatedIrp.SystemBuffer) {
            status = STATUS_BUFFER_TOO_SMALL;
        } else {
            K60HAL_FLASH_REQ freq;
            RtlCopyMemory(&freq, Irp->AssociatedIrp.SystemBuffer, sizeof(freq));
            KeWaitForSingleObject(&g_Ctx.halMutex, Executive, KernelMode, FALSE, NULL);
            DoFlashCtrlLocked(&freq, (K60HAL_FLASH_OUT *)Irp->AssociatedIrp.SystemBuffer);
            KeReleaseMutex(&g_Ctx.halMutex, FALSE);
            info = sizeof(K60HAL_FLASH_OUT);
        }
        break;

    case IOCTL_K60HAL_WAIT_FRAME: {
        /* Pin activeWaiters under ringLock so HalStopStreamLocked CANNOT free ringBuf while we copy */
        KIRQL enterIrql;
        uint32_t expectedBytes = 0;
        KeAcquireSpinLock(&g_Ctx.ringLock, &enterIrql);
        if (!g_Ctx.streaming || InterlockedCompareExchange(&g_Ctx.workerStop, 0, 0) != 0) {
            KeReleaseSpinLock(&g_Ctx.ringLock, enterIrql);
            status = STATUS_DEVICE_NOT_READY;
            break;
        }
        expectedBytes = g_Ctx.frameBytes;
        if (!Irp->MdlAddress || outLen < sizeof(K60HAL_FRAME_HDR) + expectedBytes) {
            KeReleaseSpinLock(&g_Ctx.ringLock, enterIrql);
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        if (g_Ctx.activeWaiters == 0) {
            KeClearEvent(&g_Ctx.waitersZeroEvent);
        }
        g_Ctx.activeWaiters++;
        KeReleaseSpinLock(&g_Ctx.ringLock, enterIrql);

        uint32_t lastSeq = 0, timeoutMs = 1000U;
        if (inLen >= sizeof(K60HAL_WAIT_REQ) && Irp->AssociatedIrp.SystemBuffer) {
            const K60HAL_WAIT_REQ *wreq = (const K60HAL_WAIT_REQ *)Irp->AssociatedIrp.SystemBuffer;
            lastSeq   = wreq->last_seq;
            timeoutMs = wreq->timeout_ms;
        }
        if (timeoutMs < 10U) timeoutMs = 10U;
        if (timeoutMs > 5000U) timeoutMs = 5000U;

        uint8_t *userDst = (uint8_t *)MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority | MdlMappingNoExecute);
        if (!userDst) {
            status = STATUS_INSUFFICIENT_RESOURCES;
        } else {
            /* Wait until frameSeq > lastSeq or stopEvent or timeout */
            LARGE_INTEGER freq;
            LARGE_INTEGER startQpc = KeQueryPerformanceCounter(&freq);
            int32_t pickedSlot = -1;
            K60HAL_FRAME_HDR hdr;
            RtlZeroMemory(&hdr, sizeof(hdr));

            for (;;) {
                if (!g_Ctx.streaming || InterlockedCompareExchange(&g_Ctx.workerStop, 0, 0) != 0) {
                    status = STATUS_CANCELLED;
                    break;
                }
                KIRQL irql;
                KeAcquireSpinLock(&g_Ctx.ringLock, &irql);
                if (g_Ctx.latestSlot >= 0 && g_Ctx.frameSeq > lastSeq) {
                    pickedSlot = g_Ctx.latestSlot;
                    g_Ctx.readingSlot = pickedSlot;
                    hdr.magic         = 0x4630364BU;
                    hdr.sensor_id     = g_Ctx.sensorId;
                    hdr.width         = g_Ctx.width;
                    hdr.height        = g_Ctx.height;
                    hdr.stride        = g_Ctx.stride;
                    hdr.payload_bytes = g_Ctx.frameBytes;
                    hdr.frame_seq     = g_Ctx.frameSeq;
                    hdr.exp_lines     = g_Ctx.slotExp[pickedSlot];
                    hdr.gain_x256     = g_Ctx.slotGain[pickedSlot];
                    hdr.focus_pos     = g_Ctx.slotFocus[pickedSlot];
                    hdr.bayer_order   = g_Ctx.bayerOrder;
                    hdr.black_level   = g_Ctx.blackLevel;
                    hdr.qpc_timestamp = g_Ctx.slotQpc[pickedSlot];
                    hdr.qpc_freq      = (uint64_t)freq.QuadPart;
                }
                KeReleaseSpinLock(&g_Ctx.ringLock, irql);

                if (pickedSlot >= 0) break;

                LARGE_INTEGER nowQpc = KeQueryPerformanceCounter(NULL);
                uint64_t elapsedMs = (freq.QuadPart > 0) ? (((uint64_t)(nowQpc.QuadPart - startQpc.QuadPart) * 1000ULL) / (uint64_t)freq.QuadPart) : timeoutMs;
                if (elapsedMs >= timeoutMs) {
                    status = STATUS_IO_TIMEOUT;
                    break;
                }
                LARGE_INTEGER waitTime;
                waitTime.QuadPart = -10000LL * (LONGLONG)(timeoutMs - elapsedMs);
                PVOID objs[2] = { &g_Ctx.frameEvent, &g_Ctx.stopEvent };
                NTSTATUS ws = KeWaitForMultipleObjects(2, objs, WaitAny, Executive, KernelMode, FALSE, &waitTime, NULL);
                if (ws == STATUS_WAIT_1) { status = STATUS_CANCELLED; break; }
                if (ws == STATUS_TIMEOUT) { status = STATUS_IO_TIMEOUT; break; }
            }

            if (pickedSlot >= 0 && NT_SUCCESS(status)) {
                RtlCopyMemory(userDst, &hdr, sizeof(hdr));
                if (g_Ctx.ringBuf[pickedSlot]) {
                    CacheCleanInvRange(g_Ctx.ringBuf[pickedSlot], hdr.payload_bytes);
                    RtlCopyMemory(userDst + sizeof(hdr), g_Ctx.ringBuf[pickedSlot], hdr.payload_bytes);
                }
                KIRQL irql;
                KeAcquireSpinLock(&g_Ctx.ringLock, &irql);
                g_Ctx.readingSlot = -1;
                KeReleaseSpinLock(&g_Ctx.ringLock, irql);
                info = sizeof(hdr) + hdr.payload_bytes;
            }
        }

        KeAcquireSpinLock(&g_Ctx.ringLock, &enterIrql);
        g_Ctx.activeWaiters--;
        if (g_Ctx.activeWaiters == 0) {
            KeSetEvent(&g_Ctx.waitersZeroEvent, IO_NO_INCREMENT, FALSE);
        }
        KeReleaseSpinLock(&g_Ctx.ringLock, enterIrql);
        break;
    }

    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    Irp->IoStatus.Status = status;
    Irp->IoStatus.Information = info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return status;
}

static VOID DriverUnload(PDRIVER_OBJECT DriverObject) {
    UNREFERENCED_PARAMETER(DriverObject);
    KeWaitForSingleObject(&g_Ctx.halMutex, Executive, KernelMode, FALSE, NULL);
    HalStopStreamLocked();
    FreeRingBuffers();
    KeReleaseMutex(&g_Ctx.halMutex, FALSE);

    UNICODE_STRING sym;
    RtlInitUnicodeString(&sym, K60HAL_SYMLINK_NAME);
    IoDeleteSymbolicLink(&sym);
    if (g_DevObj) {
        IoDeleteDevice(g_DevObj);
        g_DevObj = NULL;
    }
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL, "[K60CamHal] unloaded cleanly\n");
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    UNREFERENCED_PARAMETER(RegistryPath);
    RtlZeroMemory(&g_Ctx, sizeof(g_Ctx));
    KeInitializeMutex(&g_Ctx.halMutex, 0);
    KeInitializeSpinLock(&g_Ctx.ringLock);
    KeInitializeEvent(&g_Ctx.frameEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&g_Ctx.stopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&g_Ctx.waitersZeroEvent, NotificationEvent, TRUE);
    g_Ctx.activeWaiters = 0;
    g_Ctx.timerResRaised = FALSE;
    g_Ctx.latestSlot  = -1;
    g_Ctx.readingSlot = -1;

    UNICODE_STRING devName, symName;
    RtlInitUnicodeString(&devName, K60HAL_DEVICE_NAME);
    RtlInitUnicodeString(&symName, K60HAL_SYMLINK_NAME);

    /* Allow Windows FrameServer (LOCAL SERVICE) and user apps to open \\.\K60CamHal */
    NTSTATUS st = IoCreateDevice(DriverObject, 0, &devName, FILE_DEVICE_UNKNOWN,
                                 0, FALSE, &g_DevObj);
    if (!NT_SUCCESS(st)) return st;

    st = IoCreateSymbolicLink(&symName, &devName);
    if (!NT_SUCCESS(st)) {
        IoDeleteDevice(g_DevObj);
        g_DevObj = NULL;
        return st;
    }

    DriverObject->MajorFunction[IRP_MJ_CREATE]         = DispatchCreate;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]          = DispatchClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = DispatchIoctl;
    DriverObject->DriverUnload                         = DriverUnload;

    /* Pre-allocate persistent 3x15MB <4GB contiguous DMA ring right at driver load/boot
     * so Windows memory fragmentation NEVER forces 1-slot tearing! */
    (void)AllocRingBuffers(0x00F00000U);
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL, "[K60CamHal] v1.1 loaded (prealloc slots=%u, sz=%u)\n",
               g_Ctx.ringSlots, g_Ctx.ringAllocBytes);
    return STATUS_SUCCESS;
}

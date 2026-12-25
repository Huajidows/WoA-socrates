#pragma once
/*
 * k60cam_camss.h - SM8550 Titan 780 CAMSS (CAM_CC_PLL0, CSIPHY v2.1.2, CSID-Lite0, IFE-Lite0, CSITPG0)
 * All addresses, offsets, and tables verified from mainline Linux sm8550.dtsi, camcc-sm8550.c,
 * camss-csiphy-3ph-1-0.c, camss-csid-gen3.c, camss-vfe-gen3.c, and camss-tpg-gen1.c.
 */
#include <stdint.h>

/* CAMSS Physical Base Addresses (SM8550) */
#define PA_CSID_LITE0               0x0ACCA000ULL
#define SZ_CSID_LITE0               0x00001000U

#define PA_VFE_LITE0                0x0ACCB000ULL
#define SZ_VFE_LITE0                0x00002000U

#define PA_CSIPHY2                  0x0ACE8000ULL  /* OV08D10 (Rear Ultra-Wide 8MP, 2-lane D-PHY) */
#define PA_CSIPHY3                  0x0ACEA000ULL  /* OV02B10 (Rear Macro, 1-lane D-PHY) */
#define PA_CSIPHY4                  0x0ACEC000ULL  /* OV16A1Q (Front 16MP, 4-lane D-PHY) */
#define PA_CSIPHY5                  0x0ACEE000ULL  /* IMX800  (Rear Main 50MP, 3-trio C-PHY) */
#define SZ_CSIPHY                   0x00002000U

#define PA_CSITPG0                  0x0ACF6000ULL
#define SZ_CSITPG                   0x00001000U

/* CAMCC PLL0 (Lucid OLE: MAIN=1200 MHz, EVEN=600 MHz, ODD=400 MHz) */
#define CAMCC_PLL0_MODE             0x0000U
#define CAMCC_PLL0_OPMODE           0x0004U
#define CAMCC_PLL0_STATE            0x0008U
#define CAMCC_PLL0_STATUS           0x000CU
#define CAMCC_PLL0_L_VAL            0x0010U
#define CAMCC_PLL0_ALPHA            0x0014U
#define CAMCC_PLL0_USER_CTL         0x0018U
#define CAMCC_PLL0_USER_CTL_U       0x001CU
#define CAMCC_PLL0_CONFIG_CTL       0x0020U
#define CAMCC_PLL0_CONFIG_CTL_U     0x0024U
#define CAMCC_PLL0_CONFIG_CTL_U1    0x0028U
#define CAMCC_PLL0_TEST_CTL         0x002CU
#define CAMCC_PLL0_TEST_CTL_U       0x0030U
#define CAMCC_PLL0_TEST_CTL_U1      0x0034U
#define CAMCC_PLL0_TEST_CTL_U2      0x0038U

/* Additional CAMCC RCGs & CBCRs for CAMSS / CSID-Lite / IFE-Lite / CSIPHY3/4 / TPG0 */
#define CAMCC_CPHY_RX_RCG           0x11290U
#define CAMCC_IFE_LITE_RCG          0x13000U
#define CAMCC_IFE_LITE_CBCR         0x1312CU
#define CAMCC_CPAS_IFE_LITE_CBCR    0x13138U
#define CAMCC_IFE_LITE_CSID_RCG     0x1313CU
#define CAMCC_IFE_LITE_CSID_CBCR    0x13268U
#define CAMCC_IFE_LITE_CPHY_RX_CBCR 0x13274U
#define CAMCC_IFE_LITE_AHB_CBCR     0x13278U
#define CAMCC_CAMNOC_AXI_RCG        0x13DE0U
#define CAMCC_CAMNOC_AXI_CBCR       0x13F0CU
#define CAMCC_CAMNOC_DCD_XO_CBCR    0x13F18U
#define CAMCC_CSID_CSIPHY_RX_CBCR   0x15AB4U
#define CAMCC_CSI2PHYTIMER_RCG      0x15BECU
#define CAMCC_CSI2PHYTIMER_CBCR     0x15D18U
#define CAMCC_CSIPHY2_CBCR          0x15D1CU
#define CAMCC_CSI3PHYTIMER_RCG      0x15D20U
#define CAMCC_CSI3PHYTIMER_CBCR     0x15E4CU
#define CAMCC_CSIPHY3_CBCR          0x15E50U
#define CAMCC_CSI4PHYTIMER_RCG      0x15E54U
#define CAMCC_CSI4PHYTIMER_CBCR     0x15F80U
#define CAMCC_CSIPHY4_CBCR          0x15F84U
#define CAMCC_CSI5PHYTIMER_RCG      0x15F88U
#define CAMCC_CSI5PHYTIMER_CBCR     0x160B4U
#define CAMCC_CSIPHY5_CBCR          0x160B8U

/* CSID-Lite0 Gen3 Registers (0x0ACCA000) */
#define CSID_HW_VERSION             0x000U
#define CSID_RST_CFG                0x00CU
#define CSID_RST_CMD                0x010U
#define CSID_IRQ_CMD                0x014U
#define CSID_RUP_AUP_CMD            0x018U
#define CSID_TOP_IRQ_STATUS         0x07CU
#define CSID_TOP_IRQ_MASK           0x080U
#define CSID_TOP_IRQ_CLEAR          0x084U
#define CSID_BUF_DONE_IRQ_STATUS    0x08CU
#define CSID_BUF_DONE_IRQ_MASK      0x090U
#define CSID_BUF_DONE_IRQ_CLEAR     0x094U
#define CSID_CSI2_RX_IRQ_STATUS     0x09CU
#define CSID_CSI2_RX_IRQ_MASK       0x0A0U
#define CSID_CSI2_RX_IRQ_CLEAR      0x0A4U
#define CSID_CSI2_RDIN_IRQ_STATUS(r) (0x0ECU + 0x10U * (r))
#define CSID_CSI2_RDIN_IRQ_MASK(r)   (0x0F0U + 0x10U * (r))
#define CSID_CSI2_RDIN_IRQ_CLEAR(r)  (0x0F4U + 0x10U * (r))
#define CSID_CSI2_RX_CFG0           0x200U
#define CSID_CSI2_RX_CFG1           0x204U
#define CSID_RDI_CFG0(r)            (0x500U + 0x100U * (r))
#define CSID_RDI_CTRL(r)            (0x504U + 0x100U * (r))
#define CSID_RDI_CFG1(r)            (0x510U + 0x100U * (r))
#define CSID_RDI_ERR_RECOVERY_CFG0(r) (0x514U + 0x100U * (r))
#define CSID_RDI_IRQ_SUBS_PAT(r)    (0x548U + 0x100U * (r))
#define CSID_RDI_IRQ_SUBS_PER(r)    (0x54CU + 0x100U * (r))

/* CSID-Lite0 Bits */
#define CSID_RUP_AUP_RDI0           ((1U << 4) | (1U << 20))
#define CSID_BUF_DONE_LITE_RDI0     (1U << 1)
#define CSID_RDI_IRQ_FIFO_OVERFLOW  (1U << 2)
#define CSID_RDI_IRQ_SOF            (1U << 12)
#define CSID_RDI_IRQ_OVERFLOW_REC   (1U << 19)
#define CSID_RDI_IRQ_REC_CCIF_VIOL  (1U << 20)
#define CSID_RDI_IRQ_RUP_DONE       (1U << 23)
#define CSID_RDI_IRQ_CCIF_VIOLATION (1U << 29)
#define CSID_RDI_IRQ_FATAL_ERR_MASK (CSID_RDI_IRQ_CCIF_VIOLATION | CSID_RDI_IRQ_REC_CCIF_VIOL | CSID_RDI_IRQ_OVERFLOW_REC | CSID_RDI_IRQ_FIFO_OVERFLOW)

/* IFE-Lite0 / VFE-Lite0 Gen3 Registers (0x0ACCB000, BUS_REG_BASE = 0x200, RDI0 -> WM 0) */
#define VFEL_HW_VERSION             0x000U
#define VFEL_BUS_BASE               0x200U
#define VFEL_BUS_WM_CGC_OVERRIDE    (VFEL_BUS_BASE + 0x008U)
#define VFEL_BUS_WM_TEST_BUS_CTRL   (VFEL_BUS_BASE + 0x0DCU)
#define VFEL_BUS_WM_CFG(n)          (VFEL_BUS_BASE + 0x200U + 0x100U * (n))
#define VFEL_BUS_WM_IMAGE_ADDR(n)   (VFEL_BUS_BASE + 0x204U + 0x100U * (n))
#define VFEL_BUS_WM_FRAME_INCR(n)   (VFEL_BUS_BASE + 0x208U + 0x100U * (n))
#define VFEL_BUS_WM_IMAGE_CFG_0(n)  (VFEL_BUS_BASE + 0x20CU + 0x100U * (n))
#define VFEL_BUS_WM_IMAGE_CFG_2(n)  (VFEL_BUS_BASE + 0x214U + 0x100U * (n))
#define VFEL_BUS_WM_PACKER_CFG(n)   (VFEL_BUS_BASE + 0x218U + 0x100U * (n))
#define VFEL_BUS_WM_IRQ_SUB_PER(n)  (VFEL_BUS_BASE + 0x230U + 0x100U * (n))
#define VFEL_BUS_WM_IRQ_SUB_PAT(n)  (VFEL_BUS_BASE + 0x234U + 0x100U * (n))
#define VFEL_BUS_WM_FRAMEDROP_PER(n) (VFEL_BUS_BASE + 0x238U + 0x100U * (n))
#define VFEL_BUS_WM_FRAMEDROP_PAT(n) (VFEL_BUS_BASE + 0x23CU + 0x100U * (n))
#define VFEL_BUS_WM_MMU_PREFETCH(n)  (VFEL_BUS_BASE + 0x260U + 0x100U * (n))
#define VFEL_BUS_WM_MMU_MAX_OFF(n)   (VFEL_BUS_BASE + 0x264U + 0x100U * (n))

/* CSITPG0 Gen1 Registers (0x0ACF6000) */
#define TPG_HW_VERSION              0x000U
#define TPG_HW_STATUS               0x004U
#define TPG_CTRL                    0x064U
#define TPG_VC0_CFG0                0x068U
#define TPG_VC0_LFSR_SEED           0x06CU
#define TPG_VC0_HBI_CFG             0x070U
#define TPG_VC0_VBI_CFG             0x074U
#define TPG_VC0_COLOR_BARS_CFG      0x078U
#define TPG_VC0_DT0_CFG_0           0x07CU
#define TPG_VC0_DT0_CFG_1           0x080U
#define TPG_VC0_DT0_CFG_2           0x084U
#define TPG_CTRL_CMD                0x1F4U

/* CSIPHY v2.1.2 (SM8550, common_ctrl_offset = 0x1000, common_status_offset = 0xB0) */
#define CSIPHY_CMN_CTRL(n)          (0x1000U + 4U * (n))
#define CSIPHY_CMN_STATUS(n)        (0x10B0U + 4U * (n))

#define CSIPHY_P_DEFAULT            0U
#define CSIPHY_P_SETTLE_LO          2U

typedef struct {
    uint16_t addr;
    uint8_t  data;
    uint8_t  delay_us;
    uint8_t  ptype;
} CSIPHY_LANE_REG;

/* Verbatim lane_regs_sm8550[] from Linux mainline camss-csiphy-3ph-1-0.c (GEN2 2.1.2 2PH DPHY) */
static const CSIPHY_LANE_REG SM8550_CSIPHY_LANE_REGS[] = {
    { 0x0E90, 0x0F, 0, CSIPHY_P_DEFAULT },
    { 0x0E98, 0x08, 0, CSIPHY_P_DEFAULT },
    { 0x0E94, 0x07, 1, CSIPHY_P_DEFAULT },
    { 0x00A0, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0090, 0x0F, 0, CSIPHY_P_DEFAULT },
    { 0x0098, 0x08, 0, CSIPHY_P_DEFAULT },
    { 0x0094, 0x07, 1, CSIPHY_P_DEFAULT },
    { 0x0494, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x04A0, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0490, 0x0F, 0, CSIPHY_P_DEFAULT },
    { 0x0498, 0x08, 0, CSIPHY_P_DEFAULT },
    { 0x0494, 0x07, 1, CSIPHY_P_DEFAULT },
    { 0x0894, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x08A0, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0890, 0x0F, 0, CSIPHY_P_DEFAULT },
    { 0x0898, 0x08, 0, CSIPHY_P_DEFAULT },
    { 0x0894, 0x07, 1, CSIPHY_P_DEFAULT },
    { 0x0C94, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0CA0, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0C90, 0x0F, 0, CSIPHY_P_DEFAULT },
    { 0x0C98, 0x08, 0, CSIPHY_P_DEFAULT },
    { 0x0C94, 0x07, 1, CSIPHY_P_DEFAULT },
    { 0x0E30, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0E28, 0x04, 0, CSIPHY_P_DEFAULT },
    { 0x0E00, 0x80, 0, CSIPHY_P_DEFAULT },
    { 0x0E0C, 0xFF, 0, CSIPHY_P_DEFAULT },
    { 0x0E38, 0x1F, 0, CSIPHY_P_DEFAULT },
    { 0x0E2C, 0x01, 0, CSIPHY_P_DEFAULT },
    { 0x0E34, 0x0F, 0, CSIPHY_P_DEFAULT },
    { 0x0E1C, 0x0A, 0, CSIPHY_P_DEFAULT },
    { 0x0E14, 0x60, 0, CSIPHY_P_DEFAULT },
    { 0x0E3C, 0xB8, 0, CSIPHY_P_DEFAULT },
    { 0x0E04, 0x0C, 0, CSIPHY_P_DEFAULT },
    { 0x0E20, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0E08, 0x10, 0, CSIPHY_P_SETTLE_LO },
    { 0x0E10, 0x52, 0, CSIPHY_P_DEFAULT },
    { 0x0030, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0000, 0x8E, 0, CSIPHY_P_DEFAULT },
    { 0x0038, 0xFE, 0, CSIPHY_P_DEFAULT },
    { 0x002C, 0x01, 0, CSIPHY_P_DEFAULT },
    { 0x0034, 0x0F, 0, CSIPHY_P_DEFAULT },
    { 0x001C, 0x0A, 0, CSIPHY_P_DEFAULT },
    { 0x0014, 0x60, 0, CSIPHY_P_DEFAULT },
    { 0x003C, 0xB8, 0, CSIPHY_P_DEFAULT },
    { 0x0004, 0x0C, 0, CSIPHY_P_DEFAULT },
    { 0x0020, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0008, 0x10, 0, CSIPHY_P_SETTLE_LO },
    { 0x0010, 0x52, 0, CSIPHY_P_DEFAULT },
    { 0x0430, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0400, 0x8E, 0, CSIPHY_P_DEFAULT },
    { 0x0438, 0xFE, 0, CSIPHY_P_DEFAULT },
    { 0x042C, 0x01, 0, CSIPHY_P_DEFAULT },
    { 0x0434, 0x0F, 0, CSIPHY_P_DEFAULT },
    { 0x041C, 0x0A, 0, CSIPHY_P_DEFAULT },
    { 0x0414, 0x60, 0, CSIPHY_P_DEFAULT },
    { 0x043C, 0xB8, 0, CSIPHY_P_DEFAULT },
    { 0x0404, 0x0C, 0, CSIPHY_P_DEFAULT },
    { 0x0420, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0408, 0x10, 0, CSIPHY_P_SETTLE_LO },
    { 0x0410, 0x52, 0, CSIPHY_P_DEFAULT },
    { 0x0830, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0800, 0x8E, 0, CSIPHY_P_DEFAULT },
    { 0x0838, 0xFE, 0, CSIPHY_P_DEFAULT },
    { 0x082C, 0x01, 0, CSIPHY_P_DEFAULT },
    { 0x0834, 0x0F, 0, CSIPHY_P_DEFAULT },
    { 0x081C, 0x0A, 0, CSIPHY_P_DEFAULT },
    { 0x0814, 0x60, 0, CSIPHY_P_DEFAULT },
    { 0x083C, 0xB8, 0, CSIPHY_P_DEFAULT },
    { 0x0804, 0x0C, 0, CSIPHY_P_DEFAULT },
    { 0x0820, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0808, 0x10, 0, CSIPHY_P_SETTLE_LO },
    { 0x0810, 0x52, 0, CSIPHY_P_DEFAULT },
    { 0x0C30, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0C00, 0x8E, 0, CSIPHY_P_DEFAULT },
    { 0x0C38, 0xFE, 0, CSIPHY_P_DEFAULT },
    { 0x0C2C, 0x01, 0, CSIPHY_P_DEFAULT },
    { 0x0C34, 0x0F, 0, CSIPHY_P_DEFAULT },
    { 0x0C1C, 0x0A, 0, CSIPHY_P_DEFAULT },
    { 0x0C14, 0x60, 0, CSIPHY_P_DEFAULT },
    { 0x0C3C, 0xB8, 0, CSIPHY_P_DEFAULT },
    { 0x0C04, 0x0C, 0, CSIPHY_P_DEFAULT },
    { 0x0C20, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0C08, 0x10, 0, CSIPHY_P_SETTLE_LO },
    { 0x0C10, 0x52, 0, CSIPHY_P_DEFAULT },
    { 0x0094, 0xD7, 0, CSIPHY_P_DEFAULT },
    { 0x005C, 0x04, 0, CSIPHY_P_DEFAULT },
    { 0x0060, 0xBD, 0, CSIPHY_P_DEFAULT },
    { 0x0064, 0x7F, 0, CSIPHY_P_DEFAULT },
    { 0x0494, 0xD7, 0, CSIPHY_P_DEFAULT },
    { 0x045C, 0x04, 0, CSIPHY_P_DEFAULT },
    { 0x0460, 0xBD, 0, CSIPHY_P_DEFAULT },
    { 0x0464, 0x7F, 0, CSIPHY_P_DEFAULT },
    { 0x0894, 0xD7, 0, CSIPHY_P_DEFAULT },
    { 0x085C, 0x04, 0, CSIPHY_P_DEFAULT },
    { 0x0860, 0xBD, 0, CSIPHY_P_DEFAULT },
    { 0x0864, 0x7F, 0, CSIPHY_P_DEFAULT },
    { 0x0C94, 0xD7, 0, CSIPHY_P_DEFAULT },
    { 0x0C5C, 0x04, 0, CSIPHY_P_DEFAULT },
    { 0x0C60, 0xBD, 0, CSIPHY_P_DEFAULT },
    { 0x0C64, 0x7F, 0, CSIPHY_P_DEFAULT },
};

/* Verbatim csiphy_3ph_v2_1_2_reg[] from qualcomm-linux/camera-driver cam_csiphy_2_1_2_hwreg.h (3-trio C-PHY) */
static const CSIPHY_LANE_REG SM8550_CSIPHY_3PH_REGS[] = {
    { 0x02F4, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x02F8, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x02FC, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x02F0, 0xEF, 3, CSIPHY_P_DEFAULT },
    { 0x06F4, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x06F8, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x06FC, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x06F0, 0xEF, 3, CSIPHY_P_DEFAULT },
    { 0x0AF4, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0AF8, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0AFC, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0AF0, 0xEF, 3, CSIPHY_P_DEFAULT },
    { 0x0204, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x02E4, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x02E8, 0x7F, 0, CSIPHY_P_DEFAULT },
    { 0x02EC, 0x7F, 0, CSIPHY_P_DEFAULT },
    { 0x0218, 0x3E, 0, CSIPHY_P_DEFAULT },
    { 0x021C, 0x41, 0, CSIPHY_P_DEFAULT },
    { 0x0220, 0x41, 0, CSIPHY_P_DEFAULT },
    { 0x0224, 0x7F, 0, CSIPHY_P_DEFAULT },
    { 0x0228, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x022C, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0264, 0x01, 0, CSIPHY_P_DEFAULT },
    { 0x0244, 0xB2, 0, CSIPHY_P_DEFAULT },
    { 0x0310, 0x35, 0, CSIPHY_P_DEFAULT },
    { 0x02BC, 0xD0, 0, CSIPHY_P_DEFAULT },
    { 0x0254, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0240, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0260, 0xA8, 0, CSIPHY_P_DEFAULT },
    { 0x0284, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0290, 0x02, 0, CSIPHY_P_DEFAULT },
    { 0x0604, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x06E4, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x06E8, 0x7F, 0, CSIPHY_P_DEFAULT },
    { 0x06EC, 0x7F, 0, CSIPHY_P_DEFAULT },
    { 0x0618, 0x3E, 0, CSIPHY_P_DEFAULT },
    { 0x061C, 0x41, 0, CSIPHY_P_DEFAULT },
    { 0x0620, 0x41, 0, CSIPHY_P_DEFAULT },
    { 0x0624, 0x7F, 0, CSIPHY_P_DEFAULT },
    { 0x0628, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x062C, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0664, 0x01, 0, CSIPHY_P_DEFAULT },
    { 0x0644, 0xB2, 0, CSIPHY_P_DEFAULT },
    { 0x0710, 0x35, 0, CSIPHY_P_DEFAULT },
    { 0x06BC, 0xD0, 0, CSIPHY_P_DEFAULT },
    { 0x0654, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0640, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0660, 0xA8, 0, CSIPHY_P_DEFAULT },
    { 0x0684, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0690, 0x02, 0, CSIPHY_P_DEFAULT },
    { 0x0A04, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0AE4, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0AE8, 0x7F, 0, CSIPHY_P_DEFAULT },
    { 0x0AEC, 0x7F, 0, CSIPHY_P_DEFAULT },
    { 0x0A18, 0x3E, 0, CSIPHY_P_DEFAULT },
    { 0x0A1C, 0x41, 0, CSIPHY_P_DEFAULT },
    { 0x0A20, 0x41, 0, CSIPHY_P_DEFAULT },
    { 0x0A24, 0x7F, 0, CSIPHY_P_DEFAULT },
    { 0x0A28, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0A2C, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0A64, 0x01, 0, CSIPHY_P_DEFAULT },
    { 0x0A44, 0xB2, 0, CSIPHY_P_DEFAULT },
    { 0x0B10, 0x35, 0, CSIPHY_P_DEFAULT },
    { 0x0ABC, 0xD0, 0, CSIPHY_P_DEFAULT },
    { 0x0A54, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0A40, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0A60, 0xA8, 0, CSIPHY_P_DEFAULT },
    { 0x0A84, 0x00, 0, CSIPHY_P_DEFAULT },
    { 0x0A90, 0x02, 0, CSIPHY_P_DEFAULT },
};

/* Verbatim datarate_212_3p0Gsps[] from cam_csiphy_2_1_2_hwreg.h (IMX800 2.988 Gsps C-PHY) */
static const CSIPHY_LANE_REG SM8550_CSIPHY_3PH_3P0GSPS_REGS[] = {
    { 0x0268, 0xF1, 0,  CSIPHY_P_DEFAULT },
    { 0x0294, 0x01, 0,  CSIPHY_P_DEFAULT },
    { 0x0288, 0x20, 0,  CSIPHY_P_DEFAULT },
    { 0x0278, 0x17, 0,  CSIPHY_P_DEFAULT },
    { 0x026C, 0x3D, 0,  CSIPHY_P_DEFAULT },
    { 0x028C, 0x30, 0,  CSIPHY_P_DEFAULT },
    { 0x0270, 0x01, 0,  CSIPHY_P_DEFAULT },
    { 0x0274, 0x00, 0,  CSIPHY_P_DEFAULT },
    { 0x0668, 0xF1, 0,  CSIPHY_P_DEFAULT },
    { 0x0694, 0x01, 0,  CSIPHY_P_DEFAULT },
    { 0x0688, 0x20, 0,  CSIPHY_P_DEFAULT },
    { 0x0678, 0x17, 0,  CSIPHY_P_DEFAULT },
    { 0x066C, 0x3D, 0,  CSIPHY_P_DEFAULT },
    { 0x068C, 0x30, 0,  CSIPHY_P_DEFAULT },
    { 0x0670, 0x01, 0,  CSIPHY_P_DEFAULT },
    { 0x0674, 0x00, 0,  CSIPHY_P_DEFAULT },
    { 0x0A68, 0xF1, 0,  CSIPHY_P_DEFAULT },
    { 0x0A94, 0x01, 0,  CSIPHY_P_DEFAULT },
    { 0x0A88, 0x20, 0,  CSIPHY_P_DEFAULT },
    { 0x0A78, 0x17, 0,  CSIPHY_P_DEFAULT },
    { 0x0A6C, 0x3D, 0,  CSIPHY_P_DEFAULT },
    { 0x0A8C, 0x30, 0,  CSIPHY_P_DEFAULT },
    { 0x0A70, 0x01, 0,  CSIPHY_P_DEFAULT },
    { 0x0A74, 0x00, 10, CSIPHY_P_DEFAULT },
    { 0x020C, 0x20, 0,  CSIPHY_P_SETTLE_LO },
    { 0x0208, 0x00, 0,  CSIPHY_P_DEFAULT },
    { 0x0210, 0x00, 0,  CSIPHY_P_DEFAULT },
    { 0x0214, 0x00, 0,  CSIPHY_P_DEFAULT },
    { 0x060C, 0x20, 0,  CSIPHY_P_SETTLE_LO },
    { 0x0608, 0x00, 0,  CSIPHY_P_DEFAULT },
    { 0x0610, 0x00, 0,  CSIPHY_P_DEFAULT },
    { 0x0614, 0x00, 0,  CSIPHY_P_DEFAULT },
    { 0x0A0C, 0x20, 0,  CSIPHY_P_SETTLE_LO },
    { 0x0A08, 0x00, 0,  CSIPHY_P_DEFAULT },
    { 0x0A10, 0x00, 0,  CSIPHY_P_DEFAULT },
    { 0x0A14, 0x00, 0,  CSIPHY_P_DEFAULT },
};

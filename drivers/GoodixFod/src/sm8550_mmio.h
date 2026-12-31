#pragma once
/*
 * sm8550_mmio.h - Verified Qualcomm SM8550 (Kailua) physical MMIO regions
 * Sources: decompiled sheng.dtb (sm8550-xiaomi-sheng.dts), UniXNU-sheng, mainline Linux sm8550.dtsi.
 */
#include <stdint.h>

/* Core Clock & Pin Controllers */
#define SM8550_PA_GCC               0x00100000ULL
#define SM8550_SZ_GCC               0x001F5000U
#define SM8550_PA_TLMM              0x0F100000ULL
#define SM8550_SZ_TLMM              0x00300000U
#define SM8550_TLMM_GPIO_STRIDE     0x1000U

/* Verified SM8550 GCC clock vote & halt registers (gcc-sm8550.c / TouchBoard.h / AudioProbe.cpp) */
#define SM8550_GCC_VOTE_0           0x52000U
#define SM8550_GCC_VOTE_1           0x52008U
#define SM8550_GCC_VOTE_2           0x52010U
#define SM8550_GCC_GPLL0_VOTE       0x52018U
#define SM8550_GCC_CBCR_CLK_OFF     (1U << 31)

/* QUP1 (Wrap 1: Touch SPI4 @0xA90000, Top CS35L43 I2C5 @0xA94000, KTZ8866A @0xA84000) */
#define SM8550_GCC_QUP1_CORE_2X_BIT (1U << 18)
#define SM8550_GCC_QUP1_CORE_BIT    (1U << 19)
#define SM8550_GCC_QUP1_M_AHB_BIT   (1U << 20)
#define SM8550_GCC_QUP1_S_AHB_BIT   (1U << 21)
#define SM8550_GCC_QUP1_S4_BIT      (1U << 26)
#define SM8550_GCC_QUP1_S5_BIT      (1U << 27)
#define SM8550_GCC_QUP1_M_AHB_CBCR  0x2327CU
#define SM8550_GCC_QUP1_S_AHB_CBCR  0x23280U
#define SM8550_GCC_QUP1_CORE_CBCR   0x23284U
#define SM8550_GCC_QUP1_CORE2X_CBCR 0x23294U
#define SM8550_GCC_QUP1_S4_CBCR     0x184E4U
#define SM8550_GCC_QUP1_S4_RCG      0x184F0U

/* QUP2 (Wrap 2: Bot CS35L43 I2C0 @0x880000, Nanosic I2C1 @0x884000, WCN7850 BT UART6 @0x898000) */
#define SM8550_GCC_QUP2_M_AHB_BIT   (1U << 0)
#define SM8550_GCC_QUP2_S_AHB_BIT   (1U << 1)
#define SM8550_GCC_QUP2_CORE_BIT    (1U << 2)
#define SM8550_GCC_QUP2_CORE_2X_BIT (1U << 3)
#define SM8550_GCC_QUP2_S0_BIT      (1U << 4)
#define SM8550_GCC_QUP2_S1_BIT      (1U << 5)
#define SM8550_GCC_QUP2_M_AHB_CBCR  0x233CCU
#define SM8550_GCC_QUP2_S_AHB_CBCR  0x233D0U
#define SM8550_GCC_QUP2_CORE_CBCR   0x233D4U
#define SM8550_GCC_QUP2_CORE2X_CBCR 0x23004U
#define SM8550_GCC_QUP2_S0_CBCR     0x1E004U
#define SM8550_GCC_QUP2_S1_CBCR     0x1E13CU

/* PCIe0 / USB / Camera GCC CBCRs for safe clock-gated probing */
#define SM8550_GCC_PCIE0_CFG_AHB_CBCR  0x6B038U
#define SM8550_GCC_PCIE0_MSTR_AXI_CBCR 0x6B02CU
#define SM8550_GCC_PCIE0_SLV_AXI_CBCR  0x6B020U
#define SM8550_GCC_USB30_PRIM_MSTR_CBCR 0x39018U
#define SM8550_GCC_CAMERA_AHB_CBCR     0x26008U

/* Storage & USB */
#define SM8550_PA_UFS_HCI           0x01D84000ULL
#define SM8550_SZ_UFS_HCI           0x00004000U
#define SM8550_PA_USB0_DWC3         0x0A600000ULL
#define SM8550_SZ_USB0_DWC3         0x00200000U

/* Adreno 740 GPU Subsystem */
#define SM8550_PA_KGSL_3D0          0x03D00000ULL
#define SM8550_SZ_KGSL_3D0          0x00040000U
#define SM8550_PA_GMU_AO_DEC0       0x03D40000ULL
#define SM8550_SZ_GMU_AO_DEC0       0x00010000U
#define SM8550_PA_GPU_RSCC          0x03D50000ULL
#define SM8550_SZ_GPU_RSCC          0x00010000U
#define SM8550_PA_GMU_CORE          0x03D6A000ULL
#define SM8550_SZ_GMU_CORE          0x00016000U
#define SM8550_PA_GMU_CX            0x03D7E000ULL
#define SM8550_SZ_GMU_CX            0x00001000U
#define SM8550_PA_GMU_AO_CTRL       0x03D8EC00ULL
#define SM8550_SZ_GMU_AO_CTRL       0x00000100U
#define SM8550_PA_GPUCC             0x03D90000ULL
#define SM8550_SZ_GPUCC             0x0000A000U
#define SM8550_PA_KGSL_SMMU         0x03DA0000ULL
#define SM8550_SZ_KGSL_SMMU         0x00040000U

/* Display Subsystem (MDSS / MDP / DSI0 / DSI1 / DISP_CC) */
#define SM8550_PA_MDSS              0x0AE00000ULL
#define SM8550_SZ_MDSS              0x00001000U
#define SM8550_PA_MDP               0x0AE01000ULL
#define SM8550_SZ_MDP               0x0008F000U
#define SM8550_PA_DSI0              0x0AE94000ULL
#define SM8550_SZ_DSI0              0x00001000U
#define SM8550_PA_DSI1              0x0AE96000ULL
#define SM8550_SZ_DSI1              0x00001000U
#define SM8550_PA_DISP_CC           0x0AF00000ULL
#define SM8550_SZ_DISP_CC           0x00020000U

/* CPU Frequency (EPSS) & Thermal (TSENS) - VERIFIED FROM sheng.dtb! */
#define SM8550_PA_EPSS_L3           0x17D90000ULL
#define SM8550_PA_EPSS_SILVER       0x17D91000ULL
#define SM8550_PA_EPSS_GOLD         0x17D92000ULL
#define SM8550_PA_EPSS_GOLD_PLUS    0x17D93000ULL
#define SM8550_SZ_EPSS_DOMAIN       0x00001000U
#define SM8550_PA_TSENS0_SROT       0x0C222000ULL
#define SM8550_PA_TSENS0_TM         0x0C271000ULL
#define SM8550_PA_TSENS1_TM         0x0C272000ULL
#define SM8550_PA_TSENS2_TM         0x0C273000ULL
#define SM8550_SZ_TSENS_TM          0x00001000U

/* QUPv3 GENI Serial Engines (I2C / SPI / UART) - VERIFIED FROM sheng.dtb! */
#define SM8550_PA_QUP0_BASE         0x00980000ULL  /* I2C Hub SE0..SE7, stride 0x4000 */
#define SM8550_PA_QUP1_BASE         0x00A80000ULL  /* Wrap 1 SE0..SE7, stride 0x4000 */
#define SM8550_PA_QUP2_BASE         0x00880000ULL  /* Wrap 2 SE0..SE7, stride 0x4000 */
#define SM8550_QUP_SE_STRIDE        0x00004000U
#define SM8550_PA_QUP1_SE0_PS5169   0x00A80000ULL  /* PS5169 USB-C DP Mux @0x28 */
#define SM8550_PA_QUP1_SE1_KTZ_A    0x00A84000ULL  /* KTZ8866A Backlight @0x11 */
#define SM8550_PA_QUP1_SE4_SPI      0x00A90000ULL  /* Novatek NT36532E Touchscreen SPI */
#define SM8550_PA_QUP1_SE5_AMP_TOP  0x00A94000ULL  /* Top 3x CS35L43 @0x40..0x42 */
#define SM8550_PA_QUP2_SE0_AMP_BOT  0x00880000ULL  /* Bottom 3x CS35L43 @0x40..0x42 */
#define SM8550_PA_QUP2_SE1_I2C      0x00884000ULL  /* Nanosic WN8030 Keyboard @0x4C */
#define SM8550_PA_QUP2_SE6_BT_UART  0x00898000ULL  /* WCN7850 Bluetooth 5.3 UART */
#define SM8550_PA_QUP0_SE2_KTZ_B    0x00988000ULL  /* KTZ8866B Backlight @0x11 & FSA4480 @0x42 */

/* PCIe0 (WCN7850 Wi-Fi 6E/7) */
#define SM8550_PA_PCIE0_ECAM        0x60000000ULL
#define SM8550_PA_PCIE0_PARF        0x01C00000ULL

/* Camera Subsystem (CAMSS / CCI / CAMCC) */
#define SM8550_PA_CAMSS             0x0AC00000ULL
#define SM8550_PA_CCI0              0x0AC15000ULL
#define SM8550_PA_CCI1              0x0AC16000ULL
#define SM8550_PA_CAMCC             0x0AD00000ULL

/* RPMh / Command DB / SPMI / GIC */
#define SM8550_PA_SPMI_CORE         0x0C400000ULL
#define SM8550_PA_SPMI_CNFG         0x0C42D000ULL
#define SM8550_PA_SPMI_OBSRVR       0x0C440000ULL
#define SM8550_PA_SPMI_INTR         0x0C4C0000ULL
#define SM8550_PA_SPMI_CHNLS        0x0C500000ULL
#define SM8550_PA_APPS_RSC          0x17A20000ULL
#define SM8550_PA_CMD_DB            0x81C60000ULL
#define SM8550_PA_GICD              0x17100000ULL  /* Verified SM8550 GIC-600 Distributor (MADT + Adreno740) */
#define SM8550_SZ_GICD              0x00008000U    /* Covers GICD_CTLR..GICD_IROUTER[0..1019] (0x6000..0x7FFF) */
#define SM8550_PA_GICR              0x17180000ULL  /* SM8550 GIC-600 Redistributor */
#define SM8550_GSIV_TLMM_SUMMARY    240U           /* GIC_SPI 208 + 32 = 240 (0xF0) */

/* GPUCC safety checks (MUST be verified before touching KGSL/GMU MMIO to avoid WHEA 0x124) */
#define SM8550_GPUCC_CX_GDSCR       0x9108U
#define SM8550_GPUCC_GX_GDSCR       0x905CU
#define SM8550_GDSCR_PWR_ON_BIT     (1U << 31)

/* Xiaomi Pad 6S Pro (sheng) board-specific verified GPIO & Bus constants */
#define SHENG_PANEL_WIDTH           3048U
#define SHENG_PANEL_HEIGHT          2032U
#define SHENG_PANEL_HZ_DEFAULT      120U
#define SHENG_PANEL_HZ_MAX          144U
#define SHENG_FB_PA_DEFAULT         0xB8000000ULL
#define SHENG_GPIO_PANEL_RESET      133U
#define SHENG_GPIO_BL_ENABLE        128U
#define SHENG_GPIO_BL_VDDPOS        30U
#define SHENG_GPIO_TOUCH_IRQ        25U
#define SHENG_GPIO_TOUCH_SPI_MISO   44U
#define SHENG_GPIO_TOUCH_SPI_MOSI   45U
#define SHENG_GPIO_TOUCH_SPI_CLK    46U
#define SHENG_GPIO_TOUCH_SPI_CS     47U
#define SHENG_GPIO_KBD_IRQ          62U
#define SHENG_GPIO_KBD_RESET        58U
#define SHENG_GPIO_KBD_SLEEP        57U
#define SHENG_GPIO_KBD_STATUS       56U
#define SHENG_GPIO_AMP_RESET        90U
#define SHENG_GPIO_FPC_IRQ          40U
#define SHENG_GPIO_FPC_RESET        41U
#define SHENG_GPIO_HALL_LID         171U
#define SHENG_GPIO_HALL_TABLET      172U
#define SHENG_GPIO_PS5169_RESET     7U
#define SHENG_GPIO_PS5169_ORIENT    11U
#define SHENG_GPIO_WLAN_EN          80U
#define SHENG_GPIO_PCIE0_PERST      94U
#define SHENG_GPIO_PCIE0_CLKREQ     95U
#define SHENG_GPIO_CAM_DEPTH_RST    117U
#define SHENG_GPIO_CAM_REAR_RST     118U
#define SHENG_GPIO_CAM_FRONT_RST    120U
#define SHENG_I2C_NANOSIC_ADDR      0x4CU
#define SHENG_I2C_KTZ8866_ADDR      0x11U
#define SHENG_I2C_PS5169_ADDR       0x28U
#define SHENG_I2C_FSA4480_ADDR      0x42U

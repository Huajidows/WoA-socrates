# Redmi K60 Pro (`socrates`, 16GB/512GB) Windows on ARM 从零移植评估报告

> 采集时间：2026-12-09 | 采集方式：100% 只读 ADB（KernelSU root），未修改设备任何分区  
> 原始采集文件：`fdt.dtb`（796 KB）、`sysfs_and_ufs.txt`、`hw_inventory.txt`、`fdt_summary.txt`

## 1. 实机硬件画像

- **机型 / 代号 / 平台**：Redmi K60 Pro (`22127RK46C`) / `socrates` / SM8550 (`kalama`)
- **当前系统 / 槽位**：Android / HyperOS (`OS4.0` / `OS3.0.304.0.WMKCNXM`)，当前活跃槽位 `_a`
- **内存**：16GB RAM（`MemTotal: 15561420 kB`）
- **存储**：512GB UFS 4.0（4096B 逻辑扇区），`userdata` = `/dev/block/sda32`（`sda` 最后一个分区，约 462.4 GiB，`f2fs` + `inlinecrypt`）
- **屏幕面板**：`xiaomi 42 02 0a cmd mode dsc dsi panel`（`qcom,mdss_dsi_m11_42_02_0a_dsc_cmd`）
  - 分辨率与刷新率：`1440×3200 @ 60 / 90 / 120 Hz`
  - 模式：**Single-DSI + Command Mode + DSC 压缩**（`topology = [2, 2, 1]`，即 2 LM + 2 DSC + 1 INTF，`bpp = 30`，TE 引脚同步）
  - `splash_region`：`0xB8000000 - 0xBAB00000`（43 MiB，与小米平板 6S Pro `sheng` 完全一致）
- **触控 / 指纹**：Goodix Berlin `GT9916`（`spi0.0` `xiaomi,m11-spi` 15MHz + I2C `0x5d`，`irq-gpio=25`，`reset-gpio=24`）+ Goodix 屏下指纹
- **Wi-Fi / 蓝牙**：Qualcomm **WCN7850 (`kiwi`)**，挂在 PCIe0 (`0x1c00000`, `0000:01:00.0`, `17cb:1107`)
- **USB / DP**：`dwc3@a600000`，但设备树中 `qcom,dp_display@ae90000` 为 **`disabled`**（不支持 DP Alt-Mode 外接视频输出）
- **音频**：`wcd938x` Codec + 2× Cirrus `cs35l41`（I2C2 `0x40` / `0x42`）
- **PMIC**：`pmk8550` + `pm8550` + `pm8550b` + `pm8550ve_f` + `pm8550vs`
- **GPU / VPU 固件**：`a740_sqe.fw`、`gmu_gen70200.bin`、`a740_zap.*`、`vpu30_4v.mbn`、`miriskm.*`、`adsp.*`、`cdsp.*`

## 2. 16GB MemoryMap 关键差异（已避开一个必崩坑）

与 `SharkyWoA/UEFI-sheng` 对比：
- **低 4GB 保留区高度重合**：`hyp (0x80000000)`、`SMEM (0x81d00000)`、`PIL/MPSS/ADSP/CDSP`、`splash_region (0xB8000000, 43 MiB)`、`qtee (0xd8300000)`、`hwfence (0xe6440000)`、`llcc_lpi (0xff800000)` 地址几乎逐字节一致。
- **高地址 16GB Bank 关键空洞**：
  - `socrates` 实测 RAM 段：
    - `0x880000000 - 0x8b8700000`（903 MiB）
    - **空洞**：`0x8b8700000 - 0x8b8900000`（2 MiB）及 `0x8ba700000 - 0x8c0000000`（89 MiB）
    - `0x8c0000000 - 0xc00000000`（13 GiB = 5 GiB + 8 GiB）
  - `UEFI-sheng` 的 `DRAM bank 1 low` 写到 `0x8b9d00000` / `0x8bb300000`，如果直接套用到 K60 Pro 会撞上 `0x8b8700000` 空洞触发同步外部中止（Synchronous External Abort）。移植 `MemoryMapLib.c` 时把 `bank 1 low` 截断在 `0x38700000`（`0x8b8700000`）即可解决。

## 3. 与 `SharkyWoA-sheng` 逐模块复用率与难度评估

| 模块 | K60 Pro (`socrates`) | `SharkyWoA-sheng` 对比 | 移植难度 | 说明 |
|---|---|---|---|---|
| **UFS / 分区双启动** | UFS 4.0，`sda32` 末端 | 同源 SM8550 UFS | ★☆☆☆☆（低） | `sda32` 是 `sda` 最后一个分区，清空 data 时缩 100GB 非常干净 |
| **UEFI + 16G MemoryMap** | 16G 高地址有 `0x8b8700000` 空洞 | `UEFI-sheng` 已支持动态 FDT 扩到 `0xC00000000` | ★★☆☆☆（较低） | 基于 `UEFI-sheng` 改内存表+面板分辨率，重点避开 `0x8b8700000` 空洞 |
| **GPU 3D 核心 + UMD** | Adreno 740 (`a740_sqe` / `gmu_gen70200`) | 完全同款 | ★★☆☆☆（较低） | `hw.c`/`msm.c`/`a740_sched.c` + Mesa Turnip/DXVK/vkd3d 几乎直接复用 |
| **显示扫描输出 (`disp.c`)** | **1440×3200 Single-DSI Command Mode + DSC (2:2:1) OLED** | 3048×2032 Dual-DSI Video Mode IPS + KTZ8866 | ★★★★☆（高） | **核心难点**。需把 `disp.c` 改为 Command Mode（`CTL_FLUSH` + `CTL_START` + TE 同步）、单 DSI DSC 管线，以及 MIPI DCS 背光控制；前期可先借用 XBL Continuous Splash 跑通画面 |
| **Wi-Fi 7 / 蓝牙** | PCIe0 WCN7850 (`17cb:1107`) + `bt_kiwi` | 完全同款 | ★★☆☆☆（较低） | `QcomWcn7850` 同源，主要核对 ACPI 中 PCIe0 供电/复位 GPIO |
| **USB 控制器** | `dwc3@a600000`，**无 DP Alt-Mode** | `dwc3@a600000` + PS5169 DP | ★★☆☆☆（较低） | `QcomUsb` 可复用基础 USB 角色，直接裁掉 `dp.c` 外接显示器逻辑 |
| **触控屏** | Goodix Berlin `GT9916` (SPI/I2C) | Novatek `NT36532E` | ★★★☆☆（中） | 需另写或移植 Goodix Berlin KMDF HID 驱动；调试初期可用 USB OTG 键鼠 |
| **视频硬解 (`QcomIris`)** | SM8550 Iris VPU (`vpu30_4v` / `miriskm`) | 完全同款 | ★★☆☆☆（较低） | 固件与硬件同源，高度可复用 |
| **音频** | `wcd938x` + 2× `cs35l41` | `wcd938x` + 6× `cs35l43` | ★★★☆☆（中） | Codec 同款，但功放由 `cs35l43` 变为 `cs35l41`，需适配功放寄存器与 ADSP 拓扑 |
| **电源 / 电池 / 按键** | `pm8550` 套片 + `pmic_glink` | 同源 PMIC 套片 | ★★☆☆☆（较低） | `QcomPower` / `SM8550Perf` 高比例复用，按键 GPIO 微调 |

## 4. 建议推进路线

1. **阶段 0（现在就能做）**：备份完成后，在 Recovery 里备份原始 GPT 与关键分区，把 `sda32 (userdata)` 末端一次性缩掉 100GB 并格式化，恢复安卓日用。
2. **阶段 1（点亮 UEFI + 进 WinPE / Windows 基本显示）**：基于 `UEFI-sheng` 制作 `UEFI-socrates`，修正 `0x8b8700000` 空洞与 `1440×3200` framebuffer（复用 XBL 在 `0xB8000000` 的连续显示），配 OTG 键鼠先把 Windows 11 ARM64 跑进桌面。
3. **阶段 2（解锁网络与基础外设）**：核对 ACPI GPIO，拉起 `SM8550Perf`、`QcomUsb`、`QcomWcn7850`（Wi-Fi 7）、`QcomPower`。
4. **阶段 3（攻克 `Adreno740-KMD` 内屏 Command Mode + DSC）**：保留 `hw.c`/`msm.c` 与四件套 UMD，改造 `disp.c` / `mdp_scanout.h` 让 DPU9 在 Command Mode 下通过 `CTL_START` + TE 刷新画面，再补 Goodix `GT9916` 触控与 `cs35l41` 音频。

# SM8550-WoA-Camera

[English](README.md) | **简体中文**

> 面向 **高通骁龙 8 Gen 2（SM8550 / Titan 780 CAMSS）** 的开源 **Windows 11 ARM64 原生四摄驱动与 Media Foundation 虚拟相机框架**，已在 **Redmi K60 Pro (`socrates`)** 实机全链路验证通过。
>
> 架构：**超薄内核 WDM HAL (`K60CamHal.sys`) → 4 线程分块 Soft-ISP v2 + Auto-HDR LTM + 3A/CDAF (`K60CamSource.dll`) → Windows 11 原生 `FrameServer` 双 Pin 虚拟相机（实时预览录像 + 高像素独立拍照流）**。

[![SoC](https://img.shields.io/badge/SoC-SM8550%20%2F%20Titan%20780%20CAMSS-red)]()
[![OS](https://img.shields.io/badge/OS-Windows%2011%20ARM64-blue)]()
[![Cameras](https://img.shields.io/badge/Cameras-四摄满帧%2030FPS%20%2B%2012.6MP%20拍照-brightgreen)]()
[![License](https://img.shields.io/badge/License-BSD--2--Clause--Patent-orange)]()

---

## 四摄实机验证状态（Redmi K60 Pro / SM8550）

| 序号 | Windows 相机名称 | 物理传感器 | 原始采集 / 物理链路 | 预览/录像流 (NV12) | 独立拍照流 (`PINNAME_IMAGE`) | 实测帧率 | 3A / 硬件控制 |
| :---: | :--- | :--- | :--- | :--- | :--- | :---: | :--- |
| 0 | `Redmi K60 Pro Rear Main (IMX800)` | Sony IMX800 (50MP→12.6MP) | `4096×3072` RAW10, 3-Trio 3.0 Gsps C-PHY (`CSIPHY5`), `CCI0 m0 @0x10` | `720×1280` / `1080×1920` / `768×1024` | **`3072×4096` (12.6MP 4:3)** / `2304×4096` (9.4MP 16:9) | **30.15 FPS** (720p)<br>**30.07 FPS** (1080p) | AE / AWB / LTM + **DW9825A VCM CDAF** + **PM8550 闪光/补光** |
| 1 | `Redmi K60 Pro Front (OV16A1Q)` | OmniVision OV16A1Q (16MP) | `2304×1728` RAW10, 4-lane D-PHY (`CSIPHY4`), `CCI2 m0 @0x10` | `1280×720` / `1920×1080` / `1024×768` | **`2304×1728` (4.0MP 4:3)** / `2304×1296` (3.0MP 16:9) | **30.75 FPS** (720p)<br>**30.09 FPS** (1080p) | AE / AWB / LTM + 人脸追踪测光 ROI |
| 2 | `Redmi K60 Pro Rear Ultra-Wide (OV08D10)` | OmniVision OV08D10 (8MP) | `3264×2448` RAW10, 2-lane D-PHY (`CSIPHY2`), `CCI0 m1 @0x36` | `720×1280` / `1080×1920` / `768×1024` | **`2448×3264` (8.0MP 4:3)** / `1836×3264` (6.0MP 16:9) | **30.06 FPS** | AE / AWB / LTM + **PM8550 闪光/补光** |
| 3 | `Redmi K60 Pro Rear Macro (OV02B10)` | OmniVision OV02B10 (2MP) | `1600×1200` RAW10, 1-lane D-PHY (`CSIPHY3`), `CCI1 m0 @0x3C` | `720×1280` / `768×1024` | **`1200×1600` (2.0MP 4:3)** / `900×1600` (1.4MP 16:9) | **30.04 FPS** | AE / AWB / LTM + **PM8550 闪光/补光** |

### 核心特性
- **四摄满血 30 FPS（含 1080p 零撕裂录像）**：内核开机预占 **36-bit 物理地址 (`< 64 GB`) 3×15 MB 常驻硬件三缓冲 (`slots=3`)**，杜绝长开机内存碎片化与画面撕裂；用户态 4 线程 L1/L2 Cache 分块 Soft-ISP 跑满 30 FPS。
- **高像素独立拍照流（~0.30 s 极速快门）**：独立 `PINNAME_IMAGE` Pin 支持 **12.6MP / 8MP / 4MP / 2MP** 4 帧 ZSL RAW10 堆栈降噪拍照，切换拍照不重启预览流。
- **实时 Soft-ISP v2 + Auto-HDR LTM + 3A 对焦**：
  - 2×2 Bayer 超采样、3×3 CCM 色彩矩阵、sRGB 曲线、2-pass 保边 UV 降噪；
  - 实时 24×18 网格局部色调映射（Auto-HDR LTM）智能提亮暗部；
  - 滞回高光保护 AE、抗绿偏 AWB + 中性高光滚降，以及防抽风极速爬山 CDAF 对焦（`0.55~0.82 s`）。
- **10/10 Windows 11 原生扩展控制**：
  - 完整解锁系统相机专业模式滑块（白平衡 / 手动对焦 / ISO / 快门速度 / 曝光补偿 EV）、点按对焦与点按测光 ROI、人脸追踪测光；
  - 原生 **PM8550 SPMI v7 闪光灯与录像补光灯**，内核硬限流与硬件安全计时器（`TORCH <= 300 mA`、`STROBE <= 1000 mA`、安全定时 `<= 1000 ms`，关流/卸载自动熄灭）。
- **冷重启方向持久化**：通过 `MFCreateVirtualCamera::AddProperty` 将 `_PLD`（后置 `90°`、前置 `0°`）写入系统持久库，冷重启与 `FrameServer` 重载后四摄方向与比例均保持正立。
- **全生态应用兼容**：系统自带 Windows 相机、微信、浏览器（WebRTC）、OBS、会议软件等即插即用。

---

## 系统架构

```text
Windows 11 相机 / 微信 / 浏览器 / OBS
              │
   Windows 11 FrameServer (svchost -k Camera)
              │  (4 颗 System+AllUsers 虚拟相机，双 Pin: 预览录像 + 独立拍照)
    K60CamSource.dll (ARM64 COM MediaSource)
      ├── 4 线程分块 Soft-ISP v2 + 24×18 Auto-HDR LTM
      ├── 4 帧 ZSL RAW10 堆栈拍照降噪 (~0.30 s 快门)
      └── AE / AWB / CDAF + 10/10 扩展控制与异步事件通知
              │  (IOCTL: START / STOP / WAIT_FRAME / SET_CTRL / FLASH_CTRL)
      K60CamHal.sys (超薄内核 WDM HAL, AUTO_START)
              │  (MMIO / CCI I2C / SPMI v7 PMIC / CAMCC / CSIPHY / CSID / IFE-Lite0)
   SM8550 Titan 780 CAMSS + 四摄 + DW9825A VCM + PM8550 MVFlash
```

更底层的寄存器、时钟、DMA、IMX800 `CCIF_VIOLATION` 根治方案与移植要点请参阅 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)。

---

## 目录结构

```text
SM8550-WoA-Camera/
├── certs/                        # 仅包含测试签名公钥证书 (socrates_test.cer)，不含私钥
├── docs/
│   └── ARCHITECTURE.md           # 硬件架构、36-bit 三缓冲、SPMI 闪光灯与 _PLD 技术文档
├── src/
│   ├── K60CamHal.c               # 内核 WDM HAL（供电/时钟/CCI/36-bit 三缓冲/看门狗/VCM/闪光灯）
│   ├── k60camhal_ioctl.h         # 内核与用户态共享 IOCTL 契约
│   ├── k60cam_camss.h            # SM8550 CAMSS / CSIPHY / CSID / IFE-Lite0 / CCI / CAMCC 寄存器定义
│   ├── k60camhal_cli.c           # 内核 HAL 独立调试工具（status / capture / flash / af-sweep）
│   ├── *_factory_regs.h          # 四摄 19.2 MHz 寄存器初始化序列（IMX800 / OV16A1Q / OV08D10 / OV02B10）
│   ├── K60CamSource.cpp/.def     # Windows 11 ARM64 COM 虚拟相机 DLL（双 Pin + 10/10 扩展控制）
│   ├── k60cam_isp.h              # 4 线程 Soft-ISP v2 + Auto-HDR LTM + AE/AWB/CDAF + 4 帧 ZSL 拍照
│   ├── k60cam_mf_defs.h          # MFCreateVirtualCamera / PINNAME_IMAGE / 扩展控制 ABI 定义
│   └── k60cam_reg.cpp            # 虚拟相机注册/卸载、持久化 _PLD 写入、帧率与扩展控制自检工具
├── build/
│   ├── build_hal.sh              # 交叉编译 K60CamHal.sys + k60camhal_cli.exe
│   └── build_vcam.sh             # 交叉编译 K60CamSource.dll + k60cam_reg.exe
└── tools/
    ├── Install-K60Camera.ps1     # Windows 11 ARM64 一键安装脚本
    ├── Uninstall-K60Camera.ps1   # 一键干净卸载脚本
    └── Verify-K60Camera.ps1      # 驱动状态、_PLD、扩展控制与帧率自检脚本
```

---

## 快速安装指南（Windows 11 ARM64）

> ⚠️ **前置条件与声明**：
> - Windows 11 ARM64 需开启测试签名模式（管理员运行 `bcdedit /set testsigning on` 后重启一次）；
> - 需配合支持 `apps-smmu` 相机 IFE Bypass 映射的 SM8550 UEFI（如 Redmi K60 Pro `socrates` UEFI）；
> - 本仓库仅包含**开源代码与公开测试证书**，不包含任何高通/厂商闭源二进制或私钥。

1. 从 [GitHub Releases](https://github.com/Huajidows/SM8550-WoA-Camera/releases) 下载并解压 `SM8550-WoA-Camera-v1.0.0-arm64.zip`。
2. 在解压目录打开 **管理员 PowerShell**，执行一键安装：
   ```powershell
   Set-ExecutionPolicy Bypass -Scope Process -Force
   .\Install-K60Camera.ps1
   ```
   脚本将自动导入公钥证书 `socrates_test.cer`、部署二进制到 `C:\K60CamHal\`、注册 `K60CamHal` 开机自启服务并持久化注册全部 4 颗虚拟相机（后置 `90°`、前置 `0°`）。
3. **重启一次手机**，让 `K60CamHal` 在开机早期预占 `3×15 MB` 连续物理内存（`slots=3`），重启后直接打开 Windows 11 **「相机」** 即可使用！

### 自检与卸载
```powershell
# 运行一键健康自检（检查 slots=3、四摄枚举、_PLD 与 10/10 扩展控制）
.\Verify-K60Camera.ps1

# 附带运行主摄 1080p 帧率压测
.\Verify-K60Camera.ps1 -Bench1080

# 干净卸载
.\Uninstall-K60Camera.ps1
```

---

## 从源码交叉编译（Linux）

需准备 `clang` (18+)、`lld-link`、`llvm-mingw`（`aarch64-w64-mingw32-clang/clang++`）、Windows WDK `10.0.26100.0` 头文件与库，以及可选的 `osslsigncode` 测试签名证书：

```bash
# 编译内核 HAL 与 CLI
WDK_DIR=/path/to/wdk SIGN_CERT=/path/to/cert.pem SIGN_KEY=/path/to/cert.key \
  bash build/build_hal.sh

# 编译虚拟相机 COM DLL 与注册工具
MINGW_CXX=/path/to/aarch64-w64-mingw32-clang++ SIGN_CERT=/path/to/cert.pem SIGN_KEY=/path/to/cert.key \
  bash build/build_vcam.sh
```

---

## 开源协议

本项目基于 [BSD-2-Clause-Patent](LICENSE) 协议开源。

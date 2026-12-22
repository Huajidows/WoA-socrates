# WoA-socrates — Windows 11 ARM64 for Redmi K60 Pro (SM8550 / Snapdragon 8 Gen 2)

> **Redmi K60 Pro (`socrates`)** Windows 11 ARM64 整机移植仓库：包含 UEFI/ACPI、GPU、触摸、音频/ADSP、电源电池、传感器、性能调度，以及基于 **MBBCx 1.0 + NetAdapterCx 2.4 + MBIMEx 2.0 + IPA v5.5** 的原生 5G NR SA 双卡热插拔蜂窝驱动。

[![Platform](https://img.shields.io/badge/SoC-Snapdragon%208%20Gen%202%20(SM8550)-red)]()
[![OS](https://img.shields.io/badge/OS-Windows%2011%20ARM64%2024H2%2F25H2-blue)]()
[![Modem](https://img.shields.io/badge/Cellular-5G%20NR%20SA%20%2F%20MBBCx%20%2F%20Dual--SIM-brightgreen)]()

> **🚀 推荐安装方式：AI Agent 自动化安装**
> - 🤖 **一键复制 Agent 自动化安装提示词**：[`docs/AGENT_AUTO_INSTALL_PROMPT.md`](docs/AGENT_AUTO_INSTALL_PROMPT.md)（复制给 Antigravity / Claude Code / Codex 等代理，自动完成微软官方 ARM64 ISO 拉取、关键分区备份、固件提取、4Kn VHDX 离线预装驱动 + ADB 流式直写与 5G 验收）
> - 📖 **手动完整安装教程（含重分区 / 还原分区 / 双启动菜单合成）**：[`docs/INSTALL_GUIDE.md`](docs/INSTALL_GUIDE.md)

---

## 硬件适配状态（Hardware Status）

| 子系统 | 驱动 / 组件 | 状态 | 实机验证备注 |
| :--- | :--- | :---: | :--- |
| **UEFI / ACPI** | `UEFI-socrates-v0.7-safe8g-windows.img` / `SSDT_Socrates.asl` | ✅ 可用 | 独立冷启 Windows，8G 安全兜底兼容 8G/12G/16G（动态 FDT 满血识别），支持与 Android 无缝切换 |
| **GPU / 显示** | `Adreno740` (D3D11/D3D12/GL/Vulkan) | ✅ 可用 | 120Hz OLED、硬件加速、高帧率串流与节点遥测调度修复 |
| **5G 蜂窝基带** | `SocratesModem.sys` + `SocratesNet.sys` (MBBCx 1.0) | ✅ 可用 | 原生 Windows 11 **5G** 图标、5G NR SA/LTE、双卡切换（SIM 1 ↔ SIM 2）、热插拔检测、IPA v5.5 零拷贝通道、100% 内存 RMTFS/TFTP（**零 UFS NV 写入**） |
| **触摸屏** | `GoodixBerlinTouch.sys` | ✅ 可用 | SPI Goodix Berlin 多点触控 |
| **音频 / ADSP** | `SocratesAdsp.sys` + `QcomAudio.sys` | ✅ 可用 | ADSP 启动、扬声器/音频通路、`\Callback\SocratesModemIpcc` 共享中断桥接 |
| **传感器** | `QcomSensors.sys` | ✅ 可用 | 3D 加速度计自动旋转 + 环境光传感器（ALS） |
| **电源 / 电池** | `QcomPower.sys` | ✅ 可用 | 实时电量/剩余时间修正、扩容电池满充容量识别 |
| **性能 / 温控** | `SM8550Perf.sys` | ✅ 可用 | 联动 Windows 电源模式动态调节频率/温控墙 |
| **USB** | `QcomUsb.sys` | ✅ 可用 | USB 控制器正常工作 |
| **蓝牙** | `QcomBt7850.sys` | ✅ 可用 | FastConnect 7800 蓝牙 |
| **实体按键** | `ShengKeys.sys` | ✅ 可用 | 音量键 / 电源键 GPIO |
| **Wi-Fi 7** | FastConnect 7800 (`WCN7850`, `qcwlanhmt8380` `1.0.4458.2600`) | ✅ 可用（需单独获取） | 微软 WHQL 签名闭源驱动，可从 [SharkyWoA/UEFI-sheng Releases](https://github.com/SharkyWoA/UEFI-sheng/releases)（`QcomWcn7850Wifi`）或 [Microsoft Update Catalog](https://www.catalog.update.microsoft.com/Search.aspx?q=Qualcomm+FastConnect+7800) 获取；开源备选：[UniXNU/Ath12kWifi](https://github.com/UniXNU/Ath12kWifi) |

---

## 仓库目录结构

```text
WoA-socrates/
├── certs/                  # 仅包含测试签名公钥证书 (socrates_test.cer)，不含私钥
├── docs/                   # 硬件状态清单与 5G 基带架构说明
├── drivers/
│   ├── SocratesModem/      # 5G 基带常驻驱动 (SocratesModem.sys) + MBBCx 网卡 (SocratesNet.sys) + 单元测试
│   ├── GoodixBerlinTouch/  # Goodix Berlin SPI 触控驱动源码
│   ├── QcomUsb/            # USB 驱动源码
│   ├── SocratesAdsp/       # ADSP 加载驱动源码
│   └── SocratesAudio/      # 音频与 IPCC 回调共享驱动源码
├── tools/
│   ├── Install-SocratesDrivers.ps1   # Windows 11 一键导入测试证书 + 安装全部驱动 + 注册服务
│   ├── Extract-SocratesFirmware.py   # 从用户本机安卓通过 ADB 提取高通专有固件 (modem/adsp/ipa_fws)
│   └── Switch-CellularSim.ps1        # 便捷切换 SIM 1 / SIM 2 脚本
└── uefi/                   # socrates ACPI SSDT、PCIe DXE 补丁与 UEFI 构建脚本
```

---

## 快速安装指南（配合 GitHub Release 使用）

- ⭐ **推荐方式 — AI Agent 自动化安装**：直接打开 [`docs/AGENT_AUTO_INSTALL_PROMPT.md`](docs/AGENT_AUTO_INSTALL_PROMPT.md)，复制其中的提示词给支持终端的 AI 代理（如 Antigravity / Claude Code / Codex），在安全护栏内自动完成镜像拉取、备份、重分区确认、4Kn VHDX 离线预装驱动、ADB 流式直写与 5G 实机验收。
- 📖 **手动完整安装教程**：直接打开 [`docs/INSTALL_GUIDE.md`](docs/INSTALL_GUIDE.md)（包含从微软官方服务器拉取 ARM64 镜像、4Kn 重分区与原厂还原格式化、ADB 流式安装、双启动菜单合成及 Wi-Fi 7 驱动来源）。

> ⚠️ **声明与免责**：本仓库**不包含**任何高通专有闭源固件（`modem.mdt`、`adsp.mdt`、`ipa_fws.mdt` 等），也不包含任何个人设备 NV/EFS 数据或测试签名私钥。使用前请通过本仓库提供的脚本从**你自己的 Redmi K60 Pro 安卓系统**中提取固件。

### 1. 开启 Windows 测试签名模式
在手机 Windows 11（管理员终端）执行并重启一次：
```cmd
bcdedit /set testsigning on
```

### 2. 从本机安卓提取专有固件（在电脑上运行）
手机在 Android 下连接 USB 并开启 root/ADB，在电脑运行：
```bash
python tools/Extract-SocratesFirmware.py --out ./socrates_fw_extracted
```
将生成的 `socrates_modem/` 和 `socrates_adsp/` 目录拷贝至手机 Windows 的 `C:\Windows\System32\drivers\`。

### 3. 一键安装驱动包（在手机 Windows 11 管理员 PowerShell 运行）
解压 GitHub Release `v1.0.0` 中的 `WoA-socrates-v1.0.0-arm64.zip`（驱动包无改动），进入目录执行：
```powershell
Set-ExecutionPolicy Bypass -Scope Process -Force
.\Install-SocratesDrivers.ps1
```
安装完成后重启，从 Release **`v1.0.1`** 单独下载修复版 [`UEFI-socrates-v0.7-safe8g-windows.img`](https://github.com/Huajidows/WoA-socrates/releases/download/v1.0.1/UEFI-socrates-v0.7-safe8g-windows.img)（修复 8G/12G 静态兜底越界），通过 Fastboot 临时引导：
```bash
fastboot boot UEFI-socrates-v0.7-safe8g-windows.img
```
*(双启动用户请下载 `v1.0.1` 中的 [`SILICIUM_UEFI_socrates_v07_safe8g_dualboot.fd`](https://github.com/Huajidows/WoA-socrates/releases/download/v1.0.1/SILICIUM_UEFI_socrates_v07_safe8g_dualboot.fd) 与 [`BootShim.Dualboot.bin`](https://github.com/Huajidows/WoA-socrates/releases/download/v1.0.1/BootShim.Dualboot.bin)，配合 `tools/patch_socrates_dualboot.py` 用本机 `boot_a.img` 无损合成。)*

### 4. 双卡切换（SIM 1 ↔ SIM 2）
- 可直接在 Windows 11 **「设置 → 网络和 Internet → 蜂窝网络」** 顶部切换 SIM 卡；
- 或运行：
  ```powershell
  .\tools\Switch-CellularSim.ps1 -Slot 1   # 切至卡槽 1
  .\tools\Switch-CellularSim.ps1 -Slot 2   # 切至卡槽 2
  ```

---

## 安全与隐私设计原则（5G 基带）

- **零 UFS NV 写入**：`SocratesModem.sys` 的 RMTFS 与 TFTP 服务端完全基于内核内存镜像运行，不会向手机 UFS 的 `modemst1/modemst2/fsg/fsc` 分区写入任何字节，保障回切安卓基带/IMEI/校准数据绝对安全。
- **不暴露隐私卡号**：MBIM 层使用合成占位符标识卡槽，不在日志或仓库中记录真实 ICCID / IMSI / IMEI / 手机号。

---

## 致谢（Credits）

本项目基于并致敬以下开源 WoA 生态项目：
- [SharkyWoA](https://github.com/SharkyWoA)（`UEFI-sheng`、`Adreno740-KMD`、`QcomSensors`、`QcomAudio`、`QcomPower`、`SM8550Perf`）
- [UniXNU](https://github.com/UniXNU)（`uefi-sheng`、`Ath12kWifi`）
- Project Silicium / Mu-Qcom

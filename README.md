# WoA-socrates — Windows 11 ARM64 for Redmi K60 Pro (SM8550 / Snapdragon 8 Gen 2)

> **Redmi K60 Pro (`socrates`)** Windows 11 ARM64 整机移植仓库：包含 UEFI/ACPI、GPU（`Adreno740 v2.19.26.8` 含 1000-nit 硬件局部 HBM、平滑亮度渐变、全套 20:9/16:9 QSEED4 硬件缩放分辨率与原生 UMD 修复）、**Goodix 屏下光学指纹 Windows Hello（`GoodixFod v0.4.2.3`，1000-nit 硬件 LHBM + Modern Standby 自动恢复 + 锁屏静置零误报）**、硬件视频编解码（`QcomIris v2.7.0.0` GPU 零拷贝编码）、**低功耗双击亮屏与指纹区唤醒触控（`GoodixBerlinTouch v1.1.0.3`）**、音频/ADSP/真硬件电量计实时同步（`QcomAudio v2.5.4.0` + `QcomPower v2.1.10.0`，FreePPS + 全电量旁路供电）、传感器（ALS + 自动旋转）、性能调度（`SM8550Perf v2.3.5.0`）、实体键 HID 鼠标/组合键与长按滑动关机（`ShengKeys v2.4.2.0`）、**原生四摄 30 FPS + 12.6MP 拍照 + PM8550 闪光灯**，以及基于 **MBBCx 1.0 + NetAdapterCx 2.4 + MBIMEx 2.0 + IPA v5.5** 的原生 5G NR SA 双卡热插拔蜂窝驱动。

[![Platform](https://img.shields.io/badge/SoC-Snapdragon%208%20Gen%202%20(SM8550)-red)]()
[![OS](https://img.shields.io/badge/OS-Windows%2011%20ARM64%2024H2%2F25H2%2F26H2-blue)]()
[![Modem](https://img.shields.io/badge/Cellular-5G%20NR%20SA%20%2F%20MBBCx%20%2F%20Dual--SIM-brightgreen)]()
[![Camera](https://img.shields.io/badge/Camera-4%2F4%20Native%2030FPS%20%2B%2012.6MP%20%2B%20Flash-brightgreen)]()
[![Fingerprint](https://img.shields.io/badge/Windows%20Hello-Goodix%20FOD%201000--nit%20LHBM-brightgreen)]()
[![GPU](https://img.shields.io/badge/Adreno%20740-v2.19.26.8%20%2B%20Iris%20v2.7.0.0-blueviolet)]()

> **🚀 推荐安装方式：AI Agent 自动化安装**
> - 🤖 **一键复制 Agent 自动化安装提示词**：[`docs/AGENT_AUTO_INSTALL_PROMPT.md`](docs/AGENT_AUTO_INSTALL_PROMPT.md)（复制给 Antigravity / Claude Code / Codex 等代理，自动完成微软官方 ARM64 ISO 拉取、字节安全备份、全量固件提取、4Kn VHDX 离线预装驱动 + BCD GUID 修补 + ADB 流式直写与全硬件验收）
> - 📖 **手动完整安装教程（含重分区 / 还原分区 / 双启动菜单合成）**：[`docs/INSTALL_GUIDE.md`](docs/INSTALL_GUIDE.md)
> - 🛠️ **三大常见装机故障排错（ESP 簇数 / BCD `0xc000000e` / `extend filesystem`）**：[`docs/ESP-BCD-DISKPART-FIXES.md`](docs/ESP-BCD-DISKPART-FIXES.md)
> - 💾 **保留 Android 数据的免格式化缩容参考（进阶）**：[`docs/NO-FORMAT-SHRINK.md`](docs/NO-FORMAT-SHRINK.md)

---

## 硬件适配状态（Hardware Status）

| 子系统 | 驱动 / 组件 | 状态 | 实机验证备注 |
| :--- | :--- | :---: | :--- |
| **UEFI / ACPI** | `UEFI-socrates-v0.7-safe8g-windows.img`（通用默认）<br>`UEFI-socrates-v0.7-12g-experimental-windows.img`（实验性 12G） | ✅ 可用 | 本套 v0.7 UEFI 在 `socrates` 上使用 FD 内静态内存表：`safe8g` 兼容所有 8G/12G/16G 机型与各版本底包；鉴于官方系统已停更，另提供**实验性 12G 镜像**（**仅限 12G/16G 机型且要求已更新至官方最新停更底包**，实测 Windows 识别 12.0 GB / 约 10.51 GiB 可用；8 GB 机型严禁使用）。同步提供双启动 FD 与 `tools/patch-uefi-memmap.py` |
| **GPU / 显示** | `Adreno740 v2.19.26.8` (D3D11/D3D12/GL/Vulkan/OpenCL) | ✅ 可用 | 1440×3200 120Hz OLED、MPO3 直接翻转、UBWC 4.0、FurMark 实测 **80 → 103 FPS (+28.8%)**；内置 `TOPAZGPU_NR_SOCRATES_FOD_HBM (0x10F0)` **原厂 1000-nit 硬件局部 HBM (LHBM)**（修复亮屏后首次按压偶发全屏黑屏）、**OLED 平滑亮度渐变**，并新增 12 组 **DPU9 QSEED4 零拷贝硬件缩放分辨率**（含与安卓 FHD+ 同款的 20:9 等比例 `2400×1080` / `1080×2400` 及 `2560×1440`、`1920×1080`、`1280×720` 等，兼容独占全屏游戏与软件）；已补齐 `freedreno_icd.{aarch64,x86}.json` 与原生 D3D11/Turnip 串流修复 |
| **视频编解码** | `QcomIris.sys v2.7.0.0` + `WinQcomIrisMft.dll` | ✅ 可用 | SM8550 Iris v3 VPU（`ACPI\SHNG0008`），1080p120 HEVC Level 6.1 硬件编码：阶段 A 去拷贝/64B 字拷贝/WC DMA 实测 **3.02 ms（331 FPS）**，阶段 B Adreno740→VPU30 硬件零拷贝实测 **2.29 ms（437 FPS）**；安装脚本自动注册 64/32 位 COM MFT |
| **5G 蜂窝基带** | `SocratesModem.sys` + `SocratesNet.sys v3.0.2.0` (MBBCx 1.0) | ✅ 可用 | 原生 Windows 11 **5G** 图标、5G NR SA/LTE、双卡切换与 `ActiveSlot` 持久化、免切卡双槽零 PII 运营商识别、CMCC/CUCC 稳定重连、IPA v5.5 零拷贝、100% 内存 RMTFS/TFTP（**零 UFS NV 写入**）；独立仓库：[SM8550-WoA-Modem](https://github.com/Huajidows/SM8550-WoA-Modem) |
| **四摄原生相机** | `K60CamHal.sys` + `K60CamSource.dll` (Win11 Virtual Camera) | ✅ 可用 | 主摄 IMX800 / 前置 OV16A1Q / 超广角 OV08D10 / 微距 OV02B10 **全满帧 30 FPS（含 1080p）**、12.6MP/8MP/4MP/2MP 4 帧 ZSL 独立拍照（~0.30s 快门）、4 线程 Soft-ISP v2 + Auto-HDR LTM + CDAF、10/10 专业模式与 **PM8550 闪光/补光灯**、冷重启 `_PLD` 持久化；独立仓库：[SM8550-WoA-Camera](https://github.com/Huajidows/SM8550-WoA-Camera) |
| **触摸屏** | `GoodixBerlinTouch.sys v1.1.0.3` | ✅ 可用 | SPI Goodix Berlin GT9916 多点触控；新增息屏低功耗 `0xA6` 手势模式，原生支持**双击亮屏（`0xCC`）与指纹区按压唤醒（`0x46`，按真机 GT9916R 标定 `area>=4`、指纹区框与 60ms 连续帧防毛刺确认 + 800ms 息屏稳定期）**，经 `HID\GDIX9916&Col02` Modern Standby 唤醒并暴露 `\\.\GoodixTouch` 控制接口与注册表持久化 |
| **指纹 / Windows Hello** | `GoodixFod.sys v0.4.2.3` + `GoodixFodEngine.dll` + `GoodixFodOverlay.exe` | ✅ 可用 | Goodix 屏下光学（OFILM 模组，`gfsocrates` TA，由 `@WWK-QwQ` 贡献并联合优化）；联动 `Adreno740 v2.19.26.8` **原厂 1000-nit 硬件 LHBM 光斑**（按下 70ms 稳定后触发，自动适配全亮度区间与横竖屏）；具备 **Modern Standby (S0ix) 唤醒 `ldob9` 供电保活、两级传感器自恢复与锁屏无人静置零误报保护**、13 秒极速满录、一触秒解（媲美原生安卓）、删除后 TA 孤儿模板自动清理（单组上限 5 枚）；`Extract-SocratesFirmware.py` 已支持一键从本机无损提取 `gfsocrates.elf` 与 `goodix_persist/`；详见 [`drivers/GoodixFod/README.md`](drivers/GoodixFod/README.md) |
| **音频 / ADSP / 快充** | `SocratesAdsp.sys` + `QcomAudio.sys v2.5.4.0` | ✅ 可用 | ADSP 启动、双 CS35L41 扬声器/WCD9380 麦克风、FastRPC `sensorspd`、`\Callback\SocratesModemIpcc` 共享中断、FreePPS 快充与 `\\.\SocratesCharge` 全电量旁路供电 (`ForceBypass`)；**新增亮/息屏状态同步（`XM_PROP_FB_BLANK_STATE`）与 `XM_PROP_THERMAL_TEMP` 轮询，唤醒 ADSP `fg_monitor_work` 每 10~20 秒实时读取外置电量计并按原厂 `BATT_CAPACITY` 上报（兼容澎湃 1/2/3 各底包枚举偏移）** |
| **传感器** | `QcomSensors.sys v2.2.7.0` | ✅ 可用 | 3D 加速度计自动旋转 + 环境光传感器（ALS）；安装脚本自动调用 `tools/enable-socrates-sensors.ps1` 创建 `ROOT\QcomSensors` 节点（绕过 SSDT `_STA=0`） |
| **电源 / 电池** | `QcomPower.sys v2.1.10.0` | ✅ 可用 | 彻底解除单电芯套用双电芯 `FG1_RM/FCC` 的历史误差，与安卓原生电量 **1:1 实时对齐**（实测满电 100%、重启对比安卓零偏差、12W FurMark 烤机温度与剩余电量每 10~20 秒平稳实时刷新、完整兼容 5000 mAh 原装与 6000 mAh 扩容电池）；停充/旁路时原生同步「已接通电源，未充电」 |
| **性能 / 温控** | `SM8550Perf.sys v2.3.5.0` | ✅ 可用 | 同步上游 `ca1cb7e` 修复 EMA 过冲粘滞满频与 S0ix 深度休眠，支持 Prime X3 封顶与独立三档温控，完整保留 `\\.\SM8550Perf` 控制中心温控策略 ABI |
| **USB** | `QcomUsb.sys` | ✅ 可用 | USB 控制器正常工作 |
| **蓝牙** | `QcomBt7850.sys` | ✅ 可用 | FastConnect 7800 蓝牙（需通过提取脚本从本机获取 `qca/hmtbtfw20.tlv` & `hmtnv20.bin`） |
| **实体按键** | `ShengKeys.sys v2.4.2.0` | ✅ 可用 | 音量键/电源键 HID、支持 `\\.\ShengKeys` 无重启热映射、HID 鼠标集合 (`Col06`)、双向防误熄屏组合键（先按音量再按电源或先按电源再按音量均不误关屏），以及 **Collection 7 原生 4 秒长按电源键滑动关机（`SlideToShutDown.exe`）** |
| **Wi-Fi 7** | FastConnect 7800 (`WCN7850`, `qcwlanhmt8380` `1.0.4458.2600`) | ✅ 可用（需单独获取） | 微软 WHQL 签名闭源驱动，可从 [SharkyWoA/SharkyWoA-sheng Releases](https://github.com/SharkyWoA/SharkyWoA-sheng/releases)（`dist/drivers/QcomWcn7850Wifi/`）或 [Microsoft Update Catalog](https://www.catalog.update.microsoft.com/Search.aspx?q=Qualcomm+FastConnect+7800) 获取；开源备选：[UniXNU/Ath12kWifi](https://github.com/UniXNU/Ath12kWifi) |

---

## 仓库目录结构

```text
WoA-socrates/
├── certs/                  # 仅包含测试签名公钥证书 (socrates_test.cer / winsheng_test.cer)，不含私钥
├── docs/
│   ├── AGENT_AUTO_INSTALL_PROMPT.md  # AI Agent 自动化安装提示词（推荐）
│   ├── INSTALL_GUIDE.md              # 手动完整安装、重分区、还原与双启动教程
│   ├── ESP-BCD-DISKPART-FIXES.md     # ESP -s 1 / BCD 0xc000000e / extend filesystem 排错指南
│   ├── NO-FORMAT-SHRINK.md           # 保留 Android 数据的免格式化 F2FS 缩容参考（进阶）
│   └── PORTING_AUDIT.md              # 移植核查记录
├── drivers/
│   ├── Adreno740/          # Adreno 740 KMD 源码 (v2.19.26.8, 含 socrates OLED/1000-nit LHBM、平滑亮度渐变、QSEED4 缩放分辨率与 P1 UMD 补丁)
│   ├── QcomIris/           # SM8550 Iris v3 VPU 编解码 KMD + WinQcomIrisMft 源码 (v2.7.0.0)
│   ├── SM8550Perf/         # SM8550 频率/温控调度驱动源码 (v2.3.5.0)
│   ├── QcomPower/          # 电源电池驱动 (v2.1.10.0) 与实体键 ShengKeys 驱动源码 (v2.4.2.0)
│   ├── K60Camera/          # 原生四摄驱动 (K60CamHal.sys + K60CamSource.dll + Soft-ISP v2 + PM8550 闪光灯)
│   ├── SocratesModem/      # 5G 基带常驻驱动 (SocratesModem.sys) + MBBCx 网卡 (SocratesNet.sys v3.0.2.0)
│   ├── GoodixBerlinTouch/  # Goodix Berlin SPI 触控与双击/指纹区低功耗唤醒驱动源码 (v1.1.0.3)
│   ├── GoodixFod/          # Goodix 屏下光学 Windows Hello 指纹栈源码 (v0.4.2.3: WBDI + WBF 引擎 + LHBM FOD 覆盖层)
│   ├── QcomUsb/            # USB 驱动源码
│   ├── SocratesAdsp/       # ADSP 加载驱动源码
│   └── SocratesAudio/      # 音频、FastRPC、FreePPS、全电量旁路供电与 ADSP 真硬件电量计同步驱动源码 (v2.5.4.0)
├── tools/
│   ├── Install-SocratesDrivers.ps1   # 一键部署提取固件 + 导入证书 + 安装全套驱动（含 Iris MFT / 5G / 四摄 / 传感器 / 屏下指纹）
│   ├── Install-GoodixFod.ps1         # 安装 GoodixFod 指纹栈（WBDI + WBF 引擎 + FOD 覆盖层；由一键安装脚本调用）
│   ├── Extract-SocratesFirmware.py   # 字节安全从本机安卓提取全部闭源固件（modem/modem_dtb/modem_pr/nv_ro/adsp/adsp_dtb/sensors/GPU/BT/VPU/Goodix FOD TA+校准）
│   ├── enable-socrates-sensors.ps1   # 创建 ROOT\QcomSensors 节点并绑定 QcomSensors.sys（激活 ALS + 自动旋转）
│   ├── Prepare-OfflineWinRM.py       # 离线预配置本地子网 WinRM（及可选预制本地管理员 Unattend.xml，首登自动清理明文）
│   ├── Enable-WinRM.ps1 / Disable-WinRM.ps1  # 便捷开启/关闭本地子网 WinRM 远程调试
│   ├── patch-bcd.py                  # 修补电脑端 bcdboot 生成的 BCD device GUID 指向手机 GPT（根治 0xc000000e）
│   ├── read-phone-gpt-guids.py       # 只读解析手机 GPT 头磁盘 GUID 与各分区 GUID
│   ├── stream_win11.py               # 电脑端 4Kn VHDX 裸分区 gzip 流式直写脚本
│   ├── patch_socrates_dualboot.py    # 无损合成单槽双启动菜单镜像
│   ├── patch-uefi-memmap.py          # UEFI FD/Boot 镜像静态 DRAM 内存表调整工具（进阶）
│   ├── Install-K60Camera.ps1 / Uninstall-K60Camera.ps1 / Verify-K60Camera.ps1
│   └── Switch-CellularSim.ps1        # 便捷切换 SIM 1 / SIM 2 脚本
└── uefi/                   # socrates ACPI SSDT、PCIe DXE 补丁与 UEFI 构建脚本
```

---

## 快速安装指南（配合 GitHub Release `v1.3.1` 使用）

- ⭐ **推荐方式 — AI Agent 自动化安装**：直接打开 [`docs/AGENT_AUTO_INSTALL_PROMPT.md`](docs/AGENT_AUTO_INSTALL_PROMPT.md)，复制提示词给支持终端的 AI 代理即可全自动完成安全安装与验收。
- 📖 **手动完整安装教程**：直接打开 [`docs/INSTALL_GUIDE.md`](docs/INSTALL_GUIDE.md)。

> ⚠️ **声明与隐私警示**：
> - 本仓库及 Release **不包含**任何高通/汇顶专有闭源固件（`modem.mdt`、`adsp.mdt`、`gmu_gen70200.bin`、`a740_sqe.fw`、`a740_zap.mbn`、`hmtbtfw20.tlv`、`vpu30_4v.mbn`、`gfsocrates.elf` 等），也不包含个人设备 NV/EFS/校准数据或测试签名私钥。请使用 `tools/Extract-SocratesFirmware.py` 直接从**你自己的 Redmi K60 Pro 安卓系统**提取。
> - **请切勿将提取得到的 `socrates_fw_extracted/` 目录或分区备份发送给他人，严禁二次打包上传至公开网盘、论坛或代码仓库！** 其中除专有闭源固件外，还包含携带本机 IMEI、射频校准、传感器标定及指纹光学标定等个人设备敏感数据的 `nv_ro/`（`modemst1/2`、`fsg`、`fsc`）、`socrates_persist/` 与 `goodix_persist/`，请严格限于个人本机离线保存与使用。

### 1. 开启 Windows 测试签名模式
```cmd
bcdedit /set testsigning on
```

### 2. 从本机安卓提取全部专有固件（在电脑上运行）
手机在 Android 下连接 USB 并开启 Root/ADB，在电脑运行：
```bash
python tools/Extract-SocratesFirmware.py --out ./socrates_fw_extracted
```
脚本将自动提取全部 7 组固件/校准数据（`socrates_modem/`、`socrates_adsp/`、`socrates_persist/sensors/`、`adreno740/`、`qca/`、`WinShengFw/`，以及 Windows Hello 屏下指纹所需的 **`gfsocrates.elf` + `goodix_persist/`**）。将 `socrates_fw_extracted\` 放在解压后的驱动包同级目录下，`Install-SocratesDrivers.ps1` 会自动全部部署到 `C:\Windows\System32\drivers\` 并执行 20 项完整性自检（同时自动保留已有指纹模板 `goodix_state\`）。

### 3. 一键安装驱动包（在手机 Windows 11 管理员 PowerShell 运行）
解压 GitHub Release **`v1.3.1`** 中的 `WoA-socrates-v1.3.1-arm64.zip`，进入目录执行：
```powershell
Set-ExecutionPolicy Bypass -Scope Process -Force
.\Install-SocratesDrivers.ps1
```
安装完成后重启，按机型选择 UEFI 镜像通过 Fastboot 临时引导：
```bash
# 通用安全默认（8G / 12G / 16G 全部可用，不挑底包版本）
fastboot boot uefi/UEFI-socrates-v0.7-safe8g-windows.img

# 实验性 12G 镜像（仅限 12G/16G 机型，且要求已刷入官方停更最新底包；8G 机型严禁使用！）
fastboot boot uefi/UEFI-socrates-v0.7-12g-experimental-windows.img
```
*(双启动用户请配合 `tools/patch_socrates_dualboot.py`、`uefi/BootShim.Dualboot.bin` 及对应 `safe8g` 或 `12g_experimental` 双启动 FD 无损合成。)*

### 4. 双卡切换（SIM 1 ↔ SIM 2）
- 直接在 Windows 11 **「设置 → 网络和 Internet → 蜂窝网络」** 顶部切换 SIM 卡；
- 或运行 `.\tools\Switch-CellularSim.ps1 -Slot 1` / `-Slot 2`。

---

## 已知问题与待修复项（Known Issues & Roadmap）

以下功能与边界场景仍在持续完善中，使用前请知悉：

1. **蜂窝通信范围**：目前 5G/4G 双卡移动数据上网已稳定可用，蜂窝短信（SMS）与语音通话功能尚待进一步开发。
2. **高分辨率无线串流**：硬件编码串流在 `1080p @ 120/144fps` 下运行流畅稳定；切换至 `2K` 及更高分辨率时可能出现画面闪烁或掉帧现象，正在排查定位中。
3. **Windows 夜间模式掉帧**：开启系统内置“夜间模式”后会出现明显帧率骤降，该问题源于上游 GPU 显示管线驱动，需等待上游与后续版本协同修复。
4. **专属控制面板**：Redmi K60 Pro 专属设备控制面板仍在开发与真机联调阶段，暂未随本版驱动整合包捆绑提供。
5. **自动识别可用内存容量**：当前 v0.7 UEFI 仍依赖静态内存映射表，需按机型与底包选用对应内存规格的引导镜像（通用 `safe8g` 或实验性 `12g`）；通过 SMEM/FDT 实现单镜像自动识别 8 GB / 12 GB / 16 GB 完整运存仍在开发中。
6. **不同内存规格适配**：当前完成度与稳定性验证最充分的机型为 **Redmi K60 Pro 冠军版（16 GB RAM）**；8 GB / 12 GB 等其他内存配置正逐步跟进完善（含本次提供的实验性 12G 镜像），实际使用中仍可能遇到兼容性差异，欢迎提交 Issue 反馈日志或发起 PR 协助适配。
7. **不同批次/供应商硬件差异**：如您的设备因出厂批次或供应链差异采用了不同规格的屏幕面板、触控芯片等元器件，导致部分驱动无法正常工作，欢迎附上设备硬件 ID 与日志向作者反馈，以便后续补充支持。

---

## 安全与隐私设计原则（5G 基带）

- **零 UFS NV 写入**：`SocratesModem.sys` 的 RMTFS 与 TFTP 服务端完全基于内核内存只读镜像运行，绝不向手机 UFS 的 `modemst1/modemst2/fsg/fsc` 分区写入任何字节。
- **不暴露隐私卡号**：MBIM 层与 `socrates_modem_ctl` 均不输出或记录真实 ICCID / IMSI / IMEI / 手机号。

---

## 致谢（Credits）

本项目基于并致敬以下开源 WoA 生态项目与社区贡献者：
- [SharkyWoA](https://github.com/SharkyWoA)（`UEFI-sheng`、`Adreno740-KMD`、`Adreno740-D3D11-DXVK`、`Adreno740-UMD-Mesa`、`QcomIris`、`QcomSensors`、`QcomAudio`、`QcomPower`、`SM8550Perf`）
- [UniXNU](https://github.com/UniXNU)（`uefi-sheng`、`Ath12kWifi`、`f2fs-shrink`）
- Project Silicium / Mu-Qcom
- 特别鸣谢 **@WWK-QwQ** 贡献 PR #1 完整的 `GoodixFod` 屏下光学指纹 Windows Hello 驱动栈（WBDI 内核驱动、WBF 引擎适配器、FOD 光斑覆盖服务及 TA 孤儿模板清理逻辑），奠定了 K60 Pro 原生 Windows Hello 屏下指纹的核心基础。
- 特别鸣谢 **@懿念QwQ** 在真机从零安装排查中提供的修正包反馈，协助定位并完善了 `freedreno_icd` 清单缺失、全量固件提取、ESP `-s 1`、BCD GUID 修补、`extend filesystem`、`ROOT\QcomSensors` 节点激活、免格式化缩容文档及最新底包实验性 12G UEFI 适配。
- 特别鸣谢 **@小铁柱** 提供 12 GB 运存规格机型的内存布局表数据，为 12 GB 内存适配与边界验证提供了重要参考依据。

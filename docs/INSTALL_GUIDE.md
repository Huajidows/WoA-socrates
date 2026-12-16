# Redmi K60 Pro (`socrates`) Windows 11 ARM64 完整安装教程

> 本文档面向 **Redmi K60 Pro（代号 `socrates`，Snapdragon 8 Gen 2 / SM8550）**，涵盖从微软官方服务器拉取 Windows 11 ARM64 镜像、备份关键分区、提取高通专有固件、分区部署系统、一键安装驱动到 5G 双卡验证的完整流程。

---

## 一、准备工作与前提条件

1. **设备要求**
   - Redmi K60 Pro (`socrates`)，已解锁 Bootloader（BL 锁）；
   - 安卓系统已获取 Root（KernelSU / Magisk，用于备份分区与提取本机高通固件）；
   - 预留至少 **64 GB** 可用 UFS 存储空间（建议 100–150 GB，用于 Windows 系统盘）。
2. **电脑端工具**
   - Windows 10/11 电脑（管理员 PowerShell）；
   - `adb` 与 `fastboot`（Android Platform-Tools，已加入 PATH）；
   - Python 3.10+；
   - 下载本仓库最新 GitHub Release 中的 `WoA-socrates-v1.0.0-arm64.zip` 并解压至工作目录（下文记为 `D:\WoA-socrates\`）。

---

## 二、从微软官方服务器拉取 Windows 11 ARM64 安装镜像

微软已正式面向公众提供 **Windows 11 ARM64 官方 ISO**（直连微软官方 CDN `software.download.prss.microsoft.com`）。推荐使用以下任意一种方式获取：

### 方式 A：微软官网直接下载（最简单，推荐）
1. 访问微软官方下载页：
   - https://www.microsoft.com/software-download/windows11arm64
2. 在 **「下载 Windows 11 磁盘映像 (ISO)（适用于基于 Arm64 的设备）」** 中选择 `Windows 11 (multi-edition ISO for Arm64 devices)` → 选择语言（如 `Chinese (Simplified)` 或 `English`）→ 点击 **「64-bit Download」** 获取微软直链并下载。

### 方式 B：命令行自动获取微软官方直链（`Fido.ps1`，适合自动化/脚本）
在电脑端管理员 PowerShell 中运行开源脚本 [Fido](https://github.com/pbatard/Fido) 直接向微软官方 API 请求 ARM64 ISO 下载链接：
```powershell
# 下载 Fido 官方脚本（仅调用微软官方下载接口，不经过第三方镜像源）
Invoke-WebRequest -Uri "https://raw.githubusercontent.com/pbatard/Fido/master/Fido.ps1" -OutFile ".\Fido.ps1"

# 获取 Windows 11 ARM64 中文简体最新正式版直链并下载
$url = powershell -ExecutionPolicy Bypass -File .\Fido.ps1 -Win 11 -Rel Latest -Ed Pro -Lang "Chinese (Simplified)" -Arch Arm64 -GetUrl
Write-Host "Microsoft Official ARM64 ISO URL: $url"
curl.exe -L -C - -o .\Win11_ARM64_zh-CN.iso $url
```
> 提示：若需特定版本（如 24H2 / 25H2 预览版），也可使用 [UUP dump](https://uupdump.net/) 选择 `arm64` 构建官方原版 ISO（同样从微软官方 Windows Update 服务器拉取 ESD 组装）。

### 验证并挂载 ISO
```powershell
# 核对文件哈希（可与微软下载页给出的 SHA-256 比对）
Get-FileHash .\Win11_ARM64_zh-CN.iso -Algorithm SHA256

# 挂载 ISO，记下盘符（例如 X:）
$mnt = Mount-DiskImage -ImagePath (Resolve-Path .\Win11_ARM64_zh-CN.iso) -PassThru
$isoDrive = ($mnt | Get-Volume).DriveLetter + ":"
Write-Host "Mounted at $isoDrive"

# 查看镜像内的版本索引（通常 Pro 专业版为 Index 6 或通过 Name 确认）
dism /Get-WimInfo /WimFile:"$isoDrive\sources\install.wim"
```

---

## 三、关键分区安全备份（必做！不可跳过）

在修改任何分区之前，**务必先在 Android 下通过 ADB 备份分区表、启动镜像与基带校准分区**：
```bash
mkdir -p backup_socrates
adb shell "su -c 'dd if=/dev/block/sda bs=4096 count=1024'" > backup_socrates/sda_gpt_backup.bin
adb shell "su -c 'cat /dev/block/by-name/boot_a'" > backup_socrates/boot_a_orig.img
adb shell "su -c 'cat /dev/block/by-name/modemst1'" > backup_socrates/modemst1.bin
adb shell "su -c 'cat /dev/block/by-name/modemst2'" > backup_socrates/modemst2.bin
adb shell "su -c 'cat /dev/block/by-name/fsg'" > backup_socrates/fsg.bin
adb shell "su -c 'cat /dev/block/by-name/fsc'" > backup_socrates/fsc.bin
adb shell "su -c 'cat /dev/block/by-name/persist'" > backup_socrates/persist.img
```
> ⚠️ **请妥善离线保存 `backup_socrates/`**，切勿上传到任何公开网络（其中包含本机校准与隐私信息）。

---

## 四、从本机安卓提取高通专有固件

本仓库不分发高通闭源固件，请连接手机（Android + USB 调试 + Root）运行提取脚本：
```bash
python tools/Extract-SocratesFirmware.py --out ./socrates_fw_extracted
```
脚本会先校验机型为 `socrates`，随后自动提取：
- `socrates_fw_extracted/socrates_modem/`（`modem.*`, `ipa_fws.*`, `mba.*`, `qdsp6m.*` 等）
- `socrates_fw_extracted/socrates_adsp/`（`adsp.*`, `battmgr.*`, `a740_zap.*` 等）

---

## 五、分区与部署 Windows 11 ARM64 系统（含离线预装驱动）

### 1. 划分 Windows 分区
在 Recovery（TWRP / OrangeFox）或 Android Root 下使用 `parted` 从 `userdata` 末尾缩容分出两个 **4Kn 对齐**分区：
- **`winesp`**（FAT32，512 MB，EFI 系统分区）
- **`win11`**（NTFS，推荐 100–150 GB，Windows 系统盘）

---

### 方式一（推荐快速安装）：电脑端 4Kn VHDX 离线预装驱动 + 安卓/Recovery 内 ADB 流式直写

> **核心优势**：无需折腾手机端 USB 大容量存储（MSC）模式，直接在 **Android（Root）或 Recovery** 下经 USB ADB 完成系统释放与离线驱动注入；电脑端采用 `gzip -1` 实时压缩流式直写，22 GiB 4Kn NTFS 分区实际仅传输约 6–7 GiB，且**首次开机即自带全套驱动与固件**。

#### 步骤 1：在电脑端创建原生 4Kn VHDX 并释放镜像 + 离线注入驱动
1. 使用 `virtdisk.dll`（`SectorSizeInBytes = 4096`, `PhysicalSectorSizeInBytes = 4096`）创建原生 4Kn 虚拟盘（如 `24 GiB` 动态 VHDX，确保与手机 UFS 的 4Kn 扇区完全一致），初始化 GPT 并格式化为 4Kn NTFS，挂载为 `W:`；同时创建一个临时 FAT32 VHD 挂载为 `Y:` 用于生成 EFI 引导文件。
2. 释放 Windows 11 ARM64 镜像并**离线预注入驱动、固件与启动项**：
   ```powershell
   # 1. 释放 Windows 11 ARM64 专业版到 4Kn VHDX (W:)
   dism /Apply-Image /ImageFile:"X:\sources\install.wim" /Index:6 /ApplyDir:W:\

   # 2. 离线批量预注入 Release 中的全套开源驱动（GPU/触摸/音频/电源/传感器/性能/USB/蓝牙/按键/5G网卡）
   dism /Image:W:\ /Add-Driver /Driver:"D:\WoA-socrates\drivers" /Recurse /ForceUnsigned

   # 3. 预置 5G 基带常驻驱动与提取好的高通专有固件
   Copy-Item -Force D:\WoA-socrates\drivers\SocratesModem\SocratesModem.sys W:\Windows\System32\drivers\
   Copy-Item -Force D:\WoA-socrates\drivers\SocratesModem\socrates_modem_ctl.exe W:\Windows\System32\
   Copy-Item -Recurse -Force .\socrates_fw_extracted\socrates_modem W:\Windows\System32\drivers\
   Copy-Item -Recurse -Force .\socrates_fw_extracted\socrates_adsp  W:\Windows\System32\drivers\
   Copy-Item -Recurse -Force D:\WoA-socrates W:\WoA-socrates

   # 4. 生成 ARM64 EFI 引导并开启测试签名
   bcdboot W:\Windows /s Y: /f UEFI
   bcdedit /store Y:\EFI\Microsoft\Boot\BCD /set "{default}" testsigning on
   bcdedit /store Y:\EFI\Microsoft\Boot\BCD /set "{default}" nointegritychecks on

   # 5. 将 Y:\EFI 打包为 esp_efi.tar（随后推送到手机 winesp 分区）
   tar -cf .\esp_efi.tar -C Y:\ EFI
   ```
3. 将 4Kn VHDX 在 `diskpart` 中设为 `offline disk`（保持挂载但脱机，以便只读读取裸分区偏移与长度，确保 NTFS 引导扇区 `OEM="NTFS    "` 且 `BytesPerSector=4096`）。

#### 步骤 2：在 Android（Root）或 Recovery 中经 ADB 流式直写到手机 UFS
1. **部署 EFI 引导到 `winesp`**：
   ```bash
   adb push esp_efi.tar /data/local/tmp/esp_efi.tar
   adb shell "su -c 'mkdir -p /data/local/tmp/mnt_esp && mount -t vfat /dev/block/by-name/winesp /data/local/tmp/mnt_esp && rm -rf /data/local/tmp/mnt_esp/EFI && tar -xf /data/local/tmp/esp_efi.tar -C /data/local/tmp/mnt_esp && sync && umount /data/local/tmp/mnt_esp && rm -f /data/local/tmp/esp_efi.tar'"
   ```
   *(注：若在 Recovery 下已是 root shell，可去掉 `su -c` 直接执行。)*
2. **通过 `adb forward` + `gzip -1` 流式写入 4Kn NTFS 分区到 `win11`**：
   - 手机端监听端口并解压直写块设备：
     ```bash
     adb forward tcp:19877 tcp:19877
     adb shell "su -c 'nc -l -p 19877 | gzip -d > /dev/block/by-name/win11 && sync && echo WIN11_STREAM_OK'"
     ```
   - 电脑端使用 Python 从脱机 4Kn VHDX 的 NTFS 分区起始偏移按 4 MB 分块读取，`zlib`（`level=1, wbits=16+MAX_WBITS`）实时压缩发送到 `127.0.0.1:19877`，流式写完后等待手机端输出 `WIN11_STREAM_OK`。
3. 首次进入 Windows 11 后，在管理员命令行执行一次 `diskpart` → `select volume C` → `extend` 即可把 24 GiB 文件系统秒级扩展到整个 100–150 GB 的 `win11` 分区，并运行一次 `C:\WoA-socrates\Install-SocratesDrivers.ps1` 补齐测试公钥证书与 `SocratesModem` 自启服务。

---

### 方式二（备选）：USB 大容量存储（MSC）直连部署
若手机已进入支持 USB MSC 的 Recovery/Mass Storage 模式，在电脑磁盘管理中将 `winesp` 分配为 `Y:`、`win11` 分配为 `W:`，然后直接执行：
```powershell
dism /Apply-Image /ImageFile:"X:\sources\install.wim" /Index:6 /ApplyDir:W:\
dism /Image:W:\ /Add-Driver /Driver:"D:\WoA-socrates\drivers" /Recurse /ForceUnsigned
bcdboot W:\Windows /s Y: /f UEFI
bcdedit /store Y:\EFI\Microsoft\Boot\BCD /set "{default}" testsigning on
bcdedit /store Y:\EFI\Microsoft\Boot\BCD /set "{default}" nointegritychecks on
Copy-Item -Recurse -Force .\socrates_fw_extracted\socrates_modem W:\Windows\System32\drivers\
Copy-Item -Recurse -Force .\socrates_fw_extracted\socrates_adsp  W:\Windows\System32\drivers\
Copy-Item -Recurse -Force D:\WoA-socrates W:\WoA-socrates
```

---

## 六、引导进入 Windows 11 并一键安装驱动

### 1. 临时引导进入 Windows（推荐，不覆盖安卓 boot）
手机重启进入 Fastboot（`adb reboot bootloader`），在电脑运行：
```bash
fastboot boot D:\WoA-socrates\uefi\UEFI-socrates-v0.6-windows.img
```
首次开机进入 Windows 11 OOBE 完成基础设置（若未联网可在 OOBE 界面按 `Shift+F10` 输入 `OOBE\BYPASSNRO` 跳过联网账号）。

### 2. 一键安装全套驱动（含 5G 双卡基带）
进入桌面后，打开 **管理员 PowerShell** 执行：
```powershell
cd C:\WoA-socrates
Set-ExecutionPolicy Bypass -Scope Process -Force
.\Install-SocratesDrivers.ps1
```
脚本会自动完成：
1. 校验并开启 `testsigning`；
2. 导入测试签名公钥证书至 `Root` 与 `TrustedPublisher`；
3. 按顺序安装 GPU（Adreno 740）、触摸、ADSP、音频、电源电池、传感器、性能调度、USB、蓝牙、按键驱动；
4. 部署 `SocratesModem.sys`（配置为 `AUTO_START`）并安装 `SocratesNet`（MBBCx 1.0 + MBIMEx 2.0 5G 蜂窝网卡）。

完成后**重启手机**，再次执行 `fastboot boot UEFI-socrates-v0.6-windows.img` 冷启进入 Windows 11 即可启用全部硬件。

---

## 七、功能验证与常用操作

### 1. 5G 蜂窝与双卡验证
```powershell
# 查看基带注网、频段、RSRP/SNR 状态
socrates_modem_ctl.exe status

# 查看 Windows 原生双卡槽状态与 5G 制式
netsh mbn show slotstatus interface=*
netsh mbn show connection interface=*

# 切换 SIM 1 / SIM 2（也可直接在 设置 -> 网络和 Internet -> 蜂窝网络 切换）
C:\WoA-socrates\tools\Switch-CellularSim.ps1 -Slot 1
C:\WoA-socrates\tools\Switch-CellularSim.ps1 -Slot 2
```

### 2. Wi-Fi 7 (`WCN7850`) 说明
因高通闭源 Wi-Fi 驱动不可在开源仓库中二次分发，请自行安装适用于 SM8550/WCN7850 的高通 OEM 驱动或开源 `Ath12kWifi`。

### 3. 回切安卓 / 故障回滚
- **临时引导模式**：直接在 Windows 中点击「重启」即可自动回到原生 Android，完全不破坏安卓系统；
- **如刷入了双启动镜像需还原**：在 Fastboot 下刷回第 3 步备份的原厂镜像：
  ```bash
  fastboot flash boot_a backup_socrates/boot_a_orig.img
  ```

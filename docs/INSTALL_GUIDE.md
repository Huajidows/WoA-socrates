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
   - 下载本仓库 `v1.0.0` 完整驱动包 `WoA-socrates-v1.0.0-arm64.zip` 并解压至工作目录（下文记为 `D:\WoA-socrates\`），同时从 **`v1.0.1`** 单独下载修复版 [`UEFI-socrates-v0.7-safe8g-windows.img`](https://github.com/Huajidows/WoA-socrates/releases/download/v1.0.1/UEFI-socrates-v0.7-safe8g-windows.img)（以及双启动所需的 [`SILICIUM_UEFI_socrates_v07_safe8g_dualboot.fd`](https://github.com/Huajidows/WoA-socrates/releases/download/v1.0.1/SILICIUM_UEFI_socrates_v07_safe8g_dualboot.fd) 与 [`BootShim.Dualboot.bin`](https://github.com/Huajidows/WoA-socrates/releases/download/v1.0.1/BootShim.Dualboot.bin)）放入 `D:\WoA-socrates\uefi\`。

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

## 五、UFS 重分区、格式化与系统部署（含离线预装驱动）

### 1. 重分区全步骤（4Kn UFS `sda` 扩展 128 项 GPT + 缩容 `userdata`）

> ⚠️ **高危操作提示**：Redmi K60 Pro 的 UFS 4.0（`sda`）逻辑/物理扇区均为 **4096 字节（4Kn）**，原厂 GPT 仅声明 `num_parts = 32`（第 32 项即为 `userdata`）。重分区前请务必确认已完成第三节的完整备份（尤其是 `sda` 头部/尾部原始 GPT 与 `boot_a`、`modemst1/2`、`fsg`、`fsc`、`persist`）并备份好手机里的个人数据（缩容 `userdata` 后需要格式化 `userdata`）。

#### 1.1 备份原厂完整 GPT 头尾（生成可无损还原的 `gpt_both0_stock.bin`）
在 Android（Root）或 Recovery 下读取 `sda` 开头 6 个 4K 扇区（MBR + 主 GPT 头 + 4 扇区条目区）与末尾 5 个 4K 扇区（备份条目区 + 备份 GPT 头）：
```bash
mkdir -p backup_socrates
# 读取 sda 总扇区数（512GB 机型通常为 124331008 个 4K 扇区）
TOTAL_4K=$(adb shell "su -c 'blockdev --getsize64 /dev/block/sda'" | tr -d '\r')
LAST_5=$((TOTAL_4K / 4096 - 5))

adb shell "su -c 'dd if=/dev/block/sda bs=4096 count=6'" > backup_socrates/sda_gpt_head.bin
adb shell "su -c 'dd if=/dev/block/sda bs=4096 skip=$LAST_5 count=5'" > backup_socrates/sda_gpt_tail.bin

# 拼接成 11 扇区（45056 字节）原厂 gpt_both0_stock.bin，可用于 Fastboot 一键还原原厂分区表
cat backup_socrates/sda_gpt_head.bin backup_socrates/sda_gpt_tail.bin > backup_socrates/gpt_both0_stock.bin
```

#### 1.2 划分 Windows 分区（推荐 1 MiB = 256 × 4K 扇区对齐）
推荐在 Recovery（TWRP / OrangeFox）中使用 `sgdisk` / `parted`，或离线生成双系统 `gpt_both0_socrates.bin` 后通过 Fastboot 写入：
- **方式 A（Fastboot 刷写离线生成的精确 GPT，推荐，不破坏 1..31 原厂分区）**：
  - 保留 1..31 号分区字节级不变，将 GPT 条目数从 `32` 扩展至 `128`（利用原厂已预留的 4 扇区条目空间 `LBA 2..5`），缩容第 32 号 `userdata`（例如从末尾留出 `150 GiB`），依次追加：
    - `sda33` (`winesp`)：`512 MiB`，Type GUID `C12A7328-F81F-11D2-BA4B-00A0C93EC93B`（EFI System Partition）
    - `sda34` (`winstage`)：`10 GiB`，Type GUID `EBD0A0A2-B9E5-4433-87C0-68B6B72699C7`（可选暂存/WinPE 分区）
    - `sda35` (`win11`)：剩余约 `139.5 GiB`，Type GUID `EBD0A0A2-B9E5-4433-87C0-68B6B72699C7`（Windows 11 系统盘）
  - 刷入新 GPT 并重启到 Recovery/Android 生效：
    ```bash
    fastboot flash partition:0 gpt_both0_socrates_150g.bin
    fastboot reboot recovery   # 或 fastboot reboot
    ```
- **方式 B（在 Recovery 中直接用 `parted` 手动分区）**：
  ```bash
  adb shell
  parted /dev/block/sda
  (parted) unit s
  (parted) print                      # 记下 userdata(32) 的起始扇区 Start 与结束扇区 End
  (parted) rm 32                      # 删除原 userdata（数据会清空！）
  (parted) mkpart userdata <Start> <NewEnd>
  (parted) mkpart winesp fat32 <EspStart> <EspEnd>      # 512 MiB，1 MiB (256s) 对齐
  (parted) set 33 esp on
  (parted) mkpart win11 ntfs <WinStart> <OldEnd>        # 剩余空间，1 MiB 对齐
  (parted) quit
  ```

#### 1.3 格式化新分区（务必 4Kn 对齐！）
在 Recovery（或 Android Root）中执行格式化，确保分区表重读且文件系统块大小与 4Kn UFS 匹配：
```bash
# 1. 格式化缩容后的 userdata（使安卓重新识别新容量；如在 Recovery 也可直接点「格式化 Data」）
mkfs.f2fs -f -O extra_attr,inode_checksum,sb_checksum,compression /dev/block/by-name/userdata
# 或在 Fastboot 下执行：fastboot format:f2fs userdata

# 2. 格式化 winesp 为 4Kn FAT32（-S 4096 扇区大小）
mkfs.vfat -F 32 -S 4096 -n WINESP /dev/block/by-name/winesp

# 3. 格式化 win11 为 4Kn NTFS（若使用下方「方式一 ADB 流式直写 4Kn VHDX」，此步可省略，流式写入会直接覆盖 NTFS 头）
mkfs.ntfs -f -s 4096 -L WIN11 /dev/block/by-name/win11

# 4. 校验三个分区块设备均已识别
ls -l /dev/block/by-name/userdata /dev/block/by-name/winesp /dev/block/by-name/win11
```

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
fastboot boot D:\WoA-socrates\uefi\UEFI-socrates-v0.7-safe8g-windows.img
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

完成后**重启手机**，再次执行 `fastboot boot UEFI-socrates-v0.7-safe8g-windows.img` 冷启进入 Windows 11 即可启用全部硬件。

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

### 2. Wi-Fi 7 (`WCN7850` / `PCI\VEN_17CB&DEV_1107`) 驱动来源与安装
本机已实测通过的 Wi-Fi 7 驱动为 **Qualcomm `qcwlanhmt8380` `1.0.4458.2600`（`2025/10/16`，微软官方 WHQL 签名）**。因属于高通闭源驱动，本仓库不直接二次打包，请通过以下上游来源获取：
- **来源 1（最方便，已验证同版本）**：前往上游 [SharkyWoA/UEFI-sheng Releases](https://github.com/SharkyWoA/UEFI-sheng/releases) 下载对应发行包，取出其中的 `drivers/QcomWcn7850Wifi/`（内含 `qcwlanhmt8380.inf` / `.sys` / `.cat`）；
- **来源 2（微软官方渠道）**：在 [Microsoft Update Catalog](https://www.catalog.update.microsoft.com/Search.aspx?q=Qualcomm+FastConnect+7800) 搜索 `Qualcomm FastConnect 7800`（ARM64 / `hmt8380`、`1.0.4458.2600` 或更新版本）；
- **来源 3（开源替代）**：[UniXNU/Ath12kWifi](https://github.com/UniXNU/Ath12kWifi)。

获取后将其放入 `C:\WoA-socrates\drivers\QcomWcn7850Wifi\`，或在管理员终端执行：
```powershell
pnputil /add-driver .\QcomWcn7850Wifi\qcwlanhmt8380.inf /install
```

### 3. 双启动菜单镜像合成制作（保留你自己的 Root / KernelSU / Magisk）

本仓库提供无损、可逆的单槽双启动合成工具 [tools/patch_socrates_dualboot.py](../tools/patch_socrates_dualboot.py)，可将**任意原厂 / KernelSU / Magisk 修补过的 Android `boot_a.img`** 与 512 字节 `BootShim.Dualboot.bin`（PMK8550 SDAM2 `SHKY` 邮箱）及 3 MiB `SILICIUM_UEFI_socrates_v07_safe8g_dualboot.fd`（修复 8G/12G 静态兜底越界）合成为带开机菜单的 `boot_a_socrates_dualboot.img`：

1. **提取你当前正在使用的 `boot_a.img`**（Android Root 下执行）：
   ```bash
   adb shell "su -c 'cat /dev/block/by-name/boot_a'" > boot_a_mine.img
   ```
2. **在电脑上合成双启动镜像**（请使用 `v1.0.1` Release 中的 `BootShim.Dualboot.bin` 与修复版 `SILICIUM_UEFI_socrates_v07_safe8g_dualboot.fd`）：
   ```bash
   python tools/patch_socrates_dualboot.py \
     --orig boot_a_mine.img \
     --shim uefi/BootShim.Dualboot.bin \
     --fd   uefi/SILICIUM_UEFI_socrates_v07_safe8g_dualboot.fd \
     --out  boot_a_socrates_dualboot.img
   ```
   *(注：脚本自带头校验，要求输入为 SM8550 Android Boot Image v4 且内核为未压缩 ARM64 `Image`；如需还原，可运行 `python tools/patch_socrates_dualboot.py --unpatch ...` 无损恢复原 `boot_a.img`。)*
3. **先临时启动验证，确认正常再永久刷入**：
   ```bash
   # 先临时测试（不改写分区，安全！）
   fastboot boot boot_a_socrates_dualboot.img

   # 确认双启动菜单可正常选进 Android 与 Windows 后，再刷入 boot_a（或当前活动槽位）
   fastboot flash boot_a boot_a_socrates_dualboot.img
   ```
   - **开机按键操作**：开机出现双启动菜单时，使用**音量键**选择 Android / Windows 11，按**电源键**确认进入。

---

### 4. 回切安卓 / 还原原厂分区表 + 格式化全步骤（退回单系统安卓）

- **仅临时回切安卓**：
  - 临时引导模式：在 Windows 中直接点「重启」即可自动回到 Android；
  - 双启动菜单模式：重启后在开机菜单选择 Android 即可。
- **彻底卸载 Windows、还原原厂单系统完整容量（GPT 还原 + 格式化）**：
  > ⚠️ 此操作会清空 `userdata` 与 `win11` 内的全部数据，请提前备份个人文件！
  1. **还原原厂 `boot_a`（如曾刷入双启动镜像）**：
     ```bash
     fastboot flash boot_a backup_socrates/boot_a_orig.img
     ```
  2. **还原原厂 GPT 分区表（恢复 32 分区完整容量 `userdata`）**：
     ```bash
     fastboot flash partition:0 backup_socrates/gpt_both0_stock.bin
     fastboot reboot bootloader
     ```
  3. **重新格式化 `userdata` 使安卓识别满容量**：
     - 方式 A（Fastboot 直接格式化）：
       ```bash
       fastboot format:f2fs userdata
       fastboot reboot
       ```
     - 方式 B（进 Recovery 格式化）：
       ```bash
       fastboot reboot recovery
       # 在 TWRP / OrangeFox 中选择「清除 -> 格式化 Data 分区（输入 yes）」，或经 adb shell 执行：
       # mkfs.f2fs -f -O extra_attr,inode_checksum,sb_checksum,compression /dev/block/by-name/userdata
       ```
  4. **开机核验**：进入安卓后在「设置 → 存储」确认已恢复原厂完整容量，基带/IMEI/双卡正常。

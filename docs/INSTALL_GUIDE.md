# Redmi K60 Pro (`socrates`) Windows 11 ARM64 完整安装教程

> 本文档面向 **Redmi K60 Pro（代号 `socrates`，Snapdragon 8 Gen 2 / SM8550）**，涵盖从微软官方服务器拉取 Windows 11 ARM64 镜像、字节安全备份关键分区、全量提取高通专有固件、分区（含清空/免格式化指引）、4Kn VHDX 离线预装与 BCD 修补、一键安装驱动到全硬件与 5G 双卡验收的完整流程。
>
> - ⚠️ **三大常见踩坑排错（ESP 簇数 / BCD `0xc000000e` / `extend filesystem`）**：[`ESP-BCD-DISKPART-FIXES.md`](ESP-BCD-DISKPART-FIXES.md)
> - 💾 **已有 Android 数据不想清空 `userdata`（进阶免格式化缩容）**：[`NO-FORMAT-SHRINK.md`](NO-FORMAT-SHRINK.md)

---

## 一、准备工作与前提条件

1. **设备要求**
   - Redmi K60 Pro (`socrates`)，已解锁 Bootloader（BL 锁）；
   - 安卓系统已获取 Root（KernelSU / Magisk，用于备份分区与提取本机高通固件）；
   - **底包说明**：官方系统已停更，建议更新至**官方最新停更底包**（尤其若计划试用实验性 12G UEFI 镜像，必须处于最新官方底包）；
   - 预留至少 **64 GB** 可用 UFS 存储空间（建议 100–150 GB，用于 Windows 系统盘）。
2. **电脑端工具与驱动准备**
   - Windows 10/11 电脑（管理员 PowerShell + 普通/管理员 `cmd`）；
   - `adb` 与 `fastboot`（Android Platform-Tools，已加入 PATH）；
   - Python 3.10+；
   - 下载本仓库最新 **`v1.3.1`** 完整整合包 `WoA-socrates-v1.3.1-arm64.zip` 并解压至工作目录（下文记为 `D:\WoA-socrates\`）；
   - **【建议前置准备】Wi-Fi 7 驱动（FastConnect 7800 / `WCN7850`，本仓库不内置闭源驱动）**：
     为避免首次进 Windows 桌面时没有 Wi-Fi 无法联网或远程接管，**强烈建议现在就拉取并提前放入 `D:\WoA-socrates\drivers\QcomWcn7850Wifi\`**，后续离线 `dism` 注入时即可一次性打进系统，开机即有 Wi-Fi：
     - **方案 A（推荐，WHQL 签名免测试签名即开即用）**：Qualcomm `qcwlanhmt8380` `1.0.4458.2600`（微软 WHQL 签名闭源驱动）
       - 来源 1：[SharkyWoA/SharkyWoA-sheng Releases](https://github.com/SharkyWoA/SharkyWoA-sheng/releases)（下载最新 `SharkyWoA-sheng-installer-*.zip`，取出其中 `dist/drivers/QcomWcn7850Wifi/` 放至 `D:\WoA-socrates\drivers\QcomWcn7850Wifi\`）；
       - 来源 2：[Microsoft Update Catalog](https://www.catalog.update.microsoft.com/Search.aspx?q=Qualcomm+FastConnect+7800)（搜索 ARM64 `hmt8380` `1.0.4458.2600` 或更新版本）。
     - **方案 B（开源备选）**：[UniXNU/Ath12kWifi](https://github.com/UniXNU/Ath12kWifi)。
     - **方案 C**：暂不预装（首次进系统改用 USB-C 有线网卡，或直接在手机触屏本地运行安装脚本）。

---

## 二、从微软官方服务器拉取 Windows 11 ARM64 安装镜像

微软已正式面向公众提供 **Windows 11 ARM64 官方 ISO**（直连微软官方 CDN `software.download.prss.microsoft.com`）。推荐使用以下任意一种方式获取：

### 方式 A：微软官网直接下载（最简单，推荐）
1. 访问微软官方下载页：https://www.microsoft.com/software-download/windows11arm64
2. 选择 `Windows 11 (multi-edition ISO for Arm64 devices)` → 选择语言 → 下载 ARM64 ISO。

### 方式 B：命令行自动获取微软官方直链（`Fido.ps1`，适合自动化/脚本）
在电脑端管理员 PowerShell 中运行开源脚本 [Fido](https://github.com/pbatard/Fido)：
```powershell
Invoke-WebRequest -Uri "https://raw.githubusercontent.com/pbatard/Fido/master/Fido.ps1" -OutFile ".\Fido.ps1"
$url = powershell -ExecutionPolicy Bypass -File .\Fido.ps1 -Win 11 -Rel Latest -Ed Pro -Lang "Chinese (Simplified)" -Arch Arm64 -GetUrl
Write-Host "Microsoft Official ARM64 ISO URL: $url"
curl.exe -L -C - -o .\Win11_ARM64_zh-CN.iso $url
```

### 验证并挂载 ISO
```powershell
Get-FileHash .\Win11_ARM64_zh-CN.iso -Algorithm SHA256
$mnt = Mount-DiskImage -ImagePath (Resolve-Path .\Win11_ARM64_zh-CN.iso) -PassThru
$isoDrive = ($mnt | Get-Volume).DriveLetter + ":"
dism /Get-WimInfo /WimFile:"$isoDrive\sources\install.wim"
```

---

## 三、关键分区字节安全备份（必做！不可跳过）

> ⚠️ **严禁使用 `adb shell ... > file` 或在 PowerShell 中用 `>` 重定向二进制数据！**
> `adb shell` 经过 PTY 会将 `\n` 改写为 `\r\n`，PowerShell 的 `>` 更会对二进制流做文本编码转换，静默写坏 `boot_a`、GPT 或 `nv_ro`（会直接导致无法开机或 5G `CRITICAL_DATA_CHECK_FAILED`）。**请务必在 Windows `cmd.exe` 中使用 `adb exec-out`！**

在 **Windows `cmd.exe`** 中执行：
```cmd
mkdir backup_socrates
adb exec-out "su -c 'dd if=/dev/block/sda bs=4096 count=1024 2>/dev/null'" > backup_socrates\sda_gpt_backup.bin
adb exec-out "su -c 'cat /dev/block/by-name/boot_a'" > backup_socrates\boot_a_orig.img
adb exec-out "su -c 'cat /dev/block/by-name/modemst1'" > backup_socrates\modemst1.bin
adb exec-out "su -c 'cat /dev/block/by-name/modemst2'" > backup_socrates\modemst2.bin
adb exec-out "su -c 'cat /dev/block/by-name/fsg'" > backup_socrates\fsg.bin
adb exec-out "su -c 'cat /dev/block/by-name/fsc'" > backup_socrates\fsc.bin
adb exec-out "su -c 'cat /dev/block/by-name/persist'" > backup_socrates\persist.img
dir backup_socrates
```
*(校验参考：`modemst1` / `modemst2` / `fsg` 均为 `8,388,608` 字节，`fsc` 为 `1,048,576` 字节。请妥善离线保存，切勿上传至公开网络。)*

---

## 四、从本机安卓提取全部高通专有固件

本仓库不分发任何高通闭源固件。连接手机（Android + USB 调试 + Root），在电脑运行：
```bash
python tools/Extract-SocratesFirmware.py --out ./socrates_fw_extracted
```
脚本会自动校验机型为 `socrates`，使用字节安全的 `adb exec-out` 提取全部 7 类固件/数据：
1. `socrates_modem/`：`modem.*`、**`modem_dtb.*`**、`mba.*`、`qdsp6m.*`、`ipa_fws.*`
2. `socrates_modem/readonly/firmware/image/modem_pr/`：完整的 `modem_pr` 运营商配置树（供 TFTP 只读挂载）
3. `socrates_modem/nv_ro/`：`{modemst1,modemst2,fsg,fsc}.img`（只读 RAM 快照并校验大小与 SHA-256，绝不写回 UFS）
4. `socrates_adsp/`：`adsp.*`、**`adsp_dtb.*`**、`adspr.*`、`adsps.*`、`adspua.*`、`battmgr.*`
5. `socrates_persist/sensors/`：`/mnt/vendor/persist/sensors` 与 `/vendor/etc/sensors`（FastRPC `sensorspd` / ALS / 加速度计必需）
6. `adreno740/`（`gmu_gen70200.bin`、`a740_sqe.fw`、`a740_zap.mbn`）、`qca/`（`hmtbtfw20.tlv`、`hmtnv20.bin`）、`WinShengFw/fw_video/vpu30_4v.mbn`（GPU / 蓝牙 / Iris 视频编解码必需）
7. `gfsocrates.elf` 与 `goodix_persist/`（自动将分段 `gfsocrates.mdt + .b00..b08` 合并为单个 ELF，并提取 `/mnt/vendor/persist/goodix/` 光学标定文件，供 Windows Hello 屏下指纹 `GoodixFod` 使用）

> ⚠️ **严禁外传与公开分享提醒**：提取生成的 `socrates_fw_extracted/` 目录同时包含专有闭源固件以及带有**本机 IMEI、射频校准、传感器与指纹光学标定等个人设备隐私信息**的 `nv_ro/`、`socrates_persist/` 与 `goodix_persist/`。**请勿将其发送给他人，切勿打包上传至公开网盘、群文件或开源仓库**，仅限本机离线妥善留存使用！

---

## 五、UFS 重分区、格式化与系统部署（含离线预装驱动）

### 1. 重分区全步骤（4Kn UFS `sda` 扩展 128 项 GPT + 缩容 `userdata`）

> ⚠️ **数据保留分流与严正风险警告**：
> - 如果 `userdata` 内有 Android 个人数据且希望尝试保留，请**不要**执行下方 `parted rm 32` + `mkfs.f2fs`，先阅读进阶参考 [`NO-FORMAT-SHRINK.md`](NO-FORMAT-SHRINK.md)（在 TWRP 中先在线缩 F2FS → 离线校验 → 再写 GPT）。
> - **【重要边界】免格式化缩容方案属于实验性高危操作，绝不保证 100% 可靠！“保留 `userdata`”绝不代表不需要备份重要数据**——缩容或写 GPT 期间一旦发生掉电、内核异常或 LBA 计算失误，仍可能导致整个 `/data` 不可挂载或数据丢失。**无论走哪条路线、尤其是手动操作时，请务必先把所有个人重要数据完整拷贝出手机并做好 GPT/关键分区备份！**
> - 如果机器可清空或已完成个人数据备份，按下方标准步骤执行即可。

#### 1.1 备份原厂完整 GPT 头尾（生成可无损还原的 `gpt_both0_stock.bin`）
在 **Windows `cmd.exe`**（或 Linux/macOS 终端，均使用字节安全 `adb exec-out`）中备份头 6 扇区与尾 5 扇区（11 × 4096 = `45,056` 字节）：
```bash
# 查看 sda 总字节数并计算末尾 5 个 4K 扇区起始偏移 LAST_5 = total_bytes / 4096 - 5
adb shell "su -c 'blockdev --getsize64 /dev/block/sda'"
# 假设 512GB 机型总扇区数为 124331008，则 LAST_5 = 124331003：
adb exec-out "su -c 'dd if=/dev/block/sda bs=4096 count=6 2>/dev/null'" > backup_socrates/sda_gpt_head.bin
adb exec-out "su -c 'dd if=/dev/block/sda bs=4096 skip=124331003 count=5 2>/dev/null'" > backup_socrates/sda_gpt_tail.bin
# Windows cmd 合并: copy /b backup_socrates\sda_gpt_head.bin + backup_socrates\sda_gpt_tail.bin backup_socrates\gpt_both0_stock.bin
# Linux/macOS 合并: cat backup_socrates/sda_gpt_head.bin backup_socrates/sda_gpt_tail.bin > backup_socrates/gpt_both0_stock.bin
```

#### 1.2 划分 Windows 分区（推荐 1 MiB = 256 × 4K 扇区对齐）
- **方式 A（Fastboot 刷写离线生成的精确 GPT，不破坏 1..31 原厂分区）**：将原厂 32 项 GPT 扩展至 128 项，缩容 `userdata` (32)，追加 `winesp` (512 MiB, EFI System Partition)、可选 `winstage` 与 `win11` (100 GiB+)，随后 `fastboot flash partition:0 <new_gpt.bin>` 并 `fastboot reboot recovery`。
- **方式 B（Recovery `parted` 手动分区，会清空 `userdata`）**：
  ```bash
  adb shell
  parted /dev/block/sda
  (parted) unit s
  (parted) print                      # 记下 userdata(32) 的 Start 与 End
  (parted) rm 32                      # 删除原 userdata（数据会清空！）
  (parted) mkpart userdata <Start> <NewEnd>
  (parted) mkpart winesp fat32 <EspStart> <EspEnd>      # 512 MiB，1 MiB (256s) 对齐
  (parted) set 33 esp on
  (parted) mkpart win11 ntfs <WinStart> <OldEnd>        # 剩余空间，1 MiB 对齐
  (parted) quit
  ```

#### 1.3 格式化新分区（务必 4Kn + `-s 1` 对齐！）
```bash
# 1. 格式化缩容后的 userdata（若走无损缩容请跳过此行！）
mkfs.f2fs -f -O extra_attr,inode_checksum,sb_checksum,compression /dev/block/by-name/userdata

# 2. 格式化 winesp 为 4Kn FAT32 —— 必须显式加 -s 1（1 扇区/簇）！
#    TWRP 旧版 mkfs.vfat 不加 -s 1 会默认 8 扇区/簇（约 16376 簇 < 65525 下限），导致 UEFI 报 No Operating System Found！
mkfs.fat -F 32 -S 4096 -s 1 -n WINESP /dev/block/by-name/winesp

# 强制校验 BPB：第 13 字节（SecPerClus）必须输出 1！
od -An -tu1 -j 13 -N 1 /dev/block/by-name/winesp

# 3. 格式化 win11 为 4Kn NTFS（若使用下方方式一流式直写可省略）
mkfs.ntfs -f -s 4096 -L WIN11 /dev/block/by-name/win11

# 4. 校验节点
ls -l /dev/block/by-name/userdata /dev/block/by-name/winesp /dev/block/by-name/win11
```

---

### 方式一（推荐快速安装）：电脑端 4Kn VHDX 离线预装驱动 + BCD 修补 + ADB 流式直写

#### 步骤 1：电脑端创建原生 4Kn VHDX、释放镜像、离线注入驱动并修补 BCD
1. 使用 `virtdisk.dll`（`SectorSizeInBytes = 4096`, `PhysicalSectorSizeInBytes = 4096`）创建原生 4Kn 约 `24 GiB` VHDX，格式化为 4Kn NTFS 挂载为 `W:`；另建临时 FAT32 VHD 挂载为 `Y:`。
2. 释放镜像、注入全套驱动与提取固件，并生成 + **修补 BCD**（根治 `0xc000000e`）：
   ```powershell
   # 1. 释放 Windows 11 ARM64 专业版到 W:
   dism /Apply-Image /ImageFile:"X:\sources\install.wim" /Index:6 /ApplyDir:W:\

   # 2. 离线批量注入全套驱动（Adreno740 v2.19.26.2 + ICD JSON / QcomIris v2.7.0.0 / SM8550Perf v2.3.5.0 等）
   dism /Image:W:\ /Add-Driver /Driver:"D:\WoA-socrates\drivers" /Recurse /ForceUnsigned

   # 3. 预置 5G 常驻驱动与全部 6 组已提取的高通固件
   Copy-Item -Force D:\WoA-socrates\drivers\SocratesModem\SocratesModem.sys W:\Windows\System32\drivers\
   Copy-Item -Force D:\WoA-socrates\drivers\SocratesModem\socrates_modem_ctl.exe W:\Windows\System32\
   foreach ($sub in @("socrates_modem","socrates_adsp","socrates_persist","adreno740","qca","WinShengFw")) {
       if (Test-Path ".\socrates_fw_extracted\$sub") {
           Copy-Item -Recurse -Force ".\socrates_fw_extracted\$sub" "W:\Windows\System32\drivers\"
       }
   }
   Copy-Item -Recurse -Force D:\WoA-socrates W:\WoA-socrates
   Copy-Item -Recurse -Force .\socrates_fw_extracted W:\WoA-socrates\socrates_fw_extracted

   # 4. 离线提前部署局域网 WinRM（可选同时预制本地管理员并跳过 OOBE 强制联网）
   #    说明：仅用于微软官方支持的离线创建本地账号（不包含任何激活绕过，系统激活请在联网后使用自身正版授权）。
   #    - 选项 4a（不预制用户，手动走 OOBE，仅开机自动开启本地子网 WinRM TCP 5985）：
   python D:\WoA-socrates\tools\Prepare-OfflineWinRM.py --win-root W:\
   #    - 选项 4b（可选：离线预制自定义本地管理员并跳过 OOBE；请务必替换为你的自定义用户名/密码，绝勿使用弱密码！
   #              首登完成后脚本会自动删除 Unattend.xml 与临时热点 XML，不留明文密码）：
   # python D:\WoA-socrates\tools\Prepare-OfflineWinRM.py --win-root W:\ `
   #   --username <YOUR_USERNAME> --password <YOUR_PASSWORD> `
   #   --wifi-ssid <HOTSPOT_SSID> --wifi-password <HOTSPOT_PASSWORD>

   # 5. 生成 ARM64 EFI 引导并开启测试签名
   bcdboot W:\Windows /s Y: /f UEFI
   bcdedit /store Y:\EFI\Microsoft\Boot\BCD /set "{default}" testsigning on
   bcdedit /store Y:\EFI\Microsoft\Boot\BCD /set "{default}" nointegritychecks on

   # 6. 【关键！】将 BCD 内电脑 VHDX 的 GUID 修补为手机真实 GPT GUID（否则必报 0xc000000e！）
   cmd /c "adb exec-out \"su -c 'dd if=/dev/block/sda bs=4096 count=8 2>/dev/null'\" > .\phone-gpt-head.bin"
   python D:\WoA-socrates\tools\read-phone-gpt-guids.py .\phone-gpt-head.bin
   python D:\WoA-socrates\tools\patch-bcd.py Y:\EFI\Microsoft\Boot\BCD .\BCD-patched --gpt-head .\phone-gpt-head.bin
   Copy-Item -Force .\BCD-patched Y:\EFI\Microsoft\Boot\BCD

   # 7. 打包 Y:\EFI 为 esp_efi.tar
   tar -cf .\esp_efi.tar -C Y:\ EFI
   ```
   > 🔒 **安全提醒**：若使用上述选项 4a/4b 开启了本地子网 WinRM，在完成首次驱动安装与远程验收后，请按需修改本地管理员密码，并在手机管理员 PowerShell 中运行 `C:\WoA-socrates\tools\Disable-WinRM.ps1` 关闭 WinRM。
3. 记下 `W:` 所在磁盘号、分区起始偏移与字节长度（`Get-Partition -DriveLetter W | Format-List DiskNumber,Offset,Size`），随后在 `diskpart` 中将该 4Kn VHDX 设为 `offline disk`。

#### 步骤 2：在 Android（Root）或 Recovery 中经 ADB 流式直写到手机 UFS
1. **部署 EFI 引导到 `winesp`**（已用 `-s 1` 格式化）：
   ```bash
   adb push esp_efi.tar /data/local/tmp/esp_efi.tar
   adb shell "su -c 'mkdir -p /data/local/tmp/mnt_esp && mount -t vfat /dev/block/by-name/winesp /data/local/tmp/mnt_esp && rm -rf /data/local/tmp/mnt_esp/EFI && tar -xf /data/local/tmp/esp_efi.tar -C /data/local/tmp/mnt_esp && sync && umount /data/local/tmp/mnt_esp && rm -f /data/local/tmp/esp_efi.tar'"
   ```
2. **通过 `adb forward` + `tools\stream_win11.py` 流式写入 4Kn NTFS 分区到 `win11`**：
   - 终端 1（手机端接收）：
     ```bash
     adb forward tcp:19877 tcp:19877
     adb shell "su -c 'nc -l -p 19877 | gzip -d > /dev/block/by-name/win11 && sync && echo WIN11_STREAM_OK'"
     ```
   - 终端 2（电脑端管理员终端发送）：
     ```powershell
     python D:\WoA-socrates\tools\stream_win11.py <DISK_NUMBER> <OFFSET_BYTES> <SIZE_BYTES>
     ```
   等待终端 1 输出 `WIN11_STREAM_OK`。
   > 💡 **进度排查提示**：流式写入耗时较长（视 USB 速率通常需数分钟），期间可在电脑端打开**任务管理器 → 性能**，观察存放 `win11.vhdx` 的磁盘是否存在持续读取活动；如果磁盘读写长时间归零且终端进度停止刷新、但迟迟未出现 `WIN11_STREAM_OK`，说明传输链路可能已中断，需终止并重新执行本步。
3. 首次进入 Windows 11 后，在管理员命令行执行 **`extend filesystem`**（注意**不是 `extend`**！详见 [`ESP-BCD-DISKPART-FIXES.md`](ESP-BCD-DISKPART-FIXES.md)）把 24 GiB 文件系统扩展到整个 `win11` 分区：
   ```cmd
   diskpart
   select volume C
   extend filesystem
   exit
   ```

---

### 方式二（备选）：USB 大容量存储（MSC）直连部署
若手机已进入支持 USB MSC 的模式，将 `winesp` 分配为 `Y:`、`win11` 分配为 `W:`，执行上述步骤 1 的 `dism` / `bcdboot` / `bcdedit` / 拷贝固件步骤即可（直接对真机 UFS 执行 `bcdboot` 时 GUID 已指向真机，若仍遇到 `0xc000000e` 可同样用 `tools\patch-bcd.py` 修补）。

---

## 六、引导进入 Windows 11 并一键安装驱动

### 1. 临时引导进入 Windows（推荐，不覆盖安卓 `boot`）
手机进入 Fastboot（`adb reboot bootloader`），按机型与底包选择镜像：
```bash
# 通用安全默认（8G / 12G / 16G 全部可用，不挑底包版本）
fastboot boot D:\WoA-socrates\uefi\UEFI-socrates-v0.7-safe8g-windows.img

# 实验性 12G 镜像（仅限 12G/16G 机型，且要求已刷入官方停更最新底包；8G 机型严禁使用！）
fastboot boot D:\WoA-socrates\uefi\UEFI-socrates-v0.7-12g-experimental-windows.img
```
首次进入 OOBE 若选择不预制用户且希望离线创建本地账号（不强制登录微软在线账号；激活由联网后使用正版授权完成）：
- 在 OOBE 界面按 `Shift+F10` 打开命令行（**操作提示**：物理快捷键需通过 OTG 转接头或 USB-C 拓展坞外接键盘；若身边没有外接键盘，可点击屏幕右下角「辅助功能」图标开启**屏幕键盘**来触发 `Shift+F10` 并输入命令）：
  - **Windows 11 25H2 及新版构建（部分已移除 `BypassNRO.cmd`）**：输入 `start ms-cxh:localonly` 直接呼出本地账号创建页；
  - **Windows 11 24H2 及旧版构建**：输入 `OOBE\BYPASSNRO` 重启后选择「我没有 Internet 连接」创建本地账号。
- 若需手动兜底开启 WinRM 远程接管，在桌面管理员 PowerShell 运行 `C:\WoA-socrates\tools\Enable-WinRM.ps1`（或依次执行 `Set-NetConnectionProfile -NetworkCategory Private`、`Enable-PSRemoting -Force`、`winrm set winrm/config/service/auth '@{Basic="true"}'`）。

### 2. 一键安装全套驱动（含固件校验、Iris MFT、5G 双卡、四摄、传感器）
进入桌面后，打开 **管理员 PowerShell** 执行：
```powershell
cd C:\WoA-socrates
Set-ExecutionPolicy Bypass -Scope Process -Force
.\Install-SocratesDrivers.ps1
```
脚本会自动完成：
1. 将包旁 `socrates_fw_extracted\` 内的全部 7 组固件（含指纹 TA `gfsocrates.elf` 与 `goodix_persist\`）部署到 `C:\Windows\System32\drivers\`；
2. 开启 `testsigning` 并导入测试签名公钥证书至 `Root` 与 `TrustedPublisher`；
3. 按顺序安装 GPU（`Adreno740 v2.19.26.8` 含 1000-nit FOD LHBM、平滑亮度渐变、QSEED4 缩放分辨率 + 两个 `freedreno_icd.*.json`）、触摸（`GoodixBerlinTouch v1.1.0.3`）、ADSP、音频（`QcomAudio v2.5.4.0`）、电源电池（`QcomPower v2.1.10.0`）、传感器、性能调度（`SM8550Perf v2.3.5.0`）、USB、蓝牙、按键（`ShengKeys v2.4.2.0`）及视频编解码（`QcomIris v2.7.0.0`），并自动 `regsvr32 /s` 注册 64/32 位 `WinQcomIrisMft` COM 组件；
4. 部署 `SocratesModem.sys`（`AUTO_START`）与 `SocratesNet`（5G MBBCx）；
5. 部署原生四摄到 `C:\K60CamHal\` 并持久化注册 4 颗虚拟相机；
6. 自动调用 `tools\enable-socrates-sensors.ps1` 创建 `ROOT\QcomSensors` 设备节点，激活 ALS 环境光与 3D 加速度计自动旋转；
7. 自动调用 `tools\Install-GoodixFod.ps1` 安装 `GoodixFod v0.4.2.3` Windows Hello 屏下光学指纹栈（WBDI + WBF 引擎 + 1000-nit LHBM 覆盖层服务）；
8. 末尾执行 **20 项固件与 Vulkan ICD 完整性检查**，如有遗漏直接列出路径。

完成后**重启手机**，再次 `fastboot boot` 冷启进入 Windows 11 即可启用全部硬件。

---

## 七、功能验证与常用操作

### 1. 5G 蜂窝、双卡与四摄相机验证
```powershell
socrates_modem_ctl.exe status
netsh mbn show slotstatus interface=*
netsh mbn show connection interface=*
C:\WoA-socrates\tools\Switch-CellularSim.ps1 -Slot 1
C:\WoA-socrates\tools\Verify-K60Camera.ps1
```

### 2. Wi-Fi 7 (`WCN7850` / `PCI\VEN_17CB&DEV_1107`) 补装说明
如在第一章准备阶段尚未前置放入 Wi-Fi 7 驱动（推荐 [SharkyWoA/SharkyWoA-sheng Releases](https://github.com/SharkyWoA/SharkyWoA-sheng/releases) 发行包内 `dist/drivers/QcomWcn7850Wifi/`、`qcwlanhmt8380` `1.0.4458.2600` WHQL 签名版，或 [Microsoft Update Catalog](https://www.catalog.update.microsoft.com/Search.aspx?q=Qualcomm+FastConnect+7800)，开源备选 [UniXNU/Ath12kWifi](https://github.com/UniXNU/Ath12kWifi)），进系统后可随时在管理员终端补装：

```powershell
pnputil /add-driver .\QcomWcn7850Wifi\qcwlanhmt8380.inf /install
```

### 3. 双启动菜单镜像合成制作（保留你的 Root / KernelSU / Magisk）

1. **字节安全提取你当前正在使用的 `boot_a.img`**（在 Windows `cmd.exe` 中使用 `adb exec-out`！）：
   ```cmd
   adb exec-out "su -c 'cat /dev/block/by-name/boot_a'" > boot_a_mine.img
   ```
2. **在电脑上合成双启动镜像**：
   ```bash
   # 通用安全默认（8G/12G/16G 全底包通用）
   python tools/patch_socrates_dualboot.py \
     --orig boot_a_mine.img \
     --shim uefi/BootShim.Dualboot.bin \
     --fd   uefi/SILICIUM_UEFI_socrates_v07_safe8g_dualboot.fd \
     --out  boot_a_socrates_dualboot.img

   # 实验性 12G（仅限 12G/16G 机型且要求官方停更最新底包！）
   python tools/patch_socrates_dualboot.py \
     --orig boot_a_mine.img \
     --shim uefi/BootShim.Dualboot.bin \
     --fd   uefi/SILICIUM_UEFI_socrates_v07_12g_experimental_dualboot.fd \
     --out  boot_a_socrates_dualboot_12g.img
   ```
3. **先 `fastboot boot` 临时测试，确认双系统均可正常进入后再 `fastboot flash boot_a`**。

---

### 4. 回切安卓 / 还原原厂分区表 + 格式化全步骤（退回单系统安卓）

> ⚠️ 彻底还原会清空 `userdata` 与 `win11` 内全部数据，请提前备份个人文件！
1. 还原原厂 `boot_a`：`fastboot flash boot_a backup_socrates/boot_a_orig.img`
2. 还原原厂 GPT：`fastboot flash partition:0 backup_socrates/gpt_both0_stock.bin && fastboot reboot bootloader`
3. 格式化满容量 `userdata`：`fastboot format:f2fs userdata && fastboot reboot`（或在 TWRP 选择「格式化 Data 分区」）。

---

### 5. 安装验收完成后彻底关闭 WinRM（推荐，保障日常联网安全）

如之前在离线预配置阶段开启了 WinRM，且后续没有频繁通过电脑远程调试或推送驱动更新的需求，**强烈建议立即关闭 WinRM 服务并禁用 TCP `5985` 入站防火墙规则**，以消除日常连接公共 Wi-Fi / 公司网 / 校园网时的同网段扫描与暴露风险（零重启成本，日后需要远程调试时随时运行 `C:\WoA-socrates\tools\Enable-WinRM.ps1` 或 `Enable-PSRemoting -Force` 即可重新打开）：

在手机管理员 PowerShell 中运行包内脚本：
```powershell
C:\WoA-socrates\tools\Disable-WinRM.ps1
```
或直接执行以下 4 行命令：
```powershell
Disable-PSRemoting -Force
Stop-Service WinRM -Force
Set-Service WinRM -StartupType Disabled
Disable-NetFirewallRule -DisplayGroup "Windows Remote Management"
```
*(注：若在远程 WinRM 会话中执行上述命令，当前连接会立即断开，属正常现象；若选择保留 WinRM，请务必为本地管理员设置强密码，并确保所有公共 Wi-Fi 保持为 `Public` 网络配置文件。)*

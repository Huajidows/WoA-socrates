# 安装三连坑排错指南：ESP 簇数、BCD `0xc000000e`、首次启动 `extend filesystem`

本文总结 Redmi K60 Pro（`socrates`）从零流式安装 Windows 11 ARM64 时最常见的三个启动/扩容故障与标准修复方法。按顺序排查：**先保证 UEFI 能识别 ESP，再保证 Windows Boot Manager 按 BCD 找到 `win11`，最后在系统内扩展 `C:` 文件系统。**

---

## 1. ESP（`winesp`）被 UEFI 判为损坏 → “No Operating System Found”

### 现象
`winesp` 里 `\EFI\Microsoft\Boot\bootmgfw.efi`、`\EFI\BOOT\bootaa64.efi` 都在，Android 里 `mount -t vfat` 也能看到文件，但 UEFI 找不到任何 FAT 卷并提示 `No Operating System Found!`。

### 根因
`socrates` 是 **UFS 4Kn**（物理扇区 4096 B），`winesp` 为 512 MiB。TWRP 内置的旧版 `mkfs.vfat`（dosfstools 3.0.28）在 `-F 32 -S 4096` 下默认选用 **8 扇区/簇**（32 KiB 簇）：
- 总簇数仅约 16,376，**低于 FAT32 规范的最低 65,525 簇**；
- EDK2 `FatPkg` 严格校验并判定 `EFI_VOLUME_CORRUPTED`，拒绝挂载；
- Android/Linux 的 `vfat` 驱动容错较宽仍能挂载，造成“看似正常”的假象。

### 修法（只重做 `winesp`，不动 `userdata` / `win11`）
1. 在 Android/TWRP（root）中备份原有 `EFI` 目录后，使用 **`-s 1`** 重新格式化 `winesp`：
   ```sh
   mkfs.fat -F 32 -S 4096 -s 1 -n WINESP /dev/block/by-name/winesp
   mkdir -p /tmp/w && mount -t vfat /dev/block/by-name/winesp /tmp/w
   # 将备份或打包的 EFI/ 放回 /tmp/w/EFI
   sync && umount /tmp/w
   ```
2. 强制校验 BPB（第 13 字节 `SecPerClus` 必须为 `1`）：
   ```sh
   od -An -tx1 -j 11 -N 3 /dev/block/by-name/winesp   # 期望: 00 10 01 (4096 B/sector, 1 sector/cluster)
   od -An -tu1 -j 13 -N 1 /dev/block/by-name/winesp   # 必须为 1（约 130,784 簇）
   ```

---

## 2. BCD 报错 `0xc000000e`（`winload.efi` 无法访问）

### 现象
UEFI 已加载 `winesp` 中的 `bootmgfw.efi`，但 Windows Boot Manager 蓝屏/黑底报 `0xc000000e`。

### 根因
在电脑上对临时 VHD/VHDX 执行 `bcdboot W:\Windows /s Y: /f UEFI` 时，生成的 `BCD` 内 device 元素记录的是**电脑端临时虚拟磁盘的磁盘/分区 GUID**（`{bootmgr}` 更是 MBR 签名）。流式直写只搬运了 NTFS 卷内容，手机真实 UFS 的 GPT 磁盘 GUID 与 `winesp`/`win11` 分区 GUID 完全不同，导致 `bootmgfw.efi` 找不到 `winload.efi`。

### 修法：使用 `tools\patch-bcd.py`
1. 在 **Windows `cmd`**（不要在 PowerShell 中用 `>` 重定向二进制，也不要用 `adb shell ... >`！）拉取手机 GPT 头前 8 个 4K 扇区：
   ```cmd
   adb exec-out "su -c 'dd if=/dev/block/sda bs=4096 count=8 2>/dev/null'" > phone-gpt-head.bin
   python tools\read-phone-gpt-guids.py phone-gpt-head.bin
   ```
2. 修补 `BCD`（仅修改 5 个 88 字节 device 元素，完整保留 `testsigning` / `nointegritychecks` 等设置）：
   ```powershell
   python .\tools\patch-bcd.py Y:\EFI\Microsoft\Boot\BCD .\BCD-patched --gpt-head .\phone-gpt-head.bin
   Copy-Item -Force .\BCD-patched Y:\EFI\Microsoft\Boot\BCD
   ```
   *(也支持显式传 `--disk <DISK_GUID> --esp <WINESP_GUID> --win <WIN11_GUID>`；脚本已禁止隐式默认值，必须提供目标手机的真实 GUID。)*
3. 若已部署到手机，把 `BCD-patched` 覆盖回手机 `winesp` 的 `/EFI/Microsoft/Boot/BCD` 并 `sync && umount`。

> 注意：每次在电脑端重新执行 `bcdboot` 都会重新生成带 VHDX GUID 的 BCD，都需要再次执行 `patch-bcd.py`。

---

## 3. 首次进入 Windows：`diskpart extend` 报“没有足够的可用空间”

### 现象
在手机 Windows 管理员终端中运行 `diskpart` → `select volume C` → `extend`，提示“指定的磁盘上没有足够的可用空间来扩展该卷”。

### 根因
`win11` 分区本身已是目标总大小（如 100 GiB）且直达磁盘末尾（无未分配空间）；流式写入仅把 24 GiB 的 NTFS 文件系统写入了分区头部。`extend` 试图扩展分区边界，必然失败。

### 修法
使用 **`extend filesystem`** 仅扩展 NTFS 文件系统至现有分区上限（不触碰 GPT、不丢数据、联机可用）：
```cmd
diskpart
list volume
select volume C
extend filesystem
exit
```
验证：
```cmd
fsutil volumediskfree C:
fsutil fsinfo ntfsinfo C:
```
若 `extend filesystem` 报错，先运行 `chkdsk C: /f` 重启后再试，或在管理员 PowerShell 中运行：
```powershell
$s = (Get-PartitionSupportedSize -DriveLetter C).SizeMax
Resize-Partition -DriveLetter C -Size $s
```

# 免格式化 `userdata` 的无损缩容参考指南（保留 Android 数据）

> **适用对象（进阶用户）**：Redmi K60 Pro（`socrates`，4Kn UFS）原厂 32 项 GPT、希望在尽量保留 Android `userdata` 的前提下拆分 Windows 分区的机器。
>
> ⚠️ **严正风险警示（动手前必读）**：
> 1. **本方案属于实验性高危分区操作，绝不保证 100% 可靠！** 在线缩容 F2FS 与手写裸 GPT 期间若遇到意外掉电、内核/F2FS 边界异常或 LBA 参数算错，仍可能造成 `/data` 损坏甚至全部数据丢失。
> 2. **“保留 `userdata`”绝不代表不需要备份重要数据！** 执行任何步骤前，**必须**先将照片、聊天记录、文档等个人重要数据完整拷贝到电脑或外置存储，并完成原厂 GPT 与关键分区（`boot_a`、`modemst1/2`、`fsg`、`fsc`、`persist`）的字节安全备份。
> 3. **手动操作务必逐项双人/二次核验**：本方案依赖外部工具（如 [UniXNU](https://github.com/UniXNU) 生态中的 `f2fs-shrink`），且必须**针对你自己的手机容量（256 GB / 512 GB）精确读取 `sda` 扇区数、重新计算 LBA 并生成本机专属 GPT**。本仓库不内置写死单机串号/LBA 的 GPT 二进制，切勿套用他人分区的数值！

---

## 核心原则（为什么不能直接用 `parted` 改分区表）

- **标准路线（清空数据）**：[INSTALL_GUIDE.md](INSTALL_GUIDE.md) 中的 `parted rm 32` + `mkfs.f2fs` 会**清空整个 `userdata`**，仅适合新机或已做好全量备份的机器。
- **严禁直接只改 GPT 缩小 `userdata`**：如果只缩小 GPT 分区而不缩小 F2FS 文件系统，F2FS superblock 仍记录旧块数，会导致 Android 挂载失败或 `fsck.f2fs` 损坏数据。
- **无损缩容必须严格遵守顺序**：
  1. 在 TWRP 中以**开启 checkpoint** 的方式重新挂载 `/data`；
  2. 使用 `f2fs-shrink`（调用 Linux 内核 `F2FS_IOC_RESIZE_FS`）**在线缩小 F2FS 文件系统**；
  3. 卸载 `/data` 后**离线校验**两个 F2FS superblock 均已严格落入新的目标块数上限以内；
  4. 确认文件系统已小于目标分区后，再按**先写 Backup GPT、再写 Primary GPT** 的顺序写入新分区表并读回逐字节校验；
  5. 重启回 Recovery 校验所有分区节点，最后仅格式化新增的 `winesp`（**必须 `-s 1`**）和 `win11`，全程绝不对 `userdata` 执行 `mkfs.f2fs`。

---

## 典型 512 GB 机型目标布局参考（4K LBA，1 MiB = 256 LBA 对齐）

从原厂 32 项 GPT 扩展为 128 项（利用原厂预留的 LBA 2..5 条目空间），**1..31 号原厂分区保持一字节不动**：

| 分区号 | 名称 | 典型大小 | 文件系统 |
| :---: | :--- | :--- | :--- |
| 32 | `userdata` | 原容量减去 Windows 所需空间（如 ~360 GiB） | 原 F2FS 经在线缩容（**不格式化**） |
| 33 | `winesp` | 512 MiB | 4Kn FAT32（**必须 `-s 1`**） |
| 34 | `winstage`（可选） | 2 GiB | 暂存/WinPE（可省略） |
| 35 | `win11` | 100 GiB+ | 4Kn NTFS（或 VHDX 流式直写） |

> 256 GB 或不同 UFS 批次的 `sda` 总扇区数各不相同，**绝不要直接套用别人的 `gpt-primary.woa` / `gpt-backup.woa`**！必须先读取自己手机的 `sda` 总扇区数与原厂 `userdata` 起始/结束 LBA 重新计算。

---

## 标准操作流程概览（TWRP Root Shell）

### 0. 强制先备份（使用 `cmd` + `adb exec-out`）
```cmd
adb exec-out "su -c 'dd if=/dev/block/sda bs=4096 count=6 2>/dev/null'" > gpt_primary_stock.bin
:: 根据实际 sda 总扇区数 N，备份尾部 5 个 4K 扇区 (skip = N - 5)
```
并完整备份 `boot_a`、`modemst1`、`modemst2`、`fsg`、`fsc`、`persist` 及个人重要数据。

### 1. 解密并重挂 `/data`（去除 `checkpoint=disable`）
TWRP 默认挂载 `/data` 会带 `checkpoint=disable`，`F2FS_IOC_RESIZE_FS` 会拒绝执行，需重挂：
```sh
grep ' /data ' /proc/mounts || /system/bin/twrp mount /data
MAPDEV=$(awk '$2=="/data"{print $1}' /proc/mounts); echo "MAPDEV=$MAPDEV"
umount /sdcard 2>/dev/null
umount /data
mount -t f2fs -o rw,noatime,nosuid,nodev,discard,reserve_root=32768,resgid=1065,fsync_mode=nobarrier,inlinecrypt,gc_merge "$MAPDEV" /data
grep ' /data ' /proc/mounts   # 确认不再包含 checkpoint=disable
```

### 2. 探测可用空间并在线缩容 F2FS
```sh
./f2fs-shrink probe /dev/block/sda32
# 确认 available_blocks 远大于计划缩减的 4K 块数，否则请先清理文件后再试

./f2fs-shrink shrink /dev/block/sda32 <ORIG_BYTES> <ORIG_BLOCKS> <TARGET_MAX_BLOCKS>
# 等待打印: VERIFIED: both F2FS superblocks fit the planned partition
```

### 3. 卸载并离线双 superblock 校验
```sh
sync
umount /data
./f2fs-shrink offline /dev/block/sda32 <ORIG_BYTES> <NEW_FS_BLOCKS> <TARGET_MAX_BLOCKS> "$MAPDEV"
# 必须看到: VERIFIED: unmounted filesystem fits the planned userdata partition
```

### 4. 写入为你本机生成的新 GPT（先 Backup，再 Primary）
```sh
dd if=gpt-backup.woa of=/dev/block/sda bs=4096 seek=<BACKUP_LBA> conv=notrunc && sync
dd if=/dev/block/sda bs=4096 skip=<BACKUP_LBA> count=5 2>/dev/null | cmp - gpt-backup.woa && echo backup-ok

dd if=gpt-primary.woa of=/dev/block/sda bs=4096 conv=notrunc && sync
dd if=/dev/block/sda bs=4096 count=6 2>/dev/null | cmp - gpt-primary.woa && echo primary-ok
```
> 任何一步未输出 `ok` 或报错时**切勿重启**，立即写回原厂 `gpt-backup.stock` 与 `gpt-primary.stock`。

### 5. 验证与格式化新分区
重启回 TWRP 验证 `/dev/block/by-name/{userdata,winesp,win11}` 大小正确，再重启回 Android 确认 `/data` 正常挂载且数据完好。随后仅格式化 `winesp`（**必须 `-s 1`**，详见 [ESP-BCD-DISKPART-FIXES.md](ESP-BCD-DISKPART-FIXES.md)）：
```sh
mkfs.fat -F 32 -S 4096 -s 1 -n WINESP /dev/block/by-name/winesp
```

---

## 回滚方式
写回本机原厂 `gpt-backup.stock` 与 `gpt-primary.stock`（或 `fastboot flash partition:0 gpt_both0_stock.bin`）即可恢复原厂分区表。此时 F2FS 仍小于原厂分区上限，属安全状态，Android 可正常启动；如需恢复全部容量，可在 TWRP 解密挂载再卸载后离线运行 `resize.f2fs -t <ORIG_BLOCKS> <MAPDEV>`。

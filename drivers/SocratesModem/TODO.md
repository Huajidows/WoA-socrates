# SocratesModem 后续升级待办（TODO / Roadmap）

当前已达成：**Windows 11 现代蜂窝框架 MBBCx 1.0 + NetAdapterCx 2.4 + KMDF 1.33 + MBIMEx 2.0 (`SocratesNet.sys` v3.0.0.0)** 已实机跑通：
- `netsh mbn show capability` 原生识别 `5G`；
- 驻留 5G NR SA `n78` (`rat=12`) 时 `netsh mbn show connection` 与 Windows 11 任务栏/快速设置原生显示 **`5G`**，室内切回 LTE (`rat=8`) 时自动无缝切换为 **`LTE`**；
- 由 `MbbCx.sys` 通过 `MBIM_CID_IP_CONFIGURATION` 原生下发 IPv4 / 网关 / DNS / MTU（无需 `netio.sys` 手动注 IP）；
- 实测 5G NR SA `ping` 0% 丢包（33–58 ms）、20 MB 下载（BFSU 6.88 MB/s = 55 Mbps / Cloudflare 20 MB HTTP 200）、5 MB 上传（HTTP 200），全程 0 丢包 0 崩盘。
- 备份：原 NDIS 6.30 可用版本完整保留于 `backup\SocratesNet_ndis630_working_20261216\`。

---

## ~~P1 — 升级到微软现代蜂窝框架 MBBCx (`NetAdapterCx` + `MbbCx.sys` + MBIMEx 2.0)~~ ✅ 已完成（2026-12-16）

- [x] 构建链路：`build_resident.py` 集成 KMDF 1.33 + NetAdapterCx 2.4 + MbbCx 1.0 ARM64 编译链接，生成 `SocratesNet.sys`（41,984 B）+ 双哈希 `SocratesNet.cat` + WDF INF（`3.0.0.0`）。
- [x] MBIM 1.0 + MBIMEx 2.0 协议层：`socrates_mbim.h` + `SocratesNetDrv.c` 实现 `MBIM_OPEN/CLOSE`、`MBIM_CID_MS_VERSION (0x0200)`、`DEVICE_CAPS`、`SUBSCRIBER_READY_STATUS`、`RADIO_STATE`、`HOME_PROVIDER`、`REGISTER_STATE (V2)`、`PACKET_SERVICE (V2, WWAN_DATA_CLASS_5G=0x40 + FR1)`、`SIGNAL_STATE (V2)`、`CONNECT`、`IP_CONFIGURATION`、`PROVISIONED_CONTEXTS` 及 2.5s 主动状态/信号推送。
- [x] 数据面：`NetAdapterCx 2.4` `NET_RING` TX/RX 队列直通 `\Callback\SocratesModemNet` → `SocratesModem.sys` IPA v5.5 零拷贝通道。

---

## P2 — 性能与功能增强

1. **MBIMEx 3.0 细化（可选）**：升级至 `MBIMEx 3.0 (0x0300)` + `MBIM_PACKET_SERVICE_INFO_V3`（区分 `WWAN_DATA_SUBCLASS_5G_NR` SA vs `5G_ENDC` NSA）及双卡槽 UI（`MBIM_CID_MS_SYS_CAPS` / `SLOT_MAPPINGS`）。
2. **IPA GSI 中断驱动 RX**：接入 IPA GSI 中断通知替代忙轮询，进一步拉升峰值吞吐并降低待机唤醒。
3. **IPv6 双栈支持**：在 `SocratesModemDrv.c` 增加第二路 WDS IPv6（`IP_FAMILY = 6`）拨号并通过 `MBIM_CID_IP_CONFIGURATION` 原生透传 IPv6 前缀/网关/DNS。
4. **GNSS / GPS（QMI LOC `0x10`）**：`SocratesModem.sys` 已发现并就绪 `LOC (16)` 服务，后续可独立挂载 Windows 位置传感器驱动。

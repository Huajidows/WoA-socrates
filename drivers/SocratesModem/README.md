# Socrates modem — SM8550 / Snapdragon X70 5G Bring-Up

## Live 5G NR SA + IPA v5.5 + Windows 11 ARM64 NDIS 6.30 Adapter (2026-12-16)

End-to-end 5G cellular networking is live and hardware-verified on Redmi K60 Pro
(`socrates`, SM8550, standalone UEFI `out/UEFI-socrates-v0.6-windows.img`, Windows 11 ARM64)
with a single physical China Unicom 5G NR SA SIM (Slot 2) and **zero UFS NV writes**
(RMTFS and TFTP `/readwrite/*` remain 100% RAM-backed).

### Architecture & Artifacts (`resident/`)

* **`SocratesModem.sys`** (`resident/SocratesModemDrv.c`, `resident/socrates_ipa.h`,
  `resident/socrates_net_bridge.h`): Persistent kernel driver managing MPSS PIL/DTB,
  AOSS QMP, GLINK/SMP2P, QRTR (`RMTFS`, `TFTP`, `SERVLOC`, `QMI_IPA`), dynamic USIM
  slot/subscription provisioning, IPA v5.5 + GSI DMA engine, and in-kernel zero-copy
  bridge over `\Callback\SocratesModemNet`.
* **`SocratesNet.sys` + `SocratesNet.inf` + `SocratesNet.cat`** (`resident/SocratesNetDrv.c`,
  `resident/make_net_cat.py`): Test-signed **NDIS 6.30 `WirelessWan` (`WWAN 2.0`, `IF_TYPE_WWANPP`)**
  native Windows 11 Mobile Broadband miniport (`ROOT\SocratesNet`, **Socrates 5G Cellular Adapter**,
  registered natively by `WwanSvc` as **`蜂窝网络`**). Uses pure raw IPv4/IPv6 NDIS data frames
  (zero Ethernet/ARP overhead), translates 17 `OID_WWAN_*` control-plane OIDs to `SocratesModem.sys`
  QMI (`DMS`/`UIM`/`NAS`/`WDS`), and configures unicast IPv4, default route, MTU, and DNS automatically
  via `netio.sys` (`CreateUnicastIpAddressEntry` / `CreateIpForwardEntry2` / `SetIpInterfaceEntry`).
  See `TODO.md` for the planned `MBBCx` (`NetAdapterCx` + `MbbCx.sys` + MBIMEx 3.0) upgrade.
* **`socrates_modem_ctl.exe`** (`resident/SocratesModemCtl.cs`): Userspace CLI supporting
  `status`, `install-net`, one-shot `connect [profile] [--default]`, `ipa-init`, `dpm-open`,
  `wda-fmt`, `wds-bind`, `wds-start`, `wds-settings`, `ping5g`, `dns5g`, and raw `qmi`.
* **Build**: `python -X utf8 src/socrates/SocratesModem/resident/build_resident.py`
  (compiles & test-signs both `.sys` drivers on the WDK ARM64 build VM and generates a
  dual-hash SHA-1 + SHA-256 `SocratesNet.cat`).

### Key SM8550 Kailua (`socrates`) IPA v5.5 Hardware Findings

Verified against stock `socrates` `/vendor_dlkm/lib/modules/ipam.ko` (`ipa3_ep_mapping[24]`
for `IPA_HW_v5_5`) and live Android IPA debugfs. Mainline Linux `data_ipa_data-v5.5.c`
differs from SM8550 Kailua on three critical endpoints:

| Logical Pipe | Mainline Linux v5.5 | Real SM8550 Kailua (`socrates`) | Impact |
| --- | --- | --- | --- |
| `APPS_WAN_CONS` (`AP_MODEM_RX`) | `EP 23, ch 1` | **`EP 24, ch 1`** (`EP 23` is `WAN_COAL_CONS` on ch 4) | Telling MPSS `tx_ep=23` dropped all DL packets and stalled MPSS `DS` on `WDS_STOP` |
| `APPS_LAN_CONS` (`AP_LAN_RX`) | `EP 16, ch 13` | **`EP 17, ch 14`** (`IPA_ROUTE = 0x08001111`, `ENDP_INIT_MODE_14 = 0x113`) | Required for AP LAN exception routing |
| `Q6_LAN_CONS` (`MODEM_AP_RX`) | `EP 21, ch 6` | **`EP 22, ch 7`** | Modem exception pipe |
| `Q6_PROD_5` | *(omitted)* | **`EP 5, ch 8`** | Added to IPv4/IPv6 filter bitmap (`2, 5, 12, 15`) |

Additionally, `QMI_IPA` server must only return `SUCCESS` for handled message IDs
(`0x20/0x21/0x22/0x25/0x26/0x28/0x29/0x2a`) and return `QMI_ERR_OP_NOT_SUPPORTED` (`0x51`)
for unimplemented filter-install requests (`0x27`/`0x23`), rather than empty `res=0` responses.

### Live Windows 11 ARM64 Verification (2026-12-16)

1. **Native Windows 11 Cellular (`WwanSvc` + `SocratesNet.sys` v2.0 `WirelessWan`)**:
   * `SocratesNet.inf` installed cleanly (`oem43.inf`, `ROOT\NET\0000`, `STATE: 4 RUNNING`);
     Windows automatically trigger-started `WwanSvc` and exposed **`蜂窝网络`**
     (`Qualcomm / Snapdragon X70 5G`, `MPSS.DE.3.0.c1-00408-KAILUA_GEN`).
   * Starting `SocratesModem` alone (zero manual dial/IP commands) triggered `WwanSvc`
     auto-registration (`Home`, `China Unicom / 46001`, `Signal: 74%`, `RSSI 23 / -67 dBm`),
     auto-APN selection (`3gnet`), and automatic `OID_WWAN_CONNECT` (`connId=107`),
     auto-configuring `10.125.77.177/30`, gateway `10.125.77.178`, DNS `218.104.111.122` /
     `218.106.127.114`, `MTU = 1432` via `netio.sys` (`CreateUnicast=0`, `CreateRoute=0`).
   * **Native Cellular Raw-IP Traffic**:
     * `ping -n 4 -S 10.125.77.177 223.5.5.5`: **4/4 (0% loss), 43–62 ms (avg 50 ms)**.
     * `curl.exe -4 --interface 10.125.77.177 -I https://www.baidu.com`: **`HTTP/1.1 200 OK`**.
     * 2 MiB TLS download (`mirrors.tuna.tsinghua.edu.cn`): **`HTTP 206`, `2,097,152 B` in `4.32 s`**,
       `netsh mbn show interfaces` remained `State: Connected` throughout.
2. **Manual CLI Dial & 5G NR SA Handover Verification (`socrates_modem_ctl.exe connect 1`)**:
   * `STATE: 2 (REGISTERED) fail=0`, `UIM active_slot=2 app_state=7`, China Unicom `460/01`
     5G NR SA (`rat=12`, `band=269`, `arfcn=620640`, `RSRP = -87 dBm`, `SNR = +20.0 dB`).
   * `IPA_INIT ok=1 stepMask=0x0FFF`, `DPM_OPEN_PORT(4,1,2,24)` / `WDA_SET_DATA_FORMAT` /
     `WDS_START_NETWORK_INTERFACE` all `res=0 err=0`, live IPv4 `10.124.151.190/30`,
     GW `10.124.151.189`, DNS `218.104.111.122` / `218.106.127.114`, `MTU = 1432`.
3. **Native Windows 11 TCP/IP Traffic over Cellular**:
   * `ping -n 4 -S 10.124.151.190 223.5.5.5`: **4/4 received (0% loss), 33–47 ms (avg 43 ms)**;
     `arp -a` resolved virtual gateway `10.124.151.189 -> 02-53-4f-43-00-01`.
   * `curl.exe -4 --interface 10.124.151.190 -I https://www.baidu.com`: **`HTTP/1.1 200 OK`** (`0.24 s`).
   * 2 MiB HTTPS download (`https://mirrors.tuna.tsinghua.edu.cn/ubuntu/ls-lR.gz`, range `0-2097151`):
     **`HTTP 206`, `2,097,152 B` in `2.41 s` (`~868 KB/s`)**, surviving live 5G NR SA ↔ 4G LTE
     handover with `fail=0`.
   * Clean `WDS_STOP_NETWORK_INTERFACE (0x0021)`: `res=0 err=0`, zero MPSS `DS` hang.

## Probe v1 on Windows 26200.6584

2026-12-13, Redmi K60 Pro. The signed driver loaded on demand through
WinRS and passed the synthetic self-test. Both reads of ProbeV1 reported 26 RAM
ranges and overlap mask 0. The host result is in
`out/SocratesModem/ProbeV1-device.json`. This does not verify MPSS access.

Do not repeat v1 expecting hot unload. The OS rejected stop (1052) and
NtUnloadDriver (0xC0000010). The service was disabled and marked for deletion
(DeleteFlag=1), with the image still loaded. No reboot was performed.
The subsequent Windows boot allowed cleanup of the v1 service and temporary files.

From the audit root, use Python 3.11+, GCC and a 7-Zip build with FAT support.

```powershell
python -m unittest discover -s src/socrates/SocratesModem/tests -v
python src/socrates/SocratesModem/tools/replay_nv.py backup/socrates_radio_2026-12-12T142016_sgurC6
python src/socrates/SocratesModem/tools/check_radio.py backup/socrates_radio_2026-12-12T142016_sgurC6 --seven-zip 'C:\Program Files\NVIDIA Corporation\NVIDIA app\7z.exe'
```

The checker reads only the modem images and checksum manifest from the backup.
It verifies both image hashes, extracts selected files temporarily, checks split
MDT metadata and payload lengths, and records per-segment hashes and offsets in
`out/SocratesModem/radio_report.json`. Compare reports only after successful exit.
It does not authenticate firmware signatures.

The current DTB places MPSS at 0x8a800000 despite the @89800000 suffix.
Its 30 load segments use the full 0x10800000 bytes. MPSS DTB uses 0x200
bytes at 0x9b000000. IPA uses 0x8568 bytes at 0x9b080000.
These are Android declarations. Confirm the active UEFI and Windows resource
reservations before any mapping. RMTFS offset zero is not a physical address.
Android exposed uio0 named rmtfs at 0xFDD00000 with length 0x280000 in one boot.
The active Windows allocation and access permissions still require verification.

`src/radio_mdt.h` returns a bounded load plan. `src/radio_discovery.h` consumes
complete QRTR v1 packets and tracks DMS, NAS and UIM announcements. Tests use
synthetic packets. There is no live transport, PAS invocation, live NV access,
production cellular driver or SIM status query in this module yet.

## Offline RMTFS

The replay checks the source manifest and sizes before and after execution.
It streams modemst1, modemst2, fsg and fsc to a 25 MiB private snapshot over
stdin. The C harness has no backing file handles. Its 2.5 MiB window uses
synthetic addresses. Writes last only until the process exits. The replay
tests storage directly. The QMI tests use synthetic requests and a blank snapshot.

The single-peer QMI handler follows the [service 14 schema](https://raw.githubusercontent.com/CodeLinaro-mirror/qcomlt_pkg_rmtfs/838efdd8eb3fa588bb813a00e2bf8b1f19636c57/qmi_rmtfs.qmi).
It expects one serialized request with transport padding removed. A caller
must reset session state and discard the RAM buffers on peer disconnect.
All handles for the peer use one simulated window. Sync flags do not persist
data. There is no guarantee of compatibility with live MPSS requests yet.

## ARM64 live 5G NR / 4G LTE RF bring-up + QRTR SERVLOC/TFTP + USIM provisioning (v23–v25)

Extends `src/SocratesMpssBringup.c` with:

* **Full `SERVLOC (0x40)` PD-mapper responder** matching `socrates` `image/*.jsn`
  (`msm/adsp/{root,audio,charger,sensor}_pd` inst `74`, `msm/cdsp/root_pd` inst `76`,
  `msm/modem/root_pd` inst `180`), answering MPSS's 4 boot lookups (`tms/servreg`,
  `tms/pddump_disabled`, `avs/audio`).
* **Full QRTR `TFTP (4096, ver=1, inst=0)` server** supporting RFC 1350/2347 plus
  Qualcomm extensions (`blksize=4096`, `tsize`, `seek`, `rsize`, `wsize`, `unlink`):
  * `/readwrite/*` is served from volatile kernel NonPagedPool RAM (zero UFS writes).
  * `/readonly/firmware/image/modem_pr/*` (388 files, 21.34 MiB staged read-only from
    `modem_a.img`, including `so/900_0_0.mbn` = 548,368 B Redmi K60 Pro `M11CN` RF card
    driver) is served read-only.
* **Stale SMP2P handover guard** (`(sv & 0x100) == 0`) so repeat MPSS boots never release
  `mss.lvl` on a leftover `0x10e` shutdown value.
* **Dynamic `QMI_UIM_CHANGE_PROVISIONING_SESSION (0x0038)`** + `QMI_NAS_GET_RF_BAND_INFO (0x0031)` decoder.

### Windows device results, 2026-12-16 (`v23`, `v24`, `v25`)

Run consecutively on standalone UEFI v0.6 Windows 11 ARM64 (`192.168.137.x`) with a
physical SIM inserted in Slot 2 (`QcomAudio v2.4.8.0` running, zero reboots, zero resets).
Logs archived at `out/SocratesModem/bringup-v15/socrates_modem_v23.log`, `v24.log`, and `v25.log`:

* **Root cause of `DMS OP_MODE = 3 (OFFLINE)` resolved**: Announcing `TFTP (4096)` with
  `ver=1` (`ins=1`) and serving `/readonly/firmware/image/modem_pr/so/900_0_0.mbn` (548 KiB,
  `rfc_hwid900_de_1xmagnus_p0_m11cn`) + `/readwrite/server_check.txt` + `/readwrite/mcfg.tmp`
  (`seek`/`unlink`) unlocked full RF initialization.
* **`DMS` ONLINE**: `DMS_SET_OPERATING_MODE(0 = ONLINE)` returned `res=0 err=0`,
  `OP_MODE = 0 (ONLINE)`, `CAPS: maxTx=316800 maxRx=316800 svcCap=4 simCap=2 nRat=5`.
* **52 live QMI services (`coreMask = 0x3F`)**: `WDS (1)`, `DMS (2)`, `NAS (3)`,
  `VOICE (9)`, `UIM (11)`, and **`LOC / GPS (16)`** all active.
* **Physical USIM detected & bound**: `UIM SLOTS_STATUS` `p1=(card=2 PRESENT, slot=1 ACTIVE,
  log=2, iccidLen=10, iccidNz=10)`; `UIM CARD_STATUS` `s1=(state=1 PRESENT, apps=1, type=2 USIM)`;
  `PROVISION_GW(slot=2)` succeeded (`res=0 err=0`, `gwPri = 0x0100`).
* **Live 5G NR & 4G LTE RF cell lock on Windows 11 ARM64**:
  * `v25`: **5G NR n78** (`rat=12`, `band=269`, `arfcn=620640` / 3309.6 MHz), PLMN `460/11`,
    **`RSRP = -85 dBm`, `SNR = +22.0 dB`**.
  * `v24`: **4G LTE Band 3** (`rat=8`, `band=122`, `earfcn=1600`), PLMN `460/01`,
    **`RSSI = -56 dBm`, `RSRP = -82 dBm`, `RSRQ = -6 dB`, `SNR = +27.2 dB`**.
* **Zero-reset teardown**: `SMP2P stop acked=1` -> `PAS_SHUTDOWN(4)` retry ok ->
  `PAS_SHUTDOWN(0x26)` ok -> `QMP modem=off` ok -> `RMTFS HLOS RW canary ok=1`.

## ARM64 live read-only QMI DMS/UIM/NAS query probe v16

Extends `src/SocratesMpssBringup.c` with freestanding read-only QMI builders
and TLV parsers (`src/radio_qmi_ro.h`, host-tested by `tests/test_radio_qmi_ro.c`)
and idempotent repeat-boot `mpss_dsm_region` handling within the same Windows
session. Queries strictly read-only GET endpoints on `DMS (2)`, `UIM (11)`, and
`NAS (3)` (zero NV writes, zero RF mode changes, zero IMEI/IMSI/ICCID access).

### Windows device result, 2026-12-16

Run directly on the **same** UEFI v0.6 Windows boot (`192.168.137.x`) right
after `v15g` without rebooting, proving repeat MPSS start/stop idempotency.
Signed `SocratesMpssBringup.sys` SHA-256 matched
`40348ACE638AC62282338EAD7DCBE77F97D8F5F4E1C6217BB6F43D187732FE2A`.
Archived in `out/SocratesModem/ProbeV16-device.json` and
`out/SocratesModem/bringup-v15/socrates_modem_v16.log`:

* **Repeat-boot idempotency & zero-reset teardown**: `DSM MP_ASSIGN` returned
  `0xFFFFFFFE / 0x19` (already owned by `MSS_MSA` from `v15g`), continued cleanly
  to `modem_dtb` + `modem` PIL (`r0=0, r1=0`), exited `50` (`STOPPED`, `+5s`
  still alive), service deleted (`1060`), temp dir removed, `QcomAudio v2.4.8.0`
  stayed `4 RUNNING`.
* **7 / 7 live read-only QMI queries answered** (`stepMask = 0x00017FFF`,
  `qmiSentMask = 0x7F`, `qmiRespMask = 0x7F`, `qmiOkMask = 0x3F`, `qrtrRx = 68`,
  `qrtrTx = 18`, `ipccGlink = 95`, `rmtfs = 6/6` with `0` writes):
  * `DMS MFR`: `QUALCOMM INCORPORATED`
  * `DMS MODEL`: `0`
  * `DMS REV`: `MPSS.DE.3.0.c1-00408-KAILUA_GEN_PACK-1.82778.78  1  [Nov 03 2025 06:00:00]`
  * `DMS OP_MODE`: `3` (`OFFLINE` — expected before RF online / IPA / modem bring-up)
  * `UIM CARD_STATUS`: `2` SIM slots reported, both `state = 2` (`ERROR / POWER_DOWN` while offline)
  * `NAS SERVING_SYSTEM`: `reg = 0` (`NOT_REGISTERED`), `cs = 2`, `ps = 2`
  * `NAS SIGNAL_INFO`: QMI error `74` (`QMI_ERR_INFORMATION_UNAVAILABLE`, expected while offline)

## ARM64 controlled MPSS PIL/PAS bring-up + RAM-only RMTFS + live QMI discovery v15

Build and sign with `python src/socrates/SocratesModem/tools/build_bringup.py`
(`src/SocratesMpssBringup.c` -> `out/SocratesModem/bringup-v15/SocratesMpssBringup.sys`).
Firmware (`modem.mdt`/`modem.b*`, `modem_dtb.mdt`/`modem_dtb.b*`, 34 files,
141.83 MiB, verified against `out/SocratesModem/radio_report.json`) and a
strictly read-only copy of the 4 NV banks (`nv_ro/{modemst1,modemst2,fsg,fsc}.img`,
25 MiB) are staged to `C:\Windows\System32\drivers\socrates_modem\`.

### Windows device result, 2026-12-16

Run on standalone UEFI v0.6 (`192.168.137.x`) alongside `QcomAudio v2.4.8.0`.
The signed `SocratesMpssBringup.sys` SHA-256 matched
`921A8DF12513EB8EC5E96463CBF222A13260B28F16085E3B2BE53D4C478C38C9`.
Archived in `out/SocratesModem/ProbeV15-device.json` and
`out/SocratesModem/bringup-v15/socrates_modem_v15g.log`:

* **Full zero-reset lifecycle**: `failCode = 0`, `stepMask = 0x00007FFF` (all 15
  bring-up & live stages passed), `SC START` returned `50` (`STOPPED`), Windows
  remained 100% alive (`+10s` post-exit check), service deleted (`1060`), temp
  dir removed, and `QcomAudio v2.4.8.0` stayed `4 RUNNING`.
* **Memory & PIL/PAS**:
  * 2.5 MiB RMTFS window (`0xEEDD2000`) `MP_ASSIGN` share `{HLOS(3)} -> {HLOS(3):RW, MSS_MSA(15):RW}`: `r0=0, r1=0`.
  * 51 MiB `mpss_dsm_region` (`0xD4D00000`) `MP_ASSIGN` exclusive `{HLOS(3)} -> {MSS_MSA(15):RW}`: `r0=0, r1=0`.
  * RPMh active TCS 2 proxy votes (`xo.lvl=3`, `cx.lvl=7`, `mss.lvl=6`) + AOSS QMP `modem=on`: all OK.
  * `modem_dtb` (`PAS 0x26` @ `0x9B000000`) and `modem` (`PAS 4` @ `0x8A800000`, `0x10800000`): `PAS_INIT_IMAGE`, `PAS_MEM_SETUP`, and `PAS_AUTH_AND_RESET` all returned `r0=0, r1=0`.
* **Live MPSS bring-up & RAM-only RMTFS**:
  * `t = 20 ms`: `SMP2P slave-kernel = 0x6` (`ready` + `handover`); released MPSS-only `mss.lvl = 0` (leaving shared SoC `cx.lvl` untouched); `GLINK FIFO1` (`16384 B`) appeared at `t = 20 ms`.
  * `QcomAudio v2.4.8.0` `\Callback\SocratesModemIpcc` delivered **93 live MPSS GLINK IRQs** (`0x20000`) and **4 live MPSS SMP2P IRQs** (`0x20002`) with zero second ISR on `GIC 261`.
  * Native GLINK `IPCRTR` + QRTR v1 (`node = 0`) exchanged `61` RX / `10` TX packets.
  * **6 / 6 live RMTFS QMI requests served cleanly from the 25 MiB volatile RAM snapshot** (`OPEN /boot/modem_fs1`, `OPEN /boot/modem_fs2`, `ALLOC_BUFF 0x280000 -> 0xEEDD2000`, 3 DMA reads including full 5,118-sector / ~2.5 MiB EFS load; `0` writes, zero UFS NV access).
  * **48 live MPSS QMI services discovered** (`coreSvcMask = 0x1F`: `WDS (1)`, `DMS (2)`, `NAS (3)`, `VOICE (9)`, `UIM (11)`, plus `WMS (5)`, `PBM (12)`, etc.).
* **Graceful teardown & SM8550 hardware findings**:
  * `SMP2P stop` (`master-kernel` bit 0 -> `slave-kernel = 0x10e` `stop-ack`) + `PAS_SHUTDOWN(4)` retry (`try=1 r0=0xffcfffb8`, `try=2 r0=0`) + `PAS_SHUTDOWN(0x26)` (`r0=0`) + AOSS QMP `modem=off` (`ok=1`).
  * **Key hardware finding**: Once live MPSS has accessed the shared 2.5 MiB RMTFS window, calling inverse `MP_ASSIGN` reclaim `{HLOS, MSS_MSA} -> {HLOS}` causes SM8550 TZ/HYP to fault subsequent HLOS writes with a `PS_HOLD HARD_RESET` (`BugcheckCode = 0`). Matching Android `msm_sharedmem.ko`, keeping the 2.5 MiB RMTFS window pinned in `{HLOS, MSS_MSA}` preserves full post-shutdown HLOS RW access (`tdPostShutdownCanaryOk = 1`) and achieves 100% zero-reset teardown.

## ARM64 PAS prep (`CMD_DB` + shared MPSS IPCC callback) probe v14

Build with `python src/socrates/SocratesModem/tools/build_driver.py --out-dir out/SocratesModem/v14-build`
from the audit root, then package and verify with `tools/Package-Probe.ps1` and
`tests/Verify-Probe.ps1`. Use a fresh `SocratesPasPrepProbe` service and
require exit 50, `STOPPED`, and a 264-byte `ProbeV14` record.

`ProbeV14` extends `ProbeV13` with read-only `CMD_DB` (`0x81C60000`, `0x20000`
bytes) ARC rail lookups (`xo.lvl`, `cx.lvl`, `mss.lvl`, `lcx.lvl`, `lmx.lvl`)
via `src/radio_pas.h`, and probes (`Create=FALSE`) for the shared
`\Callback\SocratesModemIpcc` kernel callback published by `QcomAudio v2.4.8.0`
(`IPCC_CLIENT_MPSS (2)` `0x20000` GLINK / `0x20002` SMP2P forwarding without a
second ISR on `GIC 261`).

### Windows device result, 2026-12-14

`QcomAudio v2.4.8.0` (`out/QcomAudio_mpss_pkg`, SHA-256
`F81BF8994EF7C2564293417610AB70A60F7E166ED0B481949CDB84ECFC780795`) was staged
without hot-restarting `QcomAudio` (`pnputil /add-driver` +
`install_noreboot_arm64.exe` -> `AUDIO_STAGED_REBOOT_OK`) and activated via a
clean reboot to standalone UEFI v0.6 (`192.168.137.x`).

The signed `SocratesPasPrepProbe.sys` SHA-256 on the phone matched
`8048F0D688EA917D730A0F8AD474EA9A32671BF0BFEF5E9E747AB96140E68F0C`. In
`out/SocratesModem/ProbeV14-device.json`:

* `pasPrep.cmdDbStatus = "ok"`, `pasPrep.modemIpccCallback = true`.
* Verified live SM8550 `CMD_DB` ARC rails:
  * `xo.lvl`: `0x000300C0` (`4` levels, target index `3`)
  * `cx.lvl`: `0x00030000` (`10` levels, target index `7`)
  * `mss.lvl`: `0x00030060` (`7` levels, target index `6`)
  * `lcx.lvl`: `0x00030030` (`8` levels, target index `7`)
  * `lmx.lvl`: `0x00030040` (`5` levels, target index `4`)
* All v13 invariants remained clean (2.5 MiB RMTFS `MP_ASSIGN` share+reclaim
  `0x1F`, `ownerState = "hlos"`, `r0 = r1 = 0`, `scmCaps.availMask = 0x1FF`,
  27 RAM ranges, zero overlaps).
* SCM returned `50`, service deletion returned `1060` on recheck, temporary
  directory removed, and `QcomAudio v2.4.8.0` stayed `4 RUNNING`.

## ARM64 full 2.5 MiB RMTFS window MP_ASSIGN share + reclaim probe v13

Build with `python src/socrates/SocratesModem/tools/build_driver.py --out-dir out/SocratesModem/v13-build`
from the audit root, then package and verify with `tools/Package-Probe.ps1` and
`tests/Verify-Probe.ps1`. Use a fresh `SocratesRmtfsAssignProbe` service and
require exit 50, `STOPPED`, and a 220-byte `ProbeV13` record.

`ProbeV13` scales `ProbeV12` from 1 page to the **full 2.5 MiB (`0x280000`,
640 contiguous pages) RMTFS window** below 4 GiB, verifying physical contiguity,
cleaning/invalidating the full span (`dc civac`), performing a single
`QCOM_SCM_MP_ASSIGN` forward share (`{HLOS(3)}` -> `{HLOS(3):RW(6),
MSS_MSA(15):RW(6)}`), checking HLOS CPU canary read/write on **both page 0 and
page 639**, performing mandatory inverse reclaim (`{HLOS(3), MSS_MSA(15)}` ->
`{HLOS(3):RW(6)}`), re-verifying both endpoint canaries, and freeing the 2.5 MiB
allocation only when `ownerState == "hlos"`.

### Windows device result, 2026-12-14

Run on the standalone v0.6 Windows boot (`192.168.137.x`). The signed
`SocratesRmtfsAssignProbe.sys` SHA-256 on the phone matched
`DDB0988A759F4EFD956F1417E404B8D30033AE547FEB09A8C04E6DBE1573BA8D`.
In `out/SocratesModem/ProbeV13-device.json`:

* `mpAssignRoundtrip.status = "passed"`, `assignedBytes = 2621440` (`0x280000`),
  `stepMask = 0x0000001F` (`shareCalled`, `shareOk`, `reclaimCalled`,
  `reclaimOk`, `canaryOk`), `ownerState = "hlos"`, `shareR0 = 0x00000000`,
  `shareR1 = 0x00000000`, `reclaimR0 = 0x00000000`, `reclaimR1 = 0x00000000`.
* Proves that a full contiguous 2.5 MiB RMTFS window can be cleanly shared to
  `VMID_MSS_MSA` and cleanly reclaimed back to `VMID_HLOS` in a single
  `QCOM_SCM_MP_ASSIGN` call on `socrates` Windows 11 ARM64 without SHMBridge or
  multi-batch splitting.
* All v11/v10 invariants remained clean (27 RAM ranges, zero overlaps, 640
  pages, replay `0xFF`, transport `0x1F`, `scmCaps.availMask = 0x1FF`).
* SCM returned `50`, service deletion succeeded (`1060` on recheck), and
  cleanup completed cleanly.

## Historical ARM64 isolated 1-page MP_ASSIGN share + reclaim probe v12

Build with `python src/socrates/SocratesModem/tools/build_driver.py --out-dir out/SocratesModem/v12-build`
from the audit root, then package and verify with `tools/Package-Probe.ps1` and
`tests/Verify-Probe.ps1`. Use a fresh `SocratesAssignProbe` service and require
exit 50, `STOPPED`, and a 216-byte `ProbeV12` record.

`ProbeV12` extends `ProbeV11` by validating the verified `QCOM_SCM_MP_ASSIGN`
(`0x42000c16`, `arginfo = 0x1117`, 7 args with 56-byte `ext_args` in `x5`)
share + mandatory reclaim contract on **one private 4 KiB cached contiguous
scratch page** below 4 GiB (cleaned via `dc cvac` / `dc civac`; never touching
`0xccd00000`, `0xfdd00000`, MPSS, GLINK, DMA, NV, or SIM):

1. Forward share: `{VMID_HLOS (3)}` -> `{VMID_HLOS (3): RW (6), VMID_MSS_MSA (15): RW (6)}`.
2. Verify HLOS CPU canary read/write while shared.
3. Mandatory inverse reclaim: `{VMID_HLOS (3), VMID_MSS_MSA (15)}` -> `{VMID_HLOS (3): RW (6)}`.
4. Verify HLOS CPU canary read/write after reclaim and free the scratch page
   **only** if `radio_scm_can_free_window(owner_state)` is true (`RADIO_OWN_HLOS`).

### Windows device result, 2026-12-14

Run on the same standalone v0.6 Windows boot (`192.168.137.x`). The signed
`SocratesAssignProbe.sys` SHA-256 on the phone matched
`74F4CC65A37E0F12E6519A7F522827647783488E587429438BA53EA31B795E02`.
In `out/SocratesModem/ProbeV12-device.json`:

* `mpAssignRoundtrip.status = "passed"`, `stepMask = 0x0000001F` (all 5 steps:
  `shareCalled`, `shareOk`, `reclaimCalled`, `reclaimOk`, `canaryOk`),
  `ownerState = "hlos"`, `shareR0 = 0x00000000`, `shareR1 = 0x00000000`,
  `reclaimR0 = 0x00000000`, `reclaimR1 = 0x00000000`.
* Confirms that on `socrates` UEFI v0.6 Windows EL1, `QCOM_SCM_MP_ASSIGN`
  accepts cache-cleaned normal-memory `ext_args` / descriptor buffers directly
  (no `SHM_BRIDGE` setup required), grants `{HLOS:RW, MSS_MSA:RW}` without
  revoking HLOS CPU access, and cleanly reclaims back to `{HLOS:RW}` so pages
  can be safely freed back to Windows.
* All v11/v10 invariants remained clean (27 RAM ranges, zero overlaps, 640
  pages, replay `0xFF`, transport `0x1F`, `scmCaps.availMask = 0x1FF`).
* SCM returned `50` and `STOPPED`; service deletion returned `1060`; temporary
  directory was removed; `QcomAudio` remained `RUNNING` and `SHNG0001..0003`
  remained connected.

## Historical ARM64 read-only SCM capability probe v11

Build with `python src/socrates/SocratesModem/tools/build_driver.py --out-dir out/SocratesModem/v11-build`
from the audit root, then package and verify with `tools/Package-Probe.ps1` and
`tests/Verify-Probe.ps1`. Use a fresh `SocratesScmProbe` service and require
exit 50, `STOPPED`, and a 192-byte `ProbeV11` record.

`ProbeV11` extends `ProbeV10` with strictly read-only Qualcomm SCM64 SIP
queries (`QCOM_SCM_INFO_IS_CALL_AVAIL` `0x42000601` and
`QCOM_SCM_PAS_IS_SUPPORTED` `0x42000207`) via `src/radio_scm.h`. It never
invokes `MP_ASSIGN`, `SHM_BRIDGE`, or PAS start/stop.

### Windows device result, 2026-12-14

The standalone v0.6 image (`58f42eeb...`) was temporarily booted via Fastboot
(`fastboot -s SOCRATES_TEST_SERIAL boot out/UEFI-socrates-v0.6-windows.img`). The signed
`SocratesScmProbe.sys` SHA-256 on the phone matched
`EE70212E0165253C41F433F0646F4ABE3AD3DCCBDE50C4DF77BD1CF662A60C87`.
In `out/SocratesModem/ProbeV11-device.json`:

* All v10 invariants passed: 27 RAM ranges, both overlap masks `0x00000000`,
  640 verified pages, replay `0xFF`, transport `0x1F`, ADSP inbound `6`.
* `scmCaps.availMask = 0x1FF` (`queryErrors = 0`): all nine queried SCM calls
  reported **available** from Windows EL1 — `mpAssign` (`0x0c/0x16`),
  `shmBridgeEnable/Delete/Create` (`0x0c/0x1c..1e`), and
  `pasInitImage/MemSetup/AuthAndReset/Shutdown/IsSupported` (`0x02/0x01,02,05,06,07`).
* `scmCaps.pasMask = 0x00` (`queryErrors = 0`): `QCOM_SCM_PAS_IS_SUPPORTED`
  returned `r0 = 0, r1 = 0` for all four PAS IDs including live `ADSP (1)` and
  `ADSP_DTB (36)`, confirming that `0x42000207` is not a usable PAS-ID gate on
  SM8550 (consistent with Android `qcom_q6v5_pas.ko` never calling it).
* SCM returned `50` and `STOPPED`; service deletion returned `1060` on recheck;
  temporary directory was removed; `QcomAudio` remained `RUNNING` and
  `SHNG0001..0003` remained connected.

## Historical ARM64 GLINK transport replay v10

Build with `python src/socrates/SocratesModem/tools/build_driver.py --out-dir out/SocratesModem/v10-build`
from the audit root. Package and verify with `tools/Package-Probe.ps1`
and `tests/Verify-Probe.ps1` from this module. Use a fresh SocratesTransportProbe
service and check for exit 50, STOPPED and a new 180-byte ProbeV10 record.
Require 640 verified pages, replay 0xff and transport 0x1f.

The v10 test follows the v9 replay. It opens IPCRTR in private memory,
parses a wrapped command header in a synthetic 16 KiB FIFO, reassembles
a split QRTR header, dispatches an RMTFS OPEN and consumes GLINK CLOSE.
The parser supports only the replay command subset. A positive test does
not establish live messaging, interrupt delivery, DMA permissions or SIM state.

On 2026-12-14 local time, `android-rmtfs-v10-early.json` covered boot
seconds 0 through 33.245197. The device creation message for rmtfs appeared
at 2.390734 s. The vendor service reported a start time of 25.724327 s.
`android-boot-v10-early.json` recorded MPSS power-up at 28.923828 s and
running at 30.395347 s. No explicit hypervisor result was observed.
The live modem QRTR DT node listed five 2048-byte, three 8192-byte and
two 17408-byte intents. The synthetic test uses one 2048-byte buffer.

### Windows device result, 2026-12-14

The standalone v0.6 image was temporarily booted via Fastboot. The signed
driver SHA-256 on the phone matched
`3fdddb1db00ef093bf18e68b58f33874be040c223923d98cc8320753430df064`.
In `out/SocratesModem/ProbeV10-device.json` the 640-page allocation,
eight replay steps (0xff) and five transport steps (0x1f) all passed.
Both overlap masks were zero across 27 ranges. The two modem allocations
were 478 and 479 with four zero indices. The ADSP inbound flags were 6.
SCM returned 50 and STOPPED with a fresh 180-byte record. Service removal
returned 1060 on recheck. The temporary directory was removed, QcomAudio
stayed running and all three SHNG devices reported Started.

The archived msm_sharedmem.ko has GNU build ID
`9e1dca060d2098b6d132338c079fa8b59cb79a2c` and depends on secure_buffer.
On Android, run `python tools/capture_provider.py --serial SOCRATES_TEST_SERIAL` from
the module directory (with optional `--endpoint IPv4:port` and `--modules`).
The tool checks file hashes, falls back to read-only streaming extraction of
targeted members from the active `vendor_boot` ramdisk CPIO without saving or
transferring the full ramdisk, and compares GNU build IDs against live
`/sys/module/*/notes/.note.gnu.build-id` notes. The report is under
`out/SocratesModem/provider/modules.json`. Inspect the exact provider
implementation to interpret the assignment path. A matching module alone
cannot establish runtime hypervisor acceptance or Windows DMA visibility.

### Android secure_buffer and qcom-scm verification, 2026-12-14

Read-only wireless ADB capture (`socrates`, serial `SOCRATES_TEST_SERIAL`, slot `_a`,
root verified before read-only access) extracted targeted modules from
`/vendor_dlkm` and `/dev/block/by-name/vendor_boot_a` ramdisk CPIO without
writing to device storage or transferring the full 67 MiB ramdisk. All five
modules matched their live `/sys/module/*/notes/.note.gnu.build-id` notes
(`running_build_verified: true` in `out/SocratesModem/provider/modules.json`):

| Module | Source | SHA-256 | GNU Build ID | `.modinfo` depends |
| --- | --- | --- | --- | --- |
| `msm_sharedmem.ko` | `/vendor_dlkm/lib/modules/msm_sharedmem.ko` | `202777e0963c94633be731bbee76a8c47b06e41cb75fc88517a441f2e423b92f` | `9e1dca060d2098b6d132338c079fa8b59cb79a2c` | `secure_buffer` |
| `secure_buffer.ko` | `vendor_boot_a:lib/modules/secure_buffer.ko` | `d93fc02dac7300670e4f95b8e099f128b1c00da1f934b7ec3eb25cad9cea81e4` | `2451f787c12ecc82f28031ab6883a15f37daa5f7` | `qcom-scm` |
| `qcom-scm.ko` | `vendor_boot_a:lib/modules/qcom-scm.ko` | `70114e9b1871ad7bec7ccddf39d454afb2970fd1e5752f39f342e867e9eeac95` | `3092cc0b1dedcd91e2211ba4c4f5d48514b4da70` | *(none)* |
| `gh_rm_drv.ko` | `vendor_boot_a:lib/modules/gh_rm_drv.ko` | `827eacb8dfcece24e11e36f98b2f90774ea6b83cd12908c7b8c53c68c73b6e5b` | `069652df9499619e42091178d096b1698f90001d` | `gh_arm_drv,gh_msgq,gh_dbl` |
| `mem_buf.ko` | `vendor_boot_a:lib/modules/mem_buf.ko` | `92fe76dd4202943c4c06cd9b96d975dffbda4eb7ad3450dd5539469e1ce779e0` | `6de67089b003cc1ba5a3442509efd8fb476ee874` | `mem_buf_dev,qcom_dma_heaps,mem_buf_msgq` |

Static AArch64 ELF inspection of `secure_buffer.ko` (`alias=of:N*T*Cqcom,secure-buffer`,
`vermagic=5.15.78 SMP preempt mod_unload modversions aarch64`, `scmversion=g7f6910bab704`),
`msm_sharedmem.ko`, and `qcom-scm.ko` establishes:

* **Dependency chain**: `msm_sharedmem.ko` imports `hyp_assign_phys` from
  `secure_buffer.ko`; `secure_buffer.ko`'s sole cross-module import is
  `qcom_scm_assign_mem_regions` from `qcom-scm.ko`. Neither `gh_rm_drv.ko` nor
  `mem_buf.ko` is imported by `secure_buffer.ko`.
* **Call arguments from `msm_sharedmem_probe` (`0x2b8..0x348`)**: For `client_id == 1`
  (`rmtfs`) with `qcom,vm-nav-path` absent, `msm_sharedmem` calls
  `hyp_assign_phys(addr, size, {VMID_HLOS (3)}, 1, {VMID_HLOS (3), VMID_MSS_MSA (15)}, {6 (RW), 6 (RW)}, 2)`.
  On `-22` (`-EINVAL`) it logs `"hyp_assign_phys is not supported!"`; on any other
  nonzero error it logs `"hyp_assign_phys failed IPA=... err=%d"`; in **all** cases
  it still falls through to `__uio_register_device` at `0x3d4`.
* **`hyp_assign_phys` (`0x1b3c`), `hyp_assign_table` (`0x10dc`), and `batched_hyp_assign` (`0x1580`)**:
  * Returns `-517` (`-EPROBE_DEFER`) if `qcom_secure_buffer_probe` (`0x1f44`) has
    not stored its device pointer (`.bss+0`).
  * Wraps `(addr, (u32)size)` in a 1-entry `sg_table`, validates non-null/non-zero
    arguments (`-22` `-EINVAL`), allocates and DMA-maps (`DMA_TO_DEVICE`) the source
    VM list and 24-byte `dest_vm_and_perm_info` array (`dest_nelems * 24 <= 4096`,
    else `-12` `-ENOMEM`; vmalloc or DMA-map failure also returns `-12`).
  * `batched_hyp_assign` chunks up to 32 scatterlist entries or 2 MiB per
    `qcom_scm_assign_mem_regions` call. If `qcom_scm_assign_mem_regions` returns
    any nonzero status, it logs `KERN_INFO` `"batched_hyp_assign: Failed to assign
    memory protection, ret = %d"` and collapses the return value to `-99`
    (`-EADDRNOTAVAIL`) without rolling back earlier batches.
  * On success (`ret == 0`), `set_each_page_of_sg` (`0x1aa4`) clears `page->private`
    to `0` when `VMID_HLOS` (`3`) remains in `dest_vm_list`, or poisons it to
    `0xeeeeeeee` otherwise.
* **Underlying SMC in `qcom-scm.ko`**: `qcom_scm_assign_mem_regions` (`0x3f44`)
  converts the three kernel buffer pointers to physical addresses and calls
  `__qcom_scm_assign_mem` (`0x3e40`), which invokes `__scm_smc_call` ->
  `__arm_smccc_smc` with `ARM_SMCCC_OWNER_SIP (2)`, `QCOM_SCM_SVC_MP (0x0c)`,
  `QCOM_SCM_MP_ASSIGN (0x16)`, and `arginfo = 0x1117` (7 arguments).

**Compatibility and safety boundary**: This confirms that Android RMTFS memory
sharing uses direct `QCOM_SCM_SVC_MP / QCOM_SCM_MP_ASSIGN` SMC calls rather than
Gunyah `gh_rm_drv`. However, `msm_sharedmem`'s remove callback has no reverse
assignment, and no audited Windows or UEFI API on `socrates` currently proves
safe `VMID_HLOS <-> {VMID_HLOS, VMID_MSS_MSA}` sharing and guaranteed reclaim.
Remain stopped at offline compatibility analysis and Windows read-only memory
reservation checks: do not map `0xccd00000` or `0xfdd00000`, do not issue raw
SMC calls, and do not start MPSS, send live GLINK messages, or run DMA, NV or
SIM tests.

### Offline Windows SCM / PAS / SHMBridge / IPCC compatibility audit, 2026-12-14

Cross-referencing `qcom-scm.ko`, `out/SocratesModem/pas-v6/qcom_q6v5_pas.ko`,
and the deployed Windows `QcomAudio` driver (`SocratesAudio/src/qcom_aud_hw.c`,
`scm_arm64.S`) establishes the remaining offline contract for Windows:

* **Windows EL1 SMC64 path already exists**: `QcomAudio` executes yielding
  AArch64 SIP SMC64 calls (`0x42000201`, `0x42000202`, `0x42000205`,
  `0x42000206`) via `QcomSmcCall` (`smc #0`, `x0..x7`), resuming
  `QCOM_SCM_INTERRUPTED` (`r0 == 1`, preserving `x6`) and retrying `-12`
  (`QCOM_SCM_V2_EBUSY`), and already drives AOSS QMP (`0x0C300000`) and RPMh
  for ADSP PIL.
* **Extended-argument & SHMBridge gap (`args > 4`)**: Unlike ADSP PAS calls
  (`<= 4` args), `QCOM_SCM_MP_ASSIGN` (`0x42000c16`, `arginfo = 0x1117`, 7 args)
  passes args 3..6 via a 56-byte physical `ext_args` buffer in `x5`. In
  `qcom-scm.ko` (`__scm_smc_call`, `0x89ec..0x8ae8`), when
  `qtee_shmbridge_enabled == 1`, that 56-byte buffer is allocated from the
  default SHMBridge (`QCOM_SCM_MP_SHM_BRIDGE_ENABLE/DELETE/CREATE` =
  `0x0c / 0x1c, 0x1d, 0x1e`). Live Android DT exposes
  `/firmware/qtee_shmbridge` (`qcom,tee-shared-memory-bridge`) without
  `qcom,disable-shmbridge-support`. Windows UEFI does not run the Android
  SHMBridge driver, so `MP_ASSIGN` availability and SHMBridge policy must be
  checked read-only first before attempting any 1-page share/reclaim test.
* **MPSS DSM & PAS lifecycle in `qcom_q6v5_pas.ko`**: `setup_mpss_dsm_mem`
  (`0x9bc`) assigns `mpss_dsm_region@d4d00000` (`0x3300000` bytes) once from
  `{VMID_HLOS(3)}` to `{VMID_MSS_MSA(15): RW(6)}` exclusively via
  `hyp_assign_phys`; `adsp_stop` (`0x1834`) shuts down PAS `4` and `0x26` and
  sends QMP `off` without unassigning DSM.
* **Shared IPCC `GIC 261` ownership**: Deployed `QcomAudio` (`QcomAudIpccIsr`,
  `qcom_aud_hw.c:5997`) clears every `IPCC_RECV_ID_OFF` entry and currently
  dispatches only `IPCC_CLIENT_LPASS (3)`. `QcomAudio` already uses
  `ExCreateCallback` fanout for `QcomPower`, `QcomSensors`, and `QcomUsb`;
  modem IPCC delivery (`0x20000`, `0x20002`) must integrate via that single
  owner rather than registering a second ISR.
* **Offline host-tested SCM encoder & ownership state machine**: Added
  `src/radio_scm.h` and `tests/test_radio_scm.c` (wired into
  `tests/test_radio_host.py`). It validates ABI struct layouts (`16B`
  `memprot_info`, `24B` `dest_vm_and_perm_info`, `56B` `ext_args`), encodes
  read-only `IS_CALL_AVAIL` (`0x42000601`) and `PAS_IS_SUPPORTED`
  (`0x42000207`) queries, encodes both forward RMTFS share and mandatory
  inverse reclaim descriptors, and enforces a strict page-ownership state
  machine (`RADIO_OWN_HLOS` / `RADIO_OWN_SHARED_MSS` / `RADIO_OWN_STRANDED`)
  so pages whose reclaim fails can never be returned to the Windows allocator.

## Historical ARM64 RAM-only RMTFS replay v9

Use `python src/socrates/SocratesModem/tools/build_driver.py --out-dir out/SocratesModem/v9-build`
from the audit root. The archived package
is `out/SocratesModem/probe-v9.zip`. Use a fresh SocratesReplayProbe service
and require a new 176-byte ProbeV9 record, SCM status 50 and STOPPED.

The v8 scan and 640-page private allocation checks precede a synthetic
QRTR and QMI exchange. The two test sectors are zero-initialized pool
memory. Only the last sector of the private window holds pattern bytes.
The wire address is synthetic. No backing file, device mapping or QRTR
transmission is used. Successful steps set consecutive low bits in word 43.
Require 0xff for HELLO, OPEN, ALLOC, WRITE, READ, rejection of a one-byte
overrun, CLOSE and rejection of a stale handle. A zero mask also covers
an unavailable test fixture. This test cannot demonstrate MPSS DMA access.

The 2026-12-14 Windows run (local time) recorded 0xff in
`out/SocratesModem/ProbeV9-device.json`. All 640 pages were verified.
Both RAM masks were zero across 26 ranges. The ADSP flags were 6 and 0,
while the modem scan found only 478 and 479. No real NV data went to
the phone. The separate host backup replay passed with unchanged hashes.
The signed image matched the remote SHA-256
`7423eadccdcbeab13f3f831522d5df2755a4f782b0bae7179e880d305dcd775e`.
The probe exited with SCM code 50, STOPPED and a fresh 176-byte record.
The service and temporary directory were removed. QcomAudio remained
running and SHNG0001 through SHNG0003 reported Started.

For the next Android observation, collect `tools/capture_rmtfs.py` as early
as ADB and root allow. Explicit provider errors and unsupported messages
are evidence. An absent message or successful UIO registration cannot
establish that the hypervisor accepted the sharing request.

## Historical ARM64 private window probe v8

Build with `python src/socrates/SocratesModem/tools/build_driver.py --out-dir out/SocratesModem/v8-build`
from the audit root. Use `tools/Package-Probe.ps1` and `tests/Verify-Probe.ps1`
from this module for `out/SocratesModem/probe-v8.zip`. Require the standalone
v0.6 Windows image, running QcomAudio, all three SHNG devices, a fresh
SocratesWindowProbe service and an authenticated driver hash. Check for SCM
status 50, STOPPED and a fresh 172-byte ProbeV8 result before cleanup.

The last two words report the private allocation status and verified page
count. After the v7 range and partition scans succeed, the driver requests
one 0x280000-byte cached contiguous Windows allocation below 4 GiB. It
checks every 4096-byte page's physical address and frees the allocation.
It never accesses the buffer contents, publishes its address, passes it to
another processor or asks for a hypervisor transition. Only verified with
640 pages is a pass. A failure can reflect fragmentation. Success proves
only CPU physical layout at that instant, with no evidence of DMA visibility.

### Windows device result, 2026-12-13

`out/SocratesModem/ProbeV8-device.json` recorded 640 verified pages
(2,621,440 bytes) below 4 GiB. Both overlap masks were zero across 26
Windows RAM ranges. The ADSP inbound and outbound flags were 0x06 and
0x00. MPSS items 435, 428 and 480 were absent and its four GLINK indices
remained zero. No MPSS activation, DMA sharing, hypervisor call or NV
operation was performed. The Windows boot was already online when tested.

The signed image matched the device SHA-256
`181119ba80dcc6378740dd51e5a68bef269f7040b742a093e40417d0c6b71d51`.
SCM returned 50 and STOPPED with a fresh 172-byte record. After cleanup
the service query returned 1060 and the temporary folder was absent.
QcomAudio remained running and SHNG0001 through SHNG0003 reported Started.

### Android address source

The pinned vendor module `out/SocratesModem/msm_sharedmem.ko` has SHA-256
`202777e0963c94633be731bbee76a8c47b06e41cb75fc88517a441f2e423b92f`.
Its .text offsets below come from the AArch64 relocatable object. The
live UIO node listed only compatible, name, qcom,client-id, reg and reg-names.
`android-rmtfs-v8.json` records client 1, reg [0, 0x280000] and UIO
0xfdd00000. This address is a sample from a dynamic allocation.

* 0x18c through 0x1e0 use dma_alloc_attrs for a zero resource start.
  The guard-memory option adds two pages and shifts the exposed start by
  one page. This phone lacks qcom,guard-memory.
* 0x298 through 0x348 check qcom,vm-nav-path and client 1 before
  hyp_assign_phys. The node lacks qcom,vm-nav-path. UIO registration at
  0x3d4 can also follow a -22 return at 0x354. A registered UIO device
  therefore cannot establish success of the hypervisor call.
* The remove callback at 0x420 unregisters UIO. There is no explicit
  allocation release or reverse assignment in this callback. Do not infer
  a safe Windows teardown sequence from it.

## Historical SMP2P probe v7

Build from the audit root with
`python src/socrates/SocratesModem/tools/build_driver.py --out-dir out/SocratesModem/v7-build`.
Package with `tools/Package-Probe.ps1` from this module and check
`out/SocratesModem/probe-v7.zip` with `tests/Verify-Probe.ps1`. V7 uses
SocratesHandshakeProbe and a 164-byte ProbeV7 record. The last four
status/value pairs cover 435, 428, 443 and 429. Only a valid entry has
meaningful flags. Both reads must agree on the masked state. Inbound
keeps bits 0, 1, 2, 3 and 7. Outbound keeps stop bit 0.

On 2026-12-13 the Windows-only v0.6 boot returned 27 ordinary RAM ranges
and two zero overlap masks. In `out/SocratesModem/ProbeV7-device.json`,
ADSP slave-kernel was valid with 0x06 (ready and handover) and master-kernel
was valid with stop clear. Neither MPSS item was allocated. Item 480
remained absent on the modem side and all four modem indices were zero.
The probe returned SCM code 50 and STOPPED. The service was removed (1060),
the temporary directory was verified absent, QcomAudio was running and
all three SHNG devices reported Started. No interrupt, MPSS, FIFO or NV writes.

The preceding Android boot recorded vendor.rmt_storage start at 25.727026 s
and MPSS power-up at 28.939149 s. This is an observed order. It does not
prove that RMTFS was ready at power-up. The daemon held /dev/uio0 during
the later sample. See `android-rmtfs-v7-confirmed.json` and
`android-boot-v7.json` in the output folder. The DT reg pair is
0 and 0x280000, while UIO reports 0xfdd00000 and 0x280000. The provider
is msm_sharedmem (qcom,sharedmem-uio, client 1). See the v8 evidence above.
Do not assume either UEFI or Android candidate can be used for DMA.

## Historical paired SMEM probe v6

### Verified on Windows, 2026-12-13

The standalone v0.2 boot had SHNG0001 only. SHNG0002 and SHNG0003 were
disconnected and QcomAudio was stopped. No probe was loaded on that boot.
The audit-root script `build_socrates_v06_windows.py` builds a Windows-only
entry point in an isolated copy of the prepared v06 VM source tree. Run
`python3 build_socrates_v06_windows.py` in a dedicated VM output folder.
It reuses the standalone shim and appended DTB from v0.2. The tested
`out/UEFI-socrates-v0.6-windows.img` (647168 bytes) has SHA-256
`58f42eebbbb681b33a57d7bdf66a4d517ca7f6f6cadea8abb7be9f53c0cc3992`.
It booted with `fastboot -s SOCRATES_TEST_SERIAL boot` without flashing. All three
SHNG devices reported Started before and after the probe.

`out/SocratesModem/ProbeV6-device.json` records 27 Windows RAM ranges
and zero overlap for both masks. The paired scans found the following sizes
in bytes. A dash means the allocator scan did not find that item.

| Peer | Headers | 478 | 479 TX | 480 RX | Inbound SMP2P | Outbound SMP2P |
| --- | ---: | ---: | ---: | ---: | --- | --- |
| MPSS | 2 | 32 | 16384 | - | 435 absent | 428 absent |
| ADSP | 10 | 32 | 16384 | 16384 | 443 = 340 | 429 = 340 |

Both samples of the four MPSS indices were zero, matching v5. ADSP provides
a positive control for the header parser. This snapshot cannot establish
the power state of MPSS, secure ownership of memory or any NV condition.
SCM returned 50, STOPPED and a fresh 132-byte result. Service deletion
was verified by error 1060, the temporary folder was removed and QcomAudio
remained running. No MPSS activation, FIFO writes or NV access took place.

The archived package is `out/SocratesModem/probe-v6.zip`. Require a fresh
SocratesPairProbe service, SCM exit code 50, STOPPED and a 132-byte ProbeV6
record. Require both RAM masks to be zero before interpreting SMEM. The
additional mask checks MPSS, its DTB, IPA, IPA GSI, DSM and Android RMTFS.
The driver skips all SMEM mappings if either mask is nonzero.

Compare the modem scan to the v5 results below. Use ADSP as a positive
control only if the audio driver is running and the ADSP header scan completes.
ADSP uses its own cache line value and host ID 2. Look for descriptor 478,
both FIFOs 479/480 and SMP2P items 443/429. No ADSP payload is read.
For MPSS, the [SMP2P binding](https://github.com/torvalds/linux/blob/09a36f3815fa2b8b490d085bd52abe1817fe9b25/Documentation/devicetree/bindings/soc/qcom/qcom,smp2p.yaml#L56-L60)
and the local DTB put inbound 435 before outbound 428. The probe never
allocates either. A difference between the partitions cannot authorize
MPSS startup or establish DMA ownership.

The 2026-12-13 Android capture in `out/SocratesModem/android-observed-v6.json`
identifies qcom_q6v5_pas, SMP2P, the CX/MSS regulators, clock controller
and two interconnects. IPCRTR binds to qcom_smd_qrtr. UIO rmtfs uses
msm_sharedmem with client ID 1, offset zero, base 0xfdd00000 and size
0x280000. Client ID 1 does not establish a QRTR peer address.
The boot trace in `android-boot-v5.json` shows power-up at 29.051604 s,
32 direct firmware lookup misses, 32 sysfs fallback events and running
at 30.580450 s. SMEM debugfs was unavailable.

The phone and local copy of `/vendor_dlkm/lib/modules/qcom_q6v5_pas.ko`
in `out/SocratesModem/pas-v6` have SHA-256
`b0c8f7764dc95ddc571d42c1a0d833cfa8c6934b30e46662c29624b66b49918b`.
The ELF OF match for qcom,kalama-modem-pas points to kalama_mpss_resource.
Its BTF layout and relocations identify modem.mdt (PAS 4), modem_dtb.mdt
(PAS 0x26), minidump 3, auto_boot enabled, a 32-bit DMA address limit
and required DSM setup. The QMP name is modem. These settings describe
this vendor kernel only. They do not establish Windows SCM access.

## Historical v5 results

The v5 probe adds five
words to v4. It checks the offset and size of item 478 before sampling
TX tail, TX head, RX tail and RX head twice. A stable result requires
aligned in-range indices and zeros for any missing FIFO. It never reads
FIFO contents. The two samples are consecutive, with no time delay.

On 2026-12-13 `out/SocratesModem/ProbeV5-device.json` recorded 26 RAM
ranges, overlap mask zero, two headers matching v4 and four stable zero
indices. SCM returned 50, STOPPED and a fresh 100-byte ProbeV5 value.
The temporary service was deleted (1060 on recheck) and its files removed.
QcomAudio remained running and all three SHNG devices reported Started.
No MPSS start, IPCC changes, FIFO writes or NV operations were attempted.

### Startup dependencies

| Area | Evidence on socrates | Remaining question |
| --- | --- | --- |
| Transport | Items 478 and 479 present. No 480, 435 or 428 in this partition. | Which allocations can be observed on Android with MPSS running? |
| PAS | The local DTB names qcom,kalama-modem-pas and references MPSS, DTB, CMA and a separate mpss_dsm_mem_reg. The module supplies both PAS IDs. | Verify Windows memory ownership and secure firmware support. |
| Power | DTB declares xo, cx-supply (cxlvl), mx-supply (msslvl), qcom,signal-aop, QMP at c300000 and rproc_ddr/crypto_ddr interconnects. | Determine vendor sequencing and Windows ownership before attempting any votes. |
| Notifications | Watchdog SPI 264 plus SMP2P bits 0 fatal, 1 ready, 2 handover, 3 stop-ack and 7 shutdown-ack. | Shared IPCC interrupt ownership remains unresolved. |
| Storage | Android UIO and UEFI named RMTFS windows disagree. | Confirm Android service timing and window on the next boot. Never infer Windows DMA ownership from the RAM mask. |

Upstream [GLINK SMEM](https://github.com/torvalds/linux/blob/09a36f3815fa2b8b490d085bd52abe1817fe9b25/drivers/rpmsg/qcom_glink_smem.c)
allocates 478 and 479 locally and looks up 480 for incoming traffic.
The snapshot alone cannot identify the allocator or establish MPSS state.
Upstream [SM8550 PAS](https://github.com/torvalds/linux/blob/09a36f3815fa2b8b490d085bd52abe1817fe9b25/drivers/remoteproc/qcom_q6v5_pas.c)
uses modem.mdt and modem_dtb.mdt, PAS IDs 4 and 0x26, secure memory
assignment and a ready handshake. The vendor resource above confirms both IDs.

After a manual Android boot run `python tools/capture_boot.py --serial SOCRATES_TEST_SERIAL`
from the module directory early, then repeat the existing Android resource
capture. The boot report retains normalized events only. Missing debugfs or
expired kernel logs leave gaps. Absence of an event cannot establish its timing.

## Historical v4 results

After confirming
the v3 directory offsets and sizes, v4 maps the APPS/MPSS region read-only
and scans allocation headers twice. It skips payloads. The 80-byte ProbeV4
record extends v3 with scan status, header count and sizes for items
478, 479, 480, 435 and 428. Require start status 50, STOPPED and a fresh record.

The 2026-12-13 Windows capture in `out/SocratesModem/ProbeV4-device.json`
found two entries, 478 (32 bytes) and 479 (16384 bytes). No item 480 or
SMP2P items 435/428 were observed. This snapshot does not establish the
producer of the allocations or whether the modem is running. No FIFO bytes
were read and no interrupt handler was registered. The service was deleted.

## Historical v3 results

Windows 26200.6584
returned a stable directory in `out/SocratesModem/ProbeV3-device.json`.
Before loading, verify the actual
socrates board, Project Silicium firmware, running QcomAudio and the
SHNG0001, SHNG0002 and SHNG0003 devices. Check the v1 cleanup first.
These platform checks are in the wrapper. Direct service creation bypasses
them. The driver repeats the RAM check and skips the read on any overlap.
The only mapping is 0x81EFF000 through 0x81EFFFFF, read-only and noncached.
Read access can still fault if the platform denies access.

Require start code 50, STOPPED and a fresh 52-byte ProbeV3 record. The
first eight words use version 3 and the v2 range schema. Word 8 reports
parsed, skipped, allocation failure, mapping failure, unstable snapshot
or invalid table (0 through 5). Remaining words give offset and length
for APPS/MPSS and APPS/ADSP. A missing pair is all zero. Stop on errors
or missing partitions. No firmware start, FIFO access or IRQ changes.
The host GLINK test passes fragmented IPCRTR frames through QRTR and
checks an RMTFS OPEN reply. Live transport is still unverified.

## Historical v2 results

The v2 entry point checks the Windows RAM list against SMEM, IPCC, MSS, SPU
shared memory and both RMTFS candidates. It releases the list, records ProbeV2
and returns STATUS_NOT_SUPPORTED to decline residency. QRTR/RMTFS synthetic
tests remain host-only. No mapping, interrupt registration or device object.

The 2026-12-13 test used native WinRS commands on the phone and decoded the
record on the host. The local PowerShell wrapper supports a dry run or explicit
`-Run` in elevated ARM64 PowerShell. Require all three observations together:
SCM status 50, STOPPED and a valid new 32-byte result in a fresh service key.
All three were verified. The 26 RAM ranges gave mask 0. Service deletion was
confirmed by error 1060 and the temporary directory was removed. A clear
mask alone does not establish ownership, mapping permissions or DMA isolation.
See [UEFI evidence](UEFI_CHECK.md) for the RMTFS discrepancy.

See out/SocratesModem/ProbeV2-device.json, windows-acpi.txt and glink-map.json.
IPCC SPI 229 maps to GIC interrupt 261, already used by QcomAudio. Do not
register a second exclusive handler or drain the shared IPCC queue.
See the Android observations below before designing a shared interrupt handler.

Android reported remoteproc2 (4080000.remoteproc-mss) running with RPMsg
channels IPCRTR and modem_apps. The RMTFS window matched the earlier reading.
The lookup utility returned no service listing. Peer IDs, ports and simulated
addresses in the test are fixtures. Verify Windows resources and GLINK routing
independently before considering a hardware build.

## Android observations on 2026-12-13

Two root read-only snapshots under out/SocratesModem, android-observed.json
and android-runtime.json, were taken about 150 seconds apart. The second
adds live device-tree properties. Both show a running modem.mdt, IPCRTR,
modem_apps and RMTFS at 0xFDD00000 with size 0x280000. The SMEM controller
references phandle 90, a 2 MiB region at 0x81D00000. The modem edge uses
remote PID 1, mailbox [64,2,0] and SMP2P [64,2,2], items 435 and 428.

| Source | Hardware ID | First IRQ total | Second IRQ total |
| --- | --- | ---: | ---: |
| ipcc_0 | GIC 261 | 18811 | 19757 |
| glink-native-modem | 0x20000 | 3591 | 3598 |
| glink-native-adsp | 0x30000 | 14921 | 15973 |

The totals sum all eight CPU columns. Parent IRQs may carry multiple events.
The local SocratesAudio QcomAudIpccIsr clears each ID before checking LPASS
and schedules only LPASS work. Its startup drain also clears pending IDs.
Check the deployed driver revision before integration. radio_ipcc.h classifies
synthetic mixed IDs on the host only. The phone's audio driver is unchanged.
The single interrupt owner must dispatch pending work to both clients without
losing non-LPASS events. An IRQ count does not prove a QMI response.

# SM8550-WoA-Camera Technical Architecture & Hardware Notes

This document summarizes the architecture, hardware errata mitigations, ABI conventions, and verification workflow for the SM8550 (Snapdragon 8 Gen 2 / Titan 780 CAMSS) native Windows 11 ARM64 quad-camera stack verified on Redmi K60 Pro (`socrates`).

---

## 1. Two-Layer Split Architecture

1. **Minimal Kernel WDM HAL (`K60CamHal.sys`, `AUTO_START`)**
   - Manages power rails, CAMCC clocks, sensor resets, CCI I2C transactions, DW9825A VCM focus actuator (`@0x0C`, `pos << 6`), and PM8550 SPMI v7 MVFlash.
   - Pre-allocates **3 × 15 MB (`0xF00000`)** physically contiguous DMA buffers (`slots=3`, `MmCached` + `dc civac`) in `DriverEntry()` using 36-bit physical addresses (`< 64 GB`).
   - Performs SOF-synchronized buffer flipping (`VFEL_BUS_WM_IMAGE_ADDR` + `RUP_AUP`), VBlank-synchronized 3A/VCM updates, and an in-place CSID fault recovery watchdog.
   - Enforces hardware safety invariants on `IRP_MJ_CLOSE` and `DriverUnload`: immediately turns off flash/torch, stops active streams, and powers down sensors cleanly without touching shared RPMh rails (e.g., `ldob16`) or unrelated GPIOs (`GPIO 0/1` audio PA, `GPIO 32..39` TZ).
2. **User-Mode Media Foundation Virtual Camera (`K60CamSource.dll`)**
   - Loaded on-demand by Windows 11 `FrameServer` (`svchost -k Camera`, `LOCAL SERVICE`).
   - Registers 4 independent `System + AllUsers` COM virtual cameras exposing two pins each:
     - **Stream 0**: Live Preview / Video (`NV12`, 720p / 1080p / 4:3)
     - **Stream 1**: Dedicated Still Image Pin (`PINNAME_IMAGE`, `{38A0CD98-D49B-4CE8-B48A-344667A17830}`)
   - Runs a 4-thread Win32 Threadpool Soft-ISP v2 + Auto-HDR LTM + 3A/CDAF + 4-frame ZSL RAW10 still denoising pipeline entirely in user mode.

---

## 2. Four-Sensor Hardware Matrix (Redmi K60 Pro / `socrates`)

All 4 sensors output 10-bit packed **RAW10 (`BGGR`, BLC = 64)**:

| Index | Sensor | Raw Mode | PHY / CCI / Clock / Reset | CLSID |
| :---: | :--- | :--- | :--- | :--- |
| 0 | Sony IMX800 (Rear Main) | `4096×3072` RAW10 | 3-Trio 3.0 Gsps C-PHY (`CSIPHY5`), `CCI0 m0 @0x10`, `MCLK2` (G102), `RST2` (G118) | `{A60C0001-8550-4B60-9001-534F43524154}` |
| 1 | OmniVision OV16A1Q (Front) | `2304×1728` RAW10 | 4-lane D-PHY (`CSIPHY4`), `CCI2 m0 @0x10` (G74/75), `MCLK0` (G100), `RST4` (G120) | `{A60C0002-8550-4B60-9002-534F43524154}` |
| 2 | OmniVision OV08D10 (Rear UW) | `3264×2448` RAW10 | 2-lane D-PHY (`CSIPHY2`), `CCI0 m1 @0x36` (G112/113), `MCLK1` (G101), `RST1` (G117) | `{A60C0003-8550-4B60-9003-534F43524154}` |
| 3 | OmniVision OV02B10 (Rear Macro) | `1600×1200` RAW10 | 1-lane D-PHY (`CSIPHY3`), `CCI1 m0 @0x3C` (G114/115), `MCLK3` (G103), `RST3` (G119) | `{A60C0004-8550-4B60-9004-534F43524154}` |

---

## 3. Key Hardware Errata & Engineering Solutions

### 3.1 SMMU Identity Bypass & 36-Bit PA Triple Buffering (`slots=3`)
- `apps-smmu@15000000` uses `SMR[11] = 0x80200800 -> CB9 (M=0 Bypass)`.
- `VFEL_BUS_WM_IMAGE_ADDR` accepts `PA >> 8` (40-bit PA capable) and `msm_cam_smmu_ife` covers 36-bit physical memory (`< 64 GB`).
- Allocating strictly `< 4 GB` degrades to 1 slot (`slots=1`) or `ERROR_NO_SYSTEM_RESOURCES (1450)` after long uptime due to physical fragmentation, causing horizontal tearing during video recording.
- Pre-allocating `3 × 15 MB` in `DriverEntry()` with `< 4 GB` preference and automatic `< 64 GB` fallback guarantees tear-free `slots=3` operation; if degraded to 2 slots, `readingSlot` pinning prevents overwrite races.

### 3.2 IMX800 Stability & Eliminating `CCIF_VIOLATION` Freezes
- `RUP_AUP` must arm the next buffer at **SOF**, never on `BUF_DONE` (which can miss the `< 1 ms` VBlank window).
- Exposure is clamped to `exp <= 7436` (`frame_length_lines 7484 - 48`). Analog gain uses the factory formula `reg(0x0204..0x0205) = 16384 - 16384 / real_gain` guarded by `0x0104` Group Hold.
- Streaming raises `CPHY_RX` / `IFE_LITE` / `IFE_LITE_CSID` to **480 MHz (`0x104`)**, enables `CSID_RDI_ERR_RECOVERY_CFG0 = 0x9`, sets `ExSetTimerResolution(10000, TRUE)`, unconditionally clears all 4 `IRQ_CLEAR` registers before `CSID_IRQ_CMD = 1`, and backs streaming with an automatic `CCIF_VIOLATION`/SOF-timeout in-place recovery watchdog + `activeWaiters`/`waitersZeroEvent` synchronization.
- User-mode `CK60MediaStream::RunWorker()` never drops a `RequestSample` token on transient `WAIT_FRAME` timeouts; it returns the cached `lastGoodNv12` frame to keep `FrameServer` alive.

### 3.3 PM8550 SPMI v7 Flash & Torch (`0x0C400000`)
- SPMI Arbiter v7 base registers: `CORE = 0x0C400000`, `CNFG = 0x0C42D000`, `OBSRVR = 0x0C440000`, `CHNLS = 0x0C500000`.
- `SID=1 @ 0xEE00` (`PPID=0x1EE`, `apid=591`, `write_ee=0 APPS`, `type=0x18`, `subtype=0x07 MVFLASH_4CH`).
- Kernel-enforced hard limits: `TORCH <= 300 mA`, `STROBE <= 1000 mA`, hardware safety timer `<= 1000 ms`, unconditional off on close/unload.
- Exposed via synchronous 32-byte `K60_EXTPROP_VAL_PAYLOAD` (`TORCHMODE=8`, `FLASHMODE=9`, without `ASYNCCONTROL`) on rear cameras only.

### 3.4 Windows 11 Orientation Persistence (`_PLD`)
- The K60 Pro OLED panel is portrait-native (`1440×3200`) rendered in landscape (`DMDO_270`):
  - **Rear cameras (`Panel=BACK`)**: Soft-ISP rotates `90° CW` into native portrait NV12 + `_PLD Panel=BACK, Rotation=90°`.
  - **Front camera (`Panel=FRONT`)**: Soft-ISP outputs landscape NV12 (`0°`) + `_PLD Panel=FRONT, Rotation=0°`.
- Setting interface `_PLD` via `cfgmgr32` alone is ephemeral and overwritten on reboot by `FrameServerMonitor`. Always persist via `k60cam_reg.exe register 90 0`, which writes `DEVPKEY_Device_PhysicalDeviceLocation` through `IMFVirtualCamera::AddProperty`.

### 3.5 Windows 11 `FrameServer` Dual-Pin & Extended Controls ABI
- `MF_DEVICESTREAM_STREAM_ID` ends with `0xF9`; `MF_DEVICEMFT_SENSORPROFILE_COLLECTION` is attached *after* `CopyAllItems`.
- Pro-mode and ROI controls (`WHITEBALANCEMODE=11`, `EXPOSUREMODE=12`, `FOCUSMODE=13`, `EVCOMPENSATION=16`, `ROI_ISPCONTROL=22`, `ISO_ADVANCED=26`) declare `ASYNCCONTROL` (`FOCUSMODE` and `ROI_ISPCONTROL` also set `CANCELLABLE`) and implement `IKsControl::KsEvent(KSEVENTSETID_ExtendedCameraControl)` to avoid `0x8007064a`.
- `CK60MediaStream::StartStream()` keeps Stream 0 hot when already running at the requested resolution so triggering Stream 1 (`PINNAME_IMAGE`) achieves `~0.30 s` shutter latency instead of restarting preview.

### 3.6 Soft-ISP v2, Auto-HDR LTM & 3A Tuning (`k60cam_isp.h`)
- **Performance**: 4-thread `K60ParallelFor` + 64-row cache-tiled transpose + division-free UV denoise LUT + zero-copy ZSL buffer `std::vector::swap()` sustains **30.07 FPS** at `1080×1920`.
- **Image Quality**: 33×256 2D LTM LUT uses linear `locY` interpolation (preventing contour banding) and lifts shadows without crushing highlights; AWB samples mid-gray `[24..720]` pixels with physical floors (`rGain >= 1.10`, `bGain >= 1.05`) and smooth highlight desaturation roll-off above `87.5%` white cap; AE uses highlight-protection hysteresis (`overFrac > 3.5%` / `softHi >= 3.5%`) interlocked with a 2.5 s CDAF lock cooldown to prevent hunting on bright displays.

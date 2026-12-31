# GoodixFod

Windows Hello WBDI fingerprint stack for the **Goodix FOD** under-display optical
fingerprint sensor of the Redmi K60 Pro (`socrates`, SM8550, Windows 11 ARM64).

The Android properties of socrates identify the part as Goodix FOD
(`persist.vendor.sys.fp.vendor=goodix_fod`), built with an OFILM module
(`persist.vendor.sys.fp.module=ofilm`) and the `gfsocrates` Goodix HAL/TA. Following
the WoA-socrates module naming convention (compare `GoodixBerlinTouch`), this
driver folder is named **GoodixFod**.

## Components

| File | Role |
| --- | --- |
| `GoodixFod.inf` / `GoodixFod.sys` | WDM WBDI driver, class `Biometric`, service `GoodixFod`, root-enumerated hardware ID `ROOT\GOODIX_FOD` |
| `GoodixFodEngine.dll` | WBF engine adapter in `System32\WinBioPlugins` (`EngineAdapterBinary`) |
| `GoodixFodOverlay.exe` | LocalSystem service `GoodixFodOverlay`: dark target ring, pure-white FOD spot only while a finger is down, 60 ms settle -> TRIGGER, brightness boost |
| `GoodixFodAbi.h` | Shared driver/overlay ABI (state, TRIGGER/CANCEL, control device) |
| `src/GoodixFod.c` | WBDI driver implementation; waits for a finger-down TRIGGER before capturing one image per press |
| `src/GoodixFodEngine.c` | WBF engine adapter implementation |
| `src/GoodixFodOverlay.c` | FOD illumination service/broker/UI |
| `src/GoodixFodCore.h` + support headers | Shared Goodix QTEE / TA / sensor core (`QcomRpmh.c` is compiled and linked with the driver) |
| `src/memstub.c`, `src/kernel32.def` | Freestanding build support for the WBF engine |
| `LICENSE`, `THIRD-PARTY-NOTICES.txt` | Licensing information (see below) |

The FOD control device is `\Device\GoodixFodCtrl` (`\\.\GoodixFodCtrl` for user mode).
The WBF database GUID is `{53C0A7F4-2F8C-4C1A-9B6D-534F43524154}` (kept stable so an
existing Windows Hello database can be reused where Windows allows it).

### Illumination / trigger protocol

1. Windows Hello sends `IOCTL_BIOMETRIC_CAPTURE_DATA`. The driver publishes
   `armed=1`, `feedback=ARMED` and a sequence number, then waits (no blind captures).
2. The overlay polls `IOCTL_GOODIX_FOD_GET_STATE`, shows a dark target ring at the FOD
   position (centre 720,2882 on the 1440x3200 panel) and, on `WM_POINTERDOWN`,
   immediately paints a pure-white disc (radius 180 px) and consumes the touch.
3. After a 60 ms settle it sends `IOCTL_GOODIX_FOD_TRIGGER` with the armed sequence.
   The driver validates the trigger and performs exactly one
   `wake -> setExpo -> captureImage -> algoEnroll/algoAuth` cycle.
4. If the TA returns a quality/partial error (1011/1013/1014), the driver does not
   complete the capture request; it re-arms and waits for the next press. Accepted
   enrollment samples, a match, a definitive NOT_MATCH or a lockout finish the
   capture request in the usual WBDI way.
5. On finger-up the overlay goes back to the dark target ring and sends
   `IOCTL_GOODIX_FOD_CANCEL` (clears a not-yet-consumed trigger).
6. With no enrolled templates (`finger_count == 0`), the initial IDENTIFY probe is
   answered immediately as NOT_MATCH (status 1004) so Windows Hello "Set up" can
   proceed to enrollment without waiting for a finger. `COMMIT_ENROLL` marks the
   database as populated.
7. Brightness is raised to 100% via `\\.\LCD` while a capture is armed and restored
   afterwards. The white disc itself is **only** shown while the finger is down.

The two-step trigger (Android-style finger-down light, then one capture) is what
makes the optical FOD reliable on Windows; a free-running capture loop sees mostly
frames without light/finger.

### TA template reconciliation

Windows Settings deletes the WBF storage record but cannot address the Goodix TA
directly. Before `IOCTL_BFP_BEGIN_ENROLL`, `GoodixFodEngine.dll` calls
`IOCTL_BFP_ENUMERATE` (TA BIO `{1000,7}`) and compares the TA `(group, finger id)`
list with the `TemplateBlob` markers of the configured WinBio database. TA templates
missing from storage are removed with `IOCTL_BFP_REMOVE_FINGER` (TA BIO `{1000,6}`);
valid templates are left in place and the driver flushes `goodix_state` after removal.
The reconciliation aborts without deleting anything if the storage query/iteration or
a template marker is not fully readable. This frees slots taken by templates deleted
in Settings before the next enrollment, instead of failing a new enrollment with TA
status 1007 (`GF_ERROR_FINGER_GROUP_FULL`).

## Build

The release binaries are built on Linux with Clang/LLD 19.x and the Windows SDK/WDK
10.0.28000.0 (freestanding, no CRT), then signed. The repository does not ship
binaries or private signing keys. The tested toolchain commands are below; adapt
`<WDK>`/`<SDK>` to local paths.

**Driver** (compile `GoodixFod.c` and `QcomRpmh.c`, then link):

```sh
clang --target=aarch64-pc-windows-msvc -fms-extensions -fms-compatibility \
  -fms-compatibility-version=19.38 -D_ARM64_ -DARM64 -D_WIN64 -D_KERNEL_MODE \
  -DNTDDI_VERSION=0x0A00000F -ffreestanding -fno-builtin -fno-stack-protector \
  -mno-stack-arg-probe -O2 -I src \
  -isystem <WDK>/Include/10.0.28000.0/km -isystem <WDK>/Include/10.0.28000.0/shared \
  -isystem <WDK>/Include/10.0.28000.0/km/crt \
  -isystem <SDK>/Include/10.0.28000.0/shared -isystem <SDK>/Include/10.0.28000.0/um \
  -c src/GoodixFod.c -o GoodixFod.obj
clang ... -c src/QcomRpmh.c -o QcomRpmh.obj
lld-link /DRIVER /SUBSYSTEM:NATIVE,10.00 /OSVERSION:10.0 /BASE:0x1C0000000 \
  /DYNAMICBASE /HIGHENTROPYVA /FIXED:NO /NXCOMPAT /TSAWARE:NO /INTEGRITYCHECK \
  /INCREMENTAL:NO /ENTRY:DriverEntry /OUT:GoodixFod.sys GoodixFod.obj QcomRpmh.obj \
  <WDK>/Lib/10.0.28000.0/km/ARM64/{ntoskrnl,hal,libcntpr,bufferoverflowfastfailk}.lib
```

**WBF engine** (user-mode, no CRT; `WbioQueryEngineInterface` is exported):

```sh
clang --target=aarch64-pc-windows-msvc -O2 -ffreestanding -fno-stack-protector \
  -fno-builtin -fno-exceptions -fno-rtti -I src -isystem <SDK>/Include/10.0.28000.0/ucrt \
  -isystem <SDK>/Include/10.0.28000.0/um -isystem <SDK>/Include/10.0.28000.0/shared \
  -c src/GoodixFodEngine.c -o GoodixFodEngine.obj
clang ... -c src/memstub.c -o memstub.obj
llvm-dlltool -m arm64 -d src/kernel32.def -l kernel32.lib
lld-link /DLL /NOENTRY /MACHINE:ARM64 /SUBSYSTEM:WINDOWS /NODEFAULTLIB \
  /INTEGRITYCHECK /OUT:GoodixFodEngine.dll GoodixFodEngine.obj memstub.obj kernel32.lib
```

**FOD overlay** (freestanding GUI executable, entry `GoodixFodEntry`, `.pdata` via
`-funwind-tables`; imports kernel32/user32/gdi32/advapi32):

```sh
clang --target=aarch64-pc-windows-msvc -O2 -ffreestanding -fno-stack-protector \
  -fno-builtin -fno-exceptions -fno-rtti -funwind-tables -I src \
  -isystem <SDK>/Include/10.0.28000.0/ucrt -isystem <SDK>/Include/10.0.28000.0/um \
  -isystem <SDK>/Include/10.0.28000.0/shared \
  -c src/GoodixFodOverlay.c -o GoodixFodOverlay.obj
lld-link /MACHINE:ARM64 /SUBSYSTEM:WINDOWS /NODEFAULTLIB /ENTRY:GoodixFodEntry \
  /INTEGRITYCHECK /OUT:GoodixFodOverlay.exe GoodixFodOverlay.obj \
  kernel32.lib user32.lib gdi32.lib advapi32.lib
```

**Signing**

Sign `GoodixFod.sys`, `GoodixFodEngine.dll`, `GoodixFodOverlay.exe`, generate
`GoodixFod.cat` with Inf2Cat (or MakeCat) for the ARM64 OS list and sign the catalog.
Use the repository's test certificate (`certs/socrates_test.cer`,
CN=SocratesWoATest2026) for a release build. The repository intentionally contains
only the public certificates; the signing private key is not committed. The author's
local test-signed bring-up package used a separate test certificate and is not part
of this repository.

## Firmware (not in this repository)

Goodix TA and calibration files are proprietary and device-specific. They are **not**
tracked here (`.gitignore` in this folder excludes `firmware/`). To use Windows Hello
you must provide them from your own Redmi K60 Pro:

```
drivers/GoodixFod/firmware/gfsocrates.elf        (assembled from gfsocrates.mdt + bNN)
drivers/GoodixFod/firmware/goodix_persist/       (calibration files, e.g. cali_data.so ...)
```

The installer copies them to `C:\Windows\System32\drivers\gfsocrates.elf` and
`...\drivers\goodix_persist\` if present; otherwise existing copies in
`System32\drivers` are kept. `goodix_state` (enrolled templates) is created if needed
and is never wiped by the installer. Never commit firmware, calibration, `goodix_state`,
logs, or device-specific identifiers to the repository.

## Install

The normal entry point is `tools/Install-SocratesDrivers.ps1`, which imports
`certs/*.cer` and then calls `tools/Install-GoodixFod.ps1` (`-SkipFingerprint` skips
this step). The helper can also be run standalone after the signing certificate is
trusted. It requires test signing (`bcdedit /set testsigning on`) and a reboot if the
mode was just enabled or if the service is marked for deletion.

The helper:

* stops `WbioSrvc` and `GoodixFodOverlay`;
* copies optional TA/calibration files and keeps `goodix_state`;
* installs `GoodixFodEngine.dll` to `System32\WinBioPlugins`;
* adds the signed driver package, creates `ROOT\GOODIX_FOD` if absent, binds the
  driver, and restarts the device;
* installs/starts the `GoodixFodOverlay` service in `%ProgramFiles%\GoodixFod`;
* prints device/WinBio configuration, recent Biometrics events and log tails.

Install logs are produced by the callers (the stand-alone test wrapper writes
`C:\Users\Public\socrates_fp_goodixfod_install.log`). Driver log:
`C:\Users\Public\socrates_fp.log` (recreated at each driver load). Overlay log:
`C:\Users\Public\socrates_fod.log` (append).

## Test

1. Settings > Accounts > Sign-in options > Fingerprint recognition (Windows Hello) >
   Set up.
2. While Windows Hello waits, a **dark target ring** appears at the bottom centre.
   Touch it: a **pure-white spot** is shown only while the finger is down. Hold ~1 s,
   lift completely, repeat for ~15 accepted samples.
3. If the TA rejects a sample, lift and press again; a single press triggers one capture.
4. Test lock screen (`Win+L`) without swiping, sleep/resume, and a cold reboot.
5. UAC on an administrator account is a consent-only prompt and does not invoke
   Windows Hello; a standard-user credential prompt was not tested.

The older SocratesFpWbdi test build was verified on a retail Redmi K60 Pro running
Windows 11 ARM64 26H2 for two-finger enrollment, Windows Hello unlock, zero-swipe lock
screen, sleep/resume and cold-boot unlock. The first GoodixFod **0.4.0** test-signed
package installed cleanly and authenticated the existing templates, but a new
enrollment was rejected by the TA with status `0x3EF` (1007,
`GF_ERROR_FINGER_GROUP_FULL`): after fingerprints had been deleted in Settings, the TA
still held five templates while WinBio storage had fewer records.

The **0.4.1** test-signed package (a3) was then tested on the same device running
Windows 11 ARM64 26H2:

* after the fingerprints had been deleted in Settings, the first new enrollment logged
  `WBDI: ENUMERATE count/hr=5`, removed all five orphan TA templates (`REMOVE rc=0`,
  `state flush after_remove`) and then enrolled successfully;
* five fingerprints were enrolled in succession. A sixth attempt logged
  `WBDI: ENUMERATE count/hr=5` with no `REMOVE`, then failed with TA 1007
  (`enroll failed: TA finger group full (1007)`): all five slots were full of valid
  templates;
* deleting fingerprints in Settings and adding again worked: the next enrollment
  pruned the now-orphaned TA templates and enrolled. The run completed 11 successful
  TA removals, 8 enrollments (120 accepted samples) and a state flush after every
  removal;
* the in-place 0.4.0 -> 0.4.1 installer update completed: `pnputil` returned 259 for
  the already-present package, the installer continued,
  `UpdateDriverForPlugAndPlayDevices` succeeded with `reboot=False`, the device
  restarted and `ROOT\GOODIX_FOD` reported `Status=OK`.

The authentication/identify path is unchanged from the previously verified 0.4.0
build. The release binaries still have to be signed with the repository certificate
(`SocratesWoATest2026`); the test build used a separate test certificate.

## Known limitations

* Deleting a fingerprint in Windows Settings removes the WBF storage record; the TA
  template itself is pruned before the next new enrollment (see "TA template
  reconciliation"). Templates are therefore not freed immediately when Settings
  deletes a record. A TA that was full of *orphaned* templates no longer blocks "Add a
  fingerprint": the orphan cleanup frees those slots first. For a clean reset: delete
  all fingerprints in Settings, stop `WbioSrvc`, remove
  `C:\Windows\System32\drivers\goodix_state`, then re-enroll (this PR does not add a
  reset switch to the installer).
* The Goodix TA group used by this driver holds at most **5** fingerprint templates
  (`SOC_MAX_FINGERS`). With five valid fingerprints enrolled, Windows Hello may still
  try to add another, but `BEGIN_ENROLL` receives TA status 1007
  (`GF_ERROR_FINGER_GROUP_FULL`); the driver logs `TA finger group full (1007)`. The
  `WBDI: ENUMERATE`/`REMOVE` lines immediately before it show whether cleanup had
  anything to prune: no `REMOVE` lines means all five slots are valid. Delete a
  fingerprint in Settings and add again; the next enrollment prunes the deleted
  template first. Supporting more than five fingerprints would need multiple TA groups
  and is not implemented.
* Windows Settings on the tested build exposes only whole-fingerprint removal. Up to
  five templates are supported (see the TA limit above).
* `Microsoft-Windows-Biometrics/Operational` event 1114 / 0x80098036 (optional
  `IOCTL_BIOMETRIC_GET_PRIVATE_SENSOR_TYPE` not implemented) is present; it is
  non-fatal in testing.
* A finger press triggers one capture; quality/partial errors need a new press.
* The driver requires test signing with the repository's test certificate until a
  production/attestation-signed release is available.
* The FOD overlay is a topmost layered window that covers only the FOD area while
  Windows Hello is armed. The zero-swipe lock screen works on the tested device.

- **v0.4.2.2 + `Adreno740 v2.19.26.5` (Hardware 1000-nit LHBM & Standby Recovery)**:
  - `GoodixFodOverlay.exe` automatically probes `Adreno740` WDDM escape `TOPAZGPU_NR_SOCRATES_FOD_HBM (0x10F0)` and activates the factory CSOT `42_02_0a` 1000-nit hardware Local HBM (LHBM) circle (`[596..844, 2758..3006]`) on finger-down with Xiaomi's `M11_PANEL_PA` dynamic `0xDF` / `0x87` AA-area brightness calibration (no background over-dimming across all brightness levels, 4 s hardware watchdog, automatic adapter re-probe after GPU reset/update, graceful fallback to `\\.\LCD` boost if older GPU KMD is installed or `HbmMode=0` is set in `HKLM\...\Services\GoodixFodOverlay\Parameters`).
  - `GoodixFod.sys` calls `soc_sensor_sleep()` on accepted enroll samples, performs bounded 2-frame in-press retries on `1011/1013/1014/1137`, resets `g_rpmb_inited` during session cleanup (fixing `0x423 GF_ERROR_UNTRUSTED_ENROLL` after in-place PnP restarts), refreshes `ldob9` (3.3 V) after idle/Modern Standby wake, and runs 2-tier automatic sensor recovery (`ldob9` + GPIO RESET + `{1002,13}`, escalating to full `{1002,2/6}` re-init) if wake or capture fails.
  - `tools/Extract-SocratesFirmware.py` (step `[7/7]`) now automatically merges `gfsocrates.mdt + .b00..b08` into `gfsocrates.elf` and extracts `goodix_persist/` from the user's own phone.

## Licensing

The combined GoodixFod stack is distributed under the **GNU Affero General Public
License v3.0 or later** (see `LICENSE`), because parts of the WBDI/QTEE transport and
WBF adapter are derived from or informed by
[SharkyWoA/FpcFingerprint](https://github.com/SharkyWoA/FpcFingerprint), which is
published under AGPL-3.0-or-later (note: that repository's source headers carry an
Apache-2.0 SPDX line, while its README and LICENSE state AGPL-3.0-or-later). The FOD
overlay and the TA orphan-template reconciliation include code adapted from
[frost-1256/spacewar-fingerprint](https://github.com/frost-1256/spacewar-fingerprint)
(MIT); see `THIRD-PARTY-NOTICES.txt`. Original helper headers retain their SPDX
identifiers. If the project wants a permissive-only license, the FpcFingerprint-derived
transport and engine portions would need to be re-implemented independently.

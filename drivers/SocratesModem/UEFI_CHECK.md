# Socrates v06 UEFI memory check

Checked 2026-12-13. This report distinguishes the active Socrates v06
artifact from the Sheng reference tree.

## Artifact identity

| Evidence | Result |
| --- | --- |
| Local `out/SILICIUM_UEFI_socrates_v06_dualboot.fd` | SHA-256 `4b56181dd074a441b65af9504e30a0e379ff900da2e879590748273d13ecd646` |
| VM `/home/vm/k60pro-woa/out_socrates/SILICIUM_UEFI_socrates_v06_dualboot.fd` | Same size, timestamp and SHA-256 |
| FD extracted from `boot_a_socrates_dualboot_v06.img` | Same SHA-256, stored at kernel offset `0x281b000` |
| v06 binary strings | Contains the reservation names listed below and the Socrates product strings |

This proves that the local v06 FD is the FD embedded in the v06 dual-boot
image. The VM build source file predates that FD and its reservation names are
present in the binary. Confidence that it describes the v06 map is high.

## v06 reservations relevant to the modem

| Purpose | Physical range | v06 mechanism |
| --- | --- | --- |
| MPSS firmware | `0x8a800000..0x9affffff` | Covered by `PIL Reserved gap0` |
| MPSS DTB | `0x9b000000..0x9b07ffff` | Covered by the same `PIL Reserved gap0` |
| IPA firmware | `0x9b080000..0x9b08ffff` | Explicit `MEM_RES / Reserv` descriptor |
| IPA GSI | `0x9b090000..0x9b099fff` | Explicit `MEM_RES / Reserv` descriptor |
| SPU modem shared memory | `0x9b2e0000..0x9b2fffff` | Explicit `MEM_RES / Reserv` descriptor |
| MPSS DSM | `0xd4d00000..0xd7ffffff` | Removed from the dynamic free-memory list and present in the Socrates FDT |
| Named RMTFS candidate | `0xccd00000..0xccf7ffff` | Explicit `MEM_RES / Reserv` descriptor |
| Android-observed RMTFS window | `0xfdd00000..0xfdf7ffff` | Falls inside the broader reserved `0xf3800000..0xff7fffff` HyperOS VM range |

`PIL Reserved gap0` is `0x10880000` bytes. It exactly covers the
`0x10800000` MPSS image carveout followed by the `0x80000` MPSS DTB
carveout. The misleading device-tree node suffix `@89800000` is not used as
the load address. Its `reg` value and the firmware both start at
`0x8a800000`.

The dynamic path parses the live ABL FDT and removes every enabled
`/reserved-memory` range and every FDT reservation-block entry from Windows
free memory. It also explicitly removes `0xd4d00000..0xd8000000`.

## Important gap

The v06 named RMTFS descriptor uses `0xccd00000`, while Android twice
reported UIO RMTFS at `0xfdd00000` with size `0x280000`. v06 does protect
the observed address indirectly through the large HyperOS VM reservation, but
the named descriptor is stale for this phone.

Neither candidate is a Windows allocation. The v8 module analysis in
[README.md](README.md) confirms that the Android driver allocates the window
dynamically on this device. Do not map either address or assume DMA access
from an exclusion in the Windows memory map.

## Evidence boundaries

- `src/UEFI-sheng/Library/MemoryMapLib/MemoryMapLib.c` was not used as proof.
  It is a reference checkout.
- The evidence source was the generated Socrates package on the build VM, the
  matching v06 FD, the v06 dual-boot image, and the generated
  `out_socrates/socrates_abl.dts`.
- The current host qualification script for MemoryMapLib does not compile
  because its stub lacks `ReadUnaligned16`. This is a test-harness gap. It
  does not change the binary identity evidence, but it prevents a fresh
  end-to-end host simulation claim.
- On 2026-12-13 the Windows-only v0.6 build returned 27 ordinary RAM ranges.
  Both overlap masks were zero in `out/SocratesModem/ProbeV6-device.json`.
  The driver kept only the count and overlap results. This does not establish
  ownership or mapping permissions for RMTFS, MPSS or other excluded ranges.

## Go or stop decision

The v06 layout is ready for a Windows read-only resource probe. Stop before
MPSS startup if Windows reports any part of MPSS, MPSS DTB, IPA firmware, IPA
GSI, MPSS DSM, or the observed RMTFS window as ordinary allocatable RAM.

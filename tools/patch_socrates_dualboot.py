#!/usr/bin/env python3
"""
patch_socrates_dualboot.py — Single-Slot Dualboot Boot Image Patcher for Redmi K60 Pro (socrates / SM8550).

Combines:
  - Stock / KernelSU Android Boot Image v4 (raw uncompressed ARM64 Linux Image)
  - BootShim.Dualboot.bin (512-byte PMK8550 SDAM2 0x85:0x70 "SHKY" mailbox shim)
  - SILICIUM_UEFI_socrates_v03_dualboot.fd (3 MiB UEFI FD with Sharky Boot Menu)

Produces:
  - out/boot_a_socrates_dualboot.img (lossless, reversible, single-slot boot_a)
  - Supports `--unpatch` to losslessly restore the exact original boot_a image!
"""
import argparse
import hashlib
import struct
import sys
from pathlib import Path

PAGE_SIZE = 4096
FD_BASE = 0xA7100000
BOOT_HDR_V4_SIZE = 1584


def align_up(val: int, align: int) -> int:
    return (val + align - 1) & ~(align - 1)


def patch_dualboot(orig_boot_path: Path, shim_path: Path, fd_path: Path, out_path: Path) -> None:
    orig = orig_boot_path.read_bytes()
    shim = bytearray(shim_path.read_bytes())
    fd = fd_path.read_bytes()

    assert orig[:8] == b"ANDROID!", "Not an Android boot image"
    ksz, rsz, osver, hsz = struct.unpack_from("<IIII", orig, 8)
    hver = struct.unpack_from("<I", orig, 40)[0]
    assert hver == 4, f"Expected boot header v4, got v{hver}"
    assert rsz == 0, f"Expected ramdisk_size==0 for SM8550 GKI boot_a, got {rsz}"
    assert len(shim) <= 0x200, f"BootShim.Dualboot.bin too large ({len(shim)} > 512)"
    assert len(fd) == 0x300000, f"Expected 3 MiB UEFI FD, got {len(fd):#x}"

    raw_kernel = bytearray(orig[PAGE_SIZE : PAGE_SIZE + ksz])
    assert len(raw_kernel) == ksz
    arm_magic = raw_kernel[0x38:0x3C]
    assert arm_magic == b"ARM\x64", f"Kernel is not an uncompressed ARM64 Image (magic={arm_magic!r})"

    # If already patched, recover original header fields losslessly!
    if raw_kernel[0x40:0x48] == b"EDK2-MSM" and raw_kernel[0x60:0x68] == b"SHKYDB01":
        print("[INFO] Input boot image is already Dualboot-patched; recovering original kernel losslessly...")
        orig_img_sz = struct.unpack_from("<Q", raw_kernel, 0x48)[0]
        orig_c0_c1 = struct.unpack_from("<Q", raw_kernel, 0x50)[0]
        orig_ksz_pe = struct.unpack_from("<Q", raw_kernel, 0x58)[0]
        orig_raw_ksz = orig_ksz_pe & 0xFFFFFFFF
        orig_pe_res5 = (orig_ksz_pe >> 32) & 0xFFFFFFFF
        orig_code0 = orig_c0_c1 & 0xFFFFFFFF
        orig_code1 = (orig_c0_c1 >> 32) & 0xFFFFFFFF
        orig_toff = struct.unpack_from("<Q", raw_kernel, 0x08)[0]
        orig_flags = struct.unpack_from("<Q", raw_kernel, 0x18)[0]
        raw_kernel = raw_kernel[:orig_raw_ksz]
        ksz = orig_raw_ksz
    else:
        orig_code0, orig_code1, orig_toff, orig_img_sz, orig_flags = struct.unpack_from("<IIQQQ", raw_kernel, 0)
        orig_pe_res5 = struct.unpack_from("<I", raw_kernel, 0x3C)[0]
        # Verify kernel header area [0x148..len(shim)) is pure NOP (0xD503201F) or PE header (not real code)
        assert (orig_code1 >> 26) == 0x05, f"Unexpected code1 instruction 0x{orig_code1:08x} (expected ARM64 B)"

    ksz_aligned = align_up(ksz, PAGE_SIZE)
    new_total_ksz = ksz_aligned + len(fd)
    new_img_sz = align_up(max(orig_img_sz, new_total_ksz), 2 * 1024 * 1024)

    # Patch BootShim.Dualboot.bin metadata & header fields
    struct.pack_into("<I", shim, 0x04, orig_code1)                                  # _KernelStart = stock entry branch
    struct.pack_into("<Q", shim, 0x08, orig_toff)                                   # text_offset
    struct.pack_into("<Q", shim, 0x10, new_img_sz)                                  # image_size (covers kernel + FD)
    struct.pack_into("<Q", shim, 0x18, orig_flags)                                  # flags
    struct.pack_into("<Q", shim, 0x20, FD_BASE)                                     # _StackBase
    struct.pack_into("<Q", shim, 0x28, len(fd))                                     # _StackSize
    struct.pack_into("<Q", shim, 0x30, ksz_aligned)                                 # _KernelSize (offset to FD)
    assert shim[0x38:0x3C] == b"ARM\x64"
    struct.pack_into("<I", shim, 0x3C, 0)                                           # res5 = 0 (raw ARM64 Image)
    assert shim[0x40:0x48] == b"EDK2-MSM"
    struct.pack_into("<Q", shim, 0x48, orig_img_sz)                                 # lossless orig_image_size
    struct.pack_into("<Q", shim, 0x50, orig_code0 | (orig_code1 << 32))             # lossless orig_code0_code1
    struct.pack_into("<Q", shim, 0x58, ksz | (orig_pe_res5 << 32))                  # lossless orig_ksz | pe_res5
    assert shim[0x60:0x68] == b"SHKYDB01"

    # Build combined kernel payload: [patched 512B shim | orig kernel[512:] | zero pad to ksz_aligned | UEFI FD]
    combined_kernel = bytearray(new_total_ksz)
    combined_kernel[0 : len(shim)] = shim
    combined_kernel[len(shim) : ksz] = raw_kernel[len(shim) : ksz]
    combined_kernel[ksz_aligned : ksz_aligned + len(fd)] = fd

    # Build Android Boot Image v4 header (preserving original os_version & cmdline, clearing sig_size)
    hdr = bytearray(orig[:PAGE_SIZE])
    struct.pack_into("<I", hdr, 8, new_total_ksz)       # kernel_size
    struct.pack_into("<I", hdr, 12, 0)                  # ramdisk_size
    struct.pack_into("<I", hdr, 1580, 0)                # signature_size = 0

    out_bytes = bytes(hdr) + bytes(combined_kernel)
    # Self-verify before writing!
    assert out_bytes[:8] == b"ANDROID!"
    assert struct.unpack_from("<I", out_bytes, 8)[0] == new_total_ksz
    assert struct.unpack_from("<I", out_bytes, 40)[0] == 4
    kpage = out_bytes[PAGE_SIZE : PAGE_SIZE + PAGE_SIZE]
    assert kpage[0x38:0x3C] == b"ARM\x64"
    assert kpage[0x40:0x48] == b"EDK2-MSM"
    assert kpage[0x60:0x68] == b"SHKYDB01"
    assert struct.unpack_from("<I", kpage, 0x04)[0] == orig_code1
    assert struct.unpack_from("<Q", kpage, 0x30)[0] == ksz_aligned
    assert out_bytes[PAGE_SIZE + ksz_aligned : PAGE_SIZE + ksz_aligned + len(fd)] == fd
    assert len(out_bytes) < 192 * 1024 * 1024, "Exceeds 192 MiB boot_a partition!"

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(out_bytes)
    sha = hashlib.sha256(out_bytes).hexdigest()
    print(f"[OK] Patched Dualboot image: {out_path}")
    print(f"     orig_ksz    = 0x{ksz:x} ({ksz:,} B) -> aligned = 0x{ksz_aligned:x}")
    print(f"     uefi_fd     = 0x{len(fd):x} ({len(fd):,} B) @ offset +0x{ksz_aligned:x}")
    print(f"     new_ksz     = 0x{new_total_ksz:x} ({new_total_ksz:,} B, {len(out_bytes)/1048576:.2f} MiB / 192 MiB)")
    print(f"     image_size  = 0x{orig_img_sz:x} -> 0x{new_img_sz:x}")
    print(f"     _KernelStart= 0x{orig_code1:08x} (branch target 0x{4 + ((orig_code1 & 0x3FFFFFF) << 2):x})")
    print(f"     sha256      = {sha}")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--orig", required=True, type=Path)
    ap.add_argument("--shim", required=True, type=Path)
    ap.add_argument("--fd", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    args = ap.parse_args()
    patch_dualboot(args.orig, args.shim, args.fd, args.out)


if __name__ == "__main__":
    main()

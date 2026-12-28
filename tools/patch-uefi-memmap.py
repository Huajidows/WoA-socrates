#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Patch the static DRAM banks in a Socrates v0.7 UEFI boot image or 3 MiB FD.

Background:
  In the v0.7 sheng-based UEFI used by Redmi K60 Pro (socrates), SEC does not
  receive a populated /memory FDT node, so the static gMemoryDescriptor[] table
  in the 3 MiB FD controls visible RAM:
    - safe8g (universal default): bank1 low = 0x38700000 (903 MiB), high = 0x140000000 (5 GiB)
    - 12g experimental (requires latest final EOL HyperOS stock firmware!):
      bank1 low = 0x39d00000 (925 MiB), high = 0x240000000 (9 GiB) -> 12.0 GB reported (~10.51 GiB usable)

WARNING:
  NEVER boot a 12G or 16G static image on an 8 GB phone (will hang/crash).
  The 12G experimental layout targets the latest final official HyperOS firmware
  for socrates. If an older firmware hits a reserved hole near 0x8B8700000, keep
  --low-mib 903 (0x38700000) or fall back to safe8g.

Usage:
  python tools/patch-uefi-memmap.py IN OUT [--low-mib 925] [--high-mib 9216]
"""
from __future__ import annotations

import argparse
import gzip
import hashlib
import struct
import zlib

SHIM_LEN = 0xC0
FD_SIZE = 0x300000


def find_entry(fd: bytes | bytearray, name: str, addr: int) -> int:
    pat = name.encode()
    i = 0
    while True:
        i = fd.find(pat, i)
        if i < 0:
            raise SystemExit(f"entry not found: {name} @ {addr:#x}")
        if struct.unpack_from("<Q", fd, i + 32)[0] == addr:
            return i
        i += 1


def get_entry(fd: bytes | bytearray, name: str, addr: int) -> tuple[int, int, int]:
    i = find_entry(fd, name, addr)
    a, ln = struct.unpack_from("<QQ", fd, i + 32)
    return i, a, ln


def patch_fd(fd: bytearray, low_len: int, high_len: int) -> None:
    _, low_addr, old_low = get_entry(fd, "DRAM bank 1 low", 0x880000000)
    _, high_addr, old_high = get_entry(fd, "DRAM bank 1 high", 0x8C0000000)
    print(f"before: low {low_addr:#x} + {old_low:#x}, high {high_addr:#x} + {old_high:#x}")
    struct.pack_into("<Q", fd, find_entry(fd, "DRAM bank 1 low", 0x880000000) + 40, low_len)
    struct.pack_into("<Q", fd, find_entry(fd, "DRAM bank 1 high", 0x8C0000000) + 40, high_len)
    print(f"after : low {low_addr:#x} + {low_len:#x}, high {high_addr:#x} + {high_len:#x}")


def patch_raw_fd(src_bytes: bytes, low_len: int, high_len: int) -> bytes:
    if len(src_bytes) != FD_SIZE:
        raise SystemExit(f"expected 3 MiB FD, got {len(src_bytes):#x}")
    fd = bytearray(src_bytes)
    patch_fd(fd, low_len, high_len)
    out = bytes(fd)
    assert len(out) == FD_SIZE
    return out


def patch_boot_image(img: bytes, low_len: int, high_len: int) -> bytes:
    if img[:8] != b"ANDROID!":
        raise SystemExit("not an Android boot image or 3 MiB FD")
    hdr = bytearray(img[:4096])
    ksize = struct.unpack_from("<I", hdr, 8)[0]
    dec = zlib.decompressobj(31)
    raw = dec.decompress(img[4096 : 4096 + ksize])
    if not dec.eof:
        raise SystemExit("gzip truncated")
    old_dtb = dec.unused_data
    if len(raw) != SHIM_LEN + FD_SIZE:
        raise SystemExit(f"unexpected payload size {len(raw)}")
    if b"ARM\x64" not in raw[56:60]:
        raise SystemExit("BootShim header not found")
    fd = bytearray(raw[SHIM_LEN:])
    patch_fd(fd, low_len, high_len)
    new_gz = gzip.compress(raw[:SHIM_LEN] + bytes(fd), mtime=0)
    payload = new_gz + old_dtb
    struct.pack_into("<I", hdr, 8, len(payload))
    out = bytes(hdr) + payload
    out += bytes(-len(out) % 4096)

    # Self-check
    k2 = struct.unpack_from("<I", out, 8)[0]
    dec2 = zlib.decompressobj(31)
    raw2 = dec2.decompress(out[4096 : 4096 + k2])
    fd2 = raw2[SHIM_LEN:]
    assert len(fd2) == FD_SIZE and raw2[:SHIM_LEN] == raw[:SHIM_LEN]
    assert dec2.unused_data == old_dtb
    for nm, addr, want in (
        ("DRAM bank 1 low", 0x880000000, low_len),
        ("DRAM bank 1 high", 0x8C0000000, high_len),
    ):
        _, _, got = get_entry(fd2, nm, addr)
        assert got == want, (nm, hex(got))
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description="Patch Socrates UEFI static DRAM bank lengths.")
    ap.add_argument("src", help="Input safe8g boot image or 3 MiB FD")
    ap.add_argument("dst", help="Output patched boot image or 3 MiB FD")
    ap.add_argument("--low-mib", type=int, default=925, help="DRAM bank 1 low MiB (default: 925; conservative: 903)")
    ap.add_argument("--high-mib", type=int, default=9216, help="DRAM bank 1 high MiB (default: 9216 for 12G)")
    a = ap.parse_args()
    src = open(a.src, "rb").read()
    low_len = a.low_mib * 1024 * 1024
    high_len = a.high_mib * 1024 * 1024
    if src[:8] == b"ANDROID!":
        out = patch_boot_image(src, low_len, high_len)
        kind = "boot image"
    else:
        out = patch_raw_fd(src, low_len, high_len)
        kind = "FD"
    open(a.dst, "wb").write(out)
    print(f"{kind}: {a.dst}: {len(out)} B sha256 {hashlib.sha256(out).hexdigest()}")
    if kind == "FD":
        for nm, addr, want in (
            ("DRAM bank 1 low", 0x880000000, low_len),
            ("DRAM bank 1 high", 0x8C0000000, high_len),
        ):
            _, _, got = get_entry(out, nm, addr)
            assert got == want, (nm, hex(got))
        print("self-check OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

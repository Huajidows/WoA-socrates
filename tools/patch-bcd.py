#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Rewrite BCD device elements from PC VHDX GUIDs to the target phone's GPT GUIDs.

Reads a BCD registry hive (beginning with 'regf') and patches the 88-byte device
elements (sub-element type=6, length=0x48):
  - MBR-style device element (style=1, e.g. {bootmgr} pointing to esp.vhd) -> phone winesp
  - Non-zero GPT-style device elements (e.g. {default}/resume pointing to win11.vhdx) -> phone win11
Both receive the phone's GPT disk GUID. All other bytes (including testsigning,
nointegritychecks, hive size, and unrelated entries) remain untouched.

Usage (recommended — reads GUIDs directly from your phone's GPT header):
    cmd /c "adb exec-out \"su -c 'dd if=/dev/block/sda bs=4096 count=8 2>/dev/null'\" > phone-gpt-head.bin"
    python tools\\patch-bcd.py BCD BCD-patched --gpt-head phone-gpt-head.bin

Or specify all three GUIDs explicitly (inspect with tools\\read-phone-gpt-guids.py):
    python tools\\patch-bcd.py BCD BCD-patched \\
        --disk <PHONE_DISK_GUID> --esp <WINESP_PART_GUID> --win <WIN11_PART_GUID>
"""
from __future__ import annotations

import argparse
import struct
import sys
import uuid


def make_gpt_device_blob(part: uuid.UUID, disk: uuid.UUID) -> bytes:
    b = bytearray(88)
    b[16:20] = (6).to_bytes(4, "little")      # Partition device
    b[24:28] = (0x48).to_bytes(4, "little")   # Inner size 72 bytes
    b[32:48] = part.bytes_le                  # Partition GUID
    # b[52:56] = 0 -> GPT style
    b[56:72] = disk.bytes_le                  # Disk GUID
    return bytes(b)


def guids_from_gpt_head(path: str, esp_name: str = "winesp", win_name: str = "win11") -> tuple[uuid.UUID, uuid.UUID, uuid.UUID]:
    SECTOR = 4096
    d = open(path, "rb").read()
    if len(d) < 3 * SECTOR:
        raise SystemExit(f"[ERROR] {path} is too small ({len(d)} B); expected >= {8 * SECTOR} B (8 x 4K sectors).")
    hdr = d[SECTOR : SECTOR + 92]
    if hdr[:8] != b"EFI PART":
        raise SystemExit(f"[ERROR] No GPT header ('EFI PART') at LBA 1 in {path}.")
    disk = uuid.UUID(bytes_le=hdr[56:72])
    count = struct.unpack_from("<I", hdr, 80)[0]
    esize = max(128, struct.unpack_from("<I", hdr, 84)[0])
    found: dict[str, uuid.UUID] = {}
    for i in range(count):
        e = d[2 * SECTOR + i * esize : 2 * SECTOR + (i + 1) * esize]
        if len(e) < 128:
            break
        typ = uuid.UUID(bytes_le=e[0:16])
        if typ.int == 0:
            continue
        name = e[56:128].decode("utf-16-le", "replace").split("\x00")[0]
        found[name] = uuid.UUID(bytes_le=e[16:32])
    for need in (esp_name, win_name):
        if need not in found:
            raise SystemExit(
                f"[ERROR] Partition named {need!r} not found in {path}. "
                f"Found partitions: {', '.join(sorted(found))}"
            )
    return disk, found[esp_name], found[win_name]


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Patch Windows BCD hive device GUIDs to match the target phone's GPT.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    ap.add_argument("src", help="Input BCD hive path")
    ap.add_argument("dst", help="Output patched BCD hive path")
    ap.add_argument("--gpt-head", help="Raw dump of first 8 x 4096-byte sectors of /dev/block/sda")
    ap.add_argument("--esp-name", default="winesp", help="ESP partition name in GPT (default: winesp)")
    ap.add_argument("--win-name", default="win11", help="Windows partition name in GPT (default: win11)")
    ap.add_argument("--disk", default=None, help="Explicit phone GPT disk GUID")
    ap.add_argument("--esp", default=None, help="Explicit winesp partition GUID")
    ap.add_argument("--win", default=None, help="Explicit win11 partition GUID")
    a = ap.parse_args()

    if a.gpt_head:
        disk, esp, win = guids_from_gpt_head(a.gpt_head, a.esp_name, a.win_name)
    elif a.disk and a.esp and a.win:
        disk = uuid.UUID(a.disk)
        esp = uuid.UUID(a.esp)
        win = uuid.UUID(a.win)
    else:
        ap.error("You MUST provide either --gpt-head <phone-gpt-head.bin> OR all three of --disk, --esp, and --win.")

    print(f"[INFO] Target GPT: disk={disk}  esp={esp}  win={win}")
    d = bytearray(open(a.src, "rb").read())
    if d[:4] != b"regf":
        raise SystemExit(f"[ERROR] {a.src} is not a valid Windows registry/BCD hive (missing 'regf' header).")

    # Device elements: 16 zero bytes + type=6 (u32) + 4 zero bytes + len=0x48 (u32) + 4 zero bytes
    sig = b"\0" * 16 + (6).to_bytes(4, "little") + b"\0" * 4 + (0x48).to_bytes(4, "little") + b"\0" * 4
    n_esp = 0
    n_win = 0
    pos = 0
    while True:
        i = d.find(sig, pos)
        if i < 0 or i + 88 > len(d):
            break
        pos = i + 1
        part = uuid.UUID(bytes_le=bytes(d[i + 32 : i + 48]))
        style = int.from_bytes(d[i + 52 : i + 56], "little")
        if style == 1:
            d[i : i + 88] = make_gpt_device_blob(esp, disk)
            n_esp += 1
            print(f"  {i:#06x}: MBR device -> ESP ({esp})")
            continue
        if part == uuid.UUID(int=0):
            continue
        d[i : i + 88] = make_gpt_device_blob(win, disk)
        n_win += 1
        print(f"  {i:#06x}: GPT device ({part}) -> win11 ({win})")

    total = n_esp + n_win
    if total == 0:
        raise SystemExit("[ERROR] Found 0 patchable device elements in BCD! Refusing to write.")

    open(a.dst, "wb").write(bytes(d))
    print(f"[OK] Patched {total} device elements ({n_esp} ESP, {n_win} Windows) -> {a.dst} ({len(d)} B)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

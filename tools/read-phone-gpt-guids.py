#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Print the disk GUID and partition GUIDs from the head of a phone's GPT.

The first 8 x 4096-byte sectors contain the protective MBR, the primary GPT
header (LBA 1) and the 128-entry partition array (LBA 2..5). Dump them with
byte-safe adb exec-out in cmd (never PowerShell '>' or `adb shell ... >`):

    cmd /c "adb exec-out \"su -c 'dd if=/dev/block/sda bs=4096 count=8 2>/dev/null'\" > phone-gpt-head.bin"
    python tools\\read-phone-gpt-guids.py phone-gpt-head.bin
"""
from __future__ import annotations

import argparse
import struct
import sys
import uuid

SECTOR = 4096


def main() -> int:
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    ap.add_argument("head", help="raw dump of the first 8 x 4096-byte sectors")
    a = ap.parse_args()
    d = open(a.head, "rb").read()
    if len(d) < 8 * SECTOR:
        print(
            f"warning: file is only {len(d)} bytes; need at least {8 * SECTOR} "
            f"(8 x 4096-byte sectors)",
            file=sys.stderr,
        )
    hdr = d[SECTOR : SECTOR + 92]
    if hdr[:8] != b"EFI PART":
        print("error: no GPT header at LBA 1 (offset 4096)", file=sys.stderr)
        return 1
    disk = uuid.UUID(bytes_le=hdr[56:72])
    count = struct.unpack_from("<I", hdr, 80)[0]
    esize = max(128, struct.unpack_from("<I", hdr, 84)[0])
    entries_off = 2 * SECTOR
    print(f"disk GUID: {disk}")
    for i in range(count):
        e = d[entries_off + i * esize : entries_off + (i + 1) * esize]
        if len(e) < 128:
            break
        typ = uuid.UUID(bytes_le=e[0:16])
        if typ.int == 0:
            continue
        pguid = uuid.UUID(bytes_le=e[16:32])
        first_lba = struct.unpack_from("<Q", e, 32)[0]
        last_lba = struct.unpack_from("<Q", e, 40)[0]
        name = e[56:128].decode("utf-16-le", "replace").split("\x00")[0]
        print(f"{i+1:3d} {name:<16s} {first_lba:>12d}..{last_lba:<12d} type={typ} guid={pguid}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

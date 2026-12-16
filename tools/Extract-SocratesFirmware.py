#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""
Extract-SocratesFirmware.py - Extract proprietary Qualcomm DSP/Modem/IPA firmware
directly from the user's own Redmi K60 Pro (socrates) while booted in Android.

This repository does NOT redistribute proprietary Qualcomm firmware blobs.
Run this script with USB debugging + root (su) enabled on your own Redmi K60 Pro,
then copy the generated `socrates_modem/` and `socrates_adsp/` directories to:
    C:\Windows\System32\drivers\
on your Windows 11 ARM64 installation.
"""

from __future__ import annotations

import argparse
import pathlib
import subprocess
import sys


def adb(serial: str | None, *args: str) -> bytes:
    cmd = ["adb"]
    if serial:
        cmd += ["-s", serial]
    cmd += list(args)
    return subprocess.check_output(cmd)


def verify_device(serial: str | None) -> None:
    dev = adb(serial, "shell", "getprop", "ro.product.device").decode("utf-8", "replace").strip()
    if dev != "socrates":
        raise SystemExit(f"[ERROR] Connected device is '{dev}', expected 'socrates' (Redmi K60 Pro).")
    print(f"[OK] Verified target device: {dev}")


def pull_glob(serial: str | None, remote_dir: str, pattern: str, local_dir: pathlib.Path) -> int:
    local_dir.mkdir(parents=True, exist_ok=True)
    cmd = f"su -c 'ls {remote_dir}/{pattern} 2>/dev/null'"
    try:
        out = adb(serial, "shell", cmd).decode("utf-8", "replace")
    except subprocess.CalledProcessError:
        return 0
    files = [line.strip() for line in out.splitlines() if line.strip()]
    count = 0
    for fpath in files:
        name = pathlib.PurePosixPath(fpath).name
        data = adb(serial, "exec-out", f"su -c 'cat {fpath}'")
        if data:
            (local_dir / name).write_bytes(data)
            count += 1
    return count


def main() -> int:
    ap = argparse.ArgumentParser(description="Extract Qualcomm firmware from your own Redmi K60 Pro (socrates).")
    ap.add_argument("--serial", default=None, help="Optional ADB device serial.")
    ap.add_argument("--out", default="socrates_fw_extracted", help="Output directory.")
    args = ap.parse_args()

    verify_device(args.serial)
    out = pathlib.Path(args.out)
    modem_dir = out / "socrates_modem"
    adsp_dir = out / "socrates_adsp"

    print("[1/3] Extracting MPSS + IPA firmware -> socrates_modem/ ...")
    n_modem = 0
    for pat in ("modem.*", "modem_pr*", "mba.*", "qdsp6m.*", "ipa_fws.*"):
        n_modem += pull_glob(args.serial, "/vendor/firmware_mnt/image", pat, modem_dir)
    n_ipa = pull_glob(args.serial, "/vendor/firmware", "ipa_fws.*", modem_dir)
    print(f"      Extracted {n_modem + n_ipa} files into {modem_dir}")

    print("[2/3] Extracting ADSP / CDSP firmware -> socrates_adsp/ ...")
    n_adsp = 0
    for pat in ("adsp.*", "adspr.*", "adsps.*", "adspua.*", "battmgr.*"):
        n_adsp += pull_glob(args.serial, "/vendor/firmware_mnt/image", pat, adsp_dir)
    print(f"      Extracted {n_adsp} files into {adsp_dir}")

    print("[3/3] Extracting GPU ZAP firmware -> socrates_adsp/ ...")
    n_zap = pull_glob(args.serial, "/vendor/firmware_mnt/image", "a740_zap.*", adsp_dir)
    print(f"      Extracted {n_zap} files into {adsp_dir}")

    print("\n[DONE] Copy the generated folders to Windows 11:")
    print(f"       {modem_dir} -> C:\\Windows\\System32\\drivers\\socrates_modem\\")
    print(f"       {adsp_dir}  -> C:\\Windows\\System32\\drivers\\socrates_adsp\\")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

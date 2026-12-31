#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""
Extract-SocratesFirmware.py - Extract proprietary Qualcomm firmware, the modem
read-only tree, the RAM-only NV snapshot, sensor/persist files, and GPU/BT/VPU
firmware directly from the user's own Redmi K60 Pro (socrates) while booted in
Android.

This repository does NOT redistribute proprietary Qualcomm firmware blobs.
Run with USB debugging + root (su) enabled on your own Redmi K60 Pro, then run
Install-SocratesDrivers.ps1 (it copies ``socrates_fw_extracted`` automatically)
or copy the generated folders to ``C:\\Windows\\System32\\drivers\\`` yourself:

    socrates_modem/    -> ...\\drivers\\socrates_modem\\
    socrates_adsp/     -> ...\\drivers\\socrates_adsp\\
    socrates_persist/  -> ...\\drivers\\socrates_persist\\
    adreno740/         -> ...\\drivers\\adreno740\\
    qca/               -> ...\\drivers\\qca\\
    WinShengFw/        -> ...\\drivers\\WinShengFw\\
    gfsocrates.elf     -> ...\\drivers\\gfsocrates.elf
    goodix_persist/    -> ...\\drivers\\goodix_persist\\

v1.3.0 additions:
  * extracts Goodix FOD fingerprint TA (gfsocrates.mdt + .b* reassembled into
    gfsocrates.elf) and /mnt/vendor/persist/goodix/ calibration files into
    goodix_persist/ (required by GoodixFod Windows Hello driver).

v1.2.0 improvements over v1.1.0:
  * extracts adsp_dtb.* and modem_dtb.* (missed by adsp.* / modem.* globs);
  * extracts the full /vendor/firmware_mnt/image/modem_pr tree into
    socrates_modem/readonly/firmware/image/modem_pr/ (matching TFTP path);
  * extracts the 4 NV banks byte-safely via ``adb exec-out`` to
    socrates_modem/nv_ro/{modemst1,modemst2,fsg,fsc}.img with size & SHA-256 check;
  * extracts /mnt/vendor/persist/sensors and /vendor/etc/sensors to
    socrates_persist/sensors/ (required by FastRPC sensorspd / ALS / Accel);
  * extracts GPU (gmu_gen70200.bin, a740_sqe.fw, a740_zap.mbn with split
    a740_zap.mdt+b* ELF reassembly fallback), Bluetooth (hmtbtfw20.tlv,
    hmtnv20.bin), and Iris VPU (vpu30_4v.mbn / vpu30_4v_16mb.mbn) directly
    from your own phone so zero proprietary binaries are redistributed.
"""

from __future__ import annotations

import argparse
import hashlib
import pathlib
import struct
import subprocess

NV_BANKS = (
    ("modemst1", 8 * 1024 * 1024),
    ("modemst2", 8 * 1024 * 1024),
    ("fsg", 8 * 1024 * 1024),
    ("fsc", 1 * 1024 * 1024),
)

SEARCH_DIRS_GPU = ("/vendor/firmware", "/vendor/firmware_mnt/image", "/firmware/image")
SEARCH_DIRS_BT = (
    "/vendor/bt_firmware/image",
    "/vendor/firmware_mnt/image",
    "/vendor/firmware/qca",
    "/vendor/firmware",
    "/bt_firmware/image",
)
SEARCH_DIRS_VPU = ("/vendor/firmware", "/vendor/firmware_mnt/image", "/firmware/image")
SEARCH_DIRS_FOD = (
    "/vendor/firmware_mnt/image",
    "/odm/firmware",
    "/vendor/firmware",
    "/firmware/image",
)


def adb(serial: str | None, *args: str) -> bytes:
    cmd = ["adb"]
    if serial:
        cmd += ["-s", serial]
    cmd += list(args)
    return subprocess.check_output(cmd)


def adb_shell(serial: str | None, cmd: str) -> str:
    return adb(serial, "shell", cmd).decode("utf-8", "replace")


def verify_device(serial: str | None) -> None:
    dev = adb_shell(serial, "getprop ro.product.device").strip()
    if dev != "socrates":
        raise SystemExit(
            f"[ERROR] Connected device is '{dev}', expected 'socrates' (Redmi K60 Pro)."
        )
    print(f"[OK] Verified target device: {dev}")


def remote_file_exists(serial: str | None, path: str) -> bool:
    out = adb_shell(serial, f"su -c 'test -f {path} && echo YES || echo NO'").strip()
    return out.endswith("YES")


def pull_file_bytes(serial: str | None, remote_path: str) -> bytes:
    return adb(serial, "exec-out", f"su -c 'cat {remote_path}'")


def pull_first_match(
    serial: str | None,
    candidates: list[str],
    dst_path: pathlib.Path,
) -> str | None:
    for rpath in candidates:
        if remote_file_exists(serial, rpath):
            data = pull_file_bytes(serial, rpath)
            if data:
                dst_path.parent.mkdir(parents=True, exist_ok=True)
                dst_path.write_bytes(data)
                return rpath
    return None


def pull_glob(
    serial: str | None, remote_dir: str, pattern: str, local_dir: pathlib.Path
) -> int:
    local_dir.mkdir(parents=True, exist_ok=True)
    try:
        out = adb_shell(serial, f"su -c 'ls {remote_dir}/{pattern} 2>/dev/null'")
    except subprocess.CalledProcessError:
        return 0
    files = [line.strip() for line in out.splitlines() if line.strip()]
    count = 0
    for fpath in files:
        name = pathlib.PurePosixPath(fpath).name
        data = pull_file_bytes(serial, fpath)
        if data:
            (local_dir / name).write_bytes(data)
            count += 1
    return count


def remote_find(serial: str | None, remote_dir: str) -> list[str]:
    try:
        out = adb_shell(serial, f"su -c 'find {remote_dir} -type f 2>/dev/null'")
    except subprocess.CalledProcessError:
        return []
    return [line.strip() for line in out.splitlines() if line.strip()]


def pull_tree(serial: str | None, remote_dir: str, local_dir: pathlib.Path) -> int:
    """Recursively copy one Android directory using byte-safe adb exec-out."""
    files = remote_find(serial, remote_dir)
    if not files:
        print(f"      [WARN] no files under {remote_dir}")
        return 0
    root = remote_dir.rstrip("/") + "/"
    local_dir.mkdir(parents=True, exist_ok=True)
    count = 0
    for fpath in files:
        rel = (
            fpath[len(root) :]
            if fpath.startswith(root)
            else pathlib.PurePosixPath(fpath).name
        )
        dst = local_dir / pathlib.PurePosixPath(rel)
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(pull_file_bytes(serial, fpath))
        count += 1
    print(f"      {count} files <- {remote_dir}")
    return count


def reassemble_split_elf(mdt: bytes, segments: dict[int, bytes]) -> bytes | None:
    """Reassemble a Qualcomm split ELF (.mdt + .b00/.b01/...) into a flat .mbn."""
    if len(mdt) < 52 or mdt[:4] != b"\x7fELF":
        return None
    ei_class = mdt[4]
    if ei_class == 1:  # ELF32
        e_phoff = struct.unpack_from("<I", mdt, 28)[0]
        e_phentsize, e_phnum = struct.unpack_from("<HH", mdt, 42)
        if e_phentsize < 32 or e_phnum == 0 or e_phnum > 32:
            return None
        phdrs = []
        max_end = len(mdt)
        for i in range(e_phnum):
            off = e_phoff + i * e_phentsize
            p_type, p_offset, _, _, p_filesz = struct.unpack_from("<IIIII", mdt, off)
            phdrs.append((i, p_offset, p_filesz))
            if p_filesz > 0:
                max_end = max(max_end, p_offset + p_filesz)
    elif ei_class == 2:  # ELF64
        if len(mdt) < 64:
            return None
        e_phoff = struct.unpack_from("<Q", mdt, 32)[0]
        e_phentsize, e_phnum = struct.unpack_from("<HH", mdt, 54)
        if e_phentsize < 56 or e_phnum == 0 or e_phnum > 32:
            return None
        phdrs = []
        max_end = len(mdt)
        for i in range(e_phnum):
            off = e_phoff + i * e_phentsize
            p_offset = struct.unpack_from("<Q", mdt, off + 8)[0]
            p_filesz = struct.unpack_from("<Q", mdt, off + 32)[0]
            phdrs.append((i, p_offset, p_filesz))
            if p_filesz > 0:
                max_end = max(max_end, p_offset + p_filesz)
    else:
        return None

    out = bytearray(max_end)
    for idx, p_offset, p_filesz in phdrs:
        if p_filesz == 0:
            continue
        seg = segments.get(idx)
        if seg is None and idx == 0 and p_offset == 0:
            seg = mdt[:p_filesz]
        if seg is not None:
            copy_len = min(len(seg), p_filesz)
            out[p_offset : p_offset + copy_len] = seg[:copy_len]
    return bytes(out)


def _elf_phnum(mdt: bytes) -> int:
    if len(mdt) >= 52 and mdt[:4] == b"\x7fELF":
        if mdt[4] == 1:
            return struct.unpack_from("<H", mdt, 44)[0]
        if mdt[4] == 2 and len(mdt) >= 64:
            return struct.unpack_from("<H", mdt, 56)[0]
    return 16


def pull_split_elf(
    serial: str | None,
    stem: str,
    direct_names: tuple[str, ...],
    search_dirs: tuple[str, ...],
    dst_path: pathlib.Path,
) -> str | None:
    """Extract a flat ELF/MBN directly or reassemble from <stem>.mdt + .bNN."""
    direct = pull_first_match(
        serial, [f"{d}/{n}" for n in direct_names for d in search_dirs], dst_path
    )
    if direct:
        return direct
    for d in search_dirs:
        mdt_path = f"{d}/{stem}.mdt"
        if remote_file_exists(serial, mdt_path):
            mdt = pull_file_bytes(serial, mdt_path)
            n_ph = max(1, min(_elf_phnum(mdt), 32))
            segs: dict[int, bytes] = {}
            for idx in range(n_ph):
                bpath = f"{d}/{stem}.b{idx:02d}"
                if remote_file_exists(serial, bpath):
                    segs[idx] = pull_file_bytes(serial, bpath)
            flat = reassemble_split_elf(mdt, segs)
            if flat:
                dst_path.parent.mkdir(parents=True, exist_ok=True)
                dst_path.write_bytes(flat)
                return f"{mdt_path} + .b* (reassembled {len(flat)} B)"
    return None


def pull_zap_mbn(serial: str | None, dst_path: pathlib.Path) -> str | None:
    """Extract a740_zap.mbn directly or reassemble from a740_zap.mdt + .b*."""
    return pull_split_elf(serial, "a740_zap", ("a740_zap.mbn",), SEARCH_DIRS_GPU, dst_path)


def pull_goodix_ta(serial: str | None, dst_path: pathlib.Path) -> str | None:
    """Extract gfsocrates.elf directly or reassemble from gfsocrates.mdt + .b*."""
    return pull_split_elf(
        serial, "gfsocrates", ("gfsocrates.elf", "gfsocrates.mbn"), SEARCH_DIRS_FOD, dst_path
    )


def pull_nv(serial: str | None, local_dir: pathlib.Path) -> int:
    local_dir.mkdir(parents=True, exist_ok=True)
    ok = 0
    for name, want in NV_BANKS:
        try:
            data = pull_file_bytes(serial, f"/dev/block/by-name/{name}")
        except subprocess.CalledProcessError:
            print(f"      [WARN] could not read /dev/block/by-name/{name} (root required?)")
            continue
        dst = local_dir / f"{name}.img"
        dst.write_bytes(data)
        sha = hashlib.sha256(data).hexdigest()
        state = "OK" if len(data) == want else f"SIZE MISMATCH (expected {want})"
        print(f"      {name}.img  {len(data)} B  sha256 {sha}  [{state}]")
        if len(data) == want:
            ok += 1
    return ok


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Extract Qualcomm firmware from your own Redmi K60 Pro (socrates)."
    )
    ap.add_argument("--serial", default=None, help="Optional ADB device serial.")
    ap.add_argument("--out", default="socrates_fw_extracted", help="Output directory.")
    ap.add_argument("--skip-nv", action="store_true", help="Skip modemst1/2/fsg/fsc NV snapshot.")
    ap.add_argument("--skip-sensors", action="store_true", help="Skip persist/sensor registry files.")
    ap.add_argument("--skip-modem-pr", action="store_true", help="Skip modem_pr read-only tree.")
    ap.add_argument("--skip-gpu-bt-vpu", action="store_true", help="Skip Adreno740/QCA BT/Iris VPU blobs.")
    ap.add_argument("--skip-fod", action="store_true", help="Skip Goodix FOD TA and calibration files.")
    args = ap.parse_args()

    verify_device(args.serial)
    out = pathlib.Path(args.out)
    modem_dir = out / "socrates_modem"
    adsp_dir = out / "socrates_adsp"

    print("[1/7] Extracting MPSS + modem_dtb + IPA firmware -> socrates_modem/ ...")
    n_modem = 0
    for pat in ("modem.*", "modem_dtb.*", "mba.*", "qdsp6m.*", "ipa_fws.*"):
        n_modem += pull_glob(args.serial, "/vendor/firmware_mnt/image", pat, modem_dir)
    n_ipa = pull_glob(args.serial, "/vendor/firmware", "ipa_fws.*", modem_dir)
    print(f"      Extracted {n_modem + n_ipa} files into {modem_dir}")

    print("[2/7] Extracting ADSP + adsp_dtb + battmgr firmware -> socrates_adsp/ ...")
    n_adsp = 0
    for pat in ("adsp.*", "adsp_dtb.*", "adspr.*", "adsps.*", "adspua.*", "battmgr.*"):
        n_adsp += pull_glob(args.serial, "/vendor/firmware_mnt/image", pat, adsp_dir)
    print(f"      Extracted {n_adsp} files into {adsp_dir}")

    if args.skip_modem_pr:
        print("[3/7] modem_pr tree: skipped")
    else:
        print("[3/7] Extracting /vendor/firmware_mnt/image/modem_pr -> socrates_modem/readonly/firmware/image/modem_pr/ ...")
        n_pr = pull_tree(
            args.serial,
            "/vendor/firmware_mnt/image/modem_pr",
            modem_dir / "readonly" / "firmware" / "image" / "modem_pr",
        )
        if n_pr:
            print(f"      Extracted {n_pr} files (TFTP /readonly/firmware/image/modem_pr/...)")

    if args.skip_nv:
        print("[4/7] NV banks: skipped")
    else:
        print("[4/7] Copying NV banks -> socrates_modem/nv_ro/ (byte-safe adb exec-out) ...")
        n_nv = pull_nv(args.serial, modem_dir / "nv_ro")
        print(f"      {n_nv}/4 NV banks extracted (read-only RAM snapshot; never written back)")

    if args.skip_sensors:
        print("[5/7] Sensors: skipped")
    else:
        print("[5/7] Copying sensors files -> socrates_persist/sensors/ ...")
        persist_dir = out / "socrates_persist" / "sensors"
        pull_tree(args.serial, "/mnt/vendor/persist/sensors", persist_dir)
        pull_tree(args.serial, "/vendor/etc/sensors", persist_dir)

    if args.skip_gpu_bt_vpu:
        print("[6/7] GPU / Bluetooth / Iris VPU firmware: skipped")
    else:
        print("[6/7] Extracting GPU (Adreno740), Bluetooth (QCA), and Iris VPU firmware ...")
        gpu_dir = out / "adreno740"
        qca_dir = out / "qca"
        vpu_dir = out / "WinShengFw" / "fw_video"

        items = [
            ("adreno740/gmu_gen70200.bin", [f"{d}/gmu_gen70200.bin" for d in SEARCH_DIRS_GPU], gpu_dir / "gmu_gen70200.bin"),
            ("adreno740/a740_sqe.fw", [f"{d}/a740_sqe.fw" for d in SEARCH_DIRS_GPU], gpu_dir / "a740_sqe.fw"),
            ("qca/hmtbtfw20.tlv", [f"{d}/hmtbtfw20.tlv" for d in SEARCH_DIRS_BT], qca_dir / "hmtbtfw20.tlv"),
            ("qca/hmtnv20.bin", [f"{d}/hmtnv20.bin" for d in SEARCH_DIRS_BT], qca_dir / "hmtnv20.bin"),
            (
                "WinShengFw/fw_video/vpu30_4v.mbn",
                [f"{d}/vpu30_4v_16mb.mbn" for d in SEARCH_DIRS_VPU]
                + [f"{d}/vpu30_4v.mbn" for d in SEARCH_DIRS_VPU],
                vpu_dir / "vpu30_4v.mbn",
            ),
        ]
        missing_extra = []
        for label, cands, dst in items:
            src = pull_first_match(args.serial, cands, dst)
            if src:
                print(f"      [OK]   {label:<34s} <- {src} ({dst.stat().st_size:,} B)")
            else:
                print(f"      [MISS] {label:<34s} (not found on device partitions)")
                missing_extra.append(label)

        zap_src = pull_zap_mbn(args.serial, gpu_dir / "a740_zap.mbn")
        if zap_src:
            print(f"      [OK]   {'adreno740/a740_zap.mbn':<34s} <- {zap_src}")
        else:
            print(f"      [MISS] {'adreno740/a740_zap.mbn':<34s} (not found on device partitions)")
            missing_extra.append("adreno740/a740_zap.mbn")

        if missing_extra:
            print("      [WARN] Some GPU/BT/VPU blobs were not found in standard Android paths:")
            for m in missing_extra:
                print(f"             - {m}")
            print("             Tip: check /vendor/firmware or linux-firmware (qcom/a740_sqe.fw, qcom/gmu_gen70200.bin, qca/hmtbtfw20.tlv, qca/hmtnv20.bin).")

    if args.skip_fod:
        print("[7/7] Goodix FOD fingerprint TA / calibration: skipped")
    else:
        print("[7/7] Extracting Goodix FOD TA (gfsocrates.elf) and calibration -> goodix_persist/ ...")
        fod_ta = pull_goodix_ta(args.serial, out / "gfsocrates.elf")
        if fod_ta:
            print(f"      [OK]   {'gfsocrates.elf':<34s} <- {fod_ta}")
        else:
            print(f"      [MISS] {'gfsocrates.elf':<34s} (not found on device partitions)")
        pull_tree(args.serial, "/mnt/vendor/persist/goodix", out / "goodix_persist")

    print("\n[DONE] Place socrates_fw_extracted\\ next to Install-SocratesDrivers.ps1 (auto-copied),")
    print("       or copy all generated folders/files directly into C:\\Windows\\System32\\drivers\\:")
    for sub in ("socrates_modem", "socrates_adsp", "socrates_persist", "adreno740", "qca", "WinShengFw", "goodix_persist"):
        print(f"       {out / sub} -> C:\\Windows\\System32\\drivers\\{sub}\\")
    print(f"       {out / 'gfsocrates.elf'} -> C:\\Windows\\System32\\drivers\\gfsocrates.elf")
    print("\n[PRIVACY WARNING] DO NOT share socrates_fw_extracted\\ with others or upload it to public cloud drives/repos!")
    print("                  It contains proprietary Qualcomm blobs and your device-unique NV/persist calibration (IMEI/RF).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

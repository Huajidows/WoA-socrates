"""Verify the Android RMTFS provider and secure_buffer module identities."""
import argparse
import hashlib
import ipaddress
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile

import capture_android as android

SERIAL = "SOCRATES_TEST_SERIAL"
DEFAULT_MODULES = ("msm_sharedmem", "secure_buffer")
OUT = Path(__file__).resolve().parents[4] / "out/SocratesModem/provider"
BUSYBOX = "/data/adb/ksu/bin/busybox"
MAX_RAMDISK_SIZE = 128 * 1024 * 1024


def note_id(note):
    if len(note) < 16:
        raise android.CaptureError("truncated module build note")
    names, size, kind = struct.unpack_from("<III", note)
    if names != 4 or kind != 3 or note[12:16] != b"GNU\0" or not 1 <= size <= 64 or len(note) < 16 + size:
        raise android.CaptureError("unexpected module build note")
    return note[16:16 + size].hex()


def parse_vendor_boot_header(header):
    if len(header) < 28 or header[:8] != b"VNDRBOOT":
        raise android.CaptureError("invalid vendor_boot header magic")
    version, page_size, _, _, ramdisk_size = struct.unpack_from("<5I", header, 8)
    if version not in (3, 4):
        raise android.CaptureError(f"unsupported vendor_boot header version: {version}")
    if page_size < 2048 or (page_size & (page_size - 1)) != 0:
        raise android.CaptureError(f"invalid vendor_boot page size: {page_size}")
    if not 0 < ramdisk_size <= MAX_RAMDISK_SIZE:
        raise android.CaptureError(f"invalid vendor_boot ramdisk size: {ramdisk_size}")
    return page_size, ramdisk_size


def extract_cpio_member(archive, member):
    want = member.lstrip("./")
    offset = 0
    total = len(archive)
    while offset < total:
        if offset + 110 > total:
            raise android.CaptureError("truncated cpio header")
        if archive[offset:offset + 6] != b"070701":
            raise android.CaptureError("invalid cpio magic")
        try:
            fsize = int(archive[offset + 54:offset + 62], 16)
            nsize = int(archive[offset + 94:offset + 102], 16)
        except ValueError as err:
            raise android.CaptureError("invalid cpio numeric field") from err
        name_end = offset + 110 + nsize
        if nsize < 1 or name_end > total:
            raise android.CaptureError("truncated cpio filename")
        raw_name = archive[offset + 110:name_end]
        if not raw_name.endswith(b"\0"):
            raise android.CaptureError("unterminated cpio filename")
        entry = raw_name[:-1].decode("utf-8", errors="strict")
        data_start = (name_end + 3) & ~3
        data_end = data_start + fsize
        if data_end > total:
            raise android.CaptureError("truncated cpio payload")
        if entry == "TRAILER!!!":
            raise android.CaptureError(f"{want} not found in cpio archive")
        if entry.lstrip("./") == want:
            return archive[data_start:data_end]
        offset = (data_end + 3) & ~3
    raise android.CaptureError("truncated cpio archive")


def _exec_out(adb, target, command):
    return android._adb(adb, target, ["exec-out", "su -c '" + command + "'"], True)


def _read_build_note(adb, target, sysfs_name):
    path = f"/sys/module/{sysfs_name}/notes/.note.gnu.build-id"
    try:
        note = android._raw(adb, target, path)
    except android.CaptureError:
        return None
    if note and len(note) >= 16:
        names, size, kind = struct.unpack_from("<III", note)
        if names == 4 and kind == 3 and note[12:16] == b"GNU\0" and len(note) > 16 + size:
            note = _exec_out(adb, target, f"cat {path}")
    return note


def _vendor_boot_info(adb, target):
    slot = android._adb(adb, target, ["shell", "getprop", "ro.boot.slot_suffix"]).strip()
    if slot not in ("", "_a", "_b"):
        raise android.CaptureError(f"unexpected slot suffix: {slot!r}")
    partition = f"/dev/block/by-name/vendor_boot{slot}"
    header = _exec_out(adb, target, f"{BUSYBOX} dd if={partition} bs=4096 count=1 status=none")
    page_size, ramdisk_size = parse_vendor_boot_header(header)
    return partition, page_size, ramdisk_size


def _vendor_boot_filter_cmd(partition, page_size, ramdisk_size, member, hash_only=False):
    if not re.fullmatch(r"/dev/block/by-name/vendor_boot(?:_[ab])?", partition):
        raise android.CaptureError("invalid vendor_boot partition path")
    if not re.fullmatch(r"lib/modules/[A-Za-z0-9_-]+\.ko", member):
        raise android.CaptureError("invalid ramdisk module path")
    if hash_only:
        emit = (
            'if [ "$fsize" -gt 0 ]; then '
            f'{BUSYBOX} dd bs=65536 count=$fsize iflag=fullblock,count_bytes status=none | sha256sum; '
            'else printf "" | sha256sum; fi; exit 0'
        )
    else:
        trailer = (
            "070701" + "0" * 18 + "00000001" + "0" * 62 + "0000000b" + "0" * 8 + "TRAILER!!!"
        )
        emit = (
            'printf "%s%s" "$hdr" "$name"; '
            f'{BUSYBOX} dd if=/dev/zero bs=$((nsize - ${{#{{"name"}}}} + npad)) count=1 status=none; '
            'if [ "$fsize" -gt 0 ]; then '
            f'{BUSYBOX} dd bs=65536 count=$fsize iflag=fullblock,count_bytes status=none; fi; '
            'if [ "$dpad" -gt 0 ]; then '
            f'{BUSYBOX} dd if=/dev/zero bs=$dpad count=1 status=none; fi; '
            f'printf "{trailer}"; '
            f'{BUSYBOX} dd if=/dev/zero bs=3 count=1 status=none; exit 0'
        )
    # Use clean shell length expansion ${#name} without f-string brace confusion.
    emit = emit.replace('${#{"name"}}', '${#name}')
    return (
        f'{BUSYBOX} dd if={partition} iflag=skip_bytes,count_bytes '
        f'skip={page_size} count={ramdisk_size} bs=65536 status=none '
        '| magiskboot decompress - - 2>/dev/null '
        '| { '
        f'want="{member}"; '
        'while :; do '
        f'hdr=$({BUSYBOX} dd bs=110 count=1 iflag=fullblock status=none); '
        '[ "${#hdr}" -eq 110 ] || exit 1; '
        '[ "${hdr:0:6}" = "070701" ] || exit 2; '
        'fsize=$((0x${hdr:54:8})); '
        'nsize=$((0x${hdr:94:8})); '
        'npad=$(((4 - ((110 + nsize) % 4)) % 4)); '
        'dpad=$(((4 - (fsize % 4)) % 4)); '
        f'name=$({BUSYBOX} dd bs=$((nsize + npad)) count=1 iflag=fullblock status=none | {BUSYBOX} tr -d "\\000"); '
        '[ "$name" = "TRAILER!!!" ] && exit 3; '
        f'if [ "$name" = "$want" ] || [ "$name" = "./$want" ]; then {emit}; fi; '
        'skip=$((fsize + dpad)); '
        f'if [ "$skip" -gt 0 ]; then {BUSYBOX} dd bs=65536 count=$skip iflag=fullblock,count_bytes status=none >/dev/null; fi; '
        'done; }'
    )


def verify(path, expected, note):
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    if digest != expected.lower():
        raise android.CaptureError("module hash mismatch")
    info = subprocess.run(["readelf", "-W", "-n", "-p", ".modinfo", str(path)],
                          capture_output=True, check=True, text=True, encoding="utf-8", errors="replace").stdout
    build = re.search(r"Build ID:\s*([0-9a-fA-F]+)", info)
    deps = re.search(r"\bdepends=([\w,-]*)", info)
    if not build or not deps:
        raise android.CaptureError("module metadata unavailable")
    build_id = build[1].lower()
    if note is not None and note_id(note) != build_id:
        raise android.CaptureError("module and running kernel build IDs disagree")
    return {"sha256": digest, "build_id": build_id, "running_build_verified": note is not None,
            "dependencies": [s for s in deps[1].split(",") if s]}


def capture(adb, serial=SERIAL, endpoint=None, modules=DEFAULT_MODULES):
    if serial != SERIAL:
        raise android.CaptureError("wrong target")
    module_list = tuple(modules)
    if not module_list or any(not re.fullmatch(r"[A-Za-z0-9_-]+", m) for m in module_list):
        raise android.CaptureError("invalid module name")
    if endpoint is not None:
        host, _, port = endpoint.partition(":")
        try:
            ipaddress.IPv4Address(host)
            if not re.fullmatch(r"[0-9]{1,5}", port) or not 1 <= int(port) <= 65535:
                raise ValueError
        except ValueError as err:
            raise android.CaptureError("expected IPv4:port") from err
    target = endpoint or serial
    for prop, expected in (("ro.product.device", "socrates"), ("ro.serialno", SERIAL)):
        if android._adb(adb, target, ["shell", "getprop", prop]).strip() != expected:
            raise android.CaptureError("wrong target")
    if android._shell(adb, target, "id -u") != "0":
        raise android.CaptureError("root unavailable")
    OUT.mkdir(parents=True, exist_ok=True)
    results = {}
    vboot = None
    for name in module_list:
        sysfs_name = name.replace("-", "_")
        note = _read_build_note(adb, target, sysfs_name)
        found = False
        for folder in ("vendor_dlkm", "vendor", "system_dlkm"):
            source = f"/{folder}/lib/modules/{name}.ko"
            try:
                digest = android._shell(adb, target, f"sha256sum {source}").split()[0]
            except android.CaptureError:
                continue
            with tempfile.TemporaryDirectory(dir=OUT) as tmp:
                path = Path(tmp) / f"{name}.ko"
                android._adb(adb, target, ["pull", source, str(path)])
                record = verify(path, digest, note)
                if name == "msm_sharedmem" and "secure_buffer" not in record["dependencies"]:
                    raise android.CaptureError("provider dependencies changed")
                record["source"] = source
                dest = OUT / record["sha256"]
                dest.mkdir(exist_ok=True)
                path.replace(dest / path.name)
                results[name] = record
            found = True
            break
        if found:
            continue
        if vboot is None:
            vboot = _vendor_boot_info(adb, target)
        partition, page_size, ramdisk_size = vboot
        member = f"lib/modules/{name}.ko"
        digest_out = android._shell(
            adb, target, _vendor_boot_filter_cmd(partition, page_size, ramdisk_size, member, hash_only=True)
        )
        digest = digest_out.split()[0] if digest_out.split() else ""
        if not re.fullmatch(r"[0-9a-fA-F]{64}", digest):
            raise android.CaptureError(f"{name} unavailable in vendor_boot ramdisk")
        archive = _exec_out(
            adb, target, _vendor_boot_filter_cmd(partition, page_size, ramdisk_size, member, hash_only=False)
        )
        payload = extract_cpio_member(archive, member)
        with tempfile.TemporaryDirectory(dir=OUT) as tmp:
            path = Path(tmp) / f"{name}.ko"
            path.write_bytes(payload)
            record = verify(path, digest, note)
            if name == "msm_sharedmem" and "secure_buffer" not in record["dependencies"]:
                raise android.CaptureError("provider dependencies changed")
            record["source"] = f"{partition}:{member}"
            dest = OUT / record["sha256"]
            dest.mkdir(exist_ok=True)
            path.replace(dest / path.name)
            results[name] = record
    return results


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adb", type=Path, default=android.DEFAULT_ADB)
    parser.add_argument("--serial", default=SERIAL)
    parser.add_argument("--endpoint", help="Connected wireless ADB target (IPv4:port)")
    parser.add_argument("--modules", nargs="+", default=list(DEFAULT_MODULES),
                        help="Kernel module basenames without .ko suffix")
    args = parser.parse_args()
    try:
        result = capture(args.adb, args.serial, args.endpoint, args.modules)
    except (android.CaptureError, OSError, subprocess.SubprocessError) as err:
        parser.error(str(err))
    (OUT / "modules.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print("Verified module hashes. Running build checks:", {k:v["running_build_verified"] for k,v in result.items()})

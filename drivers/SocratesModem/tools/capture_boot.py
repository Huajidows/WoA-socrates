"""Capture a privacy-minimized, read-only Android MPSS boot timeline."""

from __future__ import annotations

import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import re

import capture_android


SERIAL = "SOCRATES_TEST_SERIAL"
DEFAULT_OUTPUT = Path(__file__).resolve().parents[4] / "out/SocratesModem/android-boot.json"

PROPERTIES = (
    "ro.product.device",
    "ro.boot.bootreason",
    "ro.boot.slot_suffix",
    "ro.build.version.release",
    "ro.build.version.security_patch",
    "sys.boot_completed",
)

MODULE_NAMES = {
    "qcom_glink_smem",
    "qcom_q6v5",
    "qcom_q6v5_mss",
    "qcom_q6v5_pas",
    "qcom_smem",
    "qcom_smp2p",
    "qrtr",
    "qrtr_mhi",
    "qrtr_smd",
    "rpmsg_char",
    "rpmsg_ctrl",
    "rmtfs_mem",
    "uio_pdrv_genirq",
}

SMEM_ITEMS = {428, 435, 478, 479, 480}
SMEM_DEBUGFS = (
    "/sys/kernel/debug/qcom_smem",
    "/sys/kernel/debug/smem",
)

_TIMESTAMP = re.compile(r"^\s*(?:<\d+>)?\[\s*(\d+(?:\.\d+)?)\]\s*(.*)$")
_EVENTS = (
    ("mpss_power_up", "mpss", re.compile(r"remoteproc\d+:.*powering up.*remoteproc-mss", re.I)),
    ("mpss_firmware_load", "mpss", re.compile(r"remoteproc\d+:.*(?:booting|loading).*(?:modem\.mdt|remoteproc-mss)", re.I)),
    ("mpss_registered", "mpss", re.compile(r"remoteproc\d+:.*(?:remote processor|remoteproc-mss).*available", re.I)),
    ("mpss_running", "mpss", re.compile(r"remoteproc\d+:.*remote processor.*(?:running|is now up)", re.I)),
    ("mpss_direct_lookup_miss", "mpss", re.compile(r"Direct firmware load for modem(?:_dtb)?\.(?:mdt|b\d+) failed with error -2\b", re.I)),
    ("mpss_sysfs_fallback", "mpss", re.compile(r"Falling back to sysfs fallback for: modem(?:_dtb)?\.(?:mdt|b\d+)\b", re.I)),
    ("mpss_failure", "mpss", re.compile(r"(?:remoteproc-mss|q6v5-mss|remoteproc\d+).*(?:fail|fatal|crash|timeout)", re.I)),
    ("glink_ready", "glink", re.compile(r"(?:glink[-_ ]smem|remoteproc-mss:glink).*(?:probe|ready|registered|up)", re.I)),
    ("ipcrtr_channel", "ipcrtr", re.compile(r"(?:rpmsg|glink).*\bIPCRTR\b", re.I)),
    ("qrtr_ready", "ipcrtr", re.compile(r"\bqrtr\b.*(?:registered|started|ready|node)", re.I)),
    ("rmtfs_memory", "rmtfs", re.compile(r"\brmtfs(?:_mem)?\b.*(?:reserved|memory|region|registered|probe)", re.I)),
    ("rmtfs_failure", "rmtfs", re.compile(r"\brmtfs(?:_mem)?\b.*(?:fail|error|timeout)", re.I)),
)


def parse_boot_events(raw: str, remote_name: str) -> list[dict[str, object]]:
    """Reduce dmesg to allowlisted event names and monotonic boot timestamps."""
    events = []
    for line in raw.splitlines():
        timestamp = _TIMESTAMP.match(line)
        if not timestamp:
            continue
        seconds, message = timestamp.groups()
        source = re.search(r"\bremoteproc\d+\b", message)
        if source and source.group() != remote_name:
            continue
        for event, subsystem, pattern in _EVENTS:
            if pattern.search(message):
                events.append({
                    "boot_seconds": float(seconds),
                    "event": event,
                    "subsystem": subsystem,
                })
                break
    return sorted(events, key=lambda item: item["boot_seconds"])


def parse_modules(raw: str) -> list[str]:
    """Return only radio-stack module names; discard addresses and counters."""
    present = {line.split()[0] for line in raw.splitlines() if line.split()}
    return sorted(present & MODULE_NAMES)


def parse_smem_metadata(raw: str) -> list[dict[str, int]]:
    """Extract only allowlisted SMEM item IDs and sizes from common debugfs layouts."""
    items: dict[int, int] = {}
    for line in raw.splitlines():
        row = re.match(r"^\s*(\d{1,5})\s+(0x[\da-fA-F]{1,8}|\d{1,10})(?:\s|$)", line)
        if row and int(row[1]) in SMEM_ITEMS:
            size = int(row[2], 16 if row[2].startswith("0x") else 10)
            if 0 < size <= 0x7C000:
                items[int(row[1])] = size
    return [{"item": item, "size": items[item]} for item in sorted(items)]


def _optional_shell(adb: Path, command: str) -> str | None:
    try:
        return capture_android._shell(adb, SERIAL, command)
    except capture_android.CaptureError:
        return None


def _basename(value: str | None) -> str | None:
    if not value:
        return None
    return value.rstrip("/").rsplit("/", 1)[-1]


def capture(adb: Path, serial: str = SERIAL) -> dict:
    if serial != SERIAL:
        raise capture_android.CaptureError("only the explicitly scoped K60 Pro serial is accepted")

    device = capture_android._adb(adb, SERIAL, ["shell", "getprop", "ro.product.device"]).strip()
    if device != "socrates":
        raise capture_android.CaptureError(f"wrong target device: {device!r}")
    if capture_android._shell(adb, SERIAL, "id -u") != "0":
        raise capture_android.CaptureError("root shell unavailable")

    remoteprocs = (_optional_shell(adb, "ls -1 /sys/class/remoteproc") or "").splitlines()
    modem = None
    for name in remoteprocs:
        if not re.fullmatch(r"remoteproc\d+", name):
            continue
        base = f"/sys/class/remoteproc/{name}"
        if (_optional_shell(adb, f"cat {base}/name") or "").endswith("remoteproc-mss"):
            modem = (name, base)
            break
    if modem is None:
        raise capture_android.CaptureError("MPSS remoteproc not found")

    remote_name, remote = modem
    properties = {
        name: _optional_shell(adb, f"getprop {name}") or ""
        for name in PROPERTIES
    }
    modules = parse_modules(_optional_shell(adb, "cat /proc/modules") or "")
    driver = _basename(_optional_shell(adb, f"readlink -f {remote}/device/driver"))
    driver_module = _basename(_optional_shell(adb, f"readlink -f {remote}/device/driver/module"))

    smem = {"available": False, "path": None, "items": []}
    for path in SMEM_DEBUGFS:
        raw = _optional_shell(adb, f"test -r {path} && cat {path}")
        if raw is not None:
            smem = {"available": True, "path": path, "items": parse_smem_metadata(raw)}
            break

    events = parse_boot_events(_optional_shell(adb, "dmesg") or "", remote_name)
    return {
        "schema": 1,
        "captured_utc": datetime.now(timezone.utc).isoformat(),
        "target": {"device": device},
        "properties": properties,
        "remoteproc": {
            "sysfs": remote_name,
            "name": _optional_shell(adb, f"cat {remote}/name"),
            "state": _optional_shell(adb, f"cat {remote}/state"),
            "firmware": _optional_shell(adb, f"cat {remote}/firmware"),
            "driver": driver,
            "driver_module": driver_module,
        },
        "modules": modules,
        "boot_events": events,
        "smem_debugfs": smem,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adb", type=Path, default=capture_android.DEFAULT_ADB)
    parser.add_argument("--serial", default=SERIAL)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    args = parser.parse_args()
    if args.serial != SERIAL:
        parser.error("only the explicitly scoped K60 Pro serial is accepted")
    try:
        report = capture(args.adb.resolve(), args.serial)
    except (capture_android.CaptureError, OSError) as error:
        parser.error(str(error))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"Captured {len(report['boot_events'])} normalized MPSS boot events to {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

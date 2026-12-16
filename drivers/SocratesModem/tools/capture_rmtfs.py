"""Capture privacy-minimized, read-only Android RMTFS ownership evidence."""

from __future__ import annotations

import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import re
import subprocess

import capture_android


SERIAL = "SOCRATES_TEST_SERIAL"
DEFAULT_OUTPUT = Path(__file__).resolve().parents[4] / "out/SocratesModem/android-rmtfs.json"

SERVICES = (
    ("rmt_storage", "vendor.rmt_storage", "rmt_storage"),
    ("rmtfs", "rmtfs", "rmtfs"),
    ("tqftpserv", "vendor.qti.tftp", "tqftpserv"),
    ("pd_mapper", "vendor.qti.hardware.pdmapper", "pd-mapper"),
)

_TIMESTAMP = re.compile(r"^\s*(?:<\d+>)?\[\s*(\d+(?:\.\d+)?)\]\s*(.*)$")
_EVENTS = (
    ("rmtfs_provider_registered", "rmtfs", re.compile(r"\bmsm_sharedmem\b.*Device created for client 'rmtfs'", re.I)),
    ("rmtfs_hyp_unsupported", "rmtfs", re.compile(r"\bmsm_sharedmem\b.*\bhyp_assign_phys is not supported\b", re.I)),
    ("rmtfs_hyp_failure", "rmtfs", re.compile(r"\bmsm_sharedmem\b.*\bhyp_assign_phys failed\b", re.I)),
    ("rmtfs_provider_failure", "rmtfs", re.compile(r"\b(?:msm_sharedmem|rmtfs_sharedmem)\b.*\b(?:fail(?:ed|ure)?|error|timeout|timed out)\b", re.I)),
    ("rmtfs_provider_registered", "rmtfs", re.compile(r"\b(?:msm_sharedmem|rmtfs_sharedmem)\b.*\bregistered\b", re.I)),
    ("rmtfs_service_start", "init", re.compile(r"\binit:.*starting service ['\"](?:vendor\.)?(?:rmt_storage|rmtfs|qti\.tftp|qti\.hardware\.pdmapper)['\"]", re.I)),
)


def parse_boot_events(raw: str) -> list[dict[str, object]]:
    """Reduce kernel logs to allowlisted RMTFS event names and boot times."""
    events = []
    for line in raw.splitlines():
        timestamp = _TIMESTAMP.match(line)
        if not timestamp:
            continue
        seconds, message = timestamp.groups()
        for event, subsystem, pattern in _EVENTS:
            if pattern.search(message):
                events.append({
                    "boot_seconds": float(seconds),
                    "event": event,
                    "subsystem": subsystem,
                })
                break
    return sorted(events, key=lambda item: item["boot_seconds"])


def _optional_shell(adb: Path, command: str) -> str | None:
    try:
        return capture_android._shell(adb, SERIAL, command)
    except capture_android.CaptureError:
        return None


def _basename(value: str | None) -> str | None:
    if not value:
        return None
    return value.rstrip("/").rsplit("/", 1)[-1]


def _number(value: str | None, field: str) -> int | None:
    if value is None:
        return None
    try:
        number = int(value, 0)
    except ValueError as error:
        raise capture_android.CaptureError(f"invalid {field}") from error
    if number < 0 or number >= 1 << 64:
        raise capture_android.CaptureError(f"invalid {field}")
    return number


def _property_presence(adb: Path, path: str) -> bool | None:
    value = _optional_shell(
        adb, f"if [ -e {path} ]; then echo present; else echo absent; fi"
    )
    if value == "present":
        return True
    if value == "absent":
        return False
    return None


def _daemon_status(adb: Path, daemon: str, service: str, uio: str) -> dict[str, object]:
    if not re.fullmatch(r"[a-zA-Z0-9_.-]+", daemon) or not re.fullmatch(r"uio\d+", uio):
        raise capture_android.CaptureError("invalid allowlisted process or UIO name")
    running = _optional_shell(adb, f"pidof {daemon} >/dev/null 2>&1 && echo running") == "running"
    command = (
        f"for p in $(pidof {daemon} 2>/dev/null); do "
        f"for f in /proc/$p/fd/*; do "
        f"[ \"$(readlink $f 2>/dev/null)\" = \"/dev/{uio}\" ] && echo yes && exit; "
        "done; done; echo no"
    )
    observed = _optional_shell(adb, command)
    started = _optional_shell(adb, f"getprop ro.boottime.{service}")
    return {
        "service": service,
        "daemon": daemon,
        "state": _optional_shell(adb, f"getprop init.svc.{service}") or "",
        "process_running": running,
        "boot_time_ns": _number(started, "service start time") if started else None,
        "uses_uio": None if observed not in ("yes", "no") else observed == "yes",
    }


def capture(adb: Path, serial: str = SERIAL) -> dict:
    if serial != SERIAL:
        raise capture_android.CaptureError("only the explicitly scoped K60 Pro serial is accepted")
    device = capture_android._adb(adb, SERIAL, ["shell", "getprop", "ro.product.device"]).strip()
    if device != "socrates":
        raise capture_android.CaptureError(f"wrong target device: {device!r}")
    if capture_android._shell(adb, SERIAL, "id -u") != "0":
        raise capture_android.CaptureError("root shell unavailable")

    raw = _optional_shell(adb, "dmesg") or ""
    times = [float(m[1]) for line in raw.splitlines() if (m := _TIMESTAMP.match(line))]
    events = parse_boot_events(raw)
    del raw
    names = (_optional_shell(adb, "ls -1 /sys/class/uio") or "").splitlines()
    rmtfs = []
    for name in names:
        if not re.fullmatch(r"uio\d+", name):
            continue
        base = f"/sys/class/uio/{name}"
        if _optional_shell(adb, f"cat {base}/name") != "rmtfs":
            continue
        driver = _basename(_optional_shell(adb, f"readlink -f {base}/device/driver"))
        module = _basename(_optional_shell(adb, f"readlink -f {base}/device/driver/module"))
        address = _number(_optional_shell(adb, f"cat {base}/maps/map0/addr"), "RMTFS address")
        size = _number(_optional_shell(adb, f"cat {base}/maps/map0/size"), "RMTFS size")
        offset = _number(_optional_shell(adb, f"cat {base}/maps/map0/offset"), "RMTFS offset")
        if address is None or size is None or size == 0 or offset is None:
            raise capture_android.CaptureError("incomplete RMTFS UIO mapping")
        node = base + "/device/of_node"
        guard_memory = _property_presence(adb, node + "/qcom,guard-memory")
        vm_nav_path = _property_presence(adb, node + "/qcom,vm-nav-path")
        rmtfs.append({
            "device": name,
            "map": {"address": address, "size": size, "offset": offset},
            "provider": {
                "driver": driver,
                "module": module,
                "compatible": capture_android._strings(adb, SERIAL, node + "/compatible"),
                "client_id": capture_android._cells(adb, SERIAL, node + "/qcom,client-id"),
                "reg": capture_android._cells(adb, SERIAL, node + "/reg"),
                "reg_names": capture_android._strings(adb, SERIAL, node + "/reg-names"),
                "guard_memory": guard_memory,
                "vm_nav_path": vm_nav_path,
            },
            "consumers": [
                _daemon_status(adb, daemon, service, name)
                for _, service, daemon in SERVICES
            ],
        })
    if len(rmtfs) != 1:
        raise capture_android.CaptureError(f"expected one RMTFS UIO device, found {len(rmtfs)}")

    event_names = {item["event"] for item in events}
    if "rmtfs_hyp_unsupported" in event_names:
        hyp_assignment = "unsupported"
    elif "rmtfs_hyp_failure" in event_names:
        hyp_assignment = "failed"
    else:
        hyp_assignment = "not_observed"
    return {
        "schema": 1,
        "captured_utc": datetime.now(timezone.utc).isoformat(),
        "target": {"device": device},
        "rmtfs": rmtfs[0],
        "provider_evidence": {
            "log_first_seconds": times[0] if times else None,
            "log_last_seconds": times[-1] if times else None,
            "registration_observed": "rmtfs_provider_registered" in event_names,
            "hypervisor_assignment": hyp_assignment,
        },
        "boot_events": events,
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
    except (capture_android.CaptureError, OSError, subprocess.SubprocessError) as error:
        parser.error(str(error))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"Captured RMTFS ownership evidence to {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

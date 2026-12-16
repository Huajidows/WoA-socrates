"""Capture read-only Android modem resources without querying modem services."""

from __future__ import annotations

import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import subprocess
import time


DEFAULT_ADB = Path(os.environ.get("LOCALAPPDATA", "")) / "Android/Sdk/platform-tools/adb.exe"
DEFAULT_OUTPUT = Path(__file__).resolve().parents[4] / "out/SocratesModem/android-observed.json"
MATCH = re.compile(r"mss|mpss|modem|glink|ipa|4080000|3e00000|smp2p|rmtfs|ipcc|smem|ipcrtr", re.I)


class CaptureError(RuntimeError):
    pass


def _adb(adb: Path, serial: str, args: list[str], binary: bool = False):
    last = ""
    for attempt in range(5):
        result = subprocess.run(
            [str(adb), "-s", serial, *args], capture_output=True,
            text=not binary, timeout=30, check=False,
        )
        if result.returncode == 0:
            return result.stdout
        error = result.stderr if not binary else result.stderr.decode("utf-8", "replace")
        last = error.strip()
        if result.returncode != 255 and "offline" not in last.lower() and "device 'SOCRATES_TEST_SERIAL' not found" not in last.lower():
            break
        if attempt == 1:
            subprocess.run([str(adb), "-s", serial, "reconnect"],
                           capture_output=True, timeout=15, check=False)
        time.sleep(1.0)
    raise CaptureError(f"{args[-1]}: {last or 'ADB exit ' + str(result.returncode)}")


def _shell(adb: Path, serial: str, command: str) -> str:
    return _adb(adb, serial, ["shell", "su -c '" + command + "'"]).replace("\r", "").strip()


def _raw(adb: Path, serial: str, path: str) -> bytes:
    return _adb(adb, serial, ["shell", "-T", "su -c 'cat " + path + "'"], True)


def _read(adb: Path, serial: str, path: str) -> str | None:
    try:
        return _shell(adb, serial, "cat " + path)
    except CaptureError:
        return None


def _cells(adb: Path, serial: str, path: str) -> list[int] | None:
    try:
        data = _raw(adb, serial, path)
    except CaptureError:
        return None
    if len(data) % 4:
        raise CaptureError(f"unaligned device-tree property: {path}")
    return [int.from_bytes(data[pos:pos + 4], "big") for pos in range(0, len(data), 4)]


def _strings(adb: Path, serial: str, path: str) -> list[str] | None:
    try:
        data = _raw(adb, serial, path)
    except CaptureError:
        return None
    return [part.decode("ascii") for part in data.rstrip(b"\0").split(b"\0")]


def _uevent(adb: Path, serial: str, path: str) -> dict[str, str]:
    value = _read(adb, serial, path)
    if not value:
        return {}
    return dict(line.split("=", 1) for line in value.splitlines() if "=" in line)


def capture(adb: Path, serial: str) -> dict:
    if serial != "SOCRATES_TEST_SERIAL":
        raise CaptureError("only the explicitly scoped K60 Pro serial is accepted")
    device = _adb(adb, serial, ["shell", "getprop", "ro.product.device"]).strip()
    if device != "socrates":
        raise CaptureError(f"wrong target device: {device!r}")
    if _shell(adb, serial, "id -u") != "0":
        raise CaptureError("root shell unavailable")

    modem_remoteprocs = []
    for name in _shell(adb, serial, "ls -1 /sys/class/remoteproc").splitlines():
        if not re.fullmatch(r"remoteproc\d+", name):
            continue
        base = "/sys/class/remoteproc/" + name
        if (_read(adb, serial, base + "/name") or "").endswith("remoteproc-mss"):
            modem_remoteprocs.append((name, base))
    if len(modem_remoteprocs) != 1:
        raise CaptureError(f"expected one MPSS remoteproc, found {len(modem_remoteprocs)}")
    remote_name, remote = modem_remoteprocs[0]
    suppliers = sorted(
        name.removeprefix("supplier:")
        for name in _shell(adb, serial, "ls -1 " + remote + "/device/").splitlines()
        if name.startswith(("supplier:platform:", "supplier:regulator:"))
    )
    rpmsg = sorted(
        name for name in _shell(adb, serial, "ls -1 /sys/bus/rpmsg/devices").splitlines()
        if name.startswith("4080000.remoteproc-mss:")
    )
    uios = []
    for name in _shell(adb, serial, "ls -1 /sys/class/uio").splitlines():
        if not re.fullmatch(r"uio\d+", name):
            continue
        base = f"/sys/class/uio/{name}"
        if _read(adb, serial, base + "/name") == "rmtfs":
            uios.append({
                "device": name,
                "name": "rmtfs",
                "driver": _uevent(adb, serial, base + "/device/uevent").get("DRIVER"),
                "client_id": _cells(adb, serial, base + "/device/of_node/qcom,client-id"),
                "offset": _read(adb, serial, base + "/maps/map0/offset"),
                "address": int(_read(adb, serial, base + "/maps/map0/addr"), 0),
                "size": int(_read(adb, serial, base + "/maps/map0/size"), 0),
            })

    def filtered(command):
        output = _shell(adb, serial, f'{command} | grep -Ei "{MATCH.pattern}"')
        return [line.strip() for line in output.splitlines() if MATCH.search(line)]

    interrupts = filtered("cat /proc/interrupts")
    iomem = filtered("cat /proc/iomem")
    platforms = sorted(filtered("ls -1 /sys/bus/platform/devices"))

    dt = "/sys/firmware/devicetree/base/soc"
    edge = dt + "/remoteproc-mss@04080000/glink-edge"
    ipcc = dt + "/qcom,ipcc@408000"
    smem = "/sys/firmware/devicetree/base/reserved-memory/smem_region@81d00000"
    return {
        "schema": 1,
        "captured_utc": datetime.now(timezone.utc).isoformat(),
        "target": {"device": device},
        "remoteproc": {
            "sysfs": remote_name,
            "name": _read(adb, serial, remote + "/name"),
            "state": _read(adb, serial, remote + "/state"),
            "firmware": _read(adb, serial, remote + "/firmware"),
            "uevent": _uevent(adb, serial, remote + "/device/uevent"),
            "suppliers": suppliers,
            "power": {
                "control": _read(adb, serial, remote + "/device/power/control"),
                "runtime_status": _read(adb, serial, remote + "/device/power/runtime_status"),
            },
        },
        "rmtfs": uios,
        "rpmsg_channels": rpmsg,
        "ipcrtr_drivers": [
            _uevent(adb, serial, f"/sys/bus/rpmsg/devices/{name}/uevent").get("DRIVER")
            for name in rpmsg
            if re.fullmatch(r"4080000\.remoteproc-mss:glink-edge\.IPCRTR\.-?\d+\.-?\d+", name)
        ],
        "interrupts": interrupts,
        "iomem": iomem,
        "platform_devices": platforms,
        "device_tree": {
            "smem": {
                "reg_cells": _cells(adb, serial, smem + "/reg"),
                "phandle": _cells(adb, serial, smem + "/phandle"),
                "controller_region": _cells(adb, serial, dt + "/qcom,smem/memory-region"),
            },
            "ipcc": {
                "reg_cells": _cells(adb, serial, ipcc + "/reg"),
                "parent_irq": _cells(adb, serial, ipcc + "/interrupts"),
                "phandle": _cells(adb, serial, ipcc + "/phandle"),
            },
            "glink": {
                "transport": _strings(adb, serial, edge + "/transport"),
                "remote_pid": _cells(adb, serial, edge + "/qcom,remote-pid"),
                "interrupts": _cells(adb, serial, edge + "/interrupts"),
                "mailbox": _cells(adb, serial, edge + "/mboxes"),
                "smp2p_items": _cells(adb, serial, dt + "/qcom,smp2p-modem/qcom,smem"),
                "smp2p_mailbox": _cells(adb, serial, dt + "/qcom,smp2p-modem/mboxes"),
            },
            "mpss": {
                "compatible": _strings(adb, serial, dt + "/remoteproc-mss@04080000/compatible"),
                "reg_cells": _cells(adb, serial, dt + "/remoteproc-mss@04080000/reg"),
                "interrupt_cells": _cells(adb, serial, dt + "/remoteproc-mss@04080000/interrupts"),
                "interrupts_extended": _cells(adb, serial, dt + "/remoteproc-mss@04080000/interrupts-extended"),
                "pas_id": _cells(adb, serial, dt + "/remoteproc-mss@04080000/qcom,pas-id"),
                "memory_region_phandles": _cells(adb, serial, dt + "/remoteproc-mss@04080000/memory-region"),
            },
            "ipa": {
                "compatible": _strings(adb, serial, dt + "/qcom,ipa@3e00000/compatible"),
                "reg_cells": _cells(adb, serial, dt + "/qcom,ipa@3e00000/reg"),
                "interrupt_cells": _cells(adb, serial, dt + "/qcom,ipa@3e00000/interrupts"),
            },
            "rmtfs": {
                "compatible": _strings(adb, serial, dt + "/qcom,rmtfs_sharedmem@0/compatible"),
                "reg_cells": _cells(adb, serial, dt + "/qcom,rmtfs_sharedmem@0/reg"),
            },
        },
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adb", type=Path, default=DEFAULT_ADB)
    parser.add_argument("--serial", default="SOCRATES_TEST_SERIAL")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    args = parser.parse_args()
    if args.serial != "SOCRATES_TEST_SERIAL":
        parser.error("only the explicitly scoped K60 Pro serial is accepted")
    try:
        report = capture(args.adb.resolve(), args.serial)
    except (CaptureError, OSError, subprocess.SubprocessError) as error:
        parser.error(str(error))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"Captured {report['remoteproc']['name']} to {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

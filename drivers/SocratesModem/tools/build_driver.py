#!/usr/bin/env python3
"""Build the unsigned SocratesModem Windows ARM64 driver in the project VM.

Only SocratesModem.c and the headers next to it are uploaded. The VM build
directory is unique per invocation and is removed after the artifact has been
downloaded.
"""

from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import shlex
import struct
import sys
import uuid


MODULE = Path(__file__).resolve().parents[1]
AUDIT_ROOT = Path(__file__).resolve().parents[4]
SOURCE_DIR = MODULE / "src"
DEFAULT_OUTPUT = AUDIT_ROOT / "out" / "SocratesModem" / "driver"
REMOTE_ROOT = "/home/vm/k60pro-woa/socrates_modem_build"
REMOTE_BUILDER = (
    "/home/vm/k60pro-woa/wave1_build/SM8550Kit/tools/win_arm64_build.py"
)


class BuildError(RuntimeError):
    """The isolated driver build could not be completed."""


def _load_vm_exec():
    helper = AUDIT_ROOT / "vm_exec.py"
    spec = importlib.util.spec_from_file_location("socrates_vm_exec", helper)
    if spec is None or spec.loader is None:
        raise BuildError(f"cannot load VM helper: {helper}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def _source_files() -> list[Path]:
    source = SOURCE_DIR / "SocratesModem.c"
    if not source.is_file():
        raise BuildError(f"driver source is missing: {source}")
    headers = sorted(SOURCE_DIR.glob("*.h"))
    files = [source, *headers]
    for path in files:
        if path.is_symlink() or not path.is_file() or path.parent != SOURCE_DIR:
            raise BuildError(f"invalid source path: {path}")
    return files


def verify_arm64_driver(path: Path) -> dict[str, object]:
    """Return PE evidence or raise if path is not an ARM64 native driver."""
    data = path.read_bytes()
    if len(data) < 0x100 or data[:2] != b"MZ":
        raise BuildError("artifact is not an MZ executable")
    pe_offset = struct.unpack_from("<I", data, 0x3C)[0]
    if pe_offset > len(data) - 92 or data[pe_offset : pe_offset + 4] != b"PE\0\0":
        raise BuildError("artifact has no valid PE signature")
    machine = struct.unpack_from("<H", data, pe_offset + 4)[0]
    optional = pe_offset + 24
    magic = struct.unpack_from("<H", data, optional)[0]
    subsystem = struct.unpack_from("<H", data, optional + 68)[0]
    if machine != 0xAA64 or magic != 0x20B or subsystem != 1:
        raise BuildError(
            f"unexpected PE target: machine=0x{machine:04x}, "
            f"magic=0x{magic:04x}, subsystem={subsystem}"
        )
    return {
        "path": path.name,
        "bytes": len(data),
        "sha256": _sha256(path),
        "machine": "ARM64 (0xAA64)",
        "format": "PE32+",
        "subsystem": "NATIVE (1)",
        "signed": False,
    }


def _normalize_coff_timestamp(path: Path) -> None:
    """Remove the only non-deterministic field emitted by the shared builder."""
    data = bytearray(path.read_bytes())
    if len(data) < 0x100 or data[:2] != b"MZ":
        raise BuildError("artifact is not an MZ executable")
    pe_offset = struct.unpack_from("<I", data, 0x3C)[0]
    if pe_offset > len(data) - 12 or data[pe_offset : pe_offset + 4] != b"PE\0\0":
        raise BuildError("artifact has no valid PE signature")
    data[pe_offset + 8 : pe_offset + 12] = b"\0\0\0\0"
    path.write_bytes(data)


def build(output: Path) -> Path:
    files = _source_files()
    output.mkdir(parents=True, exist_ok=True)
    if output.is_symlink() or not output.is_dir():
        raise BuildError(f"invalid output directory: {output}")

    vm = _load_vm_exec()
    token = uuid.uuid4().hex
    remote = f"{REMOTE_ROOT}/{token}"
    if not token.isalnum() or len(token) != 32:
        raise BuildError("invalid build token")
    quote = shlex.quote
    if vm.run_cmd(
        f"mkdir -p {quote(remote + '/src')} {quote(remote + '/out')}"
    ) != 0:
        raise BuildError("failed to create isolated VM build directory")

    try:
        for path in files:
            vm.upload(str(path), f"{remote}/src/{path.name}")

        command = [
            "python3",
            REMOTE_BUILDER,
            "--name",
            "SocratesModem",
            "--src",
            f"{remote}/src/SocratesModem.c",
            "--include",
            f"{remote}/src",
            "--import-lib",
            "ntoskrnl.exe:MmGetPhysicalMemoryRangesEx2,ExFreePool,ZwOpenKey,ZwSetValueKey,MmMapIoSpaceEx,ExCreateCallback,ObfDereferenceObject",
            "--out-dir",
            f"{remote}/out",
            "--no-sign",
        ]
        if vm.run_cmd(" ".join(quote(item) for item in command), timeout=600) != 0:
            raise BuildError("Windows ARM64 driver build failed")

        artifact = output / "SocratesModem.sys"
        vm.download(f"{remote}/out/pkg/SocratesModem.sys", str(artifact))
        _normalize_coff_timestamp(artifact)
        evidence = verify_arm64_driver(artifact)
        evidence["sources"] = {
            path.name: _sha256(path) for path in sorted(files, key=lambda item: item.name)
        }
        report = output / "build-report.json"
        report.write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf-8")
        return artifact
    finally:
        # token is generated locally and restricted to lowercase hexadecimal.
        vm.run_cmd(f"rm -rf -- {quote(remote)}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out-dir", type=Path, default=DEFAULT_OUTPUT)
    args = parser.parse_args()
    try:
        artifact = build(args.out_dir.resolve())
        evidence = verify_arm64_driver(artifact)
    except (BuildError, OSError) as error:
        parser.error(str(error))
    print(
        f"Built unsigned {evidence['machine']} {evidence['subsystem']} "
        f"{artifact} ({evidence['bytes']} bytes, SHA-256 {evidence['sha256']})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

"""Build and sign SocratesMpssBringup.sys (v15 controlled one-shot MPSS bring-up)."""

from __future__ import annotations

import hashlib
import json
import pathlib
import secrets
import shlex
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[4]
SRC_DIR = pathlib.Path(__file__).resolve().parents[1] / "src"
OUT_DIR = ROOT / "out" / "SocratesModem" / "bringup-v15"
PFX_PATH = ROOT / "out" / "socrates_test.pfx"
SIGNTOOL = r"C:\Program Files (x86)\Windows Kits\10\bin\10.0.22621.0\x64\signtool.exe"
sys.path.insert(0, str(ROOT / "src" / "socrates" / "SocratesModem" / "tools"))
import build_driver  # type: ignore  # noqa: E402

REMOTE_BUILDER = build_driver.REMOTE_BUILDER
REMOTE_ROOT = build_driver.REMOTE_ROOT


def main() -> int:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    files = sorted(p for p in SRC_DIR.iterdir() if p.is_file() and p.suffix in {".c", ".h"})
    token = secrets.token_hex(16)
    remote = f"{REMOTE_ROOT}/{token}"
    quote = shlex.quote

    vm = build_driver._load_vm_exec()
    if vm.run_cmd(f"mkdir -p {quote(remote + '/src')} {quote(remote + '/out')}") != 0:
        raise RuntimeError("failed to create VM build dir")
    try:
        for p in files:
            vm.upload(str(p), f"{remote}/src/{p.name}")

        imports = ",".join([
            "MmGetPhysicalMemoryRangesEx2",
            "ExFreePool",
            "ZwOpenKey",
            "ZwSetValueKey",
            "MmMapIoSpaceEx",
            "ExCreateCallback",
            "ExRegisterCallback",
            "ExUnregisterCallback",
            "ObfDereferenceObject",
            "ZwCreateFile",
            "ZwReadFile",
            "ZwWriteFile",
            "ZwFlushBuffersFile",
            "KeStallExecutionProcessor",
            "KeDelayExecutionThread",
        ])
        cmd = [
            "python3",
            REMOTE_BUILDER,
            "--name",
            "SocratesMpssBringup",
            "--src",
            f"{remote}/src/SocratesMpssBringup.c",
            "--include",
            f"{remote}/src",
            "--import-lib",
            f"ntoskrnl.exe:{imports}",
            "--out-dir",
            f"{remote}/out",
            "--no-sign",
        ]
        if vm.run_cmd(" ".join(quote(c) for c in cmd), timeout=600) != 0:
            raise RuntimeError("SocratesMpssBringup.sys build failed")

        artifact = OUT_DIR / "SocratesMpssBringup.sys"
        vm.download(f"{remote}/out/pkg/SocratesMpssBringup.sys", str(artifact))
        build_driver._normalize_coff_timestamp(artifact)
        ev = build_driver.verify_arm64_driver(artifact)

        subprocess.run(
            [SIGNTOOL, "sign", "/fd", "SHA256", "/f", str(PFX_PATH), "/p", "123456", str(artifact)],
            check=True,
        )
        signed_sha = hashlib.sha256(artifact.read_bytes()).hexdigest().upper()
        ev["signed_sha256"] = signed_sha
        (OUT_DIR / "build-report.json").write_text(json.dumps(ev, indent=2) + "\n", encoding="utf-8")
        print(f"BUILT & SIGNED {artifact} ({artifact.stat().st_size} B, SHA-256 {signed_sha})")
        return 0
    finally:
        vm.run_cmd(f"rm -rf -- {quote(remote)}")


if __name__ == "__main__":
    raise SystemExit(main())

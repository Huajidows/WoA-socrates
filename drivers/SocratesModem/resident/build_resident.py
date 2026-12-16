# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build and test-sign persistent resident SocratesModem.sys on the WDK build VM."""

from __future__ import annotations

import hashlib
import os
import pathlib
import struct
import subprocess
import sys
import tarfile
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[3]
MODEM_DIR = ROOT / "src" / "socrates" / "SocratesModem"
RESIDENT_DIR = MODEM_DIR / "resident"
SRC_DIR = MODEM_DIR / "src"
OUT_DIR = ROOT / "out" / "SocratesModem" / "resident"

VM_HOST = os.environ.get("WOA_BUILD_VM", "vm@wdk-build-vm")
VM_BUILD_DIR = "/home/vm/k60pro-woa/modem_resident_build"

HEADERS = [
    SRC_DIR / "radio_smem.h",
    SRC_DIR / "radio_items.h",
    SRC_DIR / "radio_smp2p.h",
    SRC_DIR / "radio_scm.h",
    SRC_DIR / "radio_pas.h",
    SRC_DIR / "radio_mdt.h",
    SRC_DIR / "radio_nv.h",
    SRC_DIR / "radio_qmi_ro.h",
    RESIDENT_DIR / "socrates_modem_ioctl.h",
    RESIDENT_DIR / "socrates_net_bridge.h",
    RESIDENT_DIR / "socrates_ipa.h",
    RESIDENT_DIR / "socrates_mbim.h",
]
SOURCES = [
    RESIDENT_DIR / "SocratesModemDrv.c",
    RESIDENT_DIR / "SocratesNetDrv.c",
    RESIDENT_DIR / "SocratesNet.inf",
    RESIDENT_DIR / "make_net_cat.py",
]

BUILD_SH = r"""#!/usr/bin/env bash
set -euo pipefail
cd /home/vm/k60pro-woa/modem_resident_build
rm -rf src out
mkdir -p src out
tar -xzf src.tar.gz -C src

WDK="$HOME/.winsheng_wdk/c"
VER="$(ls "$WDK/Include" | grep '^10\.' | head -n 1)"
CC="$(command -v clang-18 || command -v clang)"
LLD="$(command -v lld-link-18 || command -v lld-link)"
OSSL="$(command -v osslsigncode)"
CERT_DIR="/home/vm/k60pro-woa/wave1_build/cert"
ASM_SRC="/home/vm/k60pro-woa/audio_build/src/src/scm_arm64.S"

COMMON=(
  --target=aarch64-pc-windows-msvc
  -ivfsoverlay /home/vm/.winsheng_wdk/wdk_vfs.json
  -fms-extensions -fms-compatibility -fms-compatibility-version=19.38
  -D_ARM64_=1 -DARM64=1 -D_WIN64=1 -D_KERNEL_MODE=1 -DWINNT=1
  -D_WIN32_WINNT=0x0A00 -DNTDDI_VERSION=0x0A00000F
  -DPOOL_ZERO_DOWN_LEVEL_SUPPORT=1
  -ffreestanding -fno-builtin -fno-stack-protector -mno-stack-arg-probe
  -O2 -Wall -Wextra
  -Wno-unknown-pragmas -Wno-microsoft-anon-tag -Wno-pragma-pack
  -Wno-missing-field-initializers -Wno-unused-parameter -Wno-unused-function
  -Wno-ignored-attributes -Wno-incompatible-pointer-types-discards-qualifiers
  -Wno-sign-compare
  -I"src"
  -isystem "$WDK/Include/$VER/km"
  -isystem "$WDK/Include/$VER/shared"
  -isystem "$WDK/Include/$VER/km/crt"
)

echo "  CC  SocratesModemDrv.c"
"$CC" "${COMMON[@]}" -c "src/SocratesModemDrv.c" -o "out/SocratesModemDrv.obj"

echo "  AS  scm_arm64.S"
"$CC" --target=aarch64-pc-windows-msvc -c "$ASM_SRC" -o "out/scm_arm64.obj"

echo "  LD  SocratesModem_unsigned.sys"
"$LLD" /NOLOGO /DRIVER /SUBSYSTEM:NATIVE,10.00 /OSVERSION:10.0 \
  /BASE:0x1C0000000 /DYNAMICBASE /HIGHENTROPYVA /FIXED:NO /NXCOMPAT \
  /TSAWARE:NO /INTEGRITYCHECK /INCREMENTAL:NO /MERGE:.rdata=.text \
  /ENTRY:DriverEntry \
  /OUT:"out/SocratesModem_unsigned.sys" \
  "out/SocratesModemDrv.obj" "out/scm_arm64.obj" \
  "$WDK/Lib/$VER/km/arm64/ntoskrnl.lib" \
  "$WDK/Lib/$VER/km/arm64/hal.lib" \
  "$WDK/Lib/$VER/km/arm64/libcntpr.lib" \
  "$WDK/Lib/$VER/km/arm64/bufferoverflowfastfailk.lib"

rm -f "out/SocratesModem.sys"
"$OSSL" sign -certs "$CERT_DIR/winsheng_test.pem" -key "$CERT_DIR/winsheng_test.key" \
  -h sha256 -n "Redmi K60 Pro Snapdragon X70 5G Baseband Driver" \
  -in "out/SocratesModem_unsigned.sys" -out "out/SocratesModem.sys"

NET_FLAGS=(
  "${COMMON[@]}"
  -ivfsoverlay /home/vm/.winsheng_wdk/wdf_vfs.json
  -DKMDF_VERSION_MAJOR=1 -DKMDF_VERSION_MINOR=33
  -DNET_VERSION_MAJOR=2 -DNET_VERSION_MINOR=4
  -DMBB_VERSION_MAJOR=1 -DMBB_VERSION_MINOR=0
  -isystem "$WDK/Include/wdf/kmdf/1.33"
  -isystem "$WDK/Include/$VER/km/netcx/kmdf/adapter/2.4"
  -isystem "$WDK/Include/$VER/shared/netcx/shared/1.0"
  -isystem "$WDK/Include/$VER/km/mbbcx/1.0"
)

echo "  CC  SocratesNetDrv.c (KMDF 1.33 + NetAdapterCx 2.4 + MbbCx 1.0)"
"$CC" "${NET_FLAGS[@]}" -c "src/SocratesNetDrv.c" -o "out/SocratesNetDrv.obj"

echo "  LD  SocratesNet_unsigned.sys"
"$LLD" /NOLOGO /DRIVER /SUBSYSTEM:NATIVE,10.00 /OSVERSION:10.0 \
  /BASE:0x1C0000000 /DYNAMICBASE /HIGHENTROPYVA /FIXED:NO /NXCOMPAT \
  /TSAWARE:NO /INTEGRITYCHECK /INCREMENTAL:NO /MERGE:.rdata=.text \
  /ENTRY:FxDriverEntry \
  /LIBPATH:"$WDK/Lib/$VER/km/arm64" \
  /LIBPATH:"$WDK/Lib/wdf/kmdf/ARM64/1.33" \
  /OUT:"out/SocratesNet_unsigned.sys" \
  "out/SocratesNetDrv.obj" \
  "$WDK/Lib/wdf/kmdf/ARM64/1.33/wdfdriverentry.lib" \
  "$WDK/Lib/wdf/kmdf/ARM64/1.33/wdfldr.lib" \
  "$WDK/Lib/$VER/km/ARM64/netcx/kmdf/adapter/2.4/netadaptercxstub.lib" \
  "$WDK/Lib/$VER/km/ARM64/mbbcx/1.0/mbbcxstub.lib" \
  "$WDK/Lib/$VER/km/arm64/ntoskrnl.lib" \
  "$WDK/Lib/$VER/km/arm64/hal.lib" \
  "$WDK/Lib/$VER/km/arm64/libcntpr.lib" \
  "$WDK/Lib/$VER/km/arm64/bufferoverflowfastfailk.lib"

rm -f "out/SocratesNet.sys"
"$OSSL" sign -certs "$CERT_DIR/winsheng_test.pem" -key "$CERT_DIR/winsheng_test.key" \
  -h sha256 -n "Redmi K60 Pro 5G Cellular MBBCx Driver" \
  -in "out/SocratesNet_unsigned.sys" -out "out/SocratesNet.sys"

mkdir -p out/net_pkg
cp "src/SocratesNet.inf" "out/SocratesNet.sys" out/net_pkg/
python3 "src/make_net_cat.py" out/net_pkg out/SocratesNet.cat "$CERT_DIR/winsheng_test.pem" "$CERT_DIR/winsheng_test.key"

python3 - "out/SocratesModem.sys" "out/SocratesNet.sys" << 'PY'
import sys, struct, hashlib
for p in sys.argv[1:]:
    d = open(p, "rb").read()
    pe = struct.unpack_from("<I", d, 0x3c)[0]
    mach = struct.unpack_from("<H", d, pe+4)[0]
    sub = struct.unpack_from("<H", d, pe+24+68)[0]
    dllc = struct.unpack_from("<H", d, pe+24+70)[0]
    print(f"[OK] {p}: {len(d):,} B | mach=0x{mach:04x} sub={sub} dllc=0x{dllc:04x} | sha256={hashlib.sha256(d).hexdigest()}")
    assert mach == 0xaa64 and sub == 1 and dllc == 0x01e0
PY
"""


def run(cmd: list[str]) -> None:
    print(">>", " ".join(cmd), flush=True)
    subprocess.run(cmd, check=True)


def main() -> int:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as td:
        td_path = pathlib.Path(td)
        tar_path = td_path / "src.tar.gz"
        with tarfile.open(tar_path, "w:gz") as tf:
            for p in HEADERS + SOURCES:
                assert p.is_file(), f"Missing {p}"
                tf.add(p, arcname=p.name)
        sh_path = td_path / "build.sh"
        sh_path.write_text(BUILD_SH.replace("\r\n", "\n"), encoding="utf-8", newline="\n")

        run(["ssh", VM_HOST, f"mkdir -p {VM_BUILD_DIR}"])
        run(["scp", "-q", str(tar_path), str(sh_path), f"{VM_HOST}:{VM_BUILD_DIR}/"])
        run(["ssh", VM_HOST, f"chmod +x {VM_BUILD_DIR}/build.sh && {VM_BUILD_DIR}/build.sh"])

        for fname in ("SocratesModem.sys", "SocratesNet.sys"):
            out_sys = OUT_DIR / fname
            run(["scp", "-q", f"{VM_HOST}:{VM_BUILD_DIR}/out/{fname}", str(out_sys)])
            data = out_sys.read_bytes()
            pe = struct.unpack_from("<I", data, 0x3C)[0]
            mach = struct.unpack_from("<H", data, pe + 4)[0]
            sub = struct.unpack_from("<H", data, pe + 24 + 68)[0]
            dllc = struct.unpack_from("<H", data, pe + 24 + 70)[0]
            sha = hashlib.sha256(data).hexdigest()
            print(f"LOCAL OK: {out_sys} ({len(data):,} B) mach=0x{mach:04x} sub={sub} dllc=0x{dllc:04x} sha256={sha}")
    inf_src = RESIDENT_DIR / "SocratesNet.inf"
    if inf_src.is_file():
        (OUT_DIR / "SocratesNet.inf").write_bytes(inf_src.read_bytes())
    run(["scp", "-q", f"{VM_HOST}:{VM_BUILD_DIR}/out/SocratesNet.cat", str(OUT_DIR / "SocratesNet.cat")])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

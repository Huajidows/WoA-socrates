"""Run inside the Socrates VM. Create a disposable Windows-only v06 build."""
import gzip
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import zlib

ROOT = Path("/home/vm/k60pro-woa")
OUT = ROOT / "out_socrates"
PBM = "Silicon/Qualcomm/QcomPkg/Library/PlatformBootManagerLib/PlatformBootManager.c"
AML = "Platforms/Xiaomi/shengPkg/AcpiTables/SSDT_Sheng.aml"
BOOT = r"""
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiLib.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/UfsHostController.h>

STATIC VOID
ShengTryBootFromAllFs (VOID)
{
  EFI_HANDLE *Handles = NULL;
  UINTN Count = 0;
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEdkiiUfsHostControllerProtocolGuid, NULL, &Count, &Handles))) {
    for (UINTN I = 0; I < Count; I++) {
      gBS->ConnectController (Handles[I], NULL, NULL, TRUE);
    }
    FreePool (Handles);
  }
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles))) {
    return;
  }
  CHAR16 Path[] = L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi";
  for (UINTN I = 0; I < Count; I++) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
    EFI_FILE_PROTOCOL *Root, *File;
    EFI_HANDLE Image = NULL;
    if (EFI_ERROR (gBS->HandleProtocol (Handles[I], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs)) ||
        EFI_ERROR (Fs->OpenVolume (Fs, &Root))) {
      continue;
    }
    EFI_STATUS Status = Root->Open (Root, &File, Path, EFI_FILE_MODE_READ, 0);
    Root->Close (Root);
    if (EFI_ERROR (Status)) {
      continue;
    }
    File->Close (File);
    EFI_DEVICE_PATH_PROTOCOL *Dp = FileDevicePath (Handles[I], Path);
    if (Dp == NULL) {
      continue;
    }
    EfiSignalEventReadyToBoot ();
    Status = gBS->LoadImage (TRUE, gImageHandle, Dp, NULL, 0, &Image);
    FreePool (Dp);
    if (!EFI_ERROR (Status)) {
      gBS->StartImage (Image, NULL, NULL);
      break;
    }
  }
  FreePool (Handles);
}
"""

def require(ok, message):
    if not ok:
        raise ValueError(message)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def pack(fd):
    base = (OUT / "UEFI-socrates-v0.2.img").read_bytes()
    require(digest(base) == "63800bfcec59f625bbda070ac163a4077b5c60d622b451c45dd7fbe97cc6c90a", "template")
    old = (OUT / "SILICIUM_UEFI_socrates_v02.fd").read_bytes()
    require(len(fd) == len(old) == 0x300000, "FD size")
    dec = zlib.decompressobj(31)
    raw = dec.decompress(base[4096:4096+struct.unpack_from("<I", base, 8)[0]])
    require(dec.eof and raw.endswith(old), "v02 FD")
    shim, dtb = raw[:-len(old)], dec.unused_data
    require(shim[56:60] == b"ARM\x64" and b"SHKYDB01" not in shim, "shim")
    require(dtb == (OUT / "socrates_abl.dtb").read_bytes() and b"socrates" in dtb, "DTB")
    payload = gzip.compress(shim + fd, mtime=0) + dtb
    header = bytearray(base[:4096])
    struct.pack_into("<I", header, 8, len(payload))
    check = zlib.decompressobj(31)
    require(check.decompress(payload) == shim + fd and check.eof and check.unused_data == dtb, "payload")
    return bytes(header) + payload + bytes(-len(payload) % 4096)


def main():
    dest = Path(__file__).resolve().parent
    with tempfile.TemporaryDirectory(prefix="win06-", dir=dest) as tmp:
        work = Path(tmp) / "uefi-src"
        shutil.copytree(ROOT / "uefi-src", work, symlinks=True,
                        ignore=lambda p, names: {"Build", "Mu-sheng.img"} if Path(p) == ROOT / "uefi-src" else set())
        # The copied v06 tree already contains the configured submodules.
        # Use build_uefi.py's prepared-environment path without old binaries.
        (work / "Build").mkdir()
        src = work / PBM
        require(src.resolve().is_relative_to(work) and digest(src.read_bytes()) ==
                "3d59381c316cc0b589a6bb0f6afa79cb683273919d71cd32c7034e390d35c41d", "source version")
        aml = (work / AML).read_bytes()
        require(digest(aml) == "2453620c0568fcbc2f69c0189b93051316f4d41cfbbd0e12408ca9468878b47a" and
                sum(aml) % 256 == 0 and all(x in aml for x in (b"SHNG0001", b"SHNG0002", b"SHNG0003")), "SSDT")
        prefix, body = src.read_text().split("/* SHENG_AB_START */")
        _, suffix = body.split("/* SHENG_AB_END */")
        src.write_text(prefix + BOOT + suffix)
        env = dict(os.environ, CLANGPDB_AARCH64_PREFIX="aarch64-linux-gnu-",
                   PATH=str(ROOT / ".venv/bin") + ":" + os.environ["PATH"])
        with (dest / "build.log").open("w") as log:
            subprocess.run([str(ROOT / ".venv/bin/python3"), "./build_uefi.py", "-d", "sheng", "-r", "DEBUG"],
                           cwd=work, env=env, stdout=log, stderr=subprocess.STDOUT, check=True)
        fd_path, = (work / "Build/shengPkg").rglob("*.fd")
        fd = fd_path.read_bytes()
        require(aml in fd or any(aml in f.read_bytes() for f in fd_path.parent.rglob("*.ffs")), "ACPI inclusion")
        image = pack(fd)
        for ext, data in (("fd", fd), ("img", image)):
            path = dest / ("UEFI-socrates-v0.6-windows." + ext)
            path.write_bytes(data)
            print(path, len(data), digest(data))


if __name__ == "__main__":
    main()

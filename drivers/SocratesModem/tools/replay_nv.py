"""Replay verified radio NV backup images through the host isolation harness.

The backup directory is read only. Images are verified before and after replay
so a changing source can never be reported as a successful run.
"""

from __future__ import annotations

import argparse
import hashlib
from pathlib import Path
import subprocess
import tempfile


PARTITIONS = (
    ("modemst1.img", 8 * 1024 * 1024),
    ("modemst2.img", 8 * 1024 * 1024),
    ("fsg.img", 8 * 1024 * 1024),
    ("fsc.img", 1 * 1024 * 1024),
)
MODULE = Path(__file__).resolve().parents[1]


class BackupError(ValueError):
    """The input cannot be treated as a trusted NV backup."""


def _digest(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _manifest(backup: Path) -> dict[str, str]:
    path = backup / "SHA256SUMS"
    try:
        lines = path.read_text(encoding="ascii").splitlines()
    except (OSError, UnicodeError) as error:
        raise BackupError("cannot read SHA256SUMS") from error
    entries: dict[str, str] = {}
    for number, line in enumerate(lines, 1):
        fields = line.split("  ", 1)
        if len(fields) != 2 or len(fields[0]) != 64:
            raise BackupError(f"invalid SHA256SUMS line {number}")
        value, name = fields
        try:
            int(value, 16)
        except ValueError as error:
            raise BackupError(f"invalid hash on SHA256SUMS line {number}") from error
        if not name or Path(name).name != name or name in entries:
            raise BackupError(f"invalid or duplicate name on SHA256SUMS line {number}")
        entries[name] = value.lower()
    return entries


def verify_backup(backup: Path) -> dict[str, str]:
    """Verify all required files and return their current SHA-256 values."""
    if not backup.is_dir():
        raise BackupError("backup is not a directory")
    entries = _manifest(backup)
    verified: dict[str, str] = {}
    for name, expected_size in PARTITIONS:
        path = backup / name
        try:
            stat = path.lstat()
        except OSError as error:
            raise BackupError(f"cannot stat {name}") from error
        if path.is_symlink() or not path.is_file():
            raise BackupError(f"{name} is not a regular file")
        if stat.st_size != expected_size:
            raise BackupError(
                f"{name} has size {stat.st_size}, expected {expected_size}"
            )
        if name not in entries:
            raise BackupError(f"{name} is missing from SHA256SUMS")
        actual = _digest(path)
        if actual != entries[name]:
            raise BackupError(f"{name} SHA-256 mismatch")
        verified[name] = actual
    return verified


def _compile_harness(directory: Path, gcc: str) -> Path:
    source = MODULE / "tests" / "replay_nv.c"
    if not source.is_file():
        raise BackupError(f"missing host harness: {source}")
    executable = directory / "replay_nv.exe"
    command = [
        gcc,
        "-std=c11",
        "-Wall",
        "-Wextra",
        "-Werror",
        str(source),
        "-o",
        str(executable),
    ]
    try:
        subprocess.run(command, check=True)
    except (OSError, subprocess.CalledProcessError) as error:
        raise BackupError("failed to compile host isolation harness") from error
    return executable


def _stream(backup: Path, executable: Path) -> None:
    process = subprocess.Popen(
        [str(executable)],
        stdin=subprocess.PIPE,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    assert process.stdin is not None
    try:
        for name, _ in PARTITIONS:
            with (backup / name).open("rb") as source:
                for chunk in iter(lambda: source.read(1024 * 1024), b""):
                    process.stdin.write(chunk)
        process.stdin.close()
    except (OSError, BrokenPipeError) as error:
        process.kill()
        process.wait()
        raise BackupError("host isolation harness rejected input") from error
    if process.wait() != 0:
        raise BackupError("host isolation harness failed")


def replay(backup: Path, gcc: str = "gcc") -> None:
    before = verify_backup(backup)
    with tempfile.TemporaryDirectory(prefix="socrates-nv-replay-") as temporary:
        executable = _compile_harness(Path(temporary), gcc)
        _stream(backup, executable)
    after = verify_backup(backup)
    if after != before:
        raise BackupError("backup changed during replay")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("backup", type=Path)
    parser.add_argument("--gcc", default="gcc")
    args = parser.parse_args()
    try:
        replay(args.backup.resolve(), args.gcc)
    except BackupError as error:
        parser.error(str(error))
    print("NV replay passed; source backup unchanged")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

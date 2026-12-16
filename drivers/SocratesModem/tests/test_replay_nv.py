import hashlib
import importlib.util
from pathlib import Path
import tempfile
import unittest
from unittest import mock


MODULE = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "replay_nv", MODULE / "tools" / "replay_nv.py"
)
replay_nv = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(replay_nv)


class ReplayNvTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.backup = Path(temporary.name)
        self.parts = (("one.img", 17), ("two.img", 31))
        self.patch = mock.patch.object(replay_nv, "PARTITIONS", self.parts)
        self.patch.start()
        self.addCleanup(self.patch.stop)

    def create_backup(self):
        lines = []
        for index, (name, size) in enumerate(self.parts, 1):
            data = bytes([index]) * size
            (self.backup / name).write_bytes(data)
            lines.append(f"{hashlib.sha256(data).hexdigest()}  {name}\n")
        (self.backup / "SHA256SUMS").write_text("".join(lines), encoding="ascii")

    def test_verifies_valid_backup_without_writes(self):
        self.create_backup()
        before = {item.name: item.read_bytes() for item in self.backup.iterdir()}
        result = replay_nv.verify_backup(self.backup)
        after = {item.name: item.read_bytes() for item in self.backup.iterdir()}
        self.assertEqual(set(result), {"one.img", "two.img"})
        self.assertEqual(before, after)

    def test_rejects_wrong_size(self):
        self.create_backup()
        (self.backup / "one.img").write_bytes(b"x")
        with self.assertRaisesRegex(replay_nv.BackupError, "size"):
            replay_nv.verify_backup(self.backup)

    def test_rejects_wrong_hash(self):
        self.create_backup()
        data = bytearray((self.backup / "two.img").read_bytes())
        data[0] ^= 1
        (self.backup / "two.img").write_bytes(data)
        with self.assertRaisesRegex(replay_nv.BackupError, "SHA-256 mismatch"):
            replay_nv.verify_backup(self.backup)

    def test_rejects_duplicate_manifest_entry(self):
        self.create_backup()
        manifest = self.backup / "SHA256SUMS"
        manifest.write_text(
            manifest.read_text(encoding="ascii")
            + manifest.read_text(encoding="ascii").splitlines(True)[0],
            encoding="ascii",
        )
        with self.assertRaisesRegex(replay_nv.BackupError, "duplicate"):
            replay_nv.verify_backup(self.backup)


if __name__ == "__main__":
    unittest.main()

from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import capture_provider as provider


class ProviderTests(unittest.TestCase):
    def test_wrong_target(self):
        with patch.object(provider.android, "_adb") as adb:
            with self.assertRaises(provider.android.CaptureError):
                provider.capture(Path("adb"), "other")
            adb.assert_not_called()

    def test_invalid_endpoint(self):
        with patch.object(provider.android, "_adb") as adb:
            for endpoint in ("", "other", "192.0.2.1:0", "192.0.2.1:65536", "256.0.2.1:5555"):
                with self.subTest(endpoint=endpoint), self.assertRaises(provider.android.CaptureError):
                    provider.capture(Path("adb"), endpoint=endpoint)
            adb.assert_not_called()

    def test_wireless_wrong_identity_before_root(self):
        for props in (["other"], ["socrates", "other"]):
            with patch.object(provider.android, "_adb", side_effect=props), \
                    patch.object(provider.android, "_shell") as shell:
                with self.assertRaises(provider.android.CaptureError):
                    provider.capture(Path("adb"), endpoint="192.0.2.1:5555")
                shell.assert_not_called()

    def test_transport(self):
        for endpoint in (None, "192.0.2.1:5555"):
            def run(adb, target, args):
                if args[0] == "pull":
                    Path(args[-1]).touch()
                    return ""
                return {"ro.product.device": "socrates", "ro.serialno": provider.SERIAL}[args[-1]]

            record = {"sha256": "a"*64, "dependencies": ["secure_buffer"]}
            with tempfile.TemporaryDirectory() as tmp, patch.object(provider, "OUT", Path(tmp)), \
                    patch.object(provider.android, "_adb", side_effect=run) as adb, \
                    patch.object(provider.android, "_shell", side_effect=["0", "a"*64, "a"*64]) as shell, \
                    patch.object(provider.android, "_raw", return_value=b"note") as raw, \
                    patch.object(provider, "verify", return_value=record):
                result = provider.capture(Path("adb"), endpoint=endpoint)
                self.assertEqual(set(result), {"msm_sharedmem", "secure_buffer"})
                for mock in (adb, shell, raw):
                    self.assertEqual({c.args[1] for c in mock.call_args_list}, {endpoint or provider.SERIAL})

    def test_truncated_note(self):
        with self.assertRaises(provider.android.CaptureError):
            provider.note_id(struct.pack("<III", 4, 20, 3) + b"GNU\0short")

    def test_metadata(self):
        path = Path(__file__)
        digest = provider.hashlib.sha256(path.read_bytes()).hexdigest()
        with patch.object(provider.subprocess, "run") as readelf:
            readelf.return_value.stdout = "Build ID: 12ab\ndepends=secure_buffer\n"
            note = struct.pack("<III", 4, 2, 3) + b"GNU\0\x12\xab"
            self.assertTrue(provider.verify(path, digest, note)["running_build_verified"])
            self.assertFalse(provider.verify(path, digest, None)["running_build_verified"])
            with self.assertRaises(provider.android.CaptureError):
                provider.verify(path, digest, note[:-1] + b"\0")
            with self.assertRaises(provider.android.CaptureError):
                provider.verify(path, "0"*64, note)

    @staticmethod
    def _make_cpio(entries):
        out = bytearray()
        for name, data in [*entries, ("TRAILER!!!", b"")]:
            raw_name = name.encode("utf-8") + b"\0"
            hdr = (
                "070701"
                + "00000000"  # ino
                + "000081a4"  # mode
                + "00000000"  # uid
                + "00000000"  # gid
                + "00000001"  # nlink
                + "00000000"  # mtime
                + f"{len(data):08x}"
                + "00000000" * 4
                + f"{len(raw_name):08x}"
                + "00000000"
            ).encode("ascii")
            out.extend(hdr)
            out.extend(raw_name)
            while len(out) % 4:
                out.append(0)
            out.extend(data)
            while len(out) % 4:
                out.append(0)
        return bytes(out)

    @staticmethod
    def _make_vendor_boot_header(magic=b"VNDRBOOT", version=4, page_size=4096, ramdisk_size=123456):
        hdr = bytearray(4096)
        hdr[:len(magic)] = magic
        struct.pack_into("<5I", hdr, 8, version, page_size, 0, 0, ramdisk_size)
        return bytes(hdr)

    def test_vendor_boot_header_parsing(self):
        self.assertEqual(provider.parse_vendor_boot_header(self._make_vendor_boot_header()), (4096, 123456))
        self.assertEqual(provider.parse_vendor_boot_header(self._make_vendor_boot_header(version=3, page_size=2048)), (2048, 123456))
        for bad in (
            b"SHORT",
            self._make_vendor_boot_header(magic=b"ANDROID!"),
            self._make_vendor_boot_header(version=2),
            self._make_vendor_boot_header(page_size=3000),
            self._make_vendor_boot_header(ramdisk_size=0),
            self._make_vendor_boot_header(ramdisk_size=provider.MAX_RAMDISK_SIZE + 1),
        ):
            with self.assertRaises(provider.android.CaptureError):
                provider.parse_vendor_boot_header(bad)

    def test_extract_cpio_member(self):
        payload = b"\x7fELF\x02\x01\x01secure_buffer_payload"
        archive = self._make_cpio([
            ("lib/modules/other.ko", b"abc"),
            ("./lib/modules/secure_buffer.ko", payload),
        ])
        self.assertEqual(provider.extract_cpio_member(archive, "lib/modules/secure_buffer.ko"), payload)
        with self.assertRaises(provider.android.CaptureError):
            provider.extract_cpio_member(archive, "lib/modules/missing.ko")
        with self.assertRaises(provider.android.CaptureError):
            provider.extract_cpio_member(b"BADMAG" + archive[6:], "lib/modules/secure_buffer.ko")
        with self.assertRaises(provider.android.CaptureError):
            provider.extract_cpio_member(archive[:120], "lib/modules/secure_buffer.ko")

    def test_invalid_module_name_rejected(self):
        with patch.object(provider.android, "_adb") as adb:
            for bad in ("", "../evil", "a;id", "foo/bar"):
                with self.subTest(bad=bad), self.assertRaises(provider.android.CaptureError):
                    provider.capture(Path("adb"), modules=[bad])
            adb.assert_not_called()

    def test_vendor_boot_cpio_fallback(self):
        sb_bytes = b"\x7fELFsecure_buffer_bytes"
        scm_bytes = b"\x7fELFqcom_scm_bytes"
        sb_sha = provider.hashlib.sha256(sb_bytes).hexdigest()
        scm_sha = provider.hashlib.sha256(scm_bytes).hexdigest()
        sb_cpio = self._make_cpio([("lib/modules/secure_buffer.ko", sb_bytes)])
        scm_cpio = self._make_cpio([("lib/modules/qcom-scm.ko", scm_bytes)])
        hdr = self._make_vendor_boot_header(version=4, page_size=4096, ramdisk_size=30692059)
        endpoint = "192.0.2.1:5555"

        def run_adb(adb, target, args, binary=False):
            if args[:2] == ["shell", "getprop"]:
                return {
                    "ro.product.device": "socrates",
                    "ro.serialno": provider.SERIAL,
                    "ro.boot.slot_suffix": "_a",
                }[args[2]]
            if args[0] == "pull":
                Path(args[-1]).write_bytes(b"msm_bytes")
                return ""
            if args[0] == "exec-out":
                cmd = args[1]
                if "bs=4096 count=1" in cmd:
                    return hdr
                if "lib/modules/secure_buffer.ko" in cmd:
                    return sb_cpio
                if "lib/modules/qcom-scm.ko" in cmd:
                    return scm_cpio
            raise AssertionError(f"unexpected adb call: {args}")

        msm_sha = provider.hashlib.sha256(b"msm_bytes").hexdigest()

        def run_shell(adb, target, command):
            if command == "id -u":
                return "0"
            if command == "sha256sum /vendor_dlkm/lib/modules/msm_sharedmem.ko":
                return f"{msm_sha}  /vendor_dlkm/lib/modules/msm_sharedmem.ko"
            if command.startswith("sha256sum "):
                raise provider.android.CaptureError("missing")
            if "lib/modules/secure_buffer.ko" in command and "sha256sum" in command:
                return f"{sb_sha}  -"
            if "lib/modules/qcom-scm.ko" in command and "sha256sum" in command:
                return f"{scm_sha}  -"
            raise AssertionError(f"unexpected shell call: {command}")

        notes_seen = []

        def run_raw(adb, target, path):
            notes_seen.append(path)
            return struct.pack("<III", 4, 2, 3) + b"GNU\0\x12\xab"

        with tempfile.TemporaryDirectory() as tmp, patch.object(provider, "OUT", Path(tmp)), \
                patch.object(provider.android, "_adb", side_effect=run_adb) as adb_mock, \
                patch.object(provider.android, "_shell", side_effect=run_shell) as shell_mock, \
                patch.object(provider.android, "_raw", side_effect=run_raw) as raw_mock, \
                patch.object(provider.subprocess, "run") as readelf:
            readelf.return_value.stdout = "Build ID: 12ab\ndepends=secure_buffer\n"
            result = provider.capture(
                Path("adb"), endpoint=endpoint, modules=("msm_sharedmem", "secure_buffer", "qcom-scm")
            )
            self.assertEqual(set(result), {"msm_sharedmem", "secure_buffer", "qcom-scm"})
            self.assertEqual(result["msm_sharedmem"]["source"], "/vendor_dlkm/lib/modules/msm_sharedmem.ko")
            self.assertEqual(result["secure_buffer"]["source"], "/dev/block/by-name/vendor_boot_a:lib/modules/secure_buffer.ko")
            self.assertEqual(result["qcom-scm"]["source"], "/dev/block/by-name/vendor_boot_a:lib/modules/qcom-scm.ko")
            self.assertEqual(result["secure_buffer"]["sha256"], sb_sha)
            self.assertEqual(result["qcom-scm"]["sha256"], scm_sha)
            self.assertTrue(all(v["running_build_verified"] for v in result.values()))
            self.assertIn("/sys/module/qcom_scm/notes/.note.gnu.build-id", notes_seen)
            self.assertEqual((Path(tmp) / sb_sha / "secure_buffer.ko").read_bytes(), sb_bytes)
            self.assertEqual((Path(tmp) / scm_sha / "qcom-scm.ko").read_bytes(), scm_bytes)
            for mock in (adb_mock, shell_mock, raw_mock):
                self.assertEqual({c.args[1] for c in mock.call_args_list}, {endpoint})

    def test_vendor_boot_invalid_slot_rejected(self):
        def run_adb(adb, target, args, binary=False):
            if args[:2] == ["shell", "getprop"]:
                return {
                    "ro.product.device": "socrates",
                    "ro.serialno": provider.SERIAL,
                    "ro.boot.slot_suffix": "_a;id",
                }[args[2]]
            raise AssertionError(f"unexpected adb call: {args}")

        def run_shell(adb, target, command):
            if command == "id -u":
                return "0"
            raise provider.android.CaptureError("missing")

        with tempfile.TemporaryDirectory() as tmp, patch.object(provider, "OUT", Path(tmp)), \
                patch.object(provider.android, "_adb", side_effect=run_adb), \
                patch.object(provider.android, "_shell", side_effect=run_shell), \
                patch.object(provider.android, "_raw", return_value=None):
            with self.assertRaises(provider.android.CaptureError):
                provider.capture(Path("adb"), modules=("secure_buffer",))

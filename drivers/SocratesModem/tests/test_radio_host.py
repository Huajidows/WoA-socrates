import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def make_mdt(start=0x8000, second=0x9000, size=256, rel=0):
    buf = bytearray(52 + 4 * 32 + 16)
    buf[:7] = b"\x7fELF\x01\x01\x01"
    struct.pack_into("<I", buf, 28, 52)
    struct.pack_into("<HHH", buf, 40, 52, 32, 4)
    entries = [(0, 0, 180, 0, 7 << 24), (1, start, size, 4096, rel),
               (1, second, 0, 4096, rel), (0, 0, 16, 16, 2 << 24)]
    for i, (typ, addr, length, mem, flags) in enumerate(entries):
        struct.pack_into("<8I", buf, 52 + 32*i, typ, 0, 0, addr, length, mem, flags, 0)
    return buf


class RadioHost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.directory = Path(tmp.name)
        for source in [ROOT / "tools/plan.c", ROOT / "tests/test_radio_discovery.c",
                       ROOT / "tests/test_rmtfs.c", ROOT / "tests/test_radio_link.c",
                       ROOT / "tests/test_probe.c", ROOT / "tests/test_radio_ipcc.c",
                       ROOT / "tests/test_radio_smem.c", ROOT / "tests/test_radio_glink.c",
                       ROOT / "tests/test_radio_items.c", ROOT / "tests/test_radio_smp2p.c",
                       ROOT / "tests/test_transport.c", ROOT / "tests/test_radio_scm.c",
                       ROOT / "tests/test_radio_pas.c", ROOT / "tests/test_radio_qmi_ro.c"]:
            subprocess.run(["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic",
                            source, "-o", cls.directory / (source.stem + ".exe")], check=True)

    def verify(self, buf, valid=False):
        test = self.directory / "test.mdt"
        test.write_bytes(buf)
        result = subprocess.run([self.directory / "plan.exe", test, "32768", "8192"],
                                capture_output=True)
        self.assertEqual(result.returncode, 0 if valid else 1)
        if valid:
            self.assertIn(b"2 4096 0 4096", result.stdout)

    def test_discovery(self):
        subprocess.run([self.directory / "test_radio_discovery.exe"], check=True)

    def test_rmtfs(self):
        subprocess.run([self.directory / "test_rmtfs.exe"], check=True)

    def test_radio_link(self):
        subprocess.run([self.directory / "test_radio_link.exe"], check=True)

    def test_probe(self):
        subprocess.run([self.directory / "test_probe.exe"], check=True)

    def test_ipcc(self):
        subprocess.run([self.directory / "test_radio_ipcc.exe"], check=True)

    def test_smem(self):
        subprocess.run([self.directory / "test_radio_smem.exe"], check=True)

    def test_items(self):
        subprocess.run([self.directory / "test_radio_items.exe"], check=True)

    def test_smp2p(self):
        subprocess.run([self.directory / "test_radio_smp2p.exe"], check=True)

    def test_transport(self):
        subprocess.run([self.directory / "test_transport.exe"], check=True)

    def test_glink(self):
        subprocess.run([self.directory / "test_radio_glink.exe"], check=True)

    def test_scm(self):
        subprocess.run([self.directory / "test_radio_scm.exe"], check=True)

    def test_pas(self):
        subprocess.run([self.directory / "test_radio_pas.exe"], check=True)

    def test_qmi_ro(self):
        subprocess.run([self.directory / "test_radio_qmi_ro.exe"], check=True)

    def test_zero_fill_and_relocation(self):
        self.verify(make_mdt(), True)
        self.verify(make_mdt(0, 4096, rel=1 << 27), True)

    def test_bounds(self):
        for args in [dict(start=0), dict(second=0x9001), dict(second=0x8fff),
                     dict(size=4097), dict(second=0xfffffff0)]:
            with self.subTest(args=args):
                self.verify(make_mdt(**args))

    def test_metadata(self):
        for end in (0, 51, 179, 195):
            self.verify(make_mdt()[:end])
        for pos in (0, 4, 5, 28, 40, 42, 44, 68, 164):
            buf = make_mdt()
            buf[pos] ^= 1
            self.verify(buf)

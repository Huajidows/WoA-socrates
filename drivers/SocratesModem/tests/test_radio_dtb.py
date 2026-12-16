import importlib.util
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]
MODULE_PATH = Path(__file__).resolve().parents[1] / "tools" / "radio_dtb.py"
SPEC = importlib.util.spec_from_file_location("radio_dtb", MODULE_PATH)
radio_dtb = importlib.util.module_from_spec(SPEC)
assert SPEC.loader
SPEC.loader.exec_module(radio_dtb)


class SocratesRadioDtbTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.result = radio_dtb.inspect_dtb(ROOT / "uefi" / "fdt.dtb")

    def test_identifies_socrates(self):
        self.assertIn("socrates", self.result["model"].lower())
        self.assertIn("qcom,kalama", self.result["compatible"])

    def test_extracts_expected_reserved_regions(self):
        regions = {item["name"]: item for item in self.result["regions"]}
        expected = {
            "mpss_region@89800000": (0x8A800000, 0x10800000),
            "q6_mpss_dtb_region@9b000000": (0x9B000000, 0x80000),
            "ipa_fw_region@9b080000": (0x9B080000, 0x10000),
            "ipa_gsi_region@9b090000": (0x9B090000, 0xA000),
            "mpss_dsm_region@d4d00000": (0xD4D00000, 0x3300000),
        }
        for name, (base, size) in expected.items():
            self.assertEqual((regions[name]["base"], regions[name]["size"]), (base, size))
            self.assertTrue(regions[name]["no_map"])
        self.assertEqual(
            (regions["rmtfs"]["base"], regions["rmtfs"]["size"]),
            (0, 0x280000),
        )
        self.assertEqual(regions["rmtfs"]["address_kind"], "shared-memory-offset")

    def test_reports_rmtfs_and_no_reserved_memory_conflict(self):
        self.assertEqual(self.result["rmtfs_regions"], ["rmtfs"])
        self.assertEqual(self.result["conflicts"], [])

    def test_finds_modem_and_ipa_nodes(self):
        compatible = {
            value
            for node in self.result["radio_nodes"]
            for value in node["compatible"]
        }
        self.assertTrue(any("modem-pas" in value for value in compatible))
        self.assertTrue(any(value == "qcom,ipa" for value in compatible))
        rmtfs = next(node for node in self.result["radio_nodes"] if "rmtfs" in node["path"])
        self.assertEqual(rmtfs["registers"], [{"base": 0, "size": 0x280000}])

    def test_rejects_invalid_blob(self):
        with self.assertRaises(ValueError):
            radio_dtb._parse(b"not a device tree")


if __name__ == "__main__":
    unittest.main()

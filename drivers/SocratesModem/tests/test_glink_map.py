import importlib.util
from pathlib import Path
import sys
import unittest

MODULE = Path(__file__).resolve().parents[1]
ROOT = MODULE.parents[1]
sys.path.insert(0, str(MODULE / "tools"))
SPEC = importlib.util.spec_from_file_location("glink_map", MODULE / "tools" / "glink_map.py")
glink_map = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(glink_map)


class GlinkMapTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.result = glink_map.inspect_glink(ROOT / "uefi" / "fdt.dtb")

    def test_controllers(self):
        ipcc = self.result["controllers"]["ipcc"]
        self.assertEqual(ipcc["phandle"], 64)
        self.assertEqual(ipcc["registers"], [{"base": 0x408000, "size": 0x1000}])
        self.assertEqual(ipcc["parent_irq"], [0, 229, 4])
        smem = self.result["controllers"]["smem"]
        self.assertEqual(smem["memory_region"]["registers"], [{"base": 0x81D00000, "size": 0x200000}])
        self.assertEqual(smem["hwlocks"], [91, 3])

    def test_modem_edge(self):
        modem = self.result["modem"]
        self.assertEqual(modem["edge"]["remote_pid"], 1)
        self.assertEqual(modem["edge"]["transport"], "smem")
        self.assertEqual(modem["edge"]["mailbox"]["client"], 2)
        self.assertEqual(modem["edge"]["mailbox"]["signal"], 0)
        self.assertEqual(modem["edge"]["interrupt"]["cells"], [2, 0, 1])
        self.assertEqual(modem["qrtr"]["channels"], ["IPCRTR"])
        self.assertEqual(modem["qrtr"]["intents"], [
            {"size": 2048, "count": 5}, {"size": 8192, "count": 3}, {"size": 17408, "count": 2}
        ])
        self.assertTrue(modem["qrtr"]["low_latency"])
        self.assertEqual(modem["smp2p"]["smem_items"], [435, 428])

    def test_named_remoteproc_signals(self):
        modem = self.result["modem"]["remoteproc"]
        self.assertEqual([item["name"] for item in modem["interrupts"]],
                         ["wdog", "fatal", "handover", "ready", "stop-ack", "shutdown-ack"])
        self.assertEqual(modem["interrupts"][0]["cells"], [0, 264, 1])
        self.assertEqual([item["cells"] for item in modem["interrupts"][1:]],
                         [[0, 0], [2, 0], [1, 0], [3, 0], [7, 0]])
        self.assertEqual(modem["smem_states"][0]["path"], "/soc/qcom,smp2p-modem/master-kernel")

    def test_adsp_comparison(self):
        comparison = self.result["comparison"]
        self.assertTrue(comparison["same_ipcc"])
        self.assertTrue(comparison["same_intents"])
        self.assertEqual(comparison["mailbox_clients"], {"modem": 2, "adsp": 3})
        self.assertEqual(comparison["remote_pids"], {"modem": 1, "adsp": 2})
        self.assertFalse(self.result["adsp"]["qrtr"]["low_latency"])
        self.assertEqual(self.result["adsp"]["qrtr"]["no_wake_services"], [400])

    def test_probe_candidates(self):
        self.assertEqual(self.result["windows_probe_candidates"], [
            {"name": "IPCC", "base": 0x408000, "size": 0x1000, "purpose": "mailbox and interrupt controller"},
            {"name": "SMEM", "base": 0x81D00000, "size": 0x200000,
             "purpose": "shared-memory allocator backing modem and ADSP GLINK"},
            {"name": "MPSS remoteproc control", "base": 0x4080000, "size": 0x10000,
             "purpose": "remote processor control register range"},
        ])


if __name__ == "__main__":
    unittest.main()

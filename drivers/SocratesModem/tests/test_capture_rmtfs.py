import importlib.util
from pathlib import Path
import sys
import unittest
from unittest import mock


MODULE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(MODULE / "tools"))
SPEC = importlib.util.spec_from_file_location(
    "capture_rmtfs", MODULE / "tools" / "capture_rmtfs.py"
)
capture_rmtfs = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(capture_rmtfs)


class CaptureRmtfsTests(unittest.TestCase):
    def test_vendor_creation_message(self):
        raw = """[ 0.5] msm_sharedmem: msm_sharedmem_probe: Device created for client 'other'
[ 1.2] msm_sharedmem: msm_sharedmem_probe: Device created for client 'rmtfs'"""
        self.assertEqual(capture_rmtfs.parse_boot_events(raw), [
            {"boot_seconds": 1.2, "event": "rmtfs_provider_registered", "subsystem": "rmtfs"}
        ])

    def test_failure_takes_precedence_over_probe(self):
        events = capture_rmtfs.parse_boot_events("[ 1.2] msm_sharedmem: probe failed")
        self.assertEqual(events[0]["event"], "rmtfs_provider_failure")

    def test_distinguishes_hypervisor_results_without_inferring_success(self):
        raw = """
[ 1.0] msm_sharedmem: hyp_assign_phys is not supported!
[ 1.1] msm_sharedmem: hyp_assign_phys failed IPA=private size=1 err=-5
[ 1.2] msm_sharedmem: registered rmtfs
"""
        events = capture_rmtfs.parse_boot_events(raw)
        self.assertEqual([item["event"] for item in events], [
            "rmtfs_hyp_unsupported", "rmtfs_hyp_failure", "rmtfs_provider_registered"
        ])
        self.assertNotIn("private", str(events))

    def test_normalizes_events_without_retaining_log_text(self):
        raw = """
[  3.1] msm_sharedmem soc:qcom,rmtfs_sharedmem@0: registered secret-address
[  3.2] init: starting service 'vendor.rmt_storage' with private arguments
[  3.3] msm_sharedmem failed private-token
[  3.4] unrelated IMEI 123456789012345
"""
        events = capture_rmtfs.parse_boot_events(raw)
        self.assertEqual([item["event"] for item in events], [
            "rmtfs_provider_registered", "rmtfs_service_start", "rmtfs_provider_failure"
        ])
        self.assertNotIn("private", str(events))
        self.assertNotIn("123456789012345", str(events))

    def test_rejects_other_serial_before_adb(self):
        with mock.patch.object(capture_rmtfs.capture_android, "_adb") as adb:
            with self.assertRaisesRegex(capture_rmtfs.capture_android.CaptureError, "serial"):
                capture_rmtfs.capture(Path("adb"), "3a9889cb")
        adb.assert_not_called()

    def test_capture_reports_only_allowlisted_ownership_evidence(self):
        base = "/sys/class/uio/uio0"
        responses = {
            "id -u": "0",
            "getprop ro.boottime.vendor.rmt_storage": "25727025613",
            "ls -1 /sys/class/uio": "uio0\ninvalid-name",
            f"cat {base}/name": "rmtfs",
            f"readlink -f {base}/device/driver": "/sys/bus/platform/drivers/msm_sharedmem",
            f"readlink -f {base}/device/driver/module": "/sys/module/msm_sharedmem",
            f"cat {base}/maps/map0/addr": "0xfdd00000",
            f"cat {base}/maps/map0/size": "0x280000",
            f"cat {base}/maps/map0/offset": "0x0",
            f"if [ -e {base}/device/of_node/qcom,guard-memory ]; then echo present; else echo absent; fi": "absent",
            f"if [ -e {base}/device/of_node/qcom,vm-nav-path ]; then echo present; else echo absent; fi": "present",
            "dmesg": "[ 1.0] msm_sharedmem rmtfs_sharedmem: registered secret",
        }
        for _, service, daemon in capture_rmtfs.SERVICES:
            responses[f"pidof {daemon} >/dev/null 2>&1 && echo running"] = "running"
            responses[f"getprop init.svc.{service}"] = "running"

        commands = []

        def shell(_adb, serial, command):
            self.assertEqual(serial, capture_rmtfs.SERIAL)
            commands.append(command)
            if command.startswith("for p in $(pidof "):
                return "yes" if "rmt_storage" in command else "no"
            if command in responses:
                return responses[command]
            raise capture_rmtfs.capture_android.CaptureError("absent")

        node = base + "/device/of_node"
        def cells(_adb, serial, path):
            self.assertEqual(serial, capture_rmtfs.SERIAL)
            return {
                node + "/qcom,client-id": [1],
                node + "/reg": [0, 0xFDD00000, 0, 0x280000],
            }[path]

        def strings(_adb, serial, path):
            self.assertEqual(serial, capture_rmtfs.SERIAL)
            return {
                node + "/compatible": ["qcom,rmtfs-mem"],
                node + "/reg-names": ["rmtfs"],
            }[path]

        with mock.patch.object(capture_rmtfs.capture_android, "_adb", return_value="socrates\n"):
            with mock.patch.object(capture_rmtfs.capture_android, "_shell", side_effect=shell):
                with mock.patch.object(capture_rmtfs.capture_android, "_cells", side_effect=cells):
                    with mock.patch.object(capture_rmtfs.capture_android, "_strings", side_effect=strings):
                        report = capture_rmtfs.capture(Path("adb"))

        self.assertEqual(report["rmtfs"]["map"], {
            "address": 0xFDD00000, "size": 0x280000, "offset": 0
        })
        self.assertEqual(report["rmtfs"]["provider"]["driver"], "msm_sharedmem")
        self.assertEqual(report["rmtfs"]["provider"]["module"], "msm_sharedmem")
        self.assertFalse(report["rmtfs"]["provider"]["guard_memory"])
        self.assertTrue(report["rmtfs"]["provider"]["vm_nav_path"])
        self.assertTrue(report["provider_evidence"]["registration_observed"])
        self.assertEqual(report["provider_evidence"]["hypervisor_assignment"], "not_observed")
        consumers = {item["daemon"]: item for item in report["rmtfs"]["consumers"]}
        self.assertTrue(consumers["rmt_storage"]["uses_uio"])
        self.assertEqual(consumers["rmt_storage"]["boot_time_ns"], 25727025613)
        self.assertIsNone(consumers["tqftpserv"]["boot_time_ns"])
        self.assertFalse(consumers["tqftpserv"]["uses_uio"])
        serialized = str(report)
        self.assertNotIn("secret", serialized)
        self.assertFalse(any("cmdline" in command for command in commands))
        self.assertFalse(any(command.startswith("cat /dev/uio") for command in commands))
        self.assertTrue(all("/proc/" not in command or "/fd/" in command for command in commands))

    def test_property_query_failure_remains_unknown(self):
        with mock.patch.object(capture_rmtfs, "_optional_shell", return_value=None):
            self.assertIsNone(capture_rmtfs._property_presence(Path("adb"), "/node/property"))

    def test_rejects_incomplete_or_multiple_rmtfs_mappings(self):
        with mock.patch.object(capture_rmtfs.capture_android, "_adb", return_value="socrates\n"):
            with mock.patch.object(capture_rmtfs.capture_android, "_shell") as shell:
                shell.side_effect = lambda _adb, _serial, command: {
                    "id -u": "0", "ls -1 /sys/class/uio": ""
                }.get(command, "")
                with self.assertRaisesRegex(capture_rmtfs.capture_android.CaptureError, "one RMTFS"):
                    capture_rmtfs.capture(Path("adb"))


if __name__ == "__main__":
    unittest.main()

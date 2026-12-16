import importlib.util
from pathlib import Path
import sys
import unittest
from unittest import mock


MODULE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(MODULE / "tools"))
SPEC = importlib.util.spec_from_file_location(
    "capture_boot", MODULE / "tools" / "capture_boot.py"
)
capture_boot = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(capture_boot)


class CaptureBootTests(unittest.TestCase):
    def test_firmware_fallback_is_distinct_from_boot_failure(self):
        raw = """
[ 29.05] remoteproc remoteproc2: Direct firmware load for modem.mdt failed with error -2
[ 29.06] remoteproc remoteproc2: Falling back to sysfs fallback for: modem.mdt
[ 29.07] qcom_q6v5_pas 4080000.remoteproc-mss: Direct firmware load for modem_dtb.b02 failed with error -2
[ 29.08] qcom_q6v5_pas 4080000.remoteproc-mss: Direct firmware load for modem.b03 failed with error -22
[ 30.01] remoteproc remoteproc2: failed to power up
"""
        self.assertEqual([item["event"] for item in capture_boot.parse_boot_events(raw, "remoteproc2")],
                         ["mpss_direct_lookup_miss", "mpss_sysfs_fallback", "mpss_direct_lookup_miss",
                          "mpss_failure", "mpss_failure"])

    def test_normalizes_timeline_without_retaining_messages(self):
        raw = """
[    1.250000] remoteproc remoteproc2: powering up 4080000.remoteproc-mss
[    1.400000] remoteproc remoteproc2: Booting fw image modem.mdt, size 1234
[    1.800000] rpmsg 4080000.remoteproc-mss:glink-edge.IPCRTR.-1.-1: new channel
[    1.700000] remoteproc remoteproc2: remote processor is now available
[    1.720000] remoteproc remoteproc1: remote processor adsp is now up
[    1.740000] remoteproc remoteproc1: fatal failure
[    1.760000] remoteproc remoteproc2: remote processor 4080000.remoteproc-mss is now up
[    2.000000] unrelated private-text IMEI 123456789012345
"""
        events = capture_boot.parse_boot_events(raw, "remoteproc2")
        self.assertEqual([item["event"] for item in events], [
            "mpss_power_up", "mpss_firmware_load", "mpss_registered", "mpss_running", "ipcrtr_channel"
        ])
        serialized = str(events)
        self.assertNotIn("modem.mdt", serialized)
        self.assertNotIn("123456789012345", serialized)

    def test_filters_module_and_smem_metadata(self):
        self.assertEqual(capture_boot.parse_smem_metadata(
            "0478 0032\n479 0x81deb000\nmisc 480 64\n428 0\n"), [{"item": 478, "size": 32}])
        modules = "qcom_smem 20480 2 - Live 0x0\nunrelated 99 0 - Live 0xdead\nqrtr 40960 1 - Live 0x0\n"
        self.assertEqual(capture_boot.parse_modules(modules), ["qcom_smem", "qrtr"])
        smem = "item size address\n478 32 0x81deb000\n479 16384 0x81deb020\n999 123 token\n"
        self.assertEqual(capture_boot.parse_smem_metadata(smem), [
            {"item": 478, "size": 32}, {"item": 479, "size": 16384}
        ])

    def test_rejects_any_other_serial_before_adb(self):
        with mock.patch.object(capture_boot.capture_android, "_adb") as adb:
            with self.assertRaisesRegex(capture_boot.capture_android.CaptureError, "serial"):
                capture_boot.capture(Path("adb"), "3a9889cb")
        adb.assert_not_called()
        with mock.patch.object(capture_boot.capture_android, "_adb") as adb:
            with self.assertRaisesRegex(capture_boot.capture_android.CaptureError, "serial"):
                capture_boot.capture_android.capture(Path("adb"), "other")
        adb.assert_not_called()

    def test_capture_uses_only_allowlisted_properties_and_normalized_data(self):
        responses = {
            "id -u": "0",
            "ls -1 /sys/class/remoteproc": "remoteproc2",
            "cat /sys/class/remoteproc/remoteproc2/name": "4080000.remoteproc-mss",
            "cat /sys/class/remoteproc/remoteproc2/state": "running",
            "cat /sys/class/remoteproc/remoteproc2/firmware": "modem.mdt",
            "readlink -f /sys/class/remoteproc/remoteproc2/device/driver": "/sys/bus/platform/drivers/qcom-q6v5-mss",
            "readlink -f /sys/class/remoteproc/remoteproc2/device/driver/module": "/sys/module/qcom_q6v5_mss",
            "cat /proc/modules": "qcom_smem 1 0 - Live 0x0\nunrelated 1 0 - Live 0x0",
            "test -r /sys/kernel/debug/qcom_smem && cat /sys/kernel/debug/qcom_smem": "478 32 0x81deb000",
            "dmesg": "[ 1.0] remoteproc remoteproc2: powering up 4080000.remoteproc-mss\nsecret raw line",
        }
        for prop in capture_boot.PROPERTIES:
            responses[f"getprop {prop}"] = "socrates" if prop == "ro.product.device" else "value"

        def shell(_adb, serial, command):
            self.assertEqual(serial, capture_boot.SERIAL)
            if command in responses:
                return responses[command]
            raise capture_boot.capture_android.CaptureError("absent")

        with mock.patch.object(capture_boot.capture_android, "_adb", return_value="socrates\n") as adb:
            with mock.patch.object(capture_boot.capture_android, "_shell", side_effect=shell):
                report = capture_boot.capture(Path("adb"))

        self.assertEqual(adb.call_args.args[1], capture_boot.SERIAL)
        self.assertEqual(set(report["properties"]), set(capture_boot.PROPERTIES))
        self.assertNotIn("ro.serialno", report["properties"])
        self.assertEqual(report["modules"], ["qcom_smem"])
        self.assertEqual(report["smem_debugfs"]["items"], [{"item": 478, "size": 32}])
        self.assertEqual(report["boot_events"][0]["event"], "mpss_power_up")
        self.assertNotIn("secret raw line", str(report))


if __name__ == "__main__":
    unittest.main()

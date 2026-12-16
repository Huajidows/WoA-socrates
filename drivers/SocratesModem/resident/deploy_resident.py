# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Deploy SocratesModem.sys + socrates_modem_ctl.ps1 to Redmi K60 Pro over WinRM + ephemeral HTTP."""

from __future__ import annotations

import functools
import http.server
import pathlib
import socketserver
import subprocess
import sys
import threading
import time

ROOT = pathlib.Path(__file__).resolve().parents[4]
OUT_SYS = ROOT / "out" / "SocratesModem" / "resident" / "SocratesModem.sys"
CTL_EXE = ROOT / "out" / "SocratesModem" / "resident" / "socrates_modem_ctl.exe"

PHONE_IP = "192.168.137.x"
HOST_IP = "192.168.137.x"
PORT = 18923
USER = "k60"
PASS = "<WINRM_PASSWORD>"


def detect_phone_ip() -> str:
    import concurrent.futures as cf
    import socket

    for cand in [PHONE_IP]:
        s = socket.socket()
        s.settimeout(0.4)
        try:
            s.connect((cand, 5985))
            return cand
        except OSError:
            pass
        finally:
            s.close()

    def probe(i: int) -> str | None:
        ip = f"192.168.137.{i}"
        s = socket.socket()
        s.settimeout(0.35)
        try:
            s.connect((ip, 5985))
            return ip
        except OSError:
            return None
        finally:
            s.close()

    with cf.ThreadPoolExecutor(64) as ex:
        for ip in ex.map(probe, range(2, 255)):
            if ip:
                return ip
    raise RuntimeError("Phone WinRM (port 5985) not found on 192.168.137.x/24")


ACTIVE_PHONE_IP = PHONE_IP


def winrs(cmd: str, check: bool = True) -> subprocess.CompletedProcess[str]:
    full = ["winrs", f"-r:http://{ACTIVE_PHONE_IP}:5985", f"-u:{USER}", f"-p:{PASS}", cmd]
    print(">> winrs:", cmd, flush=True)
    cp = subprocess.run(full, text=True, capture_output=True)
    if cp.stdout:
        print(cp.stdout, end="", flush=True)
    if cp.stderr:
        print(cp.stderr, end="", file=sys.stderr, flush=True)
    if check and cp.returncode != 0:
        raise RuntimeError(f"winrs exited {cp.returncode}")
    return cp


class FileMapHandler(http.server.BaseHTTPRequestHandler):
    files: dict[str, pathlib.Path] = {}

    def do_GET(self) -> None:
        p = self.files.get(self.path)
        if not p or not p.is_file():
            self.send_response(404)
            self.end_headers()
            return
        data = p.read_bytes()
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, fmt: str, *args: object) -> None:
        pass


def main() -> int:
    global ACTIVE_PHONE_IP
    assert OUT_SYS.is_file(), f"Missing {OUT_SYS}"
    assert CTL_EXE.is_file(), f"Missing {CTL_EXE}"
    ACTIVE_PHONE_IP = detect_phone_ip()
    print(f">> target phone: {ACTIVE_PHONE_IP}", flush=True)

    FileMapHandler.files = {
        "/SocratesModem.sys": OUT_SYS,
        "/socrates_modem_ctl.exe": CTL_EXE,
    }
    httpd = socketserver.TCPServer(("0.0.0.0", PORT), FileMapHandler)
    t = threading.Thread(target=httpd.serve_forever, daemon=True)
    t.start()
    try:
        # Stop existing service if running
        winrs("cmd /c sc stop SocratesModem >nul 2>&1 & sc delete SocratesModem >nul 2>&1 & exit /b 0", check=False)
        # Fetch files on phone via curl.exe
        winrs(
            f"cmd /c curl.exe -sf http://{HOST_IP}:{PORT}/SocratesModem.sys -o C:\\Windows\\System32\\drivers\\SocratesModem.sys"
            f" && curl.exe -sf http://{HOST_IP}:{PORT}/socrates_modem_ctl.exe -o C:\\Users\\Public\\socrates_modem_ctl.exe"
            f" && dir C:\\Windows\\System32\\drivers\\SocratesModem.sys C:\\Users\\Public\\socrates_modem_ctl.exe"
        )
    finally:
        httpd.shutdown()
        httpd.server_close()

    if "--no-start" not in sys.argv:
        winrs(
            "cmd /c sc create SocratesModem type= kernel start= demand binPath= C:\\Windows\\System32\\drivers\\SocratesModem.sys"
            " && sc start SocratesModem"
        )
        time.sleep(8)
        winrs("cmd /c sc query SocratesModem & type C:\\Users\\Public\\socrates_modem_drv.log")
        winrs("cmd /c C:\\Users\\Public\\socrates_modem_ctl.exe status")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

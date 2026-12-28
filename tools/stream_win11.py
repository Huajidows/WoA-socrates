#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""stream_win11.py - Stream an offline 4Kn Windows VHDX partition to the phone over ADB TCP forward.

Run in an Administrator terminal on Windows (Python 3) after setting the VHDX disk offline
and starting the phone-side receiver:
    adb -s <SERIAL> forward tcp:19877 tcp:19877
    adb -s <SERIAL> shell "su -c 'nc -l -p 19877 | gzip -d > /dev/block/by-name/win11 && sync && echo WIN11_STREAM_OK'"

Usage:
    python tools\\stream_win11.py <DISK_NUMBER> <PARTITION_OFFSET_BYTES> <PARTITION_SIZE_BYTES>
"""
from __future__ import annotations

import ctypes
import socket
import sys
import zlib
from ctypes import wintypes

if len(sys.argv) != 4:
    raise SystemExit("usage: python tools/stream_win11.py DISK OFFSET SIZE")
disk, offset, size = map(int, sys.argv[1:])
PORT = 19877
CHUNK = 4 * 1024 * 1024

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.CreateFileW.argtypes = [
    wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
    wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE,
]
k32.CreateFileW.restype = wintypes.HANDLE
k32.SetFilePointerEx.argtypes = [
    wintypes.HANDLE, ctypes.c_longlong, ctypes.POINTER(ctypes.c_longlong), wintypes.DWORD,
]
k32.SetFilePointerEx.restype = wintypes.BOOL
k32.ReadFile.argtypes = [
    wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD,
    ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID,
]
k32.ReadFile.restype = wintypes.BOOL
k32.CloseHandle.argtypes = [wintypes.HANDLE]

INVALID = ctypes.c_void_p(-1).value
h = k32.CreateFileW(rf"\\.\PhysicalDrive{disk}", 0x80000000, 0x3, None, 3, 0, None)
if h == INVALID:
    raise ctypes.WinError(ctypes.get_last_error())
newpos = ctypes.c_longlong()
if not k32.SetFilePointerEx(h, offset, ctypes.byref(newpos), 0):
    raise ctypes.WinError(ctypes.get_last_error())

sock = socket.create_connection(("127.0.0.1", PORT), timeout=30)
sock.settimeout(120)
comp = zlib.compressobj(1, zlib.DEFLATED, 16 + zlib.MAX_WBITS)
buf = ctypes.create_string_buffer(CHUNK)
got = wintypes.DWORD()
done = last = 0
try:
    while done < size:
        want = min(CHUNK, size - done)
        if not k32.ReadFile(h, buf, want, ctypes.byref(got), None) or got.value == 0:
            raise ctypes.WinError(ctypes.get_last_error())
        sock.sendall(comp.compress(buf.raw[: got.value]))
        done += got.value
        if done - last >= 512 * 1024 * 1024:
            print(f"sent {done / 2**30:.1f} / {size / 2**30:.1f} GiB", flush=True)
            last = done
    sock.sendall(comp.flush())
    sock.shutdown(socket.SHUT_WR)
    print(
        f"sent {size / 2**30:.1f} GiB; watch the phone terminal for WIN11_STREAM_OK",
        flush=True,
    )
    try:
        sock.recv(4096)
    except Exception:
        pass
finally:
    sock.close()
    k32.CloseHandle(h)
print("stream done")

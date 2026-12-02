#!/usr/bin/env python3
"""
Automatic H8563T RTC time sync helper for CIDOO V75 Plus (VID 0x1d50, PID 0x615e).

Invoked automatically by launchd (com.cidoo.v75plus.rtcsync) whenever the
keyboard is plugged into macOS via USB. Dynamically locates the first CDC-ACM
interface (mcumgr) via IORegistry and syncs local wall-clock time.
"""

import os
import re
import subprocess
import sys
import time

CIDOO_VID = 7504   # 0x1d50
CIDOO_PID = 24926  # 0x615e

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_DIR = os.path.dirname(SCRIPT_DIR)
PYTHON_BIN = os.path.join(REPO_DIR, ".venv", "bin", "python")
CTL_SCRIPT = os.path.join(SCRIPT_DIR, "cidoo_ctl.py")


def find_mcumgr_port():
    try:
        out = subprocess.check_output(
            ["ioreg", "-r", "-c", "IOUSBHostDevice", "-l", "-w0"],
            text=True,
            stderr=subprocess.DEVNULL,
        )
    except Exception:
        return None

    for block in re.split(r"\n(?=\+-o )", out):
        if f'"idVendor" = {CIDOO_VID}' in block and f'"idProduct" = {CIDOO_PID}' in block:
            devs = sorted(re.findall(r'"IOCalloutDevice" = "([^"]+)"', block))
            if devs:
                return devs[0]
    return None


def main():
    # Give USB CDC-ACM + ZMK boot a moment to enumerate cleanly after hot-plug
    port = None
    for _ in range(12):
        port = find_mcumgr_port()
        if port and os.path.exists(port):
            break
        time.sleep(0.5)

    if not port:
        return 0

    # Brief settle so firmware finishes initial USB setup before SMP query
    time.sleep(1.0)

    # Never collide with an active DFU upload or CLI session holding the port
    chk = subprocess.run(["lsof", port], capture_output=True)
    if chk.returncode == 0:
        return 0

    py = PYTHON_BIN if os.path.exists(PYTHON_BIN) else sys.executable
    res = subprocess.run(
        [py, CTL_SCRIPT, "--port", port, "sync-time"],
        capture_output=True,
        text=True,
        timeout=10,
    )
    if res.stdout:
        print(res.stdout.strip())
    if res.returncode != 0 and res.stderr:
        print(res.stderr.strip(), file=sys.stderr)
    return res.returncode


if __name__ == "__main__":
    sys.exit(main())

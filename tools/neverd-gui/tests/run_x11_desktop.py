#!/usr/bin/env python3
"""Run a native test under Openbox on the private display supplied by xvfb-run."""

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile
import time


STARTUP_TIMEOUT_SECONDS = 10
POLL_INTERVAL_SECONDS = 0.05


def owner(window):
    result = subprocess.run(
        ["xprop", *window, "_NET_SUPPORTING_WM_CHECK"],
        capture_output=True,
        text=True,
        timeout=1,
        check=False,
    )
    match = re.search(r"window id # (0x[0-9a-fA-F]+)", result.stdout)
    return int(match[1], 16) if result.returncode == 0 and match else 0


def wait_for_startup(manager, started):
    deadline = time.monotonic() + STARTUP_TIMEOUT_SECONDS
    while time.monotonic() < deadline:
        if manager.poll() is not None:
            raise SystemExit("Openbox exited before becoming ready")
        # Openbox publishes its X11 identity before it handles map requests.
        # A window shown in that interval can stay unmapped indefinitely.
        try:
            window = owner(["-root"]) if started.is_file() else 0
            # The supporting window must identify itself too; a stale root
            # property from an exited manager is not a ready desktop.
            if window and owner(["-id", hex(window)]) == window:
                return
        except subprocess.TimeoutExpired:
            pass
        time.sleep(POLL_INTERVAL_SECONDS)
    raise SystemExit("Timed out waiting for Openbox to start and own X11")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path, help="Openbox log")
    parser.add_argument("binary")
    parser.add_argument("arguments", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory, args.log.open("wb") as log:
        started = Path(directory) / "started"
        startup = shlex.join(["touch", str(started)])
        with subprocess.Popen(["openbox", "--startup", startup],
                              stdout=log, stderr=subprocess.STDOUT) as manager:
            try:
                wait_for_startup(manager, started)
                return subprocess.call([args.binary, *args.arguments],
                                       env=dict(os.environ, QT_QPA_PLATFORM="xcb"))
            finally:
                manager.terminate()
                try:
                    manager.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    manager.kill()


if __name__ == "__main__":
    raise SystemExit(main())

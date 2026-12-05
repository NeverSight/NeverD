#!/usr/bin/env python3
"""Run the original MSVC PE32 xcpt4 and check each numbered outcome."""

import argparse
import json
import math
import os
from pathlib import Path
import struct
import subprocess

if __package__:
    from .check_windows_registration_eh import image_digest, run_image
    from .check_windows_xcpt4_source import check_runtime
else:
    from check_windows_registration_eh import image_digest, run_image
    from check_windows_xcpt4_source import check_runtime


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("--verify-runtime", type=Path, metavar="UCRT_DLL",
                        help="also check the live frame and imports against this x86 UCRT")
    parser.add_argument("--wine", type=Path, help="WoW64 Wine ELF launcher on Linux")
    parser.add_argument("--debugger", type=Path, help="x86 CDB on Windows or GDB on Linux")
    parser.add_argument("--debug-log", type=Path, help="save the runtime debugger transcript to a new file")
    parser.add_argument("--timeout", type=float, default=120)
    args = parser.parse_args()
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("--timeout must be positive and finite")
    if args.verify_runtime:
        if __package__:
            from .windows_xcpt4_debugger import verify
        else:
            from windows_xcpt4_debugger import verify
        try:
            result = verify(args.image, args.verify_runtime, args.wine, args.debugger,
                            args.timeout, args.debug_log)
        except (OSError, ValueError, struct.error, subprocess.TimeoutExpired) as error:
            print(json.dumps({"error": str(error)}))
            return 1
        print(json.dumps(result, sort_keys=True))
        return 0
    if args.debugger or args.wine or args.debug_log:
        parser.error("--debugger, --wine and --debug-log require --verify-runtime")
    before = image_digest(args.image)
    result = run_image(args.image, [], os.environ.copy(), args.timeout)
    try:
        cases = check_runtime(result, pe32=True)
        if image_digest(args.image) != before:
            raise ValueError("PE32 fixture changed during execution")
    except ValueError as error:
        print(json.dumps({"error": str(error), "sha256": before, **result}))
        return 1
    print(json.dumps({"sha256": before, "cases": cases, **result},
                     sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

"""Restart the CLI at settled repair boundaries, never on an ambiguous exit.

Usage: python3 restart_series.py /path/to/neverd-harness run --project P
       --batch P/series.json --attempts 6 --expert-tokens 150000
"""

import json
import re
import subprocess
import sys


def main(command):
    if not command or "--resume-series" in command or "--pause-before-repair" in command:
        raise SystemExit("Pass a regular Harness run --batch command.")
    resume = []
    series = None
    attempts = 0
    while True:
        # Each process has exited and released the workspace lock before
        # launching the next. Never pick a token from a project file.
        result = subprocess.run(
            [*command, "--pause-before-repair", *resume], stdout=subprocess.PIPE
        )
        if result.returncode != 3:
            sys.stdout.buffer.write(result.stdout)
            return result.returncode
        receipt = json.loads(result.stdout)
        digest = receipt.get("resume_sha256", "")
        if (
            receipt.get("status") != "paused"
            or receipt.get("active") is not False
            or receipt.get("accepted") is not False
            or not re.fullmatch("[0-9a-f]{64}", digest)
            or not receipt.get("series_id")
            or (series and receipt["series_id"] != series)
            or receipt["attempts"] <= attempts
        ):
            raise SystemExit("Invalid pause receipt or no progress.")
        series, attempts = receipt["series_id"], receipt["attempts"]
        print(f"Restarting before repair after {attempts} attempts.", file=sys.stderr)
        resume = ["--resume-series", digest]


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

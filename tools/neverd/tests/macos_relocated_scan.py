"""A relocated macOS CLI scans with the SDK in the same runtime directory."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def main(cli, sdk, sample):
    env = {k: v for k, v in os.environ.items() if not k.startswith("DYLD_")}
    args = ["scan", str(sample.resolve())]
    reference = subprocess.run([cli, *args], env=env, capture_output=True)
    if reference.returncode != 2 or json.loads(reference.stdout)["verdict"] != "UNSAFE":
        raise AssertionError(f"Original allocation leak missing: {reference.stderr!r}")

    with tempfile.TemporaryDirectory() as temp:
        staged = Path(temp).resolve() / "relocated runtime"
        staged.mkdir()
        moved_cli = shutil.copy2(cli, staged / cli.name)
        moved_sdk = shutil.copy2(sdk, staged / sdk.name)
        result = subprocess.run(
            [moved_cli, *args],
            cwd=temp,
            env={**env, "DYLD_PRINT_LIBRARIES": "1"},
            capture_output=True,
        )
        if (
            result.returncode != reference.returncode
            or result.stdout != reference.stdout
        ):
            raise AssertionError(f"Relocated scan differs: {result.stderr!r}")
        sdk_lines = [
            line
            for line in result.stderr.splitlines()
            if line.endswith(os.fsencode("/" + sdk.name))
        ]
        if not any(line.endswith(b" " + os.fsencode(moved_sdk)) for line in sdk_lines):
            raise AssertionError(f"Expected {moved_sdk}, loader reported {sdk_lines!r}")


if __name__ == "__main__":
    main(*(Path(arg) for arg in sys.argv[1:]))

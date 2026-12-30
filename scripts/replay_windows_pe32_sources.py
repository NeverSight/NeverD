#!/usr/bin/env python3
"""Replay the PE32 Windows EH corpus against linked HighC and LLVMC programs.

Use three roots with the same layout as corpus/windows-eh. Each comparison
includes the companion DLL when the case crosses modules. Runtime agreement
alone cannot certify analysis-only functions or unexecuted paths.
"""
from __future__ import annotations

import argparse
import json
import math
import os
from pathlib import Path
import shutil
import tempfile

if __package__:
    from .check_windows_registration_eh import ABI_PROBES, ROOT, image_digest, run_image
    from .check_windows_xcpt4_source import check_runtime
else:
    from check_windows_registration_eh import ABI_PROBES, ROOT, image_digest, run_image
    from check_windows_xcpt4_source import check_runtime


BANNERS = {
    **ABI_PROBES,
    "nested_collided": "Collided Unwind test... PASSED.\nNested Exception test... PASSED.",
    "xframe_eh_exe": "Caught Exceptions Test PASSED.\nResumed Exceptions Test PASSED.",
}
SIDES = ("original", "high_c", "llvm_c")


def cases():
    """Enumerate the expected images even when a file or directory is missing."""
    for family in ("msvc/vs2019", "msvc", "msvc/vs2026", "clang-cl"):
        compiler = family.split("/")[0]
        programs = [*ABI_PROBES, "nested_collided"]
        if compiler == "msvc":
            programs += ["xcpt4", "xframe_eh_exe"]
        for gs in ("no-gs", "gs"):
            for opt in ("o0", "o2"):
                base = Path(family) / "x86/native" / gs / opt
                suffix = f"-{compiler}-x86-native-{gs}-{opt}"
                for program in programs:
                    folder = "abi-probe" if program in ABI_PROBES else "windows-seh-tests"
                    files = {program + ".exe": base / folder / (program + suffix + ".exe")}
                    if program == "xframe_eh_exe":
                        files["xframe_eh_dll.dll"] = base / folder / ("xframe_eh_dll" + suffix + ".dll")
                    yield program, files


def check_outcome(program: str, result: dict) -> None:
    if result.get("error") or result.get("exit_code") != 0 or result["stderr"]:
        raise ValueError(f"{program} did not exit cleanly")
    if program == "xcpt4":
        check_runtime(result, pe32=True)
    elif result["stdout"] != BANNERS[program] + "\n":
        raise ValueError(f"incorrect {program} transcript")


def digests(directory: Path, names) -> dict[str, str]:
    return {name: image_digest(directory / name, dll=name.endswith(".dll")) for name in names}


def compare(program: str, files: dict[str, Path], roots: dict[str, Path],
            runtime: Path | None, launcher: list[str], env: dict[str, str],
            timeout: float) -> dict:
    record = {"case": files[program + ".exe"].as_posix(), "passed": False}
    try:
        with tempfile.TemporaryDirectory() as work:
            # Stage every side first. Never let a missing rebuilt DLL resolve
            # to a copy from the reference directory.
            for side in SIDES:
                directory = Path(work) / side
                directory.mkdir()
                inputs = {name: roots[side] / path for name, path in files.items()}
                if runtime:
                    inputs["vcruntime140.dll"] = runtime
                expected = {}
                for name, path in inputs.items():
                    expected[name] = image_digest(path, dll=name.endswith(".dll"))
                    if side != "original" and name in files:
                        if expected[name] == record["original"]["sha256"][name]:
                            raise ValueError(f"{side} reuses the original {name}")
                        if side == "llvm_c" and path.samefile(roots["high_c"] / files[name]):
                            raise ValueError(f"both projections use the same file for {name}")
                    shutil.copyfile(path, directory / name)
                record[side] = {"sha256": expected}
            for side in SIDES:
                directory = Path(work) / side
                hashes = record[side]["sha256"]
                if digests(directory, hashes) != hashes:
                    raise ValueError(f"{side} staged inputs changed")
                result = run_image(directory / (program + ".exe"), launcher,
                                   env, timeout, stream_digests=True)
                record[side]["run"] = result
                if digests(directory, hashes) != hashes:
                    raise ValueError(f"{side} inputs changed during execution")
                check_outcome(program, result)
                for key in ("exit_code", "stdout_sha256", "stderr_sha256"):
                    if result[key] != record["original"]["run"][key]:
                        raise ValueError(f"{side} differs from original in {key}")
        record["passed"] = True
    except (OSError, ValueError) as error:
        record["error"] = str(error)
    return record


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--original-root", type=Path,
                        default=ROOT / "unittests/corpus/corpus/windows-eh")
    parser.add_argument("--high-c-root", type=Path, required=True)
    parser.add_argument("--llvm-c-root", type=Path, required=True)
    parser.add_argument("--vcruntime", type=Path, help="stage this x86 vcruntime140.dll beside each EXE")
    parser.add_argument("--wine", help="Wine launcher on Linux")
    parser.add_argument("--wine-prefix", type=Path, help="prepared Wine prefix with x86 runtime support")
    parser.add_argument("--timeout", type=float, default=120, help="seconds per executable")
    args = parser.parse_args()
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("--timeout must be positive and finite")
    roots = {"original": args.original_root, "high_c": args.high_c_root, "llvm_c": args.llvm_c_root}
    env = os.environ.copy()
    launcher = []
    if os.name != "nt":
        wine = args.wine or shutil.which("wine") or shutil.which("wine64")
        if not wine or not args.wine_prefix or not args.wine_prefix.is_dir():
            parser.error("on Linux supply a Wine launcher and an existing --wine-prefix")
        env.update(WINEPREFIX=str(args.wine_prefix.resolve()), WINEDEBUG="-all")
        launcher.append(wine)
    observations = [compare(program, files, roots, args.vcruntime, launcher, env, args.timeout)
                    for program, files in cases()]
    passed = sum(item["passed"] for item in observations)
    print(json.dumps({"evidence": "PE32 program replay", "cases": observations,
                      "passed": passed, "total": len(observations)}, sort_keys=True))
    return 0 if passed == len(observations) and passed else 1


if __name__ == "__main__":
    raise SystemExit(main())

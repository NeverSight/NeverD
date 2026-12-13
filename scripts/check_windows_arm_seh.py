#!/usr/bin/env python3
"""Execute the pinned ARM Windows exception fixtures on a Windows ARM host."""

import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import tempfile

if __package__:
    from .check_source_patch_pe_runtime import machine, native_machine
    from .check_windows_registration_eh import run_image
    from .check_windows_xcpt4_source import check_cases
else:
    from check_source_patch_pe_runtime import machine, native_machine
    from check_windows_registration_eh import run_image
    from check_windows_xcpt4_source import check_cases


MACHINES = {"arm": 0x1C4, "aarch64": 0xAA64}
BANNERS = {
    "seh_probe": ["SEH probe passed"],
    "xframe_eh_exe": ["Caught Exceptions Test PASSED.", "Resumed Exceptions Test PASSED."],
}


def profiles(native: int, arm32_guest: bool) -> list[str]:
    if native == MACHINES["arm"]:
        return ["arm"]
    if native != MACHINES["aarch64"]:
        raise ValueError(f"expected Windows on ARM, found {native:#x}")
    return ["aarch64", "arm"] if arm32_guest else ["aarch64"]


def supports_arm32() -> bool:
    query = ctypes.WinDLL("kernel32").IsWow64GuestMachineSupported
    query.argtypes = [ctypes.c_ushort, ctypes.POINTER(ctypes.c_int)]
    query.restype = ctypes.c_long
    supported = ctypes.c_int()
    status = query(MACHINES["arm"], ctypes.byref(supported))
    if status < 0:
        raise OSError(f"ARM32 guest support query failed with HRESULT {status:#x}")
    return bool(supported.value)


def check_result(name: str, result: dict) -> dict:
    if result.get("exit_code") != 0 or result.get("error") or result.get("stderr"):
        raise ValueError(f"{name} did not exit cleanly")
    if name == "xcpt4":
        # ARM enables the alignment case, omits nested finally and FP overflow.
        return check_cases(result, {58, 61, 62}, exact=True)
    if result["stdout"].splitlines() != BANNERS[name]:
        raise ValueError(f"incorrect {name} transcript")
    return {"passed": len(BANNERS[name]), "skipped": []}


def fixtures(root: Path, arch: str):
    for toolset in ("vs2019", ""):
        for gs in ("gs", "no-gs"):
            for opt in ("o0", "o2"):
                base = root / toolset / arch / "native" / gs / opt
                suffix = f"-msvc-{arch}-native-{gs}-{opt}"
                for name in (*BANNERS, "xcpt4"):
                    folder = "abi-probe" if name == "seh_probe" else "windows-seh-tests"
                    files = [base / folder / f"{name}{suffix}.exe"]
                    if name == "xframe_eh_exe":
                        files.append(base / folder / f"xframe_eh_dll{suffix}.dll")
                    yield name, files


def stage(root: Path, arch: str, name: str, files: list[Path], directory: Path,
          *, verify: bool = False, runtime_root: Path | None = None) -> dict:
    record = {"arch": arch, "image": files[0].relative_to(root).as_posix(), "sha256": {}}
    # xframe loads its unsuffixed DLL from the executable's directory.
    inputs = [(p, name + ".exe" if p == files[0] else "xframe_eh_dll.dll") for p in files]
    if runtime_root is not None:
        # Both machines import the same filename. A shared PATH can resolve
        # the other architecture's runtime before the right one.
        runtime = runtime_root / arch / "vcruntime140.dll"
        inputs.append((runtime, runtime.name))
    for path, filename in inputs:
        if machine(path) != MACHINES[arch]:
            raise ValueError(f"wrong machine for {path}")
        target = directory / filename
        if not verify:
            shutil.copyfile(path, target)
        digest = hashlib.sha256(target.read_bytes()).hexdigest()
        if digest != hashlib.sha256(path.read_bytes()).hexdigest():
            raise ValueError(f"fixture mismatch for {path}")
        record["sha256"][target.name] = digest
    return record


def export_arm32(root: Path, directory: Path) -> None:
    """Prepare a fresh capture kit for a machine without Python."""
    directory.mkdir(parents=True)
    commands = ["@echo off", "setlocal EnableExtensions DisableDelayedExpansion",
                'cd /d "%~dp0" || exit /b 1', "mkdir results || exit /b 1",
                "ver >results\\host.txt", "set PROCESSOR_ARCHITECTURE >>results\\host.txt"]
    for index, (name, files) in enumerate(fixtures(root, "arm")):
        folder = directory / str(index)
        folder.mkdir()
        stage(root, "arm", name, files, folder)
        # Names come from the fixed fixture matrix. Never interpolate a user path.
        commands.extend([f"echo Running {index} {name}",
                         f"cd {index} || exit /b 1",
                         f".\\{name}.exe >..\\results\\{index}.out 2>..\\results\\{index}.err",
                         f">..\\results\\{index}.rc echo %errorlevel%",
                         "cd .. || exit /b 1"])
    commands.append("echo Capture complete. Verify the directory on the build host.")
    (directory / "run.cmd").write_bytes(("\r\n".join(commands) + "\r\n").encode("ascii"))


def collect_arm32(root: Path, directory: Path) -> dict:
    """Validate the bytes and transcripts, without attesting the execution host."""
    observations = []
    results = directory / "results"
    for index, (name, files) in enumerate(fixtures(root, "arm")):
        record = stage(root, "arm", name, files, directory / str(index), verify=True)
        result = {"exit_code": int((results / f"{index}.rc").read_text(encoding="ascii")),
                  "stdout": (results / f"{index}.out").read_text(encoding="ascii"),
                  "stderr": (results / f"{index}.err").read_text(encoding="ascii")}
        try:
            record["cases"] = check_result(name, result)
        except ValueError as error:
            raise ValueError(f"{record['image']}: {error}") from error
        record["result"] = result
        observations.append(record)
    return {"evidence": "offline transcripts", "observations": observations}


def observe(root: Path, arch: str, results: list, runtime_root: Path | None = None) -> None:
    for name, files in fixtures(root, arch):
        with tempfile.TemporaryDirectory() as directory:
            record = stage(root, arch, name, files, Path(directory), runtime_root=runtime_root)
            results.append(record)
            result = run_image(Path(directory) / f"{name}.exe", [], os.environ.copy(), 30)
            record["result"] = result
            try:
                record["cases"] = check_result(name, result)
            except ValueError as error:
                record["failure"] = str(error)
                print(record["image"], error, result.get("error", result.get("exit_code")))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path, help="pinned corpus/windows-eh/msvc directory")
    parser.add_argument("--output", type=Path, help="JSON report (required except for export)")
    offline = parser.add_mutually_exclusive_group()
    offline.add_argument("--export-arm32", type=Path, metavar="NEW_DIR",
                         help="stage the pinned programs and run.cmd for a Windows ARM32 target")
    offline.add_argument("--collect-arm32", type=Path, metavar="DIR",
                         help="verify a returned kit and transcripts without claiming a native run")
    parser.add_argument("--require-arm32", action="store_true")
    parser.add_argument("--runtime-root", type=Path,
                        help="stage <root>/<arm or aarch64>/vcruntime140.dll beside each native test")
    args = parser.parse_args()
    if args.runtime_root and (args.export_arm32 or args.collect_arm32):
        parser.error("--runtime-root requires direct execution on Windows")
    if args.require_arm32 and (args.export_arm32 or args.collect_arm32):
        parser.error("--require-arm32 requires direct execution on Windows")
    if args.export_arm32:
        if args.output:
            parser.error("--output is only for verification")
        export_arm32(args.root, args.export_arm32)
        return 0
    if not args.output:
        parser.error("--output is required for verification")
    if args.collect_arm32:
        report = collect_arm32(args.root, args.collect_arm32)
        args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        return 0
    host = native_machine()
    arches = profiles(host, host == MACHINES["aarch64"] and supports_arm32())
    print(f"Windows {platform.version()}, native {host:#x}, executable profiles {arches}")
    results = []
    report = {"windows": platform.version(), "native": host, "profiles": arches,
              "arm32_supported": "arm" in arches, "observations": results}
    try:
        for arch in arches:
            observe(args.root, arch, results, args.runtime_root)
        if "arm" not in arches:
            print("ARM32 execution unavailable on this host")
            if args.require_arm32:
                return 1
        failures = sum("failure" in r for r in results)
        print(f"{len(results)} processes, {failures} failures")
        return int(failures != 0)
    finally:
        args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    raise SystemExit(main())

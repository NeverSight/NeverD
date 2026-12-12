"""Build the original inputs from MsvcSourceEHTests.cpp on diagnostic CI."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


CASES = {
    "LadderFixture": "ACatchLadderAndCatchBlocksWithStatesRunAsTheOriginalDoes",
    "ThrowFixture": "TranslatedThrowsReachNativeCatchesAsTheOriginalDoes",
    "CatchFixture": "ClassCatchesCopyAndDestroyAsTheOriginalDoes",
    "RelayFixture": "CleanupsAndARethrowPassTheUnwindAsTheOriginalDoes",
    "OuterFixture": "ACatchBlockThrowsToAnOuterTryOfItsFunction",
    "ScalarFixture": "AScalarCatchRunsAsTheOriginalDoes",
    "RustFixture": "ARustPanicUnwindsAsTheOriginalDoes",
}


def extract(source, fixture):
    literal = re.search(
        rf'constexpr const char \*{fixture}\s*=\s*R"(?P<tag>cpp|rust)'
        r'\((?P<body>.*?)\)(?P=tag)";',
        source, re.DOTALL,
    )
    if not literal or f'TEST(MsvcSourceEH, {CASES[fixture]})' not in source:
        raise ValueError(f"Missing test or source literal for {fixture}")
    return literal["body"].encode("utf-8")


def compile_cxx(cl, directory, handler, level):
    source = directory / "fixture.cpp"
    obj = directory / "original.obj"
    exe = directory / "original.exe"
    args = [cl, "/nologo", "/EHs", "/MD", "/Zi", "/Fd" + str(directory / "fixture.pdb"),
            "/DmainCRTStartup=neverd_wine_entry", "/" + level]
    if handler == "FH3":
        args.append("/d2FH4-")
    args += ["/c", str(source), "/Fo" + str(obj)]
    link = [cl, "/nologo", "/MD", "/Fe" + str(exe), str(obj),
            "legacy_stdio_definitions.lib", "msvcprt.lib", "/link", "/DEBUG", "/INCREMENTAL:NO"]
    subprocess.run(args, check=True)
    subprocess.run(link, check=True)
    return [args, link]


def compile_rust(cl, rustc, directory):
    linker = Path(cl).with_name("link.exe")
    if not linker.is_file():
        raise FileNotFoundError(linker)
    args = [rustc, "-C", "opt-level=2", "-g", str(directory / "fixture.rs"),
            "-o", str(directory / "original.exe"), "-C", "linker=" + str(linker),
            "-C", "link-arg=/PDB:" + str(directory / "original.pdb")]
    subprocess.run(args, check=True)
    return [args]


def preserve(directory, destination, fixture, profile, source, commands):
    destination.mkdir(parents=True)
    hashes = {}
    for name in ("original.exe", "original.pdb"):
        product = directory / name
        if product.stat().st_size == 0:
            raise ValueError(f"Empty linked product: {product}")
        shutil.copyfile(product, destination / name)
        hashes[name] = hashlib.sha256(product.read_bytes()).hexdigest()
    with (destination / "stdout.txt").open("wb") as capture:
        original = subprocess.run([str(directory / "original.exe")], stdout=capture,
                                  stderr=subprocess.STDOUT, timeout=240)
    record = {
        "source_revision": os.environ.get("GITHUB_SHA"),
        "case": "MsvcSourceEH." + CASES[fixture],
        "fixture": fixture,
        "configuration": profile,
        "fixture_sha256": hashlib.sha256(source).hexdigest(),
        "products": hashes,
        "commands": commands,
        "original_exit": original.returncode,
    }
    (destination / "build.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")
    original.check_returncode()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cl", required=True)
    parser.add_argument("--rustc", required=True)
    args = parser.parse_args()
    owner = Path("unittests/lift/eh/MsvcSourceEHTests.cpp").read_text(encoding="utf-8")
    out = Path("msvc-originals")
    for fixture, case in CASES.items():
        source = extract(owner, fixture)
        with tempfile.TemporaryDirectory(prefix="neverd-msvc-source-eh-") as scratch:
            directory = Path(scratch).resolve()
            if fixture == "RustFixture":
                (directory / "fixture.rs").write_bytes(source)
                commands = compile_rust(args.cl, args.rustc, directory)
                preserve(directory, out / case / "Rust-O2", fixture, "Rust-O2", source, commands)
                continue
            (directory / "fixture.cpp").write_bytes(source)
            for handler in ("FH4", "FH3"):
                for level in ("Od", "O2"):
                    profile = f"{handler}-{level}"
                    print(f"MsvcSourceEH.{case} {profile}", flush=True)
                    commands = compile_cxx(args.cl, directory, handler, level)
                    preserve(directory, out / case / profile, fixture, profile, source, commands)


if __name__ == "__main__":
    main()

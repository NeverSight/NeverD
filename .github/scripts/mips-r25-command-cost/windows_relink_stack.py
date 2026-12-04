"""Measure the parsed relink entry with the same native Windows stack reservation."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
from zipfile import ZipFile

import balanced_release
from measure import direct, read, write
from release_clients import capture
from stock_lld import NEW, OLD, PACKAGES, digest, output, run

PRODUCT = "e81856ab455605b93521ce2f6be7c1ee57c37834"
PARENT = "3d8b0efb91897ec916f716fc30c46d49f570991f"
MAIN = "1568ac78101f414dd398d0a96ee1baa5778302172d2f18966c90ff9b81c3d474"
METHOD = Path(__file__).resolve().parent


def stack_size(path):
    image = path.read_bytes()
    pe, = struct.unpack_from("<I", image, 0x3c)
    assert image[pe:pe + 4] == b"PE\0\0"
    assert struct.unpack_from("<H", image, pe + 24)[0] == 0x20b
    return struct.unpack_from("<Q", image, pe + 24 + 72)[0]


def parsed_entry(source):
    declaration = source.index("static int realMain(")
    stop = source.index("// LLVM's default reaction", declaration)
    source = source[:declaration] + "static int dispatchCommand(int, char *Argv[]);\n\n" + source[stop:]
    definition = "static int realMain(int Argc, char *Argv[])"
    assert source.count(definition) == 1
    source = source.replace(definition, "int main(int Argc, char *Argv[])")
    marker = "  // These are handled before the shared session load"
    assert source.count(marker) == 1
    return source.replace(marker, """  // A source-backed relink needs the input loader and the external linker.
  if (PatchCmd && PatchRelink.getNumOccurrences())
    return dispatchCommand(Argc, Argv);
  return neverd::runWithLargeStack(dispatchCommand, Argc, Argv);
}

static int dispatchCommand(int, char *Argv[]) {
""" + marker)


def build():
    repo = Path("consumer").resolve()
    target = repo / "build-check"
    assert output("git", "rev-parse", "HEAD", cwd=repo) == PRODUCT
    data = repo / "tools/neverd/neverd.cpp"
    cmake = data.with_name("CMakeLists.txt")
    original = data.read_bytes()
    cc = cmake.read_bytes()
    assert hashlib.sha256(data.read_text(encoding="utf-8").encode()).hexdigest() == MAIN
    _, _, sdk = PACKAGES["Windows"]
    records = {}
    def collect(name):
        run(sys.executable, "scripts/build.py", target, "--config", "Release", "--parallel", "4", "--target", "neverd", cwd=repo)
        rec = capture(repo, target, name, NEW, sdk)
        rec["stack_reserve"] = stack_size(Path("release-clients", name, "neverd.exe"))
        rec["main"] = digest(data)
        rec["cmake"] = digest(cmake)
        records[name] = rec
    try:
        collect("stock")
        cmake.write_bytes(cc + b'\nif(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8)\n  target_link_options(neverd PRIVATE "/STACK:134217728")\nendif()\n')
        collect("reserved")
        data.write_text(parsed_entry(original.decode().replace("\r\n", "\n")), encoding="utf-8")
        collect("caller")
    finally:
        cmake.write_bytes(cc)
        data.write_bytes(original)
    assert records["reserved"]["stack_reserve"] == records["caller"]["stack_reserve"] == 128 * 1024 * 1024
    assert records["stock"]["stack_reserve"] <= records["caller"]["stack_reserve"]
    assert len({v["files"]["neverd.dll"] for v in records.values()}) == 1
    write(Path("current-tools.json"), records)


def verify_dispatch(clients, driver):
    archive = METHOD / "fresh.zip"
    assert digest(archive) == archive.with_suffix(".sha256").read_text().split()[0]
    results = {}
    with tempfile.TemporaryDirectory() as raw, ZipFile(archive) as z:
        work = Path(raw) / "验证 MIPS"
        work.mkdir()
        case = json.loads(z.read("inputs.json"))["cases"]["o32-le/native"]
        manifest = case["manifest"]
        for name, checksum in case["inputs"].items():
            assert Path(name).name == name
            (work / name).write_bytes(z.read("objects/" + checksum))
            assert digest(work / name) == checksum
        write(work / "build.json", manifest)
        direct(driver, manifest, "original", work / "previous.elf", work)
        for mode in ("section", "inplace"):
            expected = direct(driver, manifest, mode, work / "expected.elf", work)
            for name in ("stock", "reserved", "caller"):
                exe = clients[name] / "neverd.exe"
                dest = work / "更新 image.elf"
                argv = ["patch", "previous.elf", "--mode=" + mode, "--relink=build.json",
                        "--linker-path=" + str(driver), "-o", dest.name]
                rsp = work / "参数.rsp"
                rsp.write_text(subprocess.list2cmdline(argv), encoding="utf-8")
                for kind, args in (("argv", argv), ("response", ["@" + str(rsp)])):
                    dest.unlink(missing_ok=True)
                    subprocess.run([exe, *args], cwd=work, check=True, capture_output=True, timeout=45)
                    assert digest(dest) == expected
                    results["/".join((name, mode, kind))] = expected
        for name in ("stock", "reserved", "caller"):
            exe = clients[name] / "neverd.exe"
            r = subprocess.run([exe, "patch", "previous.elf", "--linker-path=" + str(driver)],
                               cwd=work, capture_output=True, timeout=30)
            assert r.returncode == 1 and b"requires --relink" in r.stderr
    return results


def measure(study):
    historical = Path("historical")
    toolchains = read(historical / "products/toolchains.json")
    old = read(historical / "products/clients.json")["clients"]["old"]
    trusted = read(METHOD / "windows-stack-control.json")
    assert old["files"] == trusted["files"]
    assert {k: r["hash"] for k, r in toolchains.items()} == trusted["drivers"]
    new = read(Path("current-tools.json"))
    assert old["source"] == PARENT and all(v["source"] == PRODUCT for v in new.values())
    drivers = {key: (historical / "drivers" / key / "ld.lld.exe").resolve() for key in ("r25", "candidate")}
    clients = {"old": (historical / "release-clients/old").resolve(), **{k: Path("release-clients", k).resolve() for k in new}}
    for name, path in clients.items():
        receipt = old if name == "old" else new[name]
        assert {f.name: digest(f) for f in path.iterdir()} == receipt["files"]
    for k, path in drivers.items():
        assert digest(path) == toolchains[k]["hash"]
        assert toolchains[k]["revision"] == (OLD if k == "r25" else NEW)
    base = ("reserved", "candidate") if study == "isolate" else ("old", "r25")
    candidate = ("caller", "candidate")
    balanced_release.CELLS = dict(a=base, c=base, b=candidate, d=candidate)
    balanced_release.CLIENT = PRODUCT
    dest = Path("results").resolve()
    balanced_release.measure(dest, clients, drivers)
    write(dest / "dispatch.json", verify_dispatch(clients, drivers["candidate"]))
    receipt = read(dest / "measurement.json")
    assert receipt["commands"] == 6912 and receipt["warmups"] == 2304
    write(dest / "native-tools.json", dict(historical=old, product=new, drivers=toolchains, matrix=balanced_release.CELLS))
    print("Measured the original and candidate Windows entry points", study, flush=True)


def execute(root):
    sys.path.insert(0, str(Path("scripts").resolve()))
    from check_mips_elf_relink import Profile
    import check_mips_relink_float_archive as fixture
    records = {}
    for study in ("isolate", "release"):
        group = root / ("stack-" + study)
        sample = read(group / "measurement.json")
        assert sample["controller"] == os.environ["GITHUB_SHA"] and sample["consumer"] == PRODUCT
        assert digest(group / "timings.json") == sample["raw"]
        cases = {}
        for path in sorted(group.rglob("hashes.json")):
            key = path.parent.relative_to(group).as_posix()
            abi, order = key.split("/")[-2].split("-")
            cases[key] = fixture.execute(Profile(abi, order == "le"), path.parent, read(path))
        assert len(cases) == 288
        records[study] = cases
    write(root / "execution.json", records)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--build", action="store_true")
    action.add_argument("--measure", choices=("release", "isolate"))
    action.add_argument("--execute", type=Path)
    args = parser.parse_args()
    if args.build:
        build()
    elif args.measure:
        measure(args.measure)
    else:
        execute(args.execute)

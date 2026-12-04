"""Build three native LLD versions in one Release configuration, retaining each recorded executable."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import xml.etree.ElementTree as ET

ROOT = Path.cwd().resolve()
FORK = ROOT / "toolchain-src"
BUILD = ROOT / "build-tools"
REVISIONS = {
    "r25": "a18ac53d7f062522d6667c2f6afc2236764e8c29",
    "r26": "57b005c9e6d71aaa757007f17d2c079dae269838",
    "trial": "7ec77018e028173810fae350c37d4d40a23aa03f",
}


def run(*args, cwd=ROOT):
    subprocess.run(list(map(str, args)), cwd=cwd, check=True)


def output(*args, cwd=ROOT):
    return subprocess.check_output(list(map(str, args)), cwd=cwd, text=True).strip()


def checksum(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def main():
    forbidden = {"LLVM_OVERRIDE_PRODUCER", "LLVM_FORCE_VC_REVISION", "LLD_VERSION"}
    assert not forbidden.intersection(os.environ)
    assert output("git", "rev-parse", "HEAD", cwd=FORK) == REVISIONS["trial"]
    assert output("git", "rev-parse", "HEAD^", cwd=FORK) == REVISIONS["r26"]
    assert output("git", "rev-parse", "HEAD^^", cwd=FORK) == REVISIONS["r25"]
    opts = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DLLVM_USE_LINKER=lld",
            "-DLLVM_TARGETS_TO_BUILD=Mips", "-DLLVM_ENABLE_PROJECTS=lld",
            "-DLLVM_INCLUDE_TESTS=ON", "-DLLVM_INCLUDE_EXAMPLES=OFF", "-DLLVM_INCLUDE_BENCHMARKS=OFF",
            "-DLLVM_PARALLEL_LINK_JOBS=1", "-DLLVM_ENABLE_ASSERTIONS=OFF", "-DLLVM_ENABLE_RTTI=ON",
            "-DLLVM_ENABLE_ZLIB=OFF", "-DLLVM_ENABLE_ZSTD=OFF", "-DLLVM_ENABLE_LIBXML2=OFF",
            "-DCMAKE_C_COMPILER_LAUNCHER=sccache", "-DCMAKE_CXX_COMPILER_LAUNCHER=sccache"]
    records = {}
    for label, rev in REVISIONS.items():
        run("git", "checkout", "--quiet", "--detach", rev, cwd=FORK)
        assert not output("git", "status", "--porcelain", "--untracked-files=no", cwd=FORK)
        run("cmake", "-S", FORK / "llvm", "-B", BUILD, *opts)
        run("cmake", "--build", BUILD, "--parallel", "4", "--target", "lld", "BitstreamTests",
            "llvm-bcanalyzer", "llvm-ar", "llvm-nm")
        folder = ROOT / "readers" / label
        folder.mkdir(parents=True)
        unit = folder / "bitstream-tests.xml"
        run(BUILD / "unittests/Bitstream/BitstreamTests", "--gtest_output=xml:" + str(unit))
        report = ET.parse(unit).getroot()
        assert int(report.attrib["tests"]) >= 15 and int(report.attrib["failures"]) == 0
        assert int(report.attrib["errors"]) == 0
        added = [case for case in report.iter("testcase")
                 if case.get("classname") == "BitstreamReaderTest" and case.get("name") == "ConsecutiveVBR6Operands"]
        if label == "trial":
            assert len(added) == 1 and added[0].get("result") == "completed"
        else:
            assert not added
        extra_tools = {}
        for name in ("llvm-bcanalyzer", "llvm-ar", "llvm-nm"):
            shutil.copy2(BUILD / "bin" / name, folder / name)
            extra_tools[name] = checksum(folder / name)
        exe = folder / "ld.lld"
        shutil.copy2(BUILD / "bin/lld", exe)
        banner = output(exe, "--version")
        assert rev in banner and rev in (BUILD / "include/llvm/Support/VCSRevision.h").read_text()
        libs = {p.name: checksum(p) for p in (BUILD / "lib").glob("*.a")
                if p.name in {"libLLVMCore.a", "libLLVMBitReader.a", "libLLVMBitstreamReader.a", "libLLVMObject.a",
                              "libLLVMMipsCodeGen.a", "libLLVMLTO.a", "liblldELF.a"}}
        assert len(libs) == 7
        records[label] = dict(revision=rev, banner=banner, binary=checksum(exe), unit=checksum(unit), libs=libs, inspection_tools=extra_tools)
        print(label, banner, flush=True)
    (ROOT / "readers/build.json").write_text(json.dumps(dict(options=opts, variants=records), indent=2) + "\n")


if __name__ == "__main__":
    main()

"""Build two stock native LLDs against their respective published or CI-produced SDKs."""
from pathlib import Path
import hashlib
import json
import os
import platform
import shutil
import subprocess

ROOT = Path.cwd()
OLD = "a18ac53d7f062522d6667c2f6afc2236764e8c29"
NEW = "57b005c9e6d71aaa757007f17d2c079dae269838"
CLIENT = "3d8b0efb91897ec916f716fc30c46d49f570991f"
PACKAGES = {
    "Darwin": ("neverd-llvm-macos-arm64.tar.xz",
               "c8c2af5f7cbf64854a89c6d217db259d47305f0e0aa79ec726fc81cb771b07b7",
               "000aab770ff34a4e42e651b7e4fc802121504e648f4d42ace6cebb22fd4731a2"),
    "Linux": ("neverd-llvm-linux-x86_64.tar.xz",
              "d0766b00396697ea82b2535be2916b5b8be97256592339fd00fa8b7b6dc6b9cb",
              "b6effb3867abf27f68c682f6c89dee83cac955f79485fcc601c9a09df20e8054"),
    "Windows": ("neverd-llvm-windows-x64.zip",
                "1b287180db80b08539143e43f557ff1733c89a8634f3f301e8ecf669dc9173ae",
                "ba2d2421b015c8c6714f31cee3ff9a563cf27fc391814e7e188eed9cec3fda8d"),
}
EXE = ".exe" if os.name == "nt" else ""


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def output(*args, cwd=ROOT):
    return subprocess.check_output(list(map(str, args)), cwd=cwd, text=True).strip()


def run(*args, cwd=ROOT):
    subprocess.run(list(map(str, args)), cwd=cwd, check=True)


def build():
    if {"LLVM_FORCE_VC_REVISION", "LLVM_OVERRIDE_PRODUCER", "LLD_VERSION"} & os.environ.keys():
        raise ValueError("A compiler revision override is active")
    host = platform.system()
    name, old_hash, new_hash = PACKAGES[host]
    fork = ROOT / "fork"
    client = ROOT / "consumer"
    assert output("git", "rev-parse", "HEAD", cwd=client) == CLIENT
    assert output("git", "rev-parse", "HEAD:third_party/llvm-project", cwd=client) == OLD
    assert output("git", "rev-parse", "HEAD", cwd=fork) == NEW
    assert output("git", "rev-parse", "HEAD^", cwd=fork) == OLD
    run("git", "remote", "set-url", "origin", "https://github.com/NeverSight/llvm-project", cwd=fork)

    cache = (client / "build-check/CMakeCache.txt").read_text().splitlines()
    llvm_dir = Path(next(s.partition("=")[2] for s in cache if s.startswith("LLVM_DIR:PATH=")))
    old_sdk = llvm_dir.parents[2]
    assert digest(old_sdk.parent / name) == old_hash
    archive = ROOT / "candidate-sdk" / name
    assert digest(archive) == new_hash
    assert archive.with_name(name + ".sha256").read_text().split() == [new_hash, name]
    parent = ROOT / "native-sdk"
    if archive.suffix == ".zip":
        shutil.unpack_archive(archive, parent, "zip")
    else:
        shutil.unpack_archive(archive, parent, "xztar", filter="data")
    new_sdk = parent / name.split(".")[0]
    options = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DLLVM_INCLUDE_TESTS=OFF",
               "-DCMAKE_C_COMPILER_LAUNCHER=sccache", "-DCMAKE_CXX_COMPILER_LAUNCHER=sccache"]
    if host == "Linux":
        options.append("-DLLVM_USE_LINKER=lld")
    tbl_build = ROOT / "build-tablegen"
    run("cmake", "-S", fork / "llvm", "-B", tbl_build, *options, "-DLLVM_TARGETS_TO_BUILD=Mips",
        "-DLLVM_INCLUDE_EXAMPLES=OFF", "-DLLVM_INCLUDE_BENCHMARKS=OFF", "-DLLVM_ENABLE_LIBXML2=OFF",
        "-DLLVM_ENABLE_ZLIB=OFF", "-DLLVM_ENABLE_ZSTD=OFF")
    run("cmake", "--build", tbl_build, "--target", "llvm-tblgen", "--parallel", "4")
    tblgen = tbl_build / "bin" / ("llvm-tblgen" + EXE)
    records = {}
    for label, rev, sdk, h in (("r25", OLD, old_sdk, old_hash), ("candidate", NEW, new_sdk, new_hash)):
        build_dir = ROOT / ("lld-" + label)
        info = (sdk / "BUILDINFO.txt").read_text()
        assert "llvm_commit: " + rev in info and "X86;ARM;AArch64;Mips" in info
        run("git", "checkout", "--detach", rev, cwd=fork)
        run("cmake", "-S", fork / "lld", "-B", build_dir, *options,
            "-DLLVM_DIR:PATH=" + (sdk / "lib/cmake/llvm").as_posix(),
            "-DLLVM_TABLEGEN_EXE:FILEPATH=" + tblgen.as_posix(), "-DLLVM_PARALLEL_LINK_JOBS=1")
        query = output("ninja", "-t", "query", "bin/lld" + EXE, cwd=build_dir)
        inputs = {(build_dir / ln.strip().lstrip("| ")).resolve() for ln in query.splitlines() if ln.startswith("    ")}
        libs = {}
        for lib in ("LLVMObject", "LLVMBitReader", "LLVMLTO", "LLVMMipsCodeGen", "LLVMMipsDesc"):
            path = sdk / "lib" / (lib + ".lib" if EXE else "lib" + lib + ".a")
            assert path.resolve() in inputs, (label, path)
            libs[lib] = digest(path)
        run("cmake", "--build", build_dir, "--target", "lld", "--parallel", "4")
        dest = ROOT / "drivers" / label / ("ld.lld" + EXE)
        dest.parent.mkdir(parents=True)
        shutil.copy2(build_dir / "bin" / ("lld" + EXE), dest)
        version = output(dest, "--version")
        assert rev in version and rev in (build_dir / "Common/VCSVersion.inc").read_text()
        records[label] = dict(revision=rev, banner=version, hash=digest(dest), sdk=h, libraries=libs)
    products = ROOT / "products"
    products.mkdir(exist_ok=True)
    (products / "toolchains.json").write_text(json.dumps(records, indent=2) + "\n")


if __name__ == "__main__":
    build()

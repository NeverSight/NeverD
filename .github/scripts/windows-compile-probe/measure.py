"""Measure unchanged Release semantic test object targets with ordinary includes and a CMake precompiled fixture."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import time
from zipfile import ZIP_STORED, ZipFile

ROOT = Path.cwd()
BUILD = ROOT / "build-ci"
RESULT = ROOT / "probe-results"
CACHE = ROOT / "build-probe-sccache"
ENV = {**os.environ, "SCCACHE_DIR":str(CACHE)}
ENV.pop("SCCACHE_GHA_ENABLED", None)

def cmd(*args, capture=False, check=True):
    return subprocess.run([str(x) for x in args], cwd=ROOT, env=ENV,
                          check=check, text=True, capture_output=capture)

def sha(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()

def save(path, data):
    path.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n", encoding="utf-8")

def version(*args):
    return cmd(*args, capture=True).stdout.strip()

def configure(pch):
    options = [
        "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl",
        "-DCMAKE_C_COMPILER_LAUNCHER=sccache", "-DCMAKE_CXX_COMPILER_LAUNCHER=sccache",
        "-DBUILD_TESTING=ON", "-DNEVERD_BUILD_WEB_MCP=ON", "-DNEVERD_BUILD_PLUGINS=ON",
        "-DNEVERD_ENABLE_PYTHON_PLUGINS=ON", "-DNEVERD_ENABLE_BINARY_CORPUS_TESTS=ON",
        "-DNEVERD_ENABLE_DRIVER_EMULATION=ON", "-DNEVERD_LLVM_PREBUILT=ON", "-DPython3_EXECUTABLE="+sys.executable,
        "-DNEVERD_OBJC_TEST_CLANG_EXECUTABLE=" + os.environ["NEVERD_SOURCE_CLANG"],
        "-DNEVERD_ARM64E_TEST_CLANG_EXECUTABLE=" + os.environ["NEVERD_SOURCE_CLANG"],
        "-DNEVERD_IR_TEST_CLANG_EXECUTABLE=" + os.environ["NEVERD_IR_CLANG"],
        "-DCMAKE_PROJECT_TOP_LEVEL_INCLUDES=" + str(Path(__file__).resolve().with_name("fixture.cmake")),
        "-DNEVERD_MEASURE_SEMANTIC_PCH=" + ("ON" if pch else "OFF"),
    ]
    cmd("cmake", "-S", ".", "-B", BUILD, "-G", "Ninja", *options)

def sample(pch):
    entries = json.loads((BUILD / "compile_commands.json").read_bytes())
    available = []
    for row in entries:
        src = Path(row["file"])
        if not src.is_relative_to(ROOT / "unittests/semantic"):
            continue
        # Ninja's object target names are relative to the build tree. MSVC's
        # compilation database can report the very same outputs as full paths.
        output = Path(row["directory"]) / row["output"]
        obj = output.resolve().relative_to(BUILD).as_posix()
        if "/NeverDSemanticTests.dir/" not in obj:
            continue
        if src.suffix != ".cpp" or 'NEVERD_TEST_CLANG=' in row["command"]:
            continue
        content = src.read_text(encoding="utf-8")
        if '#include "SemanticRoundTripFixture.h"' not in content:
            continue
        if pch != ("/yu" in row["command"].lower()):
            raise RuntimeError(f"Expected precompiled header setting differs for {src.name}")
        available.append((src.relative_to(ROOT).as_posix(), obj))
    available.sort()
    if len(available) < 700:
        raise RuntimeError(f"Unexpected semantic compilation database ({len(available)} fixture sources)")
    # Thirty-two evenly spaced translation units, with a different source for the warmup.
    choices = [available[i*len(available)//33] for i in range(1,33)]
    return available[0], choices

def build(files):
    start = time.perf_counter()
    cmd(sys.executable, "scripts/build.py", BUILD, "--config", "Release", "--parallel", "4",
        "--target", *[obj for _,obj in files])
    return round(time.perf_counter()-start, 3)

def object_bytes(path):
    data = path.read_bytes()
    if data[:4] == b"\0\0\xff\xff":
        sections = struct.unpack_from("<I", data, 44)[0]
        offset = 56
    else:
        sections = struct.unpack_from("<H", data, 2)[0]
        offset = 20 + struct.unpack_from("<H", data, 16)[0]
    if not 0 < sections <= (len(data)-offset)//40:
        raise ValueError(f"{path.name} has an invalid COFF section table")
    code = []
    for i in range(sections):
        entry = offset+i*40
        size, pos = struct.unpack_from("<II", data, entry+16)
        flags, = struct.unpack_from("<I", data, entry+36)
        if size and flags & 0x20:
            if pos+size > len(data):
                raise ValueError(f"{path.name} has an invalid code section")
            code.append(hashlib.sha256(data[pos:pos+size]).digest())
    if not code:
        raise ValueError(f"{path.name} has no compiled code")
    return dict(file=hashlib.sha256(data).hexdigest(), code_sections=len(code),
                code_payloads=hashlib.sha256(b"".join(sorted(code))).hexdigest())

def cache_stats():
    return json.loads(version("sccache", "--show-stats", "--stats-format=json"))

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("role", choices=["prime","replay"])
    role = parser.parse_args().role
    RESULT.mkdir(exist_ok=True)
    cmd("sccache", "--stop-server", check=False)
    bundle = RESULT / "cache.zip"
    if role == "replay":
        prior = json.loads((RESULT / "prime.json").read_bytes())
        if sha(bundle) != prior["archive"]["sha256"]:
            raise ValueError("The received compiler cache differs from the first runner")
        with ZipFile(bundle) as z:
            z.extractall(CACHE)
    cmd("sccache", "--start-server")
    where = version("sccache","--show-stats")
    if not any("local" in line.lower() for line in where.splitlines() if "cache location" in line.lower()):
        raise RuntimeError("The experiment requires sccache's local disk backend")
    head = version("git","rev-parse","HEAD")
    fork = version("git","rev-parse","HEAD:third_party/llvm-project")
    record = dict(head=head, fork=fork, image=os.environ.get("ImageVersion"), sccache=version("sccache","--version"),
                  compiler=sha(Path(shutil.which("cl"))), builds={})
    if role == "replay" and any(record[k] != prior[k] for k in ("head","fork","compiler","sccache")):
        raise ValueError("Compiler or source identity changed between native runners")
    # Reverse treatment order on the second runner.
    for pch in ((False,True) if role=="prime" else (True,False)):
        label = "pch" if pch else "ordinary"
        configure(pch)
        warmup, samples = sample(pch)
        preparation = build([warmup])
        for _,obj in samples:
            (BUILD/obj).unlink(missing_ok=True)
        cmd("sccache", "--zero-stats")
        elapsed = build(samples)
        stats = cache_stats()
        objects = {src:object_bytes(BUILD/obj) for src,obj in samples}
        # Evict only the disposable sample outputs. The build graph and local cache stay live.
        for _,obj in samples:
            (BUILD/obj).unlink()
        cmd("sccache","--zero-stats")
        repeated = build(samples)
        warm = cache_stats()
        again = {src:object_bytes(BUILD/obj) for src,obj in samples}
        code_matches = sum(o["code_payloads"] == again[src]["code_payloads"] for src,o in objects.items())
        if code_matches != len(samples):
            raise ValueError(f"{label} produced different code payloads on the same runner")
        record["builds"][label] = dict(prepare_seconds=preparation,first_seconds=elapsed,repeat_seconds=repeated,
                                       first_stats=stats,warm_stats=warm,objects=objects)
        print(label, "32 native compile targets", elapsed, "seconds, immediate rebuild", repeated, flush=True)
    cmd("sccache","--stop-server")
    if role == "prime":
        with ZipFile(bundle,"w",ZIP_STORED) as z:
            for p in sorted(CACHE.rglob("*")):
                if p.is_file():
                    z.write(p,p.relative_to(CACHE).as_posix())
        record["archive"]=dict(bytes=bundle.stat().st_size,sha256=sha(bundle))
    else:
        record["restored"]=prior["archive"]
        record["same_code_across_runners"]={k:sum(v["code_payloads"]==prior["builds"][k]["objects"][src]["code_payloads"]
                          for src,v in run["objects"].items()) for k,run in record["builds"].items()}
    normal=record["builds"]["ordinary"]["objects"];pch=record["builds"]["pch"]["objects"]
    if normal.keys()!=pch.keys():
        raise ValueError("The two treatments compiled different source files")
    record["equal_code_payloads_across_header_modes"]=sum(normal[k]["code_payloads"]==pch[k]["code_payloads"] for k in normal)
    save(RESULT/(role+".json"),record)

if __name__ == "__main__":
    main()

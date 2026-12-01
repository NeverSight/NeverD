"""Preserve the complete public Release and the exact fork linker for this runner."""
from pathlib import Path
import hashlib, json, os, shutil, subprocess, sys

# LLD chooses its driver from argv[0], including the name of a symlink.
repo, build, linker, dest = [Path(a).absolute() for a in sys.argv[1:5]]
tag, revision, fork = sys.argv[5:]
def git(*args):
    return subprocess.check_output(["git", "-C", repo, *args], text=True).strip()
def sha(f):
    with f.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()

assert git("rev-parse", "HEAD") == revision
assert git("rev-parse", "HEAD:third_party/llvm-project") == fork
version = subprocess.check_output([linker, "--version"], text=True).strip()
assert "https://github.com/NeverSight/llvm-project " + fork in version, version
cache = (build / "CMakeCache.txt").read_text()
assert "CMAKE_BUILD_TYPE:STRING=Release" in cache
sdk = "neverd-llvm-v23.0.0-" + tag
assert "NEVERD_LLVM_PREBUILT_TAG:STRING=" + sdk in cache
llvm = Path(next(s.partition("=")[2] for s in cache.splitlines() if s.startswith("LLVM_DIR:PATH=")))
source_entry = next(s for s in cache.splitlines() if s.startswith("FETCHCONTENT_SOURCE_DIR_NEVERD_WORKER_JSON:"))
source = Path(source_entry.partition("=")[2])
json_header = sha(source / "include/nlohmann/json.hpp")
assert json_header == "2432cbf7f4258453538eca193cd937fc777462ae2ce8ee9f46e6ee460ef56bea"
info = llvm.parents[2] / "BUILDINFO.txt"
assert "llvm_commit: " + fork in info.read_text()
deps = json.loads((build / ".neverd-deps/snapshot.json").read_bytes())
assert deps["schema"] == 1
depheads = {n: v["commit"] for n, v in deps["sources"].items()}
for sub in ("third_party/capstone", "third_party/unicorn", "signatures"):
    actual = subprocess.check_output(["git", "-C", repo / sub, "rev-parse", "HEAD"], text=True).strip()
    assert actual == git("rev-parse", "HEAD:" + sub)
    depheads[sub] = actual
bins = [f for f in (build / "bin").iterdir() if f.is_file() and (
    f.name in ("neverd", "neverd.exe") or f.suffix.lower() in (".dll", ".so", ".dylib") or ".so." in f.name)]
assert any(f.name in ("neverd", "neverd.exe") for f in bins)
assert any(f.name.lower() in ("neverd.dll", "libneverd.dylib", "libneverd.so") for f in bins)
dest.mkdir(parents=True)
files = {}
for f in [*bins, linker]:
    assert f.name not in files
    copied = dest / f.name
    shutil.copy2(f, copied)
    files[f.name] = sha(copied)
record = dict(neverd=revision, llvm=fork, linker_fork=fork, sdk=sdk, sdk_info=sha(info), dependencies=depheads,
              files=files, json_header=json_header, linker_version=version, image_version=os.environ.get("ImageVersion"),
              config=sha(build / "CMakeCache.txt"))
(dest / "source.json").write_text(json.dumps(record, indent=2) + "\n")
print(tag, revision, fork, version, flush=True)

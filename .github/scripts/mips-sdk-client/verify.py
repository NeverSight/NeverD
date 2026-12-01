"""Exercise both released static SDKs through the public LLVM C API on a native host."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import subprocess
from tempfile import TemporaryDirectory
from zipfile import ZIP_DEFLATED, ZipFile


def sha(path):
    with path.open("rb") as handle:
        return hashlib.file_digest(handle, "sha256").hexdigest()


def run(args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def native_client(options, tag, release, temp):
    package = release["packages"][options.host]
    installed = getattr(options, tag)
    if installed is None:
        run(["gh", "release", "download", release["tag"], "--repo", "NeverSight/llvm-project",
             "--pattern", package["archive"], "--dir", temp])
        archive = temp / package["archive"]
        if sha(archive) != package["sha256"] or archive.stat().st_size != package["bytes"]:
            raise ValueError("Downloaded LLVM archive does not match the NeverD revision")
        relocated = temp / "relocated SDK"
        relocated.mkdir()
        run(["cmake", "-E", "tar", "xf", archive], cwd=relocated)
        info, = relocated.glob("*/BUILDINFO.txt")
        installed = info.parent
    info = installed / "BUILDINFO.txt"
    metadata = dict(row.split(": ", 1) for row in info.read_text().splitlines() if ": " in row)
    if metadata["llvm_commit"] != release["llvm"] or "Mips" not in metadata["targets"].split(";"):
        raise ValueError("Installed SDK revision or target list differs from release metadata")
    build = temp / "build"
    run(["cmake", "-S", Path(__file__).resolve().parent, "-B", build, "-G", "Ninja",
         "-DCMAKE_BUILD_TYPE=Release", "-DLLVM_DIR=" + str(installed / "lib/cmake/llvm")])
    run(["cmake", "--build", build, "--parallel", "2", "--verbose"])
    client = build / ("package-consumer.exe" if options.host == "Windows" else "package-consumer")
    components = {}
    for component in ("AsmParser", "CodeGen", "Disassembler", "Desc", "Info"):
        name = "LLVMMips" + component
        name = name + ".lib" if options.host == "Windows" else "lib" + name + ".a"
        components[name] = sha(installed / "lib" / name)
    return client, {"client": sha(client), "buildinfo": sha(info), "archive": package["sha256"],
                    "components": components, "revision": release["llvm"]}


def check(case, reference, client, template, temp, archive):
    tag, profile, mode, role = case.split("/")
    abi, end = profile.split("-")
    arch = "mips" if abi == "o32" else "mips64"
    triple = arch + ("el" if end == "le" else "") + "-unknown-linux-" + {
        "o32": "gnu", "n32": "gnuabin32", "n64": "gnuabi64"}[abi]
    cpu = "mips32r2" if abi == "o32" else "mips64r2"
    ir = template.replace(b"ADJUST", b"3" if role == "calc" else b"7")
    if mode == "inline-asm":
        ir = ir.replace(b"shl i32 %x, 1", b'call i32 asm "addu $0, $1, $1", "=r,r"(i32 %x)')
    source = temp / "source.ll"
    obj = temp / "arithmetic.o"
    code = temp / "function.bin"
    listing = temp / "assembly.txt"
    source.write_bytes(ir)
    if sha(source) != reference["ir"]:
        raise ValueError("Unexpected IR bytes for " + case)
    env = {**os.environ, "PATH": ""}
    run([client, "emit", triple, cpu, abi, source, obj], env=env)
    if sha(obj) != reference["object"]:
        raise ValueError("SDK object differs from matching fork llc for " + case)
    begin = reference["offset"]
    code.write_bytes(obj.read_bytes()[begin:begin + reference["length"]])
    if sha(code) != reference["text"]:
        raise ValueError("Unexpected function bytes for " + case)
    run([client, "decode", triple, cpu, abi, code, listing], env=env)
    lines = [line.split() for line in listing.read_text().splitlines()]
    if [line[2:] for line in lines] != reference["disassembly"]:
        raise ValueError("Unexpected disassembly for " + case)
    if [(int(row[0]), int(row[1])) for row in lines] != [(p, 4) for p in range(0, len(code.read_bytes()), 4)]:
        raise ValueError("Disassembly did not consume the complete function for " + case)
    archive.write(obj, case + ".o")
    return {"object": sha(obj), "text": sha(code), "instructions": len(lines)}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("host", choices=("Linux", "macOS", "Windows"))
    parser.add_argument("out", type=Path)
    parser.add_argument("--r23", type=Path)
    parser.add_argument("--r24", type=Path)
    options = parser.parse_args()
    root = Path(__file__).resolve().parent
    releases = json.loads((root / "releases.json").read_bytes())
    references = json.loads((root / "objects.json").read_bytes())
    template = (root / "calc.ll.in").read_bytes().replace(b"\r\n", b"\n")
    options.out.mkdir(parents=True, exist_ok=True)
    result = {"host": options.host, "os": platform.platform(), "controller": os.environ.get("GITHUB_SHA"),
              "fork": {}, "objects": {}, "reference": sha(root / "objects.json")}
    bundle = options.out / "objects.zip"
    with ZipFile(bundle, "w", ZIP_DEFLATED) as archive:
        for tag, release in releases.items():
            with TemporaryDirectory(prefix="mips-sdk-") as folder:
                temp = Path(folder)
                client, data = native_client(options, tag, release, temp)
                result["fork"][tag] = data
                for case, reference in references.items():
                    if case.startswith(tag + "/"):
                        result["objects"][case] = check(case, reference, client, template, temp, archive)
    if len(result["objects"]) != 48:
        raise ValueError("Expected 48 object files")
    result["bundle"] = sha(bundle)
    (options.out / "verified.json").write_text(json.dumps(result, indent=2) + "\n")
    print(options.host, len(result["objects"]), "complete objects and disassemblies matched", flush=True)


if __name__ == "__main__":
    main()

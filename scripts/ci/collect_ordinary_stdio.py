"""Build a small x86 MSVC executable and capture its native output and link map."""
from pathlib import Path
import hashlib
import json
import os
import re
import subprocess
import sys


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def public_symbols(map_file):
    symbols = {}
    entry = re.compile(r"^\s*[\da-fA-F]+:[\da-fA-F]+\s+(\S+)\s+([\da-fA-F]{8,16})(?:\s|$)")
    for line in map_file.read_text(errors="replace").splitlines():
        match = entry.match(line)
        if match:
            symbols[match[1]] = int(match[2], 16)
    return {name: symbols[name] for name in
            ("_main", "_intro_text", "_value_text", "_last_text", "_printf")
            if name in symbols}


def main():
    out = Path(sys.argv[1]).resolve()
    out.mkdir(exist_ok=True)
    source = Path(__file__).with_name("ordinary_stdio_fixture.c").resolve()
    image = out / "ordinary-stdio.exe"
    obj = out / "ordinary-stdio.obj"
    link_map = out / "ordinary-stdio.map"
    args = ["cl", "/nologo", "/TC", "/Od", "/MD", "/W3", "/Fe" + str(image),
            "/Fo" + str(obj), str(source), "/link", "/MACHINE:X86", "/INCREMENTAL:NO",
            "/MAP:" + str(link_map)]
    subprocess.run(args, cwd=out, check=True)
    native = subprocess.run([str(image)], cwd=out, capture_output=True, timeout=30)
    expected = [b"first literal", b"value = 7", b"last literal"]
    assert native.returncode == 0 and native.stdout.splitlines() == expected and not native.stderr
    symbols = public_symbols(link_map)
    assert {"_main", "_intro_text", "_value_text", "_last_text"} <= symbols.keys()
    receipt = {"source_sha256": digest(source), "image_sha256": digest(image),
               "object_sha256": digest(obj), "map_sha256": digest(link_map),
               "revision": os.environ["GITHUB_SHA"],
               "toolset": os.environ["VCToolsVersion"], "compiler_command": args,
               "exit": native.returncode, "stdout_hex": native.stdout.hex(),
               "stderr_hex": native.stderr.hex(), "symbols": symbols}
    (out / "native.json").write_text(json.dumps(receipt, indent=2) + "\n")
    obj.unlink()
    print(native.stdout.decode(), end="")


if __name__ == "__main__":
    main()

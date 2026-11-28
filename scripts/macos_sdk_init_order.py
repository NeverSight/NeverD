"""Write a Darwin linker order file for C++ translation-unit initializers."""
import argparse
from pathlib import Path
import subprocess


def write_order(nm, output, archives):
    names = set()
    with subprocess.Popen([nm, "-arch", "all", "-j", "-U", "-p", *archives],
                          stdout=subprocess.PIPE) as process:
        for line in process.stdout:
            if line.startswith(b"__GLOBAL__sub_I_"):
                names.add(line.rstrip(b"\r\n"))
        if process.wait():
            raise subprocess.CalledProcessError(process.returncode, process.args)
    temporary = output.with_suffix(".tmp")
    temporary.write_bytes(b"".join(name + b"\n" for name in sorted(names)))
    temporary.replace(output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("nm")
    parser.add_argument("output", type=Path)
    parser.add_argument("archives", nargs="+")
    args = parser.parse_args()
    write_order(args.nm, args.output, args.archives)

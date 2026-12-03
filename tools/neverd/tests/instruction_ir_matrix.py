#!/usr/bin/env python3
"""Assemble native functions and check their instruction IR through the CLI."""

import argparse
import json
from pathlib import Path
import subprocess
import tempfile


CASES = [
    ("x86_64", "addq $3, %rax\nretq",
     ("x86_64-linux-gnu", "x86_64-apple-macos", "x86_64-windows-msvc")),
    ("x86", "addl $3, %eax\nretl",
     ("i386-linux-gnu", "i386-apple-macos", "i686-windows-msvc")),
    ("aarch64", "add x0,x0,#3\nret",
     ("aarch64-linux-gnu", "arm64-apple-macos", "aarch64-windows-msvc")),
    ("arm", "add r0,r0,#3\nbx lr", ("armv7-linux-gnueabi",)),
    ("arm", "adds r0,r0,#3\nbx lr", ("thumbv7-linux-gnueabi",)),
    ("riscv32", "addi a0,a0,3\nret", ("riscv32-unknown-elf",)),
    ("riscv64", "addi a0,a0,3\nret", ("riscv64-unknown-elf",)),
    ("powerpc", "addi 3,3,3\nblr", ("powerpc-linux-gnu",)),
    ("powerpc64le", "addis 2,12,2\naddi 2,2,0\n.localentry probe,.-probe\naddi 3,3,3\nblr",
     ("powerpc64le-linux-gnu",)),
    ("mipsel", "addiu $2,$4,3\njr $31\naddiu $2,$2,2", ("mipsel-linux-gnu",)),
    ("mips", "addiu $2,$4,3\njr $31\naddiu $2,$2,2", ("mips-linux-gnu",)),
]


def run(command, source=None):
    result = subprocess.run(command, input=source, text=True, capture_output=True, timeout=30)
    if result.returncode:
        raise RuntimeError(f"{command[0]} exited {result.returncode}: {result.stderr.strip()}")
    return result.stdout


def assemble(directory, options, arch, target, body):
    macho = "apple" in target
    coff = "windows" in target
    name = "_probe" if macho else "probe"
    lines = [".text", f".globl {name}"]
    if coff:
        lines.extend((f".def {name}", ".scl 2", ".type 32", ".endef"))
    elif not macho:
        lines.append(f".type {name},%function")
    if arch == "arm":
        lines.append(".syntax unified")
        lines.extend((".thumb", ".thumb_func") if target.startswith("thumb") else (".arm",))
    if arch.startswith("mips"):
        lines.append(".set noreorder")
    if arch == "powerpc64le":
        lines.append(".abiversion 2")
    lines.extend((f"{name}:", body))
    if not (coff or macho):
        lines.append(f".size {name},.-{name}")
    obj = directory / f"{target}.o"
    run([options.llvm_mc, f"-triple={target}", "-filetype=obj", "-o", obj], "\n".join(lines) + "\n")
    if arch.startswith("mips") or arch == "powerpc64le":
        image = obj.with_suffix(".elf")
        run([options.ld_lld, "-e", name, "-o", image, obj])
        return image, name
    return obj, name


def inspect(options, image, name, arch, target):
    def query(command, *arguments):
        return json.loads(run([options.neverd, command, image, *arguments, "--json"]))

    functions = query("funcs")
    entry = int(next(item["addr"] for item in functions if item["name"] == name), 16)
    # The linked ELFv2 function establishes its TOC before its local entry.
    pc = entry + 8 if arch == "powerpc64le" else entry
    result = query("disasm", "--func", name, "--instruction", hex(pc))
    if arch == "powerpc64le":
        local = query("disasm", "--func", hex(pc), "--instruction", hex(pc))
        if local != result:
            raise ValueError("the global and local entries produced different instruction IR")
    row, = result["occurrences"]
    if (result["architecture"] != arch or int(result["function"], 16) != entry
            or int(row["addr"], 16) != pc or len(bytes.fromhex(row["bytes"])) != row["size"]):
        raise ValueError(f"incorrect architecture, entry, instruction address or size: {result}")
    if arch == "arm" and row["mode"] != ("thumb" if target.startswith("thumb") else "arm"):
        raise ValueError(f"incorrect instruction mode: {row['mode']}")
    ops = row["operations"]
    if not any(op["opcode"] == "INT_ADD" and
               any(arg["space"] == "constant" and int(arg["offset"], 16) == 3
                   for arg in op["inputs"]) for op in ops):
        raise ValueError(f"no integer addition with constant 3 in {ops}")
    return {"architecture": arch, "address": hex(pc), "mode": row["mode"],
            "encoding": row["bytes"], "low_ops": len(ops)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--neverd", required=True)
    parser.add_argument("--llvm-mc", default="llvm-mc")
    parser.add_argument("--ld-lld", default="ld.lld")
    options = parser.parse_args()
    records = []
    with tempfile.TemporaryDirectory(prefix="neverd-instruction-ir-") as temporary:
        for arch, body, targets in CASES:
            for target in targets:
                record = {"target": target}
                try:
                    image, name = assemble(Path(temporary), options, arch, target, body)
                    record.update(inspect(options, image, name, arch, target), status="passed")
                except (OSError, RuntimeError, ValueError, KeyError,
                        StopIteration, subprocess.TimeoutExpired) as error:
                    record.update(status="failed", diagnostic=str(error))
                records.append(record)
    print(json.dumps(records, indent=2))
    return int(any(record["status"] == "failed" for record in records))


if __name__ == "__main__":
    raise SystemExit(main())

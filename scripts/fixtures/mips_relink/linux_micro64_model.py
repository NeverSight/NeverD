#!/usr/bin/env python3
"""Reproduce the two QEMU source files used by the microMIPS64 Linux qualification."""

import argparse
import hashlib
import json
from pathlib import Path
import re


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def cpu_entry(table, name):
    at = table.index(f'.name = "{name}",')
    start = table.rindex("\n    {\n", 0, at) + 1
    end = table.index("\n    },", at) + len("\n    },")
    return start, end


def cpu_table(table, fork):
    for name, before in (("microMIPS32R2-generic", "M14Kc"),
                         ("microMIPS64R2-generic", "I6400"),
                         ("microMIPS64R6-generic", "I6400")):
        start, end = cpu_entry(fork, name)
        cpu = fork[start:end]
        if name.startswith("microMIPS64"):
            cpu = cpu.replace(name, name.replace("-generic", "-linux-test"))
        if name == "microMIPS64R6-generic":
            # QEMU 8.2 reads MSA support from CP0.Config3.MSAP. Linux
            # identifies a generic virtual CPU from its company and processor ID.
            cpu = cpu.replace(" | ASE_MSA", "")
            cpu = cpu.replace(".CP0_PRid = 0,", ".CP0_PRid = 0x00010000,")
        pos, _ = cpu_entry(table, before)
        table = table[:pos] + cpu + "\n" + table[pos:]
    return table


def decoder(source, fork):
    scalar = fork[fork.index("static bool gen_micromips64_scalar"):
                  fork.index("/* Pre-R6 wide scalar instructions")]
    scalar = scalar.replace("ISA_MIPS32R6", "ISA_MIPS_R6")
    transfers = re.search(r"#if defined\(TARGET_MIPS64\)\n    case DMFC1:"
                          r".*?    case DMTC1:.*?\n#endif\n", fork, re.DOTALL)[0]
    opcodes = re.findall(r"^    DM[FT]C1 = 0x[0-9a-fA-F]+,$", fork, re.MULTILINE)
    source = source.replace("    MFC1 = ", "\n".join(opcodes) + "\n    MFC1 = ")
    source = source.replace("    case FLOAT_1BIT_FMT(MFHC1, 0):",
                            transfers + "    case FLOAT_1BIT_FMT(MFHC1, 0):")
    dispatch = source.index("static void decode_micromips32_opc(")
    first_case = source.index("    case POOL32A:", dispatch)
    wide_cases = """#ifdef TARGET_MIPS64
    case DADDIU32:
        check_insn(ctx, ISA_MIPS3);
        check_mips_64(ctx);
        gen_arith_imm(ctx, OPC_DADDIU, rt, rs, imm);
        break;
    case POOL32S:
        check_insn(ctx, ISA_MIPS3);
        check_mips_64(ctx);
        if (!gen_micromips64_scalar(ctx, rs, rt, rd)) {
            gen_reserved_instruction(ctx);
        }
        break;
#endif
"""
    return (source[:dispatch] + "#ifdef TARGET_MIPS64\n" + scalar + "#endif\n\n"
            + source[dispatch:first_case] + wide_cases + source[first_case:])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("qemu", type=Path, help="unpacked Ubuntu QEMU 8.2.2 source")
    parser.add_argument("unicorn", type=Path, help="NeverSight Unicorn source")
    parser.add_argument("output", type=Path, help="new directory for the generated files")
    args = parser.parse_args()
    evidence = (Path(__file__).resolve().parents[3] / "docs" / "evidence" /
                "mips-elf-relink-linux-2026-11-29.json")
    record = json.loads(evidence.read_bytes())["supplemental_model"]
    fork = args.unicorn / "qemu" / "target" / "mips"
    results = {}
    for name, producer, upstream in (
        ("target/mips/cpu-defs.c.inc", cpu_table, "translate_init.inc.c"),
        ("target/mips/tcg/micromips_translate.c.inc", decoder, "translate.c"),
    ):
        hashes = record["source_files"][name]
        distro = (args.qemu / name).read_bytes()
        supplied = (fork / upstream).read_bytes()
        if sha256(distro) != hashes["distribution_sha256"]:
            parser.error(f"{name} differs from the recorded distribution source")
        if sha256(supplied) != hashes["unicorn_sha256"]:
            parser.error(f"{upstream} differs from the recorded Unicorn source")
        rebuilt = producer(distro.decode(), supplied.decode()).encode()
        if sha256(rebuilt) != hashes["tested_sha256"]:
            parser.error(f"{name} differs from the system-tested file")
        results[name] = rebuilt

    args.output.mkdir(parents=True, exist_ok=False)
    for name, data in results.items():
        target = args.output / name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
        print(sha256(data), name)


if __name__ == "__main__":
    main()

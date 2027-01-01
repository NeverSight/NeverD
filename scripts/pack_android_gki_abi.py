"""Pack a public arm64 GKI module interface into scalar call declarations.

Only the ABI corpus in the Android kernel source tree is an input. Keep
the exported name, the module version CRC and the AAPCS64 scalar types.
Addresses, paths, implementation names and debug information are not used.
"""

import argparse
from pathlib import Path
import re
import xml.etree.ElementTree as ET


# Same restricted Itanium encodings as the arm64 CFI reader. A pointer's
# pointee is immaterial to the register layout. Plain char, enums, aggregates,
# vectors, floating point and variable argument lists are deliberately absent.
SCALARS = {
    "void": (0, "v"),
    "bool": (8, "b"),
    "signed char": (8, "a"),
    "unsigned char": (8, "h"),
    "short int": (16, "s"),
    "unsigned short int": (16, "t"),
    "int": (32, "i"),
    "unsigned int": (32, "j"),
    "long int": (64, "l"),
    "unsigned long int": (64, "m"),
    "long long int": (64, "x"),
    "long long unsigned int": (64, "y"),
}


def scalar(types, ref):
    seen = set()
    while ref and ref not in seen:
        seen.add(ref)
        node = types.get(ref)
        if node is None:
            break
        if node.tag == "type-decl":
            bits, code = SCALARS.get(node.get("name"), (None, None))
            return code if node.get("size-in-bits", "0") == str(bits) else None
        if node.tag == "pointer-type-def":
            target = node.get("type-id")
            if (node.get("size-in-bits") != "64" or target in seen
                    or types.get(target) is None):
                return None
            return "Pv"
        if node.tag not in ("qualified-type-def", "typedef-decl"):
            break
        ref = node.get("type-id")
    return None


def signature(types, decl):
    if not 1 <= len(decl) <= 9 or decl[-1].tag != "return":
        return None
    result = scalar(types, decl[-1].get("type-id"))
    if not result:
        return None
    params = []
    for node in decl[:-1]:
        if node.tag != "parameter" or node.get("is-variadic") == "yes":
            return None
        code = scalar(types, node.get("type-id"))
        if not code or code == "v":
            return None
        params.append(code)
    return result + ("".join(params) or "v")


def unique(nodes, key):
    # An ambiguous record cannot establish a declaration, even when one
    # of the two candidates would otherwise be excluded.
    by_id = {}
    for node in nodes:
        value = node.get(key)
        if value:
            by_id[value] = node if value not in by_id else None
    return by_id


def declarations(path):
    root = ET.parse(path).getroot()
    arch = "elf-arm-aarch64"
    if (root.tag != "abi-corpus-group" or root.get("version") != "2.0"
            or root.get("architecture") != arch):
        raise ValueError("expected the arm64 GKI ABI corpus group, version 2.0")
    kernels = root.findall("abi-corpus[@path='vmlinux']")
    if len(kernels) != 1 or kernels[0].get("architecture") != arch:
        raise ValueError("expected one arm64 kernel ABI corpus")
    kernel = kernels[0]
    types = unique(kernel.iter(), "id")
    symbols = unique(kernel.findall("elf-function-symbols/elf-symbol"), "name")
    functions = unique(kernel.iter("function-decl"), "elf-symbol-id")
    prototypes = {}
    for name, symbol in sorted(symbols.items()):
        decl = functions.get(name)
        if decl is None or symbol is None or not re.fullmatch(r"[A-Za-z_]\w{0,254}", name, re.ASCII):
            continue
        if (symbol.get("type") != "func-type" or symbol.get("binding") != "global-binding"
                or symbol.get("is-defined") != "yes" or symbol.get("alias")
                or decl.get("name") != name or decl.get("mangled-name") != name
                or decl.get("binding") != "global"):
            continue
        crc = symbol.get("crc", "")
        if not re.fullmatch(r"0x[0-9a-fA-F]{1,8}", crc) or not int(crc, 16):
            continue
        code = signature(types, decl)
        if code:
            # Keep an equivalence class for the complete source types.
            # In particular two different pointers are both represented
            # by Pv, but cannot corroborate the same unlabelled CFI group.
            key = tuple(node.get("type-id") for node in decl)
            ordinal = prototypes.setdefault(key, len(prototypes))
            yield name, int(crc, 16), code, ordinal


def pack(path, output):
    rows = [f'{{"{name}", 0x{crc:08x}u, "{code}", {ordinal}}},\n'
            for name, crc, code, ordinal in declarations(path)]
    if not rows:
        raise ValueError("no unambiguous versioned scalar function declarations")
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text("".join(rows), encoding="ascii", newline="\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("interface", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        pack(args.interface, args.output)
    except (ET.ParseError, OSError, ValueError) as error:
        parser.error(str(error))

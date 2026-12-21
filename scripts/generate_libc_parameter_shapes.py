#!/usr/bin/env python3
"""Generate include/neverd/libc/LibCParameterShapes.inc.

The fast route reads a parameter that a function only passes on to a routine
of the C library as the routine's declaration has it: so many low bytes of
an integer, a pointer to characters, a pointer to anything.  This script
takes the functions NeverD declares through their headers (the registry in
lib/libc/LibCNames.cpp) and asks clang's JSON AST of those headers what each
parameter is, one letter a parameter.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import sys
import tempfile

import generate_libc_pointer_params as pointers

OUTPUT = pointers.HEADERS / "LibCParameterShapes.inc"

# The integer types of the LP64 data model, by their bytes: one, two, four
# and eight.
INTEGERS = {
    "_Bool": "b", "char": "b", "signed char": "b", "unsigned char": "b",
    "short": "h", "unsigned short": "h",
    "int": "i", "unsigned int": "i",
    "long": "l", "unsigned long": "l",
    "long long": "l", "unsigned long long": "l",
}
CHARACTERS = ("char", "signed char", "unsigned char")
FLOATS = ("float", "double")


def unqualified(words):
    return [w for w in words if w not in pointers.TRAILING_QUALIFIERS]


def shape(param_type):
    """One letter for what the machine passes for a parameter of the type."""
    if param_type.get("transparentPointer"):
        return "p"
    spelled = param_type.get("qualType", "")
    canonical = param_type.get("desugaredQualType", spelled)
    # A list of arguments is passed as each target keeps one.
    if "va_list" in spelled or "__va_list_tag" in canonical:
        return "?"
    if "(*" in canonical or "(^" in canonical:
        return "c"
    words = canonical.replace("*", " * ").replace("[", " [ ").split()
    while words and words[-1] in pointers.TRAILING_QUALIFIERS:
        words.pop()
    if not words:
        return "?"
    if words[-1] == "*" or "[" in words:
        # An array parameter is a pointer to its element.
        cut = words.index("[") if "[" in words else len(words) - 1
        pointee = " ".join(unqualified(words[:cut]))
        if "*" in pointee:
            return "p"
        if pointee in CHARACTERS:
            return "s"
        if pointee == "void":
            return "v"
        return "p"
    plain = " ".join(unqualified(words))
    if plain in INTEGERS:
        return INTEGERS[plain]
    if plain.startswith("enum "):
        return "i"
    if plain in FLOATS:
        return "F"
    return "?"


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--clang", default="clang")
    parser.add_argument("--target", default=pointers.DEFAULT_TARGET)
    parser.add_argument("--output", type=Path, default=OUTPUT)
    args = parser.parse_args()

    header_names, function_lists = pointers.header_constants()
    names = []
    headers = []
    for functions, header in pointers.registry_pairs():
        if functions not in function_lists or header not in header_names:
            sys.exit(f"cannot read {functions} or {header}")
        headers.append(header_names[header])
        names += function_lists[functions]

    with tempfile.TemporaryDirectory() as directory:
        scratch = Path(directory)
        available = [h for h in headers
                     if pointers.compiles(args.clang, args.target, h, scratch)]
        found = pointers.declarations(args.clang, args.target, available,
                                      scratch)

    # One row a routine, by its name without leading underscores, which is
    # what the lookup searches by.  Two declarations that differ under one
    # such name say nothing.
    rows = {}
    for name in names:
        if name not in found:
            continue
        letters = "".join(shape(p) for p in found[name])
        key = name.lstrip("_")
        if key in rows and rows[key][1] != letters:
            rows[key] = (name, None)
        elif key not in rows:
            rows[key] = (name, letters)

    lines = [
        "// What the machine passes for each parameter of the standard C and",
        "// POSIX functions, one letter a parameter in the order they are",
        "// declared: b, h, i and l an integer of one, two, four and eight",
        "// bytes, s a pointer to characters, v a pointer to void, p any other",
        "// pointer to an object, c a pointer to a function, F a float or a",
        "// double, and ? anything else, after which nothing is known of where",
        "// the parameters go.  The rows are in the order of the names without",
        "// their leading underscores, which the lookup searches by.  Generated",
        "// by scripts/generate_libc_parameter_shapes.py from the glibc headers",
        f"// for {args.target}; regenerate it rather than edit it.  Included by",
        "// LibCCallTraits.cpp with LIBC_PARAMETER_SHAPES defined.",
        "",
    ]
    for key in sorted(rows):
        name, letters = rows[key]
        if letters:
            lines.append(f'LIBC_PARAMETER_SHAPES("{name}", "{letters}")')
    args.output.write_text("\n".join(lines) + "\n")


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Generate include/neverd/libc/LibCObjectPointerParams.inc.

The C writer passes a machine integer to a header-declared function's
parameter through a cast when the parameter is an object pointer, which C
does not convert to implicitly. This script takes the functions registered
in include/neverd/libc/LibCHeaders.def and asks clang's JSON AST of their
headers which parameters are object pointers.
Function pointers and va_list are not: their own rules handle them.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile

from libc_header_registry import HEADERS, header_groups, require_declarations

OUTPUT = HEADERS / "LibCObjectPointerParams.inc"
DEFAULT_TARGET = "x86_64-linux-gnu"
# The glibc declarations, with their GNU and POSIX extensions visible.
PRELUDE = "#define _GNU_SOURCE 1\n"
# A whole translation unit of these headers dumps to tens of MiB of JSON.
MAX_AST_BYTES = 512 * 1024 * 1024
TIMEOUT_SECONDS = 600
TRAILING_QUALIFIERS = ("restrict", "__restrict", "__restrict__", "const",
                       "volatile")


def compiles(clang, target, header, scratch):
    source = scratch / "probe.c"
    source.write_text(f"{PRELUDE}#include <{header}>\n")
    result = subprocess.run(
        [clang, "-target", target, "-fsyntax-only", "-w", str(source)],
        capture_output=True, timeout=TIMEOUT_SECONDS)
    return result.returncode == 0


def declarations(clang, target, headers, scratch):
    """Each function declaration's parameter types, by name."""
    source = scratch / "headers.c"
    source.write_text(PRELUDE + "".join(f"#include <{h}>\n" for h in headers))
    result = subprocess.run(
        [clang, "-target", target, "-fsyntax-only", "-w", "-Xclang",
         "-ast-dump=json", str(source)],
        capture_output=True, timeout=TIMEOUT_SECONDS)
    if result.returncode != 0:
        sys.exit(result.stderr.decode(errors="replace"))
    if len(result.stdout) > MAX_AST_BYTES:
        sys.exit("the header AST is larger than expected")
    unit = json.loads(result.stdout)
    unions = transparent_pointer_unions(unit)
    found = {}
    for decl in unit.get("inner", []):
        if decl.get("kind") != "FunctionDecl" or decl.get("isImplicit"):
            continue
        name = decl.get("name")
        params = [dict(p.get("type", {}),
                       transparentPointer=p.get("type", {}).get(
                           "typeAliasDeclId") in unions)
                  for p in decl.get("inner", [])
                  if p.get("kind") == "ParmVarDecl"]
        # The first declaration with parameters speaks for every other.
        if name and name not in found and (params or "(void)" in
                                            decl.get("type", {}).get(
                                                "qualType", "")):
            found[name] = params
    return found


def refers_to(node, ids):
    """Whether the node or a type it wraps names a declaration in ids."""
    if node.get("decl", {}).get("id") in ids:
        return True
    return any(refers_to(inner, ids) for inner in node.get("inner", []))


def transparent_pointer_unions(unit):
    """The typedefs of transparent unions of object pointers.

    glibc declares the socket functions' address parameters so under
    _GNU_SOURCE: `__CONST_SOCKADDR_ARG`, which takes a pointer to any of its
    members' records or a void pointer, and a machine integer converts to it
    as it would to the pointer each member is.
    """
    unions = set()
    for decl in unit.get("inner", []):
        inner = decl.get("inner", [])
        fields = [i.get("type", {}) for i in inner if i.get("kind") == "FieldDecl"]
        if (decl.get("kind") == "RecordDecl" and decl.get("tagUsed") == "union"
                and any(i.get("kind") == "TransparentUnionAttr" for i in inner)
                and fields and all(object_pointer(f) for f in fields)):
            unions.add(decl.get("id"))
    return {decl.get("id") for decl in unit.get("inner", [])
            if decl.get("kind") == "TypedefDecl" and refers_to(decl, unions)}


def object_pointer(param_type):
    if param_type.get("transparentPointer"):
        return True
    spelled = param_type.get("qualType", "")
    canonical = param_type.get("desugaredQualType", spelled)
    if "va_list" in spelled or "__va_list_tag" in canonical:
        return False
    # A function or block pointer is not an object pointer.
    if "(*" in canonical or "(^" in canonical:
        return False
    words = canonical.replace("*", " * ").split()
    while words and words[-1] in TRAILING_QUALIFIERS:
        words.pop()
    return bool(words) and words[-1] in ("*", "]")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--clang", default="clang")
    parser.add_argument("--target", default=DEFAULT_TARGET)
    parser.add_argument("--output", type=Path, default=OUTPUT)
    args = parser.parse_args()

    groups = header_groups()

    with tempfile.TemporaryDirectory() as directory:
        scratch = Path(directory)
        available = [h for h, _ in groups
                     if compiles(args.clang, args.target, h, scratch)]
        found = declarations(args.clang, args.target, available, scratch)
    require_declarations((name for _, names in groups for name in names),
                         found)

    lines = [
        "// Parameters through which standard C and POSIX functions take an",
        "// object pointer, which C does not convert a machine integer to: the",
        "// function name as its header declares it, which the lookup matches",
        "// without leading underscores, and the zero-based parameter position.",
        "// Function pointers and va_list are not object pointers.  Generated by",
        "// scripts/generate_libc_pointer_params.py from the glibc headers for",
        f"// {args.target}; regenerate it rather than edit it.  Included by",
        "// LibCCallTraits.cpp with LIBC_OBJECT_POINTER_PARAM defined.",
    ]
    for header, functions in groups:
        if header not in available:
            print(f"skipped <{header}>: it does not compile for {args.target}",
                  file=sys.stderr)
            continue
        entries = []
        for name in functions:
            for index, param in enumerate(found.get(name, [])):
                if object_pointer(param):
                    entries.append(
                        f'LIBC_OBJECT_POINTER_PARAM("{name}", {index})')
        if entries:
            lines += ["", f"// {header}", *entries]
    args.output.write_text("\n".join(lines) + "\n")


if __name__ == "__main__":
    main()

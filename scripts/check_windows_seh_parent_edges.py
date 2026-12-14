#!/usr/bin/env python3
"""Verify a path-analysis model of MSVC finally exits in Clang's textual IR.

Clang outlines each finally and can leave its branch to a label in the parent
as an invalid local branch. Keep the exact frame and parent block as operands
of an opaque, non-returning transfer in the analysis copy. Never publish this
model as native IR, or treat verification as evidence of runtime dispatch.
"""

from __future__ import annotations

import argparse
from collections import Counter
import json
from pathlib import Path
import re
import subprocess

FUNCTION = re.compile(r'^define [^\n]*?@("[^"\n]+"|\w+)\([^\n]*\{\n(.*?)^\}', re.M | re.S)
FINALLY = re.compile(r'"\?fin\$\d+@0@(\w+)@@"')
HANDLER = re.compile(
    r"define internal (?:arm_aapcs_vfpcc )?void [^(]+"
    r"\(i8 noundef (?:zeroext )?%abnormal_termination, ptr noundef %frame_pointer\)")
PERSONALITY = re.compile(r"personality ptr @(?:__C_specific_handler|_except_handler[34])\b")
BRANCH = re.compile(r"^  br label %(L_(?:[0-9A-F]+|bb_\d+(?:_local_unwind)?))$", re.M)
LABEL = re.compile(r"^([\w.$-]+):", re.M)
TRANSFER = "__neverd_analysis_parent_resume"


def passes_frame(parent: str, name: str) -> bool:
    """Every call of the outlined function must pass this parent's frame."""
    frames = set(re.findall(r"^  (%[.\w]+) = call ptr @llvm\.localaddress\(\)$", parent, re.M))
    uses = [line for line in parent.splitlines() if "@" + name in line]
    call = re.compile(
        r"  (?:call|invoke) (?:arm_aapcs_vfpcc )?void @" + re.escape(name)
        + r"\(i8 noundef (?:zeroext )?(?:[01]|%[.\w]+), ptr noundef (%[.\w]+)\)")
    return bool(uses) and all((m := call.match(line)) and m[1] in frames for line in uses)


def parent_edge_model(ir: str) -> tuple[str, list[dict]]:
    if not re.search(r'^target triple = "[^"\n]+-windows-msvc[^"\n]*"$', ir, re.M):
        return ir, []
    if TRANSFER in ir:
        raise ValueError("reserved analysis symbol present in input")
    functions = {}
    for match in FUNCTION.finditer(ir):
        if match[1] in functions:
            raise ValueError(f"duplicate definition of {match[1]}")
        functions[match[1]] = match
    labels = {name: Counter(LABEL.findall(fn[2])) for name, fn in functions.items()}
    references = Counter(re.findall(r'@("\?fin\$[^"\n]*")', ir))
    edges = []
    chunks = []
    cursor = 0
    for name, fn in functions.items():
        child = FINALLY.fullmatch(name)
        if not child or not HANDLER.match(fn[0]):
            continue
        parent = functions.get(child[1])
        if not parent or not PERSONALITY.search(parent[0].splitlines()[0]):
            continue
        exits = [m for m in BRANCH.finditer(fn[2]) if m[1] not in labels[name]]
        # Count the definition as well. A reference from another frame or
        # a stored callback address does not prove a parent transfer.
        if (not exits or references[name] != 1 + parent[2].count("@" + name)
                or not passes_frame(parent[2], name)):
            continue
        for branch in exits:
            target = branch[1]
            if labels[child[1]][target] != 1:
                continue
            start = fn.start(2) + branch.start()
            chunks.append(ir[cursor:start])
            chunks.append(f"  call void @{TRANSFER}(ptr %frame_pointer, "
                          f"ptr blockaddress(@{child[1]}, %{target})) noreturn\n"
                          "  unreachable")
            edges.append(dict(parent=child[1], handler=name, target=target,
                              line=ir.count("\n", 0, start) + 1))
            cursor = fn.start(2) + branch.end()
    if not edges:
        return ir, []
    chunks.append(ir[cursor:])
    chunks.append(f"\ndeclare void @{TRANSFER}(ptr, ptr) noreturn\n")
    return "".join(chunks), edges


def verify(ir: str, opt: str) -> list[dict]:
    model, edges = parent_edge_model(ir)
    if edges:
        raw = subprocess.run([opt, "-passes=verify", "-disable-output", "-"],
                             text=True, input=ir, capture_output=True)
        diagnostics = re.search(r"error: use of undefined value '%([\w.$-]+)'", raw.stderr)
        if raw.returncode == 0:
            return []
        if not diagnostics or not any(e["target"] == diagnostics[1] for e in edges):
            raw.check_returncode()
    subprocess.run([opt, "-passes=verify,mem2reg,simplifycfg,verify", "-disable-output", "-"],
                   text=True, input=model, check=True, capture_output=True)
    return edges


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ir", type=Path, nargs="+")
    parser.add_argument("--opt", default="opt")
    args = parser.parse_args()
    failed = False
    for path in args.ir:
        try:
            edges = verify(path.read_text(encoding="utf-8"), args.opt)
            print(json.dumps(dict(file=str(path), verified="model" if edges else "original",
                                  original_verified=not edges, parent_edges=edges)))
        except (ValueError, OSError, subprocess.CalledProcessError) as error:
            failed = True
            message = getattr(error, "stderr", None) or str(error)
            print(json.dumps(dict(file=str(path), verified=False, error=message)))
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())

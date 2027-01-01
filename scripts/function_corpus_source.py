"""Extract one self-contained reference per eligible Clang definition."""
from __future__ import annotations

import json
from pathlib import Path
import subprocess

if __package__:
    from . import function_corpus_integer as integer
else:
    import function_corpus_integer as integer


U64 = {"unsigned long", "unsigned long long"}
SUFFIX = integer.SUFFIX
SIGNATURE = "unsigned long long f(unsigned long long a, unsigned long long b, unsigned long long c)"


def _type(node):
    t = node["type"]
    return t.get("desugaredQualType", t["qualType"])


def _unwrap(node):
    while node["kind"] in ("ParenExpr", "ImplicitCastExpr"):
        if node["kind"] == "ImplicitCastExpr" and node["castKind"] not in ("IntegralCast", "LValueToRValue"):
            raise ValueError("unsupported-conversion")
        node, = node["inner"]
    return node


def _literal(node):
    node = _unwrap(node)
    return int(node["value"]) if node["kind"] == "IntegerLiteral" else None


def _bounded_shift(node):
    count = _literal(node)
    if count is not None:
        return 0 <= count < 64
    node = _unwrap(node)
    return (node["kind"] == "BinaryOperator" and node["opcode"] == "&" and
            any(_literal(child) in range(64) for child in node["inner"]))


def _expression(node, params):
    # Print only approved AST operations: no spelling, macro, attribute or
    # identifier from the source can become an extra reference dependency.
    node = _unwrap(node)
    kind, op = node["kind"], node.get("opcode")
    if kind == "DeclRefExpr":
        identity = node["referencedDecl"]["id"]
        if identity not in params:
            raise ValueError("non-parameter-reference")
        return params[identity]
    if kind == "IntegerLiteral" and _type(node) in SUFFIX:
        return node["value"] + SUFFIX[_type(node)]
    if kind == "ConditionalOperator":
        test, yes, no = (_expression(child, params) for child in node["inner"])
        return f"({test} ? {yes} : {no})"
    if kind == "UnaryOperator" and (op == "!" or (op in ("~", "-") and _type(node) in U64)):
        return f"({op}{_expression(node['inner'][0], params)})"
    if kind != "BinaryOperator":
        raise ValueError("unsupported-expression:" + kind)
    left, right = node["inner"]
    if op not in ("==", "!=", "<", "<=", ">", ">=", "&&", "||"):
        if op not in ("+", "-", "*", "&", "|", "^", "<<", ">>", "/", "%") or _type(node) not in U64:
            raise ValueError("unsupported-arithmetic")
        if op in ("/", "%") and not _literal(right):
            raise ValueError("unproved-nonzero-divisor")
        if op in ("<<", ">>") and not _bounded_shift(right):
            raise ValueError("unproved-shift-count")
    return f"({_expression(left, params)} {op} {_expression(right, params)})"


def _statement(node, params):
    """Return canonical C and whether every path returns a value."""
    kind, children = node["kind"], node.get("inner", [])
    if kind == "ReturnStmt" and len(children) == 1:
        return "return " + _expression(children[0], params) + ";", True
    if kind == "IfStmt":
        test = _expression(children[0], params)
        yes, returns = _statement(children[1], params)
        text = f"if ({test}) {{ {yes} }}"
        if not node.get("hasElse"):
            return text, False
        no, other = _statement(children[2], params)
        return text + f" else {{ {no} }}", returns and other
    if kind == "CompoundStmt":
        parts, returns = [], False
        for child in children:
            if returns:
                raise ValueError("unreachable-statement")
            text, returns = _statement(child, params)
            parts.append(text)
        return " ".join(parts), returns
    raise ValueError("unsupported-statement:" + kind)


def _definition(node, body, aliases):
    children = node["inner"]
    params = [p for p in children if p["kind"] == "ParmVarDecl"]
    signature = node["type"]["qualType"]
    result = signature.partition(" (")[0]
    if (len(params) != 3 or any(_type(p) not in U64 for p in params) or
            aliases.get(result, result) not in U64 or
            signature != result + " (" + ", ".join(p["type"]["qualType"] for p in params) + ")"):
        raise ValueError("unsupported-signature")
    if any(c["kind"] not in ("ParmVarDecl", "CompoundStmt", "UsedAttr", "NoInlineAttr")
           for c in children):
        raise ValueError("unsupported-function-attribute")
    names = {p["id"]: name for p, name in zip(params, "abc")}
    text, returns = _statement(body, names)
    if not returns:
        raise ValueError("missing-return")
    return {"reference": SIGNATURE + " { " + text + " }\n", "normalized": text}


def extract_definitions(compiler: str, root: Path, flags: list[str], *,
                        profile="u64x3") -> tuple[dict[str, dict], dict[str, str]]:
    """Read program.c with the fixture builder's trusted target and compile flags.

    Unreadable or ill-formed translation units fail as a whole. A well-formed
    but unsupported definition is excluded by name, not silently omitted.
    """
    if profile not in ("u64x3", integer.PROFILE):
        raise ValueError("unknown source profile")
    extract = integer.definition if profile == integer.PROFILE else _definition

    def clang(*options, data=None):
        run = subprocess.run([compiler, *flags, *options], cwd=root, input=data, capture_output=True)
        if run.returncode:
            raise ValueError("Clang source extraction failed: " + run.stderr.decode(errors="replace"))
        return run.stdout

    source = clang("-E", "-P", "-Werror=date-time", "program.c")
    # Treat the expanded source as cpp-output, so offsets are unambiguous even
    # for whole-function macros and definitions split over several lines.
    layout = b'\n_Static_assert(sizeof(long) == 8 && sizeof(long long) == 8, "expected LP64");\n'
    ast = json.loads(clang("-x", "cpp-output", "-Wno-unused-command-line-argument",
                           "-fsyntax-only", "-Xclang", "-ast-dump=json", "-", data=source + layout))
    definitions, rejected, aliases = {}, {}, {}
    for node in ast["inner"]:
        if node["kind"] == "TypedefDecl":
            aliases[node["name"]] = _type(node)
        if node["kind"] != "FunctionDecl":
            continue
        for body in node.get("inner", []):
            if body["kind"] != "CompoundStmt":
                continue  # Ignore forward declarations.
            name = node["name"]
            if name in definitions or name in rejected:
                raise ValueError("ambiguous function definition: " + name)
            try:
                item = extract(node, body, aliases)
                # Clang ranges are UTF-8 bytes through the start of the last token.
                start, end = node["range"]["begin"]["offset"], node["range"]["end"]
                item["definition"] = source[start:end["offset"] + end["tokLen"]].decode()
                definitions[name] = item
            except ValueError as error:
                rejected[name] = str(error)
    return definitions, rejected

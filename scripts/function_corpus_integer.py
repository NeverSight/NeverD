"""Opt-in native integer profile for reviewed, self-contained C definitions.

Source and reference use the real LP64 signature. No trampoline, default
integer promotions at the call site, or cast to an invented 64-bit result.
This subset needs an independent oracle and a trap-instrumented replay. It is
not the untrusted expression language and never enables host execution.
"""
from __future__ import annotations


WIDTH = {"_Bool": 8, "signed char": 8, "unsigned char": 8, "short": 16, "unsigned short": 16,
         "int": 32, "unsigned int": 32, "long": 64, "unsigned long": 64,
         "long long": 64, "unsigned long long": 64}
SUFFIX = {"int": "", "unsigned int": "U", "long": "L", "unsigned long": "UL",
          "long long": "LL", "unsigned long long": "ULL"}
PROFILE = "integer-lp64"
# Only scalar Clang intrinsics, not arbitrary calls. The result of a partial
# operation (e.g. clz(0)) also has to survive instrumented execution.
BUILTINS = {"__builtin_" + op for op in (
    "clz", "clzl", "clzll", "ctz", "ctzl", "ctzll", "popcount", "popcountl", "popcountll",
    "bswap16", "bswap32", "bswap64", "abs", "labs", "llabs")}


def signature(contract):
    if (not isinstance(contract, dict) or set(contract) != {"parameters", "result"}
            or not isinstance(contract["parameters"], list) or not 1 <= len(contract["parameters"]) <= 3
            or any(not isinstance(t, str) or t not in WIDTH
                   for t in [contract["result"], *contract["parameters"]])):
        raise ValueError("unsupported native integer signature")
    args = ", ".join(t + " " + name for t, name in zip(contract["parameters"], "abc"))
    return f'{contract["result"]} f({args})'


def represents(value, typename):
    if type(value) is not int:
        return False
    if typename == "_Bool":
        return value in (0, 1)
    width = WIDTH[typename]
    if typename.startswith("unsigned"):
        return 0 <= value < 1 << width
    return -(1 << (width - 1)) <= value < 1 << (width - 1)


def result_value(raw, typename):
    """Only the declared ABI result bits are meaningful. Don't coerce invalid booleans."""
    width = WIDTH[typename]
    value = raw & ((1 << width) - 1)
    if typename != "_Bool" and not typename.startswith("unsigned") and value >= (1 << (width - 1)):
        return value - (1 << width)
    return value


def _integer(node):
    t = node["type"]
    name = t.get("desugaredQualType", t["qualType"]).removeprefix("const ")
    if name == "char":
        return "signed char"  # The input profile explicitly passes -fsigned-char.
    if name not in WIDTH:
        raise ValueError("non-integer-or-qualified-type")
    return name


def _expr(node, names, *, statement=False):
    kind, op, children = node["kind"], node.get("opcode"), node.get("inner", [])
    if kind == "CallExpr":
        callee = children[0]
        if callee["kind"] == "ImplicitCastExpr":
            callee = callee["inner"][0]
        name = callee.get("referencedDecl", {}).get("name")
        if len(children) != 2 or name not in BUILTINS or callee["kind"] != "DeclRefExpr":
            raise ValueError("calls-not-supported")
        return f"{name}({_expr(children[1], names)})"
    if kind == "UnaryExprOrTypeTraitExpr" and node["name"] == "sizeof":
        if "argType" in node:
            subject = {"type": node["argType"]}
        else:
            subject, = children
            _expr(subject, names)  # No global, call or side effect hidden in sizeof.
        return f"sizeof({_integer(subject)})"
    typename = _integer(node)
    if kind == "DeclRefExpr":
        key = node["referencedDecl"]["id"]
        if key not in names or names[key] is None:
            raise ValueError("non-local-reference")
        return names[key]
    if kind == "IntegerLiteral" and typename in SUFFIX:
        return node["value"] + SUFFIX[typename]
    if kind == "CharacterLiteral" and typename == "int" and 0 <= node["value"] < 128:
        return str(node["value"])
    if kind in ("ParenExpr", "ConstantExpr"):
        return _expr(children[0], names, statement=statement)
    if kind == "ImplicitCastExpr" and node["castKind"] in (
            "LValueToRValue", "IntegralCast", "IntegralToBoolean", "NoOp"):
        return _expr(children[0], names)
    if kind == "CStyleCastExpr" and node["castKind"] in ("IntegralCast", "IntegralToBoolean", "NoOp"):
        return f"(({typename}){_expr(children[0], names)})"
    if kind == "ConditionalOperator":
        test, yes, no = (_expr(x, names) for x in children)
        return f"({test} ? {yes} : {no})"
    if kind == "UnaryOperator":
        term = _expr(children[0], names)
        if op in ("+", "-", "~", "!"):
            return f"({op}({term}))"
        if statement and op in ("++", "--"):
            return f"({term}{op})" if node["isPostfix"] else f"({op}{term})"
    if kind in ("BinaryOperator", "CompoundAssignOperator"):
        if op in ("=", "+=", "-=", "*=", "/=", "%=", "<<=", ">>=", "&=", "|=", "^="):
            if not statement:
                raise ValueError("nested-side-effect")
        elif op not in ("==", "!=", "<", "<=", ">", ">=", "&&", "||", "+", "-", "*", "&",
                        "|", "^", "<<", ">>", "/", "%"):
            raise ValueError("unsupported-operator")
        left, right = (_expr(x, names) for x in children)
        return f"({left} {op} {right})"
    raise ValueError("unsupported-integer-expression:" + kind)


def _declare(node, names, pending):
    lines = []
    for decl in node["inner"]:
        if decl["kind"] == "StaticAssertDecl":
            continue  # Checked by Clang. No run-time effect.
        if decl["kind"] != "VarDecl" or decl.get("storageClass"):
            raise ValueError("unsupported-local-storage")
        key = decl["id"]
        name = "v" + str(len(names))
        if not decl.get("inner"):
            # Reserve a spelling but don't let an expression read this local
            # until an unconditional, same-block assignment dominates the use.
            pending[key] = name
            names[key] = None
            lines.append(f"{_integer(decl)} {name};")
        elif len(decl["inner"]) == 1 and decl.get("init"):
            initial = _expr(decl["inner"][0], names)
            names[key] = name
            lines.append(f"{_integer(decl)} {name} = {initial};")
        else:
            raise ValueError("unsupported-local-initializer")
    return " ".join(lines)


def _first_store(child, names, pending):
    init = child["inner"][0] if child["kind"] == "ForStmt" else child
    if init.get("kind") == "BinaryOperator" and init["opcode"] == "=":
        lhs, rhs = init["inner"]
        key = lhs.get("referencedDecl", {}).get("id")
        if lhs["kind"] == "DeclRefExpr" and key in pending:
            _expr(rhs, names)  # Reject self-reads and reads of other pending locals.
            names[key] = pending.pop(key)


def _statement(node, names):
    kind, children = node["kind"], node.get("inner", [])
    if kind == "ReturnStmt" and len(children) == 1:
        return "return " + _expr(children[0], names) + ";", True
    if kind == "CompoundStmt":
        lines, returns, pending = [], False, {}
        for child in children:
            if returns:
                raise ValueError("unreachable-statement")
            if child["kind"] == "DeclStmt":
                text = _declare(child, names, pending)
            else:
                if pending:
                    _first_store(child, names, pending)
                text, returns = _statement(child, names)
            if text:
                lines.append(text)
        if pending:
            raise ValueError("uninitialized-local")
        return "{ " + " ".join(lines) + " }", returns
    if kind == "IfStmt":
        test = _expr(children[0], names)
        yes, returns = _statement(children[1], names)
        text = f"if ({test}) {{ {yes} }}"
        if not node.get("hasElse"):
            return text, False
        no, other = _statement(children[2], names)
        return text + f" else {{ {no} }}", returns and other
    if kind == "ForStmt" and len(children) == 5 and not children[1]:
        init, _, test, inc, body = children
        if not (init or test or inc):
            text, _ = _statement(body, names)
            return f"for (;;) {{ {text} }}", False
        if init and test and inc:
            if init["kind"] == "DeclStmt":
                if len(init["inner"]) != 1 or not init["inner"][0].get("init"):
                    raise ValueError("unsupported-for-local")
                start = _declare(init, names, {}).removesuffix(";")
            else:
                start = _expr(init, names, statement=True)
            step = _expr(inc, names, statement=True)
            text, _ = _statement(body, names)
            return f"for ({start}; {_expr(test, names)}; {step}) {{ {text} }}", False
    if kind == "SwitchStmt" and len(children) == 2 and children[1]["kind"] == "CompoundStmt":
        # A case label must never bypass a declaration in this block.
        if any(c["kind"] == "DeclStmt" for c in children[1].get("inner", [])):
            raise ValueError("switch-local-without-scope")
        text, _ = _statement(children[1], names)
        return f"switch ({_expr(children[0], names)}) {text}", False
    if kind == "CaseStmt" and len(children) == 2:
        literal, body = children
        text, _ = _statement(body, names)
        return f"case {_expr(literal, names)}: {text}", False
    if kind in ("WhileStmt", "DoStmt"):
        test = _expr(children[0 if kind == "WhileStmt" else 1], names, statement=True)
        body, _ = _statement(children[1 if kind == "WhileStmt" else 0], names)
        if kind == "DoStmt":
            return f"do {{ {body} }} while ({test});", False
        return f"while ({test}) {{ {body} }}", False
    if kind == "BreakStmt":
        return "break;", False  # Clang already requires a containing switch/loop.
    if kind == "NullStmt":
        return ";", False
    if kind in ("BinaryOperator", "CompoundAssignOperator", "UnaryOperator", "ParenExpr"):
        return _expr(node, names, statement=True) + ";", False
    raise ValueError("unsupported-integer-statement:" + kind)


def definition(node, body, aliases):
    children = node["inner"]
    if any(c["kind"] not in ("ParmVarDecl", "CompoundStmt", "UsedAttr", "NoInlineAttr",
                             "AlwaysInlineAttr", "UnusedAttr", "PureAttr", "ConstAttr")
           for c in children):
        raise ValueError("unsupported-function-attribute")
    params = [p for p in children if p["kind"] == "ParmVarDecl"]
    proto = node["type"]["qualType"]
    result = proto.partition(" (")[0]
    if proto != result + " (" + ", ".join(p["type"]["qualType"] for p in params) + ")":
        raise ValueError("unsupported-function-type")
    result = aliases.get(result, result)
    contract = dict(result="signed char" if result == "char" else result,
                    parameters=[_integer(p) for p in params])
    header = signature(contract)
    names = {p["id"]: name for p, name in zip(params, "abc")}
    text, returns = _statement(body, names)
    if not returns:
        raise ValueError("missing-return")
    return {"contract": contract, "reference": header + " " + text + "\n", "normalized": text}

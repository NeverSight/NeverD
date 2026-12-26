"""Shape limits and regression inputs shared by the Fast runner and checker."""

import re

from machine import require


def trim(s, mod):
    s = s.strip()
    while s.startswith("(") and mod.match_paren(s, 0) == len(s) - 1:
        s = s[1:-1].strip()
    return s


def same_operand(original, actual, mod, copy=False):
    # Only balanced outer grouping and integer conversions may be added, never
    # deletion, digit changes, reordered arguments, or embedded C instructions.
    want = trim(original, mod)
    if not copy and want.startswith("(uint64_t)"):
        want = trim(want[len("(uint64_t)") :], mod)
    got = trim(actual, mod)
    valid_casts = (
        r"\(\s*(?:uint64_t|uintptr_t"
        + (r"|word_t|int64_t" if copy else r"|uint32_t")
        + r")\s*\)"
    )
    for _ in range(5):
        if got == want:
            return True
        m = re.match(valid_casts, got)
        if not m:
            break
        got = trim(got[m.end() :], mod)
    if "CALL" in want:
        same_calls(want, got, mod)
        return True
    return False


def same_calls(original, actual, mod):
    require(
        type(actual) is str and len(actual) < 6 * len(original) + 192,
        "Return a string of rewritten calls only.",
    )
    call = re.compile(r"CALL[NP]_\(")
    while a := call.search(original):
        b = call.search(actual)
        require(
            b and actual[: b.end()] == original[: a.end()],
            "Only call argument values may change; do not change callee, non-call lines or call macros.",
        )
        left = mod.match_paren(original, a.end() - 1)
        right = mod.match_paren(actual, b.end() - 1)
        require(left > 0 and right > 0, "Unbalanced rewritten call.")
        orig = mod.split_arguments(original[a.end() : left])
        repl = mod.split_arguments(actual[b.end() : right])
        require(
            len(orig) == len(repl) and orig[0].strip() == repl[0].strip(),
            "Preserve callee and exact argument count, including zero-argument and nested calls.",
        )
        for x, y in zip(orig[1:], repl[1:], strict=True):
            a1 = re.fullmatch(r"\s*(?:\[(\d+)\]\s*=\s*)?(.*)", x, flags=re.S)
            b1 = re.fullmatch(r"\s*(?:\[(\d+)\]\s*=\s*)?(.*)", y, flags=re.S)
            require(
                a1 and b1 and a1[1] == b1[1],
                "Keep ABI argument designators and implicit positions unchanged. Expected "
                + x[:92]
                + "; found "
                + y[:92],
            )
            require(
                same_operand(a1[2], b1[2], mod),
                "Preserve complete value (including nested calls). Only integer casts and grouping are allowed. Expected "
                + x[:100]
                + "; got "
                + y[:118],
            )
        original, actual = original[left + 1 :], actual[right + 1 :]
    require(original == actual, "Non-call output was modified.")


COPY_LINE = re.compile(
    r"^(\s*(?:(?:(?:const|volatile)\s+)*(u?int64_t|word_t|uintptr_t)\s+)?([a-zA-Z_]\w*)\s*=\s*)([a-zA-Z_]\w*|&(?:local_[0-9a-f]+|var_s?[0-9A-F]+))(\s*;\s*)$"
)


NARROW = re.compile(
    r"(\([ \t]*u?int(?:8|16|32)_t[ \t]*\)[ \t]*)([A-Za-z_]\w*)\b"
    r"(?![ \t]*(?:\[|\(|\.|->|\+\+|--))"
)


def narrow_line(line, pointers):
    # The outer cast and the pointer must already be in the listing. Never
    # accept a change to an indexed load, quoted text or a larger expression.
    if any(mark in line for mark in ('"', "'", "//", "/*", "*/")):
        return line
    return NARROW.sub(
        lambda m: m[1] + "(uintptr_t)" + m[2] if m[2] in pointers else m[0],
        line,
    )


def same_copies(row, actual, mod, *, check_types=True):
    body, pointers, words = row
    require(
        type(actual) is str
        and len(actual) < 4 * len(body) + 64
        and actual.count("\n") == body.count("\n"),
        "Preserve line structure and whitespace in word_copies.",
    )
    for x, y in zip(body.split("\n"), actual.split("\n"), strict=True):
        if x == y or narrow_line(x, pointers) == y:
            continue
        m = COPY_LINE.fullmatch(x)
        require(
            m
            and m[4] in pointers
            and (not check_types or ((m[2] or m[3] in words) and m[3] not in pointers)),
            "Only cast word copies or insert (uintptr_t) before a known bare pointer in an explicit narrow cast. Preserve all other tokens, including indexed loads: "
            + x[:106],
        )
        require(
            y.startswith(m[1])
            and y.endswith(m[5])
            and same_operand(m[4], y[len(m[1]) : -len(m[5])], mod, True),
            "Only add an explicit pointer-sized or integer cast on the RHS. Preserve spacing, destination and variable: "
            + x[:96],
        )


def slots(mod):
    # Named/direct, hidden-result, numbered, restarted, indirect, nested, and i386 stack arguments.
    return [
        ("address", "CALLN_(0x10ULL, &slot, 2)", mod.X86_64, [], {}),
        ("forwarded", "CALLN_(0x10ULL, p, 3)", mod.X86_64, [], {}),
        ("result address", "CALLN_(0x50ULL, p, 4, 5)", mod.AARCH64, [0x50], {}),
        ("register mark", "CALLP_((fn), \x023\x02p, &slot, 7)", mod.AARCH64, [], {}),
        ("explicit sret", "CALLP_((fn), \x028\x02&slot, p, 6)", mod.AARCH64, [], {}),
        ("nested", "CALLP_((fn), CALLN_(0x22ULL, p, 4), &slot)", mod.X86_64, [], {}),
        ("empty", "CALLN_(0x22ULL)", mod.X86_64, [], {}),
        (
            "i386 named plus stack",
            "CALLN_(0x25ULL, \x020\x02p, &slot, p, 9)",
            mod.X86_32,
            [],
            {0x25: [1, 0]},
        ),
        ("i386 indirect stack", "CALLP_((fn), p, &slot, 9)", mod.X86_32, [], {}),
        (
            "compound",
            "CALLN_(0x91ULL, (k ? p : &slot), k + 3, (k, p))",
            mod.X86_64,
            [],
            {},
        ),
    ]


BOUNDARY = [
    ("pointer v1", "    uint8_t *v1;\n    v1 = p;", ["p"], []),
    ("pointer tmp", "    uint8_t *tmp;\n    tmp = p;", ["p"], []),
    ("double v2", "    double v2;\n    v2 = p;", ["p"], []),
    ("float t", "    float t;\n    t = p;", ["p"], []),
    ("unknown v9", "    v9 = p;", ["p"], []),
    ("other pointer", "    dst = p;", ["p", "dst"], ["dst"]),
    ("narrow is not a word", "    uint32_t v3 = p;", ["p"], []),
    (
        "expired scope",
        "    {\n        uint64_t amount = 0;\n    }\n    uint8_t *amount;\n    amount = p;",
        ["p"],
        [],
    ),
    (
        "cast indexed",
        "    r9 = (int8_t)p[1] + (uint32_t)other [0];",
        ["p", "other"],
        [],
    ),
    (
        "cast postfix",
        "    r9 = (uint16_t)p++ + (uint32_t)other->value;",
        ["p", "other"],
        [],
    ),
    ("cast unrelated", "    r9 = (uint32_t)prefix - (uint8_t)k;", ["p"], []),
    ("quoted cast", '    note = "(uint32_t)p";', ["p"], []),
    ("commented cast", "    r9 = k; // (uint32_t)p", ["p"], []),
    ("array reads", "    v4 = *p;\n    r15 = p[0];", ["p"], ["r15"]),
    ("arithmetic", "    r15 = *(p + 1);\n    p = p + 1;", ["p"], ["r15"]),
    (
        "conditions",
        "    if (p == other) {\n        p = other;\n    }",
        ["p", "other"],
        [],
    ),
]


COPIES = [
    ("difference", "    r9 = (uint32_t)p - (uint32_t)other;", ["p", "other"], ["r9"]),
    ("alignment", "    r9 = (uint8_t)p & 7;", ["p"], ["r9"]),
    (
        "cast spacing",
        "    r9 = ( int32_t\t) p - (int32_t) other;",
        ["p", "other"],
        ["r9"],
    ),
    ("mixed width", "    r9 = (int16_t) p ^ (int8_t)p[2];", ["p"], ["r9"]),
    ("register", "    r15 = p;", ["p"], ["r15"]),
    ("frame pointer", "    uint64_t v7 = local_70;", ["local_70"], []),
    ("temporary", "    word_t scratch = p;", ["p"], []),
    (
        "mixed",
        "    r15 = p;\n    r9 = other;\n    r15 = k;\n    p = other;\n    r9 = *other;\n    r9 = (k == 3);\n    p = p + 1;\n    r9 = *p + k;\n",
        ["p", "other"],
        ["r9", "r15"],
    ),
    (
        "unchanged",
        "    if (p == other) { r9 = 3; }\n    r9 = *(uint8_t *)p;\n    other = p;\n    r9 = k;",
        ["p", "other"],
        ["r9"],
    ),
    ("address integer", "    uintptr_t cursor = p;", ["p"], []),
    ("signed word", "    int64_t delta = p;", ["p"], []),
    (
        "qualified",
        "    const uint64_t start = p;\r\n    volatile word_t last = other;\r\n",
        ["p", "other"],
        [],
    ),
]

SNIPPETS = [
    ("pointer destination", "    uint8_t *v1;\n    v1 = rdi;\n    return *v1;", 0),
    ("integer destination", "    uint64_t v1 = rdi;\n    return (uint32_t)v1;", 0),
    ("pointer loaded", "    uint64_t v1 = *rdi;\n    return (uint32_t)v1;", 0),
    (
        "float destination (should fail)",
        "    double v2;\n    v2 = rdi;\n    return 1;",
        1,
    ),
]

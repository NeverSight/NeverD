"""Pack the checked-in Objective-C receiver declarations into read-only tables."""

import argparse
import json
from pathlib import Path
import re


TABLES = {
    "ND_OBJC_OWNER": ("OwnerRow", "Owners"),
    "ND_OBJC_MEMBER": ("MemberRow", "Members"),
    "ND_OBJC_OUT_PARAMETER": ("OutParameterRow", "OutParameters"),
}
TOKEN = re.compile(
    r'"(?:[^"\\]|\\.)*"|//[^\n]*|/\*.*?\*/|\bnullptr\b|(?P<kind>ND_OBJC_\w+)\s*\(|\)',
    re.DOTALL,
)


class TextOffset(int):
    """A pooled string field, distinct from a numeric Objective-C parameter."""


def declarations(path):
    # The generator writes macro calls whose arguments use JSON literals,
    # apart from nullptr. Keep quoted encodings intact, including parentheses.
    def json_token(match):
        token = match[0]
        if token.startswith('"'):
            return token
        if token.startswith("/"):
            return " "
        if match["kind"]:
            return '["' + match["kind"] + '",'
        return "null" if token == "nullptr" else "],"

    body = TOKEN.sub(json_token, path.read_text(encoding="utf-8"))
    try:
        return json.loads("[" + body.rstrip().removesuffix(",") + "]")
    except json.JSONDecodeError as error:
        raise ValueError(f"{path}: {error}") from error


def pack(inputs):
    # Offset zero is absent. An empty but present encoding gets its own NUL.
    pool = bytearray(b"\0")
    offsets = {}
    rows = {kind: [] for kind in TABLES}

    def pack_field(value):
        if value is None:
            return TextOffset(0)
        if not isinstance(value, str):
            return value
        encoded = value.encode("utf-8")
        if encoded not in offsets:
            offsets[encoded] = TextOffset(len(pool))
            pool.extend(encoded)
            pool.append(0)
        return offsets[encoded]

    for path in inputs:
        for kind, *fields in declarations(path):
            rows[kind].append([pack_field(value) for value in fields])
    return pool, rows


def render(pool, rows):
    def field(value):
        if isinstance(value, TextOffset):
            return f"TextOffset{{{value}}}"
        return json.dumps(value)

    # Byte initializers also work with MSVC's limit on concatenated literals.
    lines = ["static constexpr unsigned char ReceiverText[] = {"]
    for start in range(0, len(pool), 24):
        lines.append("  " + ", ".join(map(str, pool[start:start + 24])) + ",")
    lines.append("};")
    for kind, (row_type, name) in TABLES.items():
        lines.append(f"static constexpr {row_type} {name}[] = {{")
        for row in rows[kind]:
            lines.append("  {" + ", ".join(map(field, row)) + "},")
        lines.append("};")
    return "\n".join(lines) + "\n"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("inputs", type=Path, nargs="+")
    args = parser.parse_args()
    contents = render(*pack(args.inputs))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(contents, encoding="utf-8")

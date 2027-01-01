"""Read the header groups used by LibCNames.cpp in declaration order."""
import re
from pathlib import Path

HEADERS = Path(__file__).resolve().parents[1] / "include" / "neverd" / "libc"
ENTRY = re.compile(r"NEVERD_LIBC_HEADER\((\w+)\)")
HEADER = re.compile(
    r'inline constexpr std::string_view k(\w+)Header = "([^"]+)";')
FUNCTIONS = re.compile(
    r"inline constexpr std::array k(\w+)Functions = \{(.*?)\};", re.S)


def header_groups(root=HEADERS):
    """Fail before overwriting generated tables if the registry changes shape."""
    registry = root / "LibCHeaders.def"
    headers, functions = {}, {}
    for path in sorted(root.rglob("*.h")):
        source = path.read_text()
        headers.update(HEADER.findall(source))
        for key, body in FUNCTIONS.findall(source):
            functions[key] = re.findall(r'"([^"]+)"', body)

    groups = []
    for number, row in enumerate(registry.read_text().splitlines(), 1):
        line = row.partition("//")[0].strip()
        if not line or line.startswith("#"):
            continue
        entry = ENTRY.fullmatch(line)
        if not entry:
            raise ValueError(f"{registry}:{number}: unknown entry {line}")
        key = entry.group(1)
        if not headers.get(key) or not functions.get(key):
            raise ValueError(f"{registry}:{number}: cannot read k{key}Header "
                             f"and k{key}Functions")
        groups.append((headers[key], functions[key]))
    if not groups:
        raise ValueError(f"{registry}: no header groups")
    return groups


def require_declarations(names, declarations):
    """A failed header probe or AST parse must not erase a checked-in table."""
    if not any(name in declarations for name in names):
        raise ValueError("no registered routine was declared in the headers")

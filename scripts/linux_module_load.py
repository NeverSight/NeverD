"""Read Android modules.load requests from the primary module package."""
from __future__ import annotations

import io
import re

if __package__:
    from .linux_module_package import MAX_ENTRIES, MAX_LISTING, MODULE_FILE
else:
    from linux_module_package import MAX_ENTRIES, MAX_LISTING, MODULE_FILE


def requests(data, source, modules):
    """Preserve request order. Android matches the canonical basename."""
    for line, raw in enumerate(data.split(b"\n"), 1):
        row = raw.partition(b"#")[0].strip(b" \t\r")
        if not row:
            continue
        if len(row) > 4096 or not re.fullmatch(rb"[!-~]+", row):
            raise ValueError(f"{source} line {line} needs one module name or path")
        entry = row.decode("ascii")
        base = entry.rsplit("/", 1)[-1]
        match = MODULE_FILE.fullmatch(base)
        if not match and not re.fullmatch(r"[a-zA-Z0-9_-]+", base):
            raise ValueError(f"{source} line {line} has an invalid module name")
        name = (match[1] if match else base).replace("-", "_")
        yield {"line": line, "entry": entry, "name": name,
               "matches": len(modules.get(name, ()))}


def load_lists(package, path=None, *, select=False):
    """Read only the requested metadata. Never open a path from the list."""
    files = package.load_files
    if path is not None:
        if path not in files:
            raise ValueError(f"missing module load list {path}")
        paths = [path]
    elif select:
        paths = [p for p in files if p.rsplit("/", 1)[-1] == "modules.load"]
        if len(paths) != 1:
            raise ValueError("expected one modules.load, select a path with --load-list")
    else:
        paths = sorted(files)
    if len(paths) > 64:
        raise ValueError("too many module load lists, select one with --load-list")
    remaining = MAX_LISTING
    count = 0
    result = []
    for source in paths:
        if len(files[source]) != 1:
            raise ValueError(f"duplicate module load list {source}")
        member, write = files[source][0]
        with io.BytesIO() as output:
            remaining -= write(member, remaining, output)
            rows = []
            for row in requests(output.getvalue(), source, package.load_tree(source, select=select)):
                count += 1
                if count > MAX_ENTRIES:
                    raise ValueError("too many module load requests")
                rows.append({"index": len(rows), **row})
        result.append({"path": source, "requests": rows})
    return result


def load_target(package, path, index):
    """Return a normalized module selector for the existing catalogue checks."""
    selected, = load_lists(package, path, select=True)
    rows = selected["requests"]
    if not 0 <= index < len(rows):
        raise ValueError(f"--load-index outside {selected['path']}")
    return rows[index]["name"] + ".ko"

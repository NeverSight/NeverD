"""Resolve Linux OF aliases and reachable .ko dependencies from local inputs.

Call select_driver with a parsed device tree, node path and binary modules.alias
stream to select a target. Pass the result to catalogue with readers for the
actual image headers and ordered .modinfo records. An explicit primary path
can also be used on its own. Only the requested target and its dependencies
are staged. An optional verifier can inspect this set before staging completes.
The loader remains responsible for relocation and runtime checks.
"""
from __future__ import annotations

from collections import deque
from fnmatch import fnmatchcase
import os
from pathlib import Path
import re

if __package__:
    from .linux_module_package import MODULE_FILE
else:
    from linux_module_package import MODULE_FILE


MAX_INDEX = 32 << 20
MAX_ALIAS = 4096
MAX_PATTERNS = 65536


def _strings(properties, name, *, multiple=False):
    value = properties.get(name)
    if value is None:
        return []
    if not value.endswith(b"\0") or len(value) > MAX_ALIAS:
        raise ValueError(f"unterminated or oversized {name}")
    items = value[:-1].split(b"\0")
    if (not multiple and len(items) != 1) or any(
            not s or any(c < 32 or c > 126 for c in s) for s in items):
        raise ValueError(f"invalid {name} string list")
    return [s.decode("ascii") for s in items]


def of_node(tree, path):
    """Linux %pOFn uses the node's basename without its unit address."""
    if path not in tree:
        raise ValueError(f"unknown device tree node {path}")
    props = tree[path]
    name = path.rsplit("/", 1)[-1].partition("@")[0]
    kind = _strings(props, "device_type")
    status = _strings(props, "status")
    compatible = _strings(props, "compatible", multiple=True)
    modalias = "of:N" + name + "T" + (kind[0] if kind else "(null)")
    modalias += "".join("C" + item.replace(" ", "_") for item in compatible)
    if len(modalias) > MAX_ALIAS:
        raise ValueError("oversized OF modalias")
    return {"path": path, "compatible": compatible, "modalias": modalias,
            "status": status[0] if status else None,
            "available": not status or status[0] in ("okay", "ok")}


class DriverAliases:
    """Group matching aliases per provider without selecting a winner."""

    def __init__(self):
        self.exact = {}
        self.other = []
        self.count = 0
        self.firmware = {}

    def add(self, module, pattern, image=None):
        if not pattern.startswith("of:"):
            return
        if not re.fullmatch(r"[A-Za-z0-9_-]{1,255}", module):
            raise ValueError("invalid OF module name")
        if (len(pattern) > MAX_ALIAS or not pattern.startswith("of:N") or
                any(c in "[\\" or not 33 <= ord(c) <= 126 for c in pattern)):
            raise ValueError("unsupported OF alias pattern")
        if self.count >= MAX_PATTERNS:
            raise ValueError("too many OF aliases")
        self.count += 1
        normalized = pattern.replace("-", "_")
        entry = (normalized, module.replace("-", "_"), image, pattern)
        # Most aliases from scripts/mod/file2alias.c differ only in their
        # compatible token. Keep the full glob test for every candidate.
        literal = re.fullmatch(r"of:N\*T\*C([^C*?]+)(?:C\*)?", normalized)
        if literal:
            self.exact.setdefault(literal[1], []).append(entry)
        else:
            self.other.append(entry)

    def load_index(self, source):
        total = 0
        while line := source.readline(2 * MAX_ALIAS + 1):
            total += len(line)
            if total > MAX_INDEX or len(line) > 2 * MAX_ALIAS or b"\0" in line:
                raise ValueError("invalid or oversized text modules.alias")
            fields = line.split()
            if not fields or fields[0].startswith(b"#"):
                continue
            if fields[0] != b"alias" or len(fields) != 3:
                raise ValueError("expected modules.alias records")
            if fields[1].startswith(b"of:"):
                self.add(fields[2].decode("ascii"), fields[1].decode("ascii"))

    def load_module(self, image, records):
        names = [r["value"] for r in records if r.get("key") == "name"]
        if len(names) != 1:
            raise ValueError(f"{image} requires one .modinfo name")
        self.firmware[image] = [r["value"] for r in records if r.get("key") == "firmware"]
        for row in records:
            if row.get("key") == "alias":
                self.add(names[0], row["value"], image)

    def match(self, modalias):
        key = modalias.replace("-", "_")
        candidates = {}
        groups = [self.other]
        groups.extend(self.exact.get(part, ()) for part in set(key.split("C")[1:]))
        for entries in groups:
            for pattern, module, image, original in entries:
                if fnmatchcase(key, pattern):
                    candidates.setdefault((module, image), set()).add(original)
        result = []
        for module, image in sorted(candidates, key=lambda pair: (pair[0], pair[1] or "")):
            patterns = candidates[module, image]
            row = {"name": module, "aliases": sorted(patterns)}
            if image is not None:
                row.update(image=image, firmware=self.firmware[image])
            result.append(row)
        return result


def select_driver(tree, path, aliases):
    """Allow implicit primary selection only for one available candidate."""
    node = of_node(tree, path)
    if not node["available"]:
        raise ValueError(f"unavailable device tree node {path}")
    index = DriverAliases()
    index.load_index(aliases)
    candidates = index.match(node["modalias"])
    if not candidates:
        raise ValueError(f"no OF module alias matches {path}")
    if len(candidates) > 1:
        names = ", ".join(row["name"] for row in candidates[:8])
        raise ValueError(f"ambiguous OF modules for {path}: {names}")
    return candidates[0]["name"], node["modalias"]


def index_providers(directories):
    """Index ordinary files under caller-selected roots without following links."""
    index = {}

    def failed(error):
        raise error

    for directory in directories:
        root = directory.resolve(strict=True)
        if not root.is_dir():
            raise ValueError(f"expected a directory, got {root}")
        for parent, _, files in os.walk(root, onerror=failed):
            for filename in files:
                match = MODULE_FILE.fullmatch(filename)
                if match:
                    path = Path(parent) / filename
                    if not path.is_symlink() and path.is_file():
                        name = match[1].replace("-", "_")
                        index.setdefault(name, set()).add(path)
    return index


def catalogue(primary, kernel, directories, headers, package=None, *, driver=None, records=None,
              verify=None):
    """Return a lazy module list, checking each declared dependency as it is reached."""
    packaged_target = package is not None and package.primary is not None
    index = None
    if driver is not None:
        if primary is not None or records is None:
            raise ValueError("select either a primary file or an OF driver")
        requested, modalias = driver
        if packaged_target:
            primary = package.materialize(requested, primary=True)
        else:
            index = index_providers(directories)
            choices = index.get(requested, set())
            if len(choices) != 1:
                raise ValueError(f"expected exactly one module file for {requested}")
            primary, = choices
        # A stale modules.alias must never silently select a different driver.
        actual = DriverAliases()
        actual.load_module(str(primary), records(primary))
        matches = actual.match(modalias)
        if len(matches) != 1 or matches[0]["name"] != requested:
            raise ValueError(f"{primary} does not declare the expected OF alias for {requested}")
    elif packaged_target:
        match = MODULE_FILE.fullmatch(str(primary))
        if not match:
            raise ValueError("select a .ko basename within --package")
        requested = match[1].replace("-", "_")
        primary = package.materialize(requested, primary=True)
    else:
        primary = primary.resolve(strict=True)
    entries = []
    pending = deque()
    selected = set()
    modules = {}

    def add(module_id, path):
        entries.append({"id": module_id, "image": str(path), "load": "lazy"})

    def dependencies(path, header):
        info = header.get("linux_module")
        if not info or not info.get("name") or "depends" not in info:
            raise ValueError(f"{path} needs unique .modinfo name and depends records")
        name = info["name"].replace("-", "_")
        providers = [item.replace("-", "_") for item in info["depends"]]
        if verify is not None:
            modules[name] = path, providers
        for provider in providers:
            if provider not in selected:
                selected.add(provider)
                if len(selected) > 64:
                    raise ValueError("linux-kernel supports at most 64 dependencies")
                pending.append(provider)
        return name

    target = headers(primary)
    name = dependencies(primary, target)
    if (packaged_target or driver is not None) and requested != name:
        raise ValueError(f"module entry {requested} provides {name}")
    add("linux.target", primary)
    if kernel is not None:
        kernel = kernel.resolve(strict=True)
        # The symbol verifier opens the linked kernel once and compares its
        # architecture with every module. Avoid decoding a boot wrapper twice.
        if verify is None:
            linked = headers(kernel)
            if (linked["arch"] != target["arch"] or "linux_module" in linked or
                    linked["target_profile"]["domain"] != "kernel"):
                raise ValueError(f"{kernel} is not a matching linked kernel")
        add("linux.core", kernel)

    # An ordinary distribution can have many thousands of modules. Only
    # include the reachable subset in the module set. Native execution owns
    # ordering, cycle detection, relocation and version checks.
    if index is None and pending:
        index = index_providers(directories)
    while pending:
        provider = pending.popleft()
        if provider == name:
            raise ValueError(f"cyclic module dependency on {name}")
        choices = index.get(provider, set())
        packed = package and provider in package.index
        if len(choices) > 1 or (choices and packed):
            raise ValueError(f"ambiguous files for {provider}: {sorted(map(str, choices))}")
        if packed:
            path = package.materialize(provider)
        elif choices:
            path, = choices
        else:
            raise ValueError(f"missing {provider} in the supplied module sources")
        header = headers(path)
        if header["arch"] != target["arch"] or dependencies(path, header) != provider:
            raise ValueError(f"{path} does not provide {provider} for {target['arch']}")
        add(provider, path)
    if verify is not None:
        verify(kernel, modules)
    return {"modules": entries}

"""Match explicit Linux module dependencies before declaring external addresses."""

from pathlib import Path


def provider_paths(arguments):
    """Preserve the load order and the caller's execution catalogue names."""
    if len(arguments) > 64:
        raise ValueError("too many module dependencies")
    paths = {}
    for item in arguments:
        name, _, path = item.partition("=")
        if (not name or "\x00" in name or len(name.encode()) > 128 or not path or
                name in paths):
            raise ValueError("expected distinct --import-provider ID=MODULE arguments")
        paths[name] = Path(path)
    return paths


def import_rows(table, arch):
    """Validate even the rows that will be satisfied by a real export."""
    if table["arch"] != arch or not isinstance(table["imports"], list):
        raise ValueError("module imports do not match the target architecture")
    seen = set()
    for row in table["imports"]:
        name, kind = row["name"], row["kind"]
        counts = (row["branches"], row["addresses"], row["other"])
        if (not isinstance(name, str) or not name or name in seen or
                any(type(n) is not int or n < 0 for n in counts) or not any(counts)):
            raise ValueError("invalid module import record")
        seen.add(name)
        if kind not in ("unspecified", "function", "object") or (kind == "object" and counts[0]):
            raise ValueError(f"{name} requires a matching provider")
        yield row


def merge_external_imports(module, primary, providers):
    """Resolve each input against earlier exports, then combine only the remaining uses."""
    arch = module["arch"]
    release = module["linux_module"]["vermagic"].split(maxsplit=1)[:1]
    exports = {}
    external = {}
    versions = {}

    def consume(table):
        # As in the loader, compare only versions present on both sides.
        requested = {}
        for entry in table.get("versions", []):
            name, crc = entry["name"], entry["crc"]
            if name in requested or type(crc) is not int or not 0 <= crc <= 0xffffffff:
                raise ValueError(f"invalid module version for {name}")
            if exports.get(name) is not None and crc != exports[name]:
                raise ValueError(f"kernel module ABI version mismatch: {name}")
            requested[name] = crc
        for row in import_rows(table, arch):
            name = row["name"]
            if name in exports:
                continue
            # All consumers of an external symbol share one kernel binding.
            if name in requested:
                crc = requested[name]
                if versions.setdefault(name, crc) != crc:
                    raise ValueError(f"conflicting module versions for {name}")
            if name not in external:
                external[name] = dict(row)
                continue
            merged = external[name]
            if merged["kind"] == "unspecified":
                merged["kind"] = row["kind"]
            elif row["kind"] not in ("unspecified", merged["kind"]):
                raise ValueError(f"conflicting module import types for {name}")
            for key in ("branches", "addresses", "other"):
                merged[key] += row[key]

    for identifier, (header, table) in providers.items():
        if header["arch"] != arch or "linux_module" not in header:
            raise ValueError(f"{identifier} must be a matching Linux module")
        if header["linux_module"]["vermagic"].split(maxsplit=1)[:1] != release:
            raise ValueError(f"{identifier} vermagic disagrees with target module")
        consume(table)
        if not table.get("exports"):
            raise ValueError(f"{identifier} has no validated module exports")
        for entry in table["exports"]:
            name = entry["name"]
            if not isinstance(name, str) or not name or name in exports:
                raise ValueError(f"ambiguous kernel export: {name}")
            if name in external:
                raise ValueError(f"load the provider of {name} before its users")
            exports[name] = entry.get("crc")
    consume(primary)
    return {"arch": arch, "imports": list(external.values()),
            "versions": [dict(name=name, crc=crc) for name, crc in versions.items()]}

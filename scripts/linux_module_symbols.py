"""Compare a selected module set with its providers without executing guest code."""

from collections import Counter
from graphlib import CycleError, TopologicalSorter


def _namespaces(records):
    # .modinfo is a byte string table. Preserve non-UTF-8 imports exactly.
    for record in records:
        if record.get("key") == "import_ns":
            yield record["value"].encode()
        elif "raw_hex" in record:
            key, sep, value = bytes.fromhex(record["raw_hex"]).partition(b"=")
            if sep and key == b"import_ns":
                yield value


def _module_matches(namespace, name):
    # EXPORT_SYMBOL_FOR_MODULES allows only a trailing '*' in each pattern.
    # As in Linux mod_strncmp, '-' and '_' compare equal in module names.
    for pattern in namespace.removeprefix(b"module:").replace(b"-", b"_").split(b","):
        if pattern.endswith(b"*"):
            if name.startswith(pattern[:-1]):
                return True
        elif pattern == name:
            return True
    return False


def check_module_symbols(kernel, modules, imports, records):
    """Check each consumer against the kernel and its own dependency closure.

    modules maps normalized .modinfo names to (path, dependency names).
    Keep only provider rows between inputs. Checking symbol metadata does
    not require relocation support or a runnable execution environment.
    """
    try:
        order = tuple(TopologicalSorter({m: deps for m, (_, deps) in modules.items()}).static_order())
    except CycleError as error:
        raise ValueError("cyclic module dependency: " + " -> ".join(error.args[1])) from error

    counts = Counter()
    exports = {}
    closures = {}

    def publish(owner, rows):
        for entry in rows:
            symbol = entry["name"]
            if symbol in exports:
                raise ValueError(f"ambiguous kernel export: {symbol}")
            exports[symbol] = owner, entry

    publish(None, kernel["exports"])
    for module in order:
        path, deps = modules[module]
        available = set(deps)
        for dep in deps:
            available.update(closures[dep])
        closures[module] = available
        table = imports(path)
        if table["arch"] != kernel["arch"]:
            raise ValueError(f"{module}: module imports do not match the kernel architecture")
        uses = {row["name"]: row["binding"] for row in table["imports"]}
        versions = {row["name"]: row["crc"] for row in table["versions"]}
        # module_layout can have a version requirement without a relocation.
        for symbol in versions:
            uses.setdefault(symbol, "global")
        spaces = None
        for symbol, binding in uses.items():
            owner, entry = exports.get(symbol, (None, None))
            if entry is None or (owner is not None and owner not in available):
                if binding == "weak":
                    counts["weak"] += 1
                    continue
                raise ValueError(f"{module}: no kernel or dependency export for {symbol}")

            label = f"{module}: {symbol} from {owner or 'vmlinux'}"
            if symbol in versions:
                required = versions[symbol]
                provided = entry.get("crc")
                if provided is None:
                    raise ValueError(f"{label} lacks required CRC {required:#010x}")
                if required != provided:
                    raise ValueError(f"{label} requires CRC {required:#010x}, got {provided:#010x}")
                counts["versions"] += 1

            namespace = (bytes.fromhex(entry["namespace_hex"]) if "namespace_hex" in entry
                         else entry.get("namespace", "").encode())
            if namespace:
                if namespace.startswith(b"module:"):
                    if not _module_matches(namespace, module.encode()):
                        raise ValueError(f"{label} excludes this module under {namespace!r}")
                else:
                    if spaces is None:
                        spaces = set(_namespaces(records(path)))
                    if namespace not in spaces:
                        raise ValueError(f"{label} requires import_ns={namespace!r}")
                counts["namespaces"] += 1
            counts["symbols"] += 1
        publish(module, table.get("exports", ()))
    return counts

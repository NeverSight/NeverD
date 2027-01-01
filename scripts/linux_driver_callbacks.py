"""Match static Linux driver pointers against module symbols and relocations.

BTF or a fixed i386 layout selects the pointer field. For ET_REL, the section
being patched and the section containing the target have independent bases.
"""
from __future__ import annotations
from functools import cache

if __package__:
    from .linux_image import guest_unsigned
else:
    from linux_image import guest_unsigned


# The executor selects table offsets from st_size. Check that size against
# the corresponding ABI before using any field offset.
DRIVER_OBJECTS = {
    "sock_family": ("sock_register", "net_proto_family"),
    "p9_transport": ("v9fs_register_trans", "p9_trans_module"),
    "sysfs_bin": ("sysfs_create_bin_file", "bin_attribute"),
    "driver_file": ("driver_create_file", "driver_attribute"),
    "netdevice_notifier": ("register_netdevice_notifier", "notifier_block"),
    "inetaddr_notifier": ("register_inetaddr_notifier", "notifier_block"),
    "inet6addr_notifier": ("register_inet6addr_notifier", "notifier_block"),
    "netlink_notifier": ("netlink_register_notifier", "notifier_block"),
    "pm_notifier": ("register_pm_notifier", "notifier_block"),
    "cpu_pm_notifier": ("cpu_pm_register_notifier", "notifier_block"),
    "can_proto": ("can_proto_register", "can_proto"),
    "proto": ("proto_register", "proto"),
    "packet_type": ("dev_add_pack", "packet_type"),
    "textsearch": ("textsearch_register", "ts_ops"),
}

PERNET = ("pernet_device", "pernet_subsys")
SEARCH_OPERATIONS = ("init", "find", "destroy", "get_pattern", "get_pattern_len")
# ELF R_386_32, R_X86_64_64, R_AARCH64_ABS64 and symbol types.
ABSOLUTE = {"x86": (4, 1), "x86_64": (8, 1), "aarch64": (8, 257)}
STT_NOTYPE, STT_OBJECT, STT_FUNC, STT_SECTION = 0, 1, 2, 3
SIMPLE_READ = "sysfs_bin_attr_simple_read"


def object_symbol(symbols, name, role, record):
    if not isinstance(name, str) or not name:
        raise ValueError(f"expected a module object name for {role}")
    matches = [s for s in symbols if s["name"] == name]
    if len(matches) != 1:
        raise ValueError(f"expected one {role} object named {name}")
    size = matches[0]["size"]
    if type(size) is not int or size != record["size"]:
        raise ValueError(f"module object {name} conflicts with {record['name']} size "
                         f"(expected {record['size']}, found {size})")
    return matches[0]


def data_location(obj, sections, role):
    name = obj["name"]
    start = int(obj["addr"], 0)
    end = start + obj["size"]
    stored = [s for s in sections if s["flags"] in ("R--", "RW-") and
              int(s["va"], 0) <= start and end <= int(s["va"], 0) + min(s["size"], s["file_sz"])]
    if len(stored) != 1:
        raise ValueError(f"expected one initialized data section for {name}")
    dest = stored[0]["name"]
    if not dest or sum(s["name"] == dest for s in sections) != 1:
        raise ValueError(f"ambiguous {role} section for {name}")
    return dest, start - int(stored[0]["va"], 0)


def pointer_relocation(arch, obj, field, sections, relocations, role, optional=False):
    """Locate one absolute pointer in initialized module data."""
    name = obj["name"]
    start = int(obj["addr"], 0)
    end = start + obj["size"]
    offset = field["offset"]
    width, absolute = ABSOLUTE[arch]
    if (start < 0 or start % width or end > 1 << (width * 8) or type(offset) is not int or
            offset % width or field["size"] != width or not 0 <= offset <= obj["size"] - width):
        raise ValueError(f"invalid {role} extent in {name}")
    dest, base = data_location(obj, sections, role)
    site = base + offset
    matches = [r for r in relocations if r.get("target_section") == dest and
               abs(int(r["addr"], 0) - site) < width]
    if optional and not matches:
        # A statically null field has no relocation. The runtime
        # still checks the complete relocated table before registration.
        return None
    if (len(matches) != 1 or int(matches[0]["addr"], 0) != site or
            matches[0]["type"] != absolute):
        raise ValueError(f"expected one absolute {role} relocation in {name}")
    return matches[0]


def pointer_target(arch, name, r, sections, *, data=False, simple_reader=False, writable_id=False):
    """Resolve a pointer to a section and offset. The external simple reader has no section."""
    role = "object" if data else "callback"
    section = r.get("symbol_section")
    stype = r.get("symbol_type")
    # An i386 REL field lives in the input file. The address already
    # relocated by the loader is not an addend.
    addend = r.get("implicit_addend" if arch == "x86" else "addend")
    if type(addend) is not int or type(stype) is not int:
        raise ValueError(f"invalid {role} symbol in {name}")
    if (not data and not section and simple_reader and r["symbol"] == SIMPLE_READ and not addend and
            stype in (STT_NOTYPE, STT_FUNC) and "symbol_value" not in r):
        return None
    target_type = STT_OBJECT if data else STT_FUNC
    if not section or stype not in (target_type, STT_SECTION):
        raise ValueError(f"expected a local {role} in {name}")
    targets = [s for s in sections if s["name"] == section]
    flags = ("R--", "RW-") if data else ("R-X",)
    if len(targets) != 1 or targets[0]["flags"] not in flags:
        raise ValueError(f"expected a unique {role} section for {name}")
    target = targets[0]
    delta = int(r["symbol_value"], 0) + addend
    # An unsigned int ID can live in the module's zero-initialized BSS.
    # Only its writable storage is required. Functions and other targets
    # still need file-backed bytes.
    if writable_id:
        if (not data or target["flags"] != "RW-" or delta % 4 or
                not 0 <= delta <= target["size"] - 4):
            raise ValueError(f"invalid writable pernet ID in {name}")
    elif not 0 <= delta < min(target["size"], target["file_sz"]):
        raise ValueError(f"{role} outside {section} in {name}")
    return target, delta


def pointer_symbol(arch, obj, field, symbols, sections, relocations, *,
                   data=False, simple_reader=False, optional=False, writable_id=False):
    """Resolve one absolute pointer at the exact start of a symbol."""
    role = "object" if data else "callback"
    r = pointer_relocation(arch, obj, field, sections, relocations, role, optional)
    if r is None:
        return None
    return relocation_symbol(arch, obj["name"], r, symbols, sections, data=data,
                             simple_reader=simple_reader, writable_id=writable_id)


def relocation_symbol(arch, name, r, symbols, sections, *,
                      data=False, simple_reader=False, writable_id=False):
    """Match a checked pointer relocation to one symbol at its destination."""
    role = "object" if data else "callback"
    resolved = pointer_target(arch, name, r, sections, data=data, simple_reader=simple_reader,
                              writable_id=writable_id)
    if resolved is None:
        return SIMPLE_READ
    target, delta = resolved
    address = int(target["va"], 0) + delta
    candidates = [s for s in symbols if s["name"] and s["size"] > 0 and
                  int(s["addr"], 0) == address]
    if r["symbol_type"] != STT_SECTION:
        candidates = [s for s in candidates if delta == int(r["symbol_value"], 0) and
                      s["name"] == r["symbol"]]
    if (len(candidates) != 1 or
            sum(s["name"] == candidates[0]["name"] for s in symbols) != 1):
        raise ValueError(f"no unique {role} at {address:#x} for {name}, supply it explicitly")
    return candidates[0]["name"]


def platform_driver_symbol(arch, platform, table, read_bytes):
    """Identify an unambiguous static LP64 driver without relying on symbol spelling."""
    if arch not in ("x86_64", "aarch64") or read_bytes is None:
        raise ValueError("automatic platform_driver selection requires a standalone LP64 module")
    probe = [m for m in platform["members"] if m["name"] == "probe"]
    embedded = [m for m in platform["members"] if m["name"] == "driver"]
    if (len(probe) != 1 or probe[0]["kind"] != "field" or probe[0]["size"] != 8 or
            probe[0]["offset"] != 0 or probe[0]["bitOffset"] != 0 or
            probe[0]["type"] != "int32_t (*)(struct platform_device *)" or len(embedded) != 1):
        raise ValueError("expected a platform_driver with a probe callback and embedded driver")

    # A relocation in init/exit can legitimately name an adjacent state
    # pointer. Start with initialized storage of exactly the kernel's type
    # size. Multiple equally sized writable objects require an explicit name.
    symbols, sections = table("symbols"), table("sections")
    ranges = [(int(s["va"], 0), min(s["size"], s["file_sz"])) for s in sections if s["flags"] == "RW-"]
    candidates = []
    for obj in symbols:
        if obj["name"] and obj["size"] == platform["size"]:
            addr = int(obj["addr"], 0)
            if any(base <= addr and addr + obj["size"] <= base + size for base, size in ranges):
                candidates.append(obj)
    if len(candidates) != 1:
        raise ValueError("expected one writable platform_driver candidate, specify driver explicitly")
    obj = candidates[0]
    object_symbol(symbols, obj["name"], "platform_driver", platform)
    relocs = table("relocs")
    pointer_symbol(arch, obj, probe[0], symbols, sections, relocs)

    # driver_layouts checked that device_driver.name is at byte zero.
    field = dict(offset=embedded[0]["offset"], size=8)
    r = pointer_relocation(arch, obj, field, sections, relocs, "platform_driver name")
    target = [s for s in sections if s["name"] == r.get("symbol_section")]
    if (len(target) != 1 or target[0]["flags"] != "R--" or
            r.get("symbol_type") not in (STT_SECTION, STT_OBJECT) or
            type(r.get("addend")) is not int or not r.get("symbol_value")):
        raise ValueError("expected a local read-only platform_driver name")
    section = target[0]
    delta = int(r["symbol_value"], 0) + r["addend"]
    end = min(section["size"], section["file_sz"])
    if not 0 <= delta < end:
        raise ValueError("platform_driver name outside initialized data")
    raw = read_bytes(int(section["va"], 0) + delta, min(65, end - delta))
    name, terminator, _ = raw.partition(b"\0")
    if not terminator or not name or b"/" in name or any(not 0x21 <= c <= 0x7e for c in name):
        raise ValueError("expected a short nonempty platform_driver name, specify driver explicitly")
    return obj["name"]


def infer_genl(item, arch):
    return "genl_family" in item and (
        "name" not in item or "version" not in item or
        ("mcgrp_offset" in item and "groups" not in item) or
        (arch == "x86" and ("module_offset" not in item or
                            ("groups" in item and "group_size" not in item))))


def static_data(arch, symbol, role, table, read_bytes, ranges):
    # Pointers outside the requested scalar fields normally have relocations.
    # Reject even a partial overlap with the fields we read.
    addr = int(symbol["addr"], 0)
    section, start = data_location(symbol, table("sections"), role)
    width = ABSOLUTE[arch][0]
    for reloc in table("relocs"):
        if reloc.get("target_section") != section:
            continue
        off = int(reloc["addr"], 0) - start
        if any(off < pos + n and pos < off + width for pos, n in ranges):
            raise ValueError(f"unexpected relocation in static {role} data in {symbol['name']}")
    raw = read_bytes(addr, symbol["size"])
    if len(raw) != symbol["size"]:
        raise ValueError(f"incomplete {role} data in {symbol['name']}")
    return raw


def static_name(raw, role):
    text, end, _ = raw.partition(b"\0")
    if not text or not end:
        raise ValueError(f"expected a terminated {role} name")
    return text.decode("utf-8")


def declare_fields(item, role, actual):
    for key, value in actual.items():
        given = item.setdefault(key, value)
        if (guest_unsigned(given) if isinstance(value, int) else given) != value:
            raise ValueError(f"{role} {key} conflicts with module data")


def static_fields(arch, symbol, record, table, read_bytes, keys, *, owner=None):
    role = record["name"]
    fields = {m["name"]: m for m in record["members"]}
    if owner:
        target = pointer_symbol(arch, symbol, fields[owner], table("symbols"), table("sections"),
                                table("relocs"), data=True)
        if target != "__this_module":
            raise ValueError(f"{role} owner must be __this_module")
    ranges = [(fields[k]["offset"], fields[k]["size"]) for k in keys]
    raw = static_data(arch, symbol, role, table, read_bytes, ranges)
    return {k: raw[pos:pos + size] for k, (pos, size) in zip(keys, ranges)}


def prepare_genl(item, arch, types, table, read_bytes):
    """Recover static family identity. IDs and multicast ranges are assigned at runtime."""
    if not read_bytes:
        raise ValueError("genl_family inference requires module data")
    record = types["genl_family"]
    fields = {f["name"]: f for f in record["members"]}
    group_size = types["genl_multicast_group"]["size"]
    symbols = table("symbols")
    obj = object_symbol(symbols, item["genl_family"], "genl_family", record)
    groups = pointer_symbol(arch, obj, fields["mcgrps"], symbols, table("sections"),
                            table("relocs"), data=True, optional=True)
    keys = ("name", "version", "n_mcgrps", "id", "mcgrp_offset")
    if not groups:
        keys += ("mcgrps",)
    raw = static_fields(arch, obj, record, table, read_bytes, keys, owner="module")
    if any(raw["id"]) or any(raw["mcgrp_offset"]):
        raise ValueError("expected an unassigned static genl_family")
    actual = {"name": static_name(raw["name"], "genl_family"),
              "version": int.from_bytes(raw["version"], "little"),
              "module_offset": fields["module"]["offset"]}
    count = raw["n_mcgrps"][0]
    if count > 64 or bool(count) != bool(groups) or (not groups and any(raw["mcgrps"])):
        raise ValueError("genl_family group count and table disagree")
    if groups:
        size = count * group_size
        array = object_symbol(symbols, groups, "multicast group", dict(name="group array", size=size))
        entries = static_data(arch, array, "genl_family", table, read_bytes, [(0, size)])
        actual["groups"] = [static_name(entries[i:i + 16], "multicast group")
                            for i in range(0, size, group_size)]
        actual["group_size"] = group_size
    elif "groups" in item:
        raise ValueError("unexpected groups for static genl_family")
    declare_fields(item, "genl_family", actual)


PROTOCOL_FIELDS = {"proto": ("name",), "sock_family": ("family",), "packet_type": ("ethertype",),
                   "can_proto": ("socket_type", "protocol", "name")}


def prepare_protocol(item, key, arch, types, table, read_bytes):
    """Use the BTF members validated by driver_layouts, including byte order."""
    def fields(tag, name, keys, *, owner=False):
        record = types[tag]
        symbol = object_symbol(table("symbols"), item[name], name, record)
        return static_fields(arch, symbol, record, table, read_bytes, keys,
                             owner="owner" if owner else None)

    if key == "sock_family":
        f = fields("net_proto_family", key, ("family",), owner=True)
        number = int.from_bytes(f["family"], "little")
        if number >= 46:
            raise ValueError("socket family outside the supported NPROTO range")
        item["family"] = number
    elif key == "packet_type":
        f = fields(key, key, ("type", "dev"))
        if any(f["dev"]):
            raise ValueError("packet_type requires a null device")
        item["ethertype"] = int.from_bytes(f["type"], "big")
    else:
        actual = {}
        if key == "can_proto":
            f = fields(key, key, ("type", "protocol"))
            actual["protocol"] = int.from_bytes(f["protocol"], "little")
            actual["socket_type"] = int.from_bytes(f["type"], "little")
            ops = fields("proto_ops", "ops", ("family",))
            if (actual["protocol"] >= 8 or actual["socket_type"] not in (2, 3, 5) or
                    int.from_bytes(ops["family"], "little") != 29):
                raise ValueError("unsupported CAN protocol operations")
        proto = fields("proto", "prot" if key == "can_proto" else key, ("name", "obj_size"), owner=True)
        if not any(proto["obj_size"]):
            raise ValueError("empty socket protocol object size")
        actual["name"] = static_name(proto["name"], "proto")
        declare_fields(item, key, actual)


def prepare_driver_objects(env, arch, types, read_table, *, import_addresses, read_bytes=None):
    """Fill missing static fields. Keep explicit values for dynamic initializers."""
    table = cache(read_table)
    if arch == "x86":
        # Check the fixed i386 layouts without BTF. Recheck the resolved
        # pointers in guest memory on registration and removal.
        fields = [dict(name=name, offset=i * 4, size=4)
                  for i, name in enumerate(SEARCH_OPERATIONS, 1)]
        types = {
            "ts_ops": dict(name="ts_ops", size=36, members=fields),
            "driver_attribute": dict(name="driver_attribute", size=16, members=[
                dict(name="show", offset=8, size=4), dict(name="store", offset=12, size=4)]),
            "notifier_block": dict(name="notifier_block", size=12,
                                   members=[dict(name="notifier_call", offset=0, size=4)]),
            "delayed_work": dict(name="delayed_work", size=44),
            "work_struct": dict(name="work_struct", size=16,
                                members=[dict(name="func", offset=12, size=4)]),
            "genl_family": dict(name="genl_family", size=72, members=[
                dict(name=name, offset=off, size=size) for name, off, size in
                (("id", 0, 4), ("name", 8, 16), ("version", 24, 4),
                 ("mcgrp_offset", 32, 4), ("n_mcgrps", 39, 1),
                 ("mcgrps", 64, 4), ("module", 68, 4))]),
            "genl_multicast_group": dict(size=17),
        }

    def prepare(item, key, tag, option, member, *, data=False, verify=False):
        record = types[tag]
        if key == "work" and item[key] in env.get("delayed_work", ()):
            # The work_struct is at offset zero, but the enclosing symbol
            # has the full delayed_work size, including Android reserves.
            record = dict(record, name="delayed_work", size=types["delayed_work"]["size"])
        obj = object_symbol(table("symbols"), item[key], key, record)
        if option in item and not verify:
            return
        fields = [m for m in record["members"] if m["name"] == member]
        if len(fields) != 1:
            raise ValueError(f"expected one {tag}.{member} field")
        symbol = pointer_symbol(arch, obj, fields[0], table("symbols"), table("sections"),
                                table("relocs"), data=data, simple_reader=key == "sysfs_bin",
                                 optional=key == "textsearch" and member == "destroy")
        if symbol is None:
            return
        if not data and symbol == SIMPLE_READ:
            kinds = env.setdefault("import_kinds", {})
            if import_addresses:
                kinds.setdefault(symbol, "function")
            if kinds.get(symbol) != "function":
                raise ValueError(f"declare {symbol} as a function or use --import-addresses")
        if item.setdefault(option, symbol) != symbol:
            raise ValueError(f"{key} {option} conflicts with module relocation")

    for item in env.get("driver_registrations", []):
        if infer_genl(item, arch):
            prepare_genl(item, arch, types, table, read_bytes)
        if "device_driver" in item:
            name = item["device_driver"]
            offset = item["driver_offset"]
            if isinstance(offset, str):
                offset = int(offset, 16 if offset.lower().startswith("0x") else 10)
            matches = [s["size"] for s in table("symbols") if s["name"] == name]
            size = 12 if arch == "x86" else types["device_driver"]["size"]
            if (len(matches) != 1 or type(matches[0]) is not int or type(offset) is not int or
                    offset < 0 or offset + size > matches[0]):
                raise ValueError(f"expected one {name} containing device_driver at driver_offset")
            if arch != "x86":
                object_symbol(table("symbols"), item["bus_symbol"], "bus_type", types["bus_type"])
        if "net_device" in item:
            record = types["net_device_ops"]
            ops = object_symbol(table("symbols"), item.get("ops"), "net_device_ops", record)
            fields = [m for m in record["members"] if m["name"] == "ndo_start_xmit"]
            if len(fields) != 1:
                raise ValueError("expected one net_device_ops.ndo_start_xmit field")
            target = pointer_symbol(arch, ops, fields[0], table("symbols"), table("sections"), table("relocs"))
            if item.setdefault("start_xmit", target) != target:
                raise ValueError("net_device start_xmit conflicts with module relocation")

        for key in PERNET:
            if key not in item:
                continue
            record = types["pernet_operations"]
            ops = object_symbol(table("symbols"), item[key], key, record)
            for option, member in (("init", "init"), ("exit", "exit"), ("id_symbol", "id")):
                fields = [f for f in record["members"] if f["name"] == member]
                if len(fields) != 1:
                    raise ValueError(f"expected one pernet_operations.{member} field")
                symbol = pointer_symbol(arch, ops, fields[0], table("symbols"), table("sections"),
                                        table("relocs"), data=member == "id", writable_id=member == "id",
                                        optional=member in ("init", "id"))
                if symbol is None:
                    if option in item:
                        raise ValueError(f"pernet {option} conflicts with missing module relocation")
                    continue
                if item.setdefault(option, symbol) != symbol:
                    raise ValueError(f"pernet {option} conflicts with module relocation")
            if "id_symbol" in item and "init" not in item:
                raise ValueError("pernet ID requires an init callback")
            if "id_symbol" in item:
                object_symbol(table("symbols"), item["id_symbol"], "pernet ID", dict(name="uint32_t", size=4))
            else:
                # With no ID only the exit callback and optional init callback
                # may be present at load time.
                allowed = (16, 32) if "init" in item else (32,)
                absent = [(i, 8) for i in range(0, ops["size"], 8) if i not in allowed]
                if read_bytes:
                    raw = static_data(arch, ops, "pernet", table, read_bytes, absent)
                    if any(any(raw[i:i + n]) for i, n in absent):
                        raise ValueError("unexpected fields in pernet operations without ID")
                else:
                    for off, n in absent:
                        if pointer_relocation(arch, ops, dict(offset=off, size=n), table("sections"),
                                              table("relocs"), "pernet", optional=True):
                            raise ValueError("unexpected relocation in pernet operations without ID")

        if "rhashtable" in item:
            object_symbol(table("symbols"), item["rhashtable"], "rhashtable", types["rhashtable"])
            object_symbol(table("symbols"), item.get("params"), "rhashtable_params",
                          types["rhashtable_params"])

        if "platform_driver" in types:
            platform = types["platform_driver"]
            if item.get("bus") == "platform":
                if "driver" not in item:
                    item["driver"] = platform_driver_symbol(arch, platform, table, read_bytes)
                else:
                    object_symbol(table("symbols"), item["driver"], "platform_driver", platform)
            if "platform_drivers" in item:
                drivers = item["platform_drivers"]
                if not isinstance(drivers, list) or not 1 <= len(drivers) <= 64:
                    raise ValueError("expected 1 to 64 platform_drivers")
                object_symbol(table("symbols"), item.get("array"), "platform_driver array",
                              dict(name="platform_driver array", size=8 * len(drivers)))
                for name in drivers:
                    object_symbol(table("symbols"), name, "platform_driver", platform)
        if "bus_notifier" in item and "callback" not in item:
            prepare(item, "bus_notifier", "notifier_block", "callback", "notifier_call")
        for key, (_, tag) in DRIVER_OBJECTS.items():
            if key not in item:
                continue
            infer = read_bytes is not None and any(
                name not in item for name in PROTOCOL_FIELDS.get(key, ()))
            if key == "can_proto":
                for member, target in (("ops", "proto_ops"), ("prot", "proto")):
                    prepare(item, key, tag, member, member, data=True, verify=infer)
                    if not infer:
                        object_symbol(table("symbols"), item[member], member, types[target])
            elif key == "proto":
                if not infer:
                    object_symbol(table("symbols"), item[key], key, types[tag])
            elif key == "textsearch":
                for member in SEARCH_OPERATIONS:
                    prepare(item, key, tag, member, member)
            elif key == "driver_file":
                if arch != "x86":
                    object_symbol(table("symbols"), item.get("pci_driver"), "pci_driver",
                                  types["pci_driver"])
                mode = item.get("mode")
                if isinstance(mode, str) and mode.startswith(("0x", "0X")):
                    mode = int(mode, 16)
                if type(mode) is not int or not mode or mode & ~0o666:
                    raise ValueError("invalid driver_file mode")
                for member, bits in (("show", 0o444), ("store", 0o222)):
                    if mode & bits:
                        prepare(item, key, tag, member, member)
                    elif member in item:
                        raise ValueError(f"driver_file mode conflicts with {member}")
            elif key == "packet_type":
                prepare(item, key, tag, "receive", "func", verify=infer)
            elif tag == "notifier_block":
                prepare(item, key, tag, "callback", "notifier_call")
            else:
                member = "read" if key == "sysfs_bin" else "create"
                prepare(item, key, tag, member, member, verify=infer)
            if infer:
                prepare_protocol(item, key, arch, types, table, read_bytes)
    for work in env.get("deferred_work", []):
        if not isinstance(work, dict) or "work" not in work:
            raise ValueError("expected a deferred work object with a work symbol")
        if "function" not in work:
            if "container" in work:
                raise ValueError("supply deferred_work.function for a device container")
            try:
                prepare(work, "work", "work_struct", "function", "func")
            except ValueError as error:
                raise ValueError(f"{error}. For a runtime initializer such as INIT_WORK, "
                                 "supply deferred_work.function explicitly") from error

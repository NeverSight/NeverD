#!/usr/bin/env python3
"""Prepare a linux-kernel execution configuration from a matching image.

Use the image for build settings and optional type information. Select a
standalone module or the image itself. The command writes JSON to stdout.
"""
from __future__ import annotations

import argparse
from copy import deepcopy
from functools import cache
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys

if __package__:
    from .linux_firmware import FirmwareFiles
    from .linux_driver_callbacks import DRIVER_OBJECTS, PERNET, infer_genl, prepare_driver_objects
    from .linux_netdevice import check_layout as check_net_device_layout, net_device_layout, registration_offset
    from .linux_module_providers import import_rows, merge_external_imports, provider_paths
    from .linux_device_tree import add_node_arguments, has_tree, kernel_inputs, selected_node
    from .linux_image import (guest_unsigned, image_bytes, image_headers, image_table, kernel_exports,
                              kernel_parameters, module_imports, unique_object)
else:
    from linux_firmware import FirmwareFiles
    from linux_driver_callbacks import DRIVER_OBJECTS, PERNET, infer_genl, prepare_driver_objects
    from linux_netdevice import check_layout as check_net_device_layout, net_device_layout, registration_offset
    from linux_module_providers import import_rows, merge_external_imports, provider_paths
    from linux_device_tree import add_node_arguments, has_tree, kernel_inputs, selected_node
    from linux_image import (guest_unsigned, image_bytes, image_headers, image_table, kernel_exports,
                             kernel_parameters, module_imports, unique_object)


def socket_buffer_layout(types, arch="x86_64"):
    """Check the six cursor fields, including the architecture's sk_buff_data_t."""
    word = 4 if arch == "x86" else 8
    records = btf_records(types, ("sk_buff",))
    record = records["sk_buff"]
    if (record.get("origin") != "btf" or record.get("kind") != "struct" or
            record.get("name") != "sk_buff" or record.get("defined") is not True):
        raise ValueError("expected a defined sk_buff from kernel BTF")
    size = record["size"]
    if type(size) is not int or not 0 < size <= 0xffffffff or size % word:
        raise ValueError("invalid sk_buff size")
    layout = {"size": size}
    end = 0
    for name, width in (("len", 4), ("data_len", 4), ("tail", 4), ("end", 4),
                        ("head", word), ("data", word)):
        matches = [m for m in record["members"] if m.get("name") == name]
        if len(matches) != 1:
            raise ValueError(f"expected one sk_buff.{name} member")
        field = matches[0]
        offset = field["offset"]
        spelling = field["type"]
        cursor = name in ("tail", "end")
        if cursor and spelling == "sk_buff_data_t":
            alias = records.get(spelling, {})
            if alias.get("kind") != "typedef" or alias.get("size") != 4:
                raise ValueError("expected a four-byte sk_buff_data_t")
            spelling = alias["target"]
        pointer = name in ("head", "data") or (cursor and word == 4)
        if (field["kind"] != "field" or field["size"] != width or
                type(offset) is not int or field["bitOffset"] != 8 * offset or
                offset % width or offset < end or offset + width > size or
                pointer != spelling.rstrip().endswith("*")):
            raise ValueError(f"unsupported sk_buff.{name} layout")
        layout[name] = offset
        end = offset + width
    return layout


REFCOUNT_TYPES = ("refcount_t", "refcount_struct", "atomic_t")
SKB_ALLOCATOR_TYPES = ("skb_shared_info", *REFCOUNT_TYPES)
DEVICE_REF_TYPES = ("device", "kobject", "kref", *REFCOUNT_TYPES)


def check_guest_refcount(records, owner):
    check_queue_struct(records, "atomic_t", 4, [("counter", 0, 4, "int32_t")])
    check_queue_struct(records, "refcount_struct", 4, [("refs", 0, 4, "struct atomic_t")])
    alias = records["refcount_t"]
    if (alias["kind"] != "typedef" or alias["size"] != 4 or
            alias["target"] != "struct refcount_struct"):
        raise ValueError(f"unsupported {owner} refcount_t")


def socket_allocator_layout(types, arch="x86_64", *, netdev=False):
    """Validate the additional ownership fields for standalone __alloc_skb."""
    word = 4 if arch == "x86" else 8
    records = btf_records(types, ("sk_buff", *SKB_ALLOCATOR_TYPES))
    cursors = socket_buffer_layout(types, arch)
    check_guest_refcount(records, "sk_buff")
    shared = records["skb_shared_info"]
    size = shared["size"]
    if (shared["kind"] != "struct" or shared.get("defined") is not True or
            type(size) is not int or not 0 < size <= 0xffffffff or size % word):
        raise ValueError("invalid skb_shared_info layout")

    def fields(record):
        # Anonymous structs and unions already carry absolute bit offsets.
        for member in record["members"]:
            if member["name"]:
                yield member
            elif member["kind"] in ("struct", "union"):
                yield from fields(member)

    members = list(fields(records["sk_buff"]))
    require_field(members, "next", 0, word, "struct sk_buff *")
    require_field(members, "prev", word, word, "struct sk_buff *")
    result = {}
    if netdev:
        require_field(members, "dev", 2 * word, word, "struct net_device *")
        result["dev"] = 2 * word

    def offset(name, width, spelling, minimum, limit, *, bit=0, bits=None):
        matches = [m for m in members if m["name"] == name]
        if len(matches) != 1:
            raise ValueError(f"expected one socket buffer {name} member")
        field = matches[0]
        at = field["offset"]
        if (type(at) is not int or at % width or not minimum <= at <= limit - width or
                field["kind"] != ("bitfield" if bits else "field") or
                field["type"] != spelling or field["size"] != width or
                field["bitOffset"] != 8 * at + bit or field.get("bitWidth") != bits):
            raise ValueError(f"unsupported socket buffer {name} layout")
        return at

    end = (3 if netdev else 2) * word
    for name, spelling in (("sk", "struct sock *"), ("_skb_refdst", f"uint{word * 8}_t"),
                           ("destructor", "void (*)(struct sk_buff *)"), ("_nfct", f"uint{word * 8}_t")):
        if name != "_nfct" or any(m["name"] == name for m in members):
            result[name] = offset(name, word, spelling, end, cursors["len"])
            end = result[name] + word
    # IRQ releases put a 32-bit reason at the start of skb->cb. The array
    # itself has an independent size and alignment.
    if any(m["name"] == "cb" for m in members):
        cb = next(m["offset"] for m in members if m["name"] == "cb")
        if (type(cb) is not int or cb % 4 or cb < result["sk"] + word or
                cb + 48 > result["_skb_refdst"]):
            raise ValueError("unsupported socket buffer cb layout")
        require_field(members, "cb", cb, 48, "char [48]")
        result["cb"] = cb
    cloned = offset("cloned", 1, "uint8_t", cursors["data_len"] + 4, cursors["tail"], bits=1)
    offset("fclone", 1, "uint8_t", cloned, cloned + 1, bit=2, bits=2)
    offset("head_frag", 1, "uint8_t", cloned, cloned + 1, bit=5, bits=1)
    result["cloned"] = cloned
    end = cloned + 1
    if any(m["name"] == "active_extensions" for m in members):
        result["active_extensions"] = offset("active_extensions", 1, "uint8_t", end, cursors["tail"])
        end = result["active_extensions"] + 1
    result["transport_header"] = offset("transport_header", 2, "uint16_t", end, cursors["tail"])
    result["mac_header"] = offset("mac_header", 2, "uint16_t", result["transport_header"] + 2, cursors["tail"])
    result["truesize"] = offset("truesize", 4, "uint32_t", cursors["data"] + word, cursors["size"])
    result["users"] = offset("users", 4, "refcount_t", result["truesize"] + 4, cursors["size"])
    members = list(fields(shared))
    result["shared_size"] = size
    result["dataref"] = offset("dataref", 4, "struct atomic_t", word, size)
    return result


def prepare_socket_allocator(env, arch, reader):
    settings = env["skb_allocator"]
    if ("heap" not in env or "sk_buff_layout" not in env or not isinstance(settings, dict) or
            settings.keys() - {"alignment", "capacities", "layout", "netdev"}):
        raise ValueError("skb_allocator requires heap and sk_buff_layout (or --sk-buff)")
    alignment = guest_unsigned(settings.get("alignment"))
    if (alignment is None or not (4 if arch == "x86" else 8) <= alignment <= 4096 or
            alignment & (alignment - 1)):
        raise ValueError("invalid skb_allocator alignment")
    total = 0

    def check_capacities(options, padding=0):
        nonlocal total
        sizes = options.get("capacities")
        if not isinstance(sizes, list) or not 1 <= len(sizes) <= 4096 - total:
            raise ValueError("skb_allocator requires 1 to 4096 capacities in total")
        total += len(sizes)
        seen = set()
        keys = {"size", "capacity", "head_frag"} if padding else {"size", "capacity"}
        for item in sizes:
            if (not isinstance(item, dict) or item.keys() != keys or
                    (padding and type(item["head_frag"]) is not bool)):
                raise ValueError("invalid skb_allocator capacity entry")
            request, capacity = i386_word(item["size"]), i386_word(item["capacity"])
            if (request is None or capacity is None or request in seen or
                    capacity < request + padding or capacity % alignment):
                raise ValueError("invalid or duplicate skb_allocator capacity")
            seen.add(request)

    if "capacities" in settings or "netdev" not in settings:
        check_capacities(settings)
    if "netdev" in settings:
        netdev = settings["netdev"]
        if not isinstance(netdev, dict) or netdev.keys() != {"padding", "capacities"}:
            raise ValueError("skb_allocator.netdev requires padding and capacities")
        pad = guest_unsigned(netdev["padding"])
        if pad is None or not 32 <= pad <= 4096 or pad & (pad - 1):
            raise ValueError("invalid skb_allocator.netdev padding")
        check_capacities(netdev, pad)
    if reader is not None:
        layout = reader()
        supplied = settings.get("layout")
        if isinstance(supplied, dict) and "cb" not in supplied:
            # Keep explicit layouts prepared before deferred release support.
            layout = {k: v for k, v in layout.items() if k != "cb"}
        if "layout" in settings and supplied != layout:
            raise ValueError("kernel image conflicts with skb_allocator.layout")
        settings["layout"] = layout
    if not isinstance(settings.get("layout"), dict):
        raise ValueError("missing skb_allocator.layout (use --sk-buff)")
    if "netdev" in settings and guest_unsigned(settings["layout"].get("dev")) != (8 if arch == "x86" else 16):
        raise ValueError("skb_allocator.netdev requires the dev offset in layout")


def queue_types(skb, wait, completion):
    names = ["spinlock_t", "spinlock", "raw_spinlock", "arch_spinlock_t", "qspinlock"]
    if skb:
        names.extend(("sk_buff", "sk_buff_head"))
    if wait:
        names.extend(("wait_queue_head", "wait_queue_entry"))
    if completion:
        names.append("completion")
    if wait or completion:
        names.extend(("swait_queue_head", "list_head", "raw_spinlock_t"))
    return names


def btf_records(types, required):
    if not isinstance(types, list):
        raise ValueError("expected a list of BTF types")
    records = {}
    for record in types:
        name = record["name"]
        if name in records or record["origin"] != "btf":
            raise ValueError(f"expected a unique {name} from kernel BTF")
        records[name] = record
    for name in required:
        if name not in records:
            raise ValueError(f"missing {name} from kernel BTF")
    return records


def require_field(members, name, offset, width, spelling):
    found = [m for m in members if m["name"] == name]
    if len(found) != 1:
        raise ValueError(f"expected one {name} member")
    field = found[0]
    if (field["kind"] != "field" or field["type"] != spelling or
            field["size"] != width or field["offset"] != offset or
            field["bitOffset"] != 8 * offset):
        raise ValueError(f"unsupported {name} member layout in kernel BTF")


# The one-argument APIs take the owner from the driver object. Their
# two-argument replacements pass THIS_MODULE in a register. PnP has
# only the one-argument form.
DRIVER_OWNERS = {
    "virtio": ("register_virtio_driver", "driver"),
    "sdio": ("sdio_register_driver", "drv"),
    "acpi": ("acpi_bus_register_driver", None),
    "amba": ("amba_driver_register", "drv"),
    "pnp": ("pnp_register_driver", "driver"),
}


# These entry points receive the module owner in a register. For
# DRIVER_OWNERS, the import selects a register or an embedded pointer.
BUS_IMPORTS = {
    "platform": "__platform_driver_register",
    "dp_aux": "__dp_aux_dp_driver_register",
    "i2c": "i2c_register_driver",
    "pci": "__pci_register_driver",
    "usb": "usb_register_driver",
    "usb_device": "usb_register_device_driver",
    "spi": "__spi_register_driver",
    "hid": "__hid_register_driver",
    "serio": "__serio_register_driver",
    "auxiliary": "__auxiliary_driver_register",
    "vmbus": "__vmbus_driver_register",
    "hda": "__hda_codec_driver_register",
    "mipi_dsi": "mipi_dsi_driver_register_full",
    "wmi": "__wmi_driver_register",
    "soundwire": "__sdw_register_driver",
    "serdev": "__serdev_device_driver_register",
}


def i386_word(value):
    value = guest_unsigned(value)
    return value if value is not None and value <= 0xffffffff else None


def has_pv_cpuid(env):
    cpu = env.get("x86_cpuid")
    queries = cpu.get("queries") if isinstance(cpu, dict) else None
    return isinstance(queries, list) and any(isinstance(q, dict) and q.get("op") == "pv_cpuid"
                                             for q in queries)


def check_x86_cpuid(env, arch, layouts):
    cpu = env["x86_cpuid"]
    if arch not in ("x86", "x86_64") or not isinstance(cpu, dict) or cpu.keys() - {"queries", "pv_ops_offset"}:
        raise ValueError("x86_cpuid requires a query object on x86-64 or i386")
    rows = cpu.get("queries")
    if not isinstance(rows, list) or not 1 <= len(rows) <= 4096:
        raise ValueError("x86_cpuid requires 1 to 4096 queries")
    fields = {"leaf", "subleaf", "eax", "ebx", "ecx", "edx"}
    for query in rows:
        if (not isinstance(query, dict) or query.keys() != fields | {"op"} or
                query["op"] not in ("cpuid", "pv_cpuid") or
                any(i386_word(query[k]) is None for k in fields)):
            raise ValueError("invalid x86_cpuid query")
    if not has_pv_cpuid(env):
        if "pv_ops_offset" in cpu:
            raise ValueError("pv_ops_offset requires a pv_cpuid query")
        return
    if layouts is not None:
        offset = layouts.get("pv_ops_offset")
        if not offset or ("pv_ops_offset" in cpu and guest_unsigned(cpu["pv_ops_offset"]) != offset):
            raise ValueError("kernel BTF conflicts with pv_ops_offset")
        cpu["pv_ops_offset"] = offset
    offset = guest_unsigned(cpu.get("pv_ops_offset"))
    imports = env.get("import_data")
    pv = imports.get("pv_ops") if isinstance(imports, dict) else None
    kinds = env.get("import_kinds", {})
    if (arch != "x86_64" or not offset or offset % 8 or offset > 4088 or
            not isinstance(pv, dict) or pv.keys() - {"size", "bytes_hex", "writable"} or
            pv.get("writable", False) is not False or not isinstance(kinds, dict) or "pv_ops" in kinds):
        raise ValueError("pv_cpuid requires an aligned x86-64 slot in read-only pv_ops import_data")
    size = guest_unsigned(pv.get("size"))
    data = pv.get("bytes_hex", "")
    if (not size or size % 4096 or size > 65536 or not isinstance(data, str) or
            len(data) > 2 * size or len(data) % 2 or not re.fullmatch("[0-9a-fA-F]*", data) or
            any(bytes.fromhex(data[2 * offset:2 * offset + 16]))):
        raise ValueError("pv_cpuid requires an empty slot in valid pv_ops import_data")


def kernel_name(name, limit=512):
    return isinstance(name, str) and "\x00" not in name and 0 < len(name.encode()) <= limit


def check_kernel_pages(config, name, maximum):
    if not isinstance(config, dict) or config.keys() - {"size", "bytes_hex"}:
        raise ValueError(f"invalid {name}")
    size = guest_unsigned(config.get("size"))
    raw = config.get("bytes_hex", "")
    if (not size or size > maximum or size % 4096 or not isinstance(raw, str) or
            len(raw) > 2 * size or len(raw) % 2 or not re.fullmatch(r"[0-9a-fA-F]*", raw)):
        raise ValueError(f"invalid {name} pages")


SLEEP_STATES = (1, 2, 3, 0x102, 0x402, 0x2001, 0x2102)


def prepare_task_state(env, arch, types, key):
    event = env[key]
    word = 4 if arch == "x86" else 8
    if types is not None:
        record = btf_records(types, ["task_struct"])["task_struct"]
        fields = [m for m in record.get("members", []) if m["name"] in ("__state", "state")]
        if (record.get("kind") != "struct" or record.get("defined") is not True or
                type(record.get("size")) is not int or not 0 < record["size"] <= 65536 or
                len(fields) != 1):
            raise ValueError(f"{key} requires one task_struct state field")
        member = fields[0]
        width = 4 if member["name"] == "__state" else word
        spelling = "uint32_t" if member["name"] == "__state" else ("int32_t" if word == 4 else "int64_t")
        offset = member["offset"]
        require_field(fields, member["name"], offset, width, spelling)
        if type(offset) is not int or offset < 0 or offset + width > record["size"]:
            raise ValueError(f"{key} state field outside task_struct")
        for field, expected in (("state_offset", offset), ("state_size", width)):
            if guest_unsigned(event.get(field, expected)) != expected:
                raise ValueError(f"{key} {field} disagrees with BTF")
            event[field] = expected
    size = guest_unsigned(event.get("state_size", 4))
    offset = guest_unsigned(event.get("state_offset"))
    if size not in (4, word) or offset is None or offset % size or offset + size > 65536:
        raise ValueError(f"invalid {key} state layout, use --task-state with BTF")
    return check_task_span(env, arch, key, offset + size)


def check_task_span(env, arch, key, end):
    word = 4 if arch == "x86" else 8
    maximum = (1 << (8 * word)) - 1
    task = env[key].get("task")
    if task == "current_task":
        if arch != "aarch64" or "current_task" not in env:
            raise ValueError(f"{key} current_task requires an arm64 task block")
        check_kernel_pages(env["current_task"], "current_task", 65536)
        if (end > guest_unsigned(env["current_task"]["size"]) or
                env.get("mutex_owner", task) != task):
            raise ValueError(f"{key} disagrees with current_task or mutex_owner")
    else:
        task = guest_unsigned(task)
        if (not task or task % word or task > maximum - 4095 or
                task + end - 1 > maximum or "current_task" in env or
                guest_unsigned(env.get("mutex_owner", task)) != task):
            raise ValueError(f"invalid {key} task or mutex_owner")
    return maximum


def prepare_rcu_read(env, arch, types):
    reader = env["rcu_read"]
    if (not isinstance(reader, dict) or reader.keys() - {"task", "nesting_offset", "special_offset"} or
            "kernel_thread" in env):
        raise ValueError("rcu_read requires one task without kernel_thread")
    if types is not None:
        record = btf_records(types, ["task_struct"])["task_struct"]
        if (record.get("kind") != "struct" or record.get("defined") is not True or
                type(record.get("size")) is not int or not 0 < record["size"] <= 65536):
            raise ValueError("rcu_read requires a defined task_struct")
        members = record["members"]
        for key, name, spelling in (("nesting_offset", "rcu_read_lock_nesting", "int32_t"),
                                    ("special_offset", "rcu_read_unlock_special", "union rcu_special")):
            offsets = [m["offset"] for m in members if m["name"] == name]
            if (len(offsets) != 1 or type(offsets[0]) is not int or
                    not 0 <= offsets[0] <= record["size"] - 4):
                raise ValueError(f"rcu_read requires one task_struct.{name} within bounds")
            offset = offsets[0]
            require_field(members, name, offset, 4, spelling)
            if guest_unsigned(reader.get(key, offset)) != offset:
                raise ValueError(f"rcu_read {key} disagrees with BTF")
            reader[key] = offset

    offsets = [guest_unsigned(reader.get(k)) for k in ("nesting_offset", "special_offset")]
    if (any(v is None or v % 4 or v > 65532 for v in offsets) or offsets[0] == offsets[1]):
        raise ValueError("invalid rcu_read field offsets, use --task-state with BTF")
    check_task_span(env, arch, "rcu_read", max(offsets) + 4)
    state = env.get("schedule_task", env.get("wait_event"))
    if state is not None:
        start = guest_unsigned(state["state_offset"])
        end = start + guest_unsigned(state.get("state_size", 4))
        if ((state["task"] != reader["task"] and
             guest_unsigned(state["task"]) != guest_unsigned(reader["task"])) or
                any(v < end and v + 4 > start for v in offsets)):
            raise ValueError("rcu_read conflicts with the caller task or state field")


def prepare_schedule_task(env, arch, types, timeouts):
    task = env["schedule_task"]
    if (not isinstance(task, dict) or task.keys() - {"task", "state_offset", "state_size"} or
            not timeouts or "kernel_thread" in env or "wait_event" in env):
        raise ValueError("schedule_task requires a single caller of schedule_timeout without wait_event")
    for row in timeouts:
        if guest_unsigned(row.get("state")) not in (0, *SLEEP_STATES):
            raise ValueError("invalid schedule_timeout state")
    prepare_task_state(env, arch, types, "schedule_task")


def prepare_wait_event(env, arch, types, timeouts):
    if any(guest_unsigned(row.get("state")) not in SLEEP_STATES for row in timeouts):
        raise ValueError("schedule_timeout requires an active wait_event state")
    event = env["wait_event"]
    if (env.get("spinlock_layout") != "qspinlock" or "kernel_thread" in env or
            not isinstance(event, dict) or
            event.keys() - {"task", "state_offset", "state_size", "wake_function", "prepare"}):
        raise ValueError("wait_event requires a single caller and qspinlock")
    maximum = prepare_task_state(env, arch, types, "wait_event")
    if "wake_function" in event:
        fn = guest_unsigned(event["wake_function"])
        if not fn or fn > maximum - 4095 or (arch == "aarch64" and fn % 4):
            raise ValueError("invalid wait_event wake_function")
    plan = event.get("prepare")
    if not isinstance(plan, list) or not 1 <= len(plan) <= 256:
        raise ValueError("wait_event requires 1 to 256 prepare observations")
    signaled = None
    for row in plan:
        if (not isinstance(row, dict) or row.keys() - {"state", "interrupted", "resume"} or
                type(row.get("interrupted", False)) is not bool):
            raise ValueError("invalid wait_event observation")
        state = guest_unsigned(row.get("state"))
        interrupted = row.get("interrupted", False)
        if state not in SLEEP_STATES or (interrupted and not state & 0x101):
            raise ValueError("invalid wait_event state or interrupt")
        if signaled is not None and (not interrupted or state != signaled):
            raise ValueError("wait_event signal requires a matching interrupted prepare")
        if row.get("resume") == "timeout" and not timeouts:
            raise ValueError("wait_event timeout requires schedule_timeout observations")
        if "resume" in row and (interrupted or row["resume"] not in ("event", "signal", "timeout") or
                                (row["resume"] == "signal" and not state & 0x101)):
            raise ValueError("invalid wait_event resume")
        signaled = state if row.get("resume") == "signal" else None
    if signaled is not None:
        raise ValueError("missing interrupted prepare after wait_event signal")


def check_kernel_thread(env, arch, task_types):
    thread = env["kernel_thread"]
    if (not isinstance(thread, dict) or
            thread.keys() - {"function", "data", "node", "name", "errno", "stop_check",
                             "task", "wake_queue", "name_format", "bind_cpu", "nice"}):
        raise ValueError("invalid kernel_thread fields")
    node = thread.get("node")
    data = thread.get("data")
    name = thread.get("name")
    code = thread.get("errno")
    if (not kernel_name(thread.get("function")) or not kernel_name(name, 15) or "%" in name or
            type(node) is not int or not -1 <= node < 1 << 31 or
            not (type(data) is int and data == 0 or kernel_name(data)) or
            type(code) is not int or code not in (0, 4, 12)):
        raise ValueError("invalid kernel_thread creation")
    if "name_format" in thread:
        fmt = thread["name_format"]
        if (not kernel_name(fmt, 16) or fmt[-2:] not in ("%d", "%u") or
                fmt[:-2] + "0" != name):
            raise ValueError("invalid kernel_thread.name_format CPU suffix")
    if "bind_cpu" in thread and (type(thread["bind_cpu"]) is not int or thread["bind_cpu"] != 0):
        raise ValueError("kernel_thread.bind_cpu only supports CPU 0")
    if "nice" in thread and (type(thread["nice"]) is not int or not -20 <= thread["nice"] <= 19):
        raise ValueError("invalid kernel_thread.nice")
    if code:
        if thread.keys() & {"task", "stop_check", "wake_queue", "bind_cpu", "nice"}:
            raise ValueError("failed kernel_thread cannot specify task or schedule")
        return
    if "stop_check" in thread and not 1 <= (guest_unsigned(thread["stop_check"]) or 0) <= 1 << 20:
        raise ValueError("invalid kernel_thread.stop_check")
    if "wake_queue" in thread and (
            not kernel_name(thread["wake_queue"]) or
            env.get("spinlock_layout") != "qspinlock" or
            not ("waitqueue_abi" in env or "gki" in env)):
        raise ValueError("kernel_thread.wake_queue requires a wait queue ABI")
    if task_types is not None:
        task = thread.setdefault("task", {})
        if not isinstance(task, dict):
            raise ValueError("invalid kernel_thread.task")
        task.setdefault("size", env["current_task"]["size"])
        thread["task"] = arm64_task(task_types, task)
    if "task" in thread:
        check_kernel_pages(thread["task"], "kernel_thread.task", 65536)
    if arch == "aarch64":
        current = env.get("current_task", {})
        if (not isinstance(current, dict) or guest_unsigned(current.get("size")) !=
                guest_unsigned(thread.get("task", {}).get("size"))):
            raise ValueError("kernel_thread.task must match current_task size")


def check_simple_trigger(row, arch):
    if (row.keys() != {"led_trigger_simple", "name", "trigger"} or
            not kernel_name(row["led_trigger_simple"]) or not kernel_name(row["name"]) or
            not valid_handle(arch, guest_unsigned(row["trigger"]))):
        raise ValueError("led_trigger_simple requires a pointer slot, name and guest handle or zero")


def check_uart_driver(row, arch):
    error, major, minor, lines = (guest_unsigned(row.get(k)) for k in ("errno", "major", "minor", "nr"))
    if (row.keys() - {"uart_driver", "driver_name", "dev_name", "major", "minor", "nr",
                      "state", "tty_driver", "errno"} or
            not all(kernel_name(row.get(k)) for k in ("uart_driver", "driver_name", "dev_name")) or
            error not in (0, 12) or major is None or major >= 512 or not lines or
            minor is None or minor + lines > 1 << 20):
        raise ValueError("invalid uart_driver registration")
    if error:
        if row.keys() & {"state", "tty_driver"}:
            raise ValueError("failed uart_driver cannot supply handles")
        return
    handles = {guest_unsigned(row.get(k)) for k in ("state", "tty_driver")}
    if len(handles) != 2 or not all(v and valid_handle(arch, v) for v in handles):
        raise ValueError("uart_driver requires distinct guest handles")


def check_heap_class(row, arch, layouts):
    if (arch == "x86" or
            row.keys() - {"heap_class", "class_size", "class_release", "dev_release", "errno"} or
            not kernel_name(row.get("heap_class")) or not kernel_name(row.get("class_release")) or
            ("dev_release" in row and (not kernel_name(row["dev_release"]) or
                                       row["dev_release"] == row["class_release"])) or
            (guest_unsigned(row.get("errno")) is None or guest_unsigned(row["errno"]) > 4095)):
        raise ValueError("invalid heap_class registration")
    if layouts is not None:
        size = layouts.get("class_create", {}).get("class_size")
        if not size or guest_unsigned(row.setdefault("class_size", size)) != size:
            raise ValueError("kernel BTF conflicts with heap_class.class_size")
    if guest_unsigned(row.get("class_size")) not in (96, 120, 128, 152):
        raise ValueError("unsupported LP64 heap_class.class_size")


def check_genl_family(row, arch, layouts):
    def valid_name(name, limit=15):
        return kernel_name(name, limit)

    if (row.keys() - {"genl_family", "name", "version", "module_offset", "id", "groups",
                      "group_size", "mcgrp_offset", "errno", "dependency_id"} or
            not valid_name(row.get("genl_family"), 512)):
        raise ValueError("invalid genl_family registration")
    name = row.get("name")
    version = guest_unsigned(row.get("version"))
    if not valid_name(name) or name == "nlctrl" or version is None or version > 255:
        raise ValueError("invalid genl_family name or version")
    groups = row.get("groups", [])
    if "groups" in row:
        if (not isinstance(groups, list) or not 1 <= len(groups) <= 64 or
                not all(map(valid_name, groups)) or len(groups) != len(set(groups))):
            raise ValueError("invalid genl_family group names")
    elif "group_size" in row or "mcgrp_offset" in row:
        raise ValueError("genl_family group_size and mcgrp_offset require groups")
    if layouts is not None and arch != "x86":
        actual = layouts.get("genl_family", {})
        for key in (("module_offset", "group_size") if groups else ("module_offset",)):
            if key not in actual or (key in row and guest_unsigned(row[key]) != actual[key]):
                raise ValueError(f"kernel BTF conflicts with genl_family {key}")
            row[key] = actual[key]
    owner = guest_unsigned(row.get("module_offset"))
    stride = guest_unsigned(row.get("group_size"))
    strides = {68: (17,)} if arch == "x86" else {88: (16, 17), 96: (17, 18), 112: (17,)}
    if owner not in strides or (groups and stride not in strides[owner]):
        raise ValueError("invalid genl_family module_offset or group_size")
    error = guest_unsigned(row.get("errno"))
    if error != 0:
        if error not in (17, 22) or "id" in row or "mcgrp_offset" in row:
            raise ValueError("invalid genl_family early failure")
        return
    ident = guest_unsigned(row.get("id"))
    fixed = {"VFS_DQUOT": 17, "pmcraid": 18}
    if (ident is None or (name in fixed and ident != fixed[name]) or
            (name not in fixed and not 19 <= ident <= 1023)):
        raise ValueError("invalid genl_family id")
    if groups:
        start = guest_unsigned(row.get("mcgrp_offset"))
        if name in fixed or name == "NET_DM":
            if len(groups) != 1 or start != fixed.get(name, 1):
                raise ValueError("invalid fixed genl_family multicast range")
        elif (start is None or start < 2 or start + len(groups) > 0x80000000 or
              start <= 18 and start + len(groups) > 16):
            raise ValueError("invalid genl_family multicast range")


def check_port_io(rows):
    if not isinstance(rows, list) or not 1 <= len(rows) <= 4096:
        raise ValueError("port_io requires 1 to 4096 transactions")
    sizes = {"inb": 1, "outb": 1, "inw": 2, "outw": 2, "inl": 4, "outl": 4}
    for row in rows:
        if (not isinstance(row, dict) or row.keys() != {"op", "port", "value"} or
                not isinstance(row["op"], str) or row["op"] not in sizes):
            raise ValueError("invalid port_io transaction")
        size = sizes[row["op"]]
        port, value = map(guest_unsigned, (row["port"], row["value"]))
        if port is None or port + size > 65536 or value is None or value >= 1 << (8 * size):
            raise ValueError("invalid port_io range or value")


def valid_port_range(row):
    start, length = map(guest_unsigned, (row.get("start"), row.get("length")))
    return start is not None and bool(length) and start + length <= 65536


def valid_io_region(arch, row):
    name = row["io_region"]
    return (not row.keys() - {"io_region", "start", "length", "flags", "region", "address_bits"} and
            isinstance(name, str) and 0 < len(name.encode()) <= 512 and "\x00" not in name and
            valid_port_range(row) and guest_unsigned(row.get("flags")) in (0, 0x400000) and
            valid_handle(arch, guest_unsigned(row.get("region"))) and
            ("address_bits" not in row or guest_unsigned(row["address_bits"]) in (32, 64)))


def valid_platform_inputs(arch, row):
    if "platform_device" not in row or "platform_device_full" in row:
        return False
    if "added_prefix_hex" in row:
        prefix = row["added_prefix_hex"]
        if ("device" in row or "name_pointer" in row or not isinstance(prefix, str) or
                not 1 <= len(prefix) <= 8192 or not re.fullmatch("[0-9a-fA-F]+", prefix) or
                len(prefix) % (8 if arch == "x86" else 16) or
                any(guest_unsigned(row.get(k, 0)) != 0 for k in ("resource_errno", "data_errno", "add_errno"))):
            return False
    elif "name_pointer" in row:
        if row["name_pointer"] is not True or "device" in row:
            return False
    elif not guest_unsigned(row.get("device")):
        return False
    add = guest_unsigned(row.get("add_errno", 0))
    if add is None or add > 4095:
        return False
    if "data_hex" in row:
        data = row["data_hex"]
        status = guest_unsigned(row.get("data_errno", 0))
        if (not isinstance(data, str) or not 2 <= len(data) <= 8192 or len(data) % 2 or
                not re.fullmatch("[0-9a-fA-F]+", data) or status not in (0, 12) or (status and add)):
            return False
    elif "data_errno" in row:
        return False
    if "io_resources" in row:
        ranges = row["io_resources"]
        size = guest_unsigned(row.get("resource_size"))
        status = guest_unsigned(row.get("resource_errno", 0))
        if ("resources" in row or "resource_count" in row or
                not isinstance(ranges, list) or not 1 <= len(ranges) <= 64 or
                size not in ((32, 40) if arch == "x86" else (64, 96)) or
                status not in (0, 12) or (status and add)):
            return False
        for entry in ranges:
            if (not isinstance(entry, dict) or entry.keys() - {"start", "length", "name"} or
                    not valid_port_range(entry)):
                return False
            if "name" in entry:
                name = entry["name"]
                if not isinstance(name, str) or not 0 < len(name.encode()) <= 512 or "\x00" in name:
                    return False
    return True


def check_port_resources(arch, env, rows, queues):
    regions = [r for r in rows if isinstance(r, dict) and "io_region" in r]
    widths = {64} if arch != "x86" else set()
    if "io_mappings" in env:
        widths.add(guest_unsigned(env["io_mappings"].get("address_bits", 64)))
    if regions:
        imports = env.get("import_kinds")
        if not isinstance(imports, dict) or imports.get("ioport_resource") != "opaque":
            raise ValueError("io_region requires an opaque ioport_resource import")
        handles = set(queues)
        for row in rows:
            if isinstance(row, dict):
                for field in ("cache", "queue", "device", "transport", "directory",
                              "class_release", "class_private", "dev_kobj"):
                    if field in row:
                        handles.add(guest_unsigned(row[field]))
        for row in regions:
            if not valid_io_region(arch, row):
                raise ValueError("invalid io_region registration")
            handle = guest_unsigned(row["region"])
            if handle and handle in handles:
                raise ValueError("duplicate io_region handle")
            handles.add(handle)
            if "address_bits" in row:
                widths.add(guest_unsigned(row["address_bits"]))
        if len(widths) != 1:
            raise ValueError("io_region requires consistent address_bits")
    for row in rows:
        if not isinstance(row, dict) or not {"io_resources", "data_hex", "data_errno",
                                             "name_pointer", "added_prefix_hex"} & row.keys():
            continue
        if not valid_platform_inputs(arch, row):
            raise ValueError("invalid platform device I/O resources or data")
        if "io_resources" in row:
            widths.add(32 if guest_unsigned(row["resource_size"]) == 32 else 64)
    if len(widths) > 1:
        raise ValueError("inconsistent platform resource_size_t width")


PCI_WHOLE_BAR = ("pci_ioremap_bar", "pci_ioremap_wc_bar")


def pci_mapping_range(row, bits, arch):
    allowed = {"op", "device", "bar", "bar_start", "bar_size", "offset",
               "maxlen", "fail", "bytes_hex"}
    if row.keys() - allowed:
        raise ValueError("invalid PCI io_mappings fields")
    limit = (1 << bits) - 1
    word_max = (1 << (32 if arch == "x86" else 64)) - 1

    def number(key, high, low=0):
        n = guest_unsigned(row.get(key))
        if n is None or not low <= n <= high:
            raise ValueError(f"invalid PCI io_mappings {key}")
        return n

    number("device", word_max - 4095, 1)
    number("bar", 5)
    start = number("bar_start", limit)
    length = number("bar_size", limit)
    if start + length > limit + 1:
        raise ValueError("PCI io_mappings BAR exceeds guest resource width")
    if row["op"].endswith("_range"):
        offset = number("offset", word_max)
    elif "offset" in row:
        raise ValueError("PCI io_mappings offset requires a range")
    else:
        offset = 0
    whole = row["op"] in PCI_WHOLE_BAR
    if whole and ("maxlen" in row or length > word_max):
        raise ValueError("whole PCI io_mappings BAR needs a guest-sized length and no maxlen")
    maxlen = 0 if whole else number("maxlen", word_max)
    if (not whole and not start) or length <= offset:
        if row.get("fail") is not True:
            raise ValueError("unavailable PCI io_mappings range requires fail=true")
        return 0, 0
    return start + offset, min(length - offset, maxlen or length)


def check_io_mappings(arch, env):
    table = env["io_mappings"]
    if not isinstance(table, dict) or table.keys() - {"address_bits", "requests"}:
        raise ValueError("expected an io_mappings object")
    bits = guest_unsigned(table.get("address_bits", None if arch == "x86" else 64))
    if bits != 64 and not (arch == "x86" and bits == 32):
        raise ValueError("invalid or missing io_mappings.address_bits")
    page = guest_unsigned(env.get("kernel_page_size", None if arch == "aarch64" else 4096))
    if page != 4096 and not (arch == "aarch64" and page in (16384, 65536)):
        raise ValueError("io_mappings requires a compatible kernel_page_size")
    rows = table.get("requests")
    if not isinstance(rows, list) or not 1 <= len(rows) <= 64:
        raise ValueError("expected 1 to 64 io_mappings requests")
    operations = ("ioremap", "ioremap_cache", "ioremap_uc", "ioremap_wc", "ioremap_wt",
                  "ioremap_np", "ioremap_prot")
    if arch == "aarch64":
        operations += ("__ioremap_prot",)
    pci_ops = ("pci_iomap", "pci_iomap_range", "pci_iomap_wc", "pci_iomap_wc_range") + PCI_WHOLE_BAR
    reserved = 0
    for row in rows:
        if not isinstance(row, dict):
            raise ValueError("invalid io_mappings request")
        if row.get("op") in pci_ops:
            physical, size = pci_mapping_range(row, bits, arch)
        else:
            if (row.keys() - {"op", "physical", "size", "prot", "fail", "bytes_hex"} or
                    row.get("op") not in operations):
                raise ValueError("invalid io_mappings request")
            physical, size = map(guest_unsigned, (row.get("physical"), row.get("size")))
            if (physical is None or size is None or not 1 <= size <= 16 << 20 or
                    physical + size > 1 << bits):
                raise ValueError("invalid io_mappings range")
        if row["op"] in ("ioremap_prot", "__ioremap_prot"):
            prot = i386_word if arch == "x86" else guest_unsigned
            if prot(row.get("prot")) is None:
                raise ValueError("invalid io_mappings prot argument")
        elif "prot" in row:
            raise ValueError("unexpected io_mappings prot argument")
        if "fail" in row:
            if row["fail"] is not True or "bytes_hex" in row:
                raise ValueError("failed io_mappings require fail=true and no bytes_hex")
            continue
        length = (physical % page + size + page - 1) // page * page
        reserved += length
        data = row.get("bytes_hex")
        if (reserved > 16 << 20 or not isinstance(data, str) or len(data) != 2 * length or
                not re.fullmatch("[0-9a-fA-F]+", data)):
            raise ValueError("io_mappings.bytes_hex requires complete guest pages within 16 MiB")


def check_heap(heap, arch, page=None):
    flags = {"slab_buckets", "kvmalloc_align_arg", "kvmalloc_requires_gfp_kernel",
             "krealloc_zero_tail"}
    fields = flags | {"size", "fill", "vmalloc_size", "kmalloc_caches", "linked_imports"}
    if not isinstance(heap, dict) or heap.keys() - fields:
        raise ValueError("expected a heap configuration")
    size = guest_unsigned(heap.get("size"))
    fill = guest_unsigned(heap.get("fill"))
    if size is None or not 4096 <= size <= 64 << 20 or size & (size - 1):
        raise ValueError("heap.size must be a power of two from 4096 to 64 MiB")
    if "kvmalloc_requires_gfp_kernel" in heap and "vmalloc_size" not in heap:
        raise ValueError("heap.kvmalloc_requires_gfp_kernel requires heap.vmalloc_size")
    if "vmalloc_size" in heap:
        virtual = guest_unsigned(heap["vmalloc_size"])
        page = 4096 if arch != "aarch64" else guest_unsigned(page)
        if page not in (4096, 16384, 65536):
            raise ValueError("heap.vmalloc_size requires a compatible kernel_page_size")
        if not virtual or virtual % page or size + virtual > 64 << 20:
            raise ValueError("heap.vmalloc_size must use whole guest pages and fit the combined heap limit")
    if fill is None or fill > 255:
        raise ValueError("heap.fill must be a byte")
    for key in flags:
        if key in heap and type(heap[key]) is not bool:
            raise ValueError(f"heap.{key} requires a boolean")
    if "kmalloc_caches" in heap:
        width = 4 if arch == "x86" else 8
        slots = heap["kmalloc_caches"]
        if not isinstance(slots, list) or not 0 < len(slots) <= 4096 // width:
            raise ValueError("expected kmalloc_caches slots within one page")
        seen = set()
        for slot in slots:
            if not isinstance(slot, dict) or slot.keys() != {"offset", "size"}:
                raise ValueError("each kmalloc_caches slot requires offset and size")
            offset, size = guest_unsigned(slot["offset"]), guest_unsigned(slot["size"])
            if (offset is None or offset % width or offset >= 4096 or offset in seen or
                    size is None or not 0 < size <= 64 << 20):
                raise ValueError("invalid or duplicate kmalloc_caches slot")
            seen.add(offset)


def check_device_tree(arch, nodes):
    if not isinstance(nodes, list) or not 1 <= len(nodes) <= 256:
        raise ValueError("device_tree requires 1 to 256 nodes")
    limit = (1 << (32 if arch == "x86" else 64)) - 4095
    handles = set()
    count = size = 0
    kinds = {"device", "of_node", "fwnode"}
    for node in nodes:
        if (not isinstance(node, dict) or not node.keys() & kinds or
                node.keys() - kinds - {"properties"} or not isinstance(node.get("properties"), dict)):
            raise ValueError("device_tree requires typed handles and properties")
        for kind in node.keys() & kinds:
            handle = guest_unsigned(node[kind])
            if handle is None or not 0 < handle < limit or (kind, handle) in handles:
                raise ValueError(f"invalid or duplicate device_tree {kind} handle for {arch}")
            handles.add((kind, handle))
        for name, data in node["properties"].items():
            if (not isinstance(name, str) or name in (".", "..") or "/" in name or
                    not re.fullmatch(r"[!-~]{1,255}", name)):
                raise ValueError("invalid device_tree property name")
            count += 1
            if not isinstance(data, str) or len(data) % 2:
                raise ValueError("device_tree requires hex data")
            size += len(data) // 2
            if count > 4096 or size > 1 << 20 or not re.fullmatch(r"[a-fA-F0-9]*", data):
                raise ValueError("device_tree requires up to 4096 hex properties within 1 MiB")


REGULATOR_LAYOUTS = ("supply-consumer-ret", "supply-load-consumer-ret", "supply-consumer-load-ret")


def check_regulator_bulk(arch, spec, *, infer=False):
    """Verify ownership, error results and the reference depth for each live array."""
    maximum = (1 << (32 if arch == "x86" else 64)) - 4096
    if not isinstance(spec, dict) or spec.keys() - {"layout", "transactions"}:
        raise ValueError("regulator_bulk requires a layout and transactions")
    layout = spec.get("layout", REGULATOR_LAYOUTS[2] if infer else None)
    if layout not in REGULATOR_LAYOUTS:
        raise ValueError("unsupported regulator_bulk layout")
    rows = spec.get("transactions")
    if not isinstance(rows, list) or not 1 <= len(rows) <= 4096:
        raise ValueError("regulator_bulk requires 1 to 4096 transactions")

    def require(condition):
        if not condition:
            raise ValueError(f"invalid regulator_bulk.transactions[{i}] or group lifetime")

    def number(value, high=4095, low=0):
        value = guest_unsigned(value)
        require(value is not None and low <= value <= high)
        return value

    acquisitions, handles, live = set(), set(), {}
    total = 0
    for i, row in enumerate(rows):
        require(isinstance(row, dict))
        op, group = row.get("op"), row.get("group")
        require(kernel_name(group, 128))
        error = number(row.get("errno", 0))
        if op in ("regulator_bulk_get", "devm_regulator_bulk_get", "devm_regulator_bulk_get_exclusive"):
            acquisitions.add(op)
            require(group not in live and row.keys() <=
                    {"op", "group", "device", "supplies", "errno", "failed_index"})
            number(row.get("device"), maximum, 1)
            supplies = row.get("supplies")
            require(isinstance(supplies, list) and 1 <= len(supplies) <= 64)
            total += len(supplies)
            require(total <= 4096 and (error or "failed_index" not in row))
            stop = number(row.get("failed_index", 0), len(supplies) - 1) if error else len(supplies)
            members = set()
            for j, supply in enumerate(supplies):
                require(isinstance(supply, dict) and supply.keys() <= {"name", "consumer", "init_load_uA"}
                        and kernel_name(supply.get("name"), 256))
                if "init_load_uA" in supply:
                    require(layout != REGULATOR_LAYOUTS[0])
                    number(supply["init_load_uA"], 0x7fffffff)
                if j < stop:
                    handle = number(supply.get("consumer"), maximum, 1)
                    require(handle not in members and handle not in handles)
                    members.add(handle)
                else:
                    require("consumer" not in supply)
            if not error:
                live[group] = (members, op != "regulator_bulk_get", 0)
                handles.update(members)
            continue
        require(group in live)
        members, managed, depth = live[group]
        if op == "regulator_bulk_enable":
            require(row.keys() <= {"op", "group", "errors"})
            errors = row.get("errors", [0] * len(members))
            require(isinstance(errors, list) and len(errors) == len(members))
            if not sum(number(n) for n in errors):
                depth += 1
        elif op == "regulator_bulk_disable":
            require(depth and row.keys() <= {"op", "group", "errno"})
            if not error:
                depth -= 1
        elif op == "regulator_bulk_free":
            require(not managed and not depth and row.keys() == {"op", "group"})
            handles.difference_update(members)
            del live[group]
            continue
        else:
            raise ValueError("unsupported regulator_bulk operation")
        live[group] = (members, managed, depth)
    return sorted(acquisitions)


def check_firmware(arch, requests, *, spinlock=None, firmware_dir=None):
    """Validate the response order and replace explicitly selected files in the options copy."""
    files = FirmwareFiles(firmware_dir) if firmware_dir is not None else None
    used_files = False
    if not isinstance(requests, list) or not 1 <= len(requests) <= 256:
        raise ValueError("firmware requires 1 to 256 requests")
    maximum = (1 << (32 if arch == "x86" else 64)) - 1
    remaining = 16 << 20

    def require(condition):
        if not condition:
            raise ValueError(f"invalid firmware[{i}] request or data budget")

    def number(key, minimum, limit):
        value = guest_unsigned(row.get(key))
        require(value is not None and minimum <= value <= limit)
        return value

    for i, row in enumerate(requests):
        require(isinstance(row, dict) and kernel_name(row.get("name"), 4095))
        device = number("device", 0, maximum - 4095)
        op = row.get("op")
        require(op in ("request_firmware", "request_firmware_direct", "firmware_request_nowarn",
                       "firmware_request_platform", "request_firmware_into_buf",
                       "request_partial_firmware_into_buf", "request_firmware_nowait"))
        allowed = {"op", "name", "device"}
        if op == "request_firmware_nowait":
            require(device and type(row.get("uevent")) is bool and kernel_name(row.get("callback"), 512))
            number("gfp", 0, 0xffffffff)
            allowed.update(("uevent", "gfp", "callback"))
            if "context" in row:
                number("context", 0, maximum)
                allowed.add("context")
            if "errno" not in row:
                require(row.get("delivery") in ("before_return", "on_wait"))
                allowed.add("delivery")
                if row["delivery"] == "on_wait":
                    word = 4 if arch == "x86" else 8
                    require(spinlock == "qspinlock")
                    if "completion_symbol" in row:
                        require(kernel_name(row["completion_symbol"], 512))
                        allowed.add("completion_symbol")
                    else:
                        require(not number("completion", 1, maximum - 4 * word + 1) % word)
                        allowed.add("completion")
                if "missing" in row:
                    require(row["missing"] is True and row.keys() == allowed | {"missing"})
                    continue
        size = remaining
        offset = None
        if op in ("request_firmware_into_buf", "request_partial_firmware_into_buf"):
            allowed.add("size")
            size = number("size", 1, 16 << 20)
            if op == "request_partial_firmware_into_buf":
                allowed.add("offset")
                offset = number("offset", 0, maximum)
        if "from_file" in row:
            if files is None:
                raise ValueError("firmware from_file requires --firmware-dir")
            require(row.keys() == allowed | {"from_file"})
            data = files.read(row["name"], row.pop("from_file"), size, offset, remaining)
            row["bytes_hex"] = data.hex()
            used_files = True
        if "errno" in row:
            number("errno", 1, 4095)
            allowed.add("errno")
        else:
            data = row.get("bytes_hex")
            require(isinstance(data, str) and 0 < len(data) <= 2 * min(size, remaining)
                    and not len(data) % 2 and re.fullmatch("[0-9a-fA-F]+", data))
            remaining -= len(data) // 2
            allowed.add("bytes_hex")
        require(row.keys() == allowed)
    if files is not None and not used_files:
        raise ValueError("--firmware-dir requires a firmware request with from_file")


def check_regulators(arch, spec):
    """Match the native regulator consumer rules before preparing a module."""
    maximum = (1 << (32 if arch == "x86" else 64)) - 4096
    if not isinstance(spec, dict) or spec.keys() - {"initial", "transactions"}:
        raise ValueError("regulators requires transactions and optional initial consumers")
    initial, rows = spec.get("initial", []), spec.get("transactions")
    if not isinstance(initial, list) or len(initial) > 4096:
        raise ValueError("regulators.initial accepts up to 4096 consumers")
    if not isinstance(rows, list) or not 1 <= len(rows) <= 4096:
        raise ValueError("regulators requires 1 to 4096 transactions")

    def require(condition):
        if not condition:
            raise ValueError(f"invalid regulators.{section}[{i}] or consumer lifetime")

    def number(key, high=0x7fffffff, low=0):
        n = guest_unsigned(row.get(key))
        require(n is not None and low <= n <= high)
        return n

    def bind(managed, limit):
        handle = number("consumer", maximum, 1)
        require(handle not in live and (limit or "enabled" not in row))
        live[handle] = (managed, number("enabled", limit) if "enabled" in row else 0)

    def reading(high=0x7fffffff):
        if error:
            require("value" not in row)
        else:
            number("value", high)

    live = {}
    section = "initial"
    for i, row in enumerate(initial):
        require(isinstance(row, dict) and row.keys() <= {"consumer", "enabled"})
        bind(None, 4096)
    section = "transactions"
    for i, row in enumerate(rows):
        require(isinstance(row, dict) and isinstance(row.get("op"), str))
        managed = row["op"].startswith("devm_")
        op = row["op"].removeprefix("devm_")
        error = number("errno", 4095) if "errno" in row else 0
        acquire = op in ("regulator_get", "regulator_get_optional", "regulator_get_exclusive")
        if acquire or (managed and op in ("regulator_get_enable", "regulator_get_enable_optional",
                                         "regulator_get_enable_read_voltage")):
            number("device", maximum, 1 if managed else 0)
            require(kernel_name(row.get("supply"), 256))
            allowed = {"op", "device", "supply", "errno"}
            if acquire and not error:
                allowed.update(("consumer", "enabled"))
                bind(managed, 1 if op == "regulator_get_exclusive" else 0)
            elif op == "regulator_get_enable_read_voltage":
                allowed.add("value")
                reading()
            require(row.keys() <= allowed)
            continue

        handle = number("consumer", maximum, 1)
        require(handle in live)
        owner, depth = live[handle]
        if op == "regulator_put":
            require(row.keys() == {"op", "consumer"} and not depth and owner == managed)
            del live[handle]
            continue
        require(not managed)
        allowed = {"op", "consumer", "errno"}
        if op in ("regulator_enable", "regulator_disable"):
            require(depth or op == "regulator_enable")
            if not error:
                live[handle] = (owner, depth + (1 if op == "regulator_enable" else -1))
        elif op in ("regulator_get_voltage", "regulator_get_current_limit", "regulator_is_enabled"):
            allowed.add("value")
            reading(1 if op == "regulator_is_enabled" else 0x7fffffff)
        elif op == "regulator_set_load":
            allowed.add("load_uA")
            number("load_uA")
        elif op in ("regulator_set_voltage", "regulator_set_current_limit"):
            low, high = ("min_uV", "max_uV") if op == "regulator_set_voltage" else ("min_uA", "max_uA")
            allowed.update((low, high))
            require(number(low) <= number(high))
        else:
            raise ValueError("unsupported regulators operation")
        require(row.keys() <= allowed)


RATELIMIT_TYPES = ("ratelimit_state", "raw_spinlock_t", "raw_spinlock",
                   "arch_spinlock_t", "qspinlock", "atomic_t")


DEVICE_NAME_FIELDS = {"driver": "device_driver", "bus": "bus_type", "class": "class"}


def check_device_name_layout(layout, word):
    if not isinstance(layout, dict) or layout.keys() != DEVICE_NAME_FIELDS.keys():
        raise ValueError("device_name_layout requires driver, bus and class")
    if (any(type(field) is not int or not 0 <= field <= 0xffffffff or field % word
            for field in layout.values()) or len(set(layout.values())) != len(layout)):
        raise ValueError("expected distinct aligned device_name_layout offsets")


def check_ratelimit_layout(layout):
    if not isinstance(layout, dict) or set(layout) != {"lock_size", "counter", "flags_first"}:
        raise ValueError("expected ratelimit_layout with lock_size, counter and flags_first")
    size = guest_unsigned(layout["lock_size"])
    first = layout["flags_first"]
    if (not size or size > 256 or size % 4 or type(first) is not bool or
            layout["counter"] not in ("printed", "remaining") or
            (layout["counter"] == "remaining" and not first)):
        raise ValueError("unsupported ratelimit_layout")


def ratelimit_layout(records, word):
    """Validate the lock, counter and timestamp layout independently."""
    raw = records["raw_spinlock"]
    lock = raw["size"]
    if (type(lock) is not int or not 4 <= lock <= 256 or lock % 4 or
            raw["kind"] != "struct" or raw.get("defined") is not True):
        raise ValueError("unsupported ratelimit_state lock")
    check_lock_alias(records["raw_spinlock_t"], "raw_spinlock", lock)
    require_field(raw["members"], "raw_lock", 0, 4, "arch_spinlock_t")
    check_qspinlock(records)
    members = records["ratelimit_state"]["members"]
    left = any(m["name"] == "rs_n_left" for m in members)
    if left:
        check_queue_struct(records, "atomic_t", 4, [("counter", 0, 4, "int32_t")])
    if left == any(m["name"] == "printed" for m in members):
        raise ValueError("expected one ratelimit_state counter")
    # The flags field moved before begin and became 32-bit while older
    # counters were still in use. Debug lock metadata can shift both.
    first = any(m["name"] == "flags" and m["offset"] == lock + 16 for m in members)
    begin = (lock + (20 if first else 16) + word - 1) // word * word
    unsigned = f"uint{8 * word}_t"
    flags = (lock + 16, 4, "uint32_t") if first else (begin + word, word, unsigned)
    size = begin + word * (1 if first else 2)
    counter = "struct atomic_t" if left else "int32_t"
    check_queue_struct(records, "ratelimit_state", size, [
        ("lock", 0, lock, "raw_spinlock_t"), ("interval", lock, 4, "int32_t"),
        ("burst", lock + 4, 4, "int32_t"),
        ("rs_n_left" if left else "printed", lock + 8, 4, counter),
        ("missed", lock + 12, 4, counter), ("begin", begin, word, unsigned), ("flags", *flags)])
    result = dict(lock_size=lock, flags_first=first, counter="remaining" if left else "printed")
    check_ratelimit_layout(result)
    return result


RUNTIME_PM_TYPES = ("device", "dev_pm_info", "atomic_t", "rpm_status")
RUNTIME_PM_POLICY = ("pm_runtime_allow", "pm_runtime_forbid", "pm_runtime_set_autosuspend_delay",
                     "__pm_runtime_use_autosuspend")


USB_PM_GET = ("usb_autopm_get_interface", "usb_autopm_get_interface_async")
USB_PM_PUT = ("usb_autopm_put_interface", "usb_autopm_put_interface_async")
USB_PM_COUNT = ("usb_autopm_get_interface_no_resume", "usb_autopm_put_interface_no_suspend")
USB_PM_FIELDS = ("usb_interface_dev", "device_parent", "last_busy")


def usb_pm_offsets(layout, word, previous):
    interface, parent, busy = (guest_unsigned(layout.get(name)) for name in USB_PM_FIELDS)
    usage = guest_unsigned(layout.get("usage_count"))
    if (None in (interface, parent, busy, usage) or not 0 < interface <= 65532 or
            not 0 < parent <= usage - word or not previous < busy <= 65528 or
            any(v % word for v in (interface, parent, busy))):
        raise ValueError("invalid runtime_pm USB layout")
    return interface, busy + 4


def usb_pm_tag(record, name, tag):
    fields = [m for m in record["members"] if m["name"] == name]
    if len(fields) != 1:
        raise ValueError(f"expected one {name} in {record['name']}")
    member = fields[0]
    target = member.get("refers", tag)
    if (not isinstance(target, str) or not re.fullmatch(tag + r"(?:__btf_[1-9][0-9]*)?", target) or
            member.get("type") != f"struct {target}"):
        raise ValueError(f"unsupported USB {name} type in kernel BTF")
    return target


def read_usb_pm_types(types, reader):
    """Follow the actual embedded tags, including distinct device definitions on GKI."""
    records = btf_records(types, ["usb_interface"])
    owner = records["usb_interface"]
    for name, tag in (("dev", "device"), ("power", "dev_pm_info")):
        target = usb_pm_tag(owner, name, tag)
        if target not in records:
            types.extend(reader([target]))
            records = btf_records(types, [target])
        owner = records[target]


def runtime_pm_policy(env):
    pm = env.get("runtime_pm", {})
    return ("autosuspend_delay" in pm.get("layout", {}) or
            any(row["op"] in RUNTIME_PM_POLICY for row in pm.get("transactions", ())))


def check_runtime_pm(arch, spec, *, infer=False):
    if not isinstance(spec, dict) or spec.keys() - {"layout", "transactions"}:
        raise ValueError("invalid runtime_pm object")
    rows = spec.get("transactions")
    if not isinstance(rows, list) or not 1 <= len(rows) <= 4096:
        raise ValueError("runtime_pm requires 1 to 4096 transactions")
    last = 0
    word = 4 if arch == "x86" else 8
    interface = None
    if "layout" in spec or not infer:
        layout = spec.get("layout")
        fields = ("usage_count", "disable_depth", "runtime_status", "last_status", "runtime_error",
                  "autosuspend_delay")
        if not isinstance(layout, dict) or layout.keys() - set(fields + USB_PM_FIELDS):
            raise ValueError("expected runtime_pm.layout")
        for name in fields:
            if name in ("last_status", "autosuspend_delay") and name not in layout:
                continue
            pos = guest_unsigned(layout.get(name))
            if pos is None or pos % 4 or not last < pos <= 65532:
                raise ValueError(f"invalid runtime_pm.layout.{name}")
            last = pos
        if any(name in layout for name in USB_PM_FIELDS):
            interface, last = usb_pm_offsets(layout, word, last)
    address = (1 << (word * 8)) - 4096 - last - 3
    legacy = None
    names = set()

    def require(ok):
        if not ok:
            raise ValueError(f"invalid runtime_pm.transactions[{index}]")

    for index, row in enumerate(rows):
        require(isinstance(row, dict) and isinstance(row.get("op"), str))
        op = row["op"]
        names.add(op)
        allowed = {"op", "device", "usage"}
        dev = guest_unsigned(row.get("device"))
        usage = guest_unsigned(row.get("usage", 0))
        require(dev is not None and 0 < dev <= address and not dev % 4 and
                usage is not None and usage <= 0x7fffffff)
        if op in USB_PM_GET + USB_PM_PUT + USB_PM_COUNT:
            require(not dev % word and ((infer and "layout" not in spec) or
                                        (interface is not None and dev > interface)))
            if op not in USB_PM_GET:
                allowed.add("parent")
                parent = guest_unsigned(row.get("parent"))
                require(parent is not None and 0 < parent <= address and not parent % word)
                if interface is not None:
                    require(parent + last + 4 <= dev - interface or parent >= dev + last + 4)
        if op in RUNTIME_PM_POLICY:
            require((infer and "layout" not in spec) or "autosuspend_delay" in spec["layout"])
            if op in ("pm_runtime_set_autosuspend_delay", "__pm_runtime_use_autosuspend"):
                allowed.add("defer")
                require(type(row.get("defer", False)) is bool)
                if op == "pm_runtime_set_autosuspend_delay":
                    allowed.add("delay")
                    delay = row.get("delay")
                    require(type(delay) is int and -(1 << 31) <= delay < 1 << 31)
                else:
                    allowed.add("use")
                    require(type(row.get("use")) is bool)
        elif op == "pm_runtime_enable":
            pass
        elif op == "pm_runtime_get_if_in_use":
            require(legacy is not True)
            legacy = False
        elif op == "__pm_runtime_set_status":
            allowed.add("status")
            require(guest_unsigned(row.get("status")) in (0, 2))
        elif op == "__pm_runtime_disable":
            allowed.add("check_resume")
            require(type(row.get("check_resume")) is bool)
        elif op == "pm_runtime_get_if_active":
            allowed.add("ignore_usage_count")
            value = row.get("ignore_usage_count")
            two_args = type(value) is bool
            require((two_args or value == "implicit") and (legacy is None or legacy == two_args))
            legacy = two_args
        elif op in USB_PM_COUNT:
            pass
        elif op in ("__pm_runtime_resume", "__pm_runtime_suspend", "__pm_runtime_idle") + USB_PM_GET + USB_PM_PUT:
            allowed.add("errno")
            resume = op == "__pm_runtime_resume" or op in USB_PM_GET
            idle = op == "__pm_runtime_idle" or op in USB_PM_PUT
            if op in USB_PM_GET + USB_PM_PUT:
                flags = 5 if op.endswith("_async") else 4
            else:
                allowed.add("flags")
                flags = guest_unsigned(row.get("flags"))
            err = guest_unsigned(row.get("errno", 0))
            require(flags is not None and flags <= 15 and not (resume and flags & 8))
            if not resume and not flags & 1 and (idle or flags & 8):
                allowed.add("defer")
                require(type(row.get("defer", False)) is bool)
            require(err is not None and err <= 4095 and (err != 13 or idle) and
                    not (err and (flags & 1 or row.get("defer"))))
            if resume and err:
                allowed.add("latch_error")
                require(type(row.get("latch_error")) is bool)
        else:
            raise ValueError(f"unsupported runtime_pm operation {op}")
        require(not row.keys() - allowed)
    return sorted(names)


def check_reset_controls(arch, spec):
    address = (1 << (32 if arch == "x86" else 64)) - 4096
    if not isinstance(spec, dict) or spec.keys() - {"initial", "transactions", "get_abi"}:
        raise ValueError("invalid reset_controls object")
    abi = spec.get("get_abi")
    if "get_abi" in spec and abi not in ("flags", "booleans"):
        raise ValueError("invalid reset_controls.get_abi")
    initial, rows = spec.get("initial", []), spec.get("transactions")
    if not isinstance(initial, list) or len(initial) > 4096:
        raise ValueError("reset_controls.initial accepts up to 4096 handles")
    if not isinstance(rows, list) or not 1 <= len(rows) <= 4096:
        raise ValueError("reset_controls requires 1 to 4096 transactions")

    def require(condition):
        if not condition:
            raise ValueError(f"invalid reset_controls.{section}[{i}] operation or handle lifetime")

    def number(key, high=address, low=0):
        value = guest_unsigned(row.get(key))
        require(value is not None and low <= value <= high)
        return value

    # Shared and acquired are mutually exclusive. Only a plain get can be put.
    live = {}
    section = "initial"
    for i, row in enumerate(initial):
        require(isinstance(row, dict) and
                row.keys() <= {"reset", "flags", "deassert_count", "triggered_count"})
        reset, flags = number("reset", low=1), number("flags", 4)
        deassert = number("deassert_count", 4096) if "deassert_count" in row else 0
        triggered = number("triggered_count", 4096) if "triggered_count" in row else 0
        require(reset not in live and flags in (0, 1, 4) and not (deassert and triggered)
                and (flags == 1 or not (deassert or triggered)))
        live[reset] = flags == 1, flags == 4, False, deassert, triggered

    section = "transactions"
    for i, row in enumerate(rows):
        require(isinstance(row, dict) and isinstance(row.get("op"), str))
        op = row["op"]
        error = number("errno", 4095) if "errno" in row else 0
        if op in ("__reset_control_get", "__devm_reset_control_get"):
            require(abi and row.keys() <= {"op", "device", "connection", "index", "flags",
                                           "reset", "errno"})
            number("device", low=1)
            if "index" in row:
                number("index", 0x7fffffff)
            if "connection" in row:
                label = row["connection"]
                require(isinstance(label, str) and "\0" not in label and
                        len(label.encode("utf-8")) <= 256)
            managed = op == "__devm_reset_control_get"
            flags = number("flags", 15)
            shared, acquired = bool(flags & 1), bool(flags & 4)
            require(not (shared and acquired) and
                    (not flags & 8 or (abi == "flags" and managed and (shared or acquired))))
            if error:
                require("reset" not in row)
            else:
                reset = number("reset")
                require(reset not in live and (reset or flags & 2))
                if reset:
                    live[reset] = shared, acquired, not managed, int(shared and bool(flags & 8)), 0
            continue

        require(row.keys() <= {"op", "reset", "errno", "status"} and op.startswith("reset_control_"))
        op = op[len("reset_control_"):]
        reset = number("reset")
        require(reset in live or (not reset and not error))
        if op == "status" and not error:
            require(not number("status", 0x7fffffff) or reset)
            continue
        require("status" not in row)
        if op == "status":
            continue
        require(op in ("acquire", "release", "put", "assert", "deassert", "reset", "rearm"))
        if op in ("put", "release"):
            require("errno" not in row)
        if not reset:
            continue
        shared, owned, can_put, deassert, triggered = live[reset]
        if op == "put":
            require(can_put and not deassert and not triggered)
            del live[reset]
            continue
        if op == "release":
            require(not shared)
            owned = False
        elif op == "acquire":
            require(not shared and (not error or (not owned and error == 16)))
            owned = not error
        elif not shared:
            require((not owned and error == 1) or (owned and (op != "rearm" or not error)))
        elif op == "reset":
            require(not deassert and not (triggered and error))
            triggered += int(not error)
        elif op == "rearm":
            require(triggered and not deassert and not error)
            triggered -= 1
        elif op == "deassert":
            require(not triggered and not (deassert and error))
            deassert += 1
        else:
            require(not triggered and deassert and (not error or deassert == 1))
            deassert -= 1
        live[reset] = shared, owned, can_put, deassert, triggered


def check_clocks(arch, spec):
    maximum = (1 << (32 if arch == "x86" else 64)) - 1
    address = maximum - 4095
    if not isinstance(spec, dict) or spec.keys() - {"initial", "transactions"}:
        raise ValueError("clocks requires initial handles and/or transactions")
    initial, rows = spec.get("initial", []), spec.get("transactions")
    if not isinstance(initial, list) or len(initial) > 4096:
        raise ValueError("clocks.initial accepts up to 4096 handles")
    if not isinstance(rows, list) or not 1 <= len(rows) <= 4096:
        raise ValueError("clocks requires 1 to 4096 transactions")

    def require(condition):
        if not condition:
            raise ValueError(f"invalid clocks.{section}[{i}] operation or handle lifetime")

    def number(key, high=address, low=0):
        n = guest_unsigned(row.get(key))
        require(n is not None and low <= n <= high)
        return n

    # Owner is None for borrowed handles, zero for clk_get and the device
    # for devm calls. Automatic references are released by devm_clk_put.
    live = {}
    section = "initial"
    for i, row in enumerate(initial):
        require(isinstance(row, dict) and row.keys() <= {"clock", "core", "prepared", "enabled"})
        clock = number("clock", low=1)
        if "core" in row:
            number("core", low=1)
        prepared = number("prepared", 4096) if "prepared" in row else 0
        enabled = number("enabled", 4096) if "enabled" in row else 0
        require(clock not in live and (not enabled or prepared))
        live[clock] = None, prepared, enabled, 0, 0

    section = "transactions"
    for i, row in enumerate(rows):
        require(isinstance(row, dict) and isinstance(row.get("op"), str))
        op = row["op"]
        error = number("errno", 4095) if "errno" in row else 0
        if op in ("clk_get", "clk_get_optional", "devm_clk_get", "devm_clk_get_optional",
                  "devm_clk_get_enabled", "devm_clk_get_optional_enabled", "devm_clk_get_prepared",
                  "devm_clk_get_optional_prepared", "devm_clk_get_optional_enabled_with_rate"):
            require(row.keys() <= {"op", "device", "connection", "rate", "clock", "core", "errno"})
            managed = op.startswith("devm_")
            device = number("device", low=int(managed))
            if "connection" in row:
                label = row["connection"]
                require(isinstance(label, str) and "\0" not in label and
                        len(label.encode("utf-8")) <= 256)
            require(("rate" in row) == op.endswith("_with_rate"))
            if "rate" in row:
                number("rate", maximum)
            if error:
                require("clock" not in row and "core" not in row and
                        not (op.endswith("_optional") and error == 2))
                continue
            clock = number("clock")
            if not clock:
                require("_optional" in op and "core" not in row)
                continue
            if "core" in row:
                number("core", low=1)
            require(clock not in live)
            enabled = int("_enabled" in op)
            prepared = int(enabled or op.endswith("_prepared"))
            live[clock] = device if managed else 0, prepared, enabled, prepared, enabled
            continue

        clock = number("clock")
        require(clock in live if clock else not error)
        owner, prepared, enabled, auto_p, auto_e = live.get(clock, (None, 0, 0, 0, 0))
        if op in ("clk_put", "devm_clk_put"):
            managed = op == "devm_clk_put"
            require(row.keys() == ({"op", "device", "clock"} if managed else {"op", "clock"}))
            device = number("device", low=1) if managed else 0
            if clock:
                require(owner == device and (prepared, enabled) == (auto_p, auto_e))
                del live[clock]
        elif op == "clk_is_match":
            require(row.keys() == {"op", "clock", "other"})
            other = number("other")
            require(not other or other in live)
        elif op == "clk_get_rate":
            require(row.keys() == {"op", "clock", "rate"})
            require(number("rate", maximum) == 0 or clock)
        elif op in ("clk_set_rate", "clk_round_rate"):
            require(row.keys() <= {"op", "clock", "rate", "errno", "result"})
            number("rate", maximum)
            require(("result" in row) == (op == "clk_round_rate" and not error))
            if "result" in row:
                require(number("result", maximum // 2) == 0 or clock)
        else:
            require(op in ("clk_prepare", "clk_enable", "clk_disable", "clk_unprepare"))
            require(row.keys() <= {"op", "clock", "errno"})
            require("errno" not in row or op in ("clk_prepare", "clk_enable"))
            if not clock or error:
                continue
            if op == "clk_prepare":
                prepared += 1
            elif op == "clk_enable":
                require(prepared)
                enabled += 1
            elif op == "clk_disable":
                require(enabled > auto_e)
                enabled -= 1
            else:
                require(prepared > auto_p and (prepared > 1 or not enabled))
                prepared -= 1
            live[clock] = owner, prepared, enabled, auto_p, auto_e


def dma_mask_span(layout, i386):
    required = {"dma_mask", "coherent_dma_mask", "address_bits"}
    optional = {"dma_skip_sync_bit", "dma_coherent_bit", "dma_ops"}
    if (not isinstance(layout, dict) or not required <= layout.keys() or
            layout.keys() - required - optional):
        raise ValueError("dma_masks requires a device layout and dma_addr_t width")
    word = 4 if i386 else 8
    pointer, coherent, bits = (guest_unsigned(layout[k]) for k in ("dma_mask", "coherent_dma_mask", "address_bits"))
    if (bits != 64 and (not i386 or bits != 32) or
            pointer is None or pointer > 65536 - word or pointer % word or
            coherent is None or coherent > 65528 or coherent % word or
            pointer < coherent + 8 and coherent < pointer + word):
        raise ValueError("invalid or overlapping dma_masks fields")
    spans = [(pointer, pointer + word), (coherent, coherent + 8)]
    if layout.keys() & optional:
        if "dma_skip_sync_bit" not in layout:
            raise ValueError("incomplete dma_masks sync layout")
        if "dma_ops" in layout:
            ops = guest_unsigned(layout["dma_ops"])
            if (ops is None or ops > 65536 - word or ops % word or
                    any(ops < end and start < ops + word for start, end in spans)):
                raise ValueError("invalid dma_masks ops field")
            spans.append((ops, ops + word))
        flags = set()
        for key in ("dma_skip_sync_bit", "dma_coherent_bit"):
            if key not in layout:
                continue
            bit = guest_unsigned(layout[key])
            if (bit is None or bit >= 65536 * 8 or bit in flags or
                    any(start <= bit // 8 < end for start, end in spans)):
                raise ValueError("invalid dma_masks sync fields")
            flags.add(bit)
        spans.extend((bit // 8, bit // 8 + 1) for bit in flags)
    return max(end for _, end in spans) - 1


def check_device_addresses(devices, word, last, key):
    if not isinstance(devices, list) or not 1 <= len(devices) <= 4096:
        raise ValueError(f"{key} requires 1 to 4096 devices")
    pointers = [guest_unsigned(v) for v in devices]
    if (any(v is None or not 0 < v <= (1 << (8 * word)) - 4096 - last or
            v % word for v in pointers) or len(set(pointers)) != len(devices)):
        raise ValueError(f"invalid or duplicate {key} pointer")


def carrier_span(layout, word):
    if not isinstance(layout, dict) or layout.keys() != {"state", "reg_state"}:
        raise ValueError("expected a netif_carrier layout")
    state, reg = guest_unsigned(layout["state"]), guest_unsigned(layout["reg_state"])
    if (state is None or state > 65536 - word or state % word or reg is None or
            reg >= 65536 or state <= reg < state + word):
        raise ValueError("invalid netif_carrier layout")
    return max(reg, state + word - 1)


def check_carrier(arch, policy, *, infer=False):
    if not isinstance(policy, dict) or policy.keys() - {"layout", "devices"}:
        raise ValueError("expected a netif_carrier object")
    word = 4 if arch == "x86" else 8
    last = 0 if infer and "layout" not in policy else carrier_span(policy.get("layout"), word)
    check_device_addresses(policy.get("devices"), word, last, "netif_carrier")


def check_device_refs(arch, policy, *, infer=False):
    if not isinstance(policy, dict) or policy.keys() - {"refcount", "devices"}:
        raise ValueError("expected a device_refs object")
    offset = guest_unsigned(policy.get("refcount", 0 if infer else None))
    if offset is None or offset > 65532 or offset % 4:
        raise ValueError("invalid device_refs refcount offset")
    check_device_addresses(policy.get("devices"), 4 if arch == "x86" else 8, offset + 3, "device_refs")


def check_dma_buffers(arch, policy, page, *, infer=False):
    if not isinstance(policy, dict) or policy.keys() - {"address_bits", "allocations"}:
        raise ValueError("expected a dma_buffers object")
    word = 4 if arch == "x86" else 8
    bits = guest_unsigned(policy.get("address_bits", 64 if infer else None))
    if bits != 64 and (bits != 32 or word != 4):
        raise ValueError("invalid dma_buffers address_bits")
    if page not in ((4096, 16384, 65536) if arch == "aarch64" else (4096,)):
        raise ValueError("dma_buffers requires a valid kernel_page_size")
    rows = policy.get("allocations")
    if not isinstance(rows, list) or not 1 <= len(rows) <= 4096:
        raise ValueError("dma_buffers requires 1 to 4096 allocations")
    for i, row in enumerate(rows):
        if not isinstance(row, dict) or row.keys() != {"device", "size", "gfp", "handle"}:
            raise ValueError(f"invalid dma_buffers allocation {i}")
        device, size, gfp = (guest_unsigned(row[k]) for k in ("device", "size", "gfp"))
        if (device is None or not 0 < device <= (1 << (word * 8)) - 4096 or device % word or
                size is None or not 0 < size <= 64 << 20 or gfp is None or gfp > 0xffffffff):
            raise ValueError(f"invalid dma_buffers allocation {i}")
        if row["handle"] is not None:
            handle = guest_unsigned(row["handle"])
            block = max(page, 1 << (size - 1).bit_length())
            if handle is None or handle >= 1 << bits or handle % block:
                raise ValueError(f"invalid dma_buffers handle {i}")
    return bits


def check_dma_masks(arch, policy, *, infer=False):
    if not isinstance(policy, dict) or set(policy) - {"layout", "transactions"}:
        raise ValueError("expected a dma_masks object")
    word = 4 if arch == "x86" else 8
    end = 0 if infer and "layout" not in policy else dma_mask_span(policy.get("layout"), word == 4)
    maximum = (1 << (8 * word)) - 4096 - end
    rows = policy.get("transactions")
    if not isinstance(rows, list) or not 1 <= len(rows) <= 4096:
        raise ValueError("dma_masks requires 1 to 4096 transactions")
    ops = set()
    for i, row in enumerate(rows):
        if not isinstance(row, dict) or row.keys() != {"op", "device", "mask", "supported"}:
            raise ValueError(f"invalid dma_masks transaction {i}")
        device = guest_unsigned(row["device"])
        if (row["op"] not in ("dma_set_mask", "dma_set_coherent_mask") or
                device is None or not 0 < device <= maximum or device % word or
                guest_unsigned(row["mask"]) is None or type(row["supported"]) is not bool):
            raise ValueError(f"invalid dma_masks transaction {i}")
        ops.add(row["op"])
    return ops


def check_pci_regions(arch, rows):
    if not isinstance(rows, list) or not 1 <= len(rows) <= 64:
        raise ValueError("pci_regions requires 1 to 64 devices")
    maximum = (1 << (32 if arch == "x86" else 64)) - 4096
    devices = set()
    for row in rows:
        if (not isinstance(row, dict) or row.keys() - {"device", "memory", "io", "busy"} or
                not row.keys() & {"memory", "io"}):
            raise ValueError("pci_regions requires a device and explicit BAR masks")
        device = guest_unsigned(row.get("device"))
        if device is None or not 0 < device <= maximum or device in devices:
            raise ValueError("invalid or duplicate pci_regions device")
        devices.add(device)
        masks = [guest_unsigned(row.get(key, 0)) for key in ("memory", "io", "busy")]
        if any(m is None or m > 63 for m in masks):
            raise ValueError("pci_regions requires six-bit BAR masks")
        memory, io, busy = masks
        if memory & io or busy & ~(memory | io):
            raise ValueError("inconsistent pci_regions masks")


def pci_device_span(layout):
    if not isinstance(layout, dict) or layout.keys() != {"enable_cnt", "is_busmaster_bit"}:
        raise ValueError("pci_device requires a pci_dev layout")
    count = guest_unsigned(layout["enable_cnt"])
    bit = guest_unsigned(layout["is_busmaster_bit"])
    if (count is None or count > 65532 or count % 4 or bit is None or
            bit >= 65536 * 8 or bit // 32 == count // 4):
        raise ValueError("invalid or overlapping pci_device fields")
    return max(count + 3, bit // 8)


def check_pci_device(arch, policy, *, infer=False):
    if not isinstance(policy, dict) or set(policy) - {"layout", "transactions"}:
        raise ValueError("expected a pci_device object")
    end = 0 if infer and "layout" not in policy else pci_device_span(policy.get("layout"))
    maximum = (1 << (32 if arch == "x86" else 64)) - 4096 - end
    rows = policy.get("transactions")
    if not isinstance(rows, list) or not 1 <= len(rows) <= 4096:
        raise ValueError("pci_device requires 1 to 4096 transactions")
    enables = ("pci_enable_device", "pci_enable_device_mem")
    ops = set()
    for i, row in enumerate(rows):
        if not isinstance(row, dict) or set(row) - {"op", "device", "count", "errno"}:
            raise ValueError(f"invalid pci_device transaction {i}")
        op = row.get("op")
        device = guest_unsigned(row.get("device"))
        count = guest_unsigned(row.get("count", 0))
        error = guest_unsigned(row.get("errno", 0))
        if (op not in enables + ("pci_disable_device", "pci_set_master", "pci_clear_master") or
                device is None or not 0 < device <= maximum or device % 4 or
                count is None or count > 0x7fffffff or
                ("errno" in row and (op not in enables or count or error is None or not 1 <= error <= 4095))):
            raise ValueError(f"invalid pci_device transaction {i}")
        ops.add(op)
    return sorted(ops)


def check_pci_config(arch, rows):
    if not isinstance(rows, list) or not 1 <= len(rows) <= 4096:
        raise ValueError("pci_config requires 1 to 4096 transactions")
    maximum = (1 << (32 if arch == "x86" else 64)) - 4096
    for i, row in enumerate(rows):
        def require(ok):
            if not ok:
                raise ValueError(f"invalid pci_config[{i}] transaction")

        def number(key, high, low=0):
            value = guest_unsigned(row.get(key))
            require(value is not None and low <= value <= high)
            return value

        require(isinstance(row, dict) and isinstance(row.get("op"), str))
        lookups = {"pci_find_capability", "pci_bus_find_capability",
                   "pci_find_next_capability", "pci_find_ext_capability",
                   "pci_find_next_ext_capability"}
        if row["op"] in lookups:
            bus = row["op"] == "pci_bus_find_capability"
            extended = row["op"].endswith("_ext_capability")
            next_cap = row["op"].startswith("pci_find_next_")
            target = {"bus", "devfn"} if bus else {"device"}
            keys = target | {"op", "cap", "value"}
            require(row.keys() == (keys | {"start"} if next_cap else keys))
            number("bus" if bus else "device", maximum, 1)
            if bus:
                number("devfn", 255)
            number("cap", 65535 if extended else 255)
            low, high = (256, 4095) if extended else (64, 255)
            start = number("start", high) if next_cap else 0
            if next_cap:
                require((extended and start == 0) or (start >= low and start % 4 == 0))
            value = number("value", high)
            require(not value or (value >= low and value % 4 == 0 and value != start))
            continue
        match = re.fullmatch(r"pci_(bus_)?(read|write)_config_(byte|word|dword)", row["op"])
        require(match)
        bus, direction, suffix = match.groups()
        width = {"byte": 1, "word": 2, "dword": 4}[suffix]
        target = {"bus", "devfn"} if bus else {"device"}
        require(row.keys() <= target | {"op", "offset", "status", "value"})
        number("bus" if bus else "device", maximum, 1)
        if bus:
            number("devfn", 255)
        offset = number("offset", 4095)
        status = number("status", 255)
        require(status in (0, 0x81, 0x83, 0x86, 0x87, 0x88, 0x89))
        if offset % width:
            require(status == 0x87)
            if direction == "read":
                require("value" not in row)
                continue
        if direction == "write" or not status or "value" in row:
            number("value", (1 << (8 * width)) - 1)


def check_gpio(arch, rows):
    if not isinstance(rows, list) or not 1 <= len(rows) <= 4096:
        raise ValueError("gpio requires 1 to 4096 transactions")
    maximum = (1 << (32 if arch == "x86" else 64)) - 4096
    owners = {}
    for i, row in enumerate(rows):
        def require(ok):
            if not ok:
                raise ValueError(f"invalid gpio[{i}] transaction or descriptor lifetime")

        def number(key, high=maximum, low=1):
            n = guest_unsigned(row.get(key))
            require(n is not None and low <= n <= high)
            return n

        require(isinstance(row, dict) and isinstance(row.get("op"), str))
        if row["op"] == "gpiochip_get_data":
            require(row.keys() == {"op", "chip", "data"})
            number("chip")
            number("data", low=0)
            continue
        managed = row["op"].startswith("devm_")
        op = row["op"].removeprefix("devm_")
        error = number("errno", 4095, 0) if "errno" in row else 0
        if op in ("gpiod_get", "gpiod_get_optional", "gpiod_get_index",
                  "gpiod_get_index_optional"):
            require(row.keys() <= {"op", "device", "connection", "index", "flags",
                                   "descriptor", "errno"})
            device = number("device")
            if "connection" in row:
                label = row["connection"]
                require(isinstance(label, str) and "\0" not in label and
                        1 <= len(label.encode("utf-8")) <= 256)
            require(("_index" in op) == ("index" in row))
            if "index" in row:
                number("index", 0xffffffff, 0)
            require(number("flags", 15, 0) in (0, 1, 3, 7, 11, 15))
            if error:
                require("descriptor" not in row)
            else:
                desc = number("descriptor")
                require(desc not in owners)
                owners[desc] = device if managed else None
            continue
        desc = number("descriptor", low=0)
        if not desc and not managed and op == "gpiod_put":
            require(row.keys() == {"op", "descriptor"})
            continue
        require(desc in owners)
        if op == "gpiod_put":
            require(row.keys() == ({"op", "device", "descriptor"} if managed else
                                   {"op", "descriptor"}))
            require(owners.pop(desc) == (number("device") if managed else None))
            continue
        read = op in ("gpiod_get_value", "gpiod_get_value_cansleep", "gpiod_to_irq")
        direction = op in ("gpiod_direction_input", "gpiod_direction_output")
        require(not managed and row.keys() <= {"op", "descriptor", "errno", "value"})
        require(read or direction or op in ("gpiod_set_value", "gpiod_set_value_cansleep"))
        require(not direction or "errno" in row)
        if op == "gpiod_direction_input" or (read and error):
            require("value" not in row)
        elif op == "gpiod_to_irq":
            number("value", 0x7fffffff)
        else:
            number("value", 1, 0)


def check_transfer_handles(arch, env):
    # These are opaque, possibly unaligned pointers, not allocated driver resources.
    limit = (1 << (32 if arch == "x86" else 64)) - 4095
    for name, default_key in (("regmap", "map"), ("smbus", "client"),
                              ("i2c", "adapter"), ("usb_control", "device")):
        if name not in env:
            continue
        rows = env[name]
        if not isinstance(rows, list) or not 1 <= len(rows) <= 4096:
            raise ValueError(f"{name} requires 1 to 4096 transactions")
        for index, row in enumerate(rows):
            wrapper = name == "i2c" and isinstance(row, dict) and row.get("op") == "buffer_flags"
            key = "client" if wrapper else default_key
            handle = guest_unsigned(row.get(key)) if isinstance(row, dict) else None
            if handle is None or not 0 < handle < limit:
                raise ValueError(f"{name}[{index}].{key} requires a nonzero {arch} pointer outside the error range")


def valid_handle(arch, value):
    # The cache handle page and the kernel's ERR_PTR range are reserved.
    limit = 1 << (32 if arch == "x86" else 64)
    return (value is not None and not value % 8 and value < limit - 4095 and
            not 0x30002000 <= value < 0x30003000)


NET_FILE = "proc_create_net_single"
DIRECTORY_IMPORTS = ("proc_mkdir", "proc_net_mkdir", NET_FILE, "kobject_create_and_add")


def valid_directory(arch, record, key):
    if key == NET_FILE:
        if (arch == "x86" or record.keys() != {key, "parent", "file", "mode", "show", "data"} or
                not kernel_name(record["show"]) or guest_unsigned(record["data"]) is None or
                (mode := guest_unsigned(record["mode"])) is None or mode > 0o777 or
                not guest_unsigned(record["parent"])):
            return False
    elif record.keys() != {key, "parent", "directory"}:
        return False
    name = record[key]
    parent, handle = map(guest_unsigned, (record["parent"], record["file" if key == NET_FILE else "directory"]))
    return (isinstance(name, str) and 0 < len(name.encode()) <= 255 and
            name not in (".", "..") and "/" not in name and "\x00" not in name and
            not (key == "proc_mkdir" and not parent and re.fullmatch("[0-9]+", name)) and
            (key != "proc_net_mkdir" or (arch != "x86" and parent)) and
            valid_handle(arch, parent) and valid_handle(arch, handle) and
            (not handle or handle != parent))


def valid_irq_action(arch, record):
    keys = {"irq_action", "irq", "handler", "thread_fn", "flags", "dev_id",
            "dev_id_symbol", "device", "errno", "dependency_id"}
    if (record.keys() - keys or not kernel_name(record.get("irq_action")) or
            not record.keys() & {"handler", "thread_fn"} or
            ("dev_id_symbol" in record) == ("dev_id" in record)):
        return False
    if any(not kernel_name(record[key]) for key in ("handler", "thread_fn", "dev_id_symbol")
           if key in record):
        return False
    irq, flags, error = (guest_unsigned(record.get(key)) for key in ("irq", "flags", "errno"))
    # trigger, shared, no balancing, oneshot, no suspend, no thread,
    # conditional suspend and no auto-enable
    supported = 0xf | 0x80 | 0x800 | 0x2000 | 0x4000 | 0x10000 | 0x40000 | 0x80000
    if (irq is None or irq >= 1 << 31 or flags is None or flags & ~supported or
            error is None or error > 4095 or ("thread_fn" in record and flags & 0x10000)):
        return False
    limit = (1 << (32 if arch == "x86" else 64)) - 4095
    for key in ("device", "dev_id"):
        if key in record:
            value = guest_unsigned(record[key])
            if value is None or value >= limit or (not value and (key == "device" or flags & 0x80)):
                return False
    return not ((flags & 0x80 and flags & 0x80000) or
                (flags & 0x40000 and (not flags & 0x80 or flags & 0x4000)))


def valid_irq_resource(arch, record):
    node = guest_unsigned(record.get("node"))
    if not valid_handle(arch, node):
        return False
    if "irq_fwnode" in record:
        return record.keys() == {"irq_fwnode", "node"} and kernel_name(record["irq_fwnode"])
    symbols = {"acpi_irq_domain", "alloc", "free", "activate"}
    return (bool(node) and record.keys() == symbols | {"node", "domain", "host_size", "size"} and
            all(kernel_name(record[key]) for key in symbols) and
            all(i386_word(record[key]) for key in ("size", "host_size")) and
            valid_handle(arch, guest_unsigned(record["domain"])))


def valid_trace_instance(arch, row):
    if (row.keys() - {"trace_array", "instance", "systems", "events"} or
            not kernel_name(row.get("trace_array")) or
            row.get("systems") is not None and not kernel_name(row["systems"])):
        return False
    handle = guest_unsigned(row.get("instance"))
    if not valid_handle(arch, handle):
        return False
    if "events" not in row:
        return True
    events = row["events"]
    if not handle or not isinstance(events, list) or not 1 <= len(events) <= 64:
        return False
    for event in events:
        if (not isinstance(event, dict) or event.keys() - {"system", "event", "enable", "errno"} or
                not kernel_name(event.get("system")) or
                "event" in event and not kernel_name(event["event"]) or
                type(event.get("enable")) is not bool or
                (error := guest_unsigned(event.get("errno"))) is None or error > 4095):
            return False
    return True


def prepare_pernet(arch, env, layouts):
    records = env.get("driver_registrations", [])
    rows = [i for i, r in enumerate(records) if isinstance(r, dict) and any(k in r for k in PERNET)]
    dirs = [i for i, r in enumerate(records) if isinstance(r, dict) and "proc_net_mkdir" in r]
    if dirs and (len(rows) != 1 or dirs != [rows[0] + 1]):
        raise ValueError("proc_net_mkdir must immediately follow a pernet registration")
    if not rows:
        return
    if arch == "x86" or len(rows) != 1:
        raise ValueError("expected a single LP64 pernet registration")
    row = records[rows[0]]
    key = next(k for k in PERNET if k in row)
    data = env.get("import_data")
    net = data.get("init_net") if isinstance(data, dict) else None
    base = {key, "exit", "dependency_id", "init"}
    if (not kernel_name(row[key]) or not kernel_name(row.get("exit")) or
            "init" in row and (not kernel_name(row["init"]) or row["init"] == row["exit"])):
        raise ValueError("invalid pernet callback or operation symbol")
    if dirs:
        if net is not None or "init" not in row or row.keys() - base - {"net_size", "proc_net_offset"}:
            raise ValueError("proc_net_mkdir requires pernet init and exit without ID or init_net import")
        if layouts is not None:
            layout = layouts.get("pernet_operations", {})
            for field in ("net_size", "proc_net_offset"):
                expected = layout.get(field)
                if expected is None or guest_unsigned(row.get(field, expected)) != expected:
                    raise ValueError(f"kernel BTF conflicts with pernet {field}")
                row[field] = expected
        n = guest_unsigned(row.get("net_size"))
        off = guest_unsigned(row.get("proc_net_offset"))
        if not n or n > 65536 or n % 8 or not off or off % 8 or off > n - 8:
            raise ValueError("invalid pernet namespace layout")
        return
    if (not isinstance(net, dict) or net.get("writable") is not True or
            guest_unsigned(net.get("size")) != 4096):
        raise ValueError("pernet requires one writable init_net page")
    if row.keys() <= base:
        return
    identity = guest_unsigned(row.get("id"))
    size = guest_unsigned(row.get("private_size"))
    if (row.keys() - base - {"id_symbol", "id", "private_size", "gen_offset"} or
            "init" not in row or not kernel_name(row.get("id_symbol")) or row["id_symbol"] == row[key] or
            identity is None or not 3 <= identity <= 511 or size is None or not 1 <= size <= 65536):
        raise ValueError("invalid pernet symbols, ID or private_size")
    if layouts is not None:
        expected = layouts.get("pernet_operations", {}).get("gen_offset")
        if expected is None or guest_unsigned(row.get("gen_offset", expected)) != expected:
            raise ValueError("kernel BTF conflicts with pernet gen_offset")
        row["gen_offset"] = expected
    gen = guest_unsigned(row.get("gen_offset"))
    if not gen or gen % 8 or gen > 4088:
        raise ValueError("invalid or missing pernet gen_offset")


def prepare_net_device(arch, env, layouts):
    records = env.get("driver_registrations", [])
    rows = [r for r in records if isinstance(r, dict) and "net_device" in r]
    if not rows:
        return
    if (arch == "x86" or len(rows) != 1 or "heap" not in env or
            "network_devices" in env.get("driver_policy", {}) or
            any(isinstance(r, dict) and "netdevice_notifier" in r for r in records)):
        raise ValueError("expected a single LP64 net_device with a heap and a separate device registry")
    r = rows[0]
    unit, err = guest_unsigned(r.get("unit")), guest_unsigned(r.get("errno"))
    if (r.keys() - {"net_device", "setup", "ops", "start_xmit", "header_ops", "unit", "errno",
                    "ifindex", "layout"} or not isinstance(r["net_device"], str) or
            not re.fullmatch(r"[a-zA-Z0-9_.-]{1,13}%d", r["net_device"]) or
            unit is None or unit >= 32768 or len(r["net_device"][:-2] + str(unit)) >= 16 or
            not all(kernel_name(r.get(k)) for k in ("setup", "ops", "start_xmit")) or
            r["setup"] == r["start_xmit"] or err is None or err > 4095 or
            ("ifindex" in r) == bool(err) or
            (not err and not 1 <= (guest_unsigned(r["ifindex"]) or 0) <= 0x7fffffff)):
        raise ValueError("invalid net_device symbols, name, unit, errno or ifindex")
    data, kinds = env.get("import_data"), env.get("import_kinds")
    if (not isinstance(data, dict) or "init_net" not in data or not isinstance(kinds, dict) or
            any(kinds.get(k) != "opaque" for k in ("eth_mac_addr", "eth_validate_addr"))):
        raise ValueError("net_device requires init_net data and opaque Ethernet address helpers")
    if layouts is not None:
        expected = layouts.get("net_device")
        if expected is None or r.get("layout", expected) != expected:
            raise ValueError("kernel BTF conflicts with net_device layout")
        r.setdefault("layout", expected.copy())
    check_net_device_layout(r.get("layout"))


def check_resource_handles(arch, records, queues):
    entries = [row for row in records if isinstance(row, dict)]
    irq = [r for r in entries if "irq_fwnode" in r or "acpi_irq_domain" in r]
    traces = [r for r in entries if "trace_array" in r]
    hashes = [r for r in entries if "rhashtable" in r]
    devices = [r for r in entries if "net_device" in r]
    if not irq and not traces and not hashes and not devices:
        return
    used = set(queues)
    for r in entries:
        for key in ("cache", "queue", "device", "transport", "region", "directory", "file", "parent",
                    "class_release", "class_private", "dev_kobj", "trigger", "state", "tty_driver"):
            if key in r and (value := guest_unsigned(r[key])):
                used.add(value)
    nodes = set()
    for record in irq:
        if not valid_irq_resource(arch, record):
            raise ValueError("invalid irq_fwnode or acpi_irq_domain registration")
        node = guest_unsigned(record["node"])
        if "acpi_irq_domain" in record:
            if node not in nodes:
                raise ValueError("acpi_irq_domain requires an earlier nonnull irq_fwnode")
            handle = guest_unsigned(record["domain"])
        else:
            handle = node
            if node:
                nodes.add(node)
        if handle:
            if handle in used:
                raise ValueError("duplicate IRQ resource handle")
            used.add(handle)
    names = set()
    for record in traces:
        if not valid_trace_instance(arch, record) or record["trace_array"] in names:
            raise ValueError("invalid or duplicate trace_array")
        names.add(record["trace_array"])
        handle = guest_unsigned(record["instance"])
        if handle:
            if handle in used:
                raise ValueError("duplicate trace_array instance handle")
            used.add(handle)
    tables = set()
    for row in hashes:
        name = row["rhashtable"]
        if (arch == "x86" or not kernel_name(name) or not kernel_name(row.get("params")) or
                row["params"] == name or name in tables or
                row.keys() - {"rhashtable", "params", "hash_function", "resize_function",
                              "work_size", "work_shift"} or guest_unsigned(row.get("work_shift")) not in (5, 21)):
            raise ValueError("invalid or duplicate LP64 rhashtable declaration")
        tables.add(name)
        for key in ("hash_function", "resize_function"):
            handle = guest_unsigned(row.get(key))
            if not handle or not valid_handle(arch, handle) or handle in used:
                raise ValueError("invalid or duplicate rhashtable function handle")
            used.add(handle)
    for row in devices:
        handle = guest_unsigned(row.get("header_ops"))
        if not handle or handle % 8 or not valid_handle(arch, handle) or handle in used:
            raise ValueError("invalid or duplicate net_device header_ops")
        used.add(handle)


def check_directories(arch, records, queues):
    """Parents are external handles or earlier directories in the same namespace."""
    entries = [r for r in records if isinstance(r, dict)]
    directories = [(r, k) for r in entries for k in DIRECTORY_IMPORTS if k in r]
    if not directories:
        return
    owners = dict.fromkeys(queues)
    for row in entries:
        for field in ("cache", "queue", "device", "transport", "region", "class_release", "class_private", "dev_kobj"):
            if field in row and (value := guest_unsigned(row[field])):
                owners[value] = None
    net_parent = None
    for row, key in directories:
        if not valid_directory(arch, row, key):
            raise ValueError(f"invalid directory registration for {key}")
        parent = guest_unsigned(row["parent"])
        handle = guest_unsigned(row["file" if key == NET_FILE else "directory"])
        if key == NET_FILE:
            if parent != net_parent:
                raise ValueError("proc_create_net_single requires a proc_net_mkdir handle")
        elif parent and owners.setdefault(parent, key) != key:
            raise ValueError("directory parent has a conflicting type")
        if key == "proc_net_mkdir":
            net_parent = handle
        if handle:
            if handle in owners:
                raise ValueError("duplicate directory handle")
            owners[handle] = key


def check_idle_queues(arch, policy):
    queues = policy.get("idle_workqueues", [])
    if "idle_workqueues" in policy and (not isinstance(queues, list) or not 1 <= len(queues) <= 4096):
        raise ValueError("driver_policy.idle_workqueues requires 1 to 4096 handles")
    handles = set()
    for value in queues:
        q = guest_unsigned(value)
        if not q or not valid_handle(arch, q) or q in handles:
            raise ValueError("invalid or duplicate driver_policy.idle_workqueues handle")
        handles.add(q)
    if "cxl_bus_wq" in policy and guest_unsigned(policy["cxl_bus_wq"]) not in handles:
        raise ValueError("driver_policy.cxl_bus_wq must name a declared idle_workqueues handle")
    return handles


def check_backlight(selection):
    types = ("none", "video", "vendor", "native", "nvidia-wmi-ec", "apple-gmux", "dell-uart")
    if (not isinstance(selection, dict) or selection.keys() - {"type", "auto_detect"} or
            selection.get("type") not in types or type(selection.get("auto_detect", False)) is not bool):
        raise ValueError("driver_policy.acpi_backlight requires a supported type and optional boolean auto_detect")


def check_i386_pages(kernel, data):
    """Check explicit direct-map imports against each other and known kconfig."""
    if not isinstance(data, dict):
        raise ValueError("import_data requires an object")
    offset = None
    for obj in data.values():
        if not isinstance(obj, dict) or "i386_page_offset" not in obj:
            continue
        current = i386_word(obj["i386_page_offset"])
        if (kernel["arch"] != "x86" or "per_cpu_offset" in obj or
                current not in (0x40000000, 0x78000000, 0x80000000, 0xb0000000, 0xc0000000)):
            raise ValueError("i386_page_offset requires an i386 direct-map data page")
        if offset is not None and offset != current:
            raise ValueError("inconsistent i386_page_offset across imports")
        offset = current
    features = kernel.get("linux_config", {}).get("features", {})
    if (offset is not None and "CONFIG_PAGE_OFFSET" in features and
            i386_word(features["CONFIG_PAGE_OFFSET"]) != offset):
        raise ValueError("i386_page_offset disagrees with CONFIG_PAGE_OFFSET")


def check_module_parameters(arch, env):
    records = env["module_parameters"]
    if not isinstance(records, list) or not 1 <= len(records) <= 64:
        raise ValueError("module_parameters requires 1 to 64 records")
    word = 32 if arch == "x86" else 64
    bits = {"bool": 1, "byte": 8, "short": 16, "ushort": 16,
            "int": 32, "uint": 32, "long": word, "ulong": word}
    names, objects, ops = set(), set(), set()
    for row in records:
        if not isinstance(row, dict) or row.keys() - {"name", "type", "storage", "count", "value", "values"}:
            raise ValueError("invalid module_parameters record")
        name, kind = row.get("name"), row.get("type")
        if (not kernel_name(name, 255) or name in names or
                not isinstance(kind, str) or kind not in bits):
            raise ValueError("invalid or duplicate module_parameters name or unsupported type")
        names.add(name)
        ops.add("param_ops_" + kind)
        if ("values" in row) == ("value" in row) or ("count" in row and "values" not in row):
            raise ValueError("module_parameters requires one value or an array of values")
        outputs = [row.get("storage", name)]
        if "count" in row:
            outputs.append(row["count"])
        for obj in outputs:
            if not kernel_name(obj, 255) or obj in objects:
                raise ValueError("invalid or overlapping module_parameters storage")
            objects.add(obj)
        if "values" in row:
            ops.add("param_array_ops")
            values = row["values"]
            if not isinstance(values, list) or not 1 <= len(values) <= 256:
                raise ValueError("module_parameters requires 1 to 256 array elements")
        else:
            values = [row["value"]]
        width = bits[kind]
        for v in values:
            if kind == "bool":
                valid = type(v) is bool
            elif kind in ("short", "int", "long"):
                valid = type(v) is int and -(1 << (width - 1)) <= v < 1 << (width - 1)
            else:
                n = guest_unsigned(v)
                valid = n is not None and n < 1 << width
            if not valid:
                raise ValueError(f"module_parameters value for {name} does not fit {kind}")
    kinds, data = env.setdefault("import_kinds", {}), env.get("import_data", {})
    if not isinstance(kinds, dict) or not isinstance(data, dict):
        raise ValueError("module_parameters requires import objects")
    for symbol in sorted(ops):
        if symbol in data or kinds.setdefault(symbol, "opaque") != "opaque":
            raise ValueError(f"module_parameters requires opaque {symbol}")


def check_target_fabric(row):
    err = guest_unsigned(row.get("errno"))
    if (row.keys() - {"target_fabric", "name", "errno", "alias"} or
            not kernel_name(row.get("target_fabric")) or not kernel_name(row.get("name"), 31) or
            ("alias" in row and not kernel_name(row["alias"], 31)) or err is None or err > 4095):
        raise ValueError("target_fabric requires a template symbol, name, optional alias and errno")


def check_driver_walk(arch, record):
    bus = record.get("bus")
    error = guest_unsigned(record.get("errno"))
    if "unregister_after_error" in record:
        if (bus not in ("pci", "platform") or not error or error > 4095 or
                record["unregister_after_error"] != "warn"):
            raise ValueError("unregister_after_error requires warn and a failed PCI or platform driver")
    if "device_walk" in record:
        walk = record["device_walk"]
        word = 4 if arch == "x86" else 8
        offset = guest_unsigned(walk.get("device_driver_offset")) if isinstance(walk, dict) else None
        if (bus not in ("pci", "platform", "usb") or error != 0 or offset is None or
                offset % word or offset >= 1 << (8 * word) or
                walk.keys() != {"devices", "callback", "device_driver_offset"} or
                walk["devices"] != "none" or not kernel_name(walk["callback"])):
            raise ValueError("device_walk requires an aligned driver offset, a callback and no devices")


def check_sysfs_links(links, kinds):
    if not isinstance(links, list) or not 1 <= len(links) <= 64:
        raise ValueError("sysfs_links requires 1 to 64 named links")
    seen = set()
    for link in links:
        if not isinstance(link, dict) or link.keys() != {"parent", "name", "present"}:
            raise ValueError("invalid sysfs_links observation")
        name, parent = link["name"], link["parent"]
        if (not kernel_name(name, 255) or name in (".", "..") or "/" in name or
                not kernel_name(parent) or not isinstance(kinds, dict) or
                kinds.get(parent) != "opaque" or type(link["present"]) is not bool or
                (parent, name) in seen):
            raise ValueError("sysfs_links requires unique names, opaque parents and boolean present")
        seen.add((parent, name))


def check_kernel_warnings(arch, env):
    warnings = env["kernel_warnings"]
    if ("taint" not in env.get("driver_policy", {}) or not isinstance(warnings, dict) or
            warnings.keys() != {"layout", "panic_on_warn", "sites"} or
            type(warnings["panic_on_warn"]) is not bool):
        raise ValueError("kernel_warnings requires driver_policy.taint, layout, panic_on_warn and sites")
    layout = warnings["layout"]
    if not (layout == "relative" or (arch == "x86" and layout == "absolute") or
            (arch == "x86_64" and layout == "relative-format")):
        raise ValueError("unsupported kernel_warnings layout for architecture")
    stride = 16 if layout == "relative-format" else 12
    sites = warnings["sites"]
    if not isinstance(sites, list) or not 1 <= len(sites) <= 64:
        raise ValueError("kernel_warnings requires 1 to 64 sites")
    offsets = set()
    for site in sites:
        if not isinstance(site, dict) or site.keys() != {"offset", "file", "line", "message"}:
            raise ValueError("invalid kernel_warnings site")
        offset, line = guest_unsigned(site["offset"]), guest_unsigned(site["line"])
        if (offset is None or offset >= 1 << 32 or offset % stride or offset in offsets or
                not line or line > 65535 or any(not isinstance(s, str) or not s or "\0" in s or
                                               len(s.encode("utf-8")) > 512
                                               for s in (site["file"], site["message"])) or
                "%" in site["message"]):
            raise ValueError("invalid kernel_warnings offset, source or literal diagnostic")
        offsets.add(offset)


def pernet_timer_member(env):
    """A preparation-only path into struct net or an embedded subsystem."""
    timers = env.get("module_timers")
    if not isinstance(timers, dict) or not isinstance(timers.get("items"), list):
        return None
    paths = [r["pernet_member"] for r in timers["items"] if isinstance(r, dict) and "pernet_member" in r]
    if not paths:
        return None
    if (len(paths) != 1 or not kernel_name(paths[0]) or
            not re.fullmatch(r"[a-zA-Z_]\w*(?:\.[a-zA-Z_]\w*)?", paths[0], re.ASCII)):
        raise ValueError("expected one pernet_member field path")
    return paths[0]


def pernet_timer_container(net, name):
    fields = [m for m in net["members"] if m["name"] == name]
    if len(fields) == 1:
        tag = fields[0].get("refers")
        if (kernel_name(tag) and re.fullmatch(r"[a-zA-Z_]\w*", tag, re.ASCII) and
                fields[0]["type"] == f"struct {tag}"):
            return tag
    raise ValueError("pernet_member requires an embedded structure in net")


def delayed_members(env):
    """Read the preparation-only C type and member name for a device object."""
    work = env.get("deferred_work", [])
    if not isinstance(work, list):
        raise ValueError("expected a list for deferred_work")
    for item in work:
        obj = item.get("container") if isinstance(item, dict) else None
        if isinstance(obj, dict) and "type" in obj:
            pair = obj["type"], item.get("work")
            if not all(kernel_name(v) and re.fullmatch(r"[A-Za-z_]\w*", v, re.ASCII) for v in pair):
                raise ValueError("delayed_work container type and member must be C identifiers")
            yield pair


def prepare_delayed_work(arch, env, record, layouts, timer_size, seen, features):
    work = record.get("delayed_work")
    dep = record.get("dependency_id")
    if (record.keys() - {"delayed_work", "dependency_id", "initial", "deferrable"} or
            not kernel_name(work) or ("dependency_id" in record and not kernel_name(dep, 128)) or
            type(record.get("deferrable", False)) is not bool or (dep, work) in seen):
        raise ValueError("invalid or duplicate delayed_work timer")
    rows = [w for w in env.get("deferred_work", ())
            if w.get("work") == work and w.get("dependency_id") == dep]
    if len(rows) != 1:
        raise ValueError("delayed_work requires one matching deferred_work item")
    seen.add((dep, work))
    item = rows[0]
    nr = guest_unsigned(features.get("CONFIG_NR_CPUS"))
    if "cpu" in item or "queue" in item:
        cpu = guest_unsigned(item.get("cpu"))
        queue = guest_unsigned(item.get("queue"))
        limit = (1 << (32 if arch == "x86" else 64)) - 4095
        if (not cpu or cpu > 0x7fffffff or (nr and cpu != nr) or
                not queue or queue % 8 or queue >= limit):
            raise ValueError("delayed_work requires a queue and guest WORK_CPU_UNBOUND")
    if record.get("deferrable") and features.get("CONFIG_NO_HZ_COMMON") == "n":
        raise ValueError("deferrable delayed_work requires a separate timer base")
    initial = record.get("initial")
    if "container" not in item:
        if initial not in ("static", "zero"):
            raise ValueError("a delayed_work symbol requires initial zero or static")
        return

    obj = item["container"]
    if (initial != "initialized" or not kernel_name(item.get("function")) or
            not isinstance(obj, dict) or obj.keys() - {"type", "size", "offset", "member_size", "pool_shift"}):
        raise ValueError("a delayed_work container requires initialized, function and layout")
    expected = (layouts or {}).get("delayed_work", {})
    if "type" in obj:
        tag = obj.pop("type")
        member = expected.get("members", {}).get((tag, work)) if kernel_name(tag) else None
        if not member:
            raise ValueError("delayed_work container type requires matching --driver-layouts")
        for key, value in member.items():
            if guest_unsigned(obj.setdefault(key, value)) != value:
                raise ValueError(f"kernel BTF conflicts with delayed_work container {key}")
    if "size" in expected and guest_unsigned(obj.setdefault("member_size", expected["size"])) != expected["size"]:
        raise ValueError("kernel BTF conflicts with delayed_work member_size")
    width = 4 if arch == "x86" else 8
    allowed = (44,) if width == 4 else ((136,) if timer_size == 56 else (88, 104))
    size, offset, extent, shift = (guest_unsigned(obj.get(k)) for k in
                                   ("size", "offset", "member_size", "pool_shift"))
    if (not size or size > 65536 or size % width or offset is None or offset % width or
            extent not in allowed or offset + extent > size or shift not in (5, 21)):
        raise ValueError("invalid delayed_work container size, offset, member_size or pool_shift")


def check_module_timers(arch, env, layouts, features):
    timers = env["module_timers"]
    if (not isinstance(timers, dict) or timers.keys() - {"poison_delta", "size", "items"} or
            not isinstance(timers.get("items"), list) or not 1 <= len(timers["items"]) <= 64):
        raise ValueError("module_timers requires 1 to 64 timer objects")
    if guest_unsigned(env.get("jiffies")) is None or "delays" in env:
        raise ValueError("module_timers requires fixed jiffies and no delays")
    deltas = (0,) if arch == "x86" else (0, 0xdead000000000000)
    if guest_unsigned(timers.get("poison_delta")) not in deltas:
        raise ValueError("unsupported module_timers poison_delta")
    sizes = (20,) if arch == "x86" else (40, 56)
    if layouts is not None:
        size = layouts.get("timer_list", 20 if arch == "x86" else None)
        if (size not in sizes or ("size" in timers and guest_unsigned(timers["size"]) != size)):
            raise ValueError("kernel layout conflicts with module_timers size")
        timers["size"] = size
    size = guest_unsigned(timers.get("size", sizes[0]))
    if size not in sizes:
        raise ValueError("unsupported module_timers size")
    seen = {item["symbol"] for item in env.get("driver_policy", {}).get("idle_timers", ())}
    member = pernet_timer_member(env)
    delayed = set()
    attached = False
    for record in timers["items"]:
        if isinstance(record, dict) and "delayed_work" in record:
            prepare_delayed_work(arch, env, record, layouts, size, delayed, features)
            continue
        if isinstance(record, dict) and record.keys() & {"pernet_offset", "pernet_member"}:
            if "pernet_member" in record:
                expected = (layouts or {}).get("pernet_timers", {}).get(member)
                if expected is None or guest_unsigned(record.get("pernet_offset", expected)) != expected:
                    raise ValueError("pernet_member requires matching --driver-layouts and pernet_offset")
                del record["pernet_member"]
                record["pernet_offset"] = expected
            net = next((r for r in env.get("driver_registrations", [])
                        if isinstance(r, dict) and any(k in r for k in PERNET)), {})
            n = guest_unsigned(net.get("net_size"))
            proc = guest_unsigned(net.get("proc_net_offset"))
            start = guest_unsigned(record.get("pernet_offset"))
            if (arch == "x86" or attached or record.keys() != {"pernet_offset", "function", "initial"} or
                    record["initial"] != "zero" or not kernel_name(record["function"]) or
                    not n or not proc or not start or start % 8 or start + size > n or
                    (start < proc + 8 and proc < start + size)):
                raise ValueError("invalid or duplicate pernet timer")
            attached = True
            continue
        if (not isinstance(record, dict) or record.keys() != {"timer", "function", "initial"} or
                not kernel_name(record["timer"]) or not kernel_name(record["function"]) or
                record["initial"] not in ("zero", "static") or record["timer"] in seen):
            raise ValueError("invalid or duplicate module_timers entry")
        seen.add(record["timer"])
    for item in env.get("deferred_work", ()):
        if "container" in item and not any(item.get("work") == w and item.get("dependency_id") == d
                                            for d, w in delayed):
            raise ValueError("a deferred_work container needs a delayed_work timer")
    if delayed:
        fn = "delayed_work_timer_fn"
        kinds = env.setdefault("import_kinds", {})
        if (not isinstance(kinds, dict) or kinds.setdefault(fn, "function") != "function" or
                fn in env.get("import_data", {})):
            raise ValueError("delayed_work requires delayed_work_timer_fn as a function import")


def check_idle_timers(arch, entries):
    width, sizes = (4, (20,)) if arch == "x86" else (8, (40, 56))
    if not isinstance(entries, list) or not 1 <= len(entries) <= 64:
        raise ValueError("driver_policy.idle_timers requires 1 to 64 objects")
    ranges = {}
    for item in entries:
        if not isinstance(item, dict) or item.keys() - {"symbol", "offset", "size"}:
            raise ValueError("invalid idle_timers entry")
        offset = i386_word(item.get("offset", 0))
        size, symbol = i386_word(item.get("size")), item.get("symbol")
        if (offset is None or offset % width or size not in sizes or
                not isinstance(symbol, str) or not symbol):
            raise ValueError("invalid idle_timers symbol, offset or size")
        used = ranges.setdefault(symbol, [])
        if any(start < offset + size and offset < end for start, end in used):
            raise ValueError("overlapping idle_timers entries")
        used.append((offset, offset + size))


def i386_handle(value):
    value = i386_word(value)
    if value is not None and value < 0xfffff001 and not value % 8:
        return value
    return None


def i386_work_item(item):
    if (not isinstance(item, dict) or not isinstance(item.get("work"), str) or not item["work"] or
            item.keys() - {"work", "function", "queue", "cpu", "dependency_id", "container"}):
        return False
    if "queue" not in item and "cpu" not in item:
        return True
    cpu = i386_word(item.get("cpu"))
    return bool(i386_handle(item.get("queue"))) and cpu is not None and cpu <= 0x7fffffff


SCSI_TRANSPORTS = {
    "sas": "sas_attach_transport", "sas_domain": "sas_domain_attach_transport",
    "fc_transport": "fc_attach_transport", "spi_transport": "spi_attach_transport",
    "iscsi_transport": "iscsi_register_transport",
}


def i386_character(record, key):
    common = {"major", "minor_start", "count", "assigned_major", "errno"}
    extra = {"ops", "owner_is_null"} if key == "chrdev" else {"devt"}
    if (record.keys() - common - extra != {key} or not isinstance(record[key], str)
            or not record[key]):
        return False
    major, minor, count, error = (i386_word(record.get(field))
                                  for field in ("major", "minor_start", "count", "errno"))
    if (major is None or major >= 512 or minor is None or not count or
            count + minor > 1 << 20 or error is None or error > 4095):
        return False
    if not major and not error:
        chosen = i386_word(record.get("assigned_major"))
        if chosen is None or not (234 <= chosen < 255 or 384 <= chosen < 512):
            return False
    elif "assigned_major" in record:
        return False
    if key == "chrdev":
        return (isinstance(record.get("ops"), str) and bool(record["ops"]) and
                type(record.get("owner_is_null", False)) is bool)
    return ("devt" not in record or
            (not major and isinstance(record["devt"], str) and bool(record["devt"])))


def i386_usb_serial(record, infer):
    error = i386_word(record.get("errno"))
    if error is None or error > 4095:
        return False
    if "usb_serial" in record:
        drivers = record.get("drivers")
        return (record.keys() == {"usb_serial", "driver_name", "ids", "drivers", "errno"} and
                all(kernel_name(record[k]) for k in ("usb_serial", "driver_name", "ids")) and
                isinstance(drivers, list) and 1 <= len(drivers) <= 64 and
                all(map(kernel_name, drivers)) and len(set(drivers)) == len(drivers))
    if "usb_heap" in record:
        allowed = {"usb_heap", "module_name", "attach_empty", "size", "driver_offset", "errno"}
        if (record.keys() - allowed or record.get("attach_empty") is not True or
                not all(kernel_name(record.get(k)) for k in ("usb_heap", "module_name"))):
            return False
        end = "size"
    else:
        allowed = {"usb_serial_driver", "bus_type", "remove_file", "driver_offset", "usb_driver_offset", "errno"}
        if (record.keys() - allowed or
                not all(kernel_name(record.get(k)) for k in ("usb_serial_driver", "bus_type")) or
                ("remove_file" in record and not kernel_name(record["remove_file"]))):
            return False
        end = "usb_driver_offset"
    for key in ("driver_offset", end):
        if infer and key not in record:
            continue
        value = i386_word(record.get(key))
        if not value or value > 64 << 20 or value % 4:
            return False
    # The embedded device_driver starts with the name, bus and owner pointers.
    return (end not in record or "driver_offset" not in record or
            i386_word(record["driver_offset"]) + 12 <= i386_word(record[end]))


def i386_tty(record, infer):
    error = i386_word(record.get("errno"))
    if error is None or error > 4095:
        return False
    if "tty_alloc" in record:
        lines = i386_word(record["tty_alloc"])
        return (not record.keys() - {"tty_alloc", "flags", "layout", "errno"} and
                lines is not None and 1 <= lines <= 4096 and
                i386_word(record.get("flags")) in (0, 12, 524) and
                (("layout" not in record and infer) or
                 record.get("layout") in ("ilp32-magic", "ilp32-short", "ilp32-enum")))
    fields = {"tty", "driver_name", "ops", "major", "minor_start", "errno"}
    major = i386_word(record.get("major"))
    minor = i386_word(record.get("minor_start"))
    if (major is None or major >= 512 or minor is None or minor >= 1 << 20 or
            not all(kernel_name(record.get(k)) for k in ("tty", "driver_name", "ops"))):
        return False
    if not major and not error:
        assigned = i386_word(record.get("assigned_major"))
        if assigned is None or not 0 < assigned < 512:
            return False
        fields.add("assigned_major")
    return record.keys() == fields


def i386_registration(record, *, infer=False):
    if not isinstance(record, dict):
        return False
    if record.keys() & {"usb_serial", "usb_heap", "usb_serial_driver"}:
        return i386_usb_serial(record, infer)
    if "tty_alloc" in record or "tty" in record:
        return i386_tty(record, infer)
    if "trace_array" in record:
        return valid_trace_instance("x86", record)
    if "irq_action" in record:
        return valid_irq_action("x86", record)
    if "irq_fwnode" in record or "acpi_irq_domain" in record:
        return valid_irq_resource("x86", record)
    if "target_fabric" in record:
        try:
            check_target_fabric(record)
        except ValueError:
            return False
        return True
    if "uart_driver" in record or "led_trigger_simple" in record:
        try:
            if "uart_driver" in record:
                check_uart_driver(record, "x86")
            else:
                check_simple_trigger(record, "x86")
        except ValueError:
            return False
        return True
    if "genl_family" in record:
        # Final validation follows static object recovery in module_options.
        if infer and infer_genl(record, "x86"):
            return kernel_name(record["genl_family"])
        try:
            check_genl_family(record, "x86", None)
        except ValueError:
            return False
        return True
    if "io_region" in record:
        return valid_io_region("x86", record)
    for key in DIRECTORY_IMPORTS:
        if key in record:
            return valid_directory("x86", record, key)
    for key in ("chrdev", "chrdev_region"):
        if key in record:
            return i386_character(record, key)
    for key in ("class", "misc", "led_trigger"):
        if key in record:
            return (record.keys() - {"dependency_id"} == {key, "errno"} and
                    kernel_name(record[key]) and
                    (err := i386_word(record["errno"])) is not None and err <= 4095)
    if "device_create" in record:
        return (record.keys() - {"device"} == {"device_create", "class_record", "major", "minor", "errno"} and
                isinstance(record["device_create"], str) and bool(record["device_create"]) and
                i386_word(record["class_record"]) is not None and
                (major := i386_word(record["major"])) is not None and major < 4096 and
                (minor := i386_word(record["minor"])) is not None and minor < (1 << 20) and
                (err := i386_word(record["errno"])) is not None and err <= 4095 and
                (("device" not in record) if err else bool(i386_handle(record.get("device")))))
    for key in SCSI_TRANSPORTS:
        if key in record:
            return (record.keys() == {key, "transport"} and isinstance(record[key], str) and
                    bool(record[key]) and i386_handle(record["transport"]) is not None)
    if "workqueue" in record:
        return (record.keys() == {"workqueue", "flags", "max_active", "queue"} and
                i386_handle(record["queue"]) is not None and i386_word(record["flags"]) is not None and
                (limit := i386_word(record["max_active"])) is not None and limit <= 0x7fffffff)
    if "block" in record:
        major, error = i386_word(record.get("major")), i386_word(record.get("errno"))
        if major is None or major >= 512 or error is None or error > 4095:
            return False
        if not major and not error:
            assigned = i386_word(record.get("assigned_major"))
            if assigned is None or not 0 < assigned < 255:
                return False
            return record.keys() == {"block", "major", "assigned_major", "errno"}
        return record.keys() == {"block", "major", "errno"}
    if "platform_drivers" in record or "platform_devices" in record:
        drivers = "platform_drivers" in record
        key = "platform_drivers" if drivers else "platform_devices"
        names, error = record[key], i386_word(record.get("errno"))
        if (record.keys() - {key, "array", "errno"} or
                not isinstance(names, list) or not 1 <= len(names) <= 64 or
                not all(isinstance(n, str) and n for n in names) or
                len(set(names)) != len(names) or error is None or error > 4095):
            return False
        if "array" not in record:
            return not drivers and len(names) == 1
        return isinstance(record["array"], str) and bool(record["array"])
    if "platform_device" in record or "platform_device_full" in record:
        full = "platform_device_full" in record
        key = "platform_device_full" if full else "platform_device"
        handle = i386_handle(record.get("device"))
        named = "name_pointer" in record or "added_prefix_hex" in record
        if named and (full or not valid_platform_inputs("x86", record)):
            return False
        ident, name = record.get("id"), record[key]
        status = "errno" if full else "add_errno"
        add = i386_word(record.get(status, None if full else 0))
        if (not isinstance(name, str) or not name or type(ident) is not int or
                not -2 <= ident <= 0x7fffffff or (not named and handle is None) or add is None or add > 4095):
            return False
        if (full and bool(handle) == bool(add)) or (not full and add and not (handle or named)):
            return False
        optional = record.keys() - {key, "id", "device", "name_pointer", "added_prefix_hex", status}
        if optional & {"data_hex", "data_errno", "io_resources"}:
            if not valid_platform_inputs("x86", record):
                return False
            optional -= {"data_hex", "data_errno"}
            if "io_resources" in record:
                optional -= {"io_resources", "resource_size", "resource_errno"}
        if not optional:
            return True
        resources = record.get("resources")
        error = i386_word(record.get("resource_errno", 0))
        return (not optional - {"resources", "resource_count", "resource_size", "resource_errno"} and
                not (full and "resource_errno" in record) and
                i386_word(record.get("resource_size", 32)) in (32, 40) and
                (full or named or bool(handle)) and isinstance(resources, str) and bool(resources) and
                bool(i386_word(record.get("resource_count"))) and
                (error == 0 or (error == 12 and not add)))
    if "driver_file" in record:
        offset = i386_word(record.get("device_driver_offset"))
        mode, error = i386_word(record.get("mode")), i386_word(record.get("errno"))
        return (not record.keys() - {"driver_file", "pci_driver", "device_driver_offset",
                                    "name", "mode", "show", "store", "errno"} and
                all(isinstance(record.get(k), str) and record[k]
                    for k in ("driver_file", "pci_driver", "name")) and
                bool(offset) and offset % 4 == 0 and bool(mode) and not mode & ~0o666 and
                error is not None and error <= 4095)
    if "kmem_cache" in record:
        return (record.keys() - {"flags"} == {"kmem_cache", "object_size", "alignment", "cache"} and
                i386_word(record.get("flags", 0)) in (0, 0x10, 0x2000, 0x120000) and
                i386_handle(record["cache"]) is not None)
    if "device_driver" in record:
        return i386_word(record.get("driver_offset")) is not None

    if "bus" not in record:
        return len(record.keys() & {"textsearch", "netdevice_notifier", "inetaddr_notifier",
                                    "inet6addr_notifier", "netlink_notifier", "pm_notifier", "cpu_pm_notifier",
                                    "acpi_bus_type", "bus_type",
                                    "bus_notifier"}) == 1
    bus = record["bus"]
    if (not isinstance(bus, str) or bus not in BUS_IMPORTS and bus not in DRIVER_OWNERS or
            not isinstance(record.get("driver"), str) or not record["driver"] or
            record.keys() - {"bus", "driver", "module_name", "driver_offset", "owner_offset",
                             "owner_is_null", "errno", "unregister_after_error", "device_walk", "dependency_id"}):
        return False
    if bus == "pnp" and "owner_offset" not in record:
        return False
    if ("driver_offset" in record) != (bus == "spi"):
        return False
    if bus not in DRIVER_OWNERS and ("owner_offset" in record or "owner_is_null" in record):
        return False
    for field in ("driver_offset", "owner_offset"):
        if field in record:
            value = i386_word(record[field])
            if value is None or not value or value % 4:
                return False
    return True


def xarray_roots(roots, symbols, sections, relocations, read_bytes, *, arch="x86_64"):
    """Read the free mark from explicitly named, statically initialized guest roots."""
    if arch not in ("x86", "x86_64", "aarch64"):
        raise ValueError("unsupported XArray architecture")
    word = 4 if arch == "x86" else 8
    array_size = 8 + word
    idr_size = array_size + 8
    if not roots or len(set(roots)) != len(roots) or not all(roots):
        raise ValueError("expected distinct XArray root names")
    shift = None
    has_idr = False
    for name in roots:
        matches = [row for row in symbols if row["name"] == name]
        if len(matches) != 1:
            raise ValueError(f"expected a unique XArray root {name}")
        addr = int(matches[0]["addr"], 0)
        size = matches[0]["size"]
        if (type(size) is not int or size not in (array_size, idr_size) or addr % word or
                not 0 <= addr <= (1 << (8 * word)) - size):
            raise ValueError(f"invalid XArray root extent for {name}")
        # Nonallocated ELF sections (including .symtab and BTF) often
        # have sh_addr == 0 and no permissions in the section listing.
        mappings = [s for s in sections if s["flags"] != "---" and
                    int(s["va"], 0) <= addr and addr + size <= int(s["va"], 0) + s["size"]]
        if (len(mappings) != 1 or mappings[0]["flags"] != "RW-" or
                addr + size > int(mappings[0]["va"], 0) + mappings[0]["file_sz"]):
            raise ValueError(f"expected initialized writable storage for {name}")
        section = mappings[0]
        if not section["name"] or sum(s["name"] == section["name"] for s in sections) != 1:
            raise ValueError(f"ambiguous XArray section for {name}")
        # ET_REL r_offset is relative to the target in sh_info. A code
        # relocation at the same offset has no effect on this object.
        # Allow for an unaligned word relocation starting before the root.
        offset = addr - int(section["va"], 0)
        for r in relocations:
            if not r.get("target_section"):
                raise ValueError(f"missing relocation target_section for {name}")
            if (r["target_section"] == section["name"] and
                    offset - (word - 1) <= int(r["addr"], 0) < offset + size):
                raise ValueError(f"relocation in XArray root {name}")
        data = read_bytes(addr, size)
        # The root must have an unlocked qspinlock, a null head and (for
        # IDR_INIT_BASE) a zero next ID. The IDR base may be nonzero.
        if len(data) != size or any(data[:4] + data[8:array_size] + data[array_size + 4:]):
            raise ValueError(f"expected an empty XArray root for {name}")
        flags = int.from_bytes(data[4:8], "little")
        # XA_FLAGS_ALLOC combines TRACK_FREE with mark zero. IDA also
        # uses LOCK_IRQ. Bit 5 alone is ambiguous with XA_FLAGS_ACCOUNT.
        mark = flags.bit_length() - 1
        low = (4,) if size == idr_size else (4, 5, 6)
        if not 6 <= mark <= 29 or (flags ^ (1 << mark)) not in low:
            raise ValueError(f"cannot isolate the XArray free mark for {name}")
        if shift is not None and shift != mark:
            raise ValueError("XArray roots disagree on xarray_mark_shift")
        shift = mark
        has_idr |= size == idr_size
    return shift, has_idr


def check_x86_cpu(cpu, arch, layouts):
    if arch not in ("x86", "x86_64") or not isinstance(cpu, dict):
        raise ValueError("x86_cpu requires an object on x86-64 or i386")
    if layouts is not None and arch == "x86_64":
        layout = layouts.get("x86_cpu_id")
        if layout is None or cpu.setdefault("id_layout", layout) != layout:
            raise ValueError("kernel BTF conflicts with x86_cpu.id_layout")
    layout = cpu.get("id_layout")
    if layout not in ("legacy", "flags", "typed", "platform"):
        raise ValueError("invalid or missing x86_cpu.id_layout")
    limits = {"vendor": 255, "family": 255, "model": 255, "stepping": 15}
    keys = {"id_layout", "features"}
    if layout in ("typed", "platform"):
        limits["cpu_type"] = 255
        keys.add("hybrid")
        if type(cpu.get("hybrid")) is not bool:
            raise ValueError("x86_cpu.hybrid requires a boolean")
    if layout == "platform":
        limits["platform_id"] = 7
    for field, maximum in limits.items():
        if type(cpu.get(field)) is not int or not 0 <= cpu[field] <= maximum:
            raise ValueError(f"invalid or missing x86_cpu.{field}")
    if cpu.keys() - keys - limits.keys():
        raise ValueError("unsupported x86_cpu field for this layout")
    bits = cpu.get("features")
    if (not isinstance(bits, list) or len(bits) > 65535 or
            any(type(v) is not int or not 0 < v <= 65535 for v in bits) or
            len(set(bits)) != len(bits)):
        raise ValueError("x86_cpu.features requires distinct indices in 1..65535")


# Driver objects for which the supervisor resolves all storage and
# callback symbols in the specified module.
MANAGED_REGISTRATIONS = {
    "irq_action",
    "bus", "bus_type", "device_driver", "class", "misc", "led_trigger", "genl_family", *PERNET,
    *(key for key, (_, kind) in DRIVER_OBJECTS.items() if kind == "notifier_block"),
}


def driver_object_groups(env, arch):
    """Keep symbols from different modules in separate ELF name spaces."""
    managed = env.get("dependency_lifecycle", [])
    groups = {}
    buses = set()
    for field in ("driver_registrations", "deferred_work"):
        rows = env.get(field, [])
        if not isinstance(rows, list):
            raise ValueError(f"expected a list for {field}")
        net_owner = None
        for i, row in enumerate(rows):
            if not isinstance(row, dict):
                raise ValueError(f"expected an object in {field}")
            dep = row.get("dependency_id")
            if field == "driver_registrations" and "proc_net_mkdir" in row:
                if not i or not any(k in rows[i - 1] for k in PERNET):
                    raise ValueError("proc_net_mkdir must follow its pernet registration")
                # proc_net_mkdir is inlined into the preceding init callback.
                net_owner = dep = rows[i - 1].get("dependency_id")
            if field == "driver_registrations" and NET_FILE in row:
                if not i or not rows[i - 1].keys() & {"proc_net_mkdir", NET_FILE}:
                    raise ValueError("proc_create_net_single must follow its network directory or file")
                dep = net_owner
            if "dependency_id" in row:
                if (not kernel_name(dep, 128) or not isinstance(managed, list) or dep not in managed):
                    raise ValueError("dependency_id must name a dependency_lifecycle module")
                if field == "driver_registrations" and not row.keys() & MANAGED_REGISTRATIONS:
                    raise ValueError("dependency_id is unsupported for this driver registration")
            if field == "driver_registrations" and "bus_type" in row:
                if not kernel_name(row["bus_type"]):
                    raise ValueError("expected a bus_type symbol")
                buses.add((dep, row["bus_type"]))
            if field == "driver_registrations" and "device_driver" in row:
                width = 4 if arch == "x86" else 8
                offset = guest_unsigned(row.get("driver_offset"))
                code = guest_unsigned(row.get("errno", 0))
                if (row.keys() - {"device_driver", "name", "bus_symbol", "driver_offset", "errno",
                                  "dependency_id"} or
                        not all(kernel_name(row.get(k)) for k in ("device_driver", "name", "bus_symbol")) or
                        offset is None or offset % width or offset > (1 << (8 * width)) - 3 * width or
                        code is None or code > 4095):
                    raise ValueError("invalid device_driver, bus_symbol, name, driver_offset or errno")
                if (dep, row["bus_symbol"]) not in buses:
                    raise ValueError("device_driver requires an earlier bus_type in the same module")
            groups.setdefault(dep, {}).setdefault(field, []).append(row)
    return groups


def scoped_driver_types(env, arch, imports, providers, *, linked=False):
    groups = driver_object_groups(env, arch)
    selected = [dep for dep in groups if dep is not None]
    if not selected:
        return driver_types(env, arch, imports, linked=linked)
    if linked:
        raise ValueError("kernel_id does not support dependency driver objects")
    tables = providers()
    main = dict(env)
    for field in ("driver_registrations", "deferred_work"):
        if field in env:
            main.pop(field)
    main.update(groups.get(None, {}))
    names = driver_types(main, arch, imports, optional=True)
    for dep in selected:
        if dep not in tables:
            raise ValueError(f"--driver-layouts requires --import-provider for {dep}")
        # Keep the direct-call checks and static-object lookup in the same image.
        names.extend(driver_types(groups[dep], arch, lambda: tables[dep][1], optional=True))
    return list(dict.fromkeys(names))


MUTEX_TYPES = ("mutex", "optimistic_spin_queue", "raw_spinlock", "list_head")
RWSEM_TYPES = ("rw_semaphore", "optimistic_spin_queue", "raw_spinlock", "list_head")
URB_TYPES = ("urb", "usb_iso_packet_descriptor", "kref")


def urb_sizes(i386):
    return (124, 132) if i386 else (184, 192, 216, 224)


def driver_btf_types(names, arch, *, module_btf=False, environment=None):
    """Retain fixed i386 layouts unless the caller explicitly selects module BTF."""
    if arch != "x86":
        return names
    fixed = {"ts_ops", "notifier_block", "work_struct", "list_head", "driver_attribute",
             "timer_list", "hlist_node", "delayed_work", "irq_domain_ops"}
    requested = list(MUTEX_TYPES) if "mutex" in names else []
    if "device" in names:
        requested.append("device")
    if "ratelimit_state" in names:
        requested.extend(RATELIMIT_TYPES)
    if "net_device" in names:
        requested.append("net_device")
    if "kobject" in names:
        requested.extend(DEVICE_REF_TYPES)
    if "scatterlist" in names:
        requested.append("scatterlist")
    if "pci_dev" in names:
        requested.extend(("pci_dev", "atomic_t"))
    if "dev_pm_info" in names:
        requested.extend(RUNTIME_PM_TYPES)
        if "usb_interface" in names:
            requested.append("usb_interface")
    if "regulator_bulk_data" in names:
        requested.append("regulator_bulk_data")
    if "urb" in names:
        requested.extend(URB_TYPES)
    if "usb_driver" in names:
        requested.extend(("usb_driver", "device_driver"))
        if "usb_serial_driver" in names:
            requested.append("usb_serial_driver")
    if "tty_driver" in names:
        requested.extend(("tty_driver", "kref", "ktermios"))
        if "idr" in names:
            requested.append("idr")
    if module_btf:
        environment = environment or {}
        if "work_struct" in names:
            requested.extend(("work_struct", "list_head"))
        if "timer_list" in names:
            requested.extend(("timer_list", "hlist_node"))
        if "delayed_work" in names:
            requested.append("delayed_work")
            requested.extend(tag for tag, _ in delayed_members(environment))
        if "rwsem_layout" in environment:
            requested.extend(RWSEM_TYPES)
        if "rwlock_layout" in environment:
            requested.extend(RWLOCK_TYPES)
    if set(names).difference(fixed, requested) or (module_btf and not requested):
        raise ValueError("i386 driver BTF supports locks, PCI devices, carrier state, runtime PM, device names, TTYs, USB requests, regulator groups, timers and deferred work")
    return list(dict.fromkeys(requested))


def driver_types(env, arch, import_reader, *, linked=False, optional=False):
    """Choose layouts from the actual registration imports and requested work."""
    records = env.get("driver_registrations", [])
    if not isinstance(records, list) or not all(isinstance(r, dict) for r in records):
        raise ValueError("expected driver_registrations to be a list of objects")
    if arch == "x86" and not all(i386_registration(r, infer=True) for r in records):
        raise ValueError("unsupported i386 driver registration or offset")
    infer_platform = any(r.get("bus") == "platform" and "driver" not in r for r in records)
    if infer_platform and (linked or sum(r.get("bus") == "platform" for r in records) != 1 or
                           any("platform_drivers" in r for r in records)):
        raise ValueError("specify driver explicitly for linked modules or multiple platform registrations")
    requested = {r["bus"] for r in records if "bus" in r}
    buses = requested & DRIVER_OWNERS.keys()
    direct_buses = requested & BUS_IMPORTS.keys() if arch == "x86" or linked else set()
    names = []
    if (arch != "x86" and not linked and
            ("platform" in requested or any("platform_drivers" in r for r in records))):
        # A module can reference both its state pointer and a driver in
        # init and exit. Check the actual ELF object's extent against BTF.
        names.extend(("platform_driver", "device_driver"))
        if "platform" in requested:
            direct_buses.add("platform")
    if arch != "x86" and any("device_driver" in r for r in records):
        if "device_driver" not in names:
            names.append("device_driver")
        names.append("bus_type")

    if "deferred_work" in env:
        names.extend(("work_struct", "list_head"))
        for tag, _ in delayed_members(env):
            if tag not in names:
                names.append(tag)
    if any("net_device" in r for r in records):
        names.extend(("net_device", "net_device_ops", "possible_net_t"))

    for row in records:
        if any(key in row for key in PERNET):
            names.append("pernet_operations")
            if row.keys() & {"id", "id_symbol", "private_size", "gen_offset"}:
                names.extend(("net", "net_generic"))
            elif any("proc_net_mkdir" in r for r in records):
                names.append("net")
            if "list_head" not in names:
                names.append("list_head")

    if any("rhashtable" in r for r in records):
        for name in ("rhashtable", "rhashtable_params", "bucket_table", "work_struct", "mutex", "list_head"):
            if name not in names:
                names.append(name)

    if "module_timers" in env:
        names.extend(("timer_list", "hlist_node"))
        timers = env["module_timers"]
        if (isinstance(timers, dict) and isinstance(timers.get("items"), list) and
                any(isinstance(t, dict) and "delayed_work" in t for t in timers["items"])):
            for name in ("delayed_work", "work_struct", "list_head"):
                if name not in names:
                    names.append(name)
    if any("acpi_irq_domain" in r for r in records):
        names.append("irq_domain_ops")
    if "rwlock_layout" in env and arch != "x86":
        names.extend(RWLOCK_TYPES)
    i386_array = arch == "x86" and "xarray_mark_shift" in env
    if i386_array and env.get("spinlock_layout") != "qspinlock":
        raise ValueError("i386 XArray requires an explicit qspinlock spinlock_layout")
    if "xarray_mark_shift" in env and not i386_array:
        names.extend(("ida", "xarray", *queue_types(False, False, False)))
    hotplug = any("cpuhp" in r for r in records)
    notifier = any("bus_notifier" in r for r in records)
    serial_driver = any("uart_driver" in r for r in records)
    power = "runtime_pm" in env
    regulators = "regulator_bulk" in env
    urb = "usb_urb_size" in env
    generic_netlink = any("genl_family" in r for r in records)
    pv_query = has_pv_cpuid(env)
    fixed = {"bus_type": ("bus_register",), "acpi_bus_type": ("register_acpi_bus_type",),
             "device_driver": ("driver_register",),
             "workqueue": ("alloc_workqueue", "alloc_workqueue_noprof"),
             "trace_array": ("trace_array_get_by_name",),
             "rhashtable": ("rhashtable_init",),
             "net_device": ("alloc_netdev_mqs",),
             **{key: ("register_" + key,) for key in PERNET},
             "irq_fwnode": ("__irq_domain_alloc_fwnode",),
             "acpi_irq_domain": ("acpi_irq_create_hierarchy",),
             "block": ("__register_blkdev",),
             "io_region": ("__request_region",),
             "class": ("class_register", "__class_register"),
             "misc": ("misc_register",),
             "led_trigger": ("led_trigger_register",),
             "device_create": ("device_create",),
             "chrdev_region": ("alloc_chrdev_region", "register_chrdev_region"),
             "kmem_cache": ("kmem_cache_create", "__kmem_cache_create"),
             **{name: ("_proc_mkdir" if name == "proc_net_mkdir" else name,) for name in DIRECTORY_IMPORTS}}
    fixed_objects = [key for key in fixed
                     if (key in DIRECTORY_IMPORTS or key in (*PERNET, "trace_array", "rhashtable", "net_device", "device_driver",
                                                              "irq_fwnode", "acpi_irq_domain", "io_region",
                                                              "misc", "led_trigger") or
                         (arch == "x86" and key != "kmem_cache")) and
                     any(key in r for r in records)]
    if arch != "x86" and any("device_create" in r for r in records):
        fixed_objects.append("device_create")
    caches = [r for r in records if "kmem_cache" in r]
    if any("args_size" not in r for r in caches):
        fixed_objects.append("kmem_cache")
    cache_args = [r for r in caches if "args_size" in r]
    if any(i386_word(r["args_size"]) != 0 for r in cache_args):
        names.append("kmem_cache_args")
    transport_calls = {symbol for key, symbol in SCSI_TRANSPORTS.items()
                       if any(key in r for r in records)}
    irq_calls = {"devm_request_threaded_irq" if "device" in row else "request_threaded_irq"
                 for row in records if "irq_action" in row}
    platform_calls = set()
    for row in records:
        if "platform_devices" in row:
            platform_calls.add("platform_add_devices" if "array" in row else
                               "platform_device_register")
        if "platform_drivers" in row:
            platform_calls.add("__platform_register_drivers")
        if "platform_device" in row:
            platform_calls.add("platform_device_alloc")
            if "io_resources" in row:
                platform_calls.add("platform_device_add_resources")
            if "data_hex" in row:
                platform_calls.add("platform_device_add_data")
        if "platform_device_full" in row:
            platform_calls.add("platform_device_register_full")
    serial = any("tty_alloc" in r for r in records)
    created_class = any("class_create" in r for r in records)
    heap_class = any("heap_class" in r for r in records)
    character = any("chrdev" in r for r in records)
    usb_parent = any("usb_heap" in r for r in records)
    usb_child = any("usb_serial_driver" in r for r in records)
    if usb_child and not usb_parent:
        raise ValueError("a USB serial child requires a usb_heap registration")
    objects = [key for key in DRIVER_OBJECTS if any(key in r for r in records)]
    if not any((buses, direct_buses, hotplug, notifier, serial, usb_parent, created_class, heap_class,
                character, objects, fixed_objects, cache_args, platform_calls, transport_calls, irq_calls,
                generic_netlink, pv_query, serial_driver, urb, regulators, power, "ratelimit_layout" in env,
                "netif_carrier" in env, "device_refs" in env, "dma_buffers" in env, "dma_masks" in env, "pci_device" in env, "device_name_layout" in env, "x86_cpu" in env, "rwsem_layout" in env, "mutex_layout" in env)):
        if not names and not i386_array and "rwlock_layout" not in env and not optional:
            raise ValueError("--driver-layouts requires deferred_work, module_timers, xarray_mark_shift, x86_cpu, "
                             "pv_cpuid, genl_family, uart_driver, usb_urb_size, regulator_bulk, runtime_pm, ratelimit_layout, "
                             "netif_carrier, device_refs, dma_buffers, dma_masks, pci_device, device_name_layout, rwsem_layout, mutex_layout, rwlock_layout, "
                             "proc_mkdir, proc_net_mkdir, proc_create_net_single, kobject_create_and_add, "
                             "io_region, irq_action, rhashtable, net_device, "
                             "pernet_device, pernet_subsys, "
                             "cpuhp, bus_notifier, tty_alloc, usb_heap, class_create, heap_class, device_create, "
                             "chrdev, chrdev_region, "
                             "sock_family, p9_transport, sysfs_bin, driver_file, netdevice_notifier, "
                             "inetaddr_notifier, inet6addr_notifier, netlink_notifier, pm_notifier, cpu_pm_notifier, "
                             "platform_device, "
                             "platform_device_full, platform_devices, platform_drivers, "
                             "can_proto, proto, packet_type, textsearch, kmem_cache, a SCSI transport "
                             "or a platform, virtio, sdio, acpi, amba or pnp driver")
        return names
    table = import_reader()
    if table["arch"] != arch or not isinstance(table["imports"], list):
        raise ValueError("module imports do not match the target architecture")

    def direct(symbols, error, *, single=False):
        calls = [r for r in table["imports"] if r["name"] in symbols]
        if (len(calls) != 1 or type(calls[0]["branches"]) is not int or
                calls[0]["branches"] <= 0 or calls[0]["kind"] not in ("unspecified", "function")):
            raise ValueError(error)
        if single and calls[0]["branches"] != 1:
            raise ValueError("automatic platform_driver selection requires one registration call")
        if linked and (calls[0].get("addresses") != 0 or calls[0].get("other") != 0):
            raise ValueError(f"linked bus import requires direct calls: {calls[0]['name']}")
        return calls[0]["name"]

    if serial_driver:
        direct(("uart_register_driver",), "expected one direct uart_register_driver import")
        if arch != "x86":
            names.append("uart_driver")
    if "netif_carrier" in env:
        check_carrier(arch, env["netif_carrier"], infer=True)
        helpers = {"netif_carrier_on", "netif_carrier_off", "netif_carrier_event"}
        imports = {r["name"] for r in table["imports"]} & helpers
        if not imports:
            raise ValueError("expected a direct netif_carrier helper import")
        for name in sorted(imports):
            direct((name,), f"expected a direct {name} import")
        names.append("net_device")
    if "device_refs" in env:
        check_device_refs(arch, env["device_refs"], infer=True)
        imports = {r["name"] for r in table["imports"]} & {"get_device", "put_device"}
        if not imports:
            raise ValueError("expected a direct get_device or put_device import")
        for name in sorted(imports):
            direct((name,), f"expected a direct {name} import")
        names.extend(DEVICE_REF_TYPES)
    if "dma_buffers" in env:
        check_dma_buffers(arch, env["dma_buffers"], 4096, infer=True)
        direct(("dma_alloc_attrs",), "expected a direct dma_alloc_attrs import")
        if "dma_masks" not in env:
            names.extend(("device", "scatterlist"))
    if "dma_masks" in env:
        for op in check_dma_masks(arch, env["dma_masks"], infer=True):
            direct((op,), f"expected a direct {op} import")
        names.extend(("device", "scatterlist"))
    if "pci_device" in env:
        for op in check_pci_device(arch, env["pci_device"], infer=True):
            direct((op,), f"expected a direct {op} import")
        names.extend(("pci_dev", "atomic_t"))
    if "device_name_layout" in env:
        direct(("dev_driver_string",), "expected a direct dev_driver_string import")
        names.append("device")
    if "ratelimit_layout" in env:
        direct(("___ratelimit",), "expected a direct ___ratelimit import")
        names.extend(RATELIMIT_TYPES)
    if power:
        ops = check_runtime_pm(arch, env["runtime_pm"], infer=True)
        for op in ops:
            direct((op,), f"expected a direct {op} import")
        names.extend(RUNTIME_PM_TYPES)
        if (any(op.startswith("usb_autopm_") for op in ops) or
                "usb_interface_dev" in env["runtime_pm"].get("layout", {})):
            names.append("usb_interface")
    if regulators:
        for op in check_regulator_bulk(arch, env["regulator_bulk"], infer=True):
            direct((op,), f"expected a direct {op} import")
        names.append("regulator_bulk_data")
    if urb:
        direct(("usb_alloc_urb",), "expected one direct usb_alloc_urb import")
        names.extend(URB_TYPES)
    if generic_netlink:
        direct(("genl_register_family",), "expected a direct genl_register_family import")
        if arch != "x86":
            names.extend(("genl_family", "genl_multicast_group"))
    if pv_query:
        slots = [r for r in table["imports"] if r["name"] == "pv_ops"]
        # Calls through pv_ops fields can use a PC-relative displacement
        # with an addend. The import report counts those as other references.
        if (arch != "x86_64" or len(slots) != 1 or slots[0].get("branches") != 0 or
                slots[0].get("kind") not in ("object", "unspecified") or
                not any(type(slots[0].get(k)) is int and slots[0][k] > 0
                        for k in ("addresses", "other"))):
            raise ValueError("pv_cpuid requires the x86-64 pv_ops data import")
        names.extend(("paravirt_patch_template", "pv_cpu_ops"))
    if "x86_cpu" in env:
        if arch not in ("x86", "x86_64"):
            raise ValueError("x86_cpu requires x86-64 or i386")
        direct(("x86_match_cpu",), "expected a direct x86_match_cpu import")
        if arch == "x86_64":
            names.append("x86_cpu_id")
    if "mutex_layout" in env:
        initializers = {"__mutex_init", "mutex_init_generic"}
        used = initializers.intersection(r["name"] for r in table["imports"])
        if not used:
            raise ValueError("expected a direct kernel mutex initializer import")
        for symbol in sorted(used):
            direct((symbol,), f"expected a direct {symbol} import")
        for tag in MUTEX_TYPES:
            if tag not in names:
                names.append(tag)
    if "rwsem_layout" in env:
        operations = {"__init_rwsem", "down_read", "down_write", "down_read_trylock",
                      "down_write_trylock", "down_read_killable", "down_write_killable",
                      "down_read_interruptible", "downgrade_write", "up_read", "up_write"}
        used = operations.intersection(r["name"] for r in table["imports"])
        if not used:
            raise ValueError("expected a direct __init_rwsem or rwsem operation import")
        for symbol in sorted(used):
            direct((symbol,), f"expected a direct {symbol} import")
        if arch != "x86":
            for tag in RWSEM_TYPES:
                if tag not in names:
                    names.append(tag)
    if any(r.get("events") for r in records if "trace_array" in r):
        direct(("trace_array_set_clr_event",), "expected a direct trace_array_set_clr_event import")

    if cache_args:
        direct(("__kmem_cache_create_args",), "expected a direct __kmem_cache_create_args import")
    for symbol in sorted(platform_calls | transport_calls | irq_calls):
        direct((symbol,), f"expected a direct {symbol} import")
    for key in fixed_objects:
        candidates = fixed[key]
        if not any(row["name"] in candidates and row["kind"] in ("unspecified", "function") and
                   type(row["branches"]) is int and row["branches"] > 0 for row in table["imports"]):
            raise ValueError(f"expected a direct {candidates[0]} import")
    for bus in sorted(direct_buses):
        direct((BUS_IMPORTS[bus],), f"expected a direct {bus} registration import",
               single=bus == "platform" and infer_platform)
    for key in objects:
        api, tag = DRIVER_OBJECTS[key]
        direct((api,), f"expected a direct {api} import")
        if key in ("sysfs_bin", "driver_file") and arch != "x86" and "attribute" not in names:
            names.append("attribute")
        if key == "driver_file" and arch != "x86":
            names.append("pci_driver")
            if "device_driver" not in names:
                names.append("device_driver")
        if key == "can_proto":
            names.extend(("proto_ops", "proto"))
        if tag not in names:
            names.append(tag)
    if created_class:
        direct(("class_create", "__class_create"), "expected one direct class creation import")
        names.append("class")
    if heap_class:
        direct(("class_register", "__class_register"), "expected one direct class registration import")
        if not created_class:
            names.append("class")
    if character:
        direct(("__register_chrdev",), "expected a direct character device registration import")
        if arch != "x86":
            names.append("file_operations")
    if usb_parent:
        direct(("usb_register_driver",), "expected a direct USB driver registration import")
        names.extend(("usb_driver", "device_driver"))
        if usb_child:
            direct(("driver_register",), "expected an embedded driver_register import")
            names.append("usb_serial_driver")
    if serial:
        direct(("__tty_alloc_driver",), "expected a direct TTY allocation import")
        names.extend(("tty_driver", "kref", "ktermios"))
        if "xarray_mark_shift" in env and any(r["name"] == "idr_destroy" for r in table["imports"]):
            names.append("idr")
    if hotplug:
        direct(("__cpuhp_setup_state",), "expected a direct CPU hotplug setup import")
        names.append("cpuhp_state")
    if notifier:
        direct(("bus_register_notifier",), "expected a direct bus notifier import")
        if "notifier_block" not in names:
            names.append("notifier_block")
    for bus in sorted(buses):
        legacy, member = DRIVER_OWNERS[bus]
        choices = (legacy,) if bus == "pnp" else (legacy, "__" + legacy)
        called = direct(choices, f"expected one direct {bus} registration import")
        for record in records:
            if record.get("bus") != bus:
                continue
            if "owner_is_null" in record and type(record["owner_is_null"]) is not bool:
                raise ValueError("owner_is_null requires a boolean")
            if called != legacy and ("owner_offset" in record or "owner_is_null" in record):
                raise ValueError(f"owner_offset or owner_is_null conflicts with __{legacy}")
            if arch == "x86" and called == legacy and "owner_offset" not in record:
                raise ValueError(f"i386 {bus} requires an explicit owner_offset")
        if called != legacy or arch == "x86":
            continue
        names.append(bus + "_driver")
        if member and "device_driver" not in names:
            names.append("device_driver")
    return names


def tty_layout(records, *, i386=False):
    """Identify the guest fields used by the serial driver lifecycle."""
    driver, ref, settings = (records[name] for name in ("tty_driver", "kref", "ktermios"))
    for record, size in ((ref, 4), (settings, 44)):
        if (record["kind"] != "struct" or record.get("defined") is not True or
                record["size"] != size):
            raise ValueError(f"expected a {size}-byte {record['name']} in kernel BTF")
    require_field(ref["members"], "refcount", 0, 4, "refcount_t")
    for index, name in enumerate(("c_iflag", "c_oflag", "c_cflag", "c_lflag")):
        require_field(settings["members"], name, 4 * index, 4, "tcflag_t")
    require_field(settings["members"], "c_line", 16, 1, "cc_t")
    require_field(settings["members"], "c_cc", 17, 19, "cc_t [19]")
    require_field(settings["members"], "c_ispeed", 36, 4, "speed_t")
    require_field(settings["members"], "c_ospeed", 40, 4, "speed_t")
    members = driver["members"]
    magic = any(m["name"] == "magic" for m in members)
    wide = any(m["name"] == "type" and m["size"] == 4 for m in members)
    word = 4 if i386 else 8
    # Removing magic shifts the i386 pointers. LP64 has padding after kref.
    cdevs = 8 if magic else word
    name_base = cdevs + 4 * word
    kind = name_base + 16
    termios = kind + (8 if wide else 4)
    flags = (termios + 44 + word - 1) & -word
    # Android KABI may reserve additional space after the list head.
    if not flags + 10 * word <= driver["size"] <= 256 or (wide and magic):
        raise ValueError("unsupported tty_driver size or layout in kernel BTF")
    if magic:
        require_field(members, "magic", 0, 4, "int32_t")
    require_field(members, "kref", 4 if magic else 0, 4, "struct kref")
    require_field(members, "cdevs", cdevs, word, "struct cdev **")
    require_field(members, "owner", cdevs + word, word, "struct module *")
    require_field(members, "driver_name", cdevs + 2 * word, word, "const char *")
    require_field(members, "name", cdevs + 3 * word, word, "const char *")
    require_field(members, "name_base", name_base, 4, "int32_t")
    require_field(members, "major", name_base + 4, 4, "int32_t")
    require_field(members, "minor_start", name_base + 8, 4, "int32_t")
    require_field(members, "num", name_base + 12, 4, "uint32_t")
    if wide:
        for field, offset, enumerator, value in (("type", kind, "TTY_DRIVER_TYPE_SERIAL", 2),
                                                  ("subtype", kind + 4, "SERIAL_TYPE_NORMAL", 1)):
            name = "tty_driver_" + field
            require_field(members, field, offset, 4, "enum " + name)
            enum = records.get(name, {})
            if (enum.get("kind") != "enum" or enum.get("size") != 4 or
                    [x["value"] for x in enum.get("values", []) if x["name"] == enumerator] != [value]):
                raise ValueError(f"unsupported {enumerator} in kernel BTF")
    else:
        require_field(members, "type", kind, 2, "int16_t")
        require_field(members, "subtype", kind + 2, 2, "int16_t")
    require_field(members, "init_termios", termios, 44, "struct ktermios")
    require_field(members, "flags", flags, word, "uint32_t" if i386 else "uint64_t")
    require_field(members, "ttys", flags + 3 * word, word, "struct tty_struct **")
    require_field(members, "ports", flags + 4 * word, word, "struct tty_port **")
    require_field(members, "termios", flags + 5 * word, word, "struct ktermios **")
    require_field(members, "ops", flags + 7 * word, word, "const struct tty_operations *")
    require_field(members, "tty_drivers", flags + 8 * word, 2 * word, "struct list_head")
    return ("ilp32-" if i386 else "lp64-") + ("enum" if wide else "magic" if magic else "short")


def matched_kernel_export(imports, exports, name):
    """Require one export and the CRC specified by this module, if any."""
    matches = [r for r in exports["exports"] if r["name"] == name]
    if len(matches) != 1:
        raise ValueError(f"expected a single {name} kernel export")
    versions = [r["crc"] for r in imports["versions"] if r["name"] == name]
    if versions and (len(versions) != 1 or type(versions[0]) is not int or
                     not 0 <= versions[0] <= 0xffffffff or
                     type(matches[0].get("crc")) is not int or
                     versions[0] != matches[0].get("crc")):
        raise ValueError(f"{name} export version is missing or incompatible")
    return matches[0]


def data_export_address(arch, imports, exports, name):
    """Require the same single data symbol and any requested module version."""
    if imports["arch"] != arch or exports["arch"] != arch:
        raise ValueError(f"{name} requires a matching kernel and module")
    rows = [r for r in imports["imports"] if r["name"] == name]
    if (len(rows) != 1 or rows[0]["kind"] not in ("object", "unspecified") or
            rows[0]["branches"] or not (rows[0]["addresses"] or rows[0]["other"])):
        raise ValueError(f"expected a single {name} data import")
    return int(matched_kernel_export(imports, exports, name)["addr"], 0)


def bitmap_arguments(arch, imports, exports):
    """Select _find_next_bit only for a matching, directly called export."""
    name = "_find_next_bit"
    if imports["arch"] != arch or exports["arch"] != arch:
        raise ValueError(f"{name} requires a matching kernel and module")
    rows = [r for r in imports["imports"] if r["name"] == name]
    if (len(rows) != 1 or rows[0]["kind"] not in ("function", "unspecified") or
            type(rows[0]["branches"]) is not int or rows[0]["branches"] < 1):
        raise ValueError(f"expected a direct {name} import")
    matched_kernel_export(imports, exports, name)
    abi = exports.get("bitmap_abi")
    count = abi.get("next_bit_args") if isinstance(abi, dict) else None
    if type(count) is not int or count not in (3, 6):
        raise ValueError("no unique supported _find_next_bit definition in kernel BTF, "
                         "provide bitmap_abi.next_bit_args explicitly")
    return count


def per_cpu_template(arch, imports, exports, read_bytes):
    """Copy the linked CPU template and bind imports with known BTF sizes."""
    if imports["arch"] != arch or exports["arch"] != arch:
        raise ValueError("per_cpu requires a matching kernel and module")
    if "per_cpu_error" in exports:
        raise ValueError(f"cannot resolve per_cpu storage: {exports['per_cpu_error']}")
    template = exports.get("per_cpu")
    if not isinstance(template, dict):
        raise ValueError("expected a resolved per_cpu template from the kernel")
    address = int(template["addr"], 0)
    size = template["size"]
    if (type(size) is not int or not 0 < size <= 1 << 20 or
            not 0 <= address <= (1 << 64) - size):
        raise ValueError("invalid kernel per_cpu range")
    imported = {row["name"] for row in imports["imports"]}
    slots = {}
    for row in template["variables"]:
        name = row["name"]
        if name not in imported:
            continue
        offset, length = row["offset"], row["size"]
        if (name in slots or type(offset) is not int or type(length) is not int or
                length <= 0 or not 0 <= offset <= size - length or
                data_export_address(arch, imports, exports, name) != address + offset):
            raise ValueError(f"invalid per_cpu variable {name}")
        slots[name] = {"per_cpu_offset": offset, "size": length}
    for row in exports["exports"]:
        name = row["name"]
        if (name in imported and name not in slots and
                address <= int(row["addr"], 0) < address + size):
            raise ValueError(f"missing per_cpu variable size for {name}")
    data = read_bytes(address, size)
    if len(data) != size:
        raise ValueError("incomplete kernel per_cpu template")
    return {"size": (size + 4095) & ~4095, "bytes_hex": data.hex()}, slots


def tty_termios(arch, imports, exports, read_bytes):
    """Copy the exact exported ktermios after checking import identity and version."""
    address = data_export_address(arch, imports, exports, "tty_std_termios")
    limit = 1 << (32 if arch == "x86" else 64)
    if not 0 < address <= limit - 44 or address % 4:
        raise ValueError("invalid tty_std_termios export address")
    data = read_bytes(address, 44)
    if len(data) != 44:
        raise ValueError("expected 44 bytes of tty_std_termios")
    return {"size": 4096, "bytes_hex": data.hex()}


def driver_layouts(types, names, *, i386=False, mutex_layout=None, pernet_member=None, work_members=(),
                   pm_policy=False, device_names=False, carrier=False):
    """Check driver layouts, CPU hotplug enumerators and the owner offsets."""
    records = btf_records(types, names)
    layouts = {}
    if "cpuhp_state" in names:
        enum = records["cpuhp_state"]
        if (enum["kind"] != "enum" or enum["size"] != 4 or
                not isinstance(enum.get("values"), list)):
            raise ValueError("expected a 32-bit cpuhp_state enum in kernel BTF")
        states = {}
        for entry in enum["values"]:
            key, value = entry["name"], entry["value"]
            if (not isinstance(key, str) or not key.startswith("CPUHP_") or
                    key in states or type(value) is not int):
                raise ValueError("invalid cpuhp_state enumerator in kernel BTF")
            states[key] = value
        if states.get("CPUHP_OFFLINE") != 0 or not 0 < states.get("CPUHP_ONLINE", 0) <= 0x7fffffff:
            raise ValueError("invalid CPU hotplug state limits in kernel BTF")
        layouts["cpuhp_state"] = states

    def struct(name, alignment=8):
        record = records[name]
        size = record["size"]
        if (record["kind"] != "struct" or record.get("defined") is not True or
                type(size) is not int or not 0 < size <= 0xffffffff or size % alignment):
            raise ValueError(f"unsupported {name} layout in kernel BTF")
        return record

    def offset(record, name, width, spelling, alignment=8):
        field = [m for m in record["members"] if m["name"] == name]
        if len(field) != 1:
            raise ValueError(f"expected one {name} member in {record['name']}")
        start = field[0]["offset"]
        if type(start) is not int or start % alignment or not 0 <= start <= record["size"] - width:
            raise ValueError(f"invalid {name} offset in {record['name']}")
        # BTF can define the same C tag in separate translation units.
        # Only pointer identity is consumed here. Keep the exact disambiguated
        # tag from the type importer and require a matching pointer spelling.
        if name in ("owner", "module", "prot") and field[0]["type"] != spelling:
            tag = field[0].get("refers", "")
            base = "proto" if name == "prot" else "module"
            if not isinstance(tag, str) or not re.fullmatch(base + r"__btf_[1-9][0-9]*", tag):
                raise ValueError(f"unsupported {name} pointer in kernel BTF")
            spelling = f"struct {tag} *"
        require_field(field, name, start, width, spelling)
        return start

    if "kobject" in names:
        word = 4 if i386 else 8
        dev = struct("device", word)
        obj = struct("kobject", word)
        check_guest_refcount(records, "device")
        check_queue_struct(records, "kref", 4, [("refcount", 0, 4, "refcount_t")])
        base = offset(dev, "kobj", obj["size"], "struct kobject", word)
        start = base + offset(obj, "kref", 4, "struct kref", 4)
        if start > 65532:
            raise ValueError("device_refs refcount is outside the supported layout")
        layouts["device_refs"] = start
    if "scatterlist" in names:
        word = 4 if i386 else 8
        dev = struct("device", word)
        sg = struct("scatterlist", word)
        widths = [m["size"] for m in sg["members"] if m["name"] == "dma_address"]
        if len(widths) != 1 or type(widths[0]) is not int or widths[0] not in (4, 8):
            raise ValueError("expected one dma_address member of known width")
        offset(sg, "dma_address", widths[0], "dma_addr_t", word)
        layout = dict(dma_mask=offset(dev, "dma_mask", word, "u64 *", word),
                      coherent_dma_mask=offset(dev, "coherent_dma_mask", 8, "u64", word),
                      address_bits=widths[0] * 8)
        members = {m["name"] for m in dev["members"]}
        if "dma_skip_sync" in members:
            for name in ("dma_skip_sync", "dma_coherent"):
                if name not in members:
                    continue
                fields = [f for f in dev["members"] if f["name"] == name]
                flag = fields[0]
                pos, bit = flag.get("offset"), flag.get("bitOffset")
                if (len(fields) != 1 or flag.get("kind") != "bitfield" or flag.get("type") != "bool" or
                        flag.get("size") != 1 or flag.get("bitWidth") != 1 or
                        type(pos) is not int or not 0 <= pos < dev["size"] or
                        flag.get("storageOffset") != pos or type(bit) is not int or bit // 8 != pos):
                    raise ValueError(f"unsupported device {name} bitfield")
                layout[name + "_bit"] = bit
            if "dma_ops" in members:
                layout["dma_ops"] = offset(dev, "dma_ops", word, "const struct dma_map_ops *", word)
        dma_mask_span(layout, i386)
        layouts["dma_masks"] = layout
    if "pci_dev" in names:
        dev = struct("pci_dev", 4 if i386 else 8)
        check_queue_struct(records, "atomic_t", 4, [("counter", 0, 4, "int32_t")])
        count = offset(dev, "enable_cnt", 4, "struct atomic_t", 4)
        flags = [m for m in dev["members"] if m["name"] == "is_busmaster"]
        if len(flags) != 1:
            raise ValueError("expected one pci_dev is_busmaster flag")
        flag = flags[0]
        pos = flag.get("offset")
        bit = flag.get("bitOffset")
        if (type(pos) is not int or not 0 <= pos <= dev["size"] - 4 or
                flag.get("kind") != "bitfield" or flag.get("type") != "uint32_t" or
                flag.get("size") != 4 or flag.get("bitWidth") != 1 or
                flag.get("storageOffset") != pos or type(bit) is not int or
                not pos * 8 <= bit < pos * 8 + 32):
            raise ValueError("unsupported pci_dev is_busmaster bitfield")
        layout = dict(enable_cnt=count, is_busmaster_bit=bit)
        pci_device_span(layout)
        layouts["pci_device"] = layout
    if device_names:
        word = 4 if i386 else 8
        dev = struct("device", word)
        fields = {}
        for name, owner in DEVICE_NAME_FIELDS.items():
            if owner not in records:
                raise ValueError(f"missing {owner} from kernel BTF")
            require_field(struct(owner, word)["members"], "name", 0, word, "const char *")
            spelling = [m["type"] for m in dev["members"] if m["name"] == name]
            base = f"struct {owner} *"
            if spelling != [base] and (name == "driver" or spelling != ["const " + base]):
                raise ValueError(f"unsupported device.{name} pointer in kernel BTF")
            fields[name] = offset(dev, name, word, spelling[0], word)
        check_device_name_layout(fields, word)
        layouts["device_name_layout"] = fields

    if "ratelimit_state" in names:
        layouts["ratelimit_layout"] = ratelimit_layout(records, 4 if i386 else 8)

    if "dev_pm_info" in names:
        word_size = 4 if i386 else 8
        power = struct("dev_pm_info", word_size)
        base = offset(struct("device", word_size), "power", power["size"], "struct dev_pm_info", word_size)
        atom = struct("atomic_t", 4)
        if atom["size"] != 4:
            raise ValueError("unsupported runtime_pm atomic_t width")
        require_field(atom["members"], "counter", 0, 4, "int32_t")
        enum = records["rpm_status"]
        values = enum.get("values")
        if (enum["kind"] != "enum" or enum["size"] != 4 or not isinstance(values, list) or
                [v.get("value") for v in values if v.get("name") == "RPM_ACTIVE"] != [0] or
                [v.get("value") for v in values if v.get("name") == "RPM_SUSPENDED"] != [2]):
            raise ValueError("unsupported runtime_pm status enum")
        depth = [m for m in power["members"] if m["name"] == "disable_depth"]
        if len(depth) != 1:
            raise ValueError("expected one runtime_pm disable_depth bitfield")
        bits = depth[0]
        start = bits.get("offset")
        if (type(start) is not int or start % 4 or not 0 <= start <= power["size"] - 4 or
                bits.get("kind") != "bitfield" or bits.get("type") != "uint32_t" or
                bits.get("size") != 4 or bits.get("bitWidth") != 3 or
                bits.get("storageOffset") != start or bits.get("bitOffset") != 8 * start):
            raise ValueError("unsupported runtime_pm disable_depth layout")
        fields = {"usage_count": base + offset(power, "usage_count", 4, "struct atomic_t", 4),
                  "disable_depth": base + start,
                  "runtime_status": base + offset(power, "runtime_status", 4, "enum rpm_status", 4)}
        if any(m["name"] == "last_status" for m in power["members"]):
            fields["last_status"] = base + offset(power, "last_status", 4, "enum rpm_status", 4)
        fields["runtime_error"] = base + offset(power, "runtime_error", 4, "int32_t", 4)
        if pm_policy:
            # Android common kernels pack the bits into either a 32-bit
            # unsigned word or individual bytes of the same storage.
            for name, bit in (("runtime_auto", 7), ("use_autosuspend", 11)):
                entries = [m for m in power["members"] if m["name"] == name]
                if len(entries) != 1:
                    raise ValueError(f"expected one runtime_pm {name} bitfield")
                flag = entries[0]
                style = (flag.get("type"), flag.get("size"), flag.get("offset"))
                if (flag.get("kind") != "bitfield" or flag.get("bitWidth") != 1 or
                        flag.get("bitOffset") != start * 8 + bit or
                        flag.get("storageOffset") != flag.get("offset") or
                        style not in (("uint32_t", 4, start), ("bool", 1, start + bit // 8))):
                    raise ValueError(f"unsupported runtime_pm {name} layout")
            fields["autosuspend_delay"] = base + offset(power, "autosuspend_delay", 4, "int32_t", 4)
        if list(fields.values()) != sorted(set(fields.values())) or max(fields.values()) > 65532:
            raise ValueError("unsupported runtime_pm field order")
        if "usb_interface" in names:
            dev = struct("device", word_size)
            interface = struct("usb_interface", word_size)
            previous = max(fields.values())
            tag = usb_pm_tag(interface, "dev", "device")
            btf_records(types, [tag])
            actual = struct(tag, word_size)
            fields["usb_interface_dev"] = offset(interface, "dev", actual["size"], f"struct {tag}", word_size)
            fields["device_parent"] = offset(dev, "parent", word_size, "struct device *", word_size)
            fields["last_busy"] = base + offset(power, "last_busy", 8, "u64", word_size)
            if tag != "device":
                # The interface and its parent share the regular runtime_pm
                # offsets. Check each accessed member of the alternate tag.
                pm_tag = usb_pm_tag(actual, "power", "dev_pm_info")
                btf_records(types, [pm_tag])
                alt = struct(pm_tag, word_size)
                parent = offset(actual, "parent", word_size, f"struct {tag} *", word_size)
                start = offset(actual, "power", alt["size"], f"struct {pm_tag}", word_size)
                used = {"usage_count", "disable_depth", "runtime_status", "last_status", "runtime_error", "last_busy"}
                if pm_policy:
                    used.update(("runtime_auto", "use_autosuspend", "autosuspend_delay"))
                if (actual["size"] != dev["size"] or parent != fields["device_parent"] or
                        alt["size"] != power["size"] or start != base or
                        [m for m in alt["members"] if m["name"] in used] !=
                        [m for m in power["members"] if m["name"] in used]):
                    raise ValueError("conflicting USB runtime_pm layouts in kernel BTF")
            usb_pm_offsets(fields, word_size, previous)
        layouts["runtime_pm"] = fields

    if carrier:
        word = 4 if i386 else 8
        dev = struct("net_device", word)
        layout = {"state": offset(dev, "state", word, "uint32_t" if i386 else "uint64_t", word),
                  "reg_state": registration_offset(dev, require_field)}
        carrier_span(layout, word)
        layouts["netif_carrier"] = layout
    if "net_device" in names and (not carrier or "net_device_ops" in names):
        layouts["net_device"] = net_device_layout(struct, require_field)

    if "pernet_operations" in names:
        ops = struct("pernet_operations")
        if ops["size"] not in (64, 72):
            raise ValueError("unsupported pernet_operations size")
        members = ops["members"]
        for member, pos, width, spelling in (
                ("list", 0, 16, "struct list_head"),
                ("init", 16, 8, "int32_t (*)(struct net *)"),
                ("pre_exit", 24, 8, "void (*)(struct net *)"),
                ("exit", 32, 8, "void (*)(struct net *)"),
                ("exit_batch", 40, 8, "void (*)(struct list_head *)")):
            require_field(members, member, pos, width, spelling)
        if ops["size"] == 72:
            if any(m["name"] == "exit_rtnl" for m in members):
                require_field(members, "exit_rtnl", 48, 8, "void (*)(struct net *, struct list_head *)")
            else:
                require_field(members, "exit_batch_rtnl", 48, 8,
                              "void (*)(struct list_head *, struct list_head *)")
        const = any(m["name"] == "id" and m["type"] == "uint32_t *const" for m in members)
        require_field(members, "id", ops["size"] - 16, 8, "uint32_t *const" if const else "uint32_t *")
        require_field(members, "size", ops["size"] - 8, 8, "const size_t" if const else "size_t")

    if "pernet_operations" in names and "net_generic" in names:
        net, generic = struct("net"), struct("net_generic")
        if generic["size"] != 24:
            raise ValueError("unsupported net_generic size")
        gen = offset(net, "gen", 8, "struct net_generic *")
        if not 0 < gen <= 4088:
            raise ValueError("init_net.gen outside the imported page")

        def nested(fields, name, kind, size):
            matches = [f for f in fields if f["name"] == name and f["kind"] == kind]
            if (len(matches) != 1 or matches[0]["size"] != size or
                    matches[0]["offset"] or matches[0]["bitOffset"]):
                raise ValueError("unsupported net_generic union layout")
            return matches[0]["members"]

        union = nested(generic["members"], "", "union", 24)
        header = nested(union, "s", "struct", 24)
        require_field(header, "len", 0, 4, "uint32_t")
        require_field(header, "rcu", 8, 16, "struct callback_head")
        require_field(nested(union, "", "struct", 0), "ptr", 0, 0, "void *[0]")
        layouts["pernet_operations"] = {"gen_offset": gen}
    elif "pernet_operations" in names and "net" in names:
        net = struct("net")
        parent = offset(net, "proc_net", 8, "struct proc_dir_entry *")
        if not parent or net["size"] > 65536 or net["size"] % 8:
            raise ValueError("unsupported pernet namespace layout")
        layouts["pernet_operations"] = {"net_size": net["size"], "proc_net_offset": parent}

    if "rhashtable" in names:
        ht, params = struct("rhashtable"), struct("rhashtable_params")
        buckets, mutex, work = struct("bucket_table"), struct("mutex"), struct("work_struct")
        w, m = work["size"], mutex["size"]
        if (w not in (32, 48) or m not in (32, 48) or ht["size"] != 72 + w + m or
                params["size"] != 40 or buckets["size"] != 64 or
                any(f["name"] == "alloc_tag" for f in ht["members"])):
            raise ValueError("unsupported rhashtable layout or allocation tag")
        require_field(mutex["members"], "wait_list", 16, 16, "struct list_head")
        for member, pos, size, spelling in (
                ("tbl", 0, 8, "struct bucket_table *"), ("key_len", 8, 4, "uint32_t"),
                ("max_elems", 12, 4, "uint32_t"), ("p", 16, 40, "struct rhashtable_params"),
                ("rhlist", 56, 1, "bool"), ("run_work", 64, w, "struct work_struct"),
                ("mutex", 64 + w, m, "struct mutex"), ("lock", 64 + w + m, 4, "spinlock_t"),
                ("nelems", 68 + w + m, 4, "struct atomic_t")):
            require_field(ht["members"], member, pos, size, spelling)
        for member, pos, size, spelling in (
                ("nelem_hint", 0, 2, "u16"), ("key_len", 2, 2, "u16"),
                ("key_offset", 4, 2, "u16"), ("head_offset", 6, 2, "u16"),
                ("max_size", 8, 4, "uint32_t"), ("min_size", 12, 2, "u16"),
                ("automatic_shrinking", 14, 1, "bool"), ("hashfn", 16, 8, "rht_hashfn_t"),
                ("obj_hashfn", 24, 8, "rht_obj_hashfn_t"), ("obj_cmpfn", 32, 8, "rht_obj_cmpfn_t")):
            require_field(params["members"], member, pos, size, spelling)
        for member, pos, size, spelling in (
                ("size", 0, 4, "uint32_t"), ("nest", 4, 4, "uint32_t"),
                ("hash_rnd", 8, 4, "u32"), ("walkers", 16, 16, "struct list_head"),
                ("future_tbl", 48, 8, "struct bucket_table *"),
                ("buckets", 64, 0, "struct rhash_lock_head *[0]")):
            require_field(buckets["members"], member, pos, size, spelling)
        layouts["rhashtable"] = {"work_size": w}

    if "bus_type" in names:
        struct("bus_type")
        device = struct("device_driver")
        members = device["members"]
        require_field(members, "name", 0, 8, "const char *")
        bus = [m["type"] for m in members if m["name"] == "bus"]
        if bus not in (["struct bus_type *"], ["const struct bus_type *"]):
            raise ValueError("unsupported device_driver bus pointer")
        require_field(members, "bus", 8, 8, bus[0])
        if offset(device, "owner", 8, "struct module *") != 16:
            raise ValueError("unsupported device_driver owner offset")

    if "platform_driver" in names:
        driver, device = struct("platform_driver"), struct("device_driver")
        offset(driver, "driver", device["size"], "struct device_driver")
        require_field(device["members"], "name", 0, 8, "const char *")
        offset(device, "owner", 8, "struct module *")

    if "pv_cpu_ops" in names:
        table = struct("paravirt_patch_template")
        cpu = struct("pv_cpu_ops")
        signature = "void (*)(uint32_t *, uint32_t *, uint32_t *, uint32_t *)"
        slot = offset(table, "cpu", cpu["size"], "struct pv_cpu_ops") + offset(cpu, "cpuid", 8, signature)
        if not 8 <= slot <= 4088:
            raise ValueError("unsupported pv_ops.cpu.cpuid offset in kernel BTF")
        layouts["pv_ops_offset"] = slot

    if "uart_driver" in names:
        driver = struct("uart_driver")
        if driver["size"] not in (64, 72) or offset(driver, "owner", 8, "struct module *"):
            raise ValueError("unsupported LP64 uart_driver layout")
        members = driver["members"]
        for key, pos in (("driver_name", 8), ("dev_name", 16)):
            require_field(members, key, pos, 8, "const char *")
        for index, key in enumerate(("major", "minor", "nr")):
            require_field(members, key, 24 + 4 * index, 4, "int32_t")
        require_field(members, "cons", 40, 8, "struct console *")
        require_field(members, "state", 48, 8, "struct uart_state *")
        require_field(members, "tty_driver", 56, 8, "struct tty_driver *")

    if "regulator_bulk_data" in names:
        word = 4 if i386 else 8
        bulk = struct("regulator_bulk_data", word)
        # The CLI also emits interior and tail padding on LP64.
        members = [m for m in bulk["members"] if m["kind"] != "padding"]
        require_field(members, "supply", 0, word, "const char *")
        # Older descriptors have no initial load. The two four-field ABIs
        # share a size on i386, so check every field, including the order.
        variants = ((3 * word, word, None, 2 * word),
                    (4 * word, 2 * word, word, 3 * word),
                    (2 * word + 8, word, 2 * word, 2 * word + 4))
        consumer = offset(bulk, "consumer", word, "struct regulator *", word)
        for layout, (size, pos, load, status) in zip(REGULATOR_LAYOUTS, variants):
            if (bulk["size"] != size or consumer != pos or
                    len(members) != (3 if load is None else 4)):
                continue
            require_field(members, "ret", status, 4, "int32_t")
            if load is not None:
                require_field(members, "init_load_uA", load, 4, "int32_t")
            layouts["regulator_bulk"] = layout
            break
        else:
            raise ValueError("unsupported regulator_bulk_data layout for the guest ABI")

    if "urb" in names:
        word = 4 if i386 else 8
        urb = struct("urb", word)
        ref = records["kref"]
        packets = struct("usb_iso_packet_descriptor")
        if (urb["size"] not in urb_sizes(i386) or packets["size"] != 16 or
                ref["kind"] != "struct" or ref.get("defined") is not True or ref["size"] != 4):
            raise ValueError("unsupported urb layout for the guest ABI")
        require_field(ref["members"], "refcount", 0, 4, "refcount_t")
        require_field(urb["members"], "kref", 0, 4, "struct kref")
        require_field(urb["members"], "urb_list", 16 + word, 2 * word, "struct list_head")
        require_field(urb["members"], "anchor_list", 16 + 3 * word, 2 * word, "struct list_head")
        require_field(urb["members"], "iso_frame_desc", urb["size"], 0,
                      "struct usb_iso_packet_descriptor [0]")
        layouts["usb_urb_size"] = urb["size"]

    if "genl_family" in names:
        family = struct("genl_family")
        owner = offset(family, "module", 8, "struct module *")
        # Match both the symbol extent and the owner offset. Two common
        # 104-byte family records have different multicast and owner fields.
        formats = {(104, 88): (8, 0, (16, 17)), (104, 96): (8, 0, (17,)),
                   (112, 96): (8, 0, (17,)), (120, 96): (4, 104, (18,)),
                   (160, 112): (4, 144, (17,)), (168, 112): (4, 144, (17,))}
        fmt = formats.get((family["size"], owner))
        if fmt is None:
            raise ValueError("unsupported genl_family layout in kernel BTF")
        name, ident, strides = fmt
        members = family["members"]
        require_field(members, "name", name, 16, "char [16]")
        require_field(members, "version", name + 16, 4, "uint32_t")
        require_field(members, "id", ident, 4, "int32_t")
        require_field(members, "mcgrp_offset", ident + 4 if ident else 32, 4, "uint32_t")
        require_field(members, "n_mcgrps", 39 if name == 8 else 32, 1, "u8")
        require_field(members, "mcgrps", owner - 8, 8, "const struct genl_multicast_group *")
        if owner == 112:
            require_field(members, "sock_priv_size", 120, 8, "size_t")
        group = records["genl_multicast_group"]
        if (group["kind"] != "struct" or group.get("defined") is not True or
                type(group["size"]) is not int or group["size"] not in strides):
            raise ValueError("unsupported genl_multicast_group in kernel BTF")
        require_field(group["members"], "name", 0, 16, "char [16]")
        layouts["genl_family"] = {"module_offset": owner, "group_size": group["size"]}

    if "rwlock_t" in names:
        check_qrwlock(btf_records(types, RWLOCK_TYPES))
        layouts["rwlock_layout"] = "qrwlock"

    # An rhashtable alone only consumes the size of its embedded mutex.
    # Require the lock fields when the caller selects an initializer.
    if mutex_layout is not None:
        word = 4 if mutex_layout == "ilp32-osq" else 8
        mutex = struct("mutex", word)
        if mutex["size"] not in ((20,) if word == 4 else (32, 48)):
            raise ValueError("unsupported mutex layout in kernel BTF")
        members = mutex["members"]
        require_field(members, "owner", 0, word, "atomic_long_t")
        require_field(members, "wait_lock", word, 4, "raw_spinlock_t")
        require_field(members, "osq", word + 4, 4, "struct optimistic_spin_queue")
        require_field(members, "wait_list", word + 8, 2 * word, "struct list_head")
        if mutex["size"] == 48:
            require_field(members, "android_oem_data1", 32, 16, "u64 [2]")
        layouts["mutex"] = mutex["size"]
    if "rw_semaphore" in names:
        word = 4 if i386 else 8
        sem = struct("rw_semaphore", word)
        if sem["size"] not in ((24,) if i386 else (40, 64)):
            raise ValueError("unsupported rw_semaphore layout in kernel BTF")
        members = sem["members"]
        require_field(members, "count", 0, word, "atomic_long_t")
        require_field(members, "owner", word, word, "atomic_long_t")
        require_field(members, "osq", 2 * word, 4, "struct optimistic_spin_queue")
        require_field(members, "wait_lock", 2 * word + 4, 4, "raw_spinlock_t")
        require_field(members, "wait_list", 2 * word + 8, 2 * word, "struct list_head")
        if sem["size"] == 64:
            require_field(members, "android_vendor_data1", 40, 8, "u64")
            require_field(members, "android_oem_data1", 48, 16, "u64 [2]")
        layouts["rw_semaphore"] = sem["size"]
    if "rw_semaphore" in names or mutex_layout is not None:
        for tag, name, spelling in (("optimistic_spin_queue", "tail", "struct atomic_t"),
                                    ("raw_spinlock", "raw_lock", "arch_spinlock_t")):
            lock = records[tag]
            if (lock["kind"] != "struct" or lock.get("defined") is not True or
                    lock["size"] != 4):
                raise ValueError(f"unsupported {tag} in mutex or rw_semaphore")
            require_field(lock["members"], name, 0, 4, spelling)
    if "x86_cpu_id" in names:
        cpu = struct("x86_cpu_id")
        members = cpu["members"]
        base = ("vendor", "family", "model", "steppings", "feature")
        for i, field in enumerate(base):
            require_field(members, field, 2 * i, 2, "uint16_t")
        require_field(members, "driver_data", 16, 8, "kernel_ulong_t")
        fields = {m["name"] for m in members if m["name"]} - {*base, "driver_data"}
        if cpu["size"] != 24 or fields not in (
                set(), {"flags"}, {"flags", "type"}, {"flags", "type", "platform_mask"}):
            raise ValueError("unsupported x86_cpu_id layout in kernel BTF")
        layout = "legacy"
        if "flags" in fields:
            require_field(members, "flags", 10, 2, "uint16_t")
            layout = "flags"
        if "type" in fields:
            platform = "platform_mask" in fields
            if platform:
                require_field(members, "platform_mask", 12, 1, "uint8_t")
            require_field(members, "type", 13 if platform else 12, 1, "uint8_t")
            layout = "platform" if platform else "typed"
        layouts["x86_cpu_id"] = layout
    if "kmem_cache_args" in names:
        args = struct("kmem_cache_args")
        size, fields = args["size"], args["members"]
        if size not in (32, 40):
            raise ValueError("unsupported kmem_cache_args size")
        for index, name in enumerate(("align", "useroffset", "usersize", "freeptr_offset")):
            require_field(fields, name, 4 * index, 4, "uint32_t")
        require_field(fields, "use_freeptr_offset", 16, 1, "bool")
        require_field(fields, "ctor", 24, 8, "void (*)(void *)")
        if size == 40:
            require_field(fields, "sheaf_capacity", 32, 4, "uint32_t")
        layouts["kmem_cache_args"] = size

    if "notifier_block" in names:
        block = struct("notifier_block")
        if block["size"] != 24:
            raise ValueError("expected a 24-byte LP64 notifier_block")
        require_field(block["members"], "notifier_call", 0, 8, "notifier_fn_t")
        require_field(block["members"], "next", 8, 8, "struct notifier_block *")
        require_field(block["members"], "priority", 16, 4, "int32_t")

    if "proto" in names:
        transport = struct("proto")
        size = transport["size"]
        if (size not in (416, 432, 448, 456, 464) or
                offset(transport, "owner", 8, "struct module *") != size - 64):
            raise ValueError("unsupported proto size or owner offset")
        require_field(transport["members"], "name", size - 56, 32, "char [32]")
        obj_size = 336 if size == 456 else size - 112
        require_field(transport["members"], "obj_size", obj_size, 4, "uint32_t")

    if "can_proto" in names:
        can = struct("can_proto")
        if can["size"] != 24 or offset(can, "prot", 8, "struct proto *") != 16:
            raise ValueError("unsupported can_proto size or prot offset")
        require_field(can["members"], "type", 0, 4, "int32_t")
        require_field(can["members"], "protocol", 4, 4, "int32_t")
        require_field(can["members"], "ops", 8, 8, "const struct proto_ops *")
        ops = struct("proto_ops")
        if ops["size"] not in (224, 240, 256, 264):
            raise ValueError("unsupported proto_ops size")
        require_field(ops["members"], "family", 0, 4, "int32_t")

    if "packet_type" in names:
        packet = struct("packet_type")
        if packet["size"] not in (72, 104):
            raise ValueError("unsupported packet_type size")
        require_field(packet["members"], "type", 0, 2, "uint16_t")
        require_field(packet["members"], "dev", 8, 8, "struct net_device *")
        require_field(packet["members"], "func", 16, 8,
                      "int32_t (*)(struct sk_buff *, struct net_device *, struct packet_type *, "
                      "struct net_device *)")

    if "ts_ops" in names:
        ops = struct("ts_ops")
        if ops["size"] != 72:
            raise ValueError("unsupported ts_ops size")
        fields = ops["members"]
        require_field(fields, "name", 0, 8, "const char *")
        require_field(fields, "init", 8, 8,
                      "struct ts_config *(*)(const void *, uint32_t, gfp_t, int32_t)")
        require_field(fields, "find", 16, 8,
                      "uint32_t (*)(struct ts_config *, struct ts_state *)")
        require_field(fields, "destroy", 24, 8, "void (*)(struct ts_config *)")
        require_field(fields, "get_pattern", 32, 8, "void *(*)(struct ts_config *)")
        require_field(fields, "get_pattern_len", 40, 8, "uint32_t (*)(struct ts_config *)")
        require_field(fields, "owner", 48, 8, "struct module *")
        require_field(fields, "list", 56, 16, "struct list_head")

    if "net_proto_family" in names:
        family = struct("net_proto_family")
        if family["size"] != 24 or offset(family, "owner", 8, "struct module *") != 16:
            raise ValueError("unsupported net_proto_family size or owner offset")
        require_field(family["members"], "family", 0, 4, "int32_t")
        require_field(family["members"], "create", 8, 8,
                      "int32_t (*)(struct net *, struct socket *, int32_t, int32_t)")

    if "p9_trans_module" in names:
        transport = struct("p9_trans_module")
        owner = {96: 32, 104: 40}.get(transport["size"])
        if owner is None or offset(transport, "owner", 8, "struct module *") != owner:
            raise ValueError("unsupported p9_trans_module size or owner offset")
        fields = transport["members"]
        require_field(fields, "name", 16, 8, "char *")
        # Older GKI and newer kernels can use the same table size but
        # different create prototypes. The callback is never invoked.
        context = "int32_t (*)(struct p9_client *, struct fs_context *)"
        legacy = "int32_t (*)(struct p9_client *, const char *, char *)"
        signature = context if any(m["name"] == "create" and m["type"] == context
                                   for m in fields) else legacy
        require_field(fields, "create", owner + 8, 8, signature)

    if "bin_attribute" in names or "driver_attribute" in names:
        attr = struct("attribute")
        prefix = attr["size"]
        require_field(attr["members"], "name", 0, 8, "const char *")
        require_field(attr["members"], "mode", 8, 2, "umode_t")

    if "driver_attribute" in names:
        file = struct("driver_attribute")
        if prefix not in (16, 40) or file["size"] != prefix + 16:
            raise ValueError("unsupported driver_attribute size")
        fields = file["members"]
        require_field(fields, "attr", 0, prefix, "struct attribute")
        require_field(fields, "show", prefix, 8, "ssize_t (*)(struct device_driver *, char *)")
        require_field(fields, "store", prefix+8, 8,
                      "ssize_t (*)(struct device_driver *, const char *, size_t)")
        pci, device = struct("pci_driver"), struct("device_driver")
        start = offset(pci, "driver", device["size"], "struct device_driver")
        if not start:
            raise ValueError("invalid pci_driver.driver offset")
        layouts["driver_file"] = {"device_driver_offset": start}

    if "bin_attribute" in names:
        binary = struct("bin_attribute")
        size = binary["size"]
        if size not in {16: (56, 64, 72), 40: (88, 96)}.get(prefix, ()):
            raise ValueError("unsupported attribute or bin_attribute size")
        fields = binary["members"]
        require_field(fields, "attr", 0, prefix, "struct attribute")
        require_field(fields, "size", prefix, 8, "size_t")
        require_field(fields, "private", prefix + 8, 8, "void *")
        prototype = ("ssize_t (*)(struct file *, struct kobject *, "
                     "struct bin_attribute *, char *, loff_t, size_t)")
        const = prototype.replace("struct bin_attribute", "const struct bin_attribute")
        if any(m["name"] == "read" and m["type"] == const for m in fields):
            prototype = const
        require_field(fields, "read", 32 if size == 56 else prefix + 24, 8, prototype)

    if "file_operations" in names:
        ops = struct("file_operations")
        require_field(ops["members"], "owner", 0, 8, "struct module *")

    if "class" in names:
        device_class = struct("class")
        size = device_class["size"]
        if size not in (96, 120, 128, 152):
            raise ValueError("unsupported LP64 device class size")
        fields = device_class["members"]
        require_field(fields, "name", 0, 8, "const char *")
        if size in (120, 152):
            require_field(fields, "owner", 8, 8, "struct module *")
            require_field(fields, "dev_groups", 24, 8, "const struct attribute_group **")
            require_field(fields, "dev_kobj", 32, 8, "struct kobject *")
            require_field(fields, "class_release", 56, 8, "void (*)(struct class *)")
            require_field(fields, "p", 112, 8, "struct subsys_private *")
        else:
            require_field(fields, "dev_groups", 16, 8, "const struct attribute_group **")
            require_field(fields, "class_release", 40, 8, "void (*)(const struct class *)")
        layouts["class_create"] = {"class_size": size}

    if "usb_driver" in names:
        word = 4 if i386 else 8
        usb, device = struct("usb_driver", word), struct("device_driver", word)
        require_field(usb["members"], "name", 0, word, "const char *")
        require_field(device["members"], "name", 0, word, "const char *")
        bus_type = ("const struct bus_type *" if any(
            m["name"] == "bus" and m["type"] == "const struct bus_type *"
            for m in device["members"]) else "struct bus_type *")
        require_field(device["members"], "bus", word, word, bus_type)
        require_field(device["members"], "owner", 2 * word, word, "struct module *")
        if any(m["name"] == "drvwrap" for m in usb["members"]):
            if "usbdrv_wrap" not in records:
                raise ValueError("missing usbdrv_wrap in kernel BTF")
            wrap = struct("usbdrv_wrap", word)
            start = offset(usb, "drvwrap", wrap["size"], "struct usbdrv_wrap", word)
            start += offset(wrap, "driver", device["size"], "struct device_driver", word)
        else:
            start = offset(usb, "driver", device["size"], "struct device_driver", word)
        if start < word or device["size"] < 3 * word:
            raise ValueError("unsupported USB device_driver prefix in kernel BTF")
        layouts["usb_heap"] = {"size": usb["size"], "driver_offset": start}
        if "usb_serial_driver" in names:
            child = struct("usb_serial_driver", word)
            embedded = offset(child, "driver", device["size"], "struct device_driver", word)
            parent = offset(child, "usb_driver", word, "struct usb_driver *", word)
            if not embedded or parent < embedded + device["size"]:
                raise ValueError("unsupported USB serial driver links in kernel BTF")
            layouts["usb_serial_driver"] = {"driver_offset": embedded,
                                             "usb_driver_offset": parent}
    if "tty_driver" in names:
        struct("tty_driver", 4 if i386 else 8)
        layouts["tty_driver"] = tty_layout(records, i386=i386)
    if "idr" in names:
        idr = struct("idr", 4 if i386 else 8)
        tree_size = 12 if i386 else 16
        if idr["size"] != tree_size + 8:
            raise ValueError(f"expected a {tree_size + 8}-byte IDR with a four-byte lock")
        require_field(idr["members"], "idr_rt", 0, tree_size, "struct xarray")
        require_field(idr["members"], "idr_base", tree_size, 4, "uint32_t")
        require_field(idr["members"], "idr_next", tree_size + 4, 4, "uint32_t")
    if "xarray" in names:
        array, ida = struct("xarray"), struct("ida")
        if array["size"] != 16 or ida["size"] != 16:
            raise ValueError("expected LP64 XArray and IDA with a four-byte lock")
        require_field(ida["members"], "xa", 0, 16, "struct xarray")
        require_field(array["members"], "xa_lock", 0, 4, "spinlock_t")
        require_field(array["members"], "xa_flags", 4, 4, "gfp_t")
        require_field(array["members"], "xa_head", 8, 8, "void *")
        layouts["spinlock_layout"] = queue_layout(types)
    if "irq_domain_ops" in names:
        ops = struct("irq_domain_ops")
        if ops["size"] not in (80, 88):
            raise ValueError("unsupported irq_domain_ops layout")
        require_field(ops["members"], "alloc", 40, 8,
                      "int32_t (*)(struct irq_domain *, uint32_t, uint32_t, void *)")
        require_field(ops["members"], "free", 48, 8,
                      "void (*)(struct irq_domain *, uint32_t, uint32_t)")
        require_field(ops["members"], "activate", 56, 8,
                      "int32_t (*)(struct irq_domain *, struct irq_data *, bool)")
        if ops["size"] == 88:
            require_field(ops["members"], "get_fwspec_info", 80, 8,
                          "int32_t (*)(struct irq_fwspec *, struct irq_fwspec_info *)")
        layouts["irq_domain_ops"] = ops["size"]

    if "timer_list" in names:
        word = 4 if i386 else 8
        timer, links = struct("timer_list", word), struct("hlist_node", word)
        if links["size"] != 2 * word or timer["size"] not in ((20,) if i386 else (40, 56)):
            raise ValueError("unsupported timer_list or hlist_node size")
        require_field(links["members"], "next", 0, word, "struct hlist_node *")
        require_field(links["members"], "pprev", word, word, "struct hlist_node **")
        fields = timer["members"]
        require_field(fields, "entry", 0, 2 * word, "struct hlist_node")
        require_field(fields, "expires", 2 * word, word, "uint32_t" if i386 else "uint64_t")
        require_field(fields, "function", 3 * word, word, "void (*)(struct timer_list *)")
        require_field(fields, "flags", 4 * word, 4, "u32")
        if timer["size"] == 56:
            require_field(fields, "android_kabi_reserved1", 40, 8, "u64")
            require_field(fields, "android_kabi_reserved2", 48, 8, "u64")
        layouts["timer_list"] = timer["size"]
        if pernet_member:
            if "net_size" not in layouts.get("pernet_operations", {}):
                raise ValueError("pernet_member requires a pernet namespace layout")
            outer, _, leaf = pernet_member.rpartition(".")
            container, base = struct("net"), 0
            if outer:
                tag = pernet_timer_container(container, outer)
                child = struct(tag)
                base = offset(container, outer, child["size"], f"struct {tag}")
                container = child
            start = base + offset(container, leaf, timer["size"], "struct timer_list")
            layouts["pernet_timers"] = {pernet_member: start}

    if mutex_layout is not None or any(t in names for t in ("work_struct", "rw_semaphore", "pernet_operations")):
        word = 4 if i386 or mutex_layout == "ilp32-osq" else 8
        links = struct("list_head", word)
        if links["size"] != 2 * word:
            raise ValueError("unsupported list_head size")
        require_field(links["members"], "next", 0, word, "struct list_head *")
        require_field(links["members"], "prev", word, word, "struct list_head *")
    if "work_struct" in names:
        work = struct("work_struct", word)
        if work["size"] < 4 * word or (i386 and work["size"] != 16):
            raise ValueError("unsupported work_struct size")
        require_field(work["members"], "data", 0, word, "atomic_long_t")
        require_field(work["members"], "entry", word, 2 * word, "struct list_head")
        require_field(work["members"], "func", 3 * word, word, "work_func_t")
    if "delayed_work" in names:
        delayed = struct("delayed_work", word)
        work_size, timer_size = work["size"], layouts["timer_list"]
        size = delayed["size"]
        allowed = ((16, 20, 44),) if i386 else ((32, 40, 88), (32, 40, 104), (48, 56, 136))
        if (work_size, timer_size, size) not in allowed:
            raise ValueError("unsupported delayed_work layout in kernel BTF")
        target = work_size + timer_size
        fields = delayed["members"]
        require_field(fields, "work", 0, work_size, "struct work_struct")
        require_field(fields, "timer", work_size, timer_size, "struct timer_list")
        require_field(fields, "wq", target, word, "struct workqueue_struct *")
        require_field(fields, "cpu", target + word, 4, "int32_t")
        for i in (1, 2):
            if work_size == 48:
                require_field(work["members"], f"android_kabi_reserved{i}", 24 + i * 8, 8, "u64")
            if size in (104, 136):
                prefix = "__kabi" if size == 104 else "android_kabi"
                require_field(fields, f"{prefix}_reserved{i}", target + 8 + i * 8, 8, "u64")
        members = {}
        for tag, field in work_members:
            owner = struct(tag, word)
            start = offset(owner, field, size, "struct delayed_work", word)
            members[tag, field] = {"size": owner["size"], "offset": start}
        layouts["delayed_work"] = {"size": size, "members": members}
    for bus, (_, member) in DRIVER_OWNERS.items():
        if bus + "_driver" not in names:
            continue
        driver = struct(bus + "_driver")
        start = 0
        if member:
            embedded = struct("device_driver")
            start = offset(driver, member, embedded["size"], "struct device_driver")
            driver = embedded
        owner = start + offset(driver, "owner", 8, "struct module *")
        if not owner:
            raise ValueError(f"invalid {bus} owner offset")
        layouts[bus] = owner
    return layouts


def prepare_hotplug(record, states):
    """Resolve a state inside the selected kernel's bounds, including dynamic ranges."""
    if "multi_instance" in record and type(record["multi_instance"]) is not bool:
        raise ValueError("CPU hotplug multi_instance requires a boolean")
    value = record.get("state")
    if isinstance(value, str):
        value = states.get(value)
    if (type(value) is not int or value not in states.values() or
            not 0 < value < states["CPUHP_ONLINE"]):
        raise ValueError("expected a CPU hotplug state defined by the target kernel")
    record["state"] = value
    dynamic = [key for key in ("CPUHP_AP_ONLINE_DYN", "CPUHP_BP_PREPARE_DYN")
               if states.get(key) == value]
    if not dynamic:
        if any(field in record for field in ("dynamic_end", "assigned_state", "assigned_offset")):
            raise ValueError("static CPU hotplug state with a dynamic assignment")
        return
    end = states.get(dynamic[0] + "_END")
    if (len(dynamic) != 1 or end is None or not value <= end < states["CPUHP_ONLINE"] or
            ("dynamic_end" in record and
             (type(record["dynamic_end"]) is not int or record["dynamic_end"] != end))):
        raise ValueError("invalid or conflicting CPU hotplug dynamic range")
    record["dynamic_end"] = end
    if "assigned_offset" in record:
        offset = record.pop("assigned_offset")
        if type(offset) is not int or "assigned_state" in record:
            raise ValueError("expected only one CPU hotplug assignment")
        record["assigned_state"] = value + offset
    assigned = record.get("assigned_state")
    if record.get("errno") == 0:
        if type(assigned) is not int or not value <= assigned <= end:
            raise ValueError("expected an assignment inside the CPU hotplug dynamic range")
    elif "assigned_state" in record:
        raise ValueError("assigned_state requires successful CPU hotplug registration")


RWLOCK_TYPES = ("rwlock_t", "arch_rwlock_t", "qrwlock", "atomic_t", "arch_spinlock_t", "qspinlock")


def queue_fields(record):
    # Lock words and list links can be nested in anonymous records.
    for member in record["members"]:
        if member["name"]:
            yield member
        elif (member["kind"] in ("union", "struct") and
              member["offset"] == member["bitOffset"] == 0):
            yield from queue_fields(member)


def check_queue_struct(records, name, size, expected):
    record = records[name]
    if (record["kind"] != "struct" or record.get("defined") is not True or
            record["size"] != size):
        raise ValueError(f"unsupported {name} layout for kernel queues")
    members = list(queue_fields(record))
    for spec in expected:
        require_field(members, *spec)


def check_lock_alias(record, target, size):
    if (record["kind"] != "typedef" or record["size"] != size or
            record["target"] != "struct " + target):
        raise ValueError(f"unsupported {record['name']} for kernel queues")


def check_qspinlock(records):
    check_lock_alias(records["arch_spinlock_t"], "qspinlock", 4)
    check_queue_struct(records, "qspinlock", 4, [("locked", 0, 1, "u8"), ("pending", 1, 1, "u8"),
                                                  ("tail", 2, 2, "u16")])


def check_qrwlock(records):
    tag = "rwlock_t"
    if records[tag]["kind"] == "typedef":
        check_lock_alias(records[tag], "rwlock", 8)
        tag = "rwlock"
        if tag not in records:
            raise ValueError("missing rwlock from kernel BTF")
    check_queue_struct(records, tag, 8, [("raw_lock", 0, 8, "arch_rwlock_t")])
    check_lock_alias(records["arch_rwlock_t"], "qrwlock", 8)
    check_queue_struct(records, "qrwlock", 8, [("cnts", 0, 4, "struct atomic_t"),
                                               ("wlocked", 0, 1, "u8"),
                                               ("wait_lock", 4, 4, "arch_spinlock_t")])
    check_queue_struct(records, "atomic_t", 4, [("counter", 0, 4, "int32_t")])
    check_qspinlock(records)


def queue_layout(types, *, skb=False, wait=False, completion=False, arch="x86_64"):
    """Validate guest list layouts and the lock typedef chains in BTF."""
    word = 4 if arch == "x86" else 8
    records = btf_records(types, queue_types(skb, wait, completion))

    def check(name, size, expected):
        check_queue_struct(records, name, size, expected)

    aliases = [("spinlock_t", "spinlock")]
    if skb:
        links = [("next", 0, word, "struct sk_buff *"), ("prev", word, word, "struct sk_buff *")]
        size = records["sk_buff"]["size"]
        if type(size) is not int or size < 2 * word or size % word:
            raise ValueError("invalid sk_buff size for skb queues")
        check("sk_buff", size, links)
        check("sk_buff_head", 2 * word + 8, links + [
            ("qlen", 2 * word, 4, "uint32_t"), ("lock", 2 * word + 4, 4, "spinlock_t")])
    if wait:
        check("wait_queue_head", 3 * word, [
            ("lock", 0, 4, "spinlock_t"), ("head", word, 2 * word, "struct list_head")])
        check("wait_queue_entry", 5 * word, [
            ("flags", 0, 4, "uint32_t"), ("private", word, word, "void *"),
            ("func", 2 * word, word, "wait_queue_func_t"),
            ("entry", 3 * word, 2 * word, "struct list_head")])
    if completion:
        check("completion", 4 * word, [
            ("done", 0, 4, "uint32_t"), ("wait", word, 3 * word, "struct swait_queue_head")])
    if wait or completion:
        aliases.append(("raw_spinlock_t", "raw_spinlock"))
        check("swait_queue_head", 3 * word, [
            ("lock", 0, 4, "raw_spinlock_t"), ("task_list", word, 2 * word, "struct list_head")])
        check("list_head", 2 * word, [
            ("next", 0, word, "struct list_head *"), ("prev", word, word, "struct list_head *")])
    for name, target in aliases:
        check_lock_alias(records[name], target, 4)
    check("spinlock", 4, [("rlock", 0, 4, "struct raw_spinlock")])
    check("raw_spinlock", 4, [("raw_lock", 0, 4, "arch_spinlock_t")])
    check_qspinlock(records)
    return "qspinlock"


def arm64_preempt_layout(types):
    """Check the nested arm64 preempt union and return its offset within the task."""
    records = btf_records(types, ("task_struct", "thread_info"))
    task = records["task_struct"]
    info = records["thread_info"]
    for record in (task, info):
        if (record["kind"] != "struct" or record.get("defined") is not True or
                type(record["size"]) is not int or not 0 < record["size"] <= 65536):
            raise ValueError("invalid arm64 " + record["name"] + " layout")
    require_field(task["members"], "thread_info", 0, info["size"], "struct thread_info")
    # Nested offsets in the type report are relative to the outer record.
    candidates = [u for u in info["members"] if u["kind"] == "union" and not u["name"]
                  and any(m["name"] == "preempt_count" for m in u["members"])]
    if len(candidates) != 1 or info["size"] > task["size"]:
        raise ValueError("expected one thread_info.preempt_count union")
    union = candidates[0]
    offset = union["offset"]
    if (type(offset) is not int or offset < 0 or offset % 8 or offset + 8 > info["size"] or
            union["bitOffset"] != offset * 8 or union["size"] != 8):
        raise ValueError("invalid thread_info.preempt_count offset")
    require_field(union["members"], "preempt_count", offset, 8, "u64")
    parts = [m for m in union["members"] if m["name"] == "preempt" and m["kind"] == "struct"]
    if (len(parts) != 1 or parts[0]["size"] != 8 or parts[0]["offset"] != offset or
            parts[0]["bitOffset"] != offset * 8):
        raise ValueError("invalid thread_info.preempt layout")
    require_field(parts[0]["members"], "count", offset, 4, "u32")
    require_field(parts[0]["members"], "need_resched", offset + 4, 4, "u32")
    return task, offset


def arm64_task(types, current):
    """Create an arm64 PREEMPT_ENABLED task prefix using the observed offsets."""
    task, offset = arm64_preempt_layout(types)
    if not isinstance(current, dict) or set(current) - {"size", "bytes_hex"}:
        raise ValueError("invalid current_task fields")
    # Supervisor mappings use 4 KiB units, independently of the kernel page size.
    size = current.get("size", (task["size"] + 4095) & ~4095)
    if type(size) is not int or size % 4096 or not task["size"] <= size <= 65536:
        raise ValueError("current_task.size must cover task_struct in whole 4 KiB pages")
    text = current.get("bytes_hex", "")
    if (not isinstance(text, str) or len(text) > 2 * size or len(text) % 2 or
            not re.fullmatch(r"[0-9A-Fa-f]*", text)):
        raise ValueError("invalid current_task.bytes_hex")
    data = bytes.fromhex(text)
    # arch/arm64/include/asm/preempt.h defines PREEMPT_ENABLED as BIT(32).
    enabled = (1 << 32).to_bytes(8, "little")
    if not enabled.startswith(data[offset:offset + 8]):
        raise ValueError("current_task.bytes_hex conflicts with PREEMPT_ENABLED")
    prefix = bytes(offset) + enabled
    return {"size": size, "bytes_hex": text + prefix[len(data):].hex()}


def read_kernel_types(cli, path, timeout, names, module=None):
    kernel = path.resolve(strict=True)
    target = module.resolve(strict=True) if module else kernel
    pairing = ["--btf-base=" + str(kernel)] if module else []
    result = subprocess.run([cli, "types", "--no-debug", "--json", "--layout", *pairing,
                             *("--type=" + name for name in names), target],
                            capture_output=True, timeout=timeout)
    if result.returncode:
        reason = result.stderr[-2048:].decode(errors="replace").strip()
        raise ValueError(f"cannot read {', '.join(names)} from {target}: {reason}")
    records = json.loads(result.stdout)
    if (not isinstance(records, list) or len(records) != len(names) or
            {record["name"] for record in records} != set(names)):
        raise ValueError("expected a unique BTF layout for " + ", ".join(names))
    return records


def declare_import_addresses(env, arch, table):
    """Declare exact symbol identities without supplying any code or data."""
    for key in ("import_kinds", "import_data"):
        if key in env and (not isinstance(env[key], dict) or not env[key]):
            raise ValueError(f"{key} must be a nonempty object")
    kinds = env.get("import_kinds", {})
    data = env.get("import_data", {})
    provided = set()
    if "jiffies" in env:
        provided.update(("jiffies", "jiffies_64"))
    if "kmalloc_caches" in env.get("heap", {}):
        provided.add("kmalloc_caches")
    if kinds.keys() & data.keys() or provided & (kinds.keys() | data.keys()):
        raise ValueError("conflicting module import declarations")

    seen = set()
    missing = []
    for row in import_rows(table, arch):
        name, kind = row["name"], row["kind"]
        calls, addresses, other = row["branches"], row["addresses"], row["other"]
        seen.add(name)
        function = kind == "function" or calls > 0
        if name in data or name in provided:
            if function:
                raise ValueError(f"{name} cannot use a data provider")
        elif other:
            if function or name in kinds:
                raise ValueError(f"{name} requires a matching provider")
            missing.append(name)
        elif name in kinds:
            choice = kinds[name]
            if (choice not in ("function", "opaque") or
                    (choice == "opaque" and function) or
                    (choice == "function" and kind == "object")):
                raise ValueError(f"conflicting import kind for {name}")
        elif addresses:
            # An untyped address alone gets an unmapped identity. A later
            # dereference or indirect call must still fail without evidence.
            kinds[name] = "function" if function else "opaque"
    unused = (kinds.keys() | data.keys()) - seen
    if unused:
        raise ValueError("unused module import declaration: " + min(unused))
    if missing:
        raise ValueError("supply import_data or a provider for " + ", ".join(missing))
    if kinds:
        env["import_kinds"] = kinds


def check_dependency_lifecycle(env, target):
    chosen = env["dependency_lifecycle"]
    if (env.get("cleanup") is not True or env.get("symbol") != "init_module" or
            env.get("arguments", []) != [] or not isinstance(chosen, list) or
            not 1 <= len(chosen) <= 64 or not all(kernel_name(n, 128) for n in chosen) or
            target in chosen or env.get("kernel_id") in chosen or len(set(chosen)) != len(chosen)):
        raise ValueError("dependency_lifecycle requires init_module, cleanup and distinct provider IDs")
    if env.get("resolve_dependencies") is True and "dependency_ids" not in env:
        # The execution loader knows the actual recursive modinfo order.
        return
    ids = env.get("dependency_ids")
    if (env.get("resolve_dependencies", False) is not False or not isinstance(ids, list) or
            len(ids) > 64 or not all(kernel_name(n, 128) for n in ids) or
            len(set(ids)) != len(ids) or target in ids or env.get("kernel_id") in ids or
            [n for n in ids if n in chosen] != chosen):
        raise ValueError("dependency_lifecycle must follow dependency_ids in link order")


def check_linked_options(env, target, kernel_id):
    """Keep linked-kernel bindings separate from standalone service declarations."""
    if not isinstance(kernel_id, str) or not kernel_id.strip():
        raise ValueError("kernel_id must be a nonempty string")
    dependencies = env.get("dependency_ids", [])
    if (not isinstance(dependencies, list) or kernel_id == target or
            kernel_id in dependencies):
        raise ValueError("kernel_id must be distinct from the module and its dependencies")
    heap = env.get("heap", {})
    if "linked_imports" in heap:
        links = heap["linked_imports"]
        if not isinstance(links, dict) or not links:
            raise ValueError("heap.linked_imports requires an object of module IDs")
        # The linker checks the selected allocator ABIs and actual relocations.
        automatic = env.get("resolve_dependencies") is True
        for name, functions in links.items():
            if (not kernel_name(name, 128) or name == kernel_id or
                    not automatic and name != target and name not in dependencies):
                raise ValueError("unknown heap.linked_imports module")
            if (not isinstance(functions, list) or not functions or
                    not all(kernel_name(f) for f in functions) or len(set(functions)) != len(functions)):
                raise ValueError("heap.linked_imports requires distinct function names")
    elif "kmalloc_caches" in heap:
        raise ValueError("linked kmalloc_caches requires heap.linked_imports")
    for key in ("kernel_page_size", "memory_pages", "bitmap_abi", "x86_cpu", "x86_cpuid", "rwsem_layout", "import_kinds", "import_data", "share_imports", "per_cpu",
                "module_timers", "kernel_warnings",
                "driver_policy", "deferred_work", "kernel_thread", "usb_urb_size", "dmi", "module_requests", "module_parameters",
                "device_tree", "firmware", "io_mappings", "port_io", "user_buffer", "random_bytes_hex", "jiffies", "delays", "msleep_extra_tick", "regmap", "runtime_pm", "ratelimit_layout", "device_name_layout", "reset_controls", "clocks", "regulators", "regulator_bulk", "gpio",
                "netif_carrier", "device_refs", "dma_buffers", "dma_masks", "pci_regions", "pci_device", "pci_config", "i2c", "smbus", "usb_control", "sk_buff_layout", "skb_allocator", "spinlock_layout", "rwlock_layout", "waitqueue_abi", "xarray_mark_shift",
                "mutex_layout", "mutex_owner", "rwsem_reader_release"):
        if key in env:
            raise ValueError(f"{key} requires a module without kernel_id")
    if "driver_registrations" not in env:
        return
    records = env["driver_registrations"]
    if not isinstance(records, list) or not records:
        raise ValueError("expected a nonempty list of bus driver registrations")
    for record in records:
        bus = record.get("bus") if isinstance(record, dict) else None
        if (not isinstance(bus, str) or bus not in BUS_IMPORTS and bus not in DRIVER_OWNERS or
                record.keys() - {"bus", "driver", "module_name", "driver_offset", "owner_offset",
                                 "owner_is_null", "errno"}):
            raise ValueError("kernel_id supports only bus driver registrations")


def prepare_softirqs(arch, env, task_types):
    policy = env.get("driver_policy")
    if not isinstance(policy, dict) or "softirqs" not in policy:
        return
    irq = policy["softirqs"]
    if (policy.get("need_resched") is not False or not isinstance(irq, dict) or
            irq.keys() - {"pending", "preempt_count_offset", "per_cpu_offset", "lock_offset"} or
            type(irq.get("pending")) is not int or irq["pending"] != 0):
        raise ValueError("softirqs requires pending=0 and need_resched=false")
    if "lock_offset" in irq and guest_unsigned(irq["lock_offset"]) not in (0x200, 0x201):
        raise ValueError("softirqs.lock_offset requires SOFTIRQ_LOCK_OFFSET of 0x200 or 0x201")
    if arch == "aarch64":
        if "per_cpu_offset" in irq:
            raise ValueError("softirqs.per_cpu_offset is x86 only")
        if task_types is not None:
            _, expected = arm64_preempt_layout(task_types)
            if guest_unsigned(irq.get("preempt_count_offset", expected)) != expected:
                raise ValueError("kernel BTF conflicts with softirqs.preempt_count_offset")
            irq["preempt_count_offset"] = expected
        current = env.get("current_task")
        offset = guest_unsigned(irq.get("preempt_count_offset"))
        if (offset not in (8, 16) or not isinstance(current, dict) or
                (guest_unsigned(current.get("size")) or 0) < offset + 8):
            raise ValueError("arm64 softirqs requires current_task and preempt_count_offset")
    else:
        data, block = env.get("import_data", {}), env.get("per_cpu")
        if "per_cpu_offset" in irq:
            at = guest_unsigned(irq["per_cpu_offset"])
            if (arch not in ("x86", "x86_64") or "preempt_count_offset" in irq or not isinstance(data, dict)
                    or "__preempt_count" in data or at is None or at % 4 or not isinstance(block, dict)
                    or (guest_unsigned(block.get("size")) or 0) < at + 4):
                raise ValueError("invalid explicit softirqs.per_cpu_offset")
            for name, item in data.items():
                if not isinstance(item, dict) or "per_cpu_offset" not in item:
                    continue
                pos, size = guest_unsigned(item["per_cpu_offset"]), guest_unsigned(item.get("size"))
                if pos is None or not size or (pos < at + 4 and at < pos + size):
                    raise ValueError(f"invalid or overlapping softirq counter and {name}")
            return
        slot = data.get("__preempt_count") if isinstance(data, dict) else None
        offset = guest_unsigned(slot.get("per_cpu_offset")) if isinstance(slot, dict) else None
        if (arch not in ("x86", "x86_64") or "preempt_count_offset" in irq or offset is None or offset % 4 or
                guest_unsigned(slot.get("size")) != 4 or not isinstance(block, dict) or
                (guest_unsigned(block.get("size")) or 0) < offset + 4):
            raise ValueError("x86 softirqs requires a four-byte per-CPU __preempt_count")


def module_options(kernel, module, base, *, module_id=None, kernel_id=None, gki_from_image=False,
                   layout_reader=None, allocator_reader=None, queue_reader=None, task_reader=None, import_reader=None,
                   driver_reader=None, termios_reader=None, per_cpu_reader=None, driver_objects=None,
                   provider_reader=None, bitmap_reader=None, wait_reader=None, firmware_dir=None):
    if provider_reader is not None and (module is None or import_reader is None):
        raise ValueError("--import-provider requires a module and --import-addresses")
    if driver_objects and not driver_reader:
        raise ValueError("driver object checks require --driver-layouts")
    arch = kernel["arch"]
    if (arch not in ("x86", "x86_64", "aarch64") or "linux_module" in kernel or
            kernel["target_profile"]["domain"] != "kernel" or
            (module is not None and (module["arch"] != arch or "linux_module" not in module))):
        raise ValueError("expected a matching Linux kernel image and optional module")
    if task_reader is not None and arch != "aarch64":
        raise ValueError("--current-task requires an arm64 kernel")
    identity = kernel.get("linux_identity", {})
    release = identity.get("uname", {}).get("release")
    if (module is not None and release and
            module["linux_module"]["vermagic"].split(maxsplit=1)[:1] != [release]):
        raise ValueError("module vermagic disagrees with the kernel release")
    _, page, hz = kernel_parameters(kernel)
    if not isinstance(base, dict):
        raise ValueError("execution options must be an object")
    result = deepcopy(base)
    env = result.setdefault("environment", {})
    if not isinstance(env, dict):
        raise ValueError("expected a linux-kernel environment")
    if "entry_abi" in env:
        if (arch != "x86" or env["entry_abi"] not in ("linux_kernel_i386", "linux_kernel_i386_cdecl") or
                not (env.get("symbol") or env.get("entry")) or env.get("symbol") == "init_module"):
            raise ValueError("entry_abi requires an explicit non-init i386 target and a supported ABI")
    if "heap" in env:
        check_heap(env["heap"], arch, env.get("kernel_page_size", page))
        if "krealloc_zero_tail" in env["heap"] and (gki_from_image or "gki" in env):
            raise ValueError("choose gki or heap.krealloc_zero_tail")
        if ("kvmalloc_requires_gfp_kernel" in env["heap"] and
                (gki_from_image or "gki" in env)):
            raise ValueError("choose gki or heap.kvmalloc_requires_gfp_kernel")
        if "linked_imports" in env["heap"] and kernel_id is None:
            raise ValueError("heap.linked_imports requires --kernel-id")
        if "kmalloc_caches" in env["heap"] and module is None:
            raise ValueError("kmalloc_caches requires a module")
    if firmware_dir is not None and (module is None or kernel_id is not None or "firmware" not in env):
        raise ValueError("--firmware-dir requires firmware requests and a standalone module")
    for key in ("wait_event", "schedule_task", "rcu_read"):
        if key in env and (module is None or kernel_id is not None):
            raise ValueError(f"{key} requires a standalone module")
        # A Python caller may reuse its task dict for more than one helper.
        # Layout inference adds different fields to each binding.
        if isinstance(env.get(key), dict):
            env[key] = dict(env[key])
    if kernel_id is None and "kernel_id" in env:
        raise ValueError("set --kernel-id explicitly to bind a linked kernel")

    def declare(key, value):
        if key in env and (type(env[key]) is not type(value) or env[key] != value):
            raise ValueError(f"kernel image conflicts with environment.{key}")
        env[key] = value

    declare("kind", "linux-kernel")
    target = module_id if module_id is not None else env.get("module_id", "linux.target")
    if not isinstance(target, str) or not target:
        raise ValueError("module_id must be a nonempty string")
    declare("module_id", target)
    if kernel_id is not None:
        if module is None:
            raise ValueError("--kernel-id requires a module")
        if any(reader is not None for reader in (import_reader, layout_reader, allocator_reader, queue_reader,
                                                 termios_reader, per_cpu_reader, bitmap_reader)):
            raise ValueError("standalone module helper options cannot be used with --kernel-id")
        check_linked_options(env, target, kernel_id)
        declare("kernel_id", kernel_id)
    if module is None:
        if arch == "x86":
            allowed = {"kind", "cpu", "module_id", "memory_limit", "symbol", "entry", "arguments",
                       "return_u64", "entry_abi", "tick_hz", "heap"}
            extra = env.keys() - allowed
            if extra:
                raise ValueError("unsupported i386 kernel field " + min(extra))
        if (gki_from_image or layout_reader or allocator_reader or queue_reader or import_reader or
                driver_reader or termios_reader or per_cpu_reader or bitmap_reader):
            raise ValueError("standalone helper options require a module")
        for name in ("gki", "kernel_page_size", "waitqueue_abi", "spinlock_layout", "xarray_mark_shift",
                     "module_timers", "kernel_warnings", "dependency_lifecycle",
                     "netif_carrier", "device_refs", "dma_buffers", "dma_masks", "pci_regions", "pci_device", "pci_config", "usb_control", "i2c", "smbus", "regmap", "runtime_pm", "ratelimit_layout", "device_name_layout", "reset_controls", "clocks", "regulators", "regulator_bulk", "gpio", "device_tree",
                     "sk_buff_layout", "skb_allocator", "driver_registrations", "deferred_work", "kernel_thread", "usb_urb_size", "driver_policy", "dmi",
                     "import_kinds", "import_data", "user_buffer", "random_bytes_hex", "per_cpu", "module_requests", "module_parameters",
                     "share_imports", "firmware", "io_mappings", "port_io", "memory_pages", "bitmap_abi", "x86_cpu", "x86_cpuid",
                     "rwsem_layout", "rwlock_layout"):
            if name in env:
                raise ValueError(f"{name} requires a standalone module")
    else:
        policy = env.get("driver_policy")
        boolean_queries = ("usb_disabled", "firmware_drivers_only", "hyperv_initialized",
                           "acpi_resources_enforced", "probe_enomem_log", "probe_deferred_debug",
                           "debugfs_bool_ulong_dentry")
        idle_subsystems = ("rcu_callbacks", "mmu_notifier_callbacks", "vga_switcheroo", "acpi_tables")
        idle_queues = set()
        if isinstance(policy, dict):
            idle_queues = check_idle_queues(arch, policy)
            if "debugfs_bool_ulong_dentry" in policy:
                if policy.get("debugfs") != "off":
                    raise ValueError("debugfs_bool_ulong_dentry requires debugfs off")
                if gki_from_image or "gki" in env:
                    raise ValueError("choose gki or driver_policy.debugfs_bool_ulong_dentry")
            if policy.get("cxl_einj", "off") != "off":
                raise ValueError("driver_policy.cxl_einj only supports off")
            if "acpi_resource_checks" in policy and (policy["acpi_resource_checks"] != "off" or
                                                     policy.get("acpi_resources_enforced")):
                raise ValueError("acpi_resource_checks requires off without enforcement")
            if "acpi_backlight" in policy:
                check_backlight(policy["acpi_backlight"])
            for name in idle_subsystems:
                if name in policy and policy[name] != "none":
                    raise ValueError(f"driver_policy.{name} only supports none")
            if "wmi_guids" in policy:
                guids = policy["wmi_guids"]
                pattern = r"[0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}"
                if (not isinstance(guids, list) or len(guids) > 256 or
                        any(not isinstance(g, str) or not re.fullmatch(pattern, g) for g in guids) or
                        len({g.lower() for g in guids}) != len(guids)):
                    raise ValueError("wmi_guids requires up to 256 distinct GUIDs")
            if "pointer_ids" in policy and policy["pointer_ids"] != "pending":
                raise ValueError("driver_policy.pointer_ids expects pending")
            if "completion_timeouts" in policy and (
                    policy["completion_timeouts"] != "expire" or
                    (env.get("spinlock_layout") != "qspinlock" and queue_reader is None)):
                raise ValueError("completion_timeouts requires expire and qspinlock")
            if "taint" in policy:
                taint = policy["taint"]
                if (not isinstance(taint, dict) or taint.keys() != {"initial", "panic_on_taint"} or
                        any((m := guest_unsigned(v)) is None or m >= 1 << 19 for v in taint.values())):
                    raise ValueError("taint requires initial and panic_on_taint masks of up to 19 bits")

            if "lockdown" in policy:
                checks = policy["lockdown"]
                if (not isinstance(checks, dict) or not checks or
                        checks.keys() - {"dev_mem", "module_parameters"} or
                        any(type(v) is not int or not -4095 <= v <= 0 for v in checks.values())):
                    raise ValueError("lockdown requires known reasons with zero or a negative errno")

            if "missing_symbols" in policy:
                names = policy["missing_symbols"]
                if (not isinstance(names, list) or not 1 <= len(names) <= 64 or
                        any(not kernel_name(name, 255) for name in names) or len(names) != len(set(names))):
                    raise ValueError("missing_symbols requires 1 to 64 distinct names")

            if "sysfs_links" in policy:
                check_sysfs_links(policy["sysfs_links"], env.get("import_kinds"))
            if "idle_timers" in policy:
                check_idle_timers(arch, policy["idle_timers"])
            for query in boolean_queries:
                if query in policy and type(policy[query]) is not bool:
                    raise ValueError(f"driver_policy.{query} requires a boolean")
        registrations = env.get("driver_registrations")
        if isinstance(registrations, list):
            check_directories(arch, registrations, idle_queues)
            check_resource_handles(arch, registrations, idle_queues)
            for index, record in enumerate(registrations):
                if isinstance(record, dict) and "irq_action" in record and not valid_irq_action(arch, record):
                    raise ValueError("invalid irq_action registration")
                if isinstance(record, dict) and "target_fabric" in record:
                    check_target_fabric(record)
                if isinstance(record, dict) and ("unregister_after_error" in record or "device_walk" in record):
                    check_driver_walk(arch, record)
                if isinstance(record, dict) and "cpuhp" in record and "online_cpu" in record:
                    if (record.get("multi_instance") is not False or
                            type(record["online_cpu"]) is not int or record["online_cpu"] != 0):
                        raise ValueError("CPU hotplug online_cpu requires 0 and multi_instance false")
                if not isinstance(record, dict) or "device_create" not in record:
                    continue
                parent = i386_word(record.get("class_record"))
                if (parent is None or parent >= index or not isinstance(registrations[parent], dict)
                        or not (registrations[parent].keys() & {"class", "class_create", "heap_class"})):
                    raise ValueError("class_record requires the index of an earlier class")
        if "import_data" in env:
            check_i386_pages(kernel, env["import_data"])
        if arch in ("x86", "x86_64"):
            page = 4096
        if arch == "x86":
            registrations = env.get("driver_registrations", [])
            driver_fields = ("xarray_mark_shift", "deferred_work", "x86_cpu", "module_timers",
                             "rwsem_layout", "usb_urb_size", "regulator_bulk", "netif_carrier", "device_refs", "dma_buffers", "dma_masks", "pci_device", "runtime_pm", "ratelimit_layout", "device_name_layout", "mutex_layout", "rwlock_layout")
            if (gki_from_image or
                    (driver_reader and (not driver_objects or
                                        not registrations and not any(k in env for k in driver_fields)))):
                raise ValueError("i386 layout queries require a supported registration, "
                                 "deferred work, module timers, usb_urb_size, regulator_bulk, netif_carrier, device_refs, dma_buffers, dma_masks, pci_device, runtime_pm, ratelimit_layout, device_name_layout, x86_cpu, rwsem_layout, "
                                 "mutex_layout, rwlock_layout or XArray")
            if "deferred_work" in env:
                work = env["deferred_work"]
                if not isinstance(work, list) or not 1 <= len(work) <= 64:
                    raise ValueError("expected 1 to 64 i386 deferred work items")
                if not all(map(i386_work_item, work)):
                    raise ValueError("invalid i386 deferred work item")
            infer = driver_reader is not None and driver_objects is not None
            if not isinstance(registrations, list) or not all(i386_registration(r, infer=infer)
                                                              for r in registrations):
                raise ValueError("unsupported i386 driver registration or offset")
            resources = [i386_handle(r[k]) for r in registrations
                         for k in ("cache", "queue", "device", "transport", "trigger") if k in r]
            allocated = {h for h in resources if h}
            if len(allocated) != sum(bool(h) for h in resources):
                raise ValueError("duplicate i386 driver resource handle")
            if "driver_policy" in env:
                policy = env["driver_policy"]
                required = {"network_devices": "none", "pci_devices": "none",
                            "acpi_devices": "none", "acpi_resource_checks": "off", "debugfs": "off", "need_resched": False,
                            "cxl_einj": "off", "completion_timeouts": "expire",
                            "pointer_ids": "pending",
                            **dict.fromkeys(idle_subsystems, "none")}
                if not isinstance(policy, dict) or not policy:
                    raise ValueError("expected a nonempty i386 driver_policy")
                if not idle_queues.isdisjoint(allocated):
                    raise ValueError("driver_policy.idle_workqueues conflicts with an allocated handle")
                for key, value in policy.items():
                    if key == "drm_debug" and i386_word(value) is not None:
                        continue
                    if key in boolean_queries or key in ("idle_timers", "sysfs_links", "wmi_guids", "acpi_backlight",
                                                         "idle_workqueues", "cxl_bus_wq", "missing_symbols", "lockdown",
                                                         "taint", "softirqs"):
                        continue
                    if (key not in required or type(value) is not type(required[key]) or
                            value != required[key]):
                        raise ValueError(f"unsupported i386 driver_policy.{key}")
            if "spinlock_layout" in env and env["spinlock_layout"] != "qspinlock":
                raise ValueError("i386 requires qspinlock for spinlock_layout")
            allowed = {"kind", "cpu", "module_id", "kernel_id", "dependency_ids",
                       "resolve_dependencies", "dependency_lifecycle",
                       "memory_limit", "symbol", "entry_abi", "arguments", "return_u64", "cleanup", "tick_hz", "per_cpu",
                       "monotonic_ns", "realtime_ns", "boottime_ns", "tai_ns", "raw_ns", "delays", "msleep_extra_tick",
                       "kernel_page_size", "memory_pages", "bitmap_abi", "x86_cpu", "x86_cpuid", "rwsem_layout", "heap", "import_kinds", "import_data",
                       "driver_registrations", "module_requests", "module_parameters", "driver_policy",
                       "deferred_work", "kernel_thread", "wait_event", "schedule_task", "rcu_read",
                       "module_timers", "kernel_warnings", "jiffies",
                       "dmi", "firmware", "io_mappings", "port_io", "spinlock_layout", "rwlock_layout", "waitqueue_abi",
                       "xarray_mark_shift", "share_imports", "sk_buff_layout", "skb_allocator",
                       "mutex_layout", "mutex_owner", "rwsem_reader_release",
                       "user_buffer", "kstrtobool", "match_number", "random_bytes_hex", "usb_control",
                       "usb_urb_size", "netif_carrier", "device_refs", "dma_buffers", "dma_masks", "pci_regions", "pci_device", "pci_config", "i2c", "regmap", "smbus", "runtime_pm", "ratelimit_layout", "device_name_layout", "reset_controls", "clocks", "regulators", "regulator_bulk", "gpio", "device_tree"}
            extra = env.keys() - allowed
            if extra:
                raise ValueError("unsupported i386 module field " + min(extra))
        if kernel_id is None and page is not None:
            declare("kernel_page_size", page)
        if "user_buffer" in env:
            check_kernel_pages(env["user_buffer"], "user_buffer", 64 << 20)
        check_transfer_handles(arch, env)
        if "device_tree" in env:
            check_device_tree(arch, env["device_tree"])
        if "firmware" in env:
            check_firmware(arch, env["firmware"], spinlock=env.get("spinlock_layout"),
                           firmware_dir=firmware_dir)
        if "regulators" in env:
            check_regulators(arch, env["regulators"])
        if "reset_controls" in env:
            check_reset_controls(arch, env["reset_controls"])
        if "clocks" in env:
            check_clocks(arch, env["clocks"])
        if "pci_regions" in env:
            check_pci_regions(arch, env["pci_regions"])
        if "pci_config" in env:
            check_pci_config(arch, env["pci_config"])
        if "gpio" in env:
            check_gpio(arch, env["gpio"])
        if "port_io" in env:
            check_port_io(env["port_io"])
        if "io_mappings" in env:
            check_io_mappings(arch, env)
        if hz is not None:
            declare("tick_hz", hz)
        branch = identity.get("android_branch")
        if gki_from_image and not branch:
            raise ValueError("the kernel release has no Android branch label")
        if "match_number" in env:
            if gki_from_image or "gki" in env:
                raise ValueError("choose gki or match_number")
            if env["match_number"] not in ("heap", "stack"):
                raise ValueError("match_number requires stack or heap")
        if "kstrtobool" in env:
            if gki_from_image or "gki" in env:
                raise ValueError("choose gki or kstrtobool")
            if env["kstrtobool"] not in ("basic", "true-false", "enable-disable"):
                raise ValueError("unknown kstrtobool prefix set")
        if gki_from_image or (branch and "gki" in env):
            declare("gki", branch)
        if "msleep_extra_tick" in env:
            if "gki" in env:
                raise ValueError("choose gki or msleep_extra_tick")
            if type(env["msleep_extra_tick"]) is not bool or "delays" not in env:
                raise ValueError("msleep_extra_tick requires a boolean and delays")
        if "bitmap_abi" in env:
            if "gki" in env:
                raise ValueError("choose gki or bitmap_abi")
            abi = env["bitmap_abi"]
            if (not isinstance(abi, dict) or not abi or
                    abi.keys() - {"next_bit_args", "clamp_nth"} or
                    type(abi.get("next_bit_args", 3)) is not int or
                    abi.get("next_bit_args", 3) not in (3, 6) or
                    type(abi.get("clamp_nth", False)) is not bool):
                raise ValueError("invalid bitmap_abi")
        if bitmap_reader is not None and "gki" in env:
            raise ValueError("choose gki or --bitmap-abi")
        # Resolve the module set once. Data and ABI lookups must see provider
        # imports but never shadow a definition from an earlier module.
        table = import_reader() if import_reader is not None else None
        if provider_reader is not None:
            providers = provider_reader()
            if not providers or target in providers or env.get("resolve_dependencies"):
                raise ValueError("use distinct explicit module dependencies with --import-provider")
            declare("dependency_ids", list(providers))
            table = merge_external_imports(module, table, providers)
        if bitmap_reader is not None:
            count = bitmap_reader(table)
            abi = env.setdefault("bitmap_abi", {})
            if type(count) is not int or count not in (3, 6) or abi.setdefault("next_bit_args", count) != count:
                raise ValueError("kernel BTF conflicts with bitmap_abi.next_bit_args")
        if "gki" in env and "waitqueue_abi" in env:
            raise ValueError("choose gki or waitqueue_abi")
        # Check release and build options before parsing the full BTF table.
        if "rwlock_layout" in env and env["rwlock_layout"] != "qrwlock":
            raise ValueError("rwlock_layout requires qrwlock")
        if "rwsem_layout" in env:
            allowed = ("list-osq",) if arch == "x86" else ("list-osq", "list-osq-clear-android")
            if env["rwsem_layout"] not in allowed:
                raise ValueError("invalid rwsem_layout for this architecture")
        if "mutex_layout" in env:
            allowed = ("ilp32-osq",) if arch == "x86" else ("lp64-osq", "lp64-osq-clear-oem")
            if env["mutex_layout"] not in allowed:
                raise ValueError("invalid mutex_layout for this architecture")
        if "mutex_owner" in env:
            owner = env["mutex_owner"]
            if owner == "current_task":
                if arch != "aarch64" or "current_task" not in env:
                    raise ValueError("mutex_owner current_task requires a task block")
            else:
                task = i386_word(owner) if arch == "x86" else guest_unsigned(owner)
                if not task or task % 8:
                    raise ValueError("mutex_owner requires an aligned, nonzero task identity")
        if "rwsem_reader_release" in env:
            if "rwsem_layout" not in env or "mutex_owner" not in env:
                raise ValueError("rwsem_reader_release requires rwsem_layout and mutex_owner")
            if env["rwsem_reader_release"] not in ("retain", "clear"):
                raise ValueError("rwsem_reader_release requires retain or clear")
        if "xarray_mark_shift" in env:
            shift = env["xarray_mark_shift"]
            if type(shift) is not int or not 5 <= shift <= 29:
                raise ValueError("invalid xarray_mark_shift")
        driver_object_groups(env, arch)
        if driver_reader is not None:
            layouts = driver_reader()
            if ("rwlock_layout" in env and (arch != "x86" or "rwlock_layout" in layouts) and
                    layouts.get("rwlock_layout") != env["rwlock_layout"]):
                raise ValueError("kernel BTF conflicts with rwlock_layout")
            if "mutex_layout" in env:
                # A 48-byte mutex may preserve the two OEM words on initialization.
                sizes = {"ilp32-osq": (20,), "lp64-osq": (32, 48), "lp64-osq-clear-oem": (48,)}
                if layouts.get("mutex") not in sizes[env["mutex_layout"]]:
                    raise ValueError("kernel BTF conflicts with mutex_layout")
            if "rwsem_layout" in env and (arch != "x86" or "rw_semaphore" in layouts):
                # The same 64-byte type may preserve or clear the Android
                # fields. Only the selected initializer decides which.
                size = layouts.get("rw_semaphore")
                sizes = (24,) if arch == "x86" else (40, 64)
                if size not in sizes or (env["rwsem_layout"] == "list-osq-clear-android" and size != 64):
                    raise ValueError("kernel BTF conflicts with rwsem_layout")
            if driver_objects is not None:
                driver_objects(env)
            if "spinlock_layout" in layouts:
                declare("spinlock_layout", layouts["spinlock_layout"])
            for r in env.get("driver_registrations", []):
                if "kmem_cache" in r and "args_size" in r:
                    size = r["args_size"]
                    if i386_word(size) != 0:
                        expected = layouts.get("kmem_cache_args")
                        if not expected or (size != "btf" and i386_word(size) != expected):
                            raise ValueError("kernel BTF conflicts with kmem_cache.args_size")
                        r["args_size"] = expected
                    continue
                if arch == "x86" and "driver_file" in r:
                    continue  # i386 has an explicit device_driver_offset.
                kind = next((k for k in ("usb_heap", "usb_serial_driver", "class_create",
                                        "driver_file") if k in r), None)
                if kind is not None:
                    for field, expected in layouts[kind].items():
                        value = r.get(field, expected)
                        if isinstance(value, str) and re.fullmatch(r"0[xX][0-9a-fA-F]+", value):
                            value = int(value, 16)
                        if type(value) is not int or value != expected:
                            raise ValueError(f"kernel BTF conflicts with {kind}.{field}")
                        r.setdefault(field, expected)
                    continue
                if "tty_alloc" in r:
                    layout = layouts["tty_driver"]
                    if "layout" in r and r["layout"] != layout:
                        raise ValueError("kernel BTF conflicts with tty_driver layout")
                    r["layout"] = layout
                    continue
                if "cpuhp" in r:
                    prepare_hotplug(r, layouts["cpuhp_state"])
                    continue
                if r.get("bus") not in DRIVER_OWNERS or r["bus"] not in layouts:
                    continue
                offset = layouts[r["bus"]]
                if "owner_offset" in r and (type(r["owner_offset"]) is not int or
                                            r["owner_offset"] != offset):
                    raise ValueError(f"kernel BTF conflicts with {r['bus']} owner_offset")
                r["owner_offset"] = offset
        selected = layouts if driver_reader is not None else None
        prepare_pernet(arch, env, selected)
        for row in env.get("driver_registrations", []):
            if not isinstance(row, dict) or "rhashtable" not in row:
                continue
            if selected is not None:
                expected = selected.get("rhashtable", {}).get("work_size")
                if expected is None or guest_unsigned(row.get("work_size", expected)) != expected:
                    raise ValueError("kernel BTF conflicts with rhashtable work_size")
                row["work_size"] = expected
            if guest_unsigned(row.get("work_size")) not in (32, 48):
                raise ValueError("rhashtable requires a work_size of 32 or 48")

        if "kernel_warnings" in env:
            check_kernel_warnings(arch, env)

        if "module_timers" in env:
            features = kernel.get("linux_config", {}).get("features", {})
            check_module_timers(arch, env, selected, features)
        elif any("container" in row for row in env.get("deferred_work", ())):
            raise ValueError("a deferred_work container needs module_timers")
        if "x86_cpu" in env:
            check_x86_cpu(env["x86_cpu"], arch, selected)
        if "x86_cpuid" in env:
            check_x86_cpuid(env, arch, selected)
        if "device_name_layout" in env:
            if selected is not None and env["device_name_layout"] == "btf":
                env["device_name_layout"] = selected.get("device_name_layout")
            check_device_name_layout(env["device_name_layout"], 4 if arch == "x86" else 8)
            if selected is not None and env["device_name_layout"] != selected.get("device_name_layout"):
                raise ValueError("kernel BTF conflicts with device_name_layout")
        if "ratelimit_layout" in env:
            if guest_unsigned(env.get("jiffies")) is None:
                raise ValueError("ratelimit_layout requires jiffies")
            if selected is not None and env["ratelimit_layout"] == "btf":
                env["ratelimit_layout"] = selected.get("ratelimit_layout")
            check_ratelimit_layout(env["ratelimit_layout"])
            if selected is not None and env["ratelimit_layout"] != selected.get("ratelimit_layout"):
                raise ValueError("kernel BTF conflicts with ratelimit_layout")
        if "dma_masks" in env:
            masks = env["dma_masks"]
            if selected is not None:
                expected = selected.get("dma_masks")
                if not isinstance(masks, dict) or not expected or masks.get("layout", expected) != expected:
                    raise ValueError("kernel BTF conflicts with dma_masks")
                masks["layout"] = expected
            check_dma_masks(arch, masks)
        if "netif_carrier" in env:
            policy = env["netif_carrier"]
            if selected is not None:
                expected = selected.get("netif_carrier")
                if not isinstance(policy, dict) or not expected or policy.get("layout", expected) != expected:
                    raise ValueError("kernel BTF conflicts with netif_carrier")
                policy["layout"] = expected
            check_carrier(arch, policy)
        if "device_refs" in env:
            refs = env["device_refs"]
            if selected is not None:
                expected = selected.get("device_refs")
                if (not isinstance(refs, dict) or expected is None or
                        guest_unsigned(refs.get("refcount", expected)) != expected):
                    raise ValueError("kernel BTF conflicts with device_refs")
                refs["refcount"] = expected
            check_device_refs(arch, refs)
        if "dma_buffers" in env:
            policy = env["dma_buffers"]
            if "heap" not in env:
                raise ValueError("dma_buffers requires heap")
            if selected is not None:
                bits = selected.get("dma_masks", {}).get("address_bits")
                if (not isinstance(policy, dict) or not bits or
                        guest_unsigned(policy.get("address_bits", bits)) != bits):
                    raise ValueError("kernel BTF conflicts with dma_buffers")
                policy["address_bits"] = bits
            bits = check_dma_buffers(arch, policy, guest_unsigned(env.get("kernel_page_size")))
            if "dma_masks" in env and guest_unsigned(env["dma_masks"]["layout"]["address_bits"]) != bits:
                raise ValueError("dma_buffers and dma_masks disagree on address_bits")
        if "pci_device" in env:
            pci = env["pci_device"]
            if selected is not None:
                expected = selected.get("pci_device")
                if not isinstance(pci, dict) or not expected or pci.get("layout", expected) != expected:
                    raise ValueError("kernel BTF conflicts with pci_device")
                pci["layout"] = expected
            check_pci_device(arch, pci)
        if "runtime_pm" in env:
            pm = env["runtime_pm"]
            if selected is not None:
                expected = selected.get("runtime_pm")
                if not isinstance(pm, dict) or not expected or pm.get("layout", expected) != expected:
                    raise ValueError("kernel BTF conflicts with runtime_pm")
                pm["layout"] = expected
            ops = check_runtime_pm(arch, pm)
            if any(op in USB_PM_PUT + USB_PM_COUNT for op in ops) and guest_unsigned(env.get("monotonic_ns")) is None:
                raise ValueError("USB runtime PM requires monotonic_ns")
        if "regulator_bulk" in env:
            bulk = env["regulator_bulk"]
            if selected is not None:
                expected = selected.get("regulator_bulk")
                if not isinstance(bulk, dict) or not expected or bulk.get("layout", expected) != expected:
                    raise ValueError("kernel BTF conflicts with regulator_bulk")
                bulk["layout"] = expected
            check_regulator_bulk(arch, bulk)
        if "usb_urb_size" in env:
            size = env["usb_urb_size"]
            if selected is not None:
                expected = selected.get("usb_urb_size")
                if not expected or (size != "btf" and guest_unsigned(size) != expected):
                    raise ValueError("kernel BTF conflicts with usb_urb_size")
                env["usb_urb_size"] = expected
            if "heap" not in env or guest_unsigned(env["usb_urb_size"]) not in urb_sizes(arch == "x86"):
                raise ValueError("usb_urb_size requires a supported guest header size and heap")
        if isinstance(registrations, list):
            for row in registrations:
                if isinstance(row, dict) and "genl_family" in row:
                    check_genl_family(row, arch, selected)
                if isinstance(row, dict) and "heap_class" in row:
                    check_heap_class(row, arch, selected)
                if isinstance(row, dict) and "led_trigger_simple" in row:
                    check_simple_trigger(row, arch)
                if isinstance(row, dict) and "uart_driver" in row:
                    check_uart_driver(row, arch)
        if termios_reader is not None:
            if not driver_reader or "tty_driver" not in layouts:
                raise ValueError("--tty-termios requires --driver-layouts and tty_alloc")
            data = env.setdefault("import_data", {})
            if not isinstance(data, dict) or "tty_std_termios" in env.get("import_kinds", {}):
                raise ValueError("conflicting tty_std_termios import declaration")
            initial = termios_reader(table)
            if "tty_std_termios" in data and data["tty_std_termios"] != initial:
                raise ValueError("kernel image conflicts with tty_std_termios import_data")
            data["tty_std_termios"] = initial
        if per_cpu_reader is not None:
            if "per_cpu_offset" in env:
                raise ValueError("choose --per-cpu or per_cpu_offset")
            initial, slots = per_cpu_reader(table)
            declare("per_cpu", initial)
            if slots:
                data = env.setdefault("import_data", {})
                for name, slot in slots.items():
                    if (not isinstance(data, dict) or name in env.get("import_kinds", {}) or
                            (name in data and data[name] != slot)):
                        raise ValueError(f"conflicting per_cpu import for {name}")
                    data[name] = slot
        if import_reader is not None:
            declare_import_addresses(env, arch, table)
            if provider_reader is not None and ("import_kinds" in env or "import_data" in env):
                declare("share_imports", True)
        if "module_parameters" in env:
            check_module_parameters(arch, env)
        if "dependency_lifecycle" in env:
            check_dependency_lifecycle(env, target)
        if isinstance(registrations, list):
            if any(isinstance(r, dict) and r.get("bus") == "platform" and "driver" not in r
                   for r in registrations):
                raise ValueError("specify the platform driver or use --driver-layouts for a standalone LP64 module")
            prepare_net_device(arch, env, selected)
            check_port_resources(arch, env, registrations, idle_queues)
        if "share_imports" in env:
            if type(env["share_imports"]) is not bool:
                raise ValueError("share_imports requires a boolean")
            if env["share_imports"] and not (
                    (env.get("dependency_ids") or env.get("resolve_dependencies") is True) and
                    (env.get("import_kinds") or env.get("import_data"))):
                raise ValueError("share_imports requires dependencies and import declarations")
        if layout_reader is not None:
            declare("sk_buff_layout", layout_reader())
        if "skb_allocator" in env:
            prepare_socket_allocator(env, arch, allocator_reader)
        if queue_reader is not None:
            declare("spinlock_layout", queue_reader())
        if "xarray_mark_shift" in env and env.get("spinlock_layout") != "qspinlock":
            raise ValueError("xarray_mark_shift requires spinlock_layout, use --driver-layouts")
        if "waitqueue_abi" in env:
            if env.get("spinlock_layout") != "qspinlock":
                raise ValueError("waitqueue_abi requires spinlock_layout, use --wait-queue")
            abi = env["waitqueue_abi"]
            if (not isinstance(abi, dict) or
                    abi.keys() != {"priority_flag", "wake_returns_count", "separate_exclusive"} or
                    guest_unsigned(abi["priority_flag"]) not in (0, 16, 32) or
                    type(abi["wake_returns_count"]) is not bool or type(abi["separate_exclusive"]) is not bool or
                    (abi["separate_exclusive"] and
                     (guest_unsigned(abi["priority_flag"]) != 16 or not abi["wake_returns_count"]))):
                raise ValueError("invalid waitqueue_abi")
    task_types = task_reader() if task_reader is not None else None
    if task_reader is not None:
        env["current_task"] = arm64_task(task_types, env.get("current_task", {}))
    delays = env.get("delays")
    timeouts = [row for row in delays if isinstance(row, dict) and
                row.get("op") == "schedule_timeout"] if isinstance(delays, list) else []
    caller_types = task_types
    if wait_reader and env.keys() & {"schedule_task", "wait_event", "rcu_read"}:
        caller_types = wait_reader()
    if "schedule_task" in env:
        prepare_schedule_task(env, arch, caller_types, timeouts)
    elif "wait_event" in env:
        prepare_wait_event(env, arch, caller_types, timeouts)
    elif timeouts:
        raise ValueError("schedule_timeout requires schedule_task or wait_event")
    if "rcu_read" in env:
        prepare_rcu_read(env, arch, caller_types)
    prepare_softirqs(arch, env, task_types)
    if "kernel_thread" in env:
        check_kernel_thread(env, arch, task_types)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--neverd", default="neverd", help="NeverD CLI path")
    parser.add_argument("--kernel", required=True, type=Path, help="matching image or boot wrapper or Android package")
    parser.add_argument("--kernel-image", metavar="NAME", help="exact kernel .img from the ZIP or full OTA")
    parser.add_argument("--dtb", type=Path, help="bind one node from a DTB, DT table, boot v2 or vendor_boot")
    add_node_arguments(parser)
    parser.add_argument("--module-id", help="target catalogue ID, default linux.target")
    parser.add_argument("--kernel-id", help="bind the matching --kernel as this execution catalogue ID")
    parser.add_argument("--options", type=Path, help="base execution JSON, preserved on agreement")
    parser.add_argument("--firmware-dir", type=Path, metavar="DIR",
                        help="read explicitly selected from_file firmware responses below DIR")
    parser.add_argument("--import-addresses", action="store_true",
                        help="declare exact external addresses, requiring data for other references")
    parser.add_argument("--import-provider", action="append", default=[], metavar="ID=MODULE",
                        help="resolve real exports and share external declarations with "
                             "--import-addresses (repeat in dependency order)")
    parser.add_argument("--driver-layouts", action="store_true",
                        help="check work, XArray, TTY, USB, rwlock, class, character, notifier, socket, 9P and "
                             "sysfs layouts, check platform driver sizes, i386 bus imports, "
                             "textsearch and notifiers, "
                             "derive CPU hotplug states and driver owner offsets from BTF, "
                             "and recover omitted static callbacks and Generic Netlink fields from the module")
    parser.add_argument("--xarray-root", metavar="SYMBOL", action="append",
                        help="read the free-mark shift from an empty module IDA, IDR or "
                             "allocating XArray and check driver layouts (repeatable, "
                             "i386 requires explicit spinlock_layout=qspinlock)")
    parser.add_argument("--tty-termios", action="store_true",
                        help="copy tty_std_termios from the matching kernel with --driver-layouts")
    parser.add_argument("--module-btf", action="store_true",
                        help="use standalone module BTF or combine split BTF with the kernel for layouts")
    parser.add_argument("--sk-buff", action="store_true", help="require sk_buff offsets from kernel BTF")
    parser.add_argument("--skb-queue", action="store_true",
                        help="require a matching sk_buff_head with a four-byte qspinlock in BTF")
    parser.add_argument("--task-state", action="store_true",
                        help="derive schedule_task, wait_event or rcu_read offsets from task_struct BTF")
    parser.add_argument("--wait-queue", action="store_true",
                        help="require wait and swait queues with a four-byte qspinlock in BTF")
    parser.add_argument("--completion", action="store_true",
                        help="verify completion and simple wait queue layouts in BTF")
    parser.add_argument("--per-cpu", action="store_true",
                        help="copy the kernel's BTF per-CPU template and match module imports")
    parser.add_argument("--bitmap-abi", action="store_true",
                        help="match a direct _find_next_bit import to its kernel BTF signature")
    parser.add_argument("--current-task", action="store_true",
                        help="prepare an arm64 task with PREEMPT_ENABLED from kernel BTF")
    parser.add_argument("--gki-from-image", action="store_true", help="require the UTS Android branch")
    parser.add_argument("--timeout", type=int, default=240, help="seconds per CLI query")
    target = parser.add_mutually_exclusive_group(required=True)
    target.add_argument("--image-only", action="store_true",
                        help="use the kernel itself as the execution target without a module")
    target.add_argument("module", type=Path, nargs="?", help="primary .ko, optionally compressed")
    args = parser.parse_args()
    cli = shutil.which(args.neverd)
    if not cli or args.timeout < 1:
        parser.error("provide an executable CLI and a positive timeout")
    binding = any(v is not None for v in (args.device, args.of_node, args.fwnode))
    if (args.dtb or args.dtb_index is not None or args.dtb_image is not None or
            args.overlays or args.node is not None or binding):
        if not (has_tree(args) and args.node and binding) or args.image_only or args.kernel_id:
            parser.error("use --dtb or --dtb-image, --node and a guest handle with a standalone module")
    if args.firmware_dir is not None and (args.image_only or args.kernel_id or not args.options):
        parser.error("--firmware-dir requires a module and --options without --kernel-id")
    if args.import_provider and (args.image_only or not args.import_addresses):
        parser.error("--import-provider requires a module and --import-addresses")
    if args.xarray_root:
        if args.image_only:
            parser.error("--xarray-root requires a module")
        args.driver_layouts = True
    if args.tty_termios and (args.image_only or not args.driver_layouts):
        parser.error("--tty-termios requires a module and --driver-layouts")
    if args.module_btf and (args.image_only or not any((
            args.driver_layouts, args.sk_buff, args.skb_queue, args.wait_queue,
            args.completion, args.current_task, args.task_state))):
        parser.error("--module-btf requires a module and a layout query")
    try:
        return prepare(args, cli)
    except (OSError, ValueError, KeyError, TypeError, subprocess.TimeoutExpired) as error:
        print(error, file=sys.stderr)
        return 1


def prepare(args, cli):
    with kernel_inputs(args) as (kernel_path, tree):
        base = (json.loads(args.options.read_text(encoding="utf-8"), object_pairs_hook=unique_object)
                if args.options else {})
        if args.task_state and (args.image_only or not isinstance(base, dict) or
                                not isinstance(base.get("environment"), dict) or
                                not (base["environment"].keys() & {"schedule_task", "wait_event", "rcu_read"})):
            raise ValueError("--task-state requires a module and schedule_task, wait_event or rcu_read")
        if tree is not None:
            if not isinstance(base, dict) or not isinstance(base.setdefault("environment", {}), dict):
                raise ValueError("--dtb requires an environment object")
            nodes = base["environment"].setdefault("device_tree", [])
            if not isinstance(nodes, list):
                raise ValueError("device_tree requires a list of nodes")
            nodes.append(selected_node(args, tree))
        kernel = image_headers(cli, kernel_path, args.timeout)
        module = None if args.image_only else image_headers(cli, args.module, args.timeout)
        has_idr = False
        if args.xarray_root:
            if (not isinstance(base, dict) or not isinstance(base.setdefault("environment", {}), dict)
                    or module.get("arch") != kernel["arch"] or "linux_module" not in module
                    or kernel["arch"] not in ("x86", "x86_64", "aarch64")):
                raise ValueError("--xarray-root requires a matching module and environment")
            tables = (image_table(cli, args.module, args.timeout, table)
                      for table in ("symbols", "sections", "relocs"))
            shift, has_idr = xarray_roots(
                args.xarray_root, *tables,
                lambda addr, size: image_bytes(cli, args.module, args.timeout, addr, size),
                arch=kernel["arch"])
            env = base["environment"]
            if env.setdefault("xarray_mark_shift", shift) != shift:
                raise ValueError("module initializer conflicts with xarray_mark_shift")
        queues = args.skb_queue or args.wait_queue or args.completion

        @cache
        def imports():
            return module_imports(cli, args.module, args.timeout)

        @cache
        def providers():
            return {name: (image_headers(cli, path, args.timeout),
                           module_imports(cli, path, args.timeout))
                    for name, path in provider_paths(args.import_provider).items()}

        @cache
        def driver_names():
            names = scoped_driver_types(base.get("environment", {}), kernel["arch"], imports, providers,
                                        linked=args.kernel_id is not None)
            if has_idr and kernel["arch"] != "x86" and "idr" not in names:
                names.append("idr")
            return names

        @cache
        def driver_type_names():
            return driver_btf_types(driver_names(), kernel["arch"], module_btf=args.module_btf,
                                    environment=base.get("environment", {}))

        @cache
        def types():
            names = queue_types(args.skb_queue, args.wait_queue, args.completion) if queues else []
            if args.sk_buff and not args.skb_queue:
                names.append("sk_buff")
            if args.sk_buff and "skb_allocator" in base.get("environment", {}):
                names.extend(SKB_ALLOCATOR_TYPES)
            if args.current_task:
                names.extend(("task_struct", "thread_info"))
            if args.task_state or (args.wait_queue and base.get("environment", {}).keys() &
                                   {"wait_event", "schedule_task", "rcu_read"}):
                names.append("task_struct")
            if args.driver_layouts:
                names.extend(driver_type_names())
                # These owner types provide name pointers only. Requesting
                # them must not select class or driver registration layouts.
                if "device_name_layout" in base.get("environment", {}):
                    names.extend(DEVICE_NAME_FIELDS.values())
            standalone = args.module_btf and module.get("linux_module", {}).get("btf_kind") == "standalone"
            source = args.module if standalone else kernel_path
            paired = args.module if args.module_btf and not standalone else None
            records = read_kernel_types(cli, source, args.timeout,
                                        list(dict.fromkeys(names)), paired)
            extra = []
            for t in records:
                if args.sk_buff and t["name"] == "sk_buff" and any(
                        m["name"] in ("tail", "end") and m["type"] == "sk_buff_data_t"
                        for m in t["members"]):
                    extra.append("sk_buff_data_t")
                if t["name"] == "rwlock_t" and t["kind"] == "typedef" and t["target"] == "struct rwlock":
                    extra.append("rwlock")
                if t["name"] == "tty_driver" and any(
                        m["name"] == "type" and m["size"] == 4 for m in t["members"]):
                    extra.extend(("tty_driver_type", "tty_driver_subtype"))
                if t["name"] == "usb_driver" and any(m["name"] == "drvwrap" for m in t["members"]):
                    extra.append("usbdrv_wrap")
            if args.driver_layouts and (member := pernet_timer_member(base.get("environment", {}))):
                outer = member.rpartition(".")[0]
                if outer:
                    net = btf_records(records, ["net"])["net"]
                    tag = pernet_timer_container(net, outer)
                    if tag not in names:
                        extra.append(tag)
            if extra:
                records.extend(read_kernel_types(cli, source, args.timeout, list(dict.fromkeys(extra)), paired))
            if "usb_interface" in names:
                read_usb_pm_types(records, lambda tags: read_kernel_types(cli, source, args.timeout, tags, paired))
            return records

        def layout():
            return socket_buffer_layout([t for t in types() if t["name"] in ("sk_buff", "sk_buff_data_t")],
                                        arch=kernel["arch"])

        def allocator():
            settings = base["environment"]["skb_allocator"]
            return socket_allocator_layout(types(), arch=kernel["arch"], netdev="netdev" in settings)

        def queue():
            return queue_layout(types(), skb=args.skb_queue, wait=args.wait_queue,
                                completion=args.completion, arch=kernel["arch"])

        @cache
        def exports():
            return kernel_exports(cli, kernel_path, args.timeout)

        def read(address, size):
            return image_bytes(cli, kernel_path, args.timeout, address, size)

        def termios(table):
            return tty_termios(kernel["arch"], table if table is not None else imports(), exports(), read)

        def bitmap(table):
            return bitmap_arguments(kernel["arch"], table if table is not None else imports(), exports())

        def per_cpu(table):
            return per_cpu_template(kernel["arch"], table if table is not None else imports(), exports(), read)

        def drivers():
            names = driver_type_names()
            member = pernet_timer_member(base.get("environment", {}))
            layouts = driver_layouts(types(), names, i386=kernel["arch"] == "x86", pernet_member=member,
                                     mutex_layout=base.get("environment", {}).get("mutex_layout"),
                                     work_members=delayed_members(base.get("environment", {})),
                                     pm_policy=runtime_pm_policy(base.get("environment", {})),
                                     carrier="netif_carrier" in base.get("environment", {}),
                                     device_names="device_name_layout" in base.get("environment", {})) if names else {}
            if "class_create" in layouts:
                legacy = layouts["class_create"]["class_size"] in (120, 152)
                records = base["environment"]["driver_registrations"]
                symbols = {r["name"] for r in imports()["imports"]}
                if any("class_create" in r for r in records) and legacy != ("__class_create" in symbols):
                    raise ValueError("class creation import conflicts with kernel BTF")
                if any("heap_class" in r for r in records):
                    if legacy != ("__class_register" in symbols):
                        raise ValueError("class registration import conflicts with kernel BTF")
                    fields = btf_records(types(), ("class",))["class"]["members"]
                    require_field(fields, "dev_release", 64 if legacy else 48, 8,
                                  "void (*)(struct device *)")
            return layouts

        def objects(env):
            names = driver_names()
            if ({"work_struct", "platform_driver", "pernet_operations"}.intersection(names) or
                    any("device_driver" in r or infer_genl(r, kernel["arch"])
                        for r in env.get("driver_registrations", [])) or
                    any(tag in names for _, tag in DRIVER_OBJECTS.values())):
                records = {} if kernel["arch"] == "x86" else btf_records(types(), names)
                paths = provider_paths(args.import_provider)
                for dep, group in driver_object_groups(env, kernel["arch"]).items():
                    path = args.module if dep is None else paths[dep]
                    if dep is None and "import_kinds" in env:
                        group["import_kinds"] = env["import_kinds"]
                    timers = env.get("module_timers")
                    if isinstance(timers, dict) and isinstance(timers.get("items"), list):
                        group["delayed_work"] = [r["delayed_work"] for r in timers["items"]
                                                 if isinstance(r, dict) and "delayed_work" in r and
                                                 r.get("dependency_id") == dep]
                    prepare_driver_objects(group, kernel["arch"], records,
                                           lambda key: image_table(cli, path, args.timeout, key),
                                           import_addresses=args.import_addresses,
                                           read_bytes=lambda addr, n: image_bytes(cli, path, args.timeout, addr, n))
                    if dep is None and "import_kinds" in group:
                        env["import_kinds"] = group["import_kinds"]

        result = module_options(kernel, module, base, module_id=args.module_id,
                                kernel_id=args.kernel_id, firmware_dir=args.firmware_dir,
                                gki_from_image=args.gki_from_image,
                                layout_reader=layout if args.sk_buff else None,
                                allocator_reader=allocator if args.sk_buff else None,
                                queue_reader=queue if queues else None,
                                task_reader=types if args.current_task else None,
                                wait_reader=types if args.wait_queue or args.task_state else None,
                                import_reader=imports if args.import_addresses else None,
                                provider_reader=providers if args.import_provider else None,
                                driver_reader=drivers if args.driver_layouts else None,
                                driver_objects=objects if args.driver_layouts else None,
                                termios_reader=termios if args.tty_termios else None,
                                bitmap_reader=bitmap if args.bitmap_abi else None,
                                per_cpu_reader=per_cpu if args.per_cpu else None)
        text = json.dumps(result, indent=2, allow_nan=False)
        # ExecutionInputLimits.def counts the entire configuration, including hex data.
        if args.firmware_dir is not None and len(text) + 1 > 2 << 20:
            text = json.dumps(result, separators=(",", ":"), allow_nan=False)
            if len(text) + 1 > 2 << 20:
                raise ValueError("firmware configuration exceeds the 2 MiB execution JSON limit")
        print(text)
        return 0


if __name__ == "__main__":
    sys.exit(main())

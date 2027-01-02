#!/usr/bin/env python3
"""Check Linux kernel helpers through the installed NeverD CLI.

The image is copied into an otherwise empty directory. No companion files,
kernel build, symbol server, Python packages or host module loader are needed.
Only --backend requests execution of guest code.
"""
from __future__ import annotations

import argparse
import calendar
from datetime import datetime, timedelta
import gzip
import hashlib
import itertools
import json
import math
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading


KERNEL_ABI = {"x86": "linux_kernel_i386", "x86_64": "sysv_amd64", "aarch64": "aapcs64"}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check_parameters(request, arch):
    """Exercise exported helpers without declaring a GKI branch in advance."""
    abi = KERNEL_ABI[arch]
    entries = {}
    for name in ("kstrtoull", "kstrtoint", "kstrtobool"):
        result = request("lookup", instance_id="core", symbol=name)
        require(result["found"], f"missing {name}")
        entries[name] = result["address"]

    def convert(name, text, width, value, allowed=(0,)):
        data = text.encode("ascii") + b"\0"
        output = b"\xa5" * 16
        args = [{"buffer": 0}]
        if name != "kstrtobool":
            args.append({"value": 0})
        args.append({"buffer": 1})
        buffers = [{"size": len(data), "input_hex": data.hex(), "capture": False},
                   {"size": len(output), "input_hex": output.hex(), "capture": True}]
        request("invoke", invocation={"entry": entries[name], "abi": abi,
                                      "arguments": args, "buffers": buffers})
        event = request("run")
        require(event.get("reason") == "invocation_complete", event)
        call = event["invocation"]
        code = int(call["value"], 16) & 0xffffffff
        if code >= 1 << 31:
            code -= 1 << 32
        require(code in allowed, f"{name}({text!r}) returned {code}")
        if code == 0:
            output = value.to_bytes(width, "little", signed=value < 0) + output[width:]
        require(len(call["buffers"]) == 2 and not call["buffers"][0]["bytes_hex"] and
                bytes.fromhex(call["buffers"][1]["bytes_hex"]) == output,
                f"{name}({text!r}) output or sentinel differs")
        return code

    convert("kstrtoull", "+0x2a\n", 8, 42)
    convert("kstrtoull", "09", 8, 0, (-22,))
    convert("kstrtoull", "18446744073709551616", 8, 0, (-34,))
    convert("kstrtoint", "-42\n", 4, -42)
    convert("kstrtoint", "2147483648", 4, 0, (-34,))
    convert("kstrtobool", "ON", 1, 1)
    convert("kstrtobool", "of", 1, 0)
    accepted = {}
    for word, value in (("true", 1), ("false", 0), ("enable", 1), ("disable", 0)):
        accepted[word] = convert("kstrtobool", word, 1, value, (0, -22)) == 0
    return {"entries": entries, "boolean_inputs": accepted}


def invoke_words(request, arch, entry, *numbers, u64=False, return_u64=False, limits=None):
    """Pass unsigned native words or explicit 64-bit integers."""
    kind = "u64" if u64 else "value"
    invocation = {"entry": entry, "abi": KERNEL_ABI[arch],
                  "arguments": [{kind: hex(n)} for n in numbers]}
    if limits is not None:
        invocation["limits"] = limits
    if return_u64:
        invocation["return_u64"] = True
    request("invoke", invocation=invocation)
    event = request("run")
    require(event.get("reason") == "invocation_complete", event)
    return int(event["invocation"]["value"], 16)


def check_mount_options(request, arch):
    """Call the image's parser on a private option table and guest substrings."""
    entries = {}
    for name in ("match_token", "match_int"):
        found = request("lookup", instance_id="core", symbol=name)
        require(found["found"], f"missing {name}")
        entries[name] = found["address"]

    heap = request("inspect")["environment_report"]["heap"]
    base = int(heap["base"], 16)
    width = 4 if arch == "x86" else 8

    def word(x):
        return x.to_bytes(width, "little")

    def invoke(name, *args):
        code = invoke_words(request, arch, entries[name], *args) & 0xffffffff
        return code - (1 << 32) if code >= 1 << 31 else code

    def write(address, data):
        request("write", address=hex(address), bytes_hex=data.hex())

    def verify(address, expected, context):
        data = request("read", address=hex(address), size=len(expected))
        require(bytes.fromhex(data["bytes_hex"]) == expected,
                f"{context} changed an unexpected byte or returned a wrong range")

    # A match table stores an int followed by an aligned guest pointer.
    # Output has room for three pairs of pointers and a trailing sentinel.
    table, patterns, text, out = base, base + 64, base + 128, base + 192
    strings = bytearray()
    records = bytearray()
    for token, pattern in enumerate((b"privport", b"port=%u", b"rfd=%u:%o:%x"), 11):
        records.extend(word(token) + word(patterns + len(strings)))
        strings.extend(pattern + b"\0")
    records.extend(word(0xffffffb9) + word(0))  # Default token -71.
    write(table, records)
    write(patterns, strings)
    sentinel = b"\xa5" * 64
    tests = ((b"privport", 11, ()),
             (b"port=0x2a", 12, (5, 9)),
             (b"rfd=42:010:fa", 13, (4, 6, 7, 10, 11, 13)),
             (b"port=-23", -71, (5, 5)),  # Failed scan still stores its range.
             (b"unknown", -71, ()))
    for value, token, offsets in tests:
        write(text, value + b"\0")
        write(out, sentinel)
        result = invoke("match_token", text, table, out)
        require(result == token, f"match_token({value!r}) returned {result}, expected {token}")
        pairs = b"".join(word(text + offset) for offset in offsets)
        verify(out, pairs + sentinel[len(pairs):], f"match_token({value!r})")

    # Older kernels can fail every allocation in an isolated image. Record
    # this separately and never count an unchanged output as a conversion.
    statuses = {}
    for label, value, expected in (("negative", b"-42", -42), ("prefix", b"31wrong", 31),
                                   ("invalid", b"x", None), ("bytes_23", b"0" * 22 + b"1", 1),
                                   ("bytes_24", b"0" * 23 + b"1", 1)):
        write(text, value + b"7\0")  # The extra digit lies outside the substring.
        write(table, word(text) + word(text + len(value)))
        write(out, sentinel)
        code = invoke("match_int", table, out)
        if label == "negative":
            allowed = (0, -12)
        elif statuses["negative"] == -12:
            allowed = (-12,)
        elif label == "bytes_24":
            allowed = (0, -34)
        else:
            allowed = (-22,) if expected is None else (0,)
        require(code in allowed, f"match_int({value!r}) returned {code}, expected {allowed}")
        result = sentinel if code else expected.to_bytes(4, "little", signed=True) + sentinel[4:]
        verify(out, result, f"match_int({value!r})")
        statuses[label] = code
    return {"entries": entries, "token_cases": len(tests), "match_int": statuses}


def check_roots(request, arch):
    """Check exact squares and adjacent values around the guest sign bit."""
    found = request("lookup", instance_id="core", symbol="int_sqrt")
    require(found["found"], "missing int_sqrt")
    bits = 32 if arch == "x86" else 64
    root = 1 << (bits // 2)
    inputs = [(1 << bits) - 1]
    for boundary in (1, 42**2, root, 1 << (bits - 2), 1 << (bits - 1), (root - 1)**2):
        inputs.extend((boundary - 1, boundary, boundary + 1))
    for x in inputs:
        actual = invoke_words(request, arch, found["address"], x)
        expected = math.isqrt(x)
        require(actual == expected, f"int_sqrt({x:#x}) returned {actual}, expected {expected}")
    return len(inputs)


def check_memory_ops(request, arch):
    """Compare the kernel's byte operations with immutable source slices."""
    entries = {}
    for name in ("memset", "memcpy", "memmove", "memcmp"):
        result = request("lookup", instance_id="core", symbol=name)
        require(result["found"], f"missing {name}")
        entries[name] = result["address"]
    counts = dict.fromkeys(entries, 0)

    def pointer(offset):
        return {"buffer": 0, "offset": offset}

    def invoke(name, data, dest, source, size, expected, sign=None):
        second = {"value": source} if name == "memset" else pointer(source)
        invocation = {
            "entry": entries[name], "abi": KERNEL_ABI[arch],
            "arguments": [pointer(dest), second, {"value": size}],
            "buffers": [{"size": len(data), "input_hex": data.hex(), "capture": True}],
        }
        request("invoke", invocation=invocation)
        event = request("run")
        label = f"{name}({dest}, {source}, {size})"
        if event.get("reason") != "invocation_complete":
            raise ValueError(f"{label} stopped {event}")
        result = event["invocation"]
        value = int(result["value"], 16)
        buffer, = result["buffers"]
        actual = bytes.fromhex(buffer["bytes_hex"])
        require(actual == expected, f"{label} changed unexpected bytes or missed a write")
        if name == "memcmp":
            # Only the sign of the low 32-bit int is specified.
            number = value & 0xffffffff
            number -= (number >> 31) << 32
            require((number > 0) - (number < 0) == sign, f"{label} returned {number}, expected sign {sign}")
        else:
            require(value == int(buffer["address"], 16) + dest, f"{label} returned the wrong pointer")
        counts[name] += 1

    for size in (0, 1, 7, 8, 15, 16, 31, 32, 63, 64, 65, 128, 191, 256, 511, 1025):
        left = 4 + (size + 1) % 64
        right = left + size + 13
        data = bytes((i * 73 ^ (i >> 3) ^ (i >> 8)) & 255 for i in range(right + size + 17))
        for value in (0, 0x12a5):
            expected = data[:left] + bytes([value & 255]) * size + data[left + size:]
            invoke("memset", data, left, value, size, expected)
        for name, dest, src in (("memcpy", left, right), ("memcpy", right, left),
                                ("memmove", left, left + 1), ("memmove", left + 1, left),
                                ("memmove", left, left)):
            expected = data[:dest] + data[src:src + size] + data[dest + size:]
            invoke(name, data, dest, src, size, expected)
        equal = data[:right] + data[left:left + size] + data[right + size:]
        invoke("memcmp", equal, left, right, size, equal, 0)
        if size:
            unequal = bytearray(equal)
            unequal[left + size - 1] = 0xff
            unequal[right + size - 1] = 0
            invoke("memcmp", unequal, left, right, size, unequal, 1)
            invoke("memcmp", unequal, right, left, size, unequal, -1)
    return counts


def check_snprintf(request, arch):
    """Call both variadic formatters and check the entire destination and inputs."""
    entries = {}
    for name in ("snprintf", "scnprintf"):
        found = request("lookup", instance_id="core", symbol=name)
        require(found["found"], f"missing {name}")
        entries[name] = found["address"]
    counts = dict.fromkeys(entries, 0)
    abi = "linux_kernel_i386_cdecl" if arch == "x86" else KERNEL_ABI[arch]
    maximum = (1 << (32 if arch == "x86" else 64)) - 1

    def word(n):
        return {"value": hex(n & maximum)}

    def wide(n):
        return {"u64": hex(n & ((1 << 64) - 1))}

    cases = [
        ("ticks=%lu/%d", [word(maximum), word(-2147483648)], f"ticks={maximum}/-2147483648"),
        ("row=%*.*s %llu %#08x", [word(7), word(3), {"buffer": 2}, wide(-1), word(42)],
         "row=    And 18446744073709551615 0x00002a"),
        ("[%#llx] %lld %c%% %u", [wide(0x12345678abcdef01), wide(-(1 << 63)), word(65), word(-1)],
         "[0x12345678abcdef01] -9223372036854775808 A% 4294967295"),
        ("%hhd %hu %+06d/%-4u%03o", [word(254), word(-1), word(42), word(12), word(9)],
         "-2 65535 +00042/12  011"),
        ("%.*s", [word(0), {"buffer": 2}], ""),
    ]
    start, data = 5, bytes(range(128))
    for fmt, args, expected in cases:
        raw = fmt.encode("ascii") + b"\0"
        text = expected.encode("ascii")
        for capacity in sorted({0, 1, 2, len(text), len(text) + 1, len(text) + 7}):
            n = min(len(text), max(0, capacity - 1))
            changed = text[:n] + (b"\0" if capacity else b"")
            output = data[:start] + changed + data[start + len(changed):]
            for name, address in entries.items():
                buffers = (data, raw, b"Android\0")
                request("invoke", invocation={
                    "entry": address, "abi": abi,
                    "limits": {"instructions": 100000, "timeout_microseconds": 10000000},
                    "arguments": [{"buffer": 0, "offset": start}, word(capacity), {"buffer": 1}, *args],
                    "buffers": [{"size": len(buf), "input_hex": buf.hex(), "capture": True} for buf in buffers],
                })
                event = request("run")
                require(event.get("reason") == "invocation_complete", event)
                result = event["invocation"]
                label = f"{name}({fmt!r}, size={capacity})"
                length = len(text) if name == "snprintf" else n
                require(int(result["value"], 16) == length, f"{label} returned the wrong length")
                captured = tuple(bytes.fromhex(b["bytes_hex"]) for b in result["buffers"])
                require(captured == (output, raw, buffers[2]), f"{label} output or sentinel differs")
                counts[name] += 1
    return counts


def dma_layout_argument(text):
    if __package__:
        from .linux_image import unique_object
    else:
        from linux_image import unique_object
    value = json.loads(text, object_pairs_hook=unique_object)
    if not isinstance(value, dict):
        raise ValueError("expected a DMA layout object")
    return value


def check_dma_masks(request, arch, records, explicit=None):
    """Run both mask setters on a guest device with no mapping operations."""
    if __package__:
        from . import prepare_linux_kernel as kernel
    else:
        import prepare_linux_kernel as kernel

    width = 4 if arch == "x86" else 8
    if explicit is None:
        layout = kernel.driver_layouts(records, ["device", "scatterlist"], i386=width == 4)["dma_masks"]
        size = next(r["size"] for r in records if r["name"] == "device")
    else:
        size = max(4096, kernel.dma_mask_span(explicit, width == 4) + 1)
        layout = {key: kernel.guest_unsigned(value) for key, value in explicit.items()}
    slot = (size + 15) & ~7
    require(slot + 16 <= 65536, "DMA device exceeds guest probe storage")
    pointer = layout["dma_mask"]
    coherent = layout["coherent_dma_mask"]
    sync = layout.get("dma_skip_sync_bit")
    source = layout.get("dma_coherent_bit")
    entries = {}
    for name in ("dma_set_mask", "dma_set_coherent_mask"):
        entry = request("lookup", instance_id="core", symbol=name)
        require(entry["found"], f"missing {name}")
        entries[name] = entry["address"]

    calls = 0
    for bits in (64, 63, 56, 52, 48, 44, 40, 36, 33, 32):
        mask = (1 << bits) - 1
        value = mask & ((1 << layout["address_bits"]) - 1)
        for streaming, missing in ((True, False), (True, True), (False, False)):
            name = "dma_set_mask" if streaming else "dma_set_coherent_mask"
            data = bytearray(slot + 16)
            data[slot - 8:] = b"\x5a" * 24
            data[coherent:coherent + 8] = b"\xa5" * 8
            # Start with the opposite sync bit so a missing write is observable.
            if sync is not None:
                skip = source is None or bits % 2 == 1
                if source is not None and skip:
                    data[source // 8] |= 1 << (source % 8)
                if not skip:
                    data[sync // 8] |= 1 << (sync % 8)
            buffer = {"size": len(data), "input_hex": data.hex(), "capture": True}
            if not missing:
                buffer["pointers"] = [{"at": pointer, "buffer": 0, "offset": slot}]
            request("invoke", invocation={
                "entry": entries[name], "abi": KERNEL_ABI[arch],
                "limits": {"instructions": 100000, "events": 4000, "timeout_microseconds": 10000000},
                "arguments": [{"buffer": 0}, {"u64" if width == 4 else "value": hex(mask)}],
                "buffers": [buffer],
            })
            event = request("run")
            require(event.get("reason") == "invocation_complete", event)
            result = event["invocation"]
            captured, = result["buffers"]
            where = f"{name}({bits} bits, null={missing})"
            expected = -5 if missing else 0
            require(int(result["value"], 16) & 0xffffffff == expected & 0xffffffff,
                    f"{where} returned {result['value']}")
            if not missing:
                data[pointer:pointer + width] = (int(captured["address"], 16) + slot).to_bytes(width, "little")
                at = slot if streaming else coherent
                data[at:at + 8] = value.to_bytes(8, "little")
                if streaming and sync is not None:
                    data[sync // 8] ^= 1 << (sync % 8)
            observed = bytes.fromhex(captured["bytes_hex"])
            require(len(observed) == len(data), f"{where} yielded an incomplete capture")
            if observed != data:
                offset = next(i for i, (x, y) in enumerate(zip(data, observed)) if x != y)
                raise ValueError(f"{where} disagrees at byte {offset}")
            calls += 1
    return {"calls": calls, "layout": "explicit" if explicit is not None else "btf",
            "address_bits": layout["address_bits"], "sync_bit": sync, "entries": entries}


def device_ref_layout(kernel, arch, records, offsets):
    """Return a byte offset and a bit offset relative to struct device."""
    if offsets is not None:
        require(len(offsets) == 2, "expected refcount offset and state_initialized bit")
        count, bit = offsets
        size = 4096
    else:
        types = kernel.btf_records(records, kernel.DEVICE_REF_TYPES)
        count = kernel.driver_layouts(records, kernel.DEVICE_REF_TYPES, i386=arch == "x86")["device_refs"]
        dev, obj = types["device"], types["kobject"]
        size = dev["size"]
        base = next(m["offset"] for m in dev["members"] if m["name"] == "kobj")
        flags = [m for m in obj["members"] if m["name"] == "state_initialized"]
        require(len(flags) == 1, "expected one kobject state_initialized flag")
        flag = flags[0]
        pos, bit = flag.get("offset"), flag.get("bitOffset")
        require(type(pos) is int and 0 <= pos <= obj["size"] - 4 and
                flag.get("kind") == "bitfield" and flag.get("type") == "uint32_t" and
                flag.get("size") == 4 and flag.get("bitWidth") == 1 and
                flag.get("storageOffset") == pos and type(bit) is int and bit // 8 == pos,
                "unsupported kobject state_initialized flag")
        bit += 8 * base
    require(type(count) is int and 0 <= count <= 65532 and count % 4 == 0 and
            type(bit) is int and 0 <= bit < 65536 * 8 and not count <= bit // 8 < count + 4,
            "invalid device reference offsets")
    size = max(size, count + 4, bit // 8 + 1)
    require(size <= 65536, "device exceeds guest probe storage")
    return count, bit, size


def check_device_refs(request, arch, records, offsets=None):
    """Check get_device and put_device without releasing the last reference."""
    if __package__:
        from . import prepare_linux_kernel as kernel
    else:
        import prepare_linux_kernel as kernel

    count, bit, size = device_ref_layout(kernel, arch, records, offsets)
    entries = {}
    for name in ("get_device", "put_device"):
        found = request("lookup", instance_id="core", symbol=name)
        require(found["found"], f"missing {name}")
        entries[name] = found["address"]

    limits = {"instructions": 100000, "timeout_microseconds": 10000000}
    require(invoke_words(request, arch, entries["get_device"], 0, limits=limits) == 0,
            "get_device(NULL) returned a non-null pointer")
    invoke_words(request, arch, entries["put_device"], 0, limits=limits)
    calls = 2
    for initial in (1, 2, 3, 7, 15, 31, 127, 255, 256, 1023, 65535, 65536,
                    0xffffff, 0x12345678, 0x3fffffff, 0x7ffffffe):
        data = bytearray(size)
        data[bit // 8] = 1 << (bit % 8)
        data[count:count + 4] = initial.to_bytes(4, "little")
        for name, expected in (("get_device", initial + 1), ("put_device", initial)):
            request("invoke", invocation={
                "entry": entries[name], "abi": KERNEL_ABI[arch], "limits": limits,
                "arguments": [{"buffer": 0}],
                "buffers": [{"size": size, "input_hex": data.hex(), "capture": True}],
            })
            event = request("run")
            require(event.get("reason") == "invocation_complete", event)
            result = event["invocation"]
            captured, = result["buffers"]
            if name == "get_device":
                require(int(result["value"], 16) == int(captured["address"], 16),
                        "get_device returned the wrong pointer")
            data[count:count + 4] = expected.to_bytes(4, "little")
            require(bytes.fromhex(captured["bytes_hex"]) == data,
                    f"{name} disagrees for initial reference count {initial}")
            calls += 1
    return {"calls": calls, "layout": "explicit" if offsets is not None else "btf",
            "refcount": count, "state_initialized_bit": bit, "entries": entries}


def check_device_names(request, arch, records, offsets=None):
    """Compare dev_driver_string's result with the original guest name pointers."""
    if __package__:
        from . import prepare_linux_kernel as kernel
    else:
        import prepare_linux_kernel as kernel

    width = 4 if arch == "x86" else 8
    fields = ("driver", "bus", "class")
    if offsets is None:
        layout = kernel.driver_layouts(records, ["device"], i386=width == 4,
                                       device_names=True)["device_name_layout"]
    else:
        require(len(offsets) == 3, "expected driver, bus and class offsets")
        layout = dict(zip(fields, offsets))
        kernel.check_device_name_layout(layout, width)
    owners = max(layout.values()) + width
    size = owners + 32 * len(fields)
    require(size <= 65536, "device fields exceed guest probe storage")
    entry = request("lookup", instance_id="core", symbol="dev_driver_string")
    require(entry["found"], "missing dev_driver_string")

    # Each owner may be absent, present with a null name, or present
    # with a distinct name. A null name does not skip a present owner.
    calls = 0
    for states in itertools.product(range(3), repeat=3):
        data = bytearray(size)
        pointers = []
        expected = None
        for i, field in enumerate(fields):
            if not states[i]:
                continue
            owner = owners + 32 * i
            pointers.append({"at": layout[field], "buffer": 0, "offset": owner})
            name = owner + 16 if states[i] == 2 else 0
            if name:
                pointers.append({"at": owner, "buffer": 0, "offset": name})
                data[name:name + len(field)] = field.encode("ascii")
            if expected is None:
                expected = name
        buffer = {"size": size, "input_hex": data.hex(), "capture": True}
        if pointers:
            buffer["pointers"] = pointers
        request("invoke", invocation={
            "entry": entry["address"], "abi": KERNEL_ABI[arch],
            "limits": {"instructions": 100000, "timeout_microseconds": 10000000},
            "arguments": [{"buffer": 0}], "buffers": [buffer],
        })
        event = request("run")
        require(event.get("reason") == "invocation_complete", event)
        result = event["invocation"]
        captured, = result["buffers"]
        base = int(captured["address"], 16)
        for pointer in pointers:
            at = pointer["at"]
            data[at:at + width] = (base + pointer["offset"]).to_bytes(width, "little")
        require(bytes.fromhex(captured["bytes_hex"]) == data, "dev_driver_string changed its input")
        value = int(result["value"], 16)
        if expected is None:
            require(value and request("read", address=hex(value), size=1)["bytes_hex"] == "00",
                    "expected a non-null empty device name")
        else:
            address = base + expected if expected else 0
            require(value == address, f"dev_driver_string{states} returned {value:#x}, expected {address:#x}")
        calls += 1
    return {"calls": calls, "layout": "btf" if offsets is None else "explicit", "offsets": layout}


def check_bitmap_logic(request, arch):
    """Exercise the kernel's exported unsigned-long bitmap operations."""
    width = 4 if arch == "x86" else 8
    word = 8 * width
    sizes = (0, 1, 3, word - 1, word, word + 1, word + 3, 2 * word, 2 * word + 3,
             259, 1025, 32769)
    edits = {"and": 2, "andnot": 2, "or": 2, "xor": 2, "complement": 1, "replace": 3}
    tests = {"equal": 2, "or_equal": 3, "intersects": 2, "subset": 2}
    entries = {}
    for op in (*edits, *tests):
        name = "__bitmap_" + op
        entry = request("lookup", instance_id="core", symbol=name)
        require(entry["found"], f"missing {name}")
        entries[op] = entry["address"]

    # Use Python integers so the reference need not reproduce the kernel's
    # loops. Vary padding independently of bits within the logical interval.
    for i, bits in enumerate(sizes):
        size = (bits + word - 1) // word * width
        whole = (1 << (size * 8)) - 1
        mask = (1 << bits) - 1
        a = int.from_bytes(b"\xa5" * size, "little")
        b = (a ^ (whole ^ mask), a ^ whole, a | 2, a ^ ((mask + 1) >> 1))[i % 4]
        c = (a | b) ^ (whole ^ mask if i % 2 == 0 else 1)
        expected = {
            "and": a & b & mask, "andnot": a & ~b & mask, "or": a | b, "xor": a ^ b,
            "complement": whole ^ a, "replace": (a & ~c) | (b & c),
            "equal": not ((a ^ b) & mask), "or_equal": not (((a | b) ^ c) & mask),
            "intersects": bool(a & b & mask), "subset": not (a & ~b & mask),
        }
        offsets = [width + j * (size + width) for j in range(4)]
        data = bytearray(b"\x69" * (offsets[-1] + size + width))
        for start, value in zip(offsets[:3], (a, b, c)):
            data[start:start + size] = value.to_bytes(size, "little")

        for op, sources in (edits | tests).items():
            pointers = offsets[:sources]
            want = data.copy()
            if op in edits:
                # Alternate independent output with exact in-place updates,
                # including use of the mask itself as the destination.
                dst = (offsets[-1], *pointers)[i % (sources + 1)]
                pointers = [dst, *pointers]
                want[dst:dst + size] = expected[op].to_bytes(size, "little")
            arguments = [{"buffer": 0, "offset": n} for n in pointers]
            request("invoke", invocation={
                "entry": entries[op], "abi": KERNEL_ABI[arch],
                "limits": {"instructions": 150000, "timeout_microseconds": 10000000},
                "arguments": arguments + [{"value": bits}],
                "buffers": [{"size": len(data), "input_hex": data.hex(), "capture": True}],
            })
            event = request("run")
            require(event.get("reason") == "invocation_complete", event)
            result = event["invocation"]
            buffer, = result["buffers"]
            label = f"__bitmap_{op}({bits})"
            require(bytes.fromhex(buffer["bytes_hex"]) == want, f"{label} changed unexpected bits")
            if op in tests or op in ("and", "andnot"):
                # Older kernels return int, newer ones return bool.
                value = int(result["value"], 16) & 0xff
                require(value == bool(expected[op]), f"{label} returned {value}")
    return {"calls": len(entries) * len(sizes), "word_bits": word}


def check_byte_search(request, arch):
    """Check guest pointers, bounded binary comparisons and memscan's int conversion."""
    entries = {}
    for name in ("memchr", "memchr_inv", "memscan", "bcmp"):
        found = request("lookup", instance_id="core", symbol=name)
        if found["found"]:
            entries[name] = found["address"]
    for name in ("memchr", "memchr_inv", "memscan"):
        require(name in entries, f"missing {name}")
    counts = dict.fromkeys(entries, 0)

    def invoke(name, data, start, arg, size):
        other = {"buffer": 0, "offset": arg} if name == "bcmp" else {"value": arg}
        request("invoke", invocation={
            "entry": entries[name], "abi": KERNEL_ABI[arch],
            "limits": {"instructions": 100000, "timeout_microseconds": 10000000},
            "arguments": [{"buffer": 0, "offset": start}, other, {"value": size}],
            "buffers": [{"size": len(data), "input_hex": data.hex(), "capture": True}],
        })
        event = request("run")
        require(event.get("reason") == "invocation_complete", event)
        result = event["invocation"]
        buffer, = result["buffers"]
        require(bytes.fromhex(buffer["bytes_hex"]) == data, f"{name} changed its input")
        counts[name] += 1
        return int(result["value"], 16), int(buffer["address"], 16)

    def search(name, data, start, byte, size, offset):
        value, base = invoke(name, data, start, byte, size)
        expected = 0 if offset is None else base + start + offset
        require(value == expected, f"{name}({start}, {byte}, {size}) returned {value:#x}, "
                f"expected {expected:#x}")

    # Some kernels compare a full int. Others first convert it to u8.
    value, base = invoke("memscan", b"\x00\xa5\x00", 1, 0x1a5, 1)
    require(value in (base + 1, base + 2), "invalid memscan int probe")
    low_byte = value == base + 1
    for size in (0, 1, 3, 7, 8, 15, 16, 31, 32, 63, 64, 65, 257, 1025):
        start = 1 + size % 17
        cases = [(None, 0, 0xa5)]
        if size:
            cases.extend(((0, 0xff, 0), (size - 1, 0, 0xa5)))
        for pos, fill, target in cases:
            payload = bytearray([fill]) * size
            if pos is not None:
                payload[pos] = target
                payload[-1] = target
            data = bytes([target]) * start + payload + bytes([target])
            search("memchr", data, start, 0xffffff00 | target, size, pos)
            search("memchr_inv", data, start, 0x100 | fill, size, pos)
            end = size if pos is None else pos
            search("memscan", data, start, target, size, end)
            search("memscan", data, start, 0xffffff00 | target, size, end if low_byte else size)
            if "bcmp" in entries:
                other = bytes([fill]) * (size + 1)
                value, _ = invoke("bcmp", data + other, start, len(data), size)
                require(((value & 0xffffffff) == 0) == (pos is None),
                        f"bcmp returned the wrong equality result for {size} bytes")
    return {"entries": entries, "calls": counts, "memscan_low_byte": low_byte}


def check_seq_file(request, arch):
    """Check seq_file writers against the raw, in-memory guest layout."""
    entries = {}
    for name in ("seq_putc", "seq_write", "seq_puts", "__seq_puts"):
        result = request("lookup", instance_id="core", symbol=name)
        if result["found"]:
            entries[name] = result["address"]
    for name in ("seq_putc", "seq_write"):
        require(name in entries, f"missing {name}")
    require("seq_puts" in entries or "__seq_puts" in entries, "missing seq_puts and __seq_puts")
    width = 4 if arch == "x86" else 8
    counts = dict.fromkeys(entries, 0)

    def word(value):
        return value.to_bytes(width, "little")

    def invoke(name, payload, offset, room):
        # Guard bytes expose writes past the guest word or record.
        size = offset + room
        seq = bytearray(b"\xad" * width + bytes(width) + word(size) +
                        word(int(offset != 0)) + word(offset) + b"\xcd" * 32)
        data = bytearray(b"\x91" * (size + 19))
        arguments = [{"buffer": 0, "offset": width}]
        buffers = [{"size": len(seq), "input_hex": seq.hex(), "capture": True,
                    "pointers": [{"at": width, "buffer": 1, "offset": 7}]},
                   {"size": len(data), "input_hex": data.hex(), "capture": True}]
        if name == "seq_putc":
            arguments.append({"value": payload[0]})
        else:
            arguments.append({"buffer": 2})
            buffers.append({"size": len(payload) + 16, "input_hex": payload.hex(),
                            "capture": True})
            if name == "seq_write":
                arguments.append({"value": len(payload)})
        request("invoke", invocation={"entry": entries[name], "abi": KERNEL_ABI[arch],
                                      "arguments": arguments, "buffers": buffers})
        event = request("run")
        label = f"{name}({len(payload)} bytes, {offset} used, {room} free)"
        if event.get("reason") != "invocation_complete":
            raise ValueError(f"{label} stopped {event}")
        result = event["invocation"]
        head, dest, *source = result["buffers"]
        seq[width:2 * width] = word(int(dest["address"], 16) + 7)
        count = offset + min(room, len(payload))
        seq[4 * width:5 * width] = word(count)
        fits = len(payload) < room or (name == "seq_putc" and room == 1)
        if fits:
            data[7 + offset:7 + offset + len(payload)] = payload
        if name == "seq_write":
            value = int(result["value"], 16) & 0xffffffff
            require(value == (0 if fits else 0xffffffff), f"{label} wrong return code")
        require(bytes.fromhex(head["bytes_hex"]) == seq, f"{label} wrong seq_file fields")
        require(bytes.fromhex(dest["bytes_hex"]) == data, f"{label} wrong destination")
        if name != "seq_putc":
            require(len(source) == 1 and bytes.fromhex(source[0]["bytes_hex"]) == payload + bytes(16),
                    f"{label} changed the source")
        counts[name] += 1

    for name in entries:
        if name == "seq_putc":
            for offset in (0, 3, 31):
                for room in (0, 1, 2):
                    invoke(name, b"\xe5", offset, room)
            continue
        for size in (0, 1, 5, 32, 129):
            payload = (bytes(range(size)) if name == "seq_write" else b"z" * size)
            for room in sorted({0, max(0, size - 1), size, size + 1}):
                invoke(name, payload, (size * 3) % 17, room)
    return counts


def check_decimal(request, arch):
    """Check num_to_str output, byte counts and no-write failures."""
    found = request("lookup", instance_id="core", symbol="num_to_str")
    require(found["found"], "missing num_to_str")
    inputs = (0, 1, 9, 10, 11, 99, 100, 101, 999, 1000, 9999, 10000,
              10**8 - 1, 10**8, 10**8 + 1, 2**32 - 1, 2**32, 2**32 + 1,
              10**16 - 1, 10**16, 10**16 + 1, 2**63 - 1, 2**63, 2**64 - 1)
    # High-bit bytes cannot coincide with a digit, a space or a terminator.
    initial = bytes(range(128, 192))
    calls = 0
    for number in inputs:
        digits = str(number).encode("ascii")
        length = len(digits)
        start = 8 + length % 4
        for size, width in ((length, 0), (length - 1, 0), (length + 3, length + 3),
                            (length + 2, length + 3), (32, length - 1), (32, 32)):
            invocation = {
                "entry": found["address"], "abi": KERNEL_ABI[arch],
                "arguments": [{"buffer": 0, "offset": start}, {"value": size},
                              {"u64": hex(number)}, {"value": width}],
                "buffers": [{"size": len(initial), "input_hex": initial.hex(), "capture": True}],
            }
            request("invoke", invocation=invocation)
            event = request("run")
            label = f"num_to_str(size={size}, num={number}, width={width})"
            require(event.get("reason") == "invocation_complete", f"{label} stopped {event}")
            result = event["invocation"]
            expected = digits.rjust(width) if max(length, width) <= size else b""
            count = int(result["value"], 16) & 0xffffffff
            require(count == len(expected), f"{label} returned {count}, expected {len(expected)}")
            buffer, = result["buffers"]
            actual = bytes.fromhex(buffer["bytes_hex"])
            require(actual == initial[:start] + expected + initial[start + len(expected):],
                    f"{label} wrote incorrect digits, padding or guard bytes")
            calls += 1
    return {"num_to_str": calls}


def check_tty_baud(request, arch):
    """Check tty_termios_encode_baud_rate on x86 and arm64 ktermios."""
    name = "tty_termios_encode_baud_rate"
    result = request("lookup", instance_id="core", symbol=name)
    require(result["found"], f"missing {name}")
    rates = (0, 50, 75, 110, 134, 150, 200, 300, 600, 1200, 1800, 2400, 4800,
             9600, 19200, 38400, 57600, 115200, 230400, 460800, 500000, 576000,
             921600, 1000000, 1152000, 1500000, 2000000, 2500000, 3000000,
             3500000, 4000000)
    # Input speed, output speed, initial and expected c_cflag. BOTHER (0x1000)
    # requests an exact match. Input speed bits are shifted left by 16.
    cases = (
        (9600, 0, 0x100014b0, 0x4b0),
        (0, 57600, 0, 0x1001),
        (9600, 115200, 0, 0x000d1002),
        (9600, 115200, 0xffffffff, 0xeffdfff2),
        (9601, 9600, 0x100014b0, 0x100004bd),
        (9600, 9601, 0x1000, 0x000d1000),
        (9600, 9601, 0x10000000, 0x000d000d),
        (9740, 9740, 0, 0xd),
        (9740, 9740, 0x1000, 0x1000),
        (9740, 9740, 0x10000000, 0x1000000d),
        (9400, 9788, 0x123404b1, 0x123004bd),
        (12345, 67890, 0, 0x10001000),
        (120000, 120000, 0, 0x1000),
        (1, 50, 0x10000000, 0x10000001),
        (4200000000, 0xffffffff, 0, 0x10001000),
    )

    def invoke(ispeed, ospeed, initial, flags):
        # Eight guard bytes on either side of the 44-byte ktermios.
        expected = bytearray(range(60))
        struct.pack_into("<I", expected, 16, initial)
        request("invoke", invocation={
            "entry": result["address"], "abi": KERNEL_ABI[arch],
            "arguments": [{"buffer": 0, "offset": 8}, {"value": ispeed}, {"value": ospeed}],
            "buffers": [{"size": len(expected), "input_hex": expected.hex(), "capture": True}],
        })
        event = request("run")
        label = f"{name}({ispeed}, {ospeed}, c_cflag={initial:#x})"
        if event.get("reason") != "invocation_complete":
            raise ValueError(f"{label} stopped {event}")
        buf, = event["invocation"]["buffers"]
        actual = bytes.fromhex(buf["bytes_hex"])
        struct.pack_into("<I", expected, 16, flags)
        struct.pack_into("<II", expected, 44, ispeed if ospeed else 0, ospeed)
        require(actual == expected, f"{label} wrong ktermios or guard bytes "
                f"(expected {expected.hex()}, got {actual.hex()})")

    for index, rate in enumerate(rates):
        # B0..B38400 use 0..15. Higher rates start at B57600 (0x1001).
        encoded = index if index < 16 else 0x1001 + index - 16
        invoke(rate, rate, 0x4b0, 0x4b0 | encoded)
    for case in cases:
        invoke(*case)
    return {"standard": len(rates), "edge": len(cases)}


def check_calendar(request, arch):
    """Exercise time64 and the available RTC helpers without reading a host clock."""
    entries = {}
    for name in ("mktime64", "time64_to_tm", "rtc_time64_to_tm", "rtc_tm_to_time64",
                 "rtc_valid_tm", "rtc_month_days", "rtc_year_days"):
        found = request("lookup", instance_id="core", symbol=name)
        if found["found"]:
            entries[name] = found["address"]
        else:
            require(name.startswith("rtc_"), f"missing {name}")
    counts = dict.fromkeys(entries, 0)
    # Linux struct tm has a long year and no DST field. The RTC struct has
    # nine ints. Padding inside struct tm is unspecified, even on output.
    tm = struct.Struct("<8i" if arch == "x86" else "<5i4xqii")
    rtc = struct.Struct("<9i")
    epoch = datetime(1970, 1, 1)
    mask = (1 << 64) - 1

    def record(name, fields, *args, expected=None):
        layout = tm if name == "time64_to_tm" else rtc
        before = b"\xa5" * layout.size if expected is None else layout.pack(*fields)
        raw = b"\xbc" * 16 + before + b"\x5e" * 16
        spec = {"entry": entries[name], "abi": KERNEL_ABI[arch],
                "arguments": [*args, {"buffer": 0, "offset": 16}],
                "buffers": [{"size": len(raw), "input_hex": raw.hex(), "capture": True}]}
        if name == "rtc_tm_to_time64":
            spec["return_u64"] = True
        request("invoke", invocation=spec)
        event = request("run")
        label = f"{name} {fields}"
        require(event.get("reason") == "invocation_complete", f"{label} stopped {event}")
        result = event["invocation"]
        buffer, = result["buffers"]
        actual = bytes.fromhex(buffer["bytes_hex"])
        require(len(actual) == len(raw) and actual[:16] == raw[:16] and actual[-16:] == raw[-16:],
                f"{label} wrote outside its record")
        observed = layout.unpack(actual[16:-16])
        require(observed == fields, f"{label} observed {observed}")
        if expected is not None:
            width = mask if name == "rtc_tm_to_time64" else 0xffffffff
            value = int(result["value"], 16) & width
            require(value == (expected & width), f"{label} returned {value}, expected {expected}")
        counts[name] += 1

    def fields_at(seconds):
        t = epoch + timedelta(seconds=seconds)
        return (t.second, t.minute, t.hour, t.day, t.month - 1, t.year - 1900,
                (t.weekday() + 1) % 7, t.timetuple().tm_yday - 1)

    # Both sides of the signed and unsigned 32-bit cutovers, a leap century,
    # a non-leap century, and dates on both sides of the Unix epoch.
    for stamp in (-2203891200, -(1 << 31) - 1, -86400, -1, 0, 1, 86399, 86400,
                  951782400, 0x7fffffff, 0x80000000, 0xffffffff, 1 << 32,
                  4107542400, 13574563200, 253402214400):
        second, minute, hour, day, month, year, weekday, yday = fields_at(stamp)
        actual = invoke_words(request, arch, entries["mktime64"], year + 1900, month + 1,
                              day, hour, minute, second, return_u64=True)
        require(actual == (stamp & mask), f"mktime64 returned {actual}, expected {stamp}")
        counts["mktime64"] += 1
        wide = {"u64": hex(stamp & mask)}
        for offset in (0, 19800, -28800):
            record("time64_to_tm", fields_at(stamp + offset), wide, {"value": hex(offset & 0xffffffff)})
        if stamp < 0:
            continue
        fields = (second, minute, hour, day, month, year, weekday, yday + 1, 0)
        if "rtc_time64_to_tm" in entries:
            record("rtc_time64_to_tm", fields, wide)
        if "rtc_tm_to_time64" in entries:
            record("rtc_tm_to_time64", fields, expected=stamp)
        if "rtc_valid_tm" in entries:
            record("rtc_valid_tm", fields, expected=0)
        for name, args, expected in (
                ("rtc_month_days", (month, year + 1900), calendar.monthrange(year + 1900, month + 1)[1]),
                ("rtc_year_days", (day, month, year + 1900), yday)):
            if name in entries:
                value = invoke_words(request, arch, entries[name], *args) & 0xffffffff
                require(value == expected, f"{name}{args} returned {value}, expected {expected}")
                counts[name] += 1

    if "rtc_valid_tm" in entries:
        for index, value in enumerate((60, 60, 24, 0, 12, 69)):
            bad = [0, 0, 0, 1, 0, 70, 4, 1, 0]
            bad[index] = value
            record("rtc_valid_tm", tuple(bad), expected=-22)
        record("rtc_valid_tm", (0, 0, 0, 29, 1, 200, 0, 0, 0), expected=-22)
    return counts


def check_bit_counts(request, arch):
    """Check every available software population count against the input bits."""
    cases = {}
    for width in (32, 8, 16, 64):
        name = f"__sw_hweight{width}"
        found = request("lookup", instance_id="core", symbol=name)
        if not found["found"]:
            require(width != 32, f"missing {name}")
            continue
        mask = (1 << width) - 1
        inputs = [0, mask, mask - 1, mask // 3, mask // 3 * 2]
        inputs.extend(1 << bit for bit in range(width))
        if width == 64:
            inputs.extend((0xffffffff, 1 << 32 | 1, 0xfedcba9876543210))
        for x in inputs:
            actual = invoke_words(request, arch, found["address"], x, u64=width == 64)
            expected = bin(x).count("1")
            require(actual == expected, f"{name}({x:#x}) returned {actual}, expected {expected}")
        cases[name] = len(inputs)
    return cases


def check_ticks(request, arch, configured):
    """Check the running guest's conversions against USER_HZ and any IKCONFIG."""
    entries = {}

    def convert(name, number):
        if name not in entries:
            found = request("lookup", instance_id="core", symbol=name)
            require(found["found"], f"missing {name}")
            entries[name] = found["address"]
        return invoke_words(request, arch, entries[name], number)

    # Some GKI builds retain clock_t_to_jiffies in kallsyms but omit it
    # from the public export table. Only invoke a resolved guest entry.
    source = "clock_t_to_jiffies"
    found = request("lookup", instance_id="core", symbol=source)
    if found["found"]:
        entries[source] = found["address"]
        hz = convert(source, 100)
    else:
        # Two subsecond intervals avoid both MAX_JIFFY_OFFSET saturation
        # in millisecond conversions and fixed-point error at a whole
        # second. Each interval rounds up, so their sum is HZ + 1.
        source = "__usecs_to_jiffies"
        before = convert(source, 499999)
        after = convert(source, 500001)
        hz = before + after - 1
        require((before, after) == ((hz + 1) // 2, hz // 2 + 1),
                "kernel disagrees on ticks per second")
    require(12 <= hz < 12288, f"unexpected kernel tick frequency {hz}")
    if configured is not None:
        require(str(hz) == configured, f"measured {hz} Hz differs from CONFIG_HZ={configured}")
    max_offset = (1 << (30 if arch == "x86" else 62)) - 2
    max_ms = (1 << 31) - 1
    if hz > 1000:
        max_ms = min(max_ms, convert("jiffies_to_msecs", max_offset) & 0xffffffff)
    for value in (0, 1, 7, 999, 1000, 1001, 0x80000000):
        expected = max_offset if value > max_ms else (value * hz + 999) // 1000
        require(convert("__msecs_to_jiffies", value) == expected,
                f"millisecond conversion differs for {value} at {hz} Hz")
    for value in (0, 1, 1000, 3334):
        require(convert("__usecs_to_jiffies", value) == (value * hz + 999999) // 1000000,
                f"microsecond conversion differs for {value} at {hz} Hz")
    result = {"entries": entries, "tick_hz": hz, "source": source}
    name = "jiffies64_to_nsecs"
    found = request("lookup", instance_id="core", symbol=name)
    if found["found"]:
        entries[name] = found["address"]
        # Integer nanoseconds per tick use wrapping multiplication. With
        # a fractional tick, keep the product in range before division.
        last = (1 << 64) - 1 if 1_000_000_000 % hz == 0 else (1 << 33) - 1
        inputs = (0, 1, hz, 0xffffffff, 1 << 32, (1 << 32) + 1, last)
        for value in inputs:
            actual = invoke_words(request, arch, entries[name], value, u64=True, return_u64=True)
            expected = (value * 1_000_000_000 // hz) & ((1 << 64) - 1)
            require(actual == expected, f"{name}({value:#x}) returned {actual}, expected {expected}")
        result["nsec_cases"] = len(inputs)
    return result


def current_task(request, arch):
    """Locate the current task of this isolated kernel guest."""
    report = request("inspect")["environment_report"]
    if arch == "aarch64":
        require(int(report.get("current_task_size", "0"), 16) >= 8,
                "missing arm64 current_task")
        return int(report["current_task_base"], 16), "sp_el0"

    def symbol(name):
        result = request("lookup", instance_id="core", symbol=name)
        return int(result["address"], 16) if result["found"] else None

    # On x86 the first field of pcpu_hot is the current task pointer.
    # Accept a linked address or an offset into the reported per-CPU area.
    # A standalone image without a separate area must use a linked address.
    width = 4 if arch == "x86" else 8
    base, size = int(report["base"], 16), int(report["size"], 16)
    task = symbol("init_task")
    require(task and base <= task <= base + size - width and task % width == 0,
            "missing or out-of-image init_task")
    per_cpu = "per_cpu_base" in report
    if per_cpu:
        base, size = int(report["per_cpu_base"], 16), int(report["per_cpu_size"], 16)
    for name in ("current_task", "pcpu_hot"):
        address = symbol(name)
        if address is None:
            continue
        if per_cpu and address < size:
            address += base
        if base <= address <= base + size - width and address % width == 0:
            data = request("read", address=hex(address), size=width)
            if bytes.fromhex(data["bytes_hex"]) == task.to_bytes(width, "little"):
                return task, name
    raise ValueError("cannot confirm that the x86 current task is init_task")


def check_rcu_read(request, arch, records, offsets=None):
    """Observe a complete nested read section on the image's own current task."""
    if __package__:
        from .prepare_linux_kernel import prepare_rcu_read
    else:
        from prepare_linux_kernel import prepare_rcu_read

    task, source = current_task(request, arch)
    reader = {"task": task}
    if offsets is not None:
        reader["nesting_offset"], reader["special_offset"] = offsets
    prepare_rcu_read({"rcu_read": reader}, arch, records)
    nesting, special = reader["nesting_offset"], reader["special_offset"]
    report = request("inspect")["environment_report"]
    if arch == "aarch64":
        end = task + int(report["current_task_size"], 16)
    else:
        end = int(report["base"], 16) + int(report["size"], 16)
    require(task + max(nesting, special) + 4 <= end, "RCU fields exceed guest task storage")
    entries = {}
    for name in ("__rcu_read_lock", "__rcu_read_unlock"):
        found = request("lookup", instance_id="core", symbol=name)
        require(found["found"], f"missing {name}")
        entries[name] = found["address"]

    def check(depth):
        for offset, expected in ((nesting, depth), (special, 0)):
            data = request("read", address=hex(task + offset), size=4)
            require(bytes.fromhex(data["bytes_hex"]) == expected.to_bytes(4, "little"),
                    f"RCU task offset {offset} expected {expected}, got {data['bytes_hex']}")

    # Do not enter a busy task or run the slow path for pending callbacks.
    check(0)
    calls = 0
    for count in (1, 2, 3, 6):
        for lock, depths in ((True, range(1, count + 1)), (False, range(count - 1, -1, -1))):
            entry = entries["__rcu_read_lock" if lock else "__rcu_read_unlock"]
            for depth in depths:
                invoke_words(request, arch, entry, limits={"instructions": 5000, "events": 2000})
                calls += 1
                check(depth)
    return {"entries": entries, "calls": calls, "task_source": source,
            "layout": "btf" if records is not None else "explicit",
            "nesting_offset": nesting, "special_offset": special}


def check_interruptible_sleep(request, arch, ticks):
    """Measure the image's msleep_interruptible rounding with no actual wait."""
    found = request("lookup", instance_id="core", symbol="msleep_interruptible")
    require(found["found"], "missing msleep_interruptible")
    entry = found["address"]
    hz = ticks["tick_hz"]
    convert = request("lookup", instance_id="core", symbol="jiffies_to_msecs")
    require(convert["found"] or 1000 % hz == 0,
            "missing jiffies_to_msecs for fractional milliseconds per tick")

    def milliseconds(count):
        if convert["found"]:
            return invoke_words(request, arch, convert["address"], count) & 0xffffffff
        return count * (1000 // hz) & 0xffffffff

    task, source = current_task(request, arch)
    address = hex(task)

    def flags():
        return bytes.fromhex(request("read", address=address, size=1)["bytes_hex"])

    # Only touch the low byte of thread_info.flags. Bit 2 on x86 is
    # TIF_SIGPENDING or, on newer kernels, TIF_NOTIFY_SIGNAL. Either makes
    # signal_pending() true. On arm64 TIF_SIGPENDING is bit 0.
    saved = flags()
    pending = bytes([saved[0] | (1 if arch == "aarch64" else 4)])
    inputs = (0, 1, 2, 3, 4, 5, 7, 9, 10, 11, 32, 40, 100, 327, 999, 1000,
              1001, 65535, 123457, 1010101, 0x7fffffff)
    try:
        request("write", address=address, bytes_hex=pending.hex())
        require(flags() == pending, "guest task flags did not retain the pending bit")
        for ms in inputs:
            count = invoke_words(request, arch, ticks["entries"]["__msecs_to_jiffies"], ms)
            actual = invoke_words(request, arch, entry, ms,
                                  limits={"instructions": 5000, "events": 2000})
            # Older kernels add one tick, even for msleep_interruptible(0).
            if ms == 0:
                extra = actual != 0
            expected = milliseconds(count + int(extra))
            require(actual == expected, f"msleep_interruptible({ms}) returned {actual}, "
                    f"expected {expected} at {hz} Hz")
        require(flags() == pending, "interruptible sleep changed guest task flags")
    finally:
        request("write", address=address, bytes_hex=saved.hex())
        require(flags() == saved, "failed to restore guest task flags")
    return {"entry": entry, "cases": len(inputs), "task_source": source,
            "msleep_extra_tick": extra, "jiffies_to_msecs": convert.get("address")}


def use_shadow_call_stack(arch, kernel_config, requested):
    # Some arm64 builds use X18 as scratch. Only enforce a balanced X18
    # when the image or its caller identifies a shadow call stack build.
    if arch != "aarch64":
        require(not requested, "--shadow-call-stack requires arm64")
        return False
    configured = kernel_config.get("CONFIG_SHADOW_CALL_STACK")
    require(not requested or configured in (None, "y"),
            "--shadow-call-stack conflicts with CONFIG_SHADOW_CALL_STACK")
    return requested or configured == "y"


def call(cli, directory, options, arch, kernel_config):
    modules = {"modules": [{"id": "core", "image": str(directory / "payload")}]}
    config = {
        "environment": {"kind": "linux-kernel", "module_id": "core",
                        "cpu": {"backend": options.backend}, "symbol": "int_sqrt",
                        "arguments": [1764]},
        "run": {"limits": {"instructions": 100000}},
    }
    shadow = use_shadow_call_stack(arch, kernel_config, options.shadow_call_stack)
    if shadow:
        config["environment"]["shadow_call_stack"] = True
    if options.bitmap_logic:
        config["run"]["limits"]["instructions"] += 2000000
    if options.dma_masks:
        config["run"]["limits"]["instructions"] += 3000000
    if options.device_refs:
        config["run"]["limits"]["instructions"] += 3400000
    multiple_calls = (options.byte_search or options.snprintf or options.device_names or
                      options.device_refs or options.bitmap_logic or options.dma_masks)
    if multiple_calls:
        # Multiple calls share a run budget. Each invocation also has
        # its own timeout and instruction limit.
        config["run"]["limits"]["timeout_microseconds"] = options.timeout * 1000000
    if options.mount_options:
        config["environment"]["heap"] = {"size": 8192, "fill": 0xa5}
    if options.rcu_read:
        require(kernel_config.get("CONFIG_PREEMPT_RCU") != "n", "--rcu-read requires CONFIG_PREEMPT_RCU")
    rcu_records = device_records = dma_records = ref_records = None
    owners = ("device", "device_driver", "bus_type", "class")
    masks = ("device", "scatterlist")
    types = []
    if options.rcu_read and options.rcu_offsets is None:
        types.append("task_struct")
    if options.device_names and options.device_offsets is None:
        types.extend(owners)
    if options.dma_masks and options.dma_layout is None:
        types.extend(masks)
    need_refs = options.device_refs and options.device_ref_offsets is None
    if types or need_refs:
        if __package__:
            from .prepare_linux_kernel import DEVICE_REF_TYPES, read_kernel_types
        else:
            from prepare_linux_kernel import DEVICE_REF_TYPES, read_kernel_types
        if need_refs:
            types.extend(DEVICE_REF_TYPES)
        types = list(dict.fromkeys(types))
        records = read_kernel_types(cli, directory / "payload", options.timeout, types)
        if "task_struct" in types:
            rcu_records = [r for r in records if r["name"] == "task_struct"]
        if "device_driver" in types:
            device_records = [r for r in records if r["name"] in owners]
        if "scatterlist" in types:
            dma_records = [r for r in records if r["name"] in masks]
        if need_refs:
            ref_records = [r for r in records if r["name"] in DEVICE_REF_TYPES]
    measure_ticks = options.ticks or options.interruptible_sleep
    paused = (options.parameters or measure_ticks or options.edge_cases or options.rcu_read or
              options.bit_counts or options.mount_options or options.memory_ops or
              options.seq_file or options.tty_baud or options.calendar or options.decimal or
              multiple_calls)
    if paused:
        config["run"]["pause_stages"] = ["loaded"]
        if arch == "aarch64" and (options.parameters or measure_ticks or options.mount_options or
                                  options.memory_ops or options.seq_file or options.tty_baud or
                                  options.calendar or options.decimal or options.rcu_read or multiple_calls):
            task_size = 16384
            if options.rcu_read:
                end = rcu_records[0]["size"] if rcu_records else max(options.rcu_offsets) + 4
                require(0 < end <= 65536, "invalid arm64 task size for --rcu-read")
                task_size = max(task_size, (end + 4095) & ~4095)
            config["environment"]["current_task"] = {"size": task_size}
    for name, value in (("modules", modules), ("call", config)):
        (directory / (name + ".json")).write_text(json.dumps(value), encoding="utf-8")
    command = [cli, "execution", "call.json", "--modules=modules.json"]
    with tempfile.TemporaryFile() as errors, subprocess.Popen(
        command, cwd=directory, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=errors,
    ) as process:
        # A run completes asynchronously. Closing stdin or pipelining quit
        # while the CPU is active requests a pause.
        timer = threading.Timer(options.timeout, process.kill)
        timer.start()

        def receive():
            line = process.stdout.readline()
            if not line:
                errors.seek(0)
                detail = errors.read(2048).decode(errors="replace").strip()
                raise ValueError(detail or "execution ended early or timed out")
            return json.loads(line)

        counter = 0

        def request(op, **fields):
            nonlocal counter
            counter += 1
            identifier = str(counter)
            line = json.dumps({"id": identifier, "op": op, **fields}) + "\n"
            process.stdin.write(line.encode())
            process.stdin.flush()
            reply = receive()
            require(reply.get("id") == identifier and reply.get("ok"), reply)
            return reply["result"]

        try:
            ready = receive()
            require(ready.get("type") == "created", ready)
            event = request("run")
            checks = {"shadow_call_stack": shadow} if arch == "aarch64" else {}
            if paused:
                require(event.get("stage") == "loaded", event)
                if options.edge_cases:
                    checks["sqrt_cases"] = check_roots(request, arch)
                if options.bit_counts:
                    checks["bit_counts"] = check_bit_counts(request, arch)
                if options.memory_ops:
                    checks["memory_ops"] = check_memory_ops(request, arch)
                if options.snprintf:
                    checks["formatted_output"] = check_snprintf(request, arch)
                if options.device_refs:
                    checks["device_refs"] = check_device_refs(request, arch, ref_records,
                                                               options.device_ref_offsets)
                if options.device_names:
                    checks["device_names"] = check_device_names(request, arch, device_records,
                                                                 options.device_offsets)
                if options.dma_masks:
                    checks["dma_masks"] = check_dma_masks(request, arch, dma_records, options.dma_layout)
                if options.bitmap_logic:
                    checks["bitmap_logic"] = check_bitmap_logic(request, arch)
                if options.byte_search:
                    checks["byte_search"] = check_byte_search(request, arch)
                if options.seq_file:
                    checks["seq_file"] = check_seq_file(request, arch)
                if options.decimal:
                    checks["decimal"] = check_decimal(request, arch)
                if options.tty_baud:
                    checks["tty_baud"] = check_tty_baud(request, arch)
                if options.calendar:
                    checks["calendar"] = check_calendar(request, arch)
                if options.parameters:
                    checks["parameters"] = check_parameters(request, arch)
                if options.mount_options:
                    checks["mount_options"] = check_mount_options(request, arch)
                if measure_ticks:
                    checks["ticks"] = check_ticks(request, arch, kernel_config.get("CONFIG_HZ"))
                if options.rcu_read:
                    checks["rcu_read"] = check_rcu_read(request, arch, rcu_records, options.rcu_offsets)
                if options.interruptible_sleep:
                    require(kernel_config.get("CONFIG_THREAD_INFO_IN_TASK") != "n",
                            "interruptible sleep requires thread_info in task_struct")
                    checks["interruptible_sleep"] = check_interruptible_sleep(
                        request, arch, checks["ticks"])
                request("resume")
                event = request("run")
            require(event.get("state") == "completed", event)
            report = request("inspect")["environment_report"]
            request("quit")
            require(process.wait() == 0, "execution CLI failed")
            return report, checks
        finally:
            timer.cancel()
            if process.poll() is None:
                process.kill()


def check_unary_source(mode, code, name):
    # Both decompilers can emit helper declarations and definitions first.
    pattern = rb"\b" + re.escape(name.encode()) + rb"\s*\(([^()]*)\)\s*\{"
    definition = re.search(pattern, code)
    require(definition, f"{mode} did not define {name}")
    params = definition[1].strip()
    require(params not in (b"", b"void", b"...") and b"," not in params,
            f"{mode} expected one {name} parameter, got {params!r}")
    require(re.search(rb"\breturn\b\s*[^;\s]", code[definition.end():]),
            f"{mode} produced no {name} return value")


def check_image(cli, path, options):
    with tempfile.TemporaryDirectory(prefix="neverd-kernel-") as scratch:
        root = Path(scratch).resolve()
        digest = hashlib.sha256()
        with path.open("rb") as source, (root / "payload").open("wb") as copy:
            while chunk := source.read(1 << 20):
                digest.update(chunk)
                copy.write(chunk)

        def run(*args):
            result = subprocess.run([cli, *args, "payload"], cwd=root,
                                    capture_output=True, timeout=options.timeout)
            require(result.returncode == 0,
                    result.stderr[-2048:].decode(errors="replace") or args[0])
            return result.stdout

        header = json.loads(run("headers", "--json"))
        require(header["target_profile"]["domain"] == "kernel" and
                "linux_module" not in header, "expected a linked Linux kernel")
        exports = json.loads(run("exports", "--json"))
        require(len(exports) == header["export_count"], "export count differs")
        entries = {int(e["addr"], 16) for e in exports if e["name"] == "int_sqrt"}
        require(len(entries) == 1, "expected one exported int_sqrt address")
        entry = entries.pop()
        result = {"image": str(path), "sha256": digest.hexdigest(),
                  "arch": header["arch"], "exports": len(exports),
                  "int_sqrt": hex(entry)}
        if "linux_boot" in header:
            boot = header["linux_boot"]
            offset, size = boot["payload_offset"], boot["payload_size"]
            require(0 <= offset and 0 < size <= (root / "payload").stat().st_size - offset
                    and boot["kernel_size"] > 0, "invalid Linux kernel payload extent")
            if boot["compression"] == "none":
                require(size == boot["kernel_size"], "inconsistent uncompressed size")
                with (root / "payload").open("rb") as f:
                    f.seek(offset)
                    inner = hashlib.sha256()
                    remaining = size
                    while remaining:
                        chunk = f.read(min(1 << 20, remaining))
                        require(chunk, "truncated uncompressed kernel")
                        inner.update(chunk)
                        remaining -= len(chunk)
                require(inner.hexdigest() == boot["kernel_sha256"],
                        "decoded kernel digest differs from the stored bytes")
            if boot.get("efi_zboot"):
                require(header["arch"] == "aarch64" and boot["compression"] != "none",
                        "invalid EFI zboot metadata")
            if "initrd_offset" in boot or "initrd_size" in boot:
                start, length = boot["initrd_offset"], boot["initrd_size"]
                require(boot.get("unified_kernel_image") and
                        boot.get("input_sha256") == digest.hexdigest() and
                        0 < start and 0 < length <= (root / "payload").stat().st_size - start and
                        (start + length <= offset or offset + size <= start),
                        "invalid UKI initrd metadata")
            result["linux_boot"] = boot
        if "linux_arm64_image" in header:
            arm = header["linux_arm64_image"]
            require(header["arch"] == "aarch64" and arm["image_size"] > 0,
                    "invalid arm64 Image description")
            result["linux_arm64_image"] = arm
        if "linux_identity" in header:
            identity = header["linux_identity"]
            require(identity["sysname"] == "Linux" and
                    set(identity["uname"]) == {"nodename", "release", "version", "domainname"} and
                    all(len(value.encode()) <= 64 and "\0" not in value
                        for value in identity["uname"].values()),
                    "invalid kernel UTS identity")
            result["linux_identity"] = identity
        kernel_config = {}
        if "linux_config" in header:
            summary = header["linux_config"]
            require("error" not in summary, summary.get("error", "invalid IKCONFIG"))
            config = json.loads(run("headers", "--kernel-config", "--json"))
            text = config["text"].encode("utf-8")
            packed = bytes.fromhex(config["gzip_hex"])
            require(len(packed) == summary["gzip_size"] and
                    hashlib.sha256(packed).hexdigest() == summary["gzip_sha256"] and
                    gzip.decompress(packed) == text,
                    "embedded gzip member differs from the reported kernel configuration")
            require(len(text) == summary["size"] and
                    hashlib.sha256(text).hexdigest() == summary["sha256"] and
                    len(config["options"]) == summary["option_count"] and
                    all(config["options"].get(k) == v
                        for k, v in summary["features"].items()),
                    "embedded configuration differs from header summary")
            kernel_config = config["options"]
            result["linux_config"] = summary
            page = header.get("linux_arm64_image", {}).get("page_size")
            if page:
                for size in (4, 16, 64):
                    if config["options"].get(f"CONFIG_ARM64_{size}K_PAGES") == "y":
                        require(page == size * 1024, "arm64 page size differs from IKCONFIG")
        if options.decompile:
            graph = json.loads(run("cfg", "--func", "int_sqrt", "--json"))
            require(graph.get("nodes") and int(graph["entry"], 16) == entry,
                    "named graph does not start at the exported int_sqrt entry")
            by_address = json.loads(run("cfg", "--func", hex(entry), "--json"))
            require(graph == by_address, "int_sqrt graphs differ by name and address")
            result["cfg_blocks"] = len(graph["nodes"])
            for mode, args in (("decompile", ("decompile",)),
                               ("llvm", ("decompile", "--llvm")),
                               ("fast-decompile", ("fast-decompile",))):
                code = run(*args, "--func", "int_sqrt")
                check_unary_source(mode, code, "int_sqrt")
                result[mode + "_bytes"] = len(code)
                if options.bit_counts:
                    code = run(*args, "--func", "__sw_hweight32")
                    check_unary_source(mode, code, "__sw_hweight32")
                    result["hweight32_" + mode + "_bytes"] = len(code)
        if options.backend:
            require(header["arch"] in KERNEL_ABI, "execution requires i386, x86-64 or arm64")
            if header["arch"] == "x86":
                require(options.backend == "unicorn", "i386 execution requires --backend unicorn")
            report, checks = call(cli, root, options, header["arch"], kernel_config)
            require(report["image_sha256"].lower() == digest.hexdigest(),
                    "execution input changed")
            guest = entry
            if "analysis_base" in report:
                guest += int(report["base"], 16) - int(report["analysis_base"], 16)
                result["guest_entry"] = hex(guest)
            require(int(report["entry"], 16) == guest, "execution entry differs")
            require(int(report["return_value"], 16) == 42, "int_sqrt(1764) != 42")
            result.update(backend=options.backend, return_value=42)
            if "per_cpu_base" in report:
                result["per_cpu_base"] = report["per_cpu_base"]
            page = header.get("linux_arm64_image", {}).get("page_size")
            if page:
                require(int(report["kernel_page_size"], 16) == page,
                        "guest kernel page size differs from arm64 header")
            result.update(checks)
        return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--neverd", default="neverd", help="CLI path")
    parser.add_argument("--kernel-image", metavar="NAME",
                        help="exact kernel .img from each Android ZIP or full OTA")
    parser.add_argument("--decompile", action="store_true",
                        help="check int_sqrt graphs by name and address, then normal, LLVM and Fast output")
    parser.add_argument("--backend", choices=("unicorn", "kvm", "hvf", "whp"),
                        help="also call int_sqrt in the guest (i386 requires unicorn)")
    parser.add_argument("--shadow-call-stack", action="store_true",
                        help="use arm64 X18 shadow stacks when IKCONFIG is unavailable. "
                             "Automatic with CONFIG_SHADOW_CALL_STACK=y")
    parser.add_argument("--edge-cases", action="store_true",
                        help="check guest word boundaries for int_sqrt against Python math.isqrt")
    parser.add_argument("--memory-ops", action="store_true",
                        help="check memset, memcpy, overlapping memmove and unsigned-byte memcmp")
    parser.add_argument("--snprintf", action="store_true",
                        help="check snprintf and scnprintf lengths, integer widths, truncation and sentinels")
    parser.add_argument("--dma-masks", action="store_true",
                        help="check streaming and coherent device masks, null pointers and direct DMA sync flags")
    parser.add_argument("--dma-layout", type=dma_layout_argument, metavar="JSON",
                        help="supply a dma_masks layout object for --dma-masks in place of BTF")
    parser.add_argument("--device-refs", action="store_true",
                        help="check get_device and non-final put_device reference changes")
    parser.add_argument("--device-ref-offsets", nargs=2, type=lambda s: int(s, 0),
                        metavar=("REFCOUNT", "INITIALIZED_BIT"),
                        help="supply a byte and a bit offset relative to struct device for --device-refs")
    parser.add_argument("--device-names", action="store_true",
                        help="check driver, bus and class name selection by dev_driver_string")
    parser.add_argument("--device-offsets", nargs=3, type=lambda s: int(s, 0),
                        metavar=("DRIVER", "BUS", "CLASS"),
                        help="supply struct device offsets for --device-names in place of BTF")
    parser.add_argument("--bitmap-logic", action="store_true",
                        help="check bitmap operations, comparisons, padding and in-place output")
    parser.add_argument("--byte-search", action="store_true",
                        help="check memchr, memchr_inv and memscan, plus bcmp when available")
    parser.add_argument("--decimal", action="store_true",
                        help="check num_to_str with 64-bit inputs, field widths and short buffers")
    parser.add_argument("--tty-baud", action="store_true",
                        help="check TTY baud encodings, numeric speeds and ktermios bounds")
    parser.add_argument("--seq-file", action="store_true",
                        help="check seq_file writers, source bytes, counts and overflow")
    parser.add_argument("--calendar", action="store_true",
                        help="check time64 calendar conversions and available RTC functions")
    parser.add_argument("--bit-counts", action="store_true",
                        help="call __sw_hweight32 and any available 8/16/64-bit helpers. "
                             "With --decompile also check the 32-bit function signature")
    parser.add_argument("--parameters", action="store_true",
                        help="also check kstrtoull, kstrtoint and kstrtobool. "
                             "On arm64 supply a 16 KiB zero task")
    parser.add_argument("--mount-options", action="store_true",
                        help="check guest match_token captures and match_int substring bounds")
    parser.add_argument("--rcu-read", action="store_true",
                        help="check preemptible RCU nesting and unlock flags in the current task")
    parser.add_argument("--rcu-offsets", nargs=2, type=lambda s: int(s, 0),
                        metavar=("NESTING", "SPECIAL"),
                        help="supply both task_struct offsets for --rcu-read and skip the BTF query")
    parser.add_argument("--interruptible-sleep", action="store_true",
                        help="include --ticks and measure msleep_interruptible with a "
                             "pending guest task flag")
    parser.add_argument("--ticks", action="store_true",
                        help="measure guest tick frequency and check millisecond, "
                             "microsecond and available 64-bit nanosecond conversions")
    parser.add_argument("--timeout", type=int, default=240, help="seconds per CLI process")
    parser.add_argument("images", type=Path, nargs="+")
    args = parser.parse_args()
    if args.shadow_call_stack and not args.backend:
        parser.error("--shadow-call-stack requires --backend")
    if args.edge_cases and not args.backend:
        parser.error("--edge-cases requires --backend")
    if args.snprintf and not args.backend:
        parser.error("--snprintf requires --backend")
    if args.dma_layout is not None and not args.dma_masks:
        parser.error("--dma-layout requires --dma-masks")
    if args.dma_masks and not args.backend:
        parser.error("--dma-masks requires --backend")
    if args.device_ref_offsets is not None and not args.device_refs:
        parser.error("--device-ref-offsets requires --device-refs")
    if args.device_refs and not args.backend:
        parser.error("--device-refs requires --backend")
    if args.device_offsets is not None and not args.device_names:
        parser.error("--device-offsets requires --device-names")
    if args.device_names and not args.backend:
        parser.error("--device-names requires --backend")
    if args.bitmap_logic and not args.backend:
        parser.error("--bitmap-logic requires --backend")
    if args.byte_search and not args.backend:
        parser.error("--byte-search requires --backend")
    if args.memory_ops and not args.backend:
        parser.error("--memory-ops requires --backend")
    if args.decimal and not args.backend:
        parser.error("--decimal requires --backend")
    if args.tty_baud and not args.backend:
        parser.error("--tty-baud requires --backend")
    if args.seq_file and not args.backend:
        parser.error("--seq-file requires --backend")
    if args.calendar and not args.backend:
        parser.error("--calendar requires --backend")
    if args.bit_counts and not args.backend:
        parser.error("--bit-counts requires --backend")
    if args.parameters and not args.backend:
        parser.error("--parameters requires --backend")
    if args.mount_options and not args.backend:
        parser.error("--mount-options requires --backend")
    if args.rcu_offsets is not None and not args.rcu_read:
        parser.error("--rcu-offsets requires --rcu-read")
    if args.rcu_read and not args.backend:
        parser.error("--rcu-read requires --backend")
    if args.interruptible_sleep and not args.backend:
        parser.error("--interruptible-sleep requires --backend")
    if args.ticks and not args.backend:
        parser.error("--ticks requires --backend")
    cli = shutil.which(args.neverd)
    if not cli or args.timeout < 1:
        parser.error("provide an executable CLI and a positive timeout")
    cli = str(Path(cli).resolve())
    if args.kernel_image is not None:
        if __package__:
            from .linux_image_zip import selected_images
        else:
            from linux_image_zip import selected_images
    failed = False
    for path in args.images:
        try:
            if args.kernel_image is None:
                result = check_image(cli, path, args)
            else:
                with selected_images(path, [args.kernel_image]) as files:
                    result = check_image(cli, files[args.kernel_image], args)
                result["image"] = str(path)
        except (OSError, ValueError, KeyError, TypeError, subprocess.TimeoutExpired) as error:
            result = {"image": str(path), "error": str(error)}
            failed = True
        if args.kernel_image is not None:
            result["kernel_image"] = args.kernel_image
        print(json.dumps(result), flush=True)
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())

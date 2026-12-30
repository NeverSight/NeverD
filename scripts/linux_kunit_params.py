"""Check a registered KUnit array generator in an already linked guest."""
from __future__ import annotations

from collections import Counter
import json
import struct

if __package__:
    from .linux_driver_callbacks import ABSOLUTE, data_location
    from .linux_image import unique_object
    from .list_linux_kunit import inventory, layout
else:
    from linux_driver_callbacks import ABSOLUTE, data_location
    from linux_image import unique_object
    from list_linux_kunit import inventory, layout

from neverd_plugin import NeverDError


ABIS = {"x86": "linux_kernel_i386", "x86_64": "sysv_amd64", "aarch64": "aapcs64"}


def check(condition, detail):
    if not condition:
        raise ValueError(detail)


def catalogue(path):
    """Resolve prepare_linux_modules.py file entries once for inspection and execution."""
    document = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique_object)
    check(isinstance(document, dict) and isinstance(document.get("modules"), list),
          "expected a prepared module catalogue")
    paths = {}
    for row in document["modules"]:
        check(isinstance(row, dict) and isinstance(row.get("id"), str) and row["id"] and
              isinstance(row.get("image"), str) and row["image"], "expected file-backed modules")
        key = row["id"]
        check(key not in paths, f"duplicate module ID {key}")
        paths[key] = (path.parent / row["image"]).resolve(strict=True)
        row["image"] = str(paths[key])
    check("linux.target" in paths and "linux.core" in paths,
          "expected linux.target and linux.core in the module catalogue")
    return document, paths["linux.target"], paths["linux.core"]


def _context(session, width):
    """Find the embedded kunit_params array descriptor on three-argument kernels."""
    test = session.local_type("kunit")
    params = session.local_type("kunit_params")
    for record, name in ((test, "kunit"), (params, "kunit_params")):
        check(record["origin"] == "btf" and record["name"] == name and record["defined"] and
              record["kind"] == "struct", f"expected BTF for struct {name}")
    rows = [m for m in test["members"] if m["name"] == "params_array"]
    check(len(rows) == 1 and 0 < test["size"] <= 65536, "expected kunit.params_array")
    field = rows[0]
    offset = field["offset"]
    check(field["kind"] == "field" and field["type"] == "struct kunit_params" and
          field["size"] == params["size"] == width * 4 and field["bitOffset"] == offset * 8 and
          offset % width == 0 and 0 <= offset <= test["size"] - width * 4,
          "invalid kunit.params_array extent")
    expected = (("params", "const void *"),
                ("get_description", "void (*)(struct kunit *, const void *, char *)"),
                ("num_params", "size_t"), ("elem_size", "size_t"))
    fields = params["members"]
    check(len(fields) == 4, "expected four kunit_params fields")
    for i, (key, typename) in enumerate(expected):
        m = fields[i]
        check(m["name"] == key and m["kind"] == "field" and m["type"] == typename and
              m["size"] == width and m["offset"] == i * width and m["bitOffset"] == i * width * 8,
              f"invalid kunit_params.{key}")
    return test["size"], offset


def select(session, kernel, suite, case):
    """Select only the local generator registered for a unique test case."""
    try:
        session.local_type("kunit_case")
    except NeverDError:
        session.load_split_btf(kernel)
    module = inventory(session)
    arch = module["arch"]
    matches = [(s, c) for s in module["suites"] if suite is None or s["name"] == suite
               for c in s["cases"] if c["name"] == case]
    check(len(matches) == 1, f"expected a unique registered case named {case}")
    group, row = matches[0]
    name = row.get("generate_params")
    check(name and name not in module.get("imports", ()) and
          "param_init" not in row and "param_exit" not in row,
          "expected a local array generator without parameter setup or teardown")
    width = ABSOLUTE[arch][0]
    _, fields = layout(session, "kunit_case", width)
    signature = fields["generate_params"]["type"]
    context = _context(session, width) if "struct kunit *" in signature else None
    symbols, sections = session.symbols, session.sections
    counts = Counter(s["name"] for s in symbols)
    arrays = {}
    for obj in symbols:
        if not obj["name"] or not obj["size"] or counts[obj["name"]] != 1:
            continue
        try:
            data_location(obj, sections, "KUnit parameter array")
        except ValueError:
            continue
        arrays[obj["name"]] = obj["size"]
    return dict(arch=arch, suite=group["name"], case=case, generate_params=name), context, arrays


def lookup(guest, name):
    result = guest.command("lookup", instance_id="linux.target", symbol=name)
    check(result["found"], f"missing {name} in linux.target")
    return result["address"]


def invoke(guest, abi, entry, previous, buffers):
    """Pass the optional test context first and capture all output buffers."""
    arguments = [{"value": hex(previous)}, {"buffer": 0}]
    if len(buffers) == 2:
        arguments.insert(0, {"buffer": 1})
    invocation = {
        "abi": abi, "entry": entry, "arguments": arguments,
        "limits": {"instructions": 100000, "events": 10000, "timeout_microseconds": 30000000},
        "buffers": [{"size": len(b), "input_hex": b.hex(), "capture": True} for b in buffers],
    }
    guest.command("invoke", invocation=invocation)
    event = guest.command("run")
    check(event.get("reason") == "invocation_complete", event)
    result = event["invocation"]
    outputs = [bytes.fromhex(b["bytes_hex"]) for b in result["buffers"]]
    check(list(map(len, outputs)) == list(map(len, buffers)), "incomplete generator buffers")
    return int(result["value"], 16), outputs


def _array(guest, arrays, address, extent, requested):
    candidates = []
    for name, size in arrays.items():
        if (requested is not None and name != requested) or (extent and size != extent):
            continue
        symbol = guest.command("lookup", instance_id="linux.target", symbol=name)
        if symbol["found"] and int(symbol["address"], 16) == address:
            candidates.append((name, size))
    check(len(candidates) == 1, "expected one initialized local parameter array at the first result")
    return candidates[0]


def probe(guest, selection, *, array=None, limit=256):
    """Walk a nonempty static array. Stop at NULL and verify every address."""
    info, context, arrays = selection
    arch = info["arch"]
    entry = lookup(guest, info["generate_params"])
    words = struct.Struct("<4I" if arch == "x86" else "<4Q")
    state = bytes(context[0]) if context else None
    base = previous = 0
    name = size = count = stride = None
    parameters = []
    # The final call must return NULL even if all permitted entries were used.
    for index in range(limit + 1):
        buffers = [bytes(128)]
        if state is not None:
            buffers.append(state)
        previous, outputs = invoke(guest, ABIS[arch], entry, previous, buffers)
        if context:
            if not index:
                off = context[1]
                ptr, describe, count, stride = words.unpack_from(outputs[1], off)
                check(ptr == previous and not describe and count and stride,
                      "expected an inline KUnit array descriptor")
                state = bytearray(state)
                words.pack_into(state, off, ptr, 0, count, stride)
            check(outputs[1] == state, "generator changed the test context outside array setup")
        if not index:
            check(previous, "generator returned no parameters")
            base = previous
            extent = count * stride if context else None
            name, size = _array(guest, arrays, base, extent, array)
        elif index == 1 and not context:
            # Two-argument generators do not publish the element size.
            stride = previous - base if previous else size
            check(stride > 0 and size % stride == 0, "invalid KUnit parameter stride")
            count = size // stride
        if count is not None:
            check(count <= limit, f"parameter count {count} exceeds limit {limit}")
            if index == count:
                check(not previous, "generator did not terminate at the end of its array")
                return dict(info, array=name, count=count, element_size=stride, calls=index + 1,
                            parameters=parameters)
            check(previous == base + index * stride, f"wrong parameter address at index {index}")
        check(index < limit, "KUnit parameter limit exceeded")
        label, end, _ = outputs[0].partition(b"\0")
        check(end, f"unterminated parameter description at index {index}")
        row = {"offset": previous - base}
        try:
            row["description"] = label.decode("utf-8")
        except UnicodeDecodeError:
            row["description_hex"] = label.hex()
        parameters.append(row)
    raise ValueError("KUnit parameter limit exceeded")

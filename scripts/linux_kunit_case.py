"""Call a fixture-free KUnit test body in a stopped Linux guest."""
from __future__ import annotations

from dataclasses import dataclass
import struct

if __package__:
    from .linux_driver_callbacks import ABSOLUTE
    from .linux_kunit_params import ABIS, call, check, generator, lookup, probe, registration
    from .list_linux_kunit import struct_fields
else:
    from linux_driver_callbacks import ABSOLUTE
    from linux_kunit_params import ABIS, call, check, generator, lookup, probe, registration
    from list_linux_kunit import struct_fields


@dataclass(frozen=True)
class Case:
    arch: str
    suite: str
    name: str
    callback: str
    size: int
    fields: dict
    statuses: dict
    params: tuple | None


def _statuses(session):
    enum = session.local_type("kunit_status")
    check(enum["origin"] == "btf" and enum["kind"] == "enum" and enum["name"] == "kunit_status" and
          enum["size"] == 4, "expected a four-byte BTF enum kunit_status")
    statuses = {item["value"]: item["name"] for item in enum["values"]}
    check(len(statuses) == len(enum["values"]) == 3 and
          set(statuses.values()) == {"KUNIT_SUCCESS", "KUNIT_FAILURE", "KUNIT_SKIPPED"} and
          all(0 <= value < 1 << 32 for value in statuses), "unsupported kunit_status values")
    return statuses


def _layout(session, width, params):
    """Validate the list links and every field the isolated call will set or inspect."""
    head, links = struct_fields(session.local_type("list_head"), "list_head", width, ("next", "prev"))
    check(head == 2 * width and all(f["type"] == "struct list_head *" and f["size"] == width and
                                   f["offset"] == i * width for i, f in enumerate(links.values())),
          "unsupported KUnit resource list")
    record = session.local_type("kunit")
    names = {m["name"] for m in record["members"]}
    required = {"name": ("const char *", width), "param_value": ("const void *", width),
                "param_index": ("int32_t", 4), "status": ("enum kunit_status", 4),
                "resources": ("struct list_head", head), "lock": ("spinlock_t", 4),
                "status_comment": ("char [256]", 256)}
    if {"parent", "params_array"} & names:
        required.update(parent=("struct kunit *", width), params_array=("struct kunit_params", 4 * width))
    if params:
        check(("parent" in required) == (params[1] is not None), "inconsistent KUnit parent and generator ABI")
    if "last_seen" in names:
        loc = session.local_type("kunit_loc")
        n, _ = struct_fields(loc, "kunit_loc", width, ("line", "file"))
        required["last_seen"] = ("struct kunit_loc", n)
    size, fields = struct_fields(record, "kunit", width, required)
    for key, (typename, n) in required.items():
        field = fields[key]
        align = 1 if key == "status_comment" else min(width, n)
        check(field["type"] == typename and field["size"] == n and field["offset"] % align == 0,
              f"unsupported kunit.{key}")
    return size, fields


def prepare(session, kernel, suite, case):
    module, group, row = registration(session, kernel, suite, case)
    check(group["section"] == ".kunit_test_suites" and
          not {"suite_init", "suite_exit", "init", "exit"} & group.keys() and
          not {"param_init", "param_exit"} & row.keys(),
          "isolated cases cannot require KUnit setup or teardown")
    check(row["run_case"] not in module.get("imports", ()), "expected a local KUnit test body")
    params = generator(session, module, group, row) if "generate_params" in row else None
    arch = module["arch"]
    size, fields = _layout(session, ABSOLUTE[arch][0], params)
    return Case(arch, group["name"], case, row["run_case"], size, fields, _statuses(session), params)


def _buffer(data, pointers=()):
    return {"size": len(data), "input_hex": data.hex(), "capture": True, "pointers": list(pointers)}


def _contexts(case, index, value, parent_array):
    width = ABSOLUTE[case.arch][0]
    name = case.name.encode("utf-8") + b"\0"
    success = next(n for n, status in case.statuses.items() if status == "KUNIT_SUCCESS")
    offsets = {key: field["offset"] for key, field in case.fields.items()}

    def context(buffer, parameter):
        data = bytearray(case.size)
        struct.pack_into("<I", data, offsets["status"], success)
        struct.pack_into("<i", data, offsets["param_index"], index)
        struct.pack_into("<I" if width == 4 else "<Q", data, offsets["param_value"], parameter)
        head = offsets["resources"]
        pointers = [{"at": offsets["name"], "buffer": 1},
                    {"at": head, "buffer": buffer, "offset": head},
                    {"at": head + width, "buffer": buffer, "offset": head}]
        if parent_array:
            if buffer == 0:
                pointers.append({"at": offsets["parent"], "buffer": 2})
            else:
                struct.pack_into("<4I" if width == 4 else "<4Q", data, offsets["params_array"], *parent_array)
        return _buffer(data, pointers)

    buffers = [context(0, value), _buffer(name)]
    if parent_array:
        buffers.append(context(2, 0))
    return buffers


def _outcome(case, inputs, outputs):
    """Accept only status, comment and optional last_seen updates in the child."""
    check(len(outputs) == len(inputs), "missing KUnit output buffer")
    width = ABSOLUTE[case.arch][0]
    addresses = [int(b["address"], 16) for b in outputs]
    actual = [bytes.fromhex(b["bytes_hex"]) for b in outputs]
    for i, buf in enumerate(inputs):
        expected = bytearray.fromhex(buf["input_hex"])
        check(len(expected) == len(actual[i]), "incomplete KUnit output buffer")
        for p in buf["pointers"]:
            addr = addresses[p["buffer"]] + p.get("offset", 0)
            expected[p["at"]:p["at"] + width] = addr.to_bytes(width, "little")
        if i == 0:
            for key in ("status", "status_comment", "last_seen"):
                if key in case.fields:
                    field = case.fields[key]
                    part = slice(field["offset"], field["offset"] + field["size"])
                    expected[part] = actual[i][part]
        check(expected == actual[i], "KUnit case changed its context or left resources attached")
    code = struct.unpack_from("<I", actual[0], case.fields["status"]["offset"])[0]
    check(code in case.statuses, f"unknown KUnit status {code}")
    result = {"status": case.statuses[code]}
    comment = case.fields["status_comment"]
    data = actual[0][comment["offset"]:comment["offset"] + comment["size"]]
    text, end, _ = data.partition(b"\0")
    check(end, "unterminated KUnit status comment")
    if text:
        try:
            result["comment"] = text.decode("utf-8")
        except UnicodeDecodeError:
            result["comment_hex"] = text.hex()
    return result


def run_case(guest, case, *, array=None, limit=None):
    """Run one body per verified array element, or once for an ordinary case."""
    result = dict(arch=case.arch, suite=case.suite, case=case.name, run_case=case.callback)
    parameters, base, parent_array = [{}], 0, None
    if case.params:
        generated = probe(guest, case.params, array=array, limit=limit or 256)
        base = int(lookup(guest, generated["array"]), 16)
        parameters = generated["parameters"]
        result["generator"] = {key: generated[key] for key in (
            "generate_params", "array", "count", "element_size", "calls")}
        if case.params[1] is not None:
            parent_array = (base, 0, generated["count"], generated["element_size"])
    else:
        check(array is None and limit is None, "ordinary KUnit cases have no parameter array")
    entry = lookup(guest, case.callback)
    rows = []
    for index, item in enumerate(parameters, start=int(parent_array is not None)):
        inputs = _contexts(case, index, base + item.get("offset", 0), parent_array)
        try:
            invocation = call(guest, ABIS[case.arch], entry, [{"buffer": 0}], inputs)
            outcome = _outcome(case, inputs, invocation["buffers"])
        except ValueError as error:
            raise ValueError(f"{case.suite}.{case.name} index={index} {error}") from error
        rows.append(dict(item, index=index, **outcome))
    return dict(result, calls=len(rows), results=rows)

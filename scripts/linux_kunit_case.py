"""Call an isolated KUnit case and its registered per-test hooks in a stopped Linux guest."""
from __future__ import annotations

from dataclasses import dataclass
from functools import partial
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
    init: str | None = None
    exit: str | None = None


def _statuses(session):
    enum = session.local_type("kunit_status")
    check(enum["origin"] == "btf" and enum["kind"] == "enum" and enum["name"] == "kunit_status" and
          enum["size"] == 4, "expected a four-byte BTF enum kunit_status")
    statuses = {item["value"]: item["name"] for item in enum["values"]}
    check(len(statuses) == len(enum["values"]) == 3 and
          set(statuses.values()) == {"KUNIT_SUCCESS", "KUNIT_FAILURE", "KUNIT_SKIPPED"} and
          all(0 <= value < 1 << 32 for value in statuses), "unsupported kunit_status values")
    return statuses


def _layout(session, width, params, *, fixture=False):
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
    if fixture:
        required["priv"] = ("void *", width)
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


def prepare(session, kernel, suite, case, *, with_fixture=False):
    module, group, row = registration(session, kernel, suite, case)
    check(group["section"] == ".kunit_test_suites" and
          not {"suite_init", "suite_exit"} & group.keys() and
          not {"param_init", "param_exit"} & row.keys(),
          "isolated cases cannot require suite or parameter setup or teardown")
    init, exit_fn = group.get("init"), group.get("exit")
    if with_fixture:
        check(init or exit_fn, "expected a per-test init or exit callback")
        check(all(fn not in module.get("imports", ()) for fn in (init, exit_fn) if fn),
              "expected local KUnit fixture callbacks")
    else:
        check(not (init or exit_fn), "KUnit setup or teardown requires --with-fixture")
    check(row["run_case"] not in module.get("imports", ()), "expected a local KUnit test body")
    params = generator(session, module, group, row) if "generate_params" in row else None
    arch = module["arch"]
    size, fields = _layout(session, ABSOLUTE[arch][0], params, fixture=with_fixture)
    return Case(arch, group["name"], case, row["run_case"], size, fields, _statuses(session),
                params, init, exit_fn)


@dataclass(frozen=True)
class ResourceLayout:
    size: int
    node: int


def check_context(session, case, source):
    """Require the same guest layout before sharing struct kunit across images."""
    width = ABSOLUTE[case.arch][0]
    size, fields = _layout(session, width, case.params, fixture=bool(case.init or case.exit))
    check(size == case.size and _statuses(session) == case.statuses and
          {k: (f["offset"], f["size"]) for k, f in fields.items()} ==
          {k: (f["offset"], f["size"]) for k, f in case.fields.items()},
          f"{source} and the test disagree on struct kunit or status values")


def prepare_resources(session, kernel, case):
    """Check the linked kunit.ko provider before using its cleanup routine."""
    metadata = session.headers.get("linux_module", {})
    check(session.architecture == case.arch and metadata.get("name") == "kunit",
          "expected a matching kunit.ko provider")
    exports = session.linux_module_imports.get("exports", [])
    check(sum(row["name"] == "kunit_cleanup" for row in exports) == 1,
          "kunit.ko must export kunit_cleanup")
    if metadata.get("btf_kind") != "standalone":
        session.load_split_btf(kernel)
    width = ABSOLUTE[case.arch][0]
    check_context(session, case, "kunit.ko")
    size, fields = struct_fields(session.local_type("kunit_resource"), "kunit_resource", width, ("node",))
    node = fields["node"]
    check(node["type"] == "struct list_head" and node["size"] == 2 * width and
          node["offset"] % width == 0, "unsupported kunit_resource.node")
    return ResourceLayout(size, node["offset"])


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


def _outcome(case, inputs, outputs, *, attached=False):
    """Check immutable fields, name, parent and guest list ownership after a callback."""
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
            allowed = ("status", "status_comment", "last_seen")
            if case.init or case.exit:
                allowed += ("priv",)
            if attached:
                allowed += ("resources",)
            for key in allowed:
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


def _heap(guest):
    heap = guest.command("inspect")["environment_report"]["heap"]
    return {name: int(heap[name], 16) for name in (
        "base", "size", "live", "allocated_bytes", "allocations", "frees", "failed")}


def _resource_count(guest, case, layout, context, heap):
    """Walk a list of heap-backed resources, checking both links before cleanup."""
    width = ABSOLUTE[case.arch][0]
    fmt = "<II" if width == 4 else "<QQ"
    offset = case.fields["resources"]["offset"]
    head = int(context["address"], 16) + offset
    link, tail = struct.unpack_from(fmt, bytes.fromhex(context["bytes_hex"]), offset)
    previous = head
    seen = set()
    while link != head:
        base = link - layout.node
        check(base % width == 0 and heap["base"] <= base and
              base + layout.size <= heap["base"] + heap["size"],
              "KUnit resource outside the guest heap")
        check(link not in seen and len(seen) < heap["live"], "invalid KUnit resource list")
        seen.add(link)
        data = guest.command("read", address=hex(link), size=2 * width)
        following, back = struct.unpack(fmt, bytes.fromhex(data["bytes_hex"]))
        check(back == previous, "broken KUnit resource backlink")
        previous, link = link, following
    check(previous == tail, "broken KUnit resource tail")
    return len(seen)


def _resume(invoke, entry, outputs):
    # Use the same argument bank and captured bytes, including the original
    # guest pointers. No Python objects represent guest fixture storage.
    buffers = [_buffer(bytes.fromhex(b["bytes_hex"])) for b in outputs]
    result = invoke(entry, [{"buffer": 0}], buffers)
    check([b["address"] for b in outputs] == [b["address"] for b in result["buffers"]],
          "KUnit callback changed buffer addresses")
    return result


def _fixture(invoke, case, hooks, entry, inputs):
    """Run per-test hooks in Linux order and retain the same struct kunit."""
    outputs = None
    details = {}
    failed = False
    for stage in ("init", "run_case", "exit"):
        if stage == "run_case" and details.get("init_result"):
            continue
        address = entry if stage == "run_case" else hooks.get(stage)
        if address is None:
            continue
        try:
            if outputs is None:
                current = invoke(address, [{"buffer": 0}], inputs)
            else:
                current = _resume(invoke, address, outputs)
            outputs = current["buffers"]
            state = _outcome(case, inputs, outputs, attached=True)
            check(not failed or state["status"] == "KUNIT_FAILURE", "KUnit callback cleared a failure")
            failed = state["status"] == "KUNIT_FAILURE"
            if stage == "init":
                # init returns int, including when the ABI register is wider.
                code = int(current["value"], 16) & 0xffffffff
                details["init_result"] = code if code < 1 << 31 else code - (1 << 32)
                if code:
                    # kunit_run_case_internal marks failure and omits the body.
                    # The per-test exit and resource cleanup still follow.
                    data = bytearray.fromhex(outputs[0]["bytes_hex"])
                    failure = next(n for n, s in case.statuses.items() if s == "KUNIT_FAILURE")
                    struct.pack_into("<I", data, case.fields["status"]["offset"], failure)
                    outputs[0]["bytes_hex"] = data.hex()
                    failed = True
        except ValueError as error:
            raise ValueError(f"{stage} {error}") from error
    details["body_ran"] = not details.get("init_result")
    return outputs, details


def _cleanup(guest, invoke, case, layout, entry, inputs, outputs, start):
    outcome = _outcome(case, inputs, outputs, attached=True)
    body = _heap(guest)
    count = _resource_count(guest, case, layout, outputs[0], body)
    result = _resume(invoke, entry, outputs)["buffers"]
    check(_outcome(case, inputs, result) == outcome, "KUnit cleanup changed the test outcome")
    end = _heap(guest)
    allocations = end["allocations"] - start["allocations"]
    frees = end["frees"] - start["frees"]
    check(end["live"] == end["allocated_bytes"] == 0 and allocations == frees,
          "KUnit cleanup left live allocations")
    outcome["cleanup"] = dict(resources=count, live_before=body["live"], allocations=allocations,
                              frees=frees, failed=end["failed"] - start["failed"])
    return outcome


def run_case(guest, case, *, array=None, limit=None, resources=None, current_test=None):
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
    invoke = partial(call, guest, ABIS[case.arch])
    if current_test is not None:
        slot = current_test.locate(guest)
        invoke = partial(invoke, current_test=slot)
        result["current_test"] = dict(source=current_test.source, task_size=current_test.size,
                                      offset=current_test.offset)
    entry = lookup(guest, case.callback)
    fixture = {key: fn for key, fn in (("init", case.init), ("exit", case.exit)) if fn}
    hooks = {key: lookup(guest, fn) for key, fn in fixture.items()}
    if fixture:
        result["fixture"] = fixture
    if resources is not None:
        cleanup = guest.command("lookup", instance_id="kunit", symbol="kunit_cleanup")
        check(cleanup["found"], "missing kunit_cleanup in linked kunit.ko")
    rows = []
    for index, item in enumerate(parameters, start=int(parent_array is not None)):
        inputs = _contexts(case, index, base + item.get("offset", 0), parent_array)
        try:
            if resources is not None:
                start = _heap(guest)
                check(start["live"] == 0, "expected an empty KUnit heap before the test")
            details = {}
            if hooks:
                outputs, details = _fixture(invoke, case, hooks, entry, inputs)
            else:
                outputs = invoke(entry, [{"buffer": 0}], inputs)["buffers"]
            if resources is None:
                outcome = _outcome(case, inputs, outputs)
            else:
                outcome = _cleanup(guest, invoke, case, resources, cleanup["address"], inputs, outputs, start)
        except ValueError as error:
            raise ValueError(f"{case.suite}.{case.name} index={index} {error}") from error
        rows.append(dict(item, index=index, **outcome, **details))
    return dict(result, calls=sum(row.get("body_ran", True) for row in rows), results=rows)

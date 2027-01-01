"""Bind an active KUnit invocation to the stopped guest's current task."""
from __future__ import annotations

from dataclasses import dataclass

if __package__:
    from .linux_driver_callbacks import ABSOLUTE
    from .linux_kunit_case import check_context
    from .linux_kunit_params import check
    from .list_linux_kunit import struct_fields
else:
    from linux_driver_callbacks import ABSOLUTE
    from linux_kunit_case import check_context
    from linux_kunit_params import check
    from list_linux_kunit import struct_fields


def _word(guest, address, width):
    data = guest.command("read", address=hex(address), size=width)
    return int.from_bytes(bytes.fromhex(data["bytes_hex"]), "little")


def _symbol(guest, name):
    row = guest.command("lookup", instance_id="linux.core", symbol=name)
    check(row["found"], f"missing {name} in linux.core")
    return int(row["address"], 16)


@dataclass(frozen=True)
class TestSlot:
    task: int
    offset: int
    width: int
    pointer: int | None

    def _read(self, guest):
        if self.pointer is not None:
            check(_word(guest, self.pointer, self.width) == self.task, "guest changed the current task")
        return _word(guest, self.task + self.offset, self.width)

    def _write(self, guest, value):
        guest.command("write", address=hex(self.task + self.offset),
                      bytes_hex=value.to_bytes(self.width, "little").hex())

    def attach(self, guest):
        # The ABI owns placement. Read the installed address before the CPU starts.
        invocation = guest.command("inspect")["invocation"]
        addresses = invocation.get("buffer_addresses")
        check(addresses, "current test requires invocation buffer addresses")
        context = int(addresses[0], 16)
        check(0 < context < 1 << (8 * self.width) and context % self.width == 0,
              "invalid guest KUnit context address")
        check(self._read(guest) == 0, "current task already has a KUnit test")
        self._write(guest, context)
        return context

    def detach(self, guest, context, outputs):
        check(outputs and int(outputs[0]["address"], 16) == context, "current test buffer moved")
        # kunit_cleanup can clear the pointer itself, even inside a test body.
        value = self._read(guest)
        check(value in (0, context), "guest replaced current->kunit_test")
        if value:
            self._write(guest, 0)


@dataclass(frozen=True)
class CurrentTest:
    size: int
    offset: int
    width: int
    source: str
    template: int = 0
    template_size: int = 0
    symbol_offset: int = 0

    def locate(self, guest):
        env = guest.command("inspect")["environment_report"]
        pointer = None
        if self.source == "sp_el0":
            task = int(env["current_task_base"], 16)
            check(int(env["current_task_size"], 16) >= self.size, "current_task cannot hold task_struct")
        else:
            # Older x86 kernels export offsets. Newer ones can use linked addresses.
            base = self.template
            if not base:
                base = int(env["per_cpu_base"], 16)
                check(int(env["per_cpu_size"], 16) == self.template_size, "per-CPU template size mismatch")
            pointer = _symbol(guest, self.source)
            check(pointer == base + self.symbol_offset, "current task per-CPU symbol mismatch")
            task = _symbol(guest, "init_task")
            check(_word(guest, pointer, self.width) == task, "expected init_task on CPU 0")
        check(0 < task <= (1 << (8 * self.width)) - self.size and task % self.width == 0,
              "invalid guest task address")
        return TestSlot(task, self.offset, self.width, pointer)


def _task(session, width):
    size, fields = struct_fields(session.local_type("task_struct"), "task_struct", width, ("kunit_test",))
    field = fields["kunit_test"]
    check(field["type"] == "struct kunit *" and field["size"] == width and field["offset"] % width == 0,
          "unsupported task_struct.kunit_test")
    return size, field["offset"]


def _hot_pointer(record, width, size):
    """Check the initial pointer in the anonymous union and struct of pcpu_hot."""
    n, _ = struct_fields(record, "pcpu_hot", width, ())
    check(n == size, "pcpu_hot size mismatch")
    for kind in ("union", "struct"):
        choices = [m for m in record["members"] if m["kind"] == kind and not m["name"]]
        check(len(choices) == 1, f"expected an anonymous pcpu_hot {kind}")
        record = choices[0]
        check(record["offset"] == record["bitOffset"] == 0 and width <= record["size"] <= n,
              "invalid pcpu_hot member")
        n = record["size"]
    fields = [m for m in record["members"] if m["name"] == "current_task"]
    check(len(fields) == 1 and fields[0]["kind"] == "field" and fields[0]["type"] == "struct task_struct *" and
          fields[0]["size"] == width and fields[0]["offset"] == fields[0]["bitOffset"] == 0,
          "expected pcpu_hot to start with current_task")


def prepare_current(session, kernel, case):
    """Check the test module, then load its matching kernel and locate the task field."""
    width = ABSOLUTE[case.arch][0]
    size, offset = _task(session, width)
    session.load(kernel)
    check(session.architecture == case.arch and _task(session, width) == (size, offset),
          "kernel and module disagree on task_struct.kunit_test")
    check_context(session, case, "kernel")
    if case.arch == "aarch64":
        return CurrentTest(size, offset, width, "sp_el0")
    exports = session.linux_kernel_exports
    template = exports.get("per_cpu")
    check(template and not exports.get("per_cpu_error"), "expected an x86 per-CPU template")
    slots = [v for v in template["variables"] if v["name"] in ("current_task", "pcpu_hot")]
    check(len(slots) == 1, "expected one per-CPU current_task or pcpu_hot")
    slot = slots[0]
    name, base = slot["name"], int(template["addr"], 16)
    addresses = [int(v["addr"], 16) for v in exports["exports"] if v["name"] == name]
    check(0 <= slot["offset"] <= template["size"] - slot["size"] and slot["offset"] % width == 0 and
          addresses == [base + slot["offset"]], "invalid current task per-CPU export")
    if name == "pcpu_hot":
        _hot_pointer(session.local_type(name), width, slot["size"])
    else:
        check(slot["size"] == width, "invalid current_task pointer width")
    return CurrentTest(size, offset, width, name, base, template["size"], slot["offset"])

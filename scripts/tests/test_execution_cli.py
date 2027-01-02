"""Persistent CLI/public C command equivalence for buffers and Linux kernels."""
import argparse
import calendar
from contextlib import ExitStack
import ctypes
from datetime import datetime, timedelta
import gzip
import hashlib
import json
import os
from pathlib import Path
import queue
import re
import struct
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
sys.path.insert(0, str(ROOT / "pluginsdk/python"))
from neverd_plugin import Execution, NeverDError, Session
from neverd_plugin.abi import NeverDExecutionOptionsV1
from neverd_plugin.ffi import HostAPI
from linux_driver_callbacks import prepare_driver_objects
from prepare_linux_kernel import read_kernel_types
from trace_linux_driver import prepare as prepare_driver_trace, trace as trace_driver
from verify_linux_kernel import (KERNEL_ABI, check_bit_counts, check_calendar, check_memory_ops,
                                 check_mount_options, check_seq_file, check_ticks, check_unary_source)

if __package__:
    from .test_linux_module_package import newc, vendor_boot
    from .test_prepare_linux_process import device_tree
else:
    from test_linux_module_package import newc, vendor_boot
    from test_prepare_linux_process import device_tree

OPTIONS = None


def arm64_pointer_image(layout):
    """Build a flat Image whose function reads a pointer supplied by RELA."""
    from test_arm64_linux_alternatives import BTI, RET, branch, make_image

    text_only = layout == "text"
    compact = layout == "pc-relative"
    link = 0xFFFF800012000000
    entry = 0x1600 if text_only else 0x3600
    table, slot, data = entry + 0x200, entry + 32, entry + 128
    symbols = [(entry, "Tread_test_pointer")]
    if text_only:
        symbols += [(entry + 256, "t__relocate_kernel"),
                    (entry + 320, "Tafter_relocation")]
    elif compact:
        symbols += [(entry + 16, "Tsecond_target"),
                    (table, "R__pi_rela_start"), (table + 96, "R__pi_rela_end")]
    else:
        symbols += [(table, "R" + layout + "start"), (table + 24, "R" + layout + "end")]
    image = make_image(0x1000, version="6.1.0", text_only=text_only,
                       layout="pc-relative" if compact else "relative",
                       modern_kallsyms=True, extra_symbols=symbols)
    relative_base = len(image) - 8
    image.extend(bytes(0x5000 - len(image)))
    struct.pack_into("<II", image, 0, branch(0, 0x2100 if text_only else 0x1000), 0)
    struct.pack_into("<Q", image, 16, len(image))
    # ldr x0, literal / ldr x0, [x0] / ret
    struct.pack_into("<III", image, entry, 0x58000100, 0xF9400000, RET)
    struct.pack_into("<Q", image, data, 42)
    struct.pack_into("<QQQ", image, table, link + slot, 1027, link + data)
    if compact:
        # Two distinct independently encoded text starts corroborate _text.
        struct.pack_into("<I", image, entry + 16, RET)
        for index, value in enumerate((link + entry, link + entry + 16, 0), 1):
            struct.pack_into("<QQQ", image, table + index * 24,
                             link + slot + index * 8, 1027, value)
    if text_only:
        # The normalized kallsyms base is _stext, one page past the header.
        # BTI and paired ADRP/ADD instructions name [0x1800, 0x1830).
        struct.pack_into("<5I", image, entry + 256, BTI, 0x90000009, 0x91200129,
                         0x9000000A, 0x9120C14A)
        struct.pack_into("<QQQ", image, table + 24, link + relative_base, 1027,
                         link + 0x1000)
    return image, entry, link


def arm64_text_export_image(*, aliases=False, bitmap=False, gap=False):
    """Two leaves with a PREL32 export and optional inter-function padding."""
    from test_arm64_linux_alternatives import NOP, RET, branch, make_image

    entry, table = 0x360C, 0x3800
    code = "_find_next_bit" if bitmap else "step_result"
    data = "__data_slot" if bitmap else "last_result"
    # A NOP in the gap leaves no exact, adjacent return boundary. This
    # exercises explicit export/BTF lookup without a published function.
    second = entry + (16 if gap else 12)
    labels = [(entry, "T" + code), (second, "Tsecond_body"),
              (table, "R__start_rodata"), (table, "R__start___ksymtab"),
              (table + 24, "R__stop___ksymtab"),
              (entry, "T" + data) if aliases else (table + 96, "D" + data),
              (table + 256, "R__end_rodata")]
    version = "6.12.0-neverd" if bitmap else "6.1.0"
    image = make_image(0x1000, version=version, modern_kallsyms=True, extra_symbols=labels)
    image.extend(bytes(0x5000 - len(image)))
    struct.pack_into("<II", image, 0, branch(0, 0x1000), 0)
    struct.pack_into("<Q", image, 16, len(image))
    struct.pack_into("<3I", image, entry - 12, 0x91001400, NOP, RET)
    struct.pack_into("<3I", image, entry, NOP, 0x91001C00, RET)
    if gap:
        struct.pack_into("<I", image, entry + 12, NOP)
    struct.pack_into("<2I", image, second, 0x91002C00, RET)
    # Only the second record normally names text. The alias variant
    # makes both records refer to the same executable word.
    names = f"{data}\0{code}\0".encode("ascii")
    image[table + 24:table + 24 + len(names)] = names
    struct.pack_into("<6i", image, table, entry - table if aliases else 96,
                     20, 0, entry - table - 12, 20, 0)
    return image, entry, table


def arm64_config_image(config, release, *, btf=b""):
    """Minimal Image and two records for testing outer payload boundaries."""
    image = bytearray(4096)
    struct.pack_into("<I", image, 0, 0x14000010)
    struct.pack_into("<Q", image, 16, len(image))
    image[56:60] = b"ARM\x64"
    struct.pack_into("<I", image, 64, 0xD65F03C0)
    record = b"IKCFG_ST" + gzip.compress(config, mtime=0) + b"IKCFG_ED"
    fields = (b"Linux", b"node", release, b"#1 SMP", b"aarch64", b"lab")
    uts = b"".join(field.ljust(65, b"\0") for field in fields)
    banner = b"Linux version " + release + b" (fixture@test) (cc) #1 SMP\n\0"
    proc_format = b"%s version %s (fixture@test) (cc) %s\n\0"
    image[256:256 + len(record)] = record
    image[1024:1024 + len(btf)] = btf
    image[3072:3072 + len(banner)] = banner
    image[3210:3210 + len(proc_format)] = proc_format
    image[3400:3400 + len(uts)] = uts
    return image, record, uts


def packet_btf(*, debug_lock=False):
    """LP64 packet cursors, anonymous links and queues sharing nested lock types."""
    strings = bytearray(b"\0")
    types = bytearray()

    def name(text):
        if not text:
            return 0
        start = len(strings)
        strings.extend(text.encode() + b"\0")
        return start

    def record(label, kind, value, fields=()):
        types.extend(struct.pack("<3I", name(label), kind << 24 | len(fields), value))
        for field, type_id, offset in fields:
            types.extend(struct.pack("<3I", name(field), type_id, offset * 8))

    for label, width in (("unsigned int", 4), ("unsigned char", 1), ("unsigned short", 2)):
        record(label, 1, width)  # 1..3
        types.extend(struct.pack("<I", width * 8))
    record("u8", 8, 2)  # 4
    record("u16", 8, 3)  # 5
    record("", 2, 0)  # 6, void *
    record("", 2, 10)  # 7, struct sk_buff *
    record("", 4, 16, [("next", 7, 0), ("prev", 7, 8)])  # 8
    record("", 5, 16, [("", 8, 0)])  # 9
    record("sk_buff", 4, 232, [("", 9, 0), ("len", 1, 112), ("data_len", 1, 116),
                                ("tail", 1, 188), ("end", 1, 192),
                                ("head", 6, 200), ("data", 6, 208)])  # 10
    record("qspinlock", 4, 4, [("locked", 4, 0), ("pending", 4, 1), ("tail", 5, 2)])  # 11
    record("arch_spinlock_t", 8, 11)  # 12
    record("raw_spinlock", 4, 64 if debug_lock else 4, [("raw_lock", 12, 0)])  # 13
    record("spinlock", 4, 64 if debug_lock else 4, [("rlock", 13, 0)])  # 14
    record("spinlock_t", 8, 14)  # 15
    record("sk_buff_head", 4, 88 if debug_lock else 24,
           [("", 9, 0), ("qlen", 1, 16), ("lock", 15, 24 if debug_lock else 20)])
    record("raw_spinlock_t", 8, 13)  # 17
    record("", 2, 19)  # 18
    record("list_head", 4, 16, [("next", 18, 0), ("prev", 18, 8)])  # 19
    record("wait_queue_func_t", 8, 6)  # 20, opaque callback
    record("wait_queue_entry", 4, 40, [("flags", 1, 0), ("private", 6, 8),
                                       ("func", 20, 16), ("entry", 19, 24)])
    for label, lock, links in (("wait_queue_head", 15, "head"),
                               ("swait_queue_head", 17, "task_list")):
        record(label, 4, 80 if debug_lock else 24,
               [("lock", lock, 0), (links, 19, 64 if debug_lock else 8)])
    record("completion", 4, 88 if debug_lock else 32, [("done", 1, 0), ("wait", 23, 8)])
    record("unsigned long", 1, 8)  # 25
    types.extend(struct.pack("<I", 64))
    record("u64", 8, 25)
    record("u32", 8, 1)
    record("", 4, 8, [("count", 27, 0), ("need_resched", 27, 4)])  # 28
    record("", 5, 8, [("preempt_count", 26, 0), ("preempt", 28, 0)])  # 29
    record("thread_info", 4, 48, [("flags", 25, 0), ("", 29, 24)])
    record("task_struct", 4, 4736, [("thread_info", 30, 0)])
    return (struct.pack("<HBBIIIII", 0xeb9f, 1, 0, 24, 0, len(types),
                        len(types), len(strings)) + types + strings)


def btf(words, names):
    types = struct.pack(f"<{len(words)}I", *words)
    return (struct.pack("<HBBIIIII", 0xeb9f, 1, 0, 24, 0, len(types),
                        len(types), len(names)) + types + names)


def bitmap_export_image(*, second=2):
    """A kernel exporting the six-argument search ABI to an external module."""
    image, _, _ = arm64_text_export_image(bitmap=True)
    names = b"\0word\0_find_next_bit\0"
    types = btf([1, 1 << 24, 8, 64,
                 0, 2 << 24, 1,
                 0, 13 << 24 | 6, 1, 0, 2, 0, second, 0, 1, 0, 1, 0, 1, 0, 1,
                 6, 12 << 24 | 1, 3], names)
    image[0x3a00:0x3a00 + len(types)] = types
    return image


def split_btf_pair(*, machine=183, release=b"6.12.0-neverd", distilled=False, standalone=False, base_table=None):
    """A raw arm64 kernel and an ET_REL with non-allocated module BTF."""

    names = b"\0int\0queue_tag\0count\0"
    count = names.index(b"count")
    base = base_table or btf([1, 1 << 24, 4, 0x01000020, 5, 4 << 24 | 1, 4, count, 1, 0], names)
    image, _, _ = arm64_config_image(b"CONFIG_ARM64=y\n", b"6.12.0-neverd", btf=base)
    # Type IDs and string offsets in the module can refer back to the base.
    start = len(names)
    split = btf([start, 4 << 24 | 2, 8, count, 1, 0, start + 13, 2, 32],
                b"module_queue\0tag\0")
    sections = [
        (".text", 6, bytes.fromhex("c0035fd6") if machine == 183 else b"\xc3"),
        (".gnu.linkonce.this_module", 3, bytes(64)),
        (".modinfo", 2, b"name=guest\0vermagic=" + release + b" SMP\0"),
        (".BTF", 0, base if standalone else split),
    ]
    if distilled:
        # Reverse the base IDs and move the member name into the local table.
        compact = b"\0queue_tag\0int\0"
        start = len(compact)
        sections[-1] = (".BTF", 0, btf(
            [start, 4 << 24 | 2, 8, start + 13, 2, 0, start + 19, 1, 32],
            b"module_queue\0count\0tag\0"))
        sections.append((".BTF.base", 0, btf(
            [1, 4 << 24, 4, 11, 1 << 24, 4, 0x01000020], compact)))
    shstr = b"\0" + b"".join(k.encode() + b"\0" for k, _, _ in sections) + b".shstrtab\0"
    sections.append((".shstrtab", 0, shstr))
    module = bytearray(64)
    headers = bytearray(64)
    for label, flags, data in sections:
        module.extend(bytes(-len(module) % 8))
        headers.extend(struct.pack("<IIQQQQIIQQ", shstr.index(label.encode() + b"\0"),
                                   3 if label == ".shstrtab" else 1, flags, 0,
                                   len(module), len(data), 0, 0, 8, 0))
        module.extend(data)
    module.extend(bytes(-len(module) % 8))
    ident = b"\x7fELF" + bytes([2, 1, 1]) + bytes(9)
    struct.pack_into("<16sHHIQQQIHHHHHH", module, 0, ident, 1, machine, 1, 0, 0,
                     len(module), 0, 64, 0, 0, 64, len(sections) + 1, len(sections))
    return image, module + headers


def arm64_efi_payload(section, data):
    """Minimal EFI application with separate RVA and file offset."""
    raw_size = (len(data) + 511) & ~511
    header = bytearray(512)
    header[:2] = b"MZ"
    struct.pack_into("<I", header, 60, 64)
    struct.pack_into("<4sHH12xH", header, 64, b"PE\0\0", 0xAA64, 1, 240)
    struct.pack_into("<H58xI4xH", header, 88, 0x20B, 512, 10)
    struct.pack_into("<8sIIII", header, 328, section, len(data), 4096, raw_size, 512)
    return header + data.ljust(raw_size, b"\0")


class LiveCLI:
    def __init__(self, test, executable, config, modules=None):
        self.test = test
        command = [str(executable), "execution", str(config)]
        if modules:
            command += ["--modules=" + str(modules)]
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.lines = queue.Queue()
        self.pending = {}
        self.errors = bytearray()
        self.output = threading.Thread(target=self._output, daemon=True)
        self.error = threading.Thread(target=self._error, daemon=True)
        self.output.start()
        self.error.start()
        test.addCleanup(self.close)
        self.initial = self.receive(created=True)

    def _output(self):
        for line in self.process.stdout:
            self.lines.put(line)
        self.lines.put(None)

    def _error(self):
        for line in self.process.stderr:
            if len(self.errors) < 1048576:
                self.errors.extend(line)

    def send(self, identity, op, **fields):
        value = {"id": identity, "op": op, **fields}
        self.raw(json.dumps(value, ensure_ascii=False).encode() + b"\n")

    def raw(self, data):
        self.process.stdin.write(data)
        self.process.stdin.flush()

    def receive(self, identity=None, created=False):
        key = "__created__" if created else identity
        if key in self.pending:
            return self.pending.pop(key)
        deadline = time.monotonic() + 8
        while True:
            try:
                line = self.lines.get(timeout=max(0.01, deadline - time.monotonic()))
            except queue.Empty:
                self.test.fail("CLI response timed out: " + str(key))
            self.test.assertIsNotNone(line, self.errors.decode("utf-8", "replace"))
            value = json.loads(line)
            response_key = "__created__" if value.get("type") == "created" else value.get("id")
            if response_key == key:
                return value
            self.pending[response_key] = value
            self.test.assertLess(time.monotonic(), deadline, "CLI response ID was never received")

    def request(self, identity, op, **fields):
        self.send(identity, op, **fields)
        return self.receive(identity)

    def finish(self, status=0):
        if self.process.stdin and not self.process.stdin.closed:
            self.process.stdin.close()
        self.test.assertEqual(self.process.wait(timeout=10), status,
                              self.errors.decode("utf-8", "replace"))

    def close(self):
        if self.process.stdin and not self.process.stdin.closed:
            try:
                self.process.stdin.close()
            except BrokenPipeError:
                pass
        if self.process.poll() is None:
            try:
                self.process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=10)
                self.test.fail("persistent CLI failed to stop and join on EOF")
        self.output.join(timeout=2)
        self.error.join(timeout=2)
        self.process.stdout.close()
        self.process.stderr.close()


class KernelVerifier(unittest.TestCase):
    def test_driver_trace_keeps_explicit_execution_options(self):
        env = {"kind": "linux-kernel", "module_id": "demo", "symbol": "init_module",
               "driver_registrations": [{"bus": "usb", "driver": "bridge",
                                         "module_name": "guest_drivers", "errno": 19}]}
        config = {"environment": env, "run": {"limits": {"events": 17}}}
        path = Path(__file__)
        prepared, modules = prepare_driver_trace(config, path)
        self.assertEqual(prepared["run"], {"limits": {"events": 17},
                                           "pause_stages": ["loaded", "returned"]})
        self.assertEqual(modules["modules"], [{"id": "demo", "image": str(path.resolve())}])
        self.assertNotIn("pause_stages", config["run"])
        for change in ({"kind": "buffer"}, {"kernel_id": "core"}, {"module_id": ""},
                       {"symbol": "cleanup_module"}, {"arguments": [1]},
                       {"driver_registrations": []}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                prepare_driver_trace({"environment": {**env, **change}}, path)
        with self.assertRaisesRegex(ValueError, "pause_stages"):
            prepare_driver_trace({"environment": env, "run": {"pause_stages": ["loaded"]}}, path)

    def test_driver_trace_keeps_dependency_order_and_rejects_ambiguous_bindings(self):
        path = Path(__file__)
        options = {"environment": dict(kind="linux-kernel", module_id="main", symbol="init_module",
                                       cleanup=True, dependency_ids=["first", "second"],
                                       dependency_lifecycle=["first", "second"])}
        first, second = f"first={path}", f"second={path}"
        prepared, modules = prepare_driver_trace(options, path, providers=[second, first])
        self.assertEqual([row["id"] for row in modules["modules"]], ["main", "first", "second"])
        self.assertEqual(prepared["run"]["pause_stages"],
                         ["loaded", "dependencies_ready", "returned", "cleaned", "dependencies_cleaned"])
        self.assertNotIn("run", options)
        for change, providers in (({}, [first]), ({}, [first, first]), ({}, [first, second, f"extra={path}"]),
                                  ({"resolve_dependencies": True}, [first, second]),
                                  ({"dependency_lifecycle": ["second", "first"]}, [first, second]),
                                  ({"dependency_ids": ["first", "first"]}, [first]),
                                  ({"module_id": "first"}, [first, second])):
            env = dict(options["environment"], **change)
            with self.assertRaises(ValueError):
                prepare_driver_trace({"environment": env}, path, providers=providers)
        env = dict(options["environment"], resolve_dependencies=True)
        del env["dependency_ids"]
        with self.assertRaisesRegex(ValueError, "explicit file"):
            prepare_driver_trace({"environment": env}, path, providers=[first])
        with self.assertRaisesRegex(ValueError, "kernel_id"):
            prepare_driver_trace(options, path, kernel=path, providers=[first, second])
        env["kernel_id"] = "first"
        with self.assertRaisesRegex(ValueError, "reuse"):
            prepare_driver_trace({"environment": env}, path, kernel=path, providers=[first, second])

    def test_driver_trace_keeps_progress_when_a_helper_stops(self):
        class Guest:
            stage = "loaded"

            def command(self, action):
                if action == "run":
                    if self.stage == "loaded":
                        return dict(state="paused", stage=self.stage, reason="stage")
                    return dict(state="failed", stage=self.stage, reason="unsupported_service")
                if action == "resume":
                    self.stage = "executing"
                    return {}
                return {"environment_report": {
                    "kernel_page_size": 16384, "xarray_mark_shift": 28,
                    "printk": [] if self.stage == "loaded" else [{"level": 3, "text": "registration failed"}],
                    "jiffies": "0x2" if self.stage == "loaded" else "0x4",
                    "random_bytes": {"size": "0x4", "consumed": "0x0" if self.stage == "loaded" else "0x4"},
                    "heap": {"live": "0x0" if self.stage == "loaded" else "0x1"},
                }}

        result = trace_driver(Guest())
        self.assertEqual(result["xarray_mark_shift"], 28)
        self.assertNotIn("kernel_page_size", result["stages"][0])
        self.assertEqual([s["jiffies"] for s in result["stages"]], ["0x2", "0x4"])
        self.assertEqual(result["stages"][0]["printk"], [])
        self.assertEqual(result["stages"][-1]["printk"], [{"level": 3, "text": "registration failed"}])
        self.assertEqual(result["stop"]["state"], "failed")
        self.assertEqual([s["stage"] for s in result["stages"]], ["loaded", "executing"])
        self.assertEqual([s["random_bytes"]["consumed"] for s in result["stages"]], ["0x0", "0x4"])
        self.assertEqual([s["heap"]["live"] for s in result["stages"]], ["0x0", "0x1"])

    def test_require_definition_with_one_input_and_a_result(self):
        helper = b"int helper(void) { return 0; }\n"
        for body in (b"int sub_40(int x) { return x; }",
                     b"int int_sqrt(int x);",
                     b"int int_sqrt(void) { return 0; }",
                     b"int int_sqrt(int x, int y) { return x; }",
                     b"void int_sqrt(int x) { return; }"):
            with self.subTest(body=body), self.assertRaisesRegex(ValueError, "int_sqrt"):
                check_unary_source("test", helper + body, "int_sqrt")
        check_unary_source("test", helper + b"int int_sqrt(int x)\n{ return (x); }", "int_sqrt")
        with self.assertRaisesRegex(ValueError, "__sw_hweight32"):
            check_unary_source("fast", b"int __sw_hweight32(int x, int y) { return x; }",
                               "__sw_hweight32")

    def test_mount_options_use_guest_records_and_check_unused_bytes(self):
        def replay(arch, codes, corrupt=False):
            width = 4 if arch == "x86" else 8
            base = 0x60000000 if width == 4 else 0x160000000
            memory = bytearray(256)
            token_rows = iter(((11, ()), (12, (5, 9)), (13, (4, 6, 7, 10, 11, 13)),
                               (-71, (5, 5)), (-71, ())))
            numbers = iter(zip(codes, (-42, 31, None, 1, 1)))
            args = []

            def request(op, **params):
                if op == "lookup":
                    return {"found": True, "address": {"match_token": "0x10", "match_int": "0x20"}[
                        params["symbol"]]}
                if op == "inspect":
                    return {"environment_report": {"heap": {"base": hex(base)}}}
                if op in ("write", "read"):
                    start = int(params["address"], 16) - base
                    if op == "read":
                        return {"bytes_hex": memory[start:start + params["size"]].hex()}
                    data = bytes.fromhex(params["bytes_hex"])
                    memory[start:start + len(data)] = data
                    return {}
                if op == "invoke":
                    call = params["invocation"]
                    args[:] = [int(a["value"], 16) - base for a in call["arguments"]]
                    self.assertEqual(call["entry"], "0x10" if len(args) == 3 else "0x20")
                    return {}
                self.assertEqual(op, "run")
                dest = args[-1]
                if len(args) == 3:
                    source, table, _ = args
                    ptr = int.from_bytes(memory[table + width:table + 2 * width], "little") - base
                    self.assertEqual(memory[ptr:ptr + 9], b"privport\0")
                    code, offsets = next(token_rows)
                    data = b"".join((base + source + off).to_bytes(width, "little")
                                    for off in offsets)
                else:
                    code, value = next(numbers)
                    data = b"" if code else value.to_bytes(4, "little", signed=True)
                    if corrupt:
                        memory[dest + 4] = 0
                memory[dest:dest + len(data)] = data
                return {"reason": "invocation_complete", "invocation": {"value": hex(code & 0xffffffff)}}

            return check_mount_options(request, arch)

        bounded = [0, 0, -22, 0, -34]
        self.assertEqual(replay("x86", bounded)["match_int"]["bytes_24"], -34)
        self.assertEqual(replay("aarch64", [-12] * 5)["match_int"]["negative"], -12)
        self.assertEqual(replay("x86_64", bounded)["token_cases"], 5)
        with self.assertRaisesRegex(ValueError, "match_int.*unexpected byte"):
            replay("x86", bounded, corrupt=True)
        with self.assertRaisesRegex(ValueError, "match_int.*expected"):
            replay("aarch64", [-12, 0])
        with self.assertRaisesRegex(ValueError, "missing match_token"):
            check_mount_options(lambda *args, **kwargs: {"found": False}, "x86_64")

    def test_ticks_check_wide_input_and_output_only_for_a_resolved_symbol(self):
        def verify(available, truncate=False):
            values = []
            result = None

            def request(op, **params):
                nonlocal result
                if op == "lookup":
                    name = params["symbol"]
                    return {"found": available or name != "jiffies64_to_nsecs", "address": name}
                if op == "run":
                    return {"reason": "invocation_complete", "invocation": {"value": hex(result)}}
                self.assertEqual(op, "invoke")
                call = params["invocation"]
                arg, = call["arguments"]
                if call["entry"] == "jiffies64_to_nsecs":
                    self.assertTrue(call["return_u64"])
                    values.append(int(arg["u64"], 16))
                    result = values[-1] * 10_000_000 // 3
                    if truncate:
                        result &= 0xffffffff
                elif call["entry"] == "clock_t_to_jiffies":
                    result = 300
                else:
                    n = int(arg["value"], 16)
                    scale = {"__msecs_to_jiffies": 1000, "__usecs_to_jiffies": 1_000_000}[call["entry"]]
                    result = (1 << 30) - 2 if n == 0x80000000 else (n * 300 + scale - 1) // scale

            ticks = check_ticks(request, "x86", "300")
            if available:
                self.assertEqual(ticks["nsec_cases"], 7)
                self.assertIn(1 << 32, values)
                self.assertLess(max(values) * 1_000_000_000, 1 << 64)
            else:
                self.assertNotIn("nsec_cases", ticks)
                self.assertEqual(values, [])

        verify(False)
        verify(True)
        with self.assertRaisesRegex(ValueError, "jiffies64_to_nsecs.*expected"):
            verify(True, truncate=True)

    def test_memory_comparisons_observe_the_whole_buffer_and_return_values(self):
        def run(arch, abi, error=None):
            invocation = None

            def guest(op, **kwargs):
                nonlocal invocation
                if op == "lookup":
                    self.assertEqual(kwargs["instance_id"], "core")
                    return {"found": True, "address": kwargs["symbol"]}
                if op == "invoke":
                    invocation = kwargs["invocation"]
                    self.assertEqual(invocation["abi"], abi)
                    return {}
                self.assertEqual(op, "run")
                name = invocation["entry"]
                buf, = invocation["buffers"]
                self.assertTrue(buf["capture"])
                data = bytearray.fromhex(buf["input_hex"])
                self.assertEqual(len(data), buf["size"])
                dest, src, size = invocation["arguments"]
                offset = dest["offset"]
                count = size["value"]
                address = 0x12000
                result = address + offset
                if name == "memset":
                    for i in range(count):
                        data[offset + i] = src["value"] % 256
                    if error == "tail":
                        data[offset + count] ^= 1
                elif name == "memcmp":
                    result = 0
                    for i in range(count):
                        result = data[offset + i] - data[src["offset"] + i]
                        if result:
                            break
                    if error == "sign":
                        result = -result
                    result = 0x1234567800000000 | (result & 0xffffffff)
                else:
                    self.assertIn(name, ("memcpy", "memmove"))
                    start = src["offset"]
                    if name == "memcpy":
                        self.assertGreaterEqual(abs(offset - start), count)
                    order = range(count)
                    if offset > start and error != "forward":
                        order = reversed(order)
                    for i in order:
                        data[offset + i] = data[start + i]
                    if error == "pointer":
                        result += 1
                return {"reason": "invocation_complete", "invocation": {
                    "value": hex(result), "buffers": [{"address": hex(address), "bytes_hex": data.hex()}]}}

            return check_memory_ops(guest, arch)

        for arch, abi in (("x86", "linux_kernel_i386"), ("x86_64", "sysv_amd64"),
                          ("aarch64", "aapcs64")):
            with self.subTest(arch=arch):
                self.assertEqual(run(arch, abi), {"memset": 32, "memcpy": 32, "memmove": 48, "memcmp": 46})
        for fault, reason in (("tail", "memset.*bytes"), ("sign", "memcmp.*sign"),
                              ("forward", "memmove.*bytes"), ("pointer", "memcpy.*pointer")):
            with self.subTest(fault=fault), self.assertRaisesRegex(ValueError, reason):
                run("aarch64", "aapcs64", fault)
        with self.assertRaisesRegex(ValueError, "missing memset"):
            check_memory_ops(lambda *args, **kwargs: {"found": False}, "x86")

    def test_calendar_uses_guest_year_width_and_checked_buffers(self):
        def run(arch, abi, fault=None):
            fields = "<8i" if arch == "x86" else "<5i4xqii"
            symbols = ("mktime64", "time64_to_tm", "rtc_time64_to_tm", "rtc_tm_to_time64",
                       "rtc_valid_tm", "rtc_month_days")
            spec = None

            def guest(op, **params):
                nonlocal spec
                if op == "lookup":
                    name = params["symbol"]
                    if name not in symbols or name == fault:
                        return {"found": False}
                    return {"found": True, "address": hex(0x100 + symbols.index(name))}
                if op == "invoke":
                    spec = params["invocation"]
                    self.assertEqual(spec["abi"], abi)
                    return {}
                self.assertEqual(op, "run")
                name = symbols[int(spec["entry"], 16) - 0x100]
                args = spec["arguments"]
                result = {"value": "0x0"}
                if name == "mktime64":
                    self.assertTrue(spec["return_u64"])
                    stamp = calendar.timegm([int(a["value"], 0) for a in args])
                    result["value"] = hex(stamp & (0xffffffff if fault == "truncate" else (1 << 64) - 1))
                elif name == "rtc_month_days":
                    month, year = (int(a["value"], 0) for a in args)
                    result["value"] = hex(calendar.monthrange(year, month + 1)[1])
                else:
                    self.assertEqual(args[-1], {"buffer": 0, "offset": 16})
                    data = bytearray.fromhex(spec["buffers"][0]["input_hex"])
                    if name in ("time64_to_tm", "rtc_time64_to_tm"):
                        stamp = ctypes.c_int64(int(args[0]["u64"], 0)).value
                        offset = ctypes.c_int32(int(args[1]["value"], 0)).value if len(args) == 3 else 0
                        t = (datetime(1970, 1, 1) + timedelta(seconds=stamp + offset)).timetuple()
                        row = [t.tm_sec, t.tm_min, t.tm_hour, t.tm_mday, t.tm_mon - 1,
                               t.tm_year - 1900, (t.tm_wday + 1) % 7, t.tm_yday]
                        if name == "time64_to_tm":
                            row[-1] -= 1
                            struct.pack_into(fields, data, 16, *row)
                            if fault == "overrun":
                                data[-16] = 0
                        else:
                            struct.pack_into("<9i", data, 16, *row, int(fault == "dst"))
                    else:
                        sec, minute, hour, day, mon, year, *_ = struct.unpack_from("<9i", data, 16)
                        if name == "rtc_tm_to_time64":
                            self.assertTrue(spec["return_u64"])
                            value = calendar.timegm((year + 1900, mon + 1, day, hour, minute, sec))
                            result["value"] = hex(value)
                        else:
                            try:
                                datetime(year + 1900, mon + 1, day, hour, minute, sec)
                                valid = year >= 70
                            except ValueError:
                                valid = False
                            if not valid and fault != "ignore":
                                result["value"] = "0xffffffea"
                    result["buffers"] = [{"bytes_hex": data.hex()}]
                return {"reason": "invocation_complete", "invocation": result}

            return check_calendar(guest, arch)

        for arch, abi in (("x86", "linux_kernel_i386"), ("x86_64", "sysv_amd64"),
                          ("aarch64", "aapcs64")):
            with self.subTest(arch=arch):
                self.assertEqual(run(arch, abi), dict(mktime64=16, time64_to_tm=48, rtc_time64_to_tm=12,
                                                      rtc_tm_to_time64=12, rtc_month_days=12, rtc_valid_tm=19))
        for fault, reason in (("time64_to_tm", "missing"), ("truncate", "mktime64"),
                              ("overrun", "outside"), ("dst", "rtc_time64_to_tm"), ("ignore", "rtc_valid_tm")):
            with self.subTest(fault=fault), self.assertRaisesRegex(ValueError, reason):
                run("x86", "linux_kernel_i386", fault)

    def test_bit_counts_resolve_each_width_and_check_the_guest_result(self):
        def only_32(op, **params):
            if op == "lookup":
                return {"found": params["symbol"] == "__sw_hweight32", "address": "0x20"}
            if op == "invoke":
                self.assertEqual(params["invocation"]["entry"], "0x20")
                return {}
            return {"reason": "invocation_complete", "invocation": {"value": "0x0"}}

        with self.assertRaisesRegex(ValueError, "__sw_hweight32.*expected 32"):
            check_bit_counts(only_32, "x86_64")
        with self.assertRaisesRegex(ValueError, "missing __sw_hweight32"):
            check_bit_counts(lambda *args, **kwargs: {"found": False}, "aarch64")


class ExecutionCLI(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if OPTIONS is None:
            raise unittest.SkipTest("configured CLI/library paths are required")
        cls.cli = Path(OPTIONS.neverd).resolve()
        library = Path(OPTIONS.library).resolve()
        cls.directory = os.add_dll_directory(str(library.parent)) if sys.platform == "win32" else None
        cls.api = HostAPI(ctypes.CDLL(str(library)))

    @classmethod
    def tearDownClass(cls):
        if cls.directory:
            cls.directory.close()

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="neverd-execution-cli-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        ident = b"\x7fELF" + bytes([2, 1, 1]) + bytes(9)
        header = struct.pack("<16sHHIQQQIHHHHHH", ident, 2, 62, 1, 0,
                             64, 0, 0, 64, 56, 1, 64, 0, 0)
        segment = struct.pack("<IIQQQQQQ", 1, 6, 4096, 0x50000, 0, 8, 8, 4096)
        self.image = self.root / "data.elf"
        self.image.write_bytes((header + segment).ljust(4096, b"\0") + bytes([42]) + bytes(7))
        self.handles = []
        self.addCleanup(self.release)

    def take(self, pointer):
        if not pointer:
            return ""
        try:
            return ctypes.string_at(pointer).decode("utf-8")
        finally:
            self.api.function("neverd_free_string")(ctypes.cast(pointer, ctypes.c_char_p))

    def call(self, name, *args):
        error = ctypes.c_void_p()
        result = self.api.function(name)(*args, ctypes.byref(error))
        if error.value:
            return result, self.take(error.value)
        return result, None

    def release(self):
        for kind, handle in reversed(self.handles):
            self.call("neverd_" + kind + "_destroy", handle)

    def write(self, name, data):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(data, ensure_ascii=False), encoding="utf-8")
        return path

    def config(self, code="B84900000090", stop=0x10005):
        data = code.ljust(512, "0") + "4889114889D04883C002C3"
        return {"environment": {"kind": "buffer", "cpu": {"backend": "unicorn"},
            "memory_limit": 1048576, "entry": 0x10000, "stop_pc": stop,
            "stack_pointer": 0x80F00,
            "regions": [{"address": 0x10000, "size": 4096, "permissions": "rx", "bytes_hex": data},
                        *[{"address": address, "size": 4096, "permissions": "rw"}
                          for address in (0x60000, 0x80000, 0xA0000)]],
            "invocation": {"stack_base": 0xA0000, "stack_size": 4096, "return_pc": 0x10300}},
            "run": {"pause_stages": ["stopped"], "memory_transfer_limit": 4096}}

    def binding(self):
        return {"id": "data-instance", "module_id": "data", "guest_name": "data",
                "address_space": "buffer", "base": "0x50000", "size": 4096}

    def live(self, config=None, modules=None, name="execution.json"):
        path = self.write(name, self.config() if config is None else config)
        return LiveCLI(self, self.cli, path, modules)

    def direct(self, config, modules=None):
        if modules:
            source, error = self.call("neverd_module_set_from_file", str(modules).encode())
        else:
            source, error = self.call("neverd_module_set_create_v1", None)
        self.assertTrue(source, error)
        self.handles.append(("module_set", source))
        text = json.dumps(config).encode()
        options = NeverDExecutionOptionsV1(ctypes.sizeof(NeverDExecutionOptionsV1), source, text)
        handle, error = self.call("neverd_execution_create_v1", ctypes.byref(options))
        self.assertTrue(handle, error)
        self.handles.append(("execution", handle))
        return handle

    def direct_command(self, handle, identity, op, **fields):
        text = json.dumps({"id": identity, "op": op, **fields}).encode()
        result, error = self.call("neverd_execution_command_json", handle, text)
        return json.loads(self.take(result)) if result else None, error

    def test_creation_is_stopped_and_does_not_run_instructions(self):
        cli = self.live()
        self.assertEqual(cli.initial["result"]["instructions"], "0x0")
        self.assertEqual(cli.initial["result"]["event"]["state"], "ready")
        self.assertTrue(cli.request("quit", "quit")["result"]["quit"])
        cli.finish()

    def test_documented_configuration_and_call_are_executable(self):
        text = (ROOT / "docs/runtime-modules.md").read_text(encoding="utf-8")
        section = text.split("## Persistent execution C API", 1)[1]
        config = json.loads(section.split("```json\n", 1)[1].split("```", 1)[0])
        cli = self.live(config)
        cli.request("run-1", "run")
        request = {"entry": "0x11000", "abi": "win64", "arguments": [{"value": 40}, {"value": 2}]}
        cli.request("call-1", "invoke", invocation=request)
        event = cli.request("call-run-1", "run")["result"]
        self.assertEqual(event["reason"], "invocation_complete")
        self.assertEqual(event["invocation"]["value"], "0x2A")
        cli.request("quit-1", "quit")
        cli.finish()

    def test_documented_driver_registrations_match_public_sdk(self):
        self.check_driver_example("Replay driver registration", "drivers", "0x0")

    def test_driver_trace_rejects_duplicate_fields_before_opening_the_library(self):
        options = self.root / "duplicate.json"
        options.write_text('{"environment":{"module_id":"a","module_id":"b"}}', encoding="utf-8")
        result = subprocess.run([sys.executable, ROOT / "scripts/trace_linux_driver.py",
                                 "--library", self.root / "missing.so", "--options", options,
                                 self.root / "missing.ko"], capture_output=True, timeout=120)
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stdout, b"")
        self.assertEqual(result.stderr.strip(), b"duplicate JSON field module_id")

    def test_guest_irq_masks_round_trip_with_and_without_imported_locks(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        for isa in ("I386", "X64", "AArch64"):
            for kind, symbol, fields, transferred in (
                    ("irq", "guest_irq_masks", {}, "0x0"),
                    ("spinlock", "guest_spinlock",
                     {"spinlock_layout": "qspinlock", "arguments": [0, 0]}, "0x1A"),
                    ("rwlock", "guest_rwlock_irq", {"rwlock_layout": "qrwlock"}, "0x5A")):
                for level in ("O0", "O2"):
                    with self.subTest(isa=isa, kind=kind, level=level):
                        path = directory / f"{isa}-{kind}-{level}.ko"
                        modules = {"modules": [{"id": "core", "image": str(path)}]}
                        env = {"kind": "linux-kernel", "module_id": "core",
                               "cpu": {"backend": "unicorn"}, "symbol": symbol, **fields}
                        cfg = {"environment": env, "run": {"instruction_quantum": 1}}
                        with Execution(cfg, modules=modules, host=self.api) as guest:
                            event = guest.command("run")
                            self.assertEqual(event["state"], "completed", event)
                            report = guest.command("inspect")["environment_report"]
                            self.assertEqual(report["return_value"], "0x2A")
                            self.assertEqual(report["helper_bytes"], transferred)

    def test_i386_waits_and_completions_match_public_sdk(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        abi = {"priority_flag": 16, "wake_returns_count": True, "separate_exclusive": True}
        for kind, symbol, fields, fn, count in (
                ("wait", "guest_wait_round_trip", {"arguments": [16, 1], "waitqueue_abi": abi},
                 "remove_wait_queue", "0x5"),
                ("completion", "guest_completion_round_trip", {}, "try_wait_for_completion", "0x3"),
                ("completion", "guest_completion_timeout",
                 {"arguments": [0], "driver_policy": {"completion_timeouts": "expire"}},
                 "wait_for_completion_timeout", "0x2")):
            with self.subTest(symbol=symbol):
                path = directory / f"I386-{kind}-O2.ko"
                modules = {"modules": [{"id": "core", "image": str(path)}]}
                env = {"kind": "linux-kernel", "module_id": "core", "cpu": {"backend": "unicorn"},
                       "symbol": symbol, "spinlock_layout": "qspinlock", **fields}
                cfg = {"environment": env, "run": {"instruction_quantum": 1}}
                with Execution(cfg, modules=modules, host=self.api) as guest:
                    event = guest.command("run")
                    self.assertEqual(event["state"], "completed", event)
                    report = guest.command("inspect")["environment_report"]
                    self.assertEqual(report["return_value"], "0x2A")
                    self.assertEqual(report["kernel_calls"][fn], count)
                    if "driver_policy" in fields:
                        self.assertEqual(report["driver_policy"]["expired_completions"], "0x2")

    def test_module_seq_file_imports_match_the_kernel_writer_checks(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        for isa, arch in (("I386", "x86"), ("X64", "x86_64"), ("AArch64", "aarch64")):
            for level in ("O0", "O2"):
                with self.subTest(isa=isa, level=level):
                    path = directory / f"{isa}-seq-{level}.ko"
                    modules = {"modules": [{"id": "core", "image": str(path)}]}
                    cfg = {"environment": {"kind": "linux-kernel", "module_id": "core",
                                           "cpu": {"backend": "unicorn"}, "symbol": "guest_seq"},
                           "run": {"pause_stages": ["loaded"]}}
                    with Execution(cfg, modules=modules, host=self.api) as guest:
                        self.assertEqual(guest.command("run")["stage"], "loaded")

                        def wrapper(op, **params):
                            if op == "lookup":
                                name = params["symbol"]
                                params["symbol"] = ("guest_seq_puts_internal" if name == "__seq_puts"
                                                    else "guest_" + name)
                            return guest.command(op, **params)

                        self.assertEqual(check_seq_file(wrapper, arch), {
                            "seq_putc": 9, "seq_write": 17, "seq_puts": 17, "__seq_puts": 17})

                        def corrupt(op, **params):
                            event = wrapper(op, **params)
                            if op == "run":
                                data = event["invocation"]["buffers"][1]
                                data["bytes_hex"] = data["bytes_hex"][:-2] + "ff"
                            return event

                        with self.assertRaisesRegex(ValueError, "wrong destination"):
                            check_seq_file(corrupt, arch)
        with self.assertRaisesRegex(ValueError, "missing seq_write"):
            check_seq_file(lambda op, **kw: {"found": kw["symbol"] != "seq_write",
                                             "address": "0x1000"}, "x86")

    def test_module_calendar_imports_match_the_kernel_calendar_checks(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        for isa, arch in (("I386", "x86"), ("X64", "x86_64"), ("AArch64", "aarch64")):
            for level in ("O0", "O2"):
                with self.subTest(isa=isa, level=level):
                    path = directory / f"{isa}-calendar-{level}.ko"
                    modules = {"modules": [{"id": "core", "image": str(path)}]}
                    cfg = {"environment": {"kind": "linux-kernel", "module_id": "core",
                                           "cpu": {"backend": "unicorn"}, "symbol": "guest_calendar"},
                           "run": {"pause_stages": ["loaded"]}}
                    with Execution(cfg, modules=modules, host=self.api) as guest:
                        self.assertEqual(guest.command("run")["stage"], "loaded")

                        def wrapper(op, **params):
                            if op == "lookup":
                                params["symbol"] = "guest_" + params["symbol"]
                            return guest.command(op, **params)

                        self.assertEqual(check_calendar(wrapper, arch), {
                            "mktime64": 16, "time64_to_tm": 48, "rtc_time64_to_tm": 12,
                            "rtc_tm_to_time64": 12, "rtc_valid_tm": 19,
                            "rtc_month_days": 12, "rtc_year_days": 12})
                        for rtc in (True, False):
                            symbol = "rtc_time64_to_tm" if rtc else "time64_to_tm"
                            entry = wrapper("lookup", instance_id="core", symbol=symbol)["address"]
                            args = [{"u64": "0xffffffffffffffff"}]
                            if not rtc:
                                args.append({"value": "0x0"})
                            args.append({"buffer": 0})
                            wrapper("invoke", invocation={
                                "entry": entry, "abi": KERNEL_ABI[arch], "arguments": args,
                                "buffers": [{"size": 48, "input_hex": "a5" * 48, "capture": True}]})
                            event = wrapper("run")
                            self.assertEqual(event["reason"], "invocation_complete")
                            data = bytes.fromhex(event["invocation"]["buffers"][0]["bytes_hex"])
                            fmt = "<9i" if rtc else ("<8i" if arch == "x86" else "<5i4xqii")
                            self.assertEqual(struct.unpack_from(fmt, data),
                                             (59, 59, 23, 31, 11, 69, 3) + ((365, 0) if rtc else (364,)))
                            if fmt == "<5i4xqii":
                                self.assertEqual(data[20:24], b"\xa5" * 4)
                            size = struct.calcsize(fmt)
                            self.assertEqual(data[size:], b"\xa5" * (48 - size))

    def test_driver_trace_binds_kernels_and_runs_selected_dependencies(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        command = [sys.executable, ROOT / "scripts/trace_linux_driver.py", "--library",
                   Path(OPTIONS.library).resolve(), "--options"]

        def execute(cfg, *args, expected_exit=0):
            result = subprocess.run([*command, self.write("trace.json", cfg), *args],
                                    capture_output=True, timeout=120)
            self.assertEqual(result.returncode, expected_exit, result.stderr or result.stdout[-1024:])
            return json.loads(result.stdout)

        for arch in ("I386", "X64", "AArch64"):
            with self.subTest(arch=arch):
                primary = directory / f"{arch}-linked-bus-valid.ko"
                kernel = directory / f"{arch}-linked-bus.elf"
                cfg = self.driver_example("Bind a bus driver to a linked kernel")
                cfg["environment"]["kernel_id"] = "provider"
                linked = execute(cfg, "--kernel", kernel, primary)
                self.assertEqual(linked["kernel_id"], "provider")
                self.assertEqual(len(linked["kernel_sha256"]), 64)
                self.assertEqual(int(linked["checked_versions"], 0), 3)
                self.assertEqual(int(linked["bound_symbols"], 0), 1)
                self.assertTrue(linked["relocatable"])
                self.assertGreater(int(linked["relocations"], 0), 0)
                self.assertGreater(int(linked["import_count"], 0), 0)
                self.assertEqual(linked["symbol"], "init_module")
                self.assertEqual(linked["stages"][-1]["return_value"], "0x0")
                self.assertEqual([s["stage"] for s in linked["stages"]], ["loaded", "returned", "cleaned"])
                self.assertEqual(linked["stages"][-1]["driver_registrations"]["active"], "0x0")

                cfg = self.driver_example("Run selected module dependencies")
                paths = [directory / f"{arch}-lifecycle-{n}.ko" for n in (1, 2, 3)]
                providers = ["--import-provider", f"life_bridge={paths[1]}",
                             "--import-provider", f"life_base={paths[0]}", paths[2]]
                result = execute(cfg, *providers)
                stages = result["stages"]
                self.assertEqual([s["stage"] for s in stages],
                                 ["loaded", "dependencies_ready", "returned", "cleaned", "dependencies_cleaned"])
                self.assertEqual([r["init_order"] for r in stages[1]["dependencies"]], [1, 2])
                self.assertEqual([r["cleanup_order"] for r in stages[-1]["dependencies"]], [2, 1])
                self.assertTrue(stages[3]["cleanup_returned"])
                self.assertEqual(result["stop"]["state"], "completed")

                # The bridge declines to load. Only the initialized base is
                # cleaned, and the main driver has no return value.
                cfg["environment"]["import_data"]["life_events"]["bytes_hex"] = "02"
                failed = execute(cfg, *providers, expected_exit=1)
                self.assertEqual(failed["stop"]["state"], "failed")
                self.assertIn("dependency init_module failed", failed["stop"]["diagnostic"])
                phase = next(s for s in failed["stages"] if s["stage"] == "dependencies_cleaned")
                self.assertNotIn("init_status", phase)
                self.assertEqual(phase["failed_dependency"], "life_bridge")
                self.assertEqual([r["init_status"] for r in phase["dependencies"]], [0, -19])
                self.assertEqual([r["cleanup_returned"] for r in phase["dependencies"]], [True, False])

                cfg["environment"]["import_data"]["life_events"]["bytes_hex"] = "03"
                declined = execute(cfg, *providers)
                self.assertEqual(declined["stop"]["state"], "completed")
                self.assertEqual([s["stage"] for s in declined["stages"]],
                                 ["loaded", "dependencies_ready", "returned", "dependencies_cleaned"])
                phase = declined["stages"][-1]
                self.assertEqual(phase["init_status"], -19)
                self.assertEqual(int(phase["return_value"], 0) & 0xffffffff, 0xffffffed)
                self.assertFalse(phase["cleanup_returned"])
                self.assertEqual([r["cleanup_order"] for r in phase["dependencies"]], [2, 1])

    def test_driver_trace_shows_unwind_and_execution_stops(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        for isa in ("I386", "X64", "AArch64"):
            path = Path(OPTIONS.kernel_fixtures) / f"{isa}-drivers-O2.ko"
            if not path.is_file():
                self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
            packed = self.root / (path.name + ".gz")
            packed.write_bytes(gzip.compress(path.read_bytes()))
            for mode in ("success", "unwind", "no-cleanup", "mismatch", "budget"):
                with self.subTest(isa=isa, mode=mode):
                    options = self.driver_example("Replay driver registration")
                    env = options["environment"]
                    records = env["driver_registrations"]
                    if isa == "I386":
                        records[-1]["driver_offset"] = 16
                    if mode == "unwind":
                        records[3]["errno"] = 19
                    elif mode == "no-cleanup":
                        del env["cleanup"]
                    elif mode == "mismatch":
                        records[0]["driver"] = "sensor"
                    elif mode == "budget":
                        options["run"]["limits"]["instructions"] = 1
                    config, modules = prepare_driver_trace(options, packed)
                    self.assertNotIn("pause_stages", options["run"])
                    with Execution(config, modules=modules, host=self.api) as guest:
                        result = trace_driver(guest)
                    stages = result["stages"]
                    self.assertEqual(stages[0]["stage"], "loaded")
                    self.assertEqual(stages[0]["driver_registrations"]["consumed"], "0x0")
                    stop = result["stop"]
                    if mode in ("mismatch", "budget"):
                        reason = "environment_failure" if mode == "mismatch" else "instruction_limit"
                        self.assertEqual(stop["reason"], reason)
                        self.assertEqual(stages[-1]["stage"], "executing")
                        self.assertNotIn("init_status", stages[-1])
                        continue
                    self.assertEqual(stop["state"], "completed")
                    self.assertEqual(stages[1]["stage"], "returned")
                    self.assertEqual(stages[1]["init_status"], -19 if mode == "unwind" else 0)
                    self.assertEqual(len(stages), 3 if mode == "success" else 2)
                    last = stages[-1]["driver_registrations"]
                    if mode == "success":
                        self.assertEqual(stages[1]["driver_registrations"]["active"], "0x5")
                        self.assertEqual(stages[2]["stage"], "cleaned")
                        self.assertTrue(stages[2]["cleanup_returned"])
                        self.assertEqual(last["active"], "0x0")
                    elif mode == "unwind":
                        self.assertFalse(stages[1]["cleanup_returned"])
                        self.assertEqual([r["status"] for r in last["records"]],
                                         ["released"] * 3 + ["failed", "pending"])
                    else:
                        self.assertNotIn("cleanup_returned", stages[1])
                        self.assertEqual(last["active"], "0x5")

    def test_documented_workqueue_and_block_major(self):
        self.check_driver_example("Track a workqueue and a block device major", "drivers", "0xFC")

    def test_documented_hotplug_and_transport_lifetimes(self):
        for heading, expected in (
                ("Register CPU hotplug states", "0xCD"),
                ("Run CPU hotplug callbacks", "0x2A"),
                ("Track vsock transports and a filesystem", "0x0"),
                ("Distinguish USB device and interface drivers", "0x10"),
                ("Match SAS transport handles", "0x2A"),
                ("Match Fibre Channel and parallel SCSI transports", "0x2A"),
                ("Allocate and register a serial TTY driver", "0x2A"),
                ("Check a USB serial driver array", "0x2A"),
                ("Track a heap-allocated USB parent", "0x2A"),
                ("Destroy an empty IDR", "0x2A"),
                ("Check an empty ID allocator or XArray", "0x2A"),
                ("Flush an idle work item", "0x2A"),
                ("Check whether rescheduling is needed", "0x2A")):
            with self.subTest(heading=heading):
                self.check_driver_example(heading, "drivers", expected, verify=self.check_resources)

    def test_documented_protocols_sysfs_and_character_devices(self):
        for heading, fixture in (
                ("Register protocol handlers and run header setup", "protocol"),
                ("Register a network device notifier", "modrequest"),
                ("Register IPv4 and IPv6 address notifiers", "modrequest"),
                ("Register power management notifiers", "modrequest"),
                ("Register AMBA, PnP and DisplayPort AUX drivers", "drivers"),
                ("Allocate a platform device", "platform"),
                ("Delete an idle timer", "platform"),
                ("Register a platform device from a descriptor", "platform"),
                ("Register static platform devices and drivers", "platform"),
                ("Register a CAN protocol with an empty device inventory", "protocol"),
                ("Register a socket protocol and a packet handler", "protocol"),
                ("Register a socket family and 9P transports", "protocol"),
                ("Register a text search algorithm", "textsearch"),
                ("Remove a proc directory tree", "driver_files"),
                ("Track a sysfs object and its parent", "driver_files"),
                ("Register PCI driver attributes", "driver_files"),
                ("Register and read a binary sysfs attribute", "binattr"),
                ("Allocate character device numbers", "character"),
                ("Create a device in a registered class", "character"),
                ("Declare idle subsystems at teardown", "modrequest"),
                ("Create and destroy a device class", "character")):
            with self.subTest(heading=heading):
                self.check_driver_example(heading, fixture, "0x2A", verify=self.check_resources)

    def test_documented_pci_and_module_inputs(self):
        for heading, fixture in (
                ("Supply memory page counts", "memory"),
                ("Initialize a reader-writer semaphore", "rwsem"),
                ("Search an empty XArray", "drivers"),
                ("Query guest WMI GUIDs", "notifier"),
                ("Match an x86 CPU ID table", "x86_cpu"),
                ("Select the bitmap search ABI", "bitmap"),
                ("Parse a hexadecimal bitmap", "bitmap"),
                ("Select a node allocation ABI", "memory"),
                ("Start with no PCI devices", "notifier"),
                ("Observe a bus notifier", "notifier"),
                ("Register an ACPI bus type", "drivers"),
                ("Walk an empty ACPI namespace", "drivers"),
                ("Search an empty ACPI bus", "drivers"),
                ("Query an empty ACPI table list", "drivers"),
                ("Query the selected ACPI backlight", "drivers"),
                ("Drain an idle CXL bus workqueue", "drivers"),
                ("Flush an idle external workqueue", "drivers"),
                ("Track private slab caches", "drivers"),
                ("Check cache creation arguments", "drivers"),
                ("Supply bytes for random helpers", "drivers")):
            with self.subTest(heading=heading):
                self.check_driver_example(heading, fixture, "0x2A", verify=self.check_resources)

    def check_resources(self, isa, env, report):
        symbol, calls = env["symbol"], report["kernel_calls"]
        if symbol == "guest_flush":
            self.assertEqual(calls["flush_work"], "0x1")
            self.assertEqual(report["deferred_work"]["pending"], "0x0")
            item, = report["deferred_work"]["items"]
            self.assertEqual((item["enqueued"], item["idle_cancels"]), ("0x0", "0x0"))
            self.assertNotIn("queue", item)
            self.assertNotIn("cpu", item)
            return
        if symbol == "guest_quiet_teardown":
            self.assertEqual(report["driver_policy"], env["driver_policy"])
            for name in ("rcu_barrier", "mmu_notifier_synchronize", "vga_switcheroo_unregister_handler"):
                self.assertEqual(calls[name], "0x1")
            return
        if symbol == "guest_bitmap_text":
            self.assertEqual(calls["bitmap_parse"], "0x8")
            return
        if symbol == "guest_heap_nodes":
            self.assertEqual(calls["__kvmalloc_node_noprof"], "0x1")
            self.assertEqual(calls["kvfree_sensitive"], "0x1")
            self.assertEqual(report["helper_bytes"], "0x27")
            for field in ("slab_buckets", "kvmalloc_align_arg"):
                self.assertIs(report["heap"][field], env["heap"][field])
            self.assertEqual(report["heap"]["live"], "0x0")
            self.assertEqual(report["heap"]["frees"], "0x1")
            return
        if symbol == "guest_bitmap_combined":
            self.assertEqual(calls["_find_next_bit"], "0x6")
            self.assertEqual(report["bitmap_abi"], env["bitmap_abi"])
            return
        if symbol == "guest_rwsem_init":
            self.assertEqual(calls["__init_rwsem"], "0x1")
            self.assertEqual(report["rwsem_layout"], env["rwsem_layout"])
            self.assertEqual(report["helper_bytes"], "0x18" if isa == "I386" else "0x28")
            return
        if symbol == "guest_array_search":
            self.assertEqual(calls["xa_find"], "0x2")
            self.assertEqual(calls["xa_find_after"], "0x2")
            self.assertEqual(report["xarray_mark_shift"], env["xarray_mark_shift"])
            return
        if symbol == "guest_wmi_search":
            self.assertEqual(calls["wmi_has_guid"], "0x5")
            self.assertEqual(report["driver_policy"], env["driver_policy"])
            return
        if symbol == "guest_cpu_ids":
            self.assertEqual(calls["x86_match_cpu"], "0x4")
            self.assertEqual(report["x86_cpu"], env["x86_cpu"])
            return
        if symbol == "guest_memory_pages":
            self.assertEqual(calls["si_meminfo"], "0x1")
            self.assertEqual(report["helper_bytes"], "0x1C" if isa == "I386" else "0x34")
            self.assertEqual({k: int(v, 0) for k, v in report["memory_pages"].items()},
                             env["memory_pages"])
            self.assertEqual(int(report["kernel_page_size"], 0), env["kernel_page_size"])
            return
        if symbol == "guest_acpi_tables":
            self.assertEqual(report["driver_policy"], env["driver_policy"])
            self.assertEqual(calls["acpi_get_table"], "0x3")
            self.assertEqual(calls["acpi_get_table_header"], "0x2")
            self.assertEqual(calls["acpi_get_table_by_index"], "0x2")
            self.assertEqual(calls["acpi_put_table"], "0x1")
            self.assertEqual(calls["acpi_resources_are_enforced"], "0x1")
            return
        if symbol == "guest_backlight":
            self.assertEqual(report["driver_policy"], env["driver_policy"])
            self.assertEqual(calls["acpi_video_get_backlight_type"], "0x1")
            self.assertEqual(calls["__acpi_video_get_backlight_type"], "0x1")
            return
        if symbol == "guest_acpi_match":
            self.assertEqual(report["driver_policy"], {"acpi_devices": "none"})
            for name in ("acpi_dev_present", "acpi_dev_get_first_match_dev",
                         "acpi_dev_get_next_match_dev"):
                self.assertEqual(calls[name], "0x1")
            self.assertEqual(report["helper_bytes"], "0x20")
            return
        if symbol == "guest_acpi_walk":
            self.assertEqual(report["driver_policy"], {"acpi_devices": "none"})
            self.assertEqual(calls["acpi_walk_namespace"], "0x1")
            return
        if symbol == "guest_idle_timer":
            timer, = report["driver_policy"]["idle_timers"]
            self.assertEqual(timer["checks"], "0x2")
            self.assertGreater(int(timer["address"], 0), 0)
            self.assertEqual({k: timer[k] for k in ("symbol", "offset", "size")},
                             env["driver_policy"]["idle_timers"][0])
            self.assertEqual(calls["timer_delete_sync"], "0x1")
            self.assertEqual(calls["del_timer_sync"], "0x1")
            return
        if symbol == "guest_idle_queue":
            self.assertEqual(report["driver_policy"], env["driver_policy"])
            drain = "drain_workqueue"
            if "cxl_bus_wq" in env["driver_policy"]:
                drain = "cxl_bus_drain"
                self.assertEqual(report["deferred_work"]["pending"], "0x0")
                self.assertEqual(calls["cancel_work_sync"], "0x1")
            for name in (drain, "__flush_workqueue", "flush_workqueue"):
                self.assertEqual(calls[name], "0x1")
            return
        if symbol == "guest_pci_search":
            self.assertEqual(report["driver_policy"], {"pci_devices": "none"})
            for name in ("pci_get_device", "pci_get_subsys", "pci_get_class", "pci_get_base_class",
                         "pci_get_domain_bus_and_slot", "pci_dev_get", "pci_dev_put"):
                self.assertEqual(calls[name], "0x1")
            return
        if symbol == "guest_random_stream":
            self.assertEqual(report["random_bytes"], {"size": "0x12", "consumed": "0x12"})
            self.assertEqual(calls["get_random_bytes"], "0x2")
            for width in (8, 16, 32, 64):
                self.assertEqual(calls[f"get_random_u{width}"], "0x1")
            return
        if symbol == "guest_idr_cleanup":
            self.assertEqual((report["spinlock_layout"], report["xarray_mark_shift"]),
                             ("qspinlock", 28))
            self.assertEqual(calls["idr_destroy"], "0x1")
            return
        if symbol == "guest_array_cleanup":
            self.assertEqual((report["spinlock_layout"], report["xarray_mark_shift"]),
                             ("qspinlock", 27))
            self.assertEqual(calls["ida_destroy"], "0x1")
            return
        if symbol == "guest_reschedule":
            self.assertEqual(report["driver_policy"], {"need_resched": False})
            self.assertEqual(calls["__cond_resched"], "0x1")
            for target in ("__SCT__might_resched", "__SCT__cond_resched"):
                self.assertEqual(calls.get(target), "0x1" if isa == "X64" else None)
            return
        registration = report["driver_registrations"]
        records = registration["records"]
        self.assertEqual(int(registration["consumed"], 0), len(env["driver_registrations"]))
        self.assertEqual(len(records), len(env["driver_registrations"]))
        for actual, expected in zip(records, env["driver_registrations"]):
            view = {key: actual[key] for key in expected}
            if "owner_offset" in view:
                view["owner_offset"] = int(view["owner_offset"], 0)
            self.assertEqual(view, expected)
        if symbol == "guest_usb_selector":
            self.assertEqual(registration["active"], "0x1")
            self.assertEqual([r["status"] for r in records], ["active", "failed"])
            self.assertNotIn("usb_deregister_device_driver", calls)
            return
        self.assertEqual(registration["active"], "0x0")
        if symbol == "guest_p9_family":
            self.assertEqual([r["release_order"] for r in records], [3, 1, 2])
            self.assertEqual(calls["sock_unregister"], "0x1")
            self.assertEqual(calls["v9fs_unregister_trans"], "0x2")
            self.assertEqual(len({r["create_address"] for r in records}), 3)
            self.assertNotIn("errno", records[1])
            return
        self.assertEqual([r["release_order"] for r in records], list(range(len(records), 0, -1)))
        if symbol == "guest_slab_args":
            cache, = records
            self.assertEqual((cache["args_size"], cache["flags"]), (40, "0x10"))
            self.assertEqual(cache["status"], "released")
            self.assertEqual(calls["__kmem_cache_create_args"], "0x1")
            self.assertEqual(calls["kmem_cache_destroy"], "0x1")
        elif symbol == "guest_slab":
            self.assertEqual(report["heap"]["allocated_bytes"], "0x0")
            for record in records:
                self.assertEqual(record["status"], "released")
                self.assertEqual((record["allocations"], record["frees"], record["live"]),
                                 ("0x1", "0x1", "0x0"))
        elif symbol == "guest_search":
            self.assertEqual(calls["textsearch_register"], "0x1")
            self.assertEqual(calls["textsearch_unregister"], "0x1")
            for name in ("init", "find", "destroy", "get_pattern", "get_pattern_len"):
                self.assertGreater(int(records[0][name + "_address"], 0), 0)
        elif symbol == "guest_netdev_notifier":
            self.assertEqual(report["driver_policy"], {"network_devices": "none"})
            self.assertEqual(calls["register_netdevice_notifier"], "0x1")
            self.assertEqual(calls["unregister_netdevice_notifier"], "0x1")
            self.assertGreater(int(records[0]["callback_address"], 0), 0)
        elif symbol == "guest_platform":
            device, = records
            self.assertEqual(device["status"], "released")
            self.assertGreater(int(device["resource_address"], 0), 0)
            self.assertEqual((device["resource_status"], device["add_status"]), (0, 0))
            for key in ("alloc", "add_resources", "add", "unregister"):
                self.assertEqual(calls["platform_device_" + key], "0x1")
            self.assertNotIn("platform_device_put", calls)
        elif symbol == "guest_platform_full":
            device, = records
            self.assertEqual(device["status"], "released")
            self.assertGreater(int(device["resource_address"], 0), 0)
            self.assertEqual(calls["platform_device_register_full"], "0x1")
            self.assertEqual(calls["platform_device_unregister"], "0x1")
            self.assertNotIn("add_status", device)
            self.assertNotIn("resource_status", device)
        elif symbol == "guest_platform_groups":
            self.assertEqual([r["unregister_order"] for r in records], [[1], [2, 1], [2, 1]])
            self.assertEqual(len({a for r in records for a in r["addresses"]}), 5)
            self.assertEqual(calls["platform_device_unregister"], "0x3")
            self.assertEqual(calls["platform_unregister_drivers"], "0x1")
        elif symbol == "guest_proc_directories":
            self.assertEqual(calls["proc_mkdir"], "0x4")
            self.assertEqual(calls["remove_proc_subtree"], "0x1")
            self.assertEqual([r["proc_mkdir"] for r in sorted(records, key=lambda r: r["release_order"])],
                             ["a", "z", "stats", "driver"])
        elif symbol == "guest_sysfs_objects":
            self.assertEqual(calls["kobject_create_and_add"], "0x2")
            self.assertEqual(calls["kobject_put"], "0x2")
            for row in records:
                self.assertTrue(row["detached"])
                self.assertEqual(row["references"], "0x0")
        elif symbol == "guest_driver_files":
            pci, status, level = records
            for attr in (status, level):
                self.assertEqual(int(attr["parent"], 0),
                                 int(pci["address"], 0) + attr["device_driver_offset"])
                self.assertGreater(int(attr["show_address"], 0), 0)
            self.assertNotIn("store_address", status)
            self.assertGreater(int(level["store_address"], 0), 0)
            self.assertEqual(calls["driver_create_file"], "0x2")
            self.assertEqual(calls["driver_remove_file"], "0x2")
        elif symbol == "guest_power_notifiers":
            self.assertEqual([r["release_order"] for r in records], [3, 2, 1])
            self.assertEqual(records[0]["callback_address"], records[1]["callback_address"])
            for call in ("register_pm_notifier", "cpu_pm_register_notifier", "__amba_driver_register",
                         "amba_driver_unregister", "cpu_pm_unregister_notifier", "unregister_pm_notifier"):
                self.assertEqual(calls[call], "0x1")
        elif symbol == "guest_extra_buses":
            self.assertEqual([r["release_order"] for r in records], [3, 2, 1])
            self.assertEqual(calls["amba_driver_register"], "0x1")
            self.assertEqual(calls["pnp_register_driver"], "0x1")
            self.assertEqual(calls["__dp_aux_dp_driver_register"], "0x1")
        elif symbol == "guest_address_notifiers":
            self.assertEqual(len(records), 3)
            self.assertEqual(len({r["address"] for r in records}), 3)
            self.assertEqual(len({r["callback_address"] for r in records}), 1)
            for key in ("netdevice_notifier", "inetaddr_notifier", "inet6addr_notifier"):
                self.assertEqual(calls["register_" + key], "0x1")
                self.assertEqual(calls["unregister_" + key], "0x1")
        elif symbol == "guest_can":
            self.assertEqual(report["driver_policy"], {"network_devices": "none"})
            self.assertNotIn("bus_symbol", records[0])
            self.assertNotEqual(records[1]["ops_address"], records[1]["prot_address"])
            self.assertEqual(calls["can_proto_unregister"], "0x1")
            self.assertEqual(calls["unregister_netdevice_notifier"], "0x1")
        elif symbol == "guest_packet":
            self.assertNotIn("errno", records[1])
            self.assertGreater(int(records[1]["receive_address"], 0), 0)
            self.assertEqual(calls["dev_remove_pack"], "0x1")
            self.assertEqual(calls["proto_unregister"], "0x1")
        elif symbol == "guest_sysfs_binary":
            self.assertEqual((records[0]["parent"], records[0]["size"], records[0]["mode"]),
                             ("0x12345000", "0x6", 0o444))
            self.assertEqual(calls["sysfs_bin_attr_simple_read"], "0x2")
            self.assertEqual(calls["sysfs_remove_bin_file"], "0x1")
        elif symbol == "guest_header":
            self.assertTrue(records[0]["setup_returned"])
            self.assertEqual(calls["lowpan_nhc_del"], "0x1")
        elif symbol == "guest_characters":
            self.assertEqual(calls["__unregister_chrdev"], "0x2")
            self.assertEqual(calls["unregister_chrdev_region"], "0x2")
        elif symbol == "guest_class_devices":
            self.assertEqual(records[0]["address"], records[1]["class_address"])
            for name in ("class_register", "device_create", "device_destroy", "class_unregister"):
                self.assertEqual(calls[name], "0x1")
        elif symbol == "guest_device_class":
            # The fixture also calls class_destroy(NULL), which frees nothing.
            self.assertEqual(calls["class_destroy"], "0x2")
            self.assertEqual(report["heap"]["frees"], "0x1")
            self.assertEqual(report["heap"]["live"], "0x0")
        elif symbol == "guest_observer":
            bus = report["declared_imports"]["pci_bus_type"]
            self.assertEqual(records[0]["bus_address"], bus["address"])
            self.assertNotEqual(records[0]["callback_address"], records[0]["address"])
            self.assertEqual(calls["bus_unregister_notifier"], "0x1")
        elif symbol == "guest_acpi_glue":
            self.assertEqual(calls["unregister_acpi_bus_type"], "0x1")
        elif symbol == "guest_serial":
            self.assertEqual(records[0]["address"], records[2]["address"])
            self.assertEqual(calls["tty_driver_kref_put"], "0x1")
            self.assertEqual(report["heap"]["live"], "0x0")
        elif symbol == "guest_serial_array":
            self.assertEqual(calls["__usb_serial_register_drivers"], "0x1")
            self.assertEqual(calls["usb_serial_deregister_drivers"], "0x1")
            self.assertEqual(len(set(records[0]["driver_addresses"])), 2)
        elif symbol == "guest_serial_core":
            self.assertTrue(records[1]["attached"])
            self.assertTrue(records[2]["removed"])
            self.assertEqual(records[0]["address"], records[2]["bus_address"])
            self.assertEqual(records[1]["address"], records[2]["usb_driver"])
            self.assertEqual(report["heap"]["live"], "0x0")
        elif symbol == "guest_cpu_callbacks":
            self.assertEqual(calls["__cpuhp_setup_state"], "0x1")
            self.assertEqual(calls["__cpuhp_remove_state"], "0x1")
            self.assertEqual(calls["__register_virtio_driver"], "0x1")
            self.assertEqual(calls["unregister_virtio_driver"], "0x1")
            self.assertEqual(records[0]["startup_status"], 0)
            self.assertEqual(records[0]["teardown_status"], 0)
            self.assertEqual([r["release_order"] for r in records], [2, 1])
        elif symbol == "guest_cpu_states":
            self.assertEqual(calls["__cpuhp_remove_state"], "0x2")
            self.assertNotEqual(records[0]["startup_address"], records[0]["teardown_address"])
            self.assertEqual(records[0]["teardown_address"], records[1]["teardown_address"])
        elif symbol == "guest_transports":
            self.assertEqual(calls["vsock_core_unregister"], "0x2")
            self.assertEqual(calls["unregister_filesystem"], "0x1")
        elif symbol == "guest_fc_spi":
            for family, row, release in zip(("fc", "spi"), records, (2, 1), strict=True):
                self.assertEqual(calls[family + "_attach_transport"], "0x1")
                self.assertEqual(calls[family + "_release_transport"], "0x1")
                self.assertEqual(row["release_order"], release)
        else:
            self.assertEqual(symbol, "guest_sas")
            self.assertEqual(calls["sas_release_transport"], "0x2")

    def test_documented_misc_and_led_unwind(self):
        self.check_driver_example("Unwind a misc device and LED triggers", "drivers", "0xC")

    def test_documented_deferred_work_lifetime(self):
        self.check_driver_example("Queue and cancel deferred work", "drivers", "0x2A")

    def test_documented_delayed_work_matches_public_sdk(self):
        def verify(isa, env, report):
            work, = report["deferred_work"]["items"]
            timer, = report["module_timers"]["items"]
            self.assertEqual((work["work"], timer["delayed_work"]), ("first", "first"))
            self.assertEqual(work["timer"], timer["address"])
            self.assertEqual((work["pending"], timer["state"]), (False, "idle"))
            self.assertEqual(int(timer["address"], 0) - int(work["address"], 0),
                             16 if isa == "I386" else 32)
            self.assertEqual([work[key] for key in ("enqueued", "cancelled", "idle_cancels",
                                                    "modifications", "duplicate_queues")],
                             ["0x2", "0x2", "0x2", "0x2", "0x1"])

        self.check_driver_example("Queue and cancel delayed work", "delayed_work", "0x2A", verify=verify)

    def test_documented_driver_policy_matches_public_sdk(self):
        self.check_driver_example("Set driver startup options", "drivers", "0x6")

    def test_documented_dmi_inventory_matches_public_sdk(self):
        self.check_driver_example("Match guest DMI identifiers", "dmi", None)

    def test_documented_dmi_callbacks_match_public_sdk(self):
        def verify(isa, env, report):
            self.assertEqual(report["dmi"]["callbacks_returned"], "0x2")
            calls = report["kernel_calls"]
            self.assertEqual(calls["dmi_check_system"], "0x1")
            self.assertEqual(calls["dmi_match"], "0x2")
            self.assertEqual(calls["dmi_first_match"], "0x2")

        self.check_driver_example("Run DMI callbacks in the guest", "dmi", "0x3", verify=verify)

    def test_documented_imports_share_callback_addresses(self):
        self.check_driver_example("Declare imported addresses", "imports", "0x2A")

    def test_documented_data_pages_supply_external_words(self):
        self.check_driver_example("Supply read-only module data", "data", "0x2A")
        self.check_driver_example("Write to a private imported object", "data", "0x0")

    def test_documented_seq_file_handles_full_buffers(self):
        self.check_driver_example("Write a seq_file record", "seq", "0x0")

    def test_match_device_tree_to_declared_aliases_across_architectures(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        dtb = self.root / "board.dtb"
        dtb.write_bytes(device_tree())
        cmd = [sys.executable, ROOT / "scripts/match_linux_drivers.py",
               "--neverd", self.cli, dtb, "--node", "/", "--node", "/sensor@a"]
        for isa in ("X64", "AArch64"):
            module = directory / f"{isa}-of-O2.ko"
            if not module.is_file():
                self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
            packed = self.root / f"{isa}-of.ko.gz"
            packed.write_bytes(gzip.compress(module.read_bytes()))
            result = json.loads(subprocess.check_output(
                [*cmd, "--module", module, "--module", packed], timeout=90))
            root, sensor = result["nodes"]
            self.assertEqual(sensor["candidates"], [])
            candidates = root["candidates"]
            self.assertEqual({row["image"] for row in candidates},
                             {str(module.resolve()), str(packed.resolve())})
            for row in candidates:
                self.assertEqual(row["name"], "guest_of")
                self.assertEqual(row["aliases"], ["of:N*T*Cboard,v1", "of:N*T*Cboard,v2C*"])
                self.assertEqual(row["firmware"], ["fixture/sensor.bin"])
            drivers = self.root / isa
            drivers.mkdir()
            target = drivers / "guest-of.ko.gz"
            target.write_bytes(packed.read_bytes())
            index = drivers / "modules.alias"
            index.write_text("alias of:N*T*Cboard,v1 guest_of\n", encoding="ascii")
            select = [sys.executable, ROOT / "scripts/prepare_linux_modules.py",
                      "--neverd", self.cli, "--dtb", dtb, "--node", "/",
                      "--modules-alias", index, "--module-dir", drivers]
            output = json.loads(subprocess.check_output(select, timeout=90))
            self.assertEqual(output["modules"], [
                {"id": "linux.target", "image": str(target.resolve()), "load": "lazy"}])

    def test_documented_device_tree_converts_the_sensor_cell(self):
        self.check_driver_example("Read device tree cells", "of", "0x2A")

    def test_documented_device_allocations_and_logs(self):
        def verify(isa, env, report):
            heap = report["heap"]
            self.assertEqual((heap["allocations"], heap["frees"], heap["live"]), ("0x5", "0x5", "0x0"))
            self.assertEqual((heap["managed_allocations"], heap["managed_live"]), ("0x4", "0x0"))
            self.assertEqual([(row["level"], row["device"]) for row in report["printk"]],
                             [(6, "0x1230"), (3, "0x1230"), (4, "0x1230"), (0, "0x0")])
            self.assertEqual(report["printk"][1]["text"], "sensor-255/09 -5 1 2 3 4 5 6")

        self.check_driver_example("Device resources and diagnostics", "device", "0x0", verify=verify)

    def test_fixed_kernel_clocks_follow_the_guest_abi(self):
        def verify(isa, env, report):
            self.assertEqual(report["jiffies"], env["jiffies"])
            self.assertEqual(report["kernel_calls"]["get_jiffies_64"], "0x1")
            self.assertEqual(report["kernel_calls"]["ns_to_timespec64"], "0x3")
            self.assertEqual(int(report["helper_bytes"], 0), 72 if isa == "I386" else 48)

        self.check_driver_example("Fixed clocks and jiffies", "time", "0x0", verify=verify)

    def test_documented_delays_advance_observed_clocks_and_wrap_jiffies(self):
        self.check_driver_example("Replay driver delays", "delay", "0x2A")

    def test_documented_packet_buffer_matches_public_sdk(self):
        self.check_driver_example("Adjust a packet buffer", "skb", "0x2A")

    def test_documented_mutex_uses_the_observed_owner(self):
        self.check_driver_example("Use a module mutex", "mutex", "0x2A")

    def test_documented_mutex_initializer_matches_public_sdk(self):
        self.check_driver_example("Initialize a module mutex", "mutex", "0x2A")

    def test_documented_packet_queues_match_public_sdk(self):
        self.check_driver_example("Queue packet buffers", "skb_queue", "0x2A")

    def test_documented_wait_queues_match_public_sdk(self):
        self.check_driver_example("Manage a wait queue", "wait", "0x2A")

    def test_documented_completions_match_public_sdk(self):
        self.check_driver_example("Signal and consume a completion", "completion", "0x2A")

    def test_documented_nested_spinlocks_match_public_sdk(self):
        self.check_driver_example("Use a module spinlock", "spinlock", "0x2A")

    def test_documented_interrupt_masks_match_public_sdk(self):
        self.check_driver_example("Save and restore interrupt masks", "irq", "0x2A")

    def test_documented_module_requests_match_public_sdk(self):
        self.check_driver_example("Replay module requests", "modrequest", "0x2A")

    def test_documented_uart_matches_public_sdk(self):
        def verify(isa, env, report):
            row, = report["driver_registrations"]["records"]
            self.assertEqual((row["uart_driver"], row["status"]), ("sample", "released"))
            self.assertEqual((row["dev_name"], row["nr"]), ("ttyTest", 32))
            self.assertEqual(report["kernel_calls"]["uart_register_driver"], "0x1")
            self.assertEqual(report["kernel_calls"]["uart_unregister_driver"], "0x1")

        self.check_driver_example("Register a UART driver", "uart", "0x2A", verify=verify)

    def test_documented_usb_requests_match_public_sdk(self):
        def configure(isa, env):
            if isa == "I386":
                env["usb_urb_size"] = env["arguments"][1] = 132

        def verify(isa, env, report):
            size = 132 if isa == "I386" else 184
            self.assertEqual(report["usb_urbs"], dict(size=size, allocations="0x1", frees="0x1",
                                                       live="0x0", failed="0x0", references="0x0"))
            self.assertEqual(report["heap"]["live"], "0x0")
            self.assertEqual(report["kernel_calls"]["usb_get_urb"], "0x2")
            self.assertEqual(report["kernel_calls"]["usb_free_urb"], "0x3")

        self.check_driver_example("Allocate an idle USB request", "urb", "0x2A",
                                  verify=verify, configure=configure)

    def test_documented_net_device_matches_public_sdk(self):
        def verify(isa, env, report):
            row, = report["driver_registrations"]["records"]
            self.assertEqual((row["name"], row["ifindex"]), ("nd3", 7))
            self.assertEqual(row["address_hex"], "123456789ABC")
            self.assertEqual((row["status"], row["phase"]), ("released", "freed"))
            self.assertFalse(row["rtnl_locked"])
            self.assertEqual(report["kernel_calls"]["dev_addr_mod"], "0x1")
            self.assertEqual(report["kernel_calls"]["unregister_netdev"], "0x1")
            self.assertNotIn("eth_mac_addr", report["kernel_calls"])
            self.assertEqual(report["heap"]["frees"], "0x2")
            self.assertEqual(report["heap"]["live"], "0x0")

        self.check_driver_example("Set up an idle network interface", "netdevice", "0x2A", verify=verify)

    def test_documented_pernet_matches_public_sdk(self):
        def verify(isa, env, report):
            row, = report["driver_registrations"]["records"]
            self.assertEqual(row["status"], "released")
            self.assertEqual(row["id"], 3)
            self.assertEqual(row["init_net"], report["declared_imports"]["init_net"]["address"])
            self.assertEqual(report["kernel_calls"]["ida_free"], "0x1")
            self.assertEqual(report["heap"]["frees"], "0x2")
            self.assertEqual(report["heap"]["live"], "0x0")

        self.check_driver_example("Run network namespace callbacks", "pernet", "0x2A", verify=verify)

    def test_documented_proc_net_directory_matches_public_sdk(self):
        for mode in range(4):
            def configure(isa, env):
                env["arguments"] = [mode]
                if mode == 1:
                    env["driver_registrations"][1]["directory"] = 0

            def verify(isa, env, report):
                registry = report["driver_registrations"]
                ns, directory = registry["records"]
                self.assertEqual(registry["active"], "0x0")
                self.assertEqual(ns["proc_net"], directory["parent"])
                self.assertEqual((ns["net_size"], ns["proc_net_offset"]), (4480, 248))
                self.assertEqual(ns["status"], "failed" if mode >= 2 else "released")
                self.assertEqual(ns["errno"], 12 if mode >= 2 else 0)
                self.assertEqual(directory["status"], ("released", "failed", "pending", "released")[mode])
                calls = report["kernel_calls"]
                self.assertEqual(calls.get("_proc_mkdir"), None if mode == 2 else "0x1")
                self.assertEqual(calls.get("remove_proc_entry"), "0x1" if mode in (0, 3) else None)
                self.assertEqual(report["heap"]["frees"], "0x2")
                self.assertEqual(report["heap"]["live"], "0x0")

            with self.subTest(mode=mode):
                self.check_driver_example("Create a network namespace proc directory", "procnet",
                                          "0x2A", verify=verify, configure=configure)

    def test_documented_bottom_halves_match_public_sdk(self):
        def verify(isa, env, report):
            policy = report["driver_policy"]["softirqs"]
            self.assertEqual((policy["enables"], policy["disables"]), ("0x2", "0x1"))
            base = "current_task_base" if isa == "AArch64" else "per_cpu_base"
            self.assertEqual(int(policy["counter"], 0), int(report[base], 0) + 8)

        for heading in ("Track bottom halves on arm64", "Track bottom halves on i386 and x86-64"):
            self.check_driver_example(heading, "softirq", "0x2A", verify=verify)

    def test_documented_netlink_notifier_matches_public_sdk(self):
        def verify(isa, env, report):
            row, = report["driver_registrations"]["records"]
            self.assertEqual(row["status"], "released")
            self.assertEqual(row["callback"], "changed")
            for call in ("netlink_register_notifier", "netlink_unregister_notifier"):
                self.assertEqual(report["kernel_calls"][call], "0x1")

        self.check_driver_example("Register a Netlink notifier", "notifier", "0x2A", verify=verify)

    def test_documented_inline_ids_match_public_sdk(self):
        def check(isa, env, report):
            calls = report["kernel_calls"]
            self.assertEqual(calls["ida_alloc_range"], "0x9")
            self.assertEqual(calls["ida_free"], "0x4")
            self.assertEqual(calls["ida_destroy"], "0x1")
            self.assertEqual(report["xarray_mark_shift"], 27)

        self.check_driver_example("Allocate and reuse small IDs", "ida", "0x2A", verify=check)

    def test_documented_empty_rhashtable_matches_public_sdk(self):
        def check(isa, env, report):
            calls = report["kernel_calls"]
            self.assertEqual(calls["rhashtable_init"], "0x1")
            self.assertEqual(calls["rhashtable_destroy"], "0x1")
            record, = report["driver_registrations"]["records"]
            self.assertEqual(record["status"], "released")
            self.assertEqual(record["buckets"], 16)
            self.assertEqual(record["key_len"], 2)
            self.assertEqual(record["hash_rnd"], "0x44332211")
            self.assertEqual(report["heap"]["frees"], "0x1")
            self.assertEqual(report["heap"]["live"], "0x0")

        self.check_driver_example("Initialize an empty resizable hash table", "rhashtable", "0x2A",
                                  verify=check)

    def test_documented_trace_instance_matches_public_sdk(self):
        def check(isa, env, report):
            calls = report["kernel_calls"]
            self.assertEqual(calls["trace_array_get_by_name"], "0x1")
            self.assertEqual(calls["trace_array_set_clr_event"], "0x2")
            self.assertEqual(calls["trace_array_put"], "0x1")
            record, = report["driver_registrations"]["records"]
            self.assertEqual(record["status"], "released")
            self.assertEqual(record["events"], [dict(item, consumed=True) for item in
                                                env["driver_registrations"][0]["events"]])

        self.check_driver_example("Track a guest trace array reference", "trace", "0x2A", verify=check)

    def test_documented_irq_domain_matches_public_sdk(self):
        def verify(isa, env, report):
            reg = report["driver_registrations"]
            self.assertEqual(reg["active"], "0x0")
            node, domain = reg["records"]
            self.assertEqual(domain["node"], node["node"])
            self.assertEqual([node["release_order"], domain["release_order"]], [2, 1])
            self.assertEqual(domain["host_data"], "0x60000000")
            self.assertEqual(report["heap"]["live"], "0x0")

        self.check_driver_example("Create a guest IRQ hierarchy", "irq_domain", "0x2A", verify=verify)

    def test_documented_network_files_and_timer_match_public_sdk(self):
        for mode in (13, 14, 15):
            def configure(isa, env):
                env["arguments"] = [mode]
                if mode == 14:
                    env["module_timers"]["size"] = 56
                    env["driver_registrations"][2]["file"] = 0

            def verify(isa, env, report):
                registry = report["driver_registrations"]
                ns, directory, stats, reset = registry["records"]
                self.assertEqual(registry["active"], "0x0")
                self.assertEqual(ns["status"], "failed" if mode == 15 else "released")
                self.assertEqual(directory["release_order"], 2 if mode == 14 else 3)
                self.assertEqual(stats["status"], "failed" if mode == 14 else "released")
                self.assertEqual(reset["release_order"], 1)
                self.assertEqual((reset["mode"], reset["data"], reset["show"]), (292, "0x3", "show_reset"))
                self.assertEqual(report["kernel_calls"]["proc_create_net_single"], "0x2")
                self.assertEqual(report["kernel_calls"]["remove_proc_entry"], "0x2" if mode == 14 else "0x3")
                timer, = report["module_timers"]["items"]
                self.assertEqual(int(timer["pernet_offset"], 0), 4328)
                self.assertFalse(timer["attached"])
                self.assertEqual((timer["address"], timer["state"], int(timer["expires"], 0)), ("0x0", "idle", 1250))
                self.assertEqual(report["heap"]["live"], "0x0")

            with self.subTest(mode=mode):
                self.check_driver_example("Track network proc files and a namespace timer", "procnet",
                                          "0x2A", verify=verify, configure=configure)

    def test_documented_round_jiffies_matches_public_sdk(self):
        def verify(isa, env, report):
            self.assertEqual(report["kernel_calls"]["round_jiffies_relative"], "0x1")
            self.assertEqual(int(report["jiffies"], 0), env["jiffies"])

        self.check_driver_example("Round guest jiffies", "timers", "0xF7", verify=verify)

    def test_documented_whole_pages_match_public_sdk(self):
        def verify(isa, env, report):
            heap = report["heap"]
            self.assertEqual(int(heap["peak_bytes"], 0), 4 * env["kernel_page_size"])
            self.assertEqual((heap["allocations"], heap["frees"], heap["live"]), ("0x1", "0x1", "0x0"))
            self.assertEqual(report["kernel_calls"]["kmalloc_order"], "0x1")

        self.check_driver_example("Allocate whole pages in the guest heap", "memory", "0x2A", verify=verify)

    def test_documented_timers_match_public_sdk(self):
        def verify(isa, env, report):
            timers = report["module_timers"]
            self.assertEqual(timers["size"], 20 if isa == "I386" else 40)
            self.assertEqual(timers["pending"], "0x0")
            self.assertEqual([r["state"] for r in timers["items"]], ["idle"] * 3 + ["shutdown"])
            self.assertEqual([int(r["expires"], 0) for r in timers["items"]], [234, 234, 234, 734])
            self.assertEqual(report["kernel_calls"]["timer_reduce"], "0x3")
            self.assertTrue(report["cleanup_returned"])

        self.check_driver_example("Queue and remove module timers", "timers", "0x0", verify=verify)

    def test_documented_kernel_warnings_match_public_sdk(self):
        def configure(isa, env):
            if isa == "I386":
                env["kernel_warnings"]["layout"] = "absolute"

        def verify(isa, env, report):
            self.assertEqual(report["driver_policy"]["taint"]["mask"], "0x200")
            self.assertEqual(report["printk"], [dict(level=4, text="Example device unavailable",
                                                     newline=True, continuation=False)])
            site, = report["kernel_warnings"]["sites"]
            self.assertEqual(site["reported"], "0x1")
            self.assertEqual(site["suppressed"], "0x1" if env["kernel_warnings"]["layout"] == "relative-format" else "0x0")

        heading = "Record a guest kernel warning"
        self.check_driver_example(heading, "warnings", "0x200", configure=configure, verify=verify)

        def static_call(isa, env):
            env["kernel_warnings"]["layout"] = "relative-format"

        self.check_driver_example(heading, "warnings-once", "0x200", configure=static_call, verify=verify)

    def test_documented_taint_matches_public_sdk(self):
        def verify(isa, env, report):
            self.assertEqual(report["driver_policy"]["taint"],
                             dict(initial="0x1000", mask="0x1004", panic_on_taint="0x0", panicked=False))
            self.assertEqual(report["kernel_calls"]["add_taint"], "0x2")

        self.check_driver_example("Track guest kernel taint", "drivers", "0x2A", verify=verify)

    def test_dependency_driver_sources_match_public_sdk(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        roles = ("life_base", "life_bridge", "demo")
        for isa in ("I386", "X64", "AArch64"):
            with self.subTest(arch=isa):
                cfg = self.driver_example("Bind driver objects in a managed dependency")
                env = cfg["environment"]
                width = 4 if isa == "I386" else 8
                if width == 4:
                    env["driver_registrations"][2]["driver_offset"] = width
                paths = [directory / f"{isa}-lifecycle-{i}.ko" for i in (1, 2, 3)]
                if not all(path.is_file() for path in paths):
                    self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
                providers = [f"{name}={path}" for name, path in zip(roles[:2], paths)]
                staged, catalogue = prepare_driver_trace(cfg, paths[2], providers=providers[::-1])
                modules = self.write("drivers.json", catalogue)
                cli = self.live(cfg, modules)
                result = cli.request("start", "run")["result"]
                self.assertEqual(result["state"], "completed", result)
                report = cli.request("last", "inspect")["result"]["environment_report"]
                cli.request("end", "quit")
                cli.finish()
                with Execution(staged, modules=catalogue, host=self.api) as guest:
                    observed = trace_driver(guest)
                    self.assertEqual(observed["stop"]["state"], "completed", observed["stop"])
                    addr = int(report["declared_imports"]["life_events"]["address"], 0)
                    self.assertEqual(guest.command("read", address=hex(addr + 4), size=4)["bytes_hex"],
                                     struct.pack("<I", 123654).hex())
                stages = observed["stages"]
                self.assertEqual([r["stage"] for r in stages], staged["run"]["pause_stages"])
                self.assertEqual(stages[0]["driver_registrations"]["active"], "0x0")
                self.assertEqual(stages[1]["driver_registrations"]["active"], "0x3")
                self.assertTrue(stages[1]["deferred_work"]["items"][0]["cxl_cper"]["registered"])
                for key in ("driver_policy", "driver_registrations", "deferred_work", "dependencies",
                            "kernel_calls", "helper_bytes", "init_status", "cleanup_returned"):
                    self.assertEqual(stages[-1][key], report[key], key)
                drivers = report["driver_registrations"]
                self.assertEqual(drivers["active"], "0x0")
                base, bus, child = drivers["records"]
                self.assertEqual([r["release_order"] for r in (base, bus, child)], [3, 2, 1])
                self.assertEqual(len({drivers["owner"], base["owner"], bus["owner"]}), 3)
                self.assertEqual(child["owner"], bus["owner"])
                self.assertEqual(child["bus_address"], bus["address"])
                self.assertEqual(int(child["driver_address"], 0), int(child["address"], 0) + width)
                item, = report["deferred_work"]["items"]
                self.assertEqual(item["dependency_id"], "life_bridge")
                self.assertEqual(item["idle_cancels"], "0x1")
                self.assertEqual(item["cxl_cper"], {"registered": False, "registrations": "0x1",
                                                    "unregistrations": "0x1"})

    def test_accessories_are_bound_to_the_declared_dependency(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        for isa in ("I386", "X64", "AArch64"):
            paths = [directory / f"{isa}-lifecycle-{i}.ko" for i in (1, 2, 3)]
            if not all(path.is_file() for path in paths):
                self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
            providers = [f"life_base={paths[0]}", f"life_bridge={paths[1]}"]
            for fail in (0, 1, 2):
                with self.subTest(isa=isa, fail=fail):
                    cfg = self.driver_example("Bind driver objects in a managed dependency")
                    env = cfg["environment"]
                    env["import_data"]["life_events"]["bytes_hex"] = "09"
                    records = env["driver_registrations"]
                    if isa == "I386":
                        records[2]["driver_offset"] = 4
                    records[1:1] = [dict(dependency_id="life_base", misc="life_misc", errno=0),
                                    dict(dependency_id="life_base", led_trigger="life_led", errno=0)]
                    if fail:
                        records[fail]["errno"] = 12
                    staged, modules = prepare_driver_trace(cfg, paths[2], providers=providers)
                    with Execution(staged, modules=modules, host=self.api) as guest:
                        observed = trace_driver(guest)
                        stop = observed["stop"]
                        if fail:
                            self.assertEqual(stop["state"], "failed")
                            self.assertIn("dependency init_module failed: life_base (-12)", stop["diagnostic"])
                        else:
                            self.assertEqual(stop["state"], "completed", stop)
                        drivers = observed["stages"][-1]["driver_registrations"]
                        self.assertEqual(drivers["active"], "0x0")
                        rows = drivers["records"]
                        n = fail or 5
                        self.assertEqual([r.get("release_order") for r in rows],
                                         list(range(n, 0, -1)) + [None] * (5 - n))
                        if fail:
                            self.assertEqual(rows[fail]["status"], "failed")
                        for row, kind in zip(rows[1:3], ("misc", "led_trigger")):
                            self.assertEqual(row["owner"], rows[0]["owner"])
                            for module in ("demo", "life_bridge", "life_base"):
                                sym = guest.command("lookup", instance_id=module, symbol=row[kind])
                                self.assertTrue(sym["found"])
                                self.assertEqual(sym["address"] == row["address"], module == "life_base")

    def netns_pair(self, isa, opt="O2"):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        user = directory / f"{isa}-netns_user-{opt}.ko"
        provider = directory / f"{isa}-netns-{opt}.ko"
        if not user.is_file() or not provider.is_file():
            self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
        options = self.driver_example("Run an exit-only namespace callback in a dependency")
        staged, modules = prepare_driver_trace(options, user, providers=[f"mac={provider}"])
        return options, staged, modules

    def test_exit_only_dependency_matches_public_sdk(self):
        for isa in ("X64", "AArch64"):
            for opt in ("O0", "O2"):
                with self.subTest(isa=isa, opt=opt):
                    options, staged, modules = self.netns_pair(isa, opt)
                    cli = self.live(options, self.write("modules.json", modules))
                    result = cli.request("start", "run")["result"]
                    self.assertEqual(result["state"], "completed", result)
                    report = cli.request("last", "inspect")["result"]["environment_report"]
                    cli.request("end", "quit")
                    cli.finish()
                    drivers = report["driver_registrations"]
                    rows = drivers["records"]
                    self.assertEqual([row["dependency_id"] for row in rows], ["mac"] * 4)
                    self.assertEqual([row["release_order"] for row in rows], [4, 3, 2, 1])
                    self.assertEqual(rows[0]["rtnl_pairs"], "0x1")
                    self.assertIs(rows[0]["rtnl_locked"], False)
                    with Execution(staged, modules=modules, host=self.api) as guest:
                        observed = trace_driver(guest)
                        self.assertEqual(observed["stop"]["state"], "completed", observed["stop"])
                        addr = report["declared_imports"]["init_net"]["address"]
                        self.assertEqual(guest.command("read", address=addr, size=8)["bytes_hex"],
                                         struct.pack("<Q", 42).hex())

                        def lookup(instance, symbol):
                            hit = guest.command("lookup", instance_id=instance, symbol=symbol)
                            self.assertTrue(hit["found"], (instance, symbol))
                            return hit["address"]

                        self.assertEqual(drivers["owner"], lookup("core", "__this_module"))
                        self.assertEqual({row["owner"] for row in rows}, {lookup("mac", "__this_module")})
                        self.assertNotEqual(drivers["owner"], rows[0]["owner"])
                        for row, field in ((rows[0], "exit"), (rows[2], "callback")):
                            addr = row[field + "_address"]
                            self.assertEqual(addr, lookup("mac", row[field]))
                            self.assertNotEqual(addr, lookup("core", row[field]))
                    stages = observed["stages"]
                    self.assertEqual([r["stage"] for r in stages], staged["run"]["pause_stages"])
                    self.assertEqual([int(r["driver_registrations"]["active"], 0) for r in stages],
                                     [0, 4, 4, 4, 0])
                    for key in ("heap", "kernel_calls", "dependencies", "driver_registrations"):
                        self.assertEqual(stages[-1][key], report[key], key)

    def test_exit_only_dependency_rejects_mismatches_and_unwinds(self):
        for isa in ("X64", "AArch64"):
            for index in (1, 2, 3):
                with self.subTest(isa=isa, failure=index):
                    _, staged, modules = self.netns_pair(isa)
                    records = staged["environment"]["driver_registrations"]
                    records[index]["errno"] = 17
                    records[index].pop("id", None)
                    with Execution(staged, modules=modules, host=self.api) as guest:
                        result = trace_driver(guest)
                    self.assertEqual(result["stop"]["state"], "failed")
                    self.assertIn("dependency init_module failed: mac (-17)", result["stop"]["diagnostic"])
                    last = result["stages"][-1]
                    self.assertNotIn("init_status", last)
                    self.assertEqual(last["heap"]["live"], "0x0")
                    self.assertEqual(last["driver_registrations"]["active"], "0x0")
                    rows = last["driver_registrations"]["records"]
                    self.assertEqual([r["status"] for r in rows],
                                     ["released"] * index + ["failed"] + ["pending"] * (3 - index))
                    self.assertEqual(rows[0]["rtnl_pairs"], "0x1")
            for mode, reason in (("source", "missing driver data object: listener"),
                                 ("unknown", "dependency_lifecycle"), ("slot", "exit-only"),
                                 ("owner", "module mismatch")):
                with self.subTest(isa=isa, mode=mode):
                    _, staged, modules = self.netns_pair(isa)
                    records = staged["environment"]["driver_registrations"]
                    if mode == "owner":
                        records[3]["module_offset"] = 88
                        with Execution(staged, modules=modules, host=self.api) as guest:
                            stop = trace_driver(guest)["stop"]
                        self.assertEqual(stop["state"], "failed")
                        self.assertIn(reason, stop["diagnostic"])
                        continue
                    if mode == "source":
                        del records[2]["dependency_id"]
                    elif mode == "unknown":
                        records[3]["dependency_id"] = "other"
                    else:
                        records[0]["id"] = 7
                    with self.assertRaisesRegex(NeverDError, reason):
                        with Execution(staged, modules=modules, host=self.api) as guest:
                            guest.command("run")

    def test_documented_dependency_lifecycle_matches_public_sdk(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        for isa in ("I386", "X64", "AArch64"):
            with self.subTest(isa=isa):
                cfg = self.driver_example("Run selected module dependencies")
                roles = ["life_base", "life_bridge", "demo"]
                paths = [directory / f"{isa}-lifecycle-{n}.ko" for n in (1, 2, 3)]
                if not all(p.is_file() for p in paths):
                    self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
                modules = self.write("lifecycle.json", {"modules": [
                    {"id": key, "image": str(p)} for key, p in zip(roles, paths)]})
                cli = self.live(cfg, modules)
                result = cli.request("begin", "run")["result"]
                self.assertEqual(result["state"], "completed", result)
                report = cli.request("end", "inspect")["result"]["environment_report"]
                self.assertEqual(report["init_status"], 0)
                self.assertEqual([r["init_order"] for r in report["dependencies"]], [1, 2])
                self.assertEqual([r["cleanup_order"] for r in report["dependencies"]], [2, 1])
                cli.request("quit", "quit")
                cli.finish()
                cfg["run"] = {"pause_stages": ["loaded", "dependencies_ready", "returned",
                                               "cleaned", "dependencies_cleaned"]}
                with Execution(cfg, modules=modules, host=self.api) as guest:
                    for stage, order in zip(cfg["run"]["pause_stages"], (0, 12, 123, 1236, 123654)):
                        result = guest.command("run")
                        self.assertEqual(result.get("stage"), stage, result)
                        addr = report["declared_imports"]["life_events"]["address"]
                        data = guest.command("read", address=hex(int(addr, 0) + 4), size=4)
                        self.assertEqual(data["bytes_hex"], struct.pack("<I", order).hex())
                        guest.command("resume")
                    self.assertEqual(guest.command("run")["state"], "completed")
                    self.assertEqual(guest.command("inspect")["environment_report"], report)

    def test_documented_module_parameters_match_public_sdk(self):
        def configure(isa, env):
            if isa == "I386":
                env["module_parameters"][0]["values"][1] = "0xffffffff"

        def verify(isa, env, report):
            entries = report["module_parameters"]
            self.assertEqual(len(entries), 5)
            self.assertEqual(entries[0]["width"], 4 if isa == "I386" else 8)
            self.assertEqual((entries[0]["capacity"], entries[0]["elements"]), (3, 2))
            self.assertEqual(entries[1]["bytes_hex"], "fdffffff")
            self.assertEqual((entries[2]["storage"], entries[2]["bytes_hex"]), ("threshold", "f4ff"))

        self.check_driver_example("Set integer module parameters", "module_params", "0x2A",
                                  verify=verify, configure=configure)

    def test_documented_driver_walk_matches_public_sdk(self):
        def configure(isa, env):
            if isa == "I386":
                env["driver_registrations"][0]["device_walk"]["device_driver_offset"] = 4

        def verify(isa, env, report):
            driver, = report["driver_registrations"]["records"]
            self.assertEqual(driver["status"], "released")
            self.assertEqual(driver["device_walk"]["calls"], "0x1")
            self.assertEqual(report["kernel_calls"]["driver_for_each_device"], "0x1")

        self.check_driver_example("Walk an empty driver device list", "drivers", "0x2A",
                                  verify=verify, configure=configure)

    def test_documented_target_fabrics_match_public_sdk(self):
        def verify(isa, env, report):
            fabric, alternate = report["driver_registrations"]["records"]
            self.assertEqual((fabric["name"], alternate["alias"]), ("demo", "virt"))
            self.assertEqual((fabric["release_order"], alternate["release_order"]), (2, 1))
            self.assertEqual(report["kernel_calls"]["target_unregister_template"], "0x2")

        self.check_driver_example("Register two SCSI target fabrics", "drivers", "0x2A", verify=verify)

    def test_documented_symbol_lookup_matches_public_sdk(self):
        def verify(isa, env, report):
            self.assertEqual(report["driver_policy"]["symbol_misses"], {"optional_read": "0x2"})
            self.assertEqual(report["module_requests"]["records"], env["module_requests"])
            self.assertEqual(report["kernel_calls"]["__symbol_get"], "0x2")

        self.check_driver_example("Look up an optional module symbol", "modrequest", "0x2A", verify=verify)

    def test_documented_platform_prefix_matches_public_sdk(self):
        def verify(isa, env, report):
            row, = report["driver_registrations"]["records"]
            self.assertEqual((row["platform_device"], row["status"]), ("sensor", "released"))
            self.assertEqual(row["added_prefix_size"], 8)
            self.assertIs(row["prefix_mapped"], False)
            self.assertEqual(report["kernel_calls"]["platform_device_add"], "0x1")

        self.check_driver_example("Read a platform device after registration", "platform", "0x2A",
                                  verify=verify)

    def test_documented_worker_matches_public_sdk(self):
        def configure(isa, env):
            if isa != "AArch64":
                del env["current_task"], env["shadow_call_stack"]
            if isa == "X64":
                env["per_cpu"] = {"size": 4096}
                env["import_data"] = {"const_current_task": {"size": 8, "per_cpu_offset": 0}}
            if isa == "I386":
                env.pop("driver_registrations", None)

        def verify(isa, env, report):
            worker = report["kernel_thread"]
            self.assertEqual((worker["state"], worker["result"]), ("stopped", -37))
            self.assertEqual((worker["checks"], worker["wakes"]), (2, 1))
            self.assertEqual(report["kernel_calls"]["kthread_should_stop"], "0x2")
            self.assertEqual(report["kernel_calls"]["kthread_stop"], "0x1")

            if env["symbol"] == "guest_cpu_thread":
                self.assertEqual((worker["bound_cpu"], worker["nice"]), (0, -20))
                self.assertEqual((worker["name_format"], worker["name"]), ("guest/%d", "guest/0"))
                for call in ("set_user_nice", "kthread_bind"):
                    self.assertEqual(report["kernel_calls"][call], "0x1")
                if isa != "I386":
                    self.assertEqual(report["driver_registrations"]["active"], "0x0")

        self.check_driver_example("Run a worker inside a CPU callback", "thread", "0x2A",
                                  verify=verify, configure=configure)
        self.check_driver_example("Run one kernel thread", "thread", "0x2A",
                                  verify=verify, configure=configure)

    def test_documented_heap_class_matches_public_sdk(self):
        def verify(isa, env, report):
            row, = report["driver_registrations"]["records"]
            self.assertEqual((row["heap_class"], row["status"]), ("guest", "released"))
            self.assertEqual((row["class_size"], row["release_order"]), (120, 1))
            self.assertEqual(report["kernel_calls"]["kfree"], "0x1")
            self.assertEqual(report["heap"]["live"], "0x0")

        self.check_driver_example("Release a module-allocated class", "heapclass", "0x2A",
                                  verify=verify)

    def test_documented_cpuid_matches_public_sdk(self):
        def configure(isa, env):
            if isa == "I386":
                del env["import_data"]

        def verify(isa, env, report):
            counts = report["x86_cpuid"]
            pv = env["symbol"] == "guest_pv_cpuid"
            self.assertEqual(counts["queries"], "0x1" if pv else "0x2")
            self.assertEqual(counts["queries"], counts["consumed"])
            if pv:
                self.assertEqual(counts["pv_ops_offset"], 168)
                self.assertEqual(report["kernel_calls"]["pv_ops.cpu.cpuid"], "0x1")

        for heading in ("Replay CPUID instructions", "Query a paravirtual CPU on x86-64"):
            self.check_driver_example(heading, "cpuid", "0x2A", verify=verify, configure=configure)

    def test_documented_rwlock_matches_public_sdk(self):
        def verify(isa, env, report):
            self.assertEqual(report["rwlock_layout"], "qrwlock")
            self.assertNotIn("spinlock_layout", report)
            calls = report["kernel_calls"]
            self.assertEqual(calls["_raw_read_unlock"], "0x2")
            self.assertEqual(calls["_raw_write_unlock"], "0x2")
            self.assertEqual(calls["_raw_write_trylock"], "0x3")

        self.check_driver_example("Use a queued reader-writer lock", "rwlock", "0x2A", verify=verify)

    def test_documented_generic_netlink_matches_public_sdk(self):
        def configure(isa, env):
            if isa == "I386":
                env["driver_registrations"][0]["module_offset"] = 68

        def verify(isa, env, report):
            registry = report["driver_registrations"]
            self.assertEqual(registry["active"], "0x0")
            row, = registry["records"]
            self.assertEqual(row["status"], "released")
            for field, value in env["driver_registrations"][0].items():
                self.assertEqual(row[field], value)
            for operation in ("genl_register_family", "genl_unregister_family"):
                self.assertEqual(report["kernel_calls"][operation], "0x1")

        self.check_driver_example("Register a Generic Netlink family", "genl", "0x2A",
                                  verify=verify, configure=configure)

    def test_documented_platform_name_matches_public_sdk(self):
        def verify(isa, env, report):
            device, = report["driver_registrations"]["records"]
            self.assertEqual(device["status"], "released")
            self.assertIs(device["name_pointer"], True)
            base = int(device["name_address"], 0)
            width = 4 if isa == "I386" else 8
            self.assertEqual(int(device["device"], 0), base + 4096 - width)
            self.assertEqual(report["kernel_calls"]["platform_device_unregister"], "0x1")

        self.check_driver_example("Read a platform device name", "region", "0x2A", verify=verify)

    def test_documented_port_io_matches_public_sdk(self):
        def verify(isa, env, report):
            ports = report["port_io"]
            self.assertEqual(ports["transactions"], "0x6")
            self.assertEqual(ports["consumed"], "0x6")
            if isa == "AArch64":
                for step in env["port_io"]:
                    self.assertEqual(report["kernel_calls"]["logic_" + step["op"]], "0x1")

        self.check_driver_example("Replay I/O port transfers", "port", "0x2A", verify=verify)

    def test_documented_port_region_matches_public_sdk(self):
        def configure(isa, env):
            if isa == "I386" and env["symbol"] == "guest_platform_ports":
                env["driver_registrations"][0]["resource_size"] = 32

        def verify(isa, env, report):
            registrations = report["driver_registrations"]
            self.assertEqual(registrations["active"], "0x0")
            self.assertEqual(registrations["consumed"], "0x1")
            record, = registrations["records"]
            self.assertEqual(record["status"], "released")
            if env["symbol"] == "guest_region":
                self.assertEqual(record["address_bits"], 64)
            else:
                self.assertEqual(record["resource_count"], 2)
                self.assertEqual(record["data_size"], 4)
                for key in ("resource_status", "data_status", "add_status"):
                    self.assertEqual(record[key], 0)

        for heading in ("Reserve an I/O port range", "Copy platform I/O resources and data"):
            self.check_driver_example(heading, "region", "0x2A", verify=verify, configure=configure)

    def test_documented_io_mappings_match_public_sdk(self):
        def configure(isa, env):
            if isa == "I386":
                env["io_mappings"]["address_bits"] = 32
            if success:
                page = bytearray(4096)
                page[0x23:0x27] = bytes.fromhex("3700f12a")
                env["arguments"] = [0]
                request = env["io_mappings"]["requests"][0]
                del request["fail"]
                request["bytes_hex"] = page.hex()

        def verify(isa, env, report):
            io = report["io_mappings"]
            self.assertEqual(io["address_bits"], 32 if isa == "I386" else 64)
            self.assertEqual((io["active"], io["consumed"]), ("0x0", "0x1"))
            self.assertEqual(io["released"], "0x1" if success else "0x0")
            row, = io["records"]
            self.assertEqual(row["physical"], "0x12340023")
            self.assertEqual(row["status"], "released" if success else "failed")
            self.assertEqual(report["kernel_calls"]["ioremap"], "0x1")
            if success:
                self.assertEqual(int(row["address"], 0) % 4096, 0x23)
                self.assertEqual(report["kernel_calls"]["check_signature"], "0x3")
                self.assertEqual(report["kernel_calls"]["iounmap"], "0x1")
                self.assertEqual(report["helper_bytes"], "0xA")
            else:
                self.assertEqual(row["address"], "0x0")
                self.assertNotIn("iounmap", report["kernel_calls"])

        for success in (False, True):
            with self.subTest(success=success):
                self.check_driver_example("Read a guest I/O mapping", "firmware", "0x2A",
                                          verify=verify, configure=configure)

    @unittest.skipUnless(os.open in os.supports_dir_fd and hasattr(os, "O_NOFOLLOW"),
                         "requires descriptor-relative file access")
    def test_firmware_file_is_embedded_before_guest_execution(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        for isa in ("I386", "X64", "AArch64"):
            kernel = directory / ("I386-linked-O2.elf" if isa == "I386" else f"{isa}-linked.elf")
            path = directory / f"{isa}-fwasync-O2.ko"
            if not path.is_file() or not kernel.is_file():
                self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
            with self.subTest(isa=isa):
                base = self.driver_example("Deliver a firmware callback")
                row, = base["environment"]["firmware"]
                content = bytes.fromhex(row.pop("bytes_hex"))
                row["from_file"] = "raw"
                file = self.root / row["name"]
                file.write_bytes(content)
                cmd = [sys.executable, ROOT / "scripts/prepare_linux_kernel.py", "--neverd", self.cli,
                       "--kernel", kernel, "--options", self.write("base.json", base),
                       "--firmware-dir", self.root, path]
                config = json.loads(subprocess.check_output(cmd, timeout=60))
                reply, = config["environment"]["firmware"]
                self.assertEqual(reply["bytes_hex"], content.hex())
                self.assertNotIn("from_file", reply)
                if isa == "X64":
                    with file.open("wb") as output:
                        output.truncate(1 << 20)
                    large = subprocess.run(cmd, capture_output=True, timeout=60)
                    self.assertNotEqual(large.returncode, 0)
                    self.assertEqual(large.stdout, b"")
                    self.assertIn(b"2 MiB", large.stderr)
                file.unlink()
                missing = subprocess.run(cmd, capture_output=True, timeout=60)
                self.assertNotEqual(missing.returncode, 0)
                self.assertEqual(missing.stdout, b"")
                self.assertIn(row["name"].encode(), missing.stderr)
                modules = self.write("module.json", {"modules": [{"id": "demo", "image": str(path)}]})
                cli = self.live(config, modules)
                result = cli.request("start", "run")["result"]
                self.assertEqual(result["state"], "completed", result)
                report = cli.request("inspect", "inspect")["result"]["environment_report"]
                self.assertEqual(report["return_value"], "0x2A")
                self.assertEqual(report["firmware"]["released"], "0x1")

    def test_documented_firmware_request_invokes_the_guest_continuation(self):
        def verify(isa, env, report):
            self.assertEqual(report["firmware"], dict(requests="0x1", consumed="0x1", active="0x0",
                                                       released="0x1", reserved_bytes="0x2000",
                                                       async_requests="0x1", callbacks="0x1",
                                                       pending=False, missing="0x0", rejected="0x0"))
            for name in ("request_firmware_nowait", "complete", "wait_for_completion",
                         "release_firmware"):
                self.assertEqual(report["kernel_calls"][name], "0x1")

        self.check_driver_example("Deliver a firmware callback", "fwasync", "0x2A", verify=verify)

    def test_documented_firmware_buffer_remains_owned_by_the_driver(self):
        def verify(isa, env, report):
            self.assertEqual(report["firmware"], dict(requests="0x3", consumed="0x3", active="0x0",
                                                       released="0x2", reserved_bytes="0x2000",
                                                       buffer_requests="0x3", copied_bytes="0x5"))

        self.check_driver_example("Load firmware into a driver buffer", "fwbuf", "0x2A",
                                  "a500812a80a5a5a5", verify)

    def test_documented_firmware_lifetime_matches_public_sdk(self):
        self.check_driver_example("Replay firmware requests", "firmware", "0x2A")

    def test_documented_regulator_voltage_range_and_release(self):
        def verify(isa, env, report):
            self.assertEqual(report["regulators"], dict(transactions="0x7", consumed="0x7",
                                                         live="0x0", enabled="0x0"))
            self.assertEqual(report["kernel_calls"]["regulator_get_voltage"], "0x1")
            self.assertEqual(report["kernel_calls"]["devm_regulator_put"], "0x1")

        self.check_driver_example("Replay a regulator consumer", "supplies", "0x2A", verify=verify)

    def test_documented_regulator_failure_keeps_the_group_disabled(self):
        def verify(isa, env, report):
            self.assertEqual(report["regulator_bulk"], dict(transactions="0x3", consumed="0x3",
                                                            live="0x0", enabled="0x0"))
            self.assertNotIn("regulator_bulk_disable", report["kernel_calls"])
            self.assertEqual(report["kernel_calls"]["regulator_bulk_free"], "0x1")

        self.check_driver_example("Replay bulk regulator calls", "regulators", "0x2C", verify=verify)

    def test_documented_autosuspend_tracks_policy_references(self):
        def verify(isa, env, report):
            self.assertEqual(report["runtime_pm"], dict(transactions="0xB", consumed="0xB"))
            self.assertEqual(report["kernel_calls"]["pm_runtime_set_autosuspend_delay"], "0x3")
            self.assertEqual(report["kernel_calls"]["__pm_runtime_use_autosuspend"], "0x2")
            self.assertEqual(report["kernel_calls"]["pm_runtime_forbid"], "0x3")
            self.assertEqual(report["kernel_calls"]["pm_runtime_allow"], "0x3")

        self.check_driver_example("Replay autosuspend policy", "runtime_pm", "0x2A", verify=verify)

    def test_documented_runtime_pm_reads_inline_usage_changes(self):
        def verify(isa, env, report):
            self.assertEqual(report["runtime_pm"], dict(transactions="0xB", consumed="0xB"))
            self.assertEqual(report["kernel_calls"]["__pm_runtime_resume"], "0x2")
            self.assertEqual(report["kernel_calls"]["pm_runtime_get_if_active"], "0x2")

        self.check_driver_example("Replay runtime PM calls", "runtime_pm", "0x2A", verify=verify)

    def test_documented_reset_pulse_failure_restores_shared_count(self):
        def verify(isa, env, report):
            self.assertEqual(report["reset_controls"], dict(
                transactions="0x7", consumed="0x7", live="0x1", acquired="0x0",
                deassert_count="0x0", triggered_count="0x0"))
            self.assertEqual(report["kernel_calls"]["reset_control_assert"], "0x2")
            self.assertNotIn("reset_control_rearm", report["kernel_calls"])

        self.check_driver_example("Replay reset control calls", "resets", "0x2D", verify=verify)

    def test_documented_clock_enable_failure_releases_preparation(self):
        def verify(isa, env, report):
            self.assertEqual(report["clocks"], dict(transactions="0x8", consumed="0x8",
                                                     live="0x0", prepared="0x0", enabled="0x0"))
            self.assertNotIn("clk_disable", report["kernel_calls"])
            self.assertEqual(report["kernel_calls"]["clk_unprepare"], "0x1")

        self.check_driver_example("Replay clock consumer calls", "clocks", "0x2E", verify=verify)

    def test_documented_regmap_reads_exactly_one_word(self):
        self.check_driver_example("Replay driver register accesses", "regmap", "0x0",
                                  buffer="2a000000a5a5a5a5")

    def test_documented_usb_control_short_reads_match_public_sdk(self):
        for mode in (1, 10):
            def configure(isa, env):
                if mode == 10:
                    env["arguments"] = [10]
                    transfer, = env["usb_control"]
                    del transfer["pipe"]
                    transfer.update(op="recv", endpoint=3, memflags="0x1800")

            def verify(isa, env, report):
                self.assertEqual(report["usb_control"], dict(transactions="0x1", consumed="0x1"))
                name = "usb_control_msg" if mode == 1 else "usb_control_msg_recv"
                self.assertEqual(report["kernel_calls"][name], "0x1")
                self.assertEqual(report["helper_bytes"], "0x2" if mode == 1 else "0x0")

            with self.subTest(mode=mode):
                self.check_driver_example("Replay USB control transfers", "usb_control", "0x2A",
                                          verify=verify, configure=configure)

    def test_documented_mount_options_match_public_sdk(self):
        def verify(isa, env, report):
            self.assertEqual(report["match_number"], env["match_number"])
            heap = report["heap"]
            self.assertEqual(heap["live"], "0x0")
            self.assertEqual(heap["allocations"], heap["frees"])
            if env["symbol"] == "guest_token_no_memory":
                self.assertEqual(heap["failed"], "0x1")
                self.assertEqual(report["kernel_calls"]["match_int"], "0x1")
            else:
                self.assertEqual(report["kernel_calls"]["match_token"], "0x3")
                self.assertEqual(heap["allocations"], "0x8" if env["match_number"] == "heap" else "0x1")

        def legacy(isa, env):
            env.update(arguments=[0], match_number="heap")

        def exhausted(isa, env):
            env.update(symbol="guest_token_no_memory", match_number="heap")
            del env["arguments"]

        for configure in (None, legacy, exhausted):
            self.check_driver_example("Parse mount options", "tokens", "0x2A",
                                      verify=verify, configure=configure)

    def test_documented_driver_numbers_match_public_sdk(self):
        heading = "Read numeric driver parameters"

        def verify(isa, env, report):
            calls = report["kernel_calls"]
            if env["symbol"] == "guest_prefix":
                self.assertEqual(calls["memparse"], "0x3")
                self.assertEqual(calls["_kstrtoul"], "0x1")
                self.assertNotIn("user_buffer", report)
                return
            self.assertEqual(calls["kstrtobool_from_user"], "0x2")
            self.assertEqual(report["user_buffer"], {
                "base": "0x68000000", "size": "0x1000", "to_user": "0x0", "from_user": "0x18",
                "zero_filled": "0x1", "faults": "0x1"})

        def kernel_string(isa, env):
            env["symbol"] = "guest_prefix"
            for key in ("arguments", "user_buffer", "kstrtobool"):
                del env[key]

        self.check_driver_example(heading, "numbers", "0x2A", verify=verify)
        self.check_driver_example(heading, "numbers", "0x2A", verify=verify, configure=kernel_string)

    def test_documented_rwsem_cycle_matches_public_sdk(self):
        heading = "Exercise a reader-writer semaphore"

        def verify(isa, env, report):
            self.assertEqual(report["rwsem_reader_release"], env["rwsem_reader_release"])
            calls = report["kernel_calls"]
            self.assertEqual(calls["down_write_trylock"], "0x3")
            self.assertEqual(calls["downgrade_write"], "0x1")
            self.assertEqual(calls["up_read"], "0x5")

        def clear_reader(isa, env):
            env["rwsem_reader_release"] = "clear"
            env["arguments"][1] = 1

        self.check_driver_example(heading, "rwsem", "0x2A", verify=verify)
        self.check_driver_example(heading, "rwsem", "0x2A", verify=verify, configure=clear_reader)

    def test_documented_kernel_scan_matches_public_sdk(self):
        def verify(isa, env, report):
            count = "0x1" if env["symbol"] == "guest_scan_bad" else "0x4"
            self.assertEqual(report["kernel_calls"]["sscanf"], count)

        self.check_driver_example("Scan formatted driver input", "scan", "0x2A", verify=verify)

        def configure(isa, env):
            env.update(symbol="guest_scan_bad", arguments=[2])

        self.check_driver_example("Scan formatted driver input", "scan", "0x1",
                                  verify=verify, configure=configure)

    def test_documented_module_user_buffer_matches_public_sdk(self):
        def verify(isa, env, report):
            self.assertEqual(report["user_buffer"], {
                "base": "0x68000000", "size": "0x1000", "to_user": "0x7", "from_user": "0xB",
                "zero_filled": "0x6", "faults": "0x5"})
            self.assertEqual(report["kernel_calls"]["simple_read_from_buffer"], "0x4")
            self.assertEqual(report["kernel_calls"]["simple_write_to_buffer"], "0x3")

        self.check_driver_example("Copy between module and user buffers", "user_buffer", "0x2A",
                                  verify=verify)

    def test_documented_i2c_counts_only_completed_messages(self):
        for count in (1, 2):
            def configure(isa, env):
                if count == 2:
                    transfer, = env["i2c"]
                    del transfer["completed"]
                    transfer["messages"][1]["bytes_hex"] = "8200"

            def verify(isa, env, report):
                self.assertEqual(report["i2c"], dict(transactions="0x1", consumed="0x1"))
                self.assertEqual(report["kernel_calls"]["i2c_transfer"], "0x1")
                self.assertEqual(int(report["helper_bytes"], 0), (24 if isa == "I386" else 32) + 2 * count)

            with self.subTest(completed=count):
                self.check_driver_example("Replay I2C message transfers", "i2c", f"0x{count}",
                                          verify=verify, configure=configure)

    def test_documented_smbus_sensor_swaps_the_returned_word(self):
        self.check_driver_example("Replay SMBus transfers", "smbus", "0x2A")

    @staticmethod
    def driver_example(heading):
        guide = (ROOT / "docs/linux-kernel.md").read_text(encoding="utf-8")
        example = guide.split("### " + heading, 1)[1]
        return json.loads(example.split("```json\n", 1)[1].split("```", 1)[0])

    def check_driver_example(self, heading, fixture, expected, buffer=None, verify=None, configure=None):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        i386 = fixture in ("textsearch", "modrequest", "notifier", "firmware", "fwbuf", "fwasync", "dmi",
                           "platform", "driver_files", "memory", "bitmap", "rwsem", "rwlock", "port", "region", "genl", "thread", "uart", "module_params",
                           "timers", "time", "delay", "delayed_work", "device", "irq_domain", "warnings", "trace", "ida", "regmap", "i2c", "smbus", "usb_control",
                           "user_buffer", "scan", "seq", "numbers", "tokens", "clocks", "resets", "runtime_pm", "regulators", "supplies") or heading in (
            "Track guest kernel taint", "Unwind a misc device and LED triggers",
            "Walk an empty driver device list", "Register two SCSI target fabrics",
            "Search an empty XArray",
            "Replay driver registration", "Register an ACPI bus type", "Walk an empty ACPI namespace",
            "Register AMBA, PnP and DisplayPort AUX drivers",
            "Allocate character device numbers", "Create a device in a registered class",
            "Search an empty ACPI bus", "Set driver startup options",
            "Query an empty ACPI table list", "Query the selected ACPI backlight",
            "Drain an idle CXL bus workqueue",
            "Flush an idle external workqueue", "Track private slab caches",
            "Track a workqueue and a block device major", "Queue and cancel deferred work",
            "Match SAS transport handles", "Match Fibre Channel and parallel SCSI transports",
            "Flush an idle work item", "Supply bytes for random helpers", "Allocate an idle USB request")
        targets = ("I386", "X64", "AArch64") if i386 else ("X64", "AArch64")
        if fixture in ("x86_cpu", "cpuid"):
            targets = ("X64",) if heading == "Query a paravirtual CPU on x86-64" else ("I386", "X64")
        if fixture == "softirq":
            targets = ("AArch64",) if heading.endswith("arm64") else ("I386", "X64")
        if fixture == "warnings-once":
            targets = ("X64",)
        for isa in targets:
            with self.subTest(isa=isa):
                config = self.driver_example(heading)
                if configure is not None:
                    configure(isa, config["environment"])
                if isa == "I386" and fixture == "driver_files":
                    for attr in config["environment"]["driver_registrations"][1:]:
                        if "driver_file" in attr:
                            attr["device_driver_offset"] = 16
                if isa == "I386" and heading == "Delete an idle timer":
                    config["environment"]["driver_policy"]["idle_timers"][0].update(offset=4, size=20)
                if isa == "I386" and heading == "Register AMBA, PnP and DisplayPort AUX drivers":
                    for driver in config["environment"]["driver_registrations"][:2]:
                        driver["owner_offset"] = 12
                if isa == "I386" and heading == "Replay driver registration":
                    config["environment"]["driver_registrations"][-1]["driver_offset"] = 16
                suffix = ".ko" if fixture in ("warnings", "warnings-once") else "-O2.ko"
                path = directory / f"{isa}-{fixture}{suffix}"
                if not path.is_file():
                    self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
                modules = self.write(fixture + ".json", {"modules": [
                    {"id": "demo", "image": str(path)}]})
                cli = self.live(config, modules)
                result = cli.request("start", "run")["result"]
                self.assertEqual(result["state"], "completed", result)
                if buffer is not None:
                    data = cli.request("check", "read", address="0x60000000", size=8)
                    self.assertEqual(data["result"]["bytes_hex"], buffer)
                report = cli.request("inspect", "inspect")["result"]["environment_report"]
                if verify is not None:
                    verify(isa, config["environment"], report)
                elif fixture == "imports":
                    entries = report["declared_imports"]
                    self.assertEqual({name: row["kind"] for name, row in entries.items()},
                                     config["environment"]["import_kinds"])
                    self.assertEqual(len({row["address"] for row in entries.values()}), 4)
                    self.assertEqual(report["kernel_calls"]["ktime_get"], "0x2")
                elif fixture == "dmi":
                    dmi = report["dmi"]
                    self.assertEqual(dmi["oem_strings"], "0x1")
                    self.assertEqual(dmi["mapped_bytes"], "0x1000")
                    expected = dmi["addresses"]["product_name"]
                    value = cli.request("product", "read", address=expected, size=7)
                    self.assertEqual(value["result"]["bytes_hex"], b"Beam 7\0".hex())
                elif fixture == "drivers" and "deferred_work" in config["environment"]:
                    work = report["deferred_work"]
                    self.assertEqual(work["pending"], "0x0")
                    item, = work["items"]
                    self.assertEqual((item["work"], item["function"]), ("task", "worker"))
                    self.assertFalse(item["pending"])
                    self.assertEqual((item["enqueued"], item["cancelled"]), ("0x2", "0x2"))
                    self.assertEqual((item["duplicate_queues"], item["idle_cancels"]), ("0x1", "0x2"))
                    self.assertEqual(report["kernel_calls"]["queue_work_on"], "0x3")
                    self.assertEqual(report["kernel_calls"]["cancel_work_sync"], "0x4")
                elif fixture == "drivers" and config["environment"]["symbol"] == "guest_disk":
                    self.assertEqual(report["kernel_calls"]["drain_workqueue"], "0x1")
                    drivers = report["driver_registrations"]
                    self.assertEqual((drivers["active"], drivers["consumed"]), ("0x0", "0x3"))
                    queue, block, bus = drivers["records"]
                    self.assertEqual((queue["workqueue"], queue["queue"]), ("guest-storage-7", "0x4B000000"))
                    self.assertEqual((block["block"], block["assigned_major"]), ("guestblk", 252))
                    self.assertEqual((bus["bus"], bus["driver"]), ("virtio", "sensor"))
                    self.assertEqual([r["release_order"] for r in drivers["records"]], [3, 2, 1])
                elif fixture == "drivers" and config["environment"]["symbol"] == "guest_accessories":
                    drivers = report["driver_registrations"]
                    self.assertEqual((drivers["active"], drivers["consumed"]), ("0x0", "0x3"))
                    misc, a, b = drivers["records"]
                    self.assertEqual((misc["misc"], a["led_trigger"], b["led_trigger"]),
                                     ("misc_device", "led_a", "led_b"))
                    self.assertEqual((misc["release_order"], a["release_order"]), (2, 1))
                    self.assertEqual((b["status"], b["errno"]), ("failed", 12))
                    self.assertNotIn("release_order", b)
                elif fixture == "drivers" and "driver_policy" in config["environment"]:
                    self.assertEqual(report["driver_policy"], config["environment"]["driver_policy"])
                    self.assertEqual(report["kernel_calls"]["___drm_dbg"], "0x2")
                    self.assertEqual(report["printk"], [
                        {"level": 7, "drm_category": 3, "text": "video 1:1",
                         "newline": False, "continuation": False}])
                elif fixture == "drivers":
                    self.assertEqual(report["init_status"], 0)
                    self.assertTrue(report["cleanup_returned"])
                    drivers = report["driver_registrations"]
                    self.assertEqual((drivers["active"], drivers["consumed"]), ("0x0", "0x5"))
                    self.assertEqual([r["release_order"] for r in drivers["records"]], [5, 4, 3, 2, 1])
                    self.assertTrue(all(r["status"] == "released" for r in drivers["records"]))
                elif fixture == "data":
                    entries = report["declared_imports"]
                    self.assertEqual(set(entries), {"flags", "limits"})
                    writable = config["environment"]["import_data"]["flags"].get("writable", False)
                    for key, entry in entries.items():
                        self.assertEqual((entry["kind"], entry["size"]), ("data", "0x1000"))
                        self.assertEqual(entry.get("writable", False), key == "flags" and writable)
                    observed = cli.request("words", "read", address=entries["flags"]["address"], size=8)
                    self.assertEqual(observed["result"]["bytes_hex"],
                                     "0100000025000000" if writable else "7856341225000000")
                elif fixture == "modrequest":
                    entries = config["environment"]["module_requests"]
                    self.assertEqual(report["module_requests"],
                                     {"requests": "0x3", "consumed": "0x3", "records": entries})
                    self.assertEqual(report["kernel_calls"]["__request_module"], "0x3")
                    self.assertNotIn("printk", report)
                elif fixture == "firmware":
                    self.assertEqual(report["firmware"], {
                        "requests": "0x4", "consumed": "0x4", "active": "0x0",
                        "released": "0x2", "reserved_bytes": "0x4000"})
                    self.assertEqual(report["kernel_calls"]["release_firmware"], "0x3")
                elif fixture == "seq":
                    self.assertEqual(report["kernel_calls"]["seq_printf"], "0x5")
                    self.assertEqual(report["kernel_calls"]["seq_write"], "0x5")
                elif fixture == "of":
                    self.assertEqual(report["device_tree"], {
                        "nodes": "0x1", "handles": "0x1", "properties": "0x2",
                        "bytes": "0x4", "mapped_bytes": "0x1000"})
                    self.assertEqual(report["kernel_calls"]["device_property_read_u32_array"], "0x1")
                elif fixture == "delay":
                    self.assertEqual(report["delays"], {"transactions": "0x7", "consumed": "0x7"})
                    self.assertEqual(report["jiffies"], "0x2")
                    self.assertEqual(report["monotonic_ns"], "0xF60872")
                    counter = cli.request("ticks", "read", address=report["jiffies_address"], size=8)
                    self.assertEqual(counter["result"]["bytes_hex"], "0200000000000000")
                elif fixture == "mutex" and "mutex_layout" in config["environment"]:
                    self.assertEqual(report["mutex_layout"], "lp64-osq-clear-oem")
                    self.assertNotIn("mutex_owner", report)
                    self.assertEqual(report["kernel_calls"]["__mutex_init"], "0x1")
                    self.assertEqual(report["helper_bytes"], "0x30")
                elif fixture == "mutex":
                    self.assertEqual(report["mutex_owner"], "0xFFFF8000ABC00100")
                    self.assertEqual(report["kernel_calls"]["mutex_unlock"], "0x4")
                elif fixture == "skb":
                    self.assertEqual(report["sk_buff_layout"], config["environment"]["sk_buff_layout"])
                    self.assertEqual(report["helper_bytes"], "0x108")
                    self.assertEqual(report["kernel_calls"], {
                        "skb_put": "0x1", "skb_push": "0x2", "skb_pull": "0x3", "skb_trim": "0x2"})
                elif fixture == "skb_queue":
                    self.assertEqual(report["spinlock_layout"], "qspinlock")
                    self.assertNotIn("sk_buff_layout", report)
                    self.assertEqual(report["kernel_calls"], {
                        "skb_queue_head": "0x2", "skb_queue_tail": "0x2",
                        "skb_dequeue": "0x2", "skb_dequeue_tail": "0x3", "skb_unlink": "0x1"})
                elif fixture == "wait":
                    self.assertEqual(report["spinlock_layout"], "qspinlock")
                    self.assertEqual(report["waitqueue_abi"], {
                        "priority_flag": 16, "wake_returns_count": True, "separate_exclusive": True})
                    self.assertEqual(report["kernel_calls"]["add_wait_queue_priority_exclusive"], "0x3")
                    self.assertEqual(report["kernel_calls"]["remove_wait_queue"], "0x5")
                elif fixture == "completion":
                    self.assertEqual(report["spinlock_layout"], "qspinlock")
                    calls = report["kernel_calls"]
                    self.assertEqual(calls["complete"], "0x4")
                    self.assertEqual(calls["complete_all"], "0x1")
                    self.assertEqual(calls["try_wait_for_completion"], "0x3")
                    self.assertEqual(calls["wait_for_completion_timeout"], "0x1")
                    self.assertEqual(calls["wait_for_completion_state"], "0x1")
                elif fixture == "spinlock":
                    self.assertEqual(report["spinlock_layout"], "qspinlock")
                    calls = report["kernel_calls"]
                    self.assertEqual(calls["_raw_spin_lock_irqsave"], "0x2")
                    self.assertEqual(calls["_raw_spin_unlock_irqrestore"], "0x2")
                    self.assertEqual(report["helper_bytes"], "0x1A")
                elif fixture == "irq":
                    self.assertEqual(report["helper_bytes"], "0x0")
                else:
                    self.assertEqual(report[fixture], {"transactions": "0x1", "consumed": "0x1"})
                self.assertEqual(report["return_value"], expected)
                cli.request("quit", "quit")
                cli.finish()
                with Execution(config, modules=modules, host=self.api) as guest:
                    self.assertEqual(guest.command("run")["state"], "completed")
                    if buffer is not None:
                        self.assertEqual(guest.command("read", address="0x60000000", size=8),
                                         data["result"])
                    self.assertEqual(guest.command("inspect")["environment_report"], report)
                    with self.assertRaises(NeverDError):
                        guest.command("read", address="0x1", size=8)
                    self.assertEqual(guest.command("state")["state"], "completed")

    def test_documented_kernel_group_and_compressed_input_match_public_sdk(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        if not (directory / "X64-leaf.ko").exists():
            self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
        text = (ROOT / "docs/linux-kernel.md").read_text(encoding="utf-8")
        _, sources, request = text.split("<<'JSON'\n")
        config = json.loads(request.split("\nJSON\n", 1)[0])
        for isa in ("X64", "AArch64"):
            with self.subTest(isa=isa):
                inputs = json.loads(sources.split("\nJSON\n", 1)[0].replace("X64", isa))
                for item in inputs["modules"]:
                    path = directory / item["image"]
                    if item["id"] == "demo":
                        plain = json.loads(subprocess.check_output(
                            [self.cli, "headers", "--json", path], timeout=20))
                        metadata = plain["linux_module"]
                        self.assertEqual(metadata["name"], "guest_leaf")
                        self.assertEqual(metadata["vermagic"], "6.12.0-neverd")
                        self.assertEqual(metadata["depends"], ["guest-consumer"])
                        self.assertNotIn("compression", metadata)
                        original = path.read_bytes()
                        if isa == "AArch64":
                            # GCC modules can retain nonzero section addresses
                            # inside .init.text. Relocate writable storage
                            # independently in both the SDK and CLI.
                            original = bytearray(original)
                            table, = struct.unpack_from("<Q", original, 40)
                            stride, count = struct.unpack_from("<HH", original, 58)
                            changed = 0
                            for index in range(count):
                                at = table + stride * index
                                flags, = struct.unpack_from("<Q", original, at + 8)
                                if flags & 3 == 3:  # SHF_WRITE | SHF_ALLOC
                                    struct.pack_into("<Q", original, at + 16, 8)
                                    changed += 1
                            self.assertGreater(changed, 0)
                        path = self.root / (isa + "-leaf.ko.gz")
                        path.write_bytes(gzip.compress(original, mtime=0))
                        digest = hashlib.sha256(path.read_bytes()).hexdigest()
                        headers = json.loads(subprocess.check_output(
                            [self.cli, "headers", "--json", path], timeout=20))
                        self.assertEqual(headers["target_profile"]["domain"], "kernel")
                        for field, value in metadata.items():
                            self.assertEqual(headers["linux_module"][field], value)
                        self.assertEqual(headers["linux_module"]["module_sha256"],
                                         hashlib.sha256(original).hexdigest())
                        self.assertEqual(headers["linux_module"]["module_size"], len(original))
                    item["image"] = str(path)
                modules = self.write(isa + ".json", inputs)
                direct = self.direct(config, modules)
                cli = self.live(config, modules)
                self.assertEqual(cli.initial["result"]["instructions"], "0x0")
                for op in ("run", "inspect"):
                    expected, error = self.direct_command(direct, op, op)
                    self.assertIsNone(error)
                    actual = cli.request(op, op)
                    self.assertTrue(actual["ok"], actual)
                    if op == "run":
                        self.assertEqual(actual["result"]["state"], "completed", actual)
                    else:
                        report = actual["result"]["environment_report"]
                        self.assertEqual(report, expected["result"]["environment_report"])
                        self.assertEqual(report["image_sha256"].lower(), digest)
                        self.assertEqual(report["init_status"], 0)
                        self.assertEqual(report["checked_versions"], "0x1")
                        self.assertEqual(report["dependencies"][0]["checked_versions"], "0x2")
                        self.assertEqual(report["kernel_calls"], {"ktime_get_ns": "0x1"})
                cli.request("quit", "quit")
                cli.finish()
                with Execution(config, modules=inputs, host=self.api) as guest:
                    self.assertEqual(guest.command("run")["state"], "completed")
                    self.assertEqual(guest.command("inspect")["environment_report"], report)
                paths = {item["id"]: Path(item["image"]) for item in inputs["modules"]}
                tree = self.root / (isa + "-tree")
                (tree / "lib").mkdir(parents=True)
                (tree / "lib" / "guest-consumer.ko").write_bytes(paths["counter"].read_bytes())
                (tree / "unused.ko").write_bytes(b"not a module")
                prepare = [sys.executable, ROOT / "scripts/prepare_linux_modules.py",
                           "--neverd", self.cli, "--kernel", paths["core"],
                           "--module-dir", tree, paths["demo"]]
                generated = json.loads(subprocess.check_output(prepare, timeout=60))
                self.assertEqual([item["id"] for item in generated["modules"]],
                                 ["linux.target", "linux.core", "guest_consumer"])
                package = self.root / (isa + "-system_dlkm_staging_archive.tar.gz")
                with tarfile.open(package, "w:gz") as archive:
                    archive.add(paths["demo"], "lib/modules/6.12/kernel/guest-leaf.ko.gz")
                    archive.add(paths["counter"], "lib/modules/6.12/kernel/guest_consumer.ko")
                    archive.add(tree / "unused.ko", "lib/modules/6.12/kernel/unused.ko")
                    archive.add(tree / "unused.ko", "flatten/lib/modules/guest-leaf.ko.gz")
                stage = self.root / (isa + "-staged")
                packed = json.loads(subprocess.check_output(
                    [*prepare[:6], "--package", package, "--stage-dir", stage,
                     "guest_leaf.ko"], timeout=60))
                self.assertEqual(len(list(stage.iterdir())), 2)
                ramdisk = self.root / (isa + "-vendor.cpio")
                ramdisk.write_bytes(newc("lib/modules/guest-leaf.ko.gz", paths["demo"].read_bytes()))
                split = json.loads(subprocess.check_output(
                    [*prepare[:6], "--package", ramdisk, "--provider-package", package,
                     "--stage-dir", self.root / (isa + "-split"), "guest_leaf.ko"], timeout=60))
                vendor = self.root / (isa + "-vendor_boot.img")
                vendor.write_bytes(vendor_boot(4, [
                    (b"drivers", 3, gzip.compress(ramdisk.read_bytes())),
                    (b"recovery", 2, newc("lib/modules/guest_consumer.ko", b"unused")),
                    (b"base", 1, newc("lib/modules/guest_consumer.ko", paths["counter"].read_bytes())),
                ]))
                manifest = json.loads(subprocess.check_output(
                    [*prepare[:2], "--package", vendor, "--list-ramdisks"], timeout=60))
                self.assertEqual([p["type"] for p in manifest["fragments"]],
                                 ["dlkm", "recovery", "platform"])
                combined = json.loads(subprocess.check_output(
                    [*prepare[:6], "--package", vendor, "--ramdisk-index", "0",
                     "--ramdisk-index", "2", "--stage-dir", self.root / (isa + "-combined"),
                     "guest_leaf.ko"], timeout=60))
                for result in (packed, split, combined):
                    for staged, original in zip(result["modules"], generated["modules"], strict=True):
                        self.assertEqual(staged["id"], original["id"])
                        self.assertEqual(Path(staged["image"]).read_bytes(),
                                         Path(original["image"]).read_bytes())
                (tree / "guest_consumer.ko.xz").write_bytes(b"duplicate")
                failed = subprocess.run(prepare, capture_output=True, timeout=60)
                self.assertNotEqual(failed.returncode, 0)
                self.assertFalse(failed.stdout)
                self.assertIn(b"ambiguous", failed.stderr)
                packed["modules"].append({"id": "unused", "load": "lazy",
                                             "image": str(self.root / "missing.ko")})
                automatic = json.loads(json.dumps(config))
                del automatic["environment"]["dependency_ids"]
                automatic["environment"].update(
                    resolve_dependencies=True, module_id="linux.target", kernel_id="linux.core")
                modules = self.write(isa + "-auto.json", packed)
                cli = self.live(automatic, modules)
                self.assertEqual(cli.request("run", "run")["result"]["state"], "completed")
                resolved = cli.request("inspect", "inspect")["result"]["environment_report"]
                self.assertEqual(resolved.pop("dependency_source"), "modinfo")
                self.assertEqual(resolved["dependencies"][0]["module_id"], "guest_consumer")
                report.update(module_id="linux.target", kernel_id="linux.core")
                report["dependencies"][0]["module_id"] = "guest_consumer"
                self.assertEqual(resolved, report)
                cli.request("quit", "quit")
                cli.finish()
                with Execution(automatic, modules=combined, host=self.api) as guest:
                    self.assertEqual(guest.command("run")["state"], "completed")
                    from_vendor = guest.command("inspect")["environment_report"]
                    self.assertEqual(from_vendor.pop("dependency_source"), "modinfo")
                    self.assertEqual(from_vendor, report)

    def image_session(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        return stack.enter_context(Session.open(host=self.api))

    def test_module_btf_without_a_base_uses_the_nonallocated_section(self):
        session = self.image_session()
        session.set_debug_info(enabled=False)
        for machine in (62, 183):
            with self.subTest(machine=machine):
                image, data = split_btf_pair(machine=machine, standalone=True)
                kernel, module = self.root / "Image", self.root / "standalone.ko.gz"
                kernel.write_bytes(image)
                module.write_bytes(gzip.compress(data, mtime=0))
                session.load(module)
                self.assertEqual(session.headers["linux_module"]["btf_kind"], "standalone")
                record = session.local_type("queue_tag")
                self.assertEqual((record["origin"], record["size"]), ("btf", 4))
                self.assertEqual(record["members"][0]["name"], "count")
                self.assertEqual(read_kernel_types(self.cli, module, 45, ["queue_tag"]), [record])
                with self.assertRaises(NeverDError):
                    session.load_split_btf(kernel)
                self.assertEqual(session.local_type("queue_tag"), record)

    def test_module_btf_requires_one_valid_table_in_a_linux_module(self):
        session = self.image_session()
        module = self.root / "guest.ko"
        _, data = split_btf_pair(standalone=True)
        module.write_bytes(data.replace(b".BTF", b".raw"))
        session.load(module)
        self.assertNotIn("btf_kind", session.headers["linux_module"])
        for replacement in (data.replace(b".modinfo", b".unknown"),
                            data.replace(b".text\0", b".BTF\0\0"),
                            data.replace(b"\x9f\xeb\x01\0", b"\x9f\xeb\x02\0")):
            self.assertNotEqual(replacement, data)
            module.write_bytes(replacement)
            session.load(module)
            if b".modinfo" in replacement:
                self.assertEqual(session.headers["linux_module"]["btf_kind"], "invalid")
            else:
                self.assertNotIn("linux_module", session.headers)
            with self.assertRaises(NeverDError):
                session.local_type("queue_tag")

    def test_split_btf_pairing_is_explicit_and_follows_the_image(self):
        image, data = split_btf_pair()
        kernel, module = self.root / "Image", self.root / "guest.ko.gz"
        kernel.write_bytes(image)
        module.write_bytes(gzip.compress(data, mtime=0))
        session = self.image_session()
        with self.assertRaises(NeverDError):
            session.load_split_btf(kernel)
        session.load(module)
        self.assertEqual(session.headers["linux_module"]["btf_kind"], "split")
        with self.assertRaises(NeverDError):
            session.local_type("module_queue")
        session.load_split_btf(kernel)
        tag = session.local_type("queue_tag")
        record = session.local_type("module_queue")
        self.assertEqual((tag["origin"], tag["size"]), ("btf", 4))
        self.assertEqual((record["origin"], record["size"]), ("btf", 8))
        self.assertEqual([(m["name"], m["bitOffset"]) for m in record["members"]],
                         [("count", 0), ("tag", 32)])
        self.assertEqual(record["members"][1]["refers"], "queue_tag")
        layouts = read_kernel_types(self.cli, kernel, 45, ["queue_tag", "module_queue"], module)
        self.assertEqual({r["name"]: r for r in layouts}, {"queue_tag": tag, "module_queue": record})
        with self.assertRaises(NeverDError):
            session.load_split_btf(self.image)
        self.assertEqual(session.local_type("module_queue"), record)
        session.load(kernel)
        self.assertEqual(session.local_type("queue_tag")["size"], 4)
        with self.assertRaises(NeverDError):
            session.local_type("module_queue")

    def test_distilled_btf_pair_relocates_before_publishing(self):
        kernel = self.root / "Image"
        module = self.root / "external.ko.gz"
        image, data = split_btf_pair(distilled=True)
        kernel.write_bytes(image)
        module.write_bytes(gzip.compress(data, mtime=0))
        session = self.image_session()
        session.load(module)
        self.assertEqual(session.headers["linux_module"]["btf_kind"], "distilled")
        with self.assertRaises(NeverDError):
            session.local_type("module_queue")
        session.load_split_btf(kernel)
        record = session.local_type("module_queue")
        self.assertEqual(record["size"], 8)
        self.assertEqual([(m["name"], m["bitOffset"]) for m in record["members"]],
                         [("count", 0), ("tag", 32)])
        self.assertEqual(record["members"][1]["refers"], "queue_tag")
        self.assertEqual(read_kernel_types(self.cli, kernel, 45, ["module_queue"], module), [record])

        # Both duplicate definitions have the expected size. Choosing either
        # would silently make a different build look like the requested one.
        ambiguous = btf([1, 1 << 24, 4, 0x01000020,
                         5, 4 << 24, 4, 5, 4 << 24, 4], b"\0int\0queue_tag\0")
        other = self.root / "other"
        other.write_bytes(split_btf_pair(base_table=ambiguous)[0])
        with self.assertRaisesRegex(NeverDError, "ambiguous"):
            session.load_split_btf(other)
        self.assertEqual(session.local_type("module_queue"), record)

    def test_split_btf_rejects_incompatible_bases(self):
        kernel, module = self.root / "Image", self.root / "guest.ko"
        for options, reason in ((dict(machine=62), "architecture"),
                                (dict(release=b"6.1"), "vermagic"),
                                (dict(distilled=True, base_table=btf(
                                    [1, 1 << 24, 4, 0x01000020], b"\0int\0")), "type relocation")):
            with self.subTest(**options):
                image, data = split_btf_pair(**options)
                kernel.write_bytes(image)
                module.write_bytes(data)
                session = self.image_session()
                session.load(module)
                kind = "distilled" if options.get("distilled") else "split"
                self.assertEqual(session.headers["linux_module"]["btf_kind"], kind)
                with self.assertRaisesRegex(ValueError, reason):
                    read_kernel_types(self.cli, kernel, 45, ["module_queue"], module)

    def test_linux_module_dwarf_matches_the_decoded_elf(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        if not (directory / "X64-dwarf.ko").exists():
            self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
        session = self.image_session()
        for isa in ("X64", "AArch64"):
            for variant in ("dwarf", "O2"):
                module = directory / f"{isa}-{variant}.ko"
                packed = self.root / (module.name + ".gz")
                packed.write_bytes(gzip.compress(module.read_bytes(), mtime=0))
                for path in (module, packed):
                    with self.subTest(path=path.name):
                        ref = json.loads(self.api.owned_string(
                            "neverd_dwarf_reference_json", str(path).encode()))
                        session.load(path)
                        if variant == "dwarf":
                            self.assertEqual(ref["dwarf"]["location"], "input")
                            self.assertEqual(Path(ref["dwarf"]["path"]), path)
                            self.assertEqual(session.debug_info_kind.lower(), "dwarf")
                            self.assertEqual(Path(session.debug_info_path), path)
                        else:
                            self.assertIsNone(ref["dwarf"])
                            self.assertEqual(session.debug_info_kind.lower(), "none")
                            self.assertEqual(session.debug_info_path, "")

    def test_linux_modinfo_keeps_each_record_and_uncompressed_offset(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        if not (directory / "X64-leaf.ko").exists():
            self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
        cmd = [self.cli, "headers", "--modinfo"]
        session = self.image_session()
        for isa in ("X64", "AArch64"):
            module = directory / (isa + "-leaf.ko")
            elf = module.read_bytes()
            compressed = self.root / (isa + "-records.ko.gz")
            compressed.write_bytes(gzip.compress(elf, mtime=0))
            fields = ["vermagic=6.12.0-neverd", "name=guest_leaf",
                      "depends=guest-consumer", "parmtype=count:uint",
                      "parm=count:items=42", "firmware=one", "firmware=two",
                      "alias=platform:guest-*", "license=GPL", "custom="]
            raw = b"local=\xff"
            expected = []
            cursor = 0
            for item in fields:
                key, value = item.split("=", 1)
                offset = elf.index(item.encode() + b"\0", cursor)
                expected.append({"file_offset": offset, "key": key, "value": value})
                cursor = offset + len(item) + 1
            expected.append({"file_offset": elf.index(raw + b"\0", cursor),
                             "raw_hex": raw.hex()})
            for path in (module, compressed):
                with self.subTest(path=path.name):
                    session.load(path)
                    self.assertEqual(session.linux_modinfo, {"records": expected})
                    output = subprocess.check_output([*cmd, "--json", path], timeout=30)
                    self.assertEqual(json.loads(output), {"records": expected})
                    lines = subprocess.check_output([*cmd, path], timeout=30)
                    self.assertEqual(lines.decode().splitlines(),
                                     fields + ["[hex] " + raw.hex()])
        session.load(self.image)
        with self.assertRaisesRegex(NeverDError, "no valid Linux module"):
            _ = session.linux_modinfo
        for args in ([self.image], ["--kernel-config", module]):
            result = subprocess.run([*cmd, *args], capture_output=True, timeout=30)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(result.stdout)

    def test_kernel_export_namespace_preserves_empty_and_non_utf8_values(self):
        path = self.root / "Image"
        cmd = [self.cli, "headers", "--kernel-exports", "--no-debug"]
        for namespace in (b"", b"USB_STORAGE", b"bad\xffname"):
            with self.subTest(namespace=namespace):
                image, _, table = arm64_text_export_image()
                # Point the second PREL32 record just past both symbol names.
                image[table + 48:table + 49 + len(namespace)] = namespace + b"\0"
                struct.pack_into("<i", image, table + 20, 48 - 20)
                path.write_bytes(image)
                session = self.image_session()
                session.load(path)
                report = session.linux_kernel_exports
                first, second = report["exports"]
                self.assertEqual(set(first), {"name", "addr"})
                self.assertEqual(second["name"], "step_result")
                self.assertEqual(json.loads(subprocess.check_output(
                    [*cmd, "--json", path], timeout=45)), report)
                text = subprocess.check_output([*cmd, path], text=True, timeout=45)
                if not namespace:
                    self.assertEqual(set(second), {"name", "addr"})
                    self.assertIn("Address\tCRC\tName\n", text)
                elif namespace.isascii():
                    self.assertEqual(second["namespace"], namespace.decode())
                    self.assertNotIn("namespace_hex", second)
                    self.assertIn("Address\tCRC\tName\tNamespace\n", text)
                    self.assertIn("\tstep_result\tUSB_STORAGE\n", text)
                else:
                    self.assertEqual(second["namespace_hex"], namespace.hex())
                    self.assertNotIn("namespace", second)
                    self.assertIn("\tstep_result\t0x" + namespace.hex() + "\n", text)

    def test_kernel_export_table_includes_data_and_unsigned_versions(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        cmd = [self.cli, "headers", "--kernel-exports"]
        for isa, arch in (("X64", "x86_64"), ("AArch64", "aarch64")):
            with self.subTest(isa=isa):
                path = Path(OPTIONS.kernel_fixtures) / (isa + "-linked.elf")
                if not path.is_file():
                    self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
                session = self.image_session()
                session.load(path)
                before = session.exports
                report = session.linux_kernel_exports
                self.assertEqual(session.exports, before)
                self.assertEqual(report["arch"], arch)
                rows = report["exports"]
                self.assertEqual([(r["name"], r["crc"]) for r in rows],
                                 [("accumulate", 0x12345678), ("int_sqrt", 0x17324125),
                                  ("total", 0x89abcdef)])
                self.assertEqual(session.read(int(rows[-1]["addr"], 0), 8),
                                 (17).to_bytes(8, "little"))
                self.assertEqual(json.loads(subprocess.check_output(
                    [*cmd, "--json", path], timeout=45)), report)
                table = subprocess.check_output([*cmd, path], text=True, timeout=45)
                self.assertIn("\t0x89abcdef\ttotal", table.lower())
        for args in ([self.image], ["--module-imports", path], ["--kernel-config", path]):
            result = subprocess.run([*cmd, "--json", *args], capture_output=True, timeout=45)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(result.stdout, b"")

    def test_kernel_export_bitmap_signature_matches_the_prepared_module(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        module = Path(OPTIONS.kernel_fixtures).resolve() / "AArch64-bitmap-O2.ko"
        image = self.root / "bitmap-Image"
        image.write_bytes(bitmap_export_image())
        session = self.image_session()
        session.load(image)
        report = session.linux_kernel_exports
        self.assertEqual(report["bitmap_abi"], {"next_bit_args": 6})
        self.assertEqual(json.loads(subprocess.check_output(
            [self.cli, "headers", "--kernel-exports", "--json", image], timeout=45)), report)
        cmd = [sys.executable, ROOT / "scripts/prepare_linux_kernel.py", "--neverd", self.cli,
               "--kernel", image, "--bitmap-abi", module]
        env = json.loads(subprocess.check_output(cmd, timeout=60))["environment"]
        self.assertEqual(env["bitmap_abi"], report["bitmap_abi"])
        # A second word in place of a bitmap pointer invalidates the signature.
        # The kernel's unrelated exports must still be available to SDK clients.
        bad = self.root / "bad-bitmap-Image"
        bad.write_bytes(bitmap_export_image(second=1))
        session.load(bad)
        other = session.linux_kernel_exports
        self.assertNotIn("bitmap_abi", other)
        self.assertEqual(report["exports"], other["exports"])
        result = subprocess.run([bad if a == image else a for a in cmd], timeout=60, capture_output=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b"bitmap_abi.next_bit_args", result.stderr)
        self.assertEqual(result.stdout, b"")

    def test_prepared_bitmap_arguments_reach_the_supervisor(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        module = Path(OPTIONS.kernel_fixtures).resolve() / "AArch64-bitmap-O2.ko"
        image = self.root / "bitmap-Image"
        image.write_bytes(bitmap_export_image())
        opts = self.write("bitmap-options.json", {"environment": {
            "module_id": "demo", "symbol": "guest_bitmap_combined", "cpu": {"backend": "unicorn"}}})
        cmd = [sys.executable, ROOT / "scripts/prepare_linux_kernel.py", "--neverd", self.cli,
               "--options", opts, "--kernel", image, "--bitmap-abi", module]
        options = json.loads(subprocess.check_output(cmd, timeout=60))
        modules = self.write("bitmap-module.json", {"modules": [{"id": "demo", "image": str(module)}]})
        cli = self.live(options, modules)
        result = cli.request("start", "run")["result"]
        self.assertEqual(result["state"], "completed", result)
        report = cli.request("inspect", "inspect")["result"]["environment_report"]
        self.assertEqual(report["bitmap_abi"], {"next_bit_args": 6})
        self.assertEqual(report["kernel_calls"]["_find_next_bit"], "0x6")
        self.assertEqual(report["return_value"], "0x2A")

    def test_kernel_export_per_cpu_template_and_module_import(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        image, module = (directory / ("X64-percpu." + ext) for ext in ("elf", "ko"))
        if not image.is_file():
            self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
        session = self.image_session()
        session.load(image)
        report = session.linux_kernel_exports
        self.assertEqual(report["per_cpu"], {
            "addr": "0x0", "size": 72,
            "variables": [{"name": "kernel_ticks", "offset": 64, "size": 8}]})
        self.assertEqual(report["exports"], [
            {"name": "kernel_ticks", "addr": "0x40", "crc": 0x11228384}])
        self.assertEqual(session.read(0, 72), bytes(64) + (35).to_bytes(8, "little"))
        cmd = [sys.executable, ROOT / "scripts/prepare_linux_kernel.py", "--neverd", self.cli,
               "--kernel", image, "--per-cpu", "--import-addresses", module]
        env = json.loads(subprocess.check_output(cmd, timeout=60))["environment"]
        self.assertEqual(env["import_data"], {"kernel_ticks": {"per_cpu_offset": 64, "size": 8}})
        self.assertEqual(env["per_cpu"], {"size": 4096, "bytes_hex": session.read(0, 72).hex()})
        # The same linker template with a different version must be rejected.
        content = module.read_bytes()
        expected = struct.pack("<Q", 0x11228384) + b"kernel_ticks\0"
        self.assertEqual(content.count(expected), 1)
        mismatch = self.root / "version.ko"
        mismatch.write_bytes(content.replace(expected, bytes([0]) + expected[1:]))
        bad = subprocess.run(cmd[:-1] + [mismatch], capture_output=True, timeout=60)
        self.assertNotEqual(bad.returncode, 0)
        self.assertIn(b"kernel_ticks export version", bad.stderr)
        self.assertEqual(bad.stdout, b"")

    def per_cpu_dependencies(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        for isa in ("I386", "X64", "AArch64"):
            image, library, user = (directory / (isa + "-percpu" + ext)
                                    for ext in (".elf", ".ko", "-user.ko"))
            if not all(p.is_file() for p in (image, library, user)):
                self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
            with self.subTest(isa=isa):
                options = self.write("ticks.json", {
                    "environment": {"symbol": "init_module", "cpu": {"backend": "unicorn"}}})
                cmd = [sys.executable, ROOT / "scripts/prepare_linux_kernel.py",
                       "--neverd", self.cli, "--kernel", image, "--options", options,
                       "--module-id", "user", "--per-cpu", "--import-addresses",
                       "--import-provider", "provider=" + str(library), user]
                config = json.loads(subprocess.check_output(cmd, timeout=90))
                yield user, library, config, cmd

    def test_kernel_export_per_cpu_dependency_keeps_its_own_version(self):
        for _, library, config, cmd in self.per_cpu_dependencies():
            env = config["environment"]
            self.assertEqual(env["dependency_ids"], ["provider"])
            self.assertIs(env["share_imports"], True)
            self.assertNotIn("import_kinds", env)
            width = 4 if library.name.startswith("I386-") else 8
            self.assertEqual(env["import_data"], {"kernel_ticks": {"per_cpu_offset": 64, "size": width}})
            self.assertEqual(bytes.fromhex(env["per_cpu"]["bytes_hex"]),
                             bytes(64) + (35).to_bytes(width, "little"))
            # The consumer has no version record for the kernel variable.
            # Changing only the provider must still fail before execution.
            raw = library.read_bytes()
            crc = (0x11228384).to_bytes(width, "little") + b"kernel_ticks\0"
            self.assertEqual(raw.count(crc), 1)
            changed = self.root / "wrong-ticks.ko"
            changed.write_bytes(raw.replace(crc, bytes(1) + crc[1:]))
            check = subprocess.run(cmd[:-2] + ["provider=" + str(changed), cmd[-1]],
                                   capture_output=True, timeout=90)
            self.assertNotEqual(check.returncode, 0)
            self.assertIn(b"kernel_ticks export version", check.stderr)
            self.assertEqual(check.stdout, b"")

    def test_execution_per_cpu_import_reached_only_through_a_dependency(self):
        for user, library, config, _ in self.per_cpu_dependencies():
            catalog = self.write("modules.json", {"modules": [
                {"id": "user", "image": str(user)}, {"id": "provider", "image": str(library)}]})
            cli = self.live(config, catalog)
            result = cli.request("start", "run")["result"]
            self.assertEqual(result["state"], "completed", result)
            report = cli.request("inspect", "inspect")["result"]["environment_report"]
            self.assertEqual(report["init_status"], 0)
            self.assertIs(report["share_imports"], True)
            self.assertEqual(report["dependencies"][0]["module_id"], "provider")
            self.assertEqual(list(report["declared_imports"]), ["kernel_ticks"])
            field = report["declared_imports"]["kernel_ticks"]
            self.assertEqual(field["kind"], "per_cpu")
            self.assertEqual(int(field["address"], 0), int(report["per_cpu_base"], 0) + 64)

    def test_i386_generic_netlink_infers_group_table_from_rel(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        kernel = directory / "I386-linked-O2.elf"
        for opt in ("O0", "O2"):
            with self.subTest(opt=opt):
                path = directory / f"I386-genl-{opt}.ko"
                if not path.is_file() or not kernel.is_file():
                    self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
                cfg = self.driver_example("Register a Generic Netlink family")
                env = cfg["environment"]
                env["arguments"] = [10]
                env["driver_registrations"] = [
                    dict(genl_family="first_family", id=33, mcgrp_offset=40, errno=0),
                    dict(genl_family="next_family", id=34, errno=0)]
                cmd = [sys.executable, ROOT / "scripts/prepare_linux_kernel.py", "--neverd", self.cli,
                       "--kernel", kernel, "--driver-layouts", "--options", self.write("base.json", cfg),
                       path]
                config = json.loads(subprocess.check_output(cmd, timeout=60))
                first, second = config["environment"]["driver_registrations"]
                self.assertEqual(first, dict(genl_family="first_family", id=33, errno=0, name="sensor",
                                             version=1, module_offset=68, group_size=17,
                                             mcgrp_offset=40, groups=["sample", "change"]))
                self.assertEqual(second, dict(genl_family="next_family", id=34, errno=0,
                                              name="other", version=2, module_offset=68))
                modules = {"modules": [{"id": "demo", "image": str(path)}]}
                with Execution(config, modules=modules, host=self.api) as guest:
                    stop = guest.command("run")
                    self.assertEqual(stop["state"], "completed", stop)
                    report = guest.command("inspect")["environment_report"]
                self.assertEqual(report["return_value"], "0x2A")
                rows = report["driver_registrations"]["records"]
                self.assertEqual([r["release_order"] for r in rows], [2, 1])

    def test_i386_rel_callbacks_prepare_and_execute_without_btf(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        kernel = directory / "I386-linked-O2.elf"
        for opt in ("O0", "O2"):
            path = directory / f"I386-textsearch-{opt}.ko"
            if not path.is_file() or not kernel.is_file():
                self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
            relocs = json.loads(subprocess.check_output(
                [self.cli, "relocs", "--json", "--no-debug", path], timeout=30))
            calls = [r for r in relocs if r["symbol"] == "textsearch_register"]
            self.assertTrue(calls)
            self.assertTrue(all(r["addend"] == 0 and r["implicit_addend"] == -4 for r in calls))
            self.assertTrue(any(r.get("symbol_section") == ".text" and r["type"] == 1 and
                                r["target_section"] == ".data" and r["implicit_addend"] > 0
                                for r in relocs))
            cfg = self.driver_example("Register a text search algorithm")
            env = cfg["environment"]
            env["arguments"] = [0]
            env["driver_registrations"] = [dict(textsearch="demo_ops", name="demo", errno=0)]
            cmd = [sys.executable, ROOT / "scripts/prepare_linux_kernel.py", "--neverd", self.cli,
                   "--kernel", kernel, "--driver-layouts", "--options", self.write("base.json", cfg),
                   path]
            config = json.loads(subprocess.check_output(cmd, timeout=60))
            row, = config["environment"]["driver_registrations"]
            self.assertEqual(row, dict(textsearch="demo_ops", name="demo", errno=0,
                                       init="demo_init", find="demo_find",
                                       get_pattern="demo_pattern", get_pattern_len="demo_length"))
            modules = self.write("module.json", {"modules": [{"id": "demo", "image": str(path)}]})
            cli = self.live(config, modules)
            result = cli.request("start", "run")["result"]
            self.assertEqual(result["state"], "completed", result)
            report = cli.request("inspect", "inspect")["result"]["environment_report"]
            self.assertEqual(report["return_value"], "0x2A")
            entry, = report["driver_registrations"]["records"]
            self.assertEqual(entry["status"], "released")
            self.assertNotIn("destroy_address", entry)

    def test_linked_heap_is_selected_per_module(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        base = self.driver_example("Select heap imports for a linked module")
        for isa in ("I386", "X64", "AArch64"):
            with self.subTest(isa=isa):
                kernel = directory / f"{isa}-linked-heap.elf"
                client = directory / f"{isa}-linked-heap-client.ko"
                helper = directory / f"{isa}-linked-heap-valid.ko"
                if not all(f.is_file() for f in (kernel, client, helper)):
                    self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
                options = [sys.executable, ROOT / "scripts/prepare_linux_kernel.py", "--neverd",
                           self.cli, "--kernel", kernel, "--kernel-id", "provider",
                           "--options", self.write("base.json", base), client]
                config = json.loads(subprocess.check_output(options, timeout=60))
                env = config["environment"]
                entries = [{"id": "demo", "image": str(client)},
                           {"id": "provider", "image": str(kernel)},
                           {"id": "heap_helper", "image": str(helper)}]
                modules = self.write("module.json", {"modules": entries})
                cli = self.live(config, modules)
                self.assertEqual(cli.request("start", "run")["result"]["state"], "completed")
                observed = cli.request("inspect", "inspect")["result"]["environment_report"]
                cli.request("quit", "quit")
                cli.finish()
                heap = env["heap"]
                functions = heap["linked_imports"]["heap_helper"]
                for selectors, value in ((["heap_helper"], 0xA508), (["demo"], 0x08A5),
                                         (["demo", "heap_helper"], 0xA5A5), ([], 0x0808)):
                    env["heap"] = (dict(heap, linked_imports={n: functions for n in selectors})
                                   if selectors else dict(size=4096, fill=165))
                    with Execution(config, modules=modules, host=self.api) as guest:
                        done = guest.command("run")
                        self.assertEqual(done["state"], "completed", done)
                        report = guest.command("inspect")["environment_report"]
                    if selectors == ["heap_helper"]:
                        self.assertEqual(report, observed)
                    self.assertEqual(report["init_status"], value)
                    self.assertEqual(int(report["checked_versions"], 0), 5)
                    dependency, = report["dependencies"]
                    self.assertEqual(int(dependency["checked_versions"], 0), 4)
                    for current in (report, dependency):
                        if current["module_id"] not in selectors:
                            self.assertNotIn("declared_imports", current)
                            continue
                        imports = current["declared_imports"]
                        self.assertEqual(set(imports), set(functions) | {"kmalloc_caches"})
                        table = imports["kmalloc_caches"]
                        self.assertEqual(table["kind"], "heap_caches")
                        self.assertEqual(table["address"], report["heap"]["kmalloc_caches_base"])
                        for name in functions:
                            self.assertEqual(imports[name]["kind"], "heap_function")
                    self.assertEqual(int(report["heap"]["live"], 0), 0)
                    for field in ("allocations", "frees"):
                        self.assertEqual(int(report["heap"][field], 0), 2 * len(selectors))

                for variant, selected, reason in (
                    ("mismatch", functions, "version mismatch"),
                    ("address", functions, "requires direct calls"),
                    ("valid", ["kmemdup"], "matching kernel export"),
                    ("valid", ["other"], "unsupported linked heap function"),
                    ("valid", ["kfree", "kfree"], "duplicate linked heap function"),
                ):
                    entries[2]["image"] = str(directory / f"{isa}-linked-heap-{variant}.ko")
                    invalid = self.write("invalid.json", {"modules": entries})
                    env["heap"] = dict(heap, linked_imports={"heap_helper": selected})
                    if "kmalloc_trace" not in selected:
                        del env["heap"]["kmalloc_caches"]
                    with self.assertRaisesRegex(NeverDError, reason):
                        with Execution(config, modules=invalid, host=self.api) as guest:
                            guest.command("run")

    def test_linked_bus_registration_matches_public_sdk(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        base = self.driver_example("Bind a bus driver to a linked kernel")
        for isa in ("I386", "X64", "AArch64"):
            with self.subTest(isa=isa):
                path = directory / f"{isa}-linked-bus-valid.ko"
                kernel = directory / f"{isa}-linked-bus.elf"
                if not path.is_file() or not kernel.is_file():
                    self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
                cmd = [sys.executable, ROOT / "scripts/prepare_linux_kernel.py", "--neverd",
                       self.cli, "--kernel", kernel, "--kernel-id", "provider", "--driver-layouts",
                       "--options", self.write("base.json", base), path]
                config = json.loads(subprocess.check_output(cmd, timeout=60))
                env = config["environment"]
                self.assertEqual(env["kernel_id"], "provider")
                self.assertNotIn("kernel_page_size", env)
                self.assertNotIn("import_kinds", env)
                modules = self.write("module.json", {"modules": [
                    {"id": "demo", "image": str(path)},
                    {"id": "provider", "image": str(kernel)}]})
                cli = self.live(config, modules)
                result = cli.request("start", "run")["result"]
                self.assertEqual(result["state"], "completed", result)
                report = cli.request("inspect", "inspect")["result"]["environment_report"]
                cli.request("quit", "quit")
                cli.finish()
                self.assertEqual(report["init_status"], 0)
                self.assertTrue(report["cleanup_returned"])
                self.assertEqual(int(report["checked_versions"], 0), 3)
                self.assertEqual(int(report["bound_symbols"], 0), 1)
                self.assertEqual(set(report["declared_imports"]),
                                 {"__platform_driver_register", "platform_driver_unregister"})
                for gate in report["declared_imports"].values():
                    self.assertEqual(gate["kind"], "bus_function")
                record, = report["driver_registrations"]["records"]
                self.assertEqual(record["status"], "released")
                with Execution(config, modules=modules, host=self.api) as guest:
                    self.assertEqual(guest.command("run")["state"], "completed")
                    self.assertEqual(guest.command("inspect")["environment_report"], report)
                    data = guest.command("read", address=record["address"], size=4)
                    self.assertEqual(data["bytes_hex"].lower(), "2a000000")
                env["driver_registrations"][0]["errno"] = 19
                with Execution(config, modules=modules, host=self.api) as guest:
                    self.assertEqual(guest.command("run")["state"], "completed")
                    report = guest.command("inspect")["environment_report"]
                    self.assertEqual(report["init_status"], -19)
                    self.assertFalse(report["cleanup_returned"])
                    self.assertNotIn("platform_driver_unregister", report["kernel_calls"])

    def test_i386_direct_map_address_matches_public_sdk(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        path = directory / "I386-page-3g.ko"
        kernel = directory / "I386-linked-O2.elf"
        if not path.is_file() or not kernel.is_file():
            self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
        base = self.driver_example("Check an i386 direct-map address")
        cmd = [sys.executable, ROOT / "scripts/prepare_linux_kernel.py", "--neverd", self.cli,
               "--kernel", kernel, "--import-addresses", "--options", self.write("base.json", base),
               path]
        config = json.loads(subprocess.check_output(cmd, timeout=60))
        self.assertEqual(config["environment"]["import_data"], base["environment"]["import_data"])
        modules = self.write("module.json", {"modules": [{"id": "demo", "image": str(path)}]})
        cli = self.live(config, modules)
        result = cli.request("start", "run")["result"]
        self.assertEqual(result["state"], "completed", result)
        report = cli.request("inspect", "inspect")["result"]["environment_report"]
        page = report["declared_imports"]["empty_zero_page"]
        self.assertEqual(report["return_value"], page["physical_address"])
        self.assertEqual(int(page["i386_page_offset"], 0), 0xc0000000)
        self.assertEqual(int(page["address"], 0) - int(page["physical_address"], 0), 0xc0000000)
        cli.request("quit", "quit")
        cli.finish()
        with Execution(config, modules=modules, host=self.api) as guest:
            self.assertEqual(guest.command("run")["state"], "completed")
            self.assertEqual(guest.command("inspect")["environment_report"], report)
            self.assertEqual(guest.command("read", address=page["address"], size=4)["bytes_hex"],
                             "00000000")
            with self.assertRaises(NeverDError):
                guest.command("read", address=page["physical_address"], size=1)

    def test_i386_rel_work_callback_and_idle_data_survive_flush(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        kernel = directory / "I386-linked-O2.elf"
        for opt in ("O0", "O2"):
            path = directory / f"I386-drivers-{opt}.ko"
            if not path.is_file() or not kernel.is_file():
                self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
            with self.subTest(optimization=opt):
                base = self.driver_example("Flush an idle work item")
                base["environment"].update(symbol="guest_static_work", arguments=[],
                                           deferred_work=[dict(work="preset")])
                cmd = [sys.executable, ROOT / "scripts/prepare_linux_kernel.py", "--neverd", self.cli,
                       "--kernel", kernel, "--driver-layouts", "--import-addresses",
                       "--options", self.write("base.json", base), path]
                config = json.loads(subprocess.check_output(cmd, timeout=60))
                work, = config["environment"]["deferred_work"]
                self.assertEqual(work, dict(work="preset", function="worker"))
                modules = self.write("module.json", {"modules": [{"id": "demo", "image": str(path)}]})
                cli = self.live(config, modules)
                result = cli.request("start", "run")["result"]
                self.assertEqual(result["state"], "completed", result)
                report = cli.request("inspect", "inspect")["result"]["environment_report"]
                self.assertEqual(report["return_value"], "0x2A")
                self.assertEqual(report["kernel_calls"]["flush_work"], "0x1")
                self.assertEqual(report["deferred_work"]["pending"], "0x0")

    def test_i386_delayed_work_recovers_the_embedded_callback(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        kernel = directory / "I386-linked-O2.elf"
        for opt in ("O0", "O2"):
            path = directory / f"I386-delayed_work-{opt}.ko"
            if not path.is_file() or not kernel.is_file():
                self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
            with self.subTest(optimization=opt):
                base = self.driver_example("Queue and cancel delayed work")
                del base["environment"]["deferred_work"][0]["function"]
                del base["environment"]["import_kinds"]
                cmd = [sys.executable, ROOT / "scripts/prepare_linux_kernel.py", "--neverd", self.cli,
                       "--kernel", kernel, "--driver-layouts", "--import-addresses",
                       "--options", self.write("base.json", base), path]
                config = json.loads(subprocess.check_output(cmd, timeout=60))
                env = config["environment"]
                self.assertEqual(env["deferred_work"][0]["function"], "worker")
                self.assertEqual(env["module_timers"]["size"], 20)
                self.assertEqual(env["import_kinds"]["delayed_work_timer_fn"], "function")
                modules = self.write("module.json", {"modules": [{"id": "demo", "image": str(path)}]})
                cli = self.live(config, modules)
                self.assertEqual(cli.request("start", "run")["result"]["state"], "completed")
                report = cli.request("inspect", "inspect")["result"]["environment_report"]
                self.assertEqual(report["return_value"], "0x2A")
                self.assertEqual(report["module_timers"]["pending"], "0x0")

    def shared_module_examples(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        for isa in ("I386", "X64", "AArch64"):
            kernel = directory / (isa + ("-linked-O2.elf" if isa == "I386" else "-linked.elf"))
            user = directory / (isa + "-shared-user.ko")
            provider = directory / (isa + "-shared-provider.ko")
            if not all(p.is_file() for p in (kernel, user, provider)):
                self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
            with self.subTest(isa=isa):
                env = dict(symbol="init_module", cpu={"backend": "unicorn"},
                           import_kinds={"strlen": "function"},
                           import_data={"shared_data": dict(size=4096, writable=True, bytes_hex="28")})
                path = self.write("inputs.json", {"environment": env})
                cmd = [sys.executable, ROOT / "scripts/prepare_linux_kernel.py",
                       "--neverd", self.cli, "--kernel", kernel, "--options", path,
                       "--module-id", "consumer", "--import-addresses",
                       "--import-provider", "support=" + str(provider), user]
                cfg = json.loads(subprocess.check_output(cmd, timeout=90))
                yield isa, user, provider, cfg, cmd

    def test_prepare_shared_module_imports(self):
        for isa, user, _, cfg, cmd in self.shared_module_examples():
            env = cfg["environment"]
            self.assertEqual(env["module_id"], "consumer")
            self.assertEqual(env["dependency_ids"], ["support"])
            self.assertIs(env["share_imports"], True)
            self.assertEqual(env["import_kinds"], dict(strlen="function", common_marker="opaque",
                                                       user_marker="opaque", provider_marker="opaque"))
            self.assertEqual(list(env["import_data"]), ["shared_data"])
            crc = struct.pack("<I" if isa == "I386" else "<Q", 0x13579bdf) + b"shared_update\0"
            data = user.read_bytes()
            self.assertEqual(data.count(crc), 1)
            bad = self.root / "wrong-version.ko"
            bad.write_bytes(data.replace(crc, b"\x00" + crc[1:]))
            result = subprocess.run(cmd[:-1] + [bad], capture_output=True, timeout=90)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(b"ABI version mismatch: shared_update", result.stderr)

    def test_execute_shared_module_imports(self):
        for _, user, provider, cfg, _ in self.shared_module_examples():
            modules = self.write("modules.json", {"modules": [
                {"id": "consumer", "image": str(user)}, {"id": "support", "image": str(provider)}]})
            cli = self.live(cfg, modules)
            result = cli.request("start", "run")["result"]
            self.assertEqual(result["state"], "completed", result)
            report = cli.request("inspect", "inspect")["result"]["environment_report"]
            self.assertIs(report["share_imports"], True)
            self.assertEqual(report["init_status"], 0)
            self.assertEqual(report["checked_versions"], "0x1")
            self.assertEqual(report["kernel_calls"]["strlen"], "0x2")
            self.assertEqual(len(report["declared_imports"]), 5)

    def test_module_exports_validate_name_value_and_namespace_relocations(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures)
        cmd = [self.cli, "headers", "--module-imports", "--no-debug"]
        for isa in ("I386", "X64", "AArch64"):
            path = directory / (isa + "-shared-provider.ko")
            if not path.is_file():
                self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
            with self.subTest(isa=isa):
                session = self.image_session()
                session.load(directory / (isa + "-shared-user.ko"))
                self.assertEqual([r["value"] for r in session.linux_modinfo["records"]
                                  if r.get("key") == "import_ns"], ["GUEST_SHARED"])
                session.load(path)
                row = session.linux_module_imports
                self.assertEqual(row["exports"], [
                    dict(name="shared_update", addr="0x0", crc=0x13579bdf,
                         namespace="GUEST_SHARED")])
                packed = self.root / (path.name + ".gz")
                packed.write_bytes(gzip.compress(path.read_bytes()))
                self.assertEqual(json.loads(subprocess.check_output(
                    [*cmd, "--json", packed], timeout=45)), row)
                table = subprocess.check_output([*cmd, path], text=True, timeout=45)
                self.assertIn("0x0\t0x13579bdf\tshared_update\tGUEST_SHARED", table)

                # The first symbol has analysis VA zero. A missing relocation
                # must not make a zero placeholder identify that symbol.
                elf = bytearray(path.read_bytes())
                i386 = isa == "I386"
                offset, = struct.unpack_from("<I" if i386 else "<Q", elf, 32 if i386 else 40)
                width, count, strings = struct.unpack_from("<HHH", elf, 46 if i386 else 58)
                layout = "<10I" if i386 else "<II4QIIQQ"
                sections = [struct.unpack_from(layout, elf, offset + i * width)
                            for i in range(count)]

                def name(section):
                    start = sections[strings][4] + section[0]
                    return bytes(elf[start:elf.index(0, start)])

                if not i386:
                    crc, = (i for i, s in enumerate(sections) if name(s) == b"__kcrctab")
                    versions, = (s for s in sections if s[1] == 4 and s[7] == crc)
                    self.assertEqual(elf[sections[crc][4]:sections[crc][4] + 4], bytes(4))
                    if isa == "AArch64":
                        small, = (s for s in session.sections if s["name"] == ".rodata.small")
                        self.assertEqual(session.read(int(small["va"], 0), 2), b"\xde\xfe")
                    # Change the ABS symbol itself, keeping the on-disk CRC
                    # slot, the relocation and the version name intact.
                    symbol = struct.unpack_from("<Q", elf, versions[4] + 8)[0] >> 32
                    table = sections[versions[6]]
                    for value in (0, 0xffffffff, 1 << 32):
                        changed = bytearray(elf)
                        struct.pack_into("<Q", changed, table[4] + symbol * table[9] + 8, value)
                        variant = self.root / f"{isa}-crc-{value}.ko"
                        variant.write_bytes(changed)
                        session.load(variant)
                        decoded = session.linux_module_imports
                        if value > 0xffffffff:
                            self.assertNotIn("exports", decoded)
                        else:
                            self.assertEqual(decoded["exports"][0]["crc"], value)

                index, = (i for i, s in enumerate(sections) if name(s) == b"__ksymtab")
                rel, = (s for s in sections if s[1] in (4, 9) and s[7] == index)
                for i in range(3):
                    changed = bytearray(elf)
                    info = rel[4] + i * rel[9] + (4 if i386 else 8)
                    struct.pack_into("<I" if i386 else "<Q", changed, info, 0)
                    bad = self.root / f"{isa}-unrelocated-{i}.ko"
                    bad.write_bytes(changed)
                    session.load(bad)
                    self.assertNotIn("exports", session.linux_module_imports)
                    self.assertEqual(row["imports"], session.linux_module_imports["imports"])

    def test_static_protocol_fields_match_both_guest_architectures(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        if not (directory / "X64-protocol-O2.ko").exists():
            self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")

        def layout(name, size, *fields):
            members = [dict(name=k, offset=o, size=n) for k, o, n in fields]
            return name, dict(name=name, size=size, members=members)

        types = dict([
            layout("net_proto_family", 24, ("family", 0, 4), ("create", 8, 8), ("owner", 16, 8)),
            layout("p9_trans_module", 104, ("create", 48, 8)),
            layout("can_proto", 24, ("type", 0, 4), ("protocol", 4, 4), ("ops", 8, 8), ("prot", 16, 8)),
            layout("proto_ops", 224, ("family", 0, 4)),
            layout("proto", 448, ("obj_size", 336, 4), ("owner", 384, 8), ("name", 392, 32)),
            layout("packet_type", 104, ("type", 0, 2), ("dev", 8, 8), ("func", 16, 8)),
        ])
        session = self.image_session()
        for isa, arch in (("X64", "x86_64"), ("AArch64", "aarch64")):
            session.load(directory / (isa + "-protocol-O2.ko"))
            tables = dict(symbols=session.symbols, sections=session.sections, relocs=session.relocations)
            self.assertTrue(any(r.get("symbol_type") == 3 and r.get("symbol_section") == ".text"
                                and r.get("symbol_value") == "0x0" for r in tables["relocs"]))
            records = [dict(sock_family="family"), dict(p9_transport="tcp_transport"),
                       dict(p9_transport="fd_transport"), dict(can_proto="raw_table"),
                       dict(proto="datagram", alloc_slab=True), dict(packet_type="packet")]
            prepare_driver_objects(dict(driver_registrations=records), arch, types, tables.__getitem__,
                                   import_addresses=False, read_bytes=session.read)
            self.assertEqual(records, [
                dict(sock_family="family", family=24, create="create_socket"),
                dict(p9_transport="tcp_transport", create="create_tcp"),
                dict(p9_transport="fd_transport", create="create_fd"),
                dict(can_proto="raw_table", socket_type=3, protocol=1, name="CAN_RAW",
                     ops="raw_ops", prot="raw_socket"),
                dict(proto="datagram", alloc_slab=True, name="datagram"),
                dict(packet_type="packet", ethertype=246, receive="receive_frame"),
            ], arch)

    def test_module_catalogue_checks_requested_crcs_before_emitting_json(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        for isa in ("I386", "X64", "AArch64"):
            kernel = directory / (isa + ("-linked-O2.elf" if isa == "I386" else "-linked.elf"))
            consumer = directory / (isa + "-consumer.ko")
            mismatch = directory / (isa + "-mismatch.ko")
            if not all(p.is_file() for p in (kernel, consumer, mismatch)):
                self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
            with self.subTest(isa=isa):
                cmd = [sys.executable, ROOT / "scripts/prepare_linux_modules.py",
                       "--neverd", self.cli, "--kernel", kernel, "--check-symbols"]
                ok = subprocess.run([*cmd, consumer], capture_output=True, text=True, timeout=60)
                self.assertEqual(ok.returncode, 0, ok.stderr)
                self.assertIn("modules=1 symbols=2 crcs=2", ok.stderr)
                self.assertEqual([r["id"] for r in json.loads(ok.stdout)["modules"]],
                                 ["linux.target", "linux.core"])
                bad = subprocess.run([*cmd, mismatch], capture_output=True, text=True, timeout=60)
                self.assertEqual(bad.returncode, 1)
                self.assertEqual(bad.stdout, "")
                self.assertIn("total from vmlinux requires CRC 0x89abcdee, got 0x89abcdef",
                              bad.stderr)
                if isa == "AArch64":
                    wrong = subprocess.run([*cmd, directory / "X64-consumer.ko"],
                                           capture_output=True, text=True, timeout=60)
                    self.assertEqual(wrong.returncode, 1)
                    self.assertEqual(wrong.stdout, "")
                    self.assertIn("do not match the kernel architecture", wrong.stderr)

    def test_linux_module_imports_group_allocated_relocations(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures).resolve()
        if not (directory / "X64-imports-O2.ko").exists():
            self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
        cmd = [self.cli, "headers", "--module-imports"]
        session = self.image_session()
        with self.assertRaisesRegex(NeverDError, "no binary loaded"):
            _ = session.linux_module_imports
        tail = directory / "X64-static_call.ko"
        session.load(tail)
        entry = session.linux_module_imports
        self.assertEqual(entry, json.loads(subprocess.check_output(
            [*cmd, "--no-debug", "--json", tail], timeout=30)))
        self.assertEqual(entry["imports"], [dict(
            name="__SCT__sample", binding="global", kind="unspecified", elf_type=0,
            branches=1, addresses=1, other=0)])
        for isa, arch in (("X64", "x86_64"), ("AArch64", "aarch64")):
            module = directory / (isa + "-imports-O2.ko")
            compressed = self.root / (isa + "-imports.ko.gz")
            compressed.write_bytes(gzip.compress(module.read_bytes(), mtime=0))
            for path in (module, compressed):
                with self.subTest(path=path.name):
                    session.load(path)
                    result = session.linux_module_imports
                    relocs = session.relocations
                    self.assertTrue(relocs)
                    self.assertTrue(all(r["section"] == ".rela" + r["target_section"]
                                        for r in relocs))
                    deferred = [r for r in relocs if r["symbol"] == "deferred_callback"]
                    self.assertTrue(deferred)
                    self.assertTrue(all(r["symbol_type"] == 2 and "symbol_section" not in r
                                        and "symbol_value" not in r for r in deferred))
                    self.assertEqual(json.loads(subprocess.check_output(
                        [self.cli, "relocs", "--json", "--no-debug", path], timeout=30)), relocs)
                    rows = result["imports"]
                    self.assertEqual(result["arch"], arch)
                    self.assertEqual(result["versions"], [])
                    self.assertEqual([r["name"] for r in rows],
                                     ["deferred_callback", "ktime_get", "other_ops", "parameter_ops"])
                    self.assertEqual([(r["kind"], r["elf_type"]) for r in rows],
                                     [("function", 2), ("unspecified", 0),
                                      ("unspecified", 0), ("object", 1)])
                    self.assertEqual([r["branches"] for r in rows], [0, 1, 0, 0])
                    self.assertTrue(all(r["binding"] == "global" and r["addresses"] > 0
                                        and r["other"] == 0 for r in rows))
                    self.assertEqual(result["relocations"],
                                     sum(r["addresses"] + r["branches"] for r in rows))
                    self.assertEqual(json.loads(subprocess.check_output(
                        [*cmd, "--json", path], timeout=30)), result)
                    lines = subprocess.check_output([*cmd, path], timeout=30).decode().splitlines()
                    self.assertEqual(lines, ["Branches\tAddresses\tOther\tBinding\tKind\tName"] + [
                        "{branches}\t{addresses}\t{other}\t{binding}\t{kind}\t{name}".format(**r)
                        for r in rows])
            for tag, crc in (("consumer", 0x89abcdef), ("mismatch", 0x89abcdee)):
                # Matching and mismatched providers are a runtime decision.
                # The query retains the CRC requested by this module.
                versioned = directory / (isa + "-" + tag + ".ko")
                session.load(versioned)
                versions = [dict(name="accumulate", crc=0x12345678),
                            dict(name="total", crc=crc)]
                self.assertEqual(session.linux_module_imports["versions"], versions)
                text = subprocess.check_output([*cmd, versioned], timeout=30).decode()
                self.assertTrue(text.endswith(
                    f"\nVersion CRC\tName\n0x12345678\taccumulate\n0x{crc:08x}\ttotal\n"), text)
            session.load(directory / (isa + "-data-O2.ko"))
            data = session.linux_module_imports["imports"]
            self.assertEqual([r["name"] for r in data], ["flags", "limits"])
            self.assertTrue(all(r["other"] and not r["branches"] for r in data))
            # The sole undefined symbol of the leaf is referenced from .data.
            # Keep its symbol table entry but remove SHF_ALLOC from the target.
            elf = bytearray((directory / (isa + "-leaf.ko")).read_bytes())
            shoff, = struct.unpack_from("<Q", elf, 40)
            width, count, names = struct.unpack_from("<HHH", elf, 58)
            names_off, = struct.unpack_from("<Q", elf, shoff + names * width + 24)
            sections = {}
            for off in range(shoff, shoff + count * width, width):
                name, = struct.unpack_from("<I", elf, off)
                start = names_off + name
                sections[bytes(elf[start:elf.index(0, start)])] = off
            changed = self.root / (isa + "-changed.ko")
            data_flags = sections[b".data"] + 8
            elf[data_flags] &= ~2
            changed.write_bytes(elf)
            session.load(changed)
            self.assertEqual(session.linux_module_imports,
                             {"arch": arch, "imports": [], "relocations": 0,
                              "versions": [dict(name="update_counter", crc=0x2468ace0)]})
            elf[data_flags] |= 2
            rela = sections[b".rela.data"]
            rela_off, = struct.unpack_from("<Q", elf, rela + 24)
            sym_index, = struct.unpack_from("<I", elf, rela_off + 12)
            sym_off, = struct.unpack_from("<Q", elf, sections[b".symtab"] + 24)
            elf[sym_off + 24 * sym_index + 4] = 0x20  # STB_WEAK, STT_NOTYPE
            changed.write_bytes(elf)
            session.load(changed)
            self.assertEqual(session.linux_module_imports["imports"], [
                dict(name="update_counter", binding="weak", kind="unspecified",
                     elf_type=0, branches=0, addresses=1, other=0)])
            versions_at, = struct.unpack_from("<Q", elf, sections[b"__versions"] + 24)
            elf[versions_at + 4] = 1  # Unsigned long outside the CRC32 range.
            changed.write_bytes(elf)
            session.load(changed)
            with self.assertRaisesRegex(NeverDError, "invalid kernel module version record"):
                _ = session.linux_module_imports
            elf[versions_at + 4] = 0
            struct.pack_into("<I", elf, rela + 44, count)
            changed.write_bytes(elf)
            result = subprocess.run([*cmd, "--json", changed], capture_output=True, timeout=30)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(result.stdout)
        session.load(self.image)
        with self.assertRaisesRegex(NeverDError, "no valid Linux module"):
            _ = session.linux_module_imports
        for args in ([self.image], ["--modinfo", module], ["--kernel-config", module]):
            result = subprocess.run([*cmd, *args], capture_output=True, timeout=30)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(result.stdout)

    def test_standalone_btf_module_layout_without_kernel_btf(self):
        _, data = split_btf_pair(standalone=True, base_table=packet_btf())
        module, kernel = self.root / "driver.ko.gz", self.root / "Image"
        module.write_bytes(gzip.compress(data, mtime=0))
        image, _, _ = arm64_config_image(
            b"CONFIG_ARM64=y\nCONFIG_IKCONFIG=y\nCONFIG_ARM64_4K_PAGES=y\nCONFIG_HZ=250\n", b"6.12.0-neverd")
        kernel.write_bytes(image)
        cmd = [sys.executable, ROOT / "scripts/prepare_linux_kernel.py", "--neverd", self.cli,
               "--kernel", kernel, "--sk-buff", "--module-id", "demo"]
        result = subprocess.run([*cmd, module], capture_output=True, timeout=60)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(result.stdout)
        self.assertIn(b"sk_buff", result.stderr)
        env = json.loads(subprocess.check_output([*cmd, "--module-btf", module], timeout=60))["environment"]
        self.assertEqual((env["kernel_page_size"], env["tick_hz"]), (4096, 250))
        self.assertEqual(env["sk_buff_layout"], {
            "size": 232, "len": 112, "data_len": 116, "tail": 188, "end": 192, "head": 200, "data": 208})

    def test_standalone_module_configuration_uses_image_btf(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        fixture = Path(OPTIONS.kernel_fixtures) / "AArch64-skb-O2.ko"
        if not fixture.is_file():
            self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
        module = self.root / "driver.ko.gz"
        module.write_bytes(gzip.compress(fixture.read_bytes(), mtime=0))
        kernel = self.root / "Image"
        text = b"CONFIG_ARM64=y\nCONFIG_IKCONFIG=y\nCONFIG_ARM64_4K_PAGES=y\nCONFIG_HZ=250\n"
        image, _, _ = arm64_config_image(text, b"6.12.0-neverd", btf=packet_btf())
        kernel.write_bytes(image)
        path = self.write("options.json", {"environment": {"symbol": "guest_packet", "arguments": [0]}})
        cmd = [sys.executable, ROOT / "scripts/prepare_linux_kernel.py", "--neverd", self.cli,
               "--kernel", kernel, "--sk-buff", "--options", path, "--module-id", "demo", module]
        cfg = json.loads(subprocess.check_output(cmd, timeout=60))
        self.assertEqual(cfg, {"environment": {
            "module_id": "demo", "kind": "linux-kernel", "arguments": [0], "symbol": "guest_packet",
            "kernel_page_size": 4096, "tick_hz": 250, "sk_buff_layout": {
                "size": 232, "len": 112, "data_len": 116, "tail": 188, "end": 192,
                "head": 200, "data": 208}}})
        both = cmd[:-1] + ["--skb-queue", module]
        expected = dict(cfg["environment"], spinlock_layout="qspinlock")
        self.assertEqual(json.loads(subprocess.check_output(both, timeout=60)),
                         {"environment": expected})
        self.assertEqual(json.loads(subprocess.check_output(
            both[:-1] + ["--wait-queue", module], timeout=60)), {"environment": expected})
        queue = [x for x in both if x != "--sk-buff"]
        del expected["sk_buff_layout"]
        self.assertEqual(json.loads(subprocess.check_output(queue, timeout=60)),
                         {"environment": expected})
        wait = ["--wait-queue" if x == "--skb-queue" else x for x in queue]
        self.assertEqual(json.loads(subprocess.check_output(wait, timeout=60)),
                         {"environment": expected})
        complete = ["--completion" if x == "--wait-queue" else x for x in wait]
        task = {"size": 8192, "bytes_hex": "00" * 28 + "01000000"}
        self.assertEqual(json.loads(subprocess.check_output(
            complete[:-1] + ["--current-task", module], timeout=60)),
            {"environment": dict(expected, current_task=task)})
        image_cmd = [sys.executable, ROOT / "scripts/prepare_linux_kernel.py",
                     "--neverd", self.cli, "--kernel", kernel, "--image-only",
                     "--current-task", "--module-id", "core"]
        self.assertEqual(json.loads(subprocess.check_output(image_cmd, timeout=60)),
                         {"environment": {"module_id": "core", "kind": "linux-kernel",
                                          "current_task": task}})
        imported = self.root / "imports.ko.gz"
        imported.write_bytes(gzip.compress(fixture.with_name("AArch64-imports-O2.ko").read_bytes(),
                                           mtime=0))
        address_cmd = cmd[:6] + ["--import-addresses", "--module-id", "demo"]
        declarations = json.loads(subprocess.check_output(address_cmd + [imported], timeout=60))
        self.assertEqual(declarations["environment"]["import_kinds"], {
            "deferred_callback": "function", "ktime_get": "function",
            "other_ops": "opaque", "parameter_ops": "opaque"})
        data_module = fixture.with_name("AArch64-data-O2.ko")
        error = subprocess.run(address_cmd + [data_module], capture_output=True, timeout=60)
        self.assertEqual(error.returncode, 1)
        self.assertEqual(error.stdout, b"")
        self.assertIn(b"import_data", error.stderr)
        debug, _, _ = arm64_config_image(text, b"6.12.0-neverd", btf=packet_btf(debug_lock=True))
        kernel.write_bytes(debug)
        error = subprocess.run(queue, capture_output=True, timeout=60)
        self.assertEqual(error.returncode, 1)
        self.assertEqual(error.stdout, b"")
        self.assertIn(b"sk_buff_head", error.stderr)
        error = subprocess.run(wait, capture_output=True, timeout=60)
        self.assertEqual(error.returncode, 1)
        self.assertEqual(error.stdout, b"")
        self.assertIn(b"wait_queue_head", error.stderr)
        error = subprocess.run(complete, capture_output=True, timeout=60)
        self.assertEqual(error.returncode, 1)
        self.assertEqual(error.stdout, b"")
        self.assertIn(b"completion", error.stderr)
        for release, message in [(b"6.12.1-neverd", b"vermagic"), (b"6.12.0-neverd", b"sk_buff")]:
            with self.subTest(release=release):
                data, _, _ = arm64_config_image(text, release)
                kernel.write_bytes(data)
                error = subprocess.run(cmd, capture_output=True, timeout=60)
                self.assertEqual(error.returncode, 1)
                self.assertIn(message, error.stderr)
                self.assertEqual(error.stdout, b"")

    def test_kernel_config_is_decoded_from_the_selected_payload_only(self):
        path = self.root / "boot"
        text = (b"# Linux/arm64\nCONFIG_ARM64=y\nCONFIG_IKCONFIG=y\n"
                b"CONFIG_ARM64_16K_PAGES=y\nCONFIG_MODULES=y\nCONFIG_NR_CPUS=256\n"
                b"CONFIG_RSEQ=y\nCONFIG_SCHED_MM_CID=y\n# CONFIG_DEBUG_RSEQ is not set\n"
                b"# CONFIG_RSEQ_SLICE_EXTENSION is not set\n"
                b"# CONFIG_RSEQ_DEBUG_DEFAULT_ENABLE is not set\n"
                b"CONFIG_USB=m\n# CONFIG_KALLSYMS_ALL is not set\n"
                b'CONFIG_LOCALVERSION="test=42"\n')
        release = b"6.6.42-android15-3-fixture"
        banner = b"Linux version " + release + b" (fixture@test) (cc) #1 SMP\n\0"
        identity = {"sysname": "Linux", "machine": "aarch64",
                    "proc_version": banner[:-1].decode(),
                    "android_branch": "android15-6.6", "kmi_version": "6.6-android15-3",
                    "uname": {"nodename": "node", "domainname": "lab",
                              "release": release.decode(), "version": "#1 SMP"}}

        def store(config):
            image, record, uts = arm64_config_image(config, release)
            boot = bytearray(4096)
            boot[:8] = b"ANDROID!"
            body = gzip.compress(image, mtime=0)
            struct.pack_into("<I", boot, 8, len(body))
            struct.pack_into("<I", boot, 20, 1584)
            struct.pack_into("<I", boot, 40, 4)
            path.write_bytes(boot + body + record + uts.replace(b"node", b"fake"))
            return image

        image = store(text)
        cmd = [self.cli, "headers", "--kernel-config"]
        self.assertEqual(subprocess.check_output([*cmd, path], timeout=30), text)
        full = json.loads(subprocess.check_output([*cmd, "--json", path], timeout=30))
        self.assertEqual(full["text"].encode(), text)
        self.assertEqual(full["sha256"], hashlib.sha256(text).hexdigest())
        self.assertEqual(full["gzip_offset"], 264)
        self.assertEqual(full["gzip_size"], len(gzip.compress(text, mtime=0)))
        packed = image[264:264 + full["gzip_size"]]
        self.assertEqual(full["gzip_hex"], packed.hex())
        self.assertEqual(full["gzip_sha256"], hashlib.sha256(packed).hexdigest())
        self.assertEqual(full["option_count"], 13)
        self.assertEqual(full["options"]["CONFIG_USB"], "m")
        self.assertEqual(full["options"]["CONFIG_KALLSYMS_ALL"], "n")
        self.assertEqual(full["options"]["CONFIG_LOCALVERSION"], '"test=42"')
        header = json.loads(subprocess.check_output(
            [self.cli, "headers", "--json", path], timeout=30))
        self.assertEqual(header["linux_identity"], identity)

        session = self.image_session()
        session.load(path)
        self.assertEqual(session.linux_config, full)
        self.assertEqual(session.headers["linux_identity"], identity)
        summary = session.headers["linux_config"]
        self.assertNotIn("text", summary)
        self.assertNotIn("gzip_hex", summary)
        self.assertEqual(summary["gzip_sha256"], full["gzip_sha256"])
        self.assertEqual(summary["sha256"], full["sha256"])
        self.assertEqual(summary["features"]["CONFIG_ARM64_16K_PAGES"], "y")
        self.assertEqual(summary["features"]["CONFIG_NR_CPUS"], "256")
        self.assertEqual(summary["features"]["CONFIG_RSEQ"], "y")
        self.assertEqual(summary["features"]["CONFIG_SCHED_MM_CID"], "y")
        self.assertEqual(summary["features"]["CONFIG_DEBUG_RSEQ"], "n")
        self.assertEqual(summary["features"]["CONFIG_RSEQ_SLICE_EXTENSION"], "n")
        self.assertEqual(summary["features"]["CONFIG_RSEQ_DEBUG_DEFAULT_ENABLE"], "n")
        self.assertNotIn("CONFIG_ARM64_4K_PAGES", summary["features"])

        # The UKI, EFI zboot and decoded Image each have their own offsets.
        body = gzip.compress(image, mtime=0)
        stub = arm64_efi_payload(b".text", bytes(128) + body)
        struct.pack_into("<4sII8x4s", stub, 4, b"zimg", 640, len(body), b"gzip")
        uki = self.root / "unified"
        outer = arm64_efi_payload(b".linux", stub)
        initrd_offset = len(outer)
        initrd = newc("kernel/early", b"IKCFG_STignored")
        directory = Path(OPTIONS.kernel_fixtures) if OPTIONS.kernel_fixtures else None
        leaf = directory / "AArch64-leaf.ko" if directory else None
        if leaf and leaf.is_file():
            initrd += newc("lib/modules/guest_leaf.ko", leaf.read_bytes())
            counter = directory / "AArch64-bridge.ko"
            initrd += newc("lib/modules/guest_consumer.ko", counter.read_bytes())
        initrd = gzip.compress(initrd + newc("TRAILER!!!"), mtime=0)
        stored = (len(initrd) + 511) & ~511
        struct.pack_into("<H", outer, 70, 2)
        struct.pack_into("<8sIIII", outer, 368, b".initrd", len(initrd), 0x10000,
                         stored, initrd_offset)
        uki.write_bytes(outer + initrd.ljust(stored, b"!") + b"IKCFG_STignored")
        session.load(uki)
        self.assertEqual(session.linux_config, full)
        h = json.loads(subprocess.check_output(
            [self.cli, "headers", "--json", uki], timeout=30))
        self.assertEqual(h["linux_identity"], identity)
        self.assertEqual(h["linux_boot"], session.headers["linux_boot"])
        self.assertEqual(h["linux_boot"], {
            "unified_kernel_image": True, "efi_zboot": True, "compression": "gzip",
            "payload_offset": 1152, "payload_size": len(body), "kernel_size": len(image),
            "initrd_offset": initrd_offset, "initrd_size": len(initrd),
            "input_sha256": hashlib.sha256(uki.read_bytes()).hexdigest(),
            "kernel_sha256": hashlib.sha256(image).hexdigest()})
        if leaf and leaf.is_file():
            stage = self.root / "uki-modules"
            catalog = json.loads(subprocess.check_output(
                [sys.executable, ROOT / "scripts/prepare_linux_modules.py",
                 "--neverd", self.cli, "--kernel", uki, "--package", uki,
                 "--stage-dir", stage, "guest_leaf.ko"], timeout=60))
            self.assertEqual([m["id"] for m in catalog["modules"]],
                             ["linux.target", "linux.core", "guest_consumer"])
            for item, original in zip(catalog["modules"], (leaf, uki, counter)):
                self.assertEqual(Path(item["image"]).read_bytes(), original.read_bytes())
        evidence = h["target_profile"]["evidence"]
        self.assertIn("linux.unified-kernel-image", evidence)
        self.assertIn("linux.efi-zboot", evidence)

        for config, reason in ((text.replace(b"ARM64=y", b"X86_64=y"), "architecture"),
                               (text + b"#" * (2 << 20) + b"\n", "oversized")):
            with self.subTest(reason=reason):
                store(config)
                session.load(path)
                self.assertEqual(session.headers["linux_identity"], identity)
                self.assertIn(reason, session.headers["linux_config"]["error"])
                with self.assertRaisesRegex(NeverDError, reason):
                    _ = session.linux_config
                failed = subprocess.run([*cmd, path], capture_output=True, timeout=30)
                self.assertNotEqual(failed.returncode, 0)
                self.assertFalse(failed.stdout)
                self.assertIn(reason, failed.stderr.decode())
        session.load(self.image)
        self.assertNotIn("linux_identity", session.headers)
        self.assertNotIn("linux_config", session.headers)
        with self.assertRaisesRegex(NeverDError, "no embedded Linux IKCONFIG"):
            _ = session.linux_config

    def test_flat_arm64_kernel_spans_reserved_cpu_pages(self):
        image = bytearray(0x8000)
        struct.pack_into("<I", image, 0, 0x14000C10)  # b 0x3040
        struct.pack_into("<QQ", image, 16, len(image), 12)
        image[56:60] = b"ARM\x64"
        struct.pack_into("<II", image, 0x3040, 0xD2800540, 0xD65F03C0)  # mov x0, #42 / ret
        body = gzip.compress(image, mtime=0)
        header = bytearray(4096)
        header[:8] = b"ANDROID!"
        struct.pack_into("<I", header, 8, len(body))
        struct.pack_into("<I", header, 20, 1584)
        struct.pack_into("<I", header, 40, 4)
        boot = self.root / "boot"
        boot.write_bytes(header + body)
        info = json.loads(subprocess.check_output(
            [self.cli, "headers", "--json", boot], timeout=30))
        self.assertEqual(info["linux_arm64_image"], {
            "text_offset": 0, "image_size": len(image), "flags": 12,
            "page_size": 16384, "near_dram_base": False, "endianness": "little"})
        modules = self.write("boot.json", {"modules": [{"id": "core", "image": str(boot)}]})
        for entry in ("0x3040", "0x40003040"):
            with self.subTest(entry=entry):
                cfg = {"environment": {"kind": "linux-kernel", "module_id": "core",
                                       "cpu": {"backend": "unicorn"}, "entry": entry}}
                cli = self.live(cfg, modules)
                self.assertEqual(cli.request("run", "run")["result"]["state"], "completed")
                report = cli.request("inspect", "inspect")["result"]["environment_report"]
                self.assertEqual(report["analysis_base"], "0x0")
                self.assertEqual(report["base"], "0x40000000")
                self.assertEqual(report["entry"], "0x40003040")
                self.assertEqual(report["kernel_page_size"], "0x4000")
                self.assertEqual(report["return_value"], "0x2A")
                cli.request("quit", "quit")
                cli.finish()

    def test_arm64_kernel_adjacent_leaf_names_precede_export_fallback(self):
        # With adjacent complete bodies, the image already publishes both
        # functions. Even when two exports alias the first body, the name
        # selected from its text labels is available to every decompiler.
        for aliases in (False, True):
            with self.subTest(aliases=aliases):
                image, entry, _ = arm64_text_export_image(aliases=aliases)
                payload = self.root / f"adjacent-{int(aliases)}"
                payload.write_bytes(image)
                session = self.image_session()
                session.load(payload)
                self.assertEqual(len(session.exports), 2 if aliases else 1)
                for name, start, size in (("step_result", entry, 12),
                                          ("second_body", entry + 12, 8)):
                    function = session.function_at(start)
                    self.assertIsNotNone(function)
                    self.assertEqual(session.function_by_name(name), function)
                    self.assertEqual((function.name, function.address, function.size),
                                     (name, start, size))
                    for mode in (("decompile",), ("decompile", "--llvm"), ("fast-decompile",)):
                        def inspect(query):
                            return subprocess.check_output(
                                [self.cli, *mode, "--func", query, payload], timeout=60)
                        code = inspect(hex(start))
                        self.assertIn(f"{name}(".encode(), code)
                        self.assertEqual(inspect(name), code)

    def test_arm64_kernel_inspection_accepts_only_verified_text_exports(self):
        image, entry, table = arm64_text_export_image(gap=True)
        payload = self.root / "payload"
        payload.write_bytes(image)
        session = self.image_session()
        session.load(payload)
        count = session.function_count
        self.assertEqual(session.exports, [
            {"addr": f"0x{entry:X}", "name": "step_result", "ordinal": 0}])
        self.assertIsNone(session.function_by_name("step_result"))
        self.assertIsNone(session.function_at(entry))
        self.assertEqual(session.function_count, count)

        def inspect(*args):
            return subprocess.check_output([self.cli, *args, payload], timeout=60)

        def graph(query):
            return json.loads(inspect("cfg", "--func", query, "--json"))

        named = graph("step_result")
        self.assertEqual(int(named["entry"], 16), entry)
        self.assertEqual(named, graph(hex(entry)))
        self.assertEqual(named, graph(f"{entry:X}"))
        self.assertEqual([int(line.partition(":")[0], 16)
                          for node in named["nodes"] for line in node["disasm"]],
                         [entry, entry + 4, entry + 8])
        self.assertIn(b"digraph cfg", inspect("cfg", "--func", "step_result"))
        self.assertIn(b"step_result", inspect("disasm", "--func", "step_result"))
        listing = json.loads(inspect("disasm", "--json", "--func", "step_result"))
        self.assertEqual(int(listing[0]["addr"], 16), entry)
        self.assertEqual(listing[1]["mnemonic"], "add")
        for args in ([], ["--register-flow", "registers"]):
            command = ["disasm", "--json", "--instruction", hex(entry + 4), *args, "--func"]
            by_name = json.loads(inspect(*command, "step_result"))
            self.assertTrue(by_name)
            self.assertEqual(by_name, json.loads(inspect(*command, hex(entry))))
        self.assertEqual(json.loads(inspect("hex", "--addr", "step_result",
                                             "--size", "4", "--json"))["bytes"],
                         image[entry:entry + 4].hex())
        self.assertEqual(json.loads(inspect("xrefs", "--addr", "step_result", "--json")),
                         json.loads(inspect("xrefs", "--addr", hex(entry), "--json")))
        for mode in (("decompile",), ("decompile", "--llvm"), ("fast-decompile",)):
            with self.subTest(mode=mode):
                by_name = inspect(*mode, "--func", "step_result")
                self.assertIn(b"step_result(", by_name)
                self.assertEqual(by_name, inspect(*mode, "--func", hex(entry)))
                self.assertNotIn(b"step_result(", inspect(*mode, "--func", hex(entry + 16)))
        for query in ("last_result", hex(table + 96), hex(entry + 4), "second_body",
                      hex(entry + 16), "STEP_RESULT"):
            with self.subTest(query=query):
                result = subprocess.run([self.cli, "cfg", "--func", query, "--json", payload],
                                        capture_output=True, timeout=60)
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse(result.stdout)
                self.assertIn(b"function not found", result.stderr)

    def test_arm64_kernel_definition_outside_the_export_table(self):
        image, exported, _ = arm64_text_export_image(gap=True)
        entry = exported + 16
        types = btf([0, 13 << 24, 0, 1, 12 << 24, 1], b"\0second_body\0")
        image[0x3a00:0x3a00 + len(types)] = types
        payload = self.root / "trimmed"
        payload.write_bytes(image)
        session = self.image_session()
        session.load(payload)
        self.assertEqual(session.exports, [
            {"addr": f"0x{exported:X}", "name": "step_result", "ordinal": 0}])
        self.assertIsNone(session.function_by_name("second_body"))
        self.assertIsNone(session.function_at(entry))

        def inspect(*args):
            return subprocess.check_output([self.cli, *args, payload], timeout=60)

        name = "second_body"
        graph = json.loads(inspect("cfg", "--json", "--func", name))
        self.assertEqual(int(graph["entry"], 16), entry)
        self.assertEqual(graph, json.loads(inspect("cfg", "--json", "--func", hex(entry))))
        listing = json.loads(inspect("disasm", "--json", "--func", name))
        self.assertEqual(int(listing[0]["addr"], 16), entry)
        self.assertEqual(listing[0]["mnemonic"], "add")
        self.assertEqual(json.loads(inspect("hex", "--addr", name, "--size", "4", "--json"))["bytes"],
                         image[entry:entry + 4].hex())
        self.assertEqual(json.loads(inspect("xrefs", "--addr", name, "--json")),
                         json.loads(inspect("xrefs", "--addr", hex(entry), "--json")))
        for mode in (("decompile",), ("decompile", "--llvm"), ("fast-decompile",)):
            with self.subTest(mode=mode):
                by_name = inspect(*mode, "--func", name)
                self.assertIn(b"second_body(", by_name)
                self.assertEqual(by_name, inspect(*mode, "--func", hex(entry)))
        config = {"environment": {"kind": "linux-kernel", "module_id": "core",
                                  "cpu": {"backend": "unicorn"},
                                  "symbol": name, "arguments": [31]}}
        modules = {"modules": [{"id": "core", "image": str(payload)}]}
        with Execution(config, modules=modules, host=self.api) as guest:
            self.assertEqual(guest.command("run")["state"], "completed")
            report = guest.command("inspect")["environment_report"]
            self.assertEqual(report["return_value"], "0x2A")
        self.assertEqual(payload.read_bytes(), image)

    def test_arm64_kernel_ambiguous_export_keeps_the_address_name(self):
        image, entry, _ = arm64_text_export_image(aliases=True, gap=True)
        payload = self.root / "aliases"
        payload.write_bytes(image)
        session = self.image_session()
        session.load(payload)
        self.assertEqual([(e["name"], int(e["addr"], 16)) for e in session.exports],
                         [("last_result", entry), ("step_result", entry)])
        for mode in (("decompile",), ("decompile", "--llvm"), ("fast-decompile",)):
            with self.subTest(mode=mode):
                output = subprocess.check_output(
                    [self.cli, *mode, "--func", hex(entry), payload], timeout=60)
                self.assertIn(f"sub_{entry:X}(".encode(), output)

    def test_arm64_kernel_relocates_pointers_from_image_evidence(self):
        for layout in ("__rela_", "__pi_rela_", "text", "pc-relative"):
            with self.subTest(layout=layout):
                image, entry, link = arm64_pointer_image(layout)
                payload = self.root / "pointer-image"
                payload.write_bytes(image)
                modules = self.write("kernel.json", {"modules": [
                    {"id": "core", "image": str(payload)}]})
                config = {"environment": {"kind": "linux-kernel", "module_id": "core",
                                          "cpu": {"backend": "unicorn"}, "entry": hex(entry)}}
                cli = self.live(config, modules)
                result = cli.request("run", "run")["result"]
                self.assertEqual(result["state"], "completed", result)
                report = cli.request("inspect", "inspect")["result"]["environment_report"]
                self.assertEqual(int(report["base"], 16), link)
                self.assertEqual(int(report["entry"], 16), link + entry)
                expected = {"text": 2, "pc-relative": 4}.get(layout, 1)
                self.assertEqual(int(report["relocations"], 16), expected)
                self.assertEqual(report["return_value"], "0x2A")
                self.assertEqual(payload.read_bytes(), image)
                cli.request("quit", "quit")
                cli.finish()

    def test_arm64_pc_relative_link_address_requires_independent_evidence(self):
        original, entry, link = arm64_pointer_image("pc-relative")
        payload = self.root / "ambiguous-image"
        modules = self.write("kernel.json", {"modules": [
            {"id": "core", "image": str(payload)}]})
        config = self.write("config.json", {"environment": {
            "kind": "linux-kernel", "module_id": "core",
            "cpu": {"backend": "unicorn"}, "entry": hex(entry)}})
        table = entry + 0x200
        for case, offset, value in [
                ("duplicate text label", table + 64, link + entry),
                ("only one label", table + 64, 0),
                ("misaligned slot", table, link + entry + 33),
                ("slot outside Image", table, link + len(original)),
                ("target outside Image", table + 16, link + len(original) + 8),
                ("multiple aligned bases", 16, len(original) + 0x200000),
                ("stale null pointer", entry + 56, link + entry)]:
            with self.subTest(case=case):
                image = bytearray(original)
                if offset == 16:
                    image.extend(bytes(value - len(image)))
                struct.pack_into("<Q", image, offset, value)
                payload.write_bytes(image)
                result = subprocess.run(
                    [self.cli, "execution", config, "--modules=" + str(modules)],
                    input=b"", capture_output=True, timeout=30)
                self.assertEqual(result.returncode, 1, result)
                self.assertFalse(result.stdout)
                reason = (b"conflicting arm64 relative relocation" if offset == entry + 56
                          else b"invalid arm64 boot relocation table or link address")
                self.assertIn(reason, result.stderr)
                self.assertEqual(payload.read_bytes(), image)

    def test_x86_linux_return_thunk_preserves_both_results(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures)
        modes = (("fast-decompile",), ("decompile",), ("decompile", "--llvm"),
                 ("decompile", "--llvm", "--llvm-opt=O0"))
        for arch in ("I386", "X64"):
            path = directory / (arch + "-return.elf")
            if not path.is_file():
                self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")

            def source(image, mode, symbol="choose_word"):
                return subprocess.check_output(
                    [self.cli, *mode, "--func", symbol, image], timeout=30).lower()

            for mode in modes:
                with self.subTest(arch=arch, mode=mode):
                    code = source(path, mode)
                    self.assertIn(b"0x2a", code)
                    self.assertIn(b"0x25", code)
                    self.assertNotIn(b"__x86_return_thunk(", code)
                    self.assertNotRegex(code, rb"return sub_[0-9a-f]+\(")
                    # CALL must resume at the following result write.
                    self.assertIn(b"0x49", source(path, mode, "call_then_write"))

            original = path.read_bytes()
            body = bytes.fromhex("c390909090cc")
            for before, after in ((body, bytes.fromhex("b84d000000c3")),
                                  (body, bytes.fromhex("c208009090cc")),
                                  (b"__x86_return_thunk", b"__x86_return_thing"),
                                  (b"__ex_table", b"__ex_spare")):
                with self.subTest(arch=arch, replaced=after):
                    self.assertEqual(original.count(before), 1)
                    changed = self.root / "other.elf"
                    changed.write_bytes(original.replace(before, after))
                    # A different callee, RET imm or non-kernel still has
                    # a tail transfer, even when the label looks familiar.
                    self.assertRegex(source(changed, modes[0]),
                                     rb"return (?:sub_[0-9a-f]+|__x86_return_\w+)\(")

    def test_x86_linux_entry_probe_preserves_only_proven_inputs(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        path = Path(OPTIONS.kernel_fixtures) / "X64-return.elf"
        if not path.is_file():
            self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
        original = path.read_bytes()
        padded = b"\x90" * 9 + b"\xe9"
        self.assertEqual(original.count(padded), 1)
        cases = {
            "padded": (original, True),
            "ret": (original.replace(padded, b"\xc3" + padded[1:]), True),
            "writes_edi": (original.replace(padded, b"\x31\xff" + padded[2:]), False),
            "unlisted": (original.replace(b"__start_mcount_loc", b"__start_xcount_loc"), False),
            "different": (original.replace(b"__fentry__", b"__fextra__"), False),
        }
        for label, (body, preserved) in cases.items():
            with self.subTest(label=label):
                image = self.root / (label + ".elf")
                image.write_bytes(body)
                output = subprocess.check_output(
                    [self.cli, "fast-decompile", "--func", "observed_word", image], timeout=30)
                self.assertIn(b"return ", output)
                if preserved:
                    self.assertIn(b"__fentry__(", output)
                    self.assertNotIn(b"__left_by_call", output)
                    self.assertRegex(output, rb"observed_word\([^)]*rdi\)")
                else:
                    self.assertIn(b"__left_by_call", output)

    def test_x86_linux_i386_probe_without_mcount_boundaries(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        path = Path(OPTIONS.kernel_fixtures) / "I386-return.elf"
        if not path.is_file():
            self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
        original = path.read_bytes()
        body = bytes.fromhex("c38d7600")
        self.assertEqual(original.count(body), 1)

        def fast(image, symbol="observed_word"):
            return subprocess.check_output(
                [self.cli, "fast-decompile", "--func", symbol, image], timeout=30)

        code = fast(path)
        self.assertIn(b"__fentry__();", code)
        self.assertIn(b"observed_word(uint32_t eax)", code)
        self.assertIn(b"return eax + 0xb;", code)
        # Without a table, a later call and a non-RET probe supply no proof.
        self.assertIn(b"return __fentry__()", fast(path, "late_probe"))
        for before, after in ((body, bytes.fromhex("31c0c390")),
                              (b"__fentry__", b"__fextra__"),
                              (b"__ex_table", b"__ex_spare")):
            with self.subTest(replacement=after):
                image = self.root / "changed.elf"
                image.write_bytes(original.replace(before, after))
                self.assertNotIn(b"return eax + 0xb;", fast(image))

    def test_i386_linux_unsized_count_keeps_high_input_and_low_result(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        path = Path(OPTIONS.kernel_fixtures) / "I386-return.elf"
        if not path.is_file():
            self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
        for mode in (["fast-decompile"], ["decompile"], ["decompile", "--llvm"],
                     ["decompile", "--llvm", "--llvm-opt=O0"]):
            with self.subTest(mode=mode):
                code = subprocess.check_output([self.cli, *mode, "--func", "join_counts", path],
                                               timeout=30)
                definition = re.search(rb"\bjoin_counts\(([^()]*)\)\s*\{", code)
                self.assertIsNotNone(definition, code)
                self.assertEqual(definition[1].count(b","), 1)
                body = code[definition.end():]
                first, second = ((b"eax", b"edx") if mode == ["fast-decompile"]
                                 else (b"arg0", b"arg1"))
                self.assertEqual(re.findall(rb"__sw_hweight32\((\w+)\)", body), [first, second])
                self.assertNotIn(b"__left_by_call", body)
                self.assertNotIn(b"__builtin_trap", body)

    def test_x86_kernel_scan_keeps_the_old_destination_only_when_needed(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        path = Path(OPTIONS.kernel_fixtures) / "X64-return.elf"
        if not path.is_file():
            self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
        modes = (("fast-decompile",), ("decompile",), ("decompile", "--llvm"),
                 ("decompile", "--llvm", "--llvm-opt=O0"))
        for mode in modes:
            for name in ("scan_large", "scan_above_one", "scan_spilled", "scan_small",
                         "scan_changed", "scan_unrelated"):
                with self.subTest(name=name, mode=mode):
                    code = subprocess.check_output([self.cli, *mode, "--func", name, path],
                                                   timeout=30)
                    signature = code.split(name.encode() + b"(", 1)[1].partition(b")")[0]
                    self.assertIn(b"return ", code)
                    if name in ("scan_spilled", "scan_unrelated"):
                        self.assertNotIn(b"= rax;", code)
                    if name in ("scan_small", "scan_changed", "scan_unrelated"):
                        self.assertIn(b"rcx" if mode[0] == "fast-decompile" else b"arg3",
                                      signature)
                    else:
                        self.assertNotIn(b",", signature)
                        self.assertNotIn(b"__asm__", code)

    def test_x86_kernel_fast_preserves_reads_and_partial_frame_writes(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        path = Path(OPTIONS.kernel_fixtures) / "X64-return.elf"
        if not path.is_file():
            self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")

        def decompile(name):
            code = subprocess.check_output([self.cli, "fast-decompile", "--func", name, path],
                                           timeout=30)
            self.assertIn(b"return ", code)
            return code

        def arguments(name):
            return decompile(name).split(name.encode() + b"(", 1)[1].partition(b")")[0]

        def body(name):
            return decompile(name).partition(b"{")[2]

        self.assertNotIn(b",", arguments("preserve_scratch"))
        for name in ("preserve_read", "preserve_reuse", "preserve_caller"):
            with self.subTest(function=name):
                self.assertIn(b"rdx", arguments(name))
        self.assertNotIn(b"rdi", body("replace_word"))
        partial = body("replace_half")
        self.assertIn(b"= rdi;", partial)
        self.assertIn(b"= rsi;", partial)
        self.assertIn(b"return rdi;", body("read_first"))

    def test_i386_linked_kernel_and_regparm_boundary_values(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures)
        files = [directory / ("I386-linked-" + level + ".elf") for level in ("O0", "O2")]
        if not all(path.is_file() for path in files):
            self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
        command = [sys.executable, ROOT / "scripts/verify_linux_kernel.py",
                   "--neverd", self.cli, "--backend", "unicorn", "--ticks", "--edge-cases", *files]
        result = subprocess.run(command, capture_output=True, timeout=120)
        self.assertEqual(result.returncode, 0, (result.stdout, result.stderr))
        rows = [json.loads(line) for line in result.stdout.splitlines()]
        self.assertEqual([(r["arch"], r["sqrt_cases"], r["return_value"], r["ticks"]["tick_hz"])
                          for r in rows], [("x86", 19, 42, 250)] * 2)
        self.assertEqual([row["ticks"]["nsec_cases"] for row in rows], [7, 7])
        env = json.loads(subprocess.check_output([
            sys.executable, ROOT / "scripts/prepare_linux_kernel.py",
            "--neverd", self.cli, "--kernel", files[0], "--image-only"], timeout=60))
        self.assertEqual(env["environment"], {"kind": "linux-kernel", "module_id": "linux.target"})

    def test_i386_wide_kernel_arguments_and_nested_buffer_call(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        for level in ("O0", "O2"):
            kernel = Path(OPTIONS.kernel_fixtures) / f"I386-linked-{level}.elf"
            if not kernel.is_file():
                self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
            with self.subTest(level=level):
                base = self.write("call.json", {
                    "environment": {"module_id": "core", "cpu": {"backend": "unicorn"},
                                    "symbol": "spill_pair", "return_u64": True,
                                    "arguments": ["0x12345678", "0xffffffff", {"u64": "0x8000000000000005"}, 2]},
                    "run": {"pause_stages": ["loaded"]}})
                prepared = json.loads(subprocess.check_output([
                    sys.executable, ROOT / "scripts/prepare_linux_kernel.py", "--neverd", self.cli,
                    "--kernel", kernel, "--image-only", "--options", base], timeout=60))
                modules = self.write("core.json", {"modules": [{"id": "core", "image": str(kernel)}]})
                with Execution(prepared, modules=modules, host=self.api) as guest:
                    self.assertEqual(guest.command("run")["stage"], "loaded")
                    address = guest.command("lookup", instance_id="core", symbol="pair_buffer")["address"]
                    call = {"entry": address, "abi": "linux_kernel_i386", "return_u64": True,
                            "arguments": [{"value": 41}, {"u64": "0x1234567800000001"}, {"buffer": 0}],
                            "buffers": [{"size": 8}]}
                    guest.command("invoke", invocation=call)
                    result = guest.command("run")["invocation"]
                    self.assertEqual(result["value"], "0xEDCBA987FFFFFFD5")
                    self.assertEqual(result["buffers"][0]["bytes_hex"], "2a00000078563412")
                    guest.command("resume")
                    self.assertEqual(guest.command("run")["state"], "completed")
                    report = guest.command("inspect")["environment_report"]
                    self.assertEqual(report["return_value"], "0x9234567900000002")

    def test_kernel_bit_counts_cover_both_i386_registers_and_wide_words(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures)
        files = [directory / name for name in ("I386-linked-O0.elf", "I386-linked-O2.elf",
                                               "X64-linked.elf", "AArch64-linked.elf")]
        if not all(path.is_file() for path in files):
            self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
        command = [sys.executable, ROOT / "scripts/verify_linux_kernel.py",
                   "--neverd", self.cli, "--backend", "unicorn", "--bit-counts", *files]
        result = subprocess.run(command, capture_output=True, timeout=180)
        self.assertEqual(result.returncode, 0, (result.stdout, result.stderr))
        rows = [json.loads(line) for line in result.stdout.splitlines()]
        self.assertEqual([r["arch"] for r in rows], ["x86", "x86", "x86_64", "aarch64"])
        for row in rows:
            self.assertEqual(row["bit_counts"], {"__sw_hweight32": 37, "__sw_hweight64": 72})

    def test_same_smoke_check_as_distribution_kernels(self):
        if not OPTIONS.kernel_fixtures:
            self.skipTest("kernel fixture directory not configured")
        directory = Path(OPTIONS.kernel_fixtures)
        files = [directory / (name + "-linked.elf") for name in ("X64", "AArch64")]
        if not all(path.is_file() for path in files):
            self.skipTest("build NeverDLinuxKernelFixtures with Clang and ld.lld")
        command = [sys.executable, ROOT / "scripts/verify_linux_kernel.py",
                   "--neverd", self.cli, "--backend", "unicorn",
                   "--ticks", "--edge-cases", "--decompile", *files]
        result = subprocess.run(command, capture_output=True, timeout=90)
        self.assertEqual(result.returncode, 0, (result.stdout, result.stderr))
        rows = [json.loads(line) for line in result.stdout.splitlines()]
        self.assertEqual([row["return_value"] for row in rows], [42, 42])
        self.assertEqual([row["sqrt_cases"] for row in rows], [19, 19])
        for row in rows:
            for field in ("cfg_blocks", "decompile_bytes", "llvm_bytes", "fast-decompile_bytes"):
                self.assertGreater(row[field], 0)
        self.assertEqual([row["ticks"]["tick_hz"] for row in rows], [250, 250])
        self.assertEqual([row["ticks"]["nsec_cases"] for row in rows], [7, 7])
        self.assertEqual([row["sha256"] for row in rows],
                         [hashlib.sha256(path.read_bytes()).hexdigest() for path in files])

        with tempfile.TemporaryDirectory() as tmp:
            alternate = []
            for path in files:
                data = path.read_bytes()
                self.assertIn(b"clock_t_to_jiffies", data)
                image = Path(tmp) / path.name
                image.write_bytes(data.replace(b"clock_t_to_jiffies", b"clock_x_to_jiffies"))
                alternate.append(image)
            result = subprocess.run(command[:-2] + alternate, capture_output=True, timeout=90)
            self.assertEqual(result.returncode, 0, (result.stdout, result.stderr))
            fallback = [json.loads(line)["ticks"] for line in result.stdout.splitlines()]
            self.assertEqual([row["source"] for row in fallback], ["__usecs_to_jiffies"] * 2)
            self.assertEqual([row["tick_hz"] for row in fallback], [250, 250])

    def test_cli_and_direct_sdk_lifecycle_and_memory_results_match(self):
        config = self.config()
        direct = self.direct(config)
        cli = self.live(config)
        for identity, op, fields in [
                ("state", "state", {}),
                ("write", "write", {"address": "0x60000", "bytes_hex": "0080ff01"}),
                ("read", "read", {"address": "0x60000", "size": 4}),
                ("run", "run", {}), ("resume", "resume", {}), ("end", "run", {})]:
            expected, error = self.direct_command(direct, identity, op, **fields)
            self.assertIsNone(error)
            actual = cli.request(identity, op, **fields)
            self.assertEqual(actual, expected)
        cli.request("quit", "quit")
        cli.finish()

    def test_error_diagnostic_matches_sdk_and_keeps_the_workload(self):
        direct = self.direct(self.config())
        _, error = self.direct_command(direct, "bad", "resume")
        cli = self.live()
        actual = cli.request("bad", "resume")
        self.assertFalse(actual["ok"])
        self.assertEqual(actual["error"], error)
        self.assertEqual(cli.request("inspect", "inspect")["result"]["instructions"], "0x0")
        cli.request("quit", "quit")
        cli.finish(2)

    def test_missing_resource_can_be_added_then_supplied_with_its_live_token(self):
        modules = self.write("modules.json", {"modules": []})
        config = self.config("48BB0000050000000000488B0348A3000006000000000090", 0x10017)
        cli = self.live(config, modules)
        event = cli.request("run", "run")["result"]
        self.assertEqual(event["state"], "awaiting_resource")
        before = cli.request("before", "inspect")["result"]["instructions"]
        self.assertTrue(cli.request("add", "module_add", module={"id": "data", "image": "data.elf", "load": "lazy"})["ok"])
        self.assertFalse(cli.request("sources", "modules")["result"]["modules"][0]["prepared"])
        self.assertEqual(cli.request("still", "state")["result"]["state"], "awaiting_resource")
        payload = {"token": event["request"]["token"], "bindings": [self.binding()]}
        self.assertTrue(cli.request("supply", "supply", supply=payload)["ok"])
        self.assertEqual(cli.request("after", "inspect")["result"]["instructions"], before)
        self.assertEqual(cli.request("continue", "run")["result"]["stage"], "stopped")
        self.assertEqual(cli.request("read", "read", address="0x60000", size=8)["result"]["bytes_hex"], "2a00000000000000")
        self.assertTrue(cli.request("instances", "instances")["result"]["instances"][0]["mapped"])
        cli.request("quit", "quit")
        cli.finish()

    def test_configured_lazy_source_prepares_on_access_only(self):
        modules = self.write("modules.json", {"modules": [{"id": "data", "image": "data.elf", "load": "lazy"}]})
        config = self.config("48BB0000050000000000488B0348A3000006000000000090", 0x10017)
        config["bindings"] = [self.binding()]
        cli = self.live(config, modules)
        self.assertFalse(cli.request("before", "modules")["result"]["modules"][0]["prepared"])
        self.assertEqual(cli.request("run", "run")["result"]["reason"], "stage")
        self.assertTrue(cli.request("after", "modules")["result"]["modules"][0]["prepared"])
        cli.request("quit", "quit")
        cli.finish()

    def test_eager_missing_input_can_be_revised_without_restarting(self):
        modules = self.write("modules.json", {"modules": [{"id": "data", "image": "missing.elf", "load": "eager"}]})
        config = self.config("48BB0000050000000000488B0348A3000006000000000090", 0x10017)
        config["bindings"] = [self.binding()]
        cli = self.live(config, modules)
        event = cli.request("run", "run")["result"]
        self.assertEqual(event["request"]["kind"], "declared_module")
        self.assertEqual(cli.request("before", "inspect")["result"]["instructions"], "0x0")
        self.assertTrue(cli.request("revise", "module_revise", module={"id": "data", "image": "data.elf"})["ok"])
        cli.request("supply", "supply", supply={"token": event["request"]["token"], "bindings": [self.binding()]})
        self.assertEqual(cli.request("continue", "run")["result"]["reason"], "stage")
        cli.request("quit", "quit")
        cli.finish()

    def test_arm64_buffer_supplies_a_missing_integer_load_before_retry(self):
        image = bytearray(self.image.read_bytes())
        struct.pack_into("<H", image, 18, 183)  # EM_AARCH64
        self.image.write_bytes(image)
        modules = self.write("modules.json", {"modules": [{"id": "data", "image": "data.elf", "load": "lazy"}]})
        # mov x1, #0x50000; ldr x0, [x1]; mov x2, #0x60000; str x0, [x2]; nop
        config = self.config("A100A0D2200040F9C200A0D2400000F91F2003D5", 0x10010)
        config["environment"]["cpu"].update(architecture="aarch64", contract="software-cpu-v1")
        direct = self.direct(config, modules)
        cli = self.live(config, modules)

        def exercise(command):
            event = command("fault", "run")
            self.assertEqual(event["state"], "awaiting_resource")
            request = event["request"]
            self.assertEqual((request["address"], request["size"], request["access"]), ("0x50000", "0x8", "read"))
            self.assertEqual(event["resource"]["resume_pc"], "0x10004")
            before = command("before", "inspect")["instructions"]
            command("resolve", "supply", supply={"token": request["token"], "bindings": [self.binding()]})
            self.assertEqual(command("after", "inspect")["instructions"], before)
            done = command("retry", "run")
            self.assertEqual(done["stage"], "stopped")
            self.assertEqual(command("value", "read", address="0x60000", size=8)["bytes_hex"], "2a00000000000000")
            # Each independent run must supply its own token.
            self.assertNotEqual(request["token"].pop("owner"), "0x0")
            return event, before, done

        def sdk(identity, op, **fields):
            result, error = self.direct_command(direct, identity, op, **fields)
            self.assertIsNone(error)
            return result["result"]

        expected = exercise(sdk)
        self.assertEqual(exercise(lambda *a, **kw: cli.request(*a, **kw)["result"]), expected)
        with Execution(config, modules=modules, host=self.api) as guest:
            self.assertEqual(exercise(lambda _, op, **kw: guest.command(op, **kw)), expected)
        cli.request("quit", "quit")
        cli.finish()

    def test_i386_buffer_and_regparm_invocations_agree_with_the_sdk(self):
        config = self.config("4890", 0x10001)  # dec eax in 32-bit mode
        env = config["environment"]
        env["cpu"].update(architecture="x86", contract="software-cpu-v1")
        # Store edx through eax. Return edx + ecx + the fourth argument.
        env["regions"][0]["bytes_hex"] = "4890".ljust(512, "0") + "891089D001C803442404C3"
        direct = self.direct(config)
        cli = self.live(config)
        guest = Execution(config, host=self.api)
        self.addCleanup(guest.close)
        call = {"entry": "0x10100", "abi": "linux_kernel_i386",
                "arguments": [{"buffer": 0}, {"value": "0xfffffffe"}, {"value": 2}, {"value": 42}],
                "buffers": [{"size": 4, "capture": True}]}
        for identity, op, fields in (("start", "run", {}), ("queue", "invoke", {"invocation": call}),
                                     ("call", "run", {}), ("resume", "resume", {}), ("end", "run", {})):
            expected, error = self.direct_command(direct, identity, op, **fields)
            self.assertIsNone(error)
            actual = cli.request(identity, op, **fields)
            self.assertTrue(actual["ok"], actual)
            wrapped = guest.command(op, **fields)
            if identity == "call":
                # Each run has its own elapsed time. Compare all deterministic
                # fields, including the instruction and event counts.
                for result in (actual["result"], expected["result"], wrapped):
                    elapsed = result["invocation"].pop("microseconds")
                    self.assertRegex(elapsed, r"^0x[0-9A-F]{1,16}$")
            self.assertEqual(actual, expected)
            self.assertEqual(wrapped, expected["result"])
            if identity == "call":
                event = actual["result"]
                self.assertEqual(event["reason"], "invocation_complete")
                self.assertEqual(event["invocation"]["value"], "0x2A")
                self.assertEqual(event["invocation"]["buffers"][0]["bytes_hex"], "feffffff")
        cli.request("quit", "quit")
        cli.finish()

    def test_i386_buffer_addresses_must_fit_the_guest(self):
        for field in ("entry", "stop_pc", "stack_pointer", "region", "return_pc"):
            with self.subTest(field=field):
                config = self.config()
                env = config["environment"]
                env["cpu"].update(architecture="x86", contract="software-cpu-v1")
                if field == "region":
                    env["regions"][-1].update(address=0xfffff000, size=8192)
                elif field == "return_pc":
                    env["invocation"][field] += 1 << 32
                else:
                    env[field] += 1 << 32
                path = self.write("outside.json", config)
                run = subprocess.run([self.cli, "execution", path], input=b"", capture_output=True,
                                     timeout=30)
                self.assertEqual(run.returncode, 1)
                self.assertEqual(run.stdout, b"")
                self.assertIn(b"buffer", run.stderr)

    def test_invocation_links_guest_buffers_and_dereferences_the_target(self):
        # Load the pointer from the first argument, then return the uint32_t it addresses.
        for arch, abi, width, body in (
                ("x86", "linux_kernel_i386", 4, "8B008B00C3"),
                ("x86_64", "sysv_amd64", 8, "488B078B00C3"),
                ("x86_64", "win64", 8, "488B018B00C3"),
                ("aarch64", "aapcs64", 8, "000040F9000040B9C0035FD6")):
            with self.subTest(abi=abi):
                initial = "1F2003D51F2003D5" if arch == "aarch64" else "9090"
                config = self.config(initial, 0x10000 + len(initial) // 4)
                env = config["environment"]
                env["cpu"].update(architecture=arch, contract="software-cpu-v1")
                env["regions"][0]["bytes_hex"] = initial.ljust(512, "0") + body
                cli = self.live(config)
                self.assertTrue(cli.request("start", "run")["ok"])
                fields = [{"at": width, "buffer": 0, "offset": width},
                          {"at": 0, "buffer": 1, "offset": 4}]
                call = {"entry": "0x10100", "abi": abi, "arguments": [{"buffer": 0}],
                        "buffers": [{"size": width * 2, "pointers": fields},
                                    {"size": 8 + width, "input_hex": "000000002a000000",
                                     "pointers": [{"at": 8, "buffer": 0}]}]}
                queued = cli.request("queue", "invoke", invocation=call)
                self.assertTrue(queued["ok"], queued)
                active = cli.request("active", "inspect")["result"]["invocation"]
                addresses = active["buffer_addresses"]
                self.assertEqual(len(addresses), 2)
                data = cli.request("pointer", "read", address=addresses[0], size=width)["result"]
                self.assertEqual(int.from_bytes(bytes.fromhex(data["bytes_hex"]), "little"),
                                 int(addresses[1], 16) + 4)
                event = cli.request("call", "run")["result"]
                self.assertEqual(event["reason"], "invocation_complete", event)
                self.assertEqual(addresses, [item["address"] for item in event["invocation"]["buffers"]])
                self.assertNotIn("invocation", cli.request("after", "inspect")["result"])
                self.assertEqual(event["invocation"]["value"], "0x2A")
                first, second = event["invocation"]["buffers"]
                a, b = int(first["address"], 16), int(second["address"], 16)
                self.assertEqual(bytes.fromhex(first["bytes_hex"]),
                                 (b + 4).to_bytes(width, "little") + (a + width).to_bytes(width, "little"))
                self.assertEqual(bytes.fromhex(second["bytes_hex"]), bytes.fromhex("000000002a000000") +
                                 a.to_bytes(width, "little"))
                cli.request("quit", "quit")
                cli.finish()

    def test_invalid_pointer_field_keeps_the_stopped_guest_usable(self):
        with Execution(self.config(), host=self.api) as guest:
            guest.command("run")
            call = {"entry": "0x10100", "abi": "win64",
                    "arguments": [{"buffer": 0}, {"value": 40}],
                    "buffers": [{"size": 16, "pointers": [{"at": 9, "buffer": 0}]}]}
            with self.assertRaisesRegex(NeverDError, "pointer field"):
                guest.command("invoke", invocation=call)
            call["buffers"][0]["pointers"][0]["at"] = 8
            guest.command("invoke", invocation=call)
            result = guest.command("run")["invocation"]
            self.assertEqual(result["value"], "0x2A")
            buf, = result["buffers"]
            self.assertEqual(bytes.fromhex(buf["bytes_hex"]),
                             (40).to_bytes(8, "little") + int(buf["address"], 16).to_bytes(8, "little"))

    def test_invocation_captures_exact_binary_output_and_restores_stage(self):
        cli = self.live()
        cli.request("run", "run")
        invocation = {"entry": "0x10100", "abi": "win64", "arguments": [{"buffer": 0}, {"value": 40}], "buffers": [{"size": 8}]}
        for index in range(2):
            self.assertTrue(cli.request("invoke" + str(index), "invoke", invocation=invocation)["ok"])
            event = cli.request("call" + str(index), "run")["result"]
            self.assertEqual(event["reason"], "invocation_complete")
            self.assertEqual(event["stage"], "stopped")
            self.assertEqual(event["invocation"]["value"], "0x2A")
            self.assertEqual(event["invocation"]["buffers"][0]["bytes_hex"], "2800000000000000")
        cli.request("quit", "quit")
        cli.finish()

    def test_running_cpu_accepts_state_and_pause_with_correlated_responses(self):
        config = self.config("EBFE90", 0x10002)
        config["run"].update(instruction_quantum=1000000, actions_per_run=1000000,
                             limits={"instructions": 1000000000, "events": 1000000, "timeout_microseconds": 5000000})
        cli = self.live(config)
        cli.send("long-run", "run")
        deadline = time.monotonic() + 3
        while cli.request("state", "state")["result"]["state"] != "running":
            self.assertLess(time.monotonic(), deadline)
        busy = cli.request("busy", "read", address="0x60000", size=1)
        self.assertFalse(busy["ok"])
        self.assertIn("busy", busy["error"])
        self.assertTrue(cli.request("pause", "pause")["ok"])
        self.assertEqual(cli.receive("long-run")["result"]["reason"], "user_pause")
        cli.request("quit", "quit")
        cli.finish(2)

    def test_eof_requests_pause_and_joins_an_active_run(self):
        config = self.config("EBFE90", 0x10002)
        cli = self.live(config)
        cli.send("run", "run")
        cli.process.stdin.close()
        event = cli.receive("run")["result"]
        self.assertEqual(event["reason"], "user_pause")
        cli.finish()

    def test_guest_failure_is_a_valid_failed_event(self):
        cli = self.live(self.config("0F0B90", 0x10002))
        report = cli.request("fault", "run")
        self.assertTrue(report["ok"])
        self.assertEqual(report["result"]["state"], "failed")
        self.assertEqual(report["result"]["reason"], "guest_failure")
        cli.request("quit", "quit")
        cli.finish()

    def test_duplicate_fields_are_rejected_before_any_guest_effect(self):
        cli = self.live()
        cli.raw(b'{"id":"duplicate","op":"pause","op":"run"}\n')
        report = cli.receive("duplicate")
        self.assertFalse(report["ok"])
        self.assertIn("duplicate", report["error"])
        self.assertEqual(cli.request("inspect", "inspect")["result"]["instructions"], "0x0")
        cli.request("quit", "quit")
        cli.finish(2)

    def test_transport_rejects_nul_and_oversized_lines_then_can_continue(self):
        cli = self.live()
        cli.raw(b'{"id":"nul","op":"run"}\x00suffix\n')
        self.assertFalse(cli.receive()["ok"])
        cli.raw(b"x" * (2097152 + 1) + b"\n")
        self.assertFalse(cli.receive()["ok"])
        self.assertEqual(cli.request("inspect", "inspect")["result"]["instructions"], "0x0")
        cli.request("quit", "quit")
        cli.finish(2)

    def test_unicode_configuration_path_and_request_id(self):
        cli = self.live(name="环境/执行.json")
        self.assertEqual(cli.request("状态-甲", "state")["id"], "状态-甲")
        cli.request("quit", "quit")
        cli.finish()

    def test_relative_incremental_source_requires_an_explicit_resource_origin(self):
        cli = self.live()
        report = cli.request("add", "module_add", module={"id": "data", "image": "data.elf"})
        self.assertFalse(report["ok"])
        self.assertIn("base_directory", report["error"])
        cli.request("quit", "quit")
        cli.finish(2)

    def test_invalid_configuration_has_no_created_or_success_output(self):
        path = self.write("invalid.json", {"environment": {"kind": "unknown"}})
        result = subprocess.run([str(self.cli), "execution", str(path)], capture_output=True, timeout=15)
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stdout, b"")
        self.assertIn(b"unsupported execution environment", result.stderr)

    def test_configuration_nul_is_not_silently_truncated(self):
        path = self.root / "embedded-zero.json"
        path.write_bytes(json.dumps(self.config()).encode() + b"\0suffix")
        result = subprocess.run([str(self.cli), "execution", str(path)], capture_output=True, timeout=15)
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stdout, b"")
        self.assertIn(b"NUL", result.stderr)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--neverd", required=True)
    parser.add_argument("--kernel-fixtures")
    parser.add_argument("--library", required=True)
    OPTIONS, remaining = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *remaining])

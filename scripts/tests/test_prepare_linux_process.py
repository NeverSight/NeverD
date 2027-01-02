"""Test how image observations are combined with explicit workload options."""
import argparse
import gzip
import hashlib
import io
import json
import lzma
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import unittest
from unittest import mock
import zipfile
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import linux_image_zip
import prepare_linux_kernel as kernel_cli
import prepare_linux_process as process_cli
import verify_linux_kernel as verify_cli
from prepare_linux_process import process_options, unique_object
from linux_driver_callbacks import pointer_symbol, prepare_driver_objects
from linux_module_providers import provider_paths
from prepare_linux_kernel import (arm64_task, bitmap_arguments, driver_btf_types, driver_layouts, driver_types,
                                  module_options, per_cpu_template, queue_layout, socket_buffer_layout,
                                  socket_allocator_layout,
                                  driver_object_groups, scoped_driver_types, tty_termios, xarray_roots)
from linux_device_tree import (add_overlay_arguments, device_tree_node, node_properties, parse_tree,
                              read_tree, tree_manifest)
from linux_module_catalogue import DriverAliases, device_bus, of_node


def images(arch="aarch64"):
    identity = {"machine": arch, "sysname": "Linux", "android_branch": "android15-6.6",
                "uname": {"release": "6.6.42-android15-3-test", "version": "#1 SMP",
                          "domainname": "example", "nodename": "phone"}}
    return ({"arch": arch, "target_profile": {"domain": "kernel"},
             "linux_identity": identity, "linux_config": {"features": {"CONFIG_HZ": "300"}}},
            {"arch": arch, "format": "ELF", "target_profile": {"domain": "user"}})


def device_tree(model=b"demo\0", child=b"sensor@a", extra=b"", duplicate=False):
    """A hand-encoded v17 FDT with strings following the structure block."""
    def padded(value):
        return value + bytes(-len(value) % 4)

    names = b"model\0compatible\0gain\0enabled\0status\0security-test\0"

    def prop(key, data, tail=b""):
        return struct.pack(">III", 3, len(data), names.index(key + b"\0")) + padded(data + tail)

    root = struct.pack(">II", 1, 0)
    data = root + prop(b"model", model) + struct.pack(">I", 4)
    data += prop(b"compatible", b"board,v2\0board,v1\0")
    data += struct.pack(">I", 1) + padded(child + b"\0")
    data += prop(b"gain", bytes.fromhex("0000002a12345678"))
    data += prop(b"enabled", b"") * (2 if duplicate else 1)
    # A firmware edit from "disabled" to "okay" can leave this suffix.
    data += prop(b"status", b"okay\0", b"led")
    data += prop(b"security-test", b"value")
    data += struct.pack(">I", 2) + extra + struct.pack(">II", 2, 9)
    header = struct.pack(">10I", 0xd00dfeed, 56 + len(data) + len(names), 56, 56 + len(data),
                         40, 17, 16, 0, len(names), len(data))
    return header + bytes(16) + data + names


def tree_overlay(value=55, target=b"/sensor@a\0"):
    """A path-based DT overlay that modifies a single cell."""
    def node(name):
        return struct.pack(">I", 1) + name + b"\0" + bytes(-(len(name) + 1) % 4)

    names = b"target-path\0gain\0"
    data = node(b"") + node(b"fragment@0")
    data += struct.pack(">III", 3, len(target), 0) + target + bytes(-len(target) % 4)
    data += node(b"__overlay__") + struct.pack(">4I", 3, 4, 12, value)
    data += struct.pack(">4I", 2, 2, 2, 9)
    header = struct.pack(">10I", 0xd00dfeed, 56 + len(data) + len(names), 56, 56 + len(data),
                         40, 17, 16, 0, len(names), len(data))
    return header + bytes(16) + data + names


class PackagedKernelTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.archive = Path(folder.name) / "target.zip"
        with zipfile.ZipFile(self.archive, "x") as package:
            package.writestr("IMAGES/boot.img", b"kernel")
            package.writestr("IMAGES/dtb.img", device_tree())
        self.base = ["--kernel", self.archive, "--kernel-image", "IMAGES/boot.img"]
        self.tree = ["--dtb-image", "IMAGES/dtb.img"]

    def command(self, program, *args, status=0):
        out, err = io.StringIO(), io.StringIO()
        argv = ["tool", "--neverd", sys.executable, *map(str, args)]
        with mock.patch.object(sys, "argv", argv), mock.patch("sys.stdout", out), mock.patch("sys.stderr", err):
            self.assertEqual(program.main(), status, err.getvalue())
        return out.getvalue(), err.getvalue()

    def test_kernel_and_properties_share_the_package_budget(self):
        kernel, guest = images()
        args = [*self.base, *self.tree, "--dt-property", "/proc/device-tree/model", "app"]
        budget = len(b"kernel") + len(device_tree())
        with mock.patch.object(linux_image_zip, "MAX_IMAGE_BYTES", budget - 1):
            out, err = self.command(process_cli, *args, status=1)
            self.assertFalse(out)
            self.assertIn("oversized", err)

        def headers(cli, path, timeout):
            if path == Path("app"):
                return guest
            self.assertEqual(path.read_bytes(), b"kernel")
            return kernel

        with (mock.patch.object(linux_image_zip, "MAX_IMAGE_BYTES", budget),
              mock.patch.object(process_cli, "image_headers", headers)):
            out, _ = self.command(process_cli, *args)
            self.assertEqual(json.loads(out)["linux_files"]["files"][0]["bytes_hex"], b"demo\0".hex())
            again, _ = self.command(process_cli, "--dtb", self.archive, *args)
            self.assertEqual(again, out)

    def test_verifier_identifies_each_package_and_reports_missing_images(self):
        missing = self.archive.parent / "other.zip"
        with zipfile.ZipFile(missing, "x") as package:
            package.writestr("other.img", b"other")
        selected = []

        def check(cli, path, options):
            self.assertEqual(path.read_bytes(), b"kernel")
            selected.append(path)
            return {"image": str(path), "arch": "aarch64"}

        with mock.patch.object(verify_cli, "check_image", check):
            out, _ = self.command(verify_cli, *self.base[2:], missing, self.archive, status=1)
        failure, success = map(json.loads, out.splitlines())
        self.assertIn("missing Android", failure["error"])
        self.assertEqual(failure["image"], str(missing))
        self.assertEqual(failure["kernel_image"], "IMAGES/boot.img")
        self.assertEqual(success, {"image": str(self.archive), "arch": "aarch64",
                                   "kernel_image": "IMAGES/boot.img"})
        self.assertFalse(selected[0].exists())


class KernelSleepTests(unittest.TestCase):
    def guest(self, arch, *, extra=False, offset=False, hz=250, corrupt=False):
        width = 4 if arch == "x86" else 8
        task = 0x3200
        symbols = {"msleep_interruptible": 0x1000, "init_task": task,
                   "current_task": 0x3100}
        report = {"base": "0x3000", "size": "0x1000"}
        if offset:
            report.update(per_cpu_base="0x5000", per_cpu_size="0x20")
            symbols["pcpu_hot"] = 0x20 - width
            symbols["current_task"] = 0x21 - width
        if arch == "aarch64":
            report.update(current_task_base=hex(task), current_task_size="0x4000")
        ticks = {"tick_hz": hz, "entries": {"__msecs_to_jiffies": "0x1010"}}
        flag = 1 if arch == "aarch64" else 4
        self.flags = [b"\x80"]
        self.inputs = []

        def request(op, **kw):
            if op == "lookup":
                address = symbols.get(kw["symbol"])
                return {"found": True, "address": hex(address)} if address else {"found": False}
            if op == "inspect":
                return {"environment_report": report}
            if op == "read":
                if kw["size"] == width:
                    self.assertEqual(kw["address"], hex(0x5020 - width if offset else 0x3100))
                    return {"bytes_hex": task.to_bytes(width, "little").hex()}
                self.assertEqual(kw, {"address": hex(task), "size": 1})
                return {"bytes_hex": self.flags[-1].hex()}
            if op == "write":
                self.assertEqual(kw["address"], hex(task))
                self.flags.append(bytes.fromhex(kw["bytes_hex"]))
                return {}
            if op == "invoke":
                self.invocation = kw["invocation"]
                self.assertEqual(self.invocation["abi"], verify_cli.KERNEL_ABI[arch])
                return {}
            self.assertEqual(op, "run")
            entry = self.invocation["entry"]
            number = int(self.invocation["arguments"][0]["value"], 16)
            if entry == "0x1010":
                value = (number * hz + 999) // 1000
            elif entry == "0x1020":
                value = (number * 1000 + hz - 1) // hz
            else:
                self.assertEqual(entry, "0x1000")
                self.assertEqual(self.flags[-1], bytes([0x80 | flag]))
                self.inputs.append(number)
                value = (((number * hz + 999) // 1000 + extra) * 1000 + hz - 1) // hz
                if corrupt and number == 7:
                    value += 1
            return {"reason": "invocation_complete", "invocation": {"value": hex(value)}}

        return request, ticks, symbols, report

    def test_measure_extra_tick_and_restore_guest_flags(self):
        for arch, source, hz in (("x86", "current_task", 250),
                                 ("x86_64", "pcpu_hot", 1000),
                                 ("aarch64", "sp_el0", 300)):
            for extra in (True, False):
                request, ticks, symbols, _ = self.guest(arch, extra=extra, hz=hz,
                                                        offset=source == "pcpu_hot")
                if hz == 300:
                    symbols["jiffies_to_msecs"] = 0x1020
                result = verify_cli.check_interruptible_sleep(request, arch, ticks)
                self.assertEqual(result["cases"], len(self.inputs))
                self.assertEqual((self.inputs[0], self.inputs[-1]), (0, 0x7fffffff))
                self.assertEqual(result["task_source"], source)
                self.assertIs(result["msleep_extra_tick"], extra)
                self.assertEqual(self.flags[-1], self.flags[0])

    def test_restore_flags_on_different_guest_result(self):
        request, ticks, _, _ = self.guest("x86", corrupt=True)
        with self.assertRaisesRegex(ValueError, r"msleep_interruptible\(7\)"):
            verify_cli.check_interruptible_sleep(request, "x86", ticks)
        self.assertEqual(self.flags, [b"\x80", b"\x84", b"\x80"])

    def test_no_writes_without_confirmed_task_and_helpers(self):
        for error in ("msleep_interruptible", "jiffies_to_msecs", "init_task",
                      "current task", "current_task"):
            arch = "aarch64" if error == "current_task" else "x86_64"
            request, ticks, symbols, report = self.guest(
                arch, hz=300 if error == "jiffies_to_msecs" else 250)
            if error == "current task":
                symbols["init_task"] += 8
            elif error == "current_task":
                report["current_task_size"] = "0x7"
            else:
                symbols.pop(error, None)
            with self.assertRaisesRegex(ValueError, error):
                verify_cli.check_interruptible_sleep(request, arch, ticks)
            self.assertEqual(self.flags, [b"\x80"])


class KernelFormatTests(unittest.TestCase):
    def probe(self, arch, fault=None):
        self.calls = {}
        abi = "linux_kernel_i386_cdecl" if arch == "x86" else verify_cli.KERNEL_ABI[arch]

        def request(op, **kw):
            if op == "lookup":
                return dict(found=True, address={"snprintf": "0x20", "scnprintf": "0x40"}[kw["symbol"]])
            if op == "invoke":
                self.call = kw["invocation"]
                return {}
            self.assertEqual(op, "run")
            call = self.call
            self.assertEqual(call["abi"], abi)
            dest, capacity, fmt, *args = call["arguments"]
            self.assertEqual((dest["buffer"], fmt), (0, {"buffer": 1}))
            for item in call["buffers"]:
                self.assertTrue(item["capture"])
                self.assertEqual(item["size"] * 2, len(item["input_hex"]))
            data, raw, source = [bytes.fromhex(b["input_hex"]) for b in call["buffers"]]
            self.assertEqual(raw[-1], 0)
            self.assertEqual(source, b"Android\0")
            spec = raw[:-1]
            self.calls.setdefault(spec, set()).add(call["entry"])
            if spec == b"ticks=%lu/%d":
                self.assertEqual(int(args[0]["value"], 0), (1 << (32 if arch == "x86" else 64)) - 1)
                text = b"ticks=%d/%d" % (int(args[0]["value"], 0), -2147483648)
            elif spec == b"row=%*.*s %llu %#08x":
                self.assertEqual(args[2], {"buffer": 2})
                text = b"row=%*.*s %d %#08x" % (7, 3, source, int(args[3]["u64"], 0), 42)
            elif spec == b"[%#llx] %lld %c%% %u":
                text = b"[%#x] %d %c%% %u" % (int(args[0]["u64"], 0), int(args[1]["u64"], 0) - (1 << 64),
                                              65, 0xffffffff)
            elif spec.startswith(b"%hhd"):
                text = b"%d %d %+06d/%-4u%03o" % (-2, 65535, 42, 12, 9)
            else:
                self.assertEqual(spec, b"%.*s")
                text = b""
            size, offset = int(capacity["value"], 0), dest["offset"]
            out = bytearray(data)
            prefix = text[:max(0, size - 1)]
            if size:
                out[offset:offset + len(prefix) + 1] = prefix + b"\0"
            if fault == "padding":
                out[offset - 1] ^= 1
            if fault == "source":
                source = source[:-1] + b"x"
            length = len(prefix) if call["entry"] == "0x40" or fault == "length" else len(text)
            return dict(reason="invocation_complete", invocation=dict(value=hex(length),
                        buffers=[dict(bytes_hex=b.hex()) for b in (out, raw, source)]))

        return verify_cli.check_snprintf(request, arch)

    def test_variadic_calls_use_stack_words_on_i386_and_native_slots_on_lp64(self):
        for arch in verify_cli.KERNEL_ABI:
            self.assertEqual(self.probe(arch), dict(snprintf=28, scnprintf=28))
            self.assertEqual(len(self.calls), 5)
            self.assertTrue(all(v == {"0x20", "0x40"} for v in self.calls.values()))

    def test_detects_incorrect_length_and_writes_outside_the_destination(self):
        for fault, message in (("length", "length"), ("source", "sentinel"), ("padding", "sentinel")):
            with self.assertRaisesRegex(ValueError, message):
                self.probe("x86", fault)
        with self.assertRaisesRegex(ValueError, "missing scnprintf"):
            verify_cli.check_snprintf(lambda op, **kw: dict(found=kw["symbol"] == "snprintf", address="0x20"),
                                      "aarch64")


class KernelDMAMaskTests(unittest.TestCase):
    def run_probe(self, arch, *, narrow=False, fault=None):
        width = 4 if arch == "x86" else 8
        layout = {"dma_mask": 8, "coherent_dma_mask": 16, "address_bits": 32 if narrow else 64,
                  "dma_skip_sync_bit": 196, "dma_coherent_bit": 197}
        base = 0x123400 if width == 4 else 0xffff800012340000
        seen = set()

        def request(op, **kw):
            if op == "lookup":
                return {"found": fault != "missing", "address": "0x40" if kw["symbol"] == "dma_set_mask" else "0x80"}
            if op == "run":
                return {"reason": "invocation_complete", "invocation": self.result}
            self.assertEqual(op, "invoke")
            call = kw["invocation"]
            self.assertEqual(call["abi"], verify_cli.KERNEL_ABI[arch])
            self.assertEqual(call["arguments"][0], {"buffer": 0})
            mask = int(call["arguments"][1]["u64" if width == 4 else "value"], 16)
            streaming = call["entry"] == "0x40"
            buf, = call["buffers"]
            raw = bytearray.fromhex(buf["input_hex"])
            missing = "pointers" not in buf
            seen.add((mask, streaming, missing))
            if not missing:
                pointer, = buf["pointers"]
                slot = pointer["offset"]
                self.assertEqual(pointer, {"buffer": 0, "at": 8, "offset": len(raw) - 16})
                raw[8:8 + width] = (base + slot).to_bytes(width, "little")
                at = slot if streaming else 16
                if narrow or fault == "truncate":
                    mask &= 0xffffffff
                raw[at:at + 8] = mask.to_bytes(8, "little")
                if streaming and fault != "sync":
                    raw[24] = (raw[24] & ~16) | ((raw[24] & 32) >> 1)
            if fault == "guard":
                raw[-1] ^= 1
            value = 0xfffffffb if missing and fault != "null" else 0
            self.result = {"value": hex(value), "buffers": [{"bytes_hex": raw.hex(), "address": hex(base)}]}
            return {}

        result = verify_cli.check_dma_masks(request, arch, None, layout)
        self.assertEqual(result["calls"], 30)
        self.assertEqual(len(seen), 30)
        self.assertEqual(result["address_bits"], layout["address_bits"])
        self.assertEqual(result["sync_bit"], 196)
        self.assertEqual(result["layout"], "explicit")

    def test_streaming_coherent_and_null_masks(self):
        for arch in ("x86", "x86_64", "aarch64"):
            with self.subTest(arch=arch):
                self.run_probe(arch)
        self.run_probe("x86", narrow=True)

    def test_rejects_wrong_masks_sync_bit_and_neighbors(self):
        for fault in ("missing", "truncate", "sync", "guard", "null"):
            with self.subTest(fault=fault), self.assertRaises(ValueError):
                self.run_probe("x86_64", fault=fault)
        for raw in ('{"dma_mask":0,"dma_mask":1}', '[]', 'null'):
            with self.assertRaises(ValueError):
                verify_cli.dma_layout_argument(raw)
        with (mock.patch.object(sys, "argv", ["verify", "--dma-layout", "{}", "kernel"]),
              mock.patch("sys.stderr", new_callable=io.StringIO) as err, self.assertRaises(SystemExit)):
            verify_cli.main()
        self.assertIn("--dma-layout requires --dma-masks", err.getvalue())


class KernelDeviceRefTests(unittest.TestCase):
    def run_probe(self, arch, fault=None):
        base = 0x123400 if arch == "x86" else 0xffff800012340000
        seen = set()

        def request(op, **kw):
            if op == "lookup":
                value = "0x40" if kw["symbol"] == "get_device" else "0x80"
                return {"found": fault != "missing", "address": value}
            if op == "run":
                return {"reason": "invocation_complete", "invocation": self.result}
            self.assertEqual(op, "invoke")
            call = kw["invocation"]
            self.assertEqual(call["abi"], verify_cli.KERNEL_ABI[arch])
            get = call["entry"] == "0x40"
            if "buffers" not in call:
                self.assertEqual(call["arguments"], [{"value": "0x0"}])
                self.result = {"value": "0x1" if fault == "null" else "0x0"}
                return {}
            self.assertEqual(call["arguments"], [{"buffer": 0}])
            buf, = call["buffers"]
            raw = bytearray.fromhex(buf["input_hex"])
            self.assertTrue(buf["capture"])
            self.assertEqual(raw[64], 4)
            n = int.from_bytes(raw[60:64], "little")
            seen.add((get, n))
            if not get:
                self.assertGreater(n, 1)
            if fault != ("get" if get else "put"):
                raw[60:64] = (n + (1 if get else -1)).to_bytes(4, "little")
            if fault == "guard":
                raw[59] ^= 1
            self.result = {"value": hex(base + (fault == "ptr")) if get else "0x1",
                           "buffers": [{"bytes_hex": raw.hex(), "address": hex(base)}]}
            return {}

        result = verify_cli.check_device_refs(request, arch, None, [60, 514])
        self.assertEqual(result["calls"], 34)
        self.assertEqual(result["layout"], "explicit")
        self.assertEqual(len(seen), 32)
        self.assertIn((False, 0x7fffffff), seen)

    def test_nonfinal_device_references_and_null_arguments(self):
        for arch in ("x86", "x86_64", "aarch64"):
            with self.subTest(arch=arch):
                self.run_probe(arch)

    def test_rejects_bad_reference_changes_and_overlapping_offsets(self):
        for fault in ("missing", "get", "put", "ptr", "guard", "null"):
            with self.subTest(fault=fault), self.assertRaises(ValueError):
                self.run_probe("x86_64", fault)
        for offsets in ([60], [61, 520], [-4, 0], [60, -1], [60, 511], [0, 524288], [65536, 0]):
            with self.subTest(offsets=offsets), self.assertRaises(ValueError):
                verify_cli.check_device_refs(None, "aarch64", None, offsets)
        with (mock.patch.object(sys, "argv", ["verify", "--device-ref-offsets", "28", "256", "kernel"]),
              mock.patch("sys.stderr", new_callable=io.StringIO) as err, self.assertRaises(SystemExit)):
            verify_cli.main()
        self.assertIn("--device-ref-offsets requires --device-refs", err.getvalue())


class KernelDeviceNameTests(unittest.TestCase):
    def run_probe(self, arch, fault=None, explicit=False):
        width = 4 if arch == "x86" else 8
        offsets = [width * k for k in (3, 1, 4)]
        base = 0x11000 if width == 4 else 0xffff800000010000
        order = ("driver", "bus", "class")
        owners = ("device_driver", "bus_type", "class")
        self.seen = set()

        def field(name, offset, spelling):
            return dict(kind="field", name=name, offset=offset, bitOffset=offset * 8, size=width, type=spelling)

        def record(name, size, members):
            return dict(name=name, size=size, kind="struct", defined=True, origin="btf", members=members)

        records = [record("device", 6 * width, [field(key, offset, f"struct {tag} *")
                                               for key, tag, offset in zip(order, owners, offsets)])]
        records.extend(record(name, 2 * width, [field("name", 0, "const char *")]) for name in owners)

        def request(op, **kw):
            if op == "lookup":
                self.assertEqual(kw, {"instance_id": "core", "symbol": "dev_driver_string"})
                return {"found": fault != "missing", "address": "0x1000"}
            if op == "read":
                self.assertEqual(kw, {"address": "0x8000", "size": 1})
                return {"bytes_hex": "78" if fault == "empty" else "00"}
            if op == "invoke":
                call = kw["invocation"]
                self.assertEqual(call["entry"], "0x1000")
                self.assertEqual(call["abi"], verify_cli.KERNEL_ABI[arch])
                self.assertEqual(call["arguments"], [{"buffer": 0}])
                buffer, = call["buffers"]
                self.assertTrue(buffer["capture"])
                raw = bytearray.fromhex(buffer["input_hex"])
                self.assertEqual(len(raw), buffer["size"])
                for ptr in buffer.get("pointers", []):
                    at = ptr["at"]
                    self.assertEqual(ptr["buffer"], 0)
                    raw[at:at + width] = (base + ptr["offset"]).to_bytes(width, "little")

                def word(at):
                    return int.from_bytes(raw[at:at + width], "little")

                values = []
                for name, at in zip(order, offsets):
                    owner = word(at)
                    address = word(owner - base) if owner else None
                    if address:
                        self.assertEqual(raw[address - base:].split(b"\0")[0], name.encode("ascii"))
                    values.append(address)
                self.seen.add(tuple(values))
                value = next((p for p in values if p is not None), 0x8000)
                if fault == "skip_null" and value == 0:
                    value = next((p for p in values if p), 0)
                if fault == "copy" and value not in (0, 0x8000):
                    value += 1
                if fault == "overwrite":
                    raw[-1] ^= 1
                self.result = {"value": hex(value), "buffers": [{"bytes_hex": raw.hex(), "address": hex(base)}]}
                return {}
            self.assertEqual(op, "run")
            return {"reason": "invocation_complete", "invocation": self.result}

        return verify_cli.check_device_names(request, arch, None if explicit else records,
                                              offsets if explicit else None)

    def test_three_owners_and_pointer_identity_on_every_abi(self):
        for arch in ("x86", "x86_64", "aarch64"):
            for explicit in (False, True):
                with self.subTest(arch=arch, explicit=explicit):
                    result = self.run_probe(arch, explicit=explicit)
                    self.assertEqual(result["calls"], 27)
                    self.assertEqual(len(self.seen), 27)
                    self.assertEqual(result["layout"], "explicit" if explicit else "btf")

    def test_rejects_changed_pointers_and_out_of_range_layouts(self):
        for fault in ("missing", "empty", "skip_null", "copy", "overwrite"):
            with self.subTest(fault=fault), self.assertRaises(ValueError):
                self.run_probe("x86_64", fault=fault)
        for offsets in ([0, 8], [8, 4, 8], [-4, 4, 8], [8, 3, 4], [0, 4, 65536]):
            with self.subTest(offsets=offsets), self.assertRaises(ValueError):
                verify_cli.check_device_names(None, "x86", None, offsets)


class KernelBitmapLogicTests(unittest.TestCase):
    def probe(self, arch, fault=None):
        width = 4 if arch == "x86" else 8
        edits = {"and", "andnot", "or", "xor", "replace", "complement"}
        pending = None

        def request(op, **fields):
            nonlocal pending
            if op == "lookup":
                name = fields["symbol"]
                return {"found": name != fault, "address": name}
            if op == "invoke":
                pending = fields["invocation"]
                self.assertEqual(pending["abi"], verify_cli.KERNEL_ABI[arch])
                return {}
            self.assertEqual(op, "run")
            name = pending["entry"].removeprefix("__bitmap_")
            args = pending["arguments"]
            bits = args[-1]["value"]
            offsets = [arg["offset"] for arg in args[:-1]]
            dst = offsets.pop(0) if name in edits else None
            src = bytes.fromhex(pending["buffers"][0]["input_hex"])
            data = bytearray(src)
            answer = name in ("equal", "or_equal", "subset")
            for i in range(0, bits, 8 * width):
                start = i // 8

                def word(at):
                    return int.from_bytes(src[at + start:at + start + width], "little")

                a, b, c = ([word(at) for at in offsets] + [0, 0])[:3]
                mask = (1 << min(bits - i, 8 * width)) - 1
                if dst is not None:
                    value = {"and": a & b & mask, "andnot": a & ~b & mask, "or": a | b,
                             "xor": a ^ b, "complement": a ^ ((1 << (8 * width)) - 1),
                             "replace": (a & ~c) | (b & c)}[name]
                    data[dst + start:dst + start + width] = value.to_bytes(width, "little")
                    answer |= bool(value)
                elif name == "intersects":
                    answer |= bool(a & b & mask)
                elif name == "subset":
                    answer &= a & b & mask == a & mask
                else:
                    answer &= (a | b) & mask == c & mask if name == "or_equal" else a & mask == b & mask
            if fault == "padding" and name == "or" and bits == 1:
                data[dst + 1] = 0
            if fault == "predicate" and name == "subset":
                answer = not answer
            if fault == "guard":
                data[-1] ^= 1
            return {"reason": "invocation_complete", "invocation": {
                "value": hex(0x5500 | answer), "buffers": [{"bytes_hex": data.hex()}]}}

        return verify_cli.check_bitmap_logic(request, arch)

    def test_uses_guest_word_width_and_captures_all_operands(self):
        for arch in ("x86", "x86_64", "aarch64"):
            with self.subTest(arch=arch):
                result = self.probe(arch)
                self.assertEqual(result, dict(calls=120, word_bits=32 if arch == "x86" else 64))

    def test_reports_the_missing_entry_or_incorrect_result(self):
        for fault, why in [("__bitmap_xor", "missing __bitmap_xor"), ("padding", "__bitmap_or"),
                           ("predicate", "__bitmap_subset"), ("guard", "unexpected bits")]:
            with self.assertRaisesRegex(ValueError, why):
                self.probe("x86_64", fault)


class KernelByteSearchTests(unittest.TestCase):
    def run_probe(self, arch, narrow=True, bcmp=True, fault=None):
        names = ["memchr", "memchr_inv", "memscan", "bcmp"]
        base = 0x12000 if arch == "x86" else 0xffff800000012000

        def request(op, **kw):
            if op == "lookup":
                name = kw["symbol"]
                return {"found": bcmp or name != "bcmp", "address": hex(16 + names.index(name))}
            if op == "invoke":
                self.call = kw["invocation"]
                return {}
            self.assertEqual(op, "run")
            self.assertEqual(self.call["abi"], verify_cli.KERNEL_ABI[arch])
            self.assertEqual(self.call["limits"], {"instructions": 100000, "timeout_microseconds": 10000000})
            name = names[int(self.call["entry"], 16) - 16]
            a, b, c = self.call["arguments"]
            buf, = self.call["buffers"]
            data = bytes.fromhex(buf["input_hex"])
            start, size = a["offset"], c["value"]
            block = data[start:start + size]
            self.assertTrue(buf["capture"])
            self.assertEqual(len(data), buf["size"])
            if name == "bcmp":
                other = data[b["offset"]:b["offset"] + size]
                equal = block == other
                if fault == "zero":
                    equal = block.split(b"\0")[0] == other.split(b"\0")[0]
                result = 0 if equal else 0x81234567
                if arch != "x86":
                    result |= 0xaabbccdd << 32
            else:
                target = b["value"]
                if name != "memscan" or narrow:
                    target &= 0xff
                index = next((i for i, v in enumerate(block)
                              if (v == target) != (name == "memchr_inv")), None)
                if fault == "last" and name == "memchr" and index is not None:
                    index = block.rindex(target)
                if index is None and name == "memscan" and fault != "null":
                    index = size
                result = base + start + index if index is not None else 0
            if fault == "write":
                data = bytes([data[0] ^ 1]) + data[1:]
            captured = {"address": hex(base), "bytes_hex": data.hex()}
            return {"reason": "invocation_complete",
                    "invocation": {"value": hex(result), "buffers": [captured]}}

        return verify_cli.check_byte_search(request, arch)

    def test_compares_binary_ranges_and_identifies_memscan_conversion(self):
        for arch in verify_cli.KERNEL_ABI:
            for narrow in (False, True):
                with self.subTest(arch=arch, narrow=narrow):
                    result = self.run_probe(arch, narrow)
                    self.assertEqual(result["memscan_low_byte"], narrow)
                    self.assertEqual(result["calls"],
                                     {"memchr": 40, "memchr_inv": 40, "memscan": 81, "bcmp": 40})
        self.assertNotIn("bcmp", self.run_probe("aarch64", bcmp=False)["calls"])

    def test_rejects_corrupted_input_wrong_match_and_string_equality(self):
        for fault, reason in (("zero", "bcmp"), ("last", "memchr"), ("null", "memscan"),
                              ("write", "changed its input")):
            with self.assertRaisesRegex(ValueError, reason):
                self.run_probe("x86_64", fault=fault)
        with self.assertRaisesRegex(ValueError, "missing memchr"):
            verify_cli.check_byte_search(lambda *a, **k: {"found": False}, "x86")


class KernelRCUReadTests(unittest.TestCase):
    def guest(self, arch, *, depth=0, special=0, broken=None):
        task, slot = 0x3200, 0x3100
        width = 4 if arch == "x86" else 8
        report = dict(base="0x3000", size="0x1000")
        if arch == "aarch64":
            report.update(current_task_base=hex(task), current_task_size="0x4000")
        symbols = dict(init_task=task, current_task=slot, __rcu_read_lock=0x800, __rcu_read_unlock=0x880)
        self.calls = []

        def request(op, **kw):
            nonlocal depth, special
            if op == "inspect":
                return {"environment_report": report}
            if op == "lookup":
                name = kw["symbol"]
                return {"found": name != broken, "address": hex(symbols[name])}
            if op == "read":
                address = int(kw["address"], 16)
                if address == slot:
                    self.assertEqual(kw["size"], width)
                    return {"bytes_hex": task.to_bytes(width, "little").hex()}
                self.assertEqual(kw["size"], 4)
                value = {task + 16: depth, task + 20: special}[address]
                return {"bytes_hex": value.to_bytes(4, "little").hex()}
            if op == "invoke":
                call = kw["invocation"]
                self.assertEqual(call["abi"], verify_cli.KERNEL_ABI[arch])
                self.assertEqual(call["arguments"], [])
                self.calls.append(call["entry"])
                return {}
            self.assertEqual(op, "run")
            if not (broken == "stuck" and len(self.calls) == 3):
                depth += {"0x800": 1, "0x880": -1}[self.calls[-1]]
            if broken == "pending" and depth == 2:
                special = 1
            return {"reason": "invocation_complete", "invocation": {"value": "0xdeadbeef"}}

        return request

    def test_verifies_each_change_of_the_real_task_not_the_return_register(self):
        members = [dict(name="rcu_read_lock_nesting", type="int32_t", offset=16, bitOffset=128,
                        size=4, kind="field"),
                   dict(name="rcu_read_unlock_special", type="union rcu_special", offset=20,
                        bitOffset=160, size=4, kind="field")]
        records = [dict(name="task_struct", origin="btf", size=512, kind="struct", defined=True,
                        members=members)]
        for arch in ("x86", "x86_64", "aarch64"):
            with self.subTest(arch=arch):
                explicit = arch == "x86"
                result = verify_cli.check_rcu_read(self.guest(arch), arch, None if explicit else records,
                                                   [16, 20] if explicit else None)
                self.assertEqual(result["layout"], "explicit" if explicit else "btf")
                self.assertEqual(result["calls"], 24)
                self.assertEqual(result["task_source"], "sp_el0" if arch == "aarch64" else "current_task")
                self.assertEqual(self.calls, sum((["0x800"] * n + ["0x880"] * n for n in (1, 2, 3, 6)), []))

    def test_rejects_disabled_preemption_before_loading_the_task_layout(self):
        options = argparse.Namespace(backend="unicorn", rcu_read=True, rcu_offsets=None,
                                     shadow_call_stack=False, mount_options=False, byte_search=False, snprintf=False,
                                     device_names=False, device_refs=False, dma_masks=False, bitmap_logic=False)
        with self.assertRaisesRegex(ValueError, "requires CONFIG_PREEMPT_RCU"):
            verify_cli.call("missing", Path("."), options, "aarch64", {"CONFIG_PREEMPT_RCU": "n"})

    def test_stops_before_unlock_with_pending_work_and_rejects_inconsistent_layouts(self):
        for config, count in (({"depth": 1}, 0), ({"special": 1}, 0), ({"broken": "stuck"}, 3),
                              ({"broken": "pending"}, 4), ({"broken": "__rcu_read_unlock"}, 0)):
            with self.subTest(config=config):
                with self.assertRaises(ValueError):
                    verify_cli.check_rcu_read(self.guest("x86", **config), "x86", None, [16, 20])
                self.assertEqual(len(self.calls), count)
        for offsets in ([16, 16], [15, 20], [16, 0xe00]):
            with self.assertRaises(ValueError):
                verify_cli.check_rcu_read(self.guest("x86_64"), "x86_64", None, offsets)
            self.assertEqual(self.calls, [])
        with (mock.patch.object(sys, "argv", ["verify", "--rcu-offsets", "16", "20", "kernel"]),
              mock.patch("sys.stderr", new_callable=io.StringIO) as errors,
              self.assertRaises(SystemExit)):
            verify_cli.main()
        self.assertIn("--rcu-offsets requires --rcu-read", errors.getvalue())


class KernelDecimalTests(unittest.TestCase):
    def test_requires_a_backend_and_the_kernel_formatter(self):
        for flag in ("--decimal", "--shadow-call-stack", "--interruptible-sleep", "--rcu-read",
                     "--byte-search", "--bitmap-logic", "--dma-masks", "--device-refs"):
            with (mock.patch.object(sys, "argv", ["verify", flag, "kernel"]),
                  mock.patch("sys.stderr", new_callable=io.StringIO) as errors,
                  self.assertRaises(SystemExit) as exit_code):
                verify_cli.main()
            self.assertEqual(exit_code.exception.code, 2)
            self.assertIn(flag + " requires --backend", errors.getvalue())
        with self.assertRaisesRegex(ValueError, "missing num_to_str"):
            verify_cli.check_decimal(lambda *a, **kw: {"found": False}, "x86")

    def test_shadow_call_stack_respects_the_kernel_build(self):
        select = verify_cli.use_shadow_call_stack
        disabled = {"CONFIG_SHADOW_CALL_STACK": "n"}
        enabled = {"CONFIG_SHADOW_CALL_STACK": "y"}
        self.assertFalse(select("aarch64", {}, False))
        self.assertFalse(select("aarch64", disabled, False))
        self.assertTrue(select("aarch64", {}, True))
        self.assertTrue(select("aarch64", enabled, False))
        self.assertTrue(select("aarch64", enabled, True))
        with self.assertRaisesRegex(ValueError, "conflicts"):
            select("aarch64", disabled, True)
        for arch in ("x86", "x86_64"):
            self.assertFalse(select(arch, enabled, False))
            with self.assertRaisesRegex(ValueError, "requires arm64"):
                select(arch, {}, True)

    def test_lengths_widths_guards_and_short_buffers(self):
        def request(op, **kw):
            if op == "lookup":
                self.assertEqual(kw, {"instance_id": "core", "symbol": "num_to_str"})
                return {"found": True, "address": "0x2000"}
            if op == "invoke":
                calls.append(kw["invocation"])
                return
            self.assertEqual(op, "run")
            if fault == "stop":
                return {"reason": "timeout"}
            args = calls[-1]
            self.assertEqual((args["abi"], args["entry"]), (abi, "0x2000"))
            dest, capacity, number, width = args["arguments"]
            self.assertEqual(dest["buffer"], 0)
            buf, = args["buffers"]
            self.assertTrue(buf["capture"])
            data = bytearray.fromhex(buf["input_hex"])
            self.assertEqual(len(data), buf["size"])
            text = format(int(number["u64"], 16), f"{width['value']}d").encode()
            start = dest["offset"]
            self.assertGreater(start, 0)
            self.assertLess(start + capacity["value"], len(data))
            if len(text) > capacity["value"]:
                text = b""
                if fault == "short":
                    data[start] = 0
            data[start:start + len(text)] = text
            if fault == "guard":
                data[start - 1] ^= 1
            if fault == "nul":
                data[start + len(text)] = 0
            if fault == "padding" and text.startswith(b" "):
                data[start] = ord("0")
            return {"reason": "invocation_complete",
                    "invocation": {"value": hex(len(text) + (fault == "count")),
                                   "buffers": [{"bytes_hex": data.hex()}]}}

        for arch, abi in (("x86", "linux_kernel_i386"), ("x86_64", "sysv_amd64"),
                          ("aarch64", "aapcs64")):
            calls = []
            fault = None
            with self.subTest(arch=arch):
                self.assertEqual(verify_cli.check_decimal(request, arch), {"num_to_str": 144})
                self.assertEqual(len(calls), 144)
                values = [int(c["arguments"][2]["u64"], 16) for c in calls]
                self.assertEqual(len(set(values)), 24)
                self.assertEqual(values.count((1 << 64) - 1), 6)
                self.assertIn(1 << 32, values)
                self.assertIn(0, values)
            for fault in ("stop", "count", "guard", "nul", "short", "padding"):
                with self.subTest(arch=arch, fault=fault), self.assertRaises(ValueError):
                    verify_cli.check_decimal(request, arch)


class TTYBaudTests(unittest.TestCase):
    def test_requires_a_backend_and_the_kernel_encoder(self):
        with (mock.patch.object(sys, "argv", ["verify", "--tty-baud", "kernel"]),
              mock.patch("sys.stderr", new_callable=io.StringIO) as errors,
              self.assertRaises(SystemExit) as exit_code):
            verify_cli.main()
        self.assertEqual(exit_code.exception.code, 2)
        self.assertIn("--tty-baud requires --backend", errors.getvalue())
        with self.assertRaisesRegex(ValueError, "missing tty_termios_encode_baud_rate"):
            verify_cli.check_tty_baud(lambda *a, **kw: {"found": False}, "x86")

    def test_checks_guest_layout_and_returned_bytes(self):
        def request(op, **kw):
            if op == "lookup":
                self.assertEqual(kw, {"instance_id": "core", "symbol": "tty_termios_encode_baud_rate"})
                return {"found": True, "address": "0x2000"}
            if op == "invoke":
                args = kw["invocation"]
                self.assertEqual((args["abi"], args["entry"]), (abi, "0x2000"))
                self.assertEqual(args["arguments"], [{"buffer": 0, "offset": 8},
                                                     {"value": 0}, {"value": 0}])
                buf, = args["buffers"]
                self.assertTrue(buf["capture"])
                data[:] = bytes.fromhex(buf["input_hex"])
                self.assertEqual((buf["size"], len(data)), (60, 60))
                self.assertEqual(struct.unpack_from("<I", data, 16), (0x4b0,))
                return
            self.assertEqual(op, "run")
            if index is None:
                return {"reason": "timeout"}
            struct.pack_into("<II", data, 44, 0, 0)
            data[index] ^= 1
            return {"reason": "invocation_complete",
                    "invocation": {"buffers": [{"bytes_hex": data.hex()}]}}

        for arch, abi in (("x86", "linux_kernel_i386"), ("x86_64", "sysv_amd64"),
                          ("aarch64", "aapcs64")):
            for index in (None, 7, 8, 16, 43, 44, 48, 52):
                with self.subTest(arch=arch, index=index):
                    data = bytearray()
                    reason = "stopped" if index is None else "wrong ktermios or guard"
                    with self.assertRaisesRegex(ValueError, reason):
                        verify_cli.check_tty_baud(request, arch)


class DeviceTreeTests(unittest.TestCase):
    def test_tree_manifest_tracks_wrapped_offsets_and_root_names(self):
        first, second = device_tree(), tree_overlay()
        rows = tree_manifest(io.BytesIO(first + second))["entries"]
        self.assertEqual([row["kind"] for row in rows], ["base", "overlay"])
        self.assertEqual(rows[0]["model"], "demo")
        self.assertEqual(rows[0]["compatible"], ["board,v2", "board,v1"])
        self.assertEqual(rows[0]["compression"], "none")
        self.assertNotIn("id", rows[0])
        self.assertEqual(rows[1]["offset"], len(first))
        self.assertEqual(rows[1]["fragments"], 1)
        for model, field, expected in ((b"a\xff\0", "model_hex", "61ff00"),
                                       (b"a" * 4097, "model_size", 4097)):
            row = tree_manifest(io.BytesIO(device_tree(model)))["entries"][0]
            self.assertEqual(row[field], expected)
        header = bytearray(2048)
        struct.pack_into("<8s5I", header, 0, b"ANDROID!", 2, 0, 7, 0, 1)
        struct.pack_into("<II", header, 36, 2048, 2)
        struct.pack_into("<IQII", header, 1632, 6, 8192, 1660, len(first + second))
        wrapped = header + bytes(8192) + first + second
        self.assertEqual(tree_manifest(io.BytesIO(wrapped))["entries"],
                         [dict(row, offset=row["offset"] + 10240) for row in rows])
        with self.assertRaisesRegex(ValueError, "DT entry 1"):
            tree_manifest(io.BytesIO(first + tree_overlay(target=b"bad")))

    def test_tree_manifest_preserves_shared_table_ids_and_versioned_metadata(self):
        image = device_tree()
        for version, encoded in ((0, image), (1, gzip.compress(image))):
            header = struct.pack(">8I", 0xd7b7ab1e, 96 + len(encoded), 32, 32, 2, 32, 4096, version)
            entries = b"".join(struct.pack(">8I", len(encoded), 96, i, 42, 0x12, 3, 4, 5)
                               for i in (0x80000000, 0x80000001))
            rows = tree_manifest(io.BytesIO(header + entries + encoded))["entries"]
            self.assertNotIn("shares_payload_with", rows[0])
            self.assertEqual(rows[1]["shares_payload_with"], 0)
            for i, row in enumerate(rows):
                self.assertEqual((row["index"], row["id"], row["rev"]), (i, 0x80000000 + i, 42))
                self.assertEqual(row["table_version"], version)
                self.assertEqual(row["compression"], "gzip" if version else "none")
                self.assertEqual(row.get("flags"), 0x12 if version else None)
                self.assertEqual(row["custom"], [3, 4, 5] if version else [0x12, 3, 4, 5])
                self.assertEqual((row["size"], row["decoded_size"]), (len(encoded), len(image)))

    def test_overlay_selection_preserves_each_container_and_entry_order(self):
        parser = argparse.ArgumentParser(exit_on_error=False)
        add_overlay_arguments(parser)
        self.assertEqual(parser.parse_args([]).overlays, ())
        args = parser.parse_args(["--dtbo", "a", "--dtbo-index", "2", "--dtbo-index", "0",
                                  "--dtbo", "b", "--dtbo", "c", "--dtbo-index", "1"])
        self.assertEqual(args.overlays, ((Path("a"), 2), (Path("a"), 0), (Path("b"), None),
                                         (Path("c"), 1)))
        for argv in (["--dtbo-index", "0"], ["--dtbo", "a", "--dtbo-index", "-1"],
                     ["--dtbo", "a"] * 257):
            with self.assertRaises(argparse.ArgumentError):
                parser.parse_args(argv)

    def test_overlay_validates_base_fragments_and_merged_result(self):
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / "board.dtbo"

            def apply(index=None, base=None):
                return read_tree(io.BytesIO(base or device_tree()), overlays=[(path, index)])

            with self.assertRaisesRegex(ValueError, "pending overlays"):
                apply(base=tree_overlay())
            for invalid in (device_tree(), tree_overlay(target=b"x"), tree_overlay()[:-1]):
                path.write_bytes(invalid)
                with self.assertRaises(ValueError):
                    apply()
            path.write_bytes(tree_overlay() * 2)
            with self.assertRaisesRegex(ValueError, "--dtbo-index"):
                apply()
            with mock.patch("linux_device_tree.shutil.which", return_value=None):
                with self.assertRaisesRegex(ValueError, "fdtoverlay"):
                    apply(0)

            def merge(command, **kwargs):
                self.assertEqual(Path(command[2]).read_bytes(), device_tree())
                self.assertEqual(Path(command[5]).read_bytes(), tree_overlay())
                Path(command[4]).write_bytes(tree_overlay())
                return mock.Mock(returncode=0)

            with (mock.patch("linux_device_tree.shutil.which", return_value="fdtoverlay"),
                  mock.patch("linux_device_tree.subprocess.run", side_effect=merge)):
                with self.assertRaisesRegex(ValueError, "pending overlays"):
                    apply(1)

    @unittest.skipUnless(shutil.which("fdtoverlay"), "requires the optional device tree compiler")
    def test_fdtoverlay_applies_compressed_table_entries_in_the_requested_order(self):
        raw = [zlib.compress(tree_overlay(25)), gzip.compress(tree_overlay(42))]
        offset = 96
        table = struct.pack(">8I", 0xd7b7ab1e, offset + sum(map(len, raw)), 32, 32, 2, 32, 4096, 1)
        for i, entry in enumerate(raw):
            table += struct.pack(">8I", len(entry), offset, 0, 0, i + 1, 0, 0, 0)
            offset += len(entry)
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / "board overlays.img"
            path.write_bytes(table + b"".join(raw))
            for first, second, expected in ((0, 1, 42), (1, 0, 25)):
                tree = read_tree(io.BytesIO(device_tree()), overlays=[(path, first), (path, second)])
                self.assertEqual(tree["/sensor@a"]["gain"], struct.pack(">I", expected))
                self.assertEqual(tree["/sensor@a"]["status"], b"okay\0")
            path.write_bytes(tree_overlay(target=b"/missing\0"))
            with self.assertRaisesRegex(ValueError, "fdtoverlay failed"):
                read_tree(io.BytesIO(device_tree()), overlays=[(path, None)])

    def test_module_node_has_typed_handles_and_raw_values(self):
        tree = parse_tree(device_tree())
        node = device_tree_node(tree, "/sensor@a", device=0x1000, fwnode=0x2000,
                                of_node=0xffff800000000100)
        self.assertEqual(node["device"], "0x1000")
        self.assertEqual(node["fwnode"], "0x2000")
        self.assertEqual(node["of_node"], "0xffff800000000100")
        self.assertEqual(node["properties"]["gain"], "0000002a12345678")
        self.assertEqual(node["properties"]["name"], b"sensor\0".hex())
        self.assertEqual(node["properties"]["enabled"], "")
        for kwargs in ({}, {"device": 0}, {"of_node": -1}, {"fwnode": (1 << 64) - 4095}):
            with self.assertRaisesRegex(ValueError, "guest"):
                device_tree_node(tree, "/", **kwargs)
        with self.assertRaisesRegex(ValueError, "unknown"):
            device_tree_node(tree, "/sensor", device=1)

    def test_arm64_appended_trees_follow_the_complete_gzip_member(self):
        image = bytearray(1 << 17)
        struct.pack_into("<I", image, 0, 0x14000010)
        image[56:60] = b"ARM\x64"
        first, second = device_tree(), device_tree(b"other\0")
        image[128:128 + len(first)] = first
        kernel = gzip.compress(image, compresslevel=0, mtime=0)

        def boot(payload, version):
            if version is None:
                return payload
            header = bytearray(2048)
            struct.pack_into("<8s5I", header, 0, b"ANDROID!", len(payload), 0, len(first), 0, 0)
            struct.pack_into("<II", header, 36, 2048, version)
            if version:
                struct.pack_into("<I", header, 1644, 1648 if version == 1 else 1660)
            return header + payload + bytes(-len(payload) % 2048) + first

        for version in (None, 0, 1):
            payload = kernel + first + second
            with self.subTest(version=version):
                stream = io.BytesIO(boot(payload, version))
                rows = tree_manifest(stream)["entries"]
                start = len(kernel) + (2048 if version is not None else 0)
                self.assertEqual([(r["offset"], r["size"], r["model"]) for r in rows],
                                 [(start, len(first), "demo"), (start + len(first), len(second), "other")])
                self.assertEqual(read_tree(stream, 1)["/"]["model"], b"other\0")
                with self.assertRaises(ValueError):
                    read_tree(stream)
            corrupt = bytearray(kernel)
            corrupt[-8] ^= 1
            for bad in (kernel, kernel + b"x" + first, kernel + first[:-1],
                        kernel + first + b"\0", kernel + kernel + first,
                        corrupt + first, gzip.compress(bytes(image[:56])) + first,
                        gzip.compress(bytes(128)) + first):
                with self.assertRaises(ValueError):
                    tree_manifest(io.BytesIO(boot(bad, version)))
        with self.assertRaises(ValueError):
            tree_manifest(io.BytesIO(boot(kernel + first, 2)))

    def test_arm64_appended_trees_after_lz4_frame_and_legacy_blocks(self):
        try:
            import lz4.block
            import lz4.frame
        except ImportError:
            self.skipTest("requires the optional Python lz4 package")
        tree = device_tree()
        image = bytearray(1 << 17)
        image[56:60] = b"ARM\x64"
        image[64:64 + len(tree)] = tree
        image[65536:] = image[:65536]
        frame = lz4.frame.compress(image, block_linked=True, block_checksum=True,
                                   content_checksum=True)
        legacy = bytearray(b"\x02\x21\x4c\x18")
        for chunk in (image[:64], image[64:]):
            data = lz4.block.compress(chunk, store_size=False)
            legacy += struct.pack("<I", len(data)) + data
        for kernel in (frame, legacy, legacy + bytes(4), legacy + struct.pack("<I", len(image))):
            payload = kernel + tree + tree
            for version in (None, 0, 1):
                with self.subTest(magic=kernel[:4], size=len(kernel), version=version):
                    header = bytearray()
                    if version is not None:
                        header = bytearray(2048)
                        struct.pack_into("<8sI", header, 0, b"ANDROID!", len(payload))
                        struct.pack_into("<II", header, 36, 2048, version)
                        if version:
                            struct.pack_into("<I", header, 1644, 1648)
                    padding = bytes(-len(payload) % 2048) if header else b""
                    stream = io.BytesIO(header + payload + padding)
                    rows = tree_manifest(stream)["entries"]
                    start = len(header) + len(kernel)
                    self.assertEqual([r["offset"] for r in rows], [start, start + len(tree)])
                    self.assertEqual(read_tree(stream, 1), parse_tree(tree))
            for bad in (kernel, kernel + b"x" + tree, kernel + tree[:-1], kernel + tree + b"x"):
                with self.assertRaises(ValueError):
                    tree_manifest(io.BytesIO(bad))
        for at in (4, 5, 14, 20, -1):
            corrupt = bytearray(frame)
            corrupt[at] ^= 1
            with self.assertRaises(ValueError):
                tree_manifest(io.BytesIO(corrupt + tree))
        for bad in (legacy + struct.pack("<I", len(image) - 1), legacy + bytes(8),
                    legacy[:-1], frame[:-4], frame + frame, lz4.frame.compress(bytes(128))):
            with self.assertRaises(ValueError):
                tree_manifest(io.BytesIO(bad + tree))

    def test_android_v2_skips_second_stage_and_recovery_overlay(self):
        raw = device_tree()
        header = bytearray(2048)
        struct.pack_into("<8s5I", header, 0, b"ANDROID!", 2, 0, 7, 0, 1)
        struct.pack_into("<II", header, 36, 2048, 2)
        struct.pack_into("<IQII", header, 1632, 6, 8192, 1660, len(raw))
        image = header + bytes(8192) + raw
        self.assertEqual(read_tree(io.BytesIO(image)), parse_tree(raw))
        with self.assertRaisesRegex(ValueError, "extent"):
            read_tree(io.BytesIO(image[:-1]))
        struct.pack_into("<Q", image, 1636, 6144)
        with self.assertRaisesRegex(ValueError, "offset"):
            read_tree(io.BytesIO(image))

    def test_android_table_aliases_compression_and_invalid_extents(self):
        def table(version, encoded, flags, alias=True):
            head = struct.pack(">8I", 0xd7b7ab1e, 96 + len(encoded), 32, 32, 2, 32, 2048, version)
            first = struct.pack(">8I", len(encoded), 96, 0, 0, flags, 0, 0, 0)
            shift = 0 if alias else 1
            second = struct.pack(">8I", len(encoded) - shift, 96 + shift, 1, 0, flags, 0, 0, 0)
            return io.BytesIO(head + first + second + encoded)

        raw = device_tree()
        compressed = gzip.compress(raw)
        for version, encoded, flags in ((0, raw, 7), (1, raw, 0), (1, zlib.compress(raw), 1),
                                        (1, compressed, 2)):
            stream = table(version, encoded, flags)
            with self.assertRaisesRegex(ValueError, "--dtb-index"):
                read_tree(stream)
            for index in (0, 1):
                self.assertEqual(read_tree(stream, index), parse_tree(raw))
        for stream in (table(2, raw, 0), table(1, raw, 3), table(1, raw, 1),
                       table(0, raw, 0, alias=False), table(1, compressed[:-1], 2),
                       table(1, compressed + b"tail", 2), table(1, compressed, 1)):
            with self.assertRaises(ValueError):
                read_tree(stream, 1)

    def test_raw_dtb_block_padding_is_outside_the_last_tree(self):
        raw = device_tree()
        other = device_tree(b"other\0")
        for count in (1, 2, 256):
            data = raw * (count - 1) + other
            for block in (512, 1024, 2048, 4096, 8192, 16384, 32768, 65536):
                padded = data + bytes(-len(data) % block)
                source = io.BytesIO(padded)
                entries = tree_manifest(source)["entries"]
                self.assertEqual(len(entries), count)
                self.assertEqual(entries[-1]["size"], len(other))
                self.assertEqual(entries[-1]["offset"], len(data) - len(other))
                self.assertEqual(read_tree(source, count - 1), parse_tree(other))
        aligned = raw + bytes(-len(raw) % 4096)
        for bad in (aligned[:-1], aligned[:-1] + b"x", raw + bytes(65536 * 2 - len(raw)),
                    (raw + b"\0" + other).ljust(4096, b"\0"), bytes(4096), raw * 257):
            with self.assertRaises(ValueError):
                read_tree(io.BytesIO(bad), 0)
        # The extent in a boot header must exclude alignment padding.
        aligned = raw + bytes(-len(raw) % 2048)
        header = bytearray(2048)
        struct.pack_into("<8s5I", header, 0, b"ANDROID!", 2, 0, 7, 0, 1)
        struct.pack_into("<II", header, 36, 2048, 2)
        struct.pack_into("<IQII", header, 1632, 6, 8192, 1660, len(aligned))
        with self.assertRaises(ValueError):
            read_tree(io.BytesIO(header + bytes(8192) + aligned))

    def test_selects_a_complete_tree_by_index_and_preserves_property_bytes(self):
        raw = device_tree() + device_tree(b"second\0")
        source = io.BytesIO(raw)
        for index in (None, -1, 2):
            with self.assertRaisesRegex(ValueError, "--dtb-index"):
                read_tree(source, index)
        self.assertEqual(read_tree(source, 0)["/"]["model"], b"demo\0")
        tree = read_tree(source, 1)
        self.assertEqual(set(tree), {"/", "/sensor@a"})
        self.assertEqual(node_properties(tree, "/sensor@a")["name"], b"sensor\0")
        self.assertNotIn("name", tree["/sensor@a"])
        paths = ["/proc/device-tree/model", "/proc/device-tree/compatible",
                 "/sys/firmware/devicetree/base/sensor@a/gain",
                 "/proc/device-tree/sensor@a/enabled", "/proc/device-tree/sensor@a/status"]
        values = [b"second\0", b"board,v2\0board,v1\0", bytes.fromhex("0000002a12345678"),
                  b"", b"okay\0"]
        for arch in ("x86_64", "aarch64"):
            result = process_options(*images(arch), {}, tree=tree, dt_properties=paths)
            files = result["linux_files"]["files"]
            self.assertEqual(files, [{"path": p, "bytes_hex": v.hex()}
                                     for p, v in zip(paths, values)])
            with self.assertRaisesRegex(ValueError, "already declared"):
                process_options(*images(arch), result, tree=tree, dt_properties=paths)

    def test_invalid_node_extent_name_offset_and_property_order(self):
        valid = device_tree()
        for length in range(len(valid)):
            with self.assertRaises(ValueError):
                parse_tree(valid[:length])
        for offset, value in ((0, 0), (4, 0xfffffff0), (8, 55), (12, 68), (16, 48),
                              (20, 16), (24, 17), (32, 0xffffffff), (36, 0xfffffff0),
                              (52, 1), (56, 2), (64, 7), (68, 0xffffffff), (72, 0xffffffff)):
            raw = bytearray(valid)
            struct.pack_into(">I", raw, offset, value)
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                parse_tree(bytes(raw))
        for raw in (device_tree(child=b".."), device_tree(child=b"nested/path"),
                    device_tree(child=b"__overlay__"), device_tree(duplicate=True),
                    device_tree(extra=struct.pack(">III", 3, 0, 0)), valid + b"x"):
            with self.assertRaises(ValueError):
                read_tree(io.BytesIO(raw))
        with self.assertRaises(ValueError):
            read_tree(io.BytesIO(valid + valid[:-1]), 0)

    def test_only_explicit_unambiguous_properties_are_exposed(self):
        tree = parse_tree(device_tree())
        model = "/proc/device-tree/model"
        for paths in ([], [model, model], ["/etc/model"], ["/proc/device-tree//model"],
                      ["/proc/device-tree/sensor@a/security-test"], ["/proc/device-tree/missing"],
                      ["/proc/device-tree/sensor@a"], ["/proc/device-tree/../model"]):
            with self.subTest(paths=paths), self.assertRaises(ValueError):
                process_options(*images(), {}, tree=tree, dt_properties=paths)
        with self.assertRaises(ValueError):
            process_options(*images(), {}, dt_properties=[model])
        for key in ("CONFIG_OF", "CONFIG_OF_FLATTREE", "CONFIG_OF_KOBJ", "CONFIG_SYSFS",
                    "CONFIG_PROC_FS"):
            kernel, guest = images()
            kernel["linux_config"]["features"][key] = "n"
            with self.assertRaisesRegex(ValueError, "disables"):
                process_options(kernel, guest, {}, tree=tree, dt_properties=[model])


class DriverAliasTests(unittest.TestCase):
    def test_modaliases_preserve_order_unit_names_device_types_and_status(self):
        tree = parse_tree(device_tree())
        item = of_node(tree, "/")
        self.assertEqual(item["modalias"], "of:NT(null)Cboard,v2Cboard,v1")
        self.assertTrue(item["available"])
        tree["/sensor@a"].update({"name": b"other\0", "device_type": b"spi\0",
                                  "compatible": b"vendor,a b\0vendor,b\0"})
        for status in ("ok", "okay", "disabled", "reserved", "fail", "OK"):
            tree["/sensor@a"]["status"] = status.encode() + b"\0"
            item = of_node(tree, "/sensor@a")
            self.assertEqual(item["modalias"], "of:NsensorTspiCvendor,a_bCvendor,b")
            self.assertEqual(item["available"], status in ("ok", "okay"))

    def test_formatted_aliases_retain_ambiguous_providers(self):
        aliases = DriverAliases()
        aliases.load_index(io.BytesIO(
            b"# generated\nalias platform:demo x\n"
            b"alias of:N*T*Cboard,v2C* first-chip\n"
            b"alias of:N*T*Cboard,v1 first_chip\n"
            b"alias of:Nsens?rT*Cboard,v1 second\n"
            b"alias of:N*Tspi*Cboard,v1 not-a-match\n"))
        found = aliases.match("of:NsensorT(null)Cboard,v2Cboard,v1")
        self.assertEqual(found, [
            {"name": "first_chip", "aliases": ["of:N*T*Cboard,v1", "of:N*T*Cboard,v2C*"]},
            {"name": "second", "aliases": ["of:Nsens?rT*Cboard,v1"]}])
        self.assertEqual(aliases.match("of:NxT(null)Cboard,v11"), [])

    def test_match_exact_tokens_and_kmod_name_normalization(self):
        aliases = DriverAliases()
        aliases.add("a-b", "of:N*T*Cacme,high-temp")
        aliases.add("c", "of:N*T*Cacme,high-tempC*")
        aliases.add("d", "of:N*T*Cvendor,caseCOne")
        for key, name in (("acme,high_temp", "a_b"), ("acme,high-tempCother", "c"),
                          ("vendor,caseCOne", "d")):
            self.assertEqual([c["name"] for c in aliases.match("of:NxT(null)C" + key)], [name])

    def test_device_alias_ranges_and_firmware_keep_the_original_patterns(self):
        key = "usb:v1234p00ABd020Bdc01"
        aliases = DriverAliases([device_bus(key), "i2c"])
        patterns = ["usb:v1234p00ABd0[1-3]0[0-9A-E]dc*", "usb:v1234p00ABd020?dc*"]
        aliases.load_module("driver.ko", [
            {"key": "name", "value": "demo-chip"}, {"key": "firmware", "value": "vendor/blob"},
            *({"key": "alias", "value": p} for p in patterns + ["i2c:demo-chip", "pci:v00*"])])
        self.assertEqual(aliases.match(key), [{"name": "demo_chip", "image": "driver.ko",
                                               "firmware": ["vendor/blob"], "aliases": sorted(patterns)}])
        self.assertEqual(aliases.match("i2c:demo_chip")[0]["name"], "demo_chip")
        self.assertEqual(aliases.match("usb:v1234p00ABd040Bdc01"), [])
        self.assertEqual(aliases.match("usb:v1234p00abd020Bdc01"), [])
        self.assertEqual(aliases.match("pci:v00"), [])

    def test_builtin_metadata_keeps_aliases_without_a_file_or_a_module_image(self):
        index = DriverAliases(("of", "platform"), requests=True)
        stream = io.BytesIO(b"\0usb-plat.alias=platform:demo-hcd\0usb_plat.author=Ana \xc3\xa9\0"
                            b"usb_plat.file=drivers/usb/platform\0usb-plat.file=drivers/usb/platform\0"
                            b"usb_plat.alias=of:N*T*Cvendor,usb*\0usb_plat.firmware=usb/a=b\0"
                            b"core.alias=platform:demo-*\0\0debugfs.alias=fs-debugfs\0"
                            b"other.description=no file field\0")
        builtins = index.load_builtin(stream)
        self.assertEqual(builtins["usb_plat"], {"builtin": True, "module_files": ["drivers/usb/platform"],
                                                "firmware": ["usb/a=b"]})
        self.assertEqual(index.match("platform:demo_hcd"),
                         [{"name": "core", "aliases": ["platform:demo-*"]},
                          {"name": "usb_plat", "aliases": ["platform:demo-hcd"]}])
        self.assertEqual(index.match("of:NusbTcontrollerCvendor,usb2")[0]["name"], "usb_plat")
        self.assertEqual(index.match_request("fs-debugfs", builtins),
                         [{"name": "debugfs", "aliases": ["fs-debugfs"]}])
        self.assertEqual(index.match_request("other", builtins),
                         [{"name": "other", "aliases": [], "by_name": True}])
        self.assertEqual(builtins["debugfs"]["module_files"], [])

    def test_builtin_metadata_requires_bounded_prefixed_records(self):
        for invalid in (b"", b"\0\0", b"x.alias=usb:a", b"alias=usb:a\0", b".alias=usb:a\0",
                        b"name.field\0", b"driver..alias=usb:a\0", b"a/b.file=x\0",
                        b"x.alias=\xff\0", b"x.firmware=a\nb\0", b"x.file=\0",
                        b"x.description=" + b"a" * 65536 + b"\0"):
            with self.subTest(invalid=invalid[:24]), self.assertRaisesRegex(ValueError, "modules.builtin.modinfo"):
                DriverAliases().load_builtin(io.BytesIO(invalid))
        with mock.patch("linux_module_catalogue.MAX_INDEX", 8), self.assertRaisesRegex(ValueError, "size limit"):
            DriverAliases().load_builtin(io.BytesIO(b"x.file=abc\0"))
        with mock.patch("linux_module_catalogue.MAX_PATTERNS", 1), self.assertRaisesRegex(ValueError, "record limit"):
            DriverAliases().load_builtin(io.BytesIO(b"x.description=y\0" * 5))

    def test_device_alias_prefix_keeps_long_patterns_and_ambiguous_matches(self):
        prefix = "hid:" + "A" * 80
        aliases = DriverAliases(["hid", "acpi"])
        aliases.add("a-b", prefix + "*")
        aliases.add("a_b", prefix + "F")
        aliases.add("z", prefix + "[EF]")
        aliases.add("dev", "acpi*:ABCD0001:*")
        self.assertEqual(aliases.match(prefix + "F"), [
            {"name": "a_b", "aliases": [prefix + "*", prefix + "F"]},
            {"name": "z", "aliases": [prefix + "[EF]"]}])
        self.assertEqual(aliases.match("acpi:ABCD0001:")[0]["name"], "dev")

    def test_depmod_preserves_embedded_spaces_in_board_aliases(self):
        key = "platform: mt8365-mt6357"
        stream = b"alias board soc card unrelated\nalias platform: mt8365_mt6357 board_audio\n"
        aliases = DriverAliases([device_bus(key)])
        aliases.load_index(io.BytesIO(stream))
        self.assertEqual(aliases.match(key), [{"name": "board_audio", "aliases": ["platform: mt8365_mt6357"]}])
        self.assertEqual(aliases.match("platform:mt8365_mt6357"), [])
        DriverAliases().load_index(io.BytesIO(stream))

    def test_device_alias_rejects_nonliteral_queries_and_malformed_patterns(self):
        for key in ("pci", ":v0000", "usb:", "pci:v*", "i2c:?", "hid:a[bc]", "a:b\n", "spi:" + "s" * 4096):
            with self.assertRaisesRegex(ValueError, "literal device"):
                device_bus(key)
        for pattern in ("usb:[1", "usb:[9-0]", "usb:a]", "usb:[]", "usb:[[:digit:]]", "usb:x\\*"):
            with self.assertRaises(ValueError):
                DriverAliases(["usb"]).add("demo", pattern)

    def test_bad_of_properties_and_alias_records_fail_closed(self):
        for key, value in (("device_type", b"two\0types\0"), ("status", b"bad"),
                           ("compatible", b"x\0\0"), ("compatible", b"\x01\0")):
            with self.assertRaises(ValueError):
                of_node({"/": {key: value}}, "/")
        for data in (b"alias of:Nx", b"alias of:N* ../a", b"alias of:N* x\0",
                     b"alias of:N[0-9] a", b"not-an-index"):
            with self.assertRaises(ValueError):
                DriverAliases().load_index(io.BytesIO(data))
        with self.assertRaises(ValueError):
            DriverAliases().load_module("a.ko", [{"key": "alias", "value": "of:N*"}])


class CPUTopologyTests(unittest.TestCase):
    def setUp(self):
        self.topology = dict(current=2, node=1, nr_cpu_ids=12, mask_bytes=8,
                             configured=9, affinity=[2, 8], possible="0-4,6,8-10",
                             present="0-3,6,8-10", online="0,1-2,6,8,9\n",
                             kernel_max=63)

    def files(self, result):
        return {item["path"]: bytes.fromhex(item["bytes_hex"])
                for item in result["linux_files"]["files"]}

    def test_task_placement_and_system_masks_are_distinct(self):
        for arch in ("x86_64", "aarch64"):
            kernel, guest = images(arch)
            kernel["linux_config"]["features"].update(CONFIG_SMP="y", CONFIG_NR_CPUS="64")
            result = process_options(kernel, guest, {}, topology=self.topology)
            self.assertEqual(result["linux_kernel"]["cpu"], {
                "current": 2, "node": 1, "nr_cpu_ids": 12, "mask_bytes": 8,
                "configured": 9, "online": 6, "affinity": [2, 8],
            })
            prefix = "/sys/devices/system/cpu/"
            self.assertEqual(self.files(result), {
                prefix + "possible": b"0-4,6,8-10\n", prefix + "present": b"0-3,6,8-10\n",
                prefix + "online": b"0-2,6,8-9\n", prefix + "offline": b"3-4,10\n",
                prefix + "kernel_max": b"63\n",
            })
            without_max = {k: v for k, v in self.topology.items() if k != "kernel_max"}
            self.assertEqual(process_options(kernel, guest, {}, topology=without_max), result)
            with self.assertRaisesRegex(ValueError, "already declared"):
                process_options(kernel, guest, result, topology=self.topology)
            with self.assertRaisesRegex(ValueError, "conflicts"):
                process_options(kernel, guest, {"linux_kernel": {"cpu": {}}},
                                topology=self.topology)

    def test_affinity_changes_require_an_explicit_active_cpuset(self):
        valid = [{"cpu": 8, "node": 2}, {"cpu": 2, "node": 1}, {"cpu": 6, "node": 0}]
        for arch in ("x86_64", "aarch64"):
            kernel, guest = images(arch)
            raw = dict(self.topology, allowed_cpus=valid)
            result = process_options(kernel, guest, {}, topology=raw)
            self.assertEqual(result["linux_kernel"]["cpu"]["allowed_cpus"], valid)
            self.assertIsNot(result["linux_kernel"]["cpu"]["allowed_cpus"][0], valid[0])
            legacy = process_options(kernel, guest, {}, topology=self.topology)
            self.assertEqual(self.files(result), self.files(legacy))
            for bad in ([], {}, None, valid[:1], valid[1:], valid + valid[:1],
                        valid + [6], valid + [{"cpu": 1}], valid + [{"node": 1}],
                        valid + [{"cpu": 1, "node": 0, "extra": 1}],
                        [valid[0], {"cpu": 2, "node": 3}]):
                with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "allowed_cpus"):
                    process_options(kernel, guest, {}, topology=dict(raw, allowed_cpus=bad))
            for cpu, node in [(4, 0), (3, 0), (12, 0), (True, 1), (1, False),
                              (1, -1), (1, 0x80000000), (1.0, 0), (1, 0.0)]:
                bad = valid + [{"cpu": cpu, "node": node}]
                with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "allowed_cpus"):
                    process_options(kernel, guest, {}, topology=dict(raw, allowed_cpus=bad))

    def test_uniprocessor_and_architecture_extra_offline_range(self):
        kernel, guest = images("x86_64")
        kernel["linux_config"]["features"]["CONFIG_SMP"] = "n"
        one = dict(current=0, node=0, nr_cpu_ids=1, mask_bytes=8,
                   configured=1, affinity=[0], possible="0", present="0", online="0")
        for total, expected in ((0, b"\n"), (1, b"\n"), (2, b",1\n"), (6, b",1-5\n")):
            result = process_options(kernel, guest, {}, topology=dict(one, total_cpus=total))
            self.assertEqual(self.files(result)["/sys/devices/system/cpu/offline"], expected)
            self.assertEqual(self.files(result)["/sys/devices/system/cpu/kernel_max"], b"0\n")

    def test_contradictions_and_partial_masks_are_rejected(self):
        kernel, guest = images()
        for key, value in (("possible", ""), ("possible", "1-2,2-4"), ("possible", "0-12"),
                           ("present", "0-11"), ("present", "0-2"), ("present", "3-1"),
                           ("online", "1,0"), ("online", "0,02"), ("online", "0-2,,8"),
                           ("affinity", [2, 2]), ("affinity", [2, 4]), ("affinity", [8]),
                           ("affinity", [2, True]), ("current", True), ("current", 8.0),
                           ("mask_bytes", 16), ("mask_bytes", 7), ("kernel_max", 4),
                           ("node", -1), ("configured", 5), ("configured", 10),
                           ("total_cpus", -1), ("nr_cpu_ids", 0), ("unexpected", 1)):
            with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                process_options(kernel, guest, {}, topology={**self.topology, key: value})
        for change in ({"CONFIG_SYSFS": "n"}, {"CONFIG_SMP": "n"},
                       {"CONFIG_NR_CPUS": "32"}, {"CONFIG_NR_CPUS": "65x"}):
            kernel, guest = images()
            kernel["linux_config"]["features"].update(change)
            with self.assertRaises(ValueError):
                process_options(kernel, guest, {}, topology=self.topology)

    def test_sparse_masks_must_fit_the_observed_guest_page(self):
        kernel, guest = images()
        ids = ",".join(map(str, range(0, 4096, 2)))
        snapshot = dict(self.topology, possible=ids, present=ids, online=ids, configured=2048,
                        nr_cpu_ids=4096, mask_bytes=512, kernel_max=4095)
        with self.assertRaisesRegex(ValueError, "sysfs page"):
            process_options(kernel, guest, {}, topology=snapshot)
        kernel["linux_arm64_image"] = {"page_size": 16384}
        result = process_options(kernel, guest, {}, topology=snapshot)
        self.assertEqual(self.files(result)["/sys/devices/system/cpu/online"], (ids + "\n").encode())


class XArrayInitializerTests(unittest.TestCase):
    def setUp(self):
        self.symbols = [dict(name="ids", addr="0x110", size=16),
                        dict(name="ports", addr="0x120", size=24)]
        self.sections = [dict(name=".data", va="0x100", size=56, file_sz=56, flags="RW-"),
                         dict(name=".symtab", va="0x0", size=500, file_sz=500, flags="---")]
        self.relocs = [dict(addr="0x10", section=".rela.data", target_section=".text")]
        self.data = {
            0x110: struct.pack("<IIQ", 0, 5 | 1 << 27, 0),
            0x120: struct.pack("<IIQII", 0, 4 | 1 << 27, 0, 7, 0),
        }

    def resolve(self, *roots):
        return xarray_roots(roots, self.symbols, self.sections, self.relocs,
                            lambda address, size: self.data[address][:size])

    def test_i386_static_roots_use_a_four_byte_head_and_rel_span(self):
        symbols = [dict(name="numbers", addr="0x104", size=12),
                   dict(name="ports", addr="0x114", size=20)]
        roots = {0x104: struct.pack("<III", 0, 5 | 1 << 25, 0),
                 0x114: struct.pack("<IIIII", 0, 4 | 1 << 25, 0, 9, 0)}

        def read(offset=0):
            row = dict(target_section=".data", addr=hex(offset))
            return xarray_roots(["numbers", "ports"], symbols, self.sections, [row],
                                lambda a, n: roots[a][:n], arch="x86")

        self.assertEqual(read(), (25, True))
        self.assertEqual(read(16), (25, True))
        for offset in (1, 8, 15, 17, 39):
            with self.assertRaisesRegex(ValueError, "relocation"):
                read(offset)
        for addr, fields in ((0x104, (0, 8)), (0x114, (0, 8, 16))):
            data = roots[addr]
            for field in fields:
                roots[addr] = data[:field] + b"\1" + data[field + 1:]
                with self.assertRaisesRegex(ValueError, "empty"):
                    read()
            roots[addr] = data
        symbols[0].update(size=16)
        with self.assertRaisesRegex(ValueError, "extent"):
            read()

    def test_static_ida_idr_and_array_roots_must_agree(self):
        self.assertEqual(self.resolve("ids"), (27, False))
        self.assertEqual(self.resolve("ports"), (27, True))
        self.assertEqual(self.resolve("ports", "ids"), (27, True))
        for mark in (6, 25, 26, 28, 29):
            for policy in (4, 5, 6):
                self.data[0x110] = struct.pack("<IIQ", 0, policy | 1 << mark, 0)
                self.assertEqual(self.resolve("ids"), (mark, False))
                with self.assertRaisesRegex(ValueError, "disagree"):
                    self.resolve("ids", "ports")

    def test_relocations_use_the_destination_and_section_relative_offset(self):
        for addr in (9, 16, 20, 31):
            self.relocs = [dict(addr=hex(addr), section=".rela.text", target_section=".data")]
            with self.assertRaisesRegex(ValueError, "relocation in"):
                self.resolve("ids")
        self.relocs = [dict(addr="0x20", target_section=".data")]
        self.assertEqual(self.resolve("ids"), (27, False))
        self.relocs = [dict(addr="0x24", section=".rela.data")]
        with self.assertRaisesRegex(ValueError, "target_section"):
            self.resolve("ports")

    def test_duplicate_names_and_non_storage_cannot_supply_roots(self):
        for names in ((), ("",), ("missing",), ("ids", "ids")):
            with self.assertRaises(ValueError):
                self.resolve(*names)
        self.symbols.append(self.symbols[0])
        with self.assertRaisesRegex(ValueError, "unique"):
            self.resolve("ids")
        self.symbols.pop()
        for prop in (dict(addr="0x102"), dict(size=8), dict(size=16.0), dict(addr="-0x8")):
            self.symbols[0] = dict(dict(name="ids", addr="0x110", size=16), **prop)
            with self.assertRaisesRegex(ValueError, "extent"):
                self.resolve("ids")
        mapping = self.sections[0]
        for prop in (dict(flags="R--"), dict(flags="RWX"), dict(file_sz=55), dict(size=55)):
            self.sections[0] = dict(mapping, **prop)
            with self.assertRaisesRegex(ValueError, "storage"):
                self.resolve("ports")
        self.sections[0] = mapping
        self.sections.append(dict(mapping, va="0x200"))
        with self.assertRaisesRegex(ValueError, "ambiguous"):
            self.resolve("ports")

    def test_empty_root_and_single_free_mark_are_required(self):
        for flags in (0, 4, 12, 36, 1 << 27, 4 | 3 << 27, 5 | 1 << 30, 7 | 1 << 27):
            self.data[0x110] = struct.pack("<IIQ", 0, flags, 0)
            with self.assertRaisesRegex(ValueError, "free mark"):
                self.resolve("ids")
        for i in (0, 3, 8, 15, 20, 23):
            data = bytearray(struct.pack("<IIQII", 0, 4 | 1 << 27, 0, 17, 0))
            data[i] = 1
            self.data[0x120] = data
            with self.assertRaisesRegex(ValueError, "empty"):
                self.resolve("ports")
        self.data[0x120] = bytes(23)
        with self.assertRaisesRegex(ValueError, "empty"):
            self.resolve("ports")


class StaticDriverCallbackTests(unittest.TestCase):
    def setUp(self):
        self.obj = dict(name="family", addr="0x1080", size=24)
        self.create = dict(name="create", offset=8, size=8)
        self.symbols = [self.obj, dict(name="open", addr="0x4190", size=48)]
        self.sections = [dict(name=".init", flags="---", va="0x1000", size=256, file_sz=256),
                         dict(name=".data", flags="RW-", va="0x1000", size=256, file_sz=256),
                         dict(name=".text", flags="R-X", va="0x4000", size=512, file_sz=512)]
        self.reloc = dict(addr="0x88", type=257, section=".rela.unrelated", target_section=".data",
                          symbol="", symbol_type=3, symbol_section=".text", symbol_value="0x0",
                          addend=0x190)

    def resolve(self, *rows, arch="aarch64"):
        return pointer_symbol(arch, self.obj, self.create, self.symbols, self.sections, rows,
                               simple_reader=False)

    def test_runtime_initialized_work_requires_an_explicit_callback(self):
        item = dict(work="task")
        table = dict(symbols=[dict(name="task", addr="0x1010", size=16)],
                     sections=[dict(self.sections[1], name=".bss", file_sz=0)], relocs=[])

        def prepare():
            prepare_driver_objects(dict(deferred_work=[item]), "x86", {}, table.__getitem__,
                                   import_addresses=False)

        with self.assertRaisesRegex(ValueError, "INIT_WORK.*deferred_work.function"):
            prepare()
        self.assertNotIn("function", item)
        item["function"] = "start"
        prepare()
        self.assertEqual(item["function"], "start")

    def test_i386_work_uses_the_fourth_guest_word_and_implicit_addend(self):
        obj = dict(self.obj, size=16)
        row = dict(self.reloc, addr="0x8c", type=1, addend=0, implicit_addend=0x190)
        table = dict(sections=self.sections, symbols=[obj, self.symbols[1]], relocs=[row])

        def resolve():
            env = dict(deferred_work=[dict(work="family")])
            prepare_driver_objects(env, "x86", {}, table.__getitem__, import_addresses=False)
            return env["deferred_work"][0]["function"]

        self.assertEqual(resolve(), "open")
        row.update(addr="0x88")
        with self.assertRaisesRegex(ValueError, "relocation"):
            resolve()
        obj.update(size=32)
        with self.assertRaisesRegex(ValueError, "work_struct size"):
            resolve()

    def test_platform_selection_checks_probe_name_and_initialized_storage(self):
        obj = dict(self.obj, size=208, addr="0x1010")
        state = dict(name="state", addr="0x1008", size=8)
        data = dict(self.sections[1], file_sz=224)
        strings = dict(name=".rodata", flags="R--", va="0x7000", file_sz=24, size=48)
        symbols = [state, obj, self.symbols[1]]
        probe = dict(self.reloc, addr="0x10")
        name = dict(self.reloc, addr="0x40", symbol_section=".rodata", addend=8)
        table = dict(symbols=symbols, sections=[data, self.sections[2], strings], relocs=[probe, name])
        fields = [dict(name="probe", offset=0, bitOffset=0, kind="field", size=8,
                       type="int32_t (*)(struct platform_device *)"),
                  dict(name="driver", offset=48, bitOffset=384, kind="field", size=144,
                       type="struct device_driver")]
        types = {"platform_driver": dict(name="platform_driver", size=208, members=fields)}

        def prepare(arch="aarch64", raw=b"device\0", **options):
            def read(addr, count):
                self.assertEqual((addr, count), (0x7008, 16))
                return raw.ljust(count, b"\0")
            item = dict(bus="platform", errno=0, **options)
            prepare_driver_objects(dict(driver_registrations=[item]), arch, types,
                                   table.__getitem__, import_addresses=False, read_bytes=read)
            return item["driver"]

        for arch, absolute in (("x86_64", 1), ("aarch64", 257)):
            probe["type"] = name["type"] = absolute
            self.assertEqual(prepare(arch), "family")
        with self.assertRaisesRegex(ValueError, "found 8"):
            prepare(driver="state")
        for row, key, bad in ((probe, "addend", 0x194), (name, "addr", "0x41"),
                              (name, "addend", 24), (name, "symbol_type", 2),
                              (strings, "flags", "RW-"), (data, "file_sz", 223),
                              (data, "flags", "R--"), (obj, "size", 192),
                              (fields[0], "type", "void (*)(void)")):
            old, row[key] = row[key], bad
            with self.assertRaises(ValueError):
                prepare()
            row[key] = old
        symbols.append(dict(obj, name="another"))
        with self.assertRaisesRegex(ValueError, "specify driver explicitly"):
            prepare()
        self.assertEqual(prepare(driver="family"), "family")
        symbols.pop()
        for invalid in (b"", b"bad/name", b"bad\n", b"X" * 16):
            with self.assertRaisesRegex(ValueError, "platform_driver name"):
                prepare(raw=invalid)

    def test_net_device_transmitter_must_match_the_ops_relocation(self):
        fields = [dict(name="ndo_start_xmit", offset=32, size=8)]
        types = {"net_device_ops": dict(name="net_device_ops", size=96, members=fields)}
        row = dict(self.reloc, addr="0xa0")
        ops = dict(self.obj, size=96)
        table = dict(symbols=[ops, self.symbols[1]], sections=self.sections, relocs=[row])

        def prepare(**options):
            item = dict(net_device="nd%d", ops="family", **options)
            prepare_driver_objects({"driver_registrations": [item]}, "aarch64", types,
                                   table.__getitem__, import_addresses=False)
            return item["start_xmit"]

        self.assertEqual(prepare(), "open")
        self.assertEqual(prepare(start_xmit="open"), "open")
        with self.assertRaisesRegex(ValueError, "conflicts with module relocation"):
            prepare(start_xmit="other")
        for obj, field, bad in ((ops, "size", 88), (row, "addend", 0x194), (row, "type", 1),
                                (row, "addr", "0x98"), (fields[0], "name", "ndo_init")):
            old, obj[field] = obj[field], bad
            with self.assertRaises(ValueError):
                prepare()
            obj[field] = old

    def test_genl_identity_checks_group_extent_owner_and_stored_values(self):
        fields = [dict(name=k, offset=o, size=n) for k, o, n in (
            ("name", 4, 16), ("version", 20, 4), ("n_mcgrps", 32, 1), ("mcgrps", 88, 8),
            ("module", 96, 8), ("id", 104, 4), ("mcgrp_offset", 108, 4))]
        types = dict(genl_family=dict(name="genl_family", size=120, members=fields),
                     genl_multicast_group=dict(size=18))
        label = dict(name="groups", addr="0x1020", size=36)
        symbols = [dict(self.obj, size=120), label, dict(name="__this_module", addr="0x1000", size=8)]
        rows = [dict(self.reloc, addr="0xd8", symbol_section=".data", addend=32),
                dict(self.reloc, addr="0xe0", symbol_section=".data", addend=0,
                     symbol_type=1, symbol="__this_module")]
        raw = bytearray(120)
        raw[4:10] = b"sensor"
        raw[20] = 7
        raw[32] = 2
        data = {0x1080: raw, 0x1020: struct.pack("<16sH16sH", b"first", 1, b"second", 0)}

        def prepare(**settings):
            item = dict(genl_family="family", id=40, mcgrp_offset=60, errno=0, **settings)
            table = dict(symbols=symbols, sections=self.sections, relocs=rows)
            prepare_driver_objects({"driver_registrations": [item]}, "aarch64", types, table.__getitem__,
                                   import_addresses=False, read_bytes=lambda addr, n: data[addr][:n])
            return item

        self.assertEqual(prepare(), dict(genl_family="family", name="sensor", version=7, module_offset=96,
                                         id=40, mcgrp_offset=60, groups=["first", "second"], group_size=18,
                                         errno=0))
        self.assertEqual(prepare(version="0x7")["version"], "0x7")
        for bad in (dict(name="other"), dict(version=True), dict(version=8), dict(module_offset=88),
                    dict(group_size=17), dict(groups=["second", "first"])):
            with self.assertRaisesRegex(ValueError, "conflicts with module data"):
                prepare(**bad)
        for offset, count in ((104, 1), (108, 1), (32, 0), (32, 65), (32, 3)):
            old = raw[offset]
            raw[offset] = count
            with self.assertRaises(ValueError):
                prepare()
            raw[offset] = old
        for bad in (dict(self.reloc, addr="0x84"), dict(self.reloc, addr="0x20")):
            rows.append(bad)
            with self.assertRaisesRegex(ValueError, "unexpected relocation"):
                prepare()
            rows.pop()
        label["size"] = 34
        with self.assertRaisesRegex(ValueError, "group array size"):
            prepare()
        label["size"] = 36
        rows[1] = dict(rows[0], addr="0xe0")
        with self.assertRaisesRegex(ValueError, "owner must be"):
            prepare()

    def test_pernet_requires_static_callbacks_and_writable_id_in_bss(self):
        fields = [dict(name=key, offset=off, size=8) for key, off in (("init", 16), ("exit", 32), ("id", 56))]
        types = {"pernet_operations": dict(name="pernet_operations", size=72, members=fields)}
        ops = dict(self.obj, size=72)
        slot = dict(name="ns_id", addr="0x8004", size=4)
        bss = dict(name=".bss", flags="RW-", va="0x8000", size=16, file_sz=0)
        symbols = [ops, self.symbols[1], dict(name="close", addr="0x4110", size=48), slot]
        rows = [dict(self.reloc, addr="0x90"), dict(self.reloc, addr="0xa0", addend=0x110),
                dict(self.reloc, addr="0xb8", symbol_section=".bss", addend=4)]

        def prepare(**options):
            item = dict(pernet_device="family", **options)
            table = dict(symbols=symbols, sections=[*self.sections, bss], relocs=rows)
            prepare_driver_objects({"driver_registrations": [item]}, "aarch64", types, table.__getitem__,
                                   import_addresses=False)
            return item

        self.assertEqual(prepare(), dict(pernet_device="family", init="open", exit="close", id_symbol="ns_id"))
        for key in ("init", "exit", "id_symbol"):
            with self.assertRaisesRegex(ValueError, "conflicts with module relocation"):
                prepare(**{key: "wrong"})
        # Do not infer an init callback or an ID from an exit relocation.
        saved = rows[:]
        rows[:] = saved[1:2]
        self.assertEqual(prepare(), dict(pernet_device="family", exit="close"))
        with self.assertRaisesRegex(ValueError, "missing module relocation"):
            prepare(init="open")
        rows.append(dict(self.reloc, addr="0x98"))
        with self.assertRaisesRegex(ValueError, "unexpected relocation"):
            prepare()
        rows.pop()
        table = dict(symbols=symbols, sections=[*self.sections, bss], relocs=rows)
        with self.assertRaisesRegex(ValueError, "unexpected fields"):
            prepare_driver_objects({"driver_registrations": [dict(pernet_device="family")]},
                                   "aarch64", types, table.__getitem__, import_addresses=False,
                                   read_bytes=lambda a, n: bytes(n - 1) + b"X")
        rows[:] = saved[:2]
        self.assertEqual(prepare(), dict(pernet_device="family", init="open", exit="close"))
        rows[:] = saved[1:]
        with self.assertRaisesRegex(ValueError, "ID requires an init"):
            prepare()
        rows[:] = saved
        for obj, field, bad in ((ops, "size", 64), (slot, "size", 8), (bss, "flags", "R--"),
                                (bss, "size", 6), (rows[2], "addend", 2), (rows[1], "type", 1)):
            old, obj[field] = obj[field], bad
            with self.assertRaises(ValueError):
                prepare()
            obj[field] = old

    def test_i386_network_notifier_uses_the_first_32_bit_pointer(self):
        obj = dict(self.obj, size=12)
        row = dict(self.reloc, addr="0x80", type=1, addend=0, implicit_addend=0x190)
        reg = dict(netdevice_notifier="family")
        table = dict(sections=self.sections, symbols=[obj, self.symbols[1]], relocs=[row])
        prepare_driver_objects({"driver_registrations": [reg]}, "x86", {}, table.__getitem__,
                               import_addresses=False)
        link = dict(netlink_notifier="family")
        prepare_driver_objects({"driver_registrations": [link]}, "x86", {}, table.__getitem__,
                               import_addresses=False)
        self.assertEqual(link["callback"], "open")
        self.assertEqual(reg["callback"], "open")
        bus = dict(bus_notifier="family")
        prepare_driver_objects({"driver_registrations": [bus]}, "x86", {}, table.__getitem__,
                               import_addresses=False)
        self.assertEqual(bus["callback"], "open")
        obj.update(size=24)
        with self.assertRaisesRegex(ValueError, "notifier_block size"):
            prepare_driver_objects({"driver_registrations": [reg]}, "x86", {}, table.__getitem__,
                                   import_addresses=False)

    def test_i386_textsearch_uses_original_rel_fields_and_guest_words(self):
        obj = dict(self.obj, addr="0x1084", size=36)
        fields = ("init", "find", None, "get_pattern", "get_pattern_len")
        symbols, relocs = [obj], []
        for i, key in enumerate(fields):
            if key:
                symbols.append(dict(name="bm_" + key, addr=hex(0x4000 + 16 * i), size=8))
                relocs.append(dict(self.reloc, addr=hex(0x88 + 4 * i), type=1, addend=0,
                                   implicit_addend=16 * i))

        def resolve(entries, objects=symbols):
            env = {"driver_registrations": [{"textsearch": "family"}]}
            table = dict(sections=self.sections, symbols=objects, relocs=entries)
            prepare_driver_objects(env, "x86", {}, table.__getitem__, import_addresses=False)
            return env["driver_registrations"][0]

        self.assertEqual(resolve(relocs),
                         dict(textsearch="family", init="bm_init", find="bm_find",
                              get_pattern="bm_get_pattern", get_pattern_len="bm_get_pattern_len"))
        with self.assertRaisesRegex(ValueError, "ts_ops size"):
            resolve(relocs, [dict(obj, size=72), *symbols[1:]])
        missing = dict(relocs[0])
        del missing["implicit_addend"]
        for first in (missing, dict(relocs[0], implicit_addend=-1), dict(relocs[0], type=2),
                      dict(relocs[0], addr="0x89"), dict(relocs[0], implicit_addend=7)):
            with self.subTest(first=first), self.assertRaises(ValueError):
                resolve([first, *relocs[1:]])
        with self.assertRaisesRegex(ValueError, "absolute callback"):
            resolve(relocs + [dict(relocs[0], addr="0x87")])

    def test_textsearch_callbacks_preserve_null_destructor_and_explicit_names(self):
        keys = ("init", "find", "destroy", "get_pattern", "get_pattern_len")
        fields = [dict(name=k, offset=i * 8, size=8) for i, k in enumerate(keys, 1)]
        types = {"ts_ops": dict(name="ts_ops", size=72, members=fields)}
        symbols = [dict(self.obj, size=72)]
        rows = []
        for i, field in enumerate(fields):
            symbols.append(dict(name="my_" + field["name"], addr=hex(0x4000 + i * 32), size=32))
            rows.append(dict(self.reloc, addr=hex(0x80 + field["offset"]), addend=i * 32))

        def resolve(entries, **options):
            table = dict(sections=self.sections, symbols=symbols, relocs=entries)
            item = dict(textsearch="family", **options)
            prepare_driver_objects({"driver_registrations": [item]}, "aarch64", types,
                                   table.__getitem__, import_addresses=False)
            return item

        for key in keys:
            self.assertEqual(resolve(rows)[key], "my_" + key)
        self.assertNotIn("destroy", resolve(rows[:2] + rows[3:]))
        self.assertEqual(resolve(rows[1:], init="dynamic")["init"], "dynamic")
        for entries in (rows[1:], rows[:-1], rows + [rows[2]],
                        rows[:2] + [dict(rows[2], type=258)] + rows[3:]):
            with self.assertRaisesRegex(ValueError, "absolute callback"):
                resolve(entries)

    def test_can_data_references_are_distinct_from_executable_callbacks(self):
        types = {"can_proto": dict(name="can_proto", size=24, members=[
                     dict(name="ops", offset=8, size=8), dict(name="prot", offset=16, size=8)]),
                 "proto_ops": dict(name="proto_ops", size=224),
                 "proto": dict(name="proto", size=448)}
        sections = self.sections + [
            dict(name=".rodata", flags="R--", va="0x2000", size=400, file_sz=400),
            dict(name=".read_mostly", flags="RW-", va="0x3000", size=512, file_sz=512)]
        symbols = self.symbols + [dict(name="raw_ops", addr="0x2010", size=224),
                                  dict(name="raw_proto", addr="0x3020", size=448)]
        ops = dict(self.reloc, symbol_section=".rodata", addend=16)
        prot = dict(self.reloc, addr="0x90", symbol_section=".read_mostly", symbol_type=1,
                    symbol="raw_proto", symbol_value="0x20", addend=0)

        def resolve(first, second, entries=symbols, **explicit):
            table = dict(sections=sections, symbols=entries, relocs=[first, second])
            item = dict(can_proto="family", **explicit)
            prepare_driver_objects({"driver_registrations": [item]}, "aarch64", types,
                                   table.__getitem__, import_addresses=False)
            return item["ops"], item["prot"]

        self.assertEqual(resolve(ops, prot), ("raw_ops", "raw_proto"))
        self.assertEqual(resolve(self.reloc, prot, ops="raw_ops"), ("raw_ops", "raw_proto"))
        for first, second in ((self.reloc, prot), (dict(ops, addend=17), prot),
                              (ops, dict(prot, symbol_type=2)), (ops, dict(prot, addend=1)),
                              (ops, dict(prot, symbol="other")), (ops, dict(prot, addr="0x98"))):
            with self.subTest(first=first, second=second), self.assertRaises(ValueError):
                resolve(first, second)
        aliases = symbols + [dict(symbols[-1], name="alias")]
        self.assertEqual(resolve(ops, prot, aliases), ("raw_ops", "raw_proto"))
        with self.assertRaisesRegex(ValueError, "unique object"):
            resolve(ops, dict(prot, symbol="", symbol_type=3, symbol_value="0x0", addend=32), aliases)
        with self.assertRaisesRegex(ValueError, "proto_ops size"):
            resolve(ops, prot, ops="raw_proto")

    def test_partial_can_identity_requires_consistent_protocol_tables(self):
        types = {"can_proto": dict(name="can_proto", size=24, members=[
                     dict(name="type", offset=0, size=4), dict(name="protocol", offset=4, size=4),
                     dict(name="ops", offset=8, size=8), dict(name="prot", offset=16, size=8)]),
                 "proto_ops": dict(name="proto_ops", size=224, members=[dict(name="family", offset=0, size=4)]),
                 "proto": dict(name="proto", size=448, members=[
                     dict(name="obj_size", offset=336, size=4), dict(name="owner", offset=384, size=8),
                     dict(name="name", offset=392, size=32)])}
        symbols = [self.obj, dict(name="__this_module", addr="0x1000", size=8),
                   dict(name="ops", addr="0x1100", size=224), dict(name="socket", addr="0x1200", size=448)]
        rows = [dict(self.reloc, addr=hex(off), symbol_section=".data", addend=delta)
                for off, delta in ((0x88, 256), (0x90, 512), (512 + 384, 0))]
        table = dict(symbols=symbols, sections=[dict(self.sections[1], size=1024, file_sz=1024)], relocs=rows)

        def prepare(kind=3, number=1, family=29, size=512, label=b"CAN_RAW", **given):
            data = {0x1080: struct.pack("<II16x", kind, number), 0x1100: struct.pack("<I220x", family),
                    0x1200: struct.pack("<336xI52x32s24x", size, label)}
            item = dict(can_proto="family", **given)
            prepare_driver_objects(dict(driver_registrations=[item]), "aarch64", types, table.__getitem__,
                                   import_addresses=False, read_bytes=lambda addr, n: data[addr])
            return item

        self.assertEqual(prepare(protocol="0x1"), dict(can_proto="family", ops="ops", prot="socket",
                                                        protocol="0x1", name="CAN_RAW", socket_type=3))
        for change in (dict(ops="other"), dict(prot="other"), dict(kind=4), dict(number=8),
                       dict(family=24), dict(size=0), dict(label=b""), dict(label=b"x" * 32),
                       dict(label=b"\xff"), dict(name="wrong"), dict(socket_type=2),
                       dict(protocol=True), dict(protocol=2)):
            with self.subTest(change=change), self.assertRaises(ValueError):
                prepare(**change)

    def test_socket_and_packet_identity_reject_unverifiable_static_bytes(self):
        fields = [dict(name="family", offset=0, size=4), self.create, dict(name="owner", offset=16, size=8)]
        packet = [dict(name="type", offset=0, size=2), dict(name="dev", offset=8, size=8),
                  dict(name="func", offset=16, size=8)]
        types = dict(net_proto_family=dict(name="net_proto_family", size=24, members=fields),
                     packet_type=dict(name="packet_type", size=72, members=packet))
        owner = dict(self.reloc, addr="0x90", symbol_section=".data", addend=0)
        receive = dict(self.reloc, addr="0x90")

        def prepare(item, raw, rows, module="__this_module"):
            size = 72 if "packet_type" in item else 24
            symbols = [dict(self.obj, size=size), self.symbols[1], dict(name=module, addr="0x1000", size=8)]
            table = dict(symbols=symbols, sections=self.sections, relocs=rows)
            prepare_driver_objects(dict(driver_registrations=[item]), "aarch64", types, table.__getitem__,
                                   import_addresses=False, read_bytes=lambda addr, n: raw)
            return item

        sock = dict(sock_family="family")
        raw = struct.pack("<I20x", 36)
        rows = [self.reloc, owner]
        for value, relocs in ((raw[:-1], rows), (bytes([46]) + raw[1:], rows),
                              (raw, [self.reloc]), (raw, rows + [dict(self.reloc, addr="0x7c")])):
            with self.assertRaises(ValueError):
                prepare(sock.copy(), value, relocs)
        with self.assertRaisesRegex(ValueError, "owner"):
            prepare(sock.copy(), raw, rows, module="other")
        with self.assertRaisesRegex(ValueError, "create conflicts"):
            prepare(dict(sock, create="other"), raw, rows)
        frame = b"\0\xf6" + bytes(70)
        packet = dict(packet_type="family")
        for value, relocs in ((frame[:8] + b"\1" + frame[9:], [receive]),
                              (frame, [receive, self.reloc])):
            with self.assertRaises(ValueError):
                prepare(packet.copy(), value, relocs)
        with self.assertRaisesRegex(ValueError, "receive conflicts"):
            prepare(dict(packet, receive="other"), frame, [receive])
        # A fully specified initializer may be written by module code at run time.
        dynamic = dict(sock, create="open", family=36)
        self.assertEqual(prepare(dynamic.copy(), None, []), dynamic)

    def test_notifier_and_packet_callbacks_use_their_own_slots(self):
        for key, tag, field, option, size, offset in (
                ("netdevice_notifier", "notifier_block", "notifier_call", "callback", 24, 0),
                ("inetaddr_notifier", "notifier_block", "notifier_call", "callback", 24, 0),
                ("inet6addr_notifier", "notifier_block", "notifier_call", "callback", 24, 0),
                ("pm_notifier", "notifier_block", "notifier_call", "callback", 24, 0),
                ("netlink_notifier", "notifier_block", "notifier_call", "callback", 24, 0),
                ("cpu_pm_notifier", "notifier_block", "notifier_call", "callback", 24, 0),
                ("packet_type", "packet_type", "func", "receive", 104, 16)):
            types = {tag: dict(name=tag, size=size, members=[dict(name=field, offset=offset, size=8)])}
            item = {key: "family"}
            tables = dict(symbols=[dict(self.obj, size=size), self.symbols[1]], sections=self.sections,
                          relocs=[dict(self.reloc, addr=hex(0x80 + offset))])
            prepare_driver_objects({"driver_registrations": [item]}, "aarch64", types,
                                   tables.__getitem__, import_addresses=False)
            self.assertEqual(item[option], "open")

    def test_section_addends_and_function_symbols_have_separate_bases(self):
        for arch, kind in (("x86_64", 1), ("aarch64", 257)):
            data = dict(self.reloc, type=kind)
            other = dict(data, target_section=".init")
            self.assertEqual(self.resolve(other, data, arch=arch), "open")
            named = dict(data, symbol_type=2, symbol="open", symbol_value="0x190", addend=0)
            self.assertEqual(self.resolve(named, arch=arch), "open")
            with self.assertRaises(ValueError):
                self.resolve(dict(named, symbol="other"), arch=arch)
        self.symbols.append(dict(name="open.123.cfi_jt", addr="0x4118", size=4))
        entry = dict(self.reloc, symbol="open.123.cfi_jt", symbol_type=2,
                     symbol_value="0x118", addend=0)
        self.assertEqual(self.resolve(entry), "open.123.cfi_jt")

    def test_reject_ambiguous_overlapping_or_unmapped_callbacks(self):
        for patch in (dict(addend=-1), dict(addend=0x200), dict(addend=0x191),
                      dict(symbol_section=".data"), dict(symbol_type=1), dict(type=258),
                      dict(target_section=".init"), dict(addr="0x89")):
            with self.subTest(patch=patch), self.assertRaises(ValueError):
                self.resolve(dict(self.reloc, **patch))
        for relocs in ([], [self.reloc, self.reloc], [self.reloc, dict(self.reloc, addr="0x87")]):
            with self.assertRaisesRegex(ValueError, "absolute"):
                self.resolve(*relocs)
        self.symbols.append(dict(name="alias", addr="0x4190", size=48))
        with self.assertRaisesRegex(ValueError, "unique callback"):
            self.resolve(self.reloc)
        self.sections.append(self.sections[1])
        with self.assertRaisesRegex(ValueError, "one initialized"):
            self.resolve(self.reloc)

    def test_only_verified_import_can_supply_a_simple_reader(self):
        types = {"bin_attribute": dict(name="bin_attribute", size=72,
                                       members=[dict(name="read", offset=40, size=8)])}
        func = "sysfs_bin_attr_simple_read"
        reloc = dict(addr="0xa8", type=1, target_section=".data", symbol=func, symbol_type=0, addend=0)
        tables = dict(symbols=[dict(self.obj, size=72)], sections=self.sections, relocs=[reloc])

        def fill(automatic=False, **options):
            env = dict(driver_registrations=[dict(sysfs_bin="family")], **options)
            prepare_driver_objects(env, "x86_64", types, tables.__getitem__, import_addresses=automatic)
            return env

        with self.assertRaisesRegex(ValueError, "--import-addresses"):
            fill()
        with self.assertRaisesRegex(ValueError, "function"):
            fill(True, import_kinds={func: "opaque"})
        env = fill(True)
        self.assertEqual(env["import_kinds"], {func: "function"})
        self.assertEqual(env["driver_registrations"][0]["read"], func)
        self.assertEqual(fill(import_kinds={func: "function"}), env)
        for invalid in (dict(symbol="other"), dict(symbol_type=1), dict(addend=1)):
            tables["relocs"] = [dict(reloc, **invalid)]
            with self.assertRaisesRegex(ValueError, "local callback"):
                fill(True)

    def test_prepare_missing_fields_once_and_preserve_input(self):
        kernel, _ = images()
        module = {"arch": "aarch64", "linux_module": {"vermagic": "6.6.42-android15-3-test SMP"}}
        types = {"net_proto_family": dict(name="net_proto_family", size=24, members=[self.create]),
                 "work_struct": dict(name="work_struct", size=32,
                                     members=[dict(name="func", offset=24, size=8)])}
        rows = [dict(sock_family="family", family=24, errno=0)]
        work = [dict(work="item")]
        options = dict(environment=dict(driver_registrations=rows, deferred_work=work))
        tables = dict(symbols=self.symbols + [dict(name="item", addr="0x1020", size=32)],
                      sections=self.sections, relocs=[self.reloc, dict(self.reloc, addr="0x38")])
        calls = []

        def read(key):
            calls.append(key)
            return tables[key]

        def fill(env):
            prepare_driver_objects(env, "aarch64", types, read, import_addresses=False)

        output = module_options(kernel, module, options, driver_reader=dict, driver_objects=fill)
        self.assertCountEqual(calls, ["symbols", "sections", "relocs"])
        self.assertNotIn("create", rows[0])
        self.assertNotIn("function", work[0])
        self.assertEqual(output["environment"]["driver_registrations"][0]["create"], "open")
        self.assertEqual(output["environment"]["deferred_work"][0]["function"], "open")
        calls.clear()
        self.assertEqual(module_options(kernel, module, output, driver_reader=dict,
                                        driver_objects=fill), output)
        self.assertEqual(calls, ["symbols"])


class ModuleImageTests(unittest.TestCase):
    def setUp(self):
        self.kernel, _ = images()
        self.module = {"arch": "aarch64", "linux_module": {
            "vermagic": "6.6.42-android15-3-test SMP preempt modversions aarch64"}}
        self.fields = {"len": 112, "data_len": 116, "tail": 200, "end": 204,
                       "head": 208, "data": 216}
        self.record = dict(name="sk_buff", origin="btf", kind="struct", defined=True,
                           size=240, members=[
                               dict(name=k, offset=v, bitOffset=v * 8, kind="field",
                                    size=8 if k in ("head", "data") else 4,
                                    type="uint8_t *" if k in ("head", "data") else "uint32_t")
                               for k, v in self.fields.items()])

    def test_packaged_kernel_stays_available_for_module_type_queries(self):
        with tempfile.TemporaryDirectory() as folder:
            archive = Path(folder) / "test.zip"
            with zipfile.ZipFile(archive, "x") as package:
                package.writestr("kernel.img", b"kernel")
                package.writestr("board.img", device_tree())
            seen = []

            def types(cli, path, timeout, names, module):
                self.assertEqual(path.read_bytes(), b"kernel")
                self.assertEqual(names, ["sk_buff"])
                seen.append(path)
                return [self.record]

            argv = ["tool", "--neverd", sys.executable, "--kernel", str(archive),
                    "--kernel-image", "kernel.img", "--sk-buff", "--dtb-image", "board.img",
                    "--node", "/sensor@a", "--device", "0x1000", "driver.ko"]
            out, err = io.StringIO(), io.StringIO()
            with (mock.patch.object(sys, "argv", argv), mock.patch("sys.stdout", out),
                  mock.patch("sys.stderr", err), mock.patch.object(kernel_cli, "read_kernel_types", types),
                  mock.patch.object(kernel_cli, "image_headers", side_effect=[self.kernel, self.module])):
                self.assertEqual(kernel_cli.main(), 0, err.getvalue())
            env = json.loads(out.getvalue())["environment"]
            self.assertEqual(env["device_tree"][0]["properties"]["gain"], "0000002a12345678")
            self.assertFalse(seen[0].exists())

    def test_import_provider_order_and_shared_types(self):
        def row(name, kind="unspecified", calls=0, addresses=1, other=0):
            return dict(name=name, kind=kind, branches=calls, addresses=addresses, other=other)

        reader = dict(arch="aarch64", imports=[row("dispatch", calls=1, addresses=0),
                                              row("first"), row("common"), row("bytes", other=1)],
                      exports=[dict(name="read", addr="0x0", crc=0)])
        front = dict(arch="aarch64", imports=[row("read", calls=1, addresses=0), row("second")],
                     exports=[dict(name="invoke", addr="0x100", crc=3)],
                     versions=[dict(name="read", crc=0)])
        table = dict(arch="aarch64", imports=[row("invoke"), row("dispatch"), row("common")],
                     versions=[dict(name="invoke", crc=3)])
        providers = {"io": (self.module, reader), "front": (self.module, front)}
        data = dict(bytes={"size": 4096, "writable": True})

        def options(inputs=providers, primary=table, **kwargs):
            env = dict(import_data=data, **kwargs)
            return module_options(self.kernel, self.module, {"environment": env},
                                  provider_reader=lambda: inputs,
                                  import_reader=lambda: primary)["environment"]

        env = options()
        self.assertEqual(env["dependency_ids"], ["io", "front"])
        self.assertIs(env["share_imports"], True)
        self.assertEqual(env["import_kinds"], dict(dispatch="function", first="opaque",
                                                   second="opaque", common="opaque"))
        self.assertEqual(env["import_data"], data)
        self.assertEqual(reader["imports"][0]["addresses"], 0)
        self.assertEqual(options(dependency_ids=["io", "front"]), env)
        for bad in (dict(reversed(list(providers.items()))),
                    dict(providers, other=providers["io"]),
                    {"linux.target": providers["io"]}, {},
                    {"io": (dict(self.module, arch="x86"), reader)},
                    {"io": (dict(self.module, linux_module={"vermagic": "6.0"}), reader)},
                    {"io": (self.module, dict(reader, exports=[]))},
                    {"io": (self.module, dict(reader, arch="x86_64"))},
                    {"io": (self.module, reader),
                     "front": (self.module, dict(front, versions=[dict(name="read", crc=1)]))}):
            with self.assertRaises(ValueError):
                options(bad)
        for bad in (dict(share_imports=False), dict(resolve_dependencies=True),
                    dict(dependency_ids=["front", "io"]), dict(import_kinds={"read": "function"})):
            with self.assertRaises(ValueError):
                options(**bad)
        for primary in (dict(table, versions=[dict(name="invoke", crc=4)]),
                        dict(table, imports=[row("invoke", addresses=0)]),
                        dict(table, imports=[row("dispatch", "object")]),
                        dict(table, imports=[row("invoke"), row("invoke")])):
            with self.assertRaises(ValueError):
                options(primary=primary)
        with self.assertRaisesRegex(ValueError, "import-addresses"):
            module_options(self.kernel, self.module, {}, provider_reader=lambda: providers)

    def test_shared_data_and_bitmap_lookups_use_all_external_references(self):
        def ref(name, *, code=False):
            return dict(name=name, kind="unspecified", branches=int(code),
                        addresses=0, other=int(not code))

        # The primary references only one variable from the CPU template.
        # The dependency also needs a second variable and a bitmap helper.
        primary = dict(arch="aarch64", imports=[ref("entry", code=True), ref("counter")],
                       versions=[dict(name="entry", crc=7), dict(name="counter", crc=0)])
        provider = dict(arch="aarch64", imports=[ref("counter"), ref("task"),
                                                 ref("_find_next_bit", code=True)],
                        exports=[dict(name="entry", crc=7)],
                        versions=[dict(name="counter", crc=0), dict(name="task", crc=1),
                                  dict(name="_find_next_bit", crc=2)])
        kernel = dict(arch="aarch64", bitmap_abi={"next_bit_args": 6},
                      exports=[dict(name="counter", addr="0x1000", crc=0),
                               dict(name="task", addr="0x1008", crc=1),
                               dict(name="_find_next_bit", addr="0x2000", crc=2)],
                      per_cpu=dict(addr="0x1000", size=16, variables=[
                          dict(name="counter", offset=0, size=4),
                          dict(name="task", offset=8, size=8)]))
        data = bytes(range(16))

        def prepare(source=provider, user=primary, base=None):
            def template(table):
                return per_cpu_template("aarch64", table, kernel,
                                        lambda a, n: data if (a, n) == (4096, 16) else self.fail())

            return module_options(self.kernel, self.module, base or {},
                                  import_reader=lambda: user,
                                  provider_reader=lambda: {"lib": (self.module, source)},
                                  per_cpu_reader=template,
                                  bitmap_reader=lambda table: bitmap_arguments("aarch64", table, kernel))

        result = prepare()
        env = result["environment"]
        self.assertEqual(env["dependency_ids"], ["lib"])
        self.assertIs(env["share_imports"], True)
        self.assertEqual(env["per_cpu"], dict(size=4096, bytes_hex=data.hex()))
        self.assertEqual(env["import_data"], {"counter": dict(size=4, per_cpu_offset=0),
                                               "task": dict(size=8, per_cpu_offset=8)})
        self.assertEqual(env["bitmap_abi"], {"next_bit_args": 6})
        self.assertNotIn("entry", env.get("import_kinds", {}))
        self.assertEqual(prepare(base=result), result)
        self.assertEqual(prepare(user=dict(primary, versions=[])), result)
        self.assertEqual(prepare(source=dict(provider, versions=[])), result)
        self.assertEqual(primary["imports"][1]["other"], 1)
        for name in ("counter", "task", "_find_next_bit"):
            changed = [dict(r, crc=8) if r["name"] == name else r for r in provider["versions"]]
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "version"):
                prepare(source=dict(provider, versions=changed))
        with self.assertRaisesRegex(ValueError, "version"):
            prepare(source=dict(provider, versions=provider["versions"] * 2))
        with self.assertRaisesRegex(ValueError, "per_cpu"):
            prepare(base={"environment": {"import_data": {"task": {"size": 4096}}}})

        # A symbol satisfied by an earlier module is never inferred from
        # a same-named kernel export, even if its prototype is compatible.
        local = dict(provider, imports=provider["imports"][:2],
                     exports=[*provider["exports"], dict(name="_find_next_bit", crc=2)])
        with self.assertRaisesRegex(ValueError, "direct"):
            prepare(source=local, user=dict(primary, imports=[*primary["imports"],
                                                              ref("_find_next_bit", code=True)]))

    def test_external_declarations_are_explicitly_scoped(self):
        self.assertEqual(provider_paths(["bus=/a=b.ko", "lib=b.ko.zst"]),
                         {"bus": Path("/a=b.ko"), "lib": Path("b.ko.zst")})
        for args in (["input"], ["=driver"], ["id="], ["a=x", "a=y"], ["a\0b=x"],
                     ["x" * 129 + "=y"], [str(i) + "=y" for i in range(65)]):
            with self.assertRaises(ValueError):
                provider_paths(args)
        for fields in (dict(share_imports="true"), dict(share_imports=True, dependency_ids=["io"]),
                       dict(share_imports=True, import_kinds={"a": "opaque"})):
            with self.assertRaisesRegex(ValueError, "share_imports"):
                module_options(self.kernel, self.module, {"environment": fields})
        table = dict(arch="aarch64", imports=[dict(name="f", kind="function",
                                                  branches=1, addresses=0, other=0)])
        base = dict(arch="aarch64", imports=[], exports=[dict(name="f", addr="0x0")])
        env = module_options(self.kernel, self.module, {}, import_reader=lambda: table,
                             provider_reader=lambda: {"io": (self.module, base)})["environment"]
        self.assertEqual(env["dependency_ids"], ["io"])
        self.assertNotIn("share_imports", env)
        self.assertNotIn("import_kinds", env)

    def test_dependency_lifecycle_follows_explicit_or_resolved_order(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            base = dict(cleanup=True, symbol="init_module", dependency_lifecycle=["a", "b"])

            def prepare(env):
                return module_options(kernel, module, {"environment": env})["environment"]
            valid = dict(base, dependency_ids=["a", "ignored", "b"])
            for env in (valid, dict(base, resolve_dependencies=True)):
                self.assertEqual(prepare(env)["dependency_lifecycle"], ["a", "b"])
            for bad in (base, dict(valid, cleanup=False), dict(valid, symbol="other"),
                        dict(valid, arguments=[1]), dict(valid, dependency_ids=["b", "a"]),
                        dict(valid, dependency_ids=["a"]), dict(valid, dependency_ids=["a", "b", "a"]),
                        dict(valid, resolve_dependencies=True), dict(valid, dependency_lifecycle=[]),
                        dict(valid, dependency_lifecycle=["a", "a"]),
                        dict(valid, dependency_lifecycle=["a", "b", "unknown"])):
                with self.subTest(arch=arch, values=bad), self.assertRaisesRegex(ValueError, "dependency_lifecycle"):
                    prepare(bad)

    def test_driver_objects_belong_to_initialized_providers(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            width = 4 if arch == "x86" else 8
            bus = dict(dependency_id="library", bus_type="local_bus")
            child = dict(dependency_id="library", device_driver="child", name="demo",
                         driver_offset=width, bus_symbol="local_bus")
            work = dict(dependency_id="library", work="idle", function="callback")
            env = dict(symbol="init_module", cleanup=True, dependency_ids=["unused", "library"],
                       dependency_lifecycle=["library"], driver_registrations=[bus, child],
                       deferred_work=[work], driver_policy=dict(cxl_einj="off", debugfs="off"))

            def prepare(**kw):
                return module_options(kernel, module, dict(environment=dict(env, **kw)))["environment"]

            prepared = prepare()
            self.assertEqual(prepared["driver_registrations"], [bus, child])
            self.assertEqual(prepared["deferred_work"], [work])
            self.assertEqual(list(driver_object_groups(env, arch)), ["library"])
            for wrong in (dict(deferred_work=[dict(work, dependency_id="unused")]),
                          dict(driver_registrations=[child, bus]),
                          dict(driver_registrations=[bus, dict(child, dependency_id="unused")]),
                          dict(driver_registrations=[bus, dict(child, driver_offset=1)]),
                          dict(driver_registrations=[bus, dict(child, bus_symbol="missing")]),
                          dict(driver_registrations=[bus, dict(child, errno=4096)]),
                          dict(driver_policy={"cxl_einj": "on"})):
                with self.subTest(arch=arch, wrong=wrong), self.assertRaises(ValueError):
                    prepare(**wrong)

            calls = [dict(name=name, branches=1, addresses=0, other=0, kind="function")
                     for name in ("driver_register", "bus_register")]
            table = dict(arch=arch, imports=calls)
            names = scoped_driver_types(env, arch, self.fail, lambda: {"library": ({}, table)})
            self.assertIn("work_struct", names)
            if arch != "x86":
                self.assertIn("device_driver", names)
            with self.assertRaisesRegex(ValueError, "import-provider"):
                scoped_driver_types(env, arch, self.fail, lambda: {})
            # An import in the primary module must not satisfy a provider.
            with self.assertRaisesRegex(ValueError, "driver_register"):
                scoped_driver_types(env, arch, lambda: table,
                                    lambda: {"library": ({}, dict(table, imports=calls[1:]))})

    def test_import_addresses_preserve_providers_and_explicit_types(self):
        def row(name, kind="unspecified", calls=0, addresses=1, other=0):
            return dict(name=name, kind=kind, branches=calls, addresses=addresses, other=other)

        rows = [row("direct", calls=1, addresses=0), row("both", calls=1),
                row("ops", "object"), row("identity"), row("callback", "function"),
                row("declared"), row("bytes", other=1), row("jiffies", other=2),
                row("kmalloc_caches", other=1)]
        table = dict(arch="aarch64", imports=rows)
        base = {"environment": {"import_kinds": {"declared": "function"},
                                "import_data": {"bytes": {"size": 4096}},
                                "jiffies": 0, "heap": {"size": 4096, "fill": 0,
                                                       "kmalloc_caches": [{"offset": 8, "size": 16}]}}}
        result = module_options(self.kernel, self.module, base, import_reader=lambda: table)
        self.assertEqual(result["environment"]["import_kinds"], {
            "both": "function", "ops": "opaque", "identity": "opaque",
            "callback": "function", "declared": "function"})
        self.assertEqual(base["environment"]["import_kinds"], {"declared": "function"})
        self.assertEqual(module_options(self.kernel, self.module, result,
                                        import_reader=lambda: table), result)
        with self.assertRaisesRegex(ValueError, "bytes.*jiffies.*kmalloc_caches"):
            module_options(self.kernel, self.module, {}, import_reader=lambda: table)
        for env in ({"import_kinds": {"both": "opaque"}}, {"import_data": {"direct": {}}},
                    {"import_kinds": {"ops": "function"}}, {"import_kinds": {"bad": "opaque"}},
                    {"import_kinds": {"jiffies": "opaque"}}, {"import_data": {"ops": {}},
                     "import_kinds": {"ops": "opaque"}}):
            with self.subTest(env=env), self.assertRaises(ValueError):
                module_options(self.kernel, self.module, {"environment": dict(base["environment"], **env)},
                               import_reader=lambda: table)
        with self.assertRaisesRegex(ValueError, "module"):
            module_options(self.kernel, None, {}, import_reader=lambda: self.fail())
        for bad in (dict(table, arch="x86_64"), dict(table, imports=rows * 2),
                    dict(table, imports=[row("a", addresses=-1)])):
            with self.assertRaises(ValueError):
                module_options(self.kernel, self.module, base, import_reader=lambda: bad)

    def test_driver_layouts_use_the_imported_registration_abi(self):
        env = {"driver_registrations": [
            {"bus": bus, "driver": "panel", "errno": 0} for bus in ("acpi", "virtio", "sdio")]}
        names = ("acpi_bus_register_driver", "register_virtio_driver", "sdio_register_driver")
        rows = [dict(name=name, branches=1, kind="unspecified") for name in names]

        def plan(table, options=env):
            return driver_types(options, "aarch64", lambda: dict(arch="aarch64", imports=table))

        self.assertEqual(set(plan(rows)), {"acpi_driver", "virtio_driver", "sdio_driver",
                                           "device_driver"})
        modern = [dict(r, name="__" + r["name"]) for r in rows]
        self.assertEqual(plan(modern), [])
        self.assertEqual(plan(rows[:1] + modern[1:]), ["acpi_driver"])
        for bad in (rows[1:], rows + modern[:1], rows + rows,
                    [dict(rows[0], branches=0)] + rows[1:],
                    [dict(rows[0], kind="object")] + rows[1:]):
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "registration import"):
                plan(bad)
        with self.assertRaisesRegex(ValueError, "owner_offset"):
            plan(modern, {"driver_registrations": [dict(env["driver_registrations"][0],
                                                         owner_offset=344)]})
        empty = dict(env["driver_registrations"][2], owner_is_null=True)
        self.assertEqual(plan(rows, {"driver_registrations": [empty]}),
                         ["sdio_driver", "device_driver"])
        with self.assertRaisesRegex(ValueError, "owner_is_null"):
            plan(modern, {"driver_registrations": [empty]})
        with self.assertRaisesRegex(ValueError, "boolean"):
            plan(rows, {"driver_registrations": [dict(empty, owner_is_null=1)]})
        with self.assertRaisesRegex(ValueError, "architecture"):
            driver_types(env, "x86_64", lambda: dict(arch="aarch64", imports=rows))
        with self.assertRaisesRegex(ValueError, "driver-layouts"):
            driver_types({}, "aarch64", self.fail)
        with self.assertRaisesRegex(ValueError, "standalone"):
            module_options(self.kernel, None, {}, driver_reader=self.fail)

    def test_bus_notifier_layout_uses_the_module_import_and_kernel_fields(self):
        env = dict(driver_registrations=[dict(bus_notifier="observer", bus_symbol="pci_bus_type",
                                              callback="changed", errno=0)])
        call = dict(name="bus_register_notifier", kind="unspecified", branches=1)

        def plan(calls):
            return driver_types(env, "aarch64", lambda: dict(arch="aarch64", imports=calls))

        names = plan([call])
        self.assertEqual(names, ["notifier_block"])
        for calls in ([], [dict(call, branches=0)], [dict(call, kind="object")]):
            with self.assertRaisesRegex(ValueError, "bus notifier import"):
                plan(calls)
        fields = [
            dict(kind="field", name="notifier_call", type="notifier_fn_t", offset=0, bitOffset=0, size=8),
            dict(kind="field", name="next", type="struct notifier_block *", offset=8, bitOffset=64, size=8),
            dict(kind="field", name="priority", type="int32_t", offset=16, bitOffset=128, size=4),
        ]
        block = dict(kind="struct", name="notifier_block", origin="btf",
                     size=24, defined=True, members=fields)
        self.assertEqual(driver_layouts([block], names), {})
        for bad in [dict(block, size=32), dict(block, members=fields[1:]),
                    dict(block, members=fields + [fields[1]]),
                    dict(block, members=[*fields[:2], dict(fields[2], offset=20)])]:
            with self.assertRaises(ValueError):
                driver_layouts([bad], names)

    def test_driver_layouts_resolve_hotplug_enums_per_kernel(self):
        dynamic = dict(cpuhp="demo:online", state="CPUHP_AP_ONLINE_DYN",
                       assigned_offset=2, startup="online", errno=0)
        static = dict(cpuhp="demo:dead", state="CPUHP_VIRT_NET_DEAD",
                      teardown="offline", errno=0)
        env = {"driver_registrations": [dynamic, static]}
        call = dict(name="__cpuhp_setup_state", branches=2, kind="function")

        def plan(imports):
            return driver_types(env, "aarch64", lambda: dict(arch="aarch64", imports=imports))

        names = plan([call])
        self.assertEqual(names, ["cpuhp_state"])
        for calls in ([], [call, call], [dict(call, branches=0)], [dict(call, kind="object")]):
            with self.subTest(calls=calls), self.assertRaisesRegex(ValueError, "hotplug setup"):
                plan(calls)
        for base, end, dead in ((201, 231, 10), (193, 233, 9)):
            values = dict(CPUHP_OFFLINE=0, CPUHP_INVALID=0xffffffff,
                          CPUHP_AP_ONLINE_DYN=base, CPUHP_AP_ONLINE_DYN_END=end,
                          CPUHP_VIRT_NET_DEAD=dead, CPUHP_ONLINE=end + 4)
            enum = dict(name="cpuhp_state", kind="enum", origin="btf", size=4,
                        values=[dict(name=k, value=v) for k, v in values.items()])

            def prepare(records, source=enum):
                config = {"environment": {"driver_registrations": records}}
                return module_options(self.kernel, self.module, config,
                                      driver_reader=lambda: driver_layouts([source], names))[
                                          "environment"]["driver_registrations"]

            rows = prepare(env["driver_registrations"])
            self.assertEqual(rows[0], dict(cpuhp="demo:online", state=base, dynamic_end=end,
                                           assigned_state=base + 2, startup="online", errno=0))
            self.assertEqual(rows[1], dict(static, state=dead))
            for multi in (True, False):
                self.assertEqual(prepare([dict(dynamic, multi_instance=multi)]),
                                 [dict(rows[0], multi_instance=multi)])
            single = dict(dynamic, multi_instance=False, online_cpu=0)
            self.assertEqual(prepare([single]), [dict(rows[0], multi_instance=False, online_cpu=0)])
            for bad in (dict(dynamic, online_cpu=0), dict(single, multi_instance=True),
                        dict(single, online_cpu=1), dict(single, online_cpu=False), dict(single, online_cpu=None)):
                with self.assertRaisesRegex(ValueError, "online_cpu"):
                    prepare([bad])
            for bad in (0, "false", None):
                with self.assertRaisesRegex(ValueError, "multi_instance"):
                    prepare([dict(static, multi_instance=bad)])
            self.assertEqual(prepare(rows), rows)
            self.assertEqual(dynamic["state"], "CPUHP_AP_ONLINE_DYN")
            for index in (0, end - base):
                row, = prepare([dict(dynamic, assigned_offset=index)])
                self.assertEqual(row["assigned_state"], base + index)
            failed = dict(dynamic, errno=28)
            del failed["assigned_offset"]
            self.assertNotIn("assigned_state", prepare([failed])[0])
            for bad in (dict(dynamic, assigned_offset=-1), dict(dynamic, assigned_offset=True),
                        dict(dynamic, assigned_offset=end - base + 1), dict(dynamic, errno=28),
                        dict(dynamic, assigned_state=base), dict(dynamic, dynamic_end=end + 1),
                        dict(failed, errno=0), dict(static, assigned_offset=0),
                        dict(static, state="CPUHP_UNKNOWN"), dict(static, state="CPUHP_INVALID"),
                        dict(static, state=True), dict(static, state=dead + 1),
                        dict(static, state="CPUHP_ONLINE"), dict(static, state=0)):
                with self.subTest(bad=bad), self.assertRaises(ValueError):
                    prepare([bad])
            entries = enum["values"]
            for bad in (dict(enum, size=8), dict(enum, kind="struct"),
                        dict(enum, values=entries * 2), dict(enum, values=entries[:-1]),
                        dict(enum, values=[r for r in entries if not r["name"].endswith("_END")])):
                with self.subTest(bad=bad), self.assertRaises(ValueError):
                    prepare([dynamic], bad)

    def test_usb_serial_layouts_check_both_embedded_drivers(self):
        def record(name, size, *fields):
            return dict(kind="struct", origin="btf", name=name, size=size, defined=True, members=[
                dict(kind="field", name=key, type=t, offset=off, bitOffset=off * 8, size=n)
                for key, t, off, n in fields])

        parent = dict(usb_heap="usbserial_generic", module_name="usbserial",
                      attach_empty=True, errno=0)
        child = dict(usb_serial_driver="generic", bus_type="serial_bus", errno=0)
        env = dict(driver_registrations=[parent, child])
        calls = [dict(name=n, kind="unspecified", branches=1)
                 for n in ("usb_register_driver", "driver_register")]

        def names(items, options=env):
            return driver_types(options, "aarch64", lambda: dict(arch="aarch64", imports=items))

        required = names(calls)
        self.assertEqual(required, ["usb_driver", "device_driver", "usb_serial_driver"])
        imports = dict(arch="x86", versions=[], imports=[
            dict(name=name, kind="function", branches=1, addresses=0, other=0)
            for name in ("usb_register_driver", "driver_register", "bus_register")])
        self.assertEqual(driver_types(env, "x86", lambda: imports), required)
        self.assertEqual(driver_btf_types(required, "x86", module_btf=True), required)
        device32 = record("device_driver", 76, ("name", "const char *", 0, 4),
                          ("bus", "struct bus_type *", 4, 4), ("owner", "struct module *", 8, 4))
        usb32 = record("usb_driver", 140, ("name", "const char *", 0, 4),
                       ("drvwrap", "struct usbdrv_wrap", 56, 80))
        wrapper = record("usbdrv_wrap", 80, ("driver", "struct device_driver", 0, 76))
        child32 = record("usb_serial_driver", 272, ("driver", "struct device_driver", 16, 76),
                         ("usb_driver", "struct usb_driver *", 92, 4))
        records32 = [device32, usb32, wrapper, child32]
        expected32 = {"usb_heap": {"size": 140, "driver_offset": 56},
                      "usb_serial_driver": {"driver_offset": 16, "usb_driver_offset": 92}}
        self.assertEqual(driver_layouts(records32, required, i386=True), expected32)
        with self.assertRaises(ValueError):
            driver_layouts(records32, required)
        for target in records32:
            for field in target["members"]:
                with self.subTest(i386=target["name"], field=field["name"]):
                    field["size"] += 4
                    with self.assertRaises(ValueError):
                        driver_layouts(records32, required, i386=True)
                    field["size"] -= 4

        def prepare32(*registrations):
            options = dict(environment=dict(driver_registrations=list(registrations)))
            return module_options(dict(self.kernel, arch="x86"), dict(self.module, arch="x86"), options,
                                  driver_reader=lambda: expected32, driver_objects=lambda group: None,
                                  import_reader=lambda: imports)["environment"]["driver_registrations"]

        sized = [dict(parent, **expected32["usb_heap"]), dict(child, **expected32["usb_serial_driver"])]
        self.assertEqual(prepare32(parent, child), sized)
        self.assertEqual(prepare32(*sized), sized)
        group = dict(usb_serial="combo", drivers=["alpha", "beta"], ids="ids", driver_name="guest", errno=0)
        self.assertEqual(prepare32(group), [group])
        for bad in (dict(group, drivers=["alpha", "alpha"]), dict(group, drivers=[]), dict(group, ids=""),
                    dict(parent, driver_offset=0), dict(parent, attach_empty=False), dict(child, remove_file=""),
                    dict(child, driver_offset=16, usb_driver_offset=24), dict(child, usb_driver_offset=94)):
            with self.assertRaises(ValueError):
                prepare32(bad)
        with self.assertRaisesRegex(ValueError, "driver_register"):
            names(calls[:1])
        with self.assertRaisesRegex(ValueError, "usb_heap"):
            names(calls, dict(driver_registrations=[child]))
        for legacy in (True, False):
            n = 144 if legacy else 152
            device = record("device_driver", n, ("name", "const char *", 0, 8),
                            ("bus", "struct bus_type *" if legacy else "const struct bus_type *", 8, 8),
                            ("owner", "struct module *", 16, 8))
            driver = record("usb_driver", 272, ("name", "const char *", 0, 8),
                            ("drvwrap", "struct usbdrv_wrap", 112, 152) if legacy else
                            ("driver", "struct device_driver", 112, n))
            serial = record("usb_serial_driver", 528, ("driver", "struct device_driver", 32, n),
                            ("usb_driver", "struct usb_driver *", 32 + n, 8))
            records = [device, driver, serial]
            if legacy:
                with self.assertRaisesRegex(ValueError, "usbdrv_wrap"):
                    driver_layouts(records, required)
                records.append(record("usbdrv_wrap", 152, ("driver", "struct device_driver", 0, n)))

            def prepare(data):
                result = module_options(self.kernel, self.module, {"environment": data},
                                        driver_reader=lambda: driver_layouts(records, required))
                return result["environment"]["driver_registrations"]

            self.assertEqual(prepare(env), [dict(parent, size=272, driver_offset=112),
                                            dict(child, driver_offset=32, usb_driver_offset=32+n)])
            self.assertNotIn("size", parent)
            self.assertEqual(prepare(dict(driver_registrations=[dict(parent, driver_offset="0x70")]))[
                0]["driver_offset"], "0x70")
            for wrong in (dict(parent, size=512), dict(parent, driver_offset=104),
                          dict(child, usb_driver_offset=176 if not legacy else 184),
                          dict(child, driver_offset=24)):
                with self.assertRaisesRegex(ValueError, "conflicts"):
                    prepare(dict(driver_registrations=[wrong]))
            for target in records:
                for field in target["members"]:
                    with self.subTest(legacy=legacy, field=field["name"]):
                        field["bitOffset"] += 1
                        with self.assertRaises(ValueError):
                            prepare(env)
                        field["bitOffset"] -= 1

    def test_tty_layouts_check_every_accessed_field(self):
        def record(name, size, *fields):
            return dict(kind="struct", origin="btf", name=name, size=size, defined=True, members=[
                dict(kind="field", name=key, type=t, offset=off, bitOffset=off * 8, size=n)
                for key, t, off, n in fields])

        ref = record("kref", 4, ("refcount", "refcount_t", 0, 4))
        term = record("ktermios", 44, ("c_iflag", "tcflag_t", 0, 4), ("c_oflag", "tcflag_t", 4, 4),
                      ("c_cflag", "tcflag_t", 8, 4), ("c_lflag", "tcflag_t", 12, 4),
                      ("c_line", "cc_t", 16, 1), ("c_cc", "cc_t [19]", 17, 19),
                      ("c_ispeed", "speed_t", 36, 4), ("c_ospeed", "speed_t", 40, 4))
        names = ["tty_driver", "kref", "ktermios"]
        for layout in ("lp64-magic", "lp64-short", "lp64-enum"):
            magic, wide = layout == "lp64-magic", layout == "lp64-enum"
            delta = 8 if wide else 0
            fields = [("magic", "int32_t", 0, 4)] if magic else []
            fields += [("kref", "struct kref", 4 if magic else 0, 4),
                       ("cdevs", "struct cdev **", 8, 8), ("owner", "struct module *", 16, 8),
                       ("driver_name", "const char *", 24, 8), ("name", "const char *", 32, 8),
                       ("name_base", "int32_t", 40, 4), ("major", "int32_t", 44, 4),
                       ("minor_start", "int32_t", 48, 4), ("num", "uint32_t", 52, 4),
                       ("type", "enum tty_driver_type" if wide else "int16_t", 56, 4 if wide else 2),
                       ("subtype", "enum tty_driver_subtype" if wide else "int16_t",
                        60 if wide else 58, 4 if wide else 2),
                       ("init_termios", "struct ktermios", 64 if wide else 60, 44),
                       ("flags", "uint64_t", 104 + delta, 8),
                       ("ttys", "struct tty_struct **", 128 + delta, 8),
                       ("ports", "struct tty_port **", 136 + delta, 8),
                       ("termios", "struct ktermios **", 144 + delta, 8),
                       ("ops", "const struct tty_operations *", 160 + delta, 8),
                       ("tty_drivers", "struct list_head", 168 + delta, 16)]
            driver = record("tty_driver", 200 + delta, *fields)
            records = [driver, ref, term]
            if wide:
                for key, label, value in (("type", "TTY_DRIVER_TYPE_SERIAL", 2),
                                          ("subtype", "SERIAL_TYPE_NORMAL", 1)):
                    records.append(dict(name="tty_driver_" + key, kind="enum", origin="btf", size=4,
                                        values=[dict(name=label, value=value)]))
                with self.assertRaisesRegex(ValueError, "SERIAL_TYPE_NORMAL"):
                    driver_layouts(records[:-1], names)
            self.assertEqual(driver_layouts(records, names), {"tty_driver": layout})
            # Explicit field offsets for each i386 ABI, including the 124-byte
            # layout without magic and the two 128-byte forms.
            offsets = {
                "lp64-magic": (0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 42, 44, 88, 100, 104, 108, 116, 120),
                "lp64-short": (0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 38, 40, 84, 96, 100, 104, 112, 116),
                "lp64-enum": (0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 88, 100, 104, 108, 116, 120),
            }[layout]
            narrow = [(key, spelling.replace("uint64_t", "uint32_t"), pos,
                       size // 2 if size in (8, 16) else size)
                      for (key, spelling, _, size), pos in zip(fields, offsets, strict=True)]
            small = record("tty_driver", offsets[-1] + 8, *narrow)
            rows = [small, *records[1:]]
            self.assertEqual(driver_layouts(rows, names, i386=True),
                             {"tty_driver": layout.replace("lp64-", "ilp32-")})
            for other, x86 in ((rows, False), (records, True)):
                with self.assertRaises(ValueError):
                    driver_layouts(other, names, i386=x86)
            for field in small["members"]:
                with self.subTest(i386=layout, field=field["name"]):
                    field["bitOffset"] += 1
                    with self.assertRaises(ValueError):
                        driver_layouts(rows, names, i386=True)
                    field["bitOffset"] -= 1
            for item in records[:3]:
                for field in item["members"]:
                    with self.subTest(layout=layout, field=field["name"]):
                        field["offset"] += 1
                        with self.assertRaises(ValueError):
                            driver_layouts(records, names)
                        field["offset"] -= 1
            for size in (176, 264):
                with self.assertRaises(ValueError):
                    driver_layouts([dict(driver, size=size), *records[1:]], names)
        idr = record("idr", 24, ("idr_rt", "struct xarray", 0, 16),
                     ("idr_base", "uint32_t", 16, 4), ("idr_next", "uint32_t", 20, 4))
        self.assertEqual(driver_layouts([idr], ["idr"]), {})
        idr32 = record("idr", 20, ("idr_rt", "struct xarray", 0, 12),
                       ("idr_base", "uint32_t", 12, 4), ("idr_next", "uint32_t", 16, 4))
        self.assertEqual(driver_layouts([idr32], ["idr"], i386=True), {})
        with self.assertRaises(ValueError):
            driver_layouts([idr], ["idr"], i386=True)
        with self.assertRaisesRegex(ValueError, "24-byte IDR"):
            driver_layouts([dict(idr, size=88)], ["idr"])

    def test_protocol_and_sysfs_registration_imports_and_objects(self):
        registrations = [{"sock_family": "family", "create": "socket_open"},
                         {"p9_transport": "tcp", "create": "tcp_connect"},
                         {"p9_transport": "fd", "create": "fd_open"},
                         {"sysfs_bin": "headers", "read": "read_data"}]
        imports = [dict(name=api, branches=1, kind="unspecified")
                   for api in ("sock_register", "v9fs_register_trans", "sysfs_create_bin_file")]

        def names(rows):
            return driver_types({"driver_registrations": registrations}, "x86_64",
                                lambda: dict(arch="x86_64", imports=rows))

        self.assertEqual(names(imports),
                         ["net_proto_family", "p9_trans_module", "attribute", "bin_attribute"])
        for i, api in enumerate(imports):
            for invalid in (dict(branches=0), dict(kind="object")):
                rows = imports.copy()
                rows[i] = dict(api, **invalid)
                with self.assertRaisesRegex(ValueError, api["name"]):
                    names(rows)
        types = {"net_proto_family": dict(size=24), "p9_trans_module": dict(size=96),
                 "bin_attribute": dict(size=64)}
        syms = [dict(name=key, size=value) for key, value in
                (("family", 24), ("tcp", 96), ("fd", 96), ("headers", 64))]
        def check(rows):
            def read(key):
                self.assertEqual(key, "symbols")
                return rows
            prepare_driver_objects(dict(driver_registrations=registrations), "x86_64",
                                   {k: dict(v, name=k) for k, v in types.items()}, read,
                                   import_addresses=False)
        check(syms)
        for bad in (syms[1:], syms + syms[:1], syms[:2] + [dict(name="fd", size=104)] + syms[3:],
                    syms[:-1] + [dict(name="headers", size=72)]):
            with self.assertRaises(ValueError):
                check(bad)

    @staticmethod
    def table(name, size, fields):
        return dict(name=name, origin="btf", kind="struct", defined=True, size=size,
                    members=[dict(name=k, offset=off, bitOffset=off * 8, kind="field",
                                  size=width, type=spelling) for k, off, width, spelling in fields])

    def test_power_notifiers_and_bus_owners_match_the_imports(self):
        records = [dict(pm_notifier="suspend_nb", errno=0), dict(cpu_pm_notifier="cpu_nb", errno=0),
                   dict(bus="amba", driver="monitor", errno=0),
                   dict(bus="pnp", driver="pnp_driver", owner_is_null=True, errno=0),
                   dict(bus="dp_aux", driver="panel_aux", errno=0)]
        names = ["register_pm_notifier", "cpu_pm_register_notifier",
                 "amba_driver_register", "pnp_register_driver", "__dp_aux_dp_driver_register"]

        def plan(entries, arch="aarch64", registrations=records):
            rows = [dict(name=s, branches=1, kind="function") for s in entries]
            return driver_types({"driver_registrations": registrations}, arch,
                                lambda: dict(arch=arch, imports=rows))

        self.assertEqual(plan(names), ["notifier_block", "amba_driver", "device_driver", "pnp_driver"])
        modern = names[:2] + ["__amba_driver_register"] + names[3:]
        self.assertEqual(plan(modern), ["notifier_block", "pnp_driver", "device_driver"])
        for i in range(4):
            with self.subTest(name=names[i]), self.assertRaises(ValueError):
                plan(names[:i] + ["__" + names[i]] + names[i + 1:] if i == 3 else names[:i] + names[i + 1:])
        with self.assertRaisesRegex(ValueError, "amba registration import"):
            plan([*names, "__amba_driver_register"])
        i386 = [*records[:2], dict(records[2], owner_offset=12),
                dict(records[3], owner_offset=12), records[4]]
        self.assertEqual(plan(names, "x86", i386), ["notifier_block"])
        with self.assertRaisesRegex(ValueError, "direct dp_aux"):
            plan(names[:-1], "x86", i386)
        with self.assertRaisesRegex(ValueError, "owner_offset"):
            plan(modern, "x86", i386)
        with self.assertRaisesRegex(ValueError, "i386"):
            plan(names, "x86", records)

    def test_network_registration_types_require_direct_calls(self):
        calls = ["register_netdevice_notifier", "register_inetaddr_notifier",
                 "register_inet6addr_notifier", "can_proto_register", "proto_register", "dev_add_pack"]
        names = ["netdevice_notifier", "inetaddr_notifier", "inet6addr_notifier",
                 "can_proto", "proto", "packet_type"]
        rows = [dict(name=s, kind="function", branches=1) for s in calls]
        env = {"driver_registrations": [{k: "table"} for k in names]}

        def required(entries):
            return driver_types(env, "aarch64", lambda: dict(arch="aarch64", imports=entries))

        self.assertEqual(required(rows), ["notifier_block", "proto_ops", "proto",
                                          "can_proto", "packet_type"])
        for i, name in enumerate(calls):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, name):
                required(rows[:i] + [dict(rows[i], branches=0)] + rows[i + 1:])

    def test_textsearch_requires_registration_and_the_complete_ops_abi(self):
        cfg = {"driver_registrations": [{"textsearch": "kmp_ops"}]}
        entry = dict(name="textsearch_register", kind="function", branches=1)
        for arch in ("aarch64", "x86_64"):
            self.assertEqual(driver_types(cfg, arch, lambda: dict(arch=arch, imports=[entry])),
                             ["ts_ops"])
            with self.assertRaisesRegex(ValueError, "textsearch_register"):
                driver_types(cfg, arch, lambda: dict(arch=arch, imports=[]))
        record = self.table("ts_ops", 72, [
            ("name", 0, 8, "const char *"),
            ("init", 8, 8, "struct ts_config *(*)(const void *, uint32_t, gfp_t, int32_t)"),
            ("find", 16, 8, "uint32_t (*)(struct ts_config *, struct ts_state *)"),
            ("destroy", 24, 8, "void (*)(struct ts_config *)"),
            ("get_pattern", 32, 8, "void *(*)(struct ts_config *)"),
            ("get_pattern_len", 40, 8, "uint32_t (*)(struct ts_config *)"),
            ("owner", 48, 8, "struct module *"), ("list", 56, 16, "struct list_head")])
        self.assertEqual(driver_layouts([record], ["ts_ops"]), {})
        for m in record["members"]:
            for k, v in (("size", 4), ("offset", m["offset"] + 4), ("type", "void *")):
                old, m[k] = m[k], v
                with self.subTest(field=m["name"], key=k), self.assertRaises(ValueError):
                    driver_layouts([record], ["ts_ops"])
                m[k] = old
        with self.assertRaisesRegex(ValueError, "ts_ops size"):
            driver_layouts([dict(record, size=80)], ["ts_ops"])

    def test_can_socket_and_packet_layouts_check_every_accessed_field(self):
        ops = self.table("proto_ops", 256, [("family", 0, 4, "int32_t")])
        can = self.table("can_proto", 24, [
            ("type", 0, 4, "int32_t"), ("protocol", 4, 4, "int32_t"),
            ("ops", 8, 8, "const struct proto_ops *"), ("prot", 16, 8, "struct proto__btf_17 *")])
        can["members"][3]["refers"] = "proto__btf_17"
        receive = ("int32_t (*)(struct sk_buff *, struct net_device *, struct packet_type *, "
                   "struct net_device *)")
        packet = self.table("packet_type", 104, [
            ("type", 0, 2, "uint16_t"), ("dev", 8, 8, "struct net_device *"),
            ("func", 16, 8, receive)])
        keys = ["proto", "proto_ops", "can_proto", "packet_type"]
        for size, obj_size in ((416, 304), (432, 320), (448, 336), (456, 336), (464, 352)):
            proto = self.table("proto", size, [
                ("obj_size", obj_size, 4, "uint32_t"), ("owner", size - 64, 8, "struct module *"),
                ("name", size - 56, 32, "char [32]")])
            records = [proto, ops, can, packet]
            self.assertEqual(driver_layouts(records, keys), {})
            for record in records:
                for field in record["members"]:
                    old = field["offset"]
                    field["offset"] = old + 8
                    with self.subTest(size=size, type=record["name"], member=field["name"]), \
                            self.assertRaises(ValueError):
                        driver_layouts(records, keys)
                    field["offset"] = old
        can["members"][3]["refers"] = "socket__btf_17"
        with self.assertRaisesRegex(ValueError, "prot pointer"):
            driver_layouts(records, keys)

    def test_socket_and_transport_prototypes_and_owners(self):
        family = self.table("net_proto_family", 24, [
            ("family", 0, 4, "int32_t"),
            ("create", 8, 8, "int32_t (*)(struct net *, struct socket *, int32_t, int32_t)"),
            ("owner", 16, 8, "struct module__btf_42 *")])
        family["members"][2]["refers"] = "module__btf_42"
        names = ["net_proto_family", "p9_trans_module"]
        legacy = "int32_t (*)(struct p9_client *, const char *, char *)"
        context = "int32_t (*)(struct p9_client *, struct fs_context *)"
        for size, owner, create in ((104, 40, legacy), (96, 32, legacy), (96, 32, context)):
            table = self.table("p9_trans_module", size, [
                ("name", 16, 8, "char *"), ("owner", owner, 8, "struct module *"),
                ("create", owner + 8, 8, create)])
            self.assertEqual(driver_layouts([family, table], names), {})
            for obj, index, field, value in ((family, 0, "size", 8), (family, 2, "offset", 8),
                                             (table, 2, "type", "void *"), (table, 1, "offset", 24),
                                             (table, 0, "bitOffset", 1)):
                m = obj["members"][index]
                original, m[field] = m[field], value
                with self.assertRaises(ValueError):
                    driver_layouts([family, table], names)
                m[field] = original

    def test_driver_attribute_layout_and_active_pci_object(self):
        row = dict(driver_file="status", name="status", pci_driver="controller",
                   mode=0o444, show="show_status", errno=0)
        env = dict(driver_registrations=[row])
        names = ["attribute", "pci_driver", "device_driver", "driver_attribute"]
        register = dict(name="driver_create_file", kind="function", branches=2)
        for arch in ("aarch64", "x86_64"):
            self.assertEqual(driver_types(env, arch, lambda: dict(arch=arch, imports=[register])),
                             names)
            with self.assertRaisesRegex(ValueError, "driver_create_file"):
                driver_types(env, arch, lambda: dict(arch=arch, imports=[]))
        for prefix in (16, 40):
            types = [
                self.table("attribute", prefix, [("name", 0, 8, "const char *"),
                                                 ("mode", 8, 2, "umode_t")]),
                self.table("pci_driver", 296, [("driver", 120, 144, "struct device_driver")]),
                self.table("device_driver", 144, []),
                self.table("driver_attribute", prefix+16, [
                    ("attr", 0, prefix, "struct attribute"),
                    ("show", prefix, 8, "ssize_t (*)(struct device_driver *, char *)"),
                    ("store", prefix+8, 8,
                     "ssize_t (*)(struct device_driver *, const char *, size_t)")])]
            layout = driver_layouts(types, names)
            self.assertEqual(layout, {"driver_file": {"device_driver_offset": 120}})
            kernel, _ = images("aarch64")
            result = module_options(kernel, self.module, {"environment": env},
                                    driver_reader=lambda: layout)
            resolved = result["environment"]["driver_registrations"][0]
            self.assertEqual(resolved["device_driver_offset"], 120)
            conflict = dict(driver_registrations=[dict(row, device_driver_offset=128)])
            with self.assertRaisesRegex(ValueError, "device_driver_offset"):
                module_options(kernel, self.module, {"environment": conflict},
                               driver_reader=lambda: layout)
            symbols = [dict(name="controller", size=296), dict(name="status", size=prefix+16)]
            lookup = {r["name"]: r for r in types}
            prepare_driver_objects(env, "aarch64", lookup, lambda k: symbols, import_addresses=False)
            for bad in (dict(row, store="bad"), dict(row, mode=0o755),
                        dict(row, pci_driver="other")):
                with self.assertRaises(ValueError):
                    prepare_driver_objects(dict(driver_registrations=[bad]), "aarch64", lookup,
                                           lambda k: symbols, import_addresses=False)
            types[1]["members"][0].update(offset=288, bitOffset=288*8)
            with self.assertRaisesRegex(ValueError, "offset"):
                driver_layouts(types, names)
        fixed = dict(driver_registrations=[dict(row, device_driver_offset=16)])
        self.assertEqual(driver_types(fixed, "x86", lambda: dict(arch="x86", imports=[register])),
                         ["driver_attribute"])
        with self.assertRaisesRegex(ValueError, "i386 driver"):
            driver_types(env, "x86", self.fail)

    def test_sysfs_binary_reader_and_debug_attribute_layouts(self):
        names = ["attribute", "bin_attribute"]
        for size, prefix, read in ((56, 16, 32), (64, 16, 40), (72, 16, 40),
                                   (88, 40, 64), (96, 40, 64)):
            attr = self.table("attribute", prefix, [
                ("name", 0, 8, "const char *"), ("mode", 8, 2, "umode_t")])
            const = "const " if size in (72, 96) else ""
            signature = (f"ssize_t (*)(struct file *, struct kobject *, {const}struct bin_attribute *, "
                         "char *, loff_t, size_t)")
            binary = self.table("bin_attribute", size, [
                ("attr", 0, prefix, "struct attribute"), ("size", prefix, 8, "size_t"),
                ("private", prefix + 8, 8, "void *"), ("read", read, 8, signature)])
            self.assertEqual(driver_layouts([attr, binary], names), {})
            for obj in (attr, binary):
                for m in obj["members"]:
                    m["offset"] += 8
                    m["bitOffset"] += 64
                    with self.assertRaises(ValueError):
                        driver_layouts([attr, binary], names)
                    m["offset"] -= 8
                    m["bitOffset"] -= 64
            with self.assertRaisesRegex(ValueError, "size"):
                driver_layouts([attr, dict(binary, size=80)], names)
            binary["members"][-1]["type"] = "ssize_t (*)(void)"
            with self.assertRaisesRegex(ValueError, "read"):
                driver_layouts([attr, binary], names)

    def test_device_class_layout_and_character_owner(self):
        opts = {"driver_registrations": [
            {"class_create": "demo", "class_release": 0x38100000, "errno": 0},
            {"chrdev": "ports", "major": 0, "minor_start": 0, "count": 16,
             "ops": "operations", "assigned_major": 240, "errno": 0}]}

        def plan(names):
            imports = [dict(name=name, branches=1, kind="function") for name in names]
            return driver_types(opts, "aarch64", lambda: dict(arch="aarch64", imports=imports))

        names = plan(["class_create", "__register_chrdev"])
        self.assertEqual(names, ["class", "file_operations"])
        self.assertEqual(plan(["__class_create", "__register_chrdev"]), names)
        for imports in (["class_create"], ["__register_chrdev"],
                        ["class_create", "__class_create", "__register_chrdev"]):
            with self.assertRaisesRegex(ValueError, "import"):
                plan(imports)

        def record(name, size, fields):
            return dict(name=name, origin="btf", kind="struct", defined=True, size=size,
                        members=[dict(name=k, offset=off, bitOffset=off * 8, kind="field",
                                      size=8, type=spelling) for k, off, spelling in fields])

        operations = record("file_operations", 272, [("owner", 0, "struct module *")])
        for size in (96, 120, 128, 152):
            legacy = size in (120, 152)
            fields = [("name", 0, "const char *"),
                      ("dev_groups", 24 if legacy else 16, "const struct attribute_group **")]
            if legacy:
                fields.extend([("owner", 8, "struct module *"), ("dev_kobj", 32, "struct kobject *"),
                               ("p", 112, "struct subsys_private *"),
                               ("class_release", 56, "void (*)(struct class *)")])
            else:
                fields.append(("class_release", 40, "void (*)(const struct class *)"))
            device = record("class", size, fields)
            layout = driver_layouts([device, operations], names)
            self.assertEqual(layout, {"class_create": {"class_size": size}})
            config = {"environment": opts}
            output = module_options(self.kernel, self.module, config, driver_reader=lambda: layout)
            creation = output["environment"]["driver_registrations"][0]
            self.assertEqual(creation["class_size"], size)
            self.assertNotIn("class_size", opts["driver_registrations"][0])
            creation["class_size"] += 8
            with self.assertRaisesRegex(ValueError, "class_size"):
                module_options(self.kernel, self.module, output, driver_reader=lambda: layout)
            for item in (device, operations):
                for field in item["members"]:
                    field["bitOffset"] += 8
                    with self.subTest(size=size, field=field["name"]), self.assertRaises(ValueError):
                        driver_layouts([device, operations], names)
                    field["bitOffset"] -= 8

    def test_i386_per_cpu_template_uses_a_four_byte_slot(self):
        kernel, _ = images("x86")
        module = dict(self.module, arch="x86")
        block = {"size": 4096, "bytes_hex": "23000000"}
        slots = {"ticks": {"per_cpu_offset": 0, "size": 4}}
        result = module_options(kernel, module, {}, per_cpu_reader=lambda _: (block, slots))
        self.assertEqual(result["environment"]["per_cpu"], block)
        self.assertEqual(result["environment"]["import_data"], slots)
        self.assertEqual(module_options(kernel, module, result), result)
        with self.assertRaisesRegex(ValueError, "per_cpu"):
            module_options(kernel, module, {"environment": {"per_cpu": block}}, kernel_id="core")

    def test_per_cpu_bindings_match_the_template_and_export_version(self):
        name = "ticks"
        row = dict(name=name, kind="unspecified", branches=0, addresses=0, other=2)
        imp = dict(arch="aarch64", imports=[row], versions=[dict(name=name, crc=0xf1234567)])
        export = dict(name=name, addr="0x1018", crc=0xf1234567)
        var = dict(name=name, btf_name="counter", offset=24, size=8)
        info = dict(addr="0x1000", size=32, variables=[var])
        table = dict(arch="aarch64", exports=[export], per_cpu=info)
        original = bytes(range(32))

        def read(address, count):
            self.assertEqual((address, count), (4096, 32))
            return original

        def initial(imports):
            return per_cpu_template("aarch64", imports, table, read)

        def prepare(options):
            return module_options(self.kernel, self.module, options,
                                  per_cpu_reader=initial, import_reader=lambda: imp)

        result = prepare({})
        env = result["environment"]
        self.assertEqual(env["per_cpu"], {"size": 4096, "bytes_hex": original.hex()})
        self.assertEqual(env["import_data"], {name: {"size": 8, "per_cpu_offset": 24}})
        self.assertEqual(prepare(result), result)
        for bad in (dict(per_cpu_offset=0), dict(per_cpu={"size": 8192}),
                    dict(import_data={name: {"size": 4096}}), dict(import_kinds={name: "opaque"})):
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "per_cpu"):
                prepare({"environment": bad})
        with self.assertRaisesRegex(ValueError, "require a module"):
            module_options(self.kernel, None, {}, per_cpu_reader=self.fail)
        for bad in (dict(table, arch="x86_64"), dict(table, exports=[]),
                    dict(table, exports=[dict(export, crc=1)]),
                    dict(table, exports=[dict(export, addr="0x1020")]),
                    dict(table, per_cpu_error="invalid DATASEC"), dict(table, per_cpu=None)):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                per_cpu_template("aarch64", imp, bad, self.fail)
        for bad in (dict(size=0), dict(size=(1 << 20) + 1), dict(addr="0xfffffffffffffff0"),
                    dict(variables=[]), dict(variables=[var, var]),
                    dict(variables=[dict(var, offset=-1)]), dict(variables=[dict(var, size=9)]),
                    dict(variables=[dict(var, size=True)]), dict(variables=[dict(var, size=0)])):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                per_cpu_template("aarch64", imp, dict(table, per_cpu=dict(info, **bad)), self.fail)
        with self.assertRaisesRegex(ValueError, "incomplete"):
            per_cpu_template("aarch64", imp, table, lambda a, n: original[:-1])
        # Older x86-64 templates can start at address zero. A direct GS
        # access needs the template even if no named symbol was imported.
        info = dict(addr="0x0", size=4097, variables=[])
        block, slots = per_cpu_template("x86_64", dict(arch="x86_64", imports=[]),
                                        dict(arch="x86_64", exports=[], per_cpu=info),
                                        lambda a, n: bytes(n) if a == 0 else self.fail())
        self.assertEqual(block["size"], 8192)
        self.assertEqual(slots, {})

    def test_i386_tty_preparation_checks_guest_width_and_ordered_records(self):
        kernel, module = dict(self.kernel, arch="x86"), dict(self.module, arch="x86")
        name = "tty_std_termios"
        imp = dict(arch="x86", versions=[], imports=[
            dict(name=name, kind="object", branches=0, addresses=2, other=0),
            dict(name="__tty_alloc_driver", kind="function", branches=1, addresses=0, other=0)])
        alloc = dict(tty_alloc=4, flags=12, errno=0)
        reg = dict(tty="ttyS", driver_name="serial", ops="serial_ops", major=0,
                   assigned_major=244, minor_start=64, errno=0)

        def initial(address):
            table = dict(arch="x86", exports=[dict(name=name, addr=hex(address))])
            return tty_termios("x86", imp, table, lambda a, n: bytes(n))

        def prepare(a=alloc, r=reg):
            env = dict(driver_registrations=[a, r])
            driver = lambda: {"tty_driver": "ilp32-short"}
            return module_options(kernel, module, dict(environment=env),
                                  import_reader=lambda: imp, driver_reader=driver,
                                  driver_objects=lambda group: None,
                                  termios_reader=lambda table: initial(4096))["environment"]

        types = driver_types(dict(driver_registrations=[alloc, reg]), "x86", lambda: imp)
        self.assertEqual(driver_btf_types(types, "x86", module_btf=True), ["tty_driver", "kref", "ktermios"])
        result = prepare()
        self.assertEqual(result["driver_registrations"], [dict(alloc, layout="ilp32-short"), reg])
        self.assertEqual(result["import_data"], {name: initial(4096)})
        self.assertEqual(initial(2**32 - 44), initial(4096))
        for invalid in (0, 4097, 2**32 - 40, 2**32):
            with self.assertRaises(ValueError):
                initial(invalid)
        for bad in (dict(alloc, flags=4), dict(alloc, tty_alloc=4097), dict(alloc, layout="lp64-short"),
                    dict(alloc, layout="ilp32-magic"), dict(alloc, errno=-1), dict(alloc, layout=None)):
            with self.assertRaises(ValueError):
                prepare(a=bad)
        for bad in (dict(reg, assigned_major=0), dict(reg, errno=5),
                    dict(reg, minor_start=1 << 20), dict(reg, ops=""), dict(reg, extra=0)):
            with self.assertRaises(ValueError):
                prepare(r=bad)

    def test_tty_data_is_paired_with_the_selected_image(self):
        name = "tty_std_termios"
        data = bytes(range(44))
        row = dict(name=name, kind="unspecified", branches=0, addresses=1, other=0)
        alloc = dict(name="__tty_alloc_driver", kind="function", branches=1, addresses=0, other=0)
        imp = dict(arch="aarch64", imports=[row, alloc], versions=[dict(name=name, crc=0xf1234567)])
        export = dict(name=name, addr="0x1000", crc=0xf1234567)
        table = dict(arch="aarch64", exports=[export])

        def read(address, count):
            self.assertEqual((address, count), (4096, 44))
            return data

        def initial(imports=imp):
            return tty_termios("aarch64", imports, table, read)

        self.assertEqual(initial(), {"size": 4096, "bytes_hex": data.hex()})
        self.assertEqual(tty_termios("aarch64", dict(imp, versions=[]), table, read), initial())
        for invalid in (dict(table, arch="x86_64"), dict(table, exports=[]),
                        dict(table, exports=[export, export]), dict(table, exports=[dict(export, crc=1)]),
                        dict(table, exports=[dict(export, addr="0x1001")]),
                        dict(table, exports=[dict(name=name, addr="0x1000")])):
            with self.assertRaises(ValueError):
                tty_termios("aarch64", imp, invalid, self.fail)
        for invalid in ([], [row, row], [dict(row, kind="function")], [dict(row, branches=1)],
                        [dict(row, addresses=0)]):
            with self.assertRaises(ValueError):
                tty_termios("aarch64", dict(imp, imports=invalid), table, self.fail)
        with self.assertRaisesRegex(ValueError, "44 bytes"):
            tty_termios("aarch64", imp, table, lambda a, n: data[:-1])
        record = dict(tty_alloc=256, flags=12, errno=0)
        env = dict(driver_registrations=[record])
        self.assertEqual(driver_types(env, "aarch64", lambda: imp), ["tty_driver", "kref", "ktermios"])
        with self.assertRaisesRegex(ValueError, "TTY allocation"):
            driver_types(env, "aarch64", lambda: dict(imp, imports=[row]))
        idr = dict(imp, imports=[*imp["imports"], dict(name="idr_destroy")])
        self.assertIn("idr", driver_types(dict(env, xarray_mark_shift=27), "aarch64", lambda: idr))

        def prepare(options, driver=lambda: {"tty_driver": "lp64-short"}):
            return module_options(self.kernel, self.module, {"environment": options},
                                  import_reader=lambda: imp, driver_reader=driver,
                                  termios_reader=initial)["environment"]

        result = prepare(env)
        self.assertEqual(result["driver_registrations"][0], dict(record, layout="lp64-short"))
        self.assertEqual(result["import_data"], {name: initial()})
        self.assertNotIn("layout", record)
        self.assertEqual(prepare(result), result)
        for bad in (dict(env, import_kinds={name: "opaque"}),
                    dict(env, import_data={name: {"size": 4096}}),
                    dict(env, driver_registrations=[dict(record, layout="lp64-magic")])):
            with self.assertRaises(ValueError):
                prepare(bad)
        with self.assertRaisesRegex(ValueError, "driver-layouts"):
            prepare(env, None)

    def test_driver_layouts_follow_nested_owners_and_work_prefix(self):
        def field(name, spelling, offset, width):
            return dict(kind="field", name=name, type=spelling, size=width, offset=offset,
                        bitOffset=offset * 8)

        def record(name, size, *members):
            return dict(name=name, size=size, kind="struct", defined=True, origin="btf",
                        members=list(members))

        work = record("work_struct", 48, field("data", "atomic_long_t", 0, 8),
                      field("entry", "struct list_head", 8, 16),
                      field("func", "work_func_t", 24, 8))
        links = record("list_head", 16, field("next", "struct list_head *", 0, 8),
                       field("prev", "struct list_head *", 8, 8))
        bus_type = record("bus_type", 168)
        for kind in ("struct bus_type *", "const struct bus_type *"):
            embedded = record("device_driver", 152, field("name", "const char *", 0, 8),
                              field("bus", kind, 8, 8), field("owner", "struct module *", 16, 8))
            names = ["bus_type", "device_driver"]
            self.assertEqual(driver_layouts([bus_type, embedded], names), {})
            embedded["members"][2] = field("owner", "struct module *", 24, 8)
            with self.assertRaisesRegex(ValueError, "owner"):
                driver_layouts([bus_type, embedded], names)
        entry = dict(device_driver="child", driver_offset=32, name="guest", bus_symbol="local_bus")
        slots = [dict(name="local_bus", size=168), dict(name="child", size=184)]
        for arch in ("x86_64", "aarch64"):
            for size in (184, 183):
                slots[1]["size"] = size

                def check():
                    prepare_driver_objects({"driver_registrations": [entry]}, arch,
                                           dict(device_driver=dict(size=152), bus_type=bus_type),
                                           lambda key: slots, import_addresses=False)

                if size == 184:
                    check()
                else:
                    with self.assertRaisesRegex(ValueError, "driver_offset"):
                        check()

        device = record("device_driver", 144, field("owner", "struct module *", 16, 8))
        virtio = record("virtio_driver", 240, field("driver", "struct device_driver", 0, 144))
        sdio = record("sdio_driver", 176, field("drv", "struct device_driver", 32, 144))
        acpi = record("acpi_driver", 352, field("owner", "struct module *", 344, 8))
        records = [work, links, device, virtio, sdio, acpi]
        names = [r["name"] for r in records]
        self.assertEqual(driver_types({"deferred_work": [{"work": "task"}]}, "aarch64", self.fail),
                         ["work_struct", "list_head"])
        offsets = driver_layouts(records, names)
        self.assertEqual(offsets, {"virtio": 16, "sdio": 48, "acpi": 344})
        owner = dict(field("owner", "struct module__btf_24421 *", 376, 8),
                     refers="module__btf_24421")
        scoped = record("acpi_driver", 384, owner)
        self.assertEqual(driver_layouts([scoped], ["acpi_driver"]), {"acpi": 376})
        for changed in [dict(owner, refers="module__btf_24420"), dict(owner, size=4),
                        dict(owner, refers="unrelated", type="struct unrelated *")]:
            with self.assertRaisesRegex(ValueError, "owner"):
                driver_layouts([dict(scoped, members=[changed])], ["acpi_driver"])
        larger = record("sdio_driver", 184, field("drv", "struct device_driver", 40, 144))
        self.assertEqual(driver_layouts([device, larger], ["device_driver", "sdio_driver"]),
                         {"sdio": 56})
        for bad in [dict(device, origin="dwarf"), dict(work, size=24), dict(links, defined=False),
                    dict(work, members=work["members"][:-1]),
                    dict(work, members=work["members"] + [work["members"][1]]),
                    dict(device, members=[field("owner", "void *", 16, 8)]),
                    dict(virtio, members=[field("driver", "struct device_driver", 7, 144)]),
                    dict(sdio, members=[field("drv", "struct device_driver", 40, 144)]),
                    dict(acpi, members=[field("owner", "struct module *", 352, 8)]),
                    dict(acpi, members=[dict(acpi["members"][0], bitOffset=1)])]:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                driver_layouts([bad if r["name"] == bad["name"] else r for r in records], names)

        config = {"environment": {"driver_registrations": [
            {"bus": "virtio", "driver": "guest", "errno": 0},
            {"class": "panel", "errno": 0}]}}
        prepared = module_options(self.kernel, self.module, config, driver_reader=lambda: offsets)
        self.assertNotIn("owner_offset", config["environment"]["driver_registrations"][0])
        first, second = prepared["environment"]["driver_registrations"]
        self.assertEqual(first["owner_offset"], 16)
        self.assertNotIn("owner_offset", second)
        self.assertEqual(module_options(self.kernel, self.module, prepared,
                                        driver_reader=lambda: offsets), prepared)
        first["owner_offset"] = 24
        with self.assertRaisesRegex(ValueError, "owner_offset"):
            module_options(self.kernel, self.module, prepared, driver_reader=lambda: offsets)

    def test_linked_bus_preserves_provider_and_rejects_standalone_inputs(self):
        sensor = dict(bus="platform", driver="sensor", errno=0)
        base = {"environment": {"driver_registrations": [sensor], "symbol": "init_module",
                                "dependency_ids": ["phy"]}}
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            if arch == "aarch64":
                kernel["linux_arm64_image"] = {"page_size": 16384}
            options = module_options(kernel, module, base, kernel_id="core")
            env = options["environment"]
            self.assertEqual(env["kernel_id"], "core")
            self.assertEqual(env["driver_registrations"], [sensor])
            self.assertEqual(env["tick_hz"], 300)
            self.assertNotIn("kernel_page_size", env)
            self.assertNotIn("kernel_id", base["environment"])
            self.assertEqual(module_options(kernel, module, options, kernel_id="core"), options)
            row = dict(name="__platform_driver_register", kind="unspecified", branches=1,
                       addresses=0, other=0)
            table = dict(arch=arch, imports=[row])
            self.assertEqual(driver_types(env, arch, lambda: table, linked=True), [])
            for change in ({"branches": 0}, {"addresses": 1}, {"other": 1}, {"kind": "data"}):
                table["imports"] = [dict(row, **change)]
                with self.subTest(arch=arch, change=change), self.assertRaisesRegex(ValueError,
                                                                                    "direct"):
                    driver_types(env, arch, lambda: table, linked=True)
            for name in ("", " ", "linux.target", "phy", False):
                with self.assertRaisesRegex(ValueError, "kernel_id"):
                    module_options(kernel, module, base, kernel_id=name)
        with self.assertRaisesRegex(ValueError, "explicitly"):
            module_options(self.kernel, self.module, options)
        with self.assertRaisesRegex(ValueError, "conflicts"):
            module_options(self.kernel, self.module, options, kernel_id="wrong")
        with self.assertRaisesRegex(ValueError, "requires a module"):
            module_options(self.kernel, None, {}, kernel_id="core")
        for bad in ({"driver_policy": {}}, {"per_cpu": {}}, {"kernel_page_size": 4096}, {"memory_pages": {}},
                    {"bitmap_abi": {"next_bit_args": 3}}, {"import_data": {}}, {"import_kinds": {}}, {"deferred_work": []},
                    {"spinlock_layout": "qspinlock"}, {"share_imports": True},
                    {"heap": {"size": 4096, "fill": 0, "kmalloc_caches": [{"offset": 8, "size": 64}]}},
                    {"driver_registrations": []}, {"driver_registrations": [dict(misc="dev")]},
                    {"driver_registrations": [dict(sensor, block=1)]}):
            with self.subTest(fields=bad), self.assertRaises(ValueError):
                module_options(self.kernel, self.module, {"environment": bad}, kernel_id="core")
        for key in ("layout_reader", "queue_reader", "per_cpu_reader", "import_reader"):
            with self.assertRaisesRegex(ValueError, "standalone"):
                module_options(self.kernel, self.module, {}, kernel_id="core", **{key: dict})

    def test_debugfs_returns_are_selected_once(self):
        policy = dict(debugfs="off")
        opts = {"environment": dict(driver_policy=policy)}
        result = module_options(self.kernel, self.module, opts, gki_from_image=True)
        self.assertEqual(result["environment"]["gki"], "android15-6.6")
        for legacy in (False, True):
            policy["debugfs_bool_ulong_dentry"] = legacy
            result = module_options(self.kernel, self.module, opts)
            self.assertEqual(result["environment"]["driver_policy"], policy)
            with self.assertRaisesRegex(ValueError, "choose gki"):
                module_options(self.kernel, self.module, opts, gki_from_image=True)
        policy["debugfs_bool_ulong_dentry"] = 1
        with self.assertRaisesRegex(ValueError, "boolean"):
            module_options(self.kernel, self.module, opts)
        policy.pop("debugfs")
        with self.assertRaisesRegex(ValueError, "requires debugfs off"):
            module_options(self.kernel, self.module, opts)

    def test_krealloc_tail_policy_is_explicit_only_without_gki(self):
        heap = dict(size=4096, fill=165)
        opts = {"environment": dict(heap=heap)}
        for zero in (True, False):
            heap["krealloc_zero_tail"] = zero
            result = module_options(self.kernel, self.module, opts)
            self.assertEqual(result["environment"]["heap"], heap)
            with self.assertRaisesRegex(ValueError, "choose gki"):
                module_options(self.kernel, self.module, opts, gki_from_image=True)
        heap["krealloc_zero_tail"] = 0
        with self.assertRaisesRegex(ValueError, "boolean"):
            module_options(self.kernel, self.module, opts)

    def test_kvmalloc_flags_follow_one_policy(self):
        heap = dict(size=4096, fill=165, vmalloc_size=12288)
        opts = {"environment": dict(heap=heap, kernel_page_size=4096)}
        result = module_options(self.kernel, self.module, opts, gki_from_image=True)
        self.assertEqual(result["environment"]["gki"], "android15-6.6")
        for full in (True, False):
            heap["kvmalloc_requires_gfp_kernel"] = full
            result = module_options(self.kernel, self.module, opts)
            self.assertEqual(result["environment"]["heap"], heap)
            with self.assertRaisesRegex(ValueError, "choose gki"):
                module_options(self.kernel, self.module, opts, gki_from_image=True)
        heap["kvmalloc_requires_gfp_kernel"] = 1
        with self.assertRaisesRegex(ValueError, "boolean"):
            module_options(self.kernel, self.module, opts)
        del heap["vmalloc_size"]
        with self.assertRaisesRegex(ValueError, "vmalloc_size"):
            module_options(self.kernel, self.module, opts)

    def test_virtual_heap_shares_the_budget_and_uses_the_guest_page_size(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, module = dict(self.kernel, arch=arch), dict(self.module, arch=arch)
            page = 16384 if arch == "aarch64" else 4096
            if arch == "aarch64":
                kernel["linux_config"] = {"features": {"CONFIG_ARM64_16K_PAGES": "y"}}
            heap = dict(size=4096, fill=165, vmalloc_size=hex(3 * page))
            opts = {"environment": dict(heap=heap)}
            result = module_options(kernel, module, opts)
            self.assertEqual(result["environment"]["heap"], heap)
            self.assertEqual(result["environment"]["kernel_page_size"], page)
            for size in (True, 0, None, page - 1, page + 4095, 64 << 20):
                bad = {"environment": dict(heap=dict(heap, vmalloc_size=size))}
                with self.subTest(arch=arch, size=size), self.assertRaisesRegex(ValueError, "vmalloc_size"):
                    module_options(kernel, module, bad)
        with self.assertRaisesRegex(ValueError, "kernel_page_size"):
            module_options(self.kernel, self.module, opts)
        opts["environment"]["kernel_page_size"] = 16384
        self.assertEqual(module_options(self.kernel, self.module, opts)["environment"]["heap"], heap)

    def test_linked_heap_is_scoped_to_module_ids(self):
        links = {"phy": ["__kmalloc", "kmalloc_trace", "kfree"]}
        slot = dict(offset=8, size=64)
        heap = dict(size=4096, fill=165, kmalloc_caches=[slot], linked_imports=links)
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, module = dict(self.kernel, arch=arch), dict(self.module, arch=arch)
            for providers in (dict(dependency_ids=["phy"]), dict(resolve_dependencies=True)):
                opts = {"environment": dict(heap=heap, **providers)}
                result = module_options(kernel, module, opts, kernel_id="core")
                self.assertEqual(result["environment"]["heap"], heap)
                with self.assertRaisesRegex(ValueError, "kernel-id"):
                    module_options(kernel, module, opts)
            for bad in ({}, [], {"phy": []}, {"phy": [True]}, {"phy": ["kfree", "kfree"]},
                        {"unknown": ["__kmalloc"]}, {"core": ["kfree"]}):
                opts = {"environment": dict(heap=dict(heap, linked_imports=bad), dependency_ids=["phy"])}
                with self.subTest(arch=arch, links=bad), self.assertRaisesRegex(ValueError, "linked_imports"):
                    module_options(kernel, module, opts, kernel_id="core")
            for bad in ([], [slot, slot], [{}], [dict(slot, offset=4096)], [dict(slot, size=0)],
                        [dict(slot, offset=2 if arch == "x86" else 4)]):
                opts = {"environment": dict(heap=dict(heap, kmalloc_caches=bad), dependency_ids=["phy"])}
                with self.subTest(arch=arch, slots=bad), self.assertRaisesRegex(ValueError, "kmalloc_caches"):
                    module_options(kernel, module, opts, kernel_id="core")

    def test_driver_environment_requires_a_standalone_module(self):
        settings = {
            "driver_policy": {"usb_disabled": False, "drm_debug": 0, "debugfs": "off",
                              "pci_devices": "none"},
            "random_bytes_hex": "12345678",
            "module_requests": [{"name": "nhc_udp", "wait": False, "result": -2}],
            "deferred_work": [{"work": "task", "function": "worker",
                               "queue": "0x4B000000", "cpu": 32}],
            "driver_registrations": [{"bus": "hid", "driver": "panel", "errno": 0,
                                      "module_name": "panel"}],
            "dmi": {"board_name": "K1"},
        }
        result = module_options(self.kernel, self.module, {"environment": settings})
        for key, value in settings.items():
            with self.subTest(key=key):
                self.assertEqual(result["environment"][key], value)
                with self.assertRaisesRegex(ValueError, key):
                    module_options(self.kernel, None, {"environment": {key: value}})

    def test_socket_allocator_uses_anonymous_fields_and_atomic_refs(self):
        def field(name, at, width, spelling, bit=0, bits=None):
            member = dict(name=name, kind="field", offset=at, bitOffset=8 * at + bit,
                          size=width, type=spelling)
            if bits:
                member.update(kind="bitfield", bitWidth=bits)
            return member

        def record(name, size, *members):
            return dict(name=name, kind="struct", origin="btf", size=size,
                        members=list(members), defined=True)

        owner = dict(name="", kind="union", offset=88, bitOffset=704, members=[
            field("_skb_refdst", 88, 8, "uint64_t"),
            field("destructor", 96, 8, "void (*)(struct sk_buff *)")])
        flags = [field("cloned", 126, 1, "uint8_t", 0, 1),
                 field("fclone", 126, 1, "uint8_t", 2, 2),
                 field("head_frag", 126, 1, "uint8_t", 5, 1)]
        self.record["members"].extend([
            field("next", 0, 8, "struct sk_buff *"), field("prev", 8, 8, "struct sk_buff *"),
            field("sk", 24, 8, "struct sock *"), owner, *flags,
            field("transport_header", 194, 2, "uint16_t"), field("mac_header", 198, 2, "uint16_t"),
            field("truesize", 224, 4, "uint32_t"), field("users", 228, 4, "refcount_t")])
        types = [
            self.record,
            record("skb_shared_info", 320, field("dataref", 32, 4, "struct atomic_t")),
            dict(name="refcount_t", origin="btf", kind="typedef", size=4, target="struct refcount_struct"),
            record("refcount_struct", 4, field("refs", 0, 4, "struct atomic_t")),
            record("atomic_t", 4, field("counter", 0, 4, "int32_t"))]
        expected = dict(sk=24, _skb_refdst=88, destructor=96, cloned=126,
                        transport_header=194, mac_header=198, truesize=224, users=228,
                        shared_size=320, dataref=32)
        self.assertEqual(socket_allocator_layout(types), expected)
        self.record["members"].extend([field("_nfct", 104, 8, "uint64_t"),
                                       field("active_extensions", 127, 1, "uint8_t")])
        expected.update(_nfct=104, active_extensions=127)
        self.assertEqual(socket_allocator_layout(types), expected)
        with self.assertRaisesRegex(ValueError, "dev"):
            socket_allocator_layout(types, netdev=True)
        self.record["members"].append(field("dev", 16, 8, "struct net_device *"))
        self.assertEqual(socket_allocator_layout(types, netdev=True), dict(expected, dev=16))
        self.assertEqual(socket_allocator_layout(types), expected)
        self.record["members"].pop()
        control = field("cb", 40, 48, "char [48]")
        self.record["members"].append(control)
        self.assertEqual(socket_allocator_layout(types), dict(expected, cb=40))
        for member, key, value in [(control, "size", 4), (control, "type", "char *"),
                                   (control, "bitOffset", 322), (control, "offset", 44),
                                   (owner["members"][0], "offset", 0), (flags[0], "bitWidth", 2),
                                   (flags[1], "bitOffset", 1012), (flags[2], "type", "uint16_t"),
                                   (types[1]["members"][0], "offset", 320),
                                   (types[2], "target", "int32_t"), (types[3], "size", 8),
                                   (types[4]["members"][0], "type", "uint32_t")]:
            previous = member[key]
            member[key] = value
            with self.subTest(field=member["name"]), self.assertRaises(ValueError):
                socket_allocator_layout(types)
            member[key] = previous
        self.record["members"].append(flags[0])
        with self.assertRaisesRegex(ValueError, "cloned"):
            socket_allocator_layout(types)

    def test_socket_allocator_requires_explicit_capacity_and_consistent_layout(self):
        header = socket_buffer_layout([self.record])
        allocator = dict(shared_size=320, dataref=32, users=228, truesize=224, sk=24,
                         _skb_refdst=88, destructor=96, cloned=126, mac_header=198, transport_header=194)
        entry = dict(size=42, capacity=128)
        request = dict(alignment=64, capacities=[entry])
        base = dict(heap=dict(size=16384, fill=0), skb_allocator=request)

        def prepare(options):
            return module_options(self.kernel, self.module, {"environment": options},
                                  layout_reader=lambda: header, allocator_reader=lambda: allocator)

        options = prepare(base)
        self.assertNotIn("layout", request)
        self.assertEqual(options["environment"]["skb_allocator"], dict(request, layout=allocator))
        self.assertEqual(prepare(options["environment"]), options)
        allocator["cb"] = 40
        self.assertEqual(prepare(base)["environment"]["skb_allocator"]["layout"]["cb"], 40)
        self.assertEqual(prepare(options["environment"]), options)
        with self.assertRaisesRegex(ValueError, "conflicts"):
            prepare(dict(base, skb_allocator=dict(request, layout=dict(allocator, cb=32))))
        del allocator["cb"]
        with self.assertRaisesRegex(ValueError, "skb_allocator"):
            prepare(dict(skb_allocator=request))
        with self.assertRaisesRegex(ValueError, "skb_allocator"):
            module_options(self.kernel, self.module, {"environment": dict(base, sk_buff_layout=header)})
        with self.assertRaisesRegex(ValueError, "skb_allocator"):
            module_options(self.kernel, None, {"environment": dict(skb_allocator=request)})
        for change in (dict(alignment=24), dict(alignment=8192), dict(capacities=[]),
                       dict(capacities=[dict(entry, capacity=32)]),
                       dict(capacities=[entry, dict(entry, size="0x2a")]),
                       dict(layout=dict(allocator, users=224)), dict(extra=0)):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "skb_allocator"):
                prepare(dict(base, skb_allocator=dict(request, **change)))

        rx = dict(padding=64, capacities=[dict(size=42, capacity=128, head_frag=True)])
        with self.assertRaisesRegex(ValueError, "dev"):
            prepare(dict(base, skb_allocator=dict(request, netdev=rx)))
        allocator["dev"] = 16
        for regular in ({}, {"capacities": [entry]}):
            request_rx = dict(alignment=64, netdev=rx, **regular)
            prepared = prepare(dict(base, skb_allocator=request_rx))["environment"]
            self.assertEqual(prepared["skb_allocator"], dict(request_rx, layout=allocator))
        for invalid in (dict(rx, padding=48), dict(rx, capacities=[entry]),
                        dict(rx, capacities=[dict(entry, head_frag=1)]),
                        dict(rx, capacities=[dict(entry, capacity=64, head_frag=True)])):
            with self.subTest(invalid=invalid), self.assertRaisesRegex(ValueError, "skb_allocator"):
                prepare(dict(base, skb_allocator=dict(request, netdev=invalid)))

    def test_standalone_layout_preserves_existing_execution_settings(self):
        self.kernel["linux_arm64_image"] = {"page_size": 16384}
        layout = socket_buffer_layout([self.record])
        options = {"environment": {"module_id": "driver", "heap": {"size": 65536, "fill": 0}},
                   "run": {"pause_stages": ["loaded"]}}
        result = module_options(self.kernel, self.module, options,
                                gki_from_image=True, layout_reader=lambda: layout)
        self.assertEqual(layout, dict(self.fields, size=240))
        self.assertEqual(result["environment"],
                         dict(kind="linux-kernel", module_id="driver", heap={"size": 65536, "fill": 0},
                              gki="android15-6.6", kernel_page_size=16384, tick_hz=300,
                              sk_buff_layout=layout))
        self.assertEqual(result["run"], options["run"])
        self.assertNotIn("tick_hz", options["environment"])
        self.assertEqual(module_options(self.kernel, self.module, result,
                                        layout_reader=lambda: layout), result)

    def test_x64_requires_no_guessed_ticks_or_android_branch(self):
        kernel, _ = images("x86_64")
        del kernel["linux_config"]
        del kernel["linux_identity"]["android_branch"]
        module = dict(self.module, arch="x86_64")
        self.assertEqual(module_options(kernel, module, {}), {"environment": {
            "kind": "linux-kernel", "module_id": "linux.target", "kernel_page_size": 4096}})
        with self.assertRaisesRegex(ValueError, "no Android branch"):
            module_options(kernel, module, {}, gki_from_image=True)

    def test_i386_stack_entry_abi_requires_an_explicit_scalar_target(self):
        kernel, _ = images("x86")
        module = dict(self.module, arch="x86")
        name = "linux_kernel_i386_cdecl"
        env = dict(entry_abi=name, symbol="stack_sum", arguments=[1, 2, {"u64": "0x1234567887654321"}, 4],
                   return_u64=True)
        for target in (module, None):
            for abi in (name, "linux_kernel_i386"):
                result = module_options(kernel, target, {"environment": dict(env, entry_abi=abi)})
                self.assertEqual(result["environment"]["entry_abi"], abi)
                self.assertEqual(result["environment"]["arguments"], env["arguments"])
            for bad in (dict(entry_abi=name), dict(env, symbol="init_module"),
                        dict(env, entry_abi=True), dict(env, entry_abi="cdecl")):
                with self.assertRaisesRegex(ValueError, "entry_abi"):
                    module_options(kernel, target, {"environment": bad})
        for arch in ("x86_64", "aarch64"):
            other, _ = images(arch)
            with self.assertRaisesRegex(ValueError, "entry_abi"):
                module_options(other, None, {"environment": env})

    def test_i386_image_options_do_not_assume_a_64_bit_driver(self):
        kernel, _ = images("x86")
        options = {"environment": {"arguments": [42], "symbol": "int_sqrt"}}
        for enable in (False, True):
            run = {"enable_resource_pauses": enable, "pause_stages": ["loaded"]}
            self.assertEqual(module_options(kernel, None, dict(options, run=run))["run"], run)
        env = module_options(kernel, None, options)["environment"]
        self.assertEqual(env, dict(options["environment"], kind="linux-kernel",
                                   module_id="linux.target"))
        with self.assertRaisesRegex(ValueError, "i386"):
            module_options(kernel, None, {"environment": {"current_task": {"size": 4096}}})
        module = dict(self.module, arch="x86")
        self.assertEqual(module_options(kernel, module, options)["environment"],
                         dict(env, kernel_page_size=4096, tick_hz=300))
        heap = dict(size=4096, fill=165, kmalloc_caches=[dict(offset=4092, size=64)])
        opts = {"environment": dict(options["environment"], heap=heap)}
        self.assertEqual(module_options(kernel, module, opts)["environment"]["heap"], heap)
        requests = [{"name": "nhc_udp", "wait": False, "result": -2}]
        opts = {"environment": {"module_requests": requests}}
        self.assertEqual(module_options(kernel, module, opts)["environment"]["module_requests"],
                         requests)
        tables = [dict(textsearch="kmp_ops", name="kmp", init="kmp_init", find="kmp_find",
                       get_pattern="kmp_get_pattern", get_pattern_len="kmp_get_pattern_len", errno=0)]
        opts = {"environment": {"driver_registrations": tables}}
        self.assertEqual(module_options(kernel, module, opts)["environment"]["driver_registrations"],
                         tables)
        notify = dict(netdevice_notifier="observer", callback="network_event", errno=0)
        env = {"driver_registrations": [notify], "driver_policy": {"network_devices": "none"}}
        self.assertEqual(module_options(kernel, module, {"environment": env})
                         ["environment"]["driver_registrations"], [notify])
        with self.assertRaisesRegex(ValueError, "driver_policy"):
            module_options(kernel, module,
                           {"environment": {"driver_policy": {"pci_devices": "some"}}})
        for other in ([dict(proto="test")], [*tables, dict(misc="misc")], "ops", [None]):
            with self.assertRaisesRegex(ValueError, "i386"):
                module_options(kernel, module, {"environment": {"driver_registrations": other}})
        with self.assertRaisesRegex(ValueError, "i386"):
            module_options(kernel, module, {}, driver_reader=lambda: self.fail("unexpected read"))

    def test_uart_driver_and_idle_usb_requests_use_matching_abi(self):
        serial = dict(uart_driver="sample", driver_name="uart-demo", dev_name="ttyTest",
                      major=0, minor=0, nr=32, state=0x35000000, tty_driver=0x35100000, errno=0)
        env = dict(usb_urb_size="btf", heap={"size": 4096, "fill": 165}, driver_registrations=[serial])
        imports = [dict(name=name, kind="function", branches=1)
                   for name in ("usb_alloc_urb", "uart_register_driver")]

        def plan(table):
            return driver_types(env, "aarch64", lambda: dict(arch="aarch64", imports=table))

        names = plan(imports)
        self.assertEqual(set(names), {"urb", "usb_iso_packet_descriptor", "kref", "uart_driver"})
        for missing in (imports[:1], imports[1:]):
            with self.assertRaisesRegex(ValueError, "direct"):
                plan(missing)

        def field(key, pos, size, spelling):
            return dict(kind="field", name=key, offset=pos, bitOffset=pos * 8,
                        size=size, type=spelling)

        def record(name, size, *fields):
            return dict(origin="btf", name=name, defined=True, kind="struct", size=size,
                        members=list(fields))

        uart = record("uart_driver", 64,
                      field("owner", 0, 8, "struct module *"),
                      field("driver_name", 8, 8, "const char *"),
                      field("dev_name", 16, 8, "const char *"),
                      field("major", 24, 4, "int32_t"), field("minor", 28, 4, "int32_t"),
                      field("nr", 32, 4, "int32_t"), field("cons", 40, 8, "struct console *"),
                      field("state", 48, 8, "struct uart_state *"),
                      field("tty_driver", 56, 8, "struct tty_driver *"))
        ref = record("kref", 4, field("refcount", 0, 4, "refcount_t"))
        packet = record("usb_iso_packet_descriptor", 16)
        for size in (184, 192, 216, 224):
            urb = record("urb", size,
                         field("kref", 0, 4, "struct kref"),
                         field("urb_list", 24, 16, "struct list_head"),
                         field("anchor_list", 40, 16, "struct list_head"),
                         field("iso_frame_desc", size, 0, "struct usb_iso_packet_descriptor [0]"))
            records = [urb, uart, ref, packet]
            layout = driver_layouts(records, names)
            self.assertEqual(layout, {"usb_urb_size": size})
            opts = module_options(self.kernel, self.module, {"environment": env},
                                  driver_reader=lambda: layout)
            self.assertEqual(opts["environment"]["usb_urb_size"], size)
            self.assertEqual(env["usb_urb_size"], "btf")
            for entry in (urb, uart, ref):
                for item in entry["members"]:
                    item["offset"] += 1
                    with self.assertRaises(ValueError):
                        driver_layouts(records, names)
                    item["offset"] -= 1
            with self.assertRaises(ValueError):
                driver_layouts(records[:-1] + [dict(packet, size=32)], names)
        with self.assertRaisesRegex(ValueError, "usb_urb_size"):
            module_options(self.kernel, self.module, {"environment": env})
        for bad in (dict(env, usb_urb_size=208), dict(usb_urb_size=184)):
            with self.assertRaisesRegex(ValueError, "usb_urb_size"):
                module_options(self.kernel, self.module, {"environment": bad})

        usb = dict(usb_urb_size="btf", heap=env["heap"])
        kernel, module = images("x86")[0], dict(self.module, arch="x86")
        names = driver_types(usb, "x86", lambda: dict(arch="x86", imports=imports[:1]))
        self.assertEqual(driver_btf_types(names, "x86", module_btf=True),
                         ["urb", "usb_iso_packet_descriptor", "kref"])
        with self.assertRaisesRegex(ValueError, "direct"):
            driver_types(usb, "x86", lambda: dict(arch="x86", imports=imports[1:]))
        for size in (124, 132):
            urb = record("urb", size,
                         field("kref", 0, 4, "struct kref"),
                         field("urb_list", 20, 8, "struct list_head"),
                         field("anchor_list", 28, 8, "struct list_head"),
                         field("iso_frame_desc", size, 0, "struct usb_iso_packet_descriptor [0]"))
            records = [urb, ref, packet]
            layout = driver_layouts(records, names, i386=True)
            self.assertEqual(layout, {"usb_urb_size": size})
            opts = module_options(kernel, module, {"environment": usb}, driver_reader=lambda: layout,
                                  driver_objects=lambda env: None)
            self.assertEqual(opts["environment"]["usb_urb_size"], size)
            with self.assertRaises(ValueError):
                driver_layouts(records, names)
            for item in urb["members"]:
                item["offset"] += 4
                with self.assertRaises(ValueError):
                    driver_layouts(records, names, i386=True)
                item["offset"] -= 4
        for bad in (dict(usb, usb_urb_size=184), dict(usb_urb_size=132)):
            with self.assertRaisesRegex(ValueError, "usb_urb_size"):
                module_options(kernel, module, {"environment": bad})

    def test_serial_registration_matches_guest_word_width(self):
        row = dict(uart_driver="serial", driver_name="uart", dev_name="ttyDemo",
                   major=240, minor=12, nr=2, state=0x35000000, tty_driver=0x35100000, errno=0)
        for arch in ("x86", "x86_64", "aarch64"):
            def prepare(entry):
                env = {"driver_registrations": [entry]}
                return module_options(images(arch)[0], dict(self.module, arch=arch),
                                      {"environment": env})["environment"]
            self.assertEqual(prepare(row)["driver_registrations"], [row])
            failed = {k: v for k, v in row.items() if k not in ("state", "tty_driver")}
            failed["errno"] = 12
            self.assertEqual(prepare(failed)["driver_registrations"], [failed])
            for bad in (dict(row, errno=12), dict(row, tty_driver=row["state"]),
                        dict(row, nr=0), dict(row, minor=(1 << 20) - 1), dict(row, major=512),
                        dict(row, state=3), dict(row, driver_name="")):
                with self.subTest(arch=arch, row=bad), self.assertRaises(ValueError):
                    prepare(bad)
            if arch == "x86":
                with self.assertRaises(ValueError):
                    prepare(dict(row, state=1 << 32))

    def test_kernel_thread_requires_explicit_task_identity_and_schedule(self):
        thread = dict(function="threadfn", name="worker", data="arg", node=-1, errno=0,
                      stop_check=2, task={"size": 4096})
        env = dict(current_task={"size": 4096}, kernel_thread=thread)

        def prepare(spec):
            return module_options(self.kernel, self.module,
                                  {"environment": dict(env, kernel_thread=spec)})["environment"]

        self.assertEqual(prepare(thread)["kernel_thread"], thread)
        bound = dict(thread, name="work/0", name_format="work/%u", bind_cpu=0, nice=-20)
        self.assertEqual(prepare(bound)["kernel_thread"], bound)
        for key, value in (("name_format", "work/%s"), ("name_format", "work/%u%u"),
                           ("name_format", "other/%d"), ("bind_cpu", True), ("bind_cpu", 1),
                           ("nice", -21), ("nice", 20), ("nice", False)):
            with self.subTest(key=key, value=value), self.assertRaisesRegex(ValueError, "kernel_thread"):
                prepare(dict(bound, **{key: value}))
        failed = dict(function="fn", data=0, node=0, errno=12, name="worker")
        self.assertEqual(prepare(failed)["kernel_thread"], failed)
        for key, value in (("name", "%s"), ("function", ""), ("data", False),
                           ("data", 42), ("node", -2), ("node", True), ("errno", 12),
                           ("stop_check", 0), ("wake_queue", "ready"), ("unknown", 1),
                           ("task", {"size": 8192}), ("task", {"size": 4096, "bytes_hex": "z0"})):
            with self.subTest(key=key, value=value), self.assertRaisesRegex(ValueError, "kernel_thread"):
                prepare(dict(thread, **{key: value}))
        with self.assertRaisesRegex(ValueError, "kernel_thread"):
            module_options(self.kernel, None, {"environment": env})
        with self.assertRaisesRegex(ValueError, "kernel_thread"):
            module_options(self.kernel, self.module, {"environment": env}, kernel_id="host")

        for arch in ("x86_64", "x86"):
            kernel = images(arch)[0]
            child = dict(failed, errno=0)
            config = module_options(kernel, dict(self.module, arch=arch),
                                    {"environment": {"kernel_thread": child}})
            self.assertEqual(config["environment"]["kernel_thread"], child)

    def test_heap_class_layout_supplies_only_the_observed_size(self):
        row = dict(heap_class="demo", class_release="driver_release", errno=0)
        env = dict(driver_registrations=[row])
        table = dict(arch="aarch64", imports=[dict(name="__class_register", branches=1, kind="function")])
        self.assertEqual(driver_types(env, "aarch64", lambda: table), ["class"])
        with self.assertRaisesRegex(ValueError, "class registration"):
            driver_types(env, "aarch64", lambda: dict(arch="aarch64", imports=[]))

        def prepare(entry, **args):
            config = {"environment": {"driver_registrations": [entry]}}
            return module_options(self.kernel, self.module, config, **args)["environment"]

        layout = {"class_create": {"class_size": 120}}
        prepared = prepare(row, driver_reader=lambda: layout)
        self.assertEqual(prepared["driver_registrations"], [dict(row, class_size=120)])
        self.assertNotIn("class_size", row)
        for bad in (dict(row, class_size=96), dict(row, class_release=""),
                    dict(row, dev_release="driver_release"), dict(row, extra=1)):
            with self.subTest(row=bad), self.assertRaisesRegex(ValueError, "heap_class"):
                prepare(bad, driver_reader=lambda: layout)
        with self.assertRaisesRegex(ValueError, "class_size"):
            prepare(row)

    def test_cpuid_queries_match_width_and_guest_pv_callback(self):
        row = dict(op="cpuid", leaf=5, subleaf=0, eax=64, ebx=128, ecx=3, edx="0x20")
        pv = dict(row, op="pv_cpuid")
        env = dict(x86_cpuid=dict(queries=[pv]), import_data=dict(pv_ops=dict(size=4096)))
        data = dict(name="pv_ops", kind="unspecified", branches=0, other=3, addresses=0)
        kernel = images("x86_64")[0]
        module = dict(self.module, arch="x86_64")

        def prepare(cpu, **options):
            return module_options(kernel, module, {"environment": dict(env, x86_cpuid=cpu)}, **options)

        def types(call):
            return driver_types(env, "x86_64", lambda: dict(arch="x86_64", imports=[call]))

        names = types(data)
        self.assertEqual(names, ["paravirt_patch_template", "pv_cpu_ops"])
        for bad in (dict(data, branches=1), dict(data, kind="function"), dict(data, other=0),
                    dict(data, other=-1), dict(data, name="other")):
            with self.assertRaisesRegex(ValueError, "pv_ops"):
                types(bad)
        signature = "void (*)(uint32_t *, uint32_t *, uint32_t *, uint32_t *)"
        for off, size in ((168, 232), (176, 240)):
            outer = self.table(names[0], 672, [("cpu", 0, size, "struct pv_cpu_ops")])
            inner = self.table(names[1], size, [("cpuid", off, 8, signature)])
            derived = driver_layouts([outer, inner], names)
            output = prepare(env["x86_cpuid"], driver_reader=lambda: derived)
            self.assertEqual(output["environment"]["x86_cpuid"]["pv_ops_offset"], off)
            self.assertNotIn("pv_ops_offset", env["x86_cpuid"])
            with self.assertRaisesRegex(ValueError, "pv_ops_offset"):
                prepare(dict(queries=[pv], pv_ops_offset=off + 8), driver_reader=lambda: derived)
            for field in (("cpuid", off, 8, "void (*)(void)"), ("cpuid", off + 1, 8, signature),
                          ("cpuid", size, 8, signature)):
                with self.assertRaises(ValueError):
                    driver_layouts([outer, self.table(names[1], size, [field])], names)
        prepare(dict(queries=[row, pv], pv_ops_offset=168))
        for bad in ([], [row] * 4097, [False], [dict(row, op="other")], [dict(row, eax=True)],
                    [dict(row, edx=1 << 32)], [dict(row, leaf=-1)], [dict(row, extra=0)], [pv]):
            with self.assertRaises(ValueError):
                prepare(dict(queries=bad))
        for slot in (0, 4096, 167, True):
            with self.assertRaises(ValueError):
                prepare(dict(queries=[pv], pv_ops_offset=slot))
        for page in (None, dict(size=1), dict(size=4096, writable=True),
                     dict(size=4096, bytes_hex="00" * 169 + "01")):
            invalid = dict(env, x86_cpuid=dict(queries=[pv], pv_ops_offset=168),
                           import_data=dict(pv_ops=page))
            with self.assertRaisesRegex(ValueError, "pv_cpuid"):
                module_options(kernel, module, {"environment": invalid})
        for arch in ("x86", "aarch64"):
            target = images(arch)[0], dict(self.module, arch=arch)
            native = {"environment": dict(x86_cpuid=dict(queries=[row]))}
            if arch == "x86":
                module_options(*target, native)
            else:
                with self.assertRaisesRegex(ValueError, "x86_cpuid"):
                    module_options(*target, native)
            with self.assertRaises(ValueError):
                module_options(*target, {"environment": dict(env, x86_cpuid=dict(queries=[pv], pv_ops_offset=168))})

    def test_net_device_fields_are_taken_from_the_selected_kernel(self):
        record = dict(net_device="nd%d", unit=3, ifindex=7, errno=0, setup="configure",
                      ops="methods", start_xmit="transmit", header_ops="0x4d00e000")
        env = dict(driver_registrations=[record], heap=dict(size=4096, fill=165),
                   import_data=dict(init_net=dict(size=4096)),
                   import_kinds=dict(eth_mac_addr="opaque", eth_validate_addr="opaque"))

        def imports():
            return dict(arch="aarch64", imports=[dict(name="alloc_netdev_mqs", kind="function", branches=1)])
        names = driver_types(env, "aarch64", imports)
        self.assertEqual(names, ["net_device", "net_device_ops", "possible_net_t"])
        dev = self.table("net_device", 512, [
            ("name", 0, 16, "char [16]"),
            ("flags", 16, 4, "uint32_t"),
            ("priv_flags", 24, 8, "uint64_t"),
            ("netdev_ops", 32, 8, "const struct net_device_ops *"),
            ("ifindex", 40, 4, "int32_t"),
            ("hard_header_len", 44, 2, "uint16_t"),
            ("mtu", 20, 4, "uint32_t"),
            ("min_mtu", 48, 4, "uint32_t"),
            ("max_mtu", 52, 4, "uint32_t"),
            ("type", 46, 2, "uint16_t"),
            ("min_header_len", 56, 1, "uint8_t"),
            ("name_assign_type", 57, 1, "uint8_t"),
            ("header_ops", 64, 8, "const struct header_ops *"),
            ("addr_len", 58, 1, "uint8_t"),
            ("dev_addr", 72, 8, "const uint8_t *"),
            ("broadcast", 80, 32, "uint8_t [32]"),
            ("num_tx_queues", 112, 4, "uint32_t"),
            ("real_num_tx_queues", 116, 4, "uint32_t"),
            ("num_rx_queues", 120, 4, "uint32_t"),
            ("real_num_rx_queues", 124, 4, "uint32_t"),
            ("tx_queue_len", 128, 4, "uint32_t"),
            ("reg_state", 59, 1, "u8"),
            ("needs_free_netdev", 60, 1, "bool"),
            ("priv_destructor", 136, 8, "void (*)(struct net_device *)"),
            ("nd_net", 144, 8, "struct possible_net_t"),
            ("dev_addr_shadow", 152, 32, "u8 [32]"),
        ])
        ops = self.table("net_device_ops", 96, [
            ("ndo_init", 0, 8, "int32_t (*)(struct net_device *)"),
            ("ndo_uninit", 8, 8, "void (*)(struct net_device *)"),
            ("ndo_start_xmit", 32, 8, "netdev_tx_t (*)(struct sk_buff *, struct net_device *)"),
            ("ndo_set_mac_address", 72, 8, "int32_t (*)(struct net_device *, void *)"),
            ("ndo_validate_addr", 80, 8, "int32_t (*)(struct net_device *)"),
        ])
        net = self.table("possible_net_t", 8, [("net", 0, 8, "struct net *")])
        records = [dev, ops, net]
        layouts = driver_layouts(records, names)
        expected = dict(size=512, ops_size=96, **{m["name"]: m["offset"] for m in dev["members"]})
        self.assertEqual(layouts["net_device"], expected)

        def prepare(config=env, kernel=self.kernel, module=self.module):
            return module_options(kernel, module, {"environment": config}, driver_reader=lambda: layouts)
        out = prepare()["environment"]
        self.assertEqual(out["driver_registrations"], [dict(record, layout=expected)])
        self.assertNotIn("layout", record)
        for row in records:
            for field in row["members"]:
                field["bitOffset"] += 1
                with self.assertRaises(ValueError):
                    driver_layouts(records, names)
                field["bitOffset"] -= 1
        for bad in (dict(layout=dict(expected, name=184)), dict(net_device="eth%d%d"),
                    dict(net_device="longlonglong%d", unit=32767), dict(unit=32768),
                    dict(errno=1), dict(ifindex=0), dict(start_xmit="configure"),
                    dict(header_ops=0), dict(header_ops=9)):
            with self.assertRaisesRegex(ValueError, "net_device"):
                prepare(dict(env, driver_registrations=[dict(record, **bad)]))
        for bad in (dict(driver_registrations=[record, record]), dict(import_data={}),
                    dict(import_kinds={}), dict(driver_policy=dict(network_devices=[]))):
            with self.assertRaisesRegex(ValueError, "net_device"):
                prepare(dict(env, **bad))
        with self.assertRaisesRegex(ValueError, "i386 layout queries"):
            prepare(env, dict(self.kernel, arch="x86"), dict(self.module, arch="x86"))

        # Older kernels store reg_state in the low byte of an enum.
        fields = {m["name"]: m for m in dev["members"]}
        state = fields["reg_state"]
        state.update(kind="bitfield", type="enum /* anonymous */", size=4, offset=188,
                     bitOffset=188 * 8, storageOffset=188, bitWidth=8)
        self.assertEqual(driver_layouts(records, names)["net_device"]["reg_state"], 188)
        state["bitWidth"] = 7
        with self.assertRaisesRegex(ValueError, "reg_state"):
            driver_layouts(records, names)
        state["bitWidth"] = 8

        # Newer kernels can place priv_flags in an anonymous union at byte zero.
        fields["name"].update(offset=192, bitOffset=192 * 8)
        flags = fields["priv_flags"]
        dev["members"].remove(flags)
        flags.update(kind="bitfield", offset=0, bitOffset=0, bitWidth=32, storageOffset=0)
        inner = dict(kind="struct", name="", offset=0, bitOffset=0, size=8, members=[flags])
        dev["members"].append(dict(inner, kind="union", members=[inner]))
        layout = driver_layouts(records, names)["net_device"]
        self.assertEqual((layout["name"], layout["priv_flags"]), (192, 0))
        flags["bitWidth"] = 31
        with self.assertRaisesRegex(ValueError, "priv_flags"):
            driver_layouts(records, names)

    def test_network_proc_files_require_the_callback_owner_and_live_parent(self):
        ops = dict(pernet_subsys="spaces", init="start", exit="stop", dependency_id="can",
                   net_size=4480, proc_net_offset=248)
        root = dict(proc_net_mkdir="demo", parent="0x48001000", directory="0x48002000")
        stats = dict(proc_create_net_single="stats", parent=root["directory"], file="0x48003000",
                     show="show_stats", mode=420, data=0)
        reset = dict(stats, proc_create_net_single="reset", file=0, mode="0x124", data=3)
        env = dict(symbol="init_module", cleanup=True, dependency_ids=["can"], dependency_lifecycle=["can"],
                   driver_registrations=[ops, root, stats, reset])
        self.assertEqual(driver_object_groups(env, "aarch64"), {"can": dict(driver_registrations=env["driver_registrations"])})
        calls = [dict(name=k, branches=1, kind="function") for k in ("register_pernet_subsys", "_proc_mkdir")]
        tables = {"can": (self.module, dict(arch="aarch64", imports=calls))}
        with self.assertRaisesRegex(ValueError, "proc_create_net_single"):
            scoped_driver_types(env, "aarch64", self.fail, lambda: tables)
        calls.append(dict(name="proc_create_net_single", branches=8, kind="function"))
        names = scoped_driver_types(env, "aarch64", self.fail, lambda: tables)
        self.assertEqual(names, ["pernet_operations", "net", "list_head"])

        def check(records):
            options = {"environment": dict(env, driver_registrations=records)}
            return module_options(self.kernel, self.module, options)["environment"]["driver_registrations"]

        self.assertEqual(check(env["driver_registrations"]), env["driver_registrations"])
        for fields in (dict(mode=0o1000), dict(mode=True), dict(show=""), dict(data=-1),
                       dict(proc_create_net_single="a/b"), dict(parent=0), dict(parent=root["parent"]),
                       dict(parent=stats["file"]), dict(directory=0), dict(file=3), dict(file=stats["file"]),
                       dict(file="0x30002000"), dict(data=1 << 64), dict(dependency_id="can")):
            with self.subTest(fields=fields), self.assertRaises(ValueError):
                check([ops, root, stats, dict(reset, **fields)])
        for rows in ([ops, stats, root], [ops, dict(root, directory=0), stats],
                     [ops, root, dict(misc="other", errno=0), stats]):
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                check(rows)

    def test_pernet_timer_uses_checked_nested_btf_fields(self):
        ops = self.table("pernet_operations", 64, [
            ("list", 0, 16, "struct list_head"), ("init", 16, 8, "int32_t (*)(struct net *)"),
            ("pre_exit", 24, 8, "void (*)(struct net *)"), ("exit", 32, 8, "void (*)(struct net *)"),
            ("exit_batch", 40, 8, "void (*)(struct list_head *)"),
            ("id", 48, 8, "uint32_t *"), ("size", 56, 8, "size_t")])
        links = self.table("list_head", 16, [("next", 0, 8, "struct list_head *"),
                                             ("prev", 8, 8, "struct list_head *")])
        hlist = self.table("hlist_node", 16, [("next", 0, 8, "struct hlist_node *"),
                                              ("pprev", 8, 8, "struct hlist_node **")])
        timer = self.table("timer_list", 40, [
            ("entry", 0, 16, "struct hlist_node"), ("expires", 16, 8, "uint64_t"),
            ("function", 24, 8, "void (*)(struct timer_list *)"), ("flags", 32, 4, "u32")])
        net = self.table("net", 4480, [("proc_net", 248, 8, "struct proc_dir_entry *"),
                                       ("can", 4232, 168, "struct netns_can"),
                                       ("expiry", 4080, 40, "struct timer_list")])
        net["members"][1]["refers"] = "netns_can"
        can = self.table("netns_can", 168, [("stattimer", 96, 40, "struct timer_list")])
        core = [ops, links, hlist, timer, net]
        names = [r["name"] for r in core]
        item = dict(pernet_member="can.stattimer", function="update", initial="zero")
        layouts = driver_layouts(core + [can], names, pernet_member=item["pernet_member"])
        self.assertEqual(layouts["pernet_timers"], {"can.stattimer": 4328})
        self.assertEqual(driver_layouts(core, names, pernet_member="expiry")["pernet_timers"], {"expiry": 4080})
        for entry in (net["members"][1], can["members"][0]):
            old = dict(entry)
            for change in (dict(kind="union"), dict(type="void *"), dict(size=8),
                           dict(offset=4480, bitOffset=35840), dict(bitOffset=0)):
                entry.update(change)
                with self.subTest(change=change), self.assertRaises(ValueError):
                    driver_layouts(core + [can], names, pernet_member="can.stattimer")
                entry.update(old)

        def check(items, reader=lambda: layouts):
            rows = [dict(pernet_device="devices", init="start", exit="stop", net_size=4480, proc_net_offset=248),
                    dict(proc_net_mkdir="demo", parent="0x48001000", directory="0x48002000")]
            env = dict(driver_registrations=rows, jiffies=1003, module_timers=dict(items=items, poison_delta=0))
            out = module_options(self.kernel, self.module, {"environment": env}, driver_reader=reader)
            return out["environment"]["module_timers"]["items"]

        expected = dict(pernet_offset=4328, function="update", initial="zero")
        self.assertEqual(check([item]), [expected])
        self.assertEqual(check([dict(item, pernet_offset="0x10e8")]), [expected])
        self.assertIn("pernet_member", item)
        self.assertEqual(check([expected], None), [expected])
        with self.assertRaisesRegex(ValueError, "pernet_member"):
            check([item], None)
        for fields in (dict(pernet_offset=4320), dict(initial="static"), dict(timer="test"),
                       dict(pernet_member="can.stattimer.next"), dict(pernet_member="can[0]")):
            with self.subTest(fields=fields), self.assertRaisesRegex(ValueError, "pernet"):
                check([dict(item, **fields)])
        for bad in (0, 1, 216, 248, 4448, 1 << 64):
            with self.subTest(offset=bad), self.assertRaisesRegex(ValueError, "pernet timer"):
                check([dict(expected, pernet_offset=bad)])
        with self.assertRaisesRegex(ValueError, "duplicate pernet timer"):
            check([expected, dict(expected, pernet_offset=4240)])

    def test_pernet_checks_operations_and_net_generic_before_assigning_offset(self):
        record = dict(pernet_device="devices", init="start", exit="stop", id_symbol="counter",
                      private_size=8, id=3)
        data = dict(init_net=dict(size=4096, writable=True))
        env = dict(driver_registrations=[record], import_data=data)

        def imports(name):
            return dict(arch="aarch64", imports=[dict(name=name, kind="function", branches=1)])
        names = driver_types(env, "aarch64", lambda: imports("register_pernet_device"))
        self.assertEqual(names, ["pernet_operations", "net", "net_generic", "list_head"])
        with self.assertRaisesRegex(ValueError, "register_pernet_device"):
            driver_types(env, "aarch64", lambda: imports("register_pernet_subsys"))

        def nested(kind, name, size, fields):
            return dict(kind=kind, name=name, size=size, members=fields, offset=0, bitOffset=0)

        header = self.table("s", 24, [("len", 0, 4, "uint32_t"), ("rcu", 8, 16, "struct callback_head")])
        slot = self.table("slots", 8, [("ptr", 0, 0, "void *[0]")])
        union = nested("union", "", 24, [nested("struct", "s", 24, header["members"]),
                                         nested("struct", "", 0, slot["members"])])
        generic = dict(self.table("net_generic", 24, []), members=[union])
        links = self.table("list_head", 16, [("next", 0, 8, "struct list_head *"),
                                             ("prev", 8, 8, "struct list_head *")])
        for size, gen, const in ((64, 2784, False), (72, 3144, False), (72, 3680, True)):
            fields = [("list", 0, 16, "struct list_head"), ("init", 16, 8, "int32_t (*)(struct net *)"),
                      ("pre_exit", 24, 8, "void (*)(struct net *)"), ("exit", 32, 8, "void (*)(struct net *)"),
                      ("exit_batch", 40, 8, "void (*)(struct list_head *)"),
                      ("id", size - 16, 8, "uint32_t *const" if const else "uint32_t *"),
                      ("size", size - 8, 8, "const size_t" if const else "size_t")]
            if size == 72:
                fields.append(("exit_rtnl", 48, 8, "void (*)(struct net *, struct list_head *)") if const else
                              ("exit_batch_rtnl", 48, 8, "void (*)(struct list_head *, struct list_head *)"))
            ops = self.table("pernet_operations", size, fields)
            net = self.table("net", 4480, [("gen", gen, 8, "struct net_generic *")])
            records = [ops, net, generic, links]
            layouts = driver_layouts(records, names)
            opts = module_options(self.kernel, self.module, {"environment": env}, driver_reader=lambda: layouts)
            self.assertEqual(opts["environment"]["driver_registrations"], [dict(record, gen_offset=gen)])
            self.assertNotIn("gen_offset", record)

            exit_only = dict(pernet_device="devices", exit="stop", dependency_id="mac")
            base = dict(symbol="init_module", cleanup=True, dependency_ids=["mac"],
                        dependency_lifecycle=["mac"], import_data=data,
                        driver_registrations=[exit_only])
            tables = {"mac": (self.module, imports("register_pernet_device"))}
            selected = scoped_driver_types(base, "aarch64", self.fail, lambda: tables)
            self.assertEqual(selected, ["pernet_operations", "list_head"])
            lean = driver_layouts([ops, links], selected)
            self.assertNotIn("gen_offset", lean.get("pernet_operations", {}))
            result = module_options(self.kernel, self.module, {"environment": base},
                                    driver_reader=lambda: lean)
            self.assertEqual(result["environment"]["driver_registrations"], [exit_only])
            for fields in (dict(id=3), dict(private_size=8), dict(id_symbol="counter"),
                           dict(init="stop"), dict(gen_offset=gen), dict(exit=""),
                           dict(dependency_id="other")):
                other = dict(base, driver_registrations=[dict(exit_only, **fields)])
                with self.subTest(fields=fields), self.assertRaises(ValueError):
                    module_options(self.kernel, self.module, {"environment": other},
                                   driver_reader=lambda: lean)

            paired = dict(exit_only, init="start")
            invoked = dict(base, driver_registrations=[paired])
            result = module_options(self.kernel, self.module, {"environment": invoked},
                                    driver_reader=lambda: lean)
            self.assertEqual(result["environment"]["driver_registrations"], [paired])

            root = dict(proc_net_mkdir="demo", parent="0x48001000", directory="0x48002000")
            scoped = dict(invoked, driver_registrations=[paired, root])
            del scoped["import_data"]
            with self.assertRaisesRegex(ValueError, "_proc_mkdir"):
                scoped_driver_types(scoped, "aarch64", self.fail, lambda: tables)
            tables["mac"][1]["imports"].extend(imports("_proc_mkdir")["imports"])
            selected = scoped_driver_types(scoped, "aarch64", self.fail, lambda: tables)
            self.assertEqual(selected, ["pernet_operations", "net", "list_head"])
            prefix = self.table("net", 4480, [("proc_net", 248, 8, "struct proc_dir_entry *")])
            layout = driver_layouts([ops, prefix, links], selected)
            result = module_options(self.kernel, self.module, {"environment": scoped},
                                    driver_reader=lambda: layout)
            self.assertEqual(result["environment"]["driver_registrations"],
                             [dict(paired, net_size=4480, proc_net_offset=248), root])
            for change in (dict(import_data=data), dict(driver_registrations=[root, paired]),
                           dict(driver_registrations=[exit_only, root]),
                           dict(driver_registrations=[dict(paired, net_size=4096), root]),
                           dict(driver_registrations=[dict(paired, proc_net_offset=160), root]),
                           dict(driver_registrations=[paired, dict(root, parent=0)])):
                with self.subTest(change=change), self.assertRaises(ValueError):
                    module_options(self.kernel, self.module, {"environment": dict(scoped, **change)},
                                   driver_reader=lambda: layout)
            for member in (dict(offset=3), dict(offset=4480), dict(type="void *"), dict(size=4)):
                bad = dict(prefix, members=[dict(prefix["members"][0], **member)])
                with self.assertRaises(ValueError):
                    driver_layouts([ops, bad, links], selected)

            for rec in (ops, net, header, slot, links):
                for field in rec["members"]:
                    field["offset"] += 8
                    with self.assertRaises(ValueError):
                        driver_layouts(records, names)
                    field["offset"] -= 8

        for bad in ([dict(record, id=2)], [dict(record, private_size=0)], [record, record],
                    [dict(record, gen_offset=96)], [dict(record, exit="start")]):
            with self.assertRaisesRegex(ValueError, "pernet"):
                module_options(self.kernel, self.module, {"environment": dict(env, driver_registrations=bad)},
                               driver_reader=lambda: layouts)
        with self.assertRaisesRegex(ValueError, "init_net"):
            module_options(self.kernel, self.module, {"environment": dict(env, import_data={})},
                           driver_reader=lambda: layouts)

    def test_empty_rhashtable_checks_nested_layouts_and_callback_identities(self):
        entry = dict(rhashtable="cells", params="fixed", hash_function="0x4D003000",
                     resize_function="0x4D004000", work_shift=5)
        env = dict(driver_registrations=[entry])
        call = dict(name="rhashtable_init", kind="function", branches=1)
        names = driver_types(env, "aarch64", lambda: dict(arch="aarch64", imports=[call]))
        self.assertEqual(names, ["rhashtable", "rhashtable_params", "bucket_table", "work_struct",
                                 "mutex", "list_head"])
        with self.assertRaisesRegex(ValueError, "rhashtable_init"):
            driver_types(env, "aarch64", lambda: dict(arch="aarch64", imports=[]))
        with self.assertRaisesRegex(ValueError, "i386"):
            driver_types(env, "x86", lambda: dict(arch="x86", imports=[call]))
        for w, m in ((32, 32), (32, 48), (48, 48)):
            records = [
                self.table("rhashtable", 72 + w + m, [
                    ("tbl", 0, 8, "struct bucket_table *"), ("key_len", 8, 4, "uint32_t"),
                    ("max_elems", 12, 4, "uint32_t"), ("p", 16, 40, "struct rhashtable_params"),
                    ("rhlist", 56, 1, "bool"), ("run_work", 64, w, "struct work_struct"),
                    ("mutex", 64 + w, m, "struct mutex"), ("lock", 64 + w + m, 4, "spinlock_t"),
                    ("nelems", 68 + w + m, 4, "struct atomic_t")]),
                self.table("rhashtable_params", 40, [
                    ("nelem_hint", 0, 2, "u16"), ("key_len", 2, 2, "u16"),
                    ("key_offset", 4, 2, "u16"), ("head_offset", 6, 2, "u16"),
                    ("max_size", 8, 4, "uint32_t"), ("min_size", 12, 2, "u16"),
                    ("automatic_shrinking", 14, 1, "bool"), ("hashfn", 16, 8, "rht_hashfn_t"),
                    ("obj_hashfn", 24, 8, "rht_obj_hashfn_t"), ("obj_cmpfn", 32, 8, "rht_obj_cmpfn_t")]),
                self.table("bucket_table", 64, [
                    ("size", 0, 4, "uint32_t"), ("nest", 4, 4, "uint32_t"),
                    ("hash_rnd", 8, 4, "u32"), ("walkers", 16, 16, "struct list_head"),
                    ("future_tbl", 48, 8, "struct bucket_table *"),
                    ("buckets", 64, 0, "struct rhash_lock_head *[0]")]),
                self.table("work_struct", w, [("data", 0, 8, "atomic_long_t"),
                                              ("entry", 8, 16, "struct list_head"),
                                              ("func", 24, 8, "work_func_t")]),
                self.table("mutex", m, [("wait_list", 16, 16, "struct list_head")]),
                self.table("list_head", 16, [("next", 0, 8, "struct list_head *"),
                                              ("prev", 8, 8, "struct list_head *")])]
            layouts = driver_layouts(records, names)
            self.assertEqual(layouts, {"rhashtable": {"work_size": w}})
            opts = module_options(self.kernel, self.module, {"environment": env}, driver_reader=lambda: layouts)
            self.assertEqual(opts["environment"]["driver_registrations"], [dict(entry, work_size=w)])
            self.assertNotIn("work_size", entry)
            for rec in records:
                for field in rec["members"]:
                    field["offset"] += 1
                    with self.assertRaises(ValueError, msg=field["name"]):
                        driver_layouts(records, names)
                    field["offset"] -= 1
            records[0]["members"].append(dict(name="alloc_tag"))
            with self.assertRaisesRegex(ValueError, "allocation tag"):
                driver_layouts(records, names)
            with self.assertRaisesRegex(ValueError, "kernel BTF"):
                module_options(self.kernel, self.module, {"environment": dict(
                    driver_registrations=[dict(entry, work_size=80 - w)])}, driver_reader=lambda: layouts)
        good = dict(entry, work_size=32)
        for rows in ([entry], [good, good], [dict(good, work_shift=7)], [dict(good, work_size=33)],
                     [dict(good, params="cells")], [dict(good, hash_function=0)],
                     [dict(good, resize_function=entry["hash_function"])]):
            with self.assertRaisesRegex(ValueError, "rhashtable"):
                module_options(self.kernel, self.module, {"environment": dict(driver_registrations=rows)})

    def test_generic_netlink_layouts_and_assigned_ranges(self):
        entry = dict(genl_family="events", name="sensor", version=1, groups=["sample", "change"],
                     errno=0, id=33, mcgrp_offset=40)
        env = dict(driver_registrations=[entry])
        call = dict(name="genl_register_family", kind="function", branches=1)
        names = driver_types(env, "aarch64", lambda: dict(arch="aarch64", imports=[call]))
        self.assertEqual(names, ["genl_family", "genl_multicast_group"])
        with self.assertRaisesRegex(ValueError, "genl_register_family"):
            driver_types(env, "aarch64", lambda: dict(arch="aarch64", imports=[]))
        for size, owner, first, ident, step in ((104, 88, 8, 0, 16), (104, 96, 8, 0, 17),
                                                (112, 96, 8, 0, 17), (120, 96, 4, 104, 18),
                                                (160, 112, 4, 144, 17), (168, 112, 4, 144, 17)):
            fields = [("module", owner, 8, "struct module *"), ("name", first, 16, "char [16]"),
                      ("mcgrps", owner - 8, 8, "const struct genl_multicast_group *"),
                      ("version", first + 16, 4, "uint32_t"), ("id", ident, 4, "int32_t"),
                      ("mcgrp_offset", ident + 4 if ident else 32, 4, "uint32_t"),
                      ("n_mcgrps", 39 if first == 8 else 32, 1, "u8")]
            if owner == 112:
                fields.append(("sock_priv_size", 120, 8, "size_t"))
            rec = self.table(names[0], size, fields)
            group = self.table(names[1], step, [("name", 0, 16, "char [16]")])
            layouts = driver_layouts([rec, group], names)
            base = module_options(self.kernel, self.module, {"environment": env}, driver_reader=lambda: layouts)
            row, = base["environment"]["driver_registrations"]
            self.assertEqual(row, dict(entry, module_offset=owner, group_size=step))
            self.assertNotIn("module_offset", entry)
            for bad in (dict(entry, module_offset=64), dict(entry, group_size=20)):
                with self.assertRaisesRegex(ValueError, "kernel BTF"):
                    module_options(self.kernel, self.module, {"environment": dict(driver_registrations=[bad])},
                                   driver_reader=lambda: layouts)
            for field in rec["members"]:
                field["offset"] += 1
                with self.assertRaises(ValueError):
                    driver_layouts([rec, group], names)
                field["offset"] -= 1
        fixed = dict(entry, name="pmcraid", id=18, groups=["events"], mcgrp_offset=18, group_size=17)
        for arch in ("x86", "x86_64", "aarch64"):
            target = images(arch)[0], dict(self.module, arch=arch)
            row = dict(fixed, module_offset=68 if arch == "x86" else 96)
            module_options(*target, {"environment": dict(driver_registrations=[row])})
            for bad in (dict(row, id=19), dict(row, version=256), dict(row, errno=17),
                        dict(row, name="a" * 16), dict(row, name="nlctrl"),
                        dict(row, groups=["a", "a"]), dict(row, mcgrp_offset=19),
                        dict(row, name="test", id=31, mcgrp_offset=16),
                        dict(row, name="test", id=31, mcgrp_offset=0x7fffffff, groups=["a", "b"])):
                with self.assertRaises(ValueError):
                    module_options(*target, {"environment": dict(driver_registrations=[bad])})

    def test_scalar_ports_and_region_width_match_declared_imports(self):
        for arch in ("x86", "x86_64", "aarch64"):
            def prepare(**settings):
                return module_options(images(arch)[0], dict(self.module, arch=arch),
                                      {"environment": settings})

            read = dict(op="inb", port=0x2f, value=0xe9)
            write = dict(op="outw", port="0xfffe", value="0xffff")
            table = [read, write, dict(op="inl", port=0, value=0xffffffff)]
            self.assertEqual(prepare(port_io=table)["environment"]["port_io"], table)
            for bad in ([], [None], [read] * 4097, [dict(read, op="insb")], [dict(read, value=256)],
                        [dict(write, port=0xffff)], [dict(read, value=False)], [dict(read, extra=1)]):
                with self.assertRaisesRegex(ValueError, "port_io"):
                    prepare(port_io=bad)
            bits = 32 if arch == "x86" else 64
            region = dict(io_region="sensor", start=46, length=2, flags=0x400000, region="0x4a000000",
                          address_bits=bits)
            kinds = {"ioport_resource": "opaque"}
            env = prepare(driver_registrations=[region], import_kinds=kinds)["environment"]
            row = dict(name="__request_region", kind="function", branches=1)
            self.assertEqual(driver_types(env, arch, lambda: dict(arch=arch, imports=[row])), [])
            with self.assertRaisesRegex(ValueError, "__request_region"):
                driver_types(env, arch, lambda: dict(arch=arch, imports=[]))
            with self.assertRaisesRegex(ValueError, "ioport_resource"):
                prepare(driver_registrations=[region])
            for bad in (dict(region, length=0), dict(region, start=65535), dict(region, flags=1),
                        dict(region, region=3), dict(region, address_bits=16)):
                with self.assertRaises(ValueError):
                    prepare(driver_registrations=[bad], import_kinds=kinds)
            with self.assertRaisesRegex(ValueError, "duplicate"):
                prepare(driver_registrations=[region, region], import_kinds=kinds)
            with self.assertRaisesRegex(ValueError, "address_bits"):
                prepare(driver_registrations=[region], import_kinds=kinds,
                        io_mappings=dict(address_bits=64 if bits == 32 else 32,
                                         requests=[dict(op="ioremap", physical=0, size=1, fail=True)]),
                        kernel_page_size=4096)
            if arch == "x86":
                default = {k: v for k, v in region.items() if k != "address_bits"}
                with self.assertRaisesRegex(ValueError, "address_bits"):
                    prepare(driver_registrations=[default], import_kinds=kinds)
                prepare(driver_registrations=[default], import_kinds=kinds,
                        io_mappings=dict(address_bits=64, requests=[
                            dict(op="ioremap", physical=0, size=1, fail=True)]))

    def test_platform_ports_and_data_require_checked_inputs(self):
        for arch in ("x86", "x86_64", "aarch64"):
            def prepare(entry, **policy):
                return module_options(images(arch)[0], dict(self.module, arch=arch),
                                      {"environment": {"driver_registrations": [entry],
                                                       "driver_policy": dict(acpi_resource_checks="off",
                                                                             **policy)}})
            ports = [dict(start=768, length=8, name="ctrl"), dict(start=776, length=2)]
            dev = dict(platform_device="guest", id=7, device="0x4b000000", io_resources=ports,
                       resource_size=32 if arch == "x86" else 64, data_hex="0001ff03")
            env = prepare(dev)["environment"]
            self.assertEqual(env["driver_registrations"], [dev])
            calls = [dict(name=s, kind="function", branches=1) for s in
                     ("platform_device_alloc", "platform_device_add_resources", "platform_device_add_data")]
            self.assertEqual(driver_types(env, arch, lambda: dict(arch=arch, imports=calls)), [])
            with self.assertRaisesRegex(ValueError, "platform_device_add_data"):
                driver_types(env, arch, lambda: dict(arch=arch, imports=calls[:-1]))
            with self.assertRaisesRegex(ValueError, "acpi_resource_checks"):
                prepare(dev, acpi_resources_enforced=True)
            for bad in (dict(dev, io_resources=[]), dict(dev, io_resources=[dict(start=-1, length=2)]),
                        dict(dev, resources="fixed"), dict(dev, data_hex="a"), dict(dev, data_hex="zz"),
                        dict(dev, data_errno=13), dict(dev, add_errno=19, data_errno=12),
                        dict(dev, resource_size=48), dict(dev, resource_count=1)):
                with self.assertRaises(ValueError):
                    prepare(bad)

    def test_whole_pci_bar_has_no_length_argument(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel = images(arch)[0]
            if arch == "aarch64":
                kernel["linux_arm64_image"] = {"page_size": 4096}
            module = dict(self.module, arch=arch)

            def prepare(row):
                table = dict(address_bits=64, requests=[row])
                result = module_options(kernel, module, {"environment": {"io_mappings": table}})
                self.assertEqual(result["environment"]["io_mappings"], table)

            for op in ("pci_ioremap_bar", "pci_ioremap_wc_bar"):
                row = dict(op=op, device=7, bar=3, bar_start=0, bar_size=16, bytes_hex="aa" * 4096)
                prepare(row)
                prepare(dict(row, bar_start="0x100000000"))
                for bad in (dict(row, maxlen=0), dict(row, offset=0), dict(row, bar_size=0)):
                    with self.assertRaisesRegex(ValueError, "io_mappings"):
                        prepare(bad)
                if arch == "x86":
                    with self.assertRaisesRegex(ValueError, "io_mappings"):
                        prepare(dict(op=op, device=7, bar=3, bar_start=16, bar_size=1 << 32, fail=True))

    def test_pci_mappings_use_resource_addresses_and_word_sized_limits(self):
        def prepare(arch, row, bits=64, page=None):
            kernel = images(arch)[0]
            if page:
                kernel["linux_arm64_image"] = {"page_size": page}
            module = dict(self.module, arch=arch)
            table = dict(address_bits=bits, requests=[row])
            result = module_options(kernel, module, {"environment": {"io_mappings": table}})
            self.assertEqual(result["environment"]["io_mappings"], table)

        pci = dict(op="pci_iomap_range", device=7, bar=5, bar_start="0x100000fff",
                   bar_size=8192, offset=0, maxlen=2, bytes_hex="ab" * 8192)
        prepare("x86", pci)
        prepare("x86_64", dict(pci, op="pci_iomap_wc_range", bar_size=2, maxlen=0))
        shorter = dict(pci, bar_size=2, offset=1, bytes_hex="cd" * 4096)
        prepare("x86", dict(shorter, bar_start=4095), 32)
        for page in (4096, 16384, 65536):
            prepare("aarch64", dict(shorter, bytes_hex="ff" * page), page=page)
        miss = dict(op="pci_iomap_wc", device=7, bar=0, bar_start=0, bar_size=0,
                    maxlen=0, fail=True)
        prepare("x86", miss, 32)
        prepare("x86", dict(miss, op="pci_iomap", bar_start=4096, bar_size=16), 32)
        for row in (dict(pci, device=0), dict(pci, bar=6), dict(pci, physical=4096),
                    dict(pci, bar_start="0xfffffffffffffff0"), dict(pci, prot=7),
                    dict(pci, maxlen=1 << 32), dict(pci, offset=1 << 32),
                    dict(pci, offset=8192), dict(pci, bytes_hex="11" * 4096),
                    dict(pci, op="pci_iomap"), dict(miss, offset=0),
                    dict(miss, device=0xfffff001), dict(miss, fail=False)):
            with self.assertRaisesRegex(ValueError, "io_mappings"):
                prepare("x86", row)
        with self.assertRaisesRegex(ValueError, "bar_start"):
            prepare("x86", pci, 32)

    def test_io_mappings_follow_the_module_abi_and_kernel_page_size(self):
        def prepare(arch, table, page=None, **opts):
            kernel = images(arch)[0]
            if page:
                kernel["linux_arm64_image"] = {"page_size": page}
            module = dict(self.module, arch=arch)
            result = module_options(kernel, module, {"environment": {"io_mappings": table}}, **opts)
            self.assertEqual(result["environment"]["io_mappings"], table)

        read = dict(op="ioremap", physical="0x1fff", size=2, bytes_hex="a5" * 8192)
        failed = dict(op="ioremap_prot", physical="0xfffffff0", size=16, prot="0x102", fail=True)
        table = dict(address_bits=32, requests=[read, failed])
        prepare("x86", table)
        prepare("x86_64", dict(requests=[read, failed]))
        prepare("x86", dict(address_bits="64", requests=[dict(failed, physical="0x101234567")]))
        for size in (4096, 16384, 65536):
            row = dict(read, op="__ioremap_prot", prot=0, physical=size - 1,
                       bytes_hex="ab" * (size * 2))
            prepare("aarch64", dict(requests=[row]), size)
        with self.assertRaisesRegex(ValueError, "kernel_page_size"):
            prepare("aarch64", dict(requests=[failed]))
        with self.assertRaisesRegex(ValueError, "bytes_hex"):
            prepare("aarch64", dict(requests=[read]), 16384)
        with self.assertRaisesRegex(ValueError, "without kernel_id"):
            prepare("x86_64", dict(requests=[failed]), kernel_id="vmlinux")
        with self.assertRaisesRegex(ValueError, "address_bits"):
            prepare("x86_64", table)
        for bad in (None, {}, dict(requests=[read]), dict(table, requests=[]), dict(table, extra=1),
                    dict(table, requests=[failed] * 65), dict(table, address_bits=True)):
            with self.assertRaisesRegex(ValueError, "io_mappings"):
                prepare("x86", bad)
        for bad in (None, dict(read, op="__ioremap_prot", prot=2), dict(read, bytes_hex="ff"),
                    dict(read, bytes_hex="xx" * 8192), dict(read, prot=0), dict(read, size=0),
                    dict(read, fail=True), dict(failed, size=17), dict(failed, fail=1),
                    dict(failed, prot="0x100000000"), dict(failed, physical=-1),
                    dict(failed, size=(16 << 20) + 1, physical=0)):
            with self.assertRaisesRegex(ValueError, "io_mappings"):
                prepare("x86", dict(table, requests=[bad]))

    def test_i386_direct_pages_require_consistent_explicit_offsets(self):
        kernel, _ = images("x86")
        module = dict(self.module, arch="x86")

        def prepare(**data):
            return module_options(kernel, module, {"environment": dict(import_data=data)})

        page = dict(size=4096, i386_page_offset="0xc0000000")
        for start in (0x40000000, 0x78000000, 0x80000000, 0xb0000000, 0xc0000000):
            obj = dict(page, i386_page_offset=start)
            self.assertEqual(prepare(first=obj)["environment"]["import_data"]["first"], obj)
        for start in (0, 1, 0xc0002000, "0x100000000", "0xG", None, False):
            with self.assertRaisesRegex(ValueError, "i386_page_offset"):
                prepare(first=dict(page, i386_page_offset=start))
        with self.assertRaisesRegex(ValueError, "i386_page_offset"):
            prepare(first=page, second=dict(page, i386_page_offset=0x80000000))
        with self.assertRaisesRegex(ValueError, "i386_page_offset"):
            prepare(first=dict(page, per_cpu_offset=0))
        for arch in ("aarch64", "x86_64"):
            with self.assertRaisesRegex(ValueError, "i386_page_offset"):
                module_options(images(arch)[0], dict(module, arch=arch),
                               {"environment": dict(import_data=dict(first=page))})
        kernel["linux_config"]["features"]["CONFIG_PAGE_OFFSET"] = "0xC0000000"
        self.assertEqual(prepare(first=page)["environment"]["import_data"]["first"], page)
        with self.assertRaisesRegex(ValueError, "CONFIG_PAGE_OFFSET"):
            prepare(first=dict(page, i386_page_offset=0xb0000000))

    def test_bitmap_btf_selection_checks_import_export_and_version(self):
        name = "_find_next_bit"
        api = dict(name=name, kind="unspecified", branches=1)
        symbol = dict(name=name, crc=0)
        imports = dict(arch="aarch64", imports=[api], versions=[dict(name=name, crc=0)])
        exports = dict(arch="aarch64", exports=[symbol], bitmap_abi=dict(next_bit_args=3))

        def select(table=None):
            return bitmap_arguments("aarch64", imports if table is None else table, exports)

        base = dict(environment=dict(bitmap_abi=dict(clamp_nth=False)))
        for count in (3, 6):
            exports["bitmap_abi"]["next_bit_args"] = count
            self.assertEqual(select(), count)
            out = module_options(self.kernel, self.module, base, bitmap_reader=select)
            self.assertEqual(out["environment"]["bitmap_abi"], dict(next_bit_args=count, clamp_nth=False))
            self.assertNotIn("next_bit_args", base["environment"]["bitmap_abi"])
            with self.assertRaisesRegex(ValueError, "conflicts with bitmap_abi"):
                conflict = dict(environment=dict(bitmap_abi=dict(next_bit_args=9 - count)))
                module_options(self.kernel, self.module, conflict, bitmap_reader=select)
        for table, key, value in (
                (imports, "arch", "x86_64"), (exports, "arch", "x86_64"),
                (imports, "imports", []), (imports, "imports", [api, api]),
                (api, "kind", "object"), (api, "branches", True), (api, "branches", 0),
                (exports, "exports", []), (exports, "exports", [symbol, symbol]),
                (symbol, "crc", 1), (symbol, "crc", False),
                (exports, "bitmap_abi", None), (exports, "bitmap_abi", dict(next_bit_args=4)),
                (exports, "bitmap_abi", dict(next_bit_args="3"))):
            old, table[key] = table[key], value
            with self.assertRaises(ValueError):
                select()
            table[key] = old
        del symbol["crc"]
        with self.assertRaisesRegex(ValueError, "version"):
            select()
        imports["versions"].clear()
        self.assertEqual(select(), 6)

    def test_bitmap_btf_selection_is_only_for_standalone_helpers(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            out = module_options(kernel, module, {}, bitmap_reader=lambda table: 3)
            self.assertEqual(out["environment"]["bitmap_abi"], dict(next_bit_args=3))

        def unexpected():
            self.fail("conflicting sources must fail before reading the export table")

        with self.assertRaisesRegex(ValueError, "choose gki"):
            module_options(self.kernel, self.module, {}, gki_from_image=True, bitmap_reader=unexpected)
        with self.assertRaisesRegex(ValueError, "standalone"):
            module_options(self.kernel, self.module, {}, kernel_id="image", bitmap_reader=unexpected)
        with self.assertRaisesRegex(ValueError, "standalone"):
            module_options(self.kernel, None, {}, bitmap_reader=unexpected)

    def test_bitmap_search_contract_is_explicit_or_from_gki(self):
        for abi in ({"next_bit_args": 3}, {"next_bit_args": 6}, {"clamp_nth": True},
                    {"next_bit_args": 3, "clamp_nth": False}):
            options = {"environment": {"bitmap_abi": abi}}
            prepared = module_options(self.kernel, self.module, options)
            self.assertEqual(prepared["environment"]["bitmap_abi"], abi)
            with self.assertRaisesRegex(ValueError, "choose gki or bitmap_abi"):
                module_options(self.kernel, self.module, options, gki_from_image=True)
        for abi in (None, [], {}, {"next_bit_args": 0}, {"next_bit_args": "6"},
                    {"next_bit_args": True}, {"clamp_nth": 0}, {"clamp_nth": "true"},
                    {"next_bit_args": 6, "swap": False}):
            with self.subTest(abi=abi), self.assertRaisesRegex(ValueError, "bitmap_abi"):
                module_options(self.kernel, self.module, {"environment": {"bitmap_abi": abi}})

    def test_i386_character_numbers_and_device_classes(self):
        kernel, _ = images("x86")
        module = dict(self.module, arch="x86")
        cls = {"class": "port_class", "errno": 0}
        device = dict(device_create="ttyN7", class_record=0, major=240, minor=7,
                      device="0x4b100000", errno=0)
        region = dict(chrdev_region="demo", major=0, assigned_major=240,
                      minor_start=7, count=5, devt="first", errno=0)
        ports = dict(chrdev="ports", major=0, assigned_major=511, minor_start=3,
                     count=16, ops="operations", errno=0)
        records = [cls, device, region, ports]
        imports = [dict(name=n, branches=1, kind="function")
                   for n in ("class_register", "device_create", "alloc_chrdev_region", "__register_chrdev")]

        def plan(rows):
            return driver_types(dict(driver_registrations=records), "x86",
                                lambda: dict(arch="x86", imports=rows))

        def prepare(rows):
            opts = {"environment": dict(driver_registrations=rows)}
            return module_options(kernel, module, opts)["environment"]["driver_registrations"]

        self.assertEqual(plan(imports), [])
        self.assertEqual(prepare(records), records)
        for missing in range(len(imports)):
            with self.subTest(missing=missing), self.assertRaisesRegex(ValueError, "direct"):
                plan(imports[:missing] + imports[missing + 1:])
        error = dict(device, errno=19)
        del error["device"]
        self.assertEqual(prepare([cls, error]), [cls, error])
        for rows in ([device, cls], [region, device], [cls, dict(device, class_record=2)],
                     [cls, dict(device, class_record=True)]):
            with self.subTest(rows=rows), self.assertRaisesRegex(ValueError, "class_record"):
                prepare(rows)
        for bad in (dict(cls, errno=-1), dict(device, major=4096), dict(device, minor=1 << 20),
                    dict(device, device=0), dict(device, device="0x100000000"), dict(device, errno=19),
                    dict(region, count=0), dict(region, minor_start=1 << 20), dict(region, major=241),
                    dict(ports, assigned_major=256), dict(ports, owner_is_null=1), dict(ports, ops="")):
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "i386"):
                prepare([cls, bad])

    def test_idle_kernel_subsystems_require_explicit_empty_inputs(self):
        for arch in ("x86", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            for key in ("rcu_callbacks", "mmu_notifier_callbacks", "vga_switcheroo"):
                policy = {key: "none"}
                opts = {"environment": {"driver_policy": policy}}
                prepared = module_options(kernel, module, opts)
                self.assertEqual(prepared["environment"]["driver_policy"], policy)
                for bad in (None, False, [], "pending"):
                    policy[key] = bad
                    with self.subTest(key=key, value=bad), self.assertRaisesRegex(ValueError, key):
                        module_options(kernel, module, opts)

    def test_module_boolean_prefixes_apply_to_user_buffer_conversions(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            for mode in ("basic", "true-false", "enable-disable"):
                env = dict(kstrtobool=mode, user_buffer=dict(size=4096, bytes_hex="6f6e"))
                result = module_options(kernel, module, {"environment": env})
                self.assertEqual(result["environment"]["kstrtobool"], mode)
            for mode in (None, False, [], "BASIC", "on"):
                with self.subTest(arch=arch, mode=mode), self.assertRaisesRegex(ValueError, "kstrtobool"):
                    module_options(kernel, module, {"environment": dict(kstrtobool=mode)})

    def test_match_number_needs_a_stack_or_heap_contract_distinct_from_gki(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            for mode in ("stack", "heap"):
                options = {"environment": {"match_number": mode}}
                ready = module_options(kernel, module, options)
                self.assertEqual(ready["environment"]["match_number"], mode)
                if arch != "x86":
                    with self.assertRaisesRegex(ValueError, "choose gki or match_number"):
                        module_options(kernel, module, options, gki_from_image=True)
            for bad in (None, 24, False, [], "automatic", "STACK"):
                with self.subTest(arch=arch, mode=bad), self.assertRaisesRegex(ValueError, "match_number"):
                    module_options(kernel, module, {"environment": {"match_number": bad}})

    def test_user_buffer_needs_bounded_pages_for_a_standalone_module(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            for size in (4096, "0x4000", 64 << 20):
                config = dict(size=size, bytes_hex="002a")
                ready = module_options(kernel, module, {"environment": {"user_buffer": config}})
                self.assertEqual(ready["environment"]["user_buffer"], config)
            for config in (None, [], {}, dict(size=True), dict(size=0), dict(size=4100),
                           dict(size=(64 << 20) + 4096), dict(size=4096, bytes_hex="g0"),
                           dict(size=4096, bytes_hex="a"), dict(size=4096, writable=False),
                           dict(size=4096, bytes_hex="00" * 4097)):
                with self.assertRaisesRegex(ValueError, "user_buffer"):
                    module_options(kernel, module, {"environment": {"user_buffer": config}})
            env = {"user_buffer": {"size": 4096}}
            with self.assertRaisesRegex(ValueError, "user_buffer"):
                module_options(kernel, None, {"environment": env})
            with self.assertRaisesRegex(ValueError, "user_buffer"):
                module_options(kernel, module, {"environment": env}, kernel_id="vmlinux")

    def test_module_device_tree_checks_typed_guest_handles_and_cells(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            limit = (1 << (32 if arch == "x86" else 64)) - 4095
            node = dict(device=hex(limit - 1), fwnode=limit - 1,
                        properties={"enabled": "", "cells": "0080ff42"})
            other = dict(of_node=limit - 1, properties={"gain": "0042"})
            env = {"device_tree": [node, other]}
            ready = module_options(kernel, module, {"environment": env})
            self.assertEqual(ready["environment"]["device_tree"], [node, other])
            for invalid in ([], None, [node] * 257, [{}], [dict(properties={})], [dict(device=1)],
                            [dict(node, device=0)], [dict(node, fwnode=True)], [node, node],
                            [node, dict(other, device=limit - 1)], [dict(other, of_node=limit)],
                            [dict(other, a=0)], [dict(node, properties={"bad/name": "00"})],
                            [dict(node, properties={"x": "0g"})], [dict(node, properties={"x": "0"})],
                            [dict(node, properties={"x": "aa" * (1 << 20)}), other]):
                with self.assertRaisesRegex(ValueError, "device_tree"):
                    module_options(kernel, module, {"environment": {"device_tree": invalid}})
            with self.assertRaisesRegex(ValueError, "device_tree"):
                module_options(kernel, None, {"environment": env})
            with self.assertRaisesRegex(ValueError, "device_tree"):
                module_options(kernel, module, {"environment": env}, kernel_id="vmlinux")

    @unittest.skipUnless(os.open in os.supports_dir_fd and hasattr(os, "O_NOFOLLOW"),
                         "requires descriptor-relative file access")
    def test_firmware_reads_only_selected_files_and_slices(self):
        raw = dict(op="request_firmware", name="chip/radio.bin", device=0, from_file="raw")
        full = dict(raw, op="request_firmware_into_buf", size=8, from_file="xz")
        part = dict(raw, op="request_partial_firmware_into_buf", offset=3, size=20)
        async_row = dict(raw, op="request_firmware_nowait", device=9, uevent=True,
                         gfp=0xcc0, callback="receive", delivery="before_return")
        fail = dict(op="request_firmware", device=0, name="absent", errno=2)
        inline = dict(fail, name="inline")
        inline.pop("errno")
        inline["bytes_hex"] = "00ff"
        base = dict(environment=dict(firmware=[raw, full, part, async_row, fail, inline]))
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "chip").mkdir()
            (root / raw["name"]).write_bytes(b"abcdef")
            (root / (raw["name"] + ".xz")).write_bytes(lzma.compress(b"\x00\xff"))
            for arch in ("x86", "x86_64", "aarch64"):
                kernel, _ = images(arch)
                module = dict(self.module, arch=arch)
                ready = module_options(kernel, module, base, firmware_dir=root)
                rows = ready["environment"]["firmware"]
                self.assertEqual([r.get("bytes_hex") for r in rows],
                                 ["616263646566", "00ff", "646566", "616263646566", None, "00ff"])
                self.assertTrue(all("from_file" not in r for r in rows))
                self.assertEqual(module_options(kernel, module, ready), ready)
                self.assertEqual(raw["from_file"], "raw")
                self.assertNotIn("bytes_hex", raw)
                with self.assertRaisesRegex(ValueError, "--firmware-dir"):
                    module_options(kernel, module, base)
                with self.assertRaisesRegex(ValueError, "from_file"):
                    module_options(kernel, module, ready, firmware_dir=root)
                with self.assertRaisesRegex(ValueError, "firmware"):
                    module_options(kernel, None, base, firmware_dir=root)
                with self.assertRaisesRegex(ValueError, "firmware"):
                    module_options(kernel, module, base, kernel_id="vmlinux", firmware_dir=root)

    @unittest.skipUnless(os.open in os.supports_dir_fd and hasattr(os, "O_NOFOLLOW"),
                         "requires descriptor-relative file access")
    def test_firmware_file_rejects_ambiguous_paths_and_incomplete_streams(self):
        raw = dict(op="request_firmware", name="valid", device=0, from_file="raw")
        full = dict(raw, op="request_firmware_into_buf", size=1)
        part = dict(full, op="request_partial_firmware_into_buf", offset=2)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "valid").write_bytes(b"ab")
            (root / "empty").touch()
            (root / "folder").mkdir()
            (root / "folder/inside").write_bytes(b"ab")
            (root / "link").symlink_to(root / "valid")
            (root / "alias").symlink_to(root / "folder", target_is_directory=True)
            os.mkfifo(root / "pipe")

            def prepare(row):
                return module_options(self.kernel, self.module, dict(environment=dict(firmware=[row])),
                                      firmware_dir=root)

            for name in ("../valid", "folder/../valid", "folder//inside", "./valid", "empty",
                         "folder", str(root / "valid"), "folder\\inside", "link", "alias/inside",
                         "pipe", "valid/", "absent"):
                with self.subTest(name=name), self.assertRaises((OSError, ValueError)):
                    prepare(dict(raw, name=name))
            for row in (full, part, dict(part, offset=0, from_file="xz"),
                        dict(raw, from_file=True), dict(raw, from_file="gzip"),
                        dict(raw, bytes_hex="ff"), dict(raw, errno=2), dict(raw, bad=True)):
                with self.subTest(row=row), self.assertRaisesRegex(ValueError, "firmware"):
                    prepare(row)
            self.assertEqual(prepare(dict(part, offset=1))["environment"]["firmware"][0]["bytes_hex"], "62")
            xz = lzma.compress(b"ab")
            for bad in (b"ab", xz[:-1], xz + xz, xz + b"\0", lzma.compress(b"")):
                (root / "valid.xz").write_bytes(bad)
                with self.assertRaisesRegex(ValueError, "firmware"):
                    prepare(dict(raw, from_file="xz"))
            (root / "valid.xz").write_bytes(xz)
            with self.assertRaisesRegex(ValueError, "firmware"):
                prepare(dict(full, from_file="xz"))
            with self.assertRaisesRegex(ValueError, "firmware"):
                kernel_cli.FirmwareFiles(root).read("valid", "raw", 2, 0, 1)
            with (root / "valid.xz").open("wb") as f:
                f.truncate((32 << 20) + 1)
            with self.assertRaisesRegex(ValueError, "input limit"):
                prepare(dict(raw, from_file="xz"))

    @unittest.skipUnless(os.open in os.supports_dir_fd and hasattr(os, "O_NOFOLLOW"),
                         "requires descriptor-relative file access")
    def test_firmware_zstd_requires_a_single_explicit_frame(self):
        try:
            from compression import zstd
        except ImportError:
            try:
                from backports import zstd
            except ImportError:
                self.skipTest("Zstd unavailable")
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            row = dict(op="request_firmware_direct", device=0, name="chip", from_file="zstd")
            base = dict(environment=dict(firmware=[row]))
            data = zstd.compress(bytes(range(256)) * 257)
            (root / "chip.zst").write_bytes(data)
            value = module_options(self.kernel, self.module, base, firmware_dir=root)
            self.assertEqual(value["environment"]["firmware"][0]["bytes_hex"], bytes(range(256)).hex() * 257)
            for bad in (data[:-1], data + data, data + b"\x00"):
                (root / "chip.zst").write_bytes(bad)
                with self.assertRaisesRegex(ValueError, "firmware"):
                    module_options(self.kernel, self.module, base, firmware_dir=root)

    def test_firmware_callback_delivery_needs_a_matching_abi(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            maximum = (1 << (32 if arch == "x86" else 64)) - 1
            base = dict(op="request_firmware_nowait", name="wifi", device=9,
                        callback="receive", uevent=False, gfp=0xffffffff)
            inline = dict(base, delivery="before_return", bytes_hex="0080", context=hex(maximum))
            later = dict(base, delivery="on_wait", completion=0x40000100, missing=True)
            fail = dict(base, errno=12)

            def prepare(records, **options):
                env = dict(firmware=records, **options)
                return module_options(kernel, module, dict(environment=env))

            named = dict(base, delivery="on_wait", completion_symbol="done", missing=True)
            rows = [inline, later, named, fail]
            ready = prepare(rows, spinlock_layout="qspinlock")
            self.assertEqual(ready["environment"]["firmware"], rows)
            self.assertEqual(prepare([inline, fail])["environment"]["firmware"], [inline, fail])
            with self.assertRaisesRegex(ValueError, "firmware"):
                prepare([later])
            for bad in (base, dict(inline, gfp=1 << 32), dict(inline, uevent=0),
                        dict(inline, context=hex(maximum + 1)), dict(inline, completion=8),
                        dict(inline, device=0), dict(inline, callback=""), dict(inline, missing=True),
                        dict(later, completion_symbol="done"), dict(named, completion_symbol=""),
                        dict(later, missing=False), dict(later, completion=0), dict(later, completion=13),
                        dict(later, completion=maximum - 7), dict(later, delivery="unobserved"),
                        dict(fail, missing=True), dict(fail, delivery="on_wait", completion=8),
                        dict(fail, op="request_firmware")):
                with self.subTest(arch=arch, bad=bad), self.assertRaisesRegex(ValueError, "firmware"):
                    prepare([bad], spinlock_layout="qspinlock")

    def test_firmware_responses_fit_the_destination_and_guest_word(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            maximum = (1 << (32 if arch == "x86" else 64)) - 1
            ordinary = dict(op="request_firmware", device=0, name="board.bin", bytes_hex="00ff81")
            full = dict(ordinary, op="request_firmware_into_buf", size=3)
            part = dict(full, op="request_partial_firmware_into_buf", size=7, offset=hex(maximum))
            failure = dict(op="request_firmware_into_buf", device=5, name="unknown", size=9, errno=2)

            def prepare(records):
                return module_options(kernel, module, dict(environment=dict(firmware=records)))

            rows = [ordinary, full, part, failure]
            self.assertEqual(prepare(rows)["environment"]["firmware"], rows)
            for invalid in ([], [ordinary] * 257, [dict(ordinary, size=3)], [dict(part, size=2)],
                            [dict(part, offset=maximum + 1)], [dict(part, offset=False)],
                            [dict(full, offset=0)], [dict(full, size=0)], [dict(full, size=(16 << 20) + 1)],
                            [dict(part, bytes_hex="123")], [dict(ordinary, bytes_hex="")],
                            [dict(ordinary, bytes_hex="0a\n0b ")], [dict(failure, errno=0)],
                            [dict(failure, bytes_hex="aa")], [dict(failure, device=hex(maximum - 4094))]):
                with self.subTest(arch=arch), self.assertRaisesRegex(ValueError, "firmware"):
                    prepare(invalid)

    def test_single_regulators_check_owners_and_requested_limits(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            limit = (1 << (32 if arch == "x86" else 64)) - 4096
            get = dict(op="devm_regulator_get_optional", device=1, consumer=hex(limit), supply="vdd")
            exclusive = dict(op="regulator_get_exclusive", device=0, consumer=23, supply="aux", enabled=1)
            enable = dict(op="regulator_enable", consumer=limit)
            disable = dict(op="regulator_disable", consumer=limit)
            free = dict(op="devm_regulator_put", consumer=limit)
            voltage = dict(op="regulator_set_voltage", consumer=limit, min_uV=1200000, max_uV=1800000)
            current = dict(op="regulator_set_current_limit", consumer=limit, min_uA=10, max_uA=15)
            load = dict(op="regulator_set_load", consumer=limit, load_uA=25)
            read = dict(op="regulator_get_current_limit", consumer=limit, value=15)
            managed = dict(op="devm_regulator_get_enable_read_voltage", device=1, supply="aux", value=3300000)
            initial = [dict(consumer=8, enabled=1)]
            rows = [get, voltage, current, load, enable, read, dict(disable, errno=16), disable,
                    dict(enable, errno=5), free, exclusive, dict(disable, consumer=23),
                    dict(op="regulator_put", consumer=23), managed, dict(disable, consumer=8)]

            def prepare(calls, borrowed=None, **kwargs):
                records = dict(initial=initial if borrowed is None else borrowed, transactions=calls)
                return module_options(kernel, module, dict(environment=dict(regulators=records)), **kwargs)

            self.assertEqual(prepare(rows)["environment"]["regulators"]["transactions"], rows)
            with self.assertRaisesRegex(ValueError, "regulators"):
                prepare(rows, kernel_id="vmlinux")
            for bad in ([], [get, get], [get, disable], [get, enable, free], [get, free, read],
                        [get, dict(free, op="regulator_put")], [dict(get, device=0)],
                        [dict(get, device=limit + 1)], [dict(get, consumer=limit + 1)],
                        [dict(get, enabled=0)], [dict(exclusive, enabled=2)],
                        [dict(get, errno=517)], [dict(get, supply="")], [dict(get, consumer=8)],
                        [get, dict(voltage, min_uV=1900000)], [get, dict(current, min_uA=-1)],
                        [get, dict(read, value=True)], [get, dict(read, value=1 << 31)],
                        [get, dict(load, load_uA=1 << 31)], [get, dict(read, errno=5)],
                        [dict(managed, consumer=1)], [dict(managed, errno=5)],
                        [get, enable, dict(disable, errno=5), free], [dict(disable, consumer=8),
                         dict(free, consumer=8)]):
                with self.subTest(arch=arch, bad=bad), self.assertRaisesRegex(ValueError, "regulators"):
                    prepare(bad)
            for borrowed in (initial * 2, [dict(consumer=0)], [dict(consumer=5, enabled=4097)]):
                with self.assertRaisesRegex(ValueError, "regulators"):
                    prepare([get], borrowed)

    def test_regulator_bulk_import_and_guest_layout_must_agree(self):
        def member(name, pos, size, spelling):
            return dict(kind="field", name=name, offset=pos, bitOffset=pos * 8, size=size, type=spelling)

        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            word = 4 if arch == "x86" else 8
            op = "devm_regulator_bulk_get"
            rows = [dict(op=op, group="aux", device=7, supplies=[dict(name="vdd", consumer=19)])]
            env = dict(regulator_bulk=dict(transactions=rows))
            table = dict(arch=arch, imports=[dict(name=op, kind="function", branches=1)])
            names = driver_types(env, arch, lambda: table)
            self.assertEqual(names, ["regulator_bulk_data"])
            with self.assertRaisesRegex(ValueError, "direct"):
                driver_types(env, arch, lambda: dict(arch=arch, imports=[]))
            with self.assertRaisesRegex(ValueError, "layout"):
                module_options(kernel, module, {"environment": env})
            for layout, size, consumer, load, ret in (
                    ("supply-consumer-ret", 3 * word, word, None, 2 * word),
                    ("supply-load-consumer-ret", 4 * word, 2 * word, word, 3 * word),
                    ("supply-consumer-load-ret", 2 * word + 8, word, 2 * word, 2 * word + 4)):
                members = [member("supply", 0, word, "const char *"),
                           member("consumer", consumer, word, "struct regulator *"),
                           member("ret", ret, 4, "int32_t")]
                if load:
                    members.append(member("init_load_uA", load, 4, "int32_t"))
                if ret + 4 < size:
                    members.append(dict(kind="padding", name="", offset=ret + 4, size=4,
                                        bitOffset=8 * (ret + 4)))
                record = dict(origin="btf", name=names[0], defined=True, kind="struct",
                              size=size, members=members)
                selected = driver_layouts([record], names, i386=word == 4)
                self.assertEqual(selected, dict(regulator_bulk=layout))
                query = dict(driver_reader=lambda: selected, driver_objects=lambda _: None)
                ready = module_options(kernel, module, {"environment": env}, **query)
                self.assertEqual(ready["environment"]["regulator_bulk"]["layout"], layout)
                self.assertNotIn("layout", env["regulator_bulk"])
                bad = dict(regulator_bulk=dict(transactions=rows, layout="different"))
                with self.assertRaisesRegex(ValueError, "conflicts"):
                    module_options(kernel, module, {"environment": bad}, **query)
                for item in members:
                    if item["kind"] == "field":
                        item["offset"] += 4
                        with self.assertRaises(ValueError):
                            driver_layouts([record], names, i386=word == 4)
                        item["offset"] -= 4

    def test_regulator_groups_validate_partial_lookup_and_unwind(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            maximum = (1 << (32 if arch == "x86" else 64)) - 4096
            supply = dict(name="main", consumer=hex(maximum))
            other = dict(name="aux", consumer=55, init_load_uA=120)
            get = dict(op="regulator_bulk_get", group="bus", device=21, supplies=[supply, other])
            failed = dict(get, errno=517, failed_index=1, supplies=[supply, dict(name="aux")])
            managed = dict(get, op="devm_regulator_bulk_get_exclusive")
            enable = dict(op="regulator_bulk_enable", group="bus")
            disable = dict(op="regulator_bulk_disable", group="bus")
            free = dict(op="regulator_bulk_free", group="bus")

            def prepare(rows, layout="supply-consumer-load-ret", **kwargs):
                bulk = dict(layout=layout, transactions=rows)
                return module_options(kernel, module, dict(environment=dict(regulator_bulk=bulk)), **kwargs)

            rows = [failed, get, dict(enable, errors=[0, 5]), enable, enable, disable,
                    dict(disable, errno=5), disable, free, managed]
            self.assertEqual(prepare(rows)["environment"]["regulator_bulk"]["transactions"], rows)
            with self.assertRaisesRegex(ValueError, "regulator_bulk"):
                prepare(rows, kernel_id="vmlinux")
            with self.assertRaisesRegex(ValueError, "regulator_bulk"):
                prepare(rows, layout="supply-consumer-ret")
            for bad in ([], [failed, enable], [get, get], [get, disable], [get, free, free],
                        [managed, free], [get, enable, free], [dict(get, device=maximum + 1)],
                        [get, dict(managed, group="aux")], [dict(get, supplies=[supply, supply])],
                        [dict(get, errno=5, failed_index=1)], [dict(failed, failed_index=2)],
                        [dict(get, supplies=[dict(other, init_load_uA=-1)])],
                        [get, dict(enable, errors=[5, 4096])], [get, dict(enable, errors=[True, 0])],
                        [get, dict(enable, errors=[0])], [get, dict(enable, errors=[1, 0]), disable],
                        [get, enable, dict(disable, errno=16), free]):
                with self.subTest(arch=arch, rows=bad), self.assertRaisesRegex(ValueError, "regulator_bulk"):
                    prepare(bad)

    def test_runtime_pm_layout_and_call_contract(self):
        def field(name, pos, size, spelling):
            return dict(kind="field", name=name, offset=pos, bitOffset=8 * pos, size=size, type=spelling)

        def struct(name, size, *members):
            return dict(name=name, size=size, kind="struct", defined=True, origin="btf", members=list(members))

        depth = dict(kind="bitfield", name="disable_depth", type="uint32_t", size=4,
                     offset=8, storageOffset=8, bitOffset=64, bitWidth=3)
        types = [
            struct("device", 128, field("power", 32, 64, "struct dev_pm_info")),
            struct("dev_pm_info", 64, field("usage_count", 0, 4, "struct atomic_t"), depth,
                   field("runtime_status", 12, 4, "enum rpm_status"),
                   field("last_status", 16, 4, "enum rpm_status"),
                   field("runtime_error", 20, 4, "int32_t")),
            struct("atomic_t", 4, field("counter", 0, 4, "int32_t")),
            dict(name="rpm_status", kind="enum", size=4, origin="btf",
                 values=[dict(name="RPM_ACTIVE", value=0), dict(name="RPM_SUSPENDED", value=2)])]
        layout = dict(usage_count=32, disable_depth=40, runtime_status=44, last_status=48, runtime_error=52)
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            device = "0x60000000"
            resume = dict(op="__pm_runtime_resume", device=device, flags=4, errno=5, latch_error=True)
            test = dict(op="pm_runtime_get_if_active", device=device, ignore_usage_count="implicit")
            rows = [resume, test, dict(op="__pm_runtime_disable", device=device, check_resume=True)]
            env = dict(runtime_pm=dict(transactions=rows))
            table = dict(arch=arch, imports=[dict(name=r["op"], kind="function", branches=1) for r in rows])
            names = driver_types(env, arch, lambda: table)
            self.assertEqual(set(names), {t["name"] for t in types})
            with self.assertRaisesRegex(ValueError, "direct"):
                driver_types(env, arch, lambda: dict(arch=arch, imports=[]))
            with self.assertRaisesRegex(ValueError, "layout"):
                module_options(kernel, module, {"environment": env})
            selected = driver_layouts(types, names, i386=arch == "x86")
            self.assertEqual(selected["runtime_pm"], layout)
            query = dict(driver_reader=lambda: selected, driver_objects=lambda _: None)
            ready = module_options(kernel, module, {"environment": env}, **query)
            self.assertEqual(ready["environment"]["runtime_pm"]["layout"], layout)
            conflict = dict(runtime_pm=dict(layout=dict(layout, usage_count=36), transactions=rows))
            with self.assertRaisesRegex(ValueError, "conflicts"):
                module_options(kernel, module, {"environment": conflict}, **query)
            for bad in (dict(depth, bitOffset=65), dict(depth, bitWidth=2), dict(depth, storageOffset=4)):
                record = dict(types[1], members=[types[1]["members"][0], bad, *types[1]["members"][2:]])
                with self.assertRaisesRegex(ValueError, "disable_depth"):
                    driver_layouts([types[0], record, *types[2:]], names, i386=arch == "x86")
            old = dict(types[1], members=[m for m in types[1]["members"] if m["name"] != "last_status"])
            legacy = driver_layouts([types[0], old, *types[2:]], names, i386=arch == "x86")
            self.assertNotIn("last_status", legacy["runtime_pm"])
            extended = dict(layout, autosuspend_delay=56)
            delay = dict(op="pm_runtime_set_autosuspend_delay", device=device, delay=-1)
            enable = dict(op="__pm_runtime_use_autosuspend", device=device, use=True)
            policy = [delay, enable, dict(op="pm_runtime_forbid", device=device, usage=1),
                      dict(op="pm_runtime_allow", device=device, usage=2),
                      dict(delay, delay=25, defer=True), dict(enable, use=False)]
            with self.assertRaisesRegex(ValueError, "runtime_pm"):
                module_options(kernel, module, {"environment": dict(runtime_pm=dict(layout=layout, transactions=policy))})
            for size, spelling in ((4, "uint32_t"), (1, "bool")):
                auto = dict(depth, size=size, type=spelling, bitWidth=1, name="runtime_auto", bitOffset=71)
                pos = 8 if size == 4 else 9
                use = dict(auto, name="use_autosuspend", bitOffset=75, offset=pos, storageOffset=pos)
                fields = types[1]["members"] + [auto, use, field("autosuspend_delay", 24, 4, "int32_t")]

                def extended_layout(members):
                    record = dict(types[1], members=members)
                    return driver_layouts([types[0], record, *types[2:]], names, i386=arch == "x86", pm_policy=True)

                result = extended_layout(fields)
                self.assertEqual(result["runtime_pm"], extended)
                spec = dict(runtime_pm=dict(transactions=policy))
                options = module_options(kernel, module, {"environment": spec}, driver_reader=lambda: result,
                                         driver_objects=lambda _: None)
                self.assertEqual(options["environment"]["runtime_pm"]["layout"], extended)
                for bad in (dict(use, bitOffset=74), dict(use, bitWidth=2), dict(use, storageOffset=12),
                            dict(use, kind="field"), dict(use, type="uint16_t")):
                    with self.assertRaisesRegex(ValueError, "use_autosuspend"):
                        extended_layout([*fields[:-2], bad, fields[-1]])
            for bad in (dict(delay, delay=True), dict(delay, delay=1 << 31), dict(delay, delay=-(1 << 31) - 1),
                        dict(delay, defer=1), dict(enable, use=0), dict(enable, errno=5), dict(policy[2], defer=True)):
                spec = dict(runtime_pm=dict(layout=extended, transactions=[bad]))
                with self.subTest(row=bad), self.assertRaisesRegex(ValueError, "runtime_pm"):
                    module_options(kernel, module, {"environment": spec})
            in_use = dict(op="pm_runtime_get_if_in_use", device=device)
            older = dict(test, ignore_usage_count=False)
            for invalid in ([], [dict(resume, flags=5)], [dict(resume, latch_error=0)],
                            [dict(resume, device=3)], [dict(resume, usage=1 << 31)],
                            [dict(resume, errno=13)], [dict(resume, defer=True)],
                            [test, dict(test, ignore_usage_count=True)],
                            [in_use, older], [older, in_use],
                            [dict(test, ignore_usage_count=0)], [dict(resume, flags=16)],
                            [dict(op="__pm_runtime_set_status", device=device, status=1)]):
                spec = dict(runtime_pm=dict(layout=layout, transactions=invalid))
                with self.subTest(arch=arch, rows=invalid), self.assertRaisesRegex(ValueError, "runtime_pm"):
                    module_options(kernel, module, {"environment": spec})

    def test_device_names_require_three_typed_owner_pointers(self):
        def field(name, offset, spelling):
            return dict(kind="field", name=name, offset=offset, bitOffset=offset * 8,
                        size=word, type=spelling)

        def record(name, size, *members):
            return dict(name=name, size=size, kind="struct", defined=True, origin="btf", members=list(members))

        for arch in ("x86", "x86_64", "aarch64"):
            word = 4 if arch == "x86" else 8
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            env = dict(device_name_layout="btf")
            table = dict(arch=arch, imports=[dict(name="dev_driver_string", kind="function", branches=2)])
            names = driver_types(env, arch, lambda: table)
            self.assertIn("device", kernel_cli.driver_btf_types(names, arch))
            with self.assertRaisesRegex(ValueError, "direct dev_driver_string"):
                driver_types(env, arch, lambda: dict(arch=arch, imports=[]))
            layout = {"driver": 2 * word, "bus": word, "class": 3 * word}
            for const in ("", "const "):
                fields = [field("driver", 2 * word, "struct device_driver *"),
                          field("bus", word, const + "struct bus_type *"),
                          field("class", 3 * word, const + "struct class *")]
                types = [record("device", 4 * word, *fields)]
                types.extend(record(name, word, field("name", 0, "const char *"))
                             for name in ("device_driver", "bus_type", "class"))

                def select():
                    return driver_layouts(types, names, i386=word == 4, device_names=True)

                def prepare(request):
                    return module_options(kernel, module, {"environment": request}, driver_reader=select,
                                          driver_objects=lambda _: None)["environment"]["device_name_layout"]

                self.assertEqual(select(), {"device_name_layout": layout})
                self.assertEqual(prepare(env), layout)
                self.assertEqual(prepare(dict(device_name_layout=layout)), layout)
                with self.assertRaisesRegex(ValueError, "conflicts"):
                    prepare(dict(device_name_layout=dict(layout, bus=0)))
                for value in (True, -word, 1, word * 2, 1 << 32):
                    with self.assertRaises(ValueError):
                        prepare(dict(device_name_layout=dict(layout, bus=value)))
                for item, key, bad in ((fields[1], "offset", 1), (fields[1], "bitOffset", 0),
                                       (fields[2], "type", "struct device_driver *"),
                                       (fields[0], "type", "void *"), (types[0], "size", 3 * word),
                                       (types[2]["members"][0], "type", "char *"),
                                       (types[3]["members"][0], "offset", word)):
                    original = item[key]
                    item[key] = bad
                    with self.assertRaises(ValueError):
                        select()
                    item[key] = original
                types.pop()
                with self.assertRaisesRegex(ValueError, "missing class"):
                    select()

    def test_ratelimit_layout_tracks_lock_width_and_counter_generation(self):
        def field(name, offset, size, spelling):
            return dict(kind="field", name=name, offset=offset, bitOffset=offset * 8,
                        size=size, type=spelling)

        def record(name, size, *members):
            return dict(name=name, size=size, kind="struct", defined=True, origin="btf", members=list(members))

        def alias(name, target, size):
            return dict(name=name, size=size, kind="typedef", origin="btf", target="struct " + target)

        for arch in ("x86", "x86_64", "aarch64"):
            word = 4 if arch == "x86" else 8
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            env = dict(ratelimit_layout="btf", jiffies=3)
            table = dict(arch=arch, imports=[dict(name="___ratelimit", kind="function", branches=2)])
            names = driver_types(env, arch, lambda: table)
            self.assertEqual(set(kernel_cli.driver_btf_types(names, arch)), set(kernel_cli.RATELIMIT_TYPES))
            with self.assertRaisesRegex(ValueError, "direct ___ratelimit"):
                driver_types(env, arch, lambda: dict(arch=arch, imports=[]))
            for lock, first, left in ((4, False, False), (4, True, False), (4, True, True),
                                      (64, False, False), (64, True, False), (64, True, True)):
                layout = dict(lock_size=lock, flags_first=first, counter="remaining" if left else "printed")
                if lock == 4:
                    begin = 20 if word == 4 and not first else 24
                else:
                    begin = 80 if not first else 84 if word == 4 else 88
                size = begin + word * (1 if first else 2)
                width = 4 if first else word
                flags = field("flags", lock + 16 if first else begin + word, width, f"uint{8 * width}_t")
                counter = field("rs_n_left" if left else "printed", lock + 8, 4,
                                "struct atomic_t" if left else "int32_t")
                state = record("ratelimit_state", size, field("lock", 0, lock, "raw_spinlock_t"),
                               field("interval", lock, 4, "int32_t"), field("burst", lock + 4, 4, "int32_t"),
                               counter, field("missed", lock + 12, 4, counter["type"]),
                               field("begin", begin, word, f"uint{8 * word}_t"), flags)
                types = [state, alias("raw_spinlock_t", "raw_spinlock", lock),
                         record("raw_spinlock", lock, field("raw_lock", 0, 4, "arch_spinlock_t")),
                         alias("arch_spinlock_t", "qspinlock", 4),
                         record("qspinlock", 4, field("locked", 0, 1, "u8"), field("pending", 1, 1, "u8"),
                                field("tail", 2, 2, "u16")),
                         record("atomic_t", 4, field("counter", 0, 4, "int32_t"))]

                def select():
                    return driver_layouts(types, names, i386=word == 4)

                self.assertEqual(select(), {"ratelimit_layout": layout})
                prepared = module_options(kernel, module, {"environment": env}, driver_reader=select,
                                          driver_objects=lambda _: None)
                self.assertEqual(prepared["environment"]["ratelimit_layout"], layout)
                mismatch = dict(env, ratelimit_layout=dict(layout, lock_size=12))
                with self.assertRaisesRegex(ValueError, "conflicts"):
                    module_options(kernel, module, {"environment": mismatch}, driver_reader=select,
                                   driver_objects=lambda _: None)
                for item, key, bad in ((flags, "offset", lock), (counter, "type", "uint16_t"),
                                       (types[2], "size", 0), (types[4]["members"][0], "offset", 1)):
                    original = item[key]
                    item[key] = bad
                    with self.assertRaises(ValueError):
                        select()
                    item[key] = original
            with self.assertRaisesRegex(ValueError, "requires jiffies"):
                module_options(kernel, module, {"environment": dict(ratelimit_layout=layout)})
            for update in (dict(lock_size=0), dict(lock_size=6), dict(lock_size=260), dict(extra=True),
                           dict(counter="unknown"), dict(flags_first=1), dict(flags_first=False)):
                with self.assertRaises(ValueError):
                    kernel_cli.check_ratelimit_layout(dict(layout, **update))

    def test_usb_runtime_pm_layout_and_transactions(self):
        def field(name, offset, size, spelling, **extra):
            return dict(kind="field", name=name, offset=offset, bitOffset=offset * 8,
                        size=size, type=spelling, **extra)

        def struct(name, size, *members):
            return dict(name=name, size=size, kind="struct", defined=True, origin="btf", members=list(members))

        depth = dict(kind="bitfield", name="disable_depth", type="uint32_t", size=4,
                     offset=8, storageOffset=8, bitOffset=64, bitWidth=3)
        busy = field("last_busy", 40, 8, "u64")
        power = struct("dev_pm_info", 64, field("usage_count", 0, 4, "struct atomic_t"), depth,
                       field("runtime_status", 12, 4, "enum rpm_status"),
                       field("runtime_error", 20, 4, "int32_t"), busy)
        layout = dict(usage_count=32, disable_depth=40, runtime_status=44, runtime_error=52,
                      usb_interface_dev=16, device_parent=8, last_busy=72)
        for arch in ("x86", "x86_64", "aarch64"):
            word = 4 if arch == "x86" else 8
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            device, parent = "0x60000010", "0x60001000"
            get = dict(op="usb_autopm_get_interface", device=device, errno=5, latch_error=False)
            put = dict(op="usb_autopm_put_interface", device=device, parent=parent, defer=True)
            rows = [get, dict(op="usb_autopm_get_interface_async", device=device),
                    dict(op="usb_autopm_get_interface_no_resume", device=device, parent=parent),
                    dict(op="usb_autopm_put_interface_no_suspend", device=device, parent=parent),
                    dict(op="usb_autopm_put_interface_async", device=device, parent=parent), put]
            env = dict(monotonic_ns=0, runtime_pm=dict(transactions=rows))
            table = dict(arch=arch, imports=[dict(name=r["op"], kind="function", branches=1) for r in rows])
            names = driver_types(env, arch, lambda: table)
            self.assertEqual(set(names), set(kernel_cli.RUNTIME_PM_TYPES) | {"usb_interface"})
            self.assertEqual(set(kernel_cli.driver_btf_types(names, arch)), set(names))
            dev = struct("device", 128, field("parent", 8, word, "struct device *"),
                         field("power", 32, 64, "struct dev_pm_info"))
            interface = struct("usb_interface", 160, field("dev", 16, 128, "struct device"))
            types = [dev, power, struct("atomic_t", 4, field("counter", 0, 4, "int32_t")),
                     dict(name="rpm_status", kind="enum", size=4, origin="btf",
                          values=[dict(name="RPM_ACTIVE", value=0), dict(name="RPM_SUSPENDED", value=2)]),
                     interface]

            def select(records):
                return driver_layouts(records, names, i386=word == 4)

            kernel_cli.read_usb_pm_types(types, lambda _: self.fail("unexpected BTF query"))
            self.assertEqual(select(types), {"runtime_pm": layout})
            ready = module_options(kernel, module, {"environment": env}, driver_reader=lambda: select(types),
                                   driver_objects=lambda _: None)
            self.assertEqual(ready["environment"]["runtime_pm"]["layout"], layout)
            # Some GKI images use separately numbered tags in the interface.
            tag, pm = "device__btf_34", "dev_pm_info__btf_59"
            actual = struct(tag, 128, field("parent", 8, word, f"struct {tag} *"),
                            field("power", 32, 64, f"struct {pm}", refers=pm))
            other = dict(power, name=pm)
            member = field("dev", 16, 128, f"struct {tag}", refers=tag)
            tagged = [*types[:-1], struct("usb_interface", 160, member)]
            kernel_cli.read_usb_pm_types(tagged, lambda keys: [{tag: actual, pm: other}[n] for n in keys])
            self.assertEqual(select(tagged), select(types))
            for bad in (dict(busy, offset=48, bitOffset=384), dict(busy, type="int64_t")):
                with self.assertRaisesRegex(ValueError, "conflicting USB"):
                    select([*tagged[:-1], dict(other, members=[*power["members"][:-1], bad])])
            with self.assertRaisesRegex(ValueError, "conflicting USB"):
                select([*tagged[:-2], dict(actual, members=[field("parent", 16, word, f"struct {tag} *"),
                                                          actual["members"][1]]), other])
            with self.assertRaisesRegex(ValueError, "USB dev"):
                select([*types[:-1], struct("usb_interface", 160, dict(member, refers="device"))])
            with self.assertRaisesRegex(ValueError, "monotonic_ns"):
                module_options(kernel, module, {"environment": dict(runtime_pm=dict(layout=layout, transactions=rows))})
            for bad in (dict(put, parent=0), dict(put, parent=device), dict(put, parent=0x60000000),
                        dict(put, device=16), dict(get, parent=parent), dict(get, flags=4),
                        dict(rows[1], errno=5), dict(rows[2], defer=True), dict(rows[4], defer=False)):
                with self.assertRaisesRegex(ValueError, "runtime_pm"):
                    kernel_cli.check_runtime_pm(arch, dict(layout=layout, transactions=[bad]))
            for bad in (dict(layout, last_busy=52), dict(layout, device_parent=32),
                        dict(layout, usb_interface_dev=2), dict(layout, last_busy=65532)):
                with self.assertRaisesRegex(ValueError, "USB layout"):
                    kernel_cli.check_runtime_pm(arch, dict(layout=bad, transactions=rows))

    def test_reset_control_getter_abis_and_shared_counts(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            limit = (1 << (32 if arch == "x86" else 64)) - 4096

            def prepare(rows, abi="booleans", initial=None, **kwargs):
                spec = dict(get_abi=abi, transactions=rows, initial=initial or [])
                env = {"reset_controls": spec}
                ready = module_options(kernel, module, {"environment": env}, **kwargs)
                self.assertEqual(ready["environment"]["reset_controls"], spec)

            get = dict(op="__devm_reset_control_get", device=hex(limit), flags=3,
                       connection="bus", reset=limit)
            pulse = dict(op="reset_control_reset", reset=hex(limit))
            rearm = dict(op="reset_control_rearm", reset=limit)
            deassert = dict(op="reset_control_deassert", reset=limit)
            undo = dict(op="reset_control_assert", reset=limit)
            put = dict(op="reset_control_put", reset=limit)
            exclusive = dict(op="__reset_control_get", device=7, flags=0, reset=limit)
            acquire = dict(op="reset_control_acquire", reset=limit)
            prepare([get, deassert, deassert, undo, undo, dict(pulse, errno=5),
                     pulse, pulse, rearm, rearm])
            prepare([dict(get, flags=9), undo], "flags")
            prepare([exclusive, dict(acquire, errno=16), acquire, deassert, undo, put], "flags")
            prepare([undo], initial=[dict(reset=limit, flags=1, deassert_count=2)])
            prepare([dict(get, reset=0), dict(pulse, reset=0)])
            with self.assertRaisesRegex(ValueError, "reset_controls"):
                prepare([get], kernel_id="vmlinux")
            for rows in ([], [get, get], [dict(get, device=limit + 1)], [dict(get, flags=9)],
                         [dict(get, connection="a\0b")], [dict(get, index=-1)],
                         [dict(get, flags=4, reset=0)], [dict(get, flags=5)], [dict(get, errno=5)],
                         [pulse], [exclusive, pulse], [get, put], [get, undo], [get, rearm],
                         [get, pulse, dict(pulse, errno=5)], [get, deassert, pulse],
                         [get, deassert, dict(deassert, errno=5)], [get, acquire],
                         [get, dict(pulse, status=1)], [dict(pulse, reset=0, errno=1)],
                         [exclusive, put, acquire], [dict(get, op="reset_control_bulk_get")]):
                with self.subTest(arch=arch, rows=rows), self.assertRaisesRegex(ValueError, "reset_controls"):
                    prepare(rows)
            for abi in (None, "unknown", []):
                with self.assertRaisesRegex(ValueError, "reset_controls"):
                    prepare([get], abi)
            with self.assertRaisesRegex(ValueError, "reset_controls"):
                prepare([undo], initial=[dict(reset=limit, flags=4, deassert_count=1)])

    def test_clock_observations_match_lifetime_and_guest_word_size(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            word = (1 << (32 if arch == "x86" else 64)) - 1
            get = dict(op="devm_clk_get_optional_enabled_with_rate", device=7, connection="aux",
                       clock=hex(word - 4095), rate=hex(word), core=41)
            put = dict(op="devm_clk_put", device="0x7", clock=word - 4095)
            match = dict(op="clk_is_match", clock=2, other=get["clock"])
            start = dict(op="clk_prepare", clock=2)
            enable = dict(op="clk_enable", clock=2)
            stop = dict(op="clk_unprepare", clock=2)
            initial = [dict(clock=2, core=41)]
            rows = [get, match, start, dict(enable, errno=5), enable,
                    dict(op="clk_get_rate", clock=2, rate=hex(word)),
                    dict(op="clk_round_rate", clock=2, rate=9, result=word // 2),
                    dict(op="clk_disable", clock=2), stop, put,
                    dict(op="clk_get_optional", device=0, clock=0),
                    dict(op="clk_get_rate", clock=0, rate=0)]
            clocks = dict(initial=initial, transactions=rows)
            env = {"clocks": clocks}
            ready = module_options(kernel, module, {"environment": env})
            self.assertEqual(ready["environment"]["clocks"], clocks)
            with self.assertRaisesRegex(ValueError, "clocks"):
                module_options(kernel, module, {"environment": env}, kernel_id="vmlinux")
            for invalid in ([], [get, get], [put], [get, put, match], [get, dict(put, device=1)],
                            [get, dict(put, op="clk_put")], [get, dict(stop, clock=get["clock"])],
                            [dict(get, rate=hex(word + 1))], [dict(get, clock=word - 4094)],
                            [dict(get, connection="bad\0name")], [dict(get, errno=517)],
                            [dict(get, op="devm_clk_get_enabled")],
                            [dict(op="clk_put", clock=2)], [enable], [stop], [start, enable, stop],
                            [dict(op="clk_get_rate", clock=0, rate=20)],
                            [dict(op="clk_round_rate", clock=2, rate=1, result=word // 2 + 1)],
                            [dict(op="clk_round_rate", clock=2, rate=1, result=0, errno=22)]):
                with self.subTest(arch=arch, transactions=invalid), self.assertRaisesRegex(
                        ValueError, "clocks"):
                    module_options(kernel, module, {"environment": {
                        "clocks": dict(clocks, transactions=invalid)}})
            for invalid in (None, [False], initial * 2, [dict(clock=0)], [dict(clock=2, enabled=1)]):
                with self.assertRaisesRegex(ValueError, "clocks"):
                    module_options(kernel, module, {"environment": {
                        "clocks": dict(clocks, initial=invalid)}})

    def test_pci_regions_validate_ownership_masks(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            endpoint = dict(device=7, memory=37, io=2, busy=32)
            rows = [endpoint, dict(device=8, memory="0x5"), dict(device=9, io=0)]
            ready = module_options(kernel, module, {"environment": {"pci_regions": rows}})
            self.assertEqual(ready["environment"]["pci_regions"], rows)
            for bad in ([], [dict(device=7)], rows + [dict(device="0x7", io=1)],
                        [dict(endpoint, memory=1)], [dict(endpoint, io=4)],
                        [dict(endpoint, memory=64)], [dict(endpoint, busy=-1)],
                        [dict(endpoint, device=(1 << (32 if arch == "x86" else 64)) - 4095)],
                        [dict(endpoint, owned=1)], [dict(device=i, memory=1) for i in range(1, 66)]):
                with self.assertRaisesRegex(ValueError, "pci_regions"):
                    module_options(kernel, module, {"environment": {"pci_regions": bad}})

    def test_carrier_uses_a_guest_word_and_a_registration_byte(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            word = 4 if arch == "x86" else 8
            policy = dict(devices=["0x60000100", 0x60000200])
            env = dict(netif_carrier=policy)
            helpers = ("netif_carrier_on", "netif_carrier_off", "netif_carrier_event")
            table = dict(arch=arch, imports=[dict(name=op, kind="function", branches=2) for op in helpers])
            names = driver_types(env, arch, lambda: table)
            self.assertEqual(driver_btf_types(names, arch), ["net_device"])
            state = dict(kind="field", name="state", size=word, type=f"uint{8 * word}_t",
                         offset=16, bitOffset=128)
            byte = dict(kind="field", name="reg_state", type="u8", size=1, offset=32, bitOffset=256)
            flag = dict(byte, kind="bitfield", type="enum /* anonymous */", size=4, storageOffset=32, bitWidth=8)

            def layouts(member):
                dev = dict(name="net_device", kind="struct", origin="btf", defined=True, size=128,
                           members=[state, member])
                return driver_layouts([dev], names, i386=word == 4, carrier=True)

            exact = dict(state=16, reg_state=32)
            for member in (byte, flag):
                selected = layouts(member)
                self.assertEqual(selected, {"netif_carrier": exact})
                query = dict(driver_reader=lambda: selected, driver_objects=lambda _: None)
                ready = module_options(kernel, module, {"environment": env}, **query)
                self.assertEqual(ready["environment"]["netif_carrier"], dict(policy, layout=exact))
            for invalid in (dict(flag, bitWidth=7), dict(flag, bitOffset=257),
                            dict(byte, offset=17, bitOffset=136), dict(byte, type="int32_t")):
                with self.assertRaises(ValueError):
                    layouts(invalid)
            with self.assertRaisesRegex(ValueError, "direct"):
                driver_types(env, arch, lambda: dict(table, imports=[]))
            with self.assertRaisesRegex(ValueError, "conflicts"):
                module_options(kernel, module, {"environment": {
                    "netif_carrier": dict(policy, layout=dict(exact, state=8))}}, **query)
            with self.assertRaisesRegex(ValueError, "netif_carrier"):
                module_options(kernel, module, {"environment": {
                    "netif_carrier": dict(policy, layout=exact)}}, kernel_id="vmlinux")
            for invalid in (policy, dict(policy, layout=dict(exact, state=9)),
                            dict(policy, layout=dict(exact, reg_state=16)),
                            dict(policy, layout=dict(exact, reg_state=65536)),
                            dict(layout=exact, devices=[8, "0x8"]), dict(layout=exact, devices=[0]),
                            dict(layout=exact, devices=[(1 << (word * 8)) - 4096])):
                with self.assertRaisesRegex(ValueError, "netif_carrier"):
                    module_options(kernel, module, {"environment": {"netif_carrier": invalid}})

    def test_device_refs_resolve_the_nested_counter_with_their_own_imports(self):
        def record(name, size, member, offset, width, spelling):
            item = dict(kind="field", name=member, type=spelling, size=width,
                        offset=offset, bitOffset=offset * 8)
            return dict(name=name, kind="struct", origin="btf", defined=True, size=size, members=[item])

        types = [record("device", 128, "kobj", 8, 64, "struct kobject"),
                 record("kobject", 64, "kref", 52, 4, "struct kref"),
                 record("kref", 4, "refcount", 0, 4, "refcount_t"),
                 dict(name="refcount_t", kind="typedef", origin="btf", size=4, target="struct refcount_struct"),
                 record("refcount_struct", 4, "refs", 0, 4, "struct atomic_t"),
                 record("atomic_t", 4, "counter", 0, 4, "int32_t")]
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            policy = dict(devices=["0x60000100", 0x60000200])
            env = dict(device_refs=policy)
            table = dict(arch=arch, imports=[dict(name="put_device", kind="function", branches=2)])
            names = driver_types(env, arch, lambda: table)
            self.assertEqual(set(driver_btf_types(names, arch)), {r["name"] for r in types})
            selected = driver_layouts(types, names, i386=arch == "x86")
            self.assertEqual(selected["device_refs"], 60)
            flag = dict(name="state_initialized", kind="bitfield", type="uint32_t", size=4,
                        offset=56, storageOffset=56, bitWidth=1, bitOffset=450)
            obj = types[1]
            full = [types[0], dict(obj, members=obj["members"] + [flag]), *types[2:]]
            self.assertEqual(verify_cli.device_ref_layout(kernel_cli, arch, full, None), (60, 514, 128))
            for invalid in (types, full + [obj]):
                with self.assertRaises(ValueError):
                    verify_cli.device_ref_layout(kernel_cli, arch, invalid, None)
            flag["bitWidth"] = 2
            with self.assertRaisesRegex(ValueError, "state_initialized"):
                verify_cli.device_ref_layout(kernel_cli, arch, full, None)
            query = dict(driver_reader=lambda: selected, driver_objects=lambda _: None)
            ready = module_options(kernel, module, {"environment": env}, **query)
            self.assertEqual(ready["environment"]["device_refs"], dict(policy, refcount=60))
            with self.assertRaisesRegex(ValueError, "direct"):
                driver_types(env, arch, lambda: dict(table, imports=[]))
            with self.assertRaisesRegex(ValueError, "refcount"):
                module_options(kernel, module, {"environment": env})
            with self.assertRaisesRegex(ValueError, "device_refs"):
                module_options(kernel, module, {"environment": dict(device_refs=dict(policy, refcount=0))}, **query)
            for devices in ([], [0], [4, "0x4"], [3], [True], ["0xffffffffffffffff"]):
                with self.assertRaisesRegex(ValueError, "device_refs"):
                    module_options(kernel, module, {"environment": dict(device_refs=dict(devices=devices, refcount=60))})
            with self.assertRaisesRegex(ValueError, "refcount_t"):
                driver_layouts([dict(r, target="int") if r["name"] == "refcount_t" else r for r in types],
                               names, i386=arch == "x86")

    def test_dma_buffers_check_page_alignment_and_preserve_a_zero_handle(self):
        for arch, bits in (("x86", 32), ("x86", 64), ("x86_64", 64), ("aarch64", 64)):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            row = dict(device="0x20010000", size=4097, gfp="0xcc0", handle=0)
            heap = dict(size=131072, fill=165)
            env = dict(heap=heap, dma_buffers=dict(allocations=[row, dict(row, handle=None)]))
            if arch == "aarch64":
                with self.assertRaisesRegex(ValueError, "kernel_page_size"):
                    module_options(kernel, module, {"environment": dict(env, dma_buffers=dict(env["dma_buffers"], address_bits=bits))})
                kernel["linux_arm64_image"] = {"page_size": 16384}
            table = dict(arch=arch, imports=[dict(name="dma_alloc_attrs", kind="function", branches=1)])
            self.assertEqual(set(driver_types(env, arch, lambda: table)), {"device", "scatterlist"})
            query = dict(driver_reader=lambda: dict(dma_masks=dict(address_bits=bits)),
                         driver_objects=lambda _: None)
            ready = module_options(kernel, module, {"environment": env}, **query)
            self.assertEqual(ready["environment"]["dma_buffers"], dict(env["dma_buffers"], address_bits=bits))
            with self.assertRaisesRegex(ValueError, "direct"):
                driver_types(env, arch, lambda: dict(table, imports=[]))
            policy = dict(env["dma_buffers"], address_bits=bits)
            with self.assertRaisesRegex(ValueError, "heap"):
                module_options(kernel, module, {"environment": dict(dma_buffers=policy)})
            wrong = dict(env, dma_buffers=dict(policy, address_bits=32 if bits == 64 else 64))
            with self.assertRaisesRegex(ValueError, "dma_buffers"):
                module_options(kernel, module, {"environment": wrong}, **query)
            for invalid in (dict(row, device=0), dict(row, size=0), dict(row, device=3),
                            dict(row, gfp=1 << 32), dict(row, handle=4096), dict(row, handle=1 << bits),
                            dict(row, handle=False), dict(row, extra=1), dict(size=1, device=8, gfp=0)):
                with self.assertRaisesRegex(ValueError, "dma_buffers"):
                    module_options(kernel, module, {"environment": dict(env, dma_buffers=dict(policy, allocations=[invalid]))})
            with self.assertRaisesRegex(ValueError, "dma_buffers"):
                module_options(kernel, module, {"environment": dict(env, dma_buffers=policy)}, kernel_id="base")

    def test_dma_masks_use_a_pointer_and_a_separate_guest_address_width(self):
        def field(name, spelling, size, offset):
            return dict(kind="field", name=name, type=spelling, size=size, offset=offset, bitOffset=8 * offset)

        first = dict(op="dma_set_mask", device="0x60000100", mask="0xffffffffffffffff", supported=True)
        rows = [first, dict(first, op="dma_set_coherent_mask", supported=False)]
        for arch, bits in (("x86", 32), ("x86", 64), ("x86_64", 64), ("aarch64", 64)):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            word = 4 if arch == "x86" else 8
            layout = dict(dma_mask=8, coherent_dma_mask=16, address_bits=bits)
            dma = field("dma_mask", "u64 *", word, 8)
            coherent = field("coherent_dma_mask", "u64", 8, 16)
            addr = field("dma_address", "dma_addr_t", bits // 8, 16)
            types = [dict(name="device", size=32, kind="struct", defined=True, origin="btf", members=[dma, coherent]),
                     dict(name="scatterlist", size=32, kind="struct", defined=True, origin="btf", members=[addr])]
            env = dict(dma_masks=dict(transactions=rows))
            table = dict(arch=arch, imports=[dict(name=r["op"], kind="function", branches=1) for r in rows])
            names = driver_types(env, arch, lambda: table)
            self.assertEqual(set(names), {"device", "scatterlist"})
            self.assertEqual(set(driver_btf_types(names, arch)), set(names))
            with self.assertRaisesRegex(ValueError, "direct"):
                driver_types(env, arch, lambda: dict(arch=arch, imports=table["imports"][:-1]))
            with self.assertRaisesRegex(ValueError, "layout"):
                module_options(kernel, module, {"environment": env})
            selected = driver_layouts(types, names, i386=arch == "x86")
            self.assertEqual(selected["dma_masks"], layout)
            query = dict(driver_reader=lambda: selected, driver_objects=lambda _: None)
            ready = module_options(kernel, module, {"environment": env}, **query)
            self.assertEqual(ready["environment"]["dma_masks"], dict(layout=layout, transactions=rows))
            flag = dict(kind="bitfield", name="dma_skip_sync", type="bool", size=1, offset=24,
                        bitOffset=196, storageOffset=24, bitWidth=1)
            source = dict(flag, name="dma_coherent", bitOffset=197)
            ops = field("dma_ops", "const struct dma_map_ops *", word, 0)
            sync = dict(types[0], members=[dma, coherent, flag, source, ops])
            observed = driver_layouts([sync, types[1]], names, i386=arch == "x86")
            self.assertEqual(observed["dma_masks"], dict(layout, dma_skip_sync_bit=196, dma_coherent_bit=197, dma_ops=0))
            for bad in (dict(flag, bitOffset=197), dict(flag, bitWidth=2), dict(flag, storageOffset=27)):
                with self.assertRaises(ValueError):
                    driver_layouts([dict(sync, members=[dma, coherent, bad, source, ops]), types[1]], names,
                                   i386=arch == "x86")
            for bad in (dict(layout, dma_skip_sync_bit=67), dict(layout, dma_coherent_bit=193),
                        dict(layout, dma_ops=24, dma_skip_sync_bit=196)):
                with self.assertRaisesRegex(ValueError, "dma_masks"):
                    module_options(kernel, module, {"environment": dict(dma_masks=dict(layout=bad, transactions=rows))})
            wrong = dict(dma_masks=dict(layout=dict(layout, dma_mask=0), transactions=rows))
            with self.assertRaisesRegex(ValueError, "conflicts"):
                module_options(kernel, module, {"environment": wrong}, **query)
            for bad in (dict(addr, size=3), dict(addr, type="long"), dict(addr, bitOffset=0)):
                with self.assertRaises(ValueError):
                    driver_layouts([types[0], dict(types[1], members=[bad])], names, i386=arch == "x86")
            for bad in (dict(first, mask=True), dict(first, supported=1), dict(first, op="dma_map_single"),
                        dict(first, mask=1 << 64), dict(first, device=1), dict(first, extra="x")):
                with self.assertRaisesRegex(ValueError, "dma_masks"):
                    module_options(kernel, module, {"environment": dict(dma_masks=dict(layout=layout, transactions=[bad]))})
            for bad in (dict(layout, address_bits=16), dict(layout, dma_mask=16), dict(layout, coherent_dma_mask=65536)):
                with self.assertRaisesRegex(ValueError, "dma_masks"):
                    module_options(kernel, module, {"environment": dict(dma_masks=dict(layout=bad, transactions=rows))})

    def test_pci_enable_count_and_bus_master_bit_share_guest_state(self):
        flag = dict(kind="bitfield", name="is_busmaster", type="uint32_t", size=4,
                    offset=8, storageOffset=8, bitOffset=77, bitWidth=1)
        count = dict(kind="field", name="enable_cnt", type="struct atomic_t", size=4, offset=16, bitOffset=128)
        counter = dict(kind="field", name="counter", type="int32_t", size=4, offset=0, bitOffset=0)
        types = [dict(name="pci_dev", size=32, kind="struct", defined=True, origin="btf", members=[flag, count]),
                 dict(name="atomic_t", size=4, kind="struct", defined=True, origin="btf", members=[counter])]
        layout = dict(enable_cnt=16, is_busmaster_bit=77)
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            first = dict(op="pci_enable_device_mem", device="0x60000000", count=0, errno=16)
            rows = [first] + [dict(op=op, device=first["device"]) for op in
                              ("pci_enable_device", "pci_set_master", "pci_clear_master", "pci_disable_device")]
            env = dict(pci_device=dict(transactions=rows))
            table = dict(arch=arch, imports=[dict(name=r["op"], kind="function", branches=1) for r in rows])
            names = driver_types(env, arch, lambda: table)
            self.assertEqual(set(names), {"pci_dev", "atomic_t"})
            self.assertEqual(set(driver_btf_types(names, arch)), set(names))
            with self.assertRaisesRegex(ValueError, "direct"):
                driver_types(env, arch, lambda: dict(arch=arch, imports=table["imports"][:-1]))
            with self.assertRaisesRegex(ValueError, "layout"):
                module_options(kernel, module, {"environment": env})
            selected = driver_layouts(types, names, i386=arch == "x86")
            self.assertEqual(selected["pci_device"], layout)
            query = dict(driver_reader=lambda: selected, driver_objects=lambda _: None)
            ready = module_options(kernel, module, {"environment": env}, **query)
            self.assertEqual(ready["environment"]["pci_device"]["layout"], layout)
            for bad in (dict(flag, bitOffset=96), dict(flag, bitWidth=2), dict(flag, storageOffset=4)):
                with self.assertRaisesRegex(ValueError, "is_busmaster"):
                    driver_layouts([dict(types[0], members=[bad, count]), types[1]], names, i386=arch == "x86")
            conflict = dict(pci_device=dict(layout=dict(layout, enable_cnt=12), transactions=rows))
            with self.assertRaisesRegex(ValueError, "conflicts"):
                module_options(kernel, module, {"environment": conflict}, **query)
            for bad in (dict(first, count=1), dict(first, count=-1), dict(first, errno=4096),
                        dict(first, op="pci_disable_device"), dict(first, op="pci_unknown"),
                        dict(first, device=7), dict(first, status=0), dict(first, errno=0),
                        dict(first, device=(1 << (32 if arch == "x86" else 64)) - 4096)):
                with self.assertRaisesRegex(ValueError, "pci_device"):
                    module_options(kernel, module, {"environment": dict(pci_device=dict(layout=layout, transactions=[bad]))})
            for bad in (dict(layout, enable_cnt=8), dict(layout, enable_cnt=17),
                        dict(layout, is_busmaster_bit=524288)):
                with self.assertRaisesRegex(ValueError, "pci_device"):
                    module_options(kernel, module, {"environment": dict(pci_device=dict(layout=bad, transactions=rows))})

    def test_pci_capability_positions_match_standard_and_extended_layouts(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            first = dict(op="pci_find_capability", device=7, cap=9, value=64)
            second = dict(first, op="pci_find_next_capability", start=64, value="0xfc")
            bus = dict(op="pci_bus_find_capability", bus=8, devfn=0, cap=255, value=0)
            ext = dict(first, op="pci_find_ext_capability", cap="0xffff", value=256)
            last = dict(ext, op="pci_find_next_ext_capability", start=256, value="0xffc")
            rows = [first, second, bus, ext, last, dict(last, start=0, value=0)]
            ready = module_options(kernel, module, {"environment": {"pci_config": rows}})
            self.assertEqual(ready["environment"]["pci_config"], rows)
            for bad in (dict(first, cap=256), dict(first, value=256), dict(first, value=63),
                        dict(first, value=65), dict(first, status=0), dict(first, start=0),
                        dict(bus, devfn=256), dict(bus, device=42), dict(second, start=0),
                        dict(second, start=252), dict(ext, cap=65536), dict(ext, value=252),
                        dict(last, start=4096), dict(last, start=257), dict(last, value=4096)):
                with self.assertRaisesRegex(ValueError, "pci_config"):
                    module_options(kernel, module, {"environment": {"pci_config": [bad]}})

    def test_pci_config_access_width_status_and_bus_identity(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            pointer = (1 << (32 if arch == "x86" else 64)) - 4096
            read = dict(op="pci_read_config_byte", device=hex(pointer), offset=4095,
                        value=255, status=0)
            bus = dict(op="pci_bus_read_config_dword", bus=42, devfn=0,
                       offset="0xffc", status="0x86")
            write = dict(bus, op="pci_bus_write_config_dword", devfn=255,
                         value="0xffffffff", status=0)
            rows = [read, bus, dict(bus, value=0), write,
                    dict(bus, offset=3, status=0x87),
                    dict(write, offset=3, status=0x87)]
            ready = module_options(kernel, module, {"environment": {"pci_config": rows}})
            self.assertEqual(ready["environment"]["pci_config"], rows)
            for bad in ([], [read] * 4097, [True], [dict(read, value=256)],
                        [dict(read, status=1)], [dict(read, offset=4096)],
                        [dict(read, device=pointer + 1)], [dict(read, device=0)],
                        [dict(read, status=False)], [dict(read, op="pci_read_config_qword")],
                        [dict(bus, devfn=256)], [dict(bus, device=1)], [dict(bus, offset=3)],
                        [dict(bus, offset=1, status=0x87, value=0)],
                        [dict(bus, status=0)], [dict(write, offset=1)],
                        [dict(write, value=0x100000000)], [dict(write, errno=5)]):
                with self.assertRaisesRegex(ValueError, "pci_config"):
                    module_options(kernel, module, {"environment": {"pci_config": bad}})

    def test_gpio_chip_data_does_not_change_consumer_ownership(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            maximum = (1 << (32 if arch == "x86" else 64)) - 4096
            chip = dict(op="gpiochip_get_data", chip=hex(maximum), data=0)
            get = dict(op="gpiod_get", device=7, flags=1, descriptor=8)
            put = dict(op="gpiod_put", descriptor=8)
            rows = [chip, get, dict(chip, data=hex(maximum)), put]
            ready = module_options(kernel, module, {"environment": {"gpio": rows}})
            self.assertEqual(ready["environment"]["gpio"], rows)
            for bad in (dict(chip, chip=0), dict(chip, data=True),
                        dict(chip, data=maximum + 1), dict(chip, chip=maximum + 1),
                        dict(chip, errno=0), dict(chip, op="devm_gpiochip_get_data"),
                        dict(op="gpiochip_get_data", chip=1)):
                with self.assertRaisesRegex(ValueError, "gpio"):
                    module_options(kernel, module, {"environment": {"gpio": [bad]}})

    def test_module_gpio_validates_operation_and_descriptor_lifetime(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            limit = (1 << (32 if arch == "x86" else 64)) - 4095
            get = dict(op="devm_gpiod_get_index_optional", device=7, connection="reset",
                       index="0xffffffff", flags=15, descriptor=hex(limit - 1))
            put = dict(op="devm_gpiod_put", device="0x7", descriptor=limit - 1)
            value = dict(op="gpiod_get_value", descriptor=limit - 1, value=1)
            optional = dict(op="gpiod_get_optional", device=7, flags=0, errno=2)
            rows = [optional, dict(op="gpiod_put", descriptor=0), get, value, put, get, put]
            env = {"gpio": rows}
            ready = module_options(kernel, module, {"environment": env})
            self.assertEqual(ready["environment"]["gpio"], rows)
            for invalid in (None, [], [optional] * 4097, [False], [get, get], [put],
                            [get, put, value], [get, dict(put, device=8)],
                            [dict(put, descriptor=0)], [dict(op="gpiod_put", descriptor=0, errno=0)],
                            [get, dict(op="gpiod_put", descriptor=limit - 1)],
                            [get, dict(value, value=2)], [get, dict(value, errno=5)],
                            [get, dict(value, op="gpiod_direction_output")],
                            [get, dict(value, op="gpiod_to_irq", value=0)],
                            [get, dict(value, op="devm_gpiod_get_value")],
                            [dict(get, device=limit)], [dict(get, descriptor=limit)],
                            [dict(get, flags=2)], [dict(get, index=True)],
                            [dict(get, connection="a\0")], [dict(get, connection="é" * 129)],
                            [dict(get, errno=517)], [dict(optional, errno=4096)],
                            [dict(optional, index=1)], [dict(optional, errno=0)]):
                with self.assertRaisesRegex(ValueError, "gpio"):
                    module_options(kernel, module, {"environment": {"gpio": invalid}})
            with self.assertRaisesRegex(ValueError, "gpio"):
                module_options(kernel, None, {"environment": env})
            with self.assertRaisesRegex(ValueError, "gpio"):
                module_options(kernel, module, {"environment": env}, kernel_id="vmlinux")

    def test_module_transfer_handles_follow_guest_pointer_width(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            top = 1 << (32 if arch == "x86" else 64)
            for name, key, fields in (
                    ("regmap", "map", dict(op="read", reg=1, value=42)),
                    ("smbus", "client", dict(op="read_byte", value=42)),
                    ("i2c", "adapter", dict(op="transfer", messages=[
                        dict(address=74, flags=1, length=1, bytes_hex="2a")])),
                    ("i2c", "client", dict(op="buffer_flags", flags=0, length=1, bytes_hex="e1")),
                    ("usb_control", "device", dict(op="recv", endpoint=0, memflags=0, request=1,
                                                   request_type=128, value=0, index=0, length=1,
                                                   timeout_ms=1, bytes_hex="2a"))):
                with self.subTest(arch=arch, field=name):
                    rows = [{**fields, key: h} for h in (3, hex(top - 4096))]
                    ready = module_options(kernel, module, {"environment": {name: rows}})
                    self.assertEqual(ready["environment"][name], rows)
                    for bad in (None, [], {}, [None], rows * 2049):
                        with self.assertRaisesRegex(ValueError, name):
                            module_options(kernel, module, {"environment": {name: bad}})
                    for h in (True, 0, -1, hex(top - 4095), hex(top - 1), hex(top + 8)):
                        with self.assertRaisesRegex(ValueError, name + r"\[2\]\." + key):
                            module_options(kernel, module, {"environment": {name: [*rows, {**fields, key: h}]}})

    def test_i386_module_accepts_wide_clocks(self):
        kernel = dict(self.kernel, arch="x86")
        module = dict(self.module, arch="x86")
        values = dict(monotonic_ns="0x7FFFFFFFFFFFFFFF", realtime_ns=42,
                      jiffies="0xFFFFFFFFFFFFFFFE", boottime_ns=0, raw_ns=91,
                      tai_ns="0x123456789ABCDEF")
        result = module_options(kernel, module, {"environment": values})
        for key, value in values.items():
            self.assertEqual(result["environment"][key], value)

    def test_i386_delay_records_keep_64_bit_observations(self):
        kernel = dict(self.kernel, arch="x86")
        module = dict(self.module, arch="x86")
        values = dict(jiffies="0xFFFFFFFF", monotonic_ns=1,
                      delays=[dict(op="msleep", msecs=5000, elapsed_ns=5000000000, ticks=1500)])
        result = module_options(kernel, module, {"environment": values})
        for key, value in values.items():
            self.assertEqual(result["environment"][key], value)

    def test_interruptible_sleep_extra_tick_is_a_single_kernel_setting(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            row = dict(op="msleep_interruptible", msecs=10, elapsed_ns=0, ticks=0, remaining_ticks=4)
            env = dict(msleep_extra_tick=True, jiffies=0, delays=[row])
            result = module_options(kernel, module, {"environment": env})["environment"]
            self.assertIs(result["msleep_extra_tick"], True)
            self.assertEqual(result["delays"], [row])
            for invalid in (dict(env, msleep_extra_tick=1), dict(msleep_extra_tick=True)):
                with self.assertRaisesRegex(ValueError, "msleep_extra_tick"):
                    module_options(kernel, module, {"environment": invalid})
            if arch != "x86":
                with self.assertRaisesRegex(ValueError, "msleep_extra_tick"):
                    module_options(dict(kernel, linux_identity=dict(android_branch="android14-6.1")),
                                   module, {"environment": env}, gki_from_image=True)

    def test_i386_module_services_have_explicit_policy_and_layouts(self):
        kernel, _ = images("x86")
        module = dict(self.module, arch="x86")
        policy = dict(pci_devices="none", acpi_devices="none", idle_workqueues=["0x41234000"],
                      hyperv_initialized=False,
                      usb_disabled=False, firmware_drivers_only=True,
                      probe_enomem_log=True, probe_deferred_debug=False,
                      need_resched=False, debugfs="off", network_devices="none", drm_debug="0x80000000")
        env = dict(driver_policy=policy, dmi={}, spinlock_layout="qspinlock", xarray_mark_shift=25,
                   random_bytes_hex="01020304", bitmap_abi={"next_bit_args": 6},
                   memory_pages=dict(totalram=1024, freeram=512, sharedram=6,
                                     bufferram=12, totalhigh=128, freehigh=64),
                   firmware=[dict(op="request_firmware", name="fw.bin", device=0, errno=2)])
        self.assertEqual(driver_types(env, "x86", lambda: self.fail()), [])
        result = module_options(kernel, module, {"environment": env},
                                driver_reader=lambda: {}, driver_objects=lambda e: None)
        self.assertEqual(result["environment"]["driver_policy"], policy)
        self.assertEqual(result["environment"]["random_bytes_hex"], "01020304")
        self.assertEqual(result["environment"]["memory_pages"], env["memory_pages"])
        self.assertEqual(result["environment"]["bitmap_abi"], env["bitmap_abi"])
        for bad in (dict(need_resched=0), dict(usb_disabled=1), dict(firmware_drivers_only=None),
                    dict(hyperv_initialized=1), dict(hyperv_initialized="false"),
                    dict(probe_enomem_log=0), dict(probe_deferred_debug="false"),
                    dict(drm_debug=1 << 32), dict(drm_debug=True), {}, dict(debugfs="on"), [],
                    dict(acpi_devices="some"),
                    dict(idle_workqueues=[]), dict(idle_workqueues=[0]),
                    dict(idle_workqueues=[8, "0x8"]), dict(idle_workqueues=["0x100000000"])):
            with self.assertRaisesRegex(ValueError, "driver_policy"):
                module_options(kernel, module, {"environment": dict(env, driver_policy=bad)})
        with self.assertRaisesRegex(ValueError, "qspinlock"):
            driver_types(dict(xarray_mark_shift=25), "x86", lambda: self.fail())
        records = [dict(bus_type="bus", errno=0), dict(acpi_bus_type="acpi", errno=0),
                   dict(kmem_cache="packets", object_size=62, alignment=4, cache="0x4b000000"),
                   dict(bus_notifier="block", bus_symbol="bus", errno=0)]
        rows = [dict(name=name, branches=1, kind="function")
                for name in ("bus_register", "bus_register_notifier", "register_acpi_bus_type",
                             "__kmem_cache_create")]
        options = {"driver_registrations": records}
        self.assertEqual(driver_types(options, "x86", lambda: dict(arch="x86", imports=rows)),
                         ["notifier_block"])
        for row in rows:
            partial = [entry for entry in rows if entry != row]
            with self.assertRaisesRegex(ValueError, "direct"):
                driver_types(options, "x86", lambda: dict(arch="x86", imports=partial))
        with self.assertRaisesRegex(ValueError, "idle_workqueues"):
            module_options(kernel, module, {"environment": dict(
                options, driver_policy=dict(idle_workqueues=[0x4b000000]))})

    def test_managed_misc_and_led_registrations_use_provider_imports(self):
        registrations = [dict(misc="device", errno=0, dependency_id="support"),
                         dict(led_trigger="indicator", errno=12, dependency_id="support")]
        env = dict(dependency_lifecycle=["support"], driver_registrations=registrations)
        for arch in ("x86", "x86_64", "aarch64"):
            calls = [dict(name=n, kind="function", branches=1)
                     for n in ("misc_register", "led_trigger_register")]

            def query(imports):
                table = dict(arch=arch, imports=imports)
                return scoped_driver_types(env, arch, lambda: dict(arch=arch, imports=calls),
                                           lambda: {"support": ({}, table)})

            self.assertEqual(query(calls), [])
            for index, call in enumerate(calls):
                with self.assertRaisesRegex(ValueError, call["name"]):
                    query([calls[1 - index]])

    def test_rwlock_layout_checks_aliases_nested_counters_and_wait_lock(self):
        outer = self.table("rwlock_t", 8, [("raw_lock", 0, 8, "arch_rwlock_t")])
        lock = self.table("qrwlock", 8, [("wait_lock", 4, 4, "arch_spinlock_t")])
        bits = self.table("bits", 4, [("cnts", 0, 4, "struct atomic_t"), ("wlocked", 0, 1, "u8")])
        lock["members"].append(dict(name="", kind="union", offset=0, bitOffset=0, size=4,
                                    members=bits["members"]))
        wait = self.table("qspinlock", 4, [("locked", 0, 1, "u8"), ("pending", 1, 1, "u8"),
                                           ("tail", 2, 2, "u16")])
        counter = self.table("atomic_t", 4, [("counter", 0, 4, "int32_t")])

        def alias(name, base, size):
            return dict(name=name, kind="typedef", origin="btf", size=size, target="struct " + base)

        inner = [lock, wait, counter, alias("arch_rwlock_t", "qrwlock", 8),
                 alias("arch_spinlock_t", "qspinlock", 4)]
        setting = dict(rwlock_layout="qrwlock")
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            names = driver_types(setting, arch, lambda: self.fail("layout query should not read imports"))
            if arch == "x86":
                self.assertEqual(names, [])
                self.assertEqual(driver_btf_types(names, arch, environment=setting), [])
                requested = driver_btf_types(names, arch, module_btf=True, environment=setting)
                self.assertCountEqual(requested, [t["name"] for t in [outer, *inner]])
                result = driver_layouts([outer, *inner], requested, i386=True)
                self.assertEqual(result, setting)
                with self.assertRaises(ValueError):
                    driver_layouts([dict(outer, size=4), *inner], requested, i386=True)
                with self.assertRaisesRegex(ValueError, "conflicts with rwlock_layout"):
                    module_options(kernel, module, {"environment": setting},
                                   driver_reader=lambda: dict(rwlock_layout="unknown"),
                                   driver_objects=lambda env: None)
            else:
                self.assertCountEqual(names, [t["name"] for t in [outer, *inner]])
                result = driver_layouts([outer, *inner], names)
                self.assertEqual(result, setting)
                wrapped = [alias("rwlock_t", "rwlock", 8), dict(outer, name="rwlock"), *inner]
                self.assertEqual(driver_layouts(wrapped, names), result)
                for bad in ([dict(outer, size=64), *inner], wrapped[0:1] + inner,
                            [outer, *inner[:-1], alias("arch_spinlock_t", "debug_lock", 4)]):
                    with self.assertRaises(ValueError):
                        driver_layouts(bad, names)
                for field in [*outer["members"], *lock["members"], *bits["members"],
                              *counter["members"], *wait["members"]]:
                    field["bitOffset"] += 1
                    with self.assertRaises(ValueError):
                        driver_layouts([outer, *inner], names)
                    field["bitOffset"] -= 1
                with self.assertRaisesRegex(ValueError, "conflicts with rwlock_layout"):
                    module_options(kernel, module, {"environment": setting}, driver_reader=lambda: {})
            config = module_options(kernel, module, {"environment": setting}, driver_reader=lambda: result,
                                    driver_objects=lambda env: None)
            self.assertEqual(config["environment"]["rwlock_layout"], "qrwlock")
            self.assertNotIn("spinlock_layout", config["environment"])
            with self.assertRaisesRegex(ValueError, "requires qrwlock"):
                module_options(kernel, module, {"environment": dict(rwlock_layout="qspinlock")})

    def test_mutex_initializer_checks_guest_words_and_explicit_oem_writes(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            word = 4 if arch == "x86" else 8
            layout = "ilp32-osq" if word == 4 else "lp64-osq"
            env = dict(mutex_layout=layout, mutex_owner="0xff800100")
            size = 3 * word + 8
            lock = [("owner", 0, word, "atomic_long_t"),
                    ("wait_lock", word, 4, "raw_spinlock_t"),
                    ("osq", word + 4, 4, "struct optimistic_spin_queue"),
                    ("wait_list", word + 8, 2 * word, "struct list_head")]
            helpers = [self.table("optimistic_spin_queue", 4, [("tail", 0, 4, "struct atomic_t")]),
                       self.table("raw_spinlock", 4, [("raw_lock", 0, 4, "arch_spinlock_t")]),
                       self.table("list_head", 2 * word, [("next", 0, word, "struct list_head *"),
                                                          ("prev", word, word, "struct list_head *")])]

            def query(calls):
                return driver_types(env, arch, lambda: dict(arch=arch, imports=calls))

            def prepare(options, btf=None):
                readers = {} if btf is None else dict(driver_reader=lambda: btf, driver_objects=lambda e: None)
                return module_options(kernel, module, {"environment": options}, **readers)["environment"]

            row = dict(name="__mutex_init", kind="function", branches=1)
            generic = dict(row, name="mutex_init_generic")
            names = query([row])
            self.assertEqual(names, query([generic]))
            self.assertEqual(names, query([row, generic]))
            self.assertEqual(driver_btf_types(names, arch, module_btf=True), names)
            if arch == "x86":
                fixed = ["work_struct", "timer_list"]
                self.assertEqual(driver_btf_types(fixed, arch), [])
                work = ["work_struct", "list_head", "timer_list", "hlist_node"]
                self.assertEqual(driver_btf_types(fixed, arch, module_btf=True), work)
                self.assertEqual(driver_btf_types([*names, *fixed], arch, module_btf=True),
                                 list(dict.fromkeys([*names, *work])))
                with self.assertRaisesRegex(ValueError, "i386 driver BTF"):
                    driver_btf_types([*names, "unrecognized"], arch)
            for bad in ([], [dict(row, branches=0)], [generic, dict(row, kind="object")]):
                with self.assertRaisesRegex(ValueError, "direct"):
                    query(bad)
            record = self.table("mutex", size, lock)
            checked = driver_layouts([record, *helpers], names, mutex_layout=layout)
            self.assertEqual(checked["mutex"], size)
            self.assertEqual(prepare(env, checked)["mutex_layout"], layout)
            self.assertEqual(prepare(dict(mutex_owner=8))["mutex_owner"], 8)
            for bad in ("lp64-osq" if word == 4 else "ilp32-osq", None, "debug"):
                with self.assertRaisesRegex(ValueError, "mutex_layout"):
                    prepare(dict(env, mutex_layout=bad))
            for bad in (dict(record, size=size + 4), self.table("mutex", size, lock[:-1]),
                        self.table("mutex", size, [("owner", 0, word, "int"), *lock[1:]])):
                with self.assertRaises(ValueError):
                    driver_layouts([bad, *helpers], names, mutex_layout=layout)
            oem = dict(env, mutex_layout="lp64-osq-clear-oem")
            with self.assertRaisesRegex(ValueError, "mutex_layout"):
                prepare(oem, checked)
            if word == 8:
                android = self.table("mutex", 48, [*lock, ("android_oem_data1", 32, 16, "u64 [2]")])
                extended = driver_layouts([android, *helpers], names, mutex_layout=layout)
                for choice in (env, oem):
                    self.assertEqual(prepare(choice, extended)["mutex_layout"], choice["mutex_layout"])
                with self.assertRaises(ValueError):
                    driver_layouts([dict(record, size=48), *helpers], names, mutex_layout=layout)

    def test_rwsem_operations_validate_owner_and_reader_release(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)

            def check(env):
                return module_options(kernel, module, {"environment": env})["environment"]

            base = dict(rwsem_layout="list-osq", mutex_owner="0x12345000")
            for mode in ("retain", "clear"):
                env = dict(base, rwsem_reader_release=mode)
                self.assertEqual(check(env)["rwsem_reader_release"], mode)
            for mode in ("", "off", [], 1):
                with self.assertRaisesRegex(ValueError, "rwsem_reader_release"):
                    check(dict(base, rwsem_reader_release=mode))
            with self.assertRaisesRegex(ValueError, "mutex_owner"):
                check(dict(rwsem_layout="list-osq", rwsem_reader_release="clear"))
            with self.assertRaisesRegex(ValueError, "rwsem_layout"):
                check(dict(mutex_owner=8, rwsem_reader_release="retain"))
            invalid = [0, 3, "current_task", False, None]
            if arch == "x86":
                invalid.append("0x100000000")
            for owner in invalid:
                with self.subTest(arch=arch, owner=owner), self.assertRaisesRegex(ValueError, "mutex_owner"):
                    check(dict(base, mutex_owner=owner))
            if arch == "aarch64":
                env = dict(base, mutex_owner="current_task", current_task=dict(size=8192))
                self.assertEqual(check(env)["mutex_owner"], "current_task")

    def test_rwsem_initializer_checks_the_abi_and_preserves_explicit_clear_policy(self):
        base = [("count", 0, 8, "atomic_long_t"), ("owner", 8, 8, "atomic_long_t"),
                ("osq", 16, 4, "struct optimistic_spin_queue"), ("wait_lock", 20, 4, "raw_spinlock_t"),
                ("wait_list", 24, 16, "struct list_head")]
        extra = [("android_vendor_data1", 40, 8, "u64"), ("android_oem_data1", 48, 16, "u64 [2]")]
        helpers = [self.table("optimistic_spin_queue", 4, [("tail", 0, 4, "struct atomic_t")]),
                   self.table("raw_spinlock", 4, [("raw_lock", 0, 4, "arch_spinlock_t")]),
                   self.table("list_head", 16, [("next", 0, 8, "struct list_head *"),
                                               ("prev", 8, 8, "struct list_head *")])]
        layouts = ("list-osq", "list-osq-clear-android")
        row = dict(name="__init_rwsem", kind="function", branches=1)
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)

            def prepare(value, btf=None):
                readers = {} if btf is None else dict(driver_reader=lambda: btf, driver_objects=lambda e: None)
                return module_options(kernel, module, {"environment": dict(rwsem_layout=value)},
                                      **readers)["environment"]["rwsem_layout"]

            def query(calls):
                return driver_types(dict(rwsem_layout=layouts[0]), arch,
                                    lambda: dict(arch=arch, imports=calls))

            with self.assertRaisesRegex(ValueError, "direct __init_rwsem"):
                query([dict(row, branches=0)])
            calls = [dict(row, name=name) for name in ("down_write", "up_write")]
            self.assertEqual(query(calls), query([row]))
            with self.assertRaisesRegex(ValueError, "direct down_write"):
                query([dict(calls[0], branches=0), calls[1]])
            with self.assertRaisesRegex(ValueError, "direct __init_rwsem"):
                query([dict(row, name="unknown")])
            for bad in (None, "debug", True):
                with self.assertRaisesRegex(ValueError, "rwsem_layout"):
                    prepare(bad)
            if arch == "x86":
                self.assertEqual(query([row]), [])
                self.assertEqual(prepare(layouts[0], {}), layouts[0])
                env = dict(rwsem_layout=layouts[0])
                names = driver_btf_types([], arch, module_btf=True, environment=env)
                self.assertEqual(names, ["rw_semaphore", "optimistic_spin_queue", "raw_spinlock", "list_head"])
                combined = driver_btf_types(["mutex"], arch, module_btf=True, environment=env)
                self.assertCountEqual(combined, ["mutex", *names])
                fields = [("count", 0, 4, "atomic_long_t"), ("owner", 4, 4, "atomic_long_t"),
                          ("osq", 8, 4, "struct optimistic_spin_queue"), ("wait_lock", 12, 4, "raw_spinlock_t"),
                          ("wait_list", 16, 8, "struct list_head")]
                sem = self.table("rw_semaphore", 24, fields)
                links = self.table("list_head", 8, [("next", 0, 4, "struct list_head *"),
                                                     ("prev", 4, 4, "struct list_head *")])
                records = [sem, *helpers[:2], links]
                btf = driver_layouts(records, names, i386=True)
                self.assertEqual(btf, dict(rw_semaphore=24))
                self.assertEqual(prepare(layouts[0], btf), layouts[0])
                with self.assertRaisesRegex(ValueError, "conflicts with rwsem_layout"):
                    prepare(layouts[0], dict(rw_semaphore=40))
                for member in [*sem["members"], *links["members"]]:
                    member["offset"] += 4
                    with self.assertRaises(ValueError):
                        driver_layouts(records, names, i386=True)
                    member["offset"] -= 4
                with self.assertRaises(ValueError):
                    driver_layouts([self.table("rw_semaphore", 40, base), *helpers], names, i386=True)
                with self.assertRaisesRegex(ValueError, "rwsem_layout"):
                    prepare(layouts[1])
                continue
            names = query([row])
            self.assertEqual(names, ["rw_semaphore", "optimistic_spin_queue", "raw_spinlock", "list_head"])
            for size, fields in ((40, base), (64, base + extra)):
                sem = self.table("rw_semaphore", size, fields)
                btf = driver_layouts([sem] + helpers, names)
                self.assertEqual(btf["rw_semaphore"], size)
                self.assertEqual(prepare(layouts[0], btf), layouts[0])
                if size == 64:
                    self.assertEqual(prepare(layouts[1], btf), layouts[1])
                else:
                    with self.assertRaisesRegex(ValueError, "conflicts with rwsem_layout"):
                        prepare(layouts[1], btf)
                for i, field in enumerate(fields):
                    bad = self.table("rw_semaphore", size, fields)
                    bad["members"][i]["offset"] += 4
                    with self.subTest(arch=arch, field=field), self.assertRaises(ValueError):
                        driver_layouts([bad] + helpers, names)
            for size in (32, 48, 64, 176):
                with self.assertRaises(ValueError):
                    driver_layouts([self.table("rw_semaphore", size, base)] + helpers, names)

    def test_directories_use_matching_parent_handles_and_imports(self):
        for arch in ("x86", "x86_64", "aarch64"):
            def prepare(rows, **extra):
                return module_options(images(arch)[0], dict(self.module, arch=arch),
                                      {"environment": dict(driver_registrations=rows, **extra)})
            root = dict(proc_mkdir="driver", parent="0x41000000", directory="0x42000000")
            child = dict(proc_mkdir="stats", parent=0x42000000, directory=0x43000000)
            obj = dict(kobject_create_and_add="demo", parent=0, directory=0)
            good = [root, child, obj]
            env = prepare(good)["environment"]
            self.assertEqual(env["driver_registrations"], good)
            imports = [dict(name=name, branches=1, kind="function")
                       for name in ("proc_mkdir", "kobject_create_and_add")]
            self.assertEqual(driver_types(env, arch, lambda: dict(arch=arch, imports=imports)), [])
            with self.assertRaisesRegex(ValueError, "direct kobject_create_and_add"):
                driver_types(env, arch, lambda: dict(arch=arch, imports=imports[:1]))
            for bad in ([child, root], [root, root], [root, dict(obj, parent=0x42000000)],
                        [dict(obj, parent=8, directory=8)], [dict(child, parent=False)],
                        [dict(obj, parent=0x30002000)], [dict(obj, directory=1 << 64)],
                        [dict(root, proc_mkdir="1", parent=0)], [dict(root, proc_mkdir="../driver")],
                        [dict(root, proc_mkdir="")], [dict(root, proc_mkdir="ä" * 128)],
                        [dict(root, proc_mkdir="bad\x00name")], [dict(root, errno=12)]):
                with self.assertRaisesRegex(ValueError, "directory"):
                    prepare(bad)
            with self.assertRaisesRegex(ValueError, "directory parent"):
                prepare([root], driver_policy=dict(idle_workqueues=[0x41000000]))
            if arch == "x86":
                with self.assertRaisesRegex(ValueError, "directory"):
                    prepare([dict(root, parent=1 << 32)])

    def test_heap_checks_node_abi_flags_and_arena_bounds(self):
        for arch in ("x86", "x86_64", "aarch64"):
            def prepare(heap):
                return module_options(images(arch)[0], dict(self.module, arch=arch),
                                      {"environment": {"heap": heap}})["environment"]["heap"]
            good = dict(size="0x1000", fill="165", slab_buckets=True, kvmalloc_align_arg=False)
            self.assertEqual(prepare(good), good)
            self.assertEqual(prepare(dict(size=64 << 20, fill=255)), dict(size=64 << 20, fill=255))
            for bad in (None, [], {}, dict(good, size=True), dict(good, size=1024),
                        dict(good, size=12288), dict(good, size=128 << 20),
                        dict(good, fill="256"), dict(good, fill=-1), dict(good, fill="9" * 5000),
                        dict(good, slab_buckets=1), dict(good, kvmalloc_align_arg=None),
                        dict(good, alignment=0)):
                with self.assertRaisesRegex(ValueError, "heap"):
                    prepare(bad)

    def test_acpi_platform_policy_and_idle_queue_aliases(self):
        for arch in ("x86", "x86_64", "aarch64"):
            def prepare(**policy):
                out = module_options(images(arch)[0], dict(self.module, arch=arch),
                                     {"environment": {"driver_policy": policy}})
                return out["environment"]["driver_policy"]
            for name in ("none", "video", "vendor", "native", "nvidia-wmi-ec",
                         "apple-gmux", "dell-uart"):
                valid = dict(acpi_backlight=dict(type=name, auto_detect=False),
                             acpi_resources_enforced=True, acpi_tables="none",
                             idle_workqueues=["0X41000000"], cxl_bus_wq=0x41000000)
                self.assertEqual(prepare(**valid), valid)
            q = (1 << (32 if arch == "x86" else 64)) - 4096
            good = dict(idle_workqueues=[hex(q)], cxl_bus_wq=str(q))
            self.assertEqual(prepare(**good), good)
            for value in (None, "native", {}, dict(type="undef"), dict(type="none", native=True),
                          dict(type="vendor", auto_detect=1)):
                with self.assertRaisesRegex(ValueError, "acpi_backlight"):
                    prepare(acpi_backlight=value)
            for bad in (dict(acpi_tables=False), dict(acpi_resources_enforced=1),
                        dict(cxl_bus_wq=8), dict(idle_workqueues=[8], cxl_bus_wq=16),
                        dict(idle_workqueues=[q], cxl_bus_wq=True)):
                with self.assertRaisesRegex(ValueError, "acpi_tables|acpi_resources_enforced|cxl_bus_wq"):
                    prepare(**bad)
            for queues in (None, [], {}, [0], [7], [0x30002000], [8, "0x8"], [q + 8],
                           [q + 4096], list(range(8, 4098 * 8, 8))):
                with self.assertRaisesRegex(ValueError, "idle_workqueues"):
                    prepare(idle_workqueues=queues)

    def test_wmi_guid_inventory_is_explicit_and_case_insensitive(self):
        guid = "1a2b3c4d-5e6f-4123-9abc-defabcdefab1"
        for arch in ("x86", "x86_64", "aarch64"):
            def prepare(guids):
                opts = {"environment": {"driver_policy": {"wmi_guids": guids}}}
                return module_options(images(arch)[0], dict(self.module, arch=arch), opts)
            for valid in ([], [guid], [guid.upper()]):
                self.assertEqual(prepare(valid)["environment"]["driver_policy"]["wmi_guids"], valid)
            for bad in ("none", None, [False], [guid, guid.upper()], [guid + "0"],
                        [guid.replace("-", "_")], [guid[:-1] + "g"],
                        [f"{i:08x}" + guid[8:] for i in range(257)]):
                with self.assertRaisesRegex(ValueError, "wmi_guids"):
                    prepare(bad)

    def test_cpu_match_layouts_follow_btf_and_explicit_guest_features(self):
        kernel, _ = images("x86_64")
        module = dict(self.module, arch="x86_64")
        base = dict(vendor=5, family=6, model=15, stepping=2, features=[17, 63])
        entry = dict(name="x86_match_cpu", branches=1, kind="function")
        options = {"environment": {"x86_cpu": base}}

        def names(arch, rows):
            return driver_types(options["environment"], arch,
                                lambda: dict(arch=arch, imports=rows))

        self.assertEqual(names("x86", [entry]), [])
        types = names("x86_64", [entry])
        self.assertEqual(types, ["x86_cpu_id"])
        for rows in ([], [entry, entry], [dict(entry, branches=0)], [dict(entry, kind="object")]):
            with self.assertRaisesRegex(ValueError, "direct x86_match_cpu"):
                names("x86_64", rows)
        with self.assertRaisesRegex(ValueError, "x86_cpu"):
            names("aarch64", [entry])
        header = [(name, 2 * i, 2, "uint16_t")
                  for i, name in enumerate(("vendor", "family", "model", "steppings", "feature"))]
        flags = [("flags", 10, 2, "uint16_t")]

        def read(extra):
            fields = header + extra + [("driver_data", 16, 8, "kernel_ulong_t")]
            return driver_layouts([self.table("x86_cpu_id", 24, fields)], types)

        for layout, extra in (
                ("legacy", []), ("flags", flags), ("typed", flags + [("type", 12, 1, "uint8_t")]),
                ("platform", flags + [("platform_mask", 12, 1, "uint8_t"),
                                      ("type", 13, 1, "uint8_t")])):
            layouts = read(extra)
            self.assertEqual(layouts, {"x86_cpu_id": layout})
            cpu = dict(base)
            if layout in ("typed", "platform"):
                cpu.update(cpu_type=2, hybrid=False)
            if layout == "platform":
                cpu.update(platform_id=3)
            result = module_options(kernel, module, {"environment": {"x86_cpu": cpu}},
                                    driver_reader=lambda: layouts)
            self.assertEqual(result["environment"]["x86_cpu"], dict(cpu, id_layout=layout))
            self.assertNotIn("id_layout", cpu)
            cpu["id_layout"] = "legacy" if layout != "legacy" else "flags"
            with self.assertRaisesRegex(ValueError, "conflicts with x86_cpu"):
                module_options(kernel, module, {"environment": {"x86_cpu": cpu}},
                               driver_reader=lambda: layouts)
        for fields in ([("type", 12, 1, "uint8_t")], flags + flags, [("flags", 8, 2, "uint16_t")],
                       flags + [("type", 13, 1, "uint8_t")], flags + [("unknown", 12, 1, "uint8_t")]):
            with self.assertRaises(ValueError):
                read(fields)
        flags_cpu = dict(base, id_layout="flags")
        for arch in ("x86", "x86_64", "aarch64"):
            def prepare(cpu):
                return module_options(images(arch)[0], dict(self.module, arch=arch),
                                      {"environment": {"x86_cpu": cpu}})["environment"]
            if arch == "aarch64":
                with self.assertRaisesRegex(ValueError, "x86_cpu"):
                    prepare(flags_cpu)
                continue
            self.assertEqual(prepare(flags_cpu)["x86_cpu"], flags_cpu)
            for bad in (None, base, dict(flags_cpu, id_layout="auto"), dict(flags_cpu, vendor=True),
                        dict(flags_cpu, stepping=16), dict(flags_cpu, family=-1), dict(flags_cpu, model=256),
                        dict(flags_cpu, hybrid=False), dict(flags_cpu, id_layout="typed", cpu_type=0),
                        dict(flags_cpu, id_layout="platform", cpu_type=0, hybrid=False, platform_id=8),
                        *(dict(flags_cpu, features=f) for f in ([0], [1, 1], [65536], [False], {}))):
                with self.subTest(arch=arch, cpu=bad), self.assertRaisesRegex(ValueError, "x86_cpu"):
                    prepare(bad)

    def test_cache_flags_and_structured_arguments(self):
        row = dict(kmem_cache="items", alignment=8, object_size=24, cache=0x4b000000)
        legacy = dict(name="kmem_cache_create", branches=1, kind="function")
        args = dict(name="__kmem_cache_create_args", branches=2, kind="function")
        tables = ["kmem_cache_args"]

        def check(arch, records, imports):
            return driver_types(dict(driver_registrations=records), arch,
                                lambda: dict(arch=arch, imports=imports))

        for flag in (0, 0x10, 0x2000, "0x120000"):
            call = dict(legacy, name="__kmem_cache_create") if flag == 0x10 else legacy
            self.assertEqual(check("x86", [dict(row, flags=flag)], [call]), [])
        for entry in (dict(row, flags=1), dict(row, flags=True), dict(row, flags=1 << 32),
                      dict(row, args_size=32), dict(row, args_size=0)):
            with self.assertRaisesRegex(ValueError, "i386 driver"):
                check("x86", [entry], [legacy, args])
        decl = dict(row, args_size="btf", flags=16)
        for arch in ("x86_64", "aarch64"):
            self.assertEqual(check(arch, [decl], [args]), tables)
            self.assertEqual(check(arch, [row, decl], [legacy, args]), tables)
            self.assertEqual(check(arch, [dict(row, args_size=0, alignment=0)], [args]), [])
            for missing in ([legacy], [args], [legacy, dict(args, branches=0)]):
                with self.assertRaisesRegex(ValueError, "direct"):
                    check(arch, [row, decl], missing)
        fields = [("align", 0, 4, "uint32_t"), ("useroffset", 4, 4, "uint32_t"),
                  ("usersize", 8, 4, "uint32_t"), ("freeptr_offset", 12, 4, "uint32_t"),
                  ("use_freeptr_offset", 16, 1, "bool"), ("ctor", 24, 8, "void (*)(void *)")]
        kernel, _ = images("aarch64")
        for size in (32, 40):
            extra = [("sheaf_capacity", 32, 4, "uint32_t")] if size == 40 else []
            record = self.table("kmem_cache_args", size, fields + extra)
            layouts = driver_layouts([record], tables)
            self.assertEqual(layouts["kmem_cache_args"], size)

            def prepare(value):
                env = dict(driver_registrations=[dict(decl, args_size=value)])
                result = module_options(kernel, self.module, {"environment": env},
                                        driver_reader=lambda: layouts)
                return result["environment"]["driver_registrations"][0]["args_size"]

            self.assertEqual(prepare("btf"), size)
            self.assertEqual(prepare(hex(size)), size)
            for bad in (72 - size, False, "auto", None):
                with self.assertRaisesRegex(ValueError, "kmem_cache.args_size"):
                    prepare(bad)
            for member in record["members"]:
                member["offset"] += 1
                with self.assertRaisesRegex(ValueError, member["name"]):
                    driver_layouts([record], tables)
                member["offset"] -= 1

    def test_scsi_templates_match_imports_and_guest_handles(self):
        kernel, _ = images("x86")
        module = dict(self.module, arch="x86")
        records = [{key: "table" + str(i), "transport": i * 8}
                   for i, key in enumerate(("sas", "sas_domain", "fc_transport", "spi_transport",
                                            "iscsi_transport"))]
        env = dict(driver_registrations=records)
        calls = [dict(name=name, branches=1, kind="function") for name in
                 ("sas_attach_transport", "sas_domain_attach_transport", "fc_attach_transport",
                  "spi_attach_transport", "iscsi_register_transport")]
        for arch in ("x86", "x86_64", "aarch64"):
            def imports():
                return dict(arch=arch, imports=calls)
            self.assertEqual(driver_types(env, arch, imports), [])
            for call in calls:
                call["branches"] = 0
                with self.assertRaisesRegex(ValueError, "direct " + call["name"]):
                    driver_types(env, arch, imports)
                call["branches"] = 1
        module_options(kernel, module, {"environment": env})
        for handle in (7, 0xfffff008, 1 << 32, None):
            with self.subTest(handle=handle), self.assertRaisesRegex(ValueError, "i386 driver"):
                module_options(kernel, module, {"environment": dict(driver_registrations=[
                    dict(fc_transport="table", transport=handle)])})
        with self.assertRaisesRegex(ValueError, "duplicate i386 driver"):
            module_options(kernel, module, {"environment": dict(driver_registrations=[
                dict(fc_transport="a", transport=8), dict(spi_transport="b", transport="0x8")])})

    def test_platform_name_pointer_replaces_the_opaque_handle(self):
        entry = dict(platform_device="sensor", id=-1, name_pointer=True)
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)

            def options(row):
                return {"environment": dict(driver_registrations=[row])}

            view = dict(platform_device="sensor", id=1, added_prefix_hex="a10000002b000000")
            for row in (entry, dict(entry, add_errno=19), dict(entry, data_hex="0102"), view,
                        dict(view, data_hex="aa")):
                with self.subTest(arch=arch, row=row):
                    module_options(kernel, module, options(row))
            for row in (dict(view, name_pointer=True), dict(view, device=1), dict(view, add_errno=1),
                        dict(view, data_hex="01", data_errno=12), dict(view, added_prefix_hex=""),
                        dict(view, added_prefix_hex="xy"*8), dict(view, added_prefix_hex="00"*4097),
                        dict(view, added_prefix_hex="00"*3),
                        dict(entry, name_pointer=False), dict(entry, name_pointer=1),
                        dict(entry, device=0), dict(entry, device="0x4b000000"),
                        dict(platform_device_full="sensor", id=-1, name_pointer=True, errno=0)):
                with self.subTest(arch=arch, row=row), self.assertRaises(ValueError):
                    module_options(kernel, module, options(row))

    def test_platform_device_imports_and_i386_resources(self):
        device = dict(platform_device="sensor", id=-1, device="0x4b000000")
        full = dict(device, resources="guest_resources", resource_count=2)
        for arch in ("x86", "x86_64", "aarch64"):
            env = dict(driver_registrations=[full])
            row = dict(name="platform_device_alloc", branches=1, kind="function")
            self.assertEqual(driver_types(env, arch, lambda: dict(arch=arch, imports=[row])), [])
            with self.assertRaisesRegex(ValueError, "direct platform_device_alloc"):
                driver_types(env, arch, lambda: dict(arch=arch, imports=[dict(row, branches=0)]))
        kernel, _ = images("x86")
        module = dict(self.module, arch="x86")
        for entry in (device, dict(device, device=0), dict(full, id=-2, resource_errno=12),
                      dict(full, id=0, add_errno=16), dict(full, resource_size=40)):
            module_options(kernel, module, {"environment": dict(driver_registrations=[entry])})
        for entry in (dict(device, id=False), dict(device, id=-3), dict(device, id=0x80000000),
                      dict(device, device=3), dict(device, device=0x100000000),
                      dict(device, resource_count=1), dict(device, errno=12),
                      dict(full, device=0), dict(full, resource_count=0),
                      dict(full, resource_errno=5), dict(full, resource_errno=12, add_errno=5),
                      dict(full, resource_size=64), dict(full, add_errno=4096)):
            with self.subTest(entry=entry), self.assertRaisesRegex(ValueError, "i386 driver"):
                module_options(kernel, module, {"environment": dict(driver_registrations=[entry])})
        with self.assertRaisesRegex(ValueError, "duplicate i386 driver"):
            module_options(kernel, module, {"environment": dict(driver_registrations=[device, full])})

    def test_simple_led_trigger_slots(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)

            def prepare(row):
                return module_options(kernel, module, dict(environment=dict(driver_registrations=[row])))

            record = dict(led_trigger_simple="slot", name="indicator", trigger=0x32000000)
            prepare(record)
            prepare(dict(record, trigger=0))
            for bad in (dict(trigger=0x32000001), dict(trigger=-8), dict(name=""),
                        dict(led_trigger_simple=""), dict(errno=12)):
                with self.subTest(arch=arch, bad=bad), self.assertRaises(ValueError):
                    prepare(dict(record, **bad))

    def test_module_parameters_follow_guest_word_size_and_require_opaque_ops(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            width = 32 if arch == "x86" else 64

            def prepare(rows, **options):
                base = dict(environment=dict(module_parameters=rows, **options))
                return module_options(kernel, module, base)

            ports = dict(name="port", type="ulong", values=[768, hex((1 << width) - 1)], count="used")
            quiet = dict(name="quiet", type="bool", value=True)
            limit = dict(name="limit", storage="threshold", type="short", value=-32768)
            env = prepare([ports, quiet, limit])["environment"]
            self.assertEqual(env["import_kinds"], dict.fromkeys(
                ("param_array_ops", "param_ops_ulong", "param_ops_bool", "param_ops_short"), "opaque"))
            for rows in ([], [ports] * 2, [dict(ports, values=[])], [dict(ports, values=[0] * 257)],
                         [dict(quiet, count="n")], [dict(quiet, value=1)], [dict(limit, value=-32769)],
                         [dict(ports, value=1)], [dict(ports, values=[1 << width])],
                         [dict(ports, values=[-1])], [dict(ports, count="port")],
                         [dict(quiet, type="custom")], [limit, dict(quiet, storage="threshold")]):
                with self.subTest(arch=arch, rows=rows), self.assertRaisesRegex(ValueError, "module_parameters"):
                    prepare(rows)
            for opts in (dict(import_kinds={"param_ops_ulong": "function"}),
                         dict(import_data={"param_array_ops": {"size": 8}})):
                with self.subTest(arch=arch, opts=opts), self.assertRaisesRegex(ValueError, "param"):
                    prepare([ports], **opts)

    def test_lockdown_observations_are_explicit_guest_results(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            policy = dict(lockdown=dict(dev_mem=-1, module_parameters=0))
            options = dict(environment=dict(driver_policy=policy))
            module_options(kernel, module, options)
            for bad in (None, {}, [], {"dev_mem": True}, {"dev_mem": 1},
                        {"unknown": 0}, {"module_parameters": -4096}):
                policy["lockdown"] = bad
                with self.subTest(arch=arch, bad=bad), self.assertRaisesRegex(ValueError, "lockdown"):
                    module_options(kernel, module, options)

    def test_target_fabric_requires_bounded_names_and_template(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)

            def prepare(row):
                return module_options(kernel, module, dict(environment=dict(driver_registrations=[row])))

            record = dict(target_fabric="ops", name="demo", errno=0)
            prepare(record)
            prepare(dict(record, alias="alt", errno=12))
            for bad in (dict(name=""), dict(name="n" * 32), dict(alias=""), dict(alias="x" * 32),
                        dict(target_fabric=""), dict(extra=0), dict(errno=4096)):
                with self.subTest(arch=arch, bad=bad), self.assertRaisesRegex(ValueError, "target_fabric"):
                    prepare(dict(record, **bad))

    def test_observed_empty_driver_walk_and_warning(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)

            def prepare(row):
                return module_options(kernel, module, dict(environment=dict(driver_registrations=[row])))

            offset = 4 if arch == "x86" else 8
            walk = dict(devices="none", callback="visit", device_driver_offset=offset)
            row = dict(bus="pci", driver="sample", module_name="sensor", errno=0, device_walk=walk)
            prepare(row)
            for bad in (None, {}, dict(walk, callback=""), dict(walk, devices="all"),
                        dict(walk, device_driver_offset=offset // 2), dict(walk, extra=True)):
                with self.subTest(arch=arch, bad=bad), self.assertRaisesRegex(ValueError, "device_walk"):
                    prepare(dict(row, device_walk=bad))
            with self.assertRaisesRegex(ValueError, "device_walk"):
                prepare(dict(row, errno=19))
            row.pop("device_walk")
            prepare(dict(row, errno=19, unregister_after_error="warn"))
            for bus, err, policy in (("pci", 0, "warn"), ("usb", 19, "warn"), ("pci", 19, "ignore")):
                with self.subTest(arch=arch, bus=bus, err=err), self.assertRaisesRegex(ValueError, "unregister"):
                    prepare(dict(row, bus=bus, errno=err, unregister_after_error=policy))

    def test_missing_symbol_observations(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            options = dict(environment=dict(driver_policy=dict(missing_symbols=["absent", "demo"])))
            module_options(kernel, module, options)
            for bad in ([], ["a", "a"], ["x" * 256], ["a\x00b"], "absent", [{}], list(map(str, range(65)))):
                options["environment"]["driver_policy"]["missing_symbols"] = bad
                with self.subTest(arch=arch, bad=bad), self.assertRaisesRegex(ValueError, "missing_symbols"):
                    module_options(kernel, module, options)

    def test_pending_pointer_ids_require_an_explicit_observation(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            options = dict(environment=dict(driver_policy={"pointer_ids": "pending"}))
            module_options(kernel, module, options)
            for invalid in (False, "available", "", 1, None):
                options["environment"]["driver_policy"]["pointer_ids"] = invalid
                with self.subTest(arch=arch, invalid=invalid), self.assertRaisesRegex(ValueError, "pointer_ids"):
                    module_options(kernel, module, options)

    def test_idle_completion_and_named_sysfs_links(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            row = dict(parent="pci_bus_type", name="sample", present=False)

            def options(links):
                env = dict(driver_policy=dict(sysfs_links=links),
                           import_kinds=dict(pci_bus_type="opaque"))
                return dict(environment=env)

            module_options(kernel, module, options([row]))
            for invalid in ([], [row, row], [dict(row, parent="bad")], [dict(row, name="..")],
                            [dict(row, name="a/b")], [dict(row, present=0)], [dict(row, more=True)]):
                with self.subTest(arch=arch, invalid=invalid), self.assertRaisesRegex(ValueError, "sysfs_links"):
                    module_options(kernel, module, options(invalid))
            args = dict(environment=dict(driver_policy=dict(completion_timeouts="expire")))
            with self.assertRaisesRegex(ValueError, "completion_timeouts"):
                module_options(kernel, module, args)
            args["environment"]["spinlock_layout"] = "qspinlock"
            module_options(kernel, module, args)

    def test_trace_array_checks_both_signatures_and_handle_lifetime(self):
        first = dict(system="guest", enable=True, errno=0)
        second = dict(system="guest", event="idle", enable=False, errno=2)
        row = dict(trace_array="demo", instance="0x4d001000", events=[first, second])
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)

            def prepare(items):
                return module_options(kernel, module, {"environment": {"driver_registrations": items}})
            for item in (row, dict(row, systems="guest"), dict(row, systems=None),
                         dict(trace_array="absent", instance=0)):
                self.assertEqual(prepare([item])["environment"]["driver_registrations"], [item])
            env = dict(driver_registrations=[dict(row, systems="guest")])
            calls = [dict(name=name, branches=1, kind="function")
                     for name in ("trace_array_get_by_name", "trace_array_set_clr_event")]
            self.assertEqual(driver_types(env, arch, lambda: dict(arch=arch, imports=calls)), [])
            for i, call in enumerate(calls):
                with self.assertRaisesRegex(ValueError, call["name"]):
                    driver_types(env, arch, lambda: dict(arch=arch, imports=calls[:i] + calls[i+1:]))
            for change in (dict(systems=""), dict(events=[]), dict(instance=0), dict(instance=8.5),
                           dict(trace_array=""), dict(instance=0x30002000), dict(unknown=True),
                           dict(events=[dict(first, enable=0)]), dict(events=[dict(first, errno=4096)]),
                           dict(events=[dict(first, event="")]), dict(events=[second] * 65)):
                with self.subTest(arch=arch, change=change), self.assertRaisesRegex(ValueError, "trace_array"):
                    prepare([dict(row, **change)])
            for other in (dict(row, trace_array="other"), dict(row, instance=0x4d002000),
                          dict(irq_fwnode="node", node=row["instance"])):
                with self.assertRaisesRegex(ValueError, "duplicate"):
                    prepare([row, other])

    def test_irq_actions_validate_both_request_abis_and_guest_widths(self):
        primary = dict(irq_action="sensor", irq=17, flags="0x2081", dev_id_symbol="cookie",
                       handler="status_irq", thread_fn="sample_irq", errno=0)
        managed = dict(irq_action="second", irq=17, flags=8321, dev_id="0x42000400",
                       device="0x41000400", thread_fn="sample_irq", errno=12)
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)

            def prepare(row):
                env = dict(driver_registrations=[primary, row])
                return module_options(kernel, module, {"environment": env})["environment"]

            env = prepare(managed)
            self.assertEqual(env["driver_registrations"], [primary, managed])
            prepare(dict(managed, irq=0, dev_id=0, flags=0x2000))
            imports = [dict(name=name, kind="function", branches=1)
                       for name in ("request_threaded_irq", "devm_request_threaded_irq")]

            def check(rows):
                return driver_types(env, arch, lambda: {"arch": arch, "imports": rows})

            self.assertEqual(check(imports), [])
            for missing in imports:
                with self.assertRaisesRegex(ValueError, missing["name"]):
                    check([i for i in imports if i != missing])
            limit = 1 << (32 if arch == "x86" else 64)
            for invalid in (dict(managed, flags=0x80080), dict(managed, flags=0x40000),
                            dict(managed, flags=0x44080), dict(managed, flags=0x10000),
                            dict(managed, irq=1 << 31), dict(managed, errno=4096),
                            dict(managed, device=0), dict(managed, dev_id=0),
                            dict(managed, dev_id=limit - 1), dict(managed, device=limit),
                            dict(managed, thread_fn=""), dict(managed, handler=False),
                            dict(managed, dev_id_symbol="cookie"), dict(managed, flags=True),
                            {k: v for k, v in managed.items() if k != "thread_fn"}):
                with self.subTest(arch=arch, row=invalid), self.assertRaisesRegex(ValueError, "irq_action"):
                    prepare(invalid)

    def test_irq_domain_uses_an_earlier_named_node_and_live_driver_data(self):
        node = dict(irq_fwnode="vector", node="0x4d001000")
        domain = dict(acpi_irq_domain="vector_ops", node=node["node"], domain="0x4d002000",
                      size=96, host_size=64, alloc="give_irq", free="drop_irq", activate="enable_irq_line")
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            records = [node, domain]
            env = dict(driver_registrations=records, heap=dict(size=4096, fill=165))

            def prepare(rows):
                return module_options(kernel, module, {"environment": dict(env, driver_registrations=rows)})
            prepare(records)
            prepare([dict(node, node=0)])
            prepare([node, dict(domain, domain=0)])
            imports = [dict(name=n, kind="function", branches=1)
                       for n in ("__irq_domain_alloc_fwnode", "acpi_irq_create_hierarchy")]

            def check(items):
                return driver_types(env, arch, lambda: {"arch": arch, "imports": items})
            self.assertEqual(check(imports), ["irq_domain_ops"])
            with self.assertRaisesRegex(ValueError, "acpi_irq_create_hierarchy"):
                check(imports[:1])
            for bad in ([domain, node], [dict(node, node=0), domain], [node, node],
                        [node, dict(domain, size=0)], [node, dict(domain, domain=node["node"])],
                        [node, dict(domain, host_size=-1)], [node, dict(domain, alloc="")],
                        [node, dict(domain, extra=0)], [dict(node, node=0x30002000)],
                        [node, domain, dict(workqueue="demo", queue=domain["domain"], flags=0, max_active=0)]):
                with self.subTest(arch=arch, rows=bad), self.assertRaisesRegex(ValueError, "IRQ|irq_"):
                    prepare(bad)

    def test_irq_domain_ops_supports_the_extra_fwspec_slot(self):
        fields = [("alloc", 40, 8, "int32_t (*)(struct irq_domain *, uint32_t, uint32_t, void *)"),
                  ("free", 48, 8, "void (*)(struct irq_domain *, uint32_t, uint32_t)"),
                  ("activate", 56, 8, "int32_t (*)(struct irq_domain *, struct irq_data *, bool)")]
        trailing = [("get_fwspec_info", 80, 8,
                     "int32_t (*)(struct irq_fwspec *, struct irq_fwspec_info *)")]
        for size, slots in ((80, fields), (88, fields + trailing)):
            ops = self.table("irq_domain_ops", size, slots)
            self.assertEqual(driver_layouts([ops], ["irq_domain_ops"]), {"irq_domain_ops": size})
            for member in ops["members"]:
                member["offset"] += 8
                with self.assertRaisesRegex(ValueError, "member"):
                    driver_layouts([ops], ["irq_domain_ops"])
                member["offset"] -= 8
        with self.assertRaisesRegex(ValueError, "get_fwspec_info"):
            driver_layouts([self.table("irq_domain_ops", 88, fields)], ["irq_domain_ops"])

    def test_module_timers_check_frozen_time_and_guest_word_size(self):
        item = dict(timer="watchdog", function="fire", initial="zero")
        peer = dict(timer="periodic", function="fire", initial="static")
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            width = 4 if arch == "x86" else 8
            valid = dict(items=[item, peer], poison_delta=0)
            env = dict(module_timers=valid, jiffies="0xfffffffffffffff8")

            def check(e, **kwargs):
                return module_options(kernel, module, {"environment": e}, **kwargs)["environment"]
            self.assertEqual(check(env)["module_timers"], valid)
            names = driver_types(env, arch, self.fail)
            self.assertEqual(names, ["timer_list", "hlist_node"])
            selected = check(env, driver_reader=lambda: {"timer_list": 5 * width},
                             driver_objects=lambda cfg: None)
            self.assertEqual(selected["module_timers"]["size"], 5 * width)
            self.assertNotIn("size", valid)
            if arch == "x86":
                with self.assertRaisesRegex(ValueError, "poison_delta"):
                    check(dict(env, module_timers=dict(valid, poison_delta="0xdead000000000000")))
            for bad in (None, {}, dict(valid, unknown=4), dict(valid, items=[]),
                        dict(valid, items=[item, item]), dict(valid, items=[item] * 65),
                        dict(valid, poison_delta=1), dict(valid, size=0), dict(valid, size=6*width),
                        dict(valid, items=[dict(item, timer="")]), dict(valid, items=[{}]),
                        dict(valid, items=[dict(item, function=None)]),
                        dict(valid, items=[dict(item, initial="pending")])):
                with self.subTest(arch=arch, timers=bad), self.assertRaisesRegex(ValueError, "module_timers"):
                    check(dict(env, module_timers=bad))
            for bad_env in ({"module_timers": valid}, dict(env, jiffies=-1), dict(env, delays=[]),
                            dict(env, driver_policy=dict(idle_timers=[
                                dict(symbol="watchdog", offset=0, size=5*width)]))):
                with self.assertRaisesRegex(ValueError, "module_timers|delays"):
                    check(bad_env)

    def test_delayed_timer_is_matched_to_one_work_item_and_guest_queue(self):
        record = dict(delayed_work="poll", initial="static")
        item = dict(work="poll", function="update", queue=8, cpu=32)
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            kernel["linux_config"]["features"].update(CONFIG_NR_CPUS="32", CONFIG_NO_HZ_COMMON="n")
            module = dict(self.module, arch=arch)

            def prepare(timer=record, work=item, **extra):
                env = dict(jiffies=0, deferred_work=[work],
                           module_timers=dict(poison_delta=0, items=[timer]), **extra)
                return module_options(kernel, module, {"environment": env})["environment"]

            with self.subTest(arch=arch):
                result = prepare()
                self.assertEqual(result["import_kinds"], {"delayed_work_timer_fn": "function"})
                for bad in (dict(record, delayed_work="other"), dict(record, deferrable=1),
                            dict(record, deferrable=True), dict(record, dependency_id="missing"),
                            dict(record, initial="initialized"), dict(record, timer="duplicate")):
                    with self.assertRaisesRegex(ValueError, "delayed_work|deferrable"):
                        prepare(bad)
                for bad in (dict(item, cpu=0), dict(item, cpu=4), dict(item, queue=7)):
                    with self.assertRaisesRegex(ValueError, "WORK_CPU_UNBOUND|i386 deferred work"):
                        prepare(work=bad)
                with self.assertRaisesRegex(ValueError, "delayed_work_timer_fn"):
                    prepare(import_kinds={"delayed_work_timer_fn": "opaque"})

    def test_i386_module_btf_checks_work_timers_and_four_byte_aligned_owners(self):
        item = dict(work="poll", function="read_status", container=dict(type="radio", pool_shift=5))
        env = dict(jiffies=100, deferred_work=[item],
                   module_timers=dict(poison_delta=0, items=[dict(delayed_work="poll", initial="initialized")]))
        expected = ["work_struct", "list_head", "timer_list", "hlist_node", "delayed_work", "radio"]
        names = driver_btf_types(driver_types(env, "x86", self.fail), "x86", module_btf=True, environment=env)
        self.assertEqual(names, expected)
        tables = [
            self.table("work_struct", 16, [("data", 0, 4, "atomic_long_t"), ("entry", 4, 8, "struct list_head"),
                                           ("func", 12, 4, "work_func_t")]),
            self.table("list_head", 8, [("next", 0, 4, "struct list_head *"), ("prev", 4, 4, "struct list_head *")]),
            self.table("timer_list", 20, [("entry", 0, 8, "struct hlist_node"), ("expires", 8, 4, "uint32_t"),
                                          ("function", 12, 4, "void (*)(struct timer_list *)"),
                                          ("flags", 16, 4, "u32")]),
            self.table("hlist_node", 8, [("next", 0, 4, "struct hlist_node *"),
                                         ("pprev", 4, 4, "struct hlist_node **")]),
            self.table("delayed_work", 44, [("work", 0, 16, "struct work_struct"),
                                            ("timer", 16, 20, "struct timer_list"),
                                            ("wq", 36, 4, "struct workqueue_struct *"), ("cpu", 40, 4, "int32_t")]),
            self.table("radio", 60, [("poll", 12, 44, "struct delayed_work")])]

        def layouts():
            return driver_layouts(tables, names, i386=True, work_members=[("radio", "poll")])

        kernel, _ = images("x86")
        result = module_options(kernel, dict(self.module, arch="x86"), {"environment": env},
                                driver_reader=layouts, driver_objects=lambda e: None)["environment"]
        self.assertEqual(result["module_timers"]["size"], 20)
        self.assertEqual(result["deferred_work"][0]["container"],
                         dict(size=60, offset=12, member_size=44, pool_shift=5))
        for table in tables:
            for field in table["members"]:
                with self.subTest(table=table["name"], field=field["name"]):
                    field["bitOffset"] += 8
                    with self.assertRaisesRegex(ValueError, "layout"):
                        layouts()
                    field["bitOffset"] -= 8
        tables[-1]["members"][0].update(offset=10, bitOffset=80)
        with self.assertRaisesRegex(ValueError, "offset"):
            layouts()

    def test_embedded_work_uses_the_exact_member_and_android_reserves(self):
        def reserved(start, prefix="android_kabi"):
            return [(f"{prefix}_reserved{i+1}", start + i*8, 8, "u64") for i in range(2)]

        container = dict(type="radio", pool_shift=21)
        item = dict(work="poll_work", function="poll", container=container)
        timer = dict(delayed_work="poll_work", initial="initialized")
        env = dict(jiffies=250, deferred_work=[item], module_timers=dict(poison_delta=0, items=[timer]))
        names = driver_types(env, "aarch64", self.fail)
        self.assertEqual(set(names), {"work_struct", "timer_list", "hlist_node", "delayed_work",
                                      "list_head", "radio"})
        for w, t, size in ((32, 40, 88), (32, 40, 104), (48, 56, 136)):
            with self.subTest(member_size=size):
                work = [("data", 0, 8, "atomic_long_t"), ("entry", 8, 16, "struct list_head"),
                        ("func", 24, 8, "work_func_t")]
                fields = [("entry", 0, 16, "struct hlist_node"), ("expires", 16, 8, "uint64_t"),
                          ("function", 24, 8, "void (*)(struct timer_list *)"), ("flags", 32, 4, "u32")]
                dw = [("work", 0, w, "struct work_struct"), ("timer", w, t, "struct timer_list"),
                      ("wq", w + t, 8, "struct workqueue_struct *"), ("cpu", w + t + 8, 4, "int32_t")]
                if size == 136:
                    work.extend(reserved(32))
                    fields.extend(reserved(40))
                    dw.extend(reserved(120))
                if size == 104:
                    dw.extend(reserved(88, "__kabi"))
                types = [
                    self.table("work_struct", w, work), self.table("timer_list", t, fields),
                    self.table("list_head", 16, [("next", 0, 8, "struct list_head *"),
                                                 ("prev", 8, 8, "struct list_head *")]),
                    self.table("hlist_node", 16, [("next", 0, 8, "struct hlist_node *"),
                                                  ("pprev", 8, 8, "struct hlist_node **")]),
                    self.table("delayed_work", size, dw),
                    self.table("radio", 256, [("poll_work", 64, size, "struct delayed_work")])]
                layouts = driver_layouts(types, names, work_members=[("radio", "poll_work")])

                def prepare(obj):
                    base = dict(env, deferred_work=[dict(item, container=obj)])
                    result = module_options(self.kernel, self.module, {"environment": base},
                                            driver_reader=lambda: layouts)
                    return result["environment"]["deferred_work"][0]["container"]

                self.assertEqual(prepare(container), dict(offset=64, size=256, member_size=size, pool_shift=21))
                for bad in (dict(container, type="other"), dict(container, offset=32),
                            dict(container, size=512), dict(container, member_size=80),
                            dict(container, pool_shift=15)):
                    with self.assertRaisesRegex(ValueError, "delayed_work"):
                        prepare(bad)
                self.assertNotIn("offset", container)
                for name in ("timer", "work", "cpu", "wq"):
                    field = next(m for m in types[-2]["members"] if m["name"] == name)
                    field["bitOffset"] += 8
                    with self.assertRaisesRegex(ValueError, "layout"):
                        driver_layouts(types, names, work_members=[("radio", "poll_work")])
                    field["bitOffset"] -= 8

    def test_module_timers_validate_android_reserves_and_hlist_layout(self):
        links = self.table("hlist_node", 16, [("next", 0, 8, "struct hlist_node *"),
                                              ("pprev", 8, 8, "struct hlist_node **")])
        fields = [("entry", 0, 16, "struct hlist_node"), ("expires", 16, 8, "uint64_t"),
                  ("function", 24, 8, "void (*)(struct timer_list *)"), ("flags", 32, 4, "u32")]
        tail = [("android_kabi_reserved1", 40, 8, "u64"), ("android_kabi_reserved2", 48, 8, "u64")]
        names = ["timer_list", "hlist_node"]
        for size in (40, 56):
            timer = self.table("timer_list", size, fields + (tail if size == 56 else []))
            result = driver_layouts([timer, links], names)
            self.assertEqual(result, {"timer_list": size})
            for member in timer["members"] + links["members"]:
                member["offset"] += 1
                with self.assertRaisesRegex(ValueError, "member"):
                    driver_layouts([timer, links], names)
                member["offset"] -= 1
        with self.assertRaisesRegex(ValueError, "reserved1"):
            driver_layouts([self.table("timer_list", 56, fields), links], names)
        kernel, _ = images("aarch64")
        item = dict(timer="timeout", function="fire", initial="static")
        env = dict(jiffies=0, module_timers=dict(items=[item], poison_delta="0xdead000000000000"))
        out = module_options(kernel, self.module, {"environment": env}, driver_reader=lambda: result)
        self.assertEqual(out["environment"]["module_timers"]["size"], 56)
        env["module_timers"]["size"] = 40
        with self.assertRaisesRegex(ValueError, "module_timers size"):
            module_options(kernel, self.module, {"environment": env}, driver_reader=lambda: result)

    def test_kernel_warnings_require_exact_sites_and_taint_policy(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)

            def prepare(data, policy=True):
                env = dict(kernel_warnings=data)
                if policy:
                    env["driver_policy"] = dict(taint=dict(initial=0, panic_on_taint=0))
                return module_options(kernel, module, {"environment": env})

            site = dict(offset="0x60", line=42, file="guest.c", message="No device\n")
            valid = dict(layout="absolute" if arch == "x86" else "relative",
                         panic_on_warn=False, sites=[site])
            self.assertEqual(prepare(valid)["environment"]["kernel_warnings"], valid)
            with self.assertRaisesRegex(ValueError, "driver_policy.taint"):
                prepare(valid, False)
            static = dict(valid, layout="relative-format", panic_on_warn=True)
            if arch == "x86_64":
                self.assertEqual(prepare(static)["environment"]["kernel_warnings"], static)
                with self.assertRaisesRegex(ValueError, "kernel_warnings"):
                    prepare(dict(static, sites=[dict(site, offset=12)]))
            else:
                with self.assertRaisesRegex(ValueError, "kernel_warnings layout"):
                    prepare(static)
            for bad in ([], [site, dict(site, offset=96)], [site] * 65, [dict(site, line=0)],
                        [dict(site, line=65536)], [dict(site, offset=2)], [dict(site, offset=-1)],
                        [dict(site, message="bad %s")], [dict(site, file="a\0b")],
                        [dict(site, message="例" * 171)], [dict(site, unknown=True)]):
                with self.subTest(arch=arch, sites=bad), self.assertRaisesRegex(ValueError, "kernel_warnings"):
                    prepare(dict(valid, sites=bad))
            for bad in (dict(valid, layout="auto"), dict(valid, panic_on_warn=0), None):
                with self.assertRaisesRegex(ValueError, "kernel_warnings"):
                    prepare(bad)

    def test_taint_masks_require_observed_guest_policy(self):
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)

            def prepare(value):
                return module_options(kernel, module,
                                      {"environment": {"driver_policy": {"taint": value}}})
            valid = dict(initial="0x1000", panic_on_taint=4)
            self.assertEqual(prepare(valid)["environment"]["driver_policy"]["taint"], valid)
            for bad in (None, {}, dict(initial=0), dict(valid, initial=True), dict(valid, flag=1),
                        dict(valid, panic_on_taint=1 << 19), dict(valid, initial=-1)):
                with self.subTest(arch=arch, value=bad), self.assertRaisesRegex(ValueError, "taint"):
                    prepare(bad)

    def test_idle_timers_require_complete_nonoverlapping_ranges(self):
        for arch, width, size in (("x86", 4, 20), ("x86_64", 8, 40),
                                  ("aarch64", 8, 40), ("aarch64", 8, 56)):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            item = dict(symbol="timeouts", offset=width, size=size)

            def options(entries):
                return {"environment": dict(driver_policy=dict(idle_timers=entries))}

            module_options(kernel, module, options([item, dict(item, offset=width+size)]))
            for bad in ([], [dict(item, offset=1)], [dict(item, size=size+width)],
                        [item, dict(item, offset=2*width)], [dict(item, symbol="")],
                        [dict(item, flags=0)], [dict(item, size=None)], [item] * 65):
                with self.subTest(arch=arch, bad=bad), self.assertRaisesRegex(ValueError, "idle_timers"):
                    module_options(kernel, module, options(bad))

    def test_automatic_platform_selection_requires_a_single_direct_registration(self):
        api = dict(name="__platform_driver_register", branches=1, kind="function")
        record = dict(bus="platform", errno=0)
        env = dict(driver_registrations=[record])

        def names(config=env, **options):
            return driver_types(config, "aarch64", lambda: dict(arch="aarch64", imports=[api]), **options)
        self.assertEqual(names(), ["platform_driver", "device_driver"])
        with self.assertRaisesRegex(ValueError, "specify driver explicitly"):
            names(linked=True)
        for other in (record, dict(record, driver="another"),
                      dict(platform_drivers=["other"], array="drivers", errno=0)):
            with self.assertRaisesRegex(ValueError, "specify driver explicitly"):
                names(dict(driver_registrations=[record, other]))
        api["branches"] = 2
        with self.assertRaisesRegex(ValueError, "one registration call"):
            names()
        with self.assertRaisesRegex(ValueError, "specify the platform driver"):
            module_options(self.kernel, self.module, {"environment": env})

    def test_platform_driver_size_excludes_a_shared_pointer_variable(self):
        def field(name, offset, size, spelling):
            return dict(name=name, offset=offset, bitOffset=offset * 8, size=size,
                        type=spelling, kind="field")

        def record(name, size, *members):
            return dict(name=name, size=size, members=list(members),
                        kind="struct", defined=True, origin="btf")

        item = dict(bus="platform", driver="controller", errno=0)
        group = dict(platform_drivers=["controller", "other"], array="fleet", errno=0)
        rows = [dict(name=s, branches=1, kind="function") for s in (
            "__platform_driver_register", "__platform_register_drivers")]
        sizes = {"controller": 208, "other": 208, "state": 8, "fleet": 16}
        symbols = [dict(name=k, size=v) for k, v in sizes.items()]
        for arch, start, width in (("aarch64", 48, 144), ("x86_64", 40, 152)):
            table = dict(arch=arch, imports=rows)
            env = dict(driver_registrations=[item, group])
            names = driver_types(env, arch, lambda: table)
            self.assertEqual(names, ["platform_driver", "device_driver"])
            driver = record("platform_driver", 208, field("driver", start, width, "struct device_driver"))
            device = record("device_driver", width, field("name", 0, 8, "const char *"),
                            field("owner", 16, 8, "struct module *"))
            types = {t["name"]: t for t in (driver, device)}
            self.assertEqual(driver_layouts([driver, device], names), {})
            with self.assertRaisesRegex(ValueError, "invalid driver offset"):
                driver_layouts([dict(driver, size=160), device], names)
            with self.assertRaisesRegex(ValueError, "direct platform"):
                driver_types(env, arch, lambda: dict(table, imports=rows[1:]))

            def check(registrations):
                prepare_driver_objects(dict(driver_registrations=registrations), arch, types,
                                       {"symbols": symbols}.__getitem__, import_addresses=False)
            check([item, group])
            for invalid in (dict(item, driver="state"), dict(group, array="state"),
                            dict(group, platform_drivers=["controller", "state"])):
                with self.assertRaisesRegex(ValueError, "state conflicts with platform_driver size|"
                                                       "state conflicts with platform_driver array size"):
                    check([invalid])
            with self.assertRaisesRegex(ValueError, "expected one"):
                check([dict(item, driver="missing")])

    def test_static_and_full_platform_calls_use_the_declared_registration_api(self):
        one = dict(platform_devices=["standalone"], errno=0)
        pair = dict(platform_devices=["left", "right"], array="panels", errno=0)
        drivers = dict(platform_drivers=["hub", "sensor"], array="drivers", errno=0)
        full = dict(platform_device_full="lcd", device="0x4B000000", id=-1, errno=0)
        names = ("platform_device_register", "platform_add_devices",
                 "__platform_register_drivers", "platform_device_register_full")
        rows = [dict(name=n, kind="function", branches=1) for n in names]
        env = dict(driver_registrations=[one, pair, drivers, full])
        for arch in ("x86", "aarch64", "x86_64"):
            expected = [] if arch == "x86" else ["platform_driver", "device_driver"]
            self.assertEqual(driver_types(env, arch, lambda: dict(arch=arch, imports=rows)), expected)
            for i, name in enumerate(names):
                partial = rows[:i] + rows[i+1:]
                with self.assertRaisesRegex(ValueError, name):
                    driver_types(env, arch, lambda: dict(arch=arch, imports=partial))
        kernel, _ = images("x86")
        module = dict(self.module, arch="x86")
        for bad in (dict(one, platform_devices=[]), dict(pair, array=0),
                    dict(pair, platform_devices=["left", "left"]),
                    dict(platform_drivers=["sensor"], errno=0), dict(drivers, errno=4096),
                    dict(full, errno=12), dict(full, device=0), dict(full, add_errno=1),
                    dict(full, resources="mem", resource_count=2, resource_errno=0)):
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "i386 driver"):
                module_options(kernel, module, {"environment": dict(driver_registrations=[bad])})

    def test_i386_queues_and_block_devices_require_matching_calls_and_live_handles(self):
        kernel, _ = images("x86")
        module = dict(self.module, arch="x86")
        queue = dict(workqueue="guest-storage-7", flags=4, max_active=1, queue="0x4b000000")
        block = dict(block="guestblk", major=0, assigned_major=252, errno=0)
        env = dict(driver_registrations=[queue, block])
        for name in ("alloc_workqueue", "alloc_workqueue_noprof"):
            rows = [dict(name=n, branches=1, kind="function") for n in (name, "__register_blkdev")]
            table = dict(arch="x86", imports=rows)
            self.assertEqual(driver_types(env, "x86", lambda: table), [])
            for row in rows:
                with self.assertRaisesRegex(ValueError, "direct"):
                    driver_types(env, "x86", lambda: dict(table, imports=[row]))
        for q, b in ((queue, block), (dict(queue, queue=0), dict(block="d", major=511, errno=16))):
            options = dict(driver_registrations=[q, b])
            result = module_options(kernel, module, {"environment": options})
            self.assertEqual(result["environment"]["driver_registrations"], [q, b])
        for bad in (dict(queue, queue=0xfffffff8), dict(queue, queue=2**32),
                    dict(queue, flags=-1), dict(queue, max_active=2**31),
                    dict(block, major=1), dict(block, assigned_major=255), dict(block, errno=2)):
            with self.assertRaisesRegex(ValueError, "unsupported i386"):
                module_options(kernel, module, {"environment": dict(driver_registrations=[bad])})
        with self.assertRaisesRegex(ValueError, "idle_workqueues"):
            module_options(kernel, module, {"environment": dict(
                env, driver_policy=dict(idle_workqueues=[0x4b000000]))})
        with self.assertRaisesRegex(ValueError, "duplicate i386"):
            module_options(kernel, module, {"environment": dict(
                driver_registrations=[queue, dict(queue, queue=0x4b000000)])})

    def test_i386_work_can_use_driver_layouts_without_bus_records(self):
        kernel, _ = images("x86")
        module = dict(self.module, arch="x86")
        env = dict(deferred_work=[dict(work="ready", queue="0x4b000000", cpu=32)])
        self.assertEqual(driver_types(env, "x86", self.fail), ["work_struct", "list_head"])

        def resolve(options):
            options["deferred_work"][0]["function"] = "worker"
        result = module_options(kernel, module, {"environment": env},
                                driver_reader=lambda: {}, driver_objects=resolve)
        self.assertEqual(result["environment"]["deferred_work"][0]["function"], "worker")
        for queue in (None, 0, 3, "0xfffffff8", 1 << 32):
            with self.assertRaisesRegex(ValueError, "deferred work"):
                module_options(kernel, module, {"environment": dict(
                    deferred_work=[dict(work="ready", queue=queue, cpu=32)])})
        for item in ({}, dict(work="ready", cpu=1), dict(work="ready", queue=8),
                     dict(work="ready", queue=8, cpu=-1), dict(work="ready", queue=8, cpu=2**31)):
            with self.assertRaisesRegex(ValueError, "deferred work"):
                module_options(kernel, module, {"environment": dict(deferred_work=[item])})

    def test_i386_bus_drivers_use_register_or_embedded_owners(self):
        kernel, _ = images("x86")
        module = dict(self.module, arch="x86")
        pci = dict(bus="pci", driver="driver", module_name="pci_example", errno=0)
        spi = dict(bus="spi", driver="spi", driver_offset=16, errno=0)
        sdio = dict(bus="sdio", driver="card", owner_offset=12, errno=19)
        records = [pci, spi, sdio]
        symbols = ["__pci_register_driver", "__spi_register_driver", "sdio_register_driver"]

        def plan(items, imports=symbols):
            env = {"driver_registrations": items}
            rows = [dict(name=name, branches=1, kind="unspecified") for name in imports]
            return driver_types(env, "x86", lambda: dict(arch="x86", imports=rows))

        self.assertEqual(plan(records), [])
        opts = {"environment": {"driver_registrations": records}}
        prepared = module_options(kernel, module, opts, driver_reader=lambda: plan(records),
                                  driver_objects=lambda env: None)
        self.assertEqual(prepared["environment"]["driver_registrations"], records)
        with self.assertRaisesRegex(ValueError, "direct pci"):
            plan(records, symbols[1:])
        with self.assertRaisesRegex(ValueError, "owner_offset"):
            plan(records, [*symbols[:2], "__sdio_register_driver"])
        modern = dict(bus="sdio", driver="card", errno=19)
        self.assertEqual(plan([modern], ["__sdio_register_driver"]), [])
        with self.assertRaisesRegex(ValueError, "owner_offset"):
            plan([modern])
        for bad in (dict(spi, driver_offset=6), dict(spi, driver_offset=0),
                    dict(spi, driver_offset=True), dict(pci, bus="unknown"),
                    dict(pci, driver_offset=4), dict(sdio, owner_offset="0x100000000"),
                    dict(sdio, textsearch="bad"), dict(pci, owner_is_null=True)):
            with self.subTest(bad=bad), self.assertRaisesRegex(ValueError, "i386"):
                module_options(kernel, module, {"environment": {"driver_registrations": [bad]}})

    def test_module_configuration_rejects_conflicting_evidence(self):
        for fields in ({"kernel_id": "linux.core"}, {"kind": "android"}, {"tick_hz": 100},
                       {"gki": "android12-5.10"}, {"kstrtobool": "basic"},
                       {"sk_buff_layout": dict(self.fields, size=248)}):
            with self.subTest(fields=fields), self.assertRaises(ValueError):
                module_options(self.kernel, self.module, {"environment": fields},
                               gki_from_image=True,
                               layout_reader=lambda: dict(self.fields, size=240))
        with self.assertRaisesRegex(ValueError, "vermagic"):
            module_options(self.kernel, dict(self.module, linux_module={"vermagic": "6.6.42"}), {})
        with self.assertRaisesRegex(ValueError, "matching"):
            module_options(self.kernel, dict(self.module, arch="x86_64"), {},
                           layout_reader=lambda: self.fail("BTF read before checking architecture"))
        self.kernel["linux_arm64_image"] = {"page_size": 16384}
        self.kernel["linux_config"]["features"]["CONFIG_ARM64_4K_PAGES"] = "y"
        with self.assertRaisesRegex(ValueError, "conflicting kernel page"):
            module_options(self.kernel, self.module, {})

    def test_kernel_clock_uses_shift_hz_bounds(self):
        for value in (11, 12, 12287, 12288):
            with self.subTest(hz=value):
                self.kernel["linux_config"]["features"]["CONFIG_HZ"] = str(value)
                if value in (11, 12288):
                    with self.assertRaisesRegex(ValueError, "CONFIG_HZ"):
                        module_options(self.kernel, self.module, {})
                else:
                    result = module_options(self.kernel, self.module, {})
                    self.assertEqual(result["environment"]["tick_hz"], value)

    def test_rcu_reader_binds_two_distinct_fields_to_one_task(self):
        def field(name, spelling, offset):
            return dict(name=name, type=spelling, offset=offset, bitOffset=offset * 8, size=4, kind="field")

        depth = field("rcu_read_lock_nesting", "int32_t", 16)
        special = field("rcu_read_unlock_special", "union rcu_special", 20)
        state = field("__state", "uint32_t", 24)
        record = dict(name="task_struct", origin="btf", size=4096, kind="struct", defined=True,
                      members=[depth, special, state])
        for arch in ("x86", "x86_64", "aarch64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            current = {"current_task": {"size": 4096}} if arch == "aarch64" else {}
            task = dict(task="current_task" if current else "0x60000000")
            layout = dict(task, nesting_offset=16, special_offset=20)

            def options(binding, member=record, **extra):
                env = dict(current, rcu_read=binding)
                env.update(extra)
                return module_options(kernel, module, dict(environment=env),
                                      wait_reader=(lambda: [member]) if member else None)

            with self.subTest(arch=arch):
                self.assertEqual(options(task)["environment"]["rcu_read"], layout)
                self.assertEqual(options(layout, None)["environment"]["rcu_read"], layout)
                self.assertNotIn("nesting_offset", task)
                for fields in ([depth], [special], [depth, depth, special],
                               [depth, dict(special, type="int32_t")],
                               [depth, dict(special, bitOffset=161)]):
                    with self.assertRaises(ValueError):
                        options(task, dict(record, members=fields))
                with self.assertRaisesRegex(ValueError, "disagrees"):
                    options(dict(layout, nesting_offset=12))
                for bad in (task, dict(layout, task=3), dict(layout, extra=0),
                            dict(layout, nesting_offset=20), dict(layout, nesting_offset=18),
                            dict(layout, special_offset=65536)):
                    with self.assertRaises(ValueError):
                        options(bad, None)
                for extra in (dict(mutex_owner=256), dict(kernel_thread={})):
                    with self.assertRaisesRegex(ValueError, "rcu_read"):
                        options(task, **extra)
                row = dict(op="schedule_timeout", timeout=4, state=1, elapsed_ns=24, ticks=2)
                cfg = dict(jiffies=3, delays=[row], schedule_task=task)
                shared = options(task, **cfg)["environment"]
                self.assertEqual(shared["schedule_task"]["state_offset"], 24)
                self.assertEqual(shared["rcu_read"], layout)
                cfg["schedule_task"] = dict(task, state_offset=20)
                with self.assertRaisesRegex(ValueError, "conflicts"):
                    options(layout, None, **cfg)

    def test_schedule_timeout_uses_the_callers_btf_state(self):
        for arch, offset in (("x86", 16), ("x86_64", 24), ("aarch64", 24)):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            current = {"current_task": {"size": 4096}} if arch == "aarch64" else {}
            task = dict(task="current_task" if current else "0x60000000")
            row = dict(op="schedule_timeout", timeout=4, state=1, elapsed_ns=24, ticks=2)
            field = dict(name="__state", type="uint32_t", offset=offset, bitOffset=8 * offset,
                         size=4, kind="field")
            record = dict(name="task_struct", origin="btf", size=4096, kind="struct", defined=True,
                          members=[field])

            def options(binding, member=record, **extra):
                env = dict(current, jiffies=3, delays=[row])
                if binding is not None:
                    env["schedule_task"] = binding
                env.update(extra)
                return module_options(kernel, module, dict(environment=env),
                                      wait_reader=(lambda: [member]) if member else None)

            with self.subTest(arch=arch):
                result = options(task)["environment"]["schedule_task"]
                self.assertEqual(result, dict(task, state_offset=offset, state_size=4))
                self.assertNotIn("state_offset", task)
                self.assertEqual(options(result, None)["environment"]["schedule_task"], result)
                width = 4 if arch == "x86" else 8
                old = dict(field, name="state", size=width, type=f"int{width * 8}_t")
                legacy = options(task, dict(record, members=[old]))
                self.assertEqual(legacy["environment"]["schedule_task"]["state_size"], width)
                for invalid in (None, 0, {}, dict(task, state_offset=offset + 4),
                                dict(task, state_size=8), dict(task, prepare=[]), dict(task, task=1)):
                    with self.assertRaises(ValueError):
                        options(invalid)
                for fields in ([], [field, old], [dict(field, type="void *")]):
                    with self.assertRaises(ValueError):
                        options(task, dict(record, members=fields))
                for extra in (dict(delays=[]), dict(wait_event={}), dict(mutex_owner=256),
                              dict(delays=[dict(row, state=4)]), dict(delays=[dict(row, state=None)])):
                    with self.assertRaises(ValueError):
                        options(task, **extra)

    def test_wait_event_validates_guest_identity_and_btf_task_state(self):
        for arch, offset in (("x86", 16), ("x86_64", 24), ("aarch64", 24)):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)
            current = {"current_task": {"size": 4096}} if arch == "aarch64" else {}
            event = dict(task="current_task" if current else "0x60000000",
                         wake_function="0x51000200",
                         prepare=[dict(state=1), dict(state=2), dict(state=258, interrupted=True)])
            field = dict(name="__state", type="uint32_t", offset=offset, bitOffset=8 * offset,
                         size=4, kind="field")
            record = dict(name="task_struct", origin="btf", size=4096, kind="struct", defined=True,
                          members=[field])

            def options(item, task=record, **extra):
                env = dict(current, wait_event=item, **extra)
                return module_options(kernel, module, dict(environment=env),
                                      wait_reader=lambda: [task], queue_reader=lambda: "qspinlock")

            with self.subTest(arch=arch):
                result = options(event)["environment"]["wait_event"]
                self.assertEqual(result, dict(event, state_offset=offset, state_size=4))
                self.assertNotIn("state_offset", event)
                wake = [dict(state=2, resume="event"), dict(state=0x2102, resume="signal"),
                        dict(state=0x2102, interrupted=True)]
                self.assertEqual(options(dict(event, prepare=wake))["environment"]["wait_event"]["prepare"], wake)
                timed = dict(event, prepare=[dict(state=2, resume="timeout"), dict(state=2)])
                delay = dict(op="schedule_timeout", timeout=7, state=2, elapsed_ns=35, ticks=7)
                ready = options(timed, jiffies=0, delays=[delay])["environment"]
                self.assertEqual(ready["wait_event"]["prepare"], timed["prepare"])
                self.assertEqual(ready["delays"], [delay])
                for delays in ([], [dict(delay, op="schedule_timeout_idle")], [dict(delay, state=0)]):
                    with self.assertRaisesRegex(ValueError, "wait_event"):
                        options(timed, jiffies=0, delays=delays)
                with self.assertRaisesRegex(ValueError, "wait_event"):
                    options(dict(event, prepare=[dict(state=1, interrupted=True, resume="timeout")]),
                            jiffies=0, delays=[delay])
                for bad in ([dict(state=1, resume=None)], [dict(state=1, resume="missing")],
                            [dict(state=1, resume="event", interrupted=True)],
                            [dict(state=2, resume="signal")], wake[:-1],
                            [wake[1], dict(state=1, interrupted=True)], [wake[1], dict(state=0x2102)]):
                    with self.assertRaisesRegex(ValueError, "wait_event"):
                        options(dict(event, prepare=bad))
                for patch in (dict(state_offset=8), dict(state_size=8), dict(task=1),
                              dict(wake_function=0), dict(prepare=[]), dict(extra=1),
                              dict(prepare=[dict(state=1)] * 257),
                              dict(prepare=[dict(state=2, interrupted=True)]),
                              dict(prepare=[dict(state=1, interrupted=1)]),
                              dict(prepare=[dict(state=0x4000)])):
                    with self.assertRaisesRegex(ValueError, "wait_event"):
                        options(dict(event, **patch))
                for members in ([], [field, field], [dict(field, size=8)],
                                [dict(field, bitOffset=0)], [dict(field, type="void *")]):
                    with self.assertRaises(ValueError):
                        options(event, dict(record, members=members))
                if arch == "x86":
                    with self.assertRaisesRegex(ValueError, "wait_event"):
                        options(dict(event, task=1 << 32))
                if arch == "aarch64":
                    with self.assertRaisesRegex(ValueError, "wait_event"):
                        options(dict(event, wake_function=7))
                if arch == "x86_64":
                    old = dict(field, size=8, name="state", type="int64_t")
                    legacy = options(event, dict(record, members=[old]))
                    self.assertEqual(legacy["environment"]["wait_event"]["state_size"], 8)

    def test_queue_requires_links_and_a_complete_qspinlock_chain(self):
        def field(name, spelling, offset, width):
            return dict(kind="field", name=name, type=spelling, size=width, offset=offset,
                        bitOffset=offset * 8)

        def record(name, size, *members):
            return dict(name=name, size=size, kind="struct", defined=True, origin="btf",
                        members=list(members))

        def alias(name, target):
            return dict(name=name, kind="typedef", origin="btf", target="struct " + target, size=4)

        links = [field("next", "struct sk_buff *", 0, 8), field("prev", "struct sk_buff *", 8, 8)]
        packet = record("sk_buff", 232, *links)
        head = record("sk_buff_head", 24, *links, field("qlen", "uint32_t", 16, 4),
                      field("lock", "spinlock_t", 20, 4))
        lock = record("qspinlock", 4, field("locked", "u8", 0, 1), field("pending", "u8", 1, 1),
                      field("tail", "u16", 2, 2))
        types = [head, packet, alias("spinlock_t", "spinlock"),
                 record("spinlock", 4, field("rlock", "struct raw_spinlock", 0, 4)),
                 record("raw_spinlock", 4, field("raw_lock", "arch_spinlock_t", 0, 4)),
                 alias("arch_spinlock_t", "qspinlock"), lock]

        array = record("xarray", 16, field("xa_lock", "spinlock_t", 0, 4),
                       field("xa_flags", "gfp_t", 4, 4), field("xa_head", "void *", 8, 8))
        ida = record("ida", 16, field("xa", "struct xarray", 0, 16))
        env = {"xarray_mark_shift": 27}
        names = driver_types(env, "aarch64", self.fail)
        driver = driver_layouts(types[2:] + [array, ida], names)
        self.assertEqual(driver, {"spinlock_layout": "qspinlock"})
        base = {"environment": env}
        prepared = module_options(self.kernel, self.module, base, driver_reader=lambda: driver)
        self.assertEqual(prepared["environment"]["xarray_mark_shift"], 27)
        self.assertEqual(prepared["environment"]["spinlock_layout"], "qspinlock")
        with self.assertRaisesRegex(ValueError, "spinlock_layout"):
            module_options(self.kernel, self.module, base)
        with self.assertRaisesRegex(ValueError, "standalone"):
            module_options(self.kernel, None, base)
        for shift in (True, 4, 30, "27"):
            with self.assertRaisesRegex(ValueError, "xarray_mark_shift"):
                module_options(self.kernel, self.module, {"environment": {"xarray_mark_shift": shift}},
                               driver_reader=self.fail)
        for bad in (dict(ida, size=24), dict(array, size=24),
                    dict(array, members=array["members"][:-1]), dict(lock, size=8)):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                driver_layouts([bad if r["name"] == bad["name"] else r
                                for r in types[2:] + [array, ida]], names)

        def read():
            return queue_layout(types, skb=True)

        options = module_options(self.kernel, self.module, {}, queue_reader=read)
        self.assertEqual(options["environment"]["spinlock_layout"], "qspinlock")
        self.assertNotIn("sk_buff_layout", options["environment"])
        with self.assertRaisesRegex(ValueError, "spinlock_layout"):
            module_options(self.kernel, self.module,
                           {"environment": {"spinlock_layout": "custom"}}, queue_reader=read)
        for bad in (types[1:], types + [head],
                    [dict(head, size=88)] + types[1:],
                    [dict(head, members=head["members"][:-1] +
                          [field("lock", "spinlock_t", 16, 4)])] + types[1:],
                    [head, dict(packet, origin="dwarf")] + types[2:],
                    [head, dict(packet, members=links[:1])] + types[2:],
                    types[:-2] + [alias("arch_spinlock_t", "other"), lock],
                    types[:-1] + [dict(lock, members=lock["members"][:-1])]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                queue_layout(bad, skb=True)

        wait = [
            record("wait_queue_head", 24, field("lock", "spinlock_t", 0, 4),
                   field("head", "struct list_head", 8, 16)),
            record("swait_queue_head", 24, field("lock", "raw_spinlock_t", 0, 4),
                   field("task_list", "struct list_head", 8, 16)),
            record("wait_queue_entry", 40, field("flags", "uint32_t", 0, 4),
                   field("private", "void *", 8, 8), field("func", "wait_queue_func_t", 16, 8),
                   field("entry", "struct list_head", 24, 16)),
            record("list_head", 16, field("next", "struct list_head *", 0, 8),
                   field("prev", "struct list_head *", 8, 8)),
            alias("raw_spinlock_t", "raw_spinlock")]
        self.assertEqual(queue_layout(types + wait, skb=True, wait=True), "qspinlock")
        self.assertEqual(queue_layout(types[2:] + wait, wait=True), "qspinlock")
        completion = record("completion", 32, field("done", "uint32_t", 0, 4),
                            field("wait", "struct swait_queue_head", 8, 24))
        swait = types[2:] + [wait[1], wait[3], wait[4]]
        self.assertEqual(queue_layout(swait + [completion], completion=True), "qspinlock")
        with self.assertRaisesRegex(ValueError, "completion"):
            queue_layout(swait + [dict(completion, size=88)], completion=True)
        with self.assertRaisesRegex(ValueError, "wait"):
            queue_layout(swait + [dict(completion, members=completion["members"][:-1])],
                         completion=True)
        for index, invalid in ((0, dict(wait[0], size=80)), (1, dict(wait[1], size=80)),
                               (2, dict(wait[2], members=wait[2]["members"][:-1] +
                                        [field("entry", "struct list_head", 16, 16)])),
                               (3, dict(wait[3], size=8)),
                               (4, alias("raw_spinlock_t", "spinlock"))):
            bad = wait.copy()
            bad[index] = invalid
            with self.subTest(index=index), self.assertRaises(ValueError):
                queue_layout(types[2:] + bad, wait=True)

        abi = {"priority_flag": 32, "wake_returns_count": False, "separate_exclusive": False}
        options = {"environment": {"waitqueue_abi": abi}}
        with self.assertRaisesRegex(ValueError, "spinlock_layout"):
            module_options(self.kernel, self.module, options)
        with self.assertRaisesRegex(ValueError, "choose gki or waitqueue_abi"):
            module_options(self.kernel, self.module, options, gki_from_image=True)
        prepared = module_options(self.kernel, self.module, options,
                                  queue_reader=lambda: queue_layout(types[2:] + wait, wait=True))
        self.assertEqual(prepared["environment"]["waitqueue_abi"], abi)
        self.assertEqual(prepared["environment"]["spinlock_layout"], "qspinlock")

        small = types[2:] + [alias("raw_spinlock_t", "raw_spinlock"),
                             record("list_head", 8, field("next", "struct list_head *", 0, 4),
                                    field("prev", "struct list_head *", 4, 4)),
                             record("wait_queue_head", 12, field("lock", "spinlock_t", 0, 4),
                                    field("head", "struct list_head", 4, 8)),
                             record("wait_queue_entry", 20, field("flags", "uint32_t", 0, 4),
                                    field("private", "void *", 4, 4), field("func", "wait_queue_func_t", 8, 4),
                                    field("entry", "struct list_head", 12, 8)),
                             record("swait_queue_head", 12, field("lock", "raw_spinlock_t", 0, 4),
                                    field("task_list", "struct list_head", 4, 8)),
                             record("completion", 16, field("done", "uint32_t", 0, 4),
                                    field("wait", "struct swait_queue_head", 4, 12))]

        def read_small():
            return queue_layout(small, wait=True, completion=True, arch="x86")

        kernel, _ = images("x86")
        module = dict(self.module, arch="x86")
        env = dict(waitqueue_abi=abi, driver_policy=dict(completion_timeouts="expire"),
                   kernel_thread=dict(function="threadfn", data=0, node=-1, errno=0,
                                      name="worker", wake_queue="ready", stop_check=2))
        out = module_options(kernel, module, {"environment": env}, queue_reader=read_small)
        self.assertEqual(out["environment"]["spinlock_layout"], "qspinlock")
        for key, value in env.items():
            self.assertEqual(out["environment"][key], value)
        with self.assertRaisesRegex(ValueError, "wait_queue_head"):
            queue_layout(small, wait=True)
        with self.assertRaisesRegex(ValueError, "completion"):
            queue_layout(swait + [completion], completion=True, arch="x86")
        small_links = [field("next", "struct sk_buff *", 0, 4), field("prev", "struct sk_buff *", 4, 4)]
        small_packet = record("sk_buff", 192, *small_links)
        small_head = record("sk_buff_head", 16, *small_links, field("qlen", "uint32_t", 8, 4),
                            field("lock", "spinlock_t", 12, 4))
        packet_types = [small_head, small_packet] + types[2:]
        self.assertEqual(queue_layout(packet_types, skb=True, arch="x86"), "qspinlock")
        with self.assertRaises(ValueError):
            queue_layout(types, skb=True, arch="x86")
        with self.assertRaises(ValueError):
            queue_layout(packet_types, skb=True, arch="aarch64")
        with self.assertRaises(ValueError):
            queue_layout([head, small_packet] + types[2:], skb=True, arch="x86")
        for bad in (None, {}, dict(abi, wake_returns_count=0), dict(abi, priority_flag=17),
                    dict(abi, more=True), dict(abi, separate_exclusive=True),
                    dict(abi, priority_flag=16, separate_exclusive=True)):
            with self.subTest(abi=bad), self.assertRaisesRegex(ValueError, "waitqueue_abi"):
                module_options(kernel, module, {"environment": dict(env, waitqueue_abi=bad)},
                               queue_reader=read_small)

    def test_bottom_half_locks_require_a_supported_step_and_distinct_per_cpu_storage(self):
        for arch in ("x86", "x86_64"):
            kernel, _ = images(arch)
            module = dict(self.module, arch=arch)

            def prepare(irq, **data):
                env = dict(driver_policy=dict(need_resched=False, softirqs=dict(pending=0, **irq)),
                           per_cpu=dict(size=4096), spinlock_layout="qspinlock", import_data=data)
                return module_options(kernel, module, {"environment": env})["environment"]

            other = dict(size=8, per_cpu_offset=8)
            for step in (512, "0x201"):
                irq = dict(per_cpu_offset=16, lock_offset=step)
                result = prepare(irq, other=other)
                self.assertEqual(result["driver_policy"]["softirqs"], dict(irq, pending=0))
                prepare(dict(lock_offset=step), __preempt_count=dict(size=4, per_cpu_offset=0))
            for offset in (7, 8, 12, 4096, False, "not a counter"):
                with self.assertRaisesRegex(ValueError, "softirq"):
                    prepare(dict(per_cpu_offset=offset), other=other)
            with self.assertRaisesRegex(ValueError, "softirq"):
                prepare(dict(per_cpu_offset=0), __preempt_count=dict(size=4, per_cpu_offset=0))
            for step in (0, 1, 511, 514, True, "none"):
                with self.assertRaisesRegex(ValueError, "lock_offset"):
                    prepare(dict(per_cpu_offset=0, lock_offset=step), other=other)
        with self.assertRaisesRegex(ValueError, "per_cpu_offset"):
            kernel_cli.prepare_softirqs("aarch64", dict(driver_policy=dict(
                need_resched=False, softirqs=dict(pending=0, per_cpu_offset=0))), None)

    def test_i386_bottom_halves_share_the_fs_preemption_slot(self):
        kernel, _ = images("x86")
        module = dict(self.module, arch="x86")
        policy = dict(need_resched=False, softirqs=dict(pending=0))
        for offset in (0, 8, 4092):
            env = dict(driver_policy=policy, per_cpu=dict(size=4096),
                       import_data=dict(__preempt_count=dict(per_cpu_offset=offset, size=4)))
            ready = module_options(kernel, module, {"environment": env})["environment"]
            self.assertEqual(ready["driver_policy"], policy)
            self.assertEqual(ready["import_data"], env["import_data"])
        for slot in (dict(per_cpu_offset=1, size=4), dict(per_cpu_offset=4096, size=4),
                     dict(per_cpu_offset=0, size=8), dict(size=4)):
            with self.assertRaisesRegex(ValueError, "__preempt_count"):
                module_options(kernel, module, {"environment": dict(env, import_data=dict(__preempt_count=slot))})
        with self.assertRaisesRegex(ValueError, "softirqs"):
            module_options(kernel, module, {"environment": dict(env, driver_policy=dict(softirqs=dict(pending=0)))})

    def test_softirqs_require_an_aligned_x64_preemption_counter(self):
        kernel, _ = images("x86_64")
        module = dict(self.module, arch="x86_64")
        slot = dict(per_cpu_offset=8, size=4)
        policy = dict(need_resched=False, softirqs=dict(pending=0))
        env = dict(driver_policy=policy, per_cpu=dict(size=4096),
                   import_data=dict(__preempt_count=slot))
        result = module_options(kernel, module, {"environment": env})
        self.assertEqual(result["environment"]["driver_policy"], policy)
        for bad in (dict(softirqs={}), dict(softirqs=dict(pending=True)),
                    dict(softirqs=dict(pending=1)), dict(need_resched=True),
                    dict(softirqs=dict(pending=0, preempt_count_offset=8))):
            with self.assertRaisesRegex(ValueError, "softirqs"):
                module_options(kernel, module, {"environment": dict(env, driver_policy=dict(policy, **bad))})
        for obj in (dict(slot, per_cpu_offset=1), dict(slot, per_cpu_offset=4096),
                    dict(slot, size=8), dict(size=4)):
            with self.assertRaisesRegex(ValueError, "__preempt_count"):
                module_options(kernel, module, {"environment": dict(env, import_data=dict(__preempt_count=obj))})

    def test_current_task_follows_arm64_preemption_layout(self):
        def layout(offset):
            def item(name, spelling, pos, width, *, kind="field", members=()):
                return dict(name=name, type=spelling, kind=kind, offset=pos,
                            bitOffset=pos * 8, size=width, members=list(members))

            parts = item("preempt", "struct", offset, 8, kind="struct", members=[
                item("count", "u32", offset, 4), item("need_resched", "u32", offset + 4, 4)])
            union = item("", "union", offset, 8, kind="union", members=[
                item("preempt_count", "u64", offset, 8), parts])
            return [dict(name="thread_info", size=48, kind="struct", origin="btf",
                         defined=True, members=[union]),
                    dict(name="task_struct", size=4768, kind="struct", origin="btf",
                         defined=True, members=[item("thread_info", "struct thread_info", 0, 48)])]

        for offset in (8, 16, 24):
            with self.subTest(offset=offset):
                types = layout(offset)
                task = arm64_task(types, {})
                self.assertEqual(task, {"size": 8192, "bytes_hex": "00" * (offset + 4) + "01000000"})
                self.assertEqual(arm64_task(types, task), task)
                if offset in (8, 16):
                    policy = dict(need_resched=False, softirqs=dict(pending=0))
                    scene = dict(environment=dict(driver_policy=policy))
                    config = module_options(self.kernel, self.module, scene, task_reader=lambda: types)
                    self.assertEqual(config["environment"]["driver_policy"]["softirqs"],
                                     dict(pending=0, preempt_count_offset=offset))
                    self.assertNotIn("preempt_count_offset", policy["softirqs"])
                    policy["softirqs"]["preempt_count_offset"] = 24 - offset
                    with self.assertRaisesRegex(ValueError, "kernel BTF conflicts"):
                        module_options(self.kernel, self.module, scene, task_reader=lambda: types)

                base = {"environment": {"current_task": {"size": 16384, "bytes_hex": "ABCD"}}}
                expected = {"size": 16384, "bytes_hex": "ABCD" + task["bytes_hex"][4:]}
                for module in (None, self.module):
                    result = module_options(self.kernel, module, base, task_reader=lambda: types)
                    self.assertEqual(result["environment"]["current_task"], expected)
                worker = dict(function="start", name="guest", data=0, node=-1, errno=0)
                both = {"environment": dict(base["environment"], kernel_thread=worker)}
                scene = module_options(self.kernel, self.module, both, task_reader=lambda: types)
                self.assertEqual(scene["environment"]["kernel_thread"]["task"],
                                 dict(task, size=16384))
                self.assertEqual(scene["environment"]["current_task"], expected)
                self.assertNotIn("task", worker)
                self.assertEqual(base["environment"]["current_task"]["bytes_hex"], "ABCD")
                extended = dict(task, bytes_hex=task["bytes_hex"] + "2aff")
                self.assertEqual(arm64_task(types, extended), extended)

        for current in (None, {"size": 4096}, {"size": 65537}, {"bytes_hex": "aa "},
                        {"bytes_hex": "00" * 32}, {"bytes_hex": "00" * 8 + "01"}):
            with self.subTest(current=current), self.assertRaises(ValueError):
                arm64_task(layout(8), current)
        for offset in (-8, 4, 48):
            with self.assertRaises(ValueError):
                arm64_task(layout(offset), {})
        invalid = layout(8)
        parts = invalid[0]["members"][0]["members"][1]["members"]
        parts[1]["offset"] = 8
        with self.assertRaisesRegex(ValueError, "need_resched"):
            arm64_task(invalid, {})
        with self.assertRaisesRegex(ValueError, "arm64"):
            module_options(images("x86_64")[0], None, {}, task_reader=lambda: self.fail())
        with self.assertRaisesRegex(ValueError, "module"):
            module_options(self.kernel, None, {}, gki_from_image=True)

    def test_i386_packet_cursors_are_four_byte_pointers(self):
        offsets = dict(len=84, data_len=88, tail=160, end=164, head=168, data=172)
        alias = dict(name="sk_buff_data_t", origin="btf", kind="typedef", target="uint8_t *", size=4)
        fields = [dict(kind="field", name=k, offset=v, bitOffset=v * 8, size=4,
                       type="sk_buff_data_t" if k in ("tail", "end") else
                       "uint8_t *" if k in ("head", "data") else "uint32_t") for k, v in offsets.items()]
        packet = dict(self.record, size=192, members=fields)
        layout = socket_buffer_layout([packet, alias], arch="x86")
        self.assertEqual(layout, dict(offsets, size=192))
        kernel, _ = images("x86")
        result = module_options(kernel, dict(self.module, arch="x86"), {}, layout_reader=lambda: layout)
        self.assertEqual(result["environment"]["sk_buff_layout"], layout)
        module = dict(self.module, arch="x86")
        self.assertEqual(module_options(kernel, module, result, layout_reader=lambda: layout), result)
        with self.assertRaisesRegex(ValueError, "sk_buff_layout"):
            module_options(kernel, module, result, layout_reader=lambda: dict(layout, size=196))
        for bad in ([packet], [packet, dict(alias, size=8)], [packet, dict(alias, target="uint32_t")],
                    [packet, dict(alias, kind="struct")], [self.record]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                socket_buffer_layout(bad, arch="x86")
        fields[2]["type"] = fields[3]["type"] = "uint8_t *"
        self.assertEqual(socket_buffer_layout([packet], arch="x86"), layout)
        with self.assertRaises(ValueError):
            socket_buffer_layout([packet], arch="x86_64")

    def test_no_layout_from_ambiguous_incomplete_or_wrong_width_types(self):
        fields = self.record["members"]
        for items in ([], [self.record] * 2, [dict(self.record, origin="user")],
                      [dict(self.record, defined=False)], [dict(self.record, size=208)],
                      [dict(self.record, members=fields[:-1])],
                      [dict(self.record, members=fields + fields[:1])]):
            with self.assertRaises(ValueError):
                socket_buffer_layout(items)
        for change in ({"kind": "bitfield"}, {"size": 4}, {"type": "uint64_t"},
                       {"bitOffset": 1}, {"offset": 208, "bitOffset": 1664}):
            members = fields[:-1] + [dict(fields[-1], **change)]
            with self.subTest(change=change), self.assertRaises(ValueError):
                socket_buffer_layout([dict(self.record, members=members)])


class ProcessImageTests(unittest.TestCase):
    def test_rseq_config_preserves_unknowns_and_existing_syscall_observations(self):
        for arch in ("aarch64", "x86_64"):
            kernel, guest = images(arch)
            features = kernel["linux_config"]["features"]
            base = {"linux_kernel": {"unavailable_syscalls": ["close_range"]}}
            features["CONFIG_RSEQ"] = "n"
            absent = process_options(kernel, guest, base)
            self.assertEqual(absent["linux_kernel"]["unavailable_syscalls"],
                             ["close_range", "rseq"])
            self.assertEqual(base["linux_kernel"]["unavailable_syscalls"], ["close_range"])
            self.assertEqual(process_options(kernel, guest, absent), absent)
            sample = {"abi": "extended", "clear_on_register": True,
                      "mm_cids": [{"cpu": 3, "mm_cid": 0}]}
            enabled = {"linux_kernel": {"rseq": sample}}
            with self.assertRaisesRegex(ValueError, "CONFIG_RSEQ=n"):
                process_options(kernel, guest, enabled)
            features["CONFIG_RSEQ"] = "y"
            with self.assertRaisesRegex(ValueError, "CONFIG_RSEQ=y"):
                process_options(kernel, guest, absent)
            selected = process_options(kernel, guest, {}, gki_from_image=True)["linux_kernel"]
            self.assertNotIn("unavailable_syscalls", selected)
            self.assertNotIn("rseq", selected)
            features["CONFIG_SCHED_MM_CID"] = "n"
            with self.assertRaisesRegex(ValueError, "SCHED_MM_CID"):
                process_options(kernel, guest, enabled)
            sample["mm_cids"][0]["mm_cid"] = 3
            ok = process_options(kernel, guest, enabled)["linux_kernel"]
            self.assertEqual(ok["rseq"], sample)
            features["CONFIG_DEBUG_RSEQ"] = "y"
            with self.assertRaisesRegex(ValueError, "debug"):
                process_options(kernel, guest, enabled)
            del features["CONFIG_DEBUG_RSEQ"]
            sample["abi"] = "v2"
            features["CONFIG_RSEQ_SLICE_EXTENSION"] = "y"
            with self.assertRaisesRegex(ValueError, "RSEQ_SLICE_EXTENSION"):
                process_options(kernel, guest, enabled)
            features["CONFIG_RSEQ_SLICE_EXTENSION"] = "n"
            features["CONFIG_RSEQ_DEBUG_DEFAULT_ENABLE"] = "y"
            with self.assertRaisesRegex(ValueError, "debug"):
                process_options(kernel, guest, enabled)
            features["CONFIG_RSEQ_DEBUG_DEFAULT_ENABLE"] = "n"
            self.assertEqual(process_options(kernel, guest, enabled)["linux_kernel"]["rseq"],
                             sample)
            features["CONFIG_RSEQ"] = "m"
            with self.assertRaisesRegex(ValueError, "invalid CONFIG_RSEQ"):
                process_options(kernel, guest, {})
            del features["CONFIG_RSEQ"]
            unknown = process_options(kernel, guest, {}, gki_from_image=True)
            self.assertNotIn("unavailable_syscalls", unknown["linux_kernel"])
            with self.assertRaisesRegex(ValueError, "array"):
                process_options(kernel, guest, {"linux_kernel": {"unavailable_syscalls": "rseq"}})

    def test_identity_and_frequency_preserve_existing_observations(self):
        for arch in ("aarch64", "x86_64"):
            kernel, guest = images(arch)
            base = {"android": {"entry_symbol": "identify"}, "linux_kernel": {"tasks": []},
                    "linux_time": {"hrtimer_resolution_ns": 1}}
            result = process_options(kernel, guest, base)
            self.assertNotIn("tick_hz", base["linux_time"])
            self.assertEqual(result["android"], base["android"])
            self.assertEqual(result["linux_time"], {"tick_hz": 300, "hrtimer_resolution_ns": 1})
            self.assertEqual(result["linux_kernel"], {
                "tasks": [], "uname": kernel["linux_identity"]["uname"]})
            self.assertNotIn("linux_files", result)
            self.assertEqual(process_options(kernel, guest, result), result)

    def test_absent_config_and_explicit_branch(self):
        kernel, guest = images()
        del kernel["linux_config"]
        result = process_options(kernel, guest, {}, gki_from_image=True)
        self.assertEqual(result["linux_kernel"]["gki"], "android15-6.6")
        self.assertNotIn("linux_time", result)
        del kernel["linux_identity"]["android_branch"]
        with self.assertRaisesRegex(ValueError, "branch"):
            process_options(kernel, guest, {}, gki_from_image=True)
        self.assertNotIn("gki", process_options(kernel, guest, {})["linux_kernel"])

    def test_uts_strings_are_fixed_bytes_and_never_overwrite_files(self):
        kernel, guest = images()
        base = {"linux_files": {"files": [{"path": "/existing", "bytes_hex": "00"}]}}
        result = process_options(kernel, guest, base, uts_files=True)
        rows = result["linux_files"]["files"]
        self.assertEqual(len(base["linux_files"]["files"]), 1)
        self.assertEqual(len(rows), 6)
        self.assertEqual(rows[0], base["linux_files"]["files"][0])
        self.assertEqual({x["path"]: bytes.fromhex(x["bytes_hex"]) for x in rows[1:]}, {
            "/proc/sys/kernel/ostype": b"Linux\n",
            "/proc/sys/kernel/hostname": b"phone\n",
            "/proc/sys/kernel/osrelease": b"6.6.42-android15-3-test\n",
            "/proc/sys/kernel/version": b"#1 SMP\n",
            "/proc/sys/kernel/domainname": b"example\n"})
        with self.assertRaisesRegex(ValueError, "already declared"):
            process_options(kernel, guest, result, uts_files=True)
        for key in ("CONFIG_PROC_FS", "CONFIG_PROC_SYSCTL"):
            kernel["linux_config"]["features"] = {key: "n"}
            with self.assertRaisesRegex(ValueError, "disables"):
                process_options(kernel, guest, {}, uts_files=True)

    def test_proc_files_preserve_initial_line_and_original_compression(self):
        version = "Linux version 6.6.42-android15-3-test (build@worker) (cc) #1 SMP\n"
        packed = gzip.compress(b"CONFIG_IKCONFIG_PROC=y\n", mtime=123456)
        for arch in ("aarch64", "x86_64"):
            kernel, guest = images(arch)
            kernel["linux_identity"]["proc_version"] = version
            config = kernel["linux_config"]
            config["features"]["CONFIG_IKCONFIG_PROC"] = "y"
            config.update(gzip_size=len(packed), gzip_sha256=hashlib.sha256(packed).hexdigest())
            full = {"gzip_hex": packed.hex()}
            self.assertNotIn("linux_files", process_options(kernel, guest, {}))
            result = process_options(kernel, guest, {}, uts_files=True, proc_version=True,
                                     proc_config=full)
            files = {item["path"]: bytes.fromhex(item["bytes_hex"])
                     for item in result["linux_files"]["files"]}
            self.assertEqual(len(files), 7)
            self.assertEqual(files["/proc/version"], version.encode())
            self.assertEqual(files["/proc/config.gz"], packed)
            for extra in ({"proc_version": True}, {"proc_config": full}):
                with self.assertRaisesRegex(ValueError, "already declared"):
                    process_options(kernel, guest, result, **extra)
            for data in (packed[:-1], packed[:-1] + b"\x01"):
                with self.assertRaisesRegex(ValueError, "changed"):
                    process_options(kernel, guest, {}, proc_config={"gzip_hex": data.hex()})

    def test_proc_files_require_image_evidence(self):
        kernel, guest = images()
        with self.assertRaisesRegex(ValueError, "/proc/version"):
            process_options(kernel, guest, {}, proc_version=True)
        with self.assertRaisesRegex(ValueError, "IKCONFIG_PROC"):
            process_options(kernel, guest, {}, proc_config={})
        kernel["linux_identity"]["proc_version"] = "Linux version test\n"
        kernel["linux_config"]["features"].update(CONFIG_IKCONFIG_PROC="y", CONFIG_PROC_FS="n")
        for extra in ({"proc_version": True}, {"proc_config": {}}):
            with self.assertRaises(ValueError):
                process_options(kernel, guest, {}, **extra)

    def test_conflicting_and_malformed_observations(self):
        kernel, guest = images()
        for options in ([], {"linux_kernel": False}, {"linux_kernel": {"gki": "android12-5.10"}},
                        {"linux_kernel": {"uname": {}}}, {"linux_time": {"tick_hz": 250}},
                        {"linux_time": {"tick_hz": 300.0}}, {"linux_files": {"files": False}},
                        {"linux_files": {"files": [{}]}}):
            with self.subTest(options=options), self.assertRaises(ValueError):
                process_options(kernel, guest, options, uts_files=True)
        with self.assertRaisesRegex(ValueError, "duplicate"):
            json.loads('{"linux_time":{"tick_hz":100,"tick_hz":300}}',
                       object_pairs_hook=unique_object)

    def test_mismatched_or_unsupported_inputs(self):
        kernel, guest = images()
        for fields in ({"arch": "x86_64"}, {"format": "PE"}, {"target_profile": {"domain": "kernel"}}):
            with self.subTest(fields=fields), self.assertRaises(ValueError):
                process_options(kernel, {**guest, **fields}, {})
        for fields in ({"linux_identity": None}, {"linux_config": {"error": "invalid stream"}},
                       {"linux_module": {}}, {"linux_config": {"features": {"CONFIG_HZ": "n"}}},
                       {"linux_arm64_image": {"page_size": 8192}},
                       {"linux_arm64_image": {"page_size": 4096.0}}):
            with self.subTest(fields=fields), self.assertRaises(ValueError):
                process_options({**kernel, **fields}, guest, {})
        with self.assertRaises(ValueError):
            process_options(*images("i386"), {})

    def test_arm64_boot_fields_apply_without_an_embedded_configuration(self):
        kernel, guest = images()
        del kernel["linux_config"]
        for size in (4096, 16384, 65536):
            kernel["linux_arm64_image"] = {"page_size": size}
            prepared = process_options(kernel, guest, {})
            self.assertEqual(prepared["linux_kernel"]["page_size"], size)
            self.assertEqual(process_options(kernel, guest, prepared), prepared)
        kernel["linux_arm64_image"]["endianness"] = "big"
        with self.assertRaisesRegex(ValueError, "little-endian"):
            process_options(kernel, guest, {})

    def test_page_granule_uses_consistent_observations(self):
        for size in (4, 16, 64):
            kernel, guest = images()
            features = kernel["linux_config"]["features"]
            features[f"CONFIG_ARM64_{size}K_PAGES"] = "y"
            expected = size * 1024
            other = 4096 if size > 4 else 16384
            self.assertEqual(process_options(kernel, guest, {})["linux_kernel"]["page_size"],
                             expected)
            kernel["linux_arm64_image"] = {"page_size": expected}
            with self.assertRaisesRegex(ValueError, "linux_kernel.page_size"):
                process_options(kernel, guest, {"linux_kernel": {"page_size": other}})
            kernel["linux_arm64_image"]["page_size"] = other
            with self.assertRaisesRegex(ValueError, "conflicting"):
                process_options(kernel, guest, {})
            del kernel["linux_arm64_image"]
            features[f"CONFIG_ARM64_{other // 1024}K_PAGES"] = "y"
            with self.assertRaisesRegex(ValueError, "conflicting"):
                process_options(kernel, guest, {})
        with self.assertRaisesRegex(ValueError, "x86-64"):
            process_options(*images("x86_64"), {"linux_kernel": {"page_size": 16384}})


if __name__ == "__main__":
    unittest.main()

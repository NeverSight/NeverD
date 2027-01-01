"""Exercise static KUnit discovery without an emulator or a kernel build."""
from contextlib import redirect_stderr, redirect_stdout
from dataclasses import replace
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import list_linux_kunit as kunit
import linux_kunit_params as params
import linux_kunit_case as isolated
import linux_kunit_current as current


class Module:
    format = "ELF"
    headers = {"linux_module": {"name": "demo"}}
    linux_module_imports = {"imports": [{"name": "shared_generator", "binding": "global"}]}

    def __init__(self, arch, *, params=False, init=False):
        self.architecture = arch
        self.kernel = None
        self.width = w = 4 if arch == "x86" else 8
        self.addend = "implicit_addend" if w == 4 else "addend"
        self.memory = bytearray(1024)
        self.memory[128:134] = b"demo\0\0"
        self.memory[517:524] = b"sample\0"
        self.marker = ".kunit_init_test_suites" if init else ".kunit_test_suites"
        self.sections = [dict(name=name, va=hex(addr), size=size, file_sz=size, flags=flags)
                         for name, addr, size, flags in [
                             (self.marker, 0, w, "RW-"), (".data", 96, 400, "RW-"),
                             (".rodata", 512, 12, "R--"), (".text", 768, 32, "R-X")]]
        self.symbols = [dict(name=name, addr=hex(addr), size=size) for name, addr, size in [
            ("suite", 128, 16 + 6 * w), ("array", 256, (12 if params else 8) * w),
            ("prepare", 768, 8), ("execute", 776, 8), ("tear_down", 784, 8)]]
        self.relocations = []
        self.registration = self.reloc(self.marker, 0, ".data", 32)
        self.setup = self.reloc(".data", 32 + 16, ".text", 0)
        self.array = self.reloc(".data", 32 + 16 + 5 * w, ".data", 160)
        self.run = self.reloc(".data", 160, ".text", 8)
        self.string = self.reloc(".data", 160 + w, ".rodata", 5)

        def field(name, offset, typename, size=w):
            return dict(kind="field", name=name, offset=offset, size=size, type=typename,
                        bitOffset=8 * offset)

        suite = [field("name", 0, "const char [16]", 16),
                 field("suite_init", 16, "int32_t (*)(struct kunit_suite *)"),
                 field("suite_exit", 16 + w, "void (*)(struct kunit_suite *)"),
                 field("init", 16 + 2 * w, "int32_t (*)(struct kunit *)"),
                 field("exit", 16 + 3 * w, "void (*)(struct kunit *)"),
                 field("test_cases", 16 + 5 * w, "struct kunit_case *")]
        case = [field("run_case", 0, "void (*)(struct kunit *)"),
                field("name", w, "const char *"),
                field("generate_params", 2 * w, "const void *(*)(const void *, char *)")]
        if params:
            case[2]["type"] = "const void *(*)(struct kunit *, const void *, char *)"
            case += [field("param_init", 4 * w, "int32_t (*)(struct kunit *)"),
                     field("param_exit", 5 * w, "void (*)(struct kunit *)")]
            self.reloc(".data", 160 + 5 * w, ".text", 16)
            self.shared = self.reloc(".data", 160 + 2 * w, "", 0)
            self.shared.update(symbol="shared_generator", symbol_type=0)
            del self.shared["symbol_value"]
        self.types = {
            name: dict(origin="btf", name=name, kind="struct", defined=True, members=fields, size=n)
            for name, fields, n in (("kunit_suite", suite, 16 + 6 * w),
                                    ("kunit_case", case, (6 if params else 4) * w))}

    def reloc(self, dest, site, target, delta):
        r = dict(target_section=dest, addr=hex(site), type=257 if self.architecture == "aarch64" else 1,
                 symbol_section=target, symbol_type=3, symbol="", symbol_value="0x0")
        r[self.addend] = delta
        if self.width == 4:
            r["addend"] = 0  # REL must use the input word even after the loader patched it.
        self.relocations.append(r)
        return r

    def load_split_btf(self, kernel):
        self.kernel = kernel

    def local_type(self, name):
        return self.types[name]

    def read(self, address, size):
        return bytes(self.memory[address:address + size])


class KUnitInventory(unittest.TestCase):
    def test_registration_and_case_tables_use_btf_and_section_relative_offsets(self):
        for arch in ("x86", "x86_64", "aarch64"):
            with self.subTest(arch=arch):
                m = Module(arch)
                m.run.update(symbol_type=2, symbol="execute", symbol_value="0x8")
                m.run[m.addend] = 0
                self.assertEqual(kunit.inventory(m, "kernel"), {"arch": arch, "suites": [
                    {"section": m.marker, "symbol": "suite", "name": "demo",
                     "suite_init": "prepare", "test_cases": "array",
                     "cases": [{"name": "sample", "run_case": "execute"}]}]})
                self.assertEqual(m.kernel, "kernel")

    def test_init_section_and_shared_parameter_generator(self):
        for arch in ("x86", "x86_64", "aarch64"):
            with self.subTest(arch=arch):
                m = Module(arch, params=True, init=True)
                result = kunit.inventory(m)
                self.assertEqual(result["imports"], ["shared_generator"])
                suite, = result["suites"]
                self.assertEqual(suite["section"], ".kunit_init_test_suites")
                self.assertEqual(suite["cases"], [{"name": "sample", "run_case": "execute",
                                                   "generate_params": "shared_generator",
                                                   "param_exit": "tear_down"}])

    def test_standalone_btf_ignores_a_base_and_split_requires_one(self):
        m = Module("x86_64")
        m.headers = {"linux_module": {"btf_kind": "standalone"}}
        self.assertEqual(kunit.inventory(m, "Image")["suites"][0]["name"], "demo")
        self.assertIsNone(m.kernel)
        for kind in ("split", "distilled"):
            with self.subTest(kind=kind):
                m = Module("x86_64")
                m.headers = {"linux_module": {"btf_kind": kind}}
                with patch.object(m, "local_type", side_effect=kunit.NeverDError):
                    with self.assertRaisesRegex(ValueError, "--kernel"):
                        kunit.inventory(m)
                self.assertEqual(kunit.inventory(m, "Image")["suites"][0]["name"], "demo")
                self.assertEqual(kunit.inventory(m)["suites"][0]["name"], "demo")
                self.assertEqual(m.kernel, "Image")

    def test_no_marker_skips_btf_but_requires_a_supported_module(self):
        m = Module("x86")
        m.sections.pop(0)
        m.types.clear()
        self.assertEqual(kunit.inventory(m, "kernel")["suites"], [])
        self.assertIsNone(m.kernel)
        m.headers = {}
        with self.assertRaisesRegex(ValueError, "Linux ELF module"):
            kunit.inventory(m)

    def test_rejects_incompatible_btf_and_overlapping_or_unaligned_fields(self):
        for change in ({"type": "void *"}, {"size": 4}, {"bitOffset": 1},
                       {"offset": 8, "bitOffset": 64}, {"offset": 4, "bitOffset": 32},
                       {"offset": 32, "bitOffset": 256}, {"kind": "bitfield"}):
            with self.subTest(change=change):
                m = Module("aarch64")
                m.types["kunit_case"]["members"][0].update(change)
                with self.assertRaisesRegex(ValueError, "BTF field"):
                    kunit.inventory(m)

    def test_rejects_missing_mismatched_or_ambiguous_metadata(self):
        for change in (lambda m: m.types["kunit_suite"].update(origin="user"),
                       lambda m: m.types["kunit_case"]["members"].pop(),
                       lambda m: m.types["kunit_case"]["members"].extend(
                           m.types["kunit_case"]["members"][:1]),
                       lambda m: m.symbols[0].update(size=24),
                       lambda m: m.symbols[1].update(size=33),
                       lambda m: m.sections[0].update(size=7),
                       lambda m: m.sections[1].update(file_sz=200),
                       lambda m: m.symbols.append(dict(m.symbols[-2], name="other")),
                       lambda m: m.sections.append(dict(m.sections[-1]))):
            m = Module("x86_64")
            change(m)
            with self.assertRaises(ValueError):
                kunit.inventory(m)

    def test_rejects_partial_duplicate_or_wrong_kind_relocations(self):
        for change in (lambda m: m.relocations.remove(m.registration),
                       lambda m: m.relocations.remove(m.run),
                       lambda m: m.registration.update(type=1),
                       lambda m: m.run.update(type=258),
                       lambda m: m.array.update(addend=168),
                       lambda m: m.setup.update(symbol_section=".data"),
                       lambda m: m.relocations.append(dict(m.string)),
                       lambda m: m.relocations.append(dict(m.string, addr="0xaa"))):
            m = Module("aarch64")
            change(m)
            with self.assertRaises(ValueError):
                kunit.inventory(m)

    def test_external_callbacks_must_refer_to_complete_imports(self):
        for change in ({"symbol": "unknown"}, {"symbol_type": 1}, {"implicit_addend": 4},
                       {"symbol_value": "0x0"}):
            m = Module("x86", params=True)
            m.shared.update(change)
            with self.assertRaisesRegex(ValueError, "external callback"):
                kunit.inventory(m)

    def test_rejects_nonzero_optional_fields_and_bad_case_terminators(self):
        m = Module("x86_64")
        m.memory[160] = 1
        with self.assertRaisesRegex(ValueError, "non-null init"):
            kunit.inventory(m)
        m.memory[160] = 0
        m.memory[319] = 1
        with self.assertRaisesRegex(ValueError, "terminator"):
            kunit.inventory(m)
        m.memory[319] = 0
        m.reloc(".data", 192, ".text", 0)
        with self.assertRaisesRegex(ValueError, "unexpected relocation"):
            kunit.inventory(m)

    def test_rejects_short_or_unterminated_names_and_relocated_bytes(self):
        for change in (lambda m: m.sections[2].update(file_sz=11),
                       lambda m: m.memory.__setitem__(slice(128, 144), b"x" * 16),
                       lambda m: m.memory.__setitem__(517, 0),
                       lambda m: m.memory.__setitem__(517, 255),
                       lambda m: m.memory.__delitem__(slice(523, None)),
                       lambda m: m.reloc(".rodata", 5, ".text", 0),
                       lambda m: m.reloc(".data", 32, ".text", 0)):
            m = Module("x86")
            change(m)
            with self.assertRaises(ValueError):
                kunit.inventory(m)

    def test_cli_writes_one_document_only_after_success(self):
        m = Module("aarch64")
        args = ["--library", __file__, "--kernel", "Image", "demo.ko"]
        with (patch.object(kunit, "HostAPI"), patch.object(kunit.ctypes, "CDLL"),
              patch.object(kunit.Session, "open") as opened):
            session = opened.return_value.__enter__.return_value
            session.architecture = m.architecture
            session.format = m.format
            session.headers = m.headers
            session.sections = m.sections
            session.symbols = m.symbols
            session.relocations = m.relocations
            session.read = m.read
            session.local_type = m.local_type
            with redirect_stdout(io.StringIO()) as output:
                self.assertEqual(kunit.main(args), 0)
            self.assertEqual(json.loads(output.getvalue()), kunit.inventory(m))
            session.set_debug_info.assert_called_once_with(enabled=False)
            session.load_split_btf.assert_called_once_with(Path("Image"))
            m.relocations.remove(m.run)
            with redirect_stdout(io.StringIO()) as output, redirect_stderr(io.StringIO()) as errors:
                self.assertEqual(kunit.main(args), 1)
            self.assertIn("callback", errors.getvalue())
            self.assertEqual(output.getvalue(), "")


class ArrayGuest:
    def __init__(self, addresses=(256, 260, 264, 0), *, context=None):
        self.addresses = iter(addresses)
        self.context = context
        self.calls = []
        self.labels = iter((b"A\0", b"\xff\0", b"B\0", b""))
        self.symbols = {"numbers": "0x40", "values": "0x100", "unrelated": "0x200"}

    def command(self, op, **args):
        if op == "lookup":
            name = args["symbol"]
            return {"found": name in self.symbols, "address": self.symbols.get(name)}
        if op == "invoke":
            self.calls.append(args["invocation"])
            return
        assert op == "run"
        call = self.calls[-1]
        buffers = [bytearray.fromhex(b["input_hex"]) for b in call["buffers"]]
        desc = next(self.labels)
        buffers[0][:len(desc)] = desc
        if self.context:
            off, width = self.context
            fmt = "<4I" if width == 4 else "<4Q"
            if len(self.calls) == 1:
                struct.pack_into(fmt, buffers[1], off, 256, 0, 3, 4)
            else:
                assert struct.unpack_from(fmt, buffers[1], off) == (256, 0, 3, 4)
        result = {"value": hex(next(self.addresses)),
                  "buffers": [{"bytes_hex": b.hex()} for b in buffers]}
        return {"reason": "invocation_complete", "invocation": result}


class KUnitParameters(unittest.TestCase):
    def selection(self, arch="x86_64", context=None):
        return (dict(arch=arch, suite="demo", case="sample", generate_params="numbers"),
                context, {"values": 12, "unrelated": 12})

    def test_check_both_signatures_and_the_end_of_the_array(self):
        for arch, abi, width in (("x86", "linux_kernel_i386", 4),
                                 ("aarch64", "aapcs64", 8), ("x86_64", "sysv_amd64", 8)):
            for extra in (True, False):
                with self.subTest(arch=arch, context=extra):
                    offset = width * 3
                    guest = ArrayGuest(context=(offset, width) if extra else None)
                    plan = self.selection(arch, (128, offset) if extra else None)
                    out = params.probe(guest, plan, limit=3)
                    self.assertEqual(out, dict(
                        arch=arch, suite="demo", case="sample", generate_params="numbers",
                        array="values", count=3, calls=4, element_size=4, parameters=[
                            {"offset": 0, "description": "A"}, {"offset": 4, "description_hex": "ff"},
                            {"offset": 8, "description": "B"}]))
                    self.assertEqual(len(guest.calls), 4)
                    for call, prev in zip(guest.calls, (0, 256, 260, 264), strict=True):
                        args = [{"value": hex(prev)}, {"buffer": 0}]
                        if extra:
                            args.insert(0, {"buffer": 1})
                        self.assertEqual((call["abi"], call["entry"]), (abi, "0x40"))
                        self.assertEqual(call["arguments"], args)

    def test_check_array_symbol_stride_termination_and_limit(self):
        for addresses in ((0,), (260,), (256, 256), (256, 261), (256, 260, 0),
                          (256, 260, 264, 268)):
            with self.subTest(addresses=addresses), self.assertRaises(ValueError):
                params.probe(ArrayGuest(addresses), self.selection())
        with self.assertRaisesRegex(ValueError, "array"):
            params.probe(ArrayGuest(), self.selection(), array="unrelated")
        with self.assertRaisesRegex(ValueError, "exceeds limit"):
            params.probe(ArrayGuest(), self.selection(), limit=2)
        guest = ArrayGuest()
        guest.labels = iter([b"x" * 128])
        with self.assertRaisesRegex(ValueError, "unterminated"):
            params.probe(guest, self.selection())

    def test_check_context_and_live_address_against_the_static_extent(self):
        for off, size in ((8, 12), (24, 20)):
            plan = self.selection("aarch64", (128, 24))
            plan[2]["values"] = size
            with self.assertRaises(ValueError):
                params.probe(ArrayGuest(context=(off, 8)), plan)
        with self.assertRaisesRegex(ValueError, "address"):
            params.probe(ArrayGuest((256, 0), context=(24, 4)), self.selection("x86", (96, 24)))

    def test_only_registered_local_generators_are_eligible(self):
        m = Module("x86")
        with self.assertRaisesRegex(ValueError, "unique registered"):
            params.select(m, None, "other", "sample")
        with self.assertRaisesRegex(ValueError, "local array"):
            params.select(m, None, "demo", "sample")
        with self.assertRaisesRegex(ValueError, "local array"):
            params.select(Module("aarch64", params=True), None, None, "sample")
        m.reloc(".data", 168, ".text", 16)
        info, context, objects = params.select(m, None, None, "sample")
        self.assertEqual(info["generate_params"], "tear_down")
        self.assertIsNone(context)
        self.assertEqual(objects, {"array": 32, "suite": 40})

    def test_read_one_consistent_catalogue_and_reject_duplicate_ids(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            path = root / "modules.json"
            (root / "demo.ko").touch()
            (root / "Image").touch()
            entries = [{"id": "linux.target", "image": "demo.ko"},
                       {"id": "linux.core", "image": "Image"}]
            path.write_text(json.dumps({"modules": entries}))
            table, module, kernel = params.catalogue(path)
            self.assertEqual(module, (root / "demo.ko").resolve())
            self.assertEqual(kernel, (root / "Image").resolve())
            self.assertEqual(table["modules"][0]["image"], str(module))
            for data in ({"modules": entries + entries[:1]}, {"modules": entries[:1]},
                         {"modules": ["demo.ko"]}, []):
                path.write_text(json.dumps(data))
                with self.assertRaises(ValueError):
                    params.catalogue(path)


class IsolatedCases(unittest.TestCase):
    def module(self, arch="x86_64", *, parent=False, init=False, exit_hook=False):
        m = Module(arch)
        m.relocations.remove(m.setup)
        w = m.width

        def field(name, off, typename, n=w):
            return dict(name=name, offset=off, type=typename, size=n, kind="field", bitOffset=off * 8)

        def record(name, size, *fields):
            m.types[name] = dict(name=name, origin="btf", defined=True, kind="struct",
                                 size=size, members=list(fields))

        record("list_head", 2 * w, field("next", 0, "struct list_head *"),
               field("prev", w, "struct list_head *"))
        record("kunit", 4 * w + 272,
               field("name", 0, "const char *"), field("param_value", w, "const void *"),
               field("resources", 2 * w, "struct list_head", 2 * w),
               field("param_index", 4 * w, "int32_t", 4), field("status", 4 * w + 4, "enum kunit_status", 4),
               field("lock", 4 * w + 8, "spinlock_t", 4), field("status_comment", 4 * w + 12, "char [256]", 256))
        m.types["kunit_status"] = dict(origin="btf", kind="enum", size=4, name="kunit_status",
                                       values=[dict(name="KUNIT_" + label, value=n)
                                               for n, label in enumerate(("SUCCESS", "FAILURE", "SKIPPED"), 3)])
        if parent:
            context = m.types["kunit"]
            n = context["size"]
            context["members"].extend((field("parent", n, "struct kunit *"),
                                       field("params_array", n + w, "struct kunit_params", 4 * w)))
            context["size"] += 5 * w
        if init or exit_hook:
            context = m.types["kunit"]
            context["members"].append(field("priv", context["size"], "void *"))
            context["size"] += w
            if init:
                m.reloc(".data", 32 + 16 + 2 * w, ".text", 0)
            if exit_hook:
                m.reloc(".data", 32 + 16 + 3 * w, ".text", 16)
        return m

    def outputs(self, buffers, width):
        addresses = [0x1000, 0x2000, 0x3000]
        outputs = []
        for i, buf in enumerate(buffers):
            data = bytearray.fromhex(buf["input_hex"])
            for p in buf["pointers"]:
                address = addresses[p["buffer"]] + p.get("offset", 0)
                data[p["at"]:p["at"] + width] = address.to_bytes(width, "little")
            outputs.append({"address": hex(addresses[i]), "bytes_hex": data.hex()})
        return outputs

    def test_list_head_name_and_outcome_use_guest_offsets(self):
        for arch in ("x86", "x86_64", "aarch64"):
            with self.subTest(arch=arch):
                module = self.module(arch)
                w = module.width
                case = isolated.prepare(module, None, "demo", "sample")
                self.assertEqual(case.callback, "execute")
                inputs = isolated._contexts(case, 0, 0, None)
                outputs = self.outputs(inputs, w)
                self.assertEqual(bytes.fromhex(outputs[1]["bytes_hex"]), b"sample\0")
                data = bytearray.fromhex(outputs[0]["bytes_hex"])
                self.assertEqual(struct.unpack_from("<4I" if w == 4 else "<4Q", data),
                                 (0x2000, 0, 0x1000 + 2 * w, 0x1000 + 2 * w))
                self.assertEqual(isolated._outcome(case, inputs, outputs), {"status": "KUNIT_SUCCESS"})
                for code, status in ((4, "KUNIT_FAILURE"), (5, "KUNIT_SKIPPED")):
                    struct.pack_into("<I", data, 4 * w + 4, code)
                    data[4 * w + 12] = 255
                    outputs[0]["bytes_hex"] = data.hex()
                    self.assertEqual(isolated._outcome(case, inputs, outputs),
                                     {"status": status, "comment_hex": "ff"})

    def test_each_parameter_gets_its_index_and_own_resource_list(self):
        for modern in (False, True):
            module = self.module(parent=modern)
            plan = isolated.prepare(module, None, "demo", "sample")
            selection = ({"arch": plan.arch}, (plan.size, plan.size - 32) if modern else None, {})
            plan = replace(plan, params=selection)
            generated = dict(generate_params="numbers", count=2, element_size=4, array="values",
                             calls=3, parameters=[{"offset": 0}, {"offset": 4}])
            calls = []

            def body(guest, abi, entry, args, inputs):
                self.assertEqual((entry, args), ("0x40", [{"buffer": 0}]))
                outputs = self.outputs(inputs, 8)
                child = bytes.fromhex(outputs[0]["bytes_hex"])
                expected = len(calls) + int(modern)
                self.assertEqual(struct.unpack_from("<I", child, 32)[0], expected)
                self.assertEqual(struct.unpack_from("<Q", child, 8)[0], 256 + len(calls) * 4)
                if modern:
                    parent = bytes.fromhex(outputs[2]["bytes_hex"])
                    self.assertEqual(struct.unpack_from("<Q", child, plan.size - 40)[0], 0x3000)
                    self.assertEqual(struct.unpack_from("<4Q", parent, plan.size - 32), (256, 0, 2, 4))
                    self.assertEqual(struct.unpack_from("<2Q", parent, 16), (0x3010, 0x3010))
                    self.assertEqual(struct.unpack_from("<I", parent, 32)[0], expected)
                else:
                    self.assertEqual(len(inputs), 2)
                calls.append(inputs)
                return {"buffers": outputs}

            guest = ArrayGuest()
            guest.symbols["execute"] = "0x40"
            with patch.object(isolated, "probe", return_value=generated), patch.object(isolated, "call", body):
                result = isolated.run_case(guest, plan)
            self.assertEqual([row["index"] for row in result["results"]], [1, 2] if modern else [0, 1])
            self.assertEqual(result["calls"], 2)

    def test_current_test_checks_module_and_per_cpu_layouts(self):
        for arch in ("x86", "x86_64", "aarch64"):
            m = self.module(arch)
            w = m.width
            case = isolated.prepare(m, None, None, "sample")
            m.load = lambda path: self.assertEqual(path, "kernel")
            field = dict(kind="field", name="kunit_test", type="struct kunit *",
                         offset=32, bitOffset=256, size=w)
            m.types["task_struct"] = dict(origin="btf", name="task_struct", kind="struct",
                                          defined=True, size=128, members=[field])
            slot = dict(name="current_task", size=w, offset=16)
            export = dict(name="current_task", addr="0x10")
            m.linux_kernel_exports = dict(exports=[export], per_cpu=dict(addr="0x0", size=4096, variables=[slot]))
            plan = current.prepare_current(m, "kernel", case)
            self.assertEqual(plan.source, "sp_el0" if arch == "aarch64" else "current_task")
            self.assertEqual((plan.width, plan.size, plan.offset), (w, 128, 32))
            field["type"] = "void *"
            with self.assertRaisesRegex(ValueError, "task_struct.kunit_test"):
                current.prepare_current(m, "kernel", case)
            field["type"] = "struct kunit *"
            if arch != "aarch64":
                slot["size"] = 4 if w == 8 else 8
                with self.assertRaisesRegex(ValueError, "pointer width"):
                    current.prepare_current(m, "kernel", case)
                slot.update(name="pcpu_hot", size=64)
                export.update(name="pcpu_hot")
                member = dict(kind="field", name="current_task", type="struct task_struct *",
                              offset=0, bitOffset=0, size=w)
                nested = dict(kind="struct", name="", offset=0, bitOffset=0, size=32, members=[member])
                union = dict(nested, kind="union", size=64, members=[nested])
                m.types["pcpu_hot"] = dict(origin="btf", name="pcpu_hot", kind="struct",
                                           defined=True, size=64, members=[union])
                self.assertEqual(current.prepare_current(m, "kernel", case).source, "pcpu_hot")
                member.update(offset=w, bitOffset=8 * w)
                with self.assertRaisesRegex(ValueError, "start with current_task"):
                    current.prepare_current(m, "kernel", case)
                export.update(addr="0x20")
                with self.assertRaisesRegex(ValueError, "per-CPU export"):
                    current.prepare_current(m, "kernel", case)

    def test_current_test_binds_only_the_installed_context(self):
        for w, source, base in ((4, "current_task", 0), (8, "current_task", 0x5000),
                                (8, "pcpu_hot", 0), (8, "sp_el0", 0)):
            memory = {0x5010: 0x8000, 0x8020: 0}
            invocation = {"buffer_addresses": ["0x1000", "0x2000"]}
            env = dict(current_task_base="0x8000", current_task_size="0x1000")
            if not base:
                env.update(per_cpu_base="0x5000", per_cpu_size="0x1000")

            class Guest:
                def command(self, op, **args):
                    if op == "inspect":
                        return dict(environment_report=env, invocation=invocation)
                    if op == "lookup":
                        assert args["instance_id"] == "linux.core"
                        return dict(found=True, address={source: "0x5010", "init_task": "0x8000"}[args["symbol"]])
                    if op == "read":
                        assert args["size"] == w
                        return dict(bytes_hex=memory[int(args["address"], 16)].to_bytes(w, "little").hex())
                    if op == "write":
                        assert args["address"] == "0x8020"
                        memory[0x8020] = int.from_bytes(bytes.fromhex(args["bytes_hex"]), "little")
                        return
                    if op == "invoke":
                        assert not memory[0x8020]
                        return
                    assert op == "run" and memory[0x8020] == 0x1000
                    return dict(reason="invocation_complete", invocation=dict(buffers=[dict(address="0x1000")]))

            guest = Guest()
            slot = current.CurrentTest(256, 32, w, source, base, 4096, 16).locate(guest)
            params.call(guest, "test", "0x40", [], [], current_test=slot)
            self.assertEqual(memory[0x8020], 0)
            outputs = [{"address": "0x1000"}]
            address = slot.attach(guest)
            with self.assertRaisesRegex(ValueError, "already has"):
                slot.attach(guest)
            memory[0x8020] = 0x6000
            with self.assertRaisesRegex(ValueError, "replaced"):
                slot.detach(guest, address, outputs)
            self.assertEqual(memory[0x8020], 0x6000)
            memory[0x8020] = 0  # cleared in the guest by kunit_cleanup
            slot.detach(guest, address, outputs)
            with self.assertRaisesRegex(ValueError, "moved"):
                slot.detach(guest, address, [{"address": "0x2000"}])
            if source != "sp_el0":
                memory[0x5010] += w
                with self.assertRaisesRegex(ValueError, "changed the current task"):
                    slot.attach(guest)
            invocation.clear()
            with self.assertRaisesRegex(ValueError, "invocation buffer addresses"):
                slot.attach(guest)

    def test_fixture_must_be_local_and_explicit(self):
        m = self.module(init=True)
        with self.assertRaisesRegex(ValueError, "--with-fixture"):
            isolated.prepare(m, None, None, "sample")
        with self.assertRaisesRegex(ValueError, "per-test"):
            isolated.prepare(self.module(), None, None, "sample", with_fixture=True)
        with self.assertRaisesRegex(ValueError, "suite or parameter"):
            isolated.prepare(Module("x86"), None, None, "sample", with_fixture=True)
        m.types["kunit"]["members"][-1]["type"] = "char *"
        with self.assertRaisesRegex(ValueError, "kunit.priv"):
            isolated.prepare(m, None, None, "sample", with_fixture=True)
        m = self.module(exit_hook=True)
        m.relocations[-1].update(symbol="shared_generator", symbol_type=0, symbol_section="", addend=0)
        del m.relocations[-1]["symbol_value"]
        with self.assertRaisesRegex(ValueError, "local KUnit fixture"):
            isolated.prepare(m, None, None, "sample", with_fixture=True)

    def fixture_run(self, arch, *, ret=0, init=True, exit_hook=True, error=None):
        m = self.module(arch, init=init, exit_hook=exit_hook)
        case = isolated.prepare(m, None, "demo", "sample", with_fixture=True)
        guest = ArrayGuest()
        guest.symbols.update(prepare="0x10", execute="0x20", tear_down="0x30")
        trace = []
        w = m.width
        status = case.fields["status"]["offset"]
        priv = case.fields["priv"]["offset"]
        token = (0x4000).to_bytes(w, "little")

        def callback(guest, abi, entry, args, inputs):
            self.assertEqual((abi, args), (params.ABIS[arch], [{"buffer": 0}]))
            self.assertEqual(bool(inputs[0]["pointers"]), not trace)
            trace.append(entry)
            outputs = self.outputs(inputs, w)
            data = bytearray.fromhex(outputs[0]["bytes_hex"])
            self.assertEqual(data[priv:priv + w], bytes(w) if len(trace) == 1 else token)
            if entry == "0x30":
                self.assertEqual(struct.unpack_from("<I", data, status)[0], 4 if ret else 3)
                data[priv:priv + w] = bytes(w)
                if error == "clear":
                    struct.pack_into("<I", data, status, 3)
            else:
                data[priv:priv + w] = token
            if entry == "0x10" and error == "name":
                data[0] ^= 1
            if entry == "0x20" and error == "moved":
                outputs[1]["address"] = "0x4000"
            outputs[0]["bytes_hex"] = data.hex()
            high = 0xcafe << 32 if w == 8 else 0
            return dict(buffers=outputs, value=hex(high | (ret & 0xffffffff)))

        with patch.object(isolated, "call", callback):
            report = isolated.run_case(guest, case)
        expected = (["0x10"] if init else []) + ([] if ret else ["0x20"]) + (["0x30"] if exit_hook else [])
        self.assertEqual(trace, expected)
        hooks = {}
        if init:
            hooks["init"] = "prepare"
        if exit_hook:
            hooks["exit"] = "tear_down"
        self.assertEqual(report["fixture"], hooks)
        self.assertEqual(report["calls"], int(not ret))
        row, = report["results"]
        self.assertIs(row["body_ran"], not ret)
        self.assertEqual(row.get("init_result"), ret if init else None)
        self.assertEqual(row["status"], "KUNIT_FAILURE" if ret else "KUNIT_SUCCESS")

    def test_fixture_preserves_priv_runs_exit_and_skips_body_on_init_error(self):
        for arch in ("x86", "x86_64", "aarch64"):
            with self.subTest(arch=arch):
                self.fixture_run(arch)
                self.fixture_run(arch, init=False)
                self.fixture_run(arch, exit_hook=False)
                self.fixture_run(arch, ret=-12)
                self.fixture_run(arch, ret=7, exit_hook=False)

    def test_fixture_validates_each_stage(self):
        for error, message in (("name", "init .*changed its context"),
                               ("clear", "exit .*cleared a failure"),
                               ("moved", "run_case .*buffer addresses")):
            with self.assertRaisesRegex(ValueError, message):
                self.fixture_run("aarch64", error=error, ret=-12 if error == "clear" else 0)

    def test_rejects_setup_and_inconsistent_context_metadata(self):
        for m in (Module("x86"), Module("aarch64", init=True)):
            with self.assertRaisesRegex(ValueError, "setup or teardown"):
                isolated.prepare(m, None, None, "sample")
        for key in ("lock", "resources", "name", "param_index"):
            m = self.module()
            next(f for f in m.types["kunit"]["members"] if f["name"] == key)["size"] += 1
            with self.assertRaises(ValueError):
                isolated.prepare(m, None, None, "sample")
        m = self.module()
        m.types["kunit_status"]["values"][1]["value"] = 3
        with self.assertRaisesRegex(ValueError, "status values"):
            isolated.prepare(m, None, None, "sample")

    def test_guest_fault_reports_callback_position_and_memory_access(self):
        class FaultGuest(ArrayGuest):
            def command(self, op, **args):
                if op == "run":
                    fault = dict(kind="unmapped_memory", pc="0x128", address="0x18",
                                 access="read", size="0x4")
                    return dict(reason="guest_failure", diagnostic="unmapped",
                                cpu=dict(cpu=dict(fault=fault)))
                return super().command(op, **args)

        guest = FaultGuest()
        guest.symbols["execute"] = "0x90"
        case = isolated.prepare(self.module(), None, None, "sample")
        msg = "guest_failure unmapped kind=unmapped_memory pc=0x128 access=read address=0x18 size=0x4"
        with self.assertRaisesRegex(ValueError, "demo.sample index=0 " + msg):
            isolated.run_case(guest, case)
        plan = (dict(arch=case.arch, generate_params="numbers"), None, {"values": 12})
        with self.assertRaisesRegex(ValueError, "numbers call 1 " + msg):
            params.probe(guest, plan)
        self.assertEqual(params.stop_detail({"reason": "instruction_limit"}), "instruction_limit")

    def test_resource_cleanup_requires_matching_provider_and_layout(self):
        for arch in ("x86", "x86_64", "aarch64"):
            helper = self.module(arch)
            width = helper.width
            case = isolated.prepare(self.module(arch), None, None, "sample")
            with self.assertRaisesRegex(ValueError, "provider"):
                isolated.prepare_resources(helper, None, case)
            helper.headers = {"linux_module": {"name": "kunit", "btf_kind": "standalone"}}
            with self.assertRaisesRegex(ValueError, "export"):
                isolated.prepare_resources(helper, None, case)
            helper.linux_module_imports = {"exports": [{"name": "kunit_cleanup"}]}
            helper.types["kunit_resource"] = dict(
                origin="btf", name="kunit_resource", kind="struct", defined=True, size=5 * width,
                members=[dict(name="node", kind="field", offset=width, bitOffset=8 * width,
                              size=2 * width, type="struct list_head")])
            plan = isolated.prepare_resources(helper, None, case)
            self.assertEqual(plan, isolated.ResourceLayout(5 * width, width))
            with self.assertRaisesRegex(ValueError, "disagree"):
                isolated.prepare_resources(helper, None, replace(case, size=case.size + width))
            changed = dict(case.fields, resources=dict(case.fields["resources"], size=width))
            with self.assertRaisesRegex(ValueError, "disagree"):
                isolated.prepare_resources(helper, None, replace(case, fields=changed))
            helper.types["kunit_resource"]["members"][0]["type"] = "void *"
            with self.assertRaisesRegex(ValueError, "node"):
                isolated.prepare_resources(helper, None, case)

    def resource_run(self, arch, code, error=None, *, init_error=False):
        module = self.module(arch, init=init_error)
        case = isolated.prepare(module, None, None, "sample", with_fixture=init_error)
        w = 4 if arch == "x86" else 8
        fmt = "<II" if w == 4 else "<QQ"
        head, first, last = 0x1000 + 2 * w, 0x4010, 0x4090
        nodes = {first: (last, head), last: (head, first)}
        if error == "cycle":
            nodes[last] = (first, first)
        if error == "backlink":
            nodes[last] = (head, head)
        if error == "outside":
            nodes[first] = (0x5000, head)

        class Guest:
            calls = 0

            def command(self, op, **args):
                if op == "lookup":
                    if args["symbol"] == "kunit_cleanup":
                        assert args["instance_id"] == "kunit"
                        return dict(found=error != "missing", address="0x200")
                    if init_error and args["symbol"] == "execute":
                        return dict(found=True, address="0x150")
                    return dict(found=True, address="0x100")
                if op == "read":
                    assert args["size"] == 2 * w
                    return dict(bytes_hex=struct.pack(fmt, *nodes[int(args["address"], 16)]).hex())
                assert op == "inspect"
                live = 2 if self.calls == 1 else int(self.calls == 2 and error == "leak")
                heap = dict(base="0x4000", size="0x1000", live=hex(live), allocated_bytes=hex(live * 128),
                            failed="0x0", allocations=hex(2 if self.calls else 0),
                            frees=hex(2 if self.calls == 2 else 0))
                return {"environment_report": {"heap": heap}}

        def invoke(guest, abi, entry, args, inputs):
            self.assertEqual(args, [{"buffer": 0}])
            guest.calls += 1
            outputs = self.outputs(inputs, w)
            data = bytearray.fromhex(outputs[0]["bytes_hex"])
            if guest.calls == 1:
                self.assertEqual(entry, "0x100")
                struct.pack_into("<I", data, 4 * w + 4, code)
                struct.pack_into(fmt, data, 2 * w, first, first if error == "tail" else last)
            else:
                self.assertEqual(entry, "0x200")
                self.assertEqual(struct.unpack_from(fmt, data, 2 * w), (first, last))
                if error != "attached":
                    struct.pack_into(fmt, data, 2 * w, head, head)
                if error == "status":
                    struct.pack_into("<I", data, 4 * w + 4, 3)
                if error == "moved":
                    outputs[0]["address"] = "0x800"
            outputs[0]["bytes_hex"] = data.hex()
            return {"buffers": outputs, "value": "0xfffffff4" if init_error else "0x0"}

        with patch.object(isolated, "call", invoke):
            return isolated.run_case(Guest(), case, resources=isolated.ResourceLayout(5 * w, w))

    def test_init_error_still_releases_attached_resources(self):
        result = self.resource_run("x86", 3, init_error=True)
        self.assertEqual(result["calls"], 0)
        self.assertEqual(result["results"], [
            dict(index=0, status="KUNIT_FAILURE", init_result=-12, body_ran=False,
                 cleanup=dict(resources=2, live_before=2, allocations=2, frees=2, failed=0))])

    def test_cleanup_checks_both_links_and_retains_each_status(self):
        for arch in ("x86", "x86_64", "aarch64"):
            for code, label in enumerate(("SUCCESS", "FAILURE", "SKIPPED"), 3):
                with self.subTest(arch=arch, code=code):
                    row, = self.resource_run(arch, code)["results"]
                    self.assertEqual(row["status"], "KUNIT_" + label)
                    self.assertEqual(row["cleanup"], dict(resources=2, live_before=2, allocations=2,
                                                         frees=2, failed=0))

    def test_cleanup_rejects_bad_lists_leaks_or_a_changed_status(self):
        for error, reason in (("cycle", "invalid"), ("backlink", "backlink"), ("tail", "tail"),
                              ("outside", "outside"), ("missing", "missing"), ("moved", "address"),
                              ("attached", "attached"), ("leak", "live"), ("status", "outcome")):
            with self.subTest(error=error), self.assertRaisesRegex(ValueError, reason):
                self.resource_run("aarch64", 4, error)

    def test_unknown_status_and_mutations_are_never_success(self):
        case = isolated.prepare(self.module(), None, None, "sample")
        inputs = isolated._contexts(case, 0, 0, None)
        for offset, data in ((16, b"\0"), (36, b"\x77"), (44, b"x" * 256)):
            outputs = self.outputs(inputs, 8)
            after = bytearray.fromhex(outputs[0]["bytes_hex"])
            after[offset:offset + len(data)] = data
            outputs[0]["bytes_hex"] = after.hex()
            with self.assertRaises(ValueError):
                isolated._outcome(case, inputs, outputs)
        with self.assertRaisesRegex(ValueError, "no parameter array"):
            isolated.run_case(None, case, array="values")


if __name__ == "__main__":
    unittest.main()

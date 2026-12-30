"""Exercise static KUnit discovery without an emulator or a kernel build."""
from contextlib import redirect_stderr, redirect_stdout
import io
import json
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import list_linux_kunit as kunit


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


if __name__ == "__main__":
    unittest.main()

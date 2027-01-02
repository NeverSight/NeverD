#!/usr/bin/env python3
"""Run migrated commands through one real CLI, including from a relocated package."""

import base64
import hashlib
import json
from pathlib import Path
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest


CLI = Path(sys.argv.pop(1)).resolve()
FIXTURES = Path(__file__).resolve().parents[3] / "unittests"
CIL = FIXTURES / "Inputs/cil"
OBJECT = FIXTURES / "types/fixtures/dwarf_types.clang.o"
ELF = FIXTURES / "Inputs/source-patch/neverc-linux/x64/original-callback.elf"

# Two exported functions, add and sub, sharing one type.
MODULE = bytes.fromhex(
    "0061736d01000000 01070160027f7f017f 0303020000 "
    "070d02036164640000037375620001 0a11020700200020016a0b0700200020016b0b"
)


class UnifiedCLI(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory(prefix="neverd cli ")
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.output = self.root / "out file"

    def cli(self, *args, status=0):
        proc = subprocess.run([str(CLI), *map(str, args)], cwd=self.root,
                              capture_output=True, timeout=45, text=True, encoding="utf-8")
        self.assertIn(proc.returncode, status if isinstance(status, tuple) else (status,),
                      f"{args}: {proc.stderr[:1000]} {proc.stdout[:300]}")
        return proc

    def test_stack_offset_names_use_the_displayed_frame_slots(self):
        image = self.root / "sum.bin"
        # int total = 0; while (n > 0) total += n--; return total;
        # The saved base pointer occupies the first eight bytes below entry SP.
        image.write_bytes(bytes.fromhex(
            "55 4889e5 897dfc c745f800000000 eb0a 8b45fc 0145f8 836dfc01 "
            "837dfc00 7ff0 8b45f8 5d c3"))
        args = ("decompile", image, "--loader=binary", "--processor=x86_64",
                "--platform=sysv", "--load-base=0x1000", "--func=0x1000")
        before = self.cli(*args).stdout
        page, = json.loads(self.cli(*args, "--json").stdout)["pages"]
        slots = {v["name"]: v["stack_offset"] for v in page["source_variables"]
                 if "stack_offset" in v}
        self.assertEqual((slots["var_mC"], slots["var_m10"]), (-12, -16))
        self.assertIn("var_mC", before)
        self.assertIn("var_m10", before)
        option = "--stack-offset-names"
        expected = before.replace("var_mC", "local_C").replace("var_m10", "local_10")
        self.assertEqual(self.cli(*args, option).stdout, expected)
        self.cli(*args, option, "--stack-layout", "-o", self.output)
        self.assertEqual(self.output.read_text(), expected)
        # The paged source route uses its own inventory. The LLVM route
        # may have eliminated both slots.
        for route in ("--symbolic-simplify", "--llvm"):
            plain = self.cli(*args, route).stdout
            named = self.cli(*args, route, option).stdout
            self.assertEqual(named, plain.replace("var_mC", "local_C")
                                         .replace("var_m10", "local_10"))
        self.assertEqual(self.cli(*args).stdout, before)
        for conflict in ("--json", "--exact", "--callees", "--stack-frame-info",
                         "--no-opt", "--stack-frame=unused"):
            self.assertIn(option, self.cli(*args, option, conflict, status=1).stderr)
        self.assertIn(option, self.cli(*args[:-1], option, status=1).stderr)

    def test_inline_asm_is_a_read_only_function_view(self):
        image = self.root / "add7.bin"
        image.write_bytes(bytes.fromhex("89f883c007c3"))
        args = ("decompile", image, "--loader=binary", "--processor=x86_64",
                "--platform=sysv", "--load-base=0x1000")
        view = (*args, "--inline-asm", "--func=0x1000")
        before = self.cli(*args, "--func=0x1000").stdout
        self.assertIn("return ", before)
        text = self.cli(*view).stdout
        self.assertTrue(text.startswith("__declspec(naked) "), text)
        self.assertNotIn("naked", before)
        self.assertIn("__asm {\n        mov eax, edi\n        add eax, 7\n        ret", text)
        self.assertNotIn("return ", text)
        self.assertEqual(self.cli(*view, "--language=source", "-o", "-").stdout, text)
        self.assertEqual(self.cli(*args, "--inline-asm", "--max-func=1").stdout, text)
        self.cli(*view, "--asm-syntax=att", "-o", self.output)
        self.assertTrue(self.output.read_text().startswith("__attribute__((naked)) "))
        self.assertIn("movl %edi, %eax", self.output.read_text())
        page, = json.loads(self.cli(*view, "--json").stdout)["pages"]
        self.assertEqual((page["representation"], page["text"]), ("asm", text))
        self.assertEqual([int(a, 16) for row in page["rows"] for a in row["addresses"]],
                         [0x1000, 0x1002, 0x1005])
        self.assertEqual(self.cli(*args, "--func=0x1000").stdout, before)

        image.write_bytes(bytes.fromhex("89f00f0cb82a000000c3"))
        page, = json.loads(self.cli(*view, "--language=c", "--json").stdout)["pages"]
        self.assertEqual(page["representation"], "asm-c")
        self.assertTrue(page["partial"])
        self.assertIn(".byte 0x0f", page["text"])
        self.assertNotIn("0x2a", page["text"])

    def test_inline_asm_names_only_local_branch_operands(self):
        image = self.root / "branch.bin"
        # The MOV and JE contain the same number. Only the jump is a reference.
        image.write_bytes(bytes.fromhex("b80b100000 85ff 7402 ffc0 c3"))
        args = ("decompile", image, "--loader=binary", "--processor=x86_64",
                "--platform=sysv", "--load-base=0x1000", "--func=0x1000", "--inline-asm")
        text = self.cli(*args).stdout
        self.assertIn("mov eax, 0x100b", text)
        self.assertIn("je loc_100B\n        inc eax\n    loc_100B:\n        ret", text)
        self.assertEqual(text.count("loc_100B:"), 1)
        page, = json.loads(self.cli(*args, "--json").stdout)["pages"]
        self.assertEqual(text, page["text"])
        label, = [row for row in page["rows"] if row["kind"] == "label"]
        self.assertEqual(label["label"], "loc_100B")
        self.assertEqual(label["label_address"], "0x100B")
        self.assertEqual(label["addresses"], [])
        self.assertEqual([a for row in page["rows"] for a in row["addresses"]],
                         ["0x1000", "0x1005", "0x1007", "0x1009", "0x100B"])
        self.cli(*args, "--asm-syntax=att", "--language=c", "-o", self.output)
        att = self.output.read_text()
        self.assertIn("je .Lloc_100B", att)
        self.assertIn('".Lloc_100B:\\n\\t"', att)

    def test_inline_asm_does_not_name_an_overlapping_decode(self):
        # The second arm also decodes RET at 0x1005, inside MOV's immediate.
        # There is no unambiguous place to put a label in the linear text.
        for tail in ("c3", "0f0c"):
            image = self.root / (tail + ".bin")
            image.write_bytes(bytes.fromhex("85ff 7401 b8c3909090 " + tail))
            page, = json.loads(self.cli(
                "decompile", image, "--loader=binary", "--processor=x86_64",
                "--load-base=0x1000", "--func=0x1000", "--inline-asm", "--json"
            ).stdout)["pages"]
            self.assertEqual(bool(page.get("partial")), tail == "0f0c")
            self.assertIn("je 0x1005", page["text"])
            self.assertNotIn("loc_", page["text"])
            self.assertIn("0x1005", [a for row in page["rows"] for a in row["addresses"]])

    def test_inline_asm_excludes_predicated_memory_guards(self):
        image = self.root / "arm.bin"
        # STRNE's post-increment equals the address after it. The lifter's
        # conditional skip is not an encoded branch, even in a partial view.
        for tail in ("1eff2fe1", "ffffffff"):
            image.write_bytes(bytes.fromhex("000050e3 08208114 010080e2 " + tail))
            page, = json.loads(self.cli(
                "decompile", image, "--loader=binary", "--processor=arm", "--load-base=0x0",
                "--arm-function-mode=0x0:arm", "--func=0x0", "--inline-asm", "--json"
            ).stdout)["pages"]
            self.assertEqual(bool(page.get("partial")), tail == "ffffffff")
            self.assertIn("strne r2, [r1], #8", page["text"])
            self.assertNotIn("loc_", page["text"])

    def test_inline_asm_keeps_mips_delay_slots(self):
        image = self.root / "branch-likely.elf"
        # Little-endian MIPS32r2. BEQL guards its delay slot, not the
        # following ordinary ADDIU. Its real branch still targets JR.
        body = struct.pack("<5I", 0x50800002, 0x24820003, 0x24420007, 0x03E00008, 0x24420002)
        header = struct.pack("<16sHHIIIIIHHHHHH", b"\x7fELF\x01\x01\x01", 2, 8, 1,
                             0x10054, 52, 0, 0x70001001, 52, 32, 1, 40, 0, 0)
        size = len(header) + 32 + len(body)
        segment = struct.pack("<8I", 1, 0, 0x10000, 0x10000, size, size, 5, 4096)
        image.write_bytes(header + segment + body)
        page, = json.loads(self.cli("decompile", image, "--func=0x10054",
                                    "--inline-asm", "--json").stdout)["pages"]
        self.assertIn("beqzl $a0, .Lloc_10060", page["text"])
        self.assertEqual(page["text"].count("addiu "), 3)
        self.assertEqual([row["line"] for row in page["rows"] if row.get("label")], [2, 5])
        self.assertEqual([a for row in page["rows"] for a in row["addresses"]],
                         ["0x10054", "0x10058", "0x1005C", "0x10060", "0x10064"])

    def test_inline_asm_keeps_page_and_function_boundaries(self):
        image = self.root / "long.bin"
        # Branch over 2050 NOPs to a return on the next output page.
        image.write_bytes(bytes.fromhex("85ff 0f84 02080000") + b"\x90" * 2050 + b"\xc3")
        view = ("decompile", image, "--loader=binary", "--processor=x86_64",
                "--platform=sysv", "--load-base=0x1000", "--inline-asm", "--func=0x1000")
        pages = json.loads(self.cli(*view, "--json").stdout)["pages"]
        self.assertGreater(len(pages), 1)
        self.assertEqual(pages[0]["next_offset"], pages[1]["offset"])
        self.assertTrue(pages[-1]["complete"])
        self.assertIn("je loc_180A", pages[0]["text"])
        self.assertIn("loc_180A:", pages[-1]["text"])
        text = "".join(p["text"] for p in pages)
        self.assertEqual(text.count("nop"), 2050)
        self.assertEqual(text, self.cli(*view).stdout)

        program = self.root / "hello"
        shutil.copyfile(ELF, program)
        batch = ("decompile", program, "--inline-asm", "--max-func=3")
        self.cli(*batch, "--json", "-o", self.output)
        saved = self.output.read_bytes()
        pages = json.loads(saved)["pages"]
        self.assertEqual(len({p["address"] for p in pages}), 3)
        self.assertEqual(self.cli(*batch).stdout, "".join(p["text"] for p in pages))
        self.cli(*batch, "--func=main", "-o", self.output, status=1)
        self.assertEqual(self.output.read_bytes(), saved)

    def test_inline_asm_does_not_silently_fall_back(self):
        image = self.root / "ret.bin"
        image.write_bytes(bytes.fromhex("c3"))
        args = ("decompile", image, "--loader=binary", "--processor=x86_64",
                "--load-base=0x1000", "--func=0x1000")
        for option in ("--llvm", "--stack-layout", "--check-all", "--callees",
                       "--symbolic-simplify", "--asm-syntax=bogus", "--language=solidity"):
            with self.subTest(option=option):
                result = self.cli(*args, "--inline-asm", option, status=1)
                self.assertIn("--inline-asm", result.stderr)
                self.assertNotIn("__asm", result.stdout)
        self.assertIn("--inline-asm", self.cli(*args, "--asm-syntax=att", status=1).stderr)
        contract = self.root / "contract.evm"
        contract.write_text("6001600055")
        error = self.cli("decompile", contract, "--inline-asm", "--func=0x0", status=1)
        self.assertIn("native", error.stderr)

    def test_command_help_and_option_isolation(self):
        commands = {
            "decompile": ["--inline-asm", "--asm-syntax"],
            "wasm": ["--inventory", "--function", "--inspect", "--infer-fields", "--json"],
            "cil": ["--reference", "--json"],
            "bytecode": ["--profile", "--functions", "--llvm", "--check", "--json"],
            "bytecode-observe": ["--annotate-c"],
            "sigmaker": ["--verify", "--machine", "--references"],
            "bench": ["--decode-only", "--out-dir", "--max-func"],
            "emulate": ["--options-file", "--profile"],
        }
        top = self.cli("--help").stdout
        for command, flags in commands.items():
            with self.subTest(command=command):
                self.assertRegex(top, rf"(?m)^\s*{command}\s+-")
                help_text = self.cli(command, "--help").stdout
                for flag in flags:
                    self.assertIn(flag, help_text)
        self.assertNotIn("--options-file", self.cli("bytecode", "--help").stdout)
        self.assertNotIn("--verify", self.cli("wasm", "--help").stdout)
        self.assertNotIn("--annotate-c", self.cli("cil", "--help").stdout)
        self.assertNotIn("--inline-asm", self.cli("fast-decompile", "--help").stdout)
        self.assertIn("usage: neverd bytecode-observe",
                      self.cli("bytecode-observe", status=2).stderr)

    def test_top_level_help_hides_llvm_options(self):
        for flag in ("--help", "-h", "--help-list"):
            with self.subTest(flag=flag):
                text = self.cli(flag).stdout
                self.assertRegex(text, r"(?m)^\s*decompile\s+-")
                self.assertIn("--check-update", text)
                self.assertIn("--channel", text)
                self.assertIn("--version", text)
                self.assertIn("--help", text)
                self.assertNotIn("--unroll-threshold", text)
                self.assertNotIn("--ir2vec-arg-weight", text)
                self.assertNotIn("--abort-on-max-devirt-iterations-reached", text)
        for flag in ("--help-hidden", "--help-list-hidden"):
            with self.subTest(flag=flag):
                text = self.cli(flag).stdout
                self.assertIn("--check-update", text)
                self.assertIn("--abort-on-max-devirt-iterations-reached", text)
        subcommand = self.cli("decompile", "--help").stdout
        self.assertIn("--inline-asm", subcommand)
        update = self.cli("update", "--help").stdout
        self.assertIn("--channel", update)

    def bundled_examples(self):
        bundle = CLI.parent / "skills/neverd-cli"
        self.assertTrue((bundle / "SKILL.md").is_file())
        for document in bundle.rglob("*.md"):
            content = document.read_text(encoding="utf-8")
            for block in re.findall(r"(?ms)^```(?:sh|bash|shell)\n(.*?)^```$", content):
                for line in block.splitlines():
                    words = shlex.split(line, comments=True)
                    if words:
                        self.assertEqual(words[0], "neverd", f"{document.name}: {line}")
                        yield tuple(words[1:])

    def example(self, *args, status=0):
        # Run trusted fixture arguments, never a command read from Markdown.
        self.assertTrue(args in self.bundled_examples(), f"Missing staged example: {args}")

        def inputs():
            return {p: p.read_bytes() if p.is_file() else None for p in self.root.rglob("*")}

        before = inputs()
        proc = self.cli(*args, status=status)
        self.assertEqual(inputs(), before, f"Read-only example changed the input tree: {args}")
        return proc

    def test_bundled_examples_use_installed_commands_and_flags(self):
        top = self.cli("--help").stdout
        commands = set(re.findall(r"(?m)^\s*([a-z][a-z0-9-]*)\s+- ", top))
        flags = {}
        # Even a metadata query can persist a loader choice beside the input.
        writes = {"-o", "--save", "--extract", "--download-symbols", "--loader",
                  "--cache-image", "--archive-member", "--macho-slice", "--hybrid-view"}
        for command, *args in self.bundled_examples():
            with self.subTest(command=command, args=args):
                if command not in flags:
                    self.assertIn(command, commands)
                    usage = self.cli(command, "--help").stdout
                    flags[command] = set(re.findall(r"(?m)^\s*(-{1,2}[\w-]+)", usage))
                for arg in args:
                    if arg.startswith("-") and arg != "-":
                        option = arg.partition("=")[0]
                        self.assertIn(option, flags[command])
                        self.assertNotIn(option, writes)
        self.assertTrue({"wasm", "cil", "bytecode", "web"} <= flags.keys())

    def test_bundled_native_pages_and_function_selection(self):
        # Some releases serialize an input error without a nonzero exit.
        missing = self.example("identify", "./hello", "--json", status=(0, 1))
        self.assertTrue(json.loads(missing.stdout)["error"])
        shutil.copyfile(ELF, self.root / "hello")
        candidates = json.loads(self.example("identify", "./hello", "--json").stdout)
        first = next(r for r in candidates["rows"] if r["loadable"] and not r["by_name"])
        self.assertEqual(first["loader"], "elf")
        page = json.loads(self.example("objdump", "./hello", "--sections", "--limit=2",
                                       "--offset=0", "--json").stdout)
        self.assertEqual((page["table"], page["offset"], len(page["rows"])), ("sections", 0, 2))
        self.assertGreater(page["total"], len(page["rows"]))
        functions = json.loads(self.example("funcs", "./hello", "--json").stdout)
        main = next(f for f in functions if f["name"] == "main")
        listing = json.loads(self.example("decompile", "./hello", "--func=main", "--json").stdout)
        self.assertEqual([p["address"] for p in listing["pages"]], [main["addr"]])
        self.assertTrue(listing["pages"][0]["text"])
        source = json.loads(self.example("decompile", "./hello", "--func=main",
                                         "--language=source", "--json").stdout)
        view = source["pages"][0]
        self.assertEqual((view["address"], view["representation"], view["dialect"]),
                         (main["addr"], "source", "cpp"))
        asm = json.loads(self.example("decompile", "./hello", "--func=main",
                                      "--inline-asm", "--json").stdout)["pages"][0]
        self.assertEqual((asm["address"], asm["representation"], asm["dialect"]),
                         (main["addr"], "asm-att", "cpp"))
        self.assertIn("__asm__ volatile(", asm["text"])

    def test_bundled_jar_view_uses_selected_method(self):
        fixtures = json.loads((FIXTURES / "jvm/fixtures/jars.json").read_bytes())
        jar = next(row for row in fixtures["fixtures"] if row["id"] == "multi")
        (self.root / "library.jar").write_bytes(base64.b64decode(jar["bytes"]))
        report = json.loads(self.example("java", "./library.jar", "--inventory", "--release=17").stdout)
        selected = next(c for c in report["components"] if c["kind"] == "class" and c["selected"])
        self.assertEqual((report["evidence"]["runtime_release"], selected["release"]), (17, 11))
        view = json.loads(self.example("java", "./library.jar", "--release=17", "--class=Sample",
                                       "--method=arithmetic(II)I", "--view=bytecode").stdout)
        self.assertEqual(view["class"], selected["inventory"]["class"])
        self.assertEqual((view["name"], view["descriptor"]), ("arithmetic", "(II)I"))
        self.assertIn((view["name"], view["descriptor"]),
                      [(m["name"], m["descriptor"]) for m in selected["methods"]])
        self.assertTrue(view["view"])

    def test_bundled_python_function_stays_in_selected_component(self):
        fixtures = json.loads((FIXTURES / "python/fixtures/artifacts.json").read_bytes())
        package = next(row for row in fixtures["fixtures"] if row["name"] == "owned.pkg")
        (self.root / "owned.pkg").write_bytes(base64.b64decode(package["data"]))
        entry = json.loads(self.example("python", "./owned.pkg", "--json").stdout)
        module = next(c for c in entry["components"] if c["name"] == "owned.child")
        self.assertEqual((module["id"], module["status"]), (3, "available"))
        selected = json.loads(self.example("python", "./owned.pkg", "--component=3", "--json").stdout)
        child = next(f for f in selected["functions"] if f["id"] == 1)
        other = next(f for f in entry["functions"] if f["id"] == 1)
        self.assertEqual(child["component"], module["id"])
        self.assertNotEqual(child["source"], other["source"])
        text = self.example("python", "./owned.pkg", "--component=3", "--function=1").stdout
        self.assertEqual(text.strip(), child["source"].strip())

    def test_bundled_lua_prototype_uses_report_id(self):
        fixtures = json.loads((FIXTURES / "lua/fixtures/dumps.json").read_bytes())
        dump = next(row for row in fixtures["fixtures"] if row["id"] == "5.1.5/capture/debug")
        (self.root / "module.luac").write_bytes(base64.b64decode(dump["bytes"]))
        report = json.loads(self.example("lua", "./module.luac", "--json").stdout)
        prototype = next(f for f in report["functions"] if f["id"] == 1)
        self.assertNotEqual(prototype["id"], report["root"])
        text = self.example("lua", "./module.luac", "--prototype=1").stdout
        self.assertEqual(text.strip(), prototype["source"].strip())

    def test_bundled_web_inline_selection_after_external_script(self):
        caps = self.example("web", "capabilities", status=(0, 1))
        report = json.loads(caps.stdout)
        if caps.returncode:
            self.assertEqual(report["error"]["code"], "capability_unavailable")
            return
        (self.root / "index.html").write_text(
            '<script src="./external.js"></script>'
            '<script type="module">import "./colors.mjs"; export const n=2</script>', encoding="utf-8")
        inventory = self.example("web", "html", "./index.html", "0")
        pages = [json.loads(line) for line in inventory.stdout.splitlines()]
        scripts = [(p["offset"] + i, item["has_src"]) for p in pages
                   if p.get("record_kind") == "scripts" for i, item in enumerate(p["items"])]
        self.assertEqual(scripts, [(0, True), (1, False)])
        refused = self.cli("web", "html-source", "./index.html", "0", "0", status=1)
        self.assertIn("html_source_unavailable", refused.stderr)
        if any(a["kind"] == "javascript_syntax_inventory" for a in report["analysis"]):
            result = self.example("web", "html-source", "./index.html", "0", "1")
            records = [json.loads(line) for line in result.stdout.splitlines()]
            self.assertTrue(all(row["status"] == "ok" for row in records))
            self.assertTrue(any(row.get("parse_status") == "parsed" and
                                row.get("source_type") == "module" for row in records))
            modules = self.example("web", "html-modules", "./index.html", "0", "1")
            records = [json.loads(line) for line in modules.stdout.splitlines()]
            requests = next(row for row in records if row.get("record_kind") == "requests")
            self.assertEqual((requests["request_count"], requests["import_count"]), (1, 0))
            self.assertEqual(requests["items"][0]["kind"], "esm_import")
            self.assertFalse(requests["items"][0]["runtime_target_verified"])

    def test_wasm_inventory_selection_and_output(self):
        module = self.root / "math.wasm"
        module.write_bytes(MODULE)
        inventory = json.loads(self.cli("wasm", module, "--inventory").stdout)
        self.assertNotIn("source", inventory)
        self.assertEqual([(f["index"], f["name"]) for f in inventory["functions"]],
                         [(0, "add"), (1, "sub")])
        report = json.loads(self.cli("wasm", module, "--json", "--function=add").stdout)
        self.assertTrue(report["ok"])
        self.assertFalse(report["functions"][1]["selected"])
        self.assertIn("int32_t add(", report["source"])
        self.assertNotIn("int32_t sub(", report["source"])
        whole = self.cli("wasm", module, "-o", "-").stdout
        self.assertIn("int32_t sub(", whole)
        self.assertEqual(self.cli("wasm", module, "--function", "add",
                                  "--function", "1", "-o", self.output).stdout, "")
        self.assertEqual(self.output.read_text(), whole)
        for flags in [("--function", "absent"), ("--function", "0", "--inventory")]:
            self.cli("wasm", module, *flags, "-o", self.output, status=1)
            self.assertEqual(self.output.read_text(), whole)

    def test_wasm_inspection_uses_module_indices_and_json(self):
        module = self.root / "two.wasm"
        module.write_bytes(MODULE)
        query = json.dumps({"part": "flow", "function_index": 0})
        report = json.loads(self.cli("wasm", module, "--inspect", query).stdout)
        self.assertTrue(report["analysis_complete"])
        self.assertEqual(report["items"][-1]["origin"]["opcode"], "i32.add")
        self.assertEqual([v["origin"]["parameter"] for v in report["items"]
                          if v["kind"] == "operand"], [0, 1])
        for invalid in [(query, "--inventory"), (query, "--function=add"), ("{",),
                        (query, "--infer-fields"), ("null",),
                        ('{"part":"path","function_index":0}',)]:
            self.cli("wasm", module, "--inspect", *invalid, status=1)
        self.cli("wasm", module, "--inventory", "--infer-fields", status=1)
        # Arithmetic alone does not establish an object layout.
        self.assertEqual(self.cli("wasm", module, "--infer-fields").stdout,
                         self.cli("wasm", module).stdout)

    def test_wasm_partial_keeps_reason_and_valid_function(self):
        module = self.root / "partial.wasm"
        module.write_bytes(MODULE[:-2] + b"\xff\x0b")
        report = json.loads(self.cli("wasm", module, "--json").stdout)
        self.assertTrue(report["ok"])
        refusal = report["functions"][1]["refusal"]
        self.assertTrue(refusal)
        text = self.cli("wasm", module).stdout
        self.assertIn("neverd.not-decompiled: sub (function 1, code at file offset", text)
        self.assertIn(refusal, text)
        self.assertIn("int32_t add(", text)
        self.assertNotIn("int32_t sub(", text)

    def test_cil_partial_and_reference_directories(self):
        methods = CIL / "Methods.dll"
        text = self.cli("cil", methods).stdout
        self.assertIn("int32_t L__Add(", text)
        self.assertIn("neverd.not-decompiled: L__Guarded (L::Guarded, token 0x06", text)
        refs = CIL / "references"
        assembly = refs / "Uses.dll"
        report = json.loads(self.cli("cil", assembly, "--json").stdout)
        up = next(m for m in report["methods"] if m["full_name"] == "U::Up")
        self.assertTrue(up["has_body"])
        self.assertIn("another assembly", up["refusal"])
        self.cli("cil", assembly, "--reference", self.root, "--reference", refs,
                 "--json", "-o", self.output)
        resolved = json.loads(self.output.read_bytes())
        self.assertIn("uint8_t U__Up(uint8_t a0)", resolved["source"])
        self.assertNotIn("refusal", next(m for m in resolved["methods"]
                                         if m["token"] == up["token"]))

    def test_bytecode_check_source_and_observations(self):
        code = self.root / "input.bin"
        code.write_bytes(b"\xe7")
        profile = self.root / "profile.json"
        profile.write_text(json.dumps({
            "version": 1, "register_bytes": 8, "byte_order": "little",
            "encodings": [{"size": 1, "match": [{"offset": 0, "value": 231}],
                           "operations": [{"op": "RETURN", "inputs": []}]}],
        }))
        ranges = self.root / "ranges.json"
        ranges.write_text('[{"entry":0,"end":1,"name":"example"}]')
        inputs = self.root / "inputs.json"
        inputs.write_text("{}")
        args = ("bytecode", code, "--profile", profile, "--functions", ranges)
        self.assertEqual(self.cli(*args, "--check").stdout, "")
        checked = json.loads(self.cli(*args, "--check", "--json").stdout)
        self.assertEqual(checked["decoded_bytes"], 1)
        self.assertEqual(checked["scope"], "cfg")
        self.assertEqual(checked["source"], "")
        self.assertIn("example(", self.cli(*args).stdout)
        self.cli(*args, "--llvm", "--json", "-o", self.output)
        self.assertIn("example(", json.loads(self.output.read_bytes())["source"])
        report = self.root / "observations.json"
        self.cli("bytecode-observe", code, profile, ranges, inputs, report)
        observations = json.loads(report.read_bytes())
        self.assertEqual(observations["input_sha256"], hashlib.sha256(code.read_bytes()).hexdigest())
        self.assertEqual(observations["functions"][0]["name"], "example")
        self.cli("bytecode-observe", "--annotate-c", code, report, status=2)

    def test_sigmaker_generates_and_verifies_the_same_patterns(self):
        args = ("sigmaker", OBJECT, "--machine", "x64", "--tail", "65535")
        generated = self.cli(*args, "--name=sample", "-o", self.output)
        self.assertIn("sample:", generated.stdout)
        self.assertIn("signatures", generated.stdout)
        self.assertIn("use", self.output.read_text())
        self.assertRegex(self.cli("sigmaker", "--verify", self.output).stdout, r": [1-9]\d* modules")
        self.assertEqual(self.cli(*args, "-o", "-").stdout, self.output.read_text())
        self.cli("sigmaker", "--verify", "missing.pat", status=1)

    def test_bench_writes_named_reports_including_relative_input(self):
        shutil.copyfile(ELF, self.root / "sample.elf")
        self.cli("bench", "sample.elf", "--decode-only", "-q")
        decode = json.loads((self.root / "sample.nd.decode.json").read_bytes())
        self.assertGreater(decode["exec_bytes"], 0)
        self.assertFalse((self.root / "sample.nd.bench.json").exists())
        out = self.root / "bench results"
        self.cli("bench", "sample.elf", "--max-func=1", "-q", "--out-dir", out)
        for suffix in ("bench", "imports", "strings", "decode"):
            json.loads((out / f"sample.nd.{suffix}.json").read_bytes())
        self.cli("bench", "sample.elf", "--decode-only", "--out-dir", "sample.elf", status=1)
        self.cli("bench", "sample.elf", "--max-func=2147483648", status=1)

    def test_rejected_input_keeps_previous_output_and_discards_temporary(self):
        bad = self.root / "invalid"
        bad.write_bytes(b"not an object")
        self.output.write_bytes(b"keep")
        for command in ("cil", "wasm", "sigmaker"):
            with self.subTest(command=command):
                self.cli(command, bad, "-o", self.output, status=1)
                self.assertEqual(self.output.read_bytes(), b"keep")
        # A late failure after the first object has already produced output.
        self.cli("sigmaker", OBJECT, bad, "-o", self.output, status=1)
        self.assertEqual(self.output.read_bytes(), b"keep")
        self.assertFalse(list(self.root.glob("*.tmp")))
        self.cli("cil", CIL / "Methods.dll", "-o", self.root / "missing" / "out", status=1)

    def test_cli_and_library_share_the_number_formats(self):
        # LLVM tells a number's format by the address of an object that both
        # the CLI and libneverd may define. With one on each side, the library
        # takes a 32-bit number for an 80-bit one and drops its sign and
        # exponent.
        code = struct.pack("<3I",
                           0xD2F00008,  # mov x8, #0x8000000000000000
                           0x9E220100,  # scvtf s0, x8
                           0xD65F03C0)  # ret
        base, start = 0x400000, 64 + 56
        header = b"\x7fELF\x02\x01\x01".ljust(16, b"\0") + struct.pack(
            "<HHIQQQIHHHHHH", 2, 183, 1, base + start, 64, 0, 0, 64, 56, 1, 0, 0, 0)
        size = start + len(code)
        segment = struct.pack("<IIQQQQQQ", 1, 5, 0, base, base, size, size, 0x1000)
        image = self.root / "scvtf.elf"
        image.write_bytes(header + segment + code)
        # The bits of -0x1p63f.
        self.assertIn("return 0xdf000000;", self.cli("fast-decompile", image).stdout)

    def test_process_request_validation_precedes_guest_execution(self):
        request = self.root / "options file.json"
        request.write_bytes(b"{}\x00junk")
        self.output.write_bytes(b"keep")
        args = ("emulate", "no-guest", "--profile=linux-elf64-v1",
                "--options-file", request, "-o", self.output)
        self.assertIn("embedded NUL", self.cli(*args, status=1).stderr)
        self.assertIn("--options-file", self.cli(*args, "--options={}", status=1).stderr)
        request.unlink()
        self.assertIn(request.name, self.cli(*args, status=1).stderr)
        self.assertEqual(self.output.read_bytes(), b"keep")


if __name__ == "__main__":
    unittest.main()

"""Opt-in Fast integration checks: see examples/fast-acceptance/README.md."""

from http.server import ThreadingHTTPServer
import json
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import threading
import unittest

sys.path.insert(
    0, str(Path(__file__).resolve().parents[1] / "examples" / "fast-acceptance")
)
sys.path.insert(1, str(Path(__file__).resolve().parent))
import expert_batch as batch
import prepare
import contract
import checker
import machine
import probes
import runner
import scalars


class FastAcceptance(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        scratch = tempfile.TemporaryDirectory(prefix="nd-accept-test-")
        cls.addClassCleanup(scratch.cleanup)
        cls.project = Path(scratch.name)
        cls.tools = {
            "nd": prepare.executable(os.environ.get("NEVERD_BIN", "neverd")),
            "guest": prepare.executable(
                os.environ.get("NEVERD_HARNESS_PYTHON", "neverd-harness-python")
            ),
            "cc": prepare.executable(os.environ.get("CC", "clang")),
            "ld": prepare.executable("ld.lld"),
        }
        prepare.install(cls.project, cls.tools)
        cls.reference = Path(prepare.fast.__file__).read_text()
        cls.chain = cls.project / "seed"
        cls.chain.mkdir()
        (cls.chain / contract.SCRIPT).write_text(cls.reference)
        cls.cases = {}
        for item, families in (
            ("word-copies", ("warehouse", "stocktake")),
            ("call-slots", ("packing",)),
        ):
            source = cls.project / item
            source.mkdir()
            images = [
                prepare.image((cls.tools, source, family, arch, "O1", 55 + n))
                for family in families
                for n, arch in enumerate(machine.TARGETS)
            ]
            job = dict(
                item=item,
                images=images,
                initial=contract.function(cls.reference, contract.ITEMS[item]),
            )
            contract.save(source / "job.json", job)
            out = source.with_name("clean-" + item)
            out.mkdir()
            cls.invoke("runner", source, cls.chain, out)
            cls.cases[item] = (source, out, job)

    @classmethod
    def invoke(cls, module, *paths, success=True):
        proc = subprocess.run(
            [sys.executable, "-I", "-B", cls.project / (module + ".py"), *paths],
            cwd=cls.project,
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            timeout=90,
        )
        if (proc.returncode == 0) != success:
            raise AssertionError(
                f"{module} exit {proc.returncode}: {proc.stderr[:500]}"
            )
        return proc.stdout if success else proc.stderr

    def test_all_targets_and_typed_probes(self):
        for item, (source, out, job) in self.cases.items():
            counts = json.loads(self.invoke("checker", source, out))
            expected = sum(len(d["entries"]) for d in job["images"])
            self.assertEqual(counts["functions"], expected)
            self.assertEqual(counts["machine"], expected * machine.TRIALS)
            self.assertEqual(counts["listings"], 10 * len(job["images"]))
            if item == "word-copies":
                self.assertEqual(
                    counts["types"],
                    len(job["images"])
                    + len(probes.BOUNDARY)
                    + len(probes.COPIES)
                    + len(probes.SNIPPETS),
                )
            else:
                self.assertEqual(counts["abi"], 10)

    def test_series_checks_new_machine_inputs_on_replay(self):
        batches = []
        nonce = prepare.make_batch(
            self.project,
            "first.json",
            {"word-copies": ("warehouse",)},
            self.tools,
            contract.Script(self.reference, self.reference),
            42,
            batches=batches,
        )
        self.assertEqual(nonce, 48)
        self.assertFalse((self.project / "first.json").exists())
        prepare.manifest(
            self.project, "series.json", batches, prepare.TASK, series=True
        )
        manifest = contract.load(self.project / "series.json")
        self.assertEqual(manifest["version"], 2)
        (stage,) = manifest["batches"]
        self.assertEqual(stage["id"], "first")
        (row,) = stage["items"]
        self.assertEqual(row["replay_checks"], row["checks"])
        source = self.project / row["input"]
        out = self.project / "first-outputs"
        out.mkdir()
        self.invoke("runner", source, self.chain, out)
        for args in ([], ["--replay"]):
            actual = json.loads(self.invoke("checker", source, out, *args))
            self.assertEqual(actual, row["checks"])
        for writes in (False, True):
            ordinary = list(machine.states(42, writes))
            extra = list(machine.states(42, writes, replay=True))
            self.assertEqual(len(extra), machine.TRIALS)
            self.assertEqual(extra, list(machine.states(42, writes, replay=True)))
            self.assertFalse(
                {tuple(a) for a, _ in ordinary} & {tuple(a) for a, _ in extra}
            )
            self.assertFalse({p for _, p in ordinary} & {p for _, p in extra})

    def test_original_record_calls_and_machine_returns(self):
        # Use the unchanged in-tree C fixture. Its aggregate constructor
        # returns the payload in the second register on all three targets.
        prepare.make_records(
            self.project,
            self.tools,
            contract.Script(self.reference, self.reference),
            703,
        )
        (item,) = contract.load(self.project / "records.json")["items"]
        self.assertEqual(item["proposal_guide"]["helpers"], [])
        source = self.project / item["input"]
        job = contract.load(source / "job.json")
        self.assertEqual({row["arch"] for row in job["images"]}, set(machine.TARGETS))
        out = self.project / "checked-records"
        out.mkdir()
        self.invoke("runner", source, self.chain, out)
        receipt = json.loads(self.invoke("checker", source, out))
        self.assertEqual(receipt, item["checks"])
        self.assertEqual(
            receipt, dict(types=6, listings=12, functions=18, machine=576, calls=576)
        )

    def test_scalar_dispatch_preserves_unwritten_result(self):
        source = self.project / "scalar"
        source.mkdir()
        with tempfile.TemporaryDirectory() as tmp:
            arch, name, path, image = scalars.dispatch_fixture(self.tools, Path(tmp))
            row = prepare.seal(
                self.tools,
                source,
                image,
                [name],
                name,
                arch,
                402,
                contract.digest(path.read_bytes()),
            )
        contract.save(
            source / "job.json",
            dict(item="word-copies", profile="scalars", initial="", images=[row]),
        )
        out = self.project / "checked-scalar"
        out.mkdir()
        self.invoke("runner", source, self.chain, out)
        self.assertEqual(
            json.loads(self.invoke("checker", source, out)),
            dict(types=1, listings=2, functions=1, machine=scalars.TRIALS),
        )

        self.assertIn(
            "Unexpected replay suite",
            self.invoke("checker", source, out, "--replay", success=False),
        )

    def test_scalar_edges_and_abi(self):
        # Reject a lost zero return as well as a wrong nonzero return.
        dispatch = list(scalars.states("jt_large_a64", 1))
        self.assertEqual([r[3] for r in dispatch[2:4]], [0, 1])
        quotient = list(scalars.states("remquo", 1))
        self.assertEqual(quotient[0][1], [scalars.bits(2.5), scalars.bits(1)])
        self.assertEqual(quotient[0][3], scalars.bits(0.5))
        self.assertEqual(quotient[0][4][:4], (2).to_bytes(4, "little"))
        self.assertEqual(quotient[2][3], 1 << 63)  # Negative zero.
        self.assertEqual(next(scalars.states("round", 1))[3], scalars.bits(3))
        self.assertEqual(next(scalars.states("rint", 1))[3], scalars.bits(2))
        positive = list(scalars.states("fdim", 1))
        self.assertEqual(positive[0][3], 0)
        self.assertEqual(positive[4][3], 0)
        self.assertEqual(positive[5][3], scalars.bits(1.5))
        maximum = list(scalars.states("fmax", 1))
        self.assertEqual(maximum[1][3], 0)  # -0 and +0.
        self.assertEqual(maximum[6][3], 0)  # +0 and -0.
        self.assertEqual(maximum[7][3], 1 << 63)
        multiply = list(scalars.states("sqlite3MulInt64", 1))
        self.assertEqual(multiply[1][4][:8], (256 * 37).to_bytes(8, "little"))
        self.assertEqual(multiply[5][3], 1)  # INT64_MIN * -1: no write.
        self.assertEqual(multiply[5][2], multiply[5][4])
        self.assertEqual(scalars.varint(128), b"\x81\x00")
        self.assertEqual(scalars.varint(2**64 - 1), b"\xff" * 9)

    def test_numeric_result_banks_and_replay_inputs(self):
        # A floating input is not evidence for a floating return. In
        # particular, MAX rounds up when converted to a double.
        convert = list(scalars.states("sqlite3RealToI64", 17))
        self.assertEqual(convert[0][3], 1 << 63)
        self.assertEqual(convert[1][3], scalars.MAX)
        compare = list(scalars.states("sqlite3IntFloatCompare", 17))
        self.assertEqual(compare[1][0], [scalars.MAX])
        self.assertEqual(compare[1][3], 0xFFFFFFFF)
        self.assertEqual(compare[1][-1], 32)
        angles = list(scalars.states("__tan", 17))
        self.assertEqual({row[0][0] for row in angles}, {0, 1})
        self.assertEqual(angles[5][1][0], 1 << 63)
        self.assertEqual(angles[5][0], [0])
        logs = list(scalars.states("log10", 17))
        self.assertEqual(logs[4][1], [1])  # Minimum positive subnormal.
        self.assertEqual(len(logs), scalars.TRIALS)

    def test_logarithm_returns_all_exponent_bits(self):
        # The exceptional return may simply forward the input register.
        # A comparison of just the exponent must not become the result.
        for function in scalars.LOGS:
            rows = list(scalars.states(function, 17))
            self.assertEqual(len(rows), scalars.TRIALS)
            floats = {row[1][0] for row in rows}
            self.assertIn(scalars.bits(math.inf), floats)
            self.assertIn(0x7FF8000000001234, floats)
            self.assertIn(0xFFF8000000000001, floats)

    def test_guide_matches_actual_transform_and_guest(self):
        script = contract.Script(self.reference, self.reference)
        for item, name in contract.ITEMS.items():
            with self.subTest(item=item):
                guide = script.guide(item)
                self.assertEqual(guide["signature"], script.base[name].splitlines()[0])
                self.assertEqual(guide["max_characters"], contract.MAX_SOURCE)
                self.assertEqual(
                    guide["helpers"],
                    (
                        ["def match_paren(text, k):", "def split_arguments(text):"]
                        if item == "call-slots"
                        else []
                    ),
                )
                self.assertNotIn("body =", json.dumps(guide))
                self.assertLess(len(json.dumps(guide)), 4096)

    def test_saturating_float_conversions_need_no_quad_runtime(self):
        # Exercise the actual emitted prelude, not host casts or a model
        # of its comparisons. The first integer above INT64_MAX is exactly
        # representable as a double, but INT64_MAX itself is not.
        fast = prepare.fast
        prelude = fast.PRELUDE.replace("@WORD@", fast.AARCH64.word).replace(
            "@FLOAT_BOX@", hex(fast.AARCH64.float_box)
        )
        code = [prelude]
        cases = {}
        for signed in (True, False):
            for width in (8, 16, 32, 64):
                kind = ("int" if signed else "uint") + str(width)
                low = -(1 << (width - 1)) if signed else 0
                past = 1 << (width - int(signed))
                code.append(
                    f"uint64_t to_{kind}(uint64_t bits) {{"
                    f"return __saturate_{kind}(double_of_(bits));}}"
                )
                last = math.nextafter(float(past), 0.0)
                cases["to_" + kind] = [
                    (float("nan"), 0),
                    (-float("inf"), low),
                    (float("inf"), past - 1),
                    (-1.75, max(-1, low)),
                    (3.75, 3),
                    (float(low), low),
                    (float(past), past - 1),
                    (float(past - 1), past - 1),
                    (last, int(last)),
                    (float(low - 1), low),
                ]
        with tempfile.TemporaryDirectory() as tmp:
            path = machine.build(
                self.tools, "\n".join(code), Path(tmp), "aarch64", "to_int64", "O2"
            )
            fixture = machine.Fixture(path, "aarch64")
        self.assertEqual(set(fixture.functions.values()), set(cases))
        page = bytes(machine.PAGE)
        for pc, name in fixture.functions.items():
            for value, expected in cases[name]:
                with self.subTest(name=name, value=value):
                    self.assertEqual(
                        fixture.run(pc, [scalars.bits(value)], page),
                        (expected & scalars.MASK, page),
                    )

    def test_mixed_float_and_pointer_registers(self):
        # The source takes FP arguments in its target ABI; the pointer is
        # still the first integer register. Also exercise a nonzero store.
        program = (
            "double combine(double a, double b, double *out) {\n"
            "    *out = a - b;\n    return a + 2.0 * b;\n}\n"
        )
        for arch in ("x86_64", "aarch64"):
            with self.subTest(arch=arch), tempfile.TemporaryDirectory() as tmp:
                path = machine.build(
                    self.tools, program, Path(tmp), arch, "combine", "O1"
                )
                fixture = machine.Fixture(path, arch)
                (pc,) = fixture.functions
                value, page = fixture.run(
                    pc,
                    [machine.DATA],
                    bytes(machine.PAGE),
                    doubles=[scalars.bits(1.25), scalars.bits(-2.0)],
                )
                self.assertEqual(value, scalars.bits(-2.75))
                self.assertEqual(int.from_bytes(page[:8], "little"), scalars.bits(3.25))
                self.assertEqual(page[8:], bytes(machine.PAGE - 8))

    def test_raw_scalar_lanes_and_literal_arguments(self):
        fast = prepare.fast
        for arch, target in (("aarch64", fast.AARCH64), ("x86_64", fast.X86_64)):
            first, second = target.floats[:2]
            high = first[:-1] + "1"

            def rewrite(expr):
                f = fast.Function(
                    1, "pick", "uint64_t " + second, [f"    return {expr};"]
                )
                return fast.transform(f, {"pick": 1}, set(), target, {}, set())

            # A register name alone is not evidence of a parameter.
            text = rewrite(f"{first} ^ {second} ^ {high}")
            self.assertIn(f"{second} = float_[1];", text)
            for reg in (first, high):
                self.assertIn(f"{reg} = 0;", text)
            self.assertIn('((word_t)(uintptr_t)"42")', rewrite('"42"'))
            for suffix in ("", "f", "l"):
                for tag in ("", "42"):
                    expr = f'__builtin_nan{suffix}( "{tag}" )'
                    self.assertIn(expr, rewrite(expr))

            # The signed spelling must carry the same bits, including the
            # sign of zero and a NaN payload. The first slot is a decoy.
            f = fast.Function(1, "pick", "int64_t " + second, [f"    return {second};"])
            text = fast.transform(f, {}, set(), target, {}, set())
            zeros = "0, " * machine.TARGETS[arch].slots
            wrapper = (
                "uint64_t pick(uint64_t x) { const uint64_t lanes[8] = {1, x};"
                f" return def_1({zeros}lanes); }}"
            )
            with tempfile.TemporaryDirectory() as tmp:
                _, errors = fast.compile_check(
                    self.tools["cc"], [f], [text], tmp, target
                )
                self.assertEqual(errors, {})
                root = Path(tmp)
                source = (root / "all.c").read_text() + machine.RUNTIME + wrapper
                binary = machine.build(self.tools, source, root, arch, "pick", "O2")
                fixture = machine.Fixture(binary, arch)
            (entry,) = (pc for pc, name in fixture.functions.items() if name == "pick")
            for bits in (0, 2**63, 0x7FF8000000000042, 2**64 - 1):
                got, _ = fixture.run(entry, [bits], bytes(machine.PAGE))
                self.assertEqual(got, bits)

    def test_leading_zeros_at_the_operand_width(self):
        fast = prepare.fast
        for arch, target in (("x86_64", fast.X86_64), ("aarch64", fast.AARCH64)):
            reg = target.arguments[0]

            def render(name, imports=()):
                f = fast.Function(
                    1, "zeros", "uint64_t " + reg, [f"    return {name}({reg});"]
                )
                text = fast.transform(f, {}, set(imports), target, {}, set())
                return f, text

            intrinsic = "__lzcount32"
            f, text = render(intrinsic)
            self.assertFalse(f.facts["intrinsic"])
            self.assertIn("IMPORT_", render(intrinsic, [intrinsic])[1])
            self.assertTrue(render("__lzcount128")[0].facts["intrinsic"])
            with tempfile.TemporaryDirectory() as tmp:
                _, errors = fast.compile_check(
                    self.tools["cc"], [f], [text], tmp, target
                )
                self.assertEqual(errors, {})
                root = Path(tmp)
                source = (root / "all.c").read_text() + machine.adapter(
                    [1], machine.TARGETS[arch]
                )
                elf = machine.build(self.tools, source, root, arch, "nd_entry", "O2")
                fixture = machine.Fixture(elf, arch)
            (entry,) = (
                pc for pc, name in fixture.functions.items() if name == "nd_entry"
            )
            for x in (0, 1, 0x8000, 0x80000000, 1 << 32, (1 << 61) + 4):
                got, _ = fixture.run(entry, [1, x, 0, 0], bytes(machine.PAGE))
                self.assertEqual(got, 32 - (x & 0xFFFFFFFF).bit_length())

    def test_freestanding_roots_and_rounding(self):
        fast = prepare.fast
        # At x = 1 + 2^-27, x * (1 - 2^-27) rounds to one before
        # subtraction. A fused instruction must retain the low bit.
        exprs = (
            "__builtin_sqrt(q0_0)",
            "__builtin_sqrtf((float)q0_0)",
            "q0_0 * 0.9999999925494194 - 1.0",
            "__builtin_fma(q0_0, 0.9999999925494194, -1.0)",
        )
        funcs, texts, wrappers = [], [], []
        for i, expr in enumerate(exprs, 1):
            f = fast.Function(i, f"case{i}", "double q0_0", [f"    return {expr};"])
            funcs.append(f)
            texts.append(fast.transform(f, {}, set(), fast.AARCH64, {}, set()))
            wrappers.append(
                f"uint64_t run{i}(uint64_t x) {{"
                f"return def_{i}(0,0,0,0,0,0,0,0,0,&x);}}"
            )
        with tempfile.TemporaryDirectory() as tmp:
            _, errors = fast.compile_check(
                self.tools["cc"], funcs, texts, tmp, fast.AARCH64
            )
            self.assertEqual(errors, {})
            root = Path(tmp)
            source = (
                (root / "all.c").read_text() + machine.RUNTIME + "\n".join(wrappers)
            )
            binary = machine.build(self.tools, source, root, "aarch64", "run1", "O2")
            fixture = machine.Fixture(binary, "aarch64")
        entries = {name: pc for pc, name in fixture.functions.items()}
        x = 1 + 2**-27
        for name, arg, expected in (
            ("run1", 4.0, scalars.bits(2.0)),
            ("run1", -0.0, scalars.bits(-0.0)),
            ("run2", 4.0, 0x40000000),
            ("run3", x, scalars.bits(0.0)),
            ("run4", x, scalars.bits(-(2**-54))),
        ):
            got, _ = fixture.run(
                entries[name], [scalars.bits(arg)], bytes(machine.PAGE)
            )
            self.assertEqual(got, expected, name)

    def test_wide_memory_does_not_imply_alignment(self):
        # A Fast 128-bit transfer can come from MOVUPS. Some execution
        # engines accept an unaligned MOVAPS too, so check the C lowering.
        fast = prepare.fast
        for kind in ("uint128_t", "int128_t"):
            with self.subTest(kind=kind), tempfile.TemporaryDirectory() as tmp:
                f = fast.Function(
                    1,
                    "copy",
                    "uint64_t rdi, uint64_t rsi",
                    [
                        f"    {kind} local_30;",
                        f"    local_30 = *({kind} *)rsi;",
                        f"    *({kind} *)rdi = local_30;",
                        "    return rdi;",
                    ],
                )
                text = fast.transform(f, {}, set(), fast.X86_64, {}, set())
                self.assertTrue(f.facts["wide"])
                _, errors = fast.compile_check(
                    self.tools["cc"], [f], [text], tmp, fast.X86_64
                )
                self.assertEqual(errors, {})
                ir = machine.command(
                    [
                        self.tools["cc"],
                        *machine.flags("x86_64"),
                        "-O0",
                        "-S",
                        "-emit-llvm",
                        "all.c",
                        "-o",
                        "-",
                    ],
                    tmp,
                )
                for op in ("load", "store"):
                    lines = [s for s in ir.splitlines() if op + " i128" in s]
                    self.assertEqual(len(lines), 2)
                    for line in lines:
                        self.assertRegex(line, r"\balign 1\b")

        # An explicit machine alignment check remains a separate operation.
        guarded = fast.Function(
            2,
            "aligned",
            "uint64_t rdi",
            ["    __neverd_require_aligned(rdi, 16);", "    *(uint128_t *)rdi = 0;"],
        )
        converted = fast.transform(guarded, {}, set(), fast.X86_64, {}, set())
        self.assertIn("__neverd_require_aligned(rdi, 16);", converted)

    def test_unaligned_transfer_round_trip(self):
        arch = "x86_64"
        source = (
            "unsigned long transfer(unsigned char *dst, const unsigned char *src) {"
            " __builtin_memcpy(dst, src, 16); return (unsigned long)dst; }"
        )
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            image = machine.build(self.tools, source, root, arch, "transfer", "O2")
            original = machine.Fixture(image, arch)
            (entry,) = original.functions
            listing = root / "transfer.c"
            machine.command(
                [self.tools["nd"], "fast-decompile", image, "-o", listing], root
            )
            status, audit, c = runner.convert(
                self.tools["cc"], image, listing.read_text()
            )
            self.assertEqual(status, 0, audit)
            program = c + machine.adapter([entry], original.abi)
            built = machine.build(self.tools, program, root, arch, "nd_entry", "O2")
            compiled = machine.Fixture(built, arch)
        (pc,) = (p for p, name in compiled.functions.items() if name == "nd_entry")
        data = bytes(range(256)) * (machine.PAGE // 256)
        for offset in range(16):
            dst, src = machine.DATA + 128 + offset, machine.DATA + 15 - offset
            result = original.run(entry, [dst, src], data)
            self.assertEqual(result[0], dst)
            self.assertEqual(compiled.run(pc, [entry, dst, src], data), result)

    def test_wide_product_is_a_local_intermediate(self):
        # A high product in naturalLiteralRadix uses unsigned __int128 in C.
        # That does not make a 128-bit parameter, result or variable runnable.
        fast = prepare.fast
        product = "(uint64_t)((uint128_t)rdi * 0xcccccccccccccccd >> 64)"

        def check(expr, machine=fast.X86_64):
            reg = machine.arguments[0] if machine.arguments else "eax"
            params = "uint64_t " + reg
            f = fast.Function(
                1, "high", params, ["    return " + expr.replace("rdi", reg) + ";"]
            )
            text = fast.transform(f, {"high": 1}, set(), machine, {}, set())
            return f.facts["wide"], text

        count, text = check(product)
        self.assertEqual(count, 0)
        self.assertIn(product, text)
        pair = product + " + " + product
        count, text = check(pair)
        self.assertEqual(count, 0)
        self.assertIn(pair, text)
        other = "(uint128_t)rdi"
        for unsupported in (
            other,
            product.replace("uint128_t", "int128_t"),
            product.replace("uint128_t", "uint96_t"),
            product.replace(">> 64", ">> 63"),
            product.replace(" * ", " + "),
            product.replace("rdi", "rdi[0]"),
            product.replace("rdi", "rdi()"),
            product.replace("0xcccccccccccccccd", "0x10000000000000000"),
            product.replace("uint64_t", "uint32_t"),
            product + " + " + other,
            other + " + " + product,
        ):
            with self.subTest(unsupported):
                self.assertEqual(check(unsupported)[0], 1)
        self.assertEqual(check(product, fast.X86_32)[0], 1)

    def test_a_slot_address_is_copied_under_either_name(self):
        for slot in ("local_40", "var_C", "var_s0"):
            with self.subTest(slot):
                args = f"    r9 = &{slot};", {"&" + slot}, {"r9"}
                want = f"    r9 = (word_t)&{slot};"
                self.assertEqual(prepare.fast.word_copies(*args), want)
                probes.same_copies(args, want, prepare.fast)

    def test_pointer_bits_are_not_loads(self):
        before = "r9 = (uint32_t)p - (uint8_t)other + (int8_t)p[1];"
        want = "r9 = (uint32_t)(uintptr_t)p - (uint8_t)(uintptr_t)other + (int8_t)p[1];"
        args = before, {"p", "other"}, {"r9"}
        self.assertEqual(prepare.fast.word_copies(*args), want)
        probes.same_copies(args, want, prepare.fast)
        for invalid in [
            want.replace("p[1]", "(uintptr_t)p[1]"),
            want.replace("other", "p"),
            want.replace(" - ", " + "),
            want.replace("uint32_t", "uint16_t"),
        ]:
            with self.assertRaises(machine.Rejected):
                probes.same_copies(args, invalid, prepare.fast)

    def test_loop_preserves_record_pointer_in_word(self):
        source, out, job = self.cases["word-copies"]
        rows = [d for d in job["images"] if d["id"].startswith("stocktake-")]
        self.assertEqual({r["arch"] for r in rows}, set(machine.TARGETS))
        for img in rows:
            with self.subTest(arch=img["arch"]):
                tag = img["id"]
                c = (out / (tag + ".c")).read_text()
                # Keep the actual machine-specific registers, remove only the
                # conversion in the copy that survives a call inside the loop.
                changed, n = re.subn(
                    r"^(\s*\w+ = )\(word_t\)(\w+;)$", r"\1\2", c, flags=re.M
                )
                self.assertGreater(n, 0)
                with self.assertRaisesRegex(machine.Rejected, "pointer to integer"):
                    machine.compare(
                        self.tools,
                        source / (tag + ".elf"),
                        changed,
                        img["arch"],
                        img["entries"],
                        img["seed"],
                    )

    def test_single_listing_uses_link_entry(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            image = machine.build(
                self.tools,
                "unsigned long add(unsigned long x) {return x + 1;}\n"
                "unsigned long sub(unsigned long x) {return x - 1;}\n"
                "unsigned long deliver(unsigned long x) {return x * 3;}\n",
                root,
                "x86_64",
                "deliver",
                "O1",
            )
            functions = machine.Fixture(image, "x86_64").functions
            entries = sorted(functions)
            self.assertNotEqual(functions[entries[0]], "deliver")

            def render(name):
                args = ["--func", name] if name else []
                machine.command(
                    [
                        self.tools["nd"],
                        "fast-decompile",
                        image.name,
                        *args,
                        "-o",
                        "listing.c",
                    ],
                    root,
                )
                return (root / "listing.c").read_text()

            full = render("")
            self.assertEqual(
                checker.listing_checks(image, full, render("deliver"), entries), 10
            )
            with self.assertRaises(machine.Rejected):
                checker.listing_checks(
                    image, full, render(functions[entries[0]]), entries
                )

    def test_reject_type_guess_in_trial(self):
        source, _, job = self.cases["word-copies"]
        code = job["initial"].replace(
            "kind or dest in words", 'kind or dest in words or dest.startswith("v")'
        )
        bad = self.project / "guessed.json"
        contract.save(bad, {"source": code})
        folder = self.project / "guessed"
        folder.mkdir()
        self.invoke("runner", source, self.chain, folder, bad)
        self.assertIn(
            "types pointer v1", self.invoke("checker", source, folder, success=False)
        )

    def test_negative_type_control_requires_the_right_error(self):
        label = "float negative"
        for code in ["double d = 1;", "this is not C;"]:
            with self.assertRaisesRegex(machine.Rejected, "must remain a type error"):
                checker.typecheck(self.tools["cc"], label, code, invalid_float=True)

    def test_real_call_width_trial(self):
        source, _, job = self.cases["call-slots"]
        code = job["initial"].replace(
            'placed.append(" (uint64_t)(%s)"',
            'placed.append(" (uint32_t)(uintptr_t)(%s)"',
        )
        bad = self.project / "narrow.json"
        contract.save(bad, {"source": code})
        folder = self.project / "narrowed"
        folder.mkdir()
        self.invoke("runner", source, self.chain, folder, bad)
        result = contract.load(folder / "results.json")
        self.assertTrue(all(row["status"] == 0 for row in result["images"].values()))
        message = self.invoke("checker", source, folder, success=False)
        self.assertIn("machine x86_64 combine", message)
        self.assertIn("return expected=", message)

    def test_cli_retries_machine_failure_before_publication(self):
        # A deterministic protocol replay, not a model. All conversions,
        # checker invocations, batch state transitions and writes are real.
        cli = prepare.executable(os.environ.get("NEVERD_HARNESS", "neverd-harness"))
        with ThreadingHTTPServer(("127.0.0.1", 0), batch.BatchModel) as server:
            w = batch.Workspace(cli, server, self.project / "cli")
            server.errors, server.requests = [], []
            try:
                w.create(dict(model="fixture", maxAgents=3, maxDepth=1))
            finally:
                w.close()
            prepare.install(w.book, self.tools)
            base = contract.Script(self.reference, self.reference)
            correct = base.code["place_arguments"]
            narrow = correct.replace(
                'placed.append(" (uint64_t)(%s)"',
                'placed.append(" (uint32_t)(uintptr_t)(%s)"',
            )
            base.change("call-slots", {"source": narrow})
            (w.book / "seed").mkdir()
            (w.book / "seed" / contract.SCRIPT).write_text(base.text())
            prepare.make_batch(
                w.book,
                "batch.json",
                {"call-slots": ("packing",)},
                self.tools,
                base,
                719,
            )
            failed = narrow.replace("(uint32_t)", "(uint64_t)(uint32_t)")
            prompts = []

            guides = []

            def respond(body):
                self.assertFalse((w.book / "delivery/current.json").exists())
                last = body["messages"][-1]
                if last["role"] == "tool":
                    if "proposal_guide" in last["content"]:
                        guides.append(json.loads(last["content"])["proposal_guide"])
                        return batch.submit("still_narrow", source=failed)
                    return batch.chat("Done.")
                prompts.append(batch.last_user(body))
                self.assertIn("machine x86_64 combine", prompts[-1])
                self.assertIn("return expected=", prompts[-1])
                if len(prompts) == 1:
                    return batch.tool_reply(("read", "read_candidate", {}))
                self.assertIn("still_narrow", str(body["messages"]))
                return batch.submit("full_width", source=correct)

            server.respond = respond
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                result = batch.run(
                    w,
                    "batch.json",
                    "--attempts",
                    "2",
                    "--check-timeout-ms",
                    "90000",
                    timeout=240,
                )
            finally:
                server.shutdown()
                thread.join()
            self.assertFalse(server.errors)
            self.assertEqual(guides, [base.guide("call-slots")])
            self.assertEqual(len(prompts), 2)
            self.assertEqual(len(list(w.book.rglob("subagent-*.json"))), 1)
            self.assertTrue(result["accepted"] and result["updated"])
            self.assertEqual(result["initial_passed"], 0)
            self.assertEqual(result["round"], 2)
            self.assertEqual(result["items"][0]["attempts"], 2)
            self.assertEqual(
                result["items"][0]["checks"]["machine"], 6 * 4 * machine.TRIALS
            )
            _, chain, _ = batch.contents(w)
            self.assertEqual((chain / contract.SCRIPT).read_text(), self.reference)

    def test_write_and_completion_are_required(self):
        source, out, job = self.cases["call-slots"]
        for img in job["images"]:
            tag = img["id"]
            c = (out / (tag + ".c")).read_text()
            moved, substitutions = re.subn(r"\+ 8\) = v2;", "+ 16) = v2;", c)
            self.assertEqual(substitutions, 1)
            with (
                self.subTest(arch=img["arch"]),
                self.assertRaisesRegex(machine.Rejected, r"memory\["),
            ):
                machine.compare(
                    self.tools,
                    source / (tag + ".elf"),
                    moved,
                    img["arch"],
                    img["entries"],
                    img["seed"],
                )
        img = job["images"][0]
        tag = img["id"]
        c = (out / (tag + ".c")).read_text()
        for statement, issue in [
            ("return 0;", "execution fault"),
            ("for (volatile unsigned i = 0;; ++i) {}", "did not return"),
        ]:
            changed, n = re.subn(r"return RETV\([^\n]+;", statement, c, count=1)
            self.assertEqual(n, 1)
            with self.assertRaisesRegex(machine.Rejected, issue):
                machine.compare(
                    self.tools,
                    source / (tag + ".elf"),
                    changed,
                    img["arch"],
                    img["entries"],
                    img["seed"],
                )

    def test_proposal_scope_and_coverage(self):
        source, out, job = self.cases["call-slots"]
        script = contract.Script(self.reference, self.reference)
        for proposal in [
            {"pass": True},
            {"source": job["initial"]},
            {"source": "import os\n" + job["initial"]},
            {
                "source": 'def place_arguments(body, takes, machine, registers=None):\n    return open("file")'
            },
        ]:
            with self.assertRaises(machine.Rejected):
                script.change("call-slots", proposal)
        with self.assertRaisesRegex(machine.Rejected, "outside"):
            contract.Script(self.reference, self.reference + "\n# unapproved\n")
        img = job["images"][0]
        image = source / (img["id"] + ".elf")
        text = (out / (img["id"] + ".c")).read_text()
        with self.assertRaisesRegex(machine.Rejected, "coverage"):
            machine.compare(
                self.tools, image, text, img["arch"], img["entries"][:-1], 0
            )
        with self.assertRaisesRegex(machine.Rejected, "ABI"):
            machine.Fixture(image, "aarch64")
        with self.assertRaises(machine.Rejected):
            probes.same_calls("CALLN_(0x1ULL, x)", "CALLN_(0x1ULL, f(x))", prepare.fast)


if __name__ == "__main__":
    unittest.main(verbosity=2)

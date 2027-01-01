"""Admission of opt-in native LP64 integer functions, without ABI adapters."""
import importlib.util
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory
import unittest

from scripts import function_corpus_source as source
from scripts import function_corpus_verifier as verifier


CLANG = shutil.which("clang")
TOOLS = {"cc": CLANG, "ld": shutil.which("ld.lld")}
ABI = {"parameters": ["int", "unsigned short"], "result": "signed char"}


@unittest.skipUnless(CLANG, "requires Clang")
class NativeSourceTests(unittest.TestCase):
    def extract(self, text, **kw):
        with TemporaryDirectory() as d:
            root = Path(d)
            (root / "program.c").write_text(text)
            return source.extract_definitions(
                CLANG, root, ["-target", "aarch64-unknown-linux-gnu", "-std=c11", "-ffreestanding"], **kw)

    def test_narrow_types_rename_locals_without_inserting_a_wrapper(self):
        code = """
typedef signed char small;
static inline small narrow(int value, unsigned short ceiling) {
    const int adjusted = value > ceiling ? ceiling : value;
    return (small) (adjusted < 0 ? 0 : adjusted);
}
"""
        self.assertEqual(self.extract(code)[0], {})
        definitions, rejects = self.extract(code, profile="integer-lp64")
        self.assertFalse(rejects)
        fn = definitions["narrow"]
        self.assertEqual(fn["contract"], ABI)
        self.assertIn("signed char f(int a, unsigned short b)", fn["reference"])
        self.assertIn("small narrow", fn["definition"])
        for word in ("adjusted", "ceiling", "narrow", "small", "value"):
            self.assertNotIn(word, fn["reference"])

    def test_scalar_state_is_local_and_nonvolatile(self):
        code = """
int elsewhere;
int dep(int x) { return x + elsewhere; }
int peek(const int *p) {return *p;}
int caller(int x) {return dep(x);}
int observed(int x) { volatile int y = x; return y;}
int sticky(int x) { static int k; k += x; return k; }
int noresult(int x) { if (x) return 5; }
int good(int x) { int n=0; while(x>0) { n++; x>>=1; } return n; }
"""
        defs, rejects = self.extract(code, profile="integer-lp64")
        self.assertEqual(set(defs), {"good"})
        self.assertEqual(set(rejects), {"dep", "peek", "caller", "observed", "sticky", "noresult"})
        with self.assertRaisesRegex(ValueError, "profile"):
            self.extract(code, profile="typo")

    def test_deferred_initialization_requires_dominating_store(self):
        code = """
int assigned(int x) { int n; n=x+3; return n; }
int conditional(int x) { int n; if(x) n=3; return n; }
int uninit(int x) { int n; n=n+x; return n; }
int loop(int x) { int n; for(n=0;n<x;++n) { x--; } return n; }
int badloop(int x) { int n; for(n=n+x;n<x;++n) { x--; } return n; }
int width(int x) {return sizeof(x)+x;}
int observed(int x) {return sizeof(x++)+x;}
"""
        defs, rejects = self.extract(code, profile="integer-lp64")
        self.assertEqual(set(defs), {"assigned", "loop", "width"})
        self.assertIn("sizeof(int)", defs["width"]["reference"])
        self.assertEqual(set(rejects), {"conditional", "uninit", "badloop", "observed"})

    def test_multiple_locals_and_for_init_do_not_expose_uninitialized_names(self):
        code = """
int assigned(int x) { int a,b; x = ~x; a=x; b=a+1; return b; }
int loop(int x) { int y=0; for (int i=1; i<x; ++i) y+=i; return y; }
int premature(int x) { int a,b; b=a+1; a=x; return b; }
int branch(int x) { int a; if(x) a=0; a = a + x; return a; }
int noinit(int x) { int a,b; b=x; return b; }
"""
        defs, rejects = self.extract(code, profile="integer-lp64")
        self.assertEqual(set(defs), {"assigned", "loop"})
        self.assertEqual(set(rejects), {"premature", "branch", "noinit"})
        self.assertIn("for (int v", defs["loop"]["reference"])

    def test_for_with_break_and_switch_keep_branch_boundaries(self):
        code = """
unsigned gcd(unsigned a, unsigned b) {
    for (;;) { if (!b) { break; } else { unsigned t=a; a=b; b=t%a; } }
    return a;
}
int scale(unsigned mode, int v) {
    switch(mode) { case 8: v *= 2; v -= 1; break; case 16: v *= 4; break; }
    return v;
}
"""
        defs, rejects = self.extract(code, profile="integer-lp64")
        self.assertFalse(rejects)
        self.assertIn("for (;;)", defs["gcd"]["reference"])
        self.assertEqual(defs["scale"]["reference"].count("break;"), 2)
        self.assertIn("case 8:", defs["scale"]["reference"])

    def test_contract_and_independent_vectors_must_agree(self):
        vectors = {"primary": [{"args": [-1, 4], "expected": -1}],
                   "replay": [{"args": [200, 7], "expected": 7}]}
        verifier.validate_vectors(vectors, contract=ABI)
        for bad in ([-1], [1, 65536], [2**31, 0], [0, -1], [False, 0]):
            with self.assertRaises(ValueError):
                verifier.validate_vectors(dict(vectors, replay=[{"args": bad, "expected": 0}]), contract=ABI)
        with self.assertRaises(ValueError):
            verifier.validate_vectors(dict(vectors, replay=[{"args": [2, 1], "expected": 128}]), contract=ABI)
        with self.assertRaises(ValueError):
            verifier.validate_vectors(vectors)


@unittest.skipUnless(all(TOOLS.values()) and importlib.util.find_spec("unicorn")
                     and importlib.util.find_spec("elftools"), "requires LLVM, Unicorn and pyelftools")
class IntegerExecutionTests(unittest.TestCase):
    def test_undefined_shift_may_match_hardware_but_not_the_instrumented_gate(self):
        machine = verifier.load_machine()
        contract = dict(parameters=["unsigned int", "unsigned int"], result="unsigned int")
        vectors = {"primary": [{"args": [7, 0], "expected": 7}],
                   "replay": [{"args": [9, 32], "expected": 9}]}
        for arch in ("x86_64", "aarch64"):
            with self.subTest(arch=arch), TemporaryDirectory() as d:
                text = "unsigned orig(unsigned a, unsigned n){return a << (n & 31);}"
                elf = machine.build(TOOLS, text, Path(d), arch, "orig", "O1")
                pc, = machine.Fixture(elf, arch).functions
                good = text.replace("orig", "f")
                result = verifier.verify(elf, arch, pc, good, "f", vectors, TOOLS, contract=contract, trap=True)
                self.assertEqual(result["status"], "match", result)
                bad = good.replace("(n & 31)", "n")
                result = verifier.verify(elf, arch, pc, bad, "f", vectors, TOOLS, contract=contract, trap=True)
                self.assertEqual(result["stage"], "execution", result)
                self.assertEqual(result["counterexample"]["side"], "candidate")
                self.assertEqual(result["counterexample"]["suite"], "replay")
                self.assertNotEqual(result["status"], "match")

    def test_width_is_the_declared_abi_not_a_guess_from_register_contents(self):
        machine = verifier.load_machine()
        vectors = {"primary": [{"args": [-5, 1], "expected": -5}],
                   "replay": [{"args": [200, 7], "expected": 7}]}
        for arch in ("x86_64", "aarch64"):
            with self.subTest(arch=arch), TemporaryDirectory() as d:
                elf = machine.build(TOOLS, "signed char orig(int a,unsigned short b){return a<b?a:b;}",
                                    Path(d), arch, "orig", "Os")
                pc, = machine.Fixture(elf, arch).functions
                for adjustment, status in ((256, "match"), (255, "mismatch")):
                    text = f"int f(int a, unsigned short b){{return (a<b?a:b)+{adjustment};}}"
                    result = verifier.verify(elf, arch, pc, text, "f", vectors, TOOLS, contract=ABI)
                    self.assertEqual(result["status"], status, result)
                    if status == "mismatch":
                        self.assertEqual(result["counterexample"]["actual"], -6)
                        self.assertEqual(result["counterexample"]["expected"], -5)

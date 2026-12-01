import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / "macos_sdk_init_order.py"


@unittest.skipUnless(sys.platform == "darwin", "requires the Mach-O linker")
class InitializerLayoutTests(unittest.TestCase):
    def test_sorted_text_preserves_the_initialization_sequence(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)

            def run(*args):
                return subprocess.check_output(args, cwd=root, text=True)

            for name, value in (("beta", 2), ("alpha", 1)):
                (root / (name + ".cpp")).write_text(
                    'extern "C" void record(int);\n'
                    f"namespace {{ struct Initializer {{ Initializer() {{ record({value}); }} }} init; }}\n"
                    f'extern "C" void pad_{name}() {{ asm volatile(".space 65536"); }}\n')
                run("xcrun", "clang++", "-O2", "-c", name + ".cpp")
            run("xcrun", "ar", "rcs", "inits.a", "beta.o", "alpha.o")
            (root / "entry.cpp").write_text(
                'static int value;\nextern "C" void record(int x) { value = value * 10 + x; }\n'
                'int main() { return value == 21 ? 0 : 1; }\n')
            order = root / "initializers.order"
            nm = run("xcrun", "--find", "nm").strip()
            run(sys.executable, str(SCRIPT), nm, order, "inits.a", "inits.a")
            names = order.read_text().splitlines()
            self.assertEqual(names, ["__GLOBAL__sub_I_alpha.cpp", "__GLOBAL__sub_I_beta.cpp"])

            def addresses(exe):
                found = {}
                for row in run(nm, "-n", exe).splitlines():
                    fields = row.split()
                    if len(fields) == 3 and fields[1] == "t" and fields[2] in names:
                        found[fields[2]] = int(fields[0], 16)
                return found

            for exe, flags in (("before", []), ("after", ["-Wl,-order_file," + str(order)])):
                run("xcrun", "clang++", "entry.cpp", "-Wl,-force_load,inits.a", *flags, "-o", exe)
                run(str(root / exe))
            before, after = addresses("before"), addresses("after")
            self.assertEqual(set(before), set(names))
            self.assertEqual(set(after), set(names))
            self.assertLess(after[names[0]], after[names[1]])
            self.assertLess(after[names[1]] - after[names[0]], os.sysconf("SC_PAGE_SIZE"))

#!/usr/bin/env python3
"""The light entry says what the whole command line says.

`neverd` handles plain fast decompilation and native object queries locally.
Other arguments go to `neverd-cli` (entry/NeverDEntry.cpp). Both programs run
the same arguments here, started under one name, and give the same text, the
same messages and the same exit status."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


ENTRY = Path(sys.argv.pop(1)).resolve()
WHOLE = ENTRY.with_name("neverd-cli")
FIXTURES = Path(__file__).resolve().parents[3] / "unittests"

# One image of each format and processor the entry reads by itself, with
# DWARF, a PDB beside the image, and imports among them.
PLAIN = (
    "types/fixtures/linux_libc_calls_x64",
    "types/fixtures/linux_libc_calls_x86",
    "types/fixtures/linux_libc_calls_arm",
    "types/fixtures/linux_libc_calls_arm64",
    "types/fixtures/dwarf_types.clang.o",
    "types/fixtures/local_types.exe",
    "types/fixtures/user_imports_x86.exe",
    "types/fixtures/uefi_calls_arm64.efi",
    "types/fixtures/mingw_types.x64.exe",
    "types/fixtures/darwin_libc_calls_x64",
    "types/fixtures/darwin_libc_calls_arm64",
    "concolic/fixtures/binaries/lowir_concolic_macho_x64",
    "safety/fixtures/elf-profiles/binaries/mips",
    "safety/fixtures/elf-profiles/binaries/mips64",
    "safety/fixtures/elf-profiles/binaries/powerpc64le",
    "safety/fixtures/elf-profiles/binaries/riscv64",
)
X64 = FIXTURES / PLAIN[0]


def cartridge(body):
    header = bytearray(0xd0)
    header[:4] = (0xea000032).to_bytes(4, "little")
    header[0xb2] = 0x96
    header[0xbd] = (-0x19 - sum(header[0xa0:0xbd])) & 0xff
    return header + body


class LightEntry(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory(prefix="neverd entry ")
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)

    def run_program(self, program, *args, **options):
        options.setdefault("stdout", subprocess.PIPE)
        environment = {name: value for name, value in os.environ.items()
                       if name not in options.get("without", ())}
        options.pop("without", None)
        ran = subprocess.run([str(ENTRY), *map(str, args)], executable=str(program),
                             cwd=self.root, env=environment, stderr=subprocess.PIPE,
                             timeout=60, **options)
        return ran.returncode, ran.stdout, ran.stderr

    def both(self, *args, **options):
        """What both programs give for the arguments, which is the same."""
        output = self.root / "out.c"
        results = []
        for program in (WHOLE, ENTRY):
            output.unlink(missing_ok=True)
            result = self.run_program(program, *args, **options)
            results.append((*result, output.read_bytes() if output.exists() else None))
        self.assertEqual(results[1], results[0], args)
        return results[0]

    def alone(self, *args, **options):
        """Whether the entry runs the arguments without the other program."""
        copy = self.root / "alone" / "neverd"
        if not copy.exists():
            copy.parent.mkdir()
            shutil.copy2(ENTRY, copy)
        status, _, errors = self.run_program(copy, *args, **options)
        if b"cannot run" in errors:
            self.assertEqual(status, 1)
            self.assertIn(str(copy.with_name("neverd-cli")).encode(), errors)
            return False
        return True

    def test_plain_native_tables(self):
        for args in [
            (X64,),
            ("--headers", X64),
            (X64, "--json", "--sections", "--headers", "--table=sections"),
            ("--table=symbols", "--headers", X64, "--relocations", "--json"),
            ("--table=no_such_table", X64, "--json"),
        ]:
            with self.subTest(args=args):
                self.both("objdump", *args)
                self.assertTrue(self.alone("objdump", *args))

        rom = self.root / "homebrew.bin"
        rom.write_bytes(cartridge(bytes.fromhex("1e ff 2f e1 00 00 00 00") + b"SRAM_V110"))
        args = ("objdump", "--json", "--table=save_libraries",
                "--segments", rom, "--headers")
        status, text, _, _ = self.both(*args)
        self.assertEqual(status, 0)
        self.assertIn(b"SRAM_V110", text)
        self.assertTrue(self.alone(*args))

    def test_plain_object_diagnostics(self):
        empty = self.root / "empty"
        empty.touch()
        for image in (self.root / "missing", empty):
            for flags in ((), ("--json",)):
                with self.subTest(image=image, flags=flags):
                    status, _, _, _ = self.both("objdump", image, "--headers", *flags)
                    self.assertNotEqual(status, 0)
                    self.assertTrue(self.alone("objdump", image, "--headers", *flags))

    def test_object_options_that_need_the_whole_cli(self):
        renamed = self.root / "model.gguf"
        renamed.write_bytes(X64.read_bytes())
        model = self.root / "model.bin"
        model.write_bytes(b"GGUF")
        for args in [
            ("--headers", X64, "--limit=1"),
            ("--segments", X64, "--filter=text"),
            (X64, "--headers", "--headers"),
            ("--headers", X64, "--json", "--json"),
            ("--table", "headers", X64),
            ("--bytes=0:4", X64),
            (X64, "--extract"),
            (renamed, "--json"),
            (model, "--json"),
        ]:
            with self.subTest(args=args):
                self.both("objdump", *args)
                self.assertFalse(self.alone("objdump", *args))

    def test_plain_inputs(self):
        for name in PLAIN:
            with self.subTest(name=name):
                image = FIXTURES / name
                status, text, _, _ = self.both("fast-decompile", image)
                self.assertEqual(status, 0)
                self.assertIn(b"=== NeverD", text)
                status, _, _, written = self.both("fast-decompile", image, "-o", "out.c")
                self.assertEqual(status, 0)
                self.assertIn(written, text)
                self.assertTrue(self.alone("fast-decompile", image))

    def test_order_of_the_arguments(self):
        self.assertTrue(self.alone("fast-decompile", "-o", "out.c", X64))
        status, _, _, written = self.both("fast-decompile", "-o", "out.c", X64)
        self.assertEqual(status, 0)
        self.assertEqual(written, self.both("fast-decompile", X64, "-o", "out.c")[3])

    def check_thumb_function(self, image, entry):
        self.assertEqual(entry & 1, 1)
        tagged = f"--func={entry:#x}"
        address = f"--func={entry - 1:#x}"
        for command in [("fast-decompile",), ("decompile",), ("decompile", "--llvm"),
                        ("disasm",), ("disasm", "--json"), ("cfg",)]:
            with self.subTest(command=command):
                expected = self.both(*command, image, address)
                self.assertEqual(expected[0], 0, expected[2])
                self.assertNotIn(expected[1].strip(), (b"", b"[]"))
                self.assertNotIn(b"decode failure", expected[1])
                self.assertEqual(self.both(*command, image, tagged), expected)

    def test_thumb_function_pointer(self):
        image = FIXTURES / "types/fixtures/linux_libc_calls_arm"
        entry = int.from_bytes(image.read_bytes()[24:28], "little")
        self.check_thumb_function(image, entry)
        self.assertTrue(self.alone("fast-decompile", image, f"--func={entry:#x}"))

    def test_plain_cartridge(self):
        # The reset instruction and complete header fit in the probe,
        # but the branch destination need not. The file name is immaterial.
        image = self.root / "program blob"
        body = bytes.fromhex("0700a0e3 1eff2fe1")
        for start in (0xd0, 0x1800):
            data = cartridge(bytes(start - 0xd0) + body)
            data[:4] = (0xea000000 | ((start - 8) // 4)).to_bytes(4, "little")
            image.write_bytes(data)
            for flags in ((), ("--func=0x08000000",), ("-o", "out.c")):
                args = ("fast-decompile", *flags, image)
                with self.subTest(start=start, flags=flags):
                    self.assertEqual(self.both(*args)[0], 0)
                    self.assertTrue(self.alone(*args))

        # Neither a branch outside the real file nor a failed header
        # checksum is enough evidence to bypass the usual format choice.
        image.write_bytes(data[:start + 3])
        self.assertFalse(self.alone("fast-decompile", image))
        data[0xbd] ^= 1
        image.write_bytes(data)
        self.assertFalse(self.alone("fast-decompile", image))

    def test_cartridge_rotates_aligned_words(self):
        # ldr r0,[pc,#-23] names 0x080000c1. Its bus access stops before
        # the GPIO port at 0x080000c4, then r0 rotates right by eight.
        image = self.root / "rotate.gba"
        data = cartridge(bytes.fromhex("17001fe5 1eff2fe1"))
        data[0xc0:0xc8] = bytes.fromhex("4c4d4e4f 50515253")
        image.write_bytes(data)
        for args in (("decompile", "--language=c"),
                     ("decompile", "--language=c", "--llvm"),
                     ("fast-decompile",)):
            with self.subTest(args=args):
                status, text, _, _ = self.both(*args, image)
                self.assertEqual(status, 0)
                self.assertIn(b"return 0x4c4f4e4d;", text.lower())
                self.assertNotIn(b"volatile", text)

    def test_cartridge_device_accesses_stay_observable(self):
        # Compare two samples, discard a read, or write twice and read
        # back. Each function ends in bx lr and a literal pool word.
        image = self.root / "io.gba"
        cases = (
            ("0c309fe5 b000d3e1 b010d3e1 010050e0 1eff2fe1", 0x04000130, 2),
            ("08309fe5 b010d3e1 0700b0e3 1eff2fe1", 0x04000130, 1),
            ("0c309fe5 b000c3e1 b010c3e1 b000d3e1 1eff2fe1", 0x04000000, 3),
            ("0c309fe5 0000d3e5 0010d3e5 010050e0 1eff2fe1", 0x0e000000, 2),
            ("01208fe2 12ff2fe1 024b1888 1988401a 7047c046", 0x04000130, 2),
            ("01208fe2 12ff2fe1 014b1988 07207047", 0x080000c4, 1),
            ("01208fe2 12ff2fe1 024b1880 19801888 7047c046", 0x080000c6, 3),
            ("01208fe2 12ff2fe1 024b1860 19601868 7047c046", 0x040000a0, 3),
            # Subtract four from the address in the pool.
            ("01208fe2 12ff2fe1 024b043b 18881988 401a7047", 0x04000134, 2),
            # A masked register offset can change the rotate count while
            # both ARM reads or both Thumb writes still hit a single port.
            ("10309fe5 011000e2 010093e7 013093e7 030040e0 1eff2fe1", 0x040000a1, 2),
            ("01208fe2 12ff2fe1 034b0121 01405a22 58525a52 03207047", 0x080000c4, 2),
            # These masked offsets can select more than one bus address.
            # Keep both reads or stores without choosing a register for them.
            ("10309fe5 071000e2 010093e7 013093e7 030040e0 1eff2fe1", 0x040000a0, 2),
            ("0c309fe5 071000e2 012093e7 0900a0e3 1eff2fe1", 0x040000a0, 1),
            ("01208fe2 12ff2fe1 034b0321 01405a22 58525a52 03207047", 0x080000c4, 2),
            ("10309fe5 071000e2 010093e7 013093e7 030040e0 1eff2fe1", 0x02000088, 0),
            # Scaled ARM index across ordinary ROM and GPIO, then Thumb
            # stores selected by the upper three bits of the argument.
            ("10309fe5 011000e2 010193e7 012193e7 020050e0 1eff2fe1", 0x080000c0, 2),
            ("01208fe2 12ff2fe1 034b410f 58503322 5a500520 7047c046", 0x040000a0, 2),
            # A register alone does not identify the address space.
            ("000091e5 1eff2fe1", 0x040000a0, 0),
            # Ordinary work RAM and the gap between the interrupt words.
            ("08309fe5 b010d3e1 0700b0e3 1eff2fe1", 0x02000088, 0),
            ("08309fe5 b010d3e1 0700b0e3 1eff2fe1", 0x03007ffa, 0),
        )
        for body, port, accesses in cases:
            image.write_bytes(cartridge(bytes.fromhex(body) + port.to_bytes(4, "little")))
            for args in (("decompile", "--language=c"),
                         ("decompile", "--language=c", "--llvm"),
                         ("fast-decompile",)):
                with self.subTest(body=body, port=hex(port), args=args):
                    status, text, _, _ = self.both(*args, image)
                    self.assertEqual(status, 0)
                    self.assertNotIn(b"not-decompiled", text)
                    self.assertEqual(text.count(b"volatile"), accesses, text)

    def test_cartridge_register_names_match_the_bus_access(self):
        image = self.root / "register.bin"
        read = "0c309fe5 b000d3e1 b010d3e1 010050e0 1eff2fe1"
        word = "0c309fe5 000093e5 001093e5 010050e0 1eff2fe1"
        for body, port, name, count in (
            (read, 0x04000130, b"REG_KEYINPUT", 2),
            ("0c309fe5 f000d3e1 f010d3e1 010050e0 1eff2fe1",
             0x04000130, b"REG_KEYINPUT", 2),  # signed halfword reads
            ("08309fe5 b010d3e1 0700b0e3 1eff2fe1", 0x04000006, b"REG_VCOUNT", 1),
            ("0c309fe5 b000c3e1 b010c3e1 b000d3e1 1eff2fe1",
             0x04000000, b"REG_DISPCNT", 3),
            ("01208fe2 12ff2fe1 024b1860 19601868 7047c046",
             0x040000a0, b"REG_FIFO_A", 3),
            ("01208fe2 12ff2fe1 024b1880 19801888 7047c046",
             0x0a0000c6, b"REG_GPIO_DIRECTION", 3),
            # The bus reads the aligned word despite the odd input pointer.
            (word, 0x040000d5, b"REG_DMA3SAD", 2),
            (word, 0x04000130, None, 2),  # KEYINPUT and KEYCNT together
            (read, 0x0400012a, None, 2),  # mode-dependent serial data
            (read, 0x040003fe, None, 2),  # no known register
            ("10309fe5 071000e2 010093e7 013093e7 030040e0 1eff2fe1",
             0x040000a0, None, 2),  # either FIFO
        ):
            image.write_bytes(cartridge(bytes.fromhex(body) + port.to_bytes(4, "little")))
            for args in (("decompile", "--language=c"),
                         ("decompile", "--language=c", "--llvm"),
                         ("fast-decompile",)):
                with self.subTest(port=hex(port), args=args):
                    status, text, _, _ = self.both(*args, image)
                    self.assertEqual(status, 0, text)
                    self.assertEqual(text.count(b"volatile"), count, text)
                    self.assertEqual(text.count(b"REG_"), count if name else 0, text)
                    if name:
                        self.assertEqual(text.count(name), count, text)

    def test_cartridge_bios_division_preserves_all_results(self):
        image = self.root / "bios.gba"
        for number, name in ((6, b"gba_swi_div"), (7, b"gba_swi_divarm")):
            for thumb in (False, True):
                for result, arm_op, thumb_op in [
                    ("quotient", "", ""),
                    ("remainder", "0100a0e1", "0846"),
                    ("absolute", "0300a0e1", "1846"),
                    ("all", "010080e0 030080e0", "4018 c018"),
                ]:
                    # r1 = 3. The instruction replaces it with the remainder.
                    if thumb:
                        code = f"01208fe2 12ff2fe1 0321 {number:02x}df {thumb_op} 7047"
                    else:
                        code = f"0310a0e3 0000{number:02x}ef {arm_op} 1eff2fe1"
                    image.write_bytes(cartridge(bytes.fromhex(code)))
                    for args in (("decompile", "--language=c"),
                                 ("decompile", "--language=c", "--llvm"),
                                 ("fast-decompile",)):
                        with self.subTest(number=number, thumb=thumb, result=result, args=args):
                            status, text, _, _ = self.both(*args, image)
                            self.assertEqual(status, 0, text)
                            self.assertNotIn(b"not-decompiled", text)
                            self.assertNotIn(b"left out:", text)
                            self.assertNotIn(b"<arm_acle.h>", text)
                            self.assertNotIn(b"__svc(", text)
                            self.assertNotIn(b'"svc', text)
                            self.assertNotIn(b"return 3;", text)
                            self.assertNotIn(b"return arg3;", text)
                            self.assertIn(b"return ", text)
                            if args == ("fast-decompile",):
                                self.assertIn(name + b"(", text)

    def test_cartridge_bios_reset_stops_only_its_path(self):
        image = self.root / "reset.gba"
        for number, kind in (("00", b"soft"), ("26", b"hard")):
            name = b"__gba_swi_" + kind + b"_reset();"
            # Unconditional reset before an invalid word, a Thumb reset
            # before dead code, and a predicated reset with a live return.
            for code, returns in ((f"cdab{number}ef ffffffff", False),
                                  (f"01c08fe2 1cff2fe1 {number}df 3d20 7047", False),
                                  (f"090050e3 0000{number}0f 3d00a0e3 1eff2fe1", True)):
                image.write_bytes(cartridge(bytes.fromhex(code)))
                for args in (("decompile", "--language=c"),
                             ("decompile", "--language=c", "--llvm"),
                             ("fast-decompile",)):
                    with self.subTest(code=code, args=args):
                        status, text, errors, _ = self.both(*args, image)
                        self.assertEqual(status, 0, errors)
                        self.assertNotIn(b"not-decompiled", text)
                        self.assertNotIn(b"left out:", text)
                        self.assertEqual(text.count(name), 1, text)
                        self.assertEqual(b"return 0x3d;" in text.lower(), returns, text)
                        if returns:
                            self.assertIn(b"if (", text)
                        else:
                            self.assertNotRegex(text, rb"(?m)^\s*return\b")

    def test_cartridge_conditional_exchange(self):
        image = self.root / "exchange.gba"
        # ADR of a Thumb routine. The taken edge and the original return
        # must survive both BXEQ and a conditional branch around BX.
        for code in ("13ff2f01 3d00a0e3 1eff2fe1 00000000",
                     "0000001a 13ff2fe1 3d00a0e3 1eff2fe1"):
            image.write_bytes(cartridge(bytes.fromhex(
                "11308fe2 090050e3 " + code + " 07307047")))
            for args in (("decompile", "--language=c"),
                         ("decompile", "--language=c", "--llvm"),
                         ("fast-decompile",)):
                with self.subTest(code=code, args=args):
                    status, text, errors, _ = self.both(*args, image)
                    self.assertEqual(status, 0, errors)
                    self.assertIn(b"if (", text)
                    self.assertIn(b"return 0x3d;", text.lower())
                    self.assertIn(b"+ 7", text)
                    self.assertNotIn(b"__builtin_trap", text)
                    self.assertNotIn(b"not-decompiled", text)
                    self.assertNotIn(b"left out:", text)

    def test_cartridge_reset_behind_veneer(self):
        # BL to an ARM stub that exchanges into Thumb. Following the call
        # would treat the non-returning callee as an address to read.
        image = self.root / "reset.gba"
        for number in ("00", "26"):
            body = bytes.fromhex("10402de9 010000eb 000090e5 1080bde8 "
                                 f"01308fe2 13ff2fe1 {number}df")
            image.write_bytes(cartridge(body))
            status, text, errors, _ = self.both("fast-decompile", image)
            self.assertEqual(status, 0, errors)
            self.assertNotIn(b"left out:", text)
            self.assertIn(b"_reset();", text)
            self.assertNotIn(b"*(uint32_t", text)
            self.assertNotRegex(text, rb"(?m)^\s*return\b")

    def test_cartridge_reset_veneer_before_invalid_bytes(self):
        image = self.root / "unreachable.gba"
        # An ordinary call through an ARM stub enters Thumb. The following
        # word cannot be decoded and must be skipped only for a proven reset.
        for number in ("00", "26"):
            body = bytes.fromhex("10402de9 010000eb ffffffff ffffffff "
                                 f"01308fe2 13ff2fe1 {number}df")
            image.write_bytes(cartridge(body))
            for args in (("decompile", "--language=c"),
                         ("decompile", "--language=c", "--llvm"),
                         ("fast-decompile",)):
                with self.subTest(number=number, args=args):
                    status, text, errors, _ = self.both(*args, image)
                    self.assertEqual(status, 0, errors)
                    self.assertNotIn(b"not-decompiled", text)
                    self.assertNotIn(b"left out:", text)
                    self.assertIn(b"start(", text)
                    self.assertIn(b"_reset();", text)
                    self.assertNotRegex(text, rb"(?m)^\s*return\b")

    def test_cartridge_bios_hardware_services(self):
        image = self.root / "wait.gba"
        for number, service in ((1, "register_ram_reset"), (2, "halt"),
                                (3, "stop"), (4, "intr_wait"),
                                (5, "vblank_intr_wait"), (0x27, "custom_halt")):
            name = f"__gba_swi_{service}(".encode()
            # Set r1 and r2 before the service. Its implicit return has
            # no result. Also read r2, which the BIOS preserves.
            for thumb in (False, True):
                prefix = (f"01c08fe2 1cff2fe1 3521 8022 {number:02x}df" if thumb
                          else f"3510a0e3 8020a0e3 cdab{number:02x}ef")
                for keep in (False, True):
                    suffix = (("101c" if keep else "") + "7047" if thumb else
                              ("0200a0e1" if keep else "") + "1eff2fe1")
                    image.write_bytes(cartridge(bytes.fromhex(prefix + suffix)))
                    for args in (("decompile", "--language=c"),
                                 ("decompile", "--language=c", "--llvm"),
                                 ("fast-decompile",)):
                        with self.subTest(number=number, thumb=thumb, keep=keep, args=args):
                            status, text, errors, _ = self.both(*args, image)
                            self.assertEqual(status, 0, errors)
                            self.assertIn(name, text)
                            self.assertNotIn(b"not-decompiled", text)
                            self.assertNotIn(b"left out:", text)
                            self.assertNotIn(b"unspecified", text)
                            if keep:
                                self.assertIn(b"return 0x80;", text.lower())
                            else:
                                self.assertNotRegex(text, rb"(?m)^\s*return\s+\w+")

    def test_cartridge_bios_wait_clobbers_the_return_register(self):
        image = self.root / "wait.gba"
        # A prior r0 constant and a branch skipping the SWI cannot supply
        # a result. An explicit use after the call needs a diagnostic.
        for code, read in (("0700a0e3 3510a0e3 000004ef 1eff2fe1", False),
                           ("3510a0e3 090050e3 0000040f 1eff2fe1", False),
                           ("01c08fe2 1cff2fe1 3521 0928 00d1 04df 7047", False),
                           ("0700a0e3 3510a0e3 000004ef 070080e2 1eff2fe1", True)):
            image.write_bytes(cartridge(bytes.fromhex(code)))
            for args in (("decompile", "--language=c"),
                         ("decompile", "--language=c", "--llvm"),
                         ("fast-decompile",)):
                with self.subTest(code=code, args=args):
                    status, text, errors, _ = self.both(*args, image)
                    if not read:
                        self.assertEqual(status, 0, errors)
                        self.assertIn(b"__gba_swi_intr_wait(", text)
                        self.assertNotIn(b"not-decompiled", text)
                        self.assertNotIn(b"left out:", text)
                        self.assertNotRegex(text, rb"(?m)^\s*return\s+\w+")
                    elif args == ("fast-decompile",):
                        self.assertEqual(status, 0, errors)
                        self.assertIn(b"__gba_swi_unspecified(4, 0)", text)
                    else:
                        self.assertIn(b"unspecified GBA BIOS register", text + errors)

    def test_cartridge_bios_integer_square_root(self):
        image = self.root / "sqrt.gba"
        for code in ("cdab08ef 1eff2fe1", "01c08fe2 1cff2fe1 08df 7047"):
            image.write_bytes(cartridge(bytes.fromhex(code)))
            for args in (("decompile", "--language=c"),
                         ("decompile", "--language=c", "--llvm"),
                         ("fast-decompile",)):
                with self.subTest(code=code, args=args):
                    status, text, _, _ = self.both(*args, image)
                    self.assertEqual(status, 0, text)
                    self.assertNotIn(b"not-decompiled", text)
                    self.assertNotIn(b"left out:", text)
                    self.assertNotIn(b"__svc(", text)
                    self.assertNotIn(b'"svc', text)
                    self.assertNotIn(b"unspecified", text)
                    self.assertIn(b"return ", text)
                    if "--llvm" not in args:
                        self.assertIn(b"gba_swi_sqrt(", text)

    def test_cartridge_bios_square_root_scratch_is_not_a_result(self):
        image = self.root / "sqrt.gba"
        # r1 and r3 are scratch. Even a conditional SWI can replace the
        # incoming value. Returning r0 alone must remain possible.
        for setup, read, old in (("0310a0e3", "0100a0e1", 3),
                                 ("0430a0e3", "0300a0e1", 4)):
            for consumer in ("", read):
                code = f"{setup} 090050e3 0000080f {consumer} 1eff2fe1"
                image.write_bytes(cartridge(bytes.fromhex(code)))
                for args in (("decompile", "--language=c"),
                             ("decompile", "--language=c", "--llvm"),
                             ("fast-decompile",)):
                    with self.subTest(setup=setup, consumer=consumer, args=args):
                        status, text, errors, _ = self.both(*args, image)
                        if not consumer:
                            self.assertEqual(status, 0, errors)
                            self.assertNotIn(b"not-decompiled", text)
                            self.assertNotIn(b"left out:", text)
                            self.assertIn(b"return ", text)
                            self.assertNotIn(b"unspecified", text)
                        elif args == ("fast-decompile",):
                            self.assertEqual(status, 0, errors)
                            self.assertIn(b"__gba_swi_unspecified(", text)
                        else:
                            self.assertIn(b"unspecified GBA BIOS register", text + errors)
                            self.assertNotIn(f"return {old};".encode(), text)

    def test_cartridge_bios_division_unused_quotient_can_still_trap(self):
        image = self.root / "div.gba"
        # swi 6 with both operands unknown, then set r0 to a constant.
        image.write_bytes(cartridge(bytes.fromhex("000006ef 6400a0e3 1eff2fe1")))
        for args in (("decompile", "--language=c"),
                     ("decompile", "--language=c", "--llvm"),
                     ("fast-decompile",)):
            with self.subTest(args=args):
                status, text, _, _ = self.both(*args, image)
                self.assertEqual(status, 0, text)
                self.assertNotIn(b"not-decompiled", text)
                self.assertNotIn(b"left out:", text)
                self.assertIn(b"return ", text)
                if args == ("fast-decompile",):
                    self.assertIn(b"__gba_swi_div(r0, r1);", text)
                else:
                    self.assertIn(b"__builtin_trap()", text)
                    if "--llvm" not in args:
                        self.assertIn(b"gba_swi_div(arg0, arg1);", text)
                        self.assertIn(b"(int64_t)numerator / denominator", text)

    def test_cartridge_signed_halfword_access(self):
        image = self.root / "signed.gba"
        for args in (("decompile", "--language=c"),
                     ("decompile", "--language=c", "--llvm"),
                     ("fast-decompile",)):
            # ARM ldrsh reads 0x81 at 0x080000c1, not the halfword 0xfe81.
            data = cartridge(bytes.fromhex("f7 01 5f e1 1e ff 2f e1"))
            data[0xc0:0xc4] = bytes.fromhex("4c 81 fe 55")
            image.write_bytes(data)
            with self.subTest(args=args):
                status, text, _, _ = self.both(*args, image)
                self.assertEqual(status, 0)
                self.assertRegex(text.lower(), rb"return (-127|0xffffff81);")

            # Thumb ldrsh r0,[r3,r2] with r2 set to zero.
            body = bytes.fromhex("01208fe2 12ff2fe1 014b0022 985e7047")
            for address, width in ((0x040000a1, 8), (0x040000a0, 16)):
                with self.subTest(address=hex(address), args=args):
                    image.write_bytes(cartridge(body + address.to_bytes(4, "little")))
                    status, text, _, _ = self.both(*args, image)
                    self.assertEqual(status, 0)
                    self.assertNotIn(b"not-decompiled", text)
                    reads = [line for line in text.splitlines() if b"volatile" in line]
                    self.assertEqual(len(reads), 1, text)
                    self.assertIn(f"int{width}_t".encode(), reads[0])
                    self.assertIn(hex(address).encode(), reads[0].lower())
                    self.assertNotIn(b"return;", text)

    def test_cartridge_rounds_only_the_bus_address(self):
        image = self.root / "align.gba"
        cases = (
            # Thumb ldrh at an odd address and ARM strh at the same byte.
            ("01208fe2 12ff2fe1 014b1888 7047c046", 0x040000a1, 16),
            ("08309fe5 b000c3e1 0600b0e3 1eff2fe1", 0x040000a1, 16),
            # str r0,[r3,#2]! accesses the word at r3 and writes r3+2 to r3.
            ("08309fe5 0200a3e5 0300a0e1 1eff2fe1", 0x040000a0, 32),
        )
        for body, base, width in cases:
            image.write_bytes(cartridge(bytes.fromhex(body) + base.to_bytes(4, "little")))
            for args in (("decompile", "--language=c"),
                         ("decompile", "--language=c", "--llvm"),
                         ("fast-decompile",)):
                with self.subTest(body=body, args=args):
                    status, text, _, _ = self.both(*args, image)
                    self.assertEqual(status, 0)
                    self.assertNotIn(b"not-decompiled", text)
                    accesses = [line.lower() for line in text.splitlines() if b"volatile" in line]
                    self.assertEqual(len(accesses), 1, text)
                    self.assertIn(b"0x40000a0", accesses[0])
                    self.assertIn(f"int{width}_t".encode(), accesses[0])
                    if width == 32:
                        self.assertIn(b"return 0x40000a2;", text.lower())

    def test_cartridge_io_does_not_prove_a_call_target(self):
        # ldr r3, [pc, #-20] reads the GPIO port, then bx r3. The file
        # contains a plausible Thumb target that the device can replace.
        image = self.root / "port.gba"
        data = cartridge(bytes.fromhex("14 30 1f e5 13 ff 2f e1 03 20 70 47"))
        data[0xc4:0xc8] = (0x080000d9).to_bytes(4, "little")
        image.write_bytes(data)
        for args in (("decompile", "--language=c"),
                     ("decompile", "--language=c", "--llvm"),
                     ("fast-decompile",)):
            with self.subTest(args=args):
                status, text, _, _ = self.both(*args, image)
                self.assertEqual(status, 0)
                self.assertIn(b"return ", text)
                self.assertNotIn(b"not-decompiled", text)
                self.assertNotIn(b"sub_80000d8", text.lower())
                self.assertNotIn(b"0x80000d9", text.lower())
                self.assertIn(b"80000c4", text.lower())

    def test_cartridge_guarded_arm_tables(self):
        # Only case zero reaches the BL, cases one and two share a target.
        image = self.root / "cases.gba"
        for jump, slots in [
            ("00f19f97", "e8000008 f4000008 f4000008"),  # ldrls pc,[pc,r0,lsl #2]
            ("00f18f90", "010000ea 030000ea 020000ea"),  # addls pc,pc,r0,lsl #2
        ]:
            data = cartridge(bytes.fromhex(
                f"020050e3 {jump} 070000ea {slots} "
                "10402de9 040000eb 1080bde8 140080e2 1eff2fe1 "
                "0300a0e3 1eff2fe1 2a00a0e3 1eff2fe1"
            ))
            image.write_bytes(data)
            with self.subTest(jump=jump):
                status, text, _, _ = self.both("funcs", "--json", image)
                self.assertEqual(status, 0)
                self.assertIn(0x08000104, {int(f["addr"], 16) for f in json.loads(text)})
            for command in [("fast-decompile",), ("decompile", "--language=c"),
                            ("decompile", "--language=c", "--llvm")]:
                with self.subTest(jump=jump, command=command):
                    status, text, _, _ = self.both(*command, image)
                    self.assertEqual(status, 0, text)
                    self.assertIn(b"sub_8000104", text.lower())
                    self.assertNotIn(b"__builtin_trap", text)
                    self.assertNotIn(b"not followed", text)
                    self.assertNotIn(b"not-decompiled", text)
                    self.assertRegex(text.lower(), rb"return (0x2a|42);")

            # A branch at 0xcc can enter the transfer with unrelated flags.
            data[:4] = (0xea000031).to_bytes(4, "little")
            data[0xcc:0xd0] = (0x0a000000).to_bytes(4, "little")
            image.write_bytes(data)
            with self.subTest(bypass=jump):
                status, text, _, _ = self.both("fast-decompile", image)
                self.assertEqual(status, 0, text)
                self.assertNotIn(b"switch (", text)
                self.assertIn(b"not followed", text)

    def test_cartridge_rotated_function_pointer(self):
        # ldr r3,[pc,#-23] loads the word at 0xc0 rotated right by 8.
        # The byte at 0xc4 is a GPIO register outside the actual read.
        image = self.root / "rotated.gba"
        data = cartridge(bytes.fromhex("17 30 1f e5 13 ff 2f e1 07 30 70 47"))
        data[0xc0:0xc4] = bytes.fromhex("08 d9 00 00")
        image.write_bytes(data)
        self.check_thumb_function(image, 0x80000d9)
        for command in [("fast-decompile",), ("decompile", "--language=c"),
                        ("decompile", "--language=c", "--llvm")]:
            with self.subTest(command=command):
                status, text, _, _ = self.both(*command, image)
                self.assertEqual(status, 0)
                self.assertIn(b"sub_80000d8", text.lower())
                self.assertNotIn(b"not-decompiled", text.lower())
                self.assertNotIn(b"is left out", text.lower())

    def test_discovered_thumb_function_pointer(self):
        # ARM reset code loads a Thumb pointer from a literal pool and
        # branches through r3. The destination has no symbol table entry.
        image = self.root / "thumb.gba"
        image.write_bytes(cartridge(bytes.fromhex(
            "00 30 9f e5 13 ff 2f e1 e1 00 00 08 00 00 00 00 07 30 70 47"
        )))
        self.check_thumb_function(image, 0x80000e1)
        # The literal itself is data.
        status, _, _, _ = self.both("fast-decompile", image, "--func=0x80000d9")
        self.assertNotEqual(status, 0)

    def test_odd_x86_entry(self):
        image = FIXTURES / "types/fixtures/linux_libc_calls_x86"
        status, text, _, _ = self.both("disasm", "--json", image, "--func=0x16e9")
        self.assertEqual(status, 0)
        self.assertEqual(int(json.loads(text)[0]["addr"], 16), 0x16e9)

    def test_not_a_thumb_function_pointer(self):
        image = FIXTURES / "types/fixtures/linux_libc_calls_arm"
        # Size is ARM code. The second halfword of _start is not an entry.
        for address in (0x10401, 0x103ab, 0x1000103a9):
            with self.subTest(address=address):
                option = f"--func={address:#x}"
                status, _, _, _ = self.both("fast-decompile", image, option)
                self.assertNotEqual(status, 0)
                self.assertFalse(self.alone("fast-decompile", image, option))

    def test_listed_elf_entry(self):
        for name in ("mips", "mips64"):
            image = FIXTURES / "safety/fixtures/elf-profiles/binaries" / name
            header = image.read_bytes()[:32]
            width = 4 if header[4] == 1 else 8
            order = "little" if header[5] == 1 else "big"
            entry = int.from_bytes(header[24:24 + width], order)
            with self.subTest(name=name):
                option = f"--func={entry:#x}"
                status, text, _, _ = self.both("fast-decompile", option, image)
                self.assertEqual(status, 0)
                self.assertIn(b"first(", text)
                self.assertNotIn(b"second(", text)
                self.assertTrue(self.alone("fast-decompile", option, image))
                args = ("fast-decompile", image, "--func", f"0X{entry:X}", "-o", "out.c")
                self.assertTrue(self.alone(*args))
                self.assertIn(self.both(*args)[3], text)
                if Path("/dev/full").exists():
                    status, output, error, _ = self.both(
                        "fast-decompile", option, image, "-o", "/dev/full")
                    self.assertEqual(status, 1)
                    self.assertIn(b"cannot write", error)
                    self.assertNotIn(b"Pseudocode written", output)
                # An interior address still needs the session's warning and
                # a temporary entry. An address outside code needs its error.
                for address in (entry + 4, 1):
                    args = ("fast-decompile", f"--func={address:#x}", image)
                    self.assertFalse(self.alone(*args))
                    self.both(*args)

    def test_other_commands_and_options(self):
        for args in ((), ("--version",), ("--help",), ("fast-decompile",),
                     ("fast-decompile", "--help"), ("info", X64), ("funcs", X64),
                     ("fast-decompile", X64, "--func", "main"),
                     ("fast-decompile", X64, "--func"),
                     ("fast-decompile", X64, "--func=--func"),
                     ("fast-decompile", X64, "--func=0x10000000000000000"),
                     ("fast-decompile", X64, "--func=0x1", "--func", "0x2"),
                     ("fast-decompile", X64, "--func", "deadbeef"),
                     ("fast-decompile", X64, "--func", "123"),
                     ("fast-decompile", X64, "--no-symtab"),
                     ("fast-decompile", "--no-debug", X64),
                     ("fast-decompile", X64, "-oout.c"),
                     ("fast-decompile", X64, "-o"),
                     ("fast-decompile", X64, X64),
                     ("fast-decompile", X64, "-o", "out.c", "-o", "out.c"),
                     ("fast-decompile", X64, "-o", "-"),
                     ("--", "fast-decompile", X64)):
            with self.subTest(args=args[:3]):
                self.assertFalse(self.alone(*args))
                self.both(*args)

    def test_arguments_from_a_file(self):
        (self.root / "arguments").write_text(f'fast-decompile "{X64}"')
        self.assertFalse(self.alone("@arguments"))
        self.both("@arguments")
        self.assertFalse(self.alone("fast-decompile", "@arguments"))
        (self.root / "arguments").write_text("0x1")
        self.assertFalse(self.alone("fast-decompile", X64, "--func", "@arguments"))
        self.both("fast-decompile", X64, "--func", "@arguments")

    def test_input_that_cannot_be_read(self):
        (self.root / "empty").touch()
        (self.root / "text").write_text("not a program\n")
        locked = self.root / "locked"
        shutil.copy2(X64, locked)
        locked.chmod(0)
        for name in ("missing", ".", "empty", "text", "locked"):
            with self.subTest(name=name):
                if name == "locked" and os.access(locked, os.R_OK):
                    continue
                self.assertFalse(self.alone("fast-decompile", name))
                self.assertNotEqual(self.both("fast-decompile", name)[0], 0)

    def test_damaged_input(self):
        image = X64.read_bytes()
        for size in (20, 64, 200, 4096, len(image) // 2):
            with self.subTest(size=size):
                (self.root / "cut").write_bytes(image[:size])
                self.both("fast-decompile", "cut")
        # A processor no decoder reads, and a kind of file no loader reads.
        (self.root / "other").write_bytes(image[:18] + b"\xff\xfe" + image[20:])
        for name in ("other", FIXTURES / "types/fixtures/dwarf_mips_bitfields.mips.o"):
            with self.subTest(name=name):
                self.assertTrue(self.alone("fast-decompile", name))
                self.assertNotEqual(self.both("fast-decompile", name)[0], 0)

    def test_without_a_home_directory(self):
        # The user database names it then, which a static program cannot read.
        self.assertFalse(self.alone("fast-decompile", X64, without=("HOME",)))
        self.assertEqual(self.both("fast-decompile", X64, without=("HOME",)),
                         self.both("fast-decompile", X64))

    def test_input_with_a_project(self):
        name = "libc calls"
        shutil.copy2(X64, self.root / name)
        self.assertTrue(self.alone("fast-decompile", name))
        functions = self.both("fast-decompile", name)[1]
        entries = self.run_program(WHOLE, "funcs", name)[1].decode().splitlines()
        main = next(line.split()[0] for line in entries if line.split()[-1:] == ["main"])
        selected = ("fast-decompile", name, "--func", main)
        self.assertTrue(self.alone(*selected))
        self.assertIn(b"main(", self.both(*selected)[1])
        renaming = self.run_program(WHOLE, "rename", name, "--func", "main", "--to", "renamed_main")
        self.assertEqual(renaming[0], 0, renaming)
        self.assertFalse(self.alone("fast-decompile", name))
        self.assertFalse(self.alone(*selected))
        self.assertIn(b"renamed_main(", self.both(*selected)[1])
        renamed = self.both("fast-decompile", name)[1]
        self.assertIn(b"renamed_main", renamed)
        self.assertNotEqual(renamed, functions)
        # The project is the file's, whatever name leads to it.
        (self.root / "link").symlink_to(name)
        self.assertFalse(self.alone("fast-decompile", "link"))
        self.both("fast-decompile", "link")

    def test_output_that_cannot_be_written(self):
        self.assertNotEqual(self.both("fast-decompile", X64, "-o", "no directory/out.c")[0], 0)
        self.assertNotEqual(self.both("fast-decompile", X64, "-o", ".")[0], 0)
        if not Path("/dev/full").exists():
            return
        self.assertNotEqual(self.both("fast-decompile", X64, "-o", "/dev/full")[0], 0)
        statuses = []
        for program in (WHOLE, ENTRY):
            with open("/dev/full", "wb") as full:
                statuses.append(self.run_program(program, "fast-decompile", X64, stdout=full))
        self.assertEqual(statuses[1], statuses[0])
        self.assertNotEqual(statuses[0][0], 0)

    def test_the_program_is_found_through_links(self):
        links = self.root / "links"
        links.mkdir()
        (links / "nd").symlink_to(ENTRY)
        self.assertEqual(self.run_program(links / "nd", "--version"),
                         self.run_program(WHOLE, "--version"))
        # Found by its name alone, in the directories of the search path.
        found = subprocess.run(["nd", "--version"], cwd=self.root, capture_output=True,
                               env=dict(os.environ, PATH=str(links)), timeout=60)
        self.assertEqual(found.returncode, 0, found.stderr)

    def test_git_runs_the_program_people_run(self):
        git = shutil.which("git")
        if not git:
            self.skipTest("git is not installed")
        subprocess.run([git, "init", "-q", self.root / "work"], check=True)
        status, text, _ = self.run_program(ENTRY, "setup-git", "work")
        self.assertEqual(status, 0)
        driver = subprocess.run([git, "-C", self.root / "work", "config", "merge.neverd.driver"],
                                check=True, capture_output=True, text=True).stdout.strip()
        self.assertTrue(driver.startswith(f'"{ENTRY}" merge-project '), driver)
        self.assertIn(driver.encode(), text)


if __name__ == "__main__":
    unittest.main()

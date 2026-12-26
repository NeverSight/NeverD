"""Exercise neverd-fast-check against small generated x64 ELF images."""

from __future__ import annotations

import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest


def executable(code: bytes, writable: bool = False, base: int = 0x400000) -> bytes:
    """An executable entry with a separate optional zero-filled data page."""
    header = struct.pack(
        "<16sHHIQQQIHHHHHH", b"\x7fELF\x02\x01\x01", 2, 62, 1, base + 0x1000,
        64, 0, 0, 64, 56, 1 + writable, 0, 0, 0,
    )
    size = 0x1000 + len(code)
    text = struct.pack("<IIQQQQQQ", 1, 5, 0, base, base, size, size, 0x1000)
    data = b""
    if writable:
        data = struct.pack(
            "<IIQQQQQQ", 1, 6, 0x2000, base + 0x2000, base + 0x2000,
            0x1000, 0x1000, 0x1000,
        )
    image = (header + text + data).ljust(0x1000, b"\0") + code
    return image.ljust(0x3000, b"\0") if writable else image


def portable(code: bytes, bits: int, data: bytes = b"", config: int = 0) -> bytes:
    """A Windows image with `code` at 0x1000 from its base, where it starts,
    and a page of `data` at 0x2000: constants with a load configuration
    `config` bytes into them, or variables."""
    wide = bits == 64
    directories = [(0, 0)] * 16
    if config:
        directories[10] = (0x2000 + config, 0x140)
    optional = struct.pack("<HBBIIIII", 0x20B if wide else 0x10B, 14, 0, 0x200, 0x200, 0,
                           0x1000, 0x1000)
    optional += struct.pack("<Q", 0x140000000) if wide else struct.pack("<II", 0x2000, 0x400000)
    optional += struct.pack("<IIHHHHHHIIIIHH", 0x1000, 0x200, 6, 0, 0, 0, 6, 0, 0, 0x3000, 0x400,
                            0, 3, 0x4000 if wide else 0)
    optional += struct.pack("<QQQQII" if wide else "<IIIIII", 0x100000, 0x1000, 0x100000, 0x1000,
                            0, 16)
    optional += b"".join(struct.pack("<II", *entry) for entry in directories)
    sections = struct.pack("<8sIIIIIIHHI", b".text", 0x200, 0x1000, 0x200, 0x400, 0, 0, 0, 0,
                           0x60000020)
    sections += struct.pack("<8sIIIIIIHHI", b".rdata" if config else b".data", 0x1000, 0x2000,
                            0x200, 0x600, 0, 0, 0, 0, 0x40000040 if config else 0xC0000040)
    header = b"MZ".ljust(0x3C, b"\0") + struct.pack("<I", 0x40) + b"PE\0\0"
    header += struct.pack("<HHIIIHH", 0x8664 if wide else 0x14C, 2, 0, 0, 0, len(optional),
                          0x22 if wide else 0x102)
    return ((header + optional + sections).ljust(0x400, b"\0") +
            code.ljust(0x200, b"\xcc") + data.ljust(0x200, b"\0"))


CHECKER = os.environ.get("NEVERD_FAST_CHECK") or shutil.which("neverd-fast-check")


@unittest.skipUnless(CHECKER, "set NEVERD_FAST_CHECK to the built checker")
class FastCheckTests(unittest.TestCase):
    def run_blocks(self, source, *options, writable=False, base=0x400000):
        with tempfile.TemporaryDirectory() as tmp:
            image = Path(tmp) / "block-fixture.elf"
            image.write_bytes(executable(bytes.fromhex(source) + b"\xc3", writable, base))
            result = subprocess.run(
                [CHECKER, "--only", f"{base + 0x1000:x}", "--trials", "2", *options, image],
                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            )
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("mismatching blocks 0", result.stdout)
        return result.stdout

    def check(self, source, *options, writable=False):
        result = self.run_blocks(source, *options, writable=writable)
        self.assertIn("functions evaluated 1, refused 0; blocks 1,", result)
        return result

    def test_edges_are_separate_from_data(self):
        jump = self.run_blocks("eb00")
        self.assertIn("verified direct jumps without data 1", jump)
        self.assertIn("values compared 2;", jump)  # Only the two return trials.
        branch = self.run_blocks("74019090")
        self.assertIn("verified nop fallthroughs without data 1", branch)
        self.assertIn("blocks 3, checked 3, skipped 0", branch)

    def test_incomplete_walk(self):
        # A far transfer depends on a runtime selector. Check the other arm.
        result = self.run_blocks("7403 ff6808 b801000000")
        self.assertIn("partial walks with isolated gaps 1", result)
        self.assertIn("blocks 3, checked 2, skipped 1", result)
        self.assertIn("an unlifted terminal instruction", result)
        # A gap on its own has no independently checkable block.
        self.assertIn("functions evaluated 0, refused 1", self.run_blocks("ff6808"))

    def test_values(self):
        # Every fixture ends in a return appended by check().
        for code in [
            "0f1007 0f1106 488b4608",  # Store a vector and read its high half.
            "0f1007 0f14c0 0f1106",  # Interleave the low lanes in place.
            "88cc 0fb6c4",  # Overwrite and read AH.
            "488b07 488b00",  # Read through a pointer.
            "65488b0425 30000000",  # Thread-local load.
            "f0480fc107 488b07",  # Atomic add, then reload.
            "f048830f01 488b07",  # Atomic OR, then reload.
            "f048832700 0f94c0 488b07",  # Atomic AND, then use ZF and reload.
            "f0480fb10f 488b07",  # Compare-exchange, then reload.
            "488b07 f0480fb10f 488b07",  # Successful compare-exchange.
            "f30f1007 f30f584704 f30f1106",  # Scalar float add and store.
            "f30f5ac0 0f5bc0",  # Widen one lane before a packed conversion.
            "f20f5ac0 0f5bc0",  # Narrow one lane before a packed conversion.
            "0f2ec1 0f92c0 0fb6c0",  # Compare, then read carry.
            "0f2ec1 0f9ac0 0fb6c0",  # Compare, then read unordered parity.
            "0f2807 0f2906",  # Aligned vector load and store.
            "c5f976c0 c4e2f98e0f 488b4708",  # Both masked qwords are stored.
            "488907 c5f9efc0 c4e2798e0f 488b07",  # No active lanes, read the prior word.
            "31 FF c5f9efc0 c4e2798e0f",  # No active lane touches the null address.
            "31d2 89c8 bb07000000 f7f3",  # Unsigned division by seven.
            "89c8 99 b907000000 f7f9",  # Signed division by seven.
            "31d2 89c8 b902000000 f7f9",  # Signed, of a number without one, by two.
            "660fdcc1 0f1107",  # Saturating addition of unsigned byte lanes.
        ]:
            with self.subTest(code=code):
                result = self.check(code)
                self.assertRegex(result, r"checked 1, skipped 0; values compared [1-9]")

    def test_scalar_arithmetic_uses_target_nan_bits(self):
        # Seed both lanes with known bits. Read the result as an integer:
        # equal NaN classes do not imply equal register contents.
        for prefix, fmt in [("f3", "<f"), ("f2", "<d")]:
            inf = float("inf")
            for insn, x, y in [
                ("59c1", 0.0, inf),  # zero times infinity
                ("5ec0", 0.0, 1.0),  # zero divided by itself
                ("58c1", inf, -inf),
                ("5cc1", inf, inf),
                ("51c1", 4.0, -1.0),  # square root reads the second operand
                ("5ec1", 3.0, 2.0),  # operand order matters
            ]:
                with self.subTest(prefix=prefix, insn=insn):
                    left = struct.pack(fmt, x).ljust(8, b"\0").hex()
                    right = struct.pack(fmt, y).ljust(8, b"\0").hex()
                    text = self.check(
                        f"48b8{left} 66480f6ec0 48b8{right} 66480f6ec8 "
                        f"{prefix}0f{insn} 66480f7ec0"
                    )
                    self.assertRegex(text, r"checked 1, skipped 0; values compared [1-9]")

        # Different NaN payloads in both sources, in both operand orders.
        for insn in ["f20f58c1", "f20f58c8"]:
            with self.subTest(insn=insn):
                text = self.check(
                    "48b8010000000000f87f 66480f6ec0 "
                    "48b8020000000000f8ff 66480f6ec8 " + insn
                )
                self.assertRegex(text, r"checked 1, skipped 0; values compared [1-9]")

    def test_ordered_string_transfers(self):
        for code in [
            "b904000000 f348a5 488b47f8",  # Four words, then read back.
            "b904000000 f3aa",  # Fill with the low byte.
            "b900000000 bf00000000 be00000000 f3a4",  # No access for zero count.
            "488d7e01 b904000000 f3a4 488b06",  # Overlapping ranges.
            "0fae1f 0fae17 8b07",  # Store, reload and read MXCSR.
        ]:
            with self.subTest(code=code):
                self.assertRegex(self.check(code), r"checked 1, skipped 0; values compared [1-9]")
        # An invalid destination and an unbounded count fail explicitly.
        for code in ["bf00000000 b901000000 f3aa", "b9ffffffff f3a4"]:
            self.assertIn("checked 0, skipped 1", self.check(code))

    def test_long_supplemental_path(self):
        # More distinct writes than the ordinary image-only path can hold.
        stores = "".join(
            "488987" + struct.pack("<I", offset).hex() for offset in range(0, 640, 8)
        )
        image = self.check(stores, "--image-only", writable=True)
        self.assertIn("checked 0, skipped 1", image)
        result = self.check(stores + "488b07", writable=True)
        self.assertIn("checked with supplemental memory 1", result)
        self.assertRegex(result, r"values compared [1-9]")

    def test_supplemental_memory_is_separate(self):
        chain = "488b05 f90f0000 488b00"  # Follow a zero word in writable data.
        self.assertIn("checked 0, skipped 1", self.check(chain, "--image-only", writable=True))
        result = self.check(chain, writable=True)
        self.assertIn("checked with supplemental memory 1", result)
        self.assertIn("of which tested with mutable globals 1", result)
        # Reading a byte first fixes its value for the rest of the trial.
        partial = "8a0d fa0f0000 488b05 f30f0000 488b00"
        self.assertIn("checked 0, skipped 1", self.check(partial, writable=True))

    def test_adjacent_compact_pointers(self):
        # Follow both halves of a single word as separate pointers.
        code = "8b07 8b4f04 8b00 8b09"
        high = 0x100400000
        self.assertIn("checked 0, skipped 1", self.run_blocks(code, "--image-only", base=high))
        result = self.run_blocks(code, base=high)
        self.assertIn("checked with supplemental memory 1", result)
        self.assertRegex(result, r"values compared [1-9]")
        # A low image precludes adding the overlapping compact mapping.
        self.assertIn("checked 0, skipped 1", self.check(code))

    def test_narrow_arguments_and_results(self):
        # The convention says nothing of the register above a narrow value:
        # it still holds what was in it before, which the route leaves out.
        for code in [
            "b001",  # A result written over what the caller left.
            "488907 b001",  # Over a value that was made to be stored.
            "85c9 0f95c3 89d8",  # A condition copied from another register.
            "40b601 ffd0",  # An argument of a call through a pointer.
            "80c901 ffd0",  # Bits changed in place: the whole register.
        ]:
            with self.subTest(code=code):
                self.assertRegex(self.run_blocks(code), r"skipped 0; values compared [1-9]")

    def test_checked_alignment_of_a_memory_operand(self):
        # Packed arithmetic written as plain operations checks its operand's
        # address by itself, and the store after it is compared as well.
        self.assertRegex(self.check("0f5907 0f1106"),
                         r"checked 1, skipped 0; values compared ([4-9]|\d{2})")

    def test_fused_subtraction_of_a_nan(self):
        # The instruction gives the addend's NaN back with its sign. The graph
        # negates the addend first. Only a NaN's bits may differ for that.
        for addend, value in [(0x7FC00001, "nan"), (0x40400000, "number")]:
            with self.subTest(value=value):
                code = "".join(
                    f"b8{struct.pack('<I', bits).hex()} 660f6e{register} "
                    for bits, register in [(0x3F800000, "c0"), (0x40000000, "c8"), (addend, "d0")]
                )
                result = self.check(code + "c4e271abc2 660f7ec0")
                self.assertRegex(result, r"checked 1, skipped 0; values compared [1-9]")

    def run_windows(self, image, only):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "block-fixture.exe"
            path.write_bytes(image)
            result = subprocess.run(
                [CHECKER, "--only", f"{only:x}", "--trials", "2", path],
                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            )
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("mismatching blocks 0", result.stdout)
        self.assertRegex(result.stdout, r"skipped 0; values compared [1-9]")

    def test_guarded_calls_go_where_the_register_says(self):
        # The load configuration names the slot at 0x140002000 as the one
        # guarded calls go through, to the address in rax: mov rax, [rcx];
        # sub rsp, 0x28; call *0x140002000; add rsp, 0x28; ret. The slot
        # holds the address of the lone return after the function.
        code = bytes.fromhex("488b01 4883ec28 ff15f30f0000 4883c428 c3 c3")
        config = struct.pack("<I", 0x140).ljust(0x78, b"\0") + struct.pack("<Q", 0x140002000)
        config = config.ljust(0x90, b"\0") + struct.pack("<I", 0x100)
        data = struct.pack("<Q", 0x140001012).ljust(0x40, b"\0") + config
        self.run_windows(portable(code, 64, data, 0x40), 0x140001000)

    def test_a_callee_takes_its_argument_off_the_stack(self):
        # push ecx; call *eax; mov dword [esp+4], 2; ret. Only the return
        # says that the callee removed the word pushed for it.
        self.run_windows(portable(bytes.fromhex("51 ffd0 c744240402000000 c3"), 32), 0x401000)

    def test_unmodeled_effects_are_visible(self):
        for code in [
            "488b0425 00000000",  # Null read.
            "31 FF c5f976c0 c4e2f98e0f",  # Active masked stores to null.
            "31d231c9f7f1",  # Zero divisor.
            "cc",  # Debug trap.
            "0f31",  # Timestamp.
            "488907 0f31",  # An earlier store does not hide a later skip.
        ]:
            with self.subTest(code=code):
                result = self.check(code)
                self.assertIn("checked 0, skipped 1", result)
                self.assertIn("skipped 1: ", result)


if __name__ == "__main__":
    unittest.main()

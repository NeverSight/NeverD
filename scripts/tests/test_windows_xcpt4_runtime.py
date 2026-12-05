import struct
import unittest
from dataclasses import replace

from scripts import windows_xcpt4_runtime as runtime
from scripts.windows_xcpt4_debugger import read_observations


class XCPT4PrintChecks(unittest.TestCase):
    def setUp(self):
        self.base = 0x400000
        self.bp = 0x12fef8
        self.sites = {0x15ba: (0xa000, b"opening\0"),
                      0x1642: (0xa100, b"failed, count = %d\n\0"),
                      0x1651: (0xa200, b"succeeded\n\0"),
                      0x4570: (0xace8, b"end\0")}
        self.targets = {slot: 0x10000000 + slot for slot in runtime.IMPORTS}
        iat = bytearray(runtime.IAT[1])
        for slot, target in self.targets.items():
            struct.pack_into("<I", iat, slot - runtime.IAT[0], target)
        self.calls = []
        for rva in (0x15ba, 0x1651, 0x4570):
            fmt, literal = self.sites[rva]
            enter = runtime.PrintCall(
                self.base + runtime.PRINTF, self.bp, self.bp - runtime.LOCAL_BYTES - 8,
                1, 2, 3, self.bp - 16, self.base + rva, self.base + fmt,
                bytes(runtime.FRAME_BYTES), bytes(iat), literal.ljust(runtime.FORMAT_BYTES, b"\0"))
            self.calls.extend([("enter", enter),
                               ("leave", replace(enter, pc=self.base + runtime.PRINTF_RET))])

    def verify(self, calls):
        return runtime.check_calls(calls, self.sites, self.base, self.bp, self.targets)

    def test_requires_every_reached_call_in_order(self):
        self.assertEqual(self.verify(self.calls)["checked_returns"], 3)
        for rows in (self.calls[:-1], self.calls[:2] + self.calls[4:],
                     self.calls[:2] + self.calls, self.calls[2:4] + self.calls[:2] + self.calls[4:]):
            with self.subTest(count=len(rows)), self.assertRaises(ValueError):
                self.verify(rows)

    def test_physical_return_preserves_frame_registers_and_iat(self):
        ret = self.calls[1][1]
        for changed in ({"bx": 0}, {"chain": 0}, {"sp": ret.sp + 4},
                        {"frame": ret.frame[:-1] + b"!"}, {"iat": ret.iat[:-1] + b"!"},
                        {"format_bytes": ret.format_bytes[:-1] + b"!"}):
            with self.subTest(field=next(iter(changed))), self.assertRaises(ValueError):
                self.verify([self.calls[0], ("leave", replace(ret, **changed)), *self.calls[2:]])

    def test_matching_entry_and_return_still_require_the_selected_provider_and_format(self):
        for field in ("iat", "format_bytes", "format_pointer"):
            replacement = {"iat": bytes(runtime.IAT[1]), "format_bytes": bytes(runtime.FORMAT_BYTES),
                           "format_pointer": self.base}[field]
            both = [(name, replace(row, **{field: replacement})) for name, row in self.calls[:2]]
            with self.subTest(field=field), self.assertRaises(ValueError):
                self.verify(both + self.calls[2:])

    def test_partial_or_unreadable_debugger_data_refuses(self):
        for log in ("NDX stop scalar_wait " + "0 " * 12,
                    "NDX print enter " + "0 " * 9 + "\nNDX frame\n00000000  ????????",
                    "NDX print enter " + "0 " * 9 + "\nNDX frame\nNDX end"):
            with self.subTest(log=log), self.assertRaises(ValueError):
                read_observations(log)


if __name__ == "__main__":
    unittest.main()

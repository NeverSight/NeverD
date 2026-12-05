import struct
import unittest
from dataclasses import replace

from scripts import windows_xcpt4_runtime as runtime
from scripts.windows_xcpt4_debugger import read_observations, thread_observations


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


class XCPT4StdioChecks(unittest.TestCase):
    def test_first_printf_requires_both_physical_calls_and_all_six_formatter_words(self):
        base, bp, sp, stream = 0x400000, 0x12ff00, 0x12fdd0, 0x73081000
        raise_target = 0x74001000
        targets = {0x80fc: 0x73001200, 0x80f8: 0x73005600, runtime.RAISE_SLOT: raise_target}
        options = (0x24, 0)
        fmt = base + 0xa000
        first = runtime.Stop(base + 0x15b5, bp, sp, 0, sp + 4, 0xffffffff, 0, bp - 16,
                             fmt, 0, 0, 0, raise_target)
        returned = replace(first, pc=base + 0x15ba, ax=24)
        bindings = (raise_target, targets[runtime.FORMAT_SLOT])
        arguments = (*options, stream, fmt, 0, sp + 4)
        rows = [
            runtime.StdioStop(targets[0x80fc], sp - 36, sp - 8, 0,
                              (base + 0x460e, 1, fmt, 0, sp + 4, 0, 0), options, *bindings),
            runtime.StdioStop(base + 0x460e, sp - 32, sp - 8, stream, (0,) * 7, options, *bindings),
            runtime.StdioStop(base + 0x45df, sp - 64, sp - 40, 0, (*arguments, 0), options, *bindings),
            runtime.StdioStop(targets[0x80f8], sp - 68, sp - 40, 0,
                              (base + 0x45e5, *arguments), options, *bindings),
            runtime.StdioStop(base + 0x45e5, sp - 64, sp - 40, 24, (0,) * 7, options, *bindings),
        ]
        names = [name for name, _ in runtime.STDIO_POINTS]
        header = "Start of exception test\n"

        def verify(current, result=returned, stdout=header, literal=header.encode() + b"\0"):
            return runtime.check_stdio(list(zip(names, current)), base, targets, first,
                                       result, literal, stdout)

        self.assertEqual(verify(rows)["va_list_frame_offset"], -300)
        for index, name in enumerate(names):
            with self.subTest(stop=name), self.assertRaisesRegex(ValueError, f"RaiseException binding at {name}"):
                changed = rows.copy()
                changed[index] = replace(rows[index], raise_target=targets[0x80f8])
                verify(changed)
            with self.subTest(stop=name), self.assertRaisesRegex(ValueError, f"vfprintf binding at {name}"):
                changed = rows.copy()
                changed[index] = replace(rows[index], format_target=raise_target)
                verify(changed)
        for count in (0, len(header) - 1, len(header) + 1, runtime.MASK):
            with self.subTest(count=count), self.assertRaisesRegex(ValueError, "character count"):
                verify([*rows[:-1], replace(rows[-1], ax=count)], replace(returned, ax=count))
        with self.assertRaisesRegex(ValueError, "first printf output"):
            verify(rows, stdout=header[1:])
        with self.assertRaisesRegex(ValueError, "without conversions"):
            verify(rows, literal=b"%s\n\0")
        for index, change in ((0, {"pc": targets[0x80f8]}), (1, {"ax": stream + 4}),
                              (2, {"pc": base + 0x45de}), (2, {"sp": sp - 68}),
                              (3, {"options": (0, 0)}), (3, {"bp": sp - 8}),
                              (4, {"sp": sp - 68}), (4, {"ax": 0})):
            with self.subTest(index=index, change=change), self.assertRaises(ValueError):
                changed = rows.copy()
                changed[index] = replace(rows[index], **change)
                verify(changed)
        for position, size in ((2, len(arguments)), (3, len(arguments) + 1)):
            for index in range(size):
                with self.subTest(stop=names[position], formatter_word=index), self.assertRaises(ValueError):
                    changed = rows.copy()
                    words = list(rows[position].stack)
                    words[index] += 4
                    changed[position] = replace(rows[position], stack=tuple(words))
                    verify(changed)


class XCPT4DispatchChecks(unittest.TestCase):
    def test_replaced_raise_slot_at_a_caller_checkpoint_is_reported(self):
        base = 0x400000
        targets = {slot: 0x70000000 + slot for slot in runtime.IMPORTS}
        rows = []
        for name, location in runtime.POINTS:
            pc = targets[location.slot] if isinstance(location, runtime.ImportEntry) else base + location
            rows.append((name, runtime.Stop(pc, *(0,) * 11, targets[runtime.RAISE_SLOT])))
        for index, (name, original) in enumerate(rows):
            if name not in ("first_return", "raise_continue", "filter_continue"):
                continue
            changed = rows.copy()
            changed[index] = (name, replace(original, raise_target=targets[0x80f8]))
            with self.subTest(stop=name), self.assertRaisesRegex(ValueError, f"RaiseException binding at {name}"):
                runtime.check_points(changed, base, targets)

    @staticmethod
    def stop(label):
        return "NDX stop " + label + " " + " ".join(["0"] * 9 + ["c0000095", "0", "0", "74001000"])

    def test_both_debuggers_require_the_guest_exception_before_the_filter(self):
        for native in (False, True):
            event = ("(694.24): Integer overflow - code c0000095 (first chance)" if native else
                     "0024:trace:seh:dispatch_exception code=c0000095 (EXCEPTION_INT_OVERFLOW) flags=0 addr=7B6A29BB")
            host = "" if native else event.replace("addr=7B6A29BB", "addr=000000007B6A29BB")
            for mode in ("continue", "handle"):
                start = self.stop("raise_" + mode + "_entry")
                end = self.stop("filter_" + mode)
                for events, succeeds in (([host, event], True), ([host], False),
                                         ([event.replace("c0000095", "c0000005")], False),
                                         ([event, event], False)):
                    with self.subTest(mode=mode, events=events):
                        log = "\n".join([start, *events, end])
                        if succeeds:
                            self.assertEqual(len(read_observations(log)[0]), 2)
                        else:
                            with self.assertRaisesRegex(ValueError, "first-chance"):
                                read_observations(log)

    def test_only_exceptions_on_the_observed_thread_qualify(self):
        main = self.stop("raise_handle_entry")
        end = self.stop("filter_handle")
        for native, thread, event in (
            (True, "NDX thread 00000024", "(678.54): Integer overflow - code c0000095 (first chance)"),
            (False, r'0024:trace:loaddll:build_module Loaded L"C:\\tmp\\subject.exe" at 00400000: native',
             "0054:trace:seh:dispatch_exception code=c0000095 (EXCEPTION_INT_OVERFLOW) flags=0 addr=7B6A29BB"),
        ):
            with self.subTest(native=native):
                log = "\n".join([thread, main, event, end])
                scoped = thread_observations(log, "subject.exe", native)
                with self.assertRaisesRegex(ValueError, "first-chance"):
                    read_observations(scoped)
                with self.assertRaises(ValueError):
                    thread_observations(main + "\n" + end, "subject.exe", native)


if __name__ == "__main__":
    unittest.main()

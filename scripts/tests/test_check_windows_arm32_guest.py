import tempfile
import unittest
from pathlib import Path

from scripts.check_windows_arm32_guest import unpack


class ArmGuestTests(unittest.TestCase):
    def test_requires_a_complete_fresh_capture(self):
        data = (b"boot\r\nARM32-BEGIN\r\nARM32 0.rc MAo=\r\n"
                b"ARM32 0.out b2sK\r\nARM32 0.err \r\nARM32-END\r\n")
        with tempfile.TemporaryDirectory() as tmp:
            result = Path(tmp) / "results"
            unpack(data, result, 1)
            self.assertEqual((result / "0.out").read_bytes(), b"ok\n")
            self.assertEqual((result / "0.err").read_bytes(), b"")
            for case in (data + data, data[:-12], data.replace(b"0.out", b"1.out"),
                         data.replace(b"0.err", b"0.rc"), data.replace(b"MAo=", b"?!"),
                         data.replace(b"0.out", b"../0.out")):
                with self.assertRaises(ValueError):
                    unpack(case, Path(tmp) / "rejected", 1)
            self.assertFalse((Path(tmp) / "0.out").exists())

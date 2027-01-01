import importlib.util
from pathlib import Path
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import stage_windows_python_dll as stage


def pe_bytes(machine: int) -> bytes:
    dos = bytearray(b"MZ" + b"\0" * 62)
    struct.pack_into("<I", dos, 0x3C, 64)
    return bytes(dos) + b"PE\0\0" + struct.pack("<H", machine) + b"\0" * 20


class StageWindowsPythonDllTests(unittest.TestCase):
    def test_matching_source_is_kept(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "sdk" / "python312.dll"
            source.parent.mkdir()
            source.write_bytes(pe_bytes(0xAA64))
            self.assertEqual(stage.select_python_dll(source, "ARM64", []), source)

    def test_host_x64_dll_is_replaced_by_arm64_embeddable_runtime(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "host" / "python312.dll"
            source.parent.mkdir()
            source.write_bytes(pe_bytes(0x8664))
            wrong = root / "embed-x64"
            wrong.mkdir()
            (wrong / "python312.dll").write_bytes(pe_bytes(0x8664))
            arm = root / "embed-arm64"
            arm.mkdir()
            (arm / "python312.dll").write_bytes(pe_bytes(0xAA64))
            selected = stage.select_python_dll(source, "ARM64", [wrong, arm])
            self.assertEqual(selected, arm / "python312.dll")

    def test_missing_target_runtime_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "python312.dll"
            source.write_bytes(pe_bytes(0x8664))
            with self.assertRaisesRegex(SystemExit, "0x8664, expected 0xaa64"):
                stage.select_python_dll(source, "ARM64", [])

    def test_main_copies_selected_dll(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / "host" / "python312.dll"
            source.parent.mkdir()
            source.write_bytes(pe_bytes(0x8664))
            arm = root / "embed-arm64"
            arm.mkdir()
            (arm / "python312.dll").write_bytes(pe_bytes(0xAA64))
            dest = root / "bin"
            stage.main(["--target", "ARM64", "--source", str(source),
                        "--destination", str(dest), "--search-dir", str(arm)])
            self.assertEqual(stage.pe_machine(dest / "python312.dll"), 0xAA64)

    def test_verify_runtime_dir_rejects_other_architecture(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "python312.dll").write_bytes(pe_bytes(0xAA64))
            (root / "_ctypes.pyd").write_bytes(pe_bytes(0x8664))
            (root / "vcruntime140.dll").write_bytes(pe_bytes(0x8664))
            with self.assertRaisesRegex(SystemExit, "_ctypes.pyd has PE machine 0x8664"):
                stage.verify_runtime_dir(root, "ARM64")
            (root / "_ctypes.pyd").write_bytes(pe_bytes(0xAA64))
            stage.verify_runtime_dir(root, "arm64")


if __name__ == "__main__":
    unittest.main()

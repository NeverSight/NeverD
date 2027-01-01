"""Check the actual CLI in a feature-disabled SDK build."""

from __future__ import annotations

import argparse
import gzip
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest


class DisabledExecutionCLI(unittest.TestCase):
    executable: Path | None = None

    @classmethod
    def setUpClass(cls) -> None:
        if cls.executable is None:
            raise unittest.SkipTest("a feature-disabled CLI path is required")

    def check_environment(self, environment: dict[str, object]) -> None:
        with tempfile.TemporaryDirectory(prefix="neverd-disabled-") as directory:
            configuration = Path(directory) / "execution.json"
            configuration.write_text(
                json.dumps({"environment": environment}), encoding="utf-8"
            )
            result = subprocess.run(
                [str(self.executable), "execution", str(configuration)],
                input='{"id":"run","op":"run"}\n',
                capture_output=True,
                text=True,
                timeout=15,
            )
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("disabled", result.stderr.lower())
        self.assertEqual(result.stdout, "")

    def test_buffer_startup_reports_disabled_execution(self) -> None:
        self.check_environment({"kind": "buffer"})

    def test_kernel_startup_reports_disabled_before_resolving_providers(self) -> None:
        self.check_environment({"kind": "linux-kernel", "module_id": "missing",
                                "kernel_id": "gki", "dependency_ids": ["transport"]})

    def test_android_boot_configuration_is_available_without_execution(self) -> None:
        config = (b"CONFIG_ARM64=y\nCONFIG_IKCONFIG=y\nCONFIG_USB=m\n"
                  b"# CONFIG_KALLSYMS_ALL is not set\n")
        packed = gzip.compress(config, mtime=0)
        record = b"IKCFG_ST" + packed + b"IKCFG_ED"
        image = bytearray(4096)
        struct.pack_into("<I", image, 0, 0x14000010)
        struct.pack_into("<Q", image, 16, len(image))
        image[56:60] = b"ARM\x64"
        struct.pack_into("<I", image, 64, 0xD65F03C0)
        image[256:256 + len(record)] = record
        kernel = gzip.compress(image, mtime=0)
        boot = bytearray(4096)
        boot[:8] = b"ANDROID!"
        struct.pack_into("<I", boot, 8, len(kernel))
        struct.pack_into("<I", boot, 20, 1584)
        struct.pack_into("<I", boot, 40, 4)
        with tempfile.TemporaryDirectory(prefix="neverd-disabled-") as directory:
            path = Path(directory) / "boot.img"
            path.write_bytes(boot + kernel)
            command = [str(self.executable), "headers", "--kernel-config"]
            self.assertEqual(subprocess.check_output([*command, str(path)], timeout=15), config)
            report = json.loads(subprocess.check_output(
                [*command, "--json", str(path)],
                timeout=15,
            ))
            # A configuration marker alone cannot identify a raw kernel.
            raw = Path(directory) / "Image"
            raw.write_bytes(image)
            missing = subprocess.run(
                [*command, str(raw)], capture_output=True, timeout=15,
            )
            self.assertNotEqual(missing.returncode, 0)
            self.assertFalse(missing.stdout)
            self.assertIn(b"no embedded Linux IKCONFIG", missing.stderr)
            banner = b"Linux version 6.12.0-test (test@build) (cc) #1 SMP\n\0"
            image[512:512 + len(banner)] = banner
            raw.write_bytes(image)
            self.assertEqual(subprocess.check_output([*command, str(raw)], timeout=15), config)
        self.assertEqual(report["text"].encode(), config)
        self.assertEqual(report["sha256"], hashlib.sha256(config).hexdigest())
        self.assertEqual(report["gzip_hex"], packed.hex())
        self.assertEqual(report["gzip_offset"], 264)
        self.assertEqual(report["options"], {
            "CONFIG_ARM64": "y", "CONFIG_IKCONFIG": "y",
            "CONFIG_USB": "m", "CONFIG_KALLSYMS_ALL": "n",
        })

    def test_driver_startup_reports_disabled_before_opening_the_image(self) -> None:
        self.check_environment(
            {"kind": "windows-driver", "image": "not-provided.sys"}
        )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--neverd", type=Path, required=True)
    options, remaining = parser.parse_known_args()
    DisabledExecutionCLI.executable = options.neverd.resolve(strict=True)
    unittest.main(argv=[__file__, *remaining])

"""Exercise the installed processor, not the build tree or a registered plugin."""

from contextlib import chdir
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from unittest.mock import patch

from processor_plugins_test import ok, source, worker


def check_python_framework(app: Path, logs: bytes) -> None:
    # A delayed load can retain the original absolute install name in addition
    # to the relocated LC_LOAD_DYLIB. otool -L alone cannot detect that.
    images = [line for line in logs.splitlines()
              if b"/Python.framework/" in line and line.endswith(b"/Python")]
    framework = app / "Contents/Frameworks/Python.framework/Versions/Current/Python"
    assert len(images) == 1 and images[0].endswith(os.fsencode(framework.resolve(strict=True))), images


def check(prefix: Path) -> Path:
    suffix = ".exe" if os.name == "nt" else ""
    cli = prefix / "bin" / ("neverd" + suffix)
    executable = prefix / "bin" / ("neverd-worker" + suffix)
    if sys.platform == "darwin":
        app = prefix / "NeverD.app"
        subprocess.run(["codesign", "--verify", "--deep", "--strict", app], check=True)
        executable = app / "Contents/MacOS/neverd-worker"
        plugin = app / "Contents/Resources/plugins/architectures/zenella/zenella.py"
    else:
        plugin, = prefix.glob("*/plugins/architectures/zenella/zenella.py")
    # The generator is the only step that uses the test interpreter.
    with tempfile.TemporaryDirectory() as folder, chdir(folder):
        sample = Path(folder) / "Zen 2.bin"
        subprocess.run([sys.executable, "-I", "-B", plugin.with_name("architecture_demo.py"),
                        sample], check=True)
        env = {k: v for k, v in os.environ.items() if not k.startswith(
            ("PYTHON", "NEVERD_", "LD_", "DYLD_", "QT_", "QML", "VIRTUAL_ENV"))}
        env["PATH"] = str(Path(os.environ["SystemRoot"]) / "System32") if os.name == "nt" else ""
        if sys.platform == "darwin":
            env.update(PATH="/usr/bin:/bin:/usr/sbin:/sbin", HOME=folder, CFFIXED_USER_HOME=folder)
        with patch.dict(os.environ, env, clear=True):
            report = json.loads(subprocess.check_output(
                [cli, "arch", "--view", "report", "--json", sample.name], timeout=60))
            assert report["architecture"] == "amd_zen2_ucode", report
            assert (report["decoded_instructions"], report["decoded_bytes"]) == (10, 72)
            if sys.platform == "darwin":
                # The shipped interpreter must ignore a conflicting Python home.
                os.environ.update(DYLD_PRINT_LIBRARIES="1", PYTHONHOME=folder)
            with worker(str(executable)) as client:
                assert Path(client.hello["bundled_processors"]["Zenella"]).samefile(plugin)
                rows = ok(client, "identify", path=str(sample))["rows"]
                assert [row["processor"] for row in rows if row.get("plugin") == "Zenella"
                        and not row.get("manual")] == ["amd_zen2_ucode"], rows
                assert ok(client, "open", path=str(sample))["architecture"] == "amd_zen2_ucode"
                code = ok(client, "disasm", address="0x380", limit=1)["items"]
                assert "mov.q" in json.dumps(code), code
                cfg = ok(client, "cfg", address="0x380")
                assert (len(cfg["nodes"]), len(cfg["edges"])) == (3, 2), cfg
                text, _ = source(client, "0x380")
                assert all(s in text for s in ("uc_1fc0(", "state->rcx", "0x2A", "0x55")), text
            if sys.platform == "darwin":
                check_python_framework(app, client.logs)
                # Launch the signed product as well as exercising Space and F5
                # in the workbench test below. Use a fresh document with no DB.
                document = sample.with_name("Zenella Cocoa.bin")
                shutil.copyfile(sample, document)
                subprocess.run([app / "Contents/MacOS/NeverD", "--smoke-test",
                                "--command", "graph", "--command", "decompile", document],
                               env=env, check=True, timeout=60)
    print(f"{plugin}: CLI and worker auto-loaded Zenella; 10 instructions, 3 CFG nodes, F5 OK")
    return executable


def unpack(directory: Path, destination: Path) -> Path:
    if os.name == "nt":
        archive, = directory.glob("neverd-*.zip")
        shutil.unpack_archive(archive, destination)
        return destination
    archive, = directory.glob("neverd-*.tar.xz")
    shutil.unpack_archive(archive, destination, filter="data")
    prefix, = destination.iterdir()
    return prefix


def qualify(build: Path) -> None:
    repo = Path(__file__).resolve().parents[3]
    with tempfile.TemporaryDirectory(prefix="NeverD 安装 ") as folder:
        root = Path(folder)
        if sys.platform == "darwin":
            stage = root / "stage"
            subprocess.run(["cmake", "--install", build, "--config", "Release",
                            "--component", "NeverDDesktop", "--prefix", stage], check=True)
            desktop = stage.rename(root / "desktop")
        else:
            desktop = unpack(build / "dist", root / "desktop")
        executable = check(desktop)
        env = dict(os.environ, NEVERD_TEST_INSTALLED_WORKER=str(executable))
        subprocess.run(["ctest", "--test-dir", build, "-C", "Release", "--no-tests=error",
                        "--output-on-failure", "-R", "^NeverDGuiProcessorPlugin$"], check=True, env=env)
        if sys.platform == "darwin":
            return
        subprocess.run([sys.executable, repo / "scripts/package_cli.py", "--source", desktop,
                        "--release-id", "qualification", "--output", root / "dist"], check=True)
        check(unpack(root / "dist", root / "cli"))


if __name__ == "__main__":
    qualify(Path(sys.argv[1]).resolve())

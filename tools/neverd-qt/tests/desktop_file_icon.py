"""Check the file manager entry produced for a real GUI target."""

import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory


def main():
    executable, build, artwork = map(Path, sys.argv[1:4])
    assert executable.is_file(), executable
    name = executable.stem
    if sys.platform == "darwin":
        bundle = executable.parents[2]
        product = {"neverd-qt": "NeverD", "neverd-agent-qt": "NeverD Agent"}[sys.argv[4]]
        assert bundle.name == product + ".app" and name == product, bundle
        assert "Applications" in (bundle.parent.name, bundle.parent.parent.name), bundle
        assert not os.path.lexists(bundle.parent / name), "duplicate Finder entry"
        with (bundle / "Contents/Info.plist").open("rb") as stream:
            info = plistlib.load(stream)
        assert info["CFBundleName"] == product and info["CFBundleExecutable"] == name
        icon = info["CFBundleIconFile"]
        assert (bundle / "Contents/Resources" / icon).read_bytes() == artwork.read_bytes()
    elif sys.platform == "win32":
        import ctypes

        # With index -1 the shell returns the number of icon groups in the PE.
        extract = ctypes.windll.shell32.ExtractIconExW
        extract.argtypes = (ctypes.c_wchar_p, ctypes.c_int, ctypes.c_void_p,
                            ctypes.c_void_p, ctypes.c_uint)
        extract.restype = ctypes.c_uint
        assert 0 < extract(str(executable), -1, None, None, 0) < 0xffffffff
        with executable.open("rb") as stream:
            stream.seek(0x3c)
            pe_offset = int.from_bytes(stream.read(4), "little")
            stream.seek(pe_offset + 4 + 20 + 68)
            assert int.from_bytes(stream.read(2), "little") == 2, "expected Windows GUI subsystem"
    elif sys.platform.startswith("linux"):
        from configparser import ConfigParser

        desktop = ConfigParser()
        desktop.read(build / (name + ".desktop"))
        entry = desktop["Desktop Entry"]
        assert entry["Icon"] == name and entry["Exec"] == name and not entry.getboolean("Terminal")
        if not (shutil.which("update-mime-database") and shutil.which("gio")):
            return 77
        with TemporaryDirectory() as temp:
            mime = Path(temp) / "mime"
            (mime / "packages").mkdir(parents=True)
            shutil.copyfile(build / (name + "-mime.xml"), mime / "packages" / (name + ".xml"))
            env = dict(os.environ, XDG_DATA_DIRS=temp + ":" + os.environ.get(
                "XDG_DATA_DIRS", "/usr/local/share:/usr/share"), LC_ALL="C")
            subprocess.run(["update-mime-database", mime], env=env, check=True)
            info = subprocess.check_output(["gio", "info", "-a", "standard::icon,standard::content-type",
                                            executable], env=env, text=True)
            assert "standard::icon: " + name + "," in info, info
            assert "standard::content-type: application/x-" + name in info, info
    return 0


if __name__ == "__main__":
    sys.exit(main())

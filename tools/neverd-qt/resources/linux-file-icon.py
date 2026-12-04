"""Give a local build its file icon in a running GNOME Files session."""

import os
from pathlib import Path
import shutil
import subprocess
import sys

if os.environ.get("DBUS_SESSION_BUS_ADDRESS") and (gio := shutil.which("gio")):
    executable, artwork = sys.argv[1:]
    # A headless or non-GVfs filesystem may not provide writable metadata.
    # Installed executables also have their shared-mime-info icon.
    subprocess.run([gio, "set", executable, "metadata::custom-icon",
                    Path(artwork).resolve().as_uri()], check=False)

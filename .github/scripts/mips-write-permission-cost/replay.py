"""Check the measured images with the executable previously linked to their original library."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def sha(path):
    with path.open("rb") as file:
        return hashlib.file_digest(file, "sha256").hexdigest()


def main():
    parser = argparse.ArgumentParser()
    for name in ("images", "runtimes", "scripts"):
        parser.add_argument("--" + name, required=True, type=lambda v: Path(v).resolve())
    args = parser.parse_args()
    sys.path.insert(0, str(args.scripts))
    from check_mips_relink_dynamic import dynamic_profiles, glibc_cpu, glibc_loader

    profiles = dict(dynamic_profiles((2,)))
    inventory = json.loads((args.images / "inventory.json").read_bytes())
    results = {}
    for key, recorded in inventory.items():
        tag, kind = key.split("/")
        profile = profiles[tag]
        source = args.images / "images" / key
        libdir, loader = glibc_loader(profile)
        with tempfile.TemporaryDirectory(prefix="mips-write-cost-") as temp:
            root = Path(temp)
            target = root / libdir
            target.mkdir()
            for name in ("libc.so.6", loader):
                path = args.runtimes / tag / libdir / name
                assert sha(path) == recorded["runtime"][name]
                shutil.copy2(path, target / name)
                (target / name).chmod(0o755)
            app = source / "consumer"
            assert sha(app) == recorded["consumer"]
            app.chmod(0o755)
            for mode in ("original", "section", "inplace"):
                name = mode + ".so"
                assert sha(source / name) == recorded[name]
                shutil.copy2(source / name, target / "libdual.so.1")
                code = 6 if mode == "original" else 10
                for policy, options in (("lazy", ["-U", "LD_BIND_NOW"]), ("now", ["-E", "LD_BIND_NOW=1"])):
                    run = subprocess.run([profile.qemu, "-cpu", glibc_cpu(profile), "-L", root, *options, app],
                                         capture_output=True, timeout=60)
                    if run.returncode != code or run.stdout or run.stderr:
                        raise ValueError((key, mode, policy, run.returncode, run.stderr[-600:]))
                    results["/".join((tag, kind, mode, policy))] = {"exit": code, "image": recorded[name],
                                                                    "consumer": recorded["consumer"]}
    assert len(results) == 72
    (args.images / "execution.json").write_text(json.dumps(results, sort_keys=True, indent=2) + "\n")
    print("All 72 original-consumer executions passed")


if __name__ == "__main__":
    main()

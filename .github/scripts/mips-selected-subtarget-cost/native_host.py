"""Restore the authenticated original linker and CLI for a native host, then replay its produced files on Linux."""
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tarfile
from tempfile import TemporaryDirectory
from zipfile import ZipFile

ARCHIVES = {
    "Linux": (15808948914, "d699ca88ed4ea27e05f6bcc9a881bc6e4d6409b6bd2634e780aa8565281fd5f0"),
    "Darwin": (15814110114, "1753d1c7387472332b22248a0206f0a3840792b9cbbf21f752df8ce5fc652582"),
    "Windows": (15811632726, "47eea76923c660ce19704f4ea52d0e0ed2e376a1c62ea8fe5ed6fca9e3a8b77c"),
}
SUFFIX = ".exe" if os.name == "nt" else ""
DLL = {"Linux": "libneverd.so", "Darwin": "libneverd.dylib", "Windows": "neverd.dll"}[platform.system()]
OLD = "a18ac53d7f062522d6667c2f6afc2236764e8c29"


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def fetch():
    artifact, expected = ARCHIVES[platform.system()]
    kit = Path("original-tools")
    kit.mkdir()
    with TemporaryDirectory(prefix="mips-original-kit-") as temp:
        root = Path(temp)
        package = root / "tools.zip"
        with package.open("wb") as output:
            subprocess.run(["gh", "api", f"repos/NeverSight/NeverD/actions/artifacts/{artifact}/zip"],
                           check=True, stdout=output)
        if sha(package) != expected:
            raise ValueError("The native tools archive digest differs from the producer's receipt")
        with ZipFile(package) as z:
            if z.namelist() != ["native-tools.tar.gz"]:
                raise ValueError("Unexpected native tools package")
            archive = z.extract("native-tools.tar.gz", root)
        with tarfile.open(archive) as t:
            receipt = json.load(t.extractfile("products/clients.json"))["clients"]["old"]["files"]
            if not {"neverd" + SUFFIX, DLL} <= receipt.keys():
                raise ValueError("Missing the original CLI or its native library")
            for name in receipt:
                if Path(name).name != name:
                    raise ValueError("Unexpected packaged executable name")
            inputs = [(f"release-clients/old/{name}", kit / name) for name in receipt]
            linker = kit / ("ld.lld" + SUFFIX)
            inputs.append(("drivers/r25/" + linker.name, linker))
            for member, dest in inputs:
                with t.extractfile(member) as src, dest.open("wb") as dst:
                    shutil.copyfileobj(src, dst)
                dest.chmod(0o755)
            if any(sha(kit / name) != value for name, value in receipt.items()):
                raise ValueError("Original CLI files differ from the native producer")
    banner = subprocess.check_output([linker.resolve(), "--version"], text=True)
    if OLD not in banner:
        raise ValueError("Unexpected original LLD revision")
    (kit / "origin.json").write_text(json.dumps(dict(artifact=artifact, archive=expected, client=receipt,
         old_linker=sha(linker), banner=banner), indent=2) + "\n")


def execute(root):
    sys.path.insert(0, str(Path.cwd() / "scripts"))
    from check_mips_elf_relink import Profile
    from check_mips_relink_float_archive import execute as run_guest

    expected = {"r25/" + abi + "-" + endian + "/" + kind + "/" + label
                for abi in ("o32", "n32", "n64") for endian in ("be", "le")
                for kind in ("native", "full", "thin") for label in ("r25", "r26", "trial")}
    results = {}
    for host, archive_host in (("Linux", "Linux"), ("macOS", "Darwin"), ("Windows", "Windows")):
        source = root / ("timed-" + host)
        measurement = json.loads((source / "measurement.json").read_bytes())
        receipt = source / "images.json"
        if (measurement["controller"] != os.environ["GITHUB_SHA"] or measurement["host"] != archive_host or
                measurement["records"]["images"] != sha(receipt)):
            raise ValueError(f"{host} measurement and executable inventory differ")
        files = json.loads(receipt.read_bytes())
        if set(files) != expected:
            raise ValueError(f"{host} is missing native outputs")
        for name, images in files.items():
            _, target, _, _ = name.split("/")
            abi, endian = target.split("-")
            results[host + "/" + name] = run_guest(Profile(abi, endian == "le"), source / "elf" / name, images)
    count = sum(len(group) for group in results.values())
    if count != 486:
        raise ValueError("Incomplete native guest replay")
    (root / "execution.json").write_text(json.dumps(dict(source=os.environ["GITHUB_SHA"], processes=count,
        outputs=results), indent=2, sort_keys=True) + "\n")
    print(f"Executed the original and both updated ELF files in {count} target processes")


if __name__ == "__main__":
    if sys.argv[1:] == ["--fetch"]:
        fetch()
    elif len(sys.argv) == 3 and sys.argv[1] == "--execute":
        execute(Path(sys.argv[2]).resolve())
    else:
        raise SystemExit("expected --fetch or --execute <download-directory>")

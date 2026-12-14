"""Build and stage the patched native Monty interpreter and CycloneDX SBOM."""
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request


COMMIT = "1bb51277758cd3b957baff77345b3bd39a3f0c1c"
SOURCE_URL = f"https://codeload.github.com/pydantic/monty/tar.gz/{COMMIT}"
SOURCE_SHA256 = "838caadf6135dc5e23dde16ab2c18f6726d79760c7afe1a669b80de9d0c37f1b"
ARCHIVE_ROOT = f"monty-{COMMIT}"
PATCH_NAME = "monty-byteops.patch"
PATCH_PATH = Path(__file__).resolve().with_name(PATCH_NAME)

ARCH_ALIASES = {
    "amd64": "x86_64",
    "x64": "x86_64",
    "x86_64": "x86_64",
    "arm64": "arm64",
    "aarch64": "arm64",
    "x86": "x86",
    "i386": "x86",
    "i686": "x86",
    "win32": "x86",
}


def sha256_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 16), b""):
            digest.update(chunk)
    return digest.hexdigest()


def detect_host_triple():
    out = subprocess.check_output(["rustc", "-vV"], text=True, encoding="utf-8")
    for line in out.splitlines():
        if line.startswith("host:"):
            return line.split(":", 1)[1].strip()
    raise RuntimeError("Unable to determine Rust host triple from rustc -vV")


def resolve_triples(system, archs, host_triple=""):
    win_abi = "gnu" if host_triple.endswith("-windows-gnu") else "msvc"
    linux_abi = "musl" if host_triple.endswith("-linux-musl") else "gnu"
    table = {
        ("Windows", "x86"): f"i686-pc-windows-{win_abi}",
        ("Windows", "x86_64"): f"x86_64-pc-windows-{win_abi}",
        ("Windows", "arm64"): f"aarch64-pc-windows-{win_abi}",
        ("Linux", "x86_64"): f"x86_64-unknown-linux-{linux_abi}",
        ("Linux", "arm64"): f"aarch64-unknown-linux-{linux_abi}",
        ("Darwin", "x86_64"): "x86_64-apple-darwin",
        ("Darwin", "arm64"): "aarch64-apple-darwin",
    }
    triples = []
    for raw in archs.split(","):
        token = raw.strip().lower()
        if not token:
            continue
        arch = ARCH_ALIASES.get(token, token)
        key = (system, arch)
        if key not in table:
            raise ValueError(f"Unsupported Monty target: {system}/{raw.strip()}")
        triple = table[key]
        if triple not in triples:
            triples.append(triple)
    if not triples:
        raise ValueError("No target architecture specified")
    if len(triples) > 1 and system != "Darwin":
        raise ValueError(f"Multi-architecture staging is only supported on Darwin, got {system}")
    return triples


def fetch_source_archive(offline):
    if offline:
        offline_dir = Path(offline)
        candidates = [offline_dir / f"{ARCHIVE_ROOT}.tar.gz", offline_dir / f"{COMMIT}.tar.gz"]
        archive_path = next((p for p in candidates if p.is_file()), None)
        if archive_path is None:
            raise FileNotFoundError(
                f"Pinned Monty source archive not found in {offline_dir} "
                f"(expected {ARCHIVE_ROOT}.tar.gz)"
            )
        blob = archive_path.read_bytes()
    else:
        with urllib.request.urlopen(SOURCE_URL, timeout=90) as response:
            blob = response.read()
    actual = hashlib.sha256(blob).hexdigest()
    if actual != SOURCE_SHA256:
        raise ValueError(f"Source archive SHA-256 mismatch: expected {SOURCE_SHA256}, got {actual}")
    return blob


def safe_extract_source(archive_bytes, dest_dir):
    root = dest_dir.resolve()
    with tarfile.open(fileobj=io.BytesIO(archive_bytes), mode="r:gz") as archive:
        for member in archive.getmembers():
            if member.issym() or member.islnk():
                continue
            if not (member.isfile() or member.isdir()):
                raise ValueError(f"Unsupported tar member type: {member.name}")
            if "\\" in member.name or ":" in member.name or member.name.startswith("/"):
                raise ValueError(f"Unsafe tar member path: {member.name}")
            parts = PurePosixPath(member.name).parts
            if not parts or parts[0] != ARCHIVE_ROOT or any(p in ("", ".", "..") for p in parts):
                raise ValueError(f"Archive member outside immutable root: {member.name}")
            out_path = (root / Path(*parts)).resolve()
            if os.path.commonpath([str(root), str(out_path)]) != str(root):
                raise ValueError(f"Archive path escape detected: {member.name}")
            if member.isdir():
                out_path.mkdir(parents=True, exist_ok=True)
            else:
                out_path.parent.mkdir(parents=True, exist_ok=True)
                src_file = archive.extractfile(member)
                if src_file is None:
                    raise ValueError(f"Unreadable archive member: {member.name}")
                with src_file, out_path.open("wb") as dst_file:
                    shutil.copyfileobj(src_file, dst_file)
                if member.mode & 0o111:
                    out_path.chmod(0o755)
    src_root = root / ARCHIVE_ROOT
    if not src_root.is_dir():
        raise RuntimeError(f"Expected extracted source directory {ARCHIVE_ROOT} not found")
    return src_root


def apply_patch(src_root, patch_path):
    subprocess.run(["git", "init", "-q"], cwd=src_root, check=True)
    subprocess.run(["git", "-c", "core.autocrlf=false", "apply", str(patch_path)], cwd=src_root, check=True)


def prepare_cargo_env(cache, offline):
    env = os.environ.copy()
    env.setdefault("CARGO_PROFILE_RELEASE_LTO", "false")
    env.setdefault("CARGO_PROFILE_RELEASE_CODEGEN_UNITS", "16")
    env.setdefault("CARGO_PROFILE_RELEASE_OPT_LEVEL", "2")
    if offline:
        env["CARGO_NET_OFFLINE"] = "true"
    target_dir_env = env.get("CARGO_TARGET_DIR", "").strip()
    if target_dir_env:
        target_dir = Path(target_dir_env).resolve()
        env["CARGO_TARGET_DIR"] = str(target_dir)
    else:
        target_dir = cache / "cargo-target"
        env["CARGO_TARGET_DIR"] = str(target_dir)
    # Panic locations in registry crates otherwise carry the builder's home
    # directory into the installed interpreter. Encoded flags support spaces.
    cargo_home = Path(env.get("CARGO_HOME") or Path.home() / ".cargo").resolve()
    flags = env.get("CARGO_ENCODED_RUSTFLAGS")
    if flags is None:
        flags = "\x1f".join(env.get("RUSTFLAGS", "").split())
    for root, alias in ((cargo_home, "cargo"), (cache.resolve(), "monty-build")):
        flags = "\x1f".join(filter(None, (flags, f"--remap-path-prefix={root}={alias}")))
    env["CARGO_ENCODED_RUSTFLAGS"] = flags
    return env, target_dir


def build_slice(src_root, system, triple, host_triple, cargo_env, cargo_target_dir, staging):
    cmd = ["cargo", "build", "--locked", "--release", "-p", "monty-runtime", "--bin", "monty"]
    bin_name = "monty.exe" if system == "Windows" else "monty"
    if triple == host_triple:
        built_bin = cargo_target_dir / "release" / bin_name
    else:
        cmd.extend(["--target", triple])
        built_bin = cargo_target_dir / triple / "release" / bin_name
    subprocess.run(cmd, cwd=src_root, env=cargo_env, check=True)
    if not built_bin.is_file():
        raise FileNotFoundError(f"Expected Cargo binary not found: {built_bin}")
    staged_slice = staging / triple
    shutil.copy2(built_bin, staged_slice)
    return staged_slice


def collect_cargo_components(src_root, triples, cargo_env):
    discovered = {}
    for triple in triples:
        cmd = [
            "cargo",
            "tree",
            "--locked",
            "-p",
            "monty-runtime",
            "--edges",
            "normal,build",
            "--prefix",
            "none",
            "--format",
            "{p}|{l}",
            "--target",
            triple,
        ]
        result = subprocess.run(
            cmd, cwd=src_root, env=cargo_env, check=True, capture_output=True, text=True, encoding="utf-8"
        )
        for raw_line in result.stdout.splitlines():
            line = raw_line.strip()
            if not line:
                continue
            if line.endswith(" (*)"):
                line = line[:-4].rstrip()
            pkg_spec, _, license_expr = line.partition("|")
            tokens = pkg_spec.split()
            if len(tokens) < 2:
                continue
            name = tokens[0]
            version = tokens[1][1:] if tokens[1].startswith("v") else tokens[1]
            license_expr = license_expr.strip()
            key = (name, version)
            if key not in discovered or (not discovered[key] and license_expr):
                discovered[key] = license_expr
    components = []
    for (name, version), license_expr in sorted(discovered.items()):
        entry = {
            "type": "library",
            "name": name,
            "version": version,
            "purl": f"pkg:cargo/{name}@{version}",
        }
        if license_expr:
            entry["licenses"] = [{"expression": license_expr}]
        components.append(entry)
    return components


def build_sbom(components, exe_name, exe_sha256, patch_sha256, triples):
    return {
        "bomFormat": "CycloneDX",
        "specVersion": "1.5",
        "version": 1,
        "metadata": {
            "component": {
                "type": "application",
                "name": exe_name,
                "version": COMMIT,
                "hashes": [{"alg": "SHA-256", "content": exe_sha256}],
                "externalReferences": [
                    {"type": "vcs", "url": f"https://github.com/pydantic/monty/commit/{COMMIT}"},
                    {"type": "distribution", "url": SOURCE_URL},
                ],
                "properties": [
                    {"name": "monty:upstream-commit", "value": COMMIT},
                    {"name": "monty:source-archive-sha256", "value": SOURCE_SHA256},
                    {"name": "monty:local-patch-file", "value": PATCH_NAME},
                    {"name": "monty:local-patch-sha256", "value": patch_sha256},
                    {"name": "monty:executable-sha256", "value": exe_sha256},
                    {"name": "monty:targets", "value": ",".join(triples)},
                ],
            }
        },
        "components": components,
    }


def stage_prebuilt(prebuilt_dir, target, staging, patch_sha256, triples):
    src_bin = Path(prebuilt_dir) / target.name
    src_sbom = Path(prebuilt_dir) / "monty.cdx.json"
    sbom_bytes = src_sbom.read_bytes()
    sbom = json.loads(sbom_bytes.decode("utf-8"))
    meta = sbom.get("metadata", {}).get("component", {})
    props = {p.get("name"): p.get("value") for p in meta.get("properties", [])}
    hashes = {h.get("alg"): h.get("content") for h in meta.get("hashes", [])}
    bin_sha256 = sha256_file(src_bin)
    expected = {
        "monty:upstream-commit": COMMIT,
        "monty:source-archive-sha256": SOURCE_SHA256,
        "monty:local-patch-sha256": patch_sha256,
        "monty:targets": ",".join(triples),
        "monty:executable-sha256": bin_sha256,
    }
    for key, value in expected.items():
        if props.get(key) != value:
            raise ValueError(f"Prebuilt Monty metadata mismatch for {key}")
    if hashes.get("SHA-256") != bin_sha256:
        raise ValueError("Prebuilt Monty executable SHA-256 mismatch in SBOM hashes")
    staged_bin = staging / target.name
    shutil.copy2(src_bin, staged_bin)
    staged_sbom = staging / "monty.cdx.json"
    staged_sbom.write_bytes(sbom_bytes)
    return staged_bin, staged_sbom


def main(system, archs, destination, offline="", prebuilt=""):
    if not PATCH_PATH.is_file():
        raise FileNotFoundError(f"Required local patch file missing: {PATCH_PATH}")
    patch_sha256 = sha256_file(PATCH_PATH)
    target = Path(destination).resolve()
    target.parent.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
        staging = Path(tmp)
        if prebuilt:
            triples = resolve_triples(system, archs)
            executable, manifest = stage_prebuilt(prebuilt, target, staging, patch_sha256, triples)
        else:
            host_triple = detect_host_triple()
            triples = resolve_triples(system, archs, host_triple)
            archive_bytes = fetch_source_archive(offline)
            src_root = safe_extract_source(archive_bytes, staging / "src")
            apply_patch(src_root, PATCH_PATH)
            cargo_env, cargo_target_dir = prepare_cargo_env(target.parent, offline)

            slices = [
                build_slice(src_root, system, triple, host_triple, cargo_env, cargo_target_dir, staging)
                for triple in triples
            ]
            if len(slices) > 1:
                executable = staging / "universal"
                subprocess.run(["lipo", "-create", *slices, "-output", executable], check=True)
            else:
                executable = slices[0]

            exe_sha256 = sha256_file(executable)
            components = collect_cargo_components(src_root, triples, cargo_env)
            sbom = build_sbom(components, target.name, exe_sha256, patch_sha256, triples)
            manifest = staging / "monty.cdx.json"
            manifest.write_text(json.dumps(sbom, indent=2) + "\n", encoding="utf-8")

        executable.chmod(0o755)
        manifest.replace(target.parent / manifest.name)
        executable.replace(target)


if __name__ == "__main__":
    main(*sys.argv[1:])

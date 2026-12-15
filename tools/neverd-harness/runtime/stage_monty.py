"""Build and stage the native Monty interpreter and its CycloneDX SBOM.

The interpreter's source is the third_party/monty submodule, NeverSight's fork
of pydantic/monty. Cargo builds it in place into a target directory beside the
staged runtime. A clean checkout at an already staged commit is not rebuilt.
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


REPOSITORY = "https://github.com/NeverSight/monty"
SUBMODULE = "third_party/monty"
STAMP_NAME = "monty.source.json"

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


def git(directory, *args):
    """A git answer about ``directory``, or None where git has none."""
    try:
        result = subprocess.run(
            ["git", "-C", str(directory), *args], capture_output=True, text=True, encoding="utf-8"
        )
    except OSError:
        return None
    return result.stdout if result.returncode == 0 else None


def source_revision(source):
    """The checked-out commit and whether the work tree differs from it.

    A checkout git cannot describe has no commit and counts as modified, so it
    is rebuilt every time and its inventory says so.
    """
    top = git(source, "rev-parse", "--show-toplevel")
    # Without its own repository the answer would describe the superproject.
    if top is None or Path(top.strip()).resolve() != Path(source).resolve():
        return "", True
    commit = git(source, "rev-parse", "HEAD")
    status = git(source, "status", "--porcelain")
    if commit is None or status is None:
        return "", True
    return commit.strip(), bool(status.strip())


def pinned_revision(source):
    """The commit the superproject records for the submodule, if it has one."""
    parent = Path(source).resolve().parent
    top = git(parent, "rev-parse", "--show-toplevel")
    if top is None:
        return ""
    entry = git(top.strip(), "ls-tree", "HEAD", SUBMODULE)
    fields = entry.split() if entry else []
    return fields[2] if len(fields) >= 3 and fields[1] == "commit" else ""


def require_source(source):
    if (Path(source) / "Cargo.toml").is_file():
        return
    raise FileNotFoundError(
        f"The Monty source is not checked out at {source}. Run "
        f"`git submodule update --init {SUBMODULE}` in the NeverD repository, or "
        "set NEVERD_HARNESS_MONTY_PREBUILT_DIR to a trusted build."
    )


def prepare_cargo_env(cache, source, offline):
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
    # Panic locations otherwise carry the builder's home and checkout paths
    # into the installed interpreter. Encoded flags support spaces.
    cargo_home = Path(env.get("CARGO_HOME") or Path.home() / ".cargo").resolve()
    flags = env.get("CARGO_ENCODED_RUSTFLAGS")
    if flags is None:
        flags = "\x1f".join(env.get("RUSTFLAGS", "").split())
    for root, alias in (
        (cargo_home, "cargo"),
        (Path(source).resolve(), "monty"),
        (cache.resolve(), "monty-build"),
    ):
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


def build_sbom(components, exe_name, exe_sha256, commit, modified, triples):
    references = [{"type": "vcs", "url": f"{REPOSITORY}/commit/{commit}" if commit else REPOSITORY}]
    return {
        "bomFormat": "CycloneDX",
        "specVersion": "1.5",
        "version": 1,
        "metadata": {
            "component": {
                "type": "application",
                "name": exe_name,
                "version": commit or "unknown",
                "hashes": [{"alg": "SHA-256", "content": exe_sha256}],
                "externalReferences": references,
                "properties": [
                    {"name": "monty:source-repository", "value": REPOSITORY},
                    {"name": "monty:source-commit", "value": commit},
                    {"name": "monty:source-modified", "value": "true" if modified else "false"},
                    {"name": "monty:executable-sha256", "value": exe_sha256},
                    {"name": "monty:targets", "value": ",".join(triples)},
                ],
            }
        },
        "components": components,
    }


def stage_prebuilt(prebuilt_dir, target, staging, commit, triples):
    src_bin = Path(prebuilt_dir) / target.name
    src_sbom = Path(prebuilt_dir) / "monty.cdx.json"
    sbom_bytes = src_sbom.read_bytes()
    sbom = json.loads(sbom_bytes.decode("utf-8"))
    meta = sbom.get("metadata", {}).get("component", {})
    props = {p.get("name"): p.get("value") for p in meta.get("properties", [])}
    hashes = {h.get("alg"): h.get("content") for h in meta.get("hashes", [])}
    bin_sha256 = sha256_file(src_bin)
    expected = {
        "monty:source-repository": REPOSITORY,
        "monty:source-modified": "false",
        "monty:targets": ",".join(triples),
        "monty:executable-sha256": bin_sha256,
    }
    # The pinned commit is known wherever git describes the checkout. A source
    # tree without git accepts the commit the trusted build records.
    if commit:
        expected["monty:source-commit"] = commit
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


def staged_is_current(target, stamp_path, state):
    """Whether the staged runtime was built from exactly this clean source."""
    manifest = target.parent / "monty.cdx.json"
    if not (target.is_file() and manifest.is_file() and stamp_path.is_file()):
        return False
    try:
        recorded = json.loads(stamp_path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return False
    return recorded == dict(state, executable=sha256_file(target))


def main(system, archs, destination, source, offline="", prebuilt=""):
    target = Path(destination).resolve()
    target.parent.mkdir(parents=True, exist_ok=True)
    stamp_path = target.parent / STAMP_NAME
    offline = offline.strip().upper() in ("1", "ON", "TRUE", "YES")

    commit, modified = source_revision(source)
    if prebuilt:
        triples = resolve_triples(system, archs)
        if modified:
            # An absent or edited checkout does not say which build belongs
            # here. The superproject's record does.
            commit = pinned_revision(source)
        state = {"mode": "prebuilt", "commit": commit, "targets": triples,
                 "prebuilt": sha256_file(Path(prebuilt) / target.name)}
    else:
        require_source(source)
        # An edited checkout staged at this commit is not this commit's build.
        state = {"mode": "source", "commit": commit, "modified": modified,
                 "system": system, "archs": archs}
    # A clean checkout that is already staged needs nothing, not even a
    # toolchain. Cargo decides what an edited one needs.
    if (prebuilt or not modified) and staged_is_current(target, stamp_path, state):
        return

    with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
        staging = Path(tmp)
        if prebuilt:
            executable, manifest = stage_prebuilt(prebuilt, target, staging, commit, triples)
        else:
            host_triple = detect_host_triple()
            triples = resolve_triples(system, archs, host_triple)
            src_root = Path(source).resolve()
            cargo_env, cargo_target_dir = prepare_cargo_env(target.parent, src_root, offline)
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
            unchanged = target.is_file() and sha256_file(target) == exe_sha256 and \
                (target.parent / "monty.cdx.json").is_file()
            if unchanged and modified:
                # Cargo rebuilt nothing: keep the staged files and their times.
                return
            components = collect_cargo_components(src_root, triples, cargo_env)
            sbom = build_sbom(components, target.name, exe_sha256, commit, modified, triples)
            manifest = staging / "monty.cdx.json"
            manifest.write_text(json.dumps(sbom, indent=2) + "\n", encoding="utf-8")

        executable.chmod(0o755)
        manifest.replace(target.parent / manifest.name)
        executable.replace(target)
    stamp_path.write_text(json.dumps(dict(state, executable=sha256_file(target)), indent=2) + "\n",
                          encoding="utf-8")


if __name__ == "__main__":
    main(*sys.argv[1:])

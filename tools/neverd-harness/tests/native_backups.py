"""Exchange only synthetic backup fixtures between hosted runners in one run."""

from contextlib import contextmanager
import os
from pathlib import Path
import secrets
import shlex
import shutil
import subprocess
import sys
import tempfile
import time


SYSTEMS = ("Linux", "macOS", "Windows")
OAEP = ("-pkeyopt", "rsa_padding_mode:oaep", "-pkeyopt", "rsa_oaep_md:sha256",
        "-pkeyopt", "rsa_mgf1_md:sha256")


def wait_for_peers(kind):
    # Each recipient keeps its own ephemeral private key. All three jobs
    # must stay alive, so use only artifacts from this run AND attempt.
    run = os.environ["GITHUB_RUN_ID"]
    attempt = os.environ["GITHUB_RUN_ATTEMPT"]
    endpoint = f"repos/{os.environ['GITHUB_REPOSITORY']}/actions/runs/{run}/artifacts"
    names = {f"{kind}-{attempt}-{system}" for system in SYSTEMS}
    deadline = time.monotonic() + 900
    while True:
        found = subprocess.check_output(
            ["gh", "api", endpoint + "?per_page=100", "--jq", ".artifacts[].name"],
            text=True).splitlines()
        missing = names.difference(found)
        if not missing:
            return
        if time.monotonic() >= deadline:
            raise RuntimeError(f"Missing peer artifacts: {sorted(missing)}")
        time.sleep(12)


@contextmanager
def native_command(binary):
    """No login keychain changes on the developer machine. Hosted VMs only."""
    if sys.platform == "win32":
        # DPAPI operates in the disposable hosted account. The fixture
        # confines all protected blobs to its QTemporaryDir.
        yield [binary], os.environ
        return
    with tempfile.TemporaryDirectory() as tmp:
        if sys.platform == "darwin":
            chain = str(Path(tmp).resolve() / "fixture.keychain-db")
            saved = subprocess.check_output(
                ["security", "default-keychain", "-d", "user"], text=True).strip().strip('"')
            search = shlex.split(subprocess.check_output(
                ["security", "list-keychains", "-d", "user"], text=True))
            password = secrets.token_hex(24)

            def security(*args):
                # Don't include arguments in an exception or in the log.
                if subprocess.run(["security", *args], check=False).returncode:
                    raise RuntimeError(f"security {args[0]} failed")

            security("create-keychain", "-p", password, chain)
            try:
                # Missing-key lookups must not search a locked login
                # keychain, even when the temporary default is unlocked.
                security("list-keychains", "-d", "user", "-s", chain)
                security("default-keychain", "-d", "user", "-s", chain)
                security("unlock-keychain", "-p", password, chain)
                yield [binary], os.environ
            finally:
                security("list-keychains", "-d", "user", "-s", *search)
                security("default-keychain", "-d", "user", "-s", saved)
                security("delete-keychain", chain)
        else:
            # No shared session bus, pre-existing keyring or login password.
            env = dict(os.environ, HOME=tmp, XDG_RUNTIME_DIR=tmp,
                       XDG_CONFIG_HOME=tmp + "/config", XDG_DATA_HOME=tmp + "/data")
            env.pop("GNOME_KEYRING_CONTROL", None)
            script = """
                set -eo pipefail
                openssl rand -hex 24 | gnome-keyring-daemon --unlock --components=secrets >/dev/null
                exec "$@"
            """
            yield ["dbus-run-session", "--", "bash", "-c", script, "fixture", binary], env


def run_fixture(cmd, test, env, cwd=None):
    # Windows GUI-subsystem executables need not write QtTest output to
    # stdout. Require a positive result for the selected test on every OS.
    with tempfile.TemporaryDirectory() as logs:
        report = Path(logs) / "result.txt"
        result = subprocess.run([*cmd, test, "-v2", "-o", f"{report},txt"],
                                cwd=cwd, env=env, timeout=90)
        lines = report.read_text(encoding="utf-8").splitlines()
        passes = [line for line in lines if line.startswith("PASS")]
        if result.returncode or not any(f"BackupTests::{test}()" in line for line in passes):
            print("\n".join(lines[-20:]), flush=True)
            raise RuntimeError(f"{test} did not pass")
        print("\n".join(passes), flush=True)


def exchange(root, system, stage):
    private = root / "identity.pem"
    if stage == "prepare":
        root.mkdir(mode=0o700)
        subprocess.run(["openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt",
                        "rsa_keygen_bits:2048", "-out", private], check=True,
                       stderr=subprocess.DEVNULL)
        subprocess.run(["openssl", "pkey", "-in", private, "-pubout",
                        "-out", root / f"{system}.pub"], check=True)
        return

    binary = Path("build-native/bin/NeverDHarnessBackupTests").resolve()
    if sys.platform == "win32":
        binary = binary.with_suffix(".exe")
    peers = [name for name in SYSTEMS if name != system]
    if stage == "export":
        source = root / "source"
        with native_command(binary) as (cmd, env):
            run_fixture(cmd, "recoverRotateAndTransfer",
                        dict(env, NEVERD_TEST_EXPORT=source.as_posix()))
        # Stage only the encrypted directory, never the profile, DPAPI
        # blobs, unwrapped recovery file or transport private key.
        out = root / "outbox"
        out.mkdir()
        key = source / "fixture.ndkey"
        for peer in peers:
            subprocess.run(["openssl", "pkeyutl", "-encrypt", "-pubin",
                            "-inkey", root / "peers" / f"{peer}.pub", *OAEP,
                            "-in", key, "-out", out / f"{peer}.sealed"], check=True)
        key.unlink()
        (source / "client-backups").rename(out / "client-backups")
    elif stage == "restore":
        for peer in peers:
            folder = root / "inbox" / f"backup-{os.environ['GITHUB_RUN_ATTEMPT']}-{peer}"
            key = folder / "fixture.ndkey"
            print(f"Testing {peer} -> {system}", flush=True)
            try:
                subprocess.run(["openssl", "pkeyutl", "-decrypt", "-inkey", private,
                                *OAEP, "-in", folder / f"{system}.sealed",
                                "-out", key], check=True)
                # Each dbus-run-session unlocks a fresh Secret Service.
                # Never reuse an earlier peer's collection with a new password.
                with native_command(binary) as (cmd, env):
                    run_fixture(cmd, "importPeer", env, cwd=folder)
            finally:
                key.unlink(missing_ok=True)
            print(f"PASS {peer} -> {system}: import, local key loss, recovery, restore",
                  flush=True)
    else:
        raise ValueError("Unknown fixture stage")


if __name__ == "__main__":
    if (os.environ.get("GITHUB_ACTIONS") != "true" or
            os.environ.get("RUNNER_ENVIRONMENT") != "github-hosted"):
        sys.exit("Native backup qualification requires a disposable GitHub-hosted VM.")
    os.umask(0o077)
    directory = Path(os.environ["RUNNER_TEMP"]).resolve() / "native-backup-test"
    action = sys.argv[1]
    if action == "cleanup":
        if directory.exists():
            shutil.rmtree(directory)
    elif action == "wait":
        wait_for_peers(sys.argv[2])
    else:
        exchange(directory, os.environ["RUNNER_OS"], action)

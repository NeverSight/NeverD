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
    endpoint = f"repos/{os.environ['GITHUB_REPOSITORY']}/actions/runs/{run}"
    names = {f"{kind}-{attempt}-{system}" for system in SYSTEMS}
    # Full MSVC desktop builds can trail the first GUI export by over
    # 15 minutes. Reserve time for both imports within the 45-minute job.
    deadline = time.monotonic() + 30 * 60
    while True:
        found = subprocess.check_output(
            ["gh", "api", endpoint + "/artifacts?per_page=100", "--jq", ".artifacts[].name"],
            text=True).splitlines()
        missing = names.difference(found)
        if not missing:
            return
        failed = subprocess.check_output(
            ["gh", "api", f"{endpoint}/attempts/{attempt}/jobs", "--jq",
             '.jobs[] | select(.status == "completed" and .conclusion != "success") | .name'],
            text=True)
        if failed or time.monotonic() >= deadline:
            raise RuntimeError(f"Missing peer artifacts: {sorted(missing)}; failed: {failed.strip()}")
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


def require_pass(report, status, case):
    # Windows GUI executables need not write to stdout. Neither a clean
    # exit with no tests nor a skipped scenario counts as a GUI pass.
    lines = report.read_text(encoding="utf-8").splitlines() if report.exists() else []
    passes = [line for line in lines if line.startswith("PASS")]
    if status or not any(f"{case}()" in line for line in passes):
        print("\n".join(lines[-24:]), flush=True)
        raise RuntimeError(f"{case} did not pass (exit {status})")
    for line in lines:
        if "Native picker:" in line or "Picker case:" in line or line.startswith("PASS"):
            print(line, flush=True)


def run_fixture(cmd, test, env, cwd=None):
    with tempfile.TemporaryDirectory() as logs:
        report = Path(logs) / "result.txt"
        result = subprocess.run([*cmd, test, "-v2", "-o", f"{report},txt"],
                                cwd=cwd, env=env, timeout=90)
        require_pass(report, result.returncode, f"BackupTests::{test}")


def run_gui(cmd, plugins, test, profile, env, peer=None):
    root = profile.as_posix()
    home = root + "/Harness home"
    settings = dict(env, QT_PLUGIN_PATH=str(plugins), QT_QUICK_BACKEND="software",
                    CODEX_HOME=root, CLAUDE_CONFIG_DIR=root, COPILOT_HOME=root,
                    PI_CODING_AGENT_DIR=root + "/omp", XDG_CONFIG_HOME=root,
                    APPDATA=root, NEVERD_HARNESS_HOME=home,
                    NEVERD_TEST_PEER=peer.as_posix() if peer else "")
    settings.pop("OPENCODE_CONFIG", None)
    # Replacing USERPROFILE breaks the Windows Common Item Dialog's shell
    # folders. Only the disposable Windows desktop keeps its account profile;
    # the plugin checks the redirected client paths before any writes.
    if sys.platform != "win32" or test == "automaticBackup":
        settings["USERPROFILE"] = root
    if test == "automaticBackup":
        # Ordinary CTest never requests encryption or uses the login desktop.
        settings.update(HOME=root, QT_QPA_PLATFORM="offscreen")
    elif sys.platform == "linux":
        cmd = ["xvfb-run", "-a", *cmd]
        # Without Qt's GTK platform theme, Qt Quick falls back to a QML
        # browser. The plugin requires a real mapped GtkFileChooserDialog.
        settings.update(QT_QPA_PLATFORM="xcb", QT_QPA_PLATFORMTHEME="gtk3",
                        GSETTINGS_BACKEND="memory")
    # macOS needs the hosted account's HOME for its temporary Keychain.
    # The three writable client profiles are redirected individually above.
    report = profile / "result.txt"
    report.unlink(missing_ok=True)
    try:
        result = subprocess.run([*cmd, "-plugin", f"neverd-backup-tests:{test}",
                                 "--show-tool-center", f"--data-dir={home}"],
                                cwd=profile, env=settings, timeout=120)
    except subprocess.TimeoutExpired:
        if report.exists():
            print("\n".join(report.read_text(encoding="utf-8").splitlines()[-24:]), flush=True)
        raise
    require_pass(report, result.returncode, f"BackupGuiTests::{test}")


def gui_round_trip(profile, peer=None):
    gui = Path("build-native/bin/neverd-harness-gui").resolve()
    if sys.platform == "win32":
        gui = gui.with_suffix(".exe")
    elif sys.platform == "darwin":
        gui = gui.with_suffix(".app") / "Contents/MacOS/neverd-harness-gui"
    plugins = Path("build-native/backup-tests/Release").resolve()
    if not peer:
        # No negative-case files, permissions or credentials enter the exchange.
        with tempfile.TemporaryDirectory(dir=profile.parent) as tmp:
            cases = Path(tmp)
            (cases / "config.toml").write_bytes(b"# original-secret\n")
            with native_command(gui) as (cmd, env):
                run_gui(cmd, plugins, "pickerEdgeCases", cases, env)
    profile.mkdir(mode=0o700)
    (profile / "config.toml").write_bytes(b"# local-only\n" if peer else b"# original-secret\n")
    first, second = (("importPeer", "recoverAndRestore") if peer else
                     ("enrollAndRotate", "recoverAndExport"))
    with native_command(gui) as (cmd, env):
        run_gui(cmd, plugins, first, profile, env, peer)
    # Restart against a new empty Keychain / Secret Service, or drop only
    # the fixture's one DPAPI blob. Keep the marker and all snapshots.
    if sys.platform == "win32":
        credentials = profile / "Harness home/client-backups/credentials"
        blob, = credentials.glob("*.key")
        blob.unlink()
    with native_command(gui) as (cmd, env):
        run_gui(cmd, plugins, second, profile, env, peer)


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
            run_fixture(cmd, "recoverRotateAndTransfer", env)
        gui_round_trip(source)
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
                gui_round_trip(root / f"destination-{peer}", folder)
            finally:
                key.unlink(missing_ok=True)
            print(f"PASS {peer} -> {system}: GUI import, local key loss, recovery, restore",
                  flush=True)
    else:
        raise ValueError("Unknown fixture stage")


if __name__ == "__main__":
    if sys.argv[1] == "smoke":
        with tempfile.TemporaryDirectory() as tmp:
            profile = Path(tmp).resolve()
            (profile / "config.toml").write_bytes(b"# original-secret\n")
            run_gui([sys.argv[2]], Path(sys.argv[3]).resolve(), "automaticBackup",
                    profile, os.environ)
        sys.exit(0)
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

"""Observe both generations of a source-relinked ELF on a Linux filesystem."""

from contextlib import contextmanager
import selectors
import shutil
import subprocess

from check_mips_elf_relink import FIXTURES, MODES, digest, encode, run, write


@contextmanager
def waiting_program(emulator, executable):
    with subprocess.Popen([emulator, executable], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, bufsize=0) as process:
        try:
            with selectors.DefaultSelector() as ready:
                ready.register(process.stdout, selectors.EVENT_READ)
                if not ready.select(15) or process.stdout.read(1) != b"R":
                    raise RuntimeError(f"{emulator} {executable} did not reach the input gate")
            yield process
        finally:
            if process.poll() is None:
                process.kill()


def finish(process, release, expected):
    stdout, stderr = process.communicate(release, timeout=15)
    if process.returncode != expected or stdout or stderr:
        raise RuntimeError(f"{process.args} returned {process.returncode}, expected {expected}\n"
                           f"stdout={stdout!r} stderr={stderr!r}")
    return process.returncode


def qualify_live_programs(args, build, profile, manifest):
    read_nr = {"o32": 4003, "n32": 6000, "n64": 5000}[profile.abi]
    source = (FIXTURES / "live_entry.s").read_text()
    source = (source.replace("PTR_ADDIU", "daddiu" if profile.abi == "n64" else "addiu")
              .replace("READ_NR", str(read_nr)).replace("WRITE_NR", str(read_nr + 1))
              .replace("EXIT_NR", str(profile.exit_nr)))
    run([args.mc, "-filetype=obj", f"-triple={profile.triple}", f"-mcpu={profile.cpu}",
         f"-target-abi={profile.abi}", "-mattr=+noabicalls", "-o", build / "live-entry.o", "-"],
        source=source)
    objects = [*manifest["objects"], "live-entry.o"]
    for layout in (manifest["layout"], manifest["sectionLayout"]):
        script = (build / layout).read_text().replace("ENTRY(_start)", "ENTRY(live_entry)")
        write(build / ("live-" + layout), script)
    config = {**manifest, "objects": objects, "layout": "live-" + manifest["layout"],
              "sectionLayout": "live-" + manifest["sectionLayout"]}
    manifest_path = build / "live.json"
    encode(manifest_path, config)
    original, active, reference = (build / name for name in ("live-original.elf", "active.elf", "direct.elf"))
    run([args.lld, "-static", "-T", build / config["layout"], "-o", original,
         *(build / obj for obj in objects)])
    updated = [build / (config["replacement"] if obj == config["original"] else obj) for obj in objects]
    results = {"original_sha256": digest(original)}
    for mode in MODES:
        layout = config["sectionLayout"] if mode == "section" else config["layout"]
        run([args.lld, "-static", "-T", build / layout, "-o", reference, *updated])
        shutil.copy2(original, active)
        with waiting_program(profile.qemu, active) as old:
            run([args.neverd, "patch", active, f"--relink={manifest_path}", f"--linker-path={args.lld}",
                 f"--mode={mode}", "-o", active])
            published = digest(active)
            if published != digest(reference):
                raise ValueError(f"{profile.name}: {mode} live executable differs from the direct link")
            with waiting_program(profile.qemu, active) as new:
                new_exit = finish(new, b"G", 37)
                old_exit = finish(old, b"G", 25)
        with waiting_program(profile.qemu, active) as control:
            wrong_byte = finish(control, b"X", 93)
        results[mode] = {"sha256": published, "old": old_exit, "new": new_exit, "wrong_byte": wrong_byte}
    return results

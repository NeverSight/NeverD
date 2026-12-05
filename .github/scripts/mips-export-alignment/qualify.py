"""Build the versioned MIPS shared libraries on native hosts and execute those same files under Linux."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

PRODUCT = "0afacc8b5cb249bace51731ef842c86348ce50cc"
R25 = "a18ac53d7f062522d6667c2f6afc2236764e8c29"
R26 = "57b005c9e6d71aaa757007f17d2c079dae269838"
PAIRS = ("r25-r25", "r25-r26", "r26-r26", "r26-r25")
MODES = ("original", "section", "inplace", "strong-section")
DATA_MODES = ("original", "section", "inplace")
READ_MODES = {"reads": DATA_MODES, "relro-reads": (*DATA_MODES, "section-mapped")}


def sha(path):
    with path.open("rb") as file:
        return hashlib.file_digest(file, "sha256").hexdigest()


def save(path, value):
    path.write_text(json.dumps(value, sort_keys=True, indent=2) + "\n")


def collect_data_client(q, args, profile, source, update, work, dest):
    dest.mkdir()
    q.build_version_consumer(profile, source, args.sysroots, work, source="export_pages_client.c", libraries=())
    shutil.copy2(work / "consumer", dest / "consumer")
    shutil.copy2(work / "original.so", dest / "original.so")
    original = "writable-base.o"
    for mode, layout, obj in (("section", "moved.ld", "middle.o"),
                              ("inplace", "base.ld", "writable-update.o")):
        save(work / "build.json", dict(shared=True, objects=[original], original=original, replacement=obj,
             function="calc", layout="base.ld", sectionLayout="moved.ld", section=".calc.update", linuxPageSize=4096))
        q.run([update.lld, "-shared", "--soname=libdual.so.1", "-T", layout, "-o", "direct.so", obj], cwd=work)
        q.run([*q.patch_command(args.neverd, work, source, update), "--mode=" + mode], cwd=work)
        if sha(work / "updated.so") != sha(work / "direct.so"):
            raise ValueError(f"{profile.name} exported-data {mode} differs from the fork's direct link")
        shutil.copy2(work / "updated.so", dest / (mode + ".so"))


def collect_half_clients(q, args, source, update, work, dest):
    dest.mkdir()
    options = ["-shared", "--soname=libdual.so.1", "-T"]
    for side in ("left", "right"):
        original, replacement = f"old-{side}.o", f"new-{side}.o"
        q.run([source.lld, *options, "base.ld", original, "-o", "original.so"], cwd=work)
        shutil.copy2(work / "original.so", dest / f"{side}-original.so")
        save(work / "build.json", dict(shared=True, objects=[original], original=original, replacement=replacement,
             function="calc", layout="base.ld", sectionLayout="moved.ld", section=".calc.update", linuxPageSize=4096))
        for mode, script in (("section", "moved.ld"), ("inplace", "base.ld")):
            q.run([update.lld, *options, script, replacement, "-o", "direct.so"], cwd=work)
            q.run([*q.patch_command(args.neverd, work, source, update), "--mode=" + mode], cwd=work)
            if sha(work / "updated.so") != sha(work / "direct.so"):
                raise ValueError(f"{side} {mode} differs from independent LLD")
            shutil.copy2(work / "updated.so", dest / f"{side}-{mode}.so")


def collect_read_client(q, args, profile, source, update, work, dest, original_section):
    q.check_export_read_access(profile, source, update, args.neverd, work, None, original_section=original_section)
    q.build_version_consumer(profile, source, args.sysroots, work, source="export_read_client.c")
    dest.mkdir()
    shutil.copy2(work / "consumer", dest / "consumer")
    shutil.copy2(work / "original.so", dest / "original.so")
    # The final inplace refusal kept the last valid image.
    shutil.copy2(work / "updated.so", dest / "inplace.so")
    manifest = json.loads((work / "build.json").read_bytes())
    save(work / "build.json", {**manifest, "replacement": "update.o"})
    for mode, layout in (("inplace", "base.ld"), ("section", "moved.ld")):
        q.run([update.lld, "-shared", "--soname=libdual.so.1", "-T", layout, "update.o", "-o", "read-direct.so"], cwd=work)
        if mode == "section":
            q.run([*q.patch_command(args.neverd, work, source, update), "--mode=section"], cwd=work)
            shutil.copy2(work / "updated.so", dest / "section.so")
        if sha(dest / (mode + ".so")) != sha(work / "read-direct.so"):
            raise ValueError(f"{profile.name} readable {mode} differs from independent LLD")
    if original_section == "covered":
        save(work / "build.json", {**manifest, "replacement": "mapped.o"})
        q.run([update.lld, "-shared", "--soname=libdual.so.1", "-T", "moved.ld", "mapped.o",
               "-o", "mapped-direct.so"], cwd=work)
        q.run([*q.patch_command(args.neverd, work, source, update), "--mode=section"], cwd=work)
        if sha(work / "updated.so") != sha(work / "mapped-direct.so"):
            raise ValueError(f"{profile.name} RELRO to readable segment differs from independent LLD")
        shutil.copy2(work / "updated.so", dest / "section-mapped.so")


def build(args, q, profiles):
    old, current = (q.tools_in(directory) for directory in (args.old_tools, args.new_tools))
    for tool, revision in ((old, R25), (current, R26)):
        for exe in (tool.clang, tool.lld):
            banner = subprocess.check_output([exe, "--version"], text=True)
            if revision not in banner:
                raise ValueError(f"{exe} does not identify {revision}")
    # One authenticated reader inspects the ELF output of each real producer.
    old.readobj = current.readobj
    records = {}
    for pair, (source, update) in zip(PAIRS, ((old, old), (old, current), (current, current), (current, old)), strict=True):
        for tag, profile in profiles.items():
            dest = args.output / pair / tag
            dest.mkdir(parents=True)
            with tempfile.TemporaryDirectory(prefix="mips-vtls-") as tmp:
                work = Path(tmp)
                q.check(profile, source, update, args.neverd, work)
                q.check_default_versions(profile, source, update, args.neverd, work)
                q.check_export_write_pages(profile, source, update, args.neverd, work / "write-pages")
                collect_data_client(q, args, profile, source, update, work / "write-pages", dest / "data")
                collect_half_clients(q, args, source, update, work / "write-pages/export-halves", dest / "halves")
                collect_read_client(q, args, profile, source, update, work / "read-access", dest / "reads", "mapped")
                collect_read_client(q, args, profile, source, update, work / "relro-read", dest / "relro-reads", "covered")
                q.build_version_consumer(profile, source, args.sysroots, work)
                shutil.copy2(work / "consumer", dest / "consumer")
                shutil.copytree(work / "guest", dest / "guest")
                shutil.copy2(work / "original.so", dest / "original.so")
                # The checked-in qualifier checks the stronger section output
                # against this direct link and then attempts the skewed update.
                if (work / "updated.so").read_bytes() != (work / "strong.so").read_bytes():
                    raise ValueError(f"{pair} {tag} lost the last successful update")
                shutil.copy2(work / "updated.so", dest / "strong-section.so")
                save(work / "build.json", dict(shared=True, objects=["base.o"], original="base.o",
                     replacement="update.o", function="calc", layout="base.ld",
                     sectionLayout="moved.ld", section=".calc.update"))
                for mode in ("section", "inplace"):
                    layout = "moved.ld" if mode == "section" else "base.ld"
                    q.run([update.lld, "-shared", "--soname=libdual.so.1", "-T", layout,
                           "-o", "reference.so", "update.o"], cwd=work)
                    q.run([*q.patch_command(args.neverd, work, source, update), "--mode=" + mode], cwd=work)
                    if (work / "updated.so").read_bytes() != (work / "reference.so").read_bytes():
                        raise ValueError(f"{pair} {tag} {mode} differs from direct LLD")
                    shutil.copy2(work / "updated.so", dest / (mode + ".so"))
            records[pair + "/" + tag] = {
                p.relative_to(dest).as_posix(): sha(p) for p in dest.rglob("*") if p.is_file()
            }
    save(args.output / "inventory.json", dict(source=PRODUCT, forks=[R25, R26], host=args.host,
         cli=sha(args.neverd), reader=sha(current.readobj), profiles=records))
    print(f"{args.host} produced {len(records) * len(MODES)} libraries from retained source inputs")


def execute_data_client(q, profile, work, libdir, loader):
    results = {}
    offsets = {}
    with tempfile.TemporaryDirectory(prefix="mips-data-client-") as tmp:
        guest = Path(tmp)
        libs = guest / "guest" / libdir
        libs.mkdir(parents=True)
        for name in ("libc.so.6", loader):
            shutil.copy2(work / "guest" / libdir / name, libs / name)
        app = guest / "consumer"
        shutil.copy2(work / "data" / "consumer", app)
        app.chmod(app.stat().st_mode | 0o111)
        page = int(subprocess.check_output([profile.qemu, "-cpu", q.glibc_cpu(profile), "-L", guest / "guest",
                                            app], text=True, cwd=guest, timeout=60))
        if page not in (4096, 8192, 16384, 32768, 65536):
            raise ValueError(f"{profile.name} unexpected guest page size {page}")
        for mode in DATA_MODES:
            library = work / "data" / (mode + ".so")
            expected = 6 if mode == "original" else 10
            if mode == "section" and page == 16384:
                expected = 81
            q.run_export_consumer(profile, library, expected, page, guest)
            results[mode] = dict(exit=expected, page=page, image=sha(library), consumer=sha(app),
                                 bindings=["lazy", "now"], bytes=[0, 64])
        if page != 4096:
            raise ValueError(f"{profile.name} split-object test needs a 4096-byte guest page, got {page}")
        for side in ("left", "right"):
            for mode in DATA_MODES:
                library = work / "halves" / f"{side}-{mode}.so"
                normal = 6 if mode == "original" else 10
                for byte, offset in (("first", 0), ("last", 64)):
                    protected_offset = 64 if side == "left" else 0
                    status = 81 if offset == protected_offset else normal
                    q.run_version_consumer(profile, library, status, guest, "libdual.so.1", byte, str(page))
                    offsets[f"{side}/{mode}/{offset}"] = dict(exit=status, byte=offset, page=page, image=sha(library),
                                                              consumer=sha(app), bindings=["lazy", "now"])
        reads = {}
        for group, modes in READ_MODES.items():
            shutil.copy2(work / group / "consumer", app)
            app.chmod(app.stat().st_mode | 0o111)
            for mode in modes:
                library = work / group / (mode + ".so")
                expected = 6 if mode == "original" else 10
                q.run_version_consumer(profile, library, expected, guest)
                reads[f"{group}/{mode}"] = dict(exit=expected, image=sha(library), consumer=sha(app),
                                                bindings=["lazy", "now"])
    return results, offsets, reads


def execute(args, q, profiles):
    report = {}
    data_report = {}
    half_report = {}
    read_report = {}
    hosts = set()
    for inventory in sorted(args.output.glob("relink-*/versioned-alignment/inventory.json")):
        data = json.loads(inventory.read_bytes())
        host = data["host"]
        if host in hosts or data["source"] != PRODUCT or data["forks"] != [R25, R26]:
            raise ValueError(f"unexpected producer identity for {inventory}")
        hosts.add(host)
        expected = {pair + "/" + tag for pair in PAIRS for tag in profiles}
        if set(data["profiles"]) != expected:
            raise ValueError(f"{host} is missing versioned TLS products")
        for key, signatures in sorted(data["profiles"].items()):
            _, tag = key.split("/")
            profile = profiles[tag]
            work = inventory.parent / key
            libdir, loader = q.glibc_loader(profile)
            required = {"consumer", "guest/" + libdir + "/libc.so.6", "guest/" + libdir + "/" + loader,
                        *(mode + ".so" for mode in MODES), "data/consumer",
                        *("data/" + mode + ".so" for mode in DATA_MODES),
                        *(f"{group}/consumer" for group in READ_MODES),
                        *(f"{group}/{mode}.so" for group, modes in READ_MODES.items() for mode in modes),
                        *(f"halves/{side}-{mode}.so" for side in ("left", "right") for mode in DATA_MODES)}
            if set(signatures) != required or any(sha(work / name) != digest for name, digest in signatures.items()):
                raise ValueError(f"{host} {key} execution inputs differ from the native build")
            for path in (work / "consumer", work / "guest" / libdir / loader):
                path.chmod(path.stat().st_mode | 0o111)
            for mode in MODES:
                code = 6 if mode == "original" else 10
                q.run_version_consumer(profile, work / (mode + ".so"), code, work)
                report["/".join((host, key, mode))] = dict(exit=code, bindings=["lazy", "now"],
                                                          image=signatures[mode + ".so"], consumer=signatures["consumer"])
            data_outcomes, halves, reads = execute_data_client(q, profile, work, libdir, loader)
            for mode, observation in reads.items():
                read_report["/".join((host, key, mode))] = observation
            for label, observation in halves.items():
                half_report["/".join((host, key, label))] = observation
            for mode, observation in data_outcomes.items():
                data_report["/".join((host, key, mode))] = observation
    if hosts != {"Linux", "macOS", "Windows"} or 2 * len(report) != 576:
        raise ValueError("incomplete native host or Linux target coverage")
    save(args.output / "versioned-alignment-execution.json", dict(source=PRODUCT, executions=576, results=report))
    if len(data_report) != 216:
        raise ValueError("incomplete exported-data execution coverage")
    save(args.output / "export-data-execution.json", dict(source=PRODUCT, executions=864, results=data_report))
    if 2 * len(half_report) != 1728:
        raise ValueError("incomplete split-object execution coverage")
    save(args.output / "export-halves-execution.json", dict(source=PRODUCT, executions=1728, results=half_report))
    if 2 * len(read_report) != 1008:
        raise ValueError("incomplete read-only export execution coverage")
    save(args.output / "export-reads-execution.json", dict(source=PRODUCT, executions=1008, results=read_report))
    print("All 1,008 read-only export executions passed")
    print("All 576 executions of the three hosts' versioned TLS products passed")
    print("All 864 exported-data and 1,728 split-object executions passed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("build", "execute"))
    parser.add_argument("--output", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--product", type=lambda p: Path(p).resolve(), default=Path.cwd())
    parser.add_argument("--host")
    for name in ("neverd", "old-tools", "new-tools", "sysroots"):
        parser.add_argument("--" + name, type=lambda p: Path(p).resolve())
    args = parser.parse_args()
    if subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=args.product, text=True).strip() != PRODUCT:
        raise ValueError("unexpected NeverD source")
    sys.path.insert(0, str(args.product / "scripts"))
    import check_mips_relink_symbolic as q
    profiles = {tag: p for tag, p in q.dynamic_profiles((2,)) if p.isa == "classic"}
    if set(profiles) != {f"r2-{abi}-{endian}" for abi in ("o32", "n32", "n64") for endian in ("be", "le")}:
        raise ValueError("incomplete MIPS profile set")
    if args.action == "build":
        if args.host not in ("Linux", "macOS", "Windows") or not all(
                (args.neverd, args.old_tools, args.new_tools, args.sysroots)):
            parser.error("building requires a host, both fork tool directories, the CLI and the target sysroots")
        build(args, q, profiles)
    else:
        execute(args, q, profiles)


if __name__ == "__main__":
    main()

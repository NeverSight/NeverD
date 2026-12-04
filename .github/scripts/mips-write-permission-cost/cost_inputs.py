"""Build the exact versioned and mixed-export fixtures for the macOS timing comparison."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

FORKS = ("a18ac53d7f062522d6667c2f6afc2236764e8c29", "57b005c9e6d71aaa757007f17d2c079dae269838")
TOOLS = (("827466320d54657235b6354268def8cf9e928fd297b8d7a7c2e3a770036323d4", "26f0332fc7dc16c34e158252b94be2d8c82dccb598089f39ef2257bb9683a60e"),
         ("0de9e65a01da2e9ecebe1bafb7a4ab74f20d1a24ba8dd397dd001a2d7f93e284", "a78af0ce9d98b5d2bd90295337a2e8dbe80d7f1addc1d316f2263f941ca88a76"))

CONSUMER = """
extern int calc(int);
#ifdef VERSIONED
extern unsigned char payload[65];
#else
extern int rw_0, zero_3, relro_2;
extern const int ro_1;
#endif
int main(int argc, char **argv, char **env) {
#ifdef VERSIONED
  volatile unsigned char *p=payload;
  if ((__UINTPTR_TYPE__)p % 64 || p[0]!=3 || p[64]!=7) return 81;
  p[0]=17; p[64]=29;
  if (p[0]!=17 || p[64]!=29) return 82;
#else
  volatile int *rw=&rw_0, *zero=&zero_3;
  if (*rw!=1 || ro_1!=2 || relro_2!=3 || *zero!=0) return 83;
  *rw=17; *zero=29;
  if (*rw!=17 || *zero!=29) return 84;
#endif
  return calc(1);
}
"""


def sha(path):
    with path.open("rb") as file:
        return hashlib.file_digest(file, "sha256").hexdigest()


def command(args, cwd):
    subprocess.run(list(map(str, args)), cwd=cwd, check=True, timeout=120)


def mixed_source():
    groups = ("int rw_%d=%d;", "const int ro_%d=%d;",
              '__attribute__((section(".data.rel.ro"))) int relro_%d=%d;', "int zero_%d;")
    return "".join(groups[i % 4] % ((i,) if i % 4 == 3 else (i, i + 1)) + "\n"
                   for i in range(256)) + "int calc(int x){return x+DELTA;}\n"


def prepare(work, args):
    sys.path.insert(0, str(args.product_scripts))
    from check_mips_relink_dynamic import SOURCES, c_target_flags, dynamic_profiles, glibc_loader

    expected = json.loads(Path(__file__).with_name("workload.json").read_bytes())
    tasks = {}
    inventory = {}
    for directory, revision, hashes in zip((args.old, args.new), FORKS, TOOLS, strict=True):
        for name, checksum in zip(("clang", "ld.lld"), hashes, strict=True):
            exe = directory / name
            if sha(exe) != checksum or revision not in subprocess.check_output([exe, "--version"], text=True):
                raise ValueError(f"unexpected {revision} tool {exe}")
    for tag, profile in dynamic_profiles((2,)):
        if profile.isa != "classic":
            continue
        flags = [*c_target_flags(profile), "-ffunction-sections"]
        libdir, loader = glibc_loader(profile)
        runtime = args.runtimes / tag / libdir
        for kind in ("versioned", "table-mixed"):
            key = f"{tag}/{kind}"
            case = work / key
            case.mkdir(parents=True)
            dest = args.out / "images" / key
            dest.mkdir(parents=True)
            version = ""
            manifest = dict(shared=True, objects=["base.o"], original="base.o", replacement="update.o",
                            function="calc", layout="base.ld", sectionLayout="moved.ld", section=".calc.update")
            if kind == "versioned":
                source = (SOURCES / "versioned.c").read_text()
                version = "VERSION { MIPS_1 { }; MIPS_2 { global: hook; bias; counter; scratch; payload; calc; local: *; } MIPS_1; }\n"
            else:
                source = mixed_source()
                manifest["linuxPageSize"] = 4096
            (case / "unit.c").write_text(source)
            (case / "build.json").write_text(json.dumps(manifest))
            for name, place in (("base.ld", ".calc.base"), ("moved.ld", ".calc.update ALIGN(4096) + 16384")):
                (case / name).write_text(version + "SECTIONS { " + place + " : { *(.text.calc) } } INSERT AFTER .text;\n")
            for revision, compiler, delta in (("base", args.old, 5), ("update", args.new, 9)):
                command([compiler / "clang", *flags, f"-DDELTA={delta}", "-c", "unit.c", "-o", revision + ".o"], case)
            (case / "consumer.c").write_text(CONSUMER)
            for mode, linker, script, obj in (("original", args.old, "base.ld", "base.o"),
                                               ("section", args.new, "moved.ld", "update.o"),
                                               ("inplace", args.new, "base.ld", "update.o")):
                image = case / (mode + ".so")
                command([linker / "ld.lld", "-shared", "--soname=libdual.so.1", "-T", script, "-o", image, obj], case)
                checksum = sha(image)
                if mode == "original":
                    for source_path, name in ((SOURCES / "start.S", "start.o"), (SOURCES / "entry.c", "entry.o"),
                                              (case / "consumer.c", "client.o")):
                        flags_extra = ["-DVERSIONED"] if kind == "versioned" else []
                        command([args.old / "clang", *flags, *flags_extra, "-c", source_path, "-o", name], case)
                    command([args.old / "ld.lld", "-pie", "--dynamic-linker", f"/{libdir}/{loader}",
                             "-rpath", f"/{libdir}", "-e", "__start", "-o", dest / "consumer", "start.o",
                             "entry.o", "client.o", image, runtime / "libc.so.6", runtime / loader], case)
                    shutil.copy2(image, dest / image.name)
                    continue
                if expected[key + "/" + mode] != checksum:
                    raise ValueError(f"{key} {mode} differs from the measured desktop ELF")
                output = case / "updated.so"
                cmd = ["patch", case / "original.so", "--relink=build.json", "--mode=" + mode,
                       "--original-linker-path=" + str(args.old / "ld.lld"), "--linker-path=" + str(args.new / "ld.lld"),
                       "-o", output]
                for client in (args.base, args.current):
                    os.environ["DYLD_LIBRARY_PATH"] = str(client)
                    command([client / "neverd", *cmd], case)
                    if sha(output) != checksum:
                        raise ValueError(f"{client} {key} {mode} produced the wrong ELF")
                shutil.copy2(output, dest / image.name)
                tasks[tag, kind, mode] = case, cmd, output, checksum
            inventory[key] = {item.name: sha(item) for item in dest.iterdir()}
            inventory[key]["runtime"] = {n: sha(runtime / n) for n in ("libc.so.6", loader)}
    if len(tasks) != 24 or len(inventory) != 12:
        raise ValueError("incomplete MIPS comparison")
    (args.out / "inventory.json").write_text(json.dumps(inventory, indent=2, sort_keys=True) + "\n")
    return tasks

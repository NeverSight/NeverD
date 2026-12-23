"""Prepare a Fast batch in a fresh directory or an otherwise empty Harness project."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import itertools
from pathlib import Path
import re
import shutil
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(1, str(Path(__file__).resolve().parents[3] / "neverd-bench"))

import contract as k
import fast_text_check as fast
import machine
import probes
import records
import scalars

HERE = Path(__file__).resolve().parent
PRIMARY = {
    "word-copies": ("warehouse", "meter", "bands"),
    "call-slots": ("packing", "tickets", "millage"),
}
FRESH = {"word-copies": ("depots", "tiers"), "call-slots": ("passes",)}
POST = {"word-copies": ("stocktake",), "call-slots": ("renewal",)}
EXPERTS = {"word-copies": "typed-copies", "call-slots": "call-layout"}
TASK = """Repair real NeverD fast_text_check.py Python logic. Only solve the Item below. The first counterexample comes from the frozen checker. Use write_candidate with content equal to a JSON object encoded as a string: {"source":"def ...\\n    ..."} containing one COMPLETE replacement Python function. No markdown, configuration edits, special-cased fixtures, imports or other functions at top level. Preserve the exact signature, use pure string logic and re (preloaded); no regex lookaround or I/O. Finish after staging. On rejection improve your previous candidate; stdout can still show the ORIGINAL seed function.
Item word-copies: fix word_copies(body, pointers, words). body is C text, pointers and words are sets of names. Convert a direct assignment of a named pointer into an integer word with an explicit full-width cast. This includes word-sized declaration initializers. Require positive type evidence from words or the actual declaration, not another scope. Never guess type from a variable name. For an explicit 8/16/32-bit signed or unsigned integer cast of a known bare pointer, insert (uintptr_t) before the name. Do not change indexing, postfix operations, strings or comments. Preserve every other token and all spacing and line endings.
Item call-slots: fix place_arguments. CALLN_(addr,...) and CALLP_((fn),...) initialize a C uint64_t[16]. Preserve complete bit patterns of pointers and integers, ABI positions, designators, all expressions, nested calls and empty calls. Only integer conversions/grouping of argument values may change. Use the preloaded helpers listed by read_candidate for nested expressions. machine has arguments, result_address, stack, bits and word."""
# The manifest pins the three entry scripts. Bind their local dependencies too.
GUARD = """import hashlib, sys
from pathlib import Path
root = Path(__file__).resolve().parent / "impl"
for name, expected in {hashes!r}.items():
    path = root / name
    if (not Path(name).is_absolute() and path.is_symlink()) or hashlib.sha256(path.read_bytes()).hexdigest() != expected:
        sys.exit("Frozen Fast dependency changed; prepare and review a new project.")
sys.path.insert(0, str(root))
from {module} import main
main()
"""


def executable(name):
    path = shutil.which(name)
    if not path:
        raise ValueError("Missing tool: " + name)
    return str(Path(path).absolute())


def image(spec):
    tools, directory, family, arch, opt, seed = spec
    tag = f"{family}-{arch}-{opt}"
    with tempfile.TemporaryDirectory(prefix="nd-owned-") as tmp:
        root = Path(tmp)
        if family == "records":
            path = HERE.parents[3] / "unittests/lift/x86_64/test_debug_records.c"
            text = path.read_text()
            names = [*records.SUBJECTS, records.LEAF]
            elf = records.build_fixture(tools, path, root, arch, opt)
        else:
            text = (
                "typedef unsigned long long u64;\n"
                "#define FN __attribute__((noinline, used)) u64\n"
                f"#define RATE {seed * 2 + 3}ULL\n"
                + (HERE / "cases" / (family + ".c")).read_text()
            )
            names = re.findall(r"^FN (\w+)\(", text, re.M)
            elf = machine.build(tools, text, root, arch, names[0], opt)
        return seal(
            tools, directory, elf, names, tag, arch, seed, k.digest(text.encode())
        )


def seal(tools, directory, elf, names, tag, arch, seed, source_sha256):
    root = elf.parent
    functions = machine.Fixture(elf, arch).functions
    machine.require(
        sorted(functions.values()) == sorted(names), "Lost fixture function: " + tag
    )
    for suffix, options in ((".fast.c", []), (".single.c", ["--func", names[0]])):
        machine.command(
            [tools["nd"], "fast-decompile", elf.name, *options, "-o", "listing.c"],
            root,
        )
        listing = root / "listing.c"
        machine.require(listing.is_file(), "Missing Fast text for " + tag)
        shutil.move(listing, directory / (tag + suffix))
    data = elf.read_bytes()
    (directory / (tag + ".elf")).write_bytes(data)
    return dict(
        id=tag,
        arch=arch,
        entries=sorted(functions),
        seed=seed,
        source_sha256=source_sha256,
        elf_sha256=k.digest(data),
    )


def make_batch(project, filename, suites, tools, script, nonce, *, batches=None):
    items = []
    for item, families in suites.items():
        relative = Path("inputs") / Path(filename).stem / item
        directory = project / relative
        directory.mkdir(parents=True)
        specs = []
        for family, arch, opt in itertools.product(
            families, machine.TARGETS, ("O1", "Os")
        ):
            specs.append((tools, directory, family, arch, opt, nonce))
            nonce += 1
        with ThreadPoolExecutor(max_workers=3) as pool:
            images = list(pool.map(image, specs))
        functions = sum(len(img["entries"]) for img in images)
        checks = dict(
            types=len(images),
            functions=functions,
            machine=functions * machine.TRIALS,
            listings=len(images) * 10,
        )
        if item == "word-copies":
            checks["types"] += (
                len(probes.BOUNDARY) + len(probes.COPIES) + len(probes.SNIPPETS)
            )
        else:
            checks["abi"] = len(probes.slots(fast))
        job = dict(item=item, images=images, initial=script.code[k.ITEMS[item]])
        entry = dict(
            id=item,
            input=relative.as_posix(),
            expert=EXPERTS[item],
            checks=checks,
            proposal_guide=script.guide(item),
        )
        if batches is not None:
            job["series"] = True
            entry["replay_checks"] = checks
        k.save(directory / "job.json", job)
        items.append(entry)
        print(filename, item, len(images), "ELFs;", checks, flush=True)
    if batches is None:
        manifest(project, filename, items, TASK)
    else:
        batches.append(dict(id=Path(filename).stem, items=items))
    return nonce


def make_records(project, tools, script, nonce):
    """Use only original listings of the in-tree record fixture."""
    relative = Path("inputs/records")
    directory = project / relative
    directory.mkdir(parents=True)
    variants = [
        ("x86_64", "O0"),
        ("riscv64", "O0"),
        ("aarch64", "O1"),
        ("riscv64", "O1"),
        ("aarch64", "O2"),
        ("riscv64", "O2"),
    ]
    images = [
        image((tools, directory, "records", arch, opt, nonce + i))
        for i, (arch, opt) in enumerate(variants)
    ]
    make_fixture_batch(
        project,
        relative,
        script,
        images,
        records.counts(len(images)),
        "A typed pointer expression can also be a complete frame address "
        "token (such as &local_40) in pointers. Match the entire token. A lost "
        "call argument is a Fast producer issue: never invent arguments or change "
        "the checker.",
    )


def make_scalars(project, tools, script, nonce, sqlite, libc, *, kernels=False):
    relative = Path("inputs/kernels" if kernels else "inputs/scalars")
    directory = project / relative
    directory.mkdir(parents=True)
    images = []
    with tempfile.TemporaryDirectory(prefix="nd-scalars-") as tmp:
        paths = scalars.fixtures(
            tools, sqlite.resolve(), libc.resolve(), Path(tmp), kernels=kernels
        )
        for arch, name, src, elf in paths:
            tag = name + "-" + arch
            images.append(
                seal(
                    tools,
                    directory,
                    elf,
                    [name],
                    tag,
                    arch,
                    nonce + len(images),
                    k.digest(src.read_bytes()),
                )
            )
            if kernels and name in scalars.LOGS:
                images[-1]["replay_only"] = True

    def counts(n):
        return dict(types=n, listings=2 * n, functions=n, machine=n * scalars.TRIALS)

    extra = sum(bool(d.get("replay_only")) for d in images)
    make_fixture_batch(
        project,
        relative,
        script,
        images,
        counts(len(images) - extra),
        "Keep explicit narrowing of a pointer through uintptr_t. A wrong or "
        "missing native result needs a rebuilt producer, not a scripted result.",
        replay_checks=counts(extra) if extra else None,
    )


def make_fixture_batch(
    project, relative, script, images, checks, prompt, *, replay_checks=None
):
    item = "word-copies"
    filename = relative.name + ".json"
    k.save(
        project / relative / "job.json",
        dict(
            item=item,
            profile=relative.name,
            images=images,
            initial=script.code[k.ITEMS[item]],
        ),
    )
    row = dict(
        id=item,
        input=relative.as_posix(),
        expert=EXPERTS[item],
        checks=checks,
        proposal_guide=script.guide(item),
    )
    if replay_checks:
        row["replay_checks"] = replay_checks
        print(filename, "additional replay:", replay_checks, flush=True)
    manifest(
        project,
        filename,
        [row],
        TASK + "\n" + prompt,
    )
    print(filename, item, len(images), "ELFs;", checks, flush=True)


def manifest(project, filename, entries, task, *, series=False):
    plan = dict(
        version=2 if series else 1,
        name="nd-fast",
        seed="seed",
        publish="delivery",
        runner="runner.py",
        checker="checker.py",
        updater="update.py",
        task=task,
    )
    plan["batches" if series else "items"] = entries
    k.save(project / filename, plan)


def prepare_families(project, tools, script, nonce, *, series=False):
    batches = [] if series else None
    for filename, suites in (
        ("batch.json", PRIMARY),
        ("next.json", FRESH),
        ("post.json", POST),
    ):
        nonce = make_batch(
            project, filename, suites, tools, script, nonce, batches=batches
        )
    if series:
        manifest(project, "series.json", batches, TASK, series=True)


def install(project, tools):
    impl = project / "impl"
    impl.mkdir()
    for name in (
        "contract",
        "machine",
        "probes",
        "records",
        "scalars",
        "runner",
        "checker",
        "update",
    ):
        shutil.copyfile(HERE / f"{name}.py", impl / f"{name}.py")
    shutil.copyfile(fast.__file__, impl / k.SCRIPT)
    k.save(
        impl / "tools.json",
        {name: path for name, path in tools.items() if name != "nd"},
    )
    hashes = {p.name: k.digest(p.read_bytes()) for p in sorted(impl.iterdir())}
    for name in ("cc", "ld", "guest"):
        # Keep executable names (ld.lld is a multicall binary).
        path = Path(tools[name])
        hashes[str(path)] = k.digest(path.read_bytes())
    for name in ("runner", "checker", "update"):
        (project / f"{name}.py").write_text(GUARD.format(hashes=hashes, module=name))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
    parser.add_argument(
        "--seed", type=Path, help="prior Fast version, read only as text"
    )
    parser.add_argument("--nd", default="neverd")
    parser.add_argument("--cc", default="clang")
    parser.add_argument("--ld", default="ld.lld")
    parser.add_argument("--guest", default="neverd-harness-python")
    parser.add_argument("--nonce", type=int, default=101)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument(
        "--scalars",
        nargs=2,
        type=Path,
        metavar=("SQLITE_C", "ZIG_LIBC"),
        help="Check real arithmetic, floating returns, dispatch and pointer conversions.",
    )
    modes.add_argument(
        "--kernels",
        nargs=2,
        type=Path,
        metavar=("SQLITE_C", "ZIG_LIBC"),
        help="Check mixed numeric ABIs and run additional log kernels on full replay.",
    )
    modes.add_argument(
        "--records",
        action="store_true",
        help="Gate the real struct-return and list traversal fixture only.",
    )
    modes.add_argument(
        "--combined",
        action="store_true",
        help="Gate one release on every family instead of reserving two holdouts.",
    )
    modes.add_argument(
        "--series",
        action="store_true",
        help="Run all three batches in order with shared experts and cumulative checks.",
    )
    args = parser.parse_args()
    tools = {n: executable(getattr(args, n)) for n in ("nd", "cc", "ld", "guest")}
    ref = Path(fast.__file__).read_text()
    seed = args.seed.read_text() if args.seed else ref
    script = k.Script(ref, seed)
    project = args.project.resolve()
    project.mkdir(parents=True, exist_ok=True)
    if any(p.name not in {".nd-harness", ".nd-agent"} for p in project.iterdir()):
        parser.error("Use a fresh Harness project with no other files.")
    (project / "seed").mkdir()
    (project / "seed" / k.SCRIPT).write_text(seed)
    install(project, tools)
    if args.scalars:
        make_scalars(project, tools, script, args.nonce, *args.scalars)
        return
    if args.kernels:
        make_scalars(project, tools, script, args.nonce, *args.kernels, kernels=True)
        return
    if args.records:
        make_records(project, tools, script, args.nonce)
        return
    if args.combined:
        families = {item: PRIMARY[item] + FRESH[item] + POST[item] for item in EXPERTS}
        make_batch(project, "all.json", families, tools, script, args.nonce)
        return
    prepare_families(project, tools, script, args.nonce, series=args.series)


if __name__ == "__main__":
    main()

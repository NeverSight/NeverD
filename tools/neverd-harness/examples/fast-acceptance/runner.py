"""Run the frozen Fast CLI with two isolated transforms, and write actual C outputs."""

from contextlib import redirect_stdout
import io
from pathlib import Path
import sys
import tempfile

import contract as k
import fast_text_check as fast
import probes
from machine import Rejected, require


def convert(cc, image, text):
    with tempfile.TemporaryDirectory(prefix="nd-runner-") as tmp:
        folder = Path(tmp)
        path = folder / "listing.c"
        path.write_text(text)
        before, stdout = sys.argv, io.StringIO()
        try:
            sys.argv = [k.SCRIPT, str(image), str(path), "--work", tmp, "--cc", cc]
            with redirect_stdout(stdout):
                status = fast.main()
        finally:
            sys.argv = before
        require((folder / "all.c").is_file(), "The Fast script produced no C.")
        return status, stdout.getvalue(), (folder / "all.c").read_text()


def run(source, chain, out, changes, job):
    tools = k.load(k.ROOT / "tools.json")
    script = k.Script.read(chain)
    if changes:
        script.change(job["item"], k.load(changes[0]))
    original_place = fast.place_arguments

    def guest(name, rows):
        return k.evaluate(tools["guest"], script, name, rows)

    def place(body, takes, machine, registers=None):
        row = k.callrow(body, takes, machine, registers)
        (actual,) = guest("place_arguments", [row])
        probes.same_calls(original_place(body, takes, machine, registers), actual, fast)
        return actual

    def copy(body, pointers, words):
        row = [body, sorted(pointers), sorted(words)]
        (actual,) = guest("word_copies", [row])
        probes.same_copies(row, actual, fast, check_types=not snippet)
        return actual

    # A single process owns a single item. Never import the published toolchain.
    fast.word_copies = copy
    fast.place_arguments = place
    snippet = False
    rows = {}
    for img in job["images"]:
        tag = img["id"]
        image = source / (tag + ".elf")
        text = (source / (tag + ".fast.c")).read_text()
        status, audit, c = convert(tools["cc"], image, text)
        (out / (tag + ".c")).write_text(c)
        rows[tag] = dict(sha256=k.digest(c.encode()), status=status, audit=audit)

    result = dict(script_sha256=k.digest(script.text().encode()), images=rows)
    if job.get("profile") in ("records", "scalars", "kernels"):
        k.save(out / "results.json", result)
        return
    if job["item"] == "word-copies":
        result["copies"] = guest(
            "word_copies", [r[1:] for r in probes.BOUNDARY + probes.COPIES]
        )
        first = next(d for d in job["images"] if d["arch"] == "x86_64")
        image = source / (first["id"] + ".elf")
        snippet = True
        result["snippets"] = []
        for _, body, _ in probes.SNIPPETS:
            text = (
                f"// 0x{first['entries'][0]:x}\nuint32_t test(uint8_t *rdi)\n"
                "{\n" + body + "\n}\n"
            )
            status, _, c = convert(tools["cc"], image, text)
            result["snippets"].append(dict(status=status, text=c))
    elif job["item"] == "call-slots":
        result["slots"] = guest(
            "place_arguments",
            [
                k.callrow(body, takes, m, regs)
                for _, body, m, takes, regs in probes.slots(fast)
            ],
        )
    else:
        raise Rejected("Unknown task.")
    k.save(out / "results.json", result)


def main():
    source, chain, out, *changes = map(Path, sys.argv[1:])
    job = k.load(source / "job.json")
    try:
        run(source, chain, out, changes, job)
    except (ValueError, TypeError, RecursionError) as exc:
        print(job["initial"])
        sys.exit(k.diagnostic(exc))

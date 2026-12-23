"""A private script snapshot plus two pure transforms. Never import the candidate."""

import ast
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile

from machine import Rejected, require

ITEMS = {"call-slots": "place_arguments", "word-copies": "word_copies"}
SCRIPT = "fast_text_check.py"
MAX_SOURCE = 9000
ROOT = Path(__file__).resolve().parent


def digest(data):
    return hashlib.sha256(data).hexdigest()


def load(path):
    return json.loads(path.read_bytes())


def save(path, obj):
    path.write_text(json.dumps(obj, indent=2, sort_keys=True, allow_nan=False) + "\n")


def function(text, name):
    nodes = [
        n
        for n in ast.parse(text).body
        if isinstance(n, ast.FunctionDef) and n.name == name
    ]
    require(len(nodes) == 1, "Expected one definition of " + name)
    return ast.get_source_segment(text, nodes[0])


def validate(src, base):
    """Limit edits to one pure def. The interpreter below is the isolation boundary."""
    require(
        isinstance(src, str) and 0 < len(src) <= MAX_SOURCE,
        "Supply a single short Python def.",
    )
    src = src.strip()
    try:
        tree = ast.parse(src)
        compile(tree, "<syntax check>", "exec")
    except (SyntaxError, RecursionError, ValueError) as exc:
        raise Rejected(f"Invalid Python: {str(exc)[:160]}") from None
    ref = ast.parse(base).body[0]
    require(
        len(tree.body) == 1 and isinstance(tree.body[0], ast.FunctionDef),
        "Provide just one complete Python def, no imports or tests.",
    )
    node = tree.body[0]
    require(
        node.name == ref.name
        and not node.returns
        and not getattr(node, "type_params", None)
        and ast.dump(node.args) == ast.dump(ref.args)
        and src == ast.get_source_segment(src, node),
        "Keep the exact signature: " + base.splitlines()[0],
    )
    blocked = (
        ast.Import,
        ast.ImportFrom,
        ast.ClassDef,
        ast.Global,
        ast.Nonlocal,
        ast.AsyncFunctionDef,
        ast.With,
        ast.AsyncWith,
        ast.Delete,
        ast.Await,
    )
    forbidden = set(
        "exec eval print input open compile globals locals vars dir getattr setattr "
        "delattr breakpoint help exit quit type object sys os pathlib subprocess "
        "builtins json super memoryview".split()
    )
    for n in ast.walk(node):
        require(
            not isinstance(n, blocked), "Pure transformations only; no imports or I/O."
        )
        if isinstance(n, ast.Attribute):
            require(
                not n.attr.startswith("_") and isinstance(n.ctx, ast.Load),
                "No private attributes or attribute writes.",
            )
        if isinstance(n, ast.Name):
            require(
                n.id not in forbidden and not n.id.startswith("__"),
                "Use local variables, pure string operations and re only.",
            )
        if isinstance(n, ast.FunctionDef):
            require(
                not n.decorator_list and not n.name.startswith("__"), "No decorators."
            )
    return src


class Script:
    """Preserve the complete approved file outside the two allowed functions."""

    def __init__(self, reference, candidate):
        self.reference = reference
        self.helpers = {
            "place_arguments": [
                function(reference, name) for name in ("match_paren", "split_arguments")
            ]
        }
        self.base = {name: function(reference, name) for name in ITEMS.values()}
        self.code = {
            name: validate(function(candidate, name), base)
            for name, base in self.base.items()
        }
        require(self.text() == candidate, "Changes outside the approved functions.")

    @classmethod
    def read(cls, folder):
        require(
            [p.name for p in folder.iterdir()] == [SCRIPT], "Unexpected toolchain file."
        )
        return cls((ROOT / SCRIPT).read_text(), (folder / SCRIPT).read_text())

    def guide(self, item):
        """Describe only the approved signature and helpers loaded into this guest."""

        def signature(source):
            node = ast.parse(source).body[0]
            return f"def {node.name}({ast.unparse(node.args)}):"

        name = ITEMS[item]
        return dict(
            signature=signature(self.base[name]),
            helpers=[signature(src) for src in self.helpers.get(name, ())],
            max_characters=MAX_SOURCE,
            proposal={"source": "One complete Python def returning a string."},
        )

    def change(self, item, proposal):
        require(
            item in ITEMS
            and isinstance(proposal, dict)
            and set(proposal) == {"source"},
            'Expected {"source":"def ..."} for the assigned transform.',
        )
        name = ITEMS[item]
        source = validate(proposal["source"], self.base[name])
        require(
            ast.dump(ast.parse(source)) != ast.dump(ast.parse(self.code[name])),
            "Change the logic, not just comments or configuration.",
        )
        self.code[name] = source

    def text(self):
        # Compute all offsets in the reference, not in a previously inserted string.
        result = self.reference
        for name in sorted(
            self.base, key=lambda n: self.reference.index(self.base[n]), reverse=True
        ):
            start = self.reference.index(self.base[name])
            result = (
                result[:start]
                + self.code[name]
                + result[start + len(self.base[name]) :]
            )
        return result


def callrow(body, takes, machine, registers):
    return [
        body,
        sorted(takes),
        machine.arguments,
        machine.result_address,
        machine.stack,
        machine.bits,
        machine.word,
        registers or {},
    ]


GUEST = """import re
import json
from dataclasses import dataclass
@dataclass
class TestMachine:
    arguments: list
    result_address: str
    stack: int
    bits: int
    word: str
"""
EXPRESSIONS = {
    "word_copies": "word_copies(row[0], set(row[1]), set(row[2]))",
    "place_arguments": "place_arguments(row[0], set(row[1]), TestMachine(*row[2:7]), "
    "{int(k):v for k,v in row[7].items()})",
}


def evaluate(guest, script, name, rows):
    """Monty receives the function and plain values; no paths, tools or environment."""
    helpers = "\n\n".join(script.helpers.get(name, ()))
    payload = repr(json.dumps(rows, ensure_ascii=True))
    program = (
        GUEST
        + helpers
        + "\n\n"
        + script.code[name]
        + f"\n\nrows = json.loads({payload})\nanswers = []\n"
        + f"for row in rows:\n    answers.append({EXPRESSIONS[name]})\n"
        + "print(json.dumps(answers))\n"
    )
    with tempfile.TemporaryDirectory(prefix="nd-pure-") as tmp:
        (Path(tmp) / "guest.py").write_text(program)
        proc = subprocess.run(
            [
                guest,
                "--max-memory",
                "96MB",
                "--max-feed-duration",
                "12",
                "--max-total-sleep",
                "0",
                "guest.py",
            ],
            cwd=tmp,
            env={},
            stdin=subprocess.DEVNULL,
            capture_output=True,
            timeout=18,
        )
    if proc.returncode:
        lines = proc.stderr.decode("utf-8", "replace").splitlines()[-5:]
        note = " ".join(s.strip() for s in lines if len(s) < 240 and "rows =" not in s)
        raise Rejected("Isolated " + name + ": " + note[-500:])
    values = json.loads(proc.stdout)
    require(
        isinstance(values, list)
        and len(values) == len(rows)
        and all(isinstance(x, str) for x in values),
        "Return one transformed string per input.",
    )
    return values


def diagnostic(exc):
    return re.sub(r"/(?:Users|private|var|tmp)/\S+", "<path>", str(exc))[:900]

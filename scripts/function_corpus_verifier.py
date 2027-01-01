"""Finite execution checks for a fixed, freestanding NeverD corpus profile.

The default compiler runs on the host: callers must bind the ELF, vectors and
source to a reviewed build. For model output a separate, isolated compiler is
mandatory. Only the Fast fixture emulator executes target code.
"""

from functools import cache
from hashlib import sha256, shake_256
import importlib.util
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

if __package__:
    from . import function_corpus_integer as integer
else:
    import function_corpus_integer as integer


MACHINE_PATH = (Path(__file__).resolve().parents[1]
                / "tools/neverd-harness/examples/fast-acceptance/machine.py")
LEVELS = {"primary": "O2", "replay": "O1"}


@cache
def load_machine():
    """Load this checkout's fixture runner without changing the import path."""
    spec = importlib.util.spec_from_file_location("neverd_fast_machine", MACHINE_PATH)
    machine = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(machine)
    return machine


def validate_vectors(vectors, *, contract=None):
    if contract is not None:
        integer.signature(contract)
    if not isinstance(vectors, dict) or vectors.keys() != LEVELS.keys():
        raise ValueError("Need primary and replay vectors.")
    seen = set()
    for suite, rows in vectors.items():
        if not isinstance(rows, list) or not rows:
            raise ValueError(f"Empty or invalid {suite} suite.")
        for i, row in enumerate(rows):
            args = row.get("args") if isinstance(row, dict) else None
            if contract is not None:
                types = contract["parameters"]
                if (not isinstance(args, list) or len(args) != len(types)
                        or not all(integer.represents(x, t) for x, t in zip(args, types))
                        or not integer.represents(row.get("expected"), contract["result"])):
                    raise ValueError(f"{suite}[{i}] does not fit the native signature.")
            elif (not isinstance(args, list) or len(args) != 3
                  or any(type(x) is not int or not 0 <= x < 2**64 for x in (*args, row.get("expected")))):
                raise ValueError(f"{suite}[{i}] needs three u64 arguments and a u64 result.")
            if tuple(args) in seen:
                raise ValueError(f"{suite}[{i}] repeats an input.")
            seen.add(tuple(args))


def _counts():
    return dict(returned=0, stack_restored=0, memory_unchanged=0, return_matches=0)


def _compare(machine, original, entry, candidate, pc, name, rows, report, contract):
    for index, row in enumerate(rows):
        data = shake_256(f"{name}:{index}".encode()).digest(machine.PAGE)
        for side, image, address in (("original", original, entry), ("candidate", candidate, pc)):
            counts = report[side]
            case = dict(side=side, suite=name, index=index, args=row["args"],
                        expected=row["expected"])
            try:
                # Fixture.run checks the return PC and SP before exposing the result.
                args = [v & ((1 << 64) - 1) for v in row["args"]]
                actual, after = image.run(address, args, data)
                if contract is not None:
                    actual = integer.result_value(actual, contract["result"])
            except machine.Rejected as exc:
                reason = str(exc)
                status = "error"
                if reason == "Execution timed out or did not return.":
                    status = "timeout"
                elif reason == "Stack not restored at return.":
                    status = "mismatch"
                    counts["returned"] += 1
                return dict(status=status, reason=reason, counterexample=case)
            counts["returned"] += 1
            counts["stack_restored"] += 1
            counts["return_matches"] += actual == row["expected"]
            counts["memory_unchanged"] += after == data
            report["checked"] += side == "candidate"
            if actual != row["expected"] or after != data:
                case["actual"] = actual
                if after != data:
                    pos = next(i for i in range(machine.PAGE) if data[i] != after[i])
                    case.update(memory_offset=pos, expected_byte=data[pos], actual_byte=after[pos])
                return dict(status="mismatch", reason=f"{side} return or data page differs",
                            counterexample=case)
    return dict(status="match")


def verify(elf: Path, arch: str, entry: int, source: str, symbol: str,
           vectors: dict, tools: dict, *, compile_candidate=None, contract=None, trap=False) -> dict:
    """Compare a standalone integer function to the fixture and oracle.

    Stop on the first failure, retaining both suite denominators. A checked
    vector has returned on both sides, including a differing candidate result.
    A supplied compiler(root, arch, source, opt) must return a standalone ELF
    path. Never fall back to compiling locally on its failure.
    """
    result = dict(status="error", checked=0, total=0, compiled=0, suites={})
    try:
        validate_vectors(vectors, contract=contract)
        if compile_candidate is not None and (contract is not None or trap):
            raise ValueError("Isolated submissions require the unsigned three-argument profile.")
    except ValueError as exc:
        return dict(result, reason=str(exc))
    for name, level in LEVELS.items():
        size = len(vectors[name])
        result["total"] += size
        result["suites"][name] = dict(status="skipped", optimization=level, total=size,
                                      checked=0, compiled=False, original=_counts(), candidate=_counts())
    if arch not in ("x86_64", "aarch64"):
        return dict(result, status="unsupported", reason="Unsupported fixture architecture.")
    if not isinstance(source, str) or not source.strip():
        return dict(result, reason="Missing C source.")
    try:
        from elftools.common.exceptions import ELFError
        machine = load_machine()
    except ImportError as exc:
        return dict(result, status="skipped", reason=str(exc))

    stage = "original"
    try:
        result.update(elf_sha256=sha256(elf.read_bytes()).hexdigest(),
                      source_sha256=sha256(source.encode()).hexdigest(),
                      vectors_sha256=sha256(json.dumps(vectors, sort_keys=True).encode()).hexdigest())
        original = machine.Fixture(elf, arch)
        machine.require(entry in original.functions, "Unknown original entry.")
        for name, report in result["suites"].items():
            stage = "compile"
            with TemporaryDirectory(prefix="nd-function-") as tmp:
                level = report["optimization"]
                if compile_candidate is not None:
                    binary = compile_candidate(Path(tmp), arch, source, level)
                else:
                    # Link program.o alone. For unknown names select the sole
                    # symbol below, never infer one from the C listing.
                    binary = machine.build(tools, source, Path(tmp), arch,
                                           "0" if symbol == "auto" else symbol, level,
                                           compile_flags=("-fsanitize=undefined", "-fsanitize-trap=all")
                                           if trap else (),
                                           link_flags=("--threads=1",))
                stage = "candidate"
                report["elf_sha256"] = sha256(binary.read_bytes()).hexdigest()
                report["compiled"] = True
                result["compiled"] += 1
                candidate = machine.Fixture(binary, arch)
            machine.require(len(candidate.functions) == 1, "Expected one candidate function.")
            (pc, actual_name), = candidate.functions.items()
            machine.require(symbol in ("auto", actual_name), "Wrong candidate function.")
            # No globals: only the stack and the observed data page may be writable.
            machine.require(all(addr == machine.STACK for image in (original, candidate)
                                for addr, _ in image.writable), "Writable ELF state is unsupported.")
            stage = "execution"
            outcome = _compare(machine, original, entry, candidate, pc, name, vectors[name], report, contract)
            result["checked"] += report["checked"]
            report["status"] = outcome["status"]
            if outcome["status"] != "match":
                return dict(result, stage=stage, **outcome)
    except subprocess.TimeoutExpired as exc:
        result.update(status="timeout", reason=f"Tool exceeded {exc.timeout}s.")
    except machine.Rejected as exc:
        result.update(status="error" if stage == "compile" else "unsupported", reason=str(exc))
    except ValueError as exc:
        result.update(status="unsupported" if stage == "compile" else "error", reason=str(exc))
    except (OSError, RuntimeError, subprocess.CalledProcessError, ELFError, machine.uc.UcError) as exc:
        missing = stage == "compile" and isinstance(exc, FileNotFoundError)
        result.update(status="skipped" if missing else "error", reason=str(exc))
    else:
        return dict(result, status="match")
    if stage != "original":
        report["status"] = result["status"]
    return dict(result, stage=stage)

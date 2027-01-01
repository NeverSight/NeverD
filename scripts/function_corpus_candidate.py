"""Opt-in, offline compiler for the corpus's unsigned expression language.

This is not a C parser. Never forward the submitted text to a compiler: render
only validated operations with unsigned operands and explicit grouping.
"""

from functools import cache
from pathlib import Path
import re
import subprocess

if __package__:
    from .function_corpus_source import SIGNATURE
    from .function_corpus_verifier import load_machine
else:
    from function_corpus_source import SIGNATURE
    from function_corpus_verifier import load_machine


# C precedence, lowest first. Division, pointer operations and side effects
# have no productions. Counts must be literal or masked to fit 64-bit shifts.
PRECEDENCE = {op: level for level, group in enumerate(
    ("|", "^", "&", "== !=", "< <= > >=", "<< >>", "+ -", "*"), 1) for op in group.split()}
LITERAL = r"(?:0[xX][0-9a-fA-F]+|0|[1-9][0-9]*)(?:[uU](?:LL|ll)?)?"
TOKEN = re.compile(LITERAL + r"|<<|>>|<=|>=|==|!=|--|\+\+|\S", re.ASCII)


def expression(source: str) -> str:
    """Render a bounded expression over a, b, c. Every value is a u64."""
    if not isinstance(source, str) or len(source) > 512 or not source.isascii():
        raise ValueError("Expected at most 512 ASCII characters.")
    tokens = TOKEN.findall(source)
    if len(tokens) > 128:
        raise ValueError("Expression exceeds 128 tokens.")
    tokens.reverse()
    tokens.insert(0, "")

    def expect(token):
        if tokens.pop() != token:
            raise ValueError("Malformed candidate expression.")

    def parse(minimum=0):
        token = tokens.pop()
        small = False
        if token in ("a", "b", "c"):
            left = token
        elif re.fullmatch(LITERAL, token):
            value = int(token.rstrip("uUlL"), 0)
            if value >= 2**64:
                raise ValueError("Literal exceeds u64.")
            left, small = f"{value}ULL", value < 64
        elif token == "(":
            left, small = parse()
            expect(")")
        elif token in ("-", "~"):
            operand, _ = parse(max(PRECEDENCE.values()) + 1)
            left = f"({token}{operand})"
        else:
            raise ValueError("Unexpected candidate operand.")

        while PRECEDENCE.get(tokens[-1], -1) >= minimum:
            op = tokens.pop()
            right, rhs_small = parse(PRECEDENCE[op] + 1)
            if op in ("<<", ">>") and not rhs_small:
                raise ValueError("Shift count must be bounded below 64.")
            left = f"({left} {op} {right})"
            small = op == "&" and (small or rhs_small)
            if op in ("==", "!=", "<", "<=", ">", ">="):
                left = f"({left} ? 1ULL : 0ULL)"
        if minimum == 0 and tokens[-1] == "?":
            tokens.pop()
            yes, _ = parse()
            expect(":")
            no, _ = parse()
            left, small = f"({left} ? {yes} : {no})", False
        return left, small

    rendered, _ = parse()
    expect("")
    return rendered


# Fixed shell text. All compiler flags are chosen here; the only stdin is the
# generated translation unit. No compiler output is executed by the container.
BUILD = """
/usr/bin/clang "$@" -x c - -c -o f.o
/usr/bin/ld.lld --threads=1 -static --entry=f f.o -o f.elf
cat f.elf
"""


def compiler(image: str):
    """Return a verify(..., compile_candidate=...) callback for one local image."""
    if not isinstance(image, str) or not re.fullmatch(r"sha256:[0-9a-f]{64}", image):
        raise ValueError("A full local Docker image ID is required.")

    @cache
    def local_docker():
        context = subprocess.run(["docker", "context", "inspect", "--format",
                                  "{{.Endpoints.docker.Host}}"], capture_output=True, timeout=10)
        endpoint = context.stdout.decode().strip()
        if context.returncode or not endpoint.startswith("unix:///"):
            raise FileNotFoundError("A local Docker socket is required.")
        docker = ["docker", "--host", endpoint]
        info = subprocess.run([*docker, "image", "inspect", "--format",
                               "{{.Id}} {{json .Config.Volumes}}", image],
                              capture_output=True, timeout=10)
        if info.returncode or info.stdout.decode().strip() != image + " null":
            raise FileNotFoundError("Need a local pinned compiler image without declared volumes.")
        return docker

    def compile_candidate(root: Path, arch: str, source: str, opt: str) -> Path:
        if arch not in ("x86_64", "aarch64") or opt not in ("O2", "O1"):
            raise ValueError("Unsupported candidate target or optimization.")
        unit = SIGNATURE + " { return " + expression(source) + "; }\n"
        docker = local_docker()
        machine = load_machine()
        cidfile = root / "container.id"
        command = [
            *docker, "run", "--rm", "--pull=never", "--cidfile", str(cidfile), "-i",
            "--network=none", "--read-only", "--cap-drop=ALL", "--user=65534:65534",
            "--security-opt=no-new-privileges", "--no-healthcheck", "--log-driver=none",
            "--cpus=1", "--memory=512m", "--memory-swap=512m", "--pids-limit=32",
            "--ulimit=cpu=8:8", "--ulimit=fsize=1048576:1048576",
            "--tmpfs=/tmp:rw,nosuid,nodev,noexec,size=16m,mode=1777", "--workdir=/tmp",
            "--entrypoint=/bin/sh", image, "-ec", BUILD, "compiler",
            *machine.flags(arch), *machine.STRICT, "-fwrapv", "-fno-strict-aliasing", "-" + opt,
        ]
        try:
            run = subprocess.run(command, input=unit.encode(), capture_output=True, timeout=30)
        except (subprocess.TimeoutExpired, KeyboardInterrupt):
            # The verifier supplied a fresh directory not mounted in the container.
            # Never guess a name or clean up a different job's container.
            if cidfile.exists():
                cid = cidfile.read_text().strip()
                if re.fullmatch(r"[0-9a-f]{64}", cid):
                    subprocess.run([*docker, "rm", "-f", cid], capture_output=True, timeout=10)
            raise
        if run.returncode or not run.stdout.startswith(b"\x7fELF"):
            raise RuntimeError(f"Isolated compilation failed ({run.returncode}): "
                               + run.stderr[:300].decode(errors="replace"))
        result = root / "candidate.elf"
        result.write_bytes(run.stdout)
        return result

    return compile_candidate

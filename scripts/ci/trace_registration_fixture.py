"""Diagnose the influence of a hypothetical closed printf on the existing static solver.

The program is never executed. These substituted transfer results are not
acceptance evidence and do not belong to the product.
"""
import hashlib
import json
from pathlib import Path
import shlex
import subprocess
import sys

import tempfile

build = Path(sys.argv[1]).resolve()
out = Path(sys.argv[2]).resolve()
out.mkdir(exist_ok=True, parents=True)
scratch = tempfile.TemporaryDirectory(prefix="registration-trace-")
working = Path(scratch.name)
rows = json.loads((build / "compile_commands.json").read_bytes())
name = "RegistrationStateTransfer.cpp"
row, = [r for r in rows if Path(r["file"]).name == name]
source = Path(row["file"])
text = source.read_text()
source_hash = hashlib.sha256(text.encode()).hexdigest()


def replace(old, new):
    global text
    assert text.count(old) == 1, old
    text = text.replace(old, new)


text = "#include <cstdio>\n#include <cstdlib>\n" + text
replace("  for (const LowOp &Op : Block.Ops) {", """  for (const LowOp &Op : Block.Ops) {
    const bool incomingInvalid = Facts.Invalid;
    const bool incomingJump = After.JumpBindingsIntact;
    const bool incomingImport = After.Frame.ImportBindingsIntact;
    if (Function.Entry == 0x401580 && Op.Opcode == NdOp::CALL &&
        (Op.Addr == 0x4015b5 || Op.Addr == 0x401a7d)) {
      const bool format = Op.Addr == 0x4015b5;
      const auto &sp = After.Frame.Registers[x86reg::RSP / x86reg::GeneralRegStride];
      if (sp.Offset && sp == FrameValue::frame(*sp.Offset) && *sp.Offset <= -12) {
        const int32_t coordinate = *sp.Offset + (format ? 0 : 8);
        const auto arg = After.Frame.load(coordinate, 4);
        unsigned initialized = 0;
        for (unsigned byte = 0; byte < 4; ++byte)
          initialized += After.InitializedFrameBytes.count(coordinate + byte);
        std::fprintf(stderr,
          "INPUT %s initialized=%u image=%d scalar=%d value=%x tracked=%d\\n",
          format ? "original-format" : "integer-selector", initialized,
          int(arg.ImageAddress.has_value()), int(arg.Constant.has_value()),
          arg.ImageAddress.value_or(arg.Constant.value_or(0)), incomingImport);
      }
    }""")
replace("    const bool UnprovedCallEffects =", """    const bool isFormatter = Op.Opcode == NdOp::CALL && Op.NumInputs == 1 &&
        Op.Inputs[0].isConst() && Op.Inputs[0].Offset == 0x4045f0;
    if (isFormatter && std::getenv("NEVERD_DIAG_CLOSED_PRINTF")) {
      const auto &sp = After.Frame.Registers[x86reg::RSP / x86reg::GeneralRegStride];
      if (sp.Offset || sp.CallbackAddress) {
        CallSP = sp;
        CallPreservesImportBindings = true;
      }
    }
    const bool UnprovedCallEffects =""")
replace("    if (JumpCapture)\n      After.Frame.Registers", """    if (Function.Entry == 0x401580) {
      static thread_local unsigned lost = 0, invalid = 0;
      if ((incomingJump && !After.JumpBindingsIntact) ||
          (incomingImport && !After.Frame.ImportBindingsIntact)) {
        if (lost++ < 90)
          std::fprintf(stderr, "LOSS addr=%llx op=%u target=%llx inJump=%d outJump=%d inImport=%d outImport=%d parent=%d cb=%d unc=%d work=%zu\\n",
              (unsigned long long)Op.Addr, unsigned(Op.Opcode),
              (unsigned long long)(Op.NumInputs ? Op.Inputs[0].Offset : 0),
              incomingJump,After.JumpBindingsIntact,incomingImport,After.Frame.ImportBindingsIntact,
              After.Parent,After.Callback,After.Unknown,WorkUsed);
      }
      if (!incomingInvalid && Facts.Invalid && invalid++ < 140)
        std::fprintf(stderr,"INVALID addr=%llx parent=%d cb=%d work=%zu\\n",
            (unsigned long long)Op.Addr,After.Parent,After.Callback,WorkUsed);
    }
    if (JumpCapture)
      After.Frame.Registers""")
dest = working / name
dest.write_text(text)
obj = working / "transfer.o"
argv = shlex.split(row["command"])
argv[argv.index(str(source))] = str(dest)
argv[argv.index("-o") + 1] = str(obj)
argv[argv.index("-c"):argv.index("-c")] = ["-iquote", str(source.parent)]
subprocess.run(argv, cwd=build, check=True)
objects = [str(obj)]
trace_hashes = {}
# Report which physical arguments first lose the existing unwind proof.
unwind_name = "RegistrationStateLocalUnwind.cpp"
unwind_row, = [r for r in rows if Path(r["file"]).name == unwind_name]
unwind_file = Path(unwind_row["file"])
original = unwind_file.read_text()
lines = original.splitlines(keepends=True)
for i, line in enumerate(lines):
    if 'return Refuse();' in line:
        lines[i] = line.replace('return Refuse();', f'return Refuse({i + 1});')
unwind = ''.join(lines)
entry = '  auto Refuse = [&]() -> std::optional<FrameValue> {'
assert unwind.count(entry) == 1
unwind = '#include <cstdio>\n' + unwind.replace(entry, """
  auto Refuse = [&](int line) -> std::optional<FrameValue> {
    static thread_local unsigned refusals = 0;
    if (Function.Entry == 0x401580 && refusals++ < 220) {
      const auto &stack = After.Frame.Registers[x86reg::RSP / x86reg::GeneralRegStride];
      std::fprintf(stderr, "UNWIND addr=%llx line=%d stack=%d jump=%d iat=%d cb=%d unknown=%d invalid=%d level=%d work=%zu\\n",
          (unsigned long long)Op.Addr, line, stack.Offset.value_or(INT32_MAX),
          After.JumpBindingsIntact,After.Frame.ImportBindingsIntact,After.Callback,After.Unknown,
          Facts.Invalid,After.Levels.empty() ? INT32_MAX : *After.Levels.begin(),WorkUsed);
    }""")
unwind_dest = working / unwind_name
unwind_dest.write_text(unwind)
unwind_obj = working / "unwind.o"
unwind_argv = shlex.split(unwind_row["command"])
unwind_argv[unwind_argv.index(str(unwind_file))] = str(unwind_dest)
unwind_argv[unwind_argv.index("-o") + 1] = str(unwind_obj)
unwind_argv[unwind_argv.index("-c"):unwind_argv.index("-c")] = ["-iquote", str(unwind_file.parent)]
subprocess.run(unwind_argv, cwd=build, check=True)
objects.append(str(unwind_obj))
trace_hashes[unwind_name] = [hashlib.sha256(v.encode()).hexdigest() for v in (original, unwind)]
link = subprocess.check_output(["ninja", "-C", str(build), "-t", "commands", "-s",
                                "bin/NeverDSEHRuntimeMemoryTests"], text=True)
step, = [shlex.split(piece) for piece in link.strip().split(" && ")
         if " -o " in piece and "NeverDSEHRuntimeMemoryTests" in piece]
exe = working / "diagnostic-probe"
step[step.index("-o") + 1] = str(exe)
step[1:1] = objects
subprocess.run(step, cwd=build, check=True)

import os
report = {"source": str(source), "original_sha256": source_hash,
          "instrumented_sha256": hashlib.sha256(dest.read_bytes()).hexdigest(),
          "purpose": "hypothesis sensitivity only", "other_source_digests": trace_hashes, "variants": {}}
for mode in ("unaltered", "closed-printf"):
    env = os.environ.copy()
    env.pop("NEVERD_DIAG_CLOSED_PRINTF", None)
    if mode == "closed-printf":
        env["NEVERD_DIAG_CLOSED_PRINTF"] = "1"
    case = "RegistrationConditionalFrame.XCPT4CompletesWithinTheDefaultClosureBudget"
    result = subprocess.run([str(exe), "--gtest_filter=" + case,
                             "--gtest_output=xml:" + str(out / (mode + ".xml"))],
                            cwd=build, env=env, capture_output=True, text=True)
    (out / (mode + ".log")).write_text(result.stdout + result.stderr)
    losses = [line for line in result.stderr.splitlines() if line.startswith("LOSS ")]
    inputs = list(dict.fromkeys(line for line in result.stderr.splitlines()
                                if line.startswith("INPUT ")))
    report["variants"][mode] = {"status": result.returncode, "first_lost": losses[:6],
                                "observed_inputs": inputs}
    print(mode, result.returncode, losses[:4], flush=True)
(out / "report.json").write_text(json.dumps(report, indent=2) + "\n")

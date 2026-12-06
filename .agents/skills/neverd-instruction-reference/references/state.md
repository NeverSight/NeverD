# State of the instruction reference

What has landed, what is known to be wrong or weaker than the guide could
suggest, and what is open. Update it when an item closes or a new gap is proven.
Quote numbers from `python3 scripts/isa_help.py stats`, not from memory.

## What has landed

- The engine (`lookup`, `list` in `lib/sdk/capi/InstructionHelp.cpp`) reads nine
  embedded documents: `common.json` and one file per family. Every front end
  asks it: the C API (`neverd_instruction_help_json`,
  `neverd_instruction_help_list_json`), `neverd isa`, the worker operation
  `instruction_help`, and the workbench's instruction inspector, whose first
  page explains (right-click in the disassembly, graph or list and choose
  "Inspect instruction…", or "Explain instruction…" in the Help menu). It
  follows the cursor, copies as plain text and answers in the interface
  language.
- 8 families, 11 languages. Entries / aliases / examples / run, from `stats`:

  | Family | Entries | Aliases | Examples | Run |
  | --- | ---: | ---: | ---: | ---: |
  | x86, x86-64 | 841 | 126 | 546 | 531 |
  | AArch64 | 548 | 7 | 501 | 494 |
  | ARM (A32/T32) | 328 | 42 | 369 | 354 |
  | MIPS | 221 | 0 | 214 | 193 |
  | RISC-V | 330 | 0 | 347 | 206 |
  | PowerPC | 554 | 35 | 655 | 297 |
  | EVM | 89 | 1 | 40 | 40 |
  | Solana SBF | 80 | 0 | 83 | 83 |

  EVM and SBF are complete: every opcode the engine defines has an entry
  (`check --complete`). The other families document what real code uses; the
  guide's "Coverage of real code" table is the one-time measurement.
- `scripts/isa_help.py` validates (`check`), runs and records examples (`run`),
  counts (`stats`) and normalizes layout (`format`). Tests: ctest
  `NeverDInstructionReferenceData` (the validator and the shipped data),
  `NeverDInstructionHelpTests` (engine, C API and CLI), `NeverDWorkerInstructionHelp`
  (worker operation) and `NeverDGuiInstructionHelp` (the text the inspector's Explanation page shows).

## Known defects

1. **The first lookup parses every document.** `load()` parses `common` and all
   eight families on the first call, whichever family is asked. Measured with
   `/usr/bin/time -l` on one machine: `neverd isa --arch=sbf add64` and
   `neverd isa --arch=x86_64 jz` each cost about 0.3 s of CPU and 147 MB of peak
   resident memory, against 0.06 s and 13 MB for `neverd --help`. The CLI took
   1.0 to 2.5 s of wall time per lookup, of which 0.34 s was CPU; the rest is not
   explained. Later lookups in the same process reuse the parsed data. The
   worker was not measured.
2. **557 of 2,755 examples are worked out by hand.** No machine ran them and
   `check` cannot compare them with one. PowerPC 358 of 655, RISC-V 141 of 347,
   MIPS 21, ARM 15, x86 15, AArch64 7. Their notes say so in every language, but
   a slip in one stays undetected.
3. **AArch64 pointer-authentication examples are round trips.** Unicorn's `max`
   model runs `pac*` as no-ops: `pacdza x1` leaves `x1` unchanged because the
   enable bits of `SCTLR_EL1` are clear, and setting `EnDA` through
   `UC_ARM64_REG_CP_REG` made `pacdza` raise an unhandled CPU exception
   (Unicorn 2.1.4). A signing instruction's example therefore signs and
   authenticates again, and the `ldraa` and `ldrab` examples load through a
   pointer that `pacdza` or `pacdzb` left as it was. They prove the addressing
   and the write-back, not the signature.
4. **The translations were written with a language model and checked by
   machine only.** `check` proves presence, script, preserved literals and
   placeholders. It cannot tell a wrong term or an inexact sentence, and no
   native speaker has read them.
5. **`run --native` is unreliable.** On one macOS 15 machine, forcing every x86
   example onto the Rosetta 2 oracle errored on `call`, `repe cmpsb` and `enter`
   and once hung, leaving processes only a reboot removes. The default path
   (Unicorn first, the oracle for VEX, EVEX and Unicorn's rejections) is
   unaffected: a full `run` without `--write` of all 2,198 runnable examples
   reported no failure.
6. **The real-code coverage figures cannot be reproduced from the repository.**
   The sampling scripts and the corpora lived outside the tree, and `check`
   does not keep the table true. The first run also asked the wrong Capstone:
   the `capstone` 5.0.6 Python package, not the build the engine links. That
   package leaves three `subg`, one `ldxrh` and one `stlr` of the AArch64
   sample undecoded, which the guide then counted as instructions the engine's
   disassembler cannot decode; the engine's build decodes all 2,483,500. The
   x86-64 and AArch64 rows were measured again with the engine's build
   (`cs_open` with `CS_ARCH_AARCH64` or `CS_ARCH_X86`, over the bytes and
   boundaries `llvm-objdump` printed). The ARM, MIPS, RISC-V and PowerPC rows
   still come from the Python package, and the T32 objects of the ARM sample
   are gone, so that row cannot be re-run as it was.
7. **`stop` is a dead schema key.** `check` accepts it and `format` orders it,
   but no runner reads it and no example uses it.
8. **The inspector's layout was not reviewed on screen in all 11 languages.** Tests
   cover the text it shows and an offscreen start-up covers launch. Arabic is
   right to left, and the German and Russian texts are long.

## Open work

Ordered by what protects the data first, then what widens it.

1. **Run the validator in the quick repository checks.** CI reaches the data only
   through the ctest `NeverDInstructionReferenceData` in the full build. Add
   `python3 scripts/isa_help.py check --final` and
   `scripts.tests.test_isa_help` to the Python checks of `.github/workflows/ci.yml`
   (needs nothing installed; follow the workflow trust skill).
2. **Load per family.** Parse `common` and the asked family only, on demand.
   Done when `neverd isa --arch=sbf add64` costs a small fraction of the 0.3 s
   and 147 MB above, with a test that bounds a first lookup.
3. **Bring the coverage measurement into the repository.** A script that reads a
   file of mnemonic counts and reports entries and examples (by mnemonic and by
   instruction) through `neverd isa --list --json`, with a documented recipe for
   the corpora, disassembled with the engine's Capstone and not the Python
   package (defect 6). Then the guide's table can say how to refresh it.
4. **Add examples to the entries that lack one: 482 of 2,991.** Take the ones a
   runner here can already run first.
   - x86 313: system 82, AVX-512 opmask `k*` 51 and x87 45 (neither emulator
     runs the first; Unicorn cannot report `st(i)`, so an x87 example would
     report through memory), prefixes 11, and 124 others. Among those, SSE
     entries a runner should handle (`mpsadbw`, `pmaddubsw`, `pmulhrsw`,
     `pshufw`, `phminposuw`, `pcmpistri`, `movntdq`, `ldmxcsr`, `crc32`) and ADX
     (`adcx`, `adox`). Some have no state worth recording: `rcpps` and `rsqrtps`
     are approximations, `rdrand` and `rdtscp` are not repeatable.
   - AArch64 67: SVE and SVE2 43 (no emulator here runs them), SM3 and SM4 9,
     system 7, I8MM 5 (`smmla`, `ummla`, `usmmla`, `sudot`, `usdot`), MTE 2
     (`addg`, `subg`; Unicorn has no MTE), `bc.cond`.
   - EVM 51: the environment, call, create and code opcodes need a chain state;
     give the evaluator a fixed mock environment, or write stack-effect examples
     without a `report`. Others need none and are worth a look first (`push0`,
     `sgt`, `msize`, `pc`, `jump`, `jumpi`, `jumpdest`, `dupn`, `swapn`,
     `exchange`, `stop`, `log`).
   - RISC-V 19: scalar crypto 9, system 6, `slli64`, `srai64`, `srli64`, `nop`.
   - ARM 16 (coprocessor, `rfe*`, `srs*`, `cps`), MIPS 14 (COP2, `dadd`,
     `daddi`, `dsub`, `prefx`, `synci`), PowerPC 1 (`ptesync`), SBF 1 (`callx`).
5. **Write the missing entries.** The guide's "Limits" lists what answers
   `no_entry`: most AVX-512, AMX, SGX, MPX, 3DNow!, XOP, TBM and SSE4a on x86;
   808 of the 1,421 names Capstone gives AArch64 (mostly SVE, SVE2 and SME, then
   the 120 memory copy and set spellings, RCW, and the memory-tagging
   instructions besides `addg` and `subg`); MIPS TLB, `eret`, `wait` and
   release 6 forms; the RISC-V vector and hypervisor extensions; newer Power ISA
   additions such as `setb`. Take them in order of how often real code uses
   them.
6. **Machine-check the hand-worked examples.** Find a runner for the PowerPC
   vector and 64-bit instructions and the RISC-V bit-manipulation and crypto
   extensions: a newer emulator, or NeverD's own CPU emulation backends
   (`docs/cpu-execution.md`), which would also drop the pip packages. Keep the
   rule that `after` is recorded, never typed.
7. **Real pointer-authentication results** for the AArch64 signing and
   authenticating examples, from a runner that inserts the codes (Unicorn's
   `pac*` are no-ops, see defect 3).
8. **Harden or retire `run --native`.** A per-example timeout and a refusal list
   for control-flow and string instructions, or remove the forced mode.
9. **Have native speakers review the 11 texts** of the most-read entries first
   (the 100 most frequent mnemonics of each family), and add a per-language
   glossary that `check` enforces so terms stay consistent.
10. **Check the inspector on screen** in every language and both themes; fix what
    overflows or reads wrong right to left.
11. **Announce the feature where users look.** The README's CLI table, the docs
    index and `docs/testing.md` do not mention `neverd isa`, the guide or the
    four tests. Each is mirrored in 10 locales (`docs/<lang>/project.md`,
    `README.md`, `testing.md`), so change them together with the mirrors and run
    `scripts/check_docs_i18n.py`.
12. **Explain the instance, not only the instruction.** Substitute the operands
    of the selected instruction into the operation (`rax = rax + rbx`), and read
    the architecture from a loaded binary for `neverd isa <binary> <mnemonic>`.
13. **Remove or implement `stop`.** Delete it from `EXAMPLE_KEYS` and `ORDERS`
    in `isa_help.py` unless an example needs it.
14. **Wrap the lookup in the Python SDK.** Only the C ABI is declared in
    `pluginsdk/python/neverd_plugin/abi.py`, which `session.raw` reaches.
    `Session.instruction_help()` and `instruction_help_list()` in `api.py`
    (like `x87_capabilities()`), a mocked test in `test_api.py` and the
    ledger's `python` surface would finish it.
15. **Measure the size.** The 18 MB of JSON is embedded as it is; compress or
    pack it if the binary size matters.

# State of the instruction reference

What has landed, what is known to be wrong or weaker than the guide could
suggest, and what is open. Update it when an item closes or a new gap is proven.
Quote numbers from `python3 scripts/isa_help.py stats`, not from memory.

## What has landed

- The engine (`lookup`, `list` in `lib/sdk/capi/InstructionHelp.cpp`) reads
  twenty-three embedded documents: `common.json` and one file per family. Every front end
  asks it: the C API (`neverd_instruction_help_json`,
  `neverd_instruction_help_list_json`), `neverd isa`, the worker operation
  `instruction_help`, and the workbench's instruction inspector, whose first
  page explains (right-click in the disassembly, graph or list and choose
  "Inspect instruction…", or "Explain instruction…" in the Help menu). It
  follows the cursor, copies as plain text and answers in the interface
  language.
- 22 families, 11 languages. Entries / aliases / examples / run, from `stats`:

  | Family | Entries | Aliases | Examples | Run |
  | --- | ---: | ---: | ---: | ---: |
  | x86, x86-64 | 1,025 | 715 | 546 | 531 |
  | AArch64 | 785 | 416 | 530 | 516 |
  | ARM (A32/T32) | 472 | 55 | 370 | 355 |
  | MIPS | 392 | 778 | 216 | 195 |
  | RISC-V | 462 | 876 | 347 | 206 |
  | PowerPC | 847 | 579 | 655 | 297 |
  | EVM | 89 | 1 | 40 | 40 |
  | Solana SBF | 80 | 0 | 83 | 83 |
  | JVM | 202 | 0 | 36 | 36 |
  | Dalvik / DEX | 224 | 0 | 50 | 50 |
  | CPython bytecode | 258 | 0 | 11 | 11 |
  | Lua | 89 | 0 | 7 | 7 |
  | LuaJIT | 96 | 0 | 6 | 6 |
  | Luau | 94 | 0 | 6 | 6 |
  | Classic Lua | 203 | 0 | 15 | 15 |
  | WebAssembly | 496 | 0 | 12 | 12 |
  | CIL | 218 | 0 | 31 | 31 |
  | AVR | 110 | 0 | 110 | 110 |
  | M68000 | 158 | 0 | 158 | 148 |
  | SPARC | 410 | 0 | 410 | 396 |
  | Xtensa | 279 | 0 | 279 | 260 |
  | Cell SPU | 199 | 0 | 199 | 189 |

  EVM, SBF and the bytecode families are complete: every opcode the engine
  defines, and every listed WebAssembly and CIL mnemonic, has an entry
  (`check --complete`). AVR, M68000, SPARC, Xtensa and Cell SPU are complete
  against the listing inventories in `scripts/isa_help_cpu.py` (110, 158, 410,
  279 and 199 names). M68000 size suffixes, SPARC comma suffixes and Cell SPU
  interrupt, prefetch and channel-sync suffixes are candidate readings, not
  entry keys. Each bytecode summary states the opcode's effect in
  all 11 languages. The bytecode evaluators run an integer subset, so many
  entries have no example. JVM opcode `0xc9` is named `jsr_w`, matching the
  decoder. Dalvik `rsub-int` is `vA = literal - vB`. MIPS, RISC-V, PowerPC and AArch64 answer every name the
  engine's Capstone prints (1,231, 1,508, 1,633 and 1,527 names); x86-64 and
  ARM lack four names between them (`fstpnce`, `rmpchkd` and the two ARM
  spellings of an undefined encoding). The guide's "Coverage of real code"
  table is the one-time measurement of real code.
- `scripts/isa_help.py` validates (`check`), runs and records examples (`run`),
  counts (`stats`) and normalizes layout (`format`). Tests: ctest
  `NeverDInstructionReferenceData` (the validator and the shipped data),
  `NeverDInstructionHelpTests` (engine, C API and CLI), `NeverDWorkerInstructionHelp`
  (worker operation) and `NeverDGuiInstructionHelp` (the text the inspector's Explanation page shows).

## Known defects

1. **The first lookup parses every document.** `load()` parses `common` and all
   twenty-two families on the first call, whichever family is asked. The
   timing below was measured before AVR, M68000, SPARC, Xtensa and Cell SPU were added. Measured with
   `/usr/bin/time -l` on one machine: `neverd isa --arch=sbf add64` and
   `neverd isa --arch=x86_64 jz` each cost about 0.3 s of CPU and 147 MB of peak
   resident memory, against 0.06 s and 13 MB for `neverd --help`. The CLI took
   1.0 to 2.5 s of wall time per lookup, of which 0.34 s was CPU; the rest is not
   explained. Later lookups in the same process reuse the parsed data. The
   worker was not measured.
2. **617 of 4,117 examples are worked out by hand.** No machine ran them and
   `check` cannot compare them with one. PowerPC 358 of 655, RISC-V 141 of 347,
   MIPS 21, ARM 15, x86 15, AArch64 14, M68000 10, SPARC 14,
   Xtensa 19 and Cell SPU 10. Their notes say so in every language, but
   a slip in one stays undetected. An independent evaluator written for the
   audit (not in the repository) re-derived 443 of the PowerPC and RISC-V
   results and agreed with every one; the rest are not covered by it.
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
   unaffected: a full `run` without `--write` of all 3,500 runnable examples
   reported no failure.
6. **The coverage figures cannot be reproduced from the repository.** The
   sampling scripts, the corpora and the vocabulary sweeps (see "How the
   vocabulary was swept" below) live outside the tree, and `check` does not keep
   the tables true. The first run also asked the wrong Capstone: the `capstone`
   5.0.6 Python package, not the build the engine links. That package leaves
   three `subg`, one `ldxrh` and one `stlr` of the AArch64 sample undecoded,
   which the guide then counted as instructions the engine's disassembler cannot
   decode; the engine's build decodes all 2,483,500. The x86-64 and AArch64 rows
   of the sample table were measured again with the engine's build (`cs_open`
   with `CS_ARCH_AARCH64` or `CS_ARCH_X86`, over the bytes and boundaries
   `llvm-objdump` printed). The ARM, MIPS, RISC-V and PowerPC rows still come
   from the Python package, and the T32 objects of the ARM sample are gone, so
   that row cannot be re-run as it was. The vocabulary sweeps all use the
   engine's build.
7. **`stop` is a dead schema key.** `check` accepts it and `format` orders it,
   but no runner reads it and no example uses it.
8. **The inspector's layout was not reviewed on screen in all 11 languages.** Tests
   cover the text it shows and an offscreen start-up covers launch. Arabic is
   right to left, and the German and Russian texts are long.
9. **The late x86 and the RISC-V extension entries were written without the
   manuals.** The x86 batches for AMX, VIA PadLock, SHA-512, AVX-512 beyond the basics (lane,
   permute, compress, convert, rounding and range helpers, bit counting,
   funnel shifts, IFMA, VNNI, 4VNNIW, 4FMAPS, scatters, prefetches, `vpcmp*`),
   AVX512ER, 3DNow!, FMA4 and XOP were authored offline: the decoder confirms
   every name and operand shape, but no machine runs these instructions here
   (no entry of them has an example), and the semantics came from the author's
   knowledge. Some texts are worded on purpose to claim no more than that
   knowledge: `vfixupimm*` (the response list), `vdbpsadbw`, `vp4dpwssd` and
   `v4fmaddps` (register-block operands), the AMX and PadLock entries,
   `vpermil2ps` and the rounding of `vfrcz*`. Read them against the manuals
   before relying on them.

   The RISC-V batches that closed the vocabulary (132 entries, 876 aliases) were
   authored the same way, offline, from the author's knowledge of the vector,
   vector crypto, hypervisor, cache-block, `Svinval`, `Zawrs` and CORE-V
   specifications: the decoder confirms every name and operand shape, and none
   of those 132 entries has an example. The follow-up below checked several
   vector crypto and fixed-point entries against the specifications. Open
   checks include the element-group arrangement of `vsha2*` and `vsm3*`
   and the CORE-V behaviour of `cv.bitrev`, `cv.clb`, `cv.macsn` and its
   rounding variants, `cv.shuffle2`, `cv.cplxmul` and the `div2`, `div4`, `div8`
   forms. A composite entry stands for every spelling in its alias list (for
   example `cv.add.h` answers `cv.sub.sci.b`), so a slip in one text reaches
   all of them.

   The MIPS batches that closed the vocabulary (171 entries, 778 aliases: the
   release 6 forms, the TLB, system, multithreading, virtualization and EVA
   instructions, MIPS16, the paired-single, MSA and DSP extensions, microMIPS
   and the MIPS I and II coprocessor 3 loads and stores) were authored the same
   way. Only `drotr32` and `drotrv` of them have an example. Where the author
   was unsure the text claims less: the MSA division by zero, the microMIPS
   16-bit register subset and delay-slot rules, and which release each `tlbinv`
   and `tlbinvf` form needs. Read them against the manuals before relying on
   them.

   The PowerPC batches that closed the vocabulary (293 entries, 544 aliases
   beyond the first release: the AltiVec integer, floating-point, compare,
   pack, shift and crypto instructions, VSX scalar, vector and quad-precision,
   the decimal floating-point and BCD instructions, the Power ISA 3.0 and 3.1
   integer additions, the load and store gaps, the cache-block, EPID,
   data-stream and copy-paste instructions, the `sync` variants, transactional
   memory, the TLB and SLB instructions, `wait`, `nap`, `stop`, `rfebb` and
   Dense Math) were authored the same way, offline: the decoder and the LLVM and
   Capstone PowerPC tables confirm every name, operand shape and architecture
   level, no machine runs these instructions here, and none of the 293 entries
   has an example. Where the author was unsure the text claims less: `subfus`
   (the saturation and its `L` field), the Dense Math entries
   (`dmxxextfdmr512`, `dmxxextfdmr256`, `dmmr`) and the other unpublished ISA
   Future entries (`lxvprl` and the like), which say the details are not
   published; the `sync` extended mnemonics (`phwsync`, `plwsync`, `stcisync`,
   `stncisync`, `stsync`); `attn`; `msgsync`; `hashst`, `hashchk` and the
   privileged `hashstp`, `hashchkp`; the `dcbfl` family (the `L` values) and
   the other persistent-memory forms; `icbt` with `icblq.` (the embedded cores
   and the `CT` levels); `slbfee.`, `slbieg` and `slbsync`; the `wait` family;
   `rfebb` (what its `S` operand controls); the transactional-memory entries
   (`tbegin.` through `trechkpt.`); `copy`, `paste.` and `cpabort`; and the BCD
   entries, whose CR6 conditions are stated in general terms and where `bcds.`
   and `bcdtrunc.` (where in `vA` the count sits) are the likeliest slips.
   Checkpoint 10 read `bcdcpsgn.` and `bcdsetsgn.` against the Power ISA 3.0B
   text and fixed them: both leave `vD` undefined and set CR6 to `0b0001` when
   an operand is not valid packed decimal, so SO means only that there, and
   `bcdcpsgn.` takes the sign code over unchanged. A
   composite entry stands for every spelling in its alias list, so a slip in one
   text reaches all of them. Read them against the Power ISA manual before
   relying on them. A second reading of all 241 entries of the last batches
   found and fixed five slips (the `bcdcpsgn.` roles, the `stq` displacement
   field, missing CR6 flags on seven vector compare and string entries, a tip
   that named another entry's mnemonic, and one text that named a mnemonic in
   only four languages); the rest was checked only against memory of the
   architecture.

   Reading the engine's replies for every dotted PowerPC name then showed that
   the note on the trailing dot, which the engine picks from the entry's group
   (`noteFor`: CR1 for `float`, CR6 for `simd`, CR0 for the rest), was wrong for
   43 of the 248 names: the vector compares and the decimal floating-point
   conversions and shifts sat in groups that made it say CR0, and `vstribl.`,
   `vcmpbfp.` and `tlbsx.` record something the generic note does not describe.
   The compares moved to `simd`, the decimal floating-point entries to `float`,
   and the three others got alias rows for their dotted spellings, which an
   exact spelling needs no note for. `check` now rejects a PowerPC entry whose
   flags write a CR field other than the one its group's note names, unless the
   dotted spellings are rows of their own. That a name resolves says nothing
   about the note it carries: when a vocabulary is closed, read the `notes` of
   the replies as well.

   The AArch64 batches that closed the vocabulary (123 entries and 287 aliases
   for the 410 names only SVE, SVE2, SME and SME2 instructions print; five
   older single-name entries became aliases of the new composites) were
   authored the same way, offline. They cover the predicate logic, counting,
   break and `while` instructions, the element-count increments, reductions,
   permutes and element extraction, the predicated and reversed arithmetic, the
   SVE2 bit, complex, widening and narrowing (`b`/`t`) families, the compares,
   `movprfx`, every contiguous, replicating, structure, first-fault, non-fault
   and non-temporal load and store and the SVE prefetches, the FP8 and
   BFloat16 conversions and arithmetic, and the SME tile, outer-product,
   multi-vector, `zero`, `movaz`, ZT0 and length-register instructions. The
   syntax of every form and the feature it needs were checked against the LLVM
   MC tests and Capstone's names; no Arm manual and no emulator confirmed the
   semantics (`Arm64Runner` does not cover SVE or SME), and none of the 123
   entries has an example. Where the author was unsure the text claims less. The likeliest
   slips: which source element lands in which result element for the multi-vector
   forms (`sqcvt` against `sqcvtn`, `sqrshr`, `fcvtnb` and the FP8 `fcvtnt`,
   which bytes the FP8 conversions write), which ZA vector gets which element
   in `fmlall`, `smlall` and `bfmlal`, which element positions `svdot`, `bfvdot`
   and `fvdot` add together, the row and column orientation of `addha` and
   `addva`, the vector form of `movt`, the carry placement of `adclb` and
   `adclt`, and the details of `fexpa` and `ftmad`. A composite entry stands
   for every spelling in its alias list, so a slip in one text reaches all of
   them. The audit also found that the old single entry for `sqxtunb` claimed
   `FPSR.QC` is set: SVE and SME instructions never set it (only Advanced SIMD
   saturating instructions do), and the composite `sqxtnb` entry that replaced
   it says so.

   A name that scalar, Advanced SIMD and SVE or SME instructions share
   (`sqadd`, `fcvtn`, `sxtw`, `uxtb`, `fmlal`, `sqrshrn`) answers with the older
   entry, because an exact key wins, and the older text did not always mention
   the SVE or SME form or contradicted it (the `fmlalb` entry described only the
   FP8 form although SVE2 has a half-precision one). The 248 such names were
   listed (decode the SVE and SME encoding space, bits 28:25 equal to 0010, or
   bit 31 set with bits 28:25 equal to 0000, and subtract the 410 names only
   SVE and SME print) and each older entry was read against the SVE or SME
   form. 205 of the 248 names were extended, and so were `cmpge` and `stnt1b`,
   which the reading showed to lack a form: 207 entries, none rewritten, with
   615 `forms` (plain strings, so a new shape needs no translation; each one
   was assembled with `llvm-mc`, which also settled the feature a form needs)
   and 332 tips (51 distinct texts in 11 languages, appended to the entries
   that need them). The other 43 names are 18 SVE-only
   entries that already describe the SVE form (`cntb`, `index`, `mad`,
   `uaddwb`, ...) and 25 aliases of entries that were extended. What the pass
   fixed: 19 saturating entries (`sqadd`, `sqabs`, `sqshl`, `uqsub`, ...)
   mentioned `FPSR.QC` without saying that SVE, SVE2 and SME2 never set it;
   the SVE2 pairwise instructions (`addp`, `smaxp`, `faddp`, ...) interleave
   their results instead of splitting them into low and high halves; `fmlalb`
   and `fmlalt` have a half-precision form that needs no FP8; `fcmla`, `fcadd`
   and `sqrdmlah` need no FEAT_FCMA or FEAT_RDM in their SVE form; and `adr`,
   `rev`, `mov`, `ldr`, `str`, `cnt`, `rbit`, `sxt*`, `uxt*`, `sdiv`, `smulh`,
   `fmov`, `bsl`, `tbl`, `ext`, the dot, matrix-multiply and AES/SM4
   instructions and the predicate forms of `and`, `orr`, `ands` and `bics` had
   text for the scalar or Advanced SIMD meaning only. The new forms include the
   gather and scatter loads and stores (`ld1*`, `ldff1*`, `st1*`), the wide
   integer compares, the vector `inc*` forms, the SME2 `whilelo`, `whilelt` and
   `ptrue` counter forms, the SME tile-slice transfers and the SME2 ZA and
   multi-vector forms of the arithmetic.
   Same limits as the vocabulary batches when they were written: no Arm manual
   and no emulator had confirmed the semantics, the new entries and tips have
   no example (no SVE, SVE2, SME or SME2 entry has one), and the text claimed
   less where the author was unsure.

   Checkpoints 10 and 11 then checked them. Every SVE and SME mnemonic's page
   of the Arm A64 instruction set (the 2026-03 release, one HTML page per
   instruction with the encodings and the pseudocode) was fetched, and the 328
   entries the sweeps wrote or extended were read against it: summary,
   operation, forms, flags and tips. What an Apple M4 Max runs (FEAT_SME and
   FEAT_SME2, vector length 512, streaming mode only, so no non-streaming SVE,
   FP8 or SME2.1) was also executed, as a second oracle, in a throwaway
   harness. Together they corrected 91 entries and added 79 forms and a net 40
   tips on the way. The items of the old likely-slip
   list: the `fcvtl` family does put the even-numbered results in the first
   vector and the odd-numbered ones in the second, while `fcvt` and `bfcvt` on
   a group write the results of the sources one after another (not
   interleaved; `fcvtn` and `bfcvtn` do interleave) and the non-`l` FP8
   conversions `f1cvt` and `f2cvt` write the first half of the bytes to the
   first vector; `sqrshrn`, `sqrshrun` and `uqrshrn` on a group interleave
   (element e of source i goes to result element 2e + i, or 4e + i for four
   vectors); `fscale` on a vector group needs FP8 and the SVE form does not;
   `ptrues` sets N when any element is active, Z and C when none is and clears
   V (the old text had C wrong); `whilelo ... vlx2` writes a counter, and
   `whilege`, `whilegt`, `whilehs` and `whilehi` count down from the top
   element (the old text paired element 0 with `Xn`). The other corrections: `adclb` takes its
   carry-in from the odd-numbered element of `Zm`; `clasta` with a scalar
   destination keeps only the low bits; the SVE2 `luti2` and `luti4` table is
   the lowest elements of `Zn` and serves the whole result; the scalar forms
   of `movt` exist only in Debug state; the multi-vector `bfmul` needs
   FEAT_SVE_BFSCALE; the SME2 loads and stores take strided register groups;
   the ZA array forms of `add` and `sub` accumulate with one source and
   replace with two; the FP8 forms of `fcvt`, `bfcvt` and `fcvtn` were missing
   and `fcvtnb` placed its results wrongly; `fcvtx` clears the odd-numbered
   element; `ftssel` picks 1.0 when bit 0 of `Zm` is 1; `fmaxv` also exists in
   double precision under SVE; the ZA tile-slice forms of `ld1q` and `st1q`
   and the multi-vector forms of `sclamp` were missing; and the ZA
   accumulate tip of the dot-product, `fmla`, `fmls`, `fadd` and `fsub`
   entries wrongly allowed a single destination vector. SVE2.2 and SME2.2 add
   a zeroing (`/Z`) predicated form to more than 40 unary instructions (`abs`,
   `neg`, `fabs`, `fcvt`, `scvtf`, `sxtb`, `rbit`, ...) and the SVE
   `frint32x`, `frint32z`, `frint64x` and `frint64z`; only five entries had
   mentioned them. The forms were added (each assembles with LLVM 22's
   `llvm-mc`) with one tip in 11 languages.

   The [execution checks](#sve-and-sme-execution-checks) below cover
   representatives of these forms. Native-speaker review of the translations
   is open.

## Follow-up on the operand and specification checks

- The AArch64 audit started with the saved Capstone operand sweep and the
  checkpoint 12 dry run. It added 337 forms across 122 entries and replaced
  22 older rows. LLVM 22.1.6 assembled a concrete instruction for each form.
  The forms include scalar CSSC, scalar and indexed Advanced SIMD, SME2
  register groups, ZA tile addressing and scalar-indexed SVE loads.
  The FP16 three-operand `fcvtn` has paired arrangements. Its FP32 form
  has an `fcvtn2` variant that writes the upper half. The two encodings
  now have their own forms and explanation. `addpt` and `subpt` now
  explain previously detected pointer overflow and both SVE predicate forms.
  The two fixed write-back offsets of `stlr` are documented. The system
  forms include `dsb` with nXS, `prfm` with indexed and PC-relative
  addresses, `movt` with its optional offset and 512-bit limit, and
  `zero {zt0}` and the empty-mask and grouped ZA forms of `zero`.
  [Arm A64 instruction set, 2026-03](https://developer.arm.com/documentation/ddi0602/2026-03)
  [Arm checked pointer arithmetic](https://support.arm.com/documentation/ddi0487/mb/-Part-D-The-AArch64-System-Level-Architecture/-Chapter-D8-The-AArch64-Virtual-Memory-System-Architecture/-D8-11-Checked-Pointer-Arithmetic)
- Six additional Arm spellings resolve to the corresponding entries.
  `cpy` and `mova` reach `mov`, `fcpy` and `fdup` reach `fmov`, and
  `facle` and `faclt` reach the absolute-compare entry with a note about
  their reversed source operands. The instruction pages and the saved
  decoder sweep document different vocabularies. The other 25 names from
  the list of missing Arm spellings still need entries.
- The RISC-V check read `vaeskf1.vi`/`vaeskf2.vi`, `vsm4k.vi`,
  `vwsll`, `vssrl`/`vssra` and `vnclip`/`vnclipu` against the ratified
  vector and vector cryptography specifications. The notes now explain
  the AES round-number folding, the low three bits of the five-bit SM4
  immediate, and the fixed-point rounding increments. The `vwsll` result
  retains only the low twice-element-width bits after the shift. The
  `vnclip` shift count uses the width of the wide input. LLVM 22 assembled
  representatives of each change, including a five-bit SM4 immediate
  with both ignored upper bits set.
  [RISC-V vector specification](https://docs.riscv.org/reference/isa/v20250508/unpriv/v-st-ext.html)
  [RISC-V vector cryptography specification](https://docs.riscv.org/reference/isa/v20250508/unpriv/vector-crypto.html)

The Release rebuild passed the 30 ISA and IR reference CTest cases.
The rebuilt C API resolved all 1,527 saved AArch64 decoder names and the
six new aliases in all 11 languages. It returned every assembled form.
The operand comparison flagged 27 of 2,885 normalized layouts. These rows
involve system operands or optional syntax, reserved encodings such as
`isb #0`, Capstone's unbracketed GCS store operands, or its
`sdsb <undefined>` output. The comparison collapses widths and register
lists, so it measures layout coverage for the saved sweep.
The full ISA replay ran 2,223 examples with zero failures.

Local receipts are in `build-gui-lowir-dev/isaaudit/resume12.mPDSUO/`.
`forms.final.tsv` records assembly witnesses, `lookup.log` records the
embedded checks, and `shapes.after.tsv` records residual layouts.
`cleanup.json` indexes the superseded files archived with verified
decompressed hashes and records the duplicate inputs and disposable
oracle libraries that were removed.

## SVE and SME execution checks

QEMU TCG executed AArch64 fixtures at vector lengths of 128, 256 and 512 bits
with nonzero inputs, prefilled destinations and mixed predicates where the
forms use them. The fixtures compare the resulting register, predicate,
memory, ZA tile and status bits with expected values calculated from the Arm
instruction pages.

- QEMU 11.1.4 passed 36 cases covering strided non-temporal loads and stores,
  horizontal and vertical ZA slices, signed-offset gather and scatter,
  reverse predicates and counters, multi-vector LUTI4, grouped ZERO,
  ADCLB and ADCLT, and FP16 widening.
- Unmodified QEMU 11.2.0-rc3 passed 304 cases for 46 mnemonics with `/Z`
  forms, including merging controls and checks for `FPSR.QC`. The
  `fcvtnt`, `bfcvtnt` and `fcvtxnt` tests confirmed that `/Z` preserves
  every even destination element and zeroes inactive odd elements.
  `fcvtx /Z` zeroes both elements of each inactive pair. The shared
  reference tip now describes both behaviors in all 11 languages.
- The same release candidate passed 136 cases for FP8 conversions and
  grouped scaling, widening multiply-add and dot products. Three cases for
  grouped `bfcvt` from BFloat16 to FP8 assembled and took an undefined-
  instruction exception. The simulator's SME decode table lacks that
  encoding. The 512-bit case also raised SIGILL on the Apple M4 Max.
- Arm's unmodified AEMvA FVP (Fast Models 11.32+19) subsequently executed
  grouped `bfcvt` with SME2 and FEAT_FP8 enabled. All 15 streaming cases
  matched the expected Z register bytes at 128, 256, 512, 1024 and 2048 bits.
  The cases cover E4M3 with `NSCALE=-1`, E5M2 with `NSCALE=1`, and a
  destination that aliases the second source. At the same five lengths
  the non-streaming controls trapped on the `bfcvt` word with exception
  class `0x1D` and SME trap code 2. The model configuration, fixtures and
  raw results are in `build-gui-lowir-dev/isaaudit/grouped-bfcvt-fvp.lQJ3gs/`.
  [Arm Architecture FVPs](https://developer.arm.com/Tools%20and%20Software/Fixed%20Virtual%20Platforms/Arm%20Architecture%20FVPs)
- The 25 names outside the saved decoder sweep had 111 cases. Unmodified
  QEMU passed all 93 cases for 19 names. In the other 18 cases QEMU used
  `Zm` as the `Zk` control operand and scaled the indexed bit offset
  incorrectly for 16-bit and 8-bit source elements. A local QEMU patch
  selected the decoded `Zk` and used offsets of `index * SVL / 8` and
  `index * SVL / 4` bits, respectively, with SVL expressed in bits. All
  18 cases then matched the expected ZA tiles across all six `*tmopa` names.
  Those six forms raised SIGILL on the M4. The unmodified Arm AEMvA
  FVP subsequently matched all 18 ZA results at 128, 256 and 512 bits.
- The same FVP replay covered all 590 saved cases. It passed 572 cases,
  including every vector, zeroing and FP8 case. The remaining 18 cases
  exercised `pmlal`, `aesemc` and `aesdimc`. The FVP package reported
  `ID_AA64ZFR0_EL1.AES = 0` and lacked its separately distributed crypto
  plug-in. The unmodified QEMU run executed the grouped opcodes in all
  18 cases. Native M4 Advanced SIMD AES and polynomial multiplication
  checks reproduced their output bytes.
  Raw FVP states and the cross-check are in
  `build-gui-lowir-dev/isaaudit/sve-sme-fvp-recheck.Mt9tZz/`.
- Six streaming controls passed on the Apple M4 Max at 512 bits. The other
  14 hardware probes raised SIGILL, including the grouped FP8 `bfcvt` and
  the six `*tmopa` probes above.

These checks cover the listed operand shapes and inputs. They run outside the
reference's worked-example runner. The 25 names still need reference entries.
Local fixtures, raw state and the QEMU patch are in
`build-gui-lowir-dev/isaaudit/sve-sme-runtime.DntaIF/`.

## How the vocabulary was swept

The vocabulary table in the guide comes from decoding every instruction word
with the engine's own Capstone (`third_party/capstone`, built with
`cs_open` and `CS_OPT_DETAIL` off for speed) and looking each printed mnemonic
up with the engine (`neverd_instruction_help_json`, through `ctypes`). Keep
these in mind when it is repeated:

- The RISC-V sweeps use the mode flags of `lib/decode/Decoder.cpp` (`FD`, `C`,
  `A`, `ZBA`, `ZBB`, `ZBS`, `ZBKB`), so the 1,508 names are what the engine can
  print. This Capstone prints the vector, vector crypto, hypervisor and CORE-V
  names with those flags; the T-Head, SiFive, Ventana, Zcmp, Zcmt, Zfinx and
  RV32E decoders need flags the engine does not set, and are not counted.
- Spaces: AArch64, A32 (`CS_MODE_ARM | CS_MODE_V8`), PowerPC 32 and 64-bit
  (big-endian), RV32 and RV64 (`FD`, `C`, `A`, `ZBA`, `ZBB`, `ZBS`, `ZBKB`) and
  MIPS I to V, MIPS32 and MIPS64 releases 1, 2, 3, 5 and 6 (big-endian; release
  6 for 64 bits with `CS_MODE_MIPS_PTR64`, as the engine sets it) take all 2^32
  words, split into chunks over 10 to 16 threads (the AArch64 sweep takes
  several minutes). T32, MIPS16 and microMIPS (releases 2 and 6) take every
  first halfword and, where a decoder says the instruction is 32 bits wide,
  every second halfword. x86-64 cannot be swept
  by word: walk every prefix set, opcode map (legacy, `0F`, `0F38`, `0F3A`,
  3DNow!, VEX maps 1 to 8, EVEX maps 0 to 7, XOP maps 8 to 10), opcode and ModRM
  byte, and take the last word of the printed mnemonic (prefixes print in front).
  Capstone names a compare predicate (`vcmpgeps`, `vpcmpnleud`, `vpcomltb`)
  only for the immediates it has a name for, and the walk fixes the immediate at
  0; run each compare opcode (`cmp*`, `vcmp*`, `vpcmp*`, `vpcom*`, VEX and EVEX)
  again with imm8 0 to 31. That second probe found 271 names the walk did not
  (1,611 + 271 = 1,882 for x86-64).
- Record the count and the smallest word per name, never only a first hit. A
  name that has both SVE and non-SVE encodings is printed with the SVE one at the
  smallest word (`pmul`, `bfmmla`, the FP8 and LUTI names), so an AArch64 sweep
  must be run again with `CS_OPT_DETAIL` on, skipping every instruction one of
  whose `detail` groups names SVE or SME, to see the non-SVE meaning. The first
  audit missed 19 names for that reason.
- A mnemonic is a spelling. Classify with the engine's lookup, not with a set
  of keys, or every `vadd.i8`, `addeq` and `b.eq` will count as missing.
- The PowerPC sweeps use `CS_MODE_32` or `CS_MODE_64` plus the endianness flag
  and nothing else, as the engine does (they ran big-endian; a little-endian
  run reads the same words byte-swapped). Both modes print the same 1,633
  names.
- Not covered: the MIPS Octeon and nanoMIPS modes and the PowerPC QPX, SPE,
  Book-E and paired-single modes (the engine sets none of them: `rfci`,
  `tlbivax`, `tlbre` and `tlbwe` print only with `CS_MODE_BOOKE`), the PowerPC
  matrix-multiply-assist instructions (`xvf32ger`, `xxmfacc`: no sweep prints
  them), MVE (this
  Capstone build prints none of its mnemonics), x86 instructions it does not decode
  (`serialize`, `xresldtrk`, `xsusldtrk`, `rdpru`, `pcommit`, AVX512-BF16,
  `vp2intersect`, AVX512-FP16, AVX-VNNI-INT8), and mnemonics only a different
  Capstone version would print. Two x86 names stay without an entry on purpose:
  `fstpnce` (an undocumented x87 encoding) and `rmpchkd`, which no manual
  available to the audit describes.
- Check a new entry against a primary source before it is written: the offline
  Arm A64 documentation mirror for AArch64, the Intel and AMD manuals for x86,
  Power ISA, and the Armv8-M and Armv8.1-M reference manuals for the M profile.
  An entry written from memory is a defect waiting for a reader.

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
3. **Bring the coverage measurement into the repository.** Two tools: a script
   that reads a file of mnemonic counts and reports entries and examples (by
   mnemonic and by instruction) through `neverd isa --list --json`, and the
   vocabulary sweep (a C program over Capstone, see below), with a documented
   recipe for the corpora, disassembled with the engine's Capstone and not the
   Python package (defect 6). Then the guide's tables can say how to refresh
   them, and a test can hold the AArch64 vocabulary at zero missing.
4. **Add examples to the entries that lack one: 1,611 of 4,152** (x86 497,
   PowerPC 294, AArch64 275, MIPS 183, ARM 159, RISC-V 151, EVM 51, SBF 1). Most of
   the entries added by the audit have none. Take the ones a runner here can
   already run first. The itemised counts below were taken before the audit
   and are stale for x86, AArch64 and ARM; the x86 entries added since (AVX-512,
   AMX, 3DNow!, XOP, FMA4, PadLock) need a CPU or emulator that executes them.
   - x86 313: system 82, AVX-512 opmask `k*` 51 and x87 45 (neither emulator
     runs the first; Unicorn cannot report `st(i)`, so an x87 example would
     report through memory), prefixes 11, and 124 others. Among those, SSE
     entries a runner should handle (`mpsadbw`, `pmaddubsw`, `pmulhrsw`,
     `pshufw`, `phminposuw`, `pcmpistri`, `movntdq`, `ldmxcsr`, `crc32`) and ADX
     (`adcx`, `adox`). Some have no state worth recording: `rcpps` and `rsqrtps`
     are approximations, `rdrand` and `rdtscp` are not repeatable.
   - AArch64 275: the 123 entries that closed the SVE, SVE2, SME and SME2
     vocabulary (`Arm64Runner` covers neither SVE nor SME, and QEMU 5, behind
     Unicorn, has no SVE2 or SME: enable SVE in the runner first and hand-work
     the rest), and 152 older ones: SVE and SVE2 (`ld1b`,
     `cntb`, `index`, `ptrue`, `whilelo`, ...), SM3 and SM4 9, I8MM 5 (`smmla`,
     `ummla`, `usmmla`, `sudot`, `usdot`), the memory-tagging instructions
     (`addg`, `subg`, `ldg`, `stg`, ...; Unicorn has no MTE), the Guarded
     Control Stack, the system, cache, barrier and hint instructions (`at`,
     `dc`, `ic`, `tlbi`, `hvc`, `smc`, `csdb`, ...), `ld64b`, `st64b`, the
     `rcw*` atomics and `bc.cond`.
   - EVM 51: the environment, call, create and code opcodes need a chain state;
     give the evaluator a fixed mock environment, or write stack-effect examples
     without a `report`. Others need none and are worth a look first (`push0`,
     `sgt`, `msize`, `pc`, `jump`, `jumpi`, `jumpdest`, `dupn`, `swapn`,
     `exchange`, `stop`, `log`).
   - RISC-V 151: the vector extension 87 and CORE-V 36 (no emulator here runs
     either; hand-work them against the specifications and keep the rule that
     `after` is recorded, never typed), scalar crypto 9, system and
     hypervisor 15 (`hlv.b`, `hsv.b`, `sfence.vma`, `sinval.vma`, `wfi`, `mret`,
     `sret`, `dret`, `cbo.clean`, `cbo.zero`, ...), `slli64`, `srai64`,
     `srli64`, `nop`.
   - ARM 16 (coprocessor, `rfe*`, `srs*`, `cps`), MIPS 14 before the
     vocabulary was closed (COP2, `dadd`, `daddi`, `dsub`, `prefx`, `synci`) and
     the 169 entries added since (MSA, DSP, microMIPS, release 6, system: no
     emulator here runs them), PowerPC 294 (`ptesync` and the 293 entries that
     closed the vocabulary: the emulator has no vector, VSX, decimal or
     transactional-memory unit; try the scalar integer additions first, such as
     `setb`, `addex`, `darn`, `brd` and `cfuged`, on a runner that executes Power
     ISA 3.0 and 3.1), SBF 1 (`callx`).
5. **Write the missing entries.** The guide's "Limits" lists what answers
   `no_entry`, with the counts of the vocabulary table: x86-64 2 names
   (`fstpnce` and `rmpchkd`, left out on purpose) and, outside the figures, ARM
   MVE, the PowerPC Book-E, QPX, SPE, paired-single and matrix-multiply-assist
   instructions and the other instructions the engine's Capstone modes do not
   print. RISC-V, MIPS, PowerPC and AArch64 are closed: all 1,508, 1,231, 1,633
   and 1,527 names have an entry. On AArch64, the two Arm instruction-page
   audits cover the 328 SVE and SME entries that the vocabulary sweeps
   wrote or extended. The follow-up added six Arm aliases and executed
   representatives of newer forms. Open work includes checking remaining
   operand variants, giving the entries worked examples, and describing
   the 25 Arm names from the earlier list (`expand`, `firstp`, `lastp`, `bfscale`,
   `pmlal`, the `*mop4*` and `*tmopa` outer products, `aesemc` and `aesdimc`).
   Take the rest in order of how often real code uses them. A family with
   regular operand suffixes (PowerPC `xvadddp`) can either get a candidate rule in
   `InstructionHelp.cpp` so that one entry answers all spellings, or a
   composite entry with an alias row for every printed spelling, which is how
   the RISC-V vector and CORE-V names, the MIPS MSA, DSP and microMIPS names and
   the PowerPC AltiVec, VSX, decimal floating-point and Dense Math names were
   closed without an engine change (the MIPS `.fmt` names such as `add.s`
   already had a candidate rule, and so did the dotted and `o` PowerPC
   spellings).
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

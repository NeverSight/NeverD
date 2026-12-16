---
name: neverd-instruction-recovery
description: Diagnose NeverD normal/F5 pseudocode failures when Fast works, rejected-incomplete audits, a decoder starting in table data, or an instruction that hides the rest of a function. Use when fixing decode/lift refusals, incomplete C views, or inline assembly recovery.
---

# Keep the function readable without inventing semantics

## Reproduce the actual view

1. Record the image hash, architecture, entry VA, load options, build and exact
   error. Use a copy for workbench tests. Read the binary as data.
2. Compare the same entry under normal C, LLVM-to-C, Fast and CFG/LowIR.
   Compare a cold single selection with discovery and whole-image analysis.
   A Fast note for a function it left out is not a successful decompilation.
3. Read the matching `PipelineFunctionAudit`. Separate **decode failure**
   (may have no boundary), **unsupported instruction** (may have a decoded
   width), **unproved return**, and a later IR or emitter failure. Inspect
   both the address and the edge or root that reached it. Do not match error
   strings to choose a recovery.

## Fix the first wrong decision

- If data was decoded, trace final reachability in `CFGBuilder.cpp` and the
  resolver that proposed the root. For two-level switches, distinguish
  selector table, target table, code anchor and image base. Check load
  widths, signed extension, bounds and destinations for every selector,
  including duplicates. A speculative LEA reference does not prove code;
  an independent branch into the proposed data must still block the claim.
  See `COFFTableBase.SignedTwoLevel*` for the positive and negative fixtures.
- For a real instruction, fix the owning decoder/lifter if the semantics are
  established. Keep strict refusal otherwise. Never insert a NOP, skip a
  byte to force progress, assume a return or switch the user to Fast.
- A partial view is **not** a fix for an otherwise recoverable function.
  Require a full strict result for the original reproducer after correcting
  the producer.

## Check the fallback separately

Use `PartialSource.cpp` and the paged source API for inspection only. Check
the instructions before and after a known-width refusal, one inline assembly
row per refused site with its original VA, and navigation after paging and
refresh. After an unknown-length failure, resume only at an independent
boundary. Do not propagate values through an unknown effect or manufacture
IR origins, patch evidence or a successful native lift.

Check consumers of `neverd_ir_view_json` as well as the page itself. A
readable listing has no source signature. A recorded prototype must still
win over an unavailable body; without one, do not invent a declaration.

Use synthetic bytes rather than committing a private binary. Run the new
test before and after the fix. From the repository root, with `B` set to
the active Release build:

```sh
python3 scripts/build.py "$B" --target NeverDSessionCAPITests NeverDPipelineOutcomeTests NeverDJumpTableTests neverd neverd-worker --parallel 4
ctest --test-dir "$B" -C Release -R 'SessionCAPITest[.](PartialSource|ARecordedPrototype)|PipelineOutcome[.]UnsupportedBodies|COFFTableBase[.]SignedTwoLevel' --output-on-failure
"$B/bin/neverd" decompile --func "$ENTRY" "$IMAGE"
"$B/bin/neverd" decompile --check-all "$IMAGE"
git diff --check
```

Rebuild the actual app/worker pair for F5. Count full, partial and refused
outputs separately. Ensure a partial result cannot satisfy strict C, LLVM,
analysis, or a source edit. Report skipped cases and preserve diagnostics.

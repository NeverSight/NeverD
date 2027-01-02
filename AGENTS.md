# NeverD agent guide

NeverD is a semantics-first binary analysis and decompilation project built on
C++20 and LLVM, with a Qt workbench and C/Python interfaces.

For implementation work, identify what the user should observe at the affected
entry point and carry the change through verification. Make reversible choices
using repository conventions. If the alternatives would materially change the
requested outcome or a step needs additional authority, ask the user and
continue any independent work. For diagnosis or review alone, report findings
with the code or test evidence that supports them.

## Task index

Check for directory-local `AGENTS.md` files along the paths you edit. Read the
guidance matching the task. For large guides, search headings and relevant
symbols with `rg -n`, then read the surrounding section.

| Task | Read first |
| --- | --- |
| Implement or review code | [Implementation principles](docs/development-principles.md), especially validation and speculative defenses |
| Locate code or change shared semantics, ISA/format behavior, or pipeline ownership | [Where to edit](docs/architecture.md#where-to-edit) and the relevant contract in [architecture details](docs/architecture-details.md) |
| Configure/build or change dependencies | [Build profiles](CONTRIBUTING.md#choose-a-build-profile) and [dependency refresh behavior](CONTRIBUTING.md#process-allocator) |
| Choose tests, targets, labels, or fixtures | [Test layout](docs/testing.md#test-layout), [incremental CTest workflow](docs/testing.md#incremental-ctest-workflow) and [testing details](docs/testing-details.md) |
| Change C/C++ code, headers, limits, or defaults | [Code style](CONTRIBUTING.md#code-style), including header layout and policy ownership |
| Change a hot path, container, index, parallel loop, cache or threshold; claim or review a speedup | [Performance skill](.agents/skills/neverd-performance/SKILL.md) |
| Diagnose normal/F5 vs Fast failures, rejected-incomplete functions, or instruction-local inline assembly recovery | [Instruction recovery skill](.agents/skills/neverd-instruction-recovery/SKILL.md) |
| Diagnose or change AArch64 SVE register state, predicate counts, or BRK immediates and continuation in HighC or LLVMC | [AArch64 SVE and BRK skill](.agents/skills/neverd-aarch64-sve-brk/SKILL.md) |
| Build or validate Linux kernel signature packs, or explain missing Android GKI / vmlinux matches | [Linux kernel signatures skill](.agents/skills/neverd-linux-kernel-signatures/SKILL.md) |
| Diagnose arm64 Linux alternatives, shared cache-helper entries, or an invented cache-cursor return | [Linux alternatives skill](.agents/skills/neverd-arm64-linux-alternatives/SKILL.md) |
| Change integer return recovery across shared exits, register views, variable shifts or MIPS stack-saved return addresses | [Return recovery skill](.agents/skills/neverd-return-recovery/SKILL.md) |
| Change how an x86 RET that does not return to its caller is lifted or printed: `push label; ret`, a 16-bit LEAVE before RET, an overwritten return address | [x86 return transfers skill](.agents/skills/neverd-x86-return-transfers/SKILL.md) |
| Change or review Windows SEH, `_local_unwind`, Control Flow Guard, or a rewrite of a PE with exception tables | [Windows SEH skill](.agents/skills/neverd-windows-seh/SKILL.md) |
| Change a GitHub workflow, action pin, trigger or Actions policy | [Workflow trust skill](.agents/skills/neverd-workflow-trust/SKILL.md) and [CI trust boundary](.github/ci-policy.md#pull-request-trust-boundary) |
| Add or fix an instruction-reference entry, example, translation or language; change `neverd isa`, the instruction-help API or the Explain-instruction dialog | [Instruction reference skill](.agents/skills/neverd-instruction-reference/SKILL.md) |
| Add or fix an IR-reference entry (a LowIR or MedIR operation), example, translation or language; add an opcode to `NdOps.h`; change `neverd ir`, the IR-help API, the Explain-operation action or the IR reference window | [IR reference skill](.agents/skills/neverd-ir-reference/SKILL.md) |
| Change CLI behavior or usage | [CLI usage](README.md#cli) |
| Change the Qt workbench | Match the surrounding view's theme and action names. See the [workbench layout](docs/gui.md#layout) and [keyboard shortcuts](docs/gui.md#keyboard). |
| Change stack locals, padding or zero fills in F5 or CLI C (HighC and LLVMC) | [Stack layout rule](.agents/skills/neverd-x64-c-quality/SKILL.md#stack-layout): share `tools/common/reading/StackLayout.cpp`. Prove alignment, width and independence separately. Reuse overlapping slots only with bound borrows, a proved lifetime boundary and no surviving alias. Preserve backing bytes. Restore zeros only from matched stores, intrinsic spans and complete fields. Compile both compact and full C. |
| Change Harness, its workbench plugin, or ToolHub/MCP integration | [Harness and Workbench architecture](docs/harness-architecture.md) and [required three-platform handoff](tools/neverd-harness/README.md#qualifying-the-desktop-handoff). Keep the current default entry point pending comparative user trials. |
| Change SDK/plugins or another subsystem | The matching guide in the [documentation index](docs/README.md) |
| Prepare a PR, reuse external code, or update documentation | [Contributing](CONTRIBUTING.md) and [attribution](ATTRIBUTION.md) |
| Prioritize or scope planned product work | [Roadmap](docs/roadmap.md); not required for ordinary fixes |

## Repository map

- `include/neverd/`, `lib/`: interfaces and implementations; loader, decode/lift,
  IR, analysis/passes, pipeline, backends, emulation, and SDK.
- `tools/`: CLI, GUI, workers, and MCP adapters. `plugins/`, `pluginsdk/`:
  plugin implementations and authoring interfaces.
- `unittests/`, `scripts/`: tests, fixtures, build entry point, and checks.
- `third_party/`: dependencies; inspect only when the task involves them.

## Always apply

- Fail clearly on malformed input and unsupported instructions. Never guess
  semantics or substitute a `NOP`. Keep each semantic decision in one owning
  layer and reuse it across architectures, formats, and adapters. Before
  changing shared logic, check its callers and preserve the results and errors
  they rely on outside the requested change.
- Validate at the owning boundary; trust established internal guarantees.
  Avoid speculative defensive machinery and premature abstractions. Follow the
  [implementation principles](docs/development-principles.md) for detailed rules.
- Keep `neverd-harness-gui` and `neverd-gui` independently usable even when
  packaged together. `neverd-harness` is the standalone runtime that owns
  investigation sessions, evidence and proposals. The optional workbench
  plugin `neverd-harness-ui` is a client with its own chat, not the runtime.
  Authorize ToolHub sources separately for Harness and the MCP gateway.
  Never infer access to investigations, credentials or edits from tool access.
  Verify evidence before navigation. Transfer a selection to a draft only
  after confirmation. The workbench is the sole writer for approved live
  edits. After a lost reply, check the receipt without replaying the write.
- Preserve unrelated changes and diagnostic artifacts. Avoid unrelated
  formatting and submodule revision changes. Use a separate worktree when
  switching to the requested branch would disturb ongoing work.
- Make changes to LLVM itself in the [NeverSight LLVM fork](https://github.com/NeverSight/llvm-project).
  Commit, push and merge them there before updating NeverD's LLVM submodule.
  Do not add LLVM patch files or build-directory source overlays to NeverD.
- A workflow that runs in this repository is the file on the trusted branch.
  A fork must not be able to replace that file or the actions it runs. Keep
  [Actions policies 38277 and 38390](.github/ci-policy.md#pull-request-trust-boundary)
  together. Only `.github/workflows/harness-handoff-pr.yml` may use
  `pull_request_target`. It reads metadata and dispatches same-repository
  heads only. Never check out code, run PR content or write caches in that job.

## Build, verify, finish

Use Release unless the task needs another profile. Use `scripts/build.py` for
compilation; it refreshes the NeverSight dependency forks as documented above.
For an existing Release test build, a lift/loader check looks like:

```bash
python3 scripts/build.py build-release --target NeverDLiftTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDLiftTests$' --output-on-failure --parallel 4
git diff --check
```

Choose the target and filter from the testing guide. Run the smallest check
that would catch an incorrect result. For a carry-flag fix, use an instruction
fixture that checks the flag for the failing operands. Add a regression case
if the suite misses the behavior. Fix failures caused by the change and rerun
affected checks. Broaden coverage for shared semantics, ISA/format changes,
or PR review.

Changes to Harness (including its GUI), the `neverd-harness-ui` workbench
plugin or ToolHub/MCP require a [real-engine handoff](docs/testing-details.md#desktop-gui-checks-on-windows-linux-and-macos).
[Matching PRs](.github/ci-policy.md#harness-handoff) from this repository to
`dev` request it automatically. Check for a Desktop GUI handoff at the PR
head first. If missing, replace `BRANCH` with the reviewed branch in this
repository and run:

```bash
gh workflow run gui.yml --ref BRANCH -f handoff_only=true
```

Link the test run, not the request, in the PR. Merge only when `Handoff`,
`HandoffStudy`, `ChangeReview` and `gateway_protocol` pass without skips on
Windows, Linux and macOS for the current PR head. The default fixture SDK
and chat-only runs are not substitutes.

Local builds and fixtures are disposable and have no production access.
Before the next attempt and after each successful, failed or abandoned attempt,
remove unused generated binaries, duplicate model installations and other
reproducible temporary products after recording their results. Keep the active
build, current baseline inputs and necessary diagnostics. Cold-archive superseded
reports with a recovery index and verified decompressed hashes before removing
originals; record cleanup in the task checkpoint.

Update affected documentation. Write the final report for someone seeing the
work for the first time. Lead with the outcome, give the verification commands
and results, and identify material assumptions and any relevant coverage gaps.

Keep this entry point short. Put run-specific evidence in the task checkpoint
and detailed rules in the linked owning document. Add directory-local
`AGENTS.md` files only for distinct local requirements.

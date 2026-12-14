---
name: neverd-linux-kernel-signatures
description: Build or validate NeverD Linux kernel PAT libraries and diagnose missing matches for Android GKI, arm64 Image and linked vmlinux. Use for kernel signature coverage, strict symbol and alias checks, and private text-map replays, not for C calling conventions or instruction lifting.
---

# Linux kernel signature coverage

First identify the evidence available for the **target**, separately from
the unstripped **donor** ELFs. Read the pinned
[kernel pack guide](../../../signatures/linux-kernel/README.md). Run from
the NeverD root with its initialized `signatures` submodule, Python 3.10+,
pyelftools, llvm-nm and a Release NeverD CLI. Use a fresh private work
directory outside auto-discovery paths. Record the CLI and input hashes,
the gitlink, release, architecture, Android branch and page size.

## Establish a baseline

```sh
git ls-tree HEAD signatures
git -C signatures rev-parse HEAD
"$cli" sigs "$image" --auto --sig-base "$PWD/signatures" --json > "$work/public.json"
```

Use the same CLI, target and catalog for both sides of a change. Count
distinct addresses per image, not rows, alias spellings or PATs. Join
addresses as integers: CLI and receipt hexadecimal case can differ.
Report automatic names as a subset. The CLI reports byte candidates, not proven
names or prototypes. Do not change `SignatureDB` naming policy to turn
coverage into automatic renames.

## Choose one verification path

**Paired image and ELF.** Use the corresponding raw arm64 Image or linked
ELF, not a compressed boot image. A release string alone does not pair
builds. Require matching executable bytes and build identity.

```sh
python3 -B signatures/scripts/check_vmlinux_matches.py "$vmlinux" "$image" \
  --run "$cli" --sig-base "$PWD/signatures" --verified-json "$work/verified.json"
```

The checker inspects executable function intervals, llvm-nm, aliases,
sizes and automatic-name evidence. One bad row rejects the whole address.
It can write a partial verified file **and exit nonzero**. Inspect the
diagnostic and count rejected addresses separately; do not suppress errors
or promote previously saved JSON to verified output.

**Raw arm64 Image with an independent complete text map.** Use hex file
offsets without `0x`, text kind `T/t/W/w` and exact spelling, one per line,
including aliases, interior labels and `_text` at zero. Do not truncate the
map to the measurement catalog. A map proves no function end. A source
tree, Module.symvers or a near-version ELF cannot replace it.

```sh
# Repeat --source once per distinct unstripped arm64 ELF in the comparison.
python3 -B signatures/scripts/build_mapped_kernel.py "$image" "$map" \
  --source "$donor" --run "$cli" --output "$work/profile"
```

Keep the resulting PAT, site list and receipt private. Verify both Image
and PAT hashes from the receipt before loading with `--sig-file`; the PAT
format does not enforce the target digest. Do not install it under
`signatures/`. Compare mapped and public address sets, never add them.

**Neither.** Report candidates and missing evidence only. For a source kit,
separate non-function exports and compare exact export spellings to the
target catalog. Do not call this binary coverage of the kit.

## Explain mapped misses

Run [mapped_gaps.py](scripts/mapped_gaps.py) with the same donors as the
private run. It reuses the pinned projector and replay verifier. Supply
a fixed catalog of unique hex file offsets, one per line without a header.
Omitting `--catalog` counts **all text labels by offset**, not functions.
Use only a mapped target with a nonempty PAT and a successful replay.

```sh
skill=.agents/skills/neverd-linux-kernel-signatures
python3 -B "$skill/scripts/mapped_gaps.py" "$image" "$map" \
  --source "$donor" --run "$cli" --catalog "$catalog" \
  --output "$work/gaps.jsonl" > "$work/gaps-summary.json"
python3 -B "$skill/scripts/test_mapped_gaps.py" -v
```

Check that the Image, map, donor and PAT hashes agree with the receipt.
Reconcile `matched` plus all missed categories to the denominator. The
temporary PAT is discarded. Keep the per-offset JSONL local.

| Observation | Next check |
| --- | --- |
| `no_name` | No exact donor spelling. Compare build configuration and linkage names. Never strip compiler suffixes to manufacture agreement. |
| `ineligible:…` | All same-name extents failed the donor rules. Inspect the listed reasons, not just the shortest example. |
| `bytes_differ` | At least one eligible name exists, but no entire donor body fits at that offset. Seek a closer linked build; do not mask bytes. |
| `unaligned_entry`, `competing_lengths`, `interior_label` | Check coordinates and linkage boundaries. Do not pick a shorter body or infer size from the next symbol. |
| `disjoint_names`, `unverified_copy` | Inspect every occurrence, including those outside the catalog. A byte-only PAT applies at every copy. |
| `not_returned` | A projected site did not appear in CLI output. Check actual entry discovery and pack selection before collecting more donors. |

For an attribution claim, hold the rule fixed while changing the donor
set, then hold the donors fixed while changing the rule. Compare gains,
losses and automatic names by address. A larger library need not improve
a particular build.

## When changing the public library

Rebuild the complete target set together with `build_vmlinux.py --audit`
using the [input receipts](../../../signatures/validation/linux-kernel/sources.json)
and target manifest. Public URLs alone may not cover every donor. Missing
donors mean a different corpus. Check the rbtree helpers as well. Preserve
full literal bytes, shared-name intersection and off-entry collision checks.
Use arm64 `--check-map` inputs only as vetoes. Keep
[holdouts](../../../signatures/validation/linux-kernel/holdouts.json) out of
generation, helper checks and vetoes.

Report same-build pairs, disjoint pairs, veto controls and map-assisted
runs separately. Verify that a user-space ELF gets no kernel matches.
Run the affected signature script tests and NeverDSignatureTests. If a
release is requested, land the library first, then pin its merged commit
and replay the exact submodule tree before submitting the parent change.

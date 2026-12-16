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

When testing a pack, hold the CLI, target and catalog fixed. When testing
the matcher, hold the pack fixed and record both CLI and SDK builds. Count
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

First record that byte-identical baseline. To test direct branch changes,
repeat the command with the **same** donors, `--verify-branches` and a
new output directory. Require every old address, alias, length and
automatic name to survive. For each additional site inspect `branch_proof`:
with this switch alone, only B/BL displacements may change. Even
unchanged external B/BLs must land on corresponding unique named starts.
Check donor code mappings,
a real label at the donor end, and no other copy of the target bytes.
Never use the flag to infer data references or a target function size.

For remaining misses, keep `--verify-branches` and add only the checks
for which evidence exists. Replay exactly those settings in the gap audit.

- `--verify-callee-aliases`: require the complete alias set of one sized
  callee, unique starts and a literal callee body. A zero-size marker can
  explain an extra label, never a function. Do not select one spelling
  as a preferred name or extend this to the caller.
- `--alternatives "$start_hex" "$end_hex"`: obtain both table bounds
  independently from **this Image**. Subtract its linked `_text` VA from
  `__alt_instructions` and `__alt_instructions_end` (exclusive). The
  numbers are hex file offsets, not text-map rows. Do not copy donor
  bounds. Check matching records in the donor ELF and Image, identical
  original and replacement bytes, and exact coverage of the gap to the
  next label. Do not include the replacement bytes in the function.
- `--reference-map "$data_vas"`: use only a complete, independently
  recovered data map of **this** Image. First line: linked hex VA of
  `_text`, then `T _text`. Follow with every in-file `R/r/D/d/V/v` label
  as `HEX_VA KIND NAME`, no `0x`, once per address and spelling. Keep
  aliases and interior labels. These are **VAs**, unlike the text offsets.
  Check page alignment and the actual `linux_banner` before running.
  Never use an export list or a donor map. Compare both halves of each
  ADRP + self-consuming ADD/load, even if just one changed. Require the
  same named object and field. Check its whole contents or all named
  address slots up to the donor-sized end. Reject all-zero objects:
  a next label can hide zero padding and a different underlying size.
  For a CFI slot check the BTI and actual branch destination; never infer a
  function size from that slot. Unproved data, aliases or registers veto
  the reference, not just the one word.
- `--export-versions "$versions"` **also requires the reference map**.
  Use an independent vmlinux-only, five-column `Module.symvers` with
  nonzero CRCs. Do not substitute its export list for the image map.
  Check both PREL32 export records, their name and namespace strings,
  export class and corresponding absolute CRCs. Require a uniquely
  named, aligned eight-byte donor object and the same unique next label
  at +8 on both sides. Only repeated, separately proved 64-bit loads
  from the exact exported start can use this address evidence. An
  unchanged independent 64-bit SP/FP load without writeback can separate
  these pairs. Zeroes do not prove a size or a pointer destination.
- `--verify-cfi-markers` **also requires the reference map**. Only for
  a direct ADD, allow a single hidden local one-byte donor function
  marker of the compiler's type-ID form on the exact `<callee>.cfi_jt`
  slot. Recheck the marker in the donor ELF, both slot names, BTI c,
  the branch and its named destination. Never accept an extra target
  spelling, use the marker as a name or infer a function from a slot.

Record alias edges, replacements and address pairs separately: all can occur
at the same address. Change one setting at a time when attributing gains.
For a run with all checks, pass the same arguments to both commands.
Drop each optional check lacking its required evidence:

```sh
(
  set -e
  skill=.agents/skills/neverd-linux-kernel-signatures
  # Repeat --source for all donors, including the baseline donors.
  set -- "$image" "$map" --source "$donor" --run "$cli" --verify-branches \
    --verify-callee-aliases --alternatives "$start_hex" "$end_hex" \
    --reference-map "$data_vas" --export-versions "$versions" --verify-cfi-markers
  python3 -B signatures/scripts/build_mapped_kernel.py "$@" --output "$work/extended"
  python3 -B "$skill/scripts/mapped_gaps.py" "$@" --catalog "$catalog" \
    --output "$work/extended.jsonl" > "$work/extended-summary.json"
)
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

Use `--verify-branches` here **only if** used for that profile. Check
that the Image, map, donor and PAT hashes agree with the receipt.
`branch_words` counts changed words for an additional site, including
one not returned by the CLI. The summary's `branch_check` counts only
sites inside the selected catalog; the receipt covers the entire map.
Optional `alias_edges`, `replacement_records` and `reference_pairs` count
evidence within one site, not extra hits. With a reference map, compare
`reference_map_sha256` and the catalog subset of `reference_check` too.
When enabled, match `export_versions_sha256` and/or `verify_cfi_markers`
and compare `linkage_check` with the catalog's distinct sites and per-row
`export_loads` and `marked_slots`. Count a site using both only once.
`branch_words` then counts all changed words, not just branches. Reconcile
`matched` plus all missed categories to the denominator. The
temporary PAT is discarded. Keep the per-offset JSONL local.

| Observation | Next check |
| --- | --- |
| `no_name` | No exact donor spelling. Compare build configuration and linkage names. Never strip compiler suffixes to manufacture agreement. |
| `ineligible:…` | All same-name extents failed the donor rules. Inspect the listed reasons, not just the shortest example. |
| `bytes_differ` | An eligible name exists but no whole literal donor body fits and no enabled branch check admitted the site. Seek a closer build; do not mask bytes. |
| `unaligned_entry`, `competing_lengths`, `interior_label` | Check coordinates and linkage boundaries. Do not pick a shorter body or infer size from the next symbol. |
| `disjoint_names`, `unverified_copy` | Inspect every occurrence, including those outside the catalog. A byte-only PAT applies at every copy. |
| `not_returned` | A projected site did not appear in CLI output. Check actual entry discovery and pack selection before collecting more donors. |

For a raw arm64 Image, distinguish the complete external map used by the
projector from the validated **embedded** kallsyms read by NeverD. At a
known entry, a contradictory embedded spelling vetoes a standalone literal
body, including a conflicting alias. For an otherwise undiscovered label,
the pre-pipeline signature pass additionally requires one unambiguous
whole literal body, all names at offset zero, an exact text spelling for
each, and no crossing of the next symbol. This yields only a candidate.
It neither creates a function nor establishes its end. Do not supply hints
or edit symbols when measuring ordinary coverage.

For matcher changes compare address sets against the same paired ELFs,
not just totals. Check every added name, alias and size, and recheck lost
addresses against the old verified set. Compare automatic names and evidence
by address as well. Exercise the raw Image and contradictory-label fixtures
with `python3 -B scripts/tests/test_arm64_linux_alternatives.py --neverd "$cli" --group Kallsyms`.

For an attribution claim, hold the rule fixed while changing the donor
set, then hold the donors fixed while changing the rule. Compare gains,
losses and automatic names by address. A larger library need not improve
a particular build.

## Recheck the remaining entries with a paired ELF

Only for a complete private profile from `build_mapped_kernel.py` and the
**same build** of the raw Image and unstripped ELF. Use the trusted local
shared SDK built alongside the CLI. This is a separate assisted result.

```sh
skill=.agents/skills/neverd-linux-kernel-signatures
python3 -B "$skill/scripts/paired_entries.py" "$image" "$vmlinux" \
  --profile "$work/profile" --sdk "$libneverd" > "$work/paired.json"
python3 -B "$skill/scripts/test_paired_entries.py" -v
```

[paired_entries.py](scripts/paired_entries.py) checks the receipt, build
ID, executable sections and exact function extents before supplying
**addresses only** to a separate in-memory session on a temporary copy.
For branch-checked sites it also decodes the target's complete external
B/BL list and checks destinations and spellings against mapped function
entries in the target ELF before replay. It rechecks alias extents,
spellings and hashes, and the recorded table range, bytes and replacement
layout against the target ELF. With table bounds or a reference map,
every branch site must end (including any proved storage) at the next
text label in llvm-nm.
This verifies the target side; retain the donor ELFs to reproduce the
projection.
It checks the replay against the profile, ELF and llvm-nm. Any missing
site, unsupported spelling, size conflict or changed automatic name fails
the run. Report `default_addresses` and the count of `paired_only_offsets`
separately. Never attribute this gain to the public pack or a raw Image
without that ELF. Keep the report private.

For profiles with `reference_check`, the paired audit reconstructs the
donor instruction stream from recorded changes and checks its hash,
then replays the pairs against the paired ELF's own objects, code and
slots before allowing entry hints. If and only if the receipt contains
`export_versions_sha256`, append `--export-versions "$versions"` to
`paired_entries.py` with the very same file. The audit compares the
paired export sections to the raw bytes and checks the target's real
object extent, not just the distance to the next symbol. It checks the
target slot and callee but cannot establish donor marker visibility from
the target ELF. Reproduce that part with the original donor set. Treat a
mismatch as a failure; do not retry without the failed check to count it.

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

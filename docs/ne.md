**Languages**: [English](ne.md) | [简体中文](zh-CN/ne.md)

# 16-bit NE modules

A segmented ("new") executable is the format of 16-bit Windows programs,
libraries, drivers and fonts, and of OS/2 1.x programs. `neverd ne` lists
what its tables say:

```sh
build-release/bin/neverd ne WINAPP.EXE
build-release/bin/neverd ne --json LIBRARY.DLL
build-release/bin/neverd ne --code WINAPP.EXE
```

With `--code` it lists the 16-bit x86 code of the code segments as well
(see [The code listing](#the-code-listing)). No part of NeverD lifts that
code, so loading an NE module (`decompile`, `info`) fails and says so, and
`neverd identify` lists the module's row as one NeverD cannot load, instead
of guessing a processor from its bytes.

## What the listing holds

| Table | Read as |
|---|---|
| Header | Linker version, module flags (program or library, single or multiple data), target system and Windows version, automatic data segment, heap and stack sizes, entry point (CS:IP) and initial stack (SS:SP), sector alignment |
| Segment table | Each segment's file offset and bytes, allocation and flags (code or data, movable, shared, preload, execute-only or read-only, iterated, discardable) |
| Relocations | Each record of a segment: what it writes (low byte, selector, far pointer, offset, 48-bit pointer, 32-bit offset), whether it adds to the bytes there, and its target: a segment and offset of the module, a movable entry by its ordinal, an imported module's entry by ordinal or by name, or a fixup the system makes |
| Entry table | Each ordinal's segment and offset, or constant value, its flags (exported, shared data, parameter words) and whether its segment is movable; unused ordinals are left out |
| Name tables | The module's name and description, and each entry's name from the resident or the non-resident table |
| Module references | The modules it imports from |
| Resource table | A Windows module's resources by type, each with its file offset, bytes, flags, and integer identifier or name |

A relocation that is not additive patches a chain of locations: the bytes
at each location link the next, to `0xFFFF`. The listing gives every
location of the chain, as the system's loader patches them.

## Checks

The reader (`lib/loader/NE/NEModule.cpp`) takes every table's place and
extent from the header and checks each read against the file. A module
fails to read, with the table and the value that break it, when:

- the DOS or NE header, the segment table, the entry table, a name table,
  the module reference table or a name it refers to lie past the file's end
  or run past their table;
- its segments ask more relocation records, or their chains more locations,
  than the loader's limits allow (`kMaxNERelocationRecords`,
  `kMaxNEChainLocations`): segments may share their bytes and records.

Any other part the format does not allow is read as the file states it,
with a problem that says why, for whoever uses the part to refuse:

- a segment whose bytes or relocation records lie past the file's end;
- a relocation that writes a kind of value or sets flag bits the format
  does not define, or targets a segment, module or movable entry the module
  does not have;
- a chain that leaves its segment's bytes or reaches a location a second
  time (the format's chains stay in their segment and end with -1), or that
  would link through an iterated segment's bytes, which are not the
  segment's own;
- a resource table that cannot be read.

Names for ordinals no entry has are listed apart. Values a loader decides
on are listed as the file states them: an entry point past its segment's
bytes, a movable entry's `INT 3Fh`, an automatic data segment past the
segment table, and segment flag bits the format's versions read
differently.

An OS/2 module's resources are its last segments, which the segment table
lists; the reader reads the resource directory of Windows modules only.

## The code listing

`neverd ne --code` decodes each code segment in 16-bit mode
(`lib/loader/NE/NECode.cpp`) and lists every instruction it reaches with
its address (`segment:offset`), bytes and text, and the relocations whose
locations lie in its bytes, which the loader patches: a far call's import
shows as `far pointer of KERNEL.@91`, an internal one as its segment and
offset. A data segment, an iterated segment (its bytes are not the
segment's own) and a segment with a problem are not listed, with the
reason.

It decodes from these roots, in this order:

| Root | Tier |
|---|---|
| The entry point (CS:IP) | Proven |
| Each entry the module exports | Proven |
| The target of a jump or call a proven instruction names, near or far through its relocation | Proven |
| Where a proven call or interrupt returns | Proven, decoded after every root and target above |
| An entry the module does not export, and the target of any other internal relocation | Candidate, marked `?` |

A linker makes an entry for every far reference into a movable segment, to
data as well as to code, so an entry the module does not export, like the
target of a far pointer, may name data: such code is listed only as a
candidate, and a candidate never holds or replaces proven code. A near
target with a 16-bit operand size wraps within the segment's 64 KiB, and the
operand names the wrapped target; a 32-bit one past 64 KiB is noted and not
followed. A flow ends at a return, a jump, a halt, and `UD0`, `UD1` or
`UD2`; an indirect jump or call is not followed.

Code may enter an instruction past its first byte, as a jump into the
immediate of `test ax, imm16` does to skip what falls through. Such an
instruction is listed when it ends where the enclosing one ends, and marked
as inside it. Where a call returns, the bytes may be padding after a call
that does not return, so there the instruction may hold other code only
behind segment, lock or repeat prefixes; a return point that holds other
code otherwise is not listed, nor anything decoded only from it. Any other
overlap is a conflict, which the listing states where it stops, as it does
for bytes that do not decode or that run past the segment.

The relocations check the listing. An operand's relocation lies inside its
instruction after the first byte, and a system fixup marks the first byte
of an x87 instruction's `WAIT` (or the `NOP` before one), which the loader
rewrites into an emulator interrupt. Each segment's problems list the
relocations in proven code that break this rule; counts give the locations
in proven code, in candidate code (and how many of those break it), and in
bytes nothing reached. A module whose listing would take more than
`kMaxNECodeInstructions` instructions fails to list.

The JSON form adds a `code` object, with the roots and, per segment, the
instructions, decode failures, problems and location counts. The decoder
names two 16-bit instructions after their 32-bit forms: `cwd` (`99`) as
`cdq`, and `cbw` (`98`) as `cwde`.

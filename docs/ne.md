**Languages**: [English](ne.md) | [简体中文](zh-CN/ne.md)

# 16-bit NE modules

A segmented ("new") executable is the format of 16-bit Windows programs,
libraries, drivers and fonts, and of OS/2 1.x programs. `neverd ne` lists
what its tables say:

```sh
build-release/bin/neverd ne WINAPP.EXE
build-release/bin/neverd ne --json LIBRARY.DLL
```

NeverD reads the structure only. No part of it decodes or lifts 16-bit x86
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

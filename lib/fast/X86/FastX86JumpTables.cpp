//===- FastX86JumpTables.cpp - x86 jump table shapes ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The forms compilers give an x86 jump through a table, read from the
/// value the jump's destination has:
///
///   base + sext(load32(table + index * 4))    offsets from the table
///   base + zext(load32(table + index * 4))    offsets from the image base
///   load64(table + index * 8)                 addresses
///
//===----------------------------------------------------------------------===//

#include "../../loader/ReadOnlyBytesIndex.h"
#include "../FastJumps.h"

#include "neverd/fast/Limits.h"

#include "llvm/Support/Endian.h"

using namespace neverd;
using namespace neverd::fast;

bool neverd::fast::matchX86JumpTable(const ValueGraph &Values,
                                     unsigned AddressBytes, Value Destination,
                                     JumpTableShape &Shape) {
  if (!matchGeneralJumpTable(Values, AddressBytes, Destination, Shape))
    return false;
  return Shape.Entries == JumpTableShape::Entry::Address ||
         (Shape.EntryBytes == 4 && Shape.Shift == 0);
}

bool neverd::fast::hasRelocatedX86TableBase(const BinaryImage &Image,
                                            const ExploredInstruction &Insn,
                                            const JumpTableShape &Shape) {
  // JMP [index * 4 + disp32]. Require an exact HIGHLOW on disp32 and
  // agreement with the evaluated address. The contents remain unknown.
  if (Insn.Leaves != Transfer::IndirectJump || Insn.Size != 7 ||
      Shape.Entries != JumpTableShape::Entry::Address || Shape.EntryBytes != 4)
    return false;
  size_t Work = 0;
  const auto Bytes = readIndexedRelocatedPE32CodeBytes(
      Image, Insn.Address, Insn.Size, {Insn.Address + 3}, Work,
      fast::limits::kMaxTableEntryReadWork);
  return Bytes && (*Bytes)[0] == 0xff && (*Bytes)[1] == 0x24 &&
         ((*Bytes)[2] & 0xc7) == 0x85 && (*Bytes)[2] != 0xa5 &&
         llvm::support::endian::read32le(Bytes->data() + 3) == Shape.Table;
}

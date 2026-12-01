//===- FastAArch64JumpTables.cpp - AArch64 jump table shapes --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The forms compilers give an AArch64 jump through a table, read from the
/// value the jump's destination has. Entries count instructions, so a
/// narrow entry is shifted by two:
///
///   base + (zext(load8(table + index)) << 2)        offsets from a label
///   base + (zext(load16(table + index * 2)) << 2)
///   base + (sext(load8(table + index)) << 2)
///   base + (sext(load16(table + index * 2)) << 2)
///   base + (sext(load32(table + index * 4)) << 2)
///   base + sext(load32(table + index * 4))          offsets in bytes
///   load64(table + index * 8)                       addresses
///
//===----------------------------------------------------------------------===//

#include "../FastJumps.h"

using namespace neverd;
using namespace neverd::fast;

bool neverd::fast::matchAArch64JumpTable(const ValueGraph &Values,
                                         unsigned AddressBytes,
                                         Value Destination,
                                         JumpTableShape &Shape) {
  if (!matchGeneralJumpTable(Values, AddressBytes, Destination, Shape))
    return false;
  if (Shape.Entries == JumpTableShape::Entry::Address)
    return true;
  const bool Signed = Shape.Entries == JumpTableShape::Entry::SignedOffset;
  switch (Shape.EntryBytes) {
  case 1:
  case 2:
    return Shape.Shift == 2;
  case 4:
    return Signed && (Shape.Shift == 0 || Shape.Shift == 2);
  default:
    return false;
  }
}

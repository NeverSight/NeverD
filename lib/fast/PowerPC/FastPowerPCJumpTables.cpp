//===- FastPowerPCJumpTables.cpp - PowerPC jump-table forms ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The forms compilers give a PowerPC jump through a table, read from the
/// value the jump's destination has:
///
///   base + sext(load32(table + index * 4))    offsets from a base
///   base + load32(table + index * 4)          the same in 32-bit code
///   load(table + index * width)               addresses
///
//===----------------------------------------------------------------------===//

#include "../FastJumps.h"

using namespace neverd;
using namespace neverd::fast;

bool neverd::fast::matchPowerPCJumpTable(const ValueGraph &Values,
                                         unsigned AddressBytes,
                                         Value Destination,
                                         JumpTableShape &Shape) {
  if (!matchGeneralJumpTable(Values, AddressBytes, Destination, Shape))
    return false;
  return Shape.Entries == JumpTableShape::Entry::Address ||
         (Shape.Entries == JumpTableShape::Entry::SignedOffset &&
          Shape.EntryBytes == 4 && Shape.Shift == 0);
}

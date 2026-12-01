//===- FastRISCVJumpTables.cpp - RISC-V jump table shapes -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The forms compilers give a RISC-V jump through a table, read from the
/// value the jump's destination has:
///
///   base + sext(load32(table + index * 4))    offsets from the table
///   sext(load32(table + index * 4))           addresses below 2^31
///   load64(table + index * 8)                 addresses
///
//===----------------------------------------------------------------------===//

#include "../FastJumps.h"

using namespace neverd;
using namespace neverd::fast;

bool neverd::fast::matchRISCVJumpTable(const ValueGraph &Values,
                                       unsigned AddressBytes, Value Destination,
                                       JumpTableShape &Shape) {
  if (!matchGeneralJumpTable(Values, AddressBytes, Destination, Shape))
    return false;
  return Shape.Entries == JumpTableShape::Entry::Address ||
         (Shape.Entries == JumpTableShape::Entry::SignedOffset &&
          Shape.EntryBytes == 4 && Shape.Shift == 0);
}

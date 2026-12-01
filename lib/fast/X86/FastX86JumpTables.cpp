//===- FastX86JumpTables.cpp - x86 jump table shapes ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The forms compilers give an x86-64 jump through a table, read from the
/// value the jump's destination has:
///
///   base + sext(load32(table + index * 4))    offsets from the table
///   base + zext(load32(table + index * 4))    offsets from the image base
///   load64(table + index * 8)                 addresses
///
//===----------------------------------------------------------------------===//

#include "../FastJumps.h"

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

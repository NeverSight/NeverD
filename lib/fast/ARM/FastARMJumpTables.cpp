//===- FastARMJumpTables.cpp - ARM jump-table forms -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The forms compilers give a 32-bit ARM jump through a table, read from the
/// value the jump's destination has:
///
///   load32(table + index * 4)                       addresses
///   base + load32(table + index * 4)                offsets from a base
///   base + (zext(load8(table + index)) << 1)        the table branch of
///   base + (zext(load16(table + index * 2)) << 1)   Thumb code
///
//===----------------------------------------------------------------------===//

#include "../FastJumps.h"

using namespace neverd;
using namespace neverd::fast;

bool neverd::fast::matchARMJumpTable(const ValueGraph &Values,
                                     unsigned AddressBytes, Value Destination,
                                     JumpTableShape &Shape) {
  if (!matchGeneralJumpTable(Values, AddressBytes, Destination, Shape))
    return false;
  if (Shape.Entries == JumpTableShape::Entry::Address)
    return true;
  switch (Shape.EntryBytes) {
  case 1:
  case 2:
    return Shape.Entries == JumpTableShape::Entry::UnsignedOffset &&
           Shape.Shift == 1;
  case 4:
    return Shape.Shift == 0;
  default:
    return false;
  }
}

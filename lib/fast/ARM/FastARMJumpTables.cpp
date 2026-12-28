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
///   base + (zext(load8(table + index)) << 2)        the same in ARM code,
///   base + (zext(load16(table + index * 2)) << 2)   which counts words
///   pc + (index << 2)                               a run of branches
///
//===----------------------------------------------------------------------===//

#include "../FastJumps.h"

using namespace neverd;
using namespace neverd::fast;

/// Reads \p Destination as a place in the code from \p Shape's table on, as
/// `addls pc, pc, r3, lsl #2` jumps to one of the branches behind it.
static bool matchRunOfCode(const ValueGraph &Values, unsigned AddressBytes,
                           Value Destination, JumpTableShape &Shape) {
  const ValueNode &Sum = Values.node(Destination);
  if (Sum.Size != AddressBytes ||
      !Values.isOperation(Destination, NdOp::INT_ADD) ||
      !Values.isConstant(Sum.B) || !Values.isOperation(Sum.A, NdOp::INT_LEFT))
    return false;
  const ValueNode &Distance = Values.node(Sum.A);
  const std::optional<uint64_t> Shift = Values.asConstant(Distance.B);
  if (Distance.Size != AddressBytes || !Shift || *Shift >= 8)
    return false;
  Shape.Entries = JumpTableShape::Entry::Place;
  Shape.Index = Distance.A;
  Shape.Table = Values.constantBits(Sum.B);
  Shape.EntryBytes = 1u << *Shift;
  Shape.Base = 0;
  Shape.Shift = 0;
  return true;
}

bool neverd::fast::matchARMJumpTable(const ValueGraph &Values,
                                     unsigned AddressBytes, Value Destination,
                                     JumpTableShape &Shape) {
  if (!matchGeneralJumpTable(Values, AddressBytes, Destination, Shape))
    return matchRunOfCode(Values, AddressBytes, Destination, Shape);
  if (Shape.Entries == JumpTableShape::Entry::Address)
    return true;
  switch (Shape.EntryBytes) {
  case 1:
  case 2:
    return Shape.Entries == JumpTableShape::Entry::UnsignedOffset &&
           (Shape.Shift == 1 || Shape.Shift == 2);
  case 4:
    return Shape.Shift == 0;
  default:
    return false;
  }
}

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

namespace {

/// \p Address as Table + Index * Scale with a constant table.
bool matchScaledIndex(const ValueGraph &Values, Value Address, unsigned Scale,
                      Value &Index, uint64_t &Table) {
  const ValueNode &N = Values.node(Address);
  if (N.Kind != ValueKind::Operation || N.Opcode != NdOp::INT_ADD ||
      N.Size != 8 || !Values.isConstant(N.B))
    return false;
  Table = Values.constantBits(N.B);
  const ValueNode &Scaled = Values.node(N.A);
  if (Scaled.Kind != ValueKind::Operation || Scaled.Size != 8)
    return false;
  const std::optional<uint64_t> Factor = Values.asConstant(Scaled.B);
  if (!Factor)
    return false;
  if ((Scaled.Opcode == NdOp::INT_MULT && *Factor == Scale) ||
      (Scaled.Opcode == NdOp::INT_LEFT && (uint64_t(1) << *Factor) == Scale &&
       *Factor < 8)) {
    Index = Scaled.A;
    return true;
  }
  return false;
}

} // namespace

bool neverd::fast::matchX86JumpTable(const ValueGraph &Values,
                                     Value Destination, JumpTableShape &Shape) {
  const ValueNode &N = Values.node(Destination);
  if (N.Size != 8)
    return false;
  if (N.Kind == ValueKind::Load && N.Aux == 0) {
    if (!matchScaledIndex(Values, N.A, 8, Shape.Index, Shape.Table))
      return false;
    Shape.EntryBytes = 8;
    Shape.Entries = JumpTableShape::Entry::Address;
    Shape.Base = 0;
    return true;
  }
  if (N.Kind != ValueKind::Operation || N.Opcode != NdOp::INT_ADD ||
      !Values.isConstant(N.B))
    return false;
  const ValueNode &Extended = Values.node(N.A);
  if (Extended.Kind != ValueKind::Operation ||
      (Extended.Opcode != NdOp::INT_SEXT && Extended.Opcode != NdOp::INT_ZEXT))
    return false;
  const ValueNode &Entry = Values.node(Extended.A);
  if (Entry.Kind != ValueKind::Load || Entry.Aux != 0 || Entry.Size != 4 ||
      !matchScaledIndex(Values, Entry.A, 4, Shape.Index, Shape.Table))
    return false;
  Shape.EntryBytes = 4;
  Shape.Entries = Extended.Opcode == NdOp::INT_SEXT
                      ? JumpTableShape::Entry::SignedOffset
                      : JumpTableShape::Entry::UnsignedOffset;
  Shape.Base = Values.constantBits(N.B);
  return true;
}

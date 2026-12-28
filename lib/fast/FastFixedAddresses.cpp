//===- FastFixedAddresses.cpp - Numbers that are addresses ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Which numbers in the code of an image that no loader moves are addresses.
///
//===----------------------------------------------------------------------===//

#include "FastFixedAddresses.h"

#include "FastEvaluate.h"
#include "FastImageBytes.h"
#include "FastImageNames.h"
#include "FastValue.h"

#include "neverd/Limits.h"
#include "neverd/fast/Limits.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/bit.h"

#include <algorithm>

namespace neverd::fast {

/// Whether \p Number has a pattern people write: a few flags, the start or the
/// end of a page, a round decimal number. Few addresses do.
static bool isWritten(uint64_t Number) {
  const uint64_t InPage = Number & (limits::kWrittenPage - 1);
  return llvm::popcount(Number) <= limits::kMaxWrittenFlags || InPage == 0 ||
         InPage == limits::kWrittenPage - 1 ||
         Number % limits::kWrittenDecimal == 0;
}

bool FixedAddresses::apply(const BinaryImage &Image) {
  return Image.numbersAreAddresses() &&
         Image.getPointerSize() >= sizeof(uint32_t) &&
         Image.InstructionAddressMaterializations.empty() &&
         Image.InstructionPageAddressFragments.empty() && !Image.X86LinuxSites;
}

FixedAddresses::FixedAddresses(const BinaryImage &Image,
                               const ImageNames &Names)
    : Image(Image), Names(Names), AddressBytes(Image.getPointerSize()) {
  for (const Segment &Seg : Image.Segments)
    if (Seg.Size != 0 && Seg.Flags != SegmentFlags::None) {
      First = std::min<uint64_t>(First, Seg.VA);
      Last = std::max<uint64_t>(Last, Seg.VA + (Seg.Size - 1));
    }
}

bool FixedAddresses::isMapped(uint64_t Number) const {
  if (Number < First || Number > Last ||
      Number < neverd::limits::kMinGlobalDataAddr)
    return false;
  const Segment *Seg = Image.getSegmentFor(Number);
  return Seg && Seg->Flags != SegmentFlags::None;
}

bool FixedAddresses::isBase(uint64_t Number) const {
  return isMapped(Number) &&
         (Number >= limits::kMinDataNumber ||
          (Number >= limits::kMinNamedNumber && !isWritten(Number)));
}

bool FixedAddresses::isAddress(uint64_t Number) const {
  if (Number < limits::kMinNamedNumber || Number < First || Number > Last ||
      isWritten(Number) || !isMapped(Number))
    return false;
  if (Names.pointedFunction(Image, Number) || Names.importAt(Number))
    return true;
  // Of the rest of the code nothing is an address but the data among it: code
  // is reached by calls and jumps, which name no number.
  const bool InCode = Image.isCodeAddress(Number);
  if (Number >= (InCode ? limits::kMinNumberAmongCode : limits::kMinDataNumber))
    return true;
  const Section *Sec = Image.getSectionFor(Number);
  if (!InCode &&
      (Sec ? Sec->isWritable() : Image.getSegmentFor(Number)->isWritable()))
    return true;
  // The first character of a string, which the end of another or the padding
  // in front of it precedes, or nothing of its section.
  const std::optional<uint64_t> Before =
      unrelocatedBytes(Image, {}, Number - 1, 1);
  return (!Before || *Before == 0 || (Sec && Sec->VA == Number)) &&
         !stringAt(Image, Number, /*AmongCode=*/true).empty();
}

void FixedAddresses::mark(ValueGraph &Values, const FunctionBody &Body) const {
  llvm::SmallVector<Value, 16> Found;
  const auto IsNumber = [&](const ValueNode &N) {
    return N.Kind == ValueKind::Constant && N.Size == AddressBytes &&
           N.Aux == ValueGraph::NotAddress;
  };
  // Memory at the address itself, or at a value that varies counted from it.
  const auto Reached = [&](Value Address) {
    const ValueNode &At = Values.node(Address);
    if (IsNumber(At)) {
      if (isMapped(Values.constantBits(Address)))
        Found.push_back(Address);
    } else if (At.Kind == ValueKind::Operation && At.Opcode == NdOp::INT_ADD &&
               At.B != NoValue && IsNumber(Values.node(At.B)) &&
               isBase(Values.constantBits(At.B))) {
      Found.push_back(At.B);
    }
  };
  for (const Value V : Values.loads())
    if (const ValueNode &Read = Values.node(V); Read.Aux == 0)
      Reached(Read.A);
  for (const Statement &S : Body.Statements)
    if (S.Kind == StatementKind::Store && S.Space == 0)
      Reached(S.A);
  const llvm::ArrayRef<ValueNode> Nodes = Values.nodes();
  for (Value V = 1; V < Nodes.size(); ++V)
    if (IsNumber(Nodes[V]) && isAddress(Values.constantBits(V)))
      Found.push_back(V);
  Values.tellAddresses(Found);
}

} // namespace neverd::fast

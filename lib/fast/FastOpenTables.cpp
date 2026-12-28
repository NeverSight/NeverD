//===- FastOpenTables.cpp - Jump tables with an unchecked index -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The end of a jump table that no check of its index gives.
///
//===----------------------------------------------------------------------===//

#include "FastOpenTables.h"

#include "neverd/fast/Limits.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>

using namespace neverd;
using namespace neverd::fast;

std::string neverd::fast::describeTable(std::optional<uint64_t> Last,
                                        llvm::ArrayRef<uint32_t> Unused) {
  std::string Text;
  if (Last)
    Text = "nothing bounds the index; its table ends after " +
           std::to_string(*Last);
  if (Unused.empty())
    return Text;
  Text += Last ? " and has no code for " : "its table has no code for ";
  if (Unused.size() > fast::limits::kMaxUnusedEntriesNamed)
    return Text + std::to_string(Unused.size()) + " of the values";
  for (size_t I = 0; I < Unused.size(); ++I) {
    if (I != 0)
      Text += I + 1 == Unused.size() ? " and " : ", ";
    Text += std::to_string(Unused[I]);
  }
  return Text;
}

OpenTableReader::OpenTableReader(const BinaryImage &Image,
                                 const RegisterModel &Registers,
                                 va_t FunctionEntry)
    : Image(Image), Registers(Registers) {
  if (const ExceptionFunction *Own =
          Image.ExceptionMetadata.findFunctionEntry(FunctionEntry);
      Own && Own->Kind == RuntimeFunctionKind::Primary &&
      Own->CodeRange.isValid()) {
    Begin = Own->CodeRange.Begin;
    End = Own->CodeRange.End;
  }
}

OpenTableReader::Addresses OpenTableReader::namedBy(va_t Begin,
                                                    va_t End) const {
  Addresses Named;
  const uint64_t Size = End - Begin;
  if (const uint8_t *Code = Image.readVA(Begin, Size))
    Registers.FindNamedAddresses(llvm::ArrayRef(Code, Size), Begin, Holder->VA,
                                 Holder->VA + Holder->Size, Named);
  llvm::sort(Named);
  return Named;
}

bool OpenTableReader::namesTable(va_t Case, va_t Table) {
  // The first entry of a table may name the end of its function.
  for (const va_t In : {Case, Case - 1}) {
    const ExceptionFunction *Of = Image.ExceptionMetadata.findFunction(In);
    if (!Of || Of->CodeRange.Begin == Begin)
      continue;
    const auto [At, New] = Others.try_emplace(Of->CodeRange.Begin);
    if (New)
      At->second = namedBy(Of->CodeRange.Begin, Of->CodeRange.End);
    if (llvm::binary_search(At->second, Table))
      return true;
  }
  return false;
}

std::optional<OpenTable> OpenTableReader::read(const JumpTableShape &Shape,
                                               uint64_t Limit,
                                               EntryReader DestinationOf) {
  // Only offsets from the table itself are read: every use of one makes its
  // address, which is what tells where the next one starts.
  if (End == 0 || !Registers.FindNamedAddresses ||
      Shape.Entries != JumpTableShape::Entry::SignedOffset ||
      Shape.EntryBytes != sizeof(int32_t) || Shape.Shift != 0 ||
      Shape.Base != Shape.Table)
    return std::nullopt;
  const Section *In = Image.getSectionFor(Shape.Table);
  if (!In || In->isExecutable() || In->isWritable())
    return std::nullopt;
  if (In != Holder) {
    Holder = In;
    Others.clear();
    Own = namedBy(Begin, End);
  }
  const auto Next = llvm::upper_bound(Own, Shape.Table);
  const va_t Stop = std::min(Holder->VA + Holder->Size,
                             Next == Own.end() ? InvalidVA : *Next);
  OpenTable Table;
  uint64_t Cases = 0, PastLastCase = 0;
  for (; Table.Entries < Limit; ++Table.Entries) {
    const uint64_t Offset = Table.Entries * Shape.EntryBytes;
    const va_t At = Shape.Table + Offset;
    Table.Ends = Table.Entries != 0;
    if (At >= Stop || Stop - At < Shape.EntryBytes)
      break;
    const std::optional<va_t> Destination = DestinationOf(At);
    if (!Destination)
      return std::nullopt;
    // As the first entry of a table that starts there, the word is an offset
    // from there.
    if (Table.Ends && namesTable(*Destination + Offset, At))
      break;
    if (*Destination < Begin || *Destination > End) {
      if (Image.isCodeRange(*Destination, 1))
        return std::nullopt;
      break;
    }
    Table.Ends = false;
    if (*Destination != End) {
      ++Cases;
      PastLastCase = Table.Entries + 1;
    }
  }
  if (Cases < fast::limits::kMinUnguardedTableEntries)
    return std::nullopt;
  if (Table.Ends)
    Table.Entries = PastLastCase;
  return Table;
}

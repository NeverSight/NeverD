//===- PDBParameterRecords.cpp - Parameters by their records -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reads the parameters of a procedure and their places from CodeView
/// symbols, and compares the places with those of the Microsoft x64
/// convention.
///
//===----------------------------------------------------------------------===//

#include "PDBParameterRecords.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/DebugInfo/CodeView/SymbolDeserializer.h"
#include "llvm/DebugInfo/CodeView/SymbolRecord.h"
#include "llvm/Support/Error.h"

#include <iterator>
#include <utility>

using namespace neverd;
using namespace neverd::pdb_loader_detail;
using namespace llvm::codeview;

namespace {
/// The integer register of each argument, by the names of its parts.
constexpr RegisterId IntegerRegisters[][4] = {
    {RegisterId::CL, RegisterId::CX, RegisterId::ECX, RegisterId::RCX},
    {RegisterId::DL, RegisterId::DX, RegisterId::EDX, RegisterId::RDX},
    {RegisterId::R8B, RegisterId::R8W, RegisterId::R8D, RegisterId::R8},
    {RegisterId::R9B, RegisterId::R9W, RegisterId::R9D, RegisterId::R9}};

/// CodeView also numbers the parts of vector registers, which RegisterId has
/// no names for: the four floats of each, then the low half of each.
constexpr unsigned FirstFloatOfXMM0 = 162, FloatsOfRegister = 4;
constexpr unsigned LowHalfOfXMM0 = 194;

/// Which argument \p Register passes, or none.
std::optional<unsigned> argumentPosition(RegisterId Register) {
  const unsigned Number = static_cast<uint16_t>(Register);
  for (unsigned I = 0; I < std::size(IntegerRegisters); ++I)
    if (llvm::is_contained(IntegerRegisters[I], Register) ||
        Number == static_cast<uint16_t>(RegisterId::XMM0) + I ||
        Number == FirstFloatOfXMM0 + I * FloatsOfRegister ||
        Number == LowHalfOfXMM0 + I)
      return I;
  return std::nullopt;
}

template <typename Symbol>
std::optional<Symbol> deserialized(const CVSymbol &Record) {
  auto Read = SymbolDeserializer::deserializeAs<Symbol>(Record);
  if (!Read) {
    llvm::consumeError(Read.takeError());
    return std::nullopt;
  }
  return std::move(*Read);
}
} // namespace

void ParameterRecords::place(std::optional<unsigned> Position, bool Given) {
  if (!Open)
    return;
  Parameters.back().Position = Position;
  Parameters.back().Given |= Given;
  Open = false;
}

void ParameterRecords::read(const CVSymbol &Record) {
  // Which argument's register \p Range has it in, or point to it, at the
  // entry.
  const auto PositionOf = [&](const auto &Range) -> std::optional<unsigned> {
    if (Range.Range.ISectStart != Section || Range.Range.OffsetStart != Offset)
      return std::nullopt;
    return argumentPosition(RegisterId(uint16_t(Range.Hdr.Register)));
  };
  switch (Record.kind()) {
  case SymbolKind::S_INLINESITE:
  case SymbolKind::S_INLINESITE2:
    ++InlineSites;
    Open = false;
    return;
  case SymbolKind::S_INLINESITE_END:
    if (InlineSites)
      --InlineSites;
    Open = false;
    return;
  case SymbolKind::S_LOCAL: {
    Open = false;
    if (InlineSites)
      return;
    const auto Local = deserialized<LocalSym>(Record);
    if (!Local || Local->Name.empty() ||
        (Local->Flags & LocalSymFlags::IsParameter) == LocalSymFlags::None)
      return;
    Parameters.push_back({Local->Name.str(), Local->Type});
    Open = true;
    return;
  }
  case SymbolKind::S_DEFRANGE_REGISTER:
    if (Open)
      if (const auto Range = deserialized<DefRangeRegisterSym>(Record))
        place(PositionOf(*Range), /*Given=*/false);
    return;
  case SymbolKind::S_DEFRANGE_SUBFIELD_REGISTER:
    if (Open)
      if (const auto Range =
              deserialized<DefRangeSubfieldRegisterSym>(Record)) {
        // Members are split up in any order. The register of the first bytes
        // is the one the whole passes in.
        Parameters.back().Given = true;
        if (Range->Hdr.OffsetInParent == 0)
          if (const auto Position = PositionOf(*Range))
            place(Position, /*Given=*/true);
      }
    return;
  case SymbolKind::S_DEFRANGE_REGISTER_REL:
    // What passes by address is where an argument's register points.
    if (Open)
      if (const auto Range = deserialized<DefRangeRegisterRelSym>(Record)) {
        const auto Position = PositionOf(*Range);
        Parameters.back().Pointed =
            Position && Range->Hdr.BasePointerOffset == 0;
        place(Position, /*Given=*/true);
      }
    return;
  case SymbolKind::S_DEFRANGE_REGISTER_REL_INDIR:
  case SymbolKind::S_DEFRANGE_FRAMEPOINTER_REL:
  case SymbolKind::S_DEFRANGE_FRAMEPOINTER_REL_FULL_SCOPE:
    place(std::nullopt, /*Given=*/true);
    return;
  default:
    return;
  }
}

void ParameterRecords::addInMemory(std::string Name, TypeIndex Type) {
  Parameters.push_back({std::move(Name), Type, std::nullopt, /*Given=*/true});
  Open = false;
}

bool pdb_loader_detail::isImplicitFlag(llvm::StringRef Parameter) {
  return Parameter == "is_most_derived" || Parameter == "should_call_delete";
}

ImplicitFlag ParameterRecords::implicitFlag() const {
  for (const ParameterRecord &Parameter : Parameters)
    if (isImplicitFlag(Parameter.Name))
      return {Parameter.Position, static_cast<unsigned>(Parameters.size())};
  return {};
}

std::vector<ParameterRecord> ParameterRecords::passed() const {
  std::vector<ParameterRecord> Result;
  llvm::copy_if(Parameters, std::back_inserter(Result),
                [](const ParameterRecord &P) { return P.isPassed(); });
  return Result;
}

bool pdb_loader_detail::arriveInOrder(llvm::ArrayRef<ParameterRecord> Passed,
                                      std::optional<unsigned> ResultAddress) {
  unsigned Next = 0;
  for (const ParameterRecord &Parameter : Passed) {
    if (Next == ResultAddress)
      ++Next;
    if (Parameter.Position && *Parameter.Position != Next)
      return false;
    ++Next;
  }
  return true;
}

std::vector<const ParameterRecord *> pdb_loader_detail::declaredParameters(
    llvm::ArrayRef<const ParameterRecord *> Records, size_t Listed,
    unsigned Ahead) {
  std::vector<const ParameterRecord *> Declared;
  size_t Missing = Listed > Records.size() ? Listed - Records.size() : 0;
  for (const ParameterRecord *Record : Records) {
    // The place of a parameter tells how many are declared before it.
    if (Record->Position)
      for (; Missing && Declared.size() + Ahead < *Record->Position; --Missing)
        Declared.push_back(nullptr);
    Declared.push_back(Record);
  }
  return Declared;
}

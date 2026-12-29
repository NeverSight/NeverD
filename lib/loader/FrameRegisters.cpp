//===- FrameRegisters.cpp - Where a frame's registers stand ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/FrameRegisters.h"

#include "AArch64/PrologueStack.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExceptionInfo.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <utility>

namespace neverd {
namespace {

/// Follows the call frame instructions that say where the frame address is.
class FrameAddressRules {
public:
  /// The rules of the function \p FDE describes in the order of its code.
  /// Empty where one cannot be followed.
  llvm::SmallVector<FrameAddressRule, 8> read(const DwarfCIE &CIE,
                                              const DwarfFDE &FDE) {
    for (const CFIInstruction &Step : CIE.InitialInstructions)
      if (!apply(Step))
        return {};
    llvm::SmallVector<FrameAddressRule, 8> Rules{Rule};
    for (const CFIInstruction &Step : FDE.Instructions) {
      if (Step.CodeOffset < Rules.back().From || !apply(Step))
        return {};
      Rule.From = Step.CodeOffset;
      if (Rules.back().From == Rule.From)
        Rules.back() = Rule;
      else
        Rules.push_back(Rule);
    }
    return Rules;
  }

private:
  bool apply(const CFIInstruction &Step) {
    switch (Step.Kind) {
    case CFIOpKind::DefCFA:
      Rule.Register = Step.Register;
      Rule.Bytes = Step.Offset;
      return true;
    case CFIOpKind::DefCFARegister:
      Rule.Register = Step.Register;
      return true;
    case CFIOpKind::DefCFAOffset:
      Rule.Bytes = Step.Offset;
      return true;
    case CFIOpKind::DefCFAExpression:
      Rule.Register.reset();
      return true;
    case CFIOpKind::RememberState:
      Kept.push_back(Rule);
      return true;
    case CFIOpKind::RestoreState:
      if (Kept.empty())
        return false;
      Rule = Kept.pop_back_val();
      return true;
    case CFIOpKind::Opaque:
      return false;
    default:
      // The others say where registers were saved.
      return true;
    }
  }

  FrameAddressRule Rule;
  llvm::SmallVector<FrameAddressRule, 4> Kept;
};

/// The bytes from the stack pointer up to the frame address in the body of a
/// function whose \p Rules all count from the stack pointer, or none where
/// they do not tell its body from the calls in it.
std::optional<int64_t> bodyBytes(llvm::ArrayRef<FrameAddressRule> Rules,
                                 uint64_t CodeBytes) {
  // The body runs at the deepest place, but so does a call whose arguments are
  // pushed, for a few bytes of code.
  const int64_t Entry = Rules.front().Bytes;
  int64_t Deepest = Entry;
  for (const FrameAddressRule &Rule : Rules)
    Deepest = std::max(Deepest, Rule.Bytes);
  uint64_t InFrame = 0;
  uint64_t AtDeepest = 0;
  for (size_t I = 0; I < Rules.size(); ++I) {
    const uint64_t End = I + 1 < Rules.size() ? Rules[I + 1].From : CodeBytes;
    if (End <= Rules[I].From || Rules[I].Bytes == Entry)
      continue;
    InFrame += End - Rules[I].From;
    if (Rules[I].Bytes == Deepest)
      AtDeepest += End - Rules[I].From;
  }
  if (InFrame && AtDeepest <= InFrame / 2)
    return std::nullopt;
  return Deepest;
}

FrameRegisters compactRegisters(const CompactUnwindEntry &Entry, Arch TheArch) {
  // The DWARF numbers of the stack pointer and the frame pointer.
  const auto Numbers = [&]() -> std::optional<std::pair<unsigned, unsigned>> {
    switch (TheArch) {
    case Arch::X64:
      return {{7, 6}};
    case Arch::X86:
      return {{4, 5}};
    case Arch::AArch64:
      return {{31, 29}};
    case Arch::ARM:
      return {{13, 7}};
    default:
      return std::nullopt;
    }
  }();
  if (!Numbers)
    return {};
  const bool Wide = TheArch == Arch::X64 || TheArch == Arch::AArch64;
  const int64_t Word = Wide ? 8 : 4;
  // A call on x86 has pushed the return address before the entry, and an entry
  // counts it as part of the frame.
  const int64_t Pushed =
      TheArch == Arch::X64 || TheArch == Arch::X86 ? Word : 0;
  FrameRegisters Result;
  Result.FrameAddress = Pushed;
  Result.StackPointer = {Numbers->first, std::nullopt};
  switch (Entry.Kind) {
  case CompactUnwindKind::FramePointer:
    // The frame pointer points at the caller's, which stands right below the
    // return address.
    Result.FramePointer = {Numbers->second, std::nullopt};
    if (TheArch != Arch::ARM || Entry.HasStackAdjustment)
      Result.FramePointer->Displacement =
          Pushed - 2 * Word - static_cast<int64_t>(Entry.StackAdjustment);
    break;
  case CompactUnwindKind::FramelessImmediate:
  case CompactUnwindKind::FramelessIndirect:
    if (Entry.HasStackSize)
      Result.StackPointer->Displacement =
          Pushed - static_cast<int64_t>(Entry.StackSize);
    break;
  default:
    break;
  }
  return Result;
}

} // namespace

FrameRegisters frameRegisters(const BinaryImage &Image, va_t Entry,
                              uint64_t CodeBytes,
                              llvm::ArrayRef<FrameAddressRule> Rules) {
  // A function is entered with its stack pointer the only register that knows
  // the frame.
  if (Rules.empty() || !Rules.front().Register)
    return {};
  const uint64_t StackPointer = *Rules.front().Register;
  const int64_t EntryBytes = Rules.front().Bytes;
  const auto Place = [&](int64_t Bytes) -> std::optional<int64_t> {
    int64_t Displacement;
    if (llvm::SubOverflow(EntryBytes, Bytes, Displacement))
      return std::nullopt;
    return Displacement;
  };

  FrameRegisters Result;
  Result.FrameAddress = EntryBytes;
  Result.StackPointer = {StackPointer, std::nullopt};
  // Once another register is set to know the frame, the rules count from it
  // and tell nothing of the stack pointer.
  const FrameAddressRule *Other = nullptr;
  bool OneOther = true;
  for (const FrameAddressRule &Rule : Rules) {
    if (Rule.Register == StackPointer)
      continue;
    if (!Other)
      Other = &Rule;
    OneOther &= Rule.Register && Rule.Register == Other->Register &&
                Rule.Bytes == Other->Bytes;
  }
  if (!Other) {
    if (const auto Bytes = bodyBytes(Rules, CodeBytes))
      Result.StackPointer->Displacement = Place(*Bytes);
    return Result;
  }
  if (!OneOther)
    return Result;
  Result.FramePointer = {*Other->Register, Place(Other->Bytes)};
  // The instructions tell, in the prologue that ends with the frame pointer
  // set or later.
  if (Image.Arch == Arch::AArch64 && Result.FramePointer->Displacement) {
    const auto Bytes =
        aarch64StackBytes(Image, Entry, Entry + Other->From, Entry + CodeBytes);
    if (Bytes && -*Bytes <= *Result.FramePointer->Displacement)
      Result.StackPointer->Displacement = -*Bytes;
  }
  return Result;
}

FrameRegisterReader::FrameRegisterReader(const BinaryImage &Image)
    : Image(Image) {
  for (const DwarfCIE &CIE : Image.ExceptionMetadata.CIEs)
    CommonEntries.try_emplace(CIE.SectionOffset, &CIE);
}

FrameRegisters FrameRegisterReader::at(va_t Entry) const {
  const ExceptionFunction *Function =
      Image.ExceptionMetadata.findFunctionEntry(Entry);
  if (!Function || Function->Kind != RuntimeFunctionKind::Primary)
    return {};
  if (const auto &FDE = Function->Dwarf) {
    const DwarfCIE *CIE = CommonEntries.lookup(FDE->CIESectionOffset);
    if (!CIE || CIE->ParseStatus != ExceptionParseStatus::Complete ||
        FDE->ParseStatus != ExceptionParseStatus::Complete)
      return {};
    auto Rules = FrameAddressRules().read(*CIE, *FDE);
    // Apple's 32-bit x86 numbers the two the other way round in .eh_frame than
    // everywhere else.
    if (Image.Arch == Arch::X86 && Image.Format == BinaryFormat::MachO)
      for (FrameAddressRule &Rule : Rules)
        if (Rule.Register == 4 || Rule.Register == 5)
          Rule.Register = 9 - *Rule.Register;
    return frameRegisters(Image, Entry, FDE->AddressRange, Rules);
  }
  if (const auto &Compact = Function->Compact)
    return compactRegisters(*Compact, Image.Arch);
  return {};
}

} // namespace neverd

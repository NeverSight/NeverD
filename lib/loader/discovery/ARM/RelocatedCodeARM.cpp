//===- RelocatedCodeARM.cpp - What relocations say of AArch32 code --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/ARM/RelocatedCode.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <optional>

namespace neverd {

namespace {

constexpr va_t kWordBytes = 4;
constexpr va_t kHalfwordBytes = 2;

/// LR in the register list of a PUSH: its bit in the wide forms.
constexpr uint32_t kListedLR = 1u << 14;

/// The bytes at \p At as a number, or nothing where the image has none.
template <typename T>
std::optional<T> valueAt(const BinaryImage &Img, va_t At) {
  const uint8_t *Bytes = Img.readVA(At, sizeof(T));
  return Bytes ? std::optional<T>(readLE<T>(Bytes)) : std::nullopt;
}

/// The Thumb instruction `ldr.w pc, [rN, rM, lsl #2]` that reads the table at
/// \p Table: compilers have it stand right in front, but for a halfword that
/// aligns the table.
std::optional<va_t> dispatchBefore(const BinaryImage &Img, va_t Table) {
  for (const va_t Distance : {kWordBytes, kWordBytes + kHalfwordBytes}) {
    if (Table < Distance)
      break;
    const va_t At = Table - Distance;
    const auto First = valueAt<uint16_t>(Img, At);
    const auto Second = valueAt<uint16_t>(Img, At + kHalfwordBytes);
    if (First && Second && (*First & 0xFFF0) == 0xF850 &&
        (*Second & 0xFFF0) == 0xF020)
      return At;
  }
  return std::nullopt;
}

} // namespace

void ARMRelocatedCode::addCode(va_t Address) {
  const Segment *Seg = Img.getSegmentFor(Address);
  if (!Seg || !Seg->isExecutable())
    return;
  Extent &Of = Code[Seg->VA];
  Of.First = std::min(Of.First, Address);
  Of.Last = std::max(Of.Last, Address);
}

bool ARMRelocatedCode::isAmongCode(va_t Address) const {
  const Segment *Seg = Img.getSegmentFor(Address);
  const auto Of = Seg ? Code.find(Seg->VA) : Code.end();
  return Of != Code.end() && Of->second.First <= Address &&
         Address <= Of->second.Last + kWordBytes;
}

void ARMRelocatedCode::addBranch(va_t Place, InstructionMode Mode) {
  Branches.emplace_back(Place, Mode);
  addCode(Place);
}

void ARMRelocatedCode::addAddress(va_t Place, uint32_t Address) {
  Addresses.push_back(Address);
  addCode(Place);
}

void ARMRelocatedCode::addWord(va_t Place, uint32_t Address) {
  Words.emplace_back(Place, Address);
}

bool savesReturnAddress(const BinaryImage &Img, va_t Start, bool IsThumb) {
  if (!IsThumb) {
    const auto Push = valueAt<uint32_t>(Img, Start);
    return Push && (*Push & 0xFFFF0000) == 0xE92D0000 && (*Push & kListedLR);
  }
  const auto First = valueAt<uint16_t>(Img, Start);
  if (First && *First == 0xE92D) {
    const auto List = valueAt<uint16_t>(Img, Start + kHalfwordBytes);
    return List && (*List & kListedLR);
  }
  return First && (*First & 0xFF00) == 0xB500;
}

void ARMRelocatedCode::followBranches() {
  DirectBranchForms Forms;
  Forms.Jumps = Forms.Calls = Forms.ExchangingCalls = Forms.Conditional = true;
  for (const auto &[Place, Mode] : Branches) {
    const uint8_t *Bytes = Img.readVA(Place, kWordBytes);
    const auto Branch = Bytes ? decodeDirectBranch(Arch::ARM, Mode, Bytes,
                                                   kWordBytes, Place, Forms)
                              : std::nullopt;
    const std::optional<va_t> Target = Branch ? Branch->target() : std::nullopt;
    if (!Target)
      continue;
    recordARMCodePointerMode(Img, *Target | va_t(Branch->TargetIsThumb),
                             ARMCodePointerUse::Called);
    addCode(*Target);
    // A jump leads to a routine as the last call of another, or into the
    // middle of the one it is a part of.
    if (Branch->Kind != DirectBranchKind::Jump ||
        savesReturnAddress(Img, *Target, Branch->TargetIsThumb))
      Routines.insert(*Target);
  }
}

void ARMRelocatedCode::findJumpTables() {
  llvm::sort(Words);
  const auto IsEntry = [&](size_t I) {
    return (Words[I].second & 1u) && isAmongCode(Words[I].second);
  };
  for (size_t I = 0; I < Words.size(); ++I) {
    const auto Dispatch = isAmongCode(Words[I].first) && IsEntry(I)
                              ? dispatchBefore(Img, Words[I].first)
                              : std::nullopt;
    if (!Dispatch)
      continue;
    Img.JumpDispatchTableSources[Words[I].first].insert(*Dispatch);
    for (; I + 1 < Words.size() && IsEntry(I + 1) &&
           Words[I + 1].first == Words[I].first + kWordBytes;
         ++I)
      Img.JumpDispatchTableSources[Words[I + 1].first].insert(*Dispatch);
  }
}

std::vector<va_t> ARMRelocatedCode::recordEntries() {
  followBranches();
  findJumpTables();
  std::vector<va_t> Pointed;
  const auto Name = [&](uint32_t Address, bool IsRoutine) {
    // Bit 0 clear is ARM code or data: the address does not say which.
    if (!(Address & 1u) || !isAmongCode(Address))
      return;
    const size_t Known = Img.ARMCodeModeEntries.size();
    recordARMCodePointerMode(Img, Address,
                             ARMCodePointerUse::StoredAtFunctionStart);
    if (Img.ARMCodeModeEntries.size() != Known)
      Pointed.push_back(clearThumbBit(Address));
    if (IsRoutine)
      Routines.insert(clearThumbBit(Address));
  };
  for (const uint32_t Address : Addresses)
    Name(Address, /*IsRoutine=*/true);
  // The table of a jump names places in the routine it is in.
  for (const auto &[Place, Address] : Words)
    Name(Address, !Img.JumpDispatchTableSources.count(Place));
  return Pointed;
}

void ARMRelocatedCode::listRoutines() {
  llvm::DenseSet<va_t> Listed;
  for (const Symbol &Sym : Img.Symbols)
    if (Sym.IsFunc)
      Listed.insert(clearThumbBit(Sym.Addr));
  for (const va_t Start : Routines)
    if (Img.instructionModeAt(Start) && !Img.isImportStubAt(Start) &&
        Listed.insert(Start).second)
      Img.Symbols.push_back(Symbol::makeFunc(Start));
}

} // namespace neverd

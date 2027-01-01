//===- MedVariadicX86.cpp - x86 variadic prologues ------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The x86 variadic prologue recognizers: the System V x86-64 va_start
/// word with its register save area, and the i386 stack va_list home slot.
///
//===----------------------------------------------------------------------===//

#include "../MedVariadicDetail.h"

#include "neverd/Limits.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/RuntimeProviders.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"

#include <limits>
#include <map>
#include <optional>
#include <set>

namespace neverd {

// Verify both halves of the Win64 UCRT forwarder. The wrapper saves
// RDX, R8 and R9 in their home slots and passes &home[1] as its fourth
// argument. The second function hands the same pointer to vfprintf as
// its fifth argument. Neither function reads a byte of the saved words.
bool med_calling_conv_detail::win64PrintForwarder(const BinaryImage &Image,
                                                  va_t Entry) {
  if (Image.Arch != Arch::X64 || Image.abiFormat() != BinaryFormat::COFF ||
      !Entry || Entry < Image.Base || Image.functionHasBytePatch(Entry))
    return false;
  va_t PC = Entry;
  bool Valid = true;
  auto Match = [&](llvm::ArrayRef<uint8_t> Pattern) {
    auto *Bytes = Image.readVA(PC, Pattern.size());
    if (!Bytes || llvm::ArrayRef(Bytes, Pattern.size()) != Pattern)
      return false;
    PC += Pattern.size();
    return true;
  };
  auto Relative = [&]() -> va_t {
    const auto *Data = Image.readVA(PC, sizeof(int32_t));
    if (!Data) {
      Valid = false;
      return 0;
    }
    PC += sizeof(int32_t);
    return PC + static_cast<int32_t>(llvm::support::endian::read32le(Data));
  };
  auto Imported = [&](llvm::StringRef Name) {
    const auto Slot = Relative();
    const auto *I = Image.findImportAt(Slot);
    return I && I->IATAddr == Slot && I->Name == Name &&
           coff_loader::isX64CRTStdioProvider(I->Module);
  };
  auto Checked = [&](va_t Start) {
    return Valid && Start >= Image.Base && PC > Start &&
           Image.isCodeRange(Start, PC - Start) &&
           !Image.hasBytePatchIn(Start, PC - Start);
  };
  auto CheckOptions = [&](va_t Options) {
    PC = Options;
    if (!Match({0x48, 0x8d, 0x05}))
      return false;
    const auto Word = Relative();
    const auto *Data = Image.getSectionFor(Word);
    return Match({0xc3}) && Checked(Options) && Data && Data->isReadable() &&
           !Data->isExecutable() && Word <= InvalidVA - 8 &&
           Image.getSectionFor(Word + 7) == Data;
  };
  // MSVC writes all four homes before reserving the call area.
  // RBX preserves the start of the list across the stdout lookup.
  if (Match({0x48, 0x89, 0x4c, 0x24, 8,    0x48, 0x89, 0x54, 0x24, 0x10,
             0x4c, 0x89, 0x44, 0x24, 0x18, 0x4c, 0x89, 0x4c, 0x24, 0x20,
             0x53, 0x48, 0x83, 0xec, 0x20, 0xb9, 1,    0,    0,    0,
             0x48, 0x8d, 0x5c, 0x24, 0x38, 0xff, 0x15})) {
    if (!Imported("__acrt_iob_func") ||
        !Match({0x48, 0x8b, 0x54, 0x24, 0x30, 0x4c, 0x8b, 0xcb, 0x48, 0x8b,
                0xc8, 0x45, 0x33, 0xc0, 0xe8}))
      return false;
    const auto Helper = Relative();
    if (!Match({0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3}) || !Checked(Entry))
      return false;
    PC = Helper;
    if (!Match({0x40, 0x53, 0x55, 0x56, 0x57, 0x48, 0x83, 0xec,
                0x38, 0x49, 0x8b, 0xd9, 0x49, 0x8b, 0xf8, 0x48,
                0x8b, 0xf2, 0x48, 0x8b, 0xe9, 0xe8}))
      return false;
    const auto Options = Relative();
    return Match({0x4c, 0x8b, 0xcf, 0x48, 0x89, 0x5c, 0x24, 0x20, 0x4c, 0x8b,
                  0xc6, 0x48, 0x8b, 0xd5, 0x48, 0x8b, 0x08, 0xff, 0x15}) &&
           Imported("__stdio_common_vfprintf") &&
           Match({0x48, 0x83, 0xc4, 0x38, 0x5f, 0x5e, 0x5d, 0x5b, 0xc3}) &&
           Checked(Helper) && CheckOptions(Options);
  }
  if (!Image.DynInfo.SecurityCookieRVA)
    return false;
  const auto Cookie = Image.Base + Image.DynInfo.SecurityCookieRVA;
  // Saving the parameter words at entry SP + 16, +24, +32.
  const bool Spilled = Match({0x48, 0x83, 0xec, 0x58});
  if (Spilled) {
    if (!Match({0x4c, 0x89, 0x4c, 0x24, 0x78, 0x4c, 0x89, 0x44, 0x24, 0x70,
                0x48, 0x89, 0x54, 0x24, 0x68}))
      return false;
  } else if (!Match({0x56, 0x57, 0x48, 0x83, 0xec, 0x38, 0x48, 0x89,
                     0xce, 0x48, 0x89, 0x54, 0x24, 0x58, 0x4c, 0x89,
                     0x44, 0x24, 0x60, 0x4c, 0x89, 0x4c, 0x24, 0x68}))
    return false;
  if (!Match({0x48, 0x8b, 0x05}) || Relative() != Cookie ||
      !Match({0x48, 0x31, 0xe0, 0x48, 0x89, 0x44, 0x24}))
    return false;
  // Load stdout, keeping the format and list in locals or RSI and RDI.
  if (Spilled) {
    if (!Match({0x50, 0x48, 0x89, 0x4c, 0x24, 0x40, 0x48, 0x8d, 0x44, 0x24,
                0x68, 0x48, 0x89, 0x44, 0x24, 0x48, 0x48, 0x8b, 0x44, 0x24,
                0x48, 0x48, 0x89, 0x44, 0x24, 0x30, 0x48, 0x8b, 0x44, 0x24,
                0x40, 0x48, 0x89, 0x44, 0x24, 0x28, 0x48, 0x8b, 0x05}) ||
        !Imported("__acrt_iob_func") ||
        !Match({0xb9, 1,    0,    0,    0,    0xff, 0xd0, 0x48, 0x8b,
                0x54, 0x24, 0x28, 0x4c, 0x8b, 0x4c, 0x24, 0x30, 0x48,
                0x89, 0xc1, 0x31, 0xc0, 0x41, 0x89, 0xc0, 0xe8}))
      return false;
  } else if (!Match({0x30, 0x48, 0x8d, 0x7c, 0x24, 0x58, 0x48, 0x89, 0x7c, 0x24,
                     0x28, 0xb9, 1, 0, 0, 0, 0xff, 0x15}) ||
             !Imported("__acrt_iob_func") ||
             !Match({0x48, 0x89, 0xc1, 0x48, 0x89, 0xf2, 0x45, 0x31, 0xc0, 0x49,
                     0x89, 0xf9, 0xe8}))
    return false;
  const auto Helper = Relative();
  va_t Check;
  if (Spilled) {
    if (!Match({0x89, 0x44, 0x24, 0x3c, 0x8b, 0x44, 0x24,
                0x3c, 0x89, 0x44, 0x24, 0x38, 0x48, 0x8b,
                0x4c, 0x24, 0x50, 0x48, 0x31, 0xe1, 0xe8}))
      return false;
    Check = Relative();
    if (!Match({0x8b, 0x44, 0x24, 0x38, 0x48, 0x83, 0xc4, 0x58, 0xc3}))
      return false;
  } else {
    if (!Match({0x48, 0x8b, 0x4c, 0x24, 0x30, 0x48, 0x31, 0xe1, 0x48, 0x3b,
                0x0d}) ||
        Relative() != Cookie ||
        !Match({0x75, 7, 0x48, 0x83, 0xc4, 0x38, 0x5f, 0x5e, 0xc3, 0xe8}))
      return false;
    Check = Relative();
    if (!Match({0xcc}))
      return false;
  }
  if (!Checked(Entry))
    return false;
  PC = Check;
  if (!Match({0x48, 0x3b, 0x0d}) || Relative() != Cookie ||
      !Match({0x75, 0x10, 0x48, 0xc1, 0xc1, 0x10, 0x66, 0xf7, 0xc1, 0xff, 0xff,
              0x75, 1, 0xc3, 0x48, 0xc1, 0xc9, 0x10, 0xe9}))
    return false;
  const auto Failure = Relative();
  if (!Checked(Check) || !Image.isCodeRange(Failure, 1))
    return false;
  // _vfprintf_l saves the stream, format, locale and list across a
  // leaf that only returns the address of the local options word.
  PC = Helper;
  if (Spilled
          ? !Match({0x48, 0x83, 0xec, 0x68, 0x4c, 0x89, 0x4c, 0x24, 0x60, 0x4c,
                    0x89, 0x44, 0x24, 0x58, 0x48, 0x89, 0x54, 0x24, 0x50, 0x48,
                    0x89, 0x4c, 0x24, 0x48, 0x48, 0x8b, 0x44, 0x24, 0x60, 0x48,
                    0x89, 0x44, 0x24, 0x40, 0x48, 0x8b, 0x44, 0x24, 0x58, 0x48,
                    0x89, 0x44, 0x24, 0x38, 0x48, 0x8b, 0x44, 0x24, 0x50, 0x48,
                    0x89, 0x44, 0x24, 0x30, 0x48, 0x8b, 0x44, 0x24, 0x48, 0x48,
                    0x89, 0x44, 0x24, 0x28, 0xe8})
          : !Match({0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xec,
                    0x28, 0x4c, 0x89, 0xce, 0x4c, 0x89, 0xc7, 0x48,
                    0x89, 0xd3, 0x49, 0x89, 0xce, 0xe8}))
    return false;
  const auto Options = Relative();
  if (Spilled ? !Match({0x48, 0x8b, 0x54, 0x24, 0x28, 0x4c, 0x8b, 0x44, 0x24,
                        0x30, 0x4c, 0x8b, 0x4c, 0x24, 0x38, 0x48, 0x89, 0xc1,
                        0x48, 0x8b, 0x44, 0x24, 0x40, 0x48, 0x8b, 9,    0x48,
                        0x89, 0x44, 0x24, 0x20, 0xff, 0x15})
              : !Match({0x48, 0x8b, 8, 0x48, 0x89, 0x74, 0x24, 0x20, 0x4c, 0x89,
                        0xf2, 0x49, 0x89, 0xd8, 0x49, 0x89, 0xf9, 0xff, 0x15}))
    return false;
  if (!Imported("__stdio_common_vfprintf") ||
      !(Spilled ? Match({0x90, 0x48, 0x83, 0xc4, 0x68, 0xc3})
                : Match({0x90, 0x48, 0x83, 0xc4, 0x28, 0x5b, 0x5f, 0x5e, 0x41,
                         0x5e, 0xc3})) ||
      !Checked(Helper))
    return false;
  return CheckOptions(Options);
}

namespace med_variadic_detail {

using med_calling_conv_detail::computeForwardValueClosure;
using med_calling_conv_detail::containsValue;

/// The va_start GP/FP-offset word with a parameter-register spill.
bool hasX64VariadicPrologue(VariadicScan &S, uint64_t &VaStartWord) {
  const MedFunc &Func = S.Func;
  const TargetRegInfo &TRI = S.TRI;
  bool Marked = false;
  // The va_start GP/FP-offset word identifies a variadic prologue; pairing it
  // with a parameter-register spill keeps a stray constant from qualifying.
  bool HasVaWord = false;
  // GCC may also store the word's two 32-bit fields one at a time, gp_offset
  // at the va_list and fp_offset right after it: the constant each 4-byte
  // store writes, by its entry-SP offset.
  std::map<int64_t, uint64_t> FieldStores;
  for (const auto &Blk : Func.Blocks)
    for (const auto &Op : Blk.Ops) {
      if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        continue;
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        if (Op.Inputs[I].isConst() && isX64VaStartWord(Op.Inputs[I].ConstVal)) {
          HasVaWord = true;
          VaStartWord = Op.Inputs[I].ConstVal;
        }
      if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
          Op.Inputs[1].isConst() && Op.Inputs[1].Size == sizeof(uint32_t))
        if (auto Delta = entrySpDelta(S, Op.Inputs[0], 0))
          FieldStores[*Delta] = Op.Inputs[1].ConstVal & 0xFFFFFFFFu;
    }
  for (const auto &[Delta, GpOffset] : FieldStores)
    if (auto FpOffset =
            FieldStores.find(Delta + static_cast<int64_t>(sizeof(uint32_t)));
        FpOffset != FieldStores.end() &&
        isX64VaStartWord(GpOffset | (FpOffset->second << 32))) {
      HasVaWord = true;
      VaStartWord = GpOffset | (FpOffset->second << 32);
    }
  Marked = HasVaWord && countParamRegSpills(Func, TRI.IntParamRegs) >= 1;
  return Marked;
}

namespace {
/// The constant \p Value holds, directly or through the register a COPY
/// loaded it into (`movabs $0x3000000008, %rax; mov %rax, (%rsp)`).
std::optional<uint64_t> storedConstant(VariadicScan &S, const MedVar &Value) {
  if (Value.isConst())
    return Value.ConstVal;
  const VariadicValueIndex &Values = S.values();
  const auto Key = VariadicValueIndex::keyOf(Value);
  const auto It = Values.Definitions.find(Key);
  if (It == Values.Definitions.end() ||
      Values.AmbiguousDefinitions.count(Key) ||
      It->second->Opcode != NdOp::COPY || It->second->NumInputs < 1 ||
      !It->second->Inputs[0].isConst())
    return std::nullopt;
  return It->second->Inputs[0].ConstVal;
}

/// The entry-SP displacements of the va_lists whose gp_offset and fp_offset
/// fields a store of \p VaStartWord fills: the word whole, or its two halves
/// side by side.
std::set<int64_t> x64VaStartWordStores(VariadicScan &S, uint64_t VaStartWord) {
  const uint64_t GpOffset = VaStartWord & 0xFFFFFFFFu;
  const uint64_t FpOffset = VaStartWord >> 32;
  std::set<int64_t> Words, GpFields, FpFields;
  for (const MedBlock &Block : S.Func.Blocks)
    for (const MedOp &Op : Block.Ops) {
      if (Op.Opcode != NdOp::STORE || Op.NumInputs < 2 ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        continue;
      const MedVar &Value = Op.Inputs[1];
      if (Value.Size != sizeof(uint64_t) && Value.Size != sizeof(uint32_t))
        continue;
      const auto Word = storedConstant(S, Value);
      if (!Word)
        continue;
      const auto At = entrySpDelta(S, Op.Inputs[0], 0);
      if (!At)
        continue;
      if (Value.Size == sizeof(uint64_t) && *Word == VaStartWord)
        Words.insert(*At);
      else if (Value.Size == sizeof(uint32_t) && *Word == GpOffset)
        GpFields.insert(*At);
      else if (Value.Size == sizeof(uint32_t) && *Word == FpOffset)
        FpFields.insert(*At);
    }
  std::set<int64_t> VaLists = Words;
  for (int64_t At : GpFields)
    if (FpFields.count(At + static_cast<int64_t>(sizeof(uint32_t))))
      VaLists.insert(At);
  return VaLists;
}
} // namespace

std::optional<int> x64VaStartNamedGPRs(VariadicScan &S, uint64_t VaStartWord) {
  const uint64_t GpOffset = VaStartWord & 0xFFFFFFFFu;
  if (GpOffset % limits::kX64VaGpOffsetStep ||
      GpOffset > limits::kX64VaFpOffsetMin ||
      x64VaStartWordStores(S, VaStartWord).empty())
    return std::nullopt;
  return static_cast<int>(GpOffset / limits::kX64VaGpOffsetStep);
}

std::optional<X64VaStartGeometry> x64VaStartGeometry(VariadicScan &S,
                                                     uint64_t VaStartWord,
                                                     int64_t OverflowBase) {
  // The entry-SP address each pointer-wide store writes at each place; a
  // place written two different ones has none.
  struct Pointer {
    std::optional<int64_t> Address;
    bool InitializesOverflow = false;
  };
  std::map<int64_t, Pointer> Pointers;
  for (const MedBlock &Block : S.Func.Blocks)
    for (const MedOp &Op : Block.Ops) {
      if (Op.Opcode != NdOp::STORE || Op.NumInputs < 2 ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        continue;
      const auto At = entrySpDelta(S, Op.Inputs[0], 0);
      if (!At)
        continue;
      const MedVar &Value = Op.Inputs[1];
      if (storedConstant(S, Value) || Value.Size != S.TRI.PointerSize)
        continue;
      const auto Address = entrySpDelta(S, Value, 0);
      auto [It, Inserted] = Pointers.try_emplace(*At, Pointer{Address});
      if (!Inserted && It->second.Address != Address)
        It->second.Address.reset();
      It->second.InitializesOverflow |= Address == OverflowBase;
    }
  const std::set<int64_t> Candidates = x64VaStartWordStores(S, VaStartWord);
  std::optional<X64VaStartGeometry> Found;
  for (int64_t VaList : Candidates) {
    if (VaList > std::numeric_limits<int64_t>::max() - 16)
      continue;
    const auto Overflow = Pointers.find(VaList + 8);
    const auto SaveArea = Pointers.find(VaList + 16);
    if (Overflow == Pointers.end() || SaveArea == Pointers.end() ||
        !SaveArea->second.Address)
      continue;
    const int64_t Save = *SaveArea->second.Address;
    // A va_arg walk may advance overflow_arg_area after va_start. Only a
    // single candidate with the original initializer and a stable, separate
    // register area still identifies the register saves in that case.
    constexpr int64_t ListBytes = 2 * sizeof(uint32_t) + 2 * sizeof(uint64_t);
    if (Candidates.size() == 1 && !Overflow->second.Address &&
        Overflow->second.InitializesOverflow && VaList <= -ListBytes &&
        Save >= VaList + ListBytes &&
        Save <= -static_cast<int64_t>(limits::kX64VaFpOffsetMax))
      return X64VaStartGeometry{std::nullopt, Save};
    if (Overflow->second.Address != OverflowBase)
      continue;
    if (Found)
      return std::nullopt;
    Found = X64VaStartGeometry{VaList, Save};
  }
  return Found;
}

// In the frameless MSVC wrapper the only home for &arg2 is the
// outgoing fourth argument. Prove its use at the UCRT consumer before
// treating it as a va_list. An address passed to an arbitrary helper
// could just as well point to a fixed parameter.
static bool forwardsWin32List(const BinaryImage &Image, va_t Entry,
                              bool Stdout) {
  if (Image.Arch != Arch::X86 || Image.Bits != Bitness::Bits32 ||
      Image.Format != BinaryFormat::COFF || Image.IsRelocatable ||
      !Image.BytePatchRanges.empty() || Entry > UINT32_MAX)
    return false;
  auto Code = [&](va_t PC, unsigned Size) -> const uint8_t * {
    if (PC < Image.Base || PC > UINT32_MAX - Size ||
        !Image.hasExecutableCodeOwnerRange(PC, Size))
      return nullptr;
    auto *Owner = Image.getSegmentFor(PC);
    return Owner && !Owner->isWritable() ? Image.readVA(PC, Size) : nullptr;
  };
  auto Word = [](const uint8_t *P) {
    return llvm::support::endian::read32le(P);
  };
  auto Matches = [](const uint8_t *P, llvm::ArrayRef<uint8_t> Pattern) {
    return llvm::ArrayRef(P, Pattern.size()) == Pattern;
  };
  uint32_t Target;
  if (Stdout) {
    // &arg1, locale, format, then the result of __acrt_iob_func(1).
    const auto *W = Code(Entry, 32);
    if (!W ||
        !Matches(W, {0x8d, 0x44, 0x24, 8, 0x50, 0x6a, 0, 0xff, 0x74, 0x24, 12,
                     0x6a, 1, 0xff, 0x15}) ||
        !Matches(W + 19, {0x83, 0xc4, 4, 0x50, 0xe8}) ||
        !Matches(W + 28, {0x83, 0xc4, 16, 0xc3}))
      return false;
    const auto Slot = Word(W + 15);
    const auto *I = Image.findImportAt(Slot);
    if (!Slot || !I || I->IATAddr != Slot || I->IsDelayImport ||
        I->Name != "__acrt_iob_func" ||
        !coff_loader::isUCRTStdioProvider(I->Module))
      return false;
    Target = uint32_t(Entry) + 28 + Word(W + 24);
  } else {
    // lea eax,[esp+12] / push eax / push 0 / push format / push stream
    const auto *W = Code(Entry, 24);
    if (!W ||
        !Matches(W, {0x8d, 0x44, 0x24, 12, 0x50, 0x6a, 0, 0xff, 0x74, 0x24, 16,
                     0xff, 0x74, 0x24, 16, 0xe8}) ||
        !Matches(W + 20, {0x83, 0xc4, 16, 0xc3}))
      return false;
    Target = uint32_t(Entry) + 20 + Word(W + 16);
  }
  // Forward the four words unchanged after the two option words.
  const auto *H = Code(Target, 36);
  if (!H ||
      !Matches(H, {0xff, 0x74, 0x24, 16, 0xff, 0x74, 0x24, 16, 0xff, 0x74, 0x24,
                   16, 0xff, 0x74, 0x24, 16, 0xe8}) ||
      !Matches(H + 21, {0xff, 0x70, 4, 0xff, 0x30, 0xff, 0x15}) ||
      !Matches(H + 32, {0x83, 0xc4, 24, 0xc3}))
    return false;
  const auto *Get = Code(Target + 21 + Word(H + 17), 6);
  if (!Get || Get[0] != 0xb8 || Get[5] != 0xc3)
    return false;
  const auto Options = Word(Get + 1);
  const auto *Storage = Image.getSegmentFor(Options);
  if (!Options || !Storage || !Storage->isReadable() ||
      Storage->isExecutable() || Options - Storage->VA + 8 > Storage->Size)
    return false;
  const auto Slot = Word(H + 28);
  const auto *Import = Image.findImportAt(Slot);
  return Slot && Import && Import->IATAddr == Slot && !Import->IsDelayImport &&
         Import->Name == "__stdio_common_vfprintf" &&
         coff_loader::isUCRTStdioProvider(Import->Module);
}

bool win32PrintForwarder(const BinaryImage &Image, va_t Entry) {
  return forwardsWin32List(Image, Entry, /*Stdout=*/true);
}

/// The i386 stack va_list, homed and then reloaded, walked or forwarded.
bool hasI386VariadicPrologue(VariadicScan &S, const BinaryImage *Image) {
  const MedFunc &Func = S.Func;
  const TargetRegInfo &TRI = S.TRI;
  // i386 cdecl passes every argument (named and variadic) on the stack, so a
  // variadic prologue has no register save area.  va_start instead points a
  // va_list at the first unnamed argument -- entry_sp + PointerSize (return
  // address) + named-argument bytes, an entry-SP-positive pointer at least
  // two slots above entry SP -- and spills it to a home slot in the callee
  // frame; va_arg reloads that slot and walks it.  The tell-tale, robust
  // against
  // `&secondParam` (stored as an outgoing arg but never reloaded) and against
  // a plain incoming-stack-parameter read (loaded but never stored as a
  // pointer), is BOTH: an entry-SP-positive pointer (delta >= 2*PointerSize)
  // stored to a frame slot S, AND a reload from that same slot S.
  const int64_t MinPtrDelta = 2 * TRI.PointerSize;
  std::set<int64_t> HomeSlots;
  llvm::SmallVector<MedVar, 2> DirectSeeds;
  for (const auto &Blk : Func.Blocks)
    for (const auto &Op : Blk.Ops)
      if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default)
        if (auto VD = entrySpDelta(S, Op.Inputs[1], 0))
          if (*VD >= MinPtrDelta && *VD <= limits::kVariadicOverflowBaseMax &&
              TRI.PointerSize > 0 && (*VD % TRI.PointerSize) == 0)
            if (auto AD = entrySpDelta(S, Op.Inputs[0], 0)) {
              HomeSlots.insert(*AD);
              DirectSeeds.push_back(Op.Inputs[1]);
            }
  // Both the reload and direct-walk proofs require a homed incoming pointer.
  if (HomeSlots.empty())
    return false;
  for (const auto &Blk : Func.Blocks)
    for (const auto &Op : Blk.Ops)
      if (Op.Opcode == NdOp::LOAD && Op.NumInputs >= 1 &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default)
        if (auto AD = entrySpDelta(S, Op.Inputs[0], 0))
          if (HomeSlots.count(*AD))
            return true;

  if (Image && S.Format == BinaryFormat::COFF &&
      HomeSlots.count(-TRI.PointerSize) &&
      forwardsWin32List(*Image, Func.Entry, /*Stdout=*/false))
    return true;

  // At -O2 the va_list pointer can remain live in registers after its
  // mandatory home store, so va_arg walks it directly and never reloads the
  // home slot.  Follow that seed through PHIs, width-preserving views, and
  // constant pointer advances; a load through the resulting value proves the
  // stored entry-SP-positive pointer is an active va_arg walk.
  auto forwardsTransparent = [](const MedOp &Op, unsigned InputIdx) {
    if (InputIdx != 0)
      return false;
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
      return Op.NumInputs >= 1;
    case NdOp::SUBBYTES:
      return Op.NumInputs >= 2 && Op.Inputs[1].isConst() &&
             Op.Inputs[1].ConstVal == 0;
    default:
      return false;
    }
  };
  auto forwardsConstantAdvance = [](const MedOp &Op, unsigned InputIdx) {
    if (Op.NumInputs < 2)
      return false;
    if (Op.Opcode == NdOp::INT_ADD)
      return (InputIdx == 0 && Op.Inputs[1].isConst()) ||
             (InputIdx == 1 && Op.Inputs[0].isConst());
    return Op.Opcode == NdOp::INT_SUB && InputIdx == 0 &&
           Op.Inputs[1].isConst();
  };

  auto DirectWalkPtrs = computeForwardValueClosure(
      Func, DirectSeeds, [&](const MedOp &Op, unsigned InputIdx) {
        return forwardsTransparent(Op, InputIdx) ||
               forwardsConstantAdvance(Op, InputIdx);
      });
  llvm::SmallVector<MedVar, 4> AdvancedSeeds;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (forwardsConstantAdvance(Op, I) &&
            containsValue(DirectWalkPtrs, Op.Inputs[I])) {
          AdvancedSeeds.push_back(Op.Output);
          break;
        }
  if (AdvancedSeeds.empty())
    return false;
  auto AdvancedWalkPtrs =
      computeForwardValueClosure(Func, AdvancedSeeds, forwardsTransparent);

  for (const auto &Blk : Func.Blocks)
    for (const auto &Op : Blk.Ops)
      if (Op.Opcode == NdOp::LOAD && Op.NumInputs >= 1 &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
          containsValue(AdvancedWalkPtrs, Op.Inputs[0]))
        return true;
  return false;
}

} // namespace med_variadic_detail

bool med_calling_conv_detail::windowsPrintForwarder(const BinaryImage &Image,
                                                    va_t Entry) {
  if (!Entry || Image.IsRelocatable)
    return false;
  if (Image.Arch == Arch::X86)
    return med_variadic_detail::win32PrintForwarder(Image, Entry);
  return win64PrintForwarder(Image, Entry);
}

// A System V caller sets AL to the number of vector registers it passes a
// variadic function, which saves them to its register save area only when AL
// is not zero.  A function that takes every vector argument register as a
// parameter is passed all eight: AL is 8, and the area always holds them.
void bindX64VariadicVectorCount(MedFunc &Func, const TargetRegInfo &TRI,
                                uint8_t VectorRegisters) {
  for (MedBlock &Block : Func.Blocks)
    for (MedOp &Op : Block.Ops) {
      if (med_calling_conv_detail::isEntryLiveInCopy(Op, TRI.IntReturnReg))
        continue;
      for (uint8_t I = 0; I < Op.NumInputs; ++I) {
        MedVar &Input = Op.Inputs[I];
        if (Input.Kind == MedVar::Reg && Input.RegOff == TRI.IntReturnReg &&
            Input.Size == 1 && Input.SSAVer == 0)
          Input = MedVar::makeConst(VectorRegisters, 1);
      }
    }
}

} // namespace neverd

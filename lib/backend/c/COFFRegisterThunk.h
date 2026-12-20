//===- COFFRegisterThunk.h - Register tail transfers -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Project a complete COFF function whose only instruction transfers control
/// through an incoming register or its CFG dispatch slot. A regular C call
/// would change the return path and could overwrite the incoming target.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIB_BACKEND_C_COFFREGISTERTHUNK_H
#define NEVERD_LIB_BACKEND_C_COFFREGISTERTHUNK_H

#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/raw_ostream.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace neverd::c_stub {

struct COFFRegisterThunk {
  uint64_t Register;
  uint64_t Size;
  llvm::StringRef Assembly;
  llvm::StringRef TargetMacro;
  va_t DispatchSlot = 0;

  /// Return the same declarator for callers that precede the definition.
  std::string write(llvm::raw_ostream &OS, llvm::StringRef Name,
                    llvm::StringRef Result, llvm::StringRef Symbol,
                    llvm::StringRef SlotAddress) const {
    const std::string Declaration = Result.str() + " " + Name.str() + "(void)";
    if (!Symbol.empty())
      OS << "/* " << Symbol << " */\n";
    OS << "#if !defined(" << TargetMacro
       << ")\n"
          "#error \"register tail transfer requires the original "
          "architecture\"\n"
          "#endif\n"
          "__attribute__((naked)) "
       << Declaration
       << " {\n"
          "    __asm__(\""
       << Assembly << "\"";
    // An ordinary memory constraint may force a GOT load into RAX. Give
    // the assembler a link-time address and spell the RIP-relative access.
    if (DispatchSlot)
      OS << " : : \"i\"(" << SlotAddress << ") : \"memory\"";
    OS << ");\n}\n";
    return Declaration;
  }
};

/// Require an independent, exact runtime-function range. Padding, a symbol
/// name or the first bytes of a larger routine cannot establish the extent.
inline std::optional<COFFRegisterThunk>
coffRegisterThunk(const BinaryImage &Image, va_t Entry, Arch Architecture) {
  if (Image.Format != BinaryFormat::COFF || Image.Arch != Architecture ||
      Image.Bits != Bitness::Bits64 ||
      (Architecture != Arch::X64 && Architecture != Arch::AArch64))
    return std::nullopt;
  const auto *Frame = Image.ExceptionMetadata.findFunctionEntry(Entry);
  if (!Frame || Frame->Kind != RuntimeFunctionKind::Primary ||
      !Frame->describesUnwindOnly() || !Frame->FragmentRanges.empty() ||
      Frame->PrologueSize || Frame->FrameRegister || Frame->FrameOffset ||
      (Frame->FunctionEntry && Frame->FunctionEntry != Entry) ||
      !Image.isFunctionEntryCandidateAt(Entry))
    return std::nullopt;
  const auto Matches = [&](ExceptionEncoding Encoding,
                           llvm::ArrayRef<uint8_t> EncodingBytes) {
    if (Frame->Encoding != Encoding ||
        Frame->CodeRange.size() != EncodingBytes.size() ||
        !Image.isCodeRange(Entry, EncodingBytes.size()))
      return false;
    const auto *Data = Image.readVA(Entry, EncodingBytes.size());
    return Data && llvm::ArrayRef(Data, EncodingBytes.size()) == EncodingBytes;
  };
  if (Architecture == Arch::X64 && Frame->UnwindOperations.empty() &&
      Matches(ExceptionEncoding::X64UnwindV1, {0xff, 0xe0}))
    return COFFRegisterThunk{x86reg::RAX, Frame->CodeRange.size(), "jmpq *%rax",
                             "__x86_64__"};
  // FF /4 with RIP-relative addressing. The effective address must be
  // the dispatch slot itself, irrespective of its on-disk initializer.
  constexpr size_t IndirectSize = 2 + sizeof(int32_t);
  if (Architecture == Arch::X64 && Frame->UnwindOperations.empty() &&
      Frame->Encoding == ExceptionEncoding::X64UnwindV1 &&
      Frame->CodeRange.size() == IndirectSize &&
      Image.isCodeRange(Entry, IndirectSize)) {
    const auto *Data = Image.readVA(Entry, IndirectSize);
    if (!Data || Data[0] != 0xff || Data[1] != 0x25)
      return std::nullopt;
    const int32_t Disp = llvm::support::endian::read32le(Data + 2);
    const va_t Next = Frame->CodeRange.End;
    const va_t Slot = Next + Disp;
    if ((Slot < Next) != (Disp < 0) || !Slot || Slot % sizeof(uint64_t) ||
        !Image.hasRuntimeCallablePointerSlotAt(
            Slot, RuntimeCallablePointerSlotKind::GuardCFDispatch) ||
        !Image.isDataAddress(Slot) || !Image.readVA(Slot, sizeof(uint64_t)))
      return std::nullopt;
    return COFFRegisterThunk{x86reg::RAX, IndirectSize, "jmpq *%c0(%%rip)",
                             "__x86_64__", Slot};
  }
  if (Architecture == Arch::AArch64 && Frame->UnwindOperations.size() == 1 &&
      Frame->UnwindOperations.front().Kind == UnwindOperationKind::End &&
      Matches(ExceptionEncoding::ARM64Unpacked, {0x20, 0x01, 0x1f, 0xd6}))
    return COFFRegisterThunk{a64reg::X9, Frame->CodeRange.size(), "br x9",
                             "__aarch64__"};
  return std::nullopt;
}
} // namespace neverd::c_stub
#endif

//===- AArch64SVEContextRestore.cpp - Physical Q/P/FFR returns ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A full register-file restore returns values even in the callee-saved
/// vector registers. An ordinary C prologue/epilogue would undo those loads.
//===----------------------------------------------------------------------===//

#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/AArch64/AArch64SVEVector.h"
#include "neverd/ir/intrinsics/AArch64/AArch64WritebackMemory.h"
#include "neverd/ir/intrinsics/IntrinsicInstructionText.h"
#include "neverd/ir/med/AArch64/AArch64SVEState.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/StringRef.h"

namespace neverd {
namespace {

struct RegisterWrite {
  unsigned First;
  unsigned Count;
};

// A write to Vn also defines the upper bits of Zn. These two forms publish
// different low 128-bit values while both replace physical vector state.
RegisterWrite registerWrite(uint32_t Word) {
  if (isAArch64VectorSelfMoveWord(Word))
    return {Word & 31, 1};
  const auto Pair = aarch64WritebackMemoryInstruction(Word);
  if (Pair && Pair->isPair() && Pair->isLoad() && Pair->isVector() &&
      Pair->accessBytes() == aarch64_sve::kNeonStorageBytes &&
      Pair->secondDestination() == Pair->destination() + 1)
    return {Pair->destination(), 2};
  return {};
}

bool positionIndependentContextOperation(const DecodedInsn &I) {
  switch (I.Id) {
  case AARCH64_INS_AND:
  case AARCH64_INS_ORR:
  case AARCH64_INS_MRS:
  case AARCH64_INS_MSR:
  case AARCH64_INS_PFALSE:
    return true;
  case AARCH64_INS_LDR: {
    // A literal LDR would retain a dependency on the original code address.
    const auto &D = I.Raw->detail->aarch64;
    return D.op_count >= 2 && D.operands[1].type == AARCH64_OP_MEM;
  }
  default:
    return I.Raw->alias_id == AARCH64_INS_ALIAS_CMP ||
           I.Raw->alias_id == AARCH64_INS_ALIAS_BTI ||
           I.Raw->alias_id == AARCH64_INS_ALIAS_NOP;
  }
}

} // namespace

std::shared_ptr<const std::string>
recoverAArch64SVEContextRestore(const LowFunc &Low, const BinaryImage &Image,
                                va_t ReturnAddress,
                                std::optional<va_t> IsolatedUpperClears) {
  constexpr unsigned Width = sizeof(uint32_t);
  if (ReturnAddress < Low.Entry || ReturnAddress > InvalidVA - Width)
    return {};
  const va_t End = ReturnAddress + Width;
  const auto Size = End - Low.Entry;
  if (Size % Width || Size / Width != Low.DecodedInstructionCount)
    return {};
  const auto *Bytes = Image.readVA(Low.Entry, Size);
  if (!Bytes)
    return {};
  // A branch into the register-file writes would bypass part of the restore.
  // Require a contiguous sequence in a single basic block.
  std::optional<va_t> BankBegin = IsolatedUpperClears;
  va_t BankEnd = ReturnAddress - Width;
  for (const auto &Block : Low.Blocks) {
    if (BankBegin)
      break;
    if (Block.InstructionBoundaries.size() <
        aarch64_sve::kVectorRegisterCount / 2)
      continue;
    unsigned NextRegister = 0;
    va_t Begin = 0, NextAddress = 0;
    for (const auto &I : Block.InstructionBoundaries) {
      if (I.Size != Width || I.Address < Low.Entry || I.Address > ReturnAddress)
        return {};
      const auto Write =
          registerWrite(readLE<uint32_t>(Bytes + (I.Address - Low.Entry)));
      if (Write.First == 0) {
        NextRegister = 0;
        NextAddress = Begin = I.Address;
      }
      if (!Write.Count || Write.First != NextRegister ||
          I.Address != NextAddress) {
        NextRegister = 0;
        continue;
      }
      NextRegister += Write.Count;
      NextAddress += Width;
      if (NextRegister == aarch64_sve::kVectorRegisterCount) {
        BankBegin = Begin;
        BankEnd = NextAddress;
        break;
      }
    }
  }
  if (!BankBegin || hasRelocationProvenanceIn(Image, Low.Entry, End))
    return {};
  Decoder Decode;
  if (!Decode.init(Arch::AArch64))
    return {};
  std::string Assembly = ".arch_extension sve";
  for (va_t A = Low.Entry; A < End; A += Width) {
    const auto *At = Bytes + (A - Low.Entry);
    DecodedInsn I{};
    if (Decode.decodeOne(At, Width, A, I) != Width || !I.Raw)
      return {};
    const llvm::StringRef Mnemonic(I.Raw->mnemonic);
    std::string Operands = I.Raw->op_str;
    if (I.Id == AARCH64_INS_B) {
      // Re-encode an internal branch relative to its new instruction address.
      // No path may jump over any part of the register-file writes.
      const auto &D = I.Raw->detail->aarch64;
      if (D.op_count != 1 || D.operands[0].type != AARCH64_OP_IMM)
        return {};
      const auto Target = static_cast<va_t>(D.operands[0].imm);
      if (Target <= A || Target > ReturnAddress ||
          (A < *BankBegin && Target > *BankBegin))
        return {};
      Operands = ".+" + std::to_string(Target - A);
    } else if (A == ReturnAddress) {
      if (I.Id != AARCH64_INS_RET)
        return {};
    } else if (A + Width == ReturnAddress) {
      if (I.Id != AARCH64_INS_WRFFR)
        return {};
    } else if ((A < *BankBegin || A >= BankEnd) &&
               !positionIndependentContextOperation(I)) {
      return {};
    }
    Assembly += "\n";
    Assembly += Mnemonic.str();
    if (!Operands.empty())
      Assembly += " " + Operands;
  }
  return std::make_shared<const std::string>(std::move(Assembly));
}

} // namespace neverd

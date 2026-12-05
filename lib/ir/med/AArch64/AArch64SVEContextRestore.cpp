//===- AArch64SVEContextRestore.cpp - Physical Q/P/FFR returns ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A context helper reads or writes the physical vector bank, including
/// callee-saved registers that an ordinary C function may save and restore.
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

enum class BankTransfer { None, ClearUpper, QLoad, QStore, ZLoad, ZStore };

BankTransfer bankTransfer(uint32_t Word) {
  if (isAArch64VectorSelfMoveWord(Word))
    return BankTransfer::ClearUpper;
  if (aarch64SveTransferIsVector(Word) &&
      isAArch64SveRegisterTransferWord(Word))
    return aarch64SveTransferIsLoad(Word) ? BankTransfer::ZLoad
                                          : BankTransfer::ZStore;
  const auto Pair = aarch64WritebackMemoryOperation(Word);
  if (!Pair || !Pair->Pair || !Pair->Vector ||
      Pair->AccessBytes != aarch64_sve::kNeonStorageBytes ||
      ((Word >> kPairSecondShift) & 31) != (Word & 31) + 1)
    return BankTransfer::None;
  return Pair->Load ? BankTransfer::QLoad : BankTransfer::QStore;
}

bool positionIndependentContextOperation(const DecodedInsn &I) {
  switch (I.Id) {
  case AARCH64_INS_AND:
  case AARCH64_INS_ORR:
  case AARCH64_INS_MRS:
  case AARCH64_INS_MSR:
  case AARCH64_INS_PFALSE:
  case AARCH64_INS_RDFFR:
  case AARCH64_INS_WRFFR:
    return true;
  case AARCH64_INS_STR:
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

constexpr unsigned Width = sizeof(uint32_t);

std::shared_ptr<const std::string>
contextAssembly(const LowFunc &Low, const BinaryImage &Image,
                const uint8_t *Bytes, va_t End, va_t BankBegin, va_t BankEnd) {
  if (hasRelocationProvenanceIn(Image, Low.Entry, End))
    return {};
  const va_t ReturnAddress = End - Width;
  for (const auto &Block : Low.Blocks) {
    const auto &Bounds = Block.InstructionBoundaries;
    if (Bounds.empty() || Bounds.front().Address < Low.Entry ||
        Bounds.back().Address > ReturnAddress ||
        !Block.ExceptionalSuccs.empty() || !Block.ExceptionalPreds.empty())
      return {};
  }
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
    llvm::StringRef Operands(I.Raw->op_str);
    std::string Relative;
    if (I.Id == AARCH64_INS_B) {
      // Re-encode an internal branch relative to its new instruction address.
      // No path may jump over any part of the register-file writes.
      const auto &D = I.Raw->detail->aarch64;
      if (D.op_count != 1 || D.operands[0].type != AARCH64_OP_IMM)
        return {};
      const auto Target = static_cast<va_t>(D.operands[0].imm);
      if (Target <= A || Target > ReturnAddress ||
          (A < BankBegin && Target > BankBegin))
        return {};
      Relative = ".+" + std::to_string(Target - A);
      Operands = Relative;
    } else if (A != ReturnAddress && (A < BankBegin || A >= BankEnd) &&
               !positionIndependentContextOperation(I)) {
      return {};
    }
    Assembly += "\n";
    Assembly += Mnemonic;
    if (!Operands.empty()) {
      Assembly += ' ';
      Assembly += Operands;
    }
  }
  return std::make_shared<const std::string>(std::move(Assembly));
}

} // namespace

std::shared_ptr<const std::string>
recoverAArch64SVEContextRestore(const LowFunc &Low, const BinaryImage &Image,
                                std::optional<va_t> PredicateClearReturn,
                                std::optional<va_t> IsolatedUpperClears) {
  constexpr unsigned Registers = aarch64_sve::kVectorRegisterCount;
  constexpr unsigned Pairs = Registers / 2;
  if ((!IsolatedUpperClears && Low.DecodedInstructionCount <= Pairs) ||
      Low.DecodedInstructionCount < 2 || !Low.hasCompleteLiftCoverage() ||
      Low.AnalysisOnly ||
      Low.DecodedInstructionCount > (InvalidVA - Low.Entry) / Width)
    return {};
  const size_t Size = Low.DecodedInstructionCount * Width;
  const va_t End = Low.Entry + Size;
  const va_t Ret = End - Width;
  if (PredicateClearReturn && *PredicateClearReturn != Ret)
    return {};
  const auto *Body = Image.readVA(Low.Entry, Size);
  if (!Body || readLE<uint32_t>(Body + Size - Width) != kAArch64ContextReturnLR)
    return {};
  if (IsolatedUpperClears)
    return contextAssembly(Low, Image, Body, End, *IsolatedUpperClears,
                           Ret - Width);

  for (const LowBlock &Block : Low.Blocks) {
    const auto &Bounds = Block.InstructionBoundaries;
    if (Bounds.size() < Pairs)
      continue;
    const va_t Start = Bounds.front().Address;
    if (Start < Low.Entry || Start >= End ||
        Bounds.size() > (End - Start) / Width)
      continue;
    const auto *Bytes = Body + (Start - Low.Entry);
    unsigned NextRegister = 0, Base = 0;
    BankTransfer Kind = BankTransfer::None;
    va_t Begin = 0;
    for (size_t I = 0; I != Bounds.size(); ++I) {
      const va_t Address = Start + I * Width;
      if (Bounds[I].Address != Address || Bounds[I].Size != Width)
        return {};
      const uint32_t Word = readLE<uint32_t>(Bytes + I * Width);
      const auto Transfer = bankTransfer(Word);
      const unsigned Reg = Word & 31;
      const unsigned Rn = (Word >> 5) & 31;
      if (Reg == 0) {
        NextRegister = 0;
        Kind = Transfer;
        Base = Rn;
        Begin = Address;
      }
      // A terminal upper reset can mix self-moves with Q loads. A memory
      // context transfers one complete bank in one direction through one base.
      const bool Matches = PredicateClearReturn
                               ? Transfer == BankTransfer::ClearUpper ||
                                     Transfer == BankTransfer::QLoad
                               : Transfer != BankTransfer::None &&
                                     Transfer != BankTransfer::ClearUpper &&
                                     Transfer == Kind && Rn == Base && Rn != 31;
      if (!Matches || Reg != NextRegister) {
        NextRegister = 0;
        continue;
      }
      NextRegister +=
          Transfer == BankTransfer::QLoad || Transfer == BankTransfer::QStore
              ? 2
              : 1;
      if (NextRegister == Registers)
        return contextAssembly(Low, Image, Body, End, Begin, Address + Width);
    }
  }
  return {};
}

} // namespace neverd

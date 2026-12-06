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
#include "neverd/ir/intrinsics/AArch64/AArch64SVECount.h"
#include "neverd/ir/intrinsics/AArch64/AArch64SVEVector.h"
#include "neverd/ir/intrinsics/AArch64/AArch64WritebackMemory.h"
#include "neverd/ir/intrinsics/IntrinsicInstructionText.h"
#include "neverd/ir/med/AArch64/AArch64SVEState.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/support/AArch64Literal.h"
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

/// A C clobber of Z8..Z15 makes the compiler restore D8..D15 on return,
/// overwriting even a single newly loaded register. Use the original leaf
/// only when its complete body can move and it actually exposes physical state.
struct PhysicalLeaf {
  bool Transfer = false, LocalWrite = false, WritesFFR = false;

  bool accepts(const DecodedInsn &I, uint32_t Word) {
    if (isAArch64SveRegisterTransferWord(Word)) {
      Transfer = true;
      return true;
    }
    if (isAArch64VectorSelfMoveWord(Word)) {
      LocalWrite = true;
      return true;
    }
    if (const auto Count = aarch64_sve::decodeCount(Word)) {
      Transfer |= Count->usesPhysicalState();
      return true;
    }
    const auto &D = I.Raw->detail->aarch64;
    switch (I.Id) {
    case AARCH64_INS_PTRUE:
    case AARCH64_INS_PFALSE:
      LocalWrite = true;
      return true;
    case AARCH64_INS_LDR:
    case AARCH64_INS_STR:
    case AARCH64_INS_LDUR:
    case AARCH64_INS_STUR:
    case AARCH64_INS_LDP:
    case AARCH64_INS_STP:
    case AARCH64_INS_LDNP:
    case AARCH64_INS_STNP: {
      const unsigned Base =
          D.op_count >= 3 && D.operands[2].type == AARCH64_OP_MEM ? 2 : 1;
      if (D.op_count <= Base || D.operands[Base].type != AARCH64_OP_MEM)
        return false;
      // A fixed-width store consumes its source through the ordinary ABI.
      // A load can publish a new physical register at return.
      if (D.operands[Base].mem.base != AARCH64_REG_SP)
        for (unsigned N = 0; N != Base; ++N)
          Transfer |= D.operands[N].type == AARCH64_OP_REG &&
                      (D.operands[N].access & CS_AC_WRITE) &&
                      D.operands[N].reg >= AARCH64_REG_Q8 &&
                      D.operands[N].reg <= AARCH64_REG_Q31;
      return true;
    }
    case AARCH64_INS_ADD:
    case AARCH64_INS_SUB:
    case AARCH64_INS_AND:
    case AARCH64_INS_ORR:
    case AARCH64_INS_EOR:
    case AARCH64_INS_MOVZ:
    case AARCH64_INS_MOVK:
    case AARCH64_INS_MOVN:
    case AARCH64_INS_RDSVL:
    case AARCH64_INS_ADDSVL:
    case AARCH64_INS_ADDSPL:
    case AARCH64_INS_RDVL:
    case AARCH64_INS_ADDVL:
    case AARCH64_INS_ADDPL:
    case AARCH64_INS_CNTB:
    case AARCH64_INS_CNTH:
    case AARCH64_INS_CNTW:
    case AARCH64_INS_CNTD:
    case AARCH64_INS_RDFFR:
    case AARCH64_INS_SETFFR:
      return true;
    case AARCH64_INS_WRFFR:
      WritesFFR = true;
      return true;
    default:
      return I.Raw->alias_id == AARCH64_INS_ALIAS_BTI ||
             I.Raw->alias_id == AARCH64_INS_ALIAS_NOP ||
             I.Raw->alias_id == AARCH64_INS_ALIAS_CMP;
    }
  }
};

std::shared_ptr<const std::string>
contextAssembly(const LowFunc &Low, const BinaryImage &Image,
                const uint8_t *Bytes, va_t End, va_t BankBegin, va_t BankEnd,
                bool CheckLeaf = false) {
  const va_t ReturnAddress = End - Width;
  va_t Next = Low.Entry;
  for (const auto &Block : Low.Blocks) {
    const auto &Bounds = Block.InstructionBoundaries;
    if (Bounds.empty() || Bounds.front().Address < Low.Entry ||
        Bounds.back().Address > ReturnAddress ||
        !Block.ExceptionalSuccs.empty() || !Block.ExceptionalPreds.empty())
      return {};
    if (CheckLeaf)
      for (const auto &Bound : Bounds) {
        if (Bound.Address != Next || Bound.Size != Width || Next == End)
          return {};
        Next += Width;
      }
  }
  if (CheckLeaf && Next != End)
    return {};
  PhysicalLeaf Leaf;
  Decoder Decode;
  if (!Decode.init(Arch::AArch64))
    return {};
  std::string Assembly = ".arch_extension sve";
  for (va_t A = Low.Entry; A < End; A += Width) {
    const auto *At = Bytes + (A - Low.Entry);
    const auto Word = readLE<uint32_t>(At);
    // Capstone reports a literal LDR as a memory operand too. Moving its
    // original displacement would redirect the access into the new function.
    if (aarch64::decodeLiteralLoad(Word, A))
      return {};
    DecodedInsn I{};
    if (Decode.decodeOne(At, Width, A, I) != Width || !I.Raw)
      return {};
    if (I.Id == AARCH64_INS_RDSVL || I.Id == AARCH64_INS_ADDSVL ||
        I.Id == AARCH64_INS_ADDSPL)
      Assembly += "\n.arch_extension sme";
    if (I.Id == AARCH64_INS_PTRUE && aarch64_sve::isPtrueCounter(Word))
      Assembly += "\n.arch_extension sme2";
    if (I.Id == AARCH64_INS_CNTP) {
      const auto Count = aarch64_sve::decodeCount(Word);
      if (Count && Count->Form == aarch64_sve::CountForm::CounterPopulation)
        Assembly += "\n.arch_extension sme2";
    }
    const llvm::StringRef Mnemonic(I.Raw->mnemonic);
    llvm::StringRef Operands(I.Raw->op_str);
    std::string Relative;
    if (I.Id == AARCH64_INS_B ||
        (CheckLeaf && (I.Id == AARCH64_INS_CBZ || I.Id == AARCH64_INS_CBNZ ||
                       I.Id == AARCH64_INS_TBZ || I.Id == AARCH64_INS_TBNZ))) {
      const auto &D = I.Raw->detail->aarch64;
      if (!D.op_count || D.operands[D.op_count - 1].type != AARCH64_OP_IMM)
        return {};
      const auto Target = static_cast<va_t>(D.operands[D.op_count - 1].imm);
      if (Target < Low.Entry || Target > ReturnAddress ||
          (!CheckLeaf &&
           (Target <= A || (A < BankBegin && Target > BankBegin))))
        return {};
      // Keep register and bit operands of CBZ/TBZ and rebase only the target.
      if (D.op_count > 1)
        Relative = Operands.take_front(Operands.rfind(',') + 1).str() + " ";
      Relative += Target < A ? ".-" + std::to_string(A - Target)
                             : ".+" + std::to_string(Target - A);
      Operands = Relative;
    } else if (CheckLeaf) {
      if (Word != kAArch64ContextReturnLR && !Leaf.accepts(I, Word))
        return {};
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
  // The dedicated WRFFR-tail proof binds its source to the local clear.
  if ((CheckLeaf && !Leaf.Transfer && (!Leaf.LocalWrite || Leaf.WritesFFR)) ||
      hasRelocationProvenanceIn(Image, Low.Entry, End))
    return {};
  return std::make_shared<const std::string>(std::move(Assembly));
}

} // namespace

std::shared_ptr<const std::string>
recoverAArch64SVEContextRestore(const LowFunc &Low, const BinaryImage &Image,
                                std::optional<va_t> PredicateClearReturn,
                                std::optional<va_t> IsolatedUpperClears) {
  constexpr unsigned Registers = aarch64_sve::kVectorRegisterCount;
  constexpr unsigned Pairs = Registers / 2;
  if (Low.DecodedInstructionCount < 2 || !Low.hasCompleteLiftCoverage() ||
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
  if (!PredicateClearReturn)
    return contextAssembly(Low, Image, Body, End, Low.Entry, Ret,
                           /*CheckLeaf=*/true);
  return {};
}

} // namespace neverd

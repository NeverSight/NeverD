//===- AArch64SVEContextRestore.cpp - Physical register contexts ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A context helper exposes the physical register file at its interface.
/// An ordinary C prologue or epilogue can overwrite those registers.
//===----------------------------------------------------------------------===//

#include "neverd/decode/Decoder.h"
#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/AArch64/AArch64SMETransfer.h"
#include "neverd/ir/intrinsics/AArch64/AArch64SVECount.h"
#include "neverd/ir/intrinsics/AArch64/AArch64SVEVector.h"
#include "neverd/ir/intrinsics/AArch64/AArch64WritebackMemory.h"
#include "neverd/ir/intrinsics/IntrinsicInstructionText.h"
#include "neverd/ir/intrinsics/IntrinsicTermination.h"
#include "neverd/ir/low/AArch64LinuxAlternative.h"
#include "neverd/ir/med/AArch64/AArch64SVEState.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ISAEncoding.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/raw_ostream.h"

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

bool generalContextMemory(unsigned Id) {
  return Id == AARCH64_INS_LDR || Id == AARCH64_INS_STR ||
         Id == AARCH64_INS_LDP || Id == AARCH64_INS_STP ||
         Id == AARCH64_INS_LDUR || Id == AARCH64_INS_STUR;
}

bool generalContextOperation(const DecodedInsn &I, uint32_t Word) {
  if (generalContextMemory(I.Id))
    return !aarch64::decodeLiteralLoad(Word, I.Raw->address);
  switch (I.Id) {
  case AARCH64_INS_ADD:
  case AARCH64_INS_ADDS:
  case AARCH64_INS_AND:
  case AARCH64_INS_ANDS:
  case AARCH64_INS_BFM:
  case AARCH64_INS_DMB:
  case AARCH64_INS_DSB:
  case AARCH64_INS_ISB:
  case AARCH64_INS_LSR:
  case AARCH64_INS_MOVK:
  case AARCH64_INS_MOVN:
  case AARCH64_INS_MOVZ:
  case AARCH64_INS_MRS:
  case AARCH64_INS_MSR:
  case AARCH64_INS_ORR:
  case AARCH64_INS_SBFM:
  case AARCH64_INS_SUB:
  case AARCH64_INS_SUBS:
  case AARCH64_INS_UBFM:
    return true;
  default:
    return I.Raw->alias_id == AARCH64_INS_ALIAS_BTI ||
           I.Raw->alias_id == AARCH64_INS_ALIAS_NOP ||
           I.Raw->alias_id == AARCH64_INS_ALIAS_WFE ||
           I.Raw->alias_id == AARCH64_INS_ALIAS_WFI;
  }
}

uint32_t generalRegisterBit(aarch64_reg Reg) {
  if (Reg >= AARCH64_REG_X0 && Reg <= AARCH64_REG_X28)
    return 1u << (Reg - AARCH64_REG_X0);
  if (Reg >= AARCH64_REG_W0 && Reg <= AARCH64_REG_W30)
    return 1u << (Reg - AARCH64_REG_W0);
  if (Reg == AARCH64_REG_X29)
    return 1u << 29;
  if (Reg == AARCH64_REG_X30)
    return 1u << 30;
  return 0;
}

struct GeneralRegisterContext {
  uint32_t Saved = 0, Loaded = 0, Defined = 0, EntryStackCopies = 0;
  bool StackChanged = false, SavedStack = false, SwitchedStack = false;
  bool TransfersPlatform = false, SystemContext = false;

  void observe(const DecodedInsn &I, uint32_t Word) {
    const auto &D = I.Raw->detail->aarch64;
    const bool Memory = generalContextMemory(I.Id);
    const bool Load = I.Id == AARCH64_INS_LDR || I.Id == AARCH64_INS_LDP ||
                      I.Id == AARCH64_INS_LDUR;
    SystemContext |= I.Id == AARCH64_INS_MRS || I.Id == AARCH64_INS_MSR;
    uint32_t Writes = 0, Transferred = 0;
    bool WritesSP = false;
    for (const auto &Op : llvm::ArrayRef(D.operands, D.op_count)) {
      if (Op.type == AARCH64_OP_REG && (Op.access & CS_AC_WRITE)) {
        Writes |= generalRegisterBit(Op.reg);
        WritesSP |= Op.reg == AARCH64_REG_SP || Op.reg == AARCH64_REG_WSP;
      }
      if (Op.type == AARCH64_OP_MEM && I.Raw->detail->writeback) {
        Writes |= generalRegisterBit(Op.mem.base);
        WritesSP |= Op.mem.base == AARCH64_REG_SP;
      }
    }
    if (Memory) {
      const auto Base =
          I.Id == AARCH64_INS_STP || I.Id == AARCH64_INS_LDP ? 2u : 1u;
      if (D.operands[Base].type == AARCH64_OP_MEM &&
          D.operands[Base].mem.base != AARCH64_REG_SP) {
        for (unsigned N = 0; N != Base; ++N) {
          const auto &Op = D.operands[N];
          if (Op.type == AARCH64_OP_REG &&
              !(Op.reg >= AARCH64_REG_W0 && Op.reg <= AARCH64_REG_W30))
            Transferred |= generalRegisterBit(Op.reg);
        }
      }
      if (!Load) {
        Saved |= Transferred & ~Defined;
        SavedStack |= (Transferred & EntryStackCopies) != 0;
      }
      TransfersPlatform |=
          (Transferred & (1u << 18)) && (Load || !(Defined & (1u << 18)));
    }
    EntryStackCopies &= ~Writes;
    // MOV to or from SP is ADD Xd, Xn, #0, with register 31 denoting SP.
    if ((Word & 0xfffffc00u) == 0x91000000u) {
      const unsigned Dst = Word & 31, Src = (Word >> 5) & 31;
      if (Src == 31 && Dst != 31 && !StackChanged)
        EntryStackCopies |= 1u << Dst;
      if (Dst == 31 && Src != 31)
        SwitchedStack = (Loaded & (1u << Src)) != 0;
    } else if (WritesSP) {
      SwitchedStack = false;
    }
    if (I.Id == AARCH64_INS_BL) {
      // A direct call changes its link and may overwrite caller-saved scratch.
      Writes |= (1u << 30) | ((1u << 18) - 1);
      EntryStackCopies &= ~Writes;
    }
    Defined |= Writes;
    Loaded = (Loaded & ~Writes) | (Load ? Transferred : 0);
    StackChanged |= WritesSP;
  }

  bool hasGeneralBank() const {
    constexpr uint32_t CalleeAndLink = ((1u << 12) - 1) << 19;
    return (SavedStack && (Saved & CalleeAndLink) == CalleeAndLink) ||
           (SwitchedStack && (Loaded & CalleeAndLink) == CalleeAndLink);
  }
};

// SET and CPY pass partially completed operations in the registers and
// flags between three consecutive instructions. Even an NZCV read inserted
// after the prologue would separate the stages. Verify the register fields
// and options by requiring only the stage bits to change.
bool hasMOPSSequence(llvm::ArrayRef<uint8_t> Body) {
  for (size_t I = 0; I + 3 * Width <= Body.size(); I += Width) {
    const uint32_t Word = readLE<uint32_t>(&Body[I]);
    const bool Set = (Word & 0xfbe0cc00) == 0x19c00400;
    const bool Copy = (Word & 0xfbe00c00) == 0x19000400;
    if (!Set && !Copy)
      continue;
    const uint32_t Stage = Set ? 1u << 14 : 1u << 22;
    if (readLE<uint32_t>(&Body[I + Width]) == (Word | Stage) &&
        readLE<uint32_t>(&Body[I + 2 * Width]) == (Word | (Stage << 1)))
      return true;
  }
  return false;
}

std::optional<va_t> kernelPhysicalEntryEnd(const BinaryImage &Image, va_t Entry,
                                           AArch64LinuxRoutineABI ABI) {
  if (const auto *Kernel = Image.AArch64LinuxKernel.get())
    if (const auto It = Kernel->ColdContinuations.find(Entry);
        It != Kernel->ColdContinuations.end()) {
      const auto &Part = It->second;
      if (Image.hasBytePatchIn(Entry, Part.End - Entry) ||
          Image.hasBytePatchIn(Part.Owner, Part.OwnerSize))
        return std::nullopt;
      return Part.End;
    }
  const auto *Symbol = Image.functionNameSymbolAt(Entry);
  if (!Symbol || !Symbol->Size || Symbol->Size % Width ||
      Symbol->Size > InvalidVA - Entry || Image.functionHasBytePatch(Entry))
    return std::nullopt;
  const auto *Bytes = Image.readVA(Entry, Symbol->Size);
  if (!Bytes)
    return std::nullopt;
  if (aarch64LinuxMemoryRoutine(ABI)) {
    if (!hasMOPSSequence({Bytes, Symbol->Size}))
      return std::nullopt;
    // The first branch may be patched to fall through into the MOPS path.
    // Keep both arms and the original alternatives record in one asm block.
    return Entry + Symbol->Size;
  }
  // Some vector stubs only branch out or park here. In a flat image the
  // next symbol can be beyond instruction padding or another code region.
  const uint32_t First = readLE<uint32_t>(Bytes);
  if (branch::A64Branch.matches(First))
    if (const auto Target = branch::a64BranchTarget(First, Entry);
        Target && (*Target == Entry || *Target - Entry >= Symbol->Size))
      return Entry + Width;
  if (ABI == AArch64LinuxRoutineABI::ExceptionTrampoline) {
    // Kallsyms can extend the compat trampoline to the end of its page.
    // Keep the exception return and its speculation barrier, ending at
    // the zero padding after the executable sequence.
    bool Returns = false;
    for (uint64_t Offset = 0; Offset != Symbol->Size; Offset += Width) {
      const uint32_t Word = readLE<uint32_t>(Bytes + Offset);
      if (Returns && Word == 0)
        return Entry + Offset;
      Returns |= Word == 0xd69f03e0u; // ERET
    }
    if (!Returns)
      return std::nullopt;
  }
  if (ABI != AArch64LinuxRoutineABI::TailBranchContinuation)
    return Entry + Symbol->Size;
  // A fork or boot continuation can end at its tail branch before the next
  // kallsyms entry, with alternative storage or unlisted code in the gap.
  for (size_t I = 0; I != Symbol->Size; I += Width) {
    const uint32_t Word = readLE<uint32_t>(Bytes + I);
    // With text-only kallsyms neither the BUG table nor the start of
    // alternative storage is named. A direct call to a proved no-return
    // entry still bounds this continuation. Retain its BRK backstop.
    if (branch::A64BranchLink.matches(Word) && I + 2 * Width <= Symbol->Size &&
        readLE<uint32_t>(Bytes + I + Width) ==
            (0xd4200000u | (uint32_t(kAArch64LinuxBugBreakCode) << 5))) {
      const auto Target = branch::a64BranchTarget(Word, Entry + I);
      if (Target && Image.AArch64LinuxKernel &&
          !Image.functionHasBytePatch(*Target)) {
        const auto &ABIs = Image.AArch64LinuxKernel->RoutineABIs;
        if (const auto It = ABIs.find(*Target);
            It != ABIs.end() &&
            It->second == AArch64LinuxRoutineABI::NoReturnVoidFunction)
          return Entry + I + 2 * Width;
      }
    }
    if (branch::A64BranchRegister.matches(Word))
      return Entry + I + Width;
    if (!branch::A64Branch.matches(Word))
      continue;
    const auto Target = branch::a64BranchTarget(Word, Entry + I);
    if (Target && *Target - Entry >= Symbol->Size)
      return Entry + I + Width;
  }
  // A call into a non-returning boot routine can be followed by BUG().
  // The immediate alone cannot distinguish a resumable WARN() site.
  const va_t End = Entry + Symbol->Size;
  if (Image.AArch64LinuxKernel &&
      Image.AArch64LinuxKernel->isFatalBugAt(End - Width, Image))
    return End;
  return std::nullopt;
}

std::optional<uint64_t> contextOffset(va_t At, va_t Entry, va_t End,
                                      llvm::ArrayRef<va_t> Locations) {
  if (At - Entry >= End - Entry)
    return std::nullopt;
  if (Locations.empty())
    return At - Entry;
  const va_t Instruction = At & ~va_t(Width - 1);
  const auto Found = llvm::lower_bound(Locations, Instruction);
  if (Found == Locations.end() || *Found != Instruction)
    return std::nullopt;
  return (Found - Locations.begin()) * Width + At - Instruction;
}

bool writeContextBranch(llvm::raw_ostream &OS, const DecodedInsn &I, va_t At,
                        va_t Entry, va_t End, const BinaryImage &Image,
                        bool AllowExternal, llvm::StringRef EntryLabel = {},
                        llvm::ArrayRef<va_t> Locations = {}) {
  const auto &D = I.Raw->detail->aarch64;
  const auto Operands = llvm::StringRef(I.Raw->op_str);
  if (!D.op_count || D.operands[D.op_count - 1].type != AARCH64_OP_IMM)
    return false;
  const va_t Target = static_cast<va_t>(D.operands[D.op_count - 1].imm);
  OS << ' ';
  if (D.op_count > 1)
    OS << Operands.take_front(Operands.rfind(',') + 1) << ' ';
  if (const auto Offset = contextOffset(Target, Entry, End, Locations);
      Offset && *Offset % Width == 0) {
    if (!EntryLabel.empty())
      OS << EntryLabel << '+' << *Offset;
    else {
      const auto Source = *contextOffset(At, Entry, End, Locations);
      OS << (*Offset < Source ? ".-" : ".+")
         << (*Offset < Source ? Source - *Offset : *Offset - Source);
    }
    return true;
  }
  const auto *Segment = AllowExternal ? Image.getSegmentFor(Target) : nullptr;
  if (!Segment || !Segment->isExecutable())
    return false;
  OS << "__neverd_aarch64_code_" << llvm::format_hex_no_prefix(Target, 1);
  return true;
}

bool isContextDirectBranch(unsigned Id) {
  return Id == AARCH64_INS_B || Id == AARCH64_INS_BL || Id == AARCH64_INS_CBZ ||
         Id == AARCH64_INS_CBNZ || Id == AARCH64_INS_TBZ ||
         Id == AARCH64_INS_TBNZ;
}

bool writeContextAddress(llvm::raw_ostream &OS, const DecodedInsn &I,
                         uint32_t Word, va_t At, const BinaryImage &Image,
                         va_t Entry = 0, va_t End = 0,
                         llvm::ArrayRef<va_t> Locations = {},
                         bool BootContinuation = false) {
  const auto Target = aarch64::decodePCRelativeAddress(Word, At);
  // Early boot Images lack a BSS extent. An ADRP in a proved continuation
  // still names an exact page. Preserve it as an external assembler label
  // without making any bytes available for literal loads or folding.
  if (!Target ||
      (!Image.getSegmentFor(*Target) &&
       !(BootContinuation && I.Id == AARCH64_INS_ADRP) &&
       (!Image.AArch64LinuxKernel ||
        !Image.AArch64LinuxKernel->LinkerAddresses.contains(*Target))))
    return false;
  const llvm::StringRef Operands(I.Raw->op_str);
  OS << ' ' << Operands.take_front(Operands.find(',')) << ", ";
  if (I.Id == AARCH64_INS_ADR)
    if (const auto Offset = contextOffset(*Target, Entry, End, Locations)) {
      const auto Source = *contextOffset(At, Entry, End, Locations);
      OS << (*Offset < Source ? ".-" : ".+")
         << (*Offset < Source ? Source - *Offset : *Offset - Source);
      return true;
    }
  OS << (I.Id == AARCH64_INS_ADRP ? "__neverd_aarch64_page_"
                                  : "__neverd_aarch64_addr_")
     << llvm::format_hex_no_prefix(*Target, 1);
  return true;
}

/// A C clobber of Z8..Z15 makes the compiler restore D8..D15 on return,
/// overwriting even a single newly loaded register. Use the original leaf
/// only when its complete body can move and it actually exposes physical state.
struct PhysicalLeaf {
  bool Transfer = false, LocalWrite = false, WritesFFR = false;

  bool accepts(const DecodedInsn &I, uint32_t Word) {
    const AArch64SMETransfer SME{Word};
    if (isAArch64SveRegisterTransferWord(Word) || SME.array() || SME.table()) {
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

bool contextCoverage(const LowFunc &Low, va_t End, bool CheckLeaf) {
  const va_t ReturnAddress = End - Width;
  va_t Next = Low.Entry;
  for (const auto &Block : Low.Blocks) {
    const auto &Bounds = Block.InstructionBoundaries;
    if (Bounds.empty() || Bounds.front().Address < Low.Entry ||
        Bounds.back().Address > ReturnAddress ||
        !Block.ExceptionalSuccs.empty() || !Block.ExceptionalPreds.empty())
      return false;
    if (CheckLeaf)
      for (const auto &Bound : Bounds) {
        if (Bound.Address != Next || Bound.Size != Width || Next == End)
          return false;
        Next += Width;
      }
  }
  return !CheckLeaf || Next == End;
}

/// A complete bank copied through one base, or a conditional reset of
/// the upper Z bits. The predicate bank must be present too. This is
/// evidence for keeping the original instructions, not a C prototype.
struct KernelBank {
  BankTransfer Kind;
  va_t Begin, End, Predicates, AfterPredicates;

  bool allowsBranch(va_t At, va_t Target) const {
    if (Target <= At)
      return false;
    if (At < Begin) {
      // Only an optional upper reset may skip the vector bank. It
      // must resume exactly at the first predicate clear.
      return Target <= Begin || (Kind == BankTransfer::ClearUpper &&
                                 At + Width == Begin && Target == Predicates);
    }
    return At >= AfterPredicates || Target <= Predicates;
  }
};

std::optional<KernelBank> kernelBank(const uint8_t *Code, va_t Entry,
                                     size_t Count) {
  constexpr size_t Vectors = aarch64_sve::kVectorRegisterCount;
  constexpr size_t Predicates = aarch64_sve::kPredicateRegisterCount;
  const auto Word = [&](size_t N) {
    return readLE<uint32_t>(Code + N * Width);
  };
  size_t Start = 0;
  // A bank can follow BTI and a vector length update. Avoid searching
  // arbitrary scalar code. Each prefix instruction is checked again
  // when emitting the relocatable leaf.
  if (Word(Start) == aarch64::kBTI_C || Word(Start) == aarch64::kBTI_JC)
    ++Start;
  const auto Head = Word(Start);
  if (branch::A64CompareBranch.matches(Head) ||
      (Head & 0xff800000u) == 0xd2800000u) // MOVZ Xd, #imm
    ++Start;
  else if ((Head & 0xfff00000u) == 0xd5300000u) { // MRS
    while (Start < Count && bankTransfer(Word(Start)) == BankTransfer::None)
      ++Start;
  }
  if (Start >= Count)
    return {};
  const auto Kind = bankTransfer(Word(Start));
  const bool Clear = Kind == BankTransfer::ClearUpper;
  const bool Pairs = Kind == BankTransfer::QLoad;
  if (!Clear && !Pairs && Kind != BankTransfer::ZLoad &&
      Kind != BankTransfer::ZStore)
    return {};
  const size_t Stop = Start + (Pairs ? Vectors / 2 : Vectors);
  if (Stop + Predicates >= Count)
    return {};
  const auto Base = (Word(Start) >> 5) & 31;
  for (size_t I = Start; I != Stop; ++I) {
    const auto W = Word(I);
    if (bankTransfer(W) != Kind || (W & 31) != (I - Start) * (Pairs ? 2 : 1) ||
        (!Clear && (Base == 31 || ((W >> 5) & 31) != Base)))
      return {};
  }
  size_t At = Stop;
  if (Kind == BankTransfer::ZLoad) {
    // Optional restoration of FFR through P0. The subsequent full P
    // bank must overwrite the temporary on both paths.
    if (branch::A64CompareBranch.matches(Word(At))) {
      if (branch::a64ConditionalBranchDisplacement(Word(At)) != 3 * Width)
        return {};
      ++At;
    }
    if (aarch64_sve::wrffrPredicate(Word(At + 1)) == 0) {
      const auto W = Word(At);
      if (!isAArch64SveRegisterTransferWord(W) ||
          aarch64SveTransferIsVector(W) || !aarch64SveTransferIsLoad(W) ||
          (W & 15) != 0 || ((W >> 5) & 31) != Base)
        return {};
      At += 2;
    }
  } else if (Pairs) {
    // FPSR and FPCR can be set between Q31 and the predicate clear.
    while (At + Predicates < Count && !isAArch64PfalseWord(Word(At)))
      ++At;
  }
  if (At + Predicates >= Count)
    return {};
  const bool Reset = Clear || Pairs;
  for (unsigned I = 0; I != Predicates; ++I) {
    const auto W = Word(At + I);
    if ((W & 15) != I)
      return {};
    if (Reset ? !isAArch64PfalseWord(W)
              : !isAArch64SveRegisterTransferWord(W) ||
                    aarch64SveTransferIsVector(W) ||
                    aarch64SveTransferIsLoad(W) !=
                        (Kind == BankTransfer::ZLoad) ||
                    ((W >> 5) & 31) != Base)
      return {};
  }
  if (Reset) {
    // Only the immediately preceding clear bank can supply WRFFR.
    const size_t Tail = At + Predicates;
    if (aarch64_sve::wrffrPredicate(Word(Count - 2)) != 0 ||
        !(Tail == Count - 2 ||
          (Tail == Count - 3 && branch::A64TestBranch.matches(Word(Tail)) &&
           branch::a64ConditionalBranchDisplacement(Word(Tail)) == 2 * Width)))
      return {};
  }
  return KernelBank{Kind, Entry + Start * Width, Entry + Stop * Width,
                    Entry + At * Width, Entry + (At + Predicates) * Width};
}

std::shared_ptr<const std::string>
emitContextAssembly(va_t Entry, const BinaryImage &Image, const uint8_t *Bytes,
                    va_t End, va_t BankBegin, va_t BankEnd, bool CheckLeaf,
                    const KernelBank *Kernel = nullptr) {
  const va_t ReturnAddress = End - Width;
  GeneralRegisterContext Registers;
  PhysicalLeaf Leaf;
  Decoder Decode;
  if (!Decode.init(Arch::AArch64))
    return {};
  bool NeedsSME = false, NeedsSME2 = false;
  constexpr llvm::StringLiteral Prefix = ".arch_extension sve";
  std::string Assembly = Prefix.str();
  for (va_t A = Entry; A < End; A += Width) {
    const auto *At = Bytes + (A - Entry);
    const auto Word = readLE<uint32_t>(At);
    // Capstone reports a literal LDR as a memory operand too. Moving its
    // original displacement would redirect the access into the new function.
    if (aarch64::decodeLiteralLoad(Word, A))
      return {};
    DecodedInsn I{};
    if (Decode.decodeOne(At, Width, A, I) != Width || !I.Raw)
      return {};
    const AArch64SMETransfer SME{Word};
    if (SME.array() || I.Id == AARCH64_INS_RDSVL ||
        I.Id == AARCH64_INS_ADDSVL || I.Id == AARCH64_INS_ADDSPL)
      NeedsSME = true;
    if (SME.table() ||
        (I.Id == AARCH64_INS_PTRUE && aarch64_sve::isPtrueCounter(Word)))
      NeedsSME2 = true;
    if (I.Id == AARCH64_INS_CNTP) {
      const auto Count = aarch64_sve::decodeCount(Word);
      if (Count && Count->Form == aarch64_sve::CountForm::CounterPopulation)
        NeedsSME2 = true;
    }
    const llvm::StringRef Mnemonic(I.Raw->mnemonic);
    llvm::StringRef Operands(I.Raw->op_str);
    std::string Relative;
    if (I.Id == AARCH64_INS_B ||
        ((CheckLeaf || Kernel) &&
         (I.Id == AARCH64_INS_CBZ || I.Id == AARCH64_INS_CBNZ ||
          I.Id == AARCH64_INS_TBZ || I.Id == AARCH64_INS_TBNZ))) {
      const auto &D = I.Raw->detail->aarch64;
      if (!D.op_count || D.operands[D.op_count - 1].type != AARCH64_OP_IMM)
        return {};
      const auto Target = static_cast<va_t>(D.operands[D.op_count - 1].imm);
      if (Target < Entry || Target > ReturnAddress ||
          (Kernel ? !Kernel->allowsBranch(A, Target)
                  : !CheckLeaf &&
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
               !positionIndependentContextOperation(I) &&
               !(Kernel && I.Id == AARCH64_INS_MOVZ)) {
      return {};
    }
    if (Kernel) {
      Registers.observe(I, Word);
      if (Registers.StackChanged || (Registers.Defined & (1u << 30)))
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
      hasRelocationProvenanceIn(Image, Entry, End))
    return {};
  if (NeedsSME2 || NeedsSME)
    Assembly.insert(Prefix.size(), NeedsSME2 ? "\n.arch_extension sme2"
                                             : "\n.arch_extension sme");
  return std::make_shared<const std::string>(std::move(Assembly));
}

std::shared_ptr<const std::string>
contextAssembly(const LowFunc &Low, const BinaryImage &Image,
                const uint8_t *Bytes, va_t End, va_t BankBegin, va_t BankEnd,
                bool CheckLeaf = false) {
  if (!contextCoverage(Low, End, CheckLeaf))
    return {};
  return emitContextAssembly(Low.Entry, Image, Bytes, End, BankBegin, BankEnd,
                             CheckLeaf);
}

} // namespace

std::shared_ptr<const std::string>
recoverAArch64LinuxSVEBank(const BinaryImage &Image, va_t Entry,
                           size_t InstructionCount) {
  constexpr auto Minimum = aarch64_sve::kVectorRegisterCount / 2 +
                           aarch64_sve::kPredicateRegisterCount + 1;
  if (!Image.AArch64LinuxKernel || Image.Arch != Arch::AArch64 ||
      Entry % Width || InstructionCount < Minimum ||
      InstructionCount > (InvalidVA - Entry) / Width)
    return {};
  const size_t Size = InstructionCount * Width;
  const auto *Body = Image.readVA(Entry, Size);
  if (!Body || readLE<uint32_t>(Body + Size - Width) != kAArch64ContextReturnLR)
    return {};
  const auto Bank = kernelBank(Body, Entry, InstructionCount);
  if (!Bank || !Image.hasExecutableCodeOwnerRange(Entry, Size) ||
      Image.hasBytePatchIn(Entry, Size) ||
      Image.hasUnappliedCodeRelocation(Entry, Size))
    return {};
  const auto End = Entry + Size;
  if (auto It = Image.DataInCode.lower_bound(Entry);
      It != Image.DataInCode.end() && *It < End)
    return {};
  const auto Patches = aarch64LinuxPhysicalPatches(Image, Entry, End);
  if (!Patches || !Patches->empty() ||
      llvm::any_of(Image.AArch64LinuxKernel->JumpLabels, [&](const auto &L) {
        return L.Site >= Entry && L.Site < End;
      }))
    return {};
  return emitContextAssembly(Entry, Image, Body, End, Bank->Begin, Bank->End,
                             /*CheckLeaf=*/false, &*Bank);
}

// These helpers have a scalar interface in addition to the implicit physical
// state. asm/fpsimd.h has several incompatible declarations under each name.
// The ZCR update uses a vector length whereas the newer load tests a flag.
std::optional<SourceFunctionTypeHint>
linuxSVEBankSignature(const BinaryImage &Image, va_t Entry,
                      AArch64LinuxRoutineABI ABI) {
  if (!Image.AArch64LinuxKernel || !aarch64LinuxSVEContext(ABI) ||
      !Image.BytePatchRanges.empty())
    return std::nullopt;
  const auto *S = Image.functionNameSymbolAt(Entry);
  if (!S || S->Origin != NameOrigin::Stated || !S->IsFunc)
    return std::nullopt;
  // One BTI, at most six instructions to adjust ZCR, the Z and P banks,
  // up to six FFR operations, four FP status operations and RET. A guest
  // leaf can precede alignment padding, so its label may lack a size.
  constexpr size_t Limit = 1 + 6 + aarch64_sve::kVectorRegisterCount +
                           aarch64_sve::kPredicateRegisterCount + 6 + 4 + 1;
  size_t Count = 0;
  while (Count < Limit && (InvalidVA - Entry) / Width > Count) {
    const auto *At = Image.readVA(Entry + Count * Width, Width);
    if (!At)
      return std::nullopt;
    ++Count;
    if (readLE<uint32_t>(At) == kAArch64ContextReturnLR)
      break;
  }
  const auto Bytes = Count * Width;
  if ((S->Size && S->Size != Bytes) ||
      !Image.AArch64LinuxKernel->supportsTextLabel(Entry, S->Name, Bytes) ||
      !recoverAArch64LinuxSVEBank(Image, Entry, Count))
    return std::nullopt;

  const auto *Body = Image.readVA(Entry, Bytes);
  const auto Bank = kernelBank(Body, Entry, Count);
  if (!Bank)
    return std::nullopt;
  const auto Word = [&](va_t A) {
    return readLE<uint32_t>(Body + (A - Entry));
  };
  const va_t First =
      Entry + (Word(Entry) == aarch64::kBTI_C || Word(Entry) == aarch64::kBTI_JC
                   ? Width
                   : 0);
  const auto Return = Entry + Bytes - Width;
  const auto Tail = Bank->AfterPredicates;
  const auto Name = llvm::StringRef(S->Name);
  const auto Kind = Bank->Kind;
  const auto Flags = NdType::makeInt(4, true);
  const auto Length = NdType::makeInt(8, false);
  const auto Pointer = NdType::makePtr(NdType::makeVoid());
  const auto Status = NdType::makePtr(NdType::makeInt(4, false));
  SourceCallTypeHint Call;
  auto &Hint = Call.Signature;
  Hint.ReturnType = NdType::makeVoid();
  auto &Args = Hint.Parameters;
  const bool GuestSave =
      Name == "__sve_save_state" || Name == "__kvm_nvhe___sve_save_state";
  const bool GuestRestore =
      Name == "__sve_restore_state" || Name == "__kvm_nvhe___sve_restore_state";
  const bool Guest = GuestSave || GuestRestore;
  if (!Guest && ABI == AArch64LinuxRoutineABI::SVEGuestWithFFR)
    return std::nullopt;

  if (Kind == BankTransfer::ClearUpper) {
    if (Name != "sve_flush_live")
      return std::nullopt;
    const bool TestFFR = Tail + 2 * Width == Return;
    // CBZ Xn must skip exactly the vector clears. TBZ W0 tests bit zero.
    if (First != Bank->Begin) {
      if (First + Width != Bank->Begin ||
          branch::a64ConditionalBranchDisplacement(Word(First)) !=
              static_cast<int64_t>(Bank->Predicates - First) ||
          (Word(First) & 0xff00001f) != (0xb4000000u | unsigned(TestFFR)) ||
          (TestFFR && Word(Tail) != 0x36000040u))
        return std::nullopt;
      if (TestFFR)
        Args.push_back({"flush_ffr", NdType::makeInt(1, false)});
      Args.push_back({"vq_minus_1", Length});
    } else if (TestFFR)
      return std::nullopt;
  } else {
    if (((Word(Bank->Begin) >> 5) & 31) != 0)
      return std::nullopt;
    // MRS, mask the low bits, merge the requested length, then
    // update ZCR_EL1 on change. The two scratch registers must not
    // overwrite the incoming length or state pointers.
    const auto SetsLength = [&](unsigned LengthReg) {
      if (First + 6 * Width != Bank->Begin)
        return false;
      const unsigned Old = Word(First) & 31;
      const unsigned New = Word(First + Width) & 31;
      return Old > LengthReg && Old < 31 && New > LengthReg && New < 31 &&
             Old != New && Word(First) == (0xd5381200u | Old) &&
             Word(First + Width) == (0x9277d800u | Old << 5 | New) &&
             Word(First + 2 * Width) ==
                 (0xaa000000u | LengthReg << 16 | New << 5 | New) &&
             Word(First + 3 * Width) == (0xeb00001fu | Old << 16 | New << 5) &&
             Word(First + 4 * Width) == 0x54000040u &&
             Word(First + 5 * Width) == (0xd5181200u | New);
    };
    if (Kind == BankTransfer::QLoad) {
      if (Name != "sve_load_from_fpsimd_state" || !SetsLength(1) ||
          Tail + Width != Return || Bank->End + 7 * Width != Bank->Predicates)
        return std::nullopt;
      // The registers are paired in memory order. The last pair
      // advances X0 to the base of the final pair before FPSR/FPCR.
      uint64_t Offset = 0;
      for (auto A = Bank->Begin; A != Bank->End; A += Width) {
        const AArch64WritebackMemoryInstruction Pair{Word(A)};
        if (!Pair.preIndex() || Pair.displacement() != Offset ||
            Pair.hasWriteback() != (A + Width == Bank->End))
          return std::nullopt;
        Offset += Pair.totalAccessBytes();
      }
      const auto At = Bank->End;
      const auto Temp = Word(At) & 31;
      if (Temp == 0 || Temp == 31 || Word(At) != (0xb9402000u | Temp) ||
          Word(At + Width) != (0xd51b4420u | Temp) ||
          Word(At + 2 * Width) != (0xb9402400u | Temp) ||
          Word(At + 3 * Width) != 0xd53b4400u ||
          Word(At + 4 * Width) != (0xeb00001fu | Temp << 16) ||
          Word(At + 5 * Width) != 0x54000040u ||
          Word(At + 6 * Width) != (0xd51b4400u | Temp))
        return std::nullopt;
      Args = {{"state", Pointer}, {"vq_minus_1", Length}};
    } else {
      // X0 points at FFR. The 16 stored predicates occupy two
      // vector lengths immediately below FFR, above the 32 vectors.
      const auto Packed = [&](va_t Begin, va_t End, int FirstOffset) {
        for (va_t At = Begin; At != End; At += Width, ++FirstOffset)
          if (aarch64SveTransferMultiple(Word(At)) != FirstOffset)
            return false;
        return true;
      };
      if (!Packed(Bank->Begin, Bank->End, -34) ||
          !Packed(Bank->Predicates, Tail, -16))
        return std::nullopt;
      // FPSR and FPCR reside at consecutive words through X1.
      const bool Save = Kind == BankTransfer::ZStore;
      const va_t StatusAt = Return - 4 * Width;
      const auto StatusWord = [&](unsigned Index, uint32_t Reg) {
        const va_t Start = StatusAt + 2 * Index * Width;
        const auto Mem = Word(Start + (Save ? Width : 0));
        const auto Sys = Word(Start + (Save ? 0 : Width));
        const auto Temp = Mem & 31;
        return Temp > 1 && Temp < 31 &&
               Mem ==
                   ((Save ? 0xb9000020u : 0xb9400020u) | Index << 10 | Temp) &&
               Sys == ((Save ? 0xd5200000u : 0xd5000000u) | Reg | Temp);
      };
      if (StatusAt < Tail || !StatusWord(0, 0x1b4420u) ||
          !StatusWord(1, 0x1b4400u))
        return std::nullopt;
      Args = {{Guest ? "sve_pffr" : "state", Pointer},
              {Guest ? "fpsr" : "pfpsr", Status}};
      constexpr uint32_t SkipFFR = 0xb4000062u; // cbz x2, .+12
      if (Save) {
        const bool Optional = Tail + 6 * Width == StatusAt &&
                              Word(Tail) == SkipFFR &&
                              Word(Tail + Width) == 0x2519f000u &&
                              Word(Tail + 2 * Width) == 0x14000002u &&
                              Word(Tail + 3 * Width) == 0x2518e400u;
        const bool Fixed = Tail + 3 * Width == StatusAt &&
                           Word(Tail) == 0x2519f000u; // rdffr p0.b
        // Store FFR (or zero) through P0 and restore the saved P0.
        if (Word(StatusAt - 2 * Width) != 0xe5800000u ||
            Word(StatusAt - Width) != 0x85be0000u)
          return std::nullopt;
        if ((!GuestSave && Name != "sve_save_state") || (!Optional && !Fixed) ||
            (ABI == AArch64LinuxRoutineABI::SVEGuestWithFFR && !Optional))
          return std::nullopt;
        // Some guest helpers set X2 to one internally. Do not infer an
        // extra parameter from a test of this constant.
        if (Guest && Optional) {
          if (First + Width != Bank->Begin || Word(First) != 0xd2800022u)
            return std::nullopt;
        } else if (First != Bank->Begin)
          return std::nullopt;
        if (Guest ? ABI == AArch64LinuxRoutineABI::SVEGuestWithFFR : Optional)
          Args.push_back({"save_ffr", Flags});
      } else {
        if ((!GuestRestore && Name != "sve_load_state") || StatusAt != Tail)
          return std::nullopt;
        // Load FFR at [X0] into P0, then restore the full P bank.
        if (Word(Bank->Predicates - 2 * Width) != 0x85800000u ||
            aarch64_sve::wrffrPredicate(Word(Bank->Predicates - Width)) != 0)
          return std::nullopt;
        const bool Conditional = Bank->End + 3 * Width == Bank->Predicates &&
                                 Word(Bank->End) == SkipFFR;
        const bool Fixed = Bank->End + 2 * Width == Bank->Predicates;
        if (GuestRestore) {
          // Older leaves restore FFR unconditionally. The shared
          // conditional sequence sets X2 to one inside the guest wrapper.
          if (Conditional) {
            if (First + Width != Bank->Begin || Word(First) != 0xd2800022u)
              return std::nullopt;
          } else if (!Fixed || First != Bank->Begin ||
                     ABI == AArch64LinuxRoutineABI::SVEGuestWithFFR)
            return std::nullopt;
          if (ABI == AArch64LinuxRoutineABI::SVEGuestWithFFR)
            Args.push_back({"restore_ffr", Flags});
        } else if (Conditional && First == Bank->Begin)
          Args.push_back({"restore_ffr", Flags});
        else if (Fixed && SetsLength(2))
          Args.push_back({"vq_minus_1", Length});
        else
          return std::nullopt;
      }
    }
  }
  std::string Error;
  if (!assignAnalystCallABI(Call, Arch::AArch64, BinaryFormat::ELF, Error))
    return std::nullopt;
  return std::move(Hint);
}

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
  if (Image.AArch64LinuxKernel && contextCoverage(Low, End, true))
    if (auto Asm = recoverAArch64LinuxSVEBank(Image, Low.Entry,
                                              Low.DecodedInstructionCount))
      return Asm;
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

std::shared_ptr<const std::string> recoverAArch64GeneralRegisterContext(
    const LowFunc &Low, const BinaryImage &Image,
    std::optional<AArch64LinuxRoutineABI> EntryABI) {
  if (Low.AnalysisOnly)
    return {};
  llvm::SmallVector<va_t, 32> Locations;
  va_t End;
  // A kernel void(void) helper may inline ZA/ZT0 transfers around calls.
  // Keep the whole machine frame, not a C call assumed to preserve matrix
  // state. Kallsyms can include the next entry's CFI word in its bound.
  const bool Matrix = EntryABI == AArch64LinuxRoutineABI::VoidFunction;
  if (EntryABI && !Matrix) {
    const auto Exit = kernelPhysicalEntryEnd(Image, Low.Entry, *EntryABI);
    if (!Exit)
      return {};
    End = *Exit;
  } else {
    if (!Low.hasCompleteLiftCoverage() || !Low.DecodedInstructionCount ||
        Low.DecodedInstructionCount > (InvalidVA - Low.Entry) / Width)
      return {};
    va_t Next = Low.Entry;
    uint64_t Count = 0;
    for (const auto &Block : Low.Blocks) {
      if (!Block.ExceptionalSuccs.empty() || !Block.ExceptionalPreds.empty())
        return {};
      for (const auto &Bound : Block.InstructionBoundaries) {
        if (Bound.Size != Width || Bound.Address < Next ||
            Bound.Address > InvalidVA - Width)
          return {};
        if (Bound.Address != Next) {
          // A Linux exception path can skip another routine's bytes. The
          // preceding instruction must make the gap unreachable by falling
          // through. Calls into the gap will keep their external targets.
          if (!Image.AArch64LinuxKernel || !Count)
            return {};
          const auto *Previous = Image.readVA(Next - Width, Width);
          if (!Previous)
            return {};
          const uint32_t Word = readLE<uint32_t>(Previous);
          if (!isAArch64BlockEndWord(Word) ||
              ((Word & 0xffe0001fu) == 0xd4200000u &&
               isAArch64ResumableBreakCode((Word >> 5) & 0xffff)))
            return {};
          if (Locations.empty()) {
            Locations.reserve(Low.DecodedInstructionCount);
            for (va_t A = Low.Entry; A != Next; A += Width)
              Locations.push_back(A);
          }
        }
        if (!Locations.empty())
          Locations.push_back(Bound.Address);
        Next = Bound.Address + Width;
        ++Count;
      }
    }
    if (Count != Low.DecodedInstructionCount)
      return {};
    End = Next;
    if (Matrix) {
      const auto *Symbol = Image.functionNameSymbolAt(Low.Entry);
      if (!Symbol || End - Low.Entry > Symbol->Size || !Locations.empty() ||
          Image.functionHasBytePatch(Low.Entry))
        return {};
      // The physical writer reproduces alternatives, not static key records.
      const auto Jumps = aarch64LinuxJumpLabelsFrom(Image, Low.Entry);
      if (!Jumps.empty() && Jumps.front().Site < End)
        return {};
    }
  }
  const size_t Size = End - Low.Entry;
  const auto *Body = Image.readVA(Low.Entry, Size);
  if (!Body)
    return {};
  const uint32_t Last = readLE<uint32_t>(Body + Size - Width);
  // ERET exposes the physical SP, GPRs and exception state. A complete
  // Linux body ending there has no ordinary C epilogue.
  const bool ExceptionTail =
      !EntryABI && Image.AArch64LinuxKernel && Last == 0xd69f03e0u;
  const bool PhysicalABI = EntryABI || ExceptionTail;
  if ((!PhysicalABI && Last != kAArch64ContextReturnLR) ||
      (!Locations.empty() && !ExceptionTail))
    return {};
  GeneralRegisterContext Context;
  bool HasBranch = false, HasCall = false, FallsThrough = false;
  Decoder Decode;
  if (!Decode.init(Arch::AArch64))
    return {};
  std::string Assembly;
  llvm::raw_string_ostream OS(Assembly);
  const size_t Count = Locations.empty() ? Size / Width : Locations.size();
  for (size_t Index = 0; Index != Count; ++Index) {
    const va_t A =
        Locations.empty() ? Low.Entry + Index * Width : Locations[Index];
    const auto *At = Body + (A - Low.Entry);
    const uint32_t Word = readLE<uint32_t>(At);
    DecodedInsn I{};
    if (Decode.decodeOne(At, Width, A, I) != Width || !I.Raw)
      return {};
    if (ExceptionTail &&
        (I.Id == AARCH64_INS_RET || I.Id == AARCH64_INS_BR ||
         I.Id == AARCH64_INS_RETAA || I.Id == AARCH64_INS_RETAB))
      return {};
    const llvm::StringRef Operands(I.Raw->op_str);
    const auto Literal =
        PhysicalABI ? aarch64::decodeLiteralLoad(Word, A) : std::nullopt;
    if (isContextDirectBranch(I.Id)) {
      OS << I.Raw->mnemonic;
      const bool Call = I.Id == AARCH64_INS_BL;
      if (!writeContextBranch(OS, I, A, Low.Entry, End, Image,
                              Call || (EntryABI && !Matrix), {}, Locations))
        return {};
      HasCall |= Call;
      HasBranch |= !Call;
    } else if (I.Id == AARCH64_INS_ADRP ||
               (PhysicalABI && I.Id == AARCH64_INS_ADR)) {
      OS << I.Raw->mnemonic;
      if (!writeContextAddress(
              OS, I, Word, A, Image, Low.Entry, End, Locations,
              EntryABI == AArch64LinuxRoutineABI::TailBranchContinuation))
        return {};
    } else if (Literal) {
      if (!Image.readVA(Literal->Address, Literal->Width) ||
          contextOffset(Literal->Address, Low.Entry, End, Locations))
        return {};
      OS << I.Raw->mnemonic << ' ' << Operands.take_front(Operands.find(','))
         << ", __neverd_aarch64_addr_"
         << llvm::format_hex_no_prefix(Literal->Address, 1);
    } else {
      const bool KernelTransfer =
          PhysicalABI && (I.Id == AARCH64_INS_BLR || I.Id == AARCH64_INS_BR ||
                          I.Id == AARCH64_INS_RET || I.Id == AARCH64_INS_ERET ||
                          I.Id == AARCH64_INS_BRK);
      const bool ReplayMnemonic = Word == kAArch64ContextReturnLR ||
                                  KernelTransfer ||
                                  generalContextOperation(I, Word);
      if (!ReplayMnemonic) {
        // The physical entry owns decoded instructions even when the
        // ordinary lifting grammar has no C representation for them.
        if (!PhysicalABI || (Word & 0x3b000000u) == 0x18000000u ||
            aarch64::decodePCRelativeAddress(Word, A) ||
            branch::a64ConditionalBranchDisplacement(Word))
          return {};
      }
      // The assembler gates names of system registers on target extensions.
      // Keep the encoding alongside its decoded spelling.
      const AArch64SMETransfer SME{Word};
      if (!ReplayMnemonic || I.Id == AARCH64_INS_MRS ||
          I.Id == AARCH64_INS_MSR || isAArch64SveRegisterTransferWord(Word) ||
          SME.array() || SME.table())
        OS << ".inst " << llvm::format_hex(Word, 10) << " // ";
      OS << I.Raw->mnemonic;
      if (!Operands.empty())
        OS << ' ' << Operands;
    }
    if (!PhysicalABI)
      Context.observe(I, Word);
    FallsThrough =
        !branch::A64Branch.matches(Word) && I.Id != AARCH64_INS_BR &&
        I.Id != AARCH64_INS_RET && I.Id != AARCH64_INS_ERET &&
        I.Id != AARCH64_INS_ERETAA && I.Id != AARCH64_INS_ERETAB &&
        I.Id != AARCH64_INS_RETAA && I.Id != AARCH64_INS_RETAB &&
        !(I.Id == AARCH64_INS_BRK &&
          EntryABI == AArch64LinuxRoutineABI::TailBranchContinuation &&
          A + Width == End);
    if (A + Width != End)
      OS << '\n';
  }
  if (Matrix && FallsThrough)
    return {};
  const bool Platform = Context.TransfersPlatform && Context.SystemContext &&
                        !HasCall &&
                        (Image.AArch64LinuxKernel ||
                         getTargetRegInfo(Arch::AArch64)
                             .isPlatformRegister(a64reg::X18, Image.Format));
  if ((!PhysicalABI && !Platform && (HasBranch || !Context.hasGeneralBank())) ||
      hasRelocationProvenanceIn(Image, Low.Entry, End))
    return {};
  auto Patches = aarch64LinuxPhysicalPatches(Image, Low.Entry, End);
  if (!Patches)
    return {};
  if (!Locations.empty()) {
    auto Kept = Patches->begin();
    for (const auto &Patch : *Patches) {
      const va_t After = Patch.Site + Patch.Size;
      const auto First = llvm::lower_bound(Locations, Patch.Site);
      if (First == Locations.end() || *First >= After)
        continue;
      const auto Next = llvm::lower_bound(Locations, After);
      // The patch must cover a contiguous run of owned instructions.
      // A patched exit could fall into a gap, which has its own layout.
      if (*First != Patch.Site || (Next - First) * Width != Patch.Size ||
          (Next != Locations.end() && *Next != After))
        return {};
      *Kept++ = Patch;
    }
    Patches->erase(Kept, Patches->end());
  }
  const bool PatchesEnd = llvm::any_of(*Patches, [End](const auto &Patch) {
    return Patch.Site + Patch.Size == End;
  });
  // Named entry labels may share a continuation by falling through into
  // the next symbol. An alternative can make a terminal instruction fall
  // through too. The recompiled definition has its own layout.
  if ((FallsThrough &&
       EntryABI != AArch64LinuxRoutineABI::ExceptionTrampoline) ||
      PatchesEnd) {
    const auto *Segment = Image.getSegmentFor(End);
    if (!Segment || !Segment->isExecutable())
      return {};
    OS << "\nb __neverd_aarch64_code_" << llvm::format_hex_no_prefix(End, 1);
  }

  // The guest's SError window has two exceptional edges that are not
  // direct branches. Preserve the PC-relative KVM records in the same
  // assembly block so moving the entry also moves both fault targets.
  const AArch64LinuxKernelMetadata::GuestExitWindow *Guest = nullptr;
  if (EntryABI && Image.AArch64LinuxKernel)
    for (const auto &Window : Image.AArch64LinuxKernel->GuestExitWindows)
      if (Low.Entry <= Window.Start && Window.Start < End) {
        if (Window.End > End || Guest || !Locations.empty() ||
            Image.hasBytePatchIn(Window.StartRecord, 8) ||
            Image.hasBytePatchIn(Window.EndRecord, 8))
          return {};
        Guest = &Window;
      }
  if (Patches->empty() && !Guest)
    return std::make_shared<const std::string>(std::move(Assembly));

  std::string Patched, Label;
  llvm::raw_string_ostream Alt(Patched), LabelOS(Label);
  LabelOS << ".Lneverd_aarch64_" << llvm::format_hex_no_prefix(Low.Entry, 1);
  Alt << Label << ":\n" << Assembly << '\n';
  if (Guest) {
    Alt << ".pushsection __kvm_ex_table,\"a\"\n.balign 8\n";
    for (va_t PC : {Guest->Start, Guest->Start + Width})
      Alt << ".long " << Label << '+' << PC - Low.Entry << " - .\n.long "
          << Label << '+' << Guest->Fixup - Low.Entry << " - .\n";
    Alt << ".popsection\n";
  }
  for (const auto &Patch : *Patches) {
    if (!Patch.Callback) {
      const auto *Replacement = Image.readVA(Patch.Replacement, Patch.Size);
      Alt << ".subsection 1\n663:\n";
      for (unsigned Offset = 0; Offset != Patch.Size; Offset += Width) {
        const auto *Bytes = Replacement + Offset;
        const auto Word = readLE<uint32_t>(Bytes);
        const va_t At = Patch.Replacement + Offset;
        DecodedInsn I{};
        if (Decode.decodeOne(Bytes, Width, At, I) != Width || !I.Raw)
          return {};
        if (isContextDirectBranch(I.Id)) {
          const auto &D = I.Raw->detail->aarch64;
          if (!D.op_count || D.operands[D.op_count - 1].type != AARCH64_OP_IMM)
            return {};
          const auto Target = static_cast<va_t>(D.operands[D.op_count - 1].imm);
          // The kernel keeps branches within the replacement, including
          // branches to its end label, as offsets in the copied sequence.
          if (Target - Patch.Replacement <= Patch.Size) {
            Alt << ".inst " << llvm::format_hex(Word, 10);
          } else {
            Alt << I.Raw->mnemonic;
            if (!writeContextBranch(Alt, I, At, Low.Entry, End, Image, true,
                                    Label, Locations))
              return {};
          }
        } else if (I.Id == AARCH64_INS_ADRP) {
          Alt << I.Raw->mnemonic;
          if (!writeContextAddress(Alt, I, Word, At, Image))
            return {};
        } else {
          if ((Word & 0x3b000000u) == 0x18000000u ||
              aarch64::decodePCRelativeAddress(Word, At))
            return {};
          Alt << ".inst " << llvm::format_hex(Word, 10) << " // "
              << I.Raw->mnemonic;
          if (I.Raw->op_str[0])
            Alt << ' ' << I.Raw->op_str;
        }
        Alt << '\n';
      }
      Alt << ".previous\n";
    }
    Alt << ".pushsection .altinstructions,\"a\"\n.balign 4\n.long " << Label
        << '+' << *contextOffset(Patch.Site, Low.Entry, End, Locations)
        << " - .\n.long ";
    if (Patch.Callback)
      Alt << "__neverd_aarch64_code_"
          << llvm::format_hex_no_prefix(Patch.Replacement, 1);
    else
      Alt << "663b";
    Alt << " - .\n.hword " << Patch.Capability << "\n.byte "
        << unsigned(Patch.Size) << ", "
        << (Patch.Callback ? 0 : unsigned(Patch.Size)) << "\n.popsection\n";
  }
  Patched.pop_back();
  return std::make_shared<const std::string>(std::move(Patched));
}

} // namespace neverd

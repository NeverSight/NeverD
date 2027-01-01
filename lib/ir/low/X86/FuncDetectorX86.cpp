//===- FuncDetectorX86.cpp - x86 / x86-64 function-entry scanning ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// x86 and x86-64 scanners used by FuncDetector: direct CALL targets via a
/// lightweight decode walk, and VC6 / MSVC unsymbolized prologue recovery.
///
//===----------------------------------------------------------------------===//

#include "../FuncDetectorDetail.h"

#include "neverd/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/NoReturnLoadedTarget.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/COFF/COFFRegistrationEH.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/ProloguePatterns.h"
#include "neverd/support/X86AddressReference.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/Support/Win64EH.h"

#include <algorithm>
#include <capstone/x86.h>
#include <cassert>
#include <cstring>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace neverd {
namespace {

/// `push ebp; mov ebp, esp` (55 8B EC or 55 89 E5): the frame setup itself,
/// not just a push of EBP followed by some move.
bool isX86EbpFrameSetup(llvm::ArrayRef<uint8_t> Bytes) {
  return Bytes.size() >= 3 && Bytes[0] == 0x55 &&
         ((Bytes[1] == 0x8B && Bytes[2] == 0xEC) ||
          (Bytes[1] == 0x89 && Bytes[2] == 0xE5));
}

} // namespace

namespace func_detect_detail {

std::map<va_t, va_t> checkedUnwindTailTargetsX64(
    const BinaryImage &Img, const std::set<va_t> &Entries,
    const libc::NoReturnTargetIndex *Names, const Cancellation *Control) {
  std::map<va_t, va_t> Targets;
  if (Img.Arch != Arch::X64 || Img.Format != BinaryFormat::COFF ||
      Img.IsRelocatable)
    return Targets;

  for (const ExceptionFunction &F : Img.ExceptionMetadata.Functions) {
    checkCancellation(Control);
    if (F.Kind != RuntimeFunctionKind::Primary ||
        F.ParseStatus != ExceptionParseStatus::Complete ||
        (F.Encoding != ExceptionEncoding::X64UnwindV1 &&
         F.Encoding != ExceptionEncoding::X64UnwindV2) ||
        F.UnwindFlags || F.FrameRegister || !F.FragmentRanges.empty() ||
        !F.CodeRange.isValid() ||
        (F.FunctionEntry && F.FunctionEntry != F.CodeRange.Begin) ||
        F.UnwindOperations.size() != 1)
      continue;
    const auto &Allocation = F.UnwindOperations.front();
    if ((Allocation.Kind != UnwindOperationKind::AllocateSmall &&
         Allocation.Kind != UnwindOperationKind::AllocateLarge) ||
        !Allocation.StackOffset || Allocation.CodeOffset != F.PrologueSize)
      continue;

    const Segment *Seg = Img.getSegmentFor(F.CodeRange.Begin);
    const uint64_t Size = F.CodeRange.End - F.CodeRange.Begin;
    if (!Seg || F.CodeRange.Begin < Seg->VA)
      continue;
    const uint64_t Offset = F.CodeRange.Begin - Seg->VA;
    if (Offset >= Seg->Data.size() || Size > Seg->Data.size() - Offset)
      continue;
    const auto Bytes = llvm::ArrayRef(Seg->Data).slice(Offset, Size);
    // Canonical SUB/ADD RSP, imm8 or imm32 around a terminal JMP rel32.
    // Matching the complete frame first keeps the per-record check cheap.
    const size_t FrameSize = F.PrologueSize;
    if ((FrameSize != 4 && FrameSize != 7) ||
        Bytes.size() < 2 * FrameSize + 5 || Bytes[0] != 0x48 ||
        Bytes[1] != (FrameSize == 4 ? 0x83 : 0x81) || Bytes[2] != 0xec ||
        Bytes[Bytes.size() - 5] != 0xe9)
      continue;
    const int64_t StackSize = FrameSize == 4
                                  ? static_cast<int8_t>(Bytes[3])
                                  : readLE<int32_t>(Bytes.data() + 3);
    if (StackSize <= 0 || uint64_t(StackSize) != Allocation.StackOffset)
      continue;
    const size_t Restore = Bytes.size() - 5 - FrameSize;
    if (Bytes[Restore] != 0x48 || Bytes[Restore + 1] != Bytes[1] ||
        Bytes[Restore + 2] != 0xc4 ||
        !std::equal(Bytes.begin() + 3, Bytes.begin() + FrameSize,
                    Bytes.begin() + Restore + 3))
      continue;

    // Most frames return normally. Resolve ownership and entry membership
    // only after the cheap terminal/frame bytes identify a possible adapter.
    if (!Entries.count(F.CodeRange.Begin) ||
        F.CodeRange.End > codeIntervalAround(Img, F.CodeRange.Begin).Hi)
      continue;

    size_t Pos = FrameSize;
    for (int I = 0; Pos < Restore && I < limits::kMaxVerifyInsns; ++I) {
      checkCancellation(Control);
      // A direct ABI call returns with the same RSP and preserved registers.
      // A known non-returning call cannot supply a reachable tail transfer.
      if (Bytes[Pos] == 0xe8 && Restore - Pos >= 5) {
        const va_t Callee =
            F.CodeRange.Begin + Pos + 5 +
            static_cast<va_t>(readLE<int32_t>(Bytes.data() + Pos + 1));
        // Win64 requires 32 bytes of home space and a 16-byte-aligned call
        // stack; the incoming return address occupies eight bytes.
        if (StackSize < 32 || (StackSize + 8) % 16 || !Entries.count(Callee) ||
            libc::isNoReturnTarget(Img, Callee, Names))
          break;
        Pos += 5;
        continue;
      }
      // Only register-direct MOV r32/r64,r32/r64 into a Win64 volatile GPR.
      // Exact encodings exclude memory, SP/nonvolatile writes and prefixes
      // that change the contract. All other instructions leave this unproved.
      size_t Opcode = Pos;
      uint8_t Rex = 0;
      if ((Bytes[Opcode] & 0xf0) == 0x40)
        Rex = Bytes[Opcode++];
      if (Restore - Opcode < 2 ||
          (Bytes[Opcode] != 0x89 && Bytes[Opcode] != 0x8b) ||
          (Bytes[Opcode + 1] & 0xc0) != 0xc0)
        break;
      const uint8_t ModRM = Bytes[Opcode + 1];
      const unsigned Dst = Bytes[Opcode] == 0x89
                               ? (ModRM & 7) | ((Rex & 1) << 3)
                               : ((ModRM >> 3) & 7) | ((Rex & 4) << 1);
      if (Dst > 2 && (Dst < 8 || Dst > 11))
        break;
      Pos = Opcode + 2;
    }
    if (Pos != Restore)
      continue;
    const va_t Target =
        F.CodeRange.End +
        static_cast<va_t>(readLE<int32_t>(Bytes.data() + Bytes.size() - 4));
    if (!F.CodeRange.contains(Target))
      Targets.emplace(F.CodeRange.Begin, Target);
  }
  return Targets;
}

X86CallScan::X86CallScan(const BinaryImage &Img, Decoder &Dec,
                         const Segment &Seg, va_t Start, va_t End)
    : Img(Img), Dec(Dec), Seg(Seg), End(End),
      Known(codeIntervalAround(Img, Start)) {}

std::optional<CallScanStep> X86CallScan::readStep(va_t Cur) {
  const size_t Off = static_cast<size_t>(Cur - Seg.VA);
  if (Cur >= End || Off >= Seg.Data.size())
    return std::nullopt;
  const auto Bytes = llvm::ArrayRef(Seg.Data).slice(
      Off,
      static_cast<size_t>(std::min<va_t>(Seg.Data.size() - Off, End - Cur)));
  CallScanStep Step;
  Step.Addr = Cur;
  DecodedInsn DI;
  unsigned Id;
  unsigned Sz;
  if (Dec.detailEnabled() || Dec.textEnabled()) {
    Index = Count = 0;
  } else if (Index == Count || Next != Cur) {
    Count = Dec.classifyX86Prefix(Bytes, Cur, Instructions);
    Index = 0;
  }
  if (Index < Count) {
    const uint32_t Item = Instructions[Index++];
    Id = id(Item);
    Sz = length(Item);
  } else {
    // The physical decoder may stop at a prefixed fence or MPX form that
    // NeverD owns. Also use the ordinary path when text or detail is enabled.
    const int Size = Dec.decodeOneLight(Bytes.data(), Bytes.size(), Cur, DI);
    if (Size <= 0) {
      Step.Next = Cur + 1;
      return Step;
    }
    Sz = static_cast<unsigned>(Size);
    Id = DI.Id;
  }
  Step.Next = Cur + Sz;
  Next = Step.Next;
  // Only these instructions can contribute a target. Every decoded length
  // still determines the boundary of the next instruction in the sweep.
  if (!mayNameCode(Id))
    return Step;
  if (Known.Lo != Known.Hi && Cur >= Known.Hi)
    Known = codeIntervalAround(Img, Cur);
  if (!Known.contains(Cur, Sz) &&
      !Img.hasExecutableCodeOwnerRange(Cur, static_cast<uint64_t>(Sz)))
    return Step;
  const auto IsCode = [&](va_t Target) {
    return Known.contains(Target, 1) || Img.hasExecutableCodeOwnerAt(Target);
  };
  // Linked PE/ELF callbacks need not have unwind metadata or a prologue.
  // The size/id sweep already proves the instruction boundary. Its canonical
  // RIP-relative encoding supplies the target without a second decode.
  if (Id == X86_INS_LEA && Img.Arch == Arch::X64 &&
      (Img.Format == BinaryFormat::COFF || Img.Format == BinaryFormat::ELF) &&
      !Img.IsRelocatable) {
    const auto Instruction = Bytes.take_front(Sz);
    if (x86::isRipRelativeAddressInstruction(Instruction)) {
      const va_t Target =
          Step.Next +
          static_cast<va_t>(readLE<int32_t>(Instruction.data() +
                                            x86::kAddressDisplacementOffset));
      if (IsCode(Target))
        Step.CodeTarget = Target;
    }
    return Step;
  }
  if (Id != X86_INS_CALL)
    return Step;
  // With text disabled the decoder also omits x86 operand detail.
  const va_t Tgt = Dec.detailEnabled() && Dec.textEnabled()
                       ? Dec.directCallTarget(DI)
                       : Dec.directX86CallTarget(Bytes.take_front(Sz), Cur);
  if (Tgt != InvalidVA && IsCode(Tgt))
    Step.Target = Tgt;
  return Step;
}

void scanCodePointersX64(const BinaryImage &Img, Decoder &Dec,
                         std::set<va_t> &Out, const Cancellation *Control) {
  const bool KeptDetail = Dec.detailEnabled(), KeptText = Dec.textEnabled();
  Dec.setText(false);
  for (const Segment &Seg : Img.Segments) {
    func_detect_detail::checkCancellation(Control);
    if (!Seg.isExecutable() || Seg.Data.empty())
      continue;
    for (size_t Off = 0; Off < Seg.Data.size();) {
      func_detect_detail::checkCancellation(Control);
      const va_t Cur = Seg.VA + Off;
      const uint8_t *Bytes = Seg.Data.data() + Off;
      const size_t Remain = Seg.Data.size() - Off;
      DecodedInsn DI;
      Dec.setText(false);
      Dec.setDetail(false);
      const int Size = Dec.decodeOneLight(Bytes, Remain, Cur, DI);
      if (Size <= 0) {
        ++Off;
        continue;
      }
      Off += static_cast<size_t>(Size);
      // Only a lea's operand detail, which comes with text, says where it
      // points.
      if (DI.Id != X86_INS_LEA)
        continue;
      Dec.setText(true);
      Dec.setDetail(true);
      if (Dec.decodeOneLight(Bytes, Remain, Cur, DI) != Size || !DI.Raw ||
          !DI.Raw->detail)
        continue;
      const cs_x86 &X86 = DI.Raw->detail->x86;
      if (X86.op_count != 2 || X86.operands[1].type != X86_OP_MEM ||
          X86.operands[1].mem.base != X86_REG_RIP ||
          X86.operands[1].mem.index != X86_REG_INVALID)
        continue;
      const va_t Target = Cur + static_cast<va_t>(Size) +
                          static_cast<va_t>(X86.operands[1].mem.disp);
      const Segment *Owner = Img.getSegmentFor(Target);
      if (!Owner || !Img.hasExecutableCodeOwnerAt(Target))
        continue;
      const size_t At = static_cast<size_t>(Target - Owner->VA);
      if (At >= Owner->Data.size())
        continue;
      const uint8_t *Start = Owner->Data.data() + At;
      const size_t Left = Owner->Data.size() - At;
      const size_t Marker = x86BranchTargetMarkerLength(Start, Left);
      if (isPrologueAt(Start + Marker, Left - Marker, Img.Arch))
        Out.insert(Target);
    }
  }
  Dec.setDetail(KeptDetail);
  Dec.setText(KeptText);
}

bool isX86StackReload(const BinaryImage &Img, va_t Addr) {
  const uint8_t *Bytes = Img.readVA(Addr, 4);
  // mov r32, [esp+disp8]
  return Bytes && Bytes[0] == 0x8B && (Bytes[1] & 0xC7) == 0x44 &&
         Bytes[2] == 0x24;
}

void scanCodeAddressImmediatesX86(const BinaryImage &Img, Decoder &Dec,
                                  std::vector<std::pair<va_t, va_t>> &Out,
                                  std::vector<std::pair<va_t, va_t>> &FrameUses,
                                  const Cancellation *Control) {
  const auto &Fields = Img.CodeAddressRelocOperands;
  if (Fields.empty())
    return;
  const bool KeptDetail = Dec.detailEnabled(), KeptText = Dec.textEnabled();
  for (const Section &Sec : Img.Sections) {
    func_detect_detail::checkCancellation(Control);
    if (Sec.Size == 0 || !Sec.isExecutable() || !Img.isCodeAddress(Sec.VA))
      continue;
    const Segment *Seg = Img.getSegmentFor(Sec.VA);
    if (!Seg || Seg->Data.empty() || Sec.VA < Seg->VA ||
        Sec.VA - Seg->VA >= Seg->Data.size())
      continue;
    const va_t End =
        std::min<va_t>(Sec.VA + Sec.Size, Seg->VA + Seg->Data.size());
    auto Field = Fields.lower_bound(Sec.VA);
    for (va_t Cur = Sec.VA; Cur < End;) {
      func_detect_detail::checkCancellation(Control);
      while (Field != Fields.end() && Field->first < Cur)
        ++Field;
      const va_t NextField = Field == Fields.end() ? InvalidVA : Field->first;
      if (NextField >= End)
        break;
      const uint8_t *Bytes = Seg->Data.data() + (Cur - Seg->VA);
      const size_t Remain = static_cast<size_t>(End - Cur);
      DecodedInsn DI;
      Dec.setText(false);
      Dec.setDetail(false);
      const int Size = Dec.decodeOneLight(Bytes, Remain, Cur, DI);
      if (Size <= 0) {
        ++Cur;
        continue;
      }
      const va_t Next = Cur + static_cast<va_t>(Size);
      if (NextField < Next) {
        // Only operand detail, which comes with text, says which field of
        // the instruction is its immediate.
        Dec.setText(true);
        Dec.setDetail(true);
        if (Dec.decodeOneLight(Bytes, Remain, Cur, DI) == Size && DI.Raw &&
            DI.Raw->detail) {
          const cs_x86 &X86 = DI.Raw->detail->x86;
          const cs_x86_encoding &Encoding = X86.encoding;
          for (auto It = Field; It != Fields.end() && It->first < Next; ++It)
            if (Encoding.imm_size == 4 &&
                It->first == Cur + Encoding.imm_offset &&
                It->second.Width == 4 &&
                !It->second.PCRelativeFromInstructionEnd &&
                It->second.Kind == RelocatedAddressFieldKind::Generic) {
              const auto &Operand = It->second;
              const va_t Target =
                  normalizeCodeAddress(Operand.TargetVA, Img.Arch, Img.Mode);
              Out.emplace_back(Cur, Target);
              if (Encoding.imm_offset + sizeof(uint32_t) == Next - Cur &&
                  Operand.EncodedValue == Target &&
                  readLE<uint32_t>(Bytes + Encoding.imm_offset) == Target &&
                  isX86EscapingCodeImmediate(Img, Cur)) {
                const uint8_t *Start = Img.readVA(Target, 3);
                if (Start && isX86EbpFrameSetup({Start, 3}) &&
                    Img.relocatedTargetBelongsToOwner(Target,
                                                      Operand.TargetOwnerVA))
                  FrameUses.emplace_back(Cur, Target);
              }
            }
        }
      }
      Cur = Next;
    }
  }
  Dec.setDetail(KeptDetail);
  Dec.setText(KeptText);
}

static bool primaryX64Frame(const ExceptionFunction &F, va_t Entry) {
  return F.CodeRange.isValid() && F.Kind == RuntimeFunctionKind::Primary &&
         F.ParseStatus == ExceptionParseStatus::Complete &&
         (F.Encoding == ExceptionEncoding::X64UnwindV1 ||
          F.Encoding == ExceptionEncoding::X64UnwindV2) &&
         F.CodeRange.Begin == Entry &&
         (!F.FunctionEntry || F.FunctionEntry == Entry) &&
         F.FragmentRanges.empty();
}

static bool plainX64Frame(const ExceptionFunction &F) {
  return !F.UnwindFlags && F.Personality == ExceptionPersonality::None &&
         !F.PersonalityVA && !F.HandlerDataVA && !F.SEH;
}

static bool x64StackWord(const cs_x86 &X, const cs_x86_op &Op) {
  return Op.type == X86_OP_MEM && Op.size == sizeof(uint64_t) &&
         X.addr_size == sizeof(uint64_t) && Op.mem.segment == X86_REG_INVALID &&
         Op.mem.base == X86_REG_RSP && Op.mem.index == X86_REG_INVALID;
}

/// The sender's outgoing word must be beyond the register home area
/// and inside its allocation. Convert to the receiver's entry RSP.
static std::optional<int64_t>
stackArgumentAtEntry(const ExceptionFunction &F, va_t Insn, int64_t At,
                     const IntegerArgumentLayout &Args) {
  if (Insn - F.CodeRange.Begin < F.PrologueSize || !Args.SlotBytes ||
      At < Args.CallStackBase)
    return std::nullopt;
  const auto Displacement = At - Args.CallStackBase;
  if (Displacement % Args.SlotBytes ||
      Args.Registers.size() + Displacement / Args.SlotBytes >=
          limits::kMaxCallArgs)
    return std::nullopt;
  for (const auto &Op : F.UnwindOperations)
    if ((Op.Kind == UnwindOperationKind::AllocateSmall ||
         Op.Kind == UnwindOperationKind::AllocateLarge) &&
        Op.CodeOffset && Op.CodeOffset <= F.PrologueSize &&
        Op.StackOffset >= uint64_t(At) + Args.SlotBytes)
      return Args.EntryStackBase + Displacement;
  return std::nullopt;
}

/// Decode a complete instruction within one executable unwind range.
static bool decodeX64FrameInsn(const BinaryImage &Img, Decoder &Dec, va_t PC,
                               va_t End, DecodedInsn &DI) {
  const auto *Bytes = Img.readVA(PC, End - PC);
  return Bytes && Dec.decodeOneLight(Bytes, End - PC, PC, DI) > 0 && DI.Raw &&
         DI.Raw->detail && DI.Size && DI.Size <= End - PC &&
         Img.hasExecutableCodeOwnerRange(PC, DI.Size);
}

/// Advance from the receiver's entry RSP to the outgoing call area.
static bool consumeX64StackStep(const DecodedInsn &DI,
                                const UnwindOperation &Op, int64_t &Offset) {
  const auto &X = DI.Raw->detail->x86;
  const auto &Dst = X.operands[0];
  const auto &Src = X.operands[1];
  if (DI.Id == X86_INS_PUSH && X.op_count == 1 && Dst.type == X86_OP_REG &&
      Dst.size == sizeof(uint64_t) &&
      Op.Kind == UnwindOperationKind::PushNonVolatile &&
      x86reg::generalReg(Op.Register) == mapCapstoneReg(Dst.reg).Offset) {
    Offset += sizeof(uint64_t);
    return true;
  }
  if (DI.Id == X86_INS_SUB && X.op_count == 2 && Dst.type == X86_OP_REG &&
      Dst.reg == X86_REG_RSP && Src.type == X86_OP_IMM && Src.imm > 0 &&
      Src.imm <= limits::kMaxFrameSize &&
      (Op.Kind == UnwindOperationKind::AllocateSmall ||
       Op.Kind == UnwindOperationKind::AllocateLarge) &&
      Op.StackOffset == uint64_t(Src.imm)) {
    Offset += Src.imm;
    return true;
  }
  return false;
}

/// Verify the actual use at the receiving end. A word after the home area
/// could just as well hold a local. Match the prologue and follow the
/// incoming word, or its full register copies, to the first call.
static bool callsThroughStackWord(const BinaryImage &Img, Decoder &Dec,
                                  va_t Entry, int64_t Offset,
                                  const Cancellation *Control) {
  const auto *F = Img.ExceptionMetadata.findFunction(Entry);
  if (!F || !primaryX64Frame(*F, Entry) || !plainX64Frame(*F) ||
      F->FrameRegister || F->FrameOffset || !F->PrologueSize ||
      F->PrologueSize >= F->CodeRange.End - Entry)
    return false;

  auto Unwind = F->UnwindOperations.rbegin();
  llvm::SmallSet<uint64_t, 4> Copies;
  const auto InRegister = [&](const cs_x86_op &Op) {
    return Op.type == X86_OP_REG && Op.size == sizeof(uint64_t) &&
           Copies.count(mapCapstoneReg(Op.reg).Offset);
  };
  bool Tested = false;
  va_t Stop = F->CodeRange.End;
  va_t PC = Entry;
  for (int I = 0; PC < Stop && I < limits::kMaxVerifyInsns; ++I) {
    checkCancellation(Control);
    DecodedInsn DI;
    if (!decodeX64FrameInsn(Img, Dec, PC, Stop, DI))
      return false;
    const bool InPrologue = PC - Entry < F->PrologueSize;
    PC += DI.Size;
    if (InPrologue) {
      if (Unwind == F->UnwindOperations.rend() ||
          Unwind->CodeOffset != PC - Entry || PC - Entry > F->PrologueSize ||
          !consumeX64StackStep(DI, *Unwind, Offset))
        return false;
      ++Unwind;
      continue;
    }
    if (Unwind != F->UnwindOperations.rend())
      return false;

    const auto &X = DI.Raw->detail->x86;
    const auto &Dst = X.operands[0];
    const auto &Src = X.operands[1];
    const auto InSlot = [&](const cs_x86_op &Op) {
      return x64StackWord(X, Op) && Op.mem.disp == Offset;
    };
    // The caller supplies an actual code address. A test of the entire
    // pointer can skip the call only on the null path. Stop before the
    // two paths can meet, even if that clips the call instruction.
    if (Tested) {
      if (DI.Id != X86_INS_JE || X.op_count != 1 || Dst.type != X86_OP_IMM ||
          va_t(Dst.imm) <= PC || va_t(Dst.imm) >= Stop)
        return false;
      Stop = va_t(Dst.imm);
      Tested = false;
      continue;
    }
    if (DI.Id == X86_INS_TEST && Stop == F->CodeRange.End && X.op_count == 2 &&
        InRegister(Dst) && Src.type == X86_OP_REG && Dst.reg == Src.reg) {
      Tested = true;
      continue;
    }
    if (DI.Id == X86_INS_CALL)
      return X.op_count == 1 && (InSlot(Dst) || InRegister(Dst));
    if (DI.Id == X86_INS_NOP)
      continue;
    if (DI.Id != X86_INS_MOV || X.op_count != 2)
      return false;
    if (Dst.type == X86_OP_REG) {
      const auto Reg = mapCapstoneReg(Dst.reg);
      if (!x86reg::isGeneralRegOffset(Reg.Offset) || Reg.Offset == x86reg::RSP)
        return false;
      if (Reg.Size == sizeof(uint64_t) && (InSlot(Src) || InRegister(Src)))
        Copies.insert(Reg.Offset);
      else
        Copies.erase(Reg.Offset);
    } else if (!x64StackWord(X, Dst) ||
               (Dst.mem.disp > Offset - int64_t(sizeof(uint64_t)) &&
                Dst.mem.disp < Offset + int64_t(sizeof(uint64_t))))
      return false;
  }
  return false;
}

/// An exception scope can make a label reachable without a machine branch.
static bool stackCallbackOwner(const ExceptionFunction &F, va_t Target) {
  if (plainX64Frame(F))
    return true;
  constexpr auto HandlerFlags =
      llvm::Win64EH::UNW_ExceptionHandler | llvm::Win64EH::UNW_TerminateHandler;
  if (F.Personality != ExceptionPersonality::CSpecificHandler ||
      !F.PersonalityVA || !F.HandlerDataVA || !F.UnwindFlags ||
      (F.UnwindFlags & ~HandlerFlags) || !F.SEH || F.SEH->Scopes.empty())
    return false;
  return llvm::all_of(F.SEH->Scopes, [&](const SEHScopeRecord &S) {
    return S.ParseStatus == ExceptionParseStatus::Complete &&
           getSemanticSEHGuardedRange(S, Arch::X64, F.CodeRange) &&
           Target != S.FilterOrFinallyVA && Target != S.NormalizedFilterVA &&
           Target != S.HandlerVA && Target != S.ContinuationVA;
  });
}

bool passesX64CodeAddress(const BinaryImage &Img, Decoder &Dec, va_t Entry,
                          va_t Insn, va_t Target, const std::set<va_t> &Calls,
                          const Cancellation *Control) {
  if (Img.Arch != Arch::X64 || Img.Format != BinaryFormat::COFF ||
      Img.IsRelocatable)
    return false;
  const auto *F = Img.ExceptionMetadata.findFunction(Insn);
  if (!F || !primaryX64Frame(*F, Entry) || Target < F->CodeRange.End ||
      Img.ExceptionMetadata.findFunction(Target))
    return false;

  // Each walk stops at the first call or another address calculation.
  // This keeps the walks disjoint even in a large frame with many LEAs.
  const auto &TRI = getTargetRegInfo(Img.Arch);
  const auto Args = TRI.integerArgumentLayout(Img.Format);
  std::optional<int64_t> Slot;
  const bool Detail = Dec.detailEnabled(), Text = Dec.textEnabled();
  llvm::scope_exit Restore([&] {
    Dec.setDetail(Detail);
    Dec.setText(Text);
  });
  Dec.setText(true);
  Dec.setDetail(true);
  llvm::SmallSet<uint64_t, 4> Copies;
  for (va_t PC = Insn; PC < F->CodeRange.End;) {
    checkCancellation(Control);
    DecodedInsn DI;
    if (!decodeX64FrameInsn(Img, Dec, PC, F->CodeRange.End, DI))
      return false;
    const cs_x86 &X = DI.Raw->detail->x86;
    const bool First = PC == Insn;
    PC += DI.Size;
    if (!First && DI.Id == X86_INS_CALL) {
      const auto Callee = Dec.directCallTarget(DI);
      if (!Calls.count(Callee))
        return false;
      if (Slot)
        return callsThroughStackWord(Img, Dec, Callee, *Slot, Control) &&
               stackCallbackOwner(*F, Target);
      return plainX64Frame(*F) &&
             llvm::any_of(Args.Registers,
                          [&](uint64_t Reg) { return Copies.count(Reg); });
    }
    if (!First && DI.Id == X86_INS_NOP)
      continue;
    if (!First && !Slot && DI.Id == X86_INS_MOV && X.op_count == 2 &&
        x64StackWord(X, X.operands[0]) && X.operands[1].type == X86_OP_REG &&
        X.operands[1].size == TRI.PointerSize &&
        Copies.count(mapCapstoneReg(X.operands[1].reg).Offset)) {
      Slot = stackArgumentAtEntry(*F, Insn, X.operands[0].mem.disp, Args);
      if (!Slot)
        return false;
      continue;
    }
    if (X.op_count != 2 || X.operands[0].type != X86_OP_REG)
      return false;
    const auto Dst = mapCapstoneReg(X.operands[0].reg);
    if (!x86reg::isGeneralRegOffset(Dst.Offset) ||
        Dst.Offset == TRI.StackPointer)
      return false;
    if (First) {
      if (DI.Id != X86_INS_LEA || Dst.Size != TRI.PointerSize ||
          X.operands[1].type != X86_OP_MEM ||
          !x86::isRipRelativeAddressInstruction(
              llvm::ArrayRef(DI.Raw->bytes, DI.Size)) ||
          PC + static_cast<va_t>(X.operands[1].mem.disp) != Target)
        return false;
      Copies.insert(Dst.Offset);
      continue;
    }
    // Only exact register copies propagate the address. A write to the
    // 32-bit register kills it, even when the two operands name one GPR.
    const auto &Src = X.operands[1];
    if ((DI.Id != X86_INS_MOV && DI.Id != X86_INS_XOR) ||
        (Src.type != X86_OP_REG && Src.type != X86_OP_IMM) ||
        (Dst.Size != TRI.PointerSize && Dst.Size != sizeof(uint32_t)))
      return false;
    if (DI.Id == X86_INS_MOV && Dst.Size == TRI.PointerSize &&
        Src.type == X86_OP_REG && Src.size == TRI.PointerSize &&
        Copies.count(mapCapstoneReg(Src.reg).Offset))
      Copies.insert(Dst.Offset);
    else
      Copies.erase(Dst.Offset);
    if (Copies.empty() && !Slot)
      return false;
  }
  return false;
}

bool isX86EscapingCodeImmediate(const BinaryImage &Img, va_t Insn) {
  const uint8_t *Bytes = Img.readVA(Insn, 2);
  if (!Bytes)
    return false;
  return Bytes[0] == 0x68 || (Bytes[0] == 0xC7 && (Bytes[1] >> 6) != 3);
}

void scanSegmentCallsX86(const BinaryImage &Img, Decoder &Dec,
                         const Segment *Seg, va_t Start, va_t End,
                         std::set<va_t> &Out,
                         std::vector<std::pair<va_t, va_t>> &CodeAddresses,
                         const Cancellation *Control) {
  X86CallScan Scan(Img, Dec, *Seg, Start, End);
  Scan.sweep(Start, End, Control, [&](const CallScanStep &Step) {
    if (Step.Target != InvalidVA)
      Out.insert(Step.Target);
    if (Step.CodeTarget != InvalidVA)
      CodeAddresses.emplace_back(Step.Addr, Step.CodeTarget);
  });
}

} // namespace func_detect_detail

namespace {

bool isX86StrongFramePrologue(llvm::ArrayRef<uint8_t> Bytes) {
  if (Bytes.size() < 2)
    return false;
  // push ebp / mov ebp, esp  (55 8B EC or 55 89 E5)
  if (Bytes[0] == 0x55 && (Bytes[1] == 0x8B || Bytes[1] == 0x89))
    return true;
  // hotpatch: mov edi, edi; push ebp
  if (Bytes.size() >= 3 && Bytes[0] == 0x8B && Bytes[1] == 0xFF &&
      Bytes[2] == 0x55)
    return true;
  return false;
}

bool isX86StackAdjustPrologue(llvm::ArrayRef<uint8_t> Bytes) {
  return Bytes.size() >= 2 && Bytes[1] == 0xEC &&
         (Bytes[0] == 0x81 || Bytes[0] == 0x83);
}

bool isX86MsvcPrologue(llvm::ArrayRef<uint8_t> Bytes) {
  if (isX86StrongFramePrologue(Bytes) || isX86StackAdjustPrologue(Bytes))
    return true;
  if (Bytes.size() < 2)
    return false;
  // SEH: push -1; push handler
  if (Bytes[0] == 0x6A && Bytes[1] == 0xFF)
    return true;
  // Callee-saved push then another push or a mov (VC6 cdecl / thiscall).
  if (Bytes[0] == 0x51 || Bytes[0] == 0x53 || Bytes[0] == 0x56 ||
      Bytes[0] == 0x57) {
    const uint8_t Next = Bytes[1];
    if (Next == 0x51 || Next == 0x53 || Next == 0x55 || Next == 0x56 ||
        Next == 0x57 || Next == 0x8B)
      return true;
  }
  // mov r32, [esp+disp8]
  if (Bytes.size() >= 3 && Bytes[0] == 0x8B && Bytes[2] == 0x24)
    return true;
  // MSVC thiscall vtable-store thunk: mov dword ptr [ecx], imm32
  if (Bytes.size() >= 6 && Bytes[0] == 0xC7 && Bytes[1] == 0x01)
    return true;
  return false;
}

void considerX86Prologue(const BinaryImage &Img, Decoder &Dec,
                         const Segment &Seg, va_t Addr,
                         const std::vector<std::pair<va_t, va_t>> &Occupied,
                         std::set<va_t> &Out,
                         std::set<va_t> &UnsymbolizedX86Entries) {
  auto InteriorOfSizedSymbol = [&](va_t A) {
    auto It =
        std::upper_bound(Occupied.begin(), Occupied.end(), A,
                         [](va_t Needle, const std::pair<va_t, va_t> &Range) {
                           return Needle < Range.first;
                         });
    if (It == Occupied.begin())
      return false;
    --It;
    return A > It->first && A < It->second;
  };
  // The push after MSVC's hotpatch no-op is the second instruction of a
  // function that begins at the no-op, never an entry of its own.
  if (Addr >= Seg.VA + 2 &&
      isX86HotpatchEntryAt(Seg.Data.data(), Seg.Data.size(),
                           static_cast<size_t>(Addr - Seg.VA) - 2))
    Addr -= 2;
  if (InteriorOfSizedSymbol(Addr) || !Img.hasExecutableCodeOwnerAt(Addr))
    return;
  if (Addr < Seg.VA)
    return;
  const size_t Off = static_cast<size_t>(Addr - Seg.VA);
  if (Off >= Seg.Data.size())
    return;
  const size_t Remain = Seg.Data.size() - Off;
  DecodedInsn DI;
  const int Sz = Dec.decodeOneLight(Seg.Data.data() + Off, Remain, Addr, DI);
  if (Sz <= 0 || !DI.Raw)
    return;
  Out.insert(Addr);
  UnsymbolizedX86Entries.insert(Addr);
}

/// A branch taken only on a condition, whose fall-through also executes.
bool isX86ConditionalJump(unsigned Id) {
  switch (Id) {
  case X86_INS_JE:
  case X86_INS_JNE:
  case X86_INS_JA:
  case X86_INS_JAE:
  case X86_INS_JB:
  case X86_INS_JBE:
  case X86_INS_JG:
  case X86_INS_JGE:
  case X86_INS_JL:
  case X86_INS_JLE:
  case X86_INS_JS:
  case X86_INS_JNS:
  case X86_INS_JO:
  case X86_INS_JNO:
  case X86_INS_JP:
  case X86_INS_JNP:
  case X86_INS_JCXZ:
  case X86_INS_JECXZ:
  case X86_INS_JRCXZ:
  case X86_INS_LOOP:
  case X86_INS_LOOPE:
  case X86_INS_LOOPNE:
    return true;
  default:
    return false;
  }
}

} // namespace

void FuncDetector::scanX86UnsymbolizedEntries(const BinaryImage &Img,
                                              Decoder &Dec,
                                              std::set<va_t> &Out) {
  std::vector<std::pair<va_t, va_t>> Occupied;
  for (const Symbol &Sym : Img.Symbols) {
    func_detect_detail::checkCancellation(Cancellation);
    if (!Sym.IsFunc || Sym.Size == 0 || Sym.Size > InvalidVA - Sym.Addr)
      continue;
    Occupied.emplace_back(Sym.Addr, Sym.Addr + Sym.Size);
  }
  std::sort(Occupied.begin(), Occupied.end());

  // What a registration frame's flow runs through is its code, whatever a
  // boundary guess makes of its bytes.  Only frames a guess falls in pay for
  // it.
  std::map<va_t, const ExceptionFunction *> Frames;
  for (const ExceptionFunction &F : Img.ExceptionMetadata.Functions)
    if (F.Registration && F.CodeRange.isValid())
      Frames.emplace(F.CodeRange.Begin, &F);
  std::map<const ExceptionFunction *, std::set<va_t>> FrameBodies;
  auto InFrameBody = [&](va_t Addr) {
    auto It = Frames.upper_bound(Addr);
    if (It == Frames.begin())
      return false;
    --It;
    if (Addr == It->first || !It->second->ownsCode(Addr))
      return false;
    auto Body = FrameBodies.find(It->second);
    if (Body == FrameBodies.end())
      Body = FrameBodies
                 .emplace(It->second,
                          coff_loader::getX86RegistrationBodyInstructions(
                              Img, *It->second))
                 .first;
    return Body->second.count(Addr) != 0;
  };

  const bool PrevDetail = Dec.detailEnabled();
  Dec.setDetail(false);
  for (const Section &Sec : Img.Sections) {
    func_detect_detail::checkCancellation(Cancellation);
    if (Sec.Size < 4 || !Sec.isExecutable() || !Img.isCodeAddress(Sec.VA))
      continue;
    const Segment *Seg = Img.getSegmentFor(Sec.VA);
    if (!Seg || Seg->Data.empty() || Sec.VA < Seg->VA)
      continue;
    const va_t SecEnd = Sec.VA + Sec.Size;
    const llvm::ArrayRef<uint8_t> SecBytes(Seg->Data.data(), Seg->Data.size());

    auto At = [&](va_t Addr) {
      const size_t Off = static_cast<size_t>(Addr - Seg->VA);
      if (Off >= Seg->Data.size())
        return llvm::ArrayRef<uint8_t>();
      return llvm::ArrayRef<uint8_t>(Seg->Data.data() + Off,
                                     Seg->Data.size() - Off);
    };

    // 16-byte MSVC alignment: SEH, callee-saved pushes, vtable thunks, frames.
    va_t Aligned = (Sec.VA + 15u) & ~static_cast<va_t>(15u);
    for (; Aligned + 3 < SecEnd; Aligned += 16) {
      func_detect_detail::checkCancellation(Cancellation);
      if (!isX86MsvcPrologue(At(Aligned)) || InFrameBody(Aligned))
        continue;
      considerX86Prologue(Img, Dec, *Seg, Aligned, Occupied, Out,
                          UnsymbolizedX86Entries);
    }

    // Unaligned EBP frames: only visit 0x55 bytes instead of every address.
    const size_t DataN = static_cast<size_t>(std::min<va_t>(
        Seg->Data.size(), SecEnd > Seg->VA ? SecEnd - Seg->VA : 0));
    const uint8_t *Base = Seg->Data.data();
    const uint8_t *Cur = Base;
    const uint8_t *Limit = Base + DataN;
    while (Cur + 3 < Limit) {
      func_detect_detail::checkCancellation(Cancellation);
      const void *Hit =
          std::memchr(Cur, 0x55, static_cast<size_t>(Limit - Cur));
      if (!Hit)
        break;
      const size_t Off =
          static_cast<size_t>(static_cast<const uint8_t *>(Hit) - Base);
      const va_t Addr = Seg->VA + Off;
      Cur = static_cast<const uint8_t *>(Hit) + 1;
      if ((Addr & 15u) == 0)
        continue;
      if (!isX86EbpFrameSetup(At(Addr)) || InFrameBody(Addr))
        continue;
      considerX86Prologue(Img, Dec, *Seg, Addr, Occupied, Out,
                          UnsymbolizedX86Entries);
    }

    // Packed `sub esp` immediately after ret / int3 / nop.
    for (size_t Off = 1; Off + 3 < DataN; ++Off) {
      func_detect_detail::checkCancellation(Cancellation);
      if (!isX86FunctionEndBefore(SecBytes.data(), Off))
        continue;
      const va_t Addr = Seg->VA + Off;
      if ((Addr & 15u) == 0)
        continue;
      if (!isX86StackAdjustPrologue(At(Addr)) || InFrameBody(Addr))
        continue;
      considerX86Prologue(Img, Dec, *Seg, Addr, Occupied, Out,
                          UnsymbolizedX86Entries);
    }
  }
  Dec.setDetail(PrevDetail);
}

namespace {

/// How control reaches an address: falling into it or by a conditional
/// branch, falling into it right after a call, or only by a jump.
enum class X86Reach : uint8_t { Inside, AfterCall, Jump };

/// Whether the instruction at [\p Addr, \p Next) reads a table among the code:
/// one of its operands, which the loader records as naming data, names an
/// address in executable code.
bool readsX86TableAmongCode(const BinaryImage &Img, va_t Addr, va_t Next) {
  auto It = Img.DataAddressRelocOperands.lower_bound(Addr);
  return It != Img.DataAddressRelocOperands.end() && It->first < Next &&
         Img.hasExecutableCodeOwnerAt(It->second.TargetVA);
}

/// Walk the code a function at \p Entry reaches in [\p Entry, \p End):
/// falling through, by conditional and direct jumps, past calls that may
/// return, and into the \p Cases its tables among the code name.  \p Take
/// claims each address at most once, on a path that may continue through
/// it.  The walk never enters a callee.  Returns whether the code has an
/// indirect jump the walk cannot follow, through which a computed goto may
/// reach any of the function's labels. \p Record receives only complete
/// decoded spans, before the next call to \p Take.
template <typename TakeFn, typename RecordFn>
bool walkX86OwnCode(const BinaryImage &Img, Decoder &Dec, va_t Entry, va_t End,
                    llvm::ArrayRef<va_t> Cases, TakeFn Take, RecordFn Record,
                    const libc::NoReturnTargetIndex *Names,
                    const func_detect_detail::Cancellation *Control) {
  bool Computed = false;
  std::vector<std::pair<va_t, X86Reach>> Work{{Entry, X86Reach::Inside}};
  for (va_t Case : Cases)
    Work.emplace_back(Case, X86Reach::Inside);
  while (!Work.empty()) {
    func_detect_detail::checkCancellation(Control);
    const auto [Addr, How] = Work.back();
    Work.pop_back();
    if (Addr < Entry || Addr >= End)
      continue;
    const Segment *Seg = Img.getSegmentFor(Addr);
    if (!Seg || Addr < Seg->VA || Addr - Seg->VA >= Seg->Data.size())
      continue;
    const size_t Off = static_cast<size_t>(Addr - Seg->VA);
    const llvm::ArrayRef<uint8_t> Bytes(Seg->Data.data() + Off,
                                        Seg->Data.size() - Off);
    if (!Take(Addr, How, Bytes))
      continue;
    if (Img.DataInCode.count(Addr) || Img.CodePtrRelocSlots.count(Addr))
      continue;
    DecodedInsn DI;
    const int Size = Dec.decodeOneLight(Bytes.data(), Bytes.size(), Addr, DI);
    if (Size <= 0 || !DI.Raw || !DI.Raw->detail ||
        static_cast<va_t>(Size) > End - Addr ||
        !Img.hasExecutableCodeOwnerRange(Addr, Size))
      continue;
    const va_t Next = Addr + static_cast<va_t>(Size);
    const auto Data = Img.DataInCode.lower_bound(Addr);
    const auto Slot = Img.CodePtrRelocSlots.lower_bound(Addr);
    if ((Data != Img.DataInCode.end() && *Data < Next) ||
        (Slot != Img.CodePtrRelocSlots.end() && *Slot < Next) ||
        (Slot != Img.CodePtrRelocSlots.begin() &&
         Addr - *std::prev(Slot) < Img.getPointerSize()))
      continue;
    Record(Addr, Next);
    const cs_x86 &X86 = DI.Raw->detail->x86;
    const bool Direct = X86.op_count >= 1 && X86.operands[0].type == X86_OP_IMM;
    const va_t Target =
        Direct ? static_cast<va_t>(X86.operands[0].imm) : InvalidVA;
    // `jmp [slot]` and `call [slot]` name the import the loader binds there.
    const bool ThroughSlot = !Direct && X86.op_count >= 1 &&
                             X86.operands[0].type == X86_OP_MEM &&
                             X86.operands[0].mem.base == X86_REG_INVALID &&
                             X86.operands[0].mem.index == X86_REG_INVALID;
    if (DI.Id == X86_INS_JMP) {
      if (Direct)
        Work.emplace_back(Target, X86Reach::Jump);
      else if (!ThroughSlot && !readsX86TableAmongCode(Img, Addr, Next))
        Computed = true;
      continue;
    }
    if (DI.Id == X86_INS_CALL) {
      va_t Callee = Target;
      if (ThroughSlot)
        Callee =
            static_cast<va_t>(static_cast<uint32_t>(X86.operands[0].mem.disp));
      if (Callee == InvalidVA ||
          !(ThroughSlot ? libc::isNoReturnLoadedTarget(Img, Callee, Names)
                        : libc::isNoReturnTarget(Img, Callee, Names)))
        Work.emplace_back(Next, X86Reach::AfterCall);
      continue;
    }
    if (Dec.isFunctionTerminator(DI))
      continue;
    if (Direct && isX86ConditionalJump(DI.Id))
      Work.emplace_back(Target, X86Reach::Inside);
    Work.emplace_back(Next, X86Reach::Inside);
  }
  return Computed;
}

} // namespace

std::set<va_t> FuncDetector::rejectX86InteriorEntries(
    const BinaryImage &Img, Decoder &Dec, llvm::ArrayRef<va_t> Evidenced,
    const std::set<va_t> &Guessed,
    const std::vector<std::pair<va_t, va_t>> &TableCases,
    const libc::NoReturnTargetIndex *Names) {
  if (Evidenced.empty())
    return {};
  assert(std::is_sorted(Evidenced.begin(), Evidenced.end()));
  std::set<va_t> Candidates;
  const auto Consider = [&](va_t Addr) {
    if (!std::binary_search(Evidenced.begin(), Evidenced.end(), Addr) &&
        Entries.count(Addr))
      Candidates.insert(Addr);
  };
  for (va_t Addr : UnsymbolizedX86Entries)
    Consider(Addr);
  for (va_t Addr : Guessed)
    Consider(Addr);
  if (Candidates.empty())
    return {};

  // An entry with other evidence owns the code up to the next one.
  auto ownerOf = [&](va_t Addr) -> std::optional<std::pair<va_t, va_t>> {
    const auto Next =
        std::upper_bound(Evidenced.begin(), Evidenced.end(), Addr);
    if (Next == Evidenced.begin())
      return std::nullopt;
    return std::make_pair(*std::prev(Next),
                          Next == Evidenced.end() ? InvalidVA : *Next);
  };
  // A pointer table among an owner's code names that owner's cases.
  std::map<va_t, std::vector<va_t>> Cases;
  for (const auto &[Slot, Target] : TableCases)
    if (const auto Owner = ownerOf(Slot);
        Owner && Target > Owner->first && Target < Owner->second)
      Cases[Owner->first].push_back(Target);
  std::set<va_t> Owners;
  for (va_t Addr : Candidates)
    if (const auto Owner = ownerOf(Addr))
      Owners.insert(Owner->first);

  std::set<va_t> Interior;
  const bool KeptDetail = Dec.detailEnabled(), KeptText = Dec.textEnabled();
  Dec.setText(true);
  Dec.setDetail(true);
  for (va_t Owner : Owners) {
    func_detect_detail::checkCancellation(Cancellation);
    const auto It = Cases.find(Owner);
    // A target stopped at by a jump is reached, but another path may
    // still fall through to it. A failed decode is visited without a span.
    struct Point {
      bool Visited = false;
      va_t End = 0;
    };
    std::map<va_t, Point> Reached;
    Point *Current = nullptr;
    const bool Computed = walkX86OwnCode(
        Img, Dec, Owner, ownerOf(Owner)->second,
        It == Cases.end() ? llvm::ArrayRef<va_t>()
                          : llvm::ArrayRef<va_t>(It->second),
        [&](va_t Addr, X86Reach How, llvm::ArrayRef<uint8_t> Bytes) {
          Current = &Reached[Addr];
          if (Current->Visited)
            return false;
          if (Addr != Owner && Candidates.count(Addr)) {
            // Only a jump can be a tail call, and a frame prologue right after
            // a call can follow one that does not return. In x64, preserve
            // every guess after a call: the x86 frame pattern proves nothing
            // about its callee's return behavior.
            if (How == X86Reach::Jump ||
                (How == X86Reach::AfterCall &&
                 (Img.Arch == Arch::X64 || isX86StrongFramePrologue(Bytes))))
              return false;
            Interior.insert(Addr);
          }
          Current->Visited = true;
          return true;
        },
        [&](va_t, va_t Next) { Current->End = Next; }, Names, Cancellation);
    // An unresolved computed transfer may enter an overlapping instruction
    // stream that the walk has not observed.
    if (Computed)
      continue;
    // Prologue and padding scans can also start in an instruction's operand.
    // Reject such guesses only when this owner's reachable decoding is
    // unambiguous. A jump into the operand, including one Take stopped at,
    // or any overlapping decode prevents that span from disproving an entry.
    va_t PreviousEnd = 0;
    // Accepted spans never overlap and arrive in address order. Advance
    // one cursor over the owner's candidates rather than searching per span.
    auto Candidate = Candidates.upper_bound(Owner);
    for (auto At = Reached.begin(); At != Reached.end(); ++At) {
      func_detect_detail::checkCancellation(Cancellation);
      const va_t Next = At->second.End;
      if (!Next)
        continue;
      const va_t Addr = At->first;
      const bool OverlapsBefore = PreviousEnd > Addr;
      PreviousEnd = std::max(PreviousEnd, Next);
      const auto Other = std::next(At);
      if (OverlapsBefore || (Other != Reached.end() && Other->first < Next))
        continue;
      while (Candidate != Candidates.end() && *Candidate < Next) {
        if (*Candidate > Addr)
          Interior.insert(*Candidate);
        ++Candidate;
      }
    }
  }
  Dec.setDetail(KeptDetail);
  Dec.setText(KeptText);

  for (va_t Addr : Interior) {
    func_detect_detail::checkCancellation(Cancellation);
    Entries.erase(Addr);
    UnsymbolizedX86Entries.erase(Addr);
  }
  return Interior;
}

std::set<va_t>
FuncDetector::x86OwnCodeReached(const BinaryImage &Img, Decoder &Dec,
                                va_t Entry, va_t End,
                                llvm::ArrayRef<va_t> Cases, bool &Computed,
                                const libc::NoReturnTargetIndex *Names) {
  std::set<va_t> Visited;
  const bool KeptDetail = Dec.detailEnabled(), KeptText = Dec.textEnabled();
  Dec.setText(true);
  Dec.setDetail(true);
  Computed = walkX86OwnCode(
      Img, Dec, Entry, End, Cases,
      [&](va_t Addr, X86Reach, llvm::ArrayRef<uint8_t>) {
        return Visited.insert(Addr).second;
      },
      [](va_t, va_t) {}, Names, Cancellation);
  Dec.setDetail(KeptDetail);
  Dec.setText(KeptText);
  return Visited;
}

} // namespace neverd

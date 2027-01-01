//===- X86NEWord.cpp - Word-valued 16-bit NE routines --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Use the 16-bit listing's boundaries and targets. The x86 lifter owns
/// word arithmetic and the flags it produces and consumes. Only a subject
/// routine's frame protocol, its entry words and its return frame need
/// special handling before LowIR can use the portable source carrier.
//===----------------------------------------------------------------------===//

#include "neverd/lift/X86/X86NEWord.h"

#include "X86DoubleShiftUndefined.h"
#include "X86MultiplyUndefined.h"
#include "X86ShiftUndefined.h"
#include "X86UndefinedFlagAudit.h"

#include "neverd/decode/Decoder.h"
#include "neverd/decode/X86/X86WordOpcode.h"
#include "neverd/ir/Limits.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/Limits.h"
#include "neverd/lift/X86/X86Lifter.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/FormatVariadic.h"

#include <algorithm>
#include <bitset>
#include <capstone/capstone.h>
#include <compare>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace neverd::ne {
namespace {

constexpr uint16_t Word = 2;
constexpr uint16_t NearFrame = Word, FarFrame = 2 * Word;
// Keep function-wide values out of the x86 lifter's instruction temporaries.
// A stack slot's low 16 bits encode its signed displacement from entry SP.
constexpr uint64_t RegisterBase = 0x100000;
constexpr uint64_t StackBase = RegisterBase + 0x10000;
// DS is an opaque selector. No part of it can become a C parameter.
constexpr uint64_t DS = StackBase - Word;
constexpr uint64_t AX = RegisterBase + x86reg::RAX;
// The deepest representable private word has entry offset INT16_MIN.
constexpr int MaxDepth = -INT16_MIN;

bool isFlag(uint64_t Offset) {
  return Offset >= RegisterBase + x86reg::CF &&
         Offset <= RegisterBase + x86reg::OF;
}

bool isDataByte(const NdVar &V) {
  return V.isTemp() && V.Offset >= RegisterBase && V.Size == 1 &&
         !isFlag(V.Offset);
}

uint64_t containingWord(uint64_t Offset) { return Offset & ~uint64_t(1); }

NdVar stackWord(int Offset) {
  return NdVar::tmp(StackBase + uint16_t(Offset), Word);
}

llvm::StringRef registerName(uint64_t Offset) {
  switch (Offset) {
  case x86reg::RAX:
    return "ax";
  case x86reg::RCX:
    return "cx";
  case x86reg::RDX:
    return "dx";
  case x86reg::RBX:
    return "bx";
  case x86reg::RSI:
    return "si";
  case x86reg::RDI:
    return "di";
  default:
    return {};
  }
}

bool isDataRegister(uint64_t Offset, uint16_t Size) {
  if (Size == Word)
    return !registerName(Offset).empty();
  // Only AX, CX, DX and BX have addressable halves in 16-bit code.
  return Size == 1 && Offset <= x86reg::RBX + 1 &&
         !registerName(containingWord(Offset)).empty();
}

bool isDataRegister(const cs_x86_op &Operand) {
  if (Operand.type != X86_OP_REG)
    return false;
  const auto Reg = mapCapstoneReg(Operand.reg);
  return Reg.Size == Operand.size && isDataRegister(Reg.Offset, Reg.Size);
}

bool isScalarOperation(unsigned Id) {
  switch (Id) {
#define NEVERD_X86_CONDITION(Suffix, Code) case X86_INS_SET##Suffix:
#include "X86ConditionCodes.def"
  case X86_INS_LAHF:
  case X86_INS_SAHF:
  case X86_INS_CBW:
  case X86_INS_CWD:
  case X86_INS_MOV:
  case X86_INS_MOVSX:
  case X86_INS_MOVZX:
  case X86_INS_XCHG:
  case X86_INS_ADD:
  case X86_INS_ADC:
  case X86_INS_SUB:
  case X86_INS_SBB:
  case X86_INS_CLC:
  case X86_INS_STC:
  case X86_INS_CMC:
  case X86_INS_INC:
  case X86_INS_DEC:
  case X86_INS_NEG:
  case X86_INS_NOT:
  case X86_INS_CMP:
    return true;
  default:
    return false;
  }
}

bool isConditionalMove(unsigned Id) {
  switch (Id) {
#define NEVERD_X86_CONDITION(Suffix, Code) case X86_INS_CMOV##Suffix:
#include "X86ConditionCodes.def"
    return true;
  default:
    return false;
  }
}

bool isJump(unsigned Id) {
  switch (Id) {
#define NEVERD_X86_CONDITION(Name, Code) case X86_INS_J##Name:
#include "X86ConditionCodes.def"
  case X86_INS_JCXZ:
  case X86_INS_JMP:
    return true;
  default:
    return isX86LoopOpcode(Id);
  }
}

struct Frame {
  enum Kind { Bare, Saved, Open, Restored } State = Bare;
  // All depths count bytes below the original SP. A save before the BP frame
  // shifts argument displacements but does not change their identity.
  int Depth = 0;
  int BPDepth = 0;
  int EntryDepth = 0;
  // A callee can address arguments up to the caller's saved state.
  int ArgumentEnd = INT16_MAX + 1;
  uint16_t ReturnBytes = NearFrame;
  bool PushedCS = false;
  bool MarkedBP = false;
  bool stable() const { return State == Bare || State == Open; }
  int protectedDepth() const { return State == Bare ? EntryDepth : BPDepth; }
  bool operator==(const Frame &) const = default;
};

// A loop reuses one call site. Distinct callers of the same bytes have
// different return points and may pass different private stack words.
struct Point {
  unsigned Context;
  uint32_t Offset;
  auto operator<=>(const Point &) const = default;
};

struct Invocation {
  Point Site;
  uint16_t Entry;
};

/// Bits zero and one ask for both bytes of AX on every returning path. Other
/// bits identify a register, flag or frame word that an operation reads.
using Needs = std::bitset<limits::lift::kMaxNEWordSlots + Word>;
struct Step {
  Frame Before;
  Point End{};
  std::vector<LowOp> Ops;
  std::vector<Point> Predecessors;
  std::optional<Point> Target;
  bool FallsThrough = true;
  bool AdjustsSP = false;
  bool AdjustsBP = false;
  bool CopiesWord = false;
  bool ConditionalWrite = false;
  bool Returns = false;
  Needs Reads, Writes, Live;
  bool Keep = false;
  llvm::SmallVector<unsigned, 4> UndefinedFlags;
};

LowOp operation(NdOp Opcode, NdVar Output,
                std::initializer_list<NdVar> Inputs) {
  LowOp O;
  O.Opcode = Opcode;
  O.Output = Output;
  for (const NdVar &Input : Inputs)
    O.addInput(Input);
  return O;
}

class Lowering {
public:
  Lowering(const SegmentCode &Listing, llvm::ArrayRef<uint8_t> Bytes,
           uint16_t Start)
      : Listing(Listing), Bytes(Bytes), Start(Start) {}
  llvm::Expected<WordRoutine> run();

private:
  const SegmentCode &Listing;
  llvm::ArrayRef<uint8_t> Bytes;
  uint16_t Start;
  const Point Root{0, Start};
  std::vector<Invocation> Calls{{Root, Start}};
  X86Lifter X86{Arch::X86};
  std::map<Point, Step> Steps;
  std::map<uint64_t, size_t> Slots;
  std::set<uint64_t> SplitWords;
  Needs Flags, BPFlags;
  WordRoutine Result;
  bool SawReturn = false;
  size_t Operations = 0;

  llvm::Error fail(unsigned At, const llvm::Twine &Why) const {
    return llvm::createStringError(
        llvm::inconvertibleErrorCode(),
        llvm::formatv("NE {0}:{1:X-4}  {2}", Listing.Segment, At, Why.str())
            .str());
  }
  // Reserve a separate entry for parameter copies. A branch back to the
  // first instruction must see the loop-carried values.
  va_t address(Point P) const {
    const va_t Segment = (va_t(P.Context) << 16) | Listing.Segment;
    return (Segment << 17) + 2 * va_t(P.Offset) + 1;
  }
  llvm::Error decode();
  llvm::Error finishReturn(const cs_insn &I, Step &S, Frame &Stack);
  void branch(Step &S, Point To);
  llvm::Error nearCall(const CodeInstruction &Listed, const cs_insn &I, Step &S,
                       Frame &Stack);
  llvm::Error instruction(const CodeInstruction &Listed, const cs_insn &I,
                          Step &S, Frame &Stack);
  llvm::Expected<int16_t> frameOffset(const cs_x86_op &Operand,
                                      const Frame &Stack, unsigned At) const;
  llvm::Error transferWord(const cs_insn &I, Step &S, Frame &Stack);
  llvm::Error scalar(const cs_insn &I, Step &S, const Frame &Stack,
                     std::optional<unsigned> Count = std::nullopt);
  llvm::Error byteViews(Step &S, unsigned At);
  llvm::Error observe(Step &S, unsigned At);
  enum class Demand { AllReads, RestoreDS, ResultAndControl };
  llvm::Error propagate(Demand Mode);
  llvm::Error inputs();
  void blocks();
};

llvm::Error Lowering::decode() {
  csh Handle;
  if (cs_open(CS_ARCH_X86, CS_MODE_16, &Handle) != CS_ERR_OK)
    return fail(Start, "cannot open the 16-bit x86 decoder");
  const auto Close = llvm::scope_exit([&] { cs_close(&Handle); });
  if (cs_option(Handle, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK)
    return fail(Start, "no 16-bit operand detail");
  cs_insn *I = cs_malloc(Handle);
  if (!I)
    return fail(Start, "cannot allocate a decoded instruction");
  const auto Free = llvm::scope_exit([&] { cs_free(I, 1); });

  std::vector<Point> Work{Root};
  Steps.try_emplace(Root);
  while (!Work.empty()) {
    const auto Here = Work.back();
    const auto At = Here.Offset;
    Work.pop_back();
    const auto It = llvm::lower_bound(
        Listing.Instructions, At,
        [](const CodeInstruction &C, uint32_t Pos) { return C.Offset < Pos; });
    if (It == Listing.Instructions.end() || It->Offset != At || It->Candidate ||
        It->Inside || !It->Length || At + It->Length > Bytes.size())
      return fail(At, "no unambiguous instruction in the 16-bit listing");
    if (!It->Fixups.empty())
      return fail(At, "an instruction needs a relocation");
    size_t Length = It->Length;
    const uint8_t *Cursor = Bytes.data() + At;
    uint64_t Address = At;
    if (!cs_disasm_iter(Handle, &Cursor, &Length, &Address, I) || Length ||
        !I->detail)
      return fail(At, "instruction disagrees with the 16-bit listing");
    I->id = x86WordOpcode(*I).Id;
    Step &S = Steps.at(Here);
    S.End = {Here.Context, At + It->Length};
    Frame Stack = S.Before;
    if (auto E = instruction(*It, *I, S, Stack))
      return E;
    Operations += S.Ops.size();
    if (Operations > limits::lift::kMaxNEWordOperations)
      return fail(At, "word operation limit exceeded");
    for (const auto &O : S.Ops)
      if (isDataByte(O.Output))
        SplitWords.insert(containingWord(O.Output.Offset));
    const auto Reach = [&](Point Next) -> llvm::Error {
      auto [Position, New] = Steps.try_emplace(Next);
      Step &To = Position->second;
      if (New) {
        // Even a frame-only instruction that emits no operations costs
        // space when the same callee is reached at multiple call sites.
        if (Steps.size() > limits::lift::kMaxNEWordOperations)
          return fail(At, "word instruction limit exceeded");
        To.Before = Stack;
        Work.push_back(Next);
      } else if (To.Before != Stack)
        return fail(Next.Offset, "control paths disagree about the BP frame");
      To.Predecessors.push_back(Here);
      return llvm::Error::success();
    };
    if (S.Target)
      if (auto E = Reach(*S.Target))
        return E;
    if (S.FallsThrough) {
      if (S.End.Offset >= Bytes.size())
        return fail(At, "execution continues beyond the code bytes");
      if (auto E = Reach(S.End))
        return E;
    }
  }
  if (!SawReturn)
    return fail(Start, "no reachable ordinary return");
  return llvm::Error::success();
}

void Lowering::branch(Step &S, Point To) {
  S.Target = To;
  S.FallsThrough = false;
  S.Ops.push_back(operation(NdOp::BRANCH, {}, {NdVar::cst(address(To), 8)}));
}

llvm::Error Lowering::nearCall(const CodeInstruction &Listed, const cs_insn &I,
                               Step &S, Frame &Stack) {
  const auto &D = I.detail->x86;
  const auto At = Listed.Offset;
  if (!Listed.NearTarget || D.op_count != 1 ||
      D.operands[0].type != X86_OP_IMM ||
      uint16_t(D.operands[0].imm) != *Listed.NearTarget)
    return fail(At, "indirect or unresolved transfer");
  if (S.End.Offset >= Bytes.size() || Stack.Depth > MaxDepth - NearFrame)
    return fail(At, "near call has no valid return point or stack space");

  unsigned Depth = 0;
  for (unsigned C = S.End.Context;; C = Calls[C].Site.Context) {
    if (Calls[C].Entry == *Listed.NearTarget)
      return fail(At, "recursive near call");
    if (++Depth > limits::lift::kMaxNEWordCallDepth)
      return fail(At, "near call depth limit exceeded");
    if (!C)
      break;
  }

  // Keep the return word outside scalar storage. The callee must balance
  // its own stack before it can recover the caller's BP frame.
  const unsigned Context = static_cast<unsigned>(Calls.size());
  Calls.push_back({{S.End.Context, At}, *Listed.NearTarget});
  Frame Child;
  Child.Depth = Child.EntryDepth = Stack.Depth + NearFrame;
  Child.ArgumentEnd = -Stack.protectedDepth();
  Child.ReturnBytes = Stack.PushedCS ? FarFrame : NearFrame;
  Stack = Child;
  branch(S, {Context, *Listed.NearTarget});
  return llvm::Error::success();
}

llvm::Error Lowering::finishReturn(const cs_insn &I, Step &S, Frame &Stack) {
  const auto &D = I.detail->x86;
  const auto At = static_cast<unsigned>(I.address);
  if (Stack.MarkedBP)
    return fail(At, "return before clearing the BP mark");
  if (Stack.State != Frame::Bare)
    return fail(At, "return before the BP frame was restored");
  if (Stack.Depth != Stack.EntryDepth)
    return fail(At, "return before the pushed words were removed");
  const bool Far = I.id == X86_INS_RETF;
  if (D.op_count > 1 || (D.op_count && D.operands[0].type != X86_OP_IMM))
    return fail(At, "unsupported return operand");
  const uint16_t Pop =
      D.op_count ? static_cast<uint16_t>(D.operands[0].imm) : 0;
  if (S.End.Context) {
    const Step &Caller = Steps.at(Calls[S.End.Context].Site);
    Stack = Caller.Before;
    if (Far != Stack.PushedCS)
      return fail(At, Far ? "far return from a near call"
                          : "near return after push cs");
    if (Stack.PushedCS) {
      Stack.Depth -= Word;
      Stack.PushedCS = false;
    }
    if (Pop % Word || Pop > Stack.Depth - Stack.protectedDepth())
      return fail(At, "return exceeds the caller's private words");
    Stack.Depth -= Pop;
    branch(S, Caller.End);
    return llvm::Error::success();
  }
  if (SawReturn && (Result.FarReturn != Far || Result.ParameterPopBytes != Pop))
    return fail(At, "return paths disagree about the return frame");
  SawReturn = true;
  Result.FarReturn = Far;
  Result.ParameterPopBytes = Pop;
  S.Returns = true;
  S.FallsThrough = false;
  S.Ops.push_back(operation(NdOp::COPY, NdVar::reg(a64reg::X0, Word),
                            {NdVar::tmp(AX, Word)}));
  S.Ops.push_back(operation(NdOp::RETURN, {}, {}));
  return llvm::Error::success();
}

llvm::Error Lowering::instruction(const CodeInstruction &Listed,
                                  const cs_insn &I, Step &S, Frame &Stack) {
  const cs_x86 &D = I.detail->x86;
  const auto At = Listed.Offset;
  // Capstone can consume an ignored repeat prefix without recording it
  // in the prefix array. Every admitted opcode starts at byte zero.
  if (D.addr_size != Word || I.bytes[0] != D.opcode[0] ||
      llvm::any_of(D.prefix, [](uint8_t B) { return B != 0; }))
    return fail(At, "unsupported prefix or address size");
  const auto Register = [&](unsigned K, x86_reg Reg) {
    return K < D.op_count && D.operands[K].type == X86_OP_REG &&
           D.operands[K].reg == Reg && D.operands[K].size == Word;
  };
  if (Stack.PushedCS && I.id != X86_INS_CALL)
    return fail(At, "expected a direct near call after push cs");
  if (I.id == X86_INS_PUSH && Register(0, X86_REG_CS)) {
    // A near call after PUSH CS puts the same-segment far return address
    // on the stack. Neither half can be used as ordinary data.
    if (!Stack.stable() || Stack.Depth > MaxDepth - FarFrame)
      return fail(At, "cannot reserve a far return frame for push cs");
    Stack.Depth += Word;
    Stack.PushedCS = true;
    return llvm::Error::success();
  }
  if ((I.id == X86_INS_INC || I.id == X86_INS_DEC) && Register(0, X86_REG_BP)) {
    // Some Windows frames increment the saved pointer to mark the frame,
    // then undo the increment after popping BP. Neither operation changes CF.
    if (Stack.State != Frame::Bare || Stack.MarkedBP != (I.id == X86_INS_DEC))
      return fail(At, "unexpected BP mark");
    Stack.MarkedBP = !Stack.MarkedBP;
    S.AdjustsBP = true;
    return llvm::Error::success();
  }
  if (I.id == X86_INS_MOV && D.op_count == 2 &&
      (Register(0, X86_REG_DS) || Register(1, X86_REG_DS))) {
    const bool Restore = Register(0, X86_REG_DS);
    const auto &R = D.operands[Restore ? 1 : 0];
    if (!isDataRegister(R) || R.size != Word)
      return fail(At, "expected a word register for a DS copy");
    const auto Selector = NdVar::tmp(DS, Word);
    const auto Value =
        NdVar::tmp(RegisterBase + mapCapstoneReg(R.reg).Offset, Word);
    S.Ops.push_back(operation(NdOp::COPY, Restore ? Selector : Value,
                              {Restore ? Value : Selector}));
    return llvm::Error::success();
  }
  if ((I.id == X86_INS_PUSH && Register(0, X86_REG_BP)) ||
      I.id == X86_INS_ENTER) {
    if (Stack.State != Frame::Bare || Stack.Depth > MaxDepth - Word)
      return fail(At, "unsupported BP frame");
    Stack.Depth += Word;
    Stack.BPDepth = Stack.Depth;
    Stack.State = Frame::Saved;
    if (I.id == X86_INS_ENTER) {
      if (D.op_count != 2 || D.operands[0].type != X86_OP_IMM ||
          D.operands[1].type != X86_OP_IMM || D.operands[1].imm != 0 ||
          D.operands[0].imm < 0 || D.operands[0].imm % Word ||
          D.operands[0].imm > MaxDepth - Stack.Depth)
        return fail(At,
                    "expected a non-nested ENTER with complete local words");
      Stack.State = Frame::Open;
      Stack.Depth += static_cast<int>(D.operands[0].imm);
    }
    return llvm::Error::success();
  }
  if (I.id == X86_INS_MOV && Register(0, X86_REG_BP) &&
      Register(1, X86_REG_SP) && Stack.State == Frame::Saved) {
    Stack.State = Frame::Open;
    return llvm::Error::success();
  }
  if (I.id == X86_INS_MOV && Register(0, X86_REG_SP) &&
      Register(1, X86_REG_BP) && Stack.State == Frame::Open) {
    Stack.State = Frame::Restored;
    Stack.Depth = Stack.BPDepth;
    return llvm::Error::success();
  }
  if ((I.id == X86_INS_POP && Register(0, X86_REG_BP) &&
       ((Stack.State == Frame::Open && Stack.Depth == Stack.BPDepth) ||
        Stack.State == Frame::Restored)) ||
      (I.id == X86_INS_LEAVE && Stack.State == Frame::Open)) {
    Stack.State = Frame::Bare;
    Stack.Depth = Stack.BPDepth - Word;
    Stack.BPDepth = 0;
    return llvm::Error::success();
  }
  if (I.id == X86_INS_PUSH || I.id == X86_INS_POP)
    return transferWord(I, S, Stack);
  if (I.id == X86_INS_LEA && Register(0, X86_REG_SP) && D.op_count == 2) {
    const auto &Source = D.operands[1];
    if (Stack.State != Frame::Open || Source.type != X86_OP_MEM)
      return fail(At, "cannot establish SP from BP");
    const auto &M = Source.mem;
    if (M.segment != X86_REG_INVALID || M.base != X86_REG_BP ||
        M.index != X86_REG_INVALID || M.disp > 0 || M.disp % Word ||
        M.disp < Stack.BPDepth - MaxDepth)
      return fail(At, "cannot establish SP from BP");
    // LEA neither reads memory nor changes arithmetic flags.
    Stack.Depth = Stack.BPDepth - static_cast<int>(M.disp);
    return llvm::Error::success();
  }
  if ((I.id == X86_INS_SUB || I.id == X86_INS_ADD) && Register(0, X86_REG_SP) &&
      D.op_count == 2 && D.operands[1].type == X86_OP_IMM && Stack.stable()) {
    const int64_t Bytes = D.operands[1].imm;
    if (Bytes <= 0 || Bytes > INT16_MAX || Bytes % Word ||
        (I.id == X86_INS_SUB ? Bytes > MaxDepth - Stack.Depth
                             : Bytes > Stack.Depth - Stack.protectedDepth()))
      return fail(At, "unsupported local frame adjustment");
    Stack.Depth += static_cast<int>(I.id == X86_INS_SUB ? Bytes : -Bytes);
    S.AdjustsSP = true;
    return llvm::Error::success();
  }
  if (I.id == X86_INS_CALL)
    return nearCall(Listed, I, S, Stack);
  if (I.id == X86_INS_RET || I.id == X86_INS_RETF)
    return finishReturn(I, S, Stack);
  if (I.id == X86_INS_NOP && I.size == 1 && I.bytes[0] == 0x90)
    return llvm::Error::success();
  if (isJump(I.id)) {
    if (!Listed.NearTarget || D.op_count != 1 ||
        D.operands[0].type != X86_OP_IMM)
      return fail(At, "indirect or unresolved transfer");
    S.Target = Point{S.End.Context, *Listed.NearTarget};
    S.FallsThrough = I.id != X86_INS_JMP;
  } else if (isConditionalMove(I.id)) {
    S.ConditionalWrite = true;
  } else if (undefinedflags::logicLeavesAFUndefined(I.id)) {
    S.UndefinedFlags.push_back(x86reg::AF);
  } else if (I.id == X86_INS_MUL || I.id == X86_INS_IMUL) {
    S.UndefinedFlags.append(multiplyundefined::Flags.begin(),
                            multiplyundefined::Flags.end());
  } else if (!isScalarOperation(I.id)) {
    const bool Double = doubleshiftundefined::isDoubleShift(I.id);
    const bool RotateCarry = I.id == X86_INS_RCL || I.id == X86_INS_RCR;
    if (!Double && !RotateCarry && !shiftundefined::isSingleShift(I.id) &&
        !shiftundefined::isRotate(I.id))
      return fail(At, "unsupported instruction " + llvm::Twine(I.mnemonic));
    const unsigned Index = Double ? 2 : 1;
    const unsigned Width = D.operands[0].size;
    if (D.op_count != Index + 1 || D.operands[Index].type != X86_OP_IMM ||
        D.operands[Index].imm < 1 || D.operands[Index].imm > Width * 8 ||
        (Width != Word && (Double || Width != 1)))
      return fail(
          At,
          "expected a positive constant shift count within the operand width");
    // Within one word the count requires no masking or reduction through
    // carry. Double shifts have a defined result, including at full width.
    // All four rotations have the same undefined flag for these counts.
    const auto Record = [&](const shiftundefined::Rule &R) {
      if (D.operands[Index].imm >= R.MinimumCount)
        S.UndefinedFlags.push_back(R.Output.Offset);
    };
    if (Double)
      llvm::for_each(doubleshiftundefined::rules(NdVar::tmp(0, Width)), Record);
    else
      llvm::for_each(
          shiftundefined::rules(RotateCarry ? X86_INS_ROL : I.id, Width),
          Record);
    return scalar(I, S, Stack, Index);
  }
  return scalar(I, S, Stack);
}

llvm::Expected<int16_t> Lowering::frameOffset(const cs_x86_op &Operand,
                                              const Frame &Stack,
                                              unsigned At) const {
  if (Operand.type != X86_OP_MEM || Stack.State != Frame::Open ||
      Operand.mem.segment != X86_REG_INVALID ||
      Operand.mem.base != X86_REG_BP || Operand.mem.index != X86_REG_INVALID)
    return fail(At,
                "expected a data register or a private BP-relative operand");
  const int64_t Disp = Operand.mem.disp;
  const int64_t Offset = Disp - Stack.BPDepth;
  if ((Disp >= 0 && Disp < Word) || Disp % Operand.size || Disp > INT16_MAX ||
      Offset < -Stack.Depth || Offset >= Stack.ArgumentEnd ||
      (Offset >= -Stack.EntryDepth &&
       Offset < Stack.ReturnBytes - Stack.EntryDepth))
    return fail(At, "access overlaps saved state or lies outside the BP frame");
  return static_cast<int16_t>(Offset);
}

// A pushed word has the same identity as a BP-relative access to those
// two bytes. The frame owns SP. No address can escape as a scalar value.
llvm::Error Lowering::transferWord(const cs_insn &I, Step &S, Frame &Stack) {
  const cs_x86 &D = I.detail->x86;
  const unsigned At = static_cast<unsigned>(I.address);
  if (!Stack.stable() || D.op_count != 1 || D.operands[0].size != Word)
    return fail(At, "expected a word push or pop in a stable frame");
  const bool Push = I.id == X86_INS_PUSH;
  const auto &Operand = D.operands[0];
  NdVar Value;
  if (Operand.type == X86_OP_REG && Operand.reg == X86_REG_DS) {
    Value = NdVar::tmp(DS, Word);
  } else if (isDataRegister(Operand)) {
    const auto Reg = mapCapstoneReg(Operand.reg);
    Value = NdVar::tmp(RegisterBase + Reg.Offset, Word);
  } else if (Push && Operand.type == X86_OP_IMM) {
    Value = NdVar::scalar(uint16_t(Operand.imm), Word);
  } else {
    auto Offset = frameOffset(Operand, Stack, At);
    if (!Offset)
      return Offset.takeError();
    if (!Push && *Offset >= 0)
      return fail(At, "only complete private local words can be written");
    Value = stackWord(*Offset);
  }
  if (Push) {
    if (Stack.Depth > MaxDepth - Word)
      return fail(At, "push exceeds the private stack range");
    Stack.Depth += Word;
    S.Ops.push_back(operation(NdOp::COPY, stackWord(-Stack.Depth), {Value}));
  } else {
    if (Stack.Depth == Stack.protectedDepth())
      return fail(At, "pop would read the saved BP or return frame");
    S.Ops.push_back(operation(NdOp::COPY, Value, {stackWord(-Stack.Depth)}));
    Stack.Depth -= Word;
  }
  return llvm::Error::success();
}

llvm::Error Lowering::scalar(const cs_insn &I, Step &S, const Frame &Stack,
                             std::optional<unsigned> Count) {
  const cs_x86 &D = I.detail->x86;
  const unsigned At = static_cast<unsigned>(I.address);
  std::optional<int16_t> Displacement;
  uint16_t AccessSize = 0;
  for (unsigned K = 0; K < D.op_count; ++K) {
    const auto &Operand = D.operands[K];
    // The count was validated as an immediate. It is not a data word.
    // Capstone leaves the implicit one unsized on RCL word ptr [bp+d].
    if (K == Count)
      continue;
    if (Operand.size != Word && Operand.size != 1)
      return fail(At, "expected a byte or word operand");
    if (Operand.type == X86_OP_IMM || isDataRegister(Operand))
      continue;
    if (Displacement || I.id == X86_INS_XCHG)
      return fail(At, "unsupported memory operand");
    auto Offset = frameOffset(Operand, Stack, At);
    if (!Offset)
      return Offset.takeError();
    Displacement = *Offset;
    AccessSize = Operand.size;
  }

  std::vector<LowOp> Ops;
  try {
    X86.lift(&I, Ops);
  } catch (const UnliftedInstruction &E) {
    return fail(At, E.what());
  }
  if (Ops.empty())
    return fail(At, "no operations for a word instruction");
  if (S.Target) {
    auto &Transfer = Ops.back();
    if (Transfer.Opcode != (S.FallsThrough ? NdOp::COND_BR : NdOp::BRANCH) ||
        Transfer.NumInputs != (S.FallsThrough ? 2 : 1) ||
        !Transfer.Inputs[0].isConst() ||
        uint16_t(Transfer.Inputs[0].Offset) != S.Target->Offset)
      return fail(At, "jump disagrees with the listing");
    Transfer.Inputs[0] = NdVar::cst(address(*S.Target), 8);
  }

  bool Memory = false;
  for (auto &O : Ops) {
    if (O.Opcode == NdOp::NOP || O.Opcode == NdOp::INTRINSIC ||
        O.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        O.MemoryOrdering != NdMemoryOrdering::None)
      return fail(At, "unexpected word instruction effect");
    if (O.Opcode != NdOp::LOAD && O.Opcode != NdOp::STORE)
      continue;
    if (!Displacement)
      return fail(At, "memory operand without a BP word");
    Memory = true;
    const auto Slot =
        NdVar::tmp(StackBase + uint16_t(*Displacement), AccessSize);
    if (O.Opcode == NdOp::LOAD && O.NumInputs == 1 &&
        O.Output.Size == AccessSize)
      O = operation(NdOp::COPY, O.Output, {Slot});
    else if (O.Opcode == NdOp::STORE && O.NumInputs == 2 &&
             O.Inputs[1].Size == AccessSize && *Displacement < 0)
      O = operation(NdOp::COPY, Slot, {O.Inputs[1]});
    else
      return fail(At, "only private local bytes or words can be written");
  }
  if (Memory != Displacement.has_value())
    return fail(At, "word operand has no memory operation");

  // The address computation of a replaced access is instruction-local.
  // Trim exactly the scratch values no longer reaching a result or flag.
  // A BP or SP read surviving this step would observe the frame address.
  std::set<uint64_t> Used;
  for (const auto &O : llvm::reverse(Ops)) {
    if (O.Output.isTemp() && O.Output.Offset < RegisterBase &&
        !Used.erase(O.Output.Offset))
      continue;
    for (unsigned J = 0; J < O.NumInputs; ++J)
      if (O.Inputs[J].isTemp() && O.Inputs[J].Offset < RegisterBase)
        Used.insert(O.Inputs[J].Offset);
    S.Ops.push_back(O);
  }
  if (!Used.empty())
    return fail(At, "missing scratch definition");
  std::reverse(S.Ops.begin(), S.Ops.end());
  const auto Convert = [](NdVar &V) {
    if (!V.isReg() || !V.Size)
      return true;
    if (!isDataRegister(V.Offset, V.Size) &&
        !(V.Size == 1 && isFlag(RegisterBase + V.Offset)))
      return false;
    V = NdVar::tmp(RegisterBase + V.Offset, V.Size);
    return true;
  };
  for (auto &O : S.Ops) {
    if (!Convert(O.Output))
      return fail(At, "unsupported register write");
    for (unsigned J = 0; J < O.NumInputs; ++J)
      if (!Convert(O.Inputs[J]))
        return fail(At, "unsupported register read");
  }
  return llvm::Error::success();
}

// A byte write must never invent the other half of a word. Keep separate
// byte temporaries for such words throughout the control-flow graph. For
// a read-only byte view, a subpiece of the original word is sufficient.
llvm::Error Lowering::byteViews(Step &S, unsigned At) {
  const auto Split = [&](const NdVar &V) {
    return V.isTemp() && V.Size == Word && SplitWords.contains(V.Offset);
  };
  uint64_t Next = TmpBase;
  bool Needed = false;
  for (const auto &O : S.Ops) {
    if (O.Output.isTemp() && O.Output.Offset < RegisterBase)
      Next = std::max(Next, O.Output.Offset + TmpStride);
    Needed |= Split(O.Output);
    for (unsigned J = 0; J < O.NumInputs; ++J)
      Needed |= Split(O.Inputs[J]) || isDataByte(O.Inputs[J]);
  }
  if (!Needed)
    return llvm::Error::success();
  const auto Scratch = [&](uint16_t Size) {
    NdVar Tmp = NdVar::tmp(Next, Size);
    Next += TmpStride;
    return Tmp;
  };
  std::vector<LowOp> Ops;
  for (LowOp O : S.Ops) {
    for (unsigned J = 0; J < O.NumInputs; ++J) {
      auto &V = O.Inputs[J];
      if (Split(V)) {
        const auto Whole = Scratch(Word);
        Ops.push_back(
            operation(NdOp::CONCAT, Whole,
                      {NdVar::tmp(V.Offset + 1, 1), NdVar::tmp(V.Offset, 1)}));
        V = Whole;
      } else if (isDataByte(V) &&
                 !SplitWords.contains(containingWord(V.Offset))) {
        const auto Part = Scratch(1);
        Ops.push_back(operation(NdOp::SUBBYTES, Part,
                                {NdVar::tmp(containingWord(V.Offset), Word),
                                 NdVar::scalar(V.Offset % Word, 1)}));
        V = Part;
      }
    }
    if (!Split(O.Output)) {
      Ops.push_back(O);
      continue;
    }
    const auto Offset = O.Output.Offset;
    O.Output = Scratch(Word);
    Ops.push_back(O);
    for (unsigned K = 0; K < Word; ++K)
      Ops.push_back(operation(NdOp::SUBBYTES, NdVar::tmp(Offset + K, 1),
                              {O.Output, NdVar::scalar(K, 1)}));
  }
  if (Next > RegisterBase)
    return fail(At, "byte views exceed the instruction temporary range");
  Operations += Ops.size() - S.Ops.size();
  if (Operations > limits::lift::kMaxNEWordOperations)
    return fail(At, "word operation limit exceeded");
  S.Ops = std::move(Ops);
  return llvm::Error::success();
}

llvm::Error Lowering::observe(Step &S, unsigned At) {
  const auto Access = [&](const NdVar &V, bool Write) -> bool {
    if (!V.isTemp() || V.Offset < RegisterBase)
      return true;
    const auto Index =
        Slots.try_emplace(V.Offset, Slots.size() + Word).first->second;
    if (Index >= S.Reads.size())
      return false;
    if (isFlag(V.Offset)) {
      Flags.set(Index);
      if (V.Offset != RegisterBase + x86reg::CF)
        BPFlags.set(Index);
    }
    if (Write) {
      S.Writes.set(Index);
      // CMOV reads its old destination on the false path. It cannot
      // establish the return value by itself.
      if (!S.ConditionalWrite && containingWord(V.Offset) == AX)
        for (unsigned K = 0; K < V.Size; ++K)
          S.Writes.set(V.Offset - AX + K);
    } else if (!S.Writes.test(Index))
      S.Reads.set(Index);
    return true;
  };
  if (S.Returns)
    for (unsigned K = 0; K < Word; ++K)
      S.Reads.set(K);
  for (const auto &O : S.Ops) {
    for (unsigned I = 0; I < O.NumInputs; ++I)
      if (!Access(O.Inputs[I], false))
        return fail(At, "word slot limit exceeded");
    if (!Access(O.Output, true))
      return fail(At, "word slot limit exceeded");
  }
  return llvm::Error::success();
}

llvm::Error Lowering::propagate(Demand Mode) {
  // A word reaches the entry if some path from its use reaches the entry
  // without a definition. Compute that union to a fixed point for loops.
  const bool Selector = Mode == Demand::RestoreDS;
  const auto DSIndex = Selector ? Slots.at(DS) : size_t{};
  std::vector<Point> Pending;
  for (auto &[At, S] : Steps) {
    // The same starting SP must leave space on both sides for private
    // words and for the complete return including any parameter pop.
    const uint32_t Below = S.Before.Depth;
    const uint32_t Above =
        (Result.FarReturn ? FarFrame : NearFrame) + Result.ParameterPopBytes;
    if (Below + Above > UINT16_MAX)
      return fail(At.Offset, "the return would require stack wraparound");
    S.Keep = Selector ? S.Writes.test(DSIndex)
                      : Mode == Demand::AllReads || S.Returns ||
                            S.Target.has_value();
    S.Live = S.Keep ? S.Reads : Needs{};
    if (S.Live.any())
      Pending.push_back(At);
  }
  while (!Pending.empty()) {
    const auto At = Pending.back();
    Pending.pop_back();
    const Step &S = Steps.at(At);
    for (Point P : S.Predecessors) {
      auto &Prev = Steps.at(P);
      if (Prev.AdjustsSP && (Flags & S.Live).any())
        return fail(P.Offset, "an instruction reads a stack adjustment flag");
      if (Prev.AdjustsBP && (BPFlags & S.Live).any())
        return fail(P.Offset, "an instruction reads a BP flag");
      for (unsigned Flag : Prev.UndefinedFlags) {
        const auto It = Slots.find(RegisterBase + Flag);
        if (It != Slots.end() && S.Live.test(It->second))
          return fail(P.Offset,
                      "an instruction reads an undefined status flag");
      }
      Needs Incoming = S.Live & ~Prev.Writes;
      // A fresh allocation cannot inherit definitions from an earlier
      // lifetime of the same bytes. A PUSH already supplies its word.
      if (S.Before.Depth > Prev.Before.Depth && Incoming.any()) {
        const auto First = Slots.lower_bound(stackWord(-S.Before.Depth).Offset);
        for (auto It = First; It != Slots.end(); ++It) {
          const auto Disp = static_cast<int16_t>(It->first - StackBase);
          if (Disp >= -Prev.Before.Depth)
            break;
          if (Incoming.test(It->second))
            return fail(P.Offset, "a local word is read before it is written");
        }
      }
      if (!Prev.Keep && (S.Live & Prev.Writes).any()) {
        if (Selector && !Prev.CopiesWord)
          return fail(P.Offset, "cannot restore DS from a modified word");
        Prev.Keep = true;
        Incoming |= Prev.Reads;
      }
      if ((Incoming & ~Prev.Live).any()) {
        Prev.Live |= Incoming;
        Pending.push_back(P);
      }
    }
  }
  return llvm::Error::success();
}

llvm::Error Lowering::inputs() {
  // Validate every read, even one in a discarded register save. Only then
  // trace the values that affect AX or control flow. All other writes in
  // the admitted subset are private to the routine.
  if (auto E = propagate(Demand::AllReads))
    return E;
  const Needs &Required = Steps.at(Root).Live;
  if (Required.test(0) || Required.test(1))
    return fail(Start, "a return path leaves AX undefined");
  if ((Required & Flags).any())
    return fail(Start, "an instruction reads an incoming status flag");
  for (const auto &[Offset, Index] : Slots) {
    if (Offset < StackBase)
      continue;
    const auto Disp = static_cast<int16_t>(Offset - StackBase);
    if (Disp >= 0 && Disp < (Result.FarReturn ? FarFrame : NearFrame))
      return fail(Start, "a word reads the return frame");
    if (Disp < 0 && Required.test(Index))
      return fail(Start, "a local word is read before it is written");
  }
  // For every write to DS, trace all reaching values through intact
  // word copies. The only acceptable source at entry is DS itself.
  const auto Selector = Slots.find(DS);
  if (Selector != Slots.end()) {
    if (auto E = propagate(Demand::RestoreDS))
      return E;
    Needs Sources = Steps.at(Root).Live;
    Sources.reset(Selector->second);
    if (Sources.any())
      return fail(Start, "cannot restore DS from another entry word");
  }
  if (auto E = propagate(Demand::ResultAndControl))
    return E;
  const Needs &Live = Steps.at(Root).Live;
  if (Selector != Slots.end() && Live.test(Selector->second))
    return fail(Start, "the result or control flow depends on DS");
  std::set<uint64_t> Parameters;
  auto &F = Result.Function;
  for (const auto &[Offset, Index] : Slots) {
    const auto Base = containingWord(Offset);
    const uint16_t Size =
        Flags.test(Index) || SplitWords.contains(Base) ? 1 : Word;
    F.FunctionTemporaries.push_back({Offset, Size});
    if (Live.test(Index))
      Parameters.insert(Base);
  }
  if (Parameters.size() > limits::ir::kMaxSourceABIParameters)
    return fail(Start, "word parameter limit exceeded");

  F.Entry = address(Root) - 1;
  F.Name = llvm::formatv("ne_s{0}_{1:x-4}", Listing.Segment, Start).str();
  auto &ABI = Result.Signature;
  ABI.Origin = SourceFunctionTypeHint::OriginKind::ExplicitSource;
  ABI.Architecture = Arch::AArch64;
  ABI.HasExplicitABI = true;
  ABI.ReturnType = NdType::makeInt(Word, false);
  ABI.ReturnLocation.Kind = SourceABICarrierKind::IntegerRegister;
  ABI.ReturnLocation.RegisterOffset = a64reg::X0;
  ABI.ReturnLocation.ValueBytes = Word;

  LowBlock Entry;
  Entry.Id = 0;
  Entry.StartAddr = F.Entry;
  Entry.EndAddr = address(Root);
  const auto Emit = [&](LowOp O) {
    O.Addr = F.Entry;
    O.Seq = static_cast<uint32_t>(Entry.Ops.size());
    Entry.Ops.push_back(O);
  };
  int64_t Stack = 0;
  for (const auto Offset : Parameters) {
    const bool InFrame = Offset >= StackBase;
    const auto Disp = static_cast<int16_t>(Offset - StackBase);
    SourceParameterTypeHint P;
    P.Name = InFrame ? "sp_" + std::to_string(Disp)
                     : registerName(Offset - RegisterBase).str();
    P.Type = NdType::makeInt(Word, false);
    P.Location.ValueBytes = Word;
    const size_t N = ABI.Parameters.size();
    const bool Split = SplitWords.contains(Offset);
    const NdVar Local =
        NdVar::tmp(Split ? TmpBase + TmpStride * (2 * N + 1) : Offset, Word);
    if (N < 8) {
      P.Location.Kind = SourceABICarrierKind::IntegerRegister;
      P.Location.RegisterOffset = a64reg::X0 + 8 * N;
      Emit(operation(NdOp::COPY, Local,
                     {NdVar::reg(P.Location.RegisterOffset, Word)}));
    } else {
      P.Location.Kind = SourceABICarrierKind::Stack;
      P.Location.EntryStackOffset = Stack;
      const auto Addr = NdVar::tmp(TmpBase + TmpStride * 2 * N, 8);
      Emit(operation(NdOp::INT_ADD, Addr,
                     {NdVar::reg(a64reg::SP, 8), NdVar::scalar(Stack, 8)}));
      Emit(operation(NdOp::LOAD, Local, {Addr}));
      Stack += 8;
    }
    if (Split)
      for (unsigned K = 0; K < Word; ++K) {
        const auto I = Slots.find(Offset + K);
        if (I != Slots.end() && Live.test(I->second))
          Emit(operation(NdOp::SUBBYTES, NdVar::tmp(Offset + K, 1),
                         {Local, NdVar::scalar(K, 1)}));
      }
    ABI.Parameters.push_back(std::move(P));
  }
  Emit(operation(NdOp::BRANCH, {}, {NdVar::cst(address(Root), 8)}));
  F.Blocks.push_back(std::move(Entry));
  return llvm::Error::success();
}

void Lowering::blocks() {
  auto &F = Result.Function;
  std::map<Point, int> Leaders;
  Leaders.emplace(Root, 0);
  for (const auto &[At, S] : Steps) {
    if (S.Target) {
      Leaders.emplace(*S.Target, 0);
      if (S.FallsThrough)
        Leaders.emplace(S.End, 0);
    }
  }
  for (auto &[At, ID] : Leaders) {
    ID = static_cast<int>(F.Blocks.size());
    LowBlock B;
    B.Id = ID;
    B.StartAddr = address(At);
    F.Blocks.push_back(std::move(B));
  }
  const auto Edge = [&](LowBlock &B, Point Next) {
    const int ID = Leaders.at(Next);
    B.Succs.push_back(ID);
    F.Blocks[ID].Preds.push_back(B.Id);
  };
  Edge(F.Blocks.front(), Root);
  for (const auto &[At, ID] : Leaders) {
    auto &B = F.Blocks[ID];
    Point Current = At;
    for (;;) {
      const auto &S = Steps.at(Current);
      const auto Emit = [&](LowOp O) {
        O.Addr = address(Current);
        O.Seq = static_cast<uint32_t>(B.Ops.size());
        B.Ops.push_back(O);
      };
      if (S.Keep)
        for (const auto &O : S.Ops)
          Emit(O);
      B.EndAddr = address(S.End);
      if (S.Target)
        Edge(B, *S.Target);
      if (!S.FallsThrough)
        break;
      const auto Next = S.End;
      if (Leaders.count(Next)) {
        if (!S.Target)
          Emit(operation(NdOp::BRANCH, {}, {NdVar::cst(address(Next), 8)}));
        Edge(B, Next);
        break;
      }
      Current = Next;
    }
  }
  F.OriginalSize = F.Blocks.back().EndAddr - F.Entry;
}

llvm::Expected<WordRoutine> Lowering::run() {
  if (auto E = decode())
    return std::move(E);
  for (auto &[At, S] : Steps) {
    // Record the original width before byte views split either word.
    if (S.Ops.size() == 1) {
      const auto &O = S.Ops.front();
      S.CopiesWord = O.Opcode == NdOp::COPY && O.Output.Size == Word &&
                     O.NumInputs == 1 && O.Inputs[0].Size == Word &&
                     O.Inputs[0].isTemp() && O.Inputs[0].Offset >= RegisterBase;
    }
    if (auto E = byteViews(S, At.Offset))
      return std::move(E);
    if (auto E = observe(S, At.Offset))
      return std::move(E);
  }
  if (auto E = inputs())
    return std::move(E);
  blocks();
  return std::move(Result);
}

} // namespace

llvm::Expected<WordRoutine> lowerWordRoutine(const Segment &Image,
                                             const SegmentCode &Code,
                                             llvm::ArrayRef<uint8_t> File,
                                             uint16_t Start) {
  // The descriptor level and discard policy do not change the bytes or
  // the operand width of a resident code segment.
  constexpr uint16_t SupportedFlags =
      segment_flags::Movable | segment_flags::Shared | segment_flags::Preload |
      segment_flags::ExecuteOrReadOnly | segment_flags::Relocations |
      segment_flags::PrivilegeLevelMask | segment_flags::Discardable;
  if (!Code.Skipped.empty() || !Image.Problem.empty() ||
      Image.Flags & ~SupportedFlags || !Image.FileOffset ||
      Image.FileOffset > File.size() ||
      Image.FileBytes > File.size() - Image.FileOffset ||
      Start >= Image.FileBytes)
    return llvm::createStringError(
        llvm::inconvertibleErrorCode(),
        "NE segment %u has no supported 16-bit code at the entry",
        Code.Segment);
  if (!Code.Problems.empty() ||
      llvm::any_of(Image.Relocations,
                   [](const Relocation &R) { return !R.Problem.empty(); }))
    return llvm::createStringError(
        llvm::inconvertibleErrorCode(),
        "NE segment %u has ambiguous relocation coverage", Code.Segment);
  return Lowering(Code, File.slice(Image.FileOffset, Image.FileBytes), Start)
      .run();
}

} // namespace neverd::ne

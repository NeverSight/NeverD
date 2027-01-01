//===- WasmLowering.cpp - WebAssembly functions as LowIR ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Each instruction reads its operands from the frame slots of the stack
/// heights below it and writes its result to the slot of the height it
/// leaves, so a value's slot is fixed by where it is on the stack and its
/// type. A branch to a label moves the values the label carries to the
/// slots where its frame keeps them, then jumps. Traps WebAssembly defines
/// (unreachable, an integer division by zero or overflow, a trapping float
/// conversion out of range) are the carrier's permanent undefined
/// instruction, which C reads as __builtin_trap().
//===----------------------------------------------------------------------===//

#include "neverd/lift/Wasm/WasmLowering.h"

#include "neverd/ir/NdTypes.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/Limits.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/Twine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <optional>
#include <set>

namespace neverd::wasm {
namespace {

constexpr ValueType I32 = ValueType::I32, I64 = ValueType::I64,
                    F32 = ValueType::F32, F64 = ValueType::F64,
                    V128 = ValueType::V128;

uint16_t bytesOf(ValueType T) { return uint16_t(numberTypeBytes(T)); }
bool isFloat(ValueType T) { return T == F32 || T == F64; }

llvm::Error fail(const llvm::Twine &Why) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "WebAssembly lowering: " + Why);
}

/// Local variables and block types have vector slots. Globals are scalar.
llvm::Error numbers(llvm::ArrayRef<ValueType> Types, llvm::StringRef What,
                    bool AllowVectors = false) {
  for (ValueType T : Types)
    if (!isNumberType(T) && !(AllowVectors && T == V128))
      return fail(valueTypeWithArticle(T) + " " + What + " is not lowered yet");
  return llvm::Error::success();
}

/// Where each parameter or result of a signature lives on the carrier.
struct Carrier {
  // A v128 argument is passed as four i32 words, low word first. Keep
  // the original parameter index for the operand stack and local slots.
  struct Part {
    size_t Index;
    unsigned Word;
    SourceABIValueLocation Location;
  };
  std::vector<Part> Params;
  llvm::SmallVector<SourceABIValueLocation, 2> Results;
};

llvm::Expected<Carrier> carrierOf(const FunctionType &Type) {
  Carrier C;
  unsigned Integers = 0, Floats = 0;
  int64_t Stack = 0;
  auto assign = [&](size_t Index, unsigned Word, ValueType T) {
    SourceABIValueLocation L;
    L.ValueBytes = bytesOf(T);
    if (!isFloat(T) && Integers < 8) {
      L.Kind = SourceABICarrierKind::IntegerRegister;
      L.RegisterOffset = a64reg::X0 + 8 * Integers++;
    } else if (isFloat(T) && Floats < 8) {
      L.Kind = SourceABICarrierKind::FloatingRegister;
      L.RegisterOffset = a64reg::V(Floats++);
    } else {
      L.Kind = SourceABICarrierKind::Stack;
      L.EntryStackOffset = Stack;
      Stack += 8;
    }
    C.Params.push_back({Index, Word, L});
  };
  for (size_t K = 0; K < Type.Params.size(); ++K) {
    const ValueType T = Type.Params[K];
    if (T == V128) {
      for (unsigned W = 0; W < 4; ++W)
        assign(K, W, I32);
    } else if (isNumberType(T)) {
      assign(K, 0, T);
    } else {
      return fail(valueTypeWithArticle(T) + " parameter has no carrier yet");
    }
  }
  if (Type.Results.size() > 1)
    return fail("a function of " + llvm::Twine(Type.Results.size()) +
                " results has no carrier yet");
  if (!Type.Results.empty()) {
    const ValueType T = Type.Results.front();
    if (T == V128) {
      // Reuse the carrier's unsigned 128-bit integer result convention.
      for (auto Reg : {a64reg::X0, a64reg::X1})
        C.Results.push_back({SourceABICarrierKind::IntegerRegister, Reg, 0, 8});
    } else {
      if (!isNumberType(T))
        return fail(valueTypeWithArticle(T) + " result has no carrier yet");
      SourceABIValueLocation L;
      L.ValueBytes = bytesOf(T);
      L.Kind = isFloat(T) ? SourceABICarrierKind::FloatingRegister
                          : SourceABICarrierKind::IntegerRegister;
      L.RegisterOffset = isFloat(T) ? a64reg::V(0) : a64reg::X0;
      C.Results.push_back(L);
    }
  }
  return C;
}

TypeRef sourceType(ValueType T) {
  switch (T) {
  case I32:
    return NdType::makeInt(4, true);
  case I64:
    return NdType::makeInt(8, true);
  case V128:
    return NdType::makeInt(16, false);
  case F32:
    return NdType::makeFloat(4);
  default:
    return NdType::makeFloat(8);
  }
}

NdVar location(const SourceABIValueLocation &L) {
  return NdVar::reg(L.RegisterOffset, L.ValueBytes);
}

/// A control frame of the lowering: where a branch to its label goes, and
/// where its values wait.
struct Label {
  /// The block a branch to it enters: a loop's header, another frame's
  /// continuation.
  int Target = -1;
  /// The stack height below its values, and the types its branches carry.
  uint32_t Height = 0;
  std::vector<ValueType> Carried;
  /// The types it leaves on the stack at its end.
  std::vector<ValueType> Results;
  /// An if's arm for false, until its else or end places it.
  int ElseArm = -1;
  /// Shared by the protected region's exceptional predecessors.
  int Dispatch = -1;
  Opcode Code = 0;
  /// The instruction that opened it (0 for the function's own block).
  uint32_t Opened = 0;
  /// Opened where no code runs: it has no blocks.
  bool Dead = false;
};

class Lowering {
public:
  Lowering(const Module &M, const FunctionCode &Code, const FunctionType &Type,
           Carrier Signature, const ExceptionFlow &Flow)
      : M(M), Code(Code), Type(Type), Signature(std::move(Signature)),
        Flow(Flow), Relay(Flow.Relays.count(Code.Function)) {}

  llvm::Expected<LowFunc> run();

private:
  const Module &M;
  const FunctionCode &Code;
  const FunctionType &Type;
  Carrier Signature;
  const ExceptionFlow &Flow;
  bool Relay;
  std::set<uint32_t> Rethrown;
  LowFunc F;
  int Current = -1;
  uint64_t Frame = 0;
  std::vector<ValueType> Stack;
  std::vector<Label> Labels;
  std::map<uint32_t, int> Handlers;
  // Pending is consumed on entry to a handler. A rethrow names the
  // particular catch, even if an intervening call raised another token.
  std::optional<NdVar> Pending;
  std::map<uint32_t, std::optional<NdVar>> Caught;
  int Resume = -1;
  unsigned Protected = 0;
  va_t PC = 0;
  /// The next temporary: past the locals' and the stack slots' ranges,
  /// which run() sets.
  uint64_t NextTemp = 0;

  const NdVar SP = NdVar::reg(a64reg::SP, 8);
  /// The value of each stack height the current block holds in a temporary,
  /// and whether its slot is behind it.
  struct Live {
    NdVar Value;
    bool Dirty = false;
  };
  std::vector<std::optional<Live>> Values;
  /// Whether the current position can execute.
  bool Reachable = true;

  // Each local, and each stack height's value of each type, is a
  // function-wide temporary: a variable of the whole function, not memory.
  static constexpr uint64_t LocalBase = 0x100000, StackBase = 0x400000;
  static_assert(LocalBase +
                        16 * (uint64_t(limits::loader::kMaxWasmFunctionLocals) +
                              limits::loader::kMaxWasmFunctionParams) <=
                    StackBase,
                "every local's temporary lies below the stack slots");
  NdVar localVar(uint32_t I) const {
    return NdVar::tmp(LocalBase + 16 * uint64_t(I), bytesOf(Code.Locals[I]));
  }
  NdVar stackVar(uint32_t H, ValueType T) const {
    const uint64_t Kind = T == I32 ? 0 : T == I64 ? 1 : T == F32 ? 2 : 3;
    return NdVar::tmp(StackBase + 64 * uint64_t(H) + 16 * Kind, bytesOf(T));
  }

  NdVar temp(uint16_t Bytes) {
    const NdVar V = NdVar::tmp(NextTemp, Bytes);
    NextTemp += 16;
    return V;
  }

  /// The address of the instruction at file offset \p Offset; blocks the
  /// lowering makes there take the addresses after it, in code order.
  static va_t at(uint64_t Offset) { return WasmLayout::codeAddress(Offset); }
  std::map<va_t, va_t> Made;
  int blockAt(va_t Base) {
    va_t &K = Made[Base];
    return newBlock(Base + ++K);
  }
  int newBlock(va_t Start) {
    LowBlock B;
    B.Id = int(F.Blocks.size());
    B.StartAddr = Start;
    B.EndAddr = Start;
    F.Blocks.push_back(std::move(B));
    return F.Blocks.back().Id;
  }
  /// A block made at the current instruction, in the code's order.
  int syntheticBlock() { return blockAt(PC); }
  /// A block only branches enter (a branch's moves, a trap), placed after
  /// the function's last instruction so that it lies inside no other block.
  va_t SideBase = 0;
  int sideBlock() { return newBlock(SideBase + ++SideCount); }
  va_t SideCount = 0;
  /// The block a branch to \p L's end enters, placed at that end.
  int endOf(Label &L) {
    if (L.Target < 0)
      L.Target = blockAt(
          at(Code.Instructions[Code.Instructions[L.Opened].End].Offset));
    return L.Target;
  }

  void emit(NdOp Opcode, NdVar Output, std::initializer_list<NdVar> Inputs,
            NdMemoryOrdering Ordering = NdMemoryOrdering::None) {
    LowOp O;
    O.Opcode = Opcode;
    O.MemoryOrdering = Ordering;
    // Every operation lies inside its block, as a native instruction does.
    O.Addr = std::max(PC, F.Blocks[Current].StartAddr);
    O.Output = Output;
    for (const NdVar &V : Inputs)
      O.addInput(V);
    LowBlock &B = F.Blocks[Current];
    O.Seq = uint32_t(B.Ops.size());
    B.Ops.push_back(std::move(O));
  }

  void edge(int From, int To) {
    F.Blocks[From].Succs.push_back(To);
    F.Blocks[To].Preds.push_back(From);
  }

  /// The address of the frame slot at \p Offset.
  NdVar slotAddress(int64_t Offset) {
    const NdVar A = temp(8);
    emit(NdOp::INT_ADD, A, {SP, NdVar::scalar(uint64_t(Offset), 8)});
    return A;
  }
  NdVar load(int64_t Offset, uint16_t Bytes) {
    const NdVar V = temp(Bytes);
    emit(NdOp::LOAD, V, {slotAddress(Offset)});
    return V;
  }
  void store(int64_t Offset, NdVar Value) {
    emit(NdOp::STORE, {}, {slotAddress(Offset), Value});
  }

  /// The address of the \p Bytes wide slot of the array at \p Base that the
  /// i32 on top of the stack indexes.
  NdVar slotOf(va_t Base, uint16_t Bytes) {
    const NdVar Wide = temp(8), Offset = temp(8), Address = temp(8);
    emit(NdOp::INT_ZEXT, Wide, {operand(0)});
    emit(NdOp::INT_MULT, Offset, {Wide, NdVar::scalar(Bytes, 8)});
    emit(NdOp::INT_ADD, Address, {NdVar::address(Base, 8), Offset});
    return Address;
  }

  /// The value \p Depth places below the top (0 the top): the current
  /// block's temporary, or its slot's value.
  NdVar operand(unsigned Depth) {
    const uint32_t H = uint32_t(Stack.size()) - 1 - Depth;
    if (!Values[H])
      Values[H] = Live{stackVar(H, Stack[H]), false};
    return Values[H]->Value;
  }
  void pop(unsigned N) {
    Stack.resize(Stack.size() - N);
    Values.resize(Stack.size());
  }
  void push(ValueType T, NdVar Value) {
    Stack.push_back(T);
    Values.push_back(Live{Value, true});
  }
  /// Store each value the current block changed to its slot, so that the
  /// blocks after it read them there.
  void spill() {
    for (uint32_t H = 0; H < Stack.size(); ++H)
      if (Values[H] && Values[H]->Dirty)
        emit(NdOp::COPY, stackVar(H, Stack[H]), {Values[H]->Value});
    Values.assign(Stack.size(), std::nullopt);
  }
  /// Continue in \p Block, whose values are in their slots.
  void enter(int Block) {
    Current = Block;
    Values.assign(Stack.size(), std::nullopt);
    Reachable = true;
  }

  /// Leave the current block for \p Target; the position after it is not
  /// reached until a block starts.
  void branchTo(int Target) {
    spill();
    emit(NdOp::BRANCH, {}, {NdVar::cst(F.Blocks[Target].StartAddr, 8)});
    edge(Current, Target);
    Reachable = false;
  }
  /// Leave the current block for \p Taken when \p Condition holds, else for
  /// a new block that becomes current.
  /// With no existing target, place it after the fall-through block.
  int branchIf(NdVar Condition, int Taken = -1) {
    const int Next = syntheticBlock();
    if (Taken < 0)
      Taken = syntheticBlock();
    spill();
    emit(NdOp::COND_BR, {},
         {NdVar::cst(F.Blocks[Taken].StartAddr, 8), Condition});
    const int From = Current;
    edge(From, Taken);
    edge(From, Next);
    enter(Next);
    return Taken;
  }
  /// The carrier's trap, after which nothing in the block runs.
  void trap() {
    emit(NdOp::INTRINSIC, {}, {NdVar::cst(uint64_t(Intrinsic::Udf_A64), 2)});
    Reachable = false;
  }
  // Both the wasm32 address and the memarg offset have been widened. The
  // exclusive end must fit even when the memory contains all 65536 pages.
  NdVar outsideMemory(NdVar Address, uint16_t Bytes) {
    const NdVar Pages = temp(4), WidePages = temp(8);
    const NdVar Limit = temp(8), End = temp(8), Outside = temp(1);
    emit(NdOp::LOAD, Pages,
         {NdVar::address(WasmLayout::memoryPagesAddress(0), 8)});
    emit(NdOp::INT_ZEXT, WidePages, {Pages});
    emit(NdOp::INT_MULT, Limit, {WidePages, NdVar::scalar(65536, 8)});
    emit(NdOp::INT_ADD, End, {Address, NdVar::scalar(Bytes, 8)});
    emit(NdOp::INT_LESS, Outside, {Limit, End});
    return Outside;
  }

  /// A block that traps, which a branch enters when \p Condition holds.
  void trapIf(NdVar Condition) {
    const int Trap = sideBlock();
    branchIf(Condition, Trap);
    const int Here = Current;
    const auto Kept = Values;
    Current = Trap;
    trap();
    Current = Here;
    Values = Kept;
    Reachable = true;
  }

  /// Move the \p Carried values on top of the stack down to the positions
  /// from \p Height, dropping the values between, as a frame's label or end
  /// expects them. A moved value takes its new position as one the current
  /// block holds, which the next spill writes to that position's slot; one
  /// already there keeps its state. Spill writes slots upward, and every
  /// value moves down, so no slot is written before it is read.
  void moveCarried(const std::vector<ValueType> &Carried, uint32_t Height) {
    const uint32_t N = uint32_t(Carried.size());
    const uint32_t From = uint32_t(Stack.size()) - N;
    std::vector<std::optional<Live>> Moving;
    for (uint32_t K = 0; K < N; ++K) {
      if (From == Height) {
        Moving.push_back(Values[From + K]);
      } else if (Carried[K] == V128) {
        const auto Src = vectorSlot(From + K), Dst = vectorSlot(Height + K);
        for (unsigned L = 0; L < 4; ++L)
          emit(NdOp::COPY, Dst[L], {Src[L]});
        Moving.push_back(std::nullopt);
      } else {
        Moving.push_back(Live{operand(N - 1 - K), true});
      }
    }
    Stack.resize(Height);
    Values.resize(Height);
    for (uint32_t K = 0; K < N; ++K) {
      Stack.push_back(Carried[K]);
      Values.push_back(Moving[K]);
    }
  }
  /// Branch to label \p Depth, carrying its values.
  void branchToLabel(uint32_t Depth) {
    branchToFrame(Labels[Labels.size() - 1 - Depth]);
  }
  void branchToFrame(Label &L) {
    if (L.Target < 0)
      endOf(L);
    const auto Kept = Stack;
    moveCarried(L.Carried, L.Height);
    branchTo(L.Target);
    Stack = Kept;
    Values.assign(Stack.size(), std::nullopt);
  }

  void ret() {
    if (Signature.Results.size() == 2) {
      const auto V = vectorOperand(0);
      for (unsigned K = 0; K < 2; ++K)
        emit(NdOp::CONCAT, location(Signature.Results[K]),
             {V[2 * K + 1], V[2 * K]});
    } else if (!Signature.Results.empty()) {
      const NdVar V = operand(0);
      emit(NdOp::COPY, location(Signature.Results.front()), {V});
    }
    emit(NdOp::INT_ADD, SP, {SP, NdVar::scalar(Frame, 8)});
    emit(NdOp::RETURN, {}, {});
    Reachable = false;
  }

  /// A comparison's one-byte truth, widened to the i32 WebAssembly gives.
  void pushTruth(NdVar Truth) {
    const NdVar V = temp(4);
    emit(NdOp::INT_ZEXT, V, {Truth});
    push(I32, V);
  }

  llvm::Error vectorTransfer(const Instruction &Source,
                             const Instruction &Store);
  using Words = std::array<NdVar, 4>;
  std::map<uint32_t, uint64_t> VectorSlots;
  static Words wordsAt(uint64_t Base) {
    return {NdVar::tmp(Base, 4), NdVar::tmp(Base + 4, 4),
            NdVar::tmp(Base + 8, 4), NdVar::tmp(Base + 12, 4)};
  }
  Words vectorSlot(uint32_t Height);
  Words vectorOperand(unsigned Depth) {
    return vectorSlot(uint32_t(Stack.size()) - 1 - Depth);
  }
  void pushVector(const Words &Result, unsigned Inputs);
  llvm::Error vectorMemory(const Instruction &I);
  llvm::Error vectorOp(const Instruction &I);
  llvm::Error numeric(const Instruction &I);
  llvm::Error convert(const Instruction &I);
  NdVar exceptionSlot();
  int handlerBlock(uint32_t Index);
  int exceptionDestination();
  NdVar exceptionValue(WasmLayout::Helper H, uint32_t Index, ValueType T);
  llvm::Error dispatchException(const Label &L);
  llvm::Error localThrow(const Instruction &I);
  void raiseException(const Instruction &I, llvm::ArrayRef<ValueType> Args);
  llvm::Error instruction(const Instruction &I, uint32_t Index);
  void atomicAccess(const Instruction &I);
  void prune();
};

/// A validated atomic access has exactly its natural alignment. Keep the
/// effective address wide even for wasm32: adding the immediate cannot wrap.
void Lowering::atomicAccess(const Instruction &I) {
  const unsigned Depth = I.Atomic == AtomicOp::Load              ? 0
                         : I.Atomic == AtomicOp::CompareExchange ? 2
                                                                 : 1;
  const uint16_t Bytes = uint16_t(1u << I.Align);
  auto address = [&] {
    const NdVar Wide = temp(8), Address = temp(8);
    emit(NdOp::INT_ZEXT, Wide, {operand(Depth)});
    emit(NdOp::INT_ADD, Address, {Wide, NdVar::scalar(I.Constant, 8)});
    return Address;
  };

  const NdVar A = address();
  NdVar Invalid = outsideMemory(A, Bytes);
  if (Bytes > 1) {
    const NdVar Low = temp(8), Misaligned = temp(1), Both = temp(1);
    emit(NdOp::INT_AND, Low, {A, NdVar::scalar(Bytes - 1, 8)});
    emit(NdOp::INT_NOTEQUAL, Misaligned, {Low, NdVar::scalar(0, 8)});
    emit(NdOp::BOOL_OR, Both, {Invalid, Misaligned});
    Invalid = Both;
  }
  trapIf(Invalid);

  // trapIf spilled the stack. Re-read the arguments in the success block.
  auto narrow = [&](unsigned N) {
    const NdVar V = operand(N);
    if (V.Size == Bytes)
      return V;
    const NdVar Low = temp(Bytes);
    emit(NdOp::SUBBYTES, Low, {V, NdVar::scalar(0, 4)});
    return Low;
  };
  constexpr auto Order = NdMemoryOrdering::SequentiallyConsistent;
  const NdVar Address = address(), Old = temp(Bytes);
  switch (I.Atomic) {
  case AtomicOp::Load:
    emit(NdOp::LOAD, Old, {Address}, Order);
    break;
  case AtomicOp::Store:
    emit(NdOp::STORE, {}, {Address, narrow(0)}, Order);
    pop(2);
    return;
  case AtomicOp::Add:
  case AtomicOp::Sub: {
    NdVar Delta = narrow(0);
    if (I.Atomic == AtomicOp::Sub) {
      // Modular subtraction is addition of the width-limited inverse.
      const NdVar Negated = temp(Bytes);
      emit(NdOp::INT_NEG2, Negated, {Delta});
      Delta = Negated;
    }
    emit(NdOp::ATOMIC_ADD, Old, {Address, Delta}, Order);
    break;
  }
  case AtomicOp::Exchange:
    emit(NdOp::ATOMIC_XCHG, Old, {Address, narrow(0)}, Order);
    break;
  case AtomicOp::And:
  case AtomicOp::Or:
  case AtomicOp::Xor: {
    // The carrier's LDCLR applies the complement of its argument. Invert
    // the mask at the access width so the single RMW computes old & mask.
    NdVar Bits = narrow(0);
    if (I.Atomic == AtomicOp::And) {
      const NdVar Inverse = temp(Bytes);
      emit(NdOp::INT_NOT, Inverse, {Bits});
      Bits = Inverse;
    }
    const auto Id = I.Atomic == AtomicOp::And  ? Intrinsic::A64_AtomicAnd
                    : I.Atomic == AtomicOp::Or ? Intrinsic::A64_AtomicOr
                                               : Intrinsic::A64_AtomicXor;
    emit(NdOp::INTRINSIC, Old,
         {NdVar::cst(uint64_t(Id), 2), Bits, Address, NdVar::scalar(Bytes, 2),
          NdVar::scalar(5, 1)},
         Order);
    break;
  }
  case AtomicOp::CompareExchange:
    emit(NdOp::ATOMIC_CMPXCHG, Old, {Address, narrow(1), narrow(0)}, Order);
    break;
  case AtomicOp::None:
    llvm_unreachable("expected an atomic memory access");
  }
  pop(Depth + 1);
  if (Bytes < bytesOf(I.Operand)) {
    const NdVar Wide = temp(bytesOf(I.Operand));
    emit(NdOp::INT_ZEXT, Wide, {Old});
    push(I.Operand, Wide);
  } else {
    push(I.Operand, Old);
  }
}

llvm::Error Lowering::numeric(const Instruction &I) {
  const Opcode C = I.Code;
  // i32 and i64 share layouts: i64 opcodes lie 0x12 above the i32 ones for
  // arithmetic and 0x0B above for comparisons.
  const bool Wide = (C >= 0x50 && C <= 0x5A) || (C >= 0x79 && C <= 0x8A);
  const ValueType T = Wide ? I64 : I32;
  const uint16_t Bytes = bytesOf(T);
  const uint64_t Bits = 8 * Bytes;
  if (C == 0x45 || C == 0x50) { // eqz
    const NdVar A = operand(0);
    pop(1);
    const NdVar Truth = temp(1);
    emit(NdOp::INT_EQUAL, Truth, {A, NdVar::scalar(0, Bytes)});
    pushTruth(Truth);
    return llvm::Error::success();
  }
  if ((C >= 0x46 && C <= 0x4F) || (C >= 0x51 && C <= 0x5A)) {
    const unsigned K = C - (Wide ? 0x51 : 0x46);
    const NdVar B = operand(0), A = operand(1);
    pop(2);
    // eq ne lt_s lt_u gt_s gt_u le_s le_u ge_s ge_u
    static const NdOp Ops[] = {NdOp::INT_EQUAL,      NdOp::INT_NOTEQUAL,
                               NdOp::INT_SLESS,      NdOp::INT_LESS,
                               NdOp::INT_SLESS,      NdOp::INT_LESS,
                               NdOp::INT_SLESSEQUAL, NdOp::INT_LESSEQUAL,
                               NdOp::INT_SLESSEQUAL, NdOp::INT_LESSEQUAL};
    const bool Swap = K == 4 || K == 5 || K == 8 || K == 9;
    const NdVar Truth = temp(1);
    if (Swap)
      emit(Ops[K], Truth, {B, A});
    else
      emit(Ops[K], Truth, {A, B});
    pushTruth(Truth);
    return llvm::Error::success();
  }
  if ((C >= 0x67 && C <= 0x69) || (C >= 0x79 && C <= 0x7B)) {
    const unsigned K = C - (Wide ? 0x79 : 0x67);
    const NdVar A = operand(0);
    pop(1);
    const NdVar R = temp(Bytes);
    if (K == 0) {
      emit(NdOp::LZCOUNT, R, {A});
    } else if (K == 2) {
      emit(NdOp::POPCOUNT, R, {A});
    } else {
      // ctz(a) = popcount((a & -a) - 1), which is the width for zero.
      const NdVar Negated = temp(Bytes), Low = temp(Bytes), Below = temp(Bytes);
      emit(NdOp::INT_NEG2, Negated, {A});
      emit(NdOp::INT_AND, Low, {A, Negated});
      emit(NdOp::INT_SUB, Below, {Low, NdVar::scalar(1, Bytes)});
      emit(NdOp::POPCOUNT, R, {Below});
    }
    push(T, R);
    return llvm::Error::success();
  }
  const unsigned K = C - (Wide ? 0x7C : 0x6A);
  if (K >= 3 && K <= 6) {
    // The checks branch, so the operands stay on the stack until after them
    // and are read again in the block that divides.
    const NdVar Zero = temp(1);
    emit(NdOp::INT_EQUAL, Zero, {operand(0), NdVar::scalar(0, Bytes)});
    trapIf(Zero);
    const uint64_t AllOnes = Bits == 64 ? ~uint64_t(0) : 0xFFFFFFFFu;
    if (K == 3) {
      // INT_MIN / -1 overflows.
      const NdVar Minimum = temp(1), MinusOne = temp(1), Both = temp(1);
      emit(NdOp::INT_EQUAL, Minimum,
           {operand(1), NdVar::scalar(uint64_t(1) << (Bits - 1), Bytes)});
      emit(NdOp::INT_EQUAL, MinusOne,
           {operand(0), NdVar::scalar(AllOnes, Bytes)});
      emit(NdOp::BOOL_AND, Both, {Minimum, MinusOne});
      trapIf(Both);
    }
    const NdVar B = operand(0), A = operand(1);
    pop(2);
    const NdVar R = temp(Bytes);
    if (K == 5) {
      // a % -1 is 0, INT_MIN % -1 too, which C's remainder would overflow.
      const NdVar MinusOne = temp(1), Divisor = temp(Bytes);
      emit(NdOp::INT_EQUAL, MinusOne, {B, NdVar::scalar(AllOnes, Bytes)});
      emit(NdOp::SELECT, Divisor, {MinusOne, NdVar::scalar(1, Bytes), B});
      emit(NdOp::INT_SREM, R, {A, Divisor});
    } else {
      emit(K == 3   ? NdOp::INT_SDIV
           : K == 4 ? NdOp::INT_DIV
                    : NdOp::INT_REM,
           R, {A, B});
    }
    push(T, R);
    return llvm::Error::success();
  }
  const NdVar B = operand(0), A = operand(1);
  pop(2);
  const NdVar R = temp(Bytes);
  const auto Masked = [&]() {
    const NdVar N = temp(Bytes);
    emit(NdOp::INT_AND, N, {B, NdVar::scalar(Bits - 1, Bytes)});
    return N;
  };
  switch (K) {
  case 0:
    emit(NdOp::INT_ADD, R, {A, B});
    break;
  case 1:
    emit(NdOp::INT_SUB, R, {A, B});
    break;
  case 2:
    emit(NdOp::INT_MULT, R, {A, B});
    break;
  case 7:
    emit(NdOp::INT_AND, R, {A, B});
    break;
  case 8:
    emit(NdOp::INT_OR, R, {A, B});
    break;
  case 9:
    emit(NdOp::INT_XOR, R, {A, B});
    break;
  case 10:
    emit(NdOp::INT_LEFT, R, {A, Masked()});
    break;
  case 11:
    emit(NdOp::INT_ASHR, R, {A, Masked()});
    break;
  case 12:
    emit(NdOp::INT_RIGHT, R, {A, Masked()});
    break;
  case 13:   // rotl
  case 14: { // rotr
    // (a << n) | (a >> ((width - n) & (width - 1))), n masked.
    const NdVar N = Masked(), Rest = temp(Bytes), Back = temp(Bytes),
                One = temp(Bytes), Two = temp(Bytes);
    emit(NdOp::INT_SUB, Rest, {NdVar::scalar(Bits, Bytes), N});
    emit(NdOp::INT_AND, Back, {Rest, NdVar::scalar(Bits - 1, Bytes)});
    emit(K == 13 ? NdOp::INT_LEFT : NdOp::INT_RIGHT, One, {A, N});
    emit(K == 13 ? NdOp::INT_RIGHT : NdOp::INT_LEFT, Two, {A, Back});
    emit(NdOp::INT_OR, R, {One, Two});
    break;
  }
  default:
    return fail(opcodeName(C) + " is not lowered");
  }
  push(T, R);
  return llvm::Error::success();
}

llvm::Error exceptionFailure(const Instruction &I, llvm::StringRef Why) {
  return fail("exception handling (" + opcodeName(I.Code) +
              ") at file offset 0x" + llvm::utohexstr(I.Offset, true) + ": " +
              Why);
}

// All exceptional exits of the same protected region share a dispatcher.
// A trap never sets a token. For a catchable exception the host supplies a
// nonzero opaque identity, distinct from the tag and from its payload.
using Helper = WasmLayout::Helper;

NdVar Lowering::exceptionSlot() {
  const NdVar Slot = temp(8);
  F.FunctionTemporaries.push_back({Slot.Offset, 8});
  return Slot;
}

int Lowering::handlerBlock(uint32_t Index) {
  auto [It, New] = Handlers.try_emplace(Index, -1);
  if (New)
    It->second = blockAt(at(Code.Instructions[Index].Offset));
  return It->second;
}

// A delegate counts all outer labels, even ordinary blocks and handlers.
// A catch itself can throw only into a still enclosing protected region.
int Lowering::exceptionDestination() {
  if (!Pending)
    Pending = exceptionSlot();
  for (size_t K = Labels.size(); K;) {
    Label &L = Labels[--K];
    if (L.Code != 0x06)
      continue;
    const auto &Try = Code.Instructions[L.Opened];
    const auto &End = Code.Instructions[Try.End];
    if (End.Code == 0x18) {
      K -= End.Index;
      continue;
    }
    if (Try.Targets.empty())
      continue;
    if (L.Dispatch < 0)
      L.Dispatch = blockAt(at(Code.Instructions[Try.Targets.front()].Offset));
    return L.Dispatch;
  }
  if (Resume < 0) {
    const int Saved = Current;
    Current = Resume = sideBlock();
    emit(NdOp::COPY, NdVar::reg(a64reg::X0, 8), {*Pending});
    if (Relay) {
      // The caller consumes the token before observing the normal result.
      // The carrier still needs an initialized return register on this edge.
      emit(NdOp::CALL, {},
           {NdVar::cst(WasmLayout::helperAddress(Helper::Publish), 8)});
      for (const auto &Result : Signature.Results)
        emit(NdOp::COPY, location(Result),
             {NdVar::scalar(0, Result.ValueBytes)});
      emit(NdOp::INT_ADD, SP, {SP, NdVar::scalar(Frame, 8)});
      emit(NdOp::RETURN, {}, {});
      Current = Saved;
      return Resume;
    }
    const va_t Target = WasmLayout::helperAddress(Helper::Resume);
    emit(NdOp::CALL, {}, {NdVar::cst(Target, 8)});
    auto &B = F.Blocks[Current];
    LowInstructionBoundary Boundary;
    Boundary.Address = B.Ops.back().Addr;
    Boundary.Size = 1;
    Boundary.FirstOp = B.Ops.size() - 1;
    Boundary.OpCount = 1;
    Boundary.Control = LowInstructionControl::Call;
    Boundary.ControlFlags =
        LowInstructionControlFlag::Call | LowInstructionControlFlag::NoReturn;
    Boundary.Immediate = Target;
    B.InstructionBoundaries.push_back(std::move(Boundary));
    Current = Saved;
  }
  return Resume;
}

// Read an attribute of the caught exception. The second argument is the
// module-local tag index for an identity test or the payload ordinal.
NdVar Lowering::exceptionValue(Helper H, uint32_t Index, ValueType T) {
  emit(NdOp::COPY, NdVar::reg(a64reg::X0, 8), {*Pending});
  emit(NdOp::COPY, NdVar::reg(a64reg::X0 + 8, 4), {NdVar::scalar(Index, 4)});
  emit(NdOp::CALL, {}, {NdVar::cst(WasmLayout::helperAddress(H), 8)});
  const NdVar V = temp(bytesOf(T));
  emit(NdOp::COPY, V,
       {NdVar::reg(isFloat(T) ? a64reg::V(0) : a64reg::X0, bytesOf(T))});
  return V;
}

llvm::Error Lowering::dispatchException(const Label &L) {
  // At the first catch all throwing sites are known and the incoming
  // stack prefix is in its slots. Test tags in source order: imported
  // names can identify the same tag. Extract values only on a match.
  enter(L.Dispatch);
  for (uint32_t H : Code.Instructions[L.Opened].Targets) {
    const auto &Catch = Code.Instructions[H];
    if (Catch.Code == 0x19) {
      branchTo(handlerBlock(H));
      return llvm::Error::success();
    }
    const auto &Args = M.Types[M.TagTypes[Catch.Index]].Params;
    if (auto E = numbers(Args, "exception payload"))
      return E;
    const NdVar Matched = exceptionValue(Helper::Matches, Catch.Index, I32);
    const NdVar Miss = temp(1);
    emit(NdOp::INT_EQUAL, Miss, {Matched, NdVar::scalar(0, 4)});
    const int Next = branchIf(Miss);
    for (uint32_t K = 0; K < Args.size(); ++K) {
      const ValueType T = Args[K];
      const Helper Read = T == I32   ? Helper::PayloadI32
                          : T == I64 ? Helper::PayloadI64
                          : T == F32 ? Helper::PayloadF32
                                     : Helper::PayloadF64;
      const NdVar Value = exceptionValue(Read, K, T);
      emit(NdOp::COPY, stackVar(L.Height + K, T), {Value});
    }
    branchTo(handlerBlock(H));
    enter(Next);
  }
  branchTo(exceptionDestination());
  return llvm::Error::success();
}

void Lowering::raiseException(const Instruction &I,
                              llvm::ArrayRef<ValueType> Args) {
  const int Target = exceptionDestination();
  spill();
  emit(NdOp::COPY, NdVar::reg(a64reg::X0, 4), {NdVar::scalar(I.Index, 4)});
  emit(NdOp::CALL, {},
       {NdVar::cst(WasmLayout::helperAddress(Helper::NewException), 8)});
  emit(NdOp::COPY, *Pending, {NdVar::reg(a64reg::X0, 8)});
  for (unsigned K = 0; K < Args.size(); ++K) {
    // Preserve the original bits, including NaN payloads and signed zero.
    auto Bits = operand(unsigned(Args.size() - 1 - K));
    if (Bits.Size < 8) {
      auto Wide = temp(8);
      emit(NdOp::INT_ZEXT, Wide, {Bits});
      Bits = Wide;
    }
    emit(NdOp::COPY, NdVar::reg(a64reg::X0, 8), {*Pending});
    emit(NdOp::COPY, NdVar::reg(a64reg::X0 + 8, 4), {NdVar::scalar(K, 4)});
    emit(NdOp::COPY, NdVar::reg(a64reg::X0 + 16, 8), {Bits});
    emit(NdOp::CALL, {},
         {NdVar::cst(WasmLayout::helperAddress(Helper::SetPayloadBits), 8)});
  }
  branchTo(Target);
}

llvm::Error Lowering::localThrow(const Instruction &I) {
  const auto &Args = M.Types[M.TagTypes[I.Index]].Params;
  if (auto E = numbers(Args, "exception payload"))
    return E;
  for (size_t K = Labels.size(); K;) {
    const Label &L = Labels[--K];
    if (L.Code != 0x06)
      continue;
    const auto &Try = Code.Instructions[L.Opened];
    const auto &End = Code.Instructions[Try.End];
    if (End.Code == 0x18) {
      K -= End.Index; // The closing try has already been skipped.
      continue;
    }
    for (uint32_t H : Try.Targets) {
      const auto &Catch = Code.Instructions[H];
      if (Catch.Code == 0x07 && Catch.Index != I.Index) {
        if (Catch.Index < M.ImportedTags && I.Index < M.ImportedTags &&
            M.TypeIdentities[M.TagTypes[Catch.Index]] ==
                M.TypeIdentities[M.TagTypes[I.Index]])
          return exceptionFailure(I, "distinct imported tags may alias");
        continue;
      }
      if (Rethrown.count(H)) {
        raiseException(I, Args);
        return llvm::Error::success();
      }
      // Local handlers without rethrows need only the scalar payload.
      Caught.emplace(H, std::nullopt);
      const auto Kept = Stack;
      if (Catch.Code == 0x07)
        moveCarried(Args, L.Height);
      else
        pop(unsigned(Stack.size() - L.Height));
      branchTo(handlerBlock(H));
      Stack = Kept;
      Values.assign(Stack.size(), std::nullopt);
      return llvm::Error::success();
    }
  }
  raiseException(I, Args);
  return llvm::Error::success();
}

llvm::Error Lowering::convert(const Instruction &I) {
  const Opcode C = I.Code;
  const ValueType From = Stack.back();
  const bool Truncation = (C >= 0xA8 && C <= 0xAB) ||
                          (C >= 0xAE && C <= 0xB1) ||
                          (C >= 0xFC00 && C <= 0xFC07);
  NdVar A = operand(0);
  if (!Truncation)
    pop(1);
  const auto Result = [&](ValueType T, NdOp Op) {
    const NdVar R = temp(bytesOf(T));
    emit(Op, R, {A});
    push(T, R);
  };
  switch (C) {
  case 0xA7: { // i32.wrap_i64
    const NdVar R = temp(4);
    emit(NdOp::SUBBYTES, R, {A, NdVar::scalar(0, 4)});
    push(I32, R);
    return llvm::Error::success();
  }
  case 0xAC:
    Result(I64, NdOp::INT_SEXT);
    return llvm::Error::success();
  case 0xAD:
    Result(I64, NdOp::INT_ZEXT);
    return llvm::Error::success();
  case 0xC0:   // i32.extend8_s
  case 0xC1:   // i32.extend16_s
  case 0xC2:   // i64.extend8_s
  case 0xC3:   // i64.extend16_s
  case 0xC4: { // i64.extend32_s
    const uint16_t Narrow = C == 0xC0 || C == 0xC2 ? 1 : C == 0xC4 ? 4 : 2;
    const ValueType T = C <= 0xC1 ? I32 : I64;
    const NdVar Low = temp(Narrow), R = temp(bytesOf(T));
    emit(NdOp::SUBBYTES, Low, {A, NdVar::scalar(0, 4)});
    emit(NdOp::INT_SEXT, R, {Low});
    push(T, R);
    return llvm::Error::success();
  }
  case 0xB2:
  case 0xB4:
    Result(F32, NdOp::FLOAT_INT2FLOAT);
    return llvm::Error::success();
  case 0xB3:
  case 0xB5:
    Result(F32, NdOp::FLOAT_UINT2FLOAT);
    return llvm::Error::success();
  case 0xB7:
  case 0xB9:
    Result(F64, NdOp::FLOAT_INT2FLOAT);
    return llvm::Error::success();
  case 0xB8:
  case 0xBA:
    Result(F64, NdOp::FLOAT_UINT2FLOAT);
    return llvm::Error::success();
  case 0xB6:
    Result(F32, NdOp::FLOAT_FLOAT2FLOAT);
    return llvm::Error::success();
  case 0xBB:
    Result(F64, NdOp::FLOAT_FLOAT2FLOAT);
    return llvm::Error::success();
  case 0xBC:
  case 0xBD:
  case 0xBE:
  case 0xBF: { // reinterpret: the same bits
    const ValueType T = C == 0xBC   ? I32
                        : C == 0xBD ? I64
                        : C == 0xBE ? F32
                                    : F64;
    const NdVar R = temp(bytesOf(T));
    emit(NdOp::COPY, R, {A});
    push(T, R);
    return llvm::Error::success();
  }
  default:
    break;
  }
  // Truncations: trapping (0xA8-0xB1) or saturating (0xFC00-0xFC07).
  const bool Saturating = C >= 0xFC00;
  const unsigned K = Saturating  ? C - 0xFC00
                     : C <= 0xAB ? C - 0xA8
                                 : C - 0xAE + 4;
  const ValueType T = K < 4 ? I32 : I64;
  const bool Signed = !(K & 1);
  const uint16_t Bytes = bytesOf(T);
  const unsigned N = 8 * Bytes;
  const uint16_t FB = bytesOf(From);
  // The bounds a value must lie strictly between: for a signed N-bit result
  // -2^(N-1) - 1 and 2^(N-1); the float below -2^(N-1) when that bound does
  // not exist in the format; for an unsigned one -1 and 2^N.
  const auto Bound = [&](double Value) {
    uint64_t Pattern = 0;
    if (FB == 4) {
      const float V = float(Value);
      uint32_t P;
      static_assert(sizeof(P) == sizeof(V));
      std::memcpy(&P, &V, 4);
      Pattern = P;
    } else {
      std::memcpy(&Pattern, &Value, 8);
    }
    return NdVar::scalar(Pattern, FB);
  };
  const double High =
      Signed ? std::ldexp(1.0, int(N) - 1) : std::ldexp(1.0, int(N));
  // The low bound is exclusive: -2^(N-1) - 1 where the format holds it (f64
  // for N = 32), else the next float below -2^(N-1), which is also invalid.
  double Low = -1.0;
  bool LowInclusive = false;
  if (Signed) {
    Low = -std::ldexp(1.0, int(N) - 1);
    if (FB == 8 && N == 32)
      Low -= 1.0;
    else
      LowInclusive = true;
  }
  const NdVar Above = temp(1), Below = temp(1), Valid = temp(1);
  emit(LowInclusive ? NdOp::FLOAT_LESSEQUAL : NdOp::FLOAT_LESS, Above,
       {Bound(Low), A});
  emit(NdOp::FLOAT_LESS, Below, {A, Bound(High)});
  emit(NdOp::BOOL_AND, Valid, {Above, Below});
  const NdOp Truncate = Signed ? NdOp::FLOAT_FLOAT2INT : NdOp::FLOAT_FLOAT2UINT;
  if (!Saturating) {
    const NdVar Invalid = temp(1);
    emit(NdOp::BOOL_NOT, Invalid, {Valid});
    trapIf(Invalid);
    A = operand(0);
    pop(1);
    const NdVar R = temp(Bytes);
    emit(Truncate, R, {A});
    push(T, R);
    return llvm::Error::success();
  }
  // Saturating: NaN gives 0, a value below the range its minimum, one above
  // its maximum; only an in-range value is converted.
  const uint32_t Height = uint32_t(Stack.size()) - 1;
  const int Convert = sideBlock();
  branchIf(Valid, Convert);
  const int Join = syntheticBlock();
  A = operand(0);
  const NdVar IsNaN = temp(1), Negative = temp(1);
  emit(NdOp::FLOAT_ISNAN, IsNaN, {A});
  emit(NdOp::FLOAT_LESS, Negative, {A, Bound(0.0)});
  const uint64_t Minimum = Signed ? uint64_t(1) << (N - 1) : 0;
  const uint64_t Maximum =
      Signed ? (uint64_t(1) << (N - 1)) - 1
             : (N == 64 ? ~uint64_t(0) : (uint64_t(1) << N) - 1);
  const NdVar Edge = temp(Bytes), Saturated = temp(Bytes);
  emit(
      NdOp::SELECT, Edge,
      {Negative, NdVar::scalar(Minimum, Bytes), NdVar::scalar(Maximum, Bytes)});
  emit(NdOp::SELECT, Saturated, {IsNaN, NdVar::scalar(0, Bytes), Edge});
  // The result's slot, at the operand's height with the result's type.
  pop(1);
  emit(NdOp::COPY, stackVar(Height, T), {Saturated});
  branchTo(Join);
  Stack.push_back(From);
  enter(Convert);
  A = operand(0);
  pop(1);
  const NdVar R = temp(Bytes);
  emit(Truncate, R, {A});
  emit(NdOp::COPY, stackVar(Height, T), {R});
  branchTo(Join);
  Stack.push_back(T);
  enter(Join);
  return llvm::Error::success();
}

/// A load immediately consumed by a store is a snapshot even if the two
/// regions overlap. Use the same memmove as memory.copy. Compute addresses
/// again after each trap edge, since it spills the operand stack.
llvm::Error Lowering::vectorTransfer(const Instruction &Source,
                                     const Instruction &Store) {
  const bool Copy = Source.Code == 0xFD00;
  const Limits *Memory = M.memory(0);
  if (Store.Index != 0 || (Copy && Source.Index != 0) || !Memory ||
      Memory->Is64 || Memory->Shared)
    return fail("v128 transport requires unshared wasm32 memory 0 at 0x" +
                llvm::utohexstr(Source.Offset));
  auto address = [&](unsigned Depth, const Instruction &I) {
    const NdVar Wide = temp(8), Address = temp(8);
    emit(NdOp::INT_ZEXT, Wide, {operand(Depth)});
    emit(NdOp::INT_ADD, Address, {Wide, NdVar::scalar(I.Constant, 8)});
    return Address;
  };
  if (Copy)
    trapIf(outsideMemory(address(0, Source), 16));
  PC = at(Store.Offset);
  trapIf(outsideMemory(address(Copy ? 1 : 0, Store), 16));
  const NdVar Destination = address(Copy ? 1 : 0, Store);
  if (Copy) {
    const NdVar Input = address(0, Source);
    pop(2);
    emit(NdOp::COPY, NdVar::reg(a64reg::X0, 8), {Destination});
    emit(NdOp::COPY, NdVar::reg(a64reg::X1, 8), {Input});
    emit(NdOp::COPY, NdVar::reg(a64reg::X2, 8), {NdVar::scalar(16, 8)});
    emit(NdOp::CALL, {},
         {NdVar::cst(WasmLayout::helperAddress(WasmLayout::Helper::MemoryCopy),
                     8)});
  } else {
    pop(1);
    const NdVar High = temp(8);
    emit(NdOp::INT_ADD, High, {Destination, NdVar::scalar(8, 8)});
    emit(NdOp::STORE, {}, {Destination, NdVar::scalar(Source.Constant, 8)});
    emit(NdOp::STORE, {}, {High, NdVar::scalar(Source.ConstantHigh, 8)});
  }
  return llvm::Error::success();
}

/// Vector stack entries live in four independent 32-bit function temporaries.
/// Unlike scalar Live entries, their slots are always current, including at
/// trap edges. Branches move them in increasing order, just like scalars.
Lowering::Words Lowering::vectorSlot(uint32_t Height) {
  uint64_t &Base = VectorSlots[Height];
  if (!Base) {
    Base = NextTemp;
    NextTemp += 16;
    F.FunctionTemporaries.push_back({Base, 16});
  }
  return wordsAt(Base);
}

void Lowering::pushVector(const Words &Result, unsigned Inputs) {
  pop(Inputs);
  const auto Slot = vectorSlot(uint32_t(Stack.size()));
  Stack.push_back(V128);
  Values.push_back(std::nullopt);
  for (unsigned L = 0; L < 4; ++L)
    emit(NdOp::COPY, Slot[L], {Result[L]});
}

llvm::Error Lowering::vectorMemory(const Instruction &I) {
  const Limits *Memory = M.memory(0);
  if (I.Index != 0 || !Memory || Memory->Is64 || Memory->Shared)
    return fail(opcodeName(I.Code) +
                " requires unshared wasm32 memory 0 at 0x" +
                llvm::utohexstr(I.Offset));
  const bool ZeroLoad = I.Code == 0xFD5C || I.Code == 0xFD5D;
  const bool Splat = I.Code >= 0xFD07 && I.Code <= 0xFD0A;
  const unsigned Depth = I.Code == 0xFD00 || ZeroLoad || Splat ? 0 : 1;
  const unsigned Bytes = I.AccessBytes;
  auto address = [&] {
    const NdVar Wide = temp(8), A = temp(8);
    emit(NdOp::INT_ZEXT, Wide, {operand(Depth)});
    emit(NdOp::INT_ADD, A, {Wide, NdVar::scalar(I.Constant, 8)});
    return A;
  };
  trapIf(outsideMemory(address(), Bytes));
  const NdVar Base = address();
  const bool Load = I.PushesValue;
  Words V{};
  if (Depth)
    V = vectorOperand(0);
  else if (ZeroLoad)
    V.fill(NdVar::scalar(0, 4));
  // Sub-word lanes must not touch an adjacent byte, even on a memory
  // boundary. Read or replace the little-endian field in its 32-bit word.
  if (Bytes < 4) {
    const unsigned Offset = I.Lane * Bytes;
    NdVar &Word = V[Offset / 4];
    const auto Narrow = temp(Bytes);
    if (!Load) {
      emit(NdOp::SUBBYTES, Narrow, {Word, NdVar::scalar(Offset % 4, 4)});
      emit(NdOp::STORE, {}, {Base, Narrow});
      pop(2);
      return llvm::Error::success();
    }
    emit(NdOp::LOAD, Narrow, {Base});
    const auto Extended = temp(4);
    emit(NdOp::INT_ZEXT, Extended, {Narrow});
    if (Splat) {
      const auto Broadcast = temp(4);
      emit(NdOp::INT_MULT, Broadcast,
           {Extended, NdVar::scalar(Bytes == 1 ? 0x01010101 : 0x00010001, 4)});
      V.fill(Broadcast);
    } else {
      const unsigned Shift = (Offset % 4) * 8;
      const uint32_t Mask = (Bytes == 1 ? 0xffu : 0xffffu) << Shift;
      const auto Rest = temp(4), Field = temp(4);
      emit(NdOp::INT_AND, Rest, {Word, NdVar::scalar(~Mask, 4)});
      emit(NdOp::INT_LEFT, Field, {Extended, NdVar::scalar(Shift, 4)});
      Word = temp(4);
      emit(NdOp::INT_OR, Word, {Rest, Field});
    }
    pushVector(V, Depth + 1);
    return llvm::Error::success();
  }
  for (unsigned K = 0; K < Bytes / 4; ++K) {
    NdVar A = Base;
    if (K) {
      A = temp(8);
      emit(NdOp::INT_ADD, A, {Base, NdVar::scalar(4 * K, 8)});
    }
    NdVar &Word = V[I.Lane * (Bytes / 4) + K];
    if (Load) {
      Word = temp(4);
      emit(NdOp::LOAD, Word, {A});
    } else
      emit(NdOp::STORE, {}, {A, Word});
  }
  if (Splat)
    for (unsigned K = Bytes / 4; K < V.size(); ++K)
      V[K] = V[K % (Bytes / 4)];
  if (Load)
    pushVector(V, Depth + 1);
  else
    pop(2);
  return llvm::Error::success();
}

llvm::Error Lowering::vectorOp(const Instruction &I) {
  if (I.AccessBytes)
    return vectorMemory(I);
  const Opcode C = I.Code;
  Words R{};
  auto binary = [&](NdOp Op, NdVar A, NdVar B) {
    const NdVar V = temp(4);
    emit(Op, V, {A, B});
    return V;
  };
  const auto wideLane = [&](const Words &V, unsigned L) {
    const auto Wide = temp(8);
    emit(NdOp::CONCAT, Wide, {V[2 * L + 1], V[2 * L]});
    return Wide;
  };
  unsigned Inputs = 1;
  switch (C) {
  case 0x20: // local.get
    R = wordsAt(LocalBase + 16 * uint64_t(I.Index));
    Inputs = 0;
    break;
  case 0x21:
  case 0x22: {
    const auto Local = wordsAt(LocalBase + 16 * uint64_t(I.Index));
    const auto V = vectorOperand(0);
    for (unsigned L = 0; L < 4; ++L)
      emit(NdOp::COPY, Local[L], {V[L]});
    if (C == 0x21)
      pop(1);
    return llvm::Error::success();
  }
  case 0x1B:
  case 0x1C: {
    const NdVar Truth = temp(1);
    emit(NdOp::INT_NOTEQUAL, Truth, {operand(0), NdVar::scalar(0, 4)});
    const auto A = vectorOperand(2), B = vectorOperand(1);
    Inputs = 3;
    for (unsigned L = 0; L < 4; ++L) {
      R[L] = temp(4);
      emit(NdOp::SELECT, R[L], {Truth, A[L], B[L]});
    }
    break;
  }
  case 0xFD0C:
    Inputs = 0;
    for (unsigned L = 0; L < 4; ++L)
      R[L] = NdVar::scalar(I.vectorWord(L), 4);
    break;
  case 0xFD11:
  case 0xFD13:
    R.fill(operand(0));
    break;
  case 0xFD1D: {
    const auto V = wideLane(vectorOperand(0), I.Lane);
    pop(1);
    push(I64, V);
    return llvm::Error::success();
  }
  case 0xFDA4: {
    const auto V = vectorOperand(0);
    NdVar Mask = NdVar::scalar(0, 4);
    for (unsigned L = 0; L < 4; ++L) {
      const auto Bit = binary(NdOp::INT_RIGHT, V[L], NdVar::scalar(31, 4));
      Mask = binary(NdOp::INT_OR, Mask,
                    binary(NdOp::INT_LEFT, Bit, NdVar::scalar(L, 4)));
    }
    pop(1);
    push(I32, Mask);
    return llvm::Error::success();
  }
  case 0xFD1B:
  case 0xFD1F: {
    // Snapshot the scalar before a following vector reuses the same height.
    const NdVar V = temp(4);
    emit(NdOp::COPY, V, {vectorOperand(0)[I.Lane]});
    pop(1);
    push(I.Operand, V);
    return llvm::Error::success();
  }
  case 0xFD1C:
  case 0xFD20:
    Inputs = 2;
    R = vectorOperand(1);
    R[I.Lane] = operand(0);
    break;
  case 0xFD0D: {
    Inputs = 2;
    const auto A = vectorOperand(1), B = vectorOperand(0);
    // A shuffle may select bytes from either input in any order. Gather
    // all words before writing any slot, even for a whole-word permutation.
    for (unsigned L = 0; L < 4; ++L) {
      const uint32_t Mask = I.vectorWord(L);
      for (unsigned J = 0; J < 4; ++J) {
        const unsigned N = (Mask >> (8 * J)) & 255;
        NdVar V = (N < 16 ? A : B)[(N / 4) % 4];
        if (J == 0 && N % 4 == 0 && Mask == 0x03020100u + N * 0x01010101u) {
          R[L] = temp(4);
          emit(NdOp::COPY, R[L], {V});
          break;
        }
        if (N % 4)
          V = binary(NdOp::INT_RIGHT, V, NdVar::scalar(8 * (N % 4), 4));
        V = binary(NdOp::INT_AND, V, NdVar::scalar(255, 4));
        if (J)
          V = binary(NdOp::INT_LEFT, V, NdVar::scalar(8 * J, 4));
        R[L] = J ? binary(NdOp::INT_OR, R[L], V) : V;
      }
    }
    break;
  }
  case 0xFD52: {
    Inputs = 3;
    const auto A = vectorOperand(2), B = vectorOperand(1),
               Mask = vectorOperand(0);
    for (unsigned L = 0; L < 4; ++L) {
      const NdVar Difference = binary(NdOp::INT_XOR, A[L], B[L]);
      R[L] = binary(NdOp::INT_XOR, B[L],
                    binary(NdOp::INT_AND, Mask[L], Difference));
    }
    break;
  }
  case 0xFD87:
  case 0xFD88:
  case 0xFD89:
  case 0xFD8A:
  case 0xFDA7:
  case 0xFDA8:
  case 0xFDA9:
  case 0xFDAA: {
    const auto V = vectorOperand(0);
    const unsigned Bytes = C < 0xFDA7 ? 1 : 2;
    const unsigned Mode = C - (Bytes == 1 ? 0xFD87 : 0xFDA7);
    const unsigned Half = Mode % 2;
    const auto Extend = Mode < 2 ? NdOp::INT_SEXT : NdOp::INT_ZEXT;
    // Each half contains two words. Widen every element before packing,
    // including the upper byte of a pair whose lower byte is negative.
    for (unsigned L = 0; L < 4; ++L) {
      const auto Word = V[2 * Half + L / 2];
      auto widen = [&](unsigned K) {
        const auto Input = temp(Bytes), Output = temp(2 * Bytes);
        emit(NdOp::SUBBYTES, Input, {Word, NdVar::scalar(2 * (L % 2) + K, 4)});
        emit(Extend, Output, {Input});
        return Output;
      };
      const auto Low = widen(0);
      if (Bytes == 2)
        R[L] = Low;
      else {
        const auto High = widen(1);
        R[L] = temp(4);
        emit(NdOp::CONCAT, R[L], {High, Low});
      }
    }
    break;
  }
  case 0xFDAB:
  case 0xFDAC:
  case 0xFDAD: {
    Inputs = 2;
    const auto V = vectorOperand(1);
    const NdVar Shift = binary(NdOp::INT_AND, operand(0), NdVar::scalar(31, 4));
    const auto Op = C == 0xFDAB   ? NdOp::INT_LEFT
                    : C == 0xFDAC ? NdOp::INT_ASHR
                                  : NdOp::INT_RIGHT;
    for (unsigned L = 0; L < 4; ++L)
      R[L] = binary(Op, V[L], Shift);
    break;
  }
  case 0xFD4D:
  case 0xFDE1: {
    // f32x4.neg flips only the sign bit, including for NaNs and zeros.
    const auto V = vectorOperand(0);
    const auto Mask = NdVar::scalar(C == 0xFD4D ? UINT32_MAX : 0x80000000u, 4);
    for (unsigned L = 0; L < 4; ++L)
      R[L] = binary(NdOp::INT_XOR, V[L], Mask);
    break;
  }
  case 0xFD4F: {
    Inputs = 2;
    const auto A = vectorOperand(1), B = vectorOperand(0);
    for (unsigned L = 0; L < 4; ++L) {
      const auto Inverse = temp(4);
      emit(NdOp::INT_NOT, Inverse, {B[L]});
      R[L] = binary(NdOp::INT_AND, A[L], Inverse);
    }
    break;
  }
  case 0xFD5F: {
    const auto V = vectorOperand(0);
    for (unsigned L = 0; L < 2; ++L) {
      const auto Double = temp(8);
      emit(NdOp::FLOAT_FLOAT2FLOAT, Double, {V[L]});
      for (unsigned K = 0; K < 2; ++K) {
        R[2 * L + K] = temp(4);
        emit(NdOp::SUBBYTES, R[2 * L + K], {Double, NdVar::scalar(4 * K, 4)});
      }
    }
    break;
  }
  case 0xFDF8:
  case 0xFDF9: {
    // Use the scalar NaN and range checks at this stack height. Save each
    // result in its own word before the next lane crosses the branch.
    const auto Slot = vectorOperand(0);
    pop(1);
    Instruction Scalar{};
    Scalar.Code = C == 0xFDF8 ? 0xFC00 : 0xFC01;
    for (auto Word : Slot) {
      push(F32, Word);
      if (auto E = convert(Scalar))
        return E;
      emit(NdOp::COPY, Word, {operand(0)});
      pop(1);
    }
    Stack.push_back(V128);
    Values.push_back(std::nullopt);
    return llvm::Error::success();
  }
  case 0xFDE0:
  case 0xFDE3:
  case 0xFDFA:
  case 0xFDFB: {
    const auto V = vectorOperand(0);
    const auto Op = C == 0xFDE0   ? NdOp::FLOAT_ABS
                    : C == 0xFDE3 ? NdOp::FLOAT_SQRT
                    : C == 0xFDFA ? NdOp::FLOAT_INT2FLOAT
                                  : NdOp::FLOAT_UINT2FLOAT;
    for (unsigned L = 0; L < 4; ++L) {
      R[L] = temp(4);
      emit(Op, R[L], {V[L]});
    }
    break;
  }
  case 0xFD37:
  case 0xFD43:
  case 0xFD44:
  case 0xFDD6: {
    Inputs = 2;
    const auto A = vectorOperand(1), B = vectorOperand(0);
    const bool Wide = C == 0xFDD6;
    for (unsigned L = 0; L < (Wide ? 2u : 4u); ++L) {
      const NdVar Truth = temp(1);
      if (Wide)
        emit(NdOp::INT_EQUAL, Truth, {wideLane(A, L), wideLane(B, L)});
      else if (C == 0xFD37)
        emit(NdOp::INT_EQUAL, Truth, {A[L], B[L]});
      else
        emit(NdOp::FLOAT_LESS, Truth,
             {C == 0xFD43 ? A[L] : B[L], C == 0xFD43 ? B[L] : A[L]});
      const NdVar Mask = temp(4);
      emit(NdOp::SELECT, Mask,
           {Truth, NdVar::scalar(0xFFFFFFFF, 4), NdVar::scalar(0, 4)});
      if (Wide)
        R[2 * L] = R[2 * L + 1] = Mask;
      else
        R[L] = Mask;
    }
    break;
  }
  default: {
    NdOp Op;
    switch (C) {
    case 0xFD4E:
      Op = NdOp::INT_AND;
      break;
    case 0xFD50:
      Op = NdOp::INT_OR;
      break;
    case 0xFD51:
      Op = NdOp::INT_XOR;
      break;
    case 0xFDAE:
      Op = NdOp::INT_ADD;
      break;
    case 0xFDB1:
      Op = NdOp::INT_SUB;
      break;
    case 0xFDB5:
      Op = NdOp::INT_MULT;
      break;
    case 0xFDE4:
      Op = NdOp::FLOAT_ADD;
      break;
    case 0xFDE5:
      Op = NdOp::FLOAT_SUB;
      break;
    case 0xFDE6:
      Op = NdOp::FLOAT_MULT;
      break;
    case 0xFDE7:
      Op = NdOp::FLOAT_DIV;
      break;
    default:
      return fail(opcodeName(C) + " is not lowered at 0x" +
                  llvm::utohexstr(I.Offset));
    }
    Inputs = 2;
    const auto A = vectorOperand(1), B = vectorOperand(0);
    for (unsigned L = 0; L < 4; ++L)
      R[L] = binary(Op, A[L], B[L]);
    break;
  }
  }
  pushVector(R, Inputs);
  return llvm::Error::success();
}

llvm::Error Lowering::instruction(const Instruction &I, uint32_t Index) {
  const Opcode C = I.Code;
  PC = at(I.Offset);
  switch (C) {
  case 0x00: // unreachable
    trap();
    return llvm::Error::success();
  case 0x01: // nop
    return llvm::Error::success();
  case 0x06: // try
    ++Protected;
    [[fallthrough]];
  case 0x02:   // block
  case 0x03:   // loop
  case 0x04: { // if
    if (auto E = numbers(I.Type.Params, "block parameter", true))
      return E;
    if (auto E = numbers(I.Type.Results, "block result", true))
      return E;
    Label L;
    L.Code = C;
    L.Opened = Index;
    L.Results = I.Type.Results;
    L.Carried = C == 0x03 ? I.Type.Params : I.Type.Results;
    if (C == 0x04) {
      const NdVar Condition = operand(0);
      pop(1);
      const NdVar Zero = temp(1);
      emit(NdOp::INT_EQUAL, Zero, {Condition, NdVar::scalar(0, 4)});
      L.Height = uint32_t(Stack.size() - I.Type.Params.size());
      const uint32_t Arm = I.Else ? I.Else : I.End;
      L.ElseArm = blockAt(at(Code.Instructions[Arm].Offset));
      branchIf(Zero, L.ElseArm);
    } else {
      L.Height = uint32_t(Stack.size() - I.Type.Params.size());
      if (C == 0x03) {
        // After the loop instruction's own branch to it, so that no block
        // but the header covers its address.
        L.Target = blockAt(PC);
        branchTo(L.Target);
        enter(L.Target);
      }
    }
    Labels.push_back(std::move(L));
    return llvm::Error::success();
  }
  case 0x05: { // else
    Label &L = Labels.back();
    if (Reachable) {
      // The true arm's end: its results go where the if keeps them.
      endOf(L);
      moveCarried(L.Results, L.Height);
      branchTo(L.Target);
    }
    const auto &If = Code.Instructions[I.Block];
    Stack.resize(L.Height);
    Stack.insert(Stack.end(), If.Type.Params.begin(), If.Type.Params.end());
    enter(L.ElseArm);
    L.ElseArm = -1;
    return llvm::Error::success();
  }
  case 0x08: // throw
    return localThrow(I);
  case 0x09: { // rethrow
    const auto It = Caught.find(I.Targets.front());
    if (It == Caught.end() || !It->second)
      return exceptionFailure(I, "requires the original exception");
    emit(NdOp::COPY, *Pending, {*It->second});
    branchTo(exceptionDestination());
    return llvm::Error::success();
  }
  case 0x07:   // catch
  case 0x19: { // catch_all
    Label &L = Labels.back();
    const bool First = L.Code == 0x06;
    if (First)
      --Protected;
    L.Code = C; // A handler is not protected by its own try.
    if (Reachable) {
      endOf(L);
      moveCarried(L.Results, L.Height);
      branchTo(L.Target);
    }
    if (First && L.Dispatch >= 0)
      if (auto E = dispatchException(L))
        return E;
    if (auto H = Handlers.find(Index); H != Handlers.end()) {
      Stack.resize(L.Height);
      if (C == 0x07) {
        const auto &Args = M.Types[M.TagTypes[I.Index]].Params;
        Stack.insert(Stack.end(), Args.begin(), Args.end());
      }
      enter(H->second);
      if (L.Dispatch >= 0 && !Caught.count(Index)) {
        const NdVar Token = exceptionSlot();
        emit(NdOp::COPY, Token, {*Pending});
        Caught.emplace(Index, Token);
      }
    }
    return llvm::Error::success();
  }
  case 0x18:   // delegate closes its try on the normal path
  case 0x0B: { // end
    Label L = std::move(Labels.back());
    if (L.Code == 0x06)
      --Protected;
    Labels.pop_back();
    if (Labels.empty()) {
      // The function's own block: return what it leaves.
      if (Reachable)
        ret();
      return llvm::Error::success();
    }
    if (L.Code == 0x03)
      return llvm::Error::success(); // a loop falls through its end
    if (Reachable) {
      endOf(L);
      moveCarried(L.Results, L.Height);
      branchTo(L.Target);
    }
    if (L.ElseArm >= 0) {
      // An if without else: its parameters are its results, in their slots.
      endOf(L);
      Stack.resize(L.Height);
      Stack.insert(Stack.end(), L.Results.begin(), L.Results.end());
      enter(L.ElseArm);
      branchTo(L.Target);
    }
    Stack.resize(L.Height);
    Stack.insert(Stack.end(), L.Results.begin(), L.Results.end());
    Values.assign(Stack.size(), std::nullopt);
    if (L.Target >= 0)
      enter(L.Target);
    else
      Reachable = false;
    return llvm::Error::success();
  }
  case 0x0C: // br
    branchToLabel(I.Index);
    return llvm::Error::success();
  case 0x0D: { // br_if
    const NdVar Condition = operand(0);
    pop(1);
    const NdVar Taken = temp(1);
    emit(NdOp::INT_NOTEQUAL, Taken, {Condition, NdVar::scalar(0, 4)});
    const int Move = sideBlock();
    branchIf(Taken, Move);
    const int After = Current;
    Current = Move;
    Reachable = true;
    branchToLabel(I.Index);
    enter(After);
    return llvm::Error::success();
  }
  case 0x0E: { // br_table: compare the index with each target's position
    const NdVar Selector = operand(0);
    pop(1);
    const auto FrameOf = [&](uint32_t Opened) -> Label * {
      for (size_t D = Labels.size(); D-- > 0;)
        if (Labels[D].Opened == Opened)
          return &Labels[D];
      return nullptr;
    };
    for (size_t K = 0; K < I.Targets.size(); ++K) {
      Label *Target = FrameOf(I.Targets[K]);
      if (!Target)
        return fail("a br_table target is no open block");
      if (K + 1 == I.Targets.size()) {
        branchToFrame(*Target);
        break;
      }
      const NdVar Match = temp(1);
      emit(NdOp::INT_EQUAL, Match, {Selector, NdVar::scalar(K, 4)});
      const int Move = sideBlock();
      branchIf(Match, Move);
      const int After = Current;
      Current = Move;
      Reachable = true;
      branchToFrame(*Target);
      enter(After);
    }
    return llvm::Error::success();
  }
  case 0x0F: // return
    ret();
    return llvm::Error::success();
  case 0x10:   // call
  case 0x11: { // call_indirect
    const FunctionType *Callee =
        C == 0x10 ? M.functionType(I.Index) : &M.Types[I.Index];
    auto Carried = carrierOf(*Callee);
    if (!Carried)
      return Carried.takeError();
    NdVar Target;
    if (C == 0x11) {
      // The index names a slot of the table, which holds a function of the
      // call's type (a null slot has no type); else WebAssembly traps.
      const NdVar Size = temp(4), Outside = temp(1);
      emit(NdOp::LOAD, Size,
           {NdVar::address(WasmLayout::tableSizeAddress(I.Table), 8)});
      emit(NdOp::INT_LESSEQUAL, Outside, {Size, operand(0)});
      trapIf(Outside);
      const NdVar Identity = temp(4), Wrong = temp(1);
      emit(NdOp::LOAD, Identity,
           {slotOf(WasmLayout::tableTypesAddress(I.Table), 4)});
      emit(NdOp::INT_NOTEQUAL, Wrong,
           {Identity, NdVar::scalar(M.TypeIdentities[I.Index], 4)});
      trapIf(Wrong);
      Target = temp(8);
      emit(NdOp::LOAD, Target, {slotOf(WasmLayout::tableAddress(I.Table), 8)});
      pop(1);
    }
    const size_t N = Callee->Params.size();
    for (const auto &[K, Word, L] : Carried->Params) {
      const unsigned Depth = unsigned(N - 1 - K);
      const NdVar V = Callee->Params[K] == V128 ? vectorOperand(Depth)[Word]
                                                : operand(Depth);
      if (L.Kind == SourceABICarrierKind::Stack) {
        // The callee's entry stack pointer is this frame's bottom.
        store(L.EntryStackOffset, V);
        continue;
      }
      emit(NdOp::COPY, location(L), {V});
    }
    pop(unsigned(N));
    if (C == 0x10)
      emit(NdOp::CALL, {},
           {NdVar::cst(WasmLayout::functionAddress(M, I.Index), 8)});
    else
      emit(NdOp::INDIR_CALL, {}, {Target});
    if (Carried->Results.size() == 2) {
      Words Parts;
      for (unsigned N = 0; N < 4; ++N) {
        Parts[N] = temp(4);
        emit(
            NdOp::SUBBYTES, Parts[N],
            {location(Carried->Results[N / 2]), NdVar::scalar((N % 2) * 4, 4)});
      }
      pushVector(Parts, 0);
    } else if (!Carried->Results.empty()) {
      const auto &Result = Carried->Results.front();
      const NdVar R = temp(Result.ValueBytes);
      emit(NdOp::COPY, R, {location(Result)});
      push(Callee->Results.front(), R);
    }
    if (Protected || Relay ||
        (C == 0x10 ? Flow.Relays.count(I.Index)
                   : Flow.RelayTypes.count(M.TypeIdentities[I.Index]))) {
      // Preserve the ordinary result before the carrier reads the other
      // exit. The handler sees only the prefix below try and its payload.
      spill();
      const int Unwind = exceptionDestination();
      emit(NdOp::CALL, {},
           {NdVar::cst(WasmLayout::helperAddress(Helper::TakeException), 8)});
      emit(NdOp::COPY, *Pending, {NdVar::reg(a64reg::X0, 8)});
      const NdVar Raised = temp(1);
      emit(NdOp::INT_NOTEQUAL, Raised, {*Pending, NdVar::scalar(0, 8)});
      branchIf(Raised, Unwind);
    }
    return llvm::Error::success();
  }
  case 0x1A: // drop
    pop(1);
    return llvm::Error::success();
  case 0x1B:
  case 0x1C: { // select
    const NdVar Condition = operand(0), Second = operand(1), First = operand(2);
    const ValueType T = Stack[Stack.size() - 2];
    pop(3);
    const NdVar Truth = temp(1), R = temp(bytesOf(T));
    emit(NdOp::INT_NOTEQUAL, Truth, {Condition, NdVar::scalar(0, 4)});
    emit(NdOp::SELECT, R, {Truth, First, Second});
    push(T, R);
    return llvm::Error::success();
  }
  case 0x20: { // local.get: the local's value now, which a set does not change
    const ValueType T = Code.Locals[I.Index];
    const NdVar V = temp(bytesOf(T));
    emit(NdOp::COPY, V, {localVar(I.Index)});
    push(T, V);
    return llvm::Error::success();
  }
  case 0x21:   // local.set
  case 0x22: { // local.tee
    const NdVar V = operand(0);
    emit(NdOp::COPY, localVar(I.Index), {V});
    if (C == 0x21)
      pop(1);
    return llvm::Error::success();
  }
  case 0x23: { // global.get
    if (auto E = numbers(I.Operand, "global"))
      return E;
    const NdVar V = temp(bytesOf(I.Operand));
    emit(NdOp::LOAD, V, {NdVar::cst(WasmLayout::globalAddress(I.Index), 8)});
    push(I.Operand, V);
    return llvm::Error::success();
  }
  case 0x24: { // global.set
    if (auto E = numbers(I.Operand, "global"))
      return E;
    const NdVar V = operand(0);
    pop(1);
    emit(NdOp::STORE, {},
         {NdVar::cst(WasmLayout::globalAddress(I.Index), 8), V});
    return llvm::Error::success();
  }
  case 0x41:
  case 0x42:
  case 0x43:
  case 0x44: { // constants
    const NdVar V = temp(bytesOf(I.Operand));
    emit(NdOp::COPY, V, {NdVar::scalar(I.Constant, bytesOf(I.Operand))});
    push(I.Operand, V);
    return llvm::Error::success();
  }
  default:
    break;
  }
  if (C == 0xFC0A || C == 0xFC0B) { // memory.copy, memory.fill
    const Limits *Memory = M.memory(I.Index);
    if (I.Index != 0 || I.Table != 0 || !Memory || Memory->Is64)
      return fail(opcodeName(C) + " of memory " + llvm::Twine(I.Index) +
                  " is not lowered yet");
    // Extend before adding so a wrapping i32 range cannot pass. Even
    // zero-length operations must validate both endpoints. Avoid passing
    // a null pointer to a C library function for an empty range.
    const auto Wide = [&](unsigned Depth) {
      const NdVar V = temp(8);
      emit(NdOp::INT_ZEXT, V, {operand(Depth)});
      return V;
    };
    const auto checkRange = [&](NdVar Address, NdVar Bytes) {
      const NdVar Pages = temp(4), WidePages = temp(8);
      const NdVar Limit = temp(8), End = temp(8), Outside = temp(1);
      emit(NdOp::LOAD, Pages,
           {NdVar::address(WasmLayout::memoryPagesAddress(0), 8)});
      emit(NdOp::INT_ZEXT, WidePages, {Pages});
      // A WebAssembly page contains 64 KiB, including at the 4 GiB limit.
      emit(NdOp::INT_MULT, Limit, {WidePages, NdVar::scalar(65536, 8)});
      emit(NdOp::INT_ADD, End, {Address, Bytes});
      emit(NdOp::INT_LESS, Outside, {Limit, End});
      trapIf(Outside);
    };
    checkRange(Wide(2), Wide(0));
    if (C == 0xFC0A)
      checkRange(Wide(1), Wide(0));
    const NdVar Empty = temp(1);
    emit(NdOp::INT_EQUAL, Empty, {operand(0), NdVar::scalar(0, 4)});
    const int Done = branchIf(Empty);
    // The C library routine's arguments: the destination's and the source's
    // addresses (memory 0 at address 0), or the byte, and the size.
    const NdVar Destination = operand(2), Middle = operand(1),
                Size = operand(0);
    pop(3);
    const NdVar Arguments[] = {Destination, Middle, Size};
    for (unsigned K = 0; K < 3; ++K) {
      const NdVar Arg = NdVar::reg(a64reg::X0 + 8 * K, 8);
      emit(NdOp::INT_ZEXT, Arg, {Arguments[K]});
    }
    emit(NdOp::CALL, {},
         {NdVar::cst(WasmLayout::helperAddress(
                         C == 0xFC0A ? WasmLayout::Helper::MemoryCopy
                                     : WasmLayout::Helper::MemoryFill),
                     8)});
    branchTo(Done);
    enter(Done);
    return llvm::Error::success();
  }
  if (C == 0x3F || C == 0x40) { // memory.size, memory.grow
    const Limits *Memory = M.memory(I.Index);
    if (I.Index != 0 || !Memory || Memory->Is64)
      return fail(opcodeName(C) + " of memory " + llvm::Twine(I.Index) +
                  " is not lowered yet");
    const NdVar Pages = NdVar::address(WasmLayout::memoryPagesAddress(0), 8);
    const NdVar Old = temp(4);
    emit(NdOp::LOAD, Old, {Pages});
    if (C == 0x3F) {
      push(I32, Old);
      return llvm::Error::success();
    }
    // It grows by the pages asked for when they fit below its maximum, and
    // gives its old size; else -1, the size unchanged. (An engine may also
    // refuse pages that fit; this model never does.)
    const uint64_t Maximum =
        Memory->Max.value_or(limits::loader::kMaxWasmMemoryPages);
    const NdVar Asked = operand(0);
    pop(1);
    const NdVar Room = temp(4), Fits = temp(1), Grown = temp(4), Size = temp(4),
                R = temp(4);
    emit(NdOp::INT_SUB, Room, {NdVar::scalar(Maximum, 4), Old});
    emit(NdOp::INT_LESSEQUAL, Fits, {Asked, Room});
    emit(NdOp::INT_ADD, Grown, {Old, Asked});
    emit(NdOp::SELECT, Size, {Fits, Grown, Old});
    emit(NdOp::STORE, {}, {Pages, Size});
    emit(NdOp::SELECT, R, {Fits, Old, NdVar::scalar(UINT32_MAX, 4)});
    push(I32, R);
    return llvm::Error::success();
  }
  // Loads and stores: memory 0 at address 0; the effective address is the
  // 32-bit address plus the offset, which cannot wrap.
  if ((C >= 0x28 && C <= 0x3E) || I.Atomic != AtomicOp::None) {
    if (I.Index != 0)
      return fail("an access to memory " + llvm::Twine(I.Index) +
                  " is not lowered yet");
    // A 64-bit memory's address is an i64, which the effective address of
    // an access can overflow, and WebAssembly traps then.
    if (const Limits *Memory = M.memory(0); !Memory || Memory->Is64)
      return fail("an access to a 64-bit memory is not lowered yet");
    if (I.Atomic != AtomicOp::None) {
      atomicAccess(I);
      return llvm::Error::success();
    }
    static const uint16_t Sizes[] = {4, 8, 4, 8, 1, 1, 2, 2, 1, 1, 2, 2,
                                     4, 4, 4, 8, 4, 8, 1, 2, 1, 2, 4};
    const uint16_t Size = Sizes[C - 0x28];
    const bool Store = C >= 0x36;
    NdVar Value;
    if (Store) {
      Value = operand(0);
      pop(1);
    }
    const NdVar Address32 = operand(0);
    pop(1);
    const NdVar Wide = temp(8), Address = temp(8);
    emit(NdOp::INT_ZEXT, Wide, {Address32});
    emit(NdOp::INT_ADD, Address, {Wide, NdVar::scalar(I.Constant, 8)});
    if (Store) {
      NdVar Stored = Value;
      if (Size < Value.Size) {
        Stored = temp(Size);
        emit(NdOp::SUBBYTES, Stored, {Value, NdVar::scalar(0, 4)});
      }
      emit(NdOp::STORE, {}, {Address, Stored});
      return llvm::Error::success();
    }
    const ValueType T = I.Operand;
    NdVar R = temp(Size);
    emit(NdOp::LOAD, R, {Address});
    if (Size < bytesOf(T)) {
      // Signed loads are the even ones of each narrow pair.
      const bool Signed = ((C - 0x2C) % 2) == 0;
      const NdVar Extended = temp(bytesOf(T));
      emit(Signed ? NdOp::INT_SEXT : NdOp::INT_ZEXT, Extended, {R});
      R = Extended;
    }
    push(T, R);
    return llvm::Error::success();
  }
  if ((C >= 0x45 && C <= 0x5A) || (C >= 0x67 && C <= 0x8A))
    return numeric(I);
  if ((C >= 0xA7 && C <= 0xC4) || (C >= 0xFC00 && C <= 0xFC07))
    return convert(I);
  if (C >= 0x5B && C <= 0x66) { // float comparisons
    const bool Double = C >= 0x61;
    const unsigned K = C - (Double ? 0x61 : 0x5B);
    const NdVar B = operand(0), A = operand(1);
    pop(2);
    const NdVar Truth = temp(1);
    switch (K) {
    case 0:
      emit(NdOp::FLOAT_EQUAL, Truth, {A, B});
      break;
    case 1:
      emit(NdOp::FLOAT_NOTEQUAL, Truth, {A, B});
      break;
    case 2:
      emit(NdOp::FLOAT_LESS, Truth, {A, B});
      break;
    case 3:
      emit(NdOp::FLOAT_LESS, Truth, {B, A});
      break;
    case 4:
      emit(NdOp::FLOAT_LESSEQUAL, Truth, {A, B});
      break;
    default:
      emit(NdOp::FLOAT_LESSEQUAL, Truth, {B, A});
      break;
    }
    pushTruth(Truth);
    return llvm::Error::success();
  }
  if (C >= 0x8B && C <= 0xA6) { // float arithmetic
    const bool Double = C >= 0x99;
    const ValueType T = Double ? F64 : F32;
    const uint16_t Bytes = bytesOf(T);
    const unsigned K = C - (Double ? 0x99 : 0x8B);
    if (K < 7) {
      const NdVar A = operand(0);
      pop(1);
      const NdVar R = temp(Bytes);
      if (K == 4) {
        // trunc rounds toward zero and stays a float: the ceiling of a
        // negative value, else the floor (FLOAT_TRUNC converts to an
        // integer). -0, infinities and NaN are their own floor.
        const NdVar Floor = temp(Bytes), Ceiling = temp(Bytes),
                    Negative = temp(1);
        emit(NdOp::FLOAT_FLOOR, Floor, {A});
        emit(NdOp::FLOAT_CEIL, Ceiling, {A});
        emit(NdOp::FLOAT_LESS, Negative, {A, NdVar::scalar(0, Bytes)});
        emit(NdOp::SELECT, R, {Negative, Ceiling, Floor});
      } else {
        static const NdOp Unary[] = {
            NdOp::FLOAT_ABS,   NdOp::FLOAT_NEG,       NdOp::FLOAT_CEIL,
            NdOp::FLOAT_FLOOR, NdOp::FLOAT_ROUNDEVEN, NdOp::FLOAT_ROUNDEVEN,
            NdOp::FLOAT_SQRT};
        emit(Unary[K], R, {A});
      }
      push(T, R);
      return llvm::Error::success();
    }
    const NdVar B = operand(0), A = operand(1);
    pop(2);
    const NdVar R = temp(Bytes);
    if (K == 13) { // copysign: a's magnitude, b's sign
      const uint64_t Sign = uint64_t(1) << (8 * Bytes - 1);
      const NdVar Magnitude = temp(Bytes), Signs = temp(Bytes);
      emit(NdOp::INT_AND, Magnitude, {A, NdVar::scalar(Sign - 1, Bytes)});
      emit(NdOp::INT_AND, Signs, {B, NdVar::scalar(Sign, Bytes)});
      emit(NdOp::INT_OR, R, {Magnitude, Signs});
    } else {
      static const NdOp Binary[] = {NdOp::FLOAT_ADD,  NdOp::FLOAT_SUB,
                                    NdOp::FLOAT_MULT, NdOp::FLOAT_DIV,
                                    NdOp::FLOAT_MIN,  NdOp::FLOAT_MAX};
      emit(Binary[K - 7], R, {A, B});
    }
    push(T, R);
    return llvm::Error::success();
  }
  (void)Index;
  return fail(opcodeName(C).str() + " (" + llvm::utohexstr(C) +
              ") is not lowered yet");
}

llvm::Expected<LowFunc> Lowering::run() {
  // Temporaries of one instruction past every slot of the function.
  NextTemp = (StackBase + 64 * (uint64_t(Code.MaxHeight) + 1) + 0xFFF) &
             ~uint64_t(0xFFF);
  F.Entry = WasmLayout::functionAddress(M, Code.Function);
  F.Name = "func" + std::to_string(Code.Function);
  // The frame holds the stack arguments of the calls the function makes,
  // at its bottom, where each callee finds them above its entry stack
  // pointer.
  uint64_t Outgoing = 0;
  for (const Instruction &I : Code.Instructions) {
    if (I.Code == 0x09)
      Rethrown.insert(I.Targets.front());
    if (I.Code != 0x10 && I.Code != 0x11)
      continue;
    auto Carried =
        carrierOf(I.Code == 0x10 ? *M.functionType(I.Index) : M.Types[I.Index]);
    if (!Carried) {
      llvm::consumeError(Carried.takeError());
      continue;
    }
    for (const auto &Part : Carried->Params)
      if (Part.Location.Kind == SourceABICarrierKind::Stack)
        Outgoing =
            std::max<uint64_t>(Outgoing, Part.Location.EntryStackOffset + 8);
  }
  Frame = std::max<uint64_t>(16, (Outgoing + 15) & ~uint64_t(15));
  SideBase = at(Code.Instructions.back().Offset) + 0x8000;
  Current = newBlock(F.Entry);
  PC = F.Entry;
  // The frame, each parameter in its local, and the declared locals zero.
  emit(NdOp::INT_SUB, SP, {SP, NdVar::scalar(Frame, 8)});
  for (const auto &[K, Word, L] : Signature.Params) {
    const NdVar Local = Type.Params[K] == V128
                            ? wordsAt(LocalBase + 16 * K)[Word]
                            : localVar(uint32_t(K));
    // Stack arguments live above the frame, where the caller left them.
    const NdVar Input =
        L.Kind == SourceABICarrierKind::Stack
            ? load(int64_t(Frame) + L.EntryStackOffset, L.ValueBytes)
            : location(L);
    emit(NdOp::COPY, Local, {Input});
  }
  for (size_t K = Type.Params.size(); K < Code.Locals.size(); ++K) {
    if (Code.Locals[K] == V128) {
      for (NdVar Word : wordsAt(LocalBase + 16 * K))
        emit(NdOp::COPY, Word, {NdVar::scalar(0, 4)});
      continue;
    }
    const uint16_t Bytes = bytesOf(Code.Locals[K]);
    const NdVar Local = localVar(uint32_t(K));
    emit(NdOp::COPY, Local, {NdVar::scalar(0, Bytes)});
  }
  // The locals and the stack slots are variables of the whole function, a
  // range at most 0xFFF0 bytes at a time.
  const auto Whole = [&](uint64_t Base, uint64_t Bytes) {
    for (uint64_t At = 0; At < Bytes; At += 0xFFF0)
      F.FunctionTemporaries.push_back(
          {Base + At, uint16_t(std::min<uint64_t>(0xFFF0, Bytes - At))});
  };
  Whole(LocalBase, std::max<uint64_t>(16, 16 * Code.Locals.size()));
  Whole(StackBase, 64 * (uint64_t(Code.MaxHeight) + 1));
  // Instruction 0 is the function's own block.
  Label Body;
  Body.Code = 0x02;
  Body.Results = Type.Results;
  Body.Carried = Type.Results;
  Labels.push_back(Body);
  for (uint32_t Index = 1; Index < Code.Instructions.size(); ++Index) {
    const Instruction &I = Code.Instructions[Index];
    const bool Opens =
        I.Code == 0x02 || I.Code == 0x03 || I.Code == 0x04 || I.Code == 0x06;
    const bool Arm = I.Code == 0x05 || I.Code == 0x07 || I.Code == 0x19;
    const bool Closes = I.Code == 0x0B || I.Code == 0x18;
    const bool Structure = Opens || Arm || Closes;
    // Unreachable code lowers to nothing but the frames it opens and closes.
    if (!Reachable && !Structure)
      continue;
    if (!Reachable && Opens) {
      Label L;
      L.Code = I.Code;
      L.Opened = Index;
      L.Results = I.Type.Results;
      L.Carried = I.Code == 0x03 ? I.Type.Params : I.Type.Results;
      L.Height = uint32_t(Stack.size());
      L.Dead = true;
      Labels.push_back(std::move(L));
      continue;
    }
    if (!Reachable && Arm && Labels.back().Dead)
      continue;
    if (!Reachable && Closes && Labels.back().Dead) {
      Label L = std::move(Labels.back());
      Labels.pop_back();
      Stack.resize(std::min<size_t>(Stack.size(), L.Height));
      Stack.insert(Stack.end(), L.Results.begin(), L.Results.end());
      Values.assign(Stack.size(), std::nullopt);
      continue;
    }
    PC = at(I.Offset);
    if ((I.Code == 0xFD00 || I.Code == 0xFD0C) &&
        Index + 1 < Code.Instructions.size() &&
        Code.Instructions[Index + 1].Code == 0xFD0B) {
      if (auto E = vectorTransfer(I, Code.Instructions[++Index]))
        return std::move(E);
      continue;
    }
    const bool VectorLocal =
        I.Code >= 0x20 && I.Code <= 0x22 && Code.Locals[I.Index] == V128;
    const bool VectorSelect =
        (I.Code == 0x1B || I.Code == 0x1C) && I.Operand == V128;
    if ((I.Code >> 8) == 0xFD || VectorLocal || VectorSelect) {
      if (auto E = vectorOp(I))
        return std::move(E);
      continue;
    }
    if (auto E = instruction(I, Index))
      return std::move(E);
  }
  prune();
  F.OriginalSize = 1;
  return std::move(F);
}

void Lowering::prune() {
  // Keep the blocks the entry reaches; renumber them in order.
  std::vector<int> Order(F.Blocks.size(), -1);
  std::vector<int> Work{0};
  std::vector<bool> Seen(F.Blocks.size());
  Seen[0] = true;
  while (!Work.empty()) {
    const int B = Work.back();
    Work.pop_back();
    for (int S : F.Blocks[B].Succs)
      if (!Seen[S]) {
        Seen[S] = true;
        Work.push_back(S);
      }
  }
  std::vector<LowBlock> Kept;
  for (auto &B : F.Blocks)
    if (Seen[B.Id]) {
      Order[B.Id] = int(Kept.size());
      Kept.push_back(std::move(B));
    }
  for (auto &B : Kept) {
    B.Id = Order[B.Id];
    const auto Renumber = [&](std::vector<int> &Edges) {
      std::vector<int> Mapped;
      for (int E : Edges)
        if (Order[E] >= 0)
          Mapped.push_back(Order[E]);
      Edges = std::move(Mapped);
    };
    Renumber(B.Succs);
    Renumber(B.Preds);
  }
  // A block ends where the next one it falls to starts, as native code's
  // blocks do: a conditional branch's fall-through successor is the block at
  // its end. Others end after their last instruction.
  for (auto &B : Kept) {
    if (!B.Ops.empty() && B.Ops.back().Opcode == NdOp::COND_BR &&
        B.Succs.size() == 2) {
      B.EndAddr = Kept[B.Succs[1]].StartAddr;
      continue;
    }
    va_t End = B.StartAddr;
    for (const LowOp &O : B.Ops)
      End = std::max(End, O.Addr);
    B.EndAddr = End + 1;
  }
  F.Blocks = std::move(Kept);
}

} // namespace

va_t WasmLayout::functionAddress(const Module &M, uint32_t Function) {
  if (Function < M.ImportedFunctions)
    return ImportBase + 16 * va_t(Function);
  return codeAddress(M.Functions[Function - M.ImportedFunctions].CodeOffset);
}

llvm::Expected<SourceFunctionTypeHint>
carrierSignature(const FunctionType &Type) {
  auto Carried = carrierOf(Type);
  if (!Carried)
    return Carried.takeError();
  SourceFunctionTypeHint ABI;
  ABI.Origin = SourceFunctionTypeHint::OriginKind::ExplicitSource;
  ABI.Architecture = Arch::AArch64;
  ABI.HasExplicitABI = true;
  ABI.ReturnType = Type.Results.empty() ? NdType::makeVoid()
                                        : sourceType(Type.Results.front());
  if (Carried->Results.size() == 2)
    ABI.ReturnComponents.assign(Carried->Results.begin(),
                                Carried->Results.end());
  else if (!Carried->Results.empty())
    ABI.ReturnLocation = Carried->Results.front();
  for (const auto &[K, Word, L] : Carried->Params) {
    SourceParameterTypeHint P;
    P.Name = "a" + std::to_string(K);
    if (Type.Params[K] == V128)
      P.Name += "_w" + std::to_string(Word);
    P.Type = sourceType(Type.Params[K] == V128 ? I32 : Type.Params[K]);
    P.Location = L;
    ABI.Parameters.push_back(std::move(P));
  }
  return ABI;
}

llvm::Expected<LowFunc> lowerFunction(const Module &M, const FunctionCode &Code,
                                      const ExceptionFlow &Flow) {
  const FunctionType *Type = M.functionType(Code.Function);
  if (!Type)
    return fail("function " + llvm::Twine(Code.Function) + " has no type");
  auto Carried = carrierOf(*Type);
  if (!Carried)
    return Carried.takeError();
  if (auto E = numbers(Code.Locals, "local", true))
    return std::move(E);
  Lowering L(M, Code, *Type, std::move(*Carried), Flow);
  return L.run();
}

} // namespace neverd::wasm

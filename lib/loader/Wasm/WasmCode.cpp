//===- WasmCode.cpp - The instructions of a WebAssembly function ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A function body is its locals, then instructions up to the `end` that
/// closes the function's own block. Validation keeps the operand stack's
/// types and a stack of control frames (block, loop, if, else), each with
/// the types it takes and leaves and the stack height where it began; after
/// a branch, return or unreachable the rest of a frame's stack is any type
/// its uses need (the specification's validation algorithm).
//===----------------------------------------------------------------------===//

#include "neverd/loader/Wasm/WasmCode.h"

#include "WasmReader.h"

#include "neverd/loader/Limits.h"

#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <optional>

namespace neverd::wasm {
namespace {

using namespace detail;
using namespace limits::loader;

constexpr Opcode kBlock = 0x02, kLoop = 0x03, kIf = 0x04, kElse = 0x05,
                 kTry = 0x06, kCatch = 0x07, kThrow = 0x08, kRethrow = 0x09,
                 kEnd = 0x0B, kDelegate = 0x18, kCatchAll = 0x19;

constexpr ValueType I32 = ValueType::I32, I64 = ValueType::I64,
                    F32 = ValueType::F32, F64 = ValueType::F64,
                    V128 = ValueType::V128;

/// The operand stack holds types; an unknown one stands for any type, as the
/// stack of unreachable code does.
using Operand = std::optional<ValueType>;

struct Frame {
  Opcode Code = kBlock;
  BlockType Type;
  uint32_t Height = 0;
  bool Unreachable = false;
  /// The instruction that opened it.
  uint32_t Opened = 0;
};

/// What a numeric or memory instruction takes and leaves.
struct Signature {
  unsigned Operands = 0;
  ValueType Operand = I32;
  std::optional<ValueType> Result;
  /// A memory access's bytes.
  unsigned Bytes = 0;
  bool Load = false, Store = false;
  AtomicOp Atomic = AtomicOp::None;
};

std::optional<Signature> signatureOf(Opcode Code) {
  switch (Code) {
#define NEVERD_WASM_UNARY(C, Name, In, Out)                                    \
  case C:                                                                      \
    return Signature{1, In, Out, 0, false, false};
#define NEVERD_WASM_BINARY(C, Name, In, Out)                                   \
  case C:                                                                      \
    return Signature{2, In, Out, 0, false, false};
#define NEVERD_WASM_LOAD(C, Name, Out, N)                                      \
  case C:                                                                      \
    return Signature{0, Out, Out, N, true, false};
#define NEVERD_WASM_ATOMIC(C, Name, T, N, Op)                                  \
  case C: {                                                                    \
    constexpr auto A = AtomicOp::Op;                                           \
    constexpr unsigned Count = A == AtomicOp::Load              ? 0            \
                               : A == AtomicOp::CompareExchange ? 2            \
                                                                : 1;           \
    return Signature{Count, T, {}, N, A != AtomicOp::Store, Count != 0, A};    \
  }
#define NEVERD_WASM_STORE(C, Name, In, N)                                      \
  case C:                                                                      \
    return Signature{1, In, std::nullopt, N, false, true};
#include "neverd/loader/Wasm/WasmOpcodes.def"
  default:
    return std::nullopt;
  }
}

/// Why an opcode this reader does not read is not, by the proposal it
/// belongs to.
std::string unreadOpcode(Opcode Code) {
  const uint32_t Prefix = Code >> 8, Byte = Code & 0xFF;
  if (Prefix == 0xFD)
    return "a SIMD instruction";
  if (Prefix == 0xFE)
    return "a threads (atomic) instruction";
  if (Prefix == 0xFB)
    return "a garbage-collection instruction";
  if (Prefix == 0xFC)
    return Byte >= 0x0C && Byte <= 0x11 ? "a table instruction"
                                        : "an unknown 0xFC instruction";
  switch (Byte) {
  case 0x0A:
  case 0x1F:
    return "an exception-handling instruction";
  case 0x12:
  case 0x13:
  case 0x15:
    return "a tail call";
  case 0x14:
  case 0xD3:
  case 0xD4:
  case 0xD5:
  case 0xD6:
    return "a typed function reference instruction";
  case 0x25:
  case 0x26:
    return "a table instruction";
  case 0xD0:
  case 0xD1:
  case 0xD2:
    return "a reference instruction";
  default:
    return "an unknown instruction";
  }
}

class Validator {
public:
  Validator(const Module &M, Reader &R, FunctionCode &Code,
            const FunctionType &Type)
      : M(M), R(R), Code(Code), Type(Type) {}

  llvm::Error run(VMInstructionBudget *Budget);

private:
  const Module &M;
  Reader &R;
  FunctionCode &Code;
  const FunctionType &Type;
  std::vector<Operand> Values;
  std::vector<Frame> Frames;

  Instruction &current() { return Code.Instructions.back(); }

  void push(Operand V) {
    current().PushesValue = true;
    Values.push_back(V);
    Code.MaxHeight = std::max(Code.MaxHeight, uint32_t(Values.size()));
  }

  llvm::Expected<Operand> pop() {
    const Frame &F = Frames.back();
    if (Values.size() == F.Height) {
      if (F.Unreachable)
        return Operand();
      return R.fail(std::string(opcodeName(current().Code)) +
                    " needs an operand the stack does not hold");
    }
    Operand V = Values.back();
    Values.pop_back();
    return V;
  }

  llvm::Expected<Operand> pop(Operand Expected) {
    auto V = pop();
    if (!V)
      return V.takeError();
    if (*V && Expected && **V != *Expected)
      return R.fail(std::string(opcodeName(current().Code)) + " takes " +
                    valueTypeName(*Expected).str() + ", not " +
                    valueTypeName(**V).str());
    return *V ? *V : Expected;
  }

  llvm::Error popAll(llvm::ArrayRef<ValueType> Types) {
    for (size_t I = Types.size(); I-- > 0;)
      if (auto V = pop(Types[I]); !V)
        return V.takeError();
    return llvm::Error::success();
  }

  void pushAll(llvm::ArrayRef<ValueType> Types) {
    for (ValueType T : Types)
      push(T);
  }

  /// The types a branch to the label of frame \p F carries: a loop's
  /// parameters (it branches to its start), another frame's results.
  static llvm::ArrayRef<ValueType> labelTypes(const Frame &F) {
    return F.Code == kLoop ? F.Type.Params : F.Type.Results;
  }

  void unreachable() {
    Values.resize(Frames.back().Height);
    Frames.back().Unreachable = true;
  }

  llvm::Expected<const Frame *> label(uint32_t Depth) {
    if (Depth >= Frames.size())
      return R.fail("a branch to label " + llvm::Twine(Depth) + " of " +
                    llvm::Twine(Frames.size()) + " open blocks");
    return &Frames[Frames.size() - 1 - Depth];
  }

  llvm::Expected<BlockType> blockType();
  llvm::Error memoryAccess(const Signature &S);
  llvm::Error memoryIndex(uint32_t &Memory, bool &Is64);
  llvm::Expected<ValueType> globalType(uint32_t Index, bool &Mutable);
  llvm::Error instruction(Opcode C);
};

llvm::Expected<BlockType> Validator::blockType() {
  // 0x40 is empty and a value type one result, each one byte; else the
  // bytes from the same first byte are a type index, a non-negative 33-bit
  // signed LEB128 (one byte below 0x40, never a value type's byte).
  Reader Peek = R;
  auto First = Peek.byte("a block type");
  if (!First)
    return First.takeError();
  switch (*First) {
  case 0x40:
  case uint8_t(ValueType::I32):
  case uint8_t(ValueType::I64):
  case uint8_t(ValueType::F32):
  case uint8_t(ValueType::F64):
  case uint8_t(ValueType::V128):
  case uint8_t(ValueType::FuncRef):
  case uint8_t(ValueType::ExternRef):
    (void)R.byte("a block type");
    if (*First == 0x40)
      return BlockType();
    return BlockType{{}, {ValueType(*First)}};
  default:
    break;
  }
  auto Value = R.signedNumber(33, "a block type");
  if (!Value)
    return Value.takeError();
  if (*Value < 0 || uint64_t(*Value) >= M.Types.size())
    return R.fail("block type " + llvm::Twine(*Value) +
                  " is neither a value type nor one of the " +
                  llvm::Twine(M.Types.size()) + " types");
  const FunctionType &T = M.Types[*Value];
  return BlockType{T.Params, T.Results};
}

llvm::Error Validator::memoryIndex(uint32_t &Memory, bool &Is64) {
  if (Memory >= M.ImportedMemories + M.Memories.size())
    return R.fail(std::string(opcodeName(current().Code)) + " uses memory " +
                  std::to_string(Memory) + ", which the module does not have");
  uint32_t Seen = 0;
  for (const Import &I : M.Imports)
    if (I.Kind == ExternalKind::Memory && Seen++ == Memory)
      Is64 = I.Memory.Is64;
  if (Memory >= M.ImportedMemories)
    Is64 = M.Memories[Memory - M.ImportedMemories].Is64;
  return llvm::Error::success();
}

llvm::Error Validator::memoryAccess(const Signature &S) {
  Instruction &I = current();
  auto Align = R.index("a memory access's alignment");
  if (!Align)
    return Align.takeError();
  // Bit 6 of the alignment says a memory index follows (multiple memories).
  uint32_t Memory = 0;
  if (*Align & 0x40) {
    auto Index = R.index("a memory access's memory");
    if (!Index)
      return Index.takeError();
    Memory = *Index;
  }
  I.Align = *Align & ~0x40u;
  bool Is64 = false;
  if (auto E = memoryIndex(Memory, Is64))
    return E;
  I.Index = Memory;
  auto Offset = R.unsignedNumber(Is64 ? 64 : 32, "a memory access's offset");
  if (!Offset)
    return Offset.takeError();
  I.Constant = *Offset;
  if (I.Align >= 32 || (1u << I.Align) > S.Bytes)
    return R.fail(std::string(opcodeName(I.Code)) + " aligns to 2^" +
                  std::to_string(I.Align) + ", more than its " +
                  std::to_string(S.Bytes) + " bytes");
  I.Atomic = S.Atomic;
  if (I.Atomic != AtomicOp::None && (1u << I.Align) != S.Bytes)
    return R.fail(opcodeName(I.Code) + " requires natural alignment");
  const ValueType Address = Is64 ? I64 : I32;
  for (unsigned N = 0; N < S.Operands; ++N)
    if (auto V = pop(S.Operand); !V)
      return V.takeError();
  if (auto V = pop(Address); !V)
    return V.takeError();
  if (S.Load)
    push(S.Operand);
  I.AccessBytes = uint8_t(S.Bytes);
  I.Operand = S.Operand;
  return llvm::Error::success();
}

llvm::Expected<ValueType> Validator::globalType(uint32_t Index, bool &Mutable) {
  if (Index >= M.globalCount())
    return R.fail("global " + llvm::Twine(Index) + " of " +
                  llvm::Twine(M.globalCount()));
  if (Index >= M.ImportedGlobals) {
    const GlobalType &G = M.Globals[Index - M.ImportedGlobals].Type;
    Mutable = G.Mutable;
    return G.Type;
  }
  uint32_t Seen = 0;
  for (const Import &I : M.Imports)
    if (I.Kind == ExternalKind::Global && Seen++ == Index) {
      Mutable = I.Global.Mutable;
      return I.Global.Type;
    }
  return R.fail("global " + llvm::Twine(Index) + " has no import");
}

llvm::Error Validator::instruction(Opcode C) {
  Instruction &I = current();
  if (auto S = signatureOf(C)) {
    if (S->Load || S->Store)
      return memoryAccess(*S);
    for (unsigned N = 0; N < S->Operands; ++N)
      if (auto V = pop(S->Operand); !V)
        return V.takeError();
    if (S->Result)
      push(*S->Result);
    I.Operand = S->Result ? *S->Result : S->Operand;
    return llvm::Error::success();
  }
  switch (C) {
  case 0x00: // unreachable
    unreachable();
    return llvm::Error::success();
  case 0x01: // nop
    return llvm::Error::success();
  case kBlock:
  case kLoop:
  case kTry:
  case kIf: {
    auto T = blockType();
    if (!T)
      return T.takeError();
    if (C == kIf)
      if (auto V = pop(I32); !V)
        return V.takeError();
    if (auto E = popAll(T->Params))
      return E;
    I.Type = *T;
    Frames.push_back({C, *T, uint32_t(Values.size()), false,
                      uint32_t(Code.Instructions.size() - 1)});
    pushAll(T->Params);
    return llvm::Error::success();
  }
  case kElse: {
    Frame F = Frames.back();
    if (F.Code != kIf)
      return R.fail("else without an if");
    if (auto E = popAll(F.Type.Results))
      return E;
    if (Values.size() != F.Height)
      return R.fail("the if's true arm leaves values it does not declare");
    Frames.back().Code = kElse;
    Frames.back().Unreachable = false;
    Code.Instructions[F.Opened].Else = uint32_t(Code.Instructions.size() - 1);
    I.Block = F.Opened;
    pushAll(F.Type.Params);
    return llvm::Error::success();
  }
  case kThrow:
  case kCatch:
  case kCatchAll: {
    llvm::ArrayRef<ValueType> Payload;
    if (C != kCatchAll) {
      auto Tag = R.index("an exception tag");
      if (!Tag)
        return Tag.takeError();
      if (*Tag >= M.TagTypes.size())
        return R.fail("unknown exception tag " + llvm::Twine(*Tag));
      I.Index = *Tag;
      Payload = M.Types[M.TagTypes[*Tag]].Params;
    }
    if (C == kThrow) {
      if (auto E = popAll(Payload))
        return E;
      unreachable();
      return llvm::Error::success();
    }
    Frame &F = Frames.back();
    if (F.Code != kTry && F.Code != kCatch)
      return R.fail("catch requires an open try before catch_all");
    if (auto E = popAll(F.Type.Results))
      return E;
    if (Values.size() != F.Height)
      return R.fail("a try arm leaves values it does not declare");
    I.Block = F.Opened;
    Code.Instructions[F.Opened].Targets.push_back(
        uint32_t(Code.Instructions.size() - 1));
    F.Code = C;
    F.Unreachable = false;
    pushAll(Payload);
    return llvm::Error::success();
  }
  case kRethrow: {
    auto Depth = R.index("a rethrow depth");
    if (!Depth)
      return Depth.takeError();
    auto Target = label(*Depth);
    if (!Target)
      return Target.takeError();
    if ((*Target)->Code != kCatch && (*Target)->Code != kCatchAll)
      return R.fail("rethrow does not name an active catch");
    I.Index = *Depth;
    I.Block = (*Target)->Opened;
    I.Targets.push_back(Code.Instructions[I.Block].Targets.back());
    unreachable();
    return llvm::Error::success();
  }
  case kDelegate:
  case kEnd: {
    Frame F = Frames.back();
    if (C == kDelegate) {
      if (F.Code != kTry)
        return R.fail("delegate requires a try without handlers");
      auto Depth = R.index("a delegate depth");
      if (!Depth)
        return Depth.takeError();
      // Count from outside the closing try, including the function.
      if (*Depth >= Frames.size() - 1)
        return R.fail("delegate depth exceeds the outer labels");
      I.Index = *Depth;
      I.Targets.push_back(Frames[Frames.size() - 2 - *Depth].Opened);
    }
    if (auto E = popAll(F.Type.Results))
      return E;
    if (Values.size() != F.Height)
      return R.fail("a block leaves values it does not declare");
    if (F.Code == kIf && F.Type.Params != F.Type.Results)
      return R.fail("an if without else changes the stack's types");
    Frames.pop_back();
    Code.Instructions[F.Opened].End = uint32_t(Code.Instructions.size() - 1);
    I.Block = F.Opened;
    pushAll(F.Type.Results);
    return llvm::Error::success();
  }
  case 0x0C:   // br
  case 0x0D: { // br_if
    auto Depth = R.index("a branch's label");
    if (!Depth)
      return Depth.takeError();
    auto Target = label(*Depth);
    if (!Target)
      return Target.takeError();
    I.Index = *Depth;
    I.Block = (*Target)->Opened;
    if (C == 0x0D)
      if (auto V = pop(I32); !V)
        return V.takeError();
    const auto Types = labelTypes(**Target);
    if (auto E = popAll(Types))
      return E;
    if (C == 0x0C)
      unreachable();
    else
      pushAll(Types);
    return llvm::Error::success();
  }
  case 0x0E: { // br_table
    auto Count = R.count(kMaxWasmBranchTargets, "branch table targets");
    if (!Count)
      return Count.takeError();
    llvm::SmallVector<uint32_t, 8> Depths;
    for (uint32_t N = 0; N <= *Count; ++N) {
      auto Depth = R.index("a branch table target");
      if (!Depth)
        return Depth.takeError();
      Depths.push_back(*Depth);
    }
    if (auto V = pop(I32); !V)
      return V.takeError();
    auto Default = label(Depths.back());
    if (!Default)
      return Default.takeError();
    const size_t Arity = labelTypes(**Default).size();
    for (uint32_t Depth : Depths) {
      auto Target = label(Depth);
      if (!Target)
        return Target.takeError();
      const auto Types = labelTypes(**Target);
      if (Types.size() != Arity)
        return R.fail("branch table targets carry different numbers of "
                      "values");
      // Each target takes the same values; check them, then put them back.
      llvm::SmallVector<Operand, 4> Taken;
      for (size_t K = Types.size(); K-- > 0;) {
        auto V = pop(Types[K]);
        if (!V)
          return V.takeError();
        Taken.push_back(*V);
      }
      for (size_t K = Taken.size(); K-- > 0;)
        push(Taken[K]);
      I.Targets.push_back((*Target)->Opened);
    }
    if (auto E = popAll(labelTypes(**Default)))
      return E;
    unreachable();
    return llvm::Error::success();
  }
  case 0x0F: // return
    if (auto E = popAll(Type.Results))
      return E;
    unreachable();
    return llvm::Error::success();
  case 0x10: { // call
    auto Function = R.index("a called function");
    if (!Function)
      return Function.takeError();
    const FunctionType *Callee = M.functionType(*Function);
    if (!Callee)
      return R.fail("a call to function " + llvm::Twine(*Function) + " of " +
                    llvm::Twine(M.functionCount()));
    I.Index = *Function;
    if (auto E = popAll(Callee->Params))
      return E;
    pushAll(Callee->Results);
    return llvm::Error::success();
  }
  case 0x11: { // call_indirect
    auto TypeIndex = R.index("an indirect call's type");
    if (!TypeIndex)
      return TypeIndex.takeError();
    auto Table = R.index("an indirect call's table");
    if (!Table)
      return Table.takeError();
    if (*TypeIndex >= M.Types.size())
      return R.fail("an indirect call of type " + llvm::Twine(*TypeIndex) +
                    " of " + llvm::Twine(M.Types.size()));
    const TableType *Through = M.table(*Table);
    if (!Through)
      return R.fail("an indirect call through table " + llvm::Twine(*Table) +
                    ", which the module does not have");
    if (Through->Element != ValueType::FuncRef)
      return R.fail("an indirect call through table " + llvm::Twine(*Table) +
                    ", whose elements are " + valueTypeName(Through->Element) +
                    ", not funcref");
    I.Index = *TypeIndex;
    I.Table = *Table;
    if (auto V = pop(I32); !V)
      return V.takeError();
    const FunctionType &Callee = M.Types[*TypeIndex];
    if (auto E = popAll(Callee.Params))
      return E;
    pushAll(Callee.Results);
    return llvm::Error::success();
  }
  case 0x1A: // drop
    if (auto V = pop(); !V)
      return V.takeError();
    return llvm::Error::success();
  case 0x1B:   // select
  case 0x1C: { // select with its type
    Operand Selected;
    if (C == 0x1C) {
      auto Count = R.count(1, "select's types");
      if (!Count)
        return Count.takeError();
      if (*Count != 1)
        return R.fail("select names no type");
      auto T = valueType(R, "select's type");
      if (!T)
        return T.takeError();
      Selected = *T;
    }
    if (auto V = pop(I32); !V)
      return V.takeError();
    auto Second = pop(Selected);
    if (!Second)
      return Second.takeError();
    auto First = pop(Selected ? Selected : *Second);
    if (!First)
      return First.takeError();
    Operand Result = *First ? *First : *Second;
    if (C == 0x1B && Result && isReference(*Result))
      return R.fail("select without a type chooses references");
    push(Result);
    I.Operand = Result ? *Result : I32;
    return llvm::Error::success();
  }
  case 0x20:   // local.get
  case 0x21:   // local.set
  case 0x22: { // local.tee
    auto Local = R.index("a local");
    if (!Local)
      return Local.takeError();
    if (*Local >= Code.Locals.size())
      return R.fail("local " + llvm::Twine(*Local) + " of " +
                    llvm::Twine(Code.Locals.size()));
    I.Index = *Local;
    const ValueType T = Code.Locals[*Local];
    I.Operand = T;
    if (C != 0x20)
      if (auto V = pop(T); !V)
        return V.takeError();
    if (C != 0x21)
      push(T);
    return llvm::Error::success();
  }
  case 0x23:   // global.get
  case 0x24: { // global.set
    auto Global = R.index("a global");
    if (!Global)
      return Global.takeError();
    bool Mutable = false;
    auto T = globalType(*Global, Mutable);
    if (!T)
      return T.takeError();
    I.Index = *Global;
    I.Operand = *T;
    if (C == 0x23) {
      push(*T);
      return llvm::Error::success();
    }
    if (!Mutable)
      return R.fail("global.set of immutable global " + llvm::Twine(*Global));
    if (auto V = pop(*T); !V)
      return V.takeError();
    return llvm::Error::success();
  }
  case 0x3F:   // memory.size
  case 0x40: { // memory.grow
    auto Memory = R.index("a memory");
    if (!Memory)
      return Memory.takeError();
    bool Is64 = false;
    uint32_t Index = *Memory;
    if (auto E = memoryIndex(Index, Is64))
      return E;
    I.Index = Index;
    const ValueType Pages = Is64 ? I64 : I32;
    if (C == 0x40)
      if (auto V = pop(Pages); !V)
        return V.takeError();
    push(Pages);
    I.Operand = Pages;
    return llvm::Error::success();
  }
  case 0x41: { // i32.const
    auto V = R.signedNumber(32, "an i32 constant");
    if (!V)
      return V.takeError();
    I.Constant = uint32_t(*V);
    I.Operand = I32;
    push(I32);
    return llvm::Error::success();
  }
  case 0x42: { // i64.const
    auto V = R.signedNumber(64, "an i64 constant");
    if (!V)
      return V.takeError();
    I.Constant = uint64_t(*V);
    I.Operand = I64;
    push(I64);
    return llvm::Error::success();
  }
  case 0x43:   // f32.const
  case 0x44: { // f64.const
    const unsigned Size = C == 0x43 ? 4 : 8;
    auto Bits = R.take(Size, "a float constant");
    if (!Bits)
      return Bits.takeError();
    for (unsigned N = 0; N < Size; ++N)
      I.Constant |= uint64_t((*Bits)[N]) << (8 * N);
    I.Operand = Size == 4 ? F32 : F64;
    push(I.Operand);
    return llvm::Error::success();
  }
  case 0xFD52:   // v128.bitselect
  case 0xFDAB:   // i32x4.shl
  case 0xFDAC:   // i32x4.shr_s
  case 0xFDAD: { // i32x4.shr_u
    if (auto V = pop(C == 0xFD52 ? V128 : I32); !V)
      return V.takeError();
    if (C == 0xFD52)
      if (auto V = pop(V128); !V)
        return V.takeError();
    if (auto V = pop(V128); !V)
      return V.takeError();
    I.Operand = V128;
    push(V128);
    return llvm::Error::success();
  }
  case 0xFD1B:   // i32x4.extract_lane
  case 0xFD1C:   // i32x4.replace_lane
  case 0xFD1D:   // i64x2.extract_lane
  case 0xFD1F:   // f32x4.extract_lane
  case 0xFD20:   // f32x4.replace_lane
  case 0xFD54:   // v128.load8_lane
  case 0xFD55:   // v128.load16_lane
  case 0xFD56:   // v128.load32_lane
  case 0xFD57:   // v128.load64_lane
  case 0xFD58:   // v128.store8_lane
  case 0xFD59:   // v128.store16_lane
  case 0xFD5A:   // v128.store32_lane
  case 0xFD5B: { // v128.store64_lane
    const bool Memory = C >= 0xFD54;
    const unsigned Width = Memory        ? 1u << ((C - 0xFD54) % 4)
                           : C == 0xFD1D ? 8
                                         : 4;
    if (Memory) {
      const bool Load = C < 0xFD58;
      if (auto E = memoryAccess(Signature{1, V128, {}, Width, Load, !Load}))
        return E;
    } else {
      const bool Replace = C == 0xFD1C || C == 0xFD20;
      const ValueType Scalar = C == 0xFD1D ? I64 : C < 0xFD1F ? I32 : F32;
      if (Replace)
        if (auto V = pop(Scalar); !V)
          return V.takeError();
      if (auto V = pop(V128); !V)
        return V.takeError();
      I.Operand = Replace ? V128 : Scalar;
      push(I.Operand);
    }
    auto Lane = R.byte("a SIMD lane index");
    if (!Lane)
      return Lane.takeError();
    if (*Lane >= 16 / Width)
      return R.fail(opcodeName(C) + " needs a lane index below " +
                    llvm::Twine(16 / Width));
    I.Lane = *Lane;
    return llvm::Error::success();
  }
  case 0xFD0C:   // v128.const
  case 0xFD0D: { // i8x16.shuffle
    auto Bits = R.take(16, C == 0xFD0C ? "a v128 constant" : "a shuffle mask");
    if (!Bits)
      return Bits.takeError();
    if (C == 0xFD0D) {
      for (uint8_t Byte : *Bits)
        if (Byte >= 32)
          return R.fail("i8x16.shuffle needs indices below 32");
      for (unsigned K = 0; K != 2; ++K)
        if (auto V = pop(V128); !V)
          return V.takeError();
    }
    for (unsigned N = 0; N < 8; ++N) {
      I.Constant |= uint64_t((*Bits)[N]) << (8 * N);
      I.ConstantHigh |= uint64_t((*Bits)[N + 8]) << (8 * N);
    }
    I.Operand = V128;
    push(V128);
    return llvm::Error::success();
  }
  case 0xFC08:   // memory.init
  case 0xFC0A:   // memory.copy
  case 0xFC0B: { // memory.fill
    uint32_t Memory = 0, Second = 0;
    if (C == 0xFC08) {
      auto Data = R.index("a data segment");
      if (!Data)
        return Data.takeError();
      if (*Data >= M.Data.size())
        return R.fail("data segment " + llvm::Twine(*Data) + " of " +
                      llvm::Twine(M.Data.size()));
      I.Constant = *Data;
    }
    auto First = R.index("a memory");
    if (!First)
      return First.takeError();
    Memory = *First;
    if (C == 0xFC0A) {
      auto Other = R.index("a memory");
      if (!Other)
        return Other.takeError();
      Second = *Other;
    }
    bool Is64 = false, OtherIs64 = false;
    if (auto E = memoryIndex(Memory, Is64))
      return E;
    if (auto E = memoryIndex(Second, OtherIs64))
      return E;
    I.Index = Memory;
    I.Table = Second;
    const ValueType Address = Is64 ? I64 : I32;
    // memory.init: destination, data offset, size; memory.copy:
    // destination, source, size; memory.fill: destination, byte, size.
    const ValueType Middle = C == 0xFC0A   ? (OtherIs64 ? I64 : I32)
                             : C == 0xFC0B ? I32
                                           : I32;
    // memory.copy's size indexes both memories: an i64 only when both are
    // 64-bit.
    const ValueType Size = C == 0xFC08                 ? I32
                           : C == 0xFC0A && !OtherIs64 ? I32
                                                       : Address;
    if (auto V = pop(Size); !V)
      return V.takeError();
    if (auto V = pop(Middle); !V)
      return V.takeError();
    if (auto V = pop(Address); !V)
      return V.takeError();
    return llvm::Error::success();
  }
  case 0xFC09: { // data.drop
    auto Data = R.index("a data segment");
    if (!Data)
      return Data.takeError();
    if (*Data >= M.Data.size())
      return R.fail("data segment " + llvm::Twine(*Data) + " of " +
                    llvm::Twine(M.Data.size()));
    I.Constant = *Data;
    return llvm::Error::success();
  }
  default:
    return R.fail(unreadOpcode(C) + " (" + hex(C) +
                  ") is of a kind this reader does not read");
  }
}

llvm::Error Validator::run(VMInstructionBudget *Budget) {
  // The function's own block takes nothing and leaves its results.
  Instruction Body;
  Body.Offset = R.offset();
  Body.Code = kBlock;
  Body.Type.Results = Type.Results;
  Code.Instructions.push_back(Body);
  Frames.push_back({kBlock, Body.Type, 0, false, 0});
  const size_t Limit =
      Budget ? std::min(Budget->Remaining, kMaxWasmFunctionInstructions)
             : kMaxWasmFunctionInstructions;
  while (!Frames.empty()) {
    // The implicit outer block is not an instruction in the file.
    if (Code.Instructions.size() > Limit) {
      if (Budget && Limit == Budget->Remaining) {
        Budget->Exceeded = true;
        return R.fail("document instruction budget exceeded");
      }
      return R.fail("the function has more than the " + llvm::Twine(Limit) +
                    " instructions this reader reads");
    }
    if (R.done())
      return R.fail("the function's code ends before its blocks do");
    Instruction I;
    I.Offset = R.offset();
    I.Height = uint32_t(Values.size());
    I.Dead = Frames.back().Unreachable;
    auto First = R.byte("an opcode");
    if (!First)
      return First.takeError();
    Opcode C = *First;
    if (*First == 0xFC || *First == 0xFD || *First == 0xFE || *First == 0xFB) {
      auto Sub = R.unsignedNumber(32, "a prefixed opcode");
      if (!Sub)
        return Sub.takeError();
      if (*Sub > 0xFF)
        return R.fail(unreadOpcode(uint32_t(*First) << 8) + " (" + hex(*First) +
                      " " + hex(*Sub) +
                      ") is of a kind this reader does not read");
      C = uint32_t(*First) << 8 | uint32_t(*Sub);
    }
    I.Code = C;
    Code.Instructions.push_back(std::move(I));
    if (auto E = instruction(C))
      return E;
    Instruction &Done = Code.Instructions.back();
    Done.Size = uint32_t(R.offset() - Done.Offset);
  }
  if (!R.done())
    return R.fail("code follows the function's last end");
  if (Budget)
    Budget->Remaining -= Code.Instructions.size() - 1;
  return llvm::Error::success();
}

} // namespace

llvm::StringRef opcodeName(Opcode Code) {
  switch (Code) {
#define NEVERD_WASM_UNARY(C, Name, In, Out)                                    \
  case C:                                                                      \
    return Name;
#define NEVERD_WASM_BINARY(C, Name, In, Out)                                   \
  case C:                                                                      \
    return Name;
#define NEVERD_WASM_LOAD(C, Name, Out, N)                                      \
  case C:                                                                      \
    return Name;
#define NEVERD_WASM_ATOMIC(C, Name, T, N, Op)                                  \
  case C:                                                                      \
    return Name;
#define NEVERD_WASM_STORE(C, Name, In, N)                                      \
  case C:                                                                      \
    return Name;
#define NEVERD_WASM_OTHER(C, Name)                                             \
  case C:                                                                      \
    return Name;
#include "neverd/loader/Wasm/WasmOpcodes.def"
  default:
    return "";
  }
}

llvm::Expected<FunctionCode> readFunctionCode(const Module &M,
                                              llvm::ArrayRef<uint8_t> File,
                                              uint32_t Function,
                                              VMInstructionBudget *Budget) {
  if (Function < M.ImportedFunctions ||
      Function - M.ImportedFunctions >= M.Functions.size())
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "WebAssembly module: function " +
                                       llvm::Twine(Function) +
                                       " is not one the module defines");
  const struct Function &F = M.Functions[Function - M.ImportedFunctions];
  const FunctionType &Type = M.Types[F.TypeIndex];
  if (F.BodyOffset + F.BodySize > File.size())
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "WebAssembly module: function " +
                                       llvm::Twine(Function) +
                                       " lies past the file read");
  FunctionCode Code;
  Code.Function = Function;
  Code.Locals = Type.Params;
  for (const LocalRun &Run : F.Locals)
    Code.Locals.insert(Code.Locals.end(), Run.Count, Run.Type);
  const uint64_t CodeBytes = F.BodyOffset + F.BodySize - F.CodeOffset;
  Reader R(File.slice(F.CodeOffset, CodeBytes), F.CodeOffset);
  Validator V(M, R, Code, Type);
  if (auto E = V.run(Budget))
    return std::move(E);
  return Code;
}

} // namespace neverd::wasm

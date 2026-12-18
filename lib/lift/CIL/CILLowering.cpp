//===- CILLowering.cpp - CIL methods as carrier LowIR ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Each instruction of a method's CIL as the LowIR operations ECMA-335
/// partition III gives it. A typing pass first gives each stack position at
/// each instruction its kind, as the verification algorithm does (III.1.7);
/// the values then live in temporaries while a block holds them and in
/// their positions' slots across blocks. A small integer variable (bool,
/// char, int8, int16) holds its own width and widens to int32 as CIL loads
/// it; a value stored to one narrows to it.
//===----------------------------------------------------------------------===//

#include "neverd/lift/CIL/CILLowering.h"

#include "neverd/ir/NdTypes.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/CIL/CILNames.h"
#include "neverd/loader/CIL/CILReferences.h"
#include "neverd/loader/Limits.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/Twine.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>

namespace neverd::cil {
namespace {

using Kinds = std::vector<StackKind>;

/// A value type's values take StackKind::Value plus the type's number
/// among the method's (Lowering::ValueTypes): a stack's kinds then say
/// which value type each holds.
bool isValueKind(StackKind K) {
  return static_cast<uint8_t>(K) >= static_cast<uint8_t>(StackKind::Value);
}
uint16_t bytesOf(StackKind K) {
  return K == StackKind::I4 || K == StackKind::F4 ? 4 : 8;
}
bool isFloat(StackKind K) { return K == StackKind::F4 || K == StackKind::F8; }
const char *kindName(StackKind K) {
  static const char *const Names[] = {"int32",   "int64",   "native int",
                                      "float32", "float64", "reference"};
  return isValueKind(K) ? "a value type" : Names[static_cast<uint8_t>(K)];
}

SigType objectType() {
  SigType T;
  T.Kind = ElementType::Object;
  return T;
}

/// The type ldind or stind reads or writes (III.3.42, III.3.62).
SigType indirectType(Opcode C) {
  SigType T;
  switch (C) {
  case 0x46:
  case 0x52:
    T.Kind = ElementType::I1;
    break;
  case 0x47:
    T.Kind = ElementType::U1;
    break;
  case 0x48:
  case 0x53:
    T.Kind = ElementType::I2;
    break;
  case 0x49:
    T.Kind = ElementType::U2;
    break;
  case 0x4A:
  case 0x54:
    T.Kind = ElementType::I4;
    break;
  case 0x4B:
    T.Kind = ElementType::U4;
    break;
  case 0x4C:
  case 0x55:
    T.Kind = ElementType::I8;
    break;
  case 0x4D:
  case 0xDF:
    T.Kind = ElementType::I;
    break;
  case 0x4E:
  case 0x56:
    T.Kind = ElementType::R4;
    break;
  case 0x4F:
  case 0x57:
    T.Kind = ElementType::R8;
    break;
  default:
    T.Kind = ElementType::Object;
    break;
  }
  return T;
}

/// The bytes a variable of type \p T holds: a small integer its own width.
uint16_t declaredBytes(const SigType &T) {
  switch (T.Kind) {
  case ElementType::Boolean:
  case ElementType::I1:
  case ElementType::U1:
    return 1;
  case ElementType::Char:
  case ElementType::I2:
  case ElementType::U2:
    return 2;
  case ElementType::I4:
  case ElementType::U4:
  case ElementType::R4:
    return 4;
  default:
    return 8;
  }
}
/// Whether a small integer of type \p T widens by its sign.
bool declaredSigned(const SigType &T) {
  return T.Kind == ElementType::I1 || T.Kind == ElementType::I2;
}

/// Whether a value of kind \p From stands where one of kind \p To is
/// expected (III.1.8.1.3): int32 and native int convert, as do the two
/// floating widths; native ints, int64s and references, all of the
/// carrier's 64 bits, pass as they are.
bool assignable(StackKind From, StackKind To) {
  const auto Pair = [&](StackKind A, StackKind B) {
    return (From == A && To == B) || (From == B && To == A);
  };
  return From == To || Pair(StackKind::I4, StackKind::I) ||
         Pair(StackKind::F4, StackKind::F8) ||
         Pair(StackKind::I8, StackKind::I) ||
         Pair(StackKind::I, StackKind::Ref);
}

/// The kind of a binary numeric operation's result (III.1.5, table 2), or
/// none where CIL defines none.
std::optional<StackKind> binaryKind(StackKind A, StackKind B, bool Subtract) {
  if (isFloat(A) && isFloat(B))
    return A == StackKind::F8 || B == StackKind::F8 ? StackKind::F8
                                                    : StackKind::F4;
  if (isFloat(A) || isFloat(B))
    return std::nullopt;
  if (A == StackKind::Ref || B == StackKind::Ref) {
    // A managed pointer and an offset; the distance between two.
    if (A == StackKind::Ref && B == StackKind::Ref)
      return Subtract ? std::optional(StackKind::I) : std::nullopt;
    if (A == StackKind::I8 || B == StackKind::I8)
      return std::nullopt;
    return StackKind::Ref;
  }
  if (A == StackKind::I8 || B == StackKind::I8)
    return A == B ? std::optional(StackKind::I8) : std::nullopt;
  if (A == StackKind::I4 && B == StackKind::I4)
    return StackKind::I4;
  return StackKind::I;
}

llvm::Error failure(const llvm::Twine &Why) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "CIL lowering: " + Why);
}

/// Where a call's arguments (`this` first) and its result live on the
/// carrier, with their declared types.
struct Carrier {
  /// The parameters, `this` first, an enum's its underlying type and a
  /// value type's itself, which the carrier passes the address of a copy
  /// of (Params holds that address's place).
  std::vector<SigType> ParamTypes;
  std::vector<SourceABIValueLocation> Params;
  std::optional<SigType> ResultType;
  std::optional<SourceABIValueLocation> Result;
  /// A result of a value type: the caller's storage, whose address the
  /// carrier passes before the parameters (ResultAddress). ResultType and
  /// Result are then none.
  std::optional<SigType> IndirectResult;
  std::optional<SourceABIValueLocation> ResultAddress;
};

llvm::Expected<Carrier> carrierOf(const Metadata &M, const MethodSig &Sig) {
  if (Sig.Convention != 0)
    return failure("a method of calling convention " +
                   llvm::Twine(unsigned(Sig.Convention)) +
                   " is not lowered yet");
  if (Sig.GenericParams)
    return failure("a generic method is not lowered yet");
  Carrier C;
  if (Sig.HasThis && !Sig.ExplicitThis)
    C.ParamTypes.push_back(objectType());
  for (const SigType &P : Sig.Params)
    C.ParamTypes.push_back(underlyingType(M, P));
  unsigned Integers = 0, Floats = 0;
  int64_t Stack = 0;
  // An address the carrier passes: the next integer register, else a
  // stack slot.
  const auto Address = [&] {
    SourceABIValueLocation L;
    L.ValueBytes = 8;
    if (Integers < 8) {
      L.Kind = SourceABICarrierKind::IntegerRegister;
      L.RegisterOffset = a64reg::X0 + 8 * Integers++;
    } else {
      L.Kind = SourceABICarrierKind::Stack;
      L.EntryStackOffset = Stack;
      Stack += 8;
    }
    return L;
  };
  if (Sig.Return.Kind != ElementType::Void &&
      isValueTypeSignature(underlyingType(M, Sig.Return))) {
    C.IndirectResult = underlyingType(M, Sig.Return);
    C.ResultAddress = Address();
  }
  for (const SigType &T : C.ParamTypes) {
    const auto K = stackKind(T);
    if (!K && isValueTypeSignature(T)) {
      C.Params.push_back(Address());
      continue;
    }
    if (!K)
      return failure("a parameter of type " + typeName(M, T) +
                     " has no carrier yet");
    SourceABIValueLocation L;
    L.ValueBytes = declaredBytes(T);
    if (!isFloat(*K) && Integers < 8) {
      L.Kind = SourceABICarrierKind::IntegerRegister;
      L.RegisterOffset = a64reg::X0 + 8 * Integers++;
    } else if (isFloat(*K) && Floats < 8) {
      L.Kind = SourceABICarrierKind::FloatingRegister;
      L.RegisterOffset = a64reg::V(Floats++);
    } else {
      L.Kind = SourceABICarrierKind::Stack;
      L.EntryStackOffset = Stack;
      Stack += 8;
    }
    C.Params.push_back(L);
  }
  if (Sig.Return.Kind != ElementType::Void && !C.IndirectResult) {
    const SigType Return = underlyingType(M, Sig.Return);
    const auto K = stackKind(Return);
    if (!K)
      return failure("a result of type " + typeName(M, Sig.Return) +
                     " has no carrier yet");
    SourceABIValueLocation L;
    L.ValueBytes = declaredBytes(Return);
    L.Kind = isFloat(*K) ? SourceABICarrierKind::FloatingRegister
                         : SourceABICarrierKind::IntegerRegister;
    L.RegisterOffset = isFloat(*K) ? a64reg::V(0) : a64reg::X0;
    C.ResultType = Return;
    C.Result = L;
  }
  return std::move(C);
}

NdVar location(const SourceABIValueLocation &L) {
  return NdVar::reg(L.RegisterOffset, L.ValueBytes);
}

/// The C type a value of signature type \p T reads as.
TypeRef sourceType(const SigType &T) {
  switch (T.Kind) {
  case ElementType::Boolean:
  case ElementType::U1:
    return NdType::makeInt(1, false);
  case ElementType::Char:
  case ElementType::U2:
    return NdType::makeInt(2, false);
  case ElementType::I1:
    return NdType::makeInt(1, true);
  case ElementType::I2:
    return NdType::makeInt(2, true);
  case ElementType::I4:
    return NdType::makeInt(4, true);
  case ElementType::U4:
    return NdType::makeInt(4, false);
  case ElementType::I8:
  case ElementType::I:
    return NdType::makeInt(8, true);
  case ElementType::U8:
  case ElementType::U:
    return NdType::makeInt(8, false);
  case ElementType::R4:
    return NdType::makeFloat(4);
  case ElementType::R8:
    return NdType::makeFloat(8);
  case ElementType::Void:
    return NdType::makeVoid();
  default:
    return NdType::makePtr(NdType::makeVoid());
  }
}

/// The floating constant of \p Bytes bytes nearest \p Value.
NdVar floatConstant(double Value, uint16_t Bytes) {
  uint64_t Pattern = 0;
  if (Bytes == 4) {
    const float V = float(Value);
    uint32_t P;
    static_assert(sizeof(P) == sizeof(V));
    std::memcpy(&P, &V, 4);
    Pattern = P;
  } else {
    std::memcpy(&Pattern, &Value, 8);
  }
  return NdVar::scalar(Pattern, Bytes);
}

constexpr uint32_t MethodVirtual = 0x0040, MethodFinal = 0x0020,
                   MethodStatic = 0x0010, FieldStatic = 0x0010;

/// How a compare-and-branch instruction tests (III.3.5-3.13): the compare
/// instruction (0xFE01-0xFE05) it branches on for integers and for floats,
/// and whether it branches when that compare is false. A branch on an
/// unordered or unsigned relation is the complement of an ordered or signed
/// one, and the reverse.
struct BranchForm {
  Opcode Integers, Floats;
  bool Negated;
};
constexpr BranchForm BranchForms[10] = {
    {0xFE01, 0xFE01, false}, // beq
    {0xFE04, 0xFE05, true},  // bge
    {0xFE02, 0xFE02, false}, // bgt
    {0xFE02, 0xFE03, true},  // ble
    {0xFE04, 0xFE04, false}, // blt
    {0xFE01, 0xFE01, true},  // bne.un
    {0xFE05, 0xFE04, true},  // bge.un
    {0xFE03, 0xFE03, false}, // bgt.un
    {0xFE03, 0xFE02, true},  // ble.un
    {0xFE05, 0xFE05, false}, // blt.un
};

class Lowering {
public:
  Lowering(const Metadata &M, const MethodCode &Code, Carrier Signature,
           const ObjectLayouts &Layouts)
      : M(M), Code(Code), Sig(std::move(Signature)), Layouts(Layouts) {
    for (const SigType &T : Code.Locals)
      Locals.push_back(underlyingType(M, T));
  }

  llvm::Expected<LowFunc> run();

private:
  const Metadata &M;
  const MethodCode &Code;
  Carrier Sig;
  const ObjectLayouts &Layouts;
  /// The locals' types, an enum's its underlying type.
  std::vector<SigType> Locals;
  LowFunc F;
  /// Each instruction's stack kinds on entry; none for one control never
  /// reaches.
  std::vector<std::optional<Kinds>> Entry;
  std::vector<bool> Leader;
  uint32_t MaxHeight = 0;
  std::map<size_t, int> LeaderBlocks;
  int Current = -1;
  va_t PC = 0;
  uint64_t NextTemp = 0;
  uint64_t Frame = 0;
  /// The frame offset of each argument and local whose address the code
  /// takes (ldarga, ldloca): it lives in that slot of the frame, not in a
  /// variable, so the address reaches what it holds.
  std::map<uint32_t, uint64_t> ArgSlots, LocalSlots;
  Kinds Stack;
  struct Live {
    NdVar Value;
    bool Dirty = false;
    /// The value is the address of an element or a field CIL checked its
    /// array or object for: a pointer that is not null.
    bool NonNull = false;
  };
  std::vector<std::optional<Live>> Values;
  bool Reachable = true;
  std::map<va_t, va_t> Made;
  va_t SideBase = 0, SideCount = 0;

  // Arguments, locals and each stack height's slot of each kind are
  // variables of the whole method; temporaries follow them.
  static constexpr uint64_t ArgBase = 0x100000, LocalBase = 0x200000,
                            StackBase = 0x400000;
  static_assert(
      ArgBase + 16 * (uint64_t(limits::loader::kMaxCILSignatureParams) + 1) <=
      LocalBase);
  static_assert(LocalBase + 16 * uint64_t(limits::loader::kMaxCILLocals) <=
                StackBase);
  const NdVar SP = NdVar::reg(a64reg::SP, 8);

  llvm::Error fail(uint64_t Offset, const llvm::Twine &Why) const {
    return failure("method " + llvm::Twine(Code.Method) + " at IL_" +
                   llvm::utohexstr(Offset, false, 4) + ": " + Why);
  }

  NdVar argVar(uint32_t I) const {
    return NdVar::tmp(ArgBase + 16 * uint64_t(I),
                      declaredBytes(Sig.ParamTypes[I]));
  }
  NdVar localVar(uint32_t I) const {
    return NdVar::tmp(LocalBase + 16 * uint64_t(I), declaredBytes(Locals[I]));
  }
  NdVar stackVar(uint32_t H, StackKind K) const {
    return NdVar::tmp(
        StackBase + 128 * uint64_t(H) +
            16 * static_cast<uint8_t>(isValueKind(K) ? StackKind::Value : K),
        bytesOf(K));
  }
  /// The value types the method's stack holds, in the order the typing met
  /// them: StackKind::Value + n is the n-th one's.
  mutable std::vector<const ValueLayout *> ValueTypes;
  /// The kind a value of type \p T takes on the stack: a value type's own,
  /// or stackKind's; an error for a type none carries.
  llvm::Expected<StackKind> kindOf(const SigType &T, uint64_t Offset) const {
    if (const auto K = stackKind(T))
      return *K;
    if (!isValueTypeSignature(T))
      return fail(Offset,
                  "a value of type " + typeName(M, T) + " is not lowered yet");
    return kindOf(Layouts.valueLayout(T), Offset);
  }
  llvm::Expected<StackKind> kindOf(const ValueLayout &L,
                                   uint64_t Offset) const {
    if (!L.Why.empty())
      return fail(Offset, "a value of type " + L.Name + ", " + L.Why +
                              ", is not lowered yet");
    auto It = llvm::find(ValueTypes, &L);
    if (It == ValueTypes.end()) {
      if (static_cast<uint8_t>(StackKind::Value) + ValueTypes.size() > 0xFF)
        return fail(Offset, "more value types than the stack's kinds tell");
      ValueTypes.push_back(&L);
      It = ValueTypes.end() - 1;
    }
    return StackKind(static_cast<uint8_t>(StackKind::Value) +
                     (It - ValueTypes.begin()));
  }
  /// The layout of a value type's kind.
  const ValueLayout &valueTypeOf(StackKind K) const {
    return *ValueTypes[static_cast<uint8_t>(K) -
                       static_cast<uint8_t>(StackKind::Value)];
  }
  NdVar temp(uint16_t Bytes) {
    const NdVar V = NdVar::tmp(NextTemp, Bytes);
    NextTemp += 16;
    return V;
  }

  va_t at(uint64_t Offset) const {
    return CILLayout::codeAddress(Code.Method, Offset);
  }
  int newBlock(va_t Start) {
    LowBlock B;
    B.Id = int(F.Blocks.size());
    B.StartAddr = Start;
    B.EndAddr = Start;
    F.Blocks.push_back(std::move(B));
    return F.Blocks.back().Id;
  }
  /// A block at an instruction: the addresses after the instruction's own,
  /// 1 << OffsetShift of them for each of its bytes.
  int blockAt(va_t Base) {
    va_t &K = Made[Base];
    return newBlock(Base + ++K);
  }
  /// A block only branches enter (a throw), after the method's last
  /// instruction, inside no other block.
  int sideBlock() { return newBlock(SideBase + ++SideCount); }
  int leaderBlock(size_t Index) {
    auto It = LeaderBlocks.find(Index);
    if (It != LeaderBlocks.end())
      return It->second;
    const int B = blockAt(at(Code.Instructions[Index].Offset));
    LeaderBlocks.emplace(Index, B);
    return B;
  }
  int targetBlock(uint64_t Offset) { return leaderBlock(*Code.at(Offset)); }

  LowOp &emit(NdOp Opcode, NdVar Output, std::initializer_list<NdVar> Inputs) {
    LowOp O;
    O.Opcode = Opcode;
    O.Addr = std::max(PC, F.Blocks[Current].StartAddr);
    O.Output = Output;
    for (const NdVar &V : Inputs)
      O.addInput(V);
    LowBlock &B = F.Blocks[Current];
    O.Seq = uint32_t(B.Ops.size());
    B.Ops.push_back(std::move(O));
    return B.Ops.back();
  }
  void edge(int From, int To) {
    F.Blocks[From].Succs.push_back(To);
    F.Blocks[To].Preds.push_back(From);
  }

  /// The value \p Depth places below the top (0 the top): the current
  /// block's temporary, or its slot's value.
  NdVar operand(unsigned Depth) {
    const uint32_t H = uint32_t(Stack.size()) - 1 - Depth;
    if (!Values[H])
      Values[H] = Live{stackVar(H, Stack[H]), false};
    return Values[H]->Value;
  }
  StackKind kindAt(unsigned Depth) const {
    return Stack[Stack.size() - 1 - Depth];
  }
  void pop(unsigned N) {
    Stack.resize(Stack.size() - N);
    Values.resize(Stack.size());
  }
  void push(StackKind K, NdVar V, bool NonNull = false) {
    Stack.push_back(K);
    Values.push_back(Live{V, true, NonNull});
  }
  bool nonNull(unsigned Depth) const {
    const auto &V = Values[Stack.size() - 1 - Depth];
    return V && V->NonNull;
  }
  void pushNew(StackKind K, NdVar Constant) {
    const NdVar V = temp(bytesOf(K));
    emit(NdOp::COPY, V, {Constant});
    push(K, V);
  }
  void spill() {
    for (uint32_t H = 0; H < Stack.size(); ++H)
      if (Values[H] && Values[H]->Dirty)
        emit(NdOp::COPY, stackVar(H, Stack[H]), {Values[H]->Value});
    Values.assign(Stack.size(), std::nullopt);
  }
  void enter(int Block) {
    Current = Block;
    Values.assign(Stack.size(), std::nullopt);
    Reachable = true;
  }
  void branchTo(int Target) {
    spill();
    emit(NdOp::BRANCH, {}, {NdVar::cst(F.Blocks[Target].StartAddr, 8)});
    edge(Current, Target);
    Reachable = false;
  }
  /// A branch to \p Taken when \p Condition holds; the current block then
  /// continues at a new block, with every value in its slot.
  void branchIf(NdVar Condition, int Taken) {
    spill();
    emit(NdOp::COND_BR, {},
         {NdVar::cst(F.Blocks[Taken].StartAddr, 8), Condition});
    const int From = Current;
    const int Next = blockAt(PC);
    edge(From, Taken);
    edge(From, Next);
    enter(Next);
  }
  /// Raise helper \p H's exception, or throw \p Object: a call that does
  /// not return.
  void throwHere(CILHelper H, std::optional<NdVar> Object = std::nullopt) {
    if (Object)
      emit(NdOp::COPY, NdVar::reg(a64reg::X0, 8), {*Object});
    const LowOp &Call = emit(NdOp::CALL, {}, {NdVar::cst(helperAddress(H), 8)});
    // The call ends its block: its instruction says it does not return, as
    // a native call to a routine that does not return says it.
    LowInstructionBoundary Boundary;
    Boundary.Address = Call.Addr;
    Boundary.Size = 1;
    Boundary.FirstOp = F.Blocks[Current].Ops.size() - 1;
    Boundary.OpCount = 1;
    Boundary.Control = LowInstructionControl::Call;
    Boundary.ControlFlags =
        LowInstructionControlFlag::Call | LowInstructionControlFlag::NoReturn;
    Boundary.Immediate = helperAddress(H);
    F.Blocks[Current].InstructionBoundaries.push_back(std::move(Boundary));
    Reachable = false;
  }
  /// Raise helper \p H's exception when \p Condition holds. The values on
  /// the stack are in their slots after it.
  void throwIf(NdVar Condition, CILHelper H) {
    const int Throw = sideBlock();
    branchIf(Condition, Throw);
    const int Here = Current;
    const auto Kept = Values;
    Current = Throw;
    throwHere(H);
    Current = Here;
    Values = Kept;
    Reachable = true;
  }

  /// The address of the element of the array at stack depth \p Array that
  /// the index at depth \p Index picks, \p Bytes wide, after the checks
  /// CIL makes: NullReferenceException for a null array and
  /// IndexOutOfRangeException for an index past its length (III.4.7).
  NdVar element(unsigned Array, unsigned Index, uint16_t Bytes) {
    const NdVar Null = temp(1);
    emit(NdOp::INT_EQUAL, Null, {operand(Array), NdVar::scalar(0, 8)});
    throwIf(Null, CILHelper::ThrowNullReference);
    const NdVar Length = temp(8);
    emit(NdOp::LOAD, Length, {operand(Array)});
    // An int32 index is a native one by its sign; one below zero is past
    // every length as an unsigned number.
    const NdVar At = convertKind(operand(Index), kindAt(Index), StackKind::I);
    const NdVar Within = temp(1);
    emit(NdOp::INT_LESS, Within, {At, Length});
    const NdVar Past = temp(1);
    emit(NdOp::BOOL_NOT, Past, {Within});
    throwIf(Past, CILHelper::ThrowIndexOutOfRange);
    // A temporary lives in its block: the index is read again past the
    // check.
    const NdVar Index64 =
        convertKind(operand(Index), kindAt(Index), StackKind::I);
    const NdVar Offset = temp(8);
    emit(NdOp::INT_MULT, Offset, {Index64, NdVar::scalar(Bytes, 8)});
    const NdVar Start = temp(8);
    emit(NdOp::INT_ADD, Start,
         {operand(Array), NdVar::scalar(CILLayout::ArrayLengthBytes, 8)});
    const NdVar Address = temp(8);
    emit(NdOp::INT_ADD, Address, {Start, Offset});
    return Address;
  }

  NdVar slotAddress(int64_t Offset) {
    const NdVar A = temp(8);
    emit(NdOp::INT_ADD, A, {SP, NdVar::scalar(uint64_t(Offset), 8)});
    return A;
  }
  /// The frame offset of the value type value each instruction that makes
  /// one pushes, by the instruction's offset.
  std::map<uint64_t, uint64_t> ValueSlots;
  /// \p Base plus \p Offset bytes.
  NdVar offsetAddress(const NdVar &Base, uint64_t Offset) {
    if (!Offset)
      return Base;
    const NdVar A = temp(8);
    emit(NdOp::INT_ADD, A, {Base, NdVar::scalar(Offset, 8)});
    return A;
  }
  /// Copies \p Bytes bytes to address \p To from address \p From, a value
  /// type's value, eight bytes at a time where they fill them.
  void copyBytes(const NdVar &To, const NdVar &From, uint32_t Bytes) {
    for (uint32_t At = 0; At < Bytes;) {
      const uint16_t Piece = Bytes - At >= 8   ? 8
                             : Bytes - At >= 4 ? 4
                             : Bytes - At >= 2 ? 2
                                               : 1;
      const NdVar V = temp(Piece);
      emit(NdOp::LOAD, V, {offsetAddress(From, At)});
      emit(NdOp::STORE, {}, {offsetAddress(To, At), V});
      At += Piece;
    }
  }
  /// Zeroes \p Bytes bytes at address \p To.
  void zeroBytes(const NdVar &To, uint32_t Bytes) {
    for (uint32_t At = 0; At < Bytes;) {
      const uint16_t Piece = Bytes - At >= 8   ? 8
                             : Bytes - At >= 4 ? 4
                             : Bytes - At >= 2 ? 2
                                               : 1;
      emit(NdOp::STORE, {}, {offsetAddress(To, At), NdVar::scalar(0, Piece)});
      At += Piece;
    }
  }
  /// Pushes a copy of the value of kind \p K at address \p From, in the
  /// frame slot of the instruction at \p Offset.
  void pushValueCopy(StackKind K, const NdVar &From, uint64_t Offset) {
    const NdVar To = slotAddress(int64_t(ValueSlots.at(Offset)));
    copyBytes(To, From, valueTypeOf(K).Size);
    push(K, To, true);
  }

  /// \p V of kind \p From as kind \p To: an int32 widened by its sign, or
  /// by zero for an unsigned operation, a wider integer narrowed, a float
  /// converted.
  NdVar convertKind(NdVar V, StackKind From, StackKind To,
                    bool Unsigned = false) {
    if (From == To)
      return V;
    if (isFloat(From) && isFloat(To)) {
      const NdVar R = temp(bytesOf(To));
      emit(NdOp::FLOAT_FLOAT2FLOAT, R, {V});
      return R;
    }
    const uint16_t FB = bytesOf(From), TB = bytesOf(To);
    if (FB == TB)
      return V;
    const NdVar R = temp(TB);
    if (TB > FB)
      emit(Unsigned ? NdOp::INT_ZEXT : NdOp::INT_SEXT, R, {V});
    else
      emit(NdOp::SUBBYTES, R, {V, NdVar::scalar(0, 4)});
    return R;
  }
  /// \p V of kind \p From as a variable of type \p T holds it.
  NdVar toDeclared(NdVar V, StackKind From, const SigType &T) {
    const StackKind K = *stackKind(T);
    const NdVar W = convertKind(V, From, K);
    if (declaredBytes(T) >= bytesOf(K))
      return W;
    const NdVar R = temp(declaredBytes(T));
    emit(NdOp::SUBBYTES, R, {W, NdVar::scalar(0, 4)});
    return R;
  }
  /// The value variable \p V of type \p T holds, as CIL loads it: a new
  /// temporary, which a later store to \p V does not change.
  NdVar fromDeclared(NdVar V, const SigType &T) {
    const StackKind K = *stackKind(T);
    const NdVar R = temp(bytesOf(K));
    if (declaredBytes(T) < bytesOf(K))
      emit(declaredSigned(T) ? NdOp::INT_SEXT : NdOp::INT_ZEXT, R, {V});
    else
      emit(NdOp::COPY, R, {V});
    return R;
  }

  /// The address of the caller's storage a value type's result goes to,
  /// which the caller passes before the parameters.
  NdVar resultAddress() const {
    return NdVar::tmp(ArgBase + 16 * uint64_t(Sig.ParamTypes.size()), 8);
  }
  void ret() {
    if (Sig.Result)
      emit(NdOp::COPY, location(*Sig.Result),
           {toDeclared(operand(0), kindAt(0), *Sig.ResultType)});
    if (Sig.IndirectResult)
      copyBytes(resultAddress(), operand(0), valueTypeOf(kindAt(0)).Size);
    emit(NdOp::INT_ADD, SP, {SP, NdVar::scalar(Frame, 8)});
    emit(NdOp::RETURN, {}, {});
    Reachable = false;
  }

  llvm::Expected<MethodSig> callee(const Instruction &I) const {
    auto Target = calleeSignature(M, I.Token);
    if (!Target)
      return fail(I.Offset, llvm::toString(Target.takeError()));
    return Target;
  }
  /// The value type whose method the call or newobj \p I names, as a type
  /// of this assembly's signatures; none for a class's.
  /// Whether a non-virtual call of another assembly's instance method, the
  /// MemberRef \p Row, may call other code than a virtual call of it: the
  /// method is virtual and not final, and its type not sealed, as the
  /// assembly that defines it says; so is one whose assembly is not among
  /// the references, or no method of its name and arity there.
  bool overridable(uint32_t Row) const {
    const auto Unknown = [](llvm::Error E) {
      llvm::consumeError(std::move(E));
      return true;
    };
    auto Parent =
        M.decode(CodedIndex::MemberRefParent, M.cell(Table::MemberRef, Row, 0));
    if (!Parent)
      return Unknown(Parent.takeError());
    RowRef Type = *Parent;
    if (Type.Of == Table::TypeSpec) {
      // A generic type's instance: the type it instantiates.
      auto Blob = M.blob(M.cell(Table::TypeSpec, Type.Row, 0));
      if (!Blob)
        return Unknown(Blob.takeError());
      auto Spec = parseTypeSpec(*Blob);
      if (!Spec)
        return Unknown(Spec.takeError());
      if (Spec->Kind != ElementType::GenericInst || Spec->Args.empty())
        return true;
      Type = Spec->Args.front().Type;
    }
    std::optional<DefinedType> Defined;
    if (Type.Of == Table::TypeDef && Type.Row &&
        Type.Row <= M.rows(Table::TypeDef))
      Defined = DefinedType{&M, Type.Row};
    else if (Type.Of == Table::TypeRef && M.Referenced)
      Defined = M.Referenced->resolve(M, Type.Row);
    if (!Defined)
      return true;
    const Metadata &A = *Defined->Assembly;
    constexpr uint32_t Sealed = 0x100, Virtual = 0x40, Final = 0x20;
    if (A.cell(Table::TypeDef, Defined->TypeDef, 0) & Sealed)
      return false;
    auto Name = M.string(M.cell(Table::MemberRef, Row, 1));
    if (!Name)
      return Unknown(Name.takeError());
    auto Called = calleeSignature(M, 0x0A000000 | Row);
    if (!Called)
      return Unknown(Called.takeError());
    bool Found = false;
    const auto [Begin, End] = A.ownedRange(Table::TypeDef, Defined->TypeDef, 5);
    for (uint32_t R = Begin; R < End; ++R) {
      auto Method = A.string(A.cell(Table::MethodDef, R, 3));
      if (!Method)
        return Unknown(Method.takeError());
      if (*Method != *Name)
        continue;
      // An overload of another arity is another method.
      auto Blob = A.blob(A.cell(Table::MethodDef, R, 4));
      if (!Blob)
        return Unknown(Blob.takeError());
      auto Sig = parseMethodSig(*Blob);
      if (!Sig)
        return Unknown(Sig.takeError());
      if (Sig->Params.size() != Called->Params.size())
        continue;
      Found = true;
      const uint32_t Flags = A.cell(Table::MethodDef, R, 2);
      if ((Flags & Virtual) && !(Flags & Final))
        return true;
    }
    return !Found;
  }
  std::optional<SigType> methodValueType(const Instruction &I) const {
    const uint32_t Of = I.Token >> 24, Row = I.Token & 0xFFFFFF;
    RowRef Owner;
    if (Of == uint32_t(Table::MethodDef)) {
      if (const auto Type = owningType(M, Table::MethodDef, Row))
        Owner = RowRef{Table::TypeDef, *Type};
    } else if (Of == uint32_t(Table::MemberRef) && Row &&
               Row <= M.rows(Table::MemberRef)) {
      auto Parent = M.decode(CodedIndex::MemberRefParent,
                             M.cell(Table::MemberRef, Row, 0));
      if (!Parent) {
        llvm::consumeError(Parent.takeError());
        return std::nullopt;
      }
      Owner = *Parent;
    }
    if (!Owner)
      return std::nullopt;
    if (Owner.Of == Table::TypeSpec) {
      auto Blob = M.blob(M.cell(Table::TypeSpec, Owner.Row, 0));
      if (!Blob) {
        llvm::consumeError(Blob.takeError());
        return std::nullopt;
      }
      auto Spec = parseTypeSpec(*Blob);
      if (!Spec) {
        llvm::consumeError(Spec.takeError());
        return std::nullopt;
      }
      if (isValueTypeSignature(*Spec))
        return *Spec;
      return std::nullopt;
    }
    if ((Owner.Of != Table::TypeDef && Owner.Of != Table::TypeRef) ||
        Layouts.isValueType(Owner) != true)
      return std::nullopt;
    SigType Value;
    Value.Kind = ElementType::ValueType;
    Value.Type = Owner;
    return Value;
  }
  /// A static field's type and the address of its storage.
  struct StaticField {
    SigType Type;
    va_t Address = 0;
  };
  llvm::Expected<StaticField> staticField(const Instruction &I) const;
  /// An instance field's type and its offset in its class's objects, or
  /// in its value type's values.
  struct InstanceField {
    SigType Type;
    /// A field of a value type: that type's layout (Type is then unused).
    const ValueLayout *Value = nullptr;
    uint32_t Offset = 0;
    /// The value type the field is of, whose value's address the
    /// instruction takes (a managed pointer, or a value on the stack); none
    /// for a class's field, which an object reference reaches.
    const ValueLayout *Of = nullptr;
  };
  /// The field \p Name of value type \p Of, as InstanceField.
  llvm::Expected<InstanceField> valueField(const Instruction &I,
                                           const ValueLayout &Of,
                                           llvm::StringRef Name) const {
    if (!Of.Why.empty())
      return fail(I.Offset, "a field of " + Of.Name + ", " + Of.Why +
                                ", is not lowered yet");
    const auto It = Of.Fields.find(Name.str());
    if (It == Of.Fields.end())
      return fail(I.Offset, Of.Name + " has no instance field " + Name);
    InstanceField Field;
    Field.Type = It->second.Scalar;
    Field.Value = It->second.Value;
    Field.Offset = It->second.Offset;
    Field.Of = &Of;
    return Field;
  }
  llvm::Expected<InstanceField> instanceField(const Instruction &I) const;
  /// The bytes `sizeof` of the type \p Token names gives: a built-in
  /// value type's (I.8.2.2), a native integer's or a pointer's 8, as the
  /// carrier holds them, an enum's its underlying type's.
  llvm::Expected<uint32_t> sizeOf(const Instruction &I) const;
  /// The type the token \p I carries names, an enum as its underlying type.
  llvm::Expected<SigType> tokenType(const Instruction &I) const;
  /// The element type an array instruction reads or writes: the one its
  /// token names or its opcode's. An element is a value of a built-in type,
  /// an enum's or a reference: a value type's is refused.
  llvm::Expected<SigType> elementType(const Instruction &I) const;

  llvm::Error typing();
  llvm::Error step(const Instruction &I, Kinds &S) const;
  llvm::Error lower(const Instruction &I);
  llvm::Error call(const Instruction &I);
  llvm::Error binary(const Instruction &I);
  llvm::Error conversion(const Instruction &I);
  void floatToInteger(unsigned Bits, bool Signed, bool Checked,
                      StackKind Result);
  NdVar comparison(Opcode Relation, NdVar A, NdVar B, StackKind KA,
                   StackKind KB);
  void prune();
};

llvm::Expected<uint32_t> Lowering::sizeOf(const Instruction &I) const {
  auto Resolved = tokenType(I);
  if (!Resolved)
    return Resolved.takeError();
  // A native integer, a pointer and a reference are 32 bits wide in an
  // assembly that runs only in a 32-bit process (COMIMAGE_FLAGS_32BITREQUIRED).
  constexpr uint32_t Requires32Bit = 0x2;
  if ((M.Flags & Requires32Bit) && declaredBytes(*Resolved) == 8 &&
      Resolved->Kind != ElementType::I8 && Resolved->Kind != ElementType::U8 &&
      Resolved->Kind != ElementType::R8)
    return fail(I.Offset, "sizeof " + typeName(M, *Resolved) +
                              " in an assembly that runs only in a 32-bit "
                              "process is not lowered yet");
  if (isValueTypeSignature(*Resolved)) {
    const ValueLayout &Layout = Layouts.valueLayout(*Resolved);
    if (!Layout.Why.empty())
      return fail(I.Offset, "sizeof " + Layout.Name + ", " + Layout.Why +
                                ", is not lowered yet");
    return Layout.Size;
  }
  switch (Resolved->Kind) {
  case ElementType::ValueType:
  case ElementType::GenericInst:
  case ElementType::Var:
  case ElementType::MVar:
  case ElementType::TypedByRef:
    return fail(I.Offset, "sizeof " + typeName(M, *Resolved) +
                              ", whose layout the lowering does not read "
                              "yet");
  default:
    // A reference type's sizeof is a reference's.
    return declaredBytes(*Resolved);
  }
}

llvm::Expected<SigType> Lowering::elementType(const Instruction &I) const {
  SigType T;
  switch (I.Code) {
  case 0x90:
  case 0x9C:
    T.Kind = ElementType::I1;
    return T;
  case 0x91:
    T.Kind = ElementType::U1;
    return T;
  case 0x92:
  case 0x9D:
    T.Kind = ElementType::I2;
    return T;
  case 0x93:
    T.Kind = ElementType::U2;
    return T;
  case 0x94:
  case 0x9E:
    T.Kind = ElementType::I4;
    return T;
  case 0x95:
    T.Kind = ElementType::U4;
    return T;
  case 0x96:
  case 0x9F:
    T.Kind = ElementType::I8;
    return T;
  case 0x97:
  case 0x9B:
    T.Kind = ElementType::I;
    return T;
  case 0x98:
  case 0xA0:
    T.Kind = ElementType::R4;
    return T;
  case 0x99:
  case 0xA1:
    T.Kind = ElementType::R8;
    return T;
  case 0x9A:
  case 0xA2:
    return objectType();
  default:
    break;
  }
  auto Named = tokenType(I);
  if (!Named)
    return Named.takeError();
  // An element of a value type is its value, as wide as its layout, which
  // an element's offset multiplies.
  if (!stackKind(*Named) && !(isValueTypeSignature(*Named) &&
                              Layouts.valueLayout(*Named).Why.empty() &&
                              Layouts.valueLayout(*Named).Size <= 0xFFFF))
    return fail(I.Offset,
                "an array of " + typeName(M, *Named) + " is not lowered yet");
  return Named;
}

llvm::Expected<SigType> Lowering::tokenType(const Instruction &I) const {
  const uint32_t Of = I.Token >> 24, Row = I.Token & 0xFFFFFF;
  SigType Type;
  if (Of == uint32_t(Table::TypeSpec) && Row &&
      Row <= M.rows(Table::TypeSpec)) {
    auto Blob = M.blob(M.cell(Table::TypeSpec, Row, 0));
    if (!Blob)
      return fail(I.Offset, llvm::toString(Blob.takeError()));
    auto Spec = parseTypeSpec(*Blob);
    if (!Spec)
      return fail(I.Offset, llvm::toString(Spec.takeError()));
    Type = std::move(*Spec);
  } else if ((Of == uint32_t(Table::TypeDef) && Row &&
              Row <= M.rows(Table::TypeDef)) ||
             (Of == uint32_t(Table::TypeRef) && Row &&
              Row <= M.rows(Table::TypeRef))) {
    // A built-in value type by its name in the System namespace.
    static const std::pair<const char *, ElementType> BuiltIn[] = {
        {"System.Boolean", ElementType::Boolean},
        {"System.Char", ElementType::Char},
        {"System.SByte", ElementType::I1},
        {"System.Byte", ElementType::U1},
        {"System.Int16", ElementType::I2},
        {"System.UInt16", ElementType::U2},
        {"System.Int32", ElementType::I4},
        {"System.UInt32", ElementType::U4},
        {"System.Int64", ElementType::I8},
        {"System.UInt64", ElementType::U8},
        {"System.Single", ElementType::R4},
        {"System.Double", ElementType::R8},
        {"System.IntPtr", ElementType::I},
        {"System.UIntPtr", ElementType::U},
        {"System.Object", ElementType::Object},
        {"System.String", ElementType::String}};
    const RowRef Ref{Table(Of), Row};
    const std::string Name = rowTypeName(M, Ref);
    Type.Kind = ElementType::ValueType;
    Type.Type = Ref;
    for (const auto &[Spelling, Kind] : BuiltIn)
      if (Name == Spelling && Of == uint32_t(Table::TypeRef))
        Type.Kind = Kind;
    // A class this assembly defines: a reference's size (III.4.25). A
    // value type extends System.ValueType or System.Enum.
    if (Of == uint32_t(Table::TypeDef)) {
      auto Base =
          M.decode(CodedIndex::TypeDefOrRef, M.cell(Table::TypeDef, Row, 3));
      if (!Base)
        return fail(I.Offset, llvm::toString(Base.takeError()));
      const std::string BaseName = *Base ? rowTypeName(M, *Base) : "";
      // An interface has no base and is a reference type too.
      if (BaseName != "System.ValueType" && BaseName != "System.Enum")
        Type.Kind = ElementType::Class;
    }
  } else {
    return fail(I.Offset,
                "token 0x" + llvm::utohexstr(I.Token) + " names no type");
  }
  // Another assembly's type a signature here tags as a class is one.
  if (Type.Kind == ElementType::ValueType && Of == uint32_t(Table::TypeRef) &&
      Layouts.isValueType(Type.Type) == false)
    Type.Kind = ElementType::Class;
  return underlyingType(M, Type);
}

llvm::Expected<Lowering::InstanceField>
Lowering::instanceField(const Instruction &I) const {
  const uint32_t Of = I.Token >> 24, Row = I.Token & 0xFFFFFF;
  // A field of a value type: of one this assembly defines, or of one a
  // reference or a generic instance names.
  if (Of == uint32_t(Table::Field) && Row && Row <= M.rows(Table::Field) &&
      !(M.cell(Table::Field, Row, 0) & FieldStatic))
    if (const auto Owner = owningType(M, Table::Field, Row);
        Owner && Layouts.isValueType(RowRef{Table::TypeDef, *Owner}) == true) {
      SigType Value;
      Value.Kind = ElementType::ValueType;
      Value.Type = RowRef{Table::TypeDef, *Owner};
      auto Name = M.string(M.cell(Table::Field, Row, 1));
      if (!Name)
        return fail(I.Offset, llvm::toString(Name.takeError()));
      return valueField(I, Layouts.valueLayout(Value), *Name);
    }
  if (Of == uint32_t(Table::MemberRef) && Row &&
      Row <= M.rows(Table::MemberRef)) {
    auto Parent =
        M.decode(CodedIndex::MemberRefParent, M.cell(Table::MemberRef, Row, 0));
    if (!Parent)
      return fail(I.Offset, llvm::toString(Parent.takeError()));
    std::optional<SigType> Value;
    if (Parent->Of == Table::TypeSpec && *Parent) {
      auto Blob = M.blob(M.cell(Table::TypeSpec, Parent->Row, 0));
      if (!Blob)
        return fail(I.Offset, llvm::toString(Blob.takeError()));
      auto Spec = parseTypeSpec(*Blob);
      if (!Spec)
        return fail(I.Offset, llvm::toString(Spec.takeError()));
      if (isValueTypeSignature(*Spec))
        Value = *Spec;
    } else if ((Parent->Of == Table::TypeRef || Parent->Of == Table::TypeDef) &&
               Layouts.isValueType(*Parent) == true) {
      Value.emplace();
      Value->Kind = ElementType::ValueType;
      Value->Type = *Parent;
    }
    if (Value) {
      auto Name = M.string(M.cell(Table::MemberRef, Row, 1));
      if (!Name)
        return fail(I.Offset, llvm::toString(Name.takeError()));
      return valueField(I, Layouts.valueLayout(*Value), *Name);
    }
  }
  if (Of == uint32_t(Table::MemberRef) && Row &&
      Row <= M.rows(Table::MemberRef)) {
    // Another assembly's field, at the offset its assembly lays it out at.
    const ObjectLayouts::ResolvedField Resolved = Layouts.resolveField(Row);
    if (!Resolved.Why.empty())
      return fail(I.Offset, Resolved.Why + " (" + tokenName(M, I.Token) + ")");
    auto Blob = M.blob(M.cell(Table::MemberRef, Row, 2));
    if (!Blob)
      return fail(I.Offset, llvm::toString(Blob.takeError()));
    auto Type = parseFieldSig(*Blob);
    if (!Type)
      return fail(I.Offset, llvm::toString(Type.takeError()));
    InstanceField Field;
    Field.Type = underlyingType(M, *Type);
    Field.Offset = Resolved.Offset;
    if (!stackKind(Field.Type) && isValueTypeSignature(Field.Type))
      Field.Value = &Layouts.valueLayout(Field.Type);
    else if (!stackKind(Field.Type))
      return fail(I.Offset, "a field of type " + typeName(M, *Type) +
                                " is not lowered yet");
    return std::move(Field);
  }
  if (Of != uint32_t(Table::Field) || !Row || Row > M.rows(Table::Field))
    return fail(I.Offset,
                "token 0x" + llvm::utohexstr(I.Token) + " names no field");
  if (M.cell(Table::Field, Row, 0) & FieldStatic)
    return fail(I.Offset, "a static field as an instance one");
  const auto Owner = owningType(M, Table::Field, Row);
  if (!Owner)
    return fail(I.Offset, "field " + llvm::Twine(Row) + " has no type");
  const ObjectLayout &Layout = Layouts.of(*Owner);
  if (!Layout.Why.empty())
    return fail(I.Offset, "a field of " +
                              rowTypeName(M, RowRef{Table::TypeDef, *Owner}) +
                              ", " + Layout.Why);
  auto Blob = M.blob(M.cell(Table::Field, Row, 2));
  if (!Blob)
    return fail(I.Offset, llvm::toString(Blob.takeError()));
  auto Type = parseFieldSig(*Blob);
  if (!Type)
    return fail(I.Offset, llvm::toString(Type.takeError()));
  if (const auto Unplaced = Layout.Unplaced.find(Row);
      Unplaced != Layout.Unplaced.end())
    return fail(I.Offset,
                Unplaced->second + " (" + tokenName(M, I.Token) + ")");
  InstanceField Field;
  Field.Type = underlyingType(M, *Type);
  Field.Offset = Layout.Offsets.at(Row);
  if (!stackKind(Field.Type) && isValueTypeSignature(Field.Type))
    Field.Value = &Layouts.valueLayout(Field.Type);
  return std::move(Field);
}

llvm::Expected<Lowering::StaticField>
Lowering::staticField(const Instruction &I) const {
  const uint32_t Of = I.Token >> 24, Row = I.Token & 0xFFFFFF;
  StaticField Field;
  uint32_t Signature = 0;
  if (Of == uint32_t(Table::Field) && Row && Row <= M.rows(Table::Field)) {
    if (!(M.cell(Table::Field, Row, 0) & FieldStatic))
      return fail(I.Offset, "an instance field as a static one");
    Signature = M.cell(Table::Field, Row, 2);
    Field.Address = CILLayout::fieldAddress(Row);
  } else if (Of == uint32_t(Table::MemberRef) && Row &&
             Row <= M.rows(Table::MemberRef)) {
    Signature = M.cell(Table::MemberRef, Row, 2);
    Field.Address = CILLayout::memberRefAddress(Row);
  } else {
    return fail(I.Offset,
                "token 0x" + llvm::utohexstr(I.Token) + " names no field");
  }
  auto Blob = M.blob(Signature);
  if (!Blob)
    return fail(I.Offset, llvm::toString(Blob.takeError()));
  auto Type = parseFieldSig(*Blob);
  if (!Type)
    return fail(I.Offset, llvm::toString(Type.takeError()));
  Field.Type = underlyingType(M, *Type);
  if (!stackKind(Field.Type))
    return fail(I.Offset, "a static field of type " + typeName(M, *Type) +
                              " is not lowered yet");
  return std::move(Field);
}

llvm::Error Lowering::step(const Instruction &I, Kinds &S) const {
  const auto Need = [&](size_t N) -> llvm::Error {
    if (S.size() < N)
      return fail(I.Offset, "pops more values than the stack holds");
    return llvm::Error::success();
  };
  const auto Store = [&](StackKind To, const llvm::Twine &What) -> llvm::Error {
    if (auto E = Need(1))
      return E;
    if (!assignable(S.back(), To))
      return fail(I.Offset, "stores " + llvm::Twine(kindName(S.back())) +
                                " to " + What + " of " + kindName(To));
    S.pop_back();
    return llvm::Error::success();
  };
  const auto Arg = [&](int64_t N) -> llvm::Expected<StackKind> {
    if (N < 0 || size_t(N) >= Sig.ParamTypes.size())
      return fail(I.Offset, "argument " + llvm::Twine(N) + " of " +
                                llvm::Twine(Sig.ParamTypes.size()));
    return kindOf(Sig.ParamTypes[size_t(N)], I.Offset);
  };
  const auto Local = [&](int64_t N) -> llvm::Expected<StackKind> {
    if (N < 0 || size_t(N) >= Locals.size())
      return fail(I.Offset, "local " + llvm::Twine(N) + " of " +
                                llvm::Twine(Locals.size()));
    if (!stackKind(Locals[size_t(N)]) &&
        !isValueTypeSignature(Locals[size_t(N)]))
      return fail(I.Offset, "a local of type " +
                                typeName(M, Locals[size_t(N)]) +
                                " is not lowered yet");
    return kindOf(Locals[size_t(N)], I.Offset);
  };
  const auto Push = [&](llvm::Expected<StackKind> K) -> llvm::Error {
    if (!K)
      return K.takeError();
    S.push_back(*K);
    return llvm::Error::success();
  };
  const auto Put = [&](llvm::Expected<StackKind> K,
                       const llvm::Twine &What) -> llvm::Error {
    if (!K)
      return K.takeError();
    return Store(*K, What);
  };
  const Opcode C = I.Code;
  switch (C) {
  case 0x00: // nop
  case 0x2B: // br.s
  case 0x38: // br
    return llvm::Error::success();
  case 0x02:
  case 0x03:
  case 0x04:
  case 0x05:
    return Push(Arg(C - 0x02));
  case 0x0E:
  case 0xFE09:
    return Push(Arg(I.Integer));
  case 0x06:
  case 0x07:
  case 0x08:
  case 0x09:
    return Push(Local(C - 0x06));
  case 0x11:
  case 0xFE0C:
    return Push(Local(I.Integer));
  case 0x0A:
  case 0x0B:
  case 0x0C:
  case 0x0D:
    return Put(Local(C - 0x0A), "a local");
  case 0x13:
  case 0xFE0E:
    return Put(Local(I.Integer), "a local");
  case 0x10:
  case 0xFE0B:
    return Put(Arg(I.Integer), "an argument");
  case 0x0F:
  case 0xFE0A: { // ldarga: the argument's address
    auto K = Arg(I.Integer);
    if (!K)
      return K.takeError();
    S.push_back(StackKind::Ref);
    return llvm::Error::success();
  }
  case 0x12:
  case 0xFE0D: { // ldloca: the local's address
    auto K = Local(I.Integer);
    if (!K)
      return K.takeError();
    S.push_back(StackKind::Ref);
    return llvm::Error::success();
  }
  case 0x14: // ldnull
  case 0x72: // ldstr
    S.push_back(StackKind::Ref);
    return llvm::Error::success();
  case 0xFE1C: { // sizeof
    auto Size = sizeOf(I);
    if (!Size)
      return Size.takeError();
    S.push_back(StackKind::I4);
    return llvm::Error::success();
  }
  case 0x46:
  case 0x47:
  case 0x48:
  case 0x49:
  case 0x4A:
  case 0x4B:
  case 0x4C:
  case 0x4D:
  case 0x4E:
  case 0x4F:
  case 0x50: { // ldind
    if (auto E = Need(1))
      return E;
    if (S.back() != StackKind::Ref && S.back() != StackKind::I)
      return fail(I.Offset, llvm::Twine(opcodeName(C)) + " of " +
                                kindName(S.back()) + ", not an address");
    S.back() = *stackKind(indirectType(C));
    return llvm::Error::success();
  }
  case 0x51:
  case 0x52:
  case 0x53:
  case 0x54:
  case 0x55:
  case 0x56:
  case 0x57:
  case 0xDF: { // stind
    if (auto E = Need(2))
      return E;
    const StackKind K = *stackKind(indirectType(C));
    if (!assignable(S.back(), K))
      return fail(I.Offset, "stores " + llvm::Twine(kindName(S.back())) +
                                " through an address of " + kindName(K));
    S.pop_back();
    if (S.back() != StackKind::Ref && S.back() != StackKind::I)
      return fail(I.Offset, llvm::Twine(opcodeName(C)) + " to " +
                                kindName(S.back()) + ", not an address");
    S.pop_back();
    return llvm::Error::success();
  }
  case 0x8D: { // newarr
    auto Element = elementType(I);
    if (!Element)
      return Element.takeError();
    if (auto E = Need(1))
      return E;
    if (S.back() != StackKind::I4 && S.back() != StackKind::I)
      return fail(I.Offset,
                  "newarr of " + llvm::Twine(kindName(S.back())) + " elements");
    S.back() = StackKind::Ref;
    return llvm::Error::success();
  }
  case 0x8E: // ldlen
    if (auto E = Need(1))
      return E;
    if (S.back() != StackKind::Ref)
      return fail(I.Offset, "ldlen of " + llvm::Twine(kindName(S.back())) +
                                ", not an array");
    S.back() = StackKind::I;
    return llvm::Error::success();
  case 0x8F:
  case 0x90:
  case 0x91:
  case 0x92:
  case 0x93:
  case 0x94:
  case 0x95:
  case 0x96:
  case 0x97:
  case 0x98:
  case 0x99:
  case 0x9A:
  case 0xA3:
  case 0x9B:
  case 0x9C:
  case 0x9D:
  case 0x9E:
  case 0x9F:
  case 0xA0:
  case 0xA1:
  case 0xA2:
  case 0xA4: { // ldelema, ldelem, stelem
    auto Element = elementType(I);
    if (!Element)
      return Element.takeError();
    auto Kind = kindOf(*Element, I.Offset);
    if (!Kind)
      return Kind.takeError();
    const StackKind K = *Kind;
    const bool Store = (C >= 0x9B && C <= 0xA2) || C == 0xA4;
    // ldelema of a reference's element would check the array's exact type
    // (III.4.9).
    if (C == 0x8F && K == StackKind::Ref)
      return fail(I.Offset, "ldelema of a reference's element is not "
                            "lowered yet");
    if (auto E = Need(Store ? 3 : 2))
      return E;
    if (Store) {
      if (!assignable(S.back(), K))
        return fail(I.Offset, "stores " + llvm::Twine(kindName(S.back())) +
                                  " to an element of " + kindName(K));
      S.pop_back();
    }
    if (S.back() != StackKind::I4 && S.back() != StackKind::I)
      return fail(I.Offset, llvm::Twine(opcodeName(C)) + " at a " +
                                kindName(S.back()) + " index");
    S.pop_back();
    if (S.back() != StackKind::Ref)
      return fail(I.Offset, llvm::Twine(opcodeName(C)) + " of " +
                                kindName(S.back()) + ", not an array");
    S.pop_back();
    if (C == 0x8F)
      S.push_back(StackKind::Ref);
    else if (!Store)
      S.push_back(K);
    return llvm::Error::success();
  }
  case 0x74:   // castclass
  case 0x75: { // isinst
    if (auto E = Need(1))
      return E;
    const uint32_t Of = I.Token >> 24;
    if (Of != uint32_t(Table::TypeDef) && Of != uint32_t(Table::TypeRef) &&
        Of != uint32_t(Table::TypeSpec))
      return fail(I.Offset,
                  "token 0x" + llvm::utohexstr(I.Token) + " names no type");
    if (S.back() != StackKind::Ref)
      return fail(I.Offset, llvm::Twine(opcodeName(C)) + " of " +
                                kindName(S.back()) + ", not an object");
    return llvm::Error::success();
  }
  case 0xFE06: { // ldftn
    const uint32_t Of = I.Token >> 24;
    if (Of != uint32_t(Table::MethodDef) && Of != uint32_t(Table::MemberRef))
      return fail(I.Offset, "ldftn of a generic method's instance is not "
                            "lowered yet");
    S.push_back(StackKind::I);
    return llvm::Error::success();
  }
  case 0x15:
  case 0x16:
  case 0x17:
  case 0x18:
  case 0x19:
  case 0x1A:
  case 0x1B:
  case 0x1C:
  case 0x1D:
  case 0x1E:
  case 0x1F:
  case 0x20:
    S.push_back(StackKind::I4);
    return llvm::Error::success();
  case 0x21:
    S.push_back(StackKind::I8);
    return llvm::Error::success();
  case 0x22:
    S.push_back(StackKind::F4);
    return llvm::Error::success();
  case 0x23:
    S.push_back(StackKind::F8);
    return llvm::Error::success();
  case 0x25: // dup
    if (auto E = Need(1))
      return E;
    S.push_back(S.back());
    return llvm::Error::success();
  case 0x26: // pop
    if (auto E = Need(1))
      return E;
    S.pop_back();
    return llvm::Error::success();
  case 0x2A: // ret
    if (Sig.ResultType)
      if (auto E = Store(*stackKind(*Sig.ResultType), "the result"))
        return E;
    if (Sig.IndirectResult)
      if (auto E = Put(kindOf(*Sig.IndirectResult, I.Offset), "the result"))
        return E;
    if (!S.empty())
      return fail(I.Offset, "returns with values left on the stack");
    return llvm::Error::success();
  case 0x7A: // throw
    if (auto E = Need(1))
      return E;
    if (S.back() != StackKind::Ref)
      return fail(I.Offset, "throws a value that is not an object");
    S.pop_back();
    return llvm::Error::success();
  case 0x28:
  case 0x6F:
  case 0x73: { // call, callvirt, newobj
    auto Target = callee(I);
    if (!Target)
      return Target.takeError();
    MethodSig Called = *Target;
    if (C == 0x73) {
      // newobj gives the object, or the value type's value the
      // constructor initializes.
      Called.HasThis = false;
      Called.Return = objectType();
      if (const auto Value = methodValueType(I))
        Called.Return = *Value;
    }
    auto Carried = carrierOf(M, Called);
    if (!Carried)
      return fail(I.Offset, llvm::toString(Carried.takeError()));
    const size_t N = Carried->ParamTypes.size();
    if (auto E = Need(N))
      return E;
    for (size_t K = 0; K < N; ++K) {
      const StackKind From = S[S.size() - N + K];
      auto To = kindOf(Carried->ParamTypes[K], I.Offset);
      if (!To)
        return To.takeError();
      if (!assignable(From, *To))
        return fail(I.Offset, "passes " + llvm::Twine(kindName(From)) +
                                  " as argument " + llvm::Twine(K) + " of " +
                                  kindName(*To));
    }
    S.resize(S.size() - N);
    if (Carried->ResultType)
      S.push_back(*stackKind(*Carried->ResultType));
    if (Carried->IndirectResult)
      return Push(kindOf(*Carried->IndirectResult, I.Offset));
    return llvm::Error::success();
  }
  case 0x7B:   // ldfld
  case 0x7C:   // ldflda
  case 0x7D: { // stfld
    auto Field = instanceField(I);
    if (!Field)
      return Field.takeError();
    auto K = Field->Value ? kindOf(*Field->Value, I.Offset)
                          : kindOf(Field->Type, I.Offset);
    if (!K)
      return K.takeError();
    if (C == 0x7D) {
      if (auto E = Need(2))
        return E;
      if (!assignable(S.back(), *K))
        return fail(I.Offset, "stores " + llvm::Twine(kindName(S.back())) +
                                  " to a field of " + kindName(*K));
      S.pop_back();
    } else if (auto E = Need(1)) {
      return E;
    }
    // The object: a reference to it, or the address of a value type's
    // value; ldfld also reads the field of a value on the stack.
    bool Reaches = S.back() == StackKind::Ref;
    if (Field->Of && C == 0x7B && isValueKind(S.back()))
      Reaches = &valueTypeOf(S.back()) == Field->Of;
    if (!Reaches)
      return fail(I.Offset,
                  llvm::Twine(opcodeName(C)) + " of " + kindName(S.back()) +
                      ", not " +
                      (Field->Of ? "its value's address" : "an object"));
    S.pop_back();
    if (C == 0x7B)
      S.push_back(*K);
    else if (C == 0x7C)
      S.push_back(StackKind::Ref);
    return llvm::Error::success();
  }
  case 0x7E:   // ldsfld
  case 0x80: { // stsfld
    auto Field = staticField(I);
    if (!Field)
      return Field.takeError();
    const StackKind K = *stackKind(Field->Type);
    if (C == 0x80)
      return Store(K, "a static field");
    S.push_back(K);
    return llvm::Error::success();
  }
  case 0x2C:
  case 0x2D:
  case 0x39:
  case 0x3A: // brfalse, brtrue
    if (auto E = Need(1))
      return E;
    if (isFloat(S.back()))
      return fail(I.Offset, "tests a floating value for zero");
    S.pop_back();
    return llvm::Error::success();
  case 0x45: // switch
    if (auto E = Need(1))
      return E;
    if (S.back() != StackKind::I4 && S.back() != StackKind::I)
      return fail(I.Offset, "switches on " + llvm::Twine(kindName(S.back())));
    S.pop_back();
    return llvm::Error::success();
  case 0x65:   // neg
  case 0x66: { // not
    if (auto E = Need(1))
      return E;
    if (S.back() == StackKind::Ref || isValueKind(S.back()) ||
        (C == 0x66 && isFloat(S.back())))
      return fail(I.Offset,
                  llvm::Twine(opcodeName(C)) + " of " + kindName(S.back()));
    return llvm::Error::success();
  }
  case 0x8C:   // box
  case 0x79:   // unbox
  case 0xA5: { // unbox.any
    auto Type = tokenType(I);
    if (!Type)
      return Type.takeError();
    auto K = kindOf(*Type, I.Offset);
    if (!K)
      return K.takeError();
    // A reference type's box is the object itself, its unbox.any a cast:
    // generic code makes them, which the lowering does not read.
    if (*K == StackKind::Ref)
      return fail(I.Offset, llvm::Twine(opcodeName(C)) +
                                " of a reference type is not lowered yet");
    if (auto E = Need(1))
      return E;
    if (C == 0x8C) {
      if (!assignable(S.back(), *K))
        return fail(I.Offset, "box of " + llvm::Twine(kindName(S.back())) +
                                  " as " + kindName(*K));
      S.back() = StackKind::Ref;
      return llvm::Error::success();
    }
    if (S.back() != StackKind::Ref)
      return fail(I.Offset, llvm::Twine(opcodeName(C)) + " of " +
                                kindName(S.back()) + ", not an object");
    S.back() = C == 0x79 ? StackKind::Ref : *K;
    return llvm::Error::success();
  }
  case 0xFE15: // initobj
  case 0x71:   // ldobj
  case 0x81:   // stobj
  case 0x70: { // cpobj
    auto Type = tokenType(I);
    if (!Type)
      return Type.takeError();
    auto K = kindOf(*Type, I.Offset);
    if (!K)
      return K.takeError();
    // An address: a managed pointer, or an unmanaged one.
    const auto Address = [](StackKind A) {
      return A == StackKind::Ref || A == StackKind::I;
    };
    if (C == 0x81 || C == 0x70) {
      if (auto E = Need(2))
        return E;
      if (C == 0x81 ? !assignable(S.back(), *K) : !Address(S.back()))
        return fail(I.Offset,
                    llvm::Twine(opcodeName(C)) + " of " + kindName(S.back()));
      S.pop_back();
    } else if (auto E = Need(1)) {
      return E;
    }
    if (!Address(S.back()))
      return fail(I.Offset, llvm::Twine(opcodeName(C)) + " through " +
                                kindName(S.back()) + ", not an address");
    S.pop_back();
    if (C == 0x71)
      S.push_back(*K);
    return llvm::Error::success();
  }
  default:
    break;
  }
  // Two values to one, or to a branch.
  const bool Arithmetic = (C >= 0x58 && C <= 0x61) || (C >= 0xD6 && C <= 0xDB);
  const bool Shift = C >= 0x62 && C <= 0x64;
  const bool Compare = C >= 0xFE01 && C <= 0xFE05;
  const bool Branch = (C >= 0x2E && C <= 0x37) || (C >= 0x3B && C <= 0x44);
  if (Arithmetic || Shift || Compare || Branch) {
    if (auto E = Need(2))
      return E;
    const StackKind A = S[S.size() - 2], B = S.back();
    S.resize(S.size() - 2);
    if (Compare || Branch) {
      // Equal kinds compare, as do the two floating widths, and int32,
      // native ints and references with one another (III.1.5, table 4).
      const bool Integral = !isFloat(A) && !isFloat(B) && A != StackKind::I8 &&
                            B != StackKind::I8;
      if (A != B && !Integral && !(isFloat(A) && isFloat(B)))
        return fail(I.Offset, "compares " + llvm::Twine(kindName(A)) +
                                  " with " + kindName(B));
      if (Compare)
        S.push_back(StackKind::I4);
      return llvm::Error::success();
    }
    if (Shift) {
      if (isFloat(A) || A == StackKind::Ref ||
          (B != StackKind::I4 && B != StackKind::I))
        return fail(I.Offset, "shifts " + llvm::Twine(kindName(A)) + " by " +
                                  kindName(B));
      S.push_back(A);
      return llvm::Error::success();
    }
    const bool Floating =
        C == 0x58 || C == 0x59 || C == 0x5A || C == 0x5B || C == 0x5D;
    const bool Pointers = C == 0x58 || C == 0x59 || C == 0xD6 || C == 0xD7 ||
                          C == 0xDA || C == 0xDB;
    const auto K = binaryKind(A, B, C == 0x59 || C == 0xDA || C == 0xDB);
    if (!K || (isFloat(*K) && !Floating) ||
        ((A == StackKind::Ref || B == StackKind::Ref) && !Pointers))
      return fail(I.Offset, llvm::Twine(opcodeName(C)) + " of " + kindName(A) +
                                " and " + kindName(B));
    S.push_back(*K);
    return llvm::Error::success();
  }
  // Conversions: their result's kind.
  std::optional<StackKind> To;
  switch (C) {
  case 0x67:
  case 0x68:
  case 0x69:
  case 0x6D:
  case 0xD1:
  case 0xD2:
  case 0x82:
  case 0x83:
  case 0x84:
  case 0x86:
  case 0x87:
  case 0x88:
  case 0xB3:
  case 0xB4:
  case 0xB5:
  case 0xB6:
  case 0xB7:
  case 0xB8:
    To = StackKind::I4;
    break;
  case 0x6A:
  case 0x6E:
  case 0x85:
  case 0x89:
  case 0xB9:
  case 0xBA:
    To = StackKind::I8;
    break;
  case 0xD3:
  case 0xE0:
  case 0x8A:
  case 0x8B:
  case 0xD4:
  case 0xD5:
    To = StackKind::I;
    break;
  case 0x6B:
    To = StackKind::F4;
    break;
  case 0x6C:
  case 0x76:
    To = StackKind::F8;
    break;
  default:
    break;
  }
  if (To) {
    if (auto E = Need(1))
      return E;
    if (C == 0x76 && isFloat(S.back()))
      return fail(I.Offset, "conv.r.un of a floating value");
    S.back() = *To;
    return llvm::Error::success();
  }
  return fail(I.Offset, llvm::Twine(opcodeName(C)) + " is not lowered yet");
}

llvm::Error Lowering::typing() {
  const size_t N = Code.Instructions.size();
  Entry.assign(N, std::nullopt);
  Leader.assign(N, false);
  if (!N)
    return failure("method " + llvm::Twine(Code.Method) +
                   " has no instructions");
  Leader[0] = true;
  std::vector<size_t> Work;
  const auto Reach = [&](size_t To, const Kinds &S,
                         uint64_t From) -> llvm::Error {
    MaxHeight = std::max(MaxHeight, uint32_t(S.size()));
    if (!Entry[To]) {
      Entry[To] = S;
      Work.push_back(To);
      return llvm::Error::success();
    }
    if (*Entry[To] != S)
      return fail(From,
                  "reaches IL_" +
                      llvm::utohexstr(Code.Instructions[To].Offset, false, 4) +
                      " with stack kinds another path's differ from");
    return llvm::Error::success();
  };
  if (auto E = Reach(0, {}, 0))
    return E;
  while (!Work.empty()) {
    const size_t I = Work.back();
    Work.pop_back();
    const Instruction &Ins = Code.Instructions[I];
    Kinds S = *Entry[I];
    if (auto E = step(Ins, S))
      return E;
    MaxHeight = std::max(MaxHeight, uint32_t(S.size()));
    const auto Next = [&]() -> llvm::Error {
      if (I + 1 >= N)
        return fail(Ins.Offset, "control falls past the code's end");
      return Reach(I + 1, S, Ins.Offset);
    };
    switch (flowOf(Ins.Code)) {
    case FlowKind::Next:
    case FlowKind::Call:
      if (auto E = Next())
        return E;
      break;
    case FlowKind::Branch: {
      const size_t T = *Code.at(uint32_t(Ins.Integer));
      Leader[T] = true;
      if (auto E = Reach(T, S, Ins.Offset))
        return E;
      break;
    }
    case FlowKind::Cond: {
      std::vector<uint32_t> Targets(Ins.Targets);
      if (Ins.Code != 0x45)
        Targets.push_back(uint32_t(Ins.Integer));
      for (uint32_t Offset : Targets) {
        const size_t T = *Code.at(Offset);
        Leader[T] = true;
        if (auto E = Reach(T, S, Ins.Offset))
          return E;
      }
      if (auto E = Next())
        return E;
      break;
    }
    case FlowKind::Return:
    case FlowKind::Throw:
      break;
    case FlowKind::Leave:
    case FlowKind::EndHandler:
    case FlowKind::Prefix:
      return fail(Ins.Offset,
                  llvm::Twine(opcodeName(Ins.Code)) + " is not lowered yet");
    }
  }
  // A native integer is 64 bits wide on the carrier, as on a 64-bit
  // runtime. An assembly that runs only in a 32-bit process
  // (COMIMAGE_FLAGS_32BITREQUIRED) has 32-bit ones, which a method that
  // holds one would compute with a width it does not have.
  constexpr uint32_t Requires32Bit = 0x2;
  if (M.Flags & Requires32Bit) {
    const auto Native = [](StackKind K) { return K == StackKind::I; };
    // Value types have a layout of their own and no scalar stack kind.
    const auto NativeType = [](const SigType &T) {
      return stackKind(T) == StackKind::I;
    };
    bool Holds = llvm::any_of(Sig.ParamTypes, NativeType) ||
                 (Sig.ResultType && NativeType(*Sig.ResultType)) ||
                 llvm::any_of(Locals, NativeType);
    for (const auto &S : Entry)
      if (S)
        Holds |= llvm::any_of(*S, Native);
    for (size_t I = 0; I < N && !Holds; ++I) {
      if (!Entry[I])
        continue;
      Kinds After = *Entry[I];
      if (auto E = step(Code.Instructions[I], After)) {
        llvm::consumeError(std::move(E));
        continue;
      }
      Holds |= llvm::any_of(After, Native);
    }
    if (Holds)
      return failure("method " + llvm::Twine(Code.Method) +
                     ": a native integer of an assembly that runs only in a "
                     "32-bit process is 32 bits wide, which the lowering "
                     "does not carry yet");
  }
  // An instruction after one control does not fall from starts a block.
  for (size_t I = 0; I + 1 < N; ++I) {
    const FlowKind K = flowOf(Code.Instructions[I].Code);
    if (K != FlowKind::Next && K != FlowKind::Call)
      Leader[I + 1] = true;
  }
  return llvm::Error::success();
}

NdVar Lowering::comparison(Opcode Relation, NdVar A, NdVar B, StackKind KA,
                           StackKind KB) {
  // The relation the compare instruction 0xFE01-0xFE05 names: ceq, cgt,
  // cgt.un, clt, clt.un. Floats' unsigned forms hold when the two are
  // unordered too (III.3.24, III.3.26).
  const NdVar R = temp(1);
  if (isFloat(KA)) {
    const StackKind K = KA == StackKind::F8 || KB == StackKind::F8
                            ? StackKind::F8
                            : StackKind::F4;
    A = convertKind(A, KA, K);
    B = convertKind(B, KB, K);
    switch (Relation) {
    case 0xFE01:
      emit(NdOp::FLOAT_EQUAL, R, {A, B});
      return R;
    case 0xFE02:
      emit(NdOp::FLOAT_LESS, R, {B, A});
      return R;
    case 0xFE04:
      emit(NdOp::FLOAT_LESS, R, {A, B});
      return R;
    default: {
      // cgt.un: not a <= b; clt.un: not b <= a.
      const NdVar Ordered = temp(1);
      if (Relation == 0xFE03)
        emit(NdOp::FLOAT_LESSEQUAL, Ordered, {A, B});
      else
        emit(NdOp::FLOAT_LESSEQUAL, Ordered, {B, A});
      emit(NdOp::BOOL_NOT, R, {Ordered});
      return R;
    }
    }
  }
  // An int32 against a native int widens by its sign, or by zero for an
  // unsigned relation.
  const bool Unsigned = Relation == 0xFE03 || Relation == 0xFE05;
  const StackKind K = bytesOf(KA) == bytesOf(KB) ? KA : StackKind::I;
  A = convertKind(A, KA, K, Unsigned);
  B = convertKind(B, KB, K, Unsigned);
  switch (Relation) {
  case 0xFE01:
    emit(NdOp::INT_EQUAL, R, {A, B});
    break;
  case 0xFE02:
    emit(NdOp::INT_SLESS, R, {B, A});
    break;
  case 0xFE03:
    emit(NdOp::INT_LESS, R, {B, A});
    break;
  case 0xFE04:
    emit(NdOp::INT_SLESS, R, {A, B});
    break;
  default:
    emit(NdOp::INT_LESS, R, {A, B});
    break;
  }
  return R;
}

llvm::Error Lowering::call(const Instruction &I) {
  auto Target = callee(I);
  if (!Target)
    return Target.takeError();
  const bool New = I.Code == 0x73, Virtual = I.Code == 0x6F;
  // newobj of a value type: its constructor initializes the instruction's
  // slot, zeroed first, which it gets the address of as `this`.
  const std::optional<SigType> NewValue =
      New ? methodValueType(I) : std::nullopt;
  MethodSig Called = *Target;
  if (New && !NewValue) {
    Called.HasThis = false;
    Called.Return = objectType();
  }
  auto Carried = carrierOf(M, Called);
  if (!Carried)
    return fail(I.Offset, llvm::toString(Carried.takeError()));
  const uint32_t Of = I.Token >> 24, Row = I.Token & 0xFFFFFF;
  va_t Address = 0;
  if (New && !NewValue)
    Address = CILLayout::newAddress(I.Token);
  else if (Of == uint32_t(Table::MethodDef))
    Address = CILLayout::methodAddress(Row);
  else if (Of == uint32_t(Table::MemberRef))
    Address = CILLayout::memberRefAddress(Row);
  else if (Of == uint32_t(Table::MethodSpec) && !Virtual)
    Address = CILLayout::methodSpecAddress(Row);
  else
    return fail(I.Offset, "a virtual call of a generic method's instance is "
                          "not lowered yet");
  const size_t N = Carried->ParamTypes.size();
  if (Virtual && !Target->HasThis)
    return fail(I.Offset, "callvirt of a static method");
  // constrained. Type callvirt (III.2.1), whose `this` is a pointer: the
  // call ObjectLayouts::constrainedCall says, of the object a reference
  // type's pointer holds, of a value type's own implementation with the
  // pointer, or of the value boxed.
  std::optional<NdVar> ConstrainedThis;
  bool Implementation = false;
  if (I.Constrained) {
    if (!Virtual)
      return fail(I.Offset, "constrained. before " + opcodeName(I.Code));
    const auto &Plan = Layouts.constrainedCall(I.Constrained, I.Token);
    const unsigned Depth = unsigned(N - 1);
    const NdVar Pointer =
        convertKind(operand(Depth), kindAt(Depth), StackKind::I);
    using Kind = ObjectLayouts::ConstrainedCall::Kind;
    switch (Plan.How) {
    case Kind::Refused:
      return fail(I.Offset, Plan.Why);
    case Kind::Reference: {
      const NdVar Object = temp(8);
      emit(NdOp::LOAD, Object, {Pointer});
      ConstrainedThis = Object;
      break;
    }
    case Kind::Own:
      Address = CILLayout::methodAddress(Plan.Method);
      ConstrainedThis = Pointer;
      Implementation = true;
      break;
    case Kind::Implemented:
      Address = Plan.Address;
      ConstrainedThis = Pointer;
      Implementation = true;
      break;
    case Kind::Boxed: {
      emit(NdOp::COPY, NdVar::reg(a64reg::X0, 8), {Pointer});
      emit(NdOp::CALL, {},
           {NdVar::cst(CILLayout::boxAddress(I.Constrained, false), 8)});
      const NdVar Object = temp(8);
      emit(NdOp::COPY, Object, {NdVar::reg(a64reg::X0, 8)});
      ConstrainedThis = Object;
      break;
    }
    }
  }
  if (Virtual && !Implementation && Of == uint32_t(Table::MethodDef)) {
    const uint32_t Flags = M.cell(Table::MethodDef, Row, 2);
    // A method a derived type may override: the dispatch the runtime makes
    // on the object's type, which checks the object first.
    if ((Flags & MethodVirtual) && !(Flags & MethodFinal))
      Address = CILLayout::dispatchAddress(Row);
  }
  if (Virtual && !Implementation && Of == uint32_t(Table::MethodDef) &&
      Address == CILLayout::methodAddress(Row)) {
    // callvirt of a method no type overrides: the call, after the check for
    // a null object callvirt makes (III.4.2).
    const unsigned Depth = unsigned(N - 1);
    const NdVar Null = temp(1);
    emit(NdOp::INT_EQUAL, Null,
         {ConstrainedThis
              ? *ConstrainedThis
              : convertKind(operand(Depth), kindAt(Depth), StackKind::Ref),
          NdVar::scalar(0, 8)});
    throwIf(Null, CILHelper::ThrowNullReference);
  }
  if (!New && !Virtual && Target->HasThis && Of == uint32_t(Table::MemberRef) &&
      !methodValueType(I)) {
    // Another assembly's instance method called as it is, not as the
    // object's type overrides it, as a base call does: the method itself,
    // where a type may override it; but a constructor, which no type
    // overrides, a value type's method, which no type derives from to
    // override, and a method that is not virtual call what a virtual call
    // of them calls.
    auto Name = M.string(M.cell(Table::MemberRef, Row, 1));
    if (!Name)
      return fail(I.Offset, llvm::toString(Name.takeError()));
    if (*Name != ".ctor" && overridable(Row))
      Address = CILLayout::nonVirtualAddress(Row);
  }
  const auto Pass = [&](const SourceABIValueLocation &L, const NdVar &V,
                        bool Signed = false) {
    if (L.Kind == SourceABICarrierKind::Stack) {
      // The callee's entry stack pointer is this frame's bottom.
      emit(NdOp::STORE, {}, {slotAddress(L.EntryStackOffset), V});
      return;
    }
    // AArch64 writes 32 or 64 bits of a register, never fewer, and a call
    // reads a narrower argument from the 32: its value extended there.
    if (L.Kind == SourceABICarrierKind::IntegerRegister && L.ValueBytes < 4) {
      emit(Signed ? NdOp::INT_SEXT : NdOp::INT_ZEXT,
           NdVar::reg(L.RegisterOffset, 4), {V});
      return;
    }
    emit(NdOp::COPY, location(L), {V});
  };
  // The value newobj makes, or the storage a value type's result goes to.
  std::optional<StackKind> Made;
  NdVar Storage;
  if (NewValue || Carried->IndirectResult) {
    auto K = kindOf(NewValue ? *NewValue : *Carried->IndirectResult, I.Offset);
    if (!K)
      return K.takeError();
    Made = *K;
    Storage = slotAddress(int64_t(ValueSlots.at(I.Offset)));
    if (NewValue)
      zeroBytes(Storage, valueTypeOf(*K).Size);
    else
      Pass(*Carried->ResultAddress, Storage);
  }
  // The arguments on the stack: all but `this` for a value type's newobj.
  const size_t First = NewValue ? 1 : 0;
  if (NewValue)
    Pass(Carried->Params[0], Storage);
  for (size_t K = First; K < N; ++K) {
    const unsigned Depth = unsigned(N - 1 - K);
    // A value type's argument: the address of its value, which is the
    // stack's own copy.
    const NdVar V =
        K == 0 && ConstrainedThis ? *ConstrainedThis
        : isValueKind(kindAt(Depth))
            ? operand(Depth)
            : toDeclared(operand(Depth), kindAt(Depth), Carried->ParamTypes[K]);
    Pass(Carried->Params[K], V, declaredSigned(Carried->ParamTypes[K]));
  }
  pop(unsigned(N - First));
  emit(NdOp::CALL, {}, {NdVar::cst(Address, 8)});
  if (Carried->Result)
    push(*stackKind(*Carried->ResultType),
         fromDeclared(location(*Carried->Result), *Carried->ResultType));
  if (Made)
    push(*Made, slotAddress(int64_t(ValueSlots.at(I.Offset))), true);
  return llvm::Error::success();
}

llvm::Error Lowering::binary(const Instruction &I) {
  const Opcode C = I.Code;
  const StackKind KA = kindAt(1), KB = kindAt(0);
  if (C >= 0x62 && C <= 0x64) {
    // shl, shr, shr.un: the count masked to the value's width, which
    // leaves no count CIL leaves the result of unspecified (III.3.58).
    const NdVar Value = operand(1), Count = operand(0);
    const uint16_t CountBytes = bytesOf(KB);
    const NdVar Masked = temp(CountBytes);
    emit(NdOp::INT_AND, Masked,
         {Count, NdVar::scalar(8 * bytesOf(KA) - 1, CountBytes)});
    const NdVar Amount = convertKind(Masked, KB, KA, /*Unsigned=*/true);
    const NdVar R = temp(bytesOf(KA));
    emit(C == 0x62   ? NdOp::INT_LEFT
         : C == 0x63 ? NdOp::INT_ASHR
                     : NdOp::INT_RIGHT,
         R, {Value, Amount});
    pop(2);
    push(KA, R);
    return llvm::Error::success();
  }
  const StackKind K = *binaryKind(KA, KB, C == 0x59 || C == 0xDA || C == 0xDB);
  // An unsigned operation widens an int32 by zero (III.1.6).
  const bool Unsigned =
      C == 0x5C || C == 0x5E || C == 0xD7 || C == 0xD9 || C == 0xDB;
  const uint16_t Bytes = bytesOf(K);
  // The operands at the result's width; a reference stays one.
  const auto Operands = [&]() {
    const StackKind Wide = K == StackKind::Ref ? StackKind::I : K;
    const StackKind ToA = KA == StackKind::Ref ? KA : Wide,
                    ToB = KB == StackKind::Ref ? KB : Wide;
    return std::make_pair(convertKind(operand(1), KA, ToA, Unsigned),
                          convertKind(operand(0), KB, ToB, Unsigned));
  };
  const auto Result = [&](NdOp Op) {
    const auto [A, B] = Operands();
    const NdVar R = temp(Bytes);
    emit(Op, R, {A, B});
    pop(2);
    push(K, R);
  };
  const auto Check = [&](NdOp Op) {
    const auto [A, B] = Operands();
    const NdVar Overflow = temp(1);
    emit(Op, Overflow, {A, B});
    throwIf(Overflow, CILHelper::ThrowOverflow);
  };
  if (isFloat(K)) {
    switch (C) {
    case 0x58:
      Result(NdOp::FLOAT_ADD);
      return llvm::Error::success();
    case 0x59:
      Result(NdOp::FLOAT_SUB);
      return llvm::Error::success();
    case 0x5A:
      Result(NdOp::FLOAT_MULT);
      return llvm::Error::success();
    case 0x5B:
      Result(NdOp::FLOAT_DIV);
      return llvm::Error::success();
    default: { // rem: the C library's remainder, which CIL's is (III.3.55)
      const auto [A, B] = Operands();
      emit(NdOp::COPY, NdVar::reg(a64reg::V(0), Bytes), {A});
      emit(NdOp::COPY, NdVar::reg(a64reg::V(1), Bytes), {B});
      emit(NdOp::CALL, {},
           {NdVar::cst(helperAddress(K == StackKind::F4
                                         ? CILHelper::FloatRemainder
                                         : CILHelper::DoubleRemainder),
                       8)});
      const NdVar R = temp(Bytes);
      emit(NdOp::COPY, R, {NdVar::reg(a64reg::V(0), Bytes)});
      pop(2);
      push(K, R);
      return llvm::Error::success();
    }
    }
  }
  switch (C) {
  case 0x58:
    Result(NdOp::INT_ADD);
    break;
  case 0x59:
    Result(NdOp::INT_SUB);
    break;
  case 0x5A:
    Result(NdOp::INT_MULT);
    break;
  case 0x5B:
  case 0x5C:
  case 0x5D:
  case 0x5E: { // div, div.un, rem, rem.un
    const NdVar Zero = temp(1);
    emit(NdOp::INT_EQUAL, Zero, {Operands().second, NdVar::scalar(0, Bytes)});
    throwIf(Zero, CILHelper::ThrowDivideByZero);
    if (C == 0x5B || C == 0x5D) {
      // The one quotient a signed division cannot hold, for which the
      // runtime raises OverflowException, for the remainder of the same
      // operands too (III.3.31, III.3.55).
      const auto [A, B] = Operands();
      const NdVar Least = temp(1), MinusOne = temp(1), Both = temp(1);
      emit(NdOp::INT_EQUAL, Least,
           {A, NdVar::scalar(uint64_t(1) << (8 * Bytes - 1), Bytes)});
      emit(NdOp::INT_EQUAL, MinusOne,
           {B, NdVar::scalar(Bytes == 8 ? ~uint64_t(0) : 0xFFFFFFFFu, Bytes)});
      emit(NdOp::BOOL_AND, Both, {Least, MinusOne});
      throwIf(Both, CILHelper::ThrowOverflow);
    }
    Result(C == 0x5B   ? NdOp::INT_SDIV
           : C == 0x5C ? NdOp::INT_DIV
           : C == 0x5D ? NdOp::INT_SREM
                       : NdOp::INT_REM);
    break;
  }
  case 0x5F:
    Result(NdOp::INT_AND);
    break;
  case 0x60:
    Result(NdOp::INT_OR);
    break;
  case 0x61:
    Result(NdOp::INT_XOR);
    break;
  case 0xD6: // add.ovf
    Check(NdOp::INT_SOVF);
    Result(NdOp::INT_ADD);
    break;
  case 0xD7: // add.ovf.un
    Check(NdOp::INT_CARRY);
    Result(NdOp::INT_ADD);
    break;
  case 0xDA: // sub.ovf
    Check(NdOp::INT_SBOR);
    Result(NdOp::INT_SUB);
    break;
  case 0xDB: // sub.ovf.un: a borrow when the second is the greater
    Check(NdOp::INT_LESS);
    Result(NdOp::INT_SUB);
    break;
  default: { // mul.ovf, mul.ovf.un: the product at twice the width
    const bool Signed = C == 0xD8;
    const auto [A, B] = Operands();
    const NdVar WA = temp(2 * Bytes), WB = temp(2 * Bytes),
                Product = temp(2 * Bytes), Low = temp(Bytes),
                High = temp(Bytes), Overflow = temp(1);
    const NdOp Extend = Signed ? NdOp::INT_SEXT : NdOp::INT_ZEXT;
    emit(Extend, WA, {A});
    emit(Extend, WB, {B});
    emit(NdOp::INT_MULT, Product, {WA, WB});
    emit(NdOp::SUBBYTES, Low, {Product, NdVar::scalar(0, 4)});
    emit(NdOp::SUBBYTES, High, {Product, NdVar::scalar(Bytes, 4)});
    if (Signed) {
      // Every bit above the low half is the low half's sign.
      const NdVar Sign = temp(Bytes);
      emit(NdOp::INT_ASHR, Sign, {Low, NdVar::scalar(8 * Bytes - 1, Bytes)});
      emit(NdOp::INT_NOTEQUAL, Overflow, {High, Sign});
    } else {
      emit(NdOp::INT_NOTEQUAL, Overflow, {High, NdVar::scalar(0, Bytes)});
    }
    throwIf(Overflow, CILHelper::ThrowOverflow);
    Result(NdOp::INT_MULT);
    break;
  }
  }
  return llvm::Error::success();
}

void Lowering::floatToInteger(unsigned Bits, bool Signed, bool Checked,
                              StackKind Result) {
  const StackKind From = kindAt(0);
  const uint16_t FB = bytesOf(From);
  // An unchecked small result converts through int32, as the runtime does:
  // saturated to int32's range, then narrowed.
  const unsigned N = Bits < 32 && !Checked ? 32 : Bits;
  const bool ToSigned = Bits < 32 && !Checked ? true : Signed;
  const uint16_t Bytes = N == 64 ? 8 : 4;
  // The bounds a value must lie strictly between: for a signed N-bit result
  // -2^(N-1) - 1 and 2^(N-1); for an unsigned one -1 and 2^N. Where the
  // format does not hold -2^(N-1) - 1, no value lies between it and
  // -2^(N-1), which is then the bound the value may equal.
  const double High =
      ToSigned ? std::ldexp(1.0, int(N) - 1) : std::ldexp(1.0, int(N));
  double Low = -1.0;
  bool LowInclusive = false;
  if (ToSigned) {
    Low = -std::ldexp(1.0, int(N) - 1);
    if (N <= (FB == 4 ? 24u : 53u))
      Low -= 1.0;
    else
      LowInclusive = true;
  }
  const NdVar A = operand(0);
  const NdVar Above = temp(1), Below = temp(1), Valid = temp(1);
  emit(LowInclusive ? NdOp::FLOAT_LESSEQUAL : NdOp::FLOAT_LESS, Above,
       {floatConstant(Low, FB), A});
  emit(NdOp::FLOAT_LESS, Below, {A, floatConstant(High, FB)});
  emit(NdOp::BOOL_AND, Valid, {Above, Below});
  const NdOp Truncate =
      ToSigned ? NdOp::FLOAT_FLOAT2INT : NdOp::FLOAT_FLOAT2UINT;
  // A small result narrowed and widened back as its signedness says.
  const auto Finish = [&](NdVar Converted) {
    if (Bits >= 32)
      return Converted;
    const NdVar Small = temp(uint16_t(Bits / 8)), Wide = temp(4);
    emit(NdOp::SUBBYTES, Small, {Converted, NdVar::scalar(0, 4)});
    emit(Signed ? NdOp::INT_SEXT : NdOp::INT_ZEXT, Wide, {Small});
    return Wide;
  };
  if (Checked) {
    const NdVar Invalid = temp(1);
    emit(NdOp::BOOL_NOT, Invalid, {Valid});
    throwIf(Invalid, CILHelper::ThrowOverflow);
    const NdVar R = temp(Bytes);
    emit(Truncate, R, {operand(0)});
    pop(1);
    push(Result, Finish(R));
    return;
  }
  // Saturating, as the runtime converts (CIL leaves the result unspecified,
  // III.3.27): NaN gives 0, a value below the range its least, one above
  // its greatest; only a value in range is converted.
  const uint32_t Height = uint32_t(Stack.size()) - 1;
  const int Convert = sideBlock();
  branchIf(Valid, Convert);
  const int Join = blockAt(PC);
  const NdVar V = operand(0);
  const NdVar IsNaN = temp(1), Negative = temp(1);
  emit(NdOp::FLOAT_ISNAN, IsNaN, {V});
  emit(NdOp::FLOAT_LESS, Negative, {V, floatConstant(0.0, FB)});
  const uint64_t Least = ToSigned ? uint64_t(1) << (N - 1) : 0;
  const uint64_t Greatest =
      ToSigned ? (uint64_t(1) << (N - 1)) - 1
               : (N == 64 ? ~uint64_t(0) : (uint64_t(1) << N) - 1);
  const NdVar Edge = temp(Bytes), Saturated = temp(Bytes);
  emit(NdOp::SELECT, Edge,
       {Negative, NdVar::scalar(Least, Bytes), NdVar::scalar(Greatest, Bytes)});
  emit(NdOp::SELECT, Saturated, {IsNaN, NdVar::scalar(0, Bytes), Edge});
  // The result's slot, at the operand's height with the result's kind.
  pop(1);
  emit(NdOp::COPY, stackVar(Height, Result), {Finish(Saturated)});
  branchTo(Join);
  Stack.push_back(From);
  enter(Convert);
  const NdVar W = operand(0);
  pop(1);
  const NdVar R = temp(Bytes);
  emit(Truncate, R, {W});
  emit(NdOp::COPY, stackVar(Height, Result), {Finish(R)});
  branchTo(Join);
  Stack.push_back(Result);
  enter(Join);
}

llvm::Error Lowering::conversion(const Instruction &I) {
  const Opcode C = I.Code;
  const StackKind From = kindAt(0);
  // Floating results.
  if (C == 0x6B || C == 0x6C || C == 0x76) {
    const StackKind To = C == 0x6B ? StackKind::F4 : StackKind::F8;
    const NdVar V = operand(0);
    NdVar R;
    if (isFloat(From)) {
      R = convertKind(V, From, To);
      if (R == V) {
        R = temp(bytesOf(To));
        emit(NdOp::COPY, R, {V});
      }
    } else {
      R = temp(bytesOf(To));
      emit(C == 0x76 ? NdOp::FLOAT_UINT2FLOAT : NdOp::FLOAT_INT2FLOAT, R, {V});
    }
    pop(1);
    push(To, R);
    return llvm::Error::success();
  }
  // Integer results: the target's width and signedness, whether it checks
  // for overflow, whether it reads its operand as unsigned, its kind.
  struct Target {
    unsigned Bits;
    bool Signed, Checked, FromUnsigned;
    StackKind Result;
  };
  std::optional<Target> T;
  constexpr StackKind I4 = StackKind::I4, I8 = StackKind::I8, IN = StackKind::I;
  switch (C) {
  case 0x67:
    T = Target{8, true, false, false, I4};
    break;
  case 0x68:
    T = Target{16, true, false, false, I4};
    break;
  case 0x69:
    T = Target{32, true, false, false, I4};
    break;
  case 0x6A:
    T = Target{64, true, false, false, I8};
    break;
  case 0x6D:
    T = Target{32, false, false, false, I4};
    break;
  case 0x6E:
    T = Target{64, false, false, false, I8};
    break;
  case 0xD1:
    T = Target{16, false, false, false, I4};
    break;
  case 0xD2:
    T = Target{8, false, false, false, I4};
    break;
  case 0xD3:
    T = Target{64, true, false, false, IN};
    break;
  case 0xE0:
    T = Target{64, false, false, false, IN};
    break;
  case 0x82:
    T = Target{8, true, true, true, I4};
    break;
  case 0x83:
    T = Target{16, true, true, true, I4};
    break;
  case 0x84:
    T = Target{32, true, true, true, I4};
    break;
  case 0x85:
    T = Target{64, true, true, true, I8};
    break;
  case 0x86:
    T = Target{8, false, true, true, I4};
    break;
  case 0x87:
    T = Target{16, false, true, true, I4};
    break;
  case 0x88:
    T = Target{32, false, true, true, I4};
    break;
  case 0x89:
    T = Target{64, false, true, true, I8};
    break;
  case 0x8A:
    T = Target{64, true, true, true, IN};
    break;
  case 0x8B:
    T = Target{64, false, true, true, IN};
    break;
  case 0xB3:
    T = Target{8, true, true, false, I4};
    break;
  case 0xB4:
    T = Target{8, false, true, false, I4};
    break;
  case 0xB5:
    T = Target{16, true, true, false, I4};
    break;
  case 0xB6:
    T = Target{16, false, true, false, I4};
    break;
  case 0xB7:
    T = Target{32, true, true, false, I4};
    break;
  case 0xB8:
    T = Target{32, false, true, false, I4};
    break;
  case 0xB9:
    T = Target{64, true, true, false, I8};
    break;
  case 0xBA:
    T = Target{64, false, true, false, I8};
    break;
  case 0xD4:
    T = Target{64, true, true, false, IN};
    break;
  case 0xD5:
    T = Target{64, false, true, false, IN};
    break;
  default:
    return fail(I.Offset, llvm::Twine(opcodeName(C)) + " is not lowered yet");
  }
  if (isFloat(From)) {
    floatToInteger(T->Bits, T->Signed, T->Checked, T->Result);
    return llvm::Error::success();
  }
  const uint16_t FB = bytesOf(From), TB = uint16_t(T->Bits / 8),
                 RB = bytesOf(T->Result);
  if (T->Checked) {
    // Whether the operand, read as signed or as unsigned, lies outside the
    // target's range: narrowed and widened back it differs, or it reads as
    // negative where the target cannot hold that.
    const NdVar V = operand(0);
    std::optional<NdVar> Overflow;
    if (TB < FB) {
      const NdVar Narrow = temp(TB), Back = temp(FB), Differs = temp(1);
      emit(NdOp::SUBBYTES, Narrow, {V, NdVar::scalar(0, 4)});
      emit(T->Signed && !T->FromUnsigned ? NdOp::INT_SEXT : NdOp::INT_ZEXT,
           Back, {Narrow});
      emit(NdOp::INT_NOTEQUAL, Differs, {Back, V});
      Overflow = Differs;
      if (T->Signed && T->FromUnsigned) {
        const NdVar Negative = temp(1), Either = temp(1);
        emit(NdOp::INT_SLESS, Negative, {Narrow, NdVar::scalar(0, TB)});
        emit(NdOp::BOOL_OR, Either, {Differs, Negative});
        Overflow = Either;
      }
    } else if (TB == FB ? T->Signed == T->FromUnsigned
                        : !T->Signed && !T->FromUnsigned) {
      // One width across signedness, or a signed operand to a wider
      // unsigned target: the operand's sign.
      const NdVar Negative = temp(1);
      emit(NdOp::INT_SLESS, Negative, {V, NdVar::scalar(0, FB)});
      Overflow = Negative;
    }
    if (Overflow)
      throwIf(*Overflow, CILHelper::ThrowOverflow);
  }
  const NdVar V = operand(0);
  NdVar R = temp(RB);
  if (TB < FB) {
    // Narrowed; a small target widened back as its signedness says.
    if (TB == RB) {
      emit(NdOp::SUBBYTES, R, {V, NdVar::scalar(0, 4)});
    } else {
      const NdVar Narrow = temp(TB);
      emit(NdOp::SUBBYTES, Narrow, {V, NdVar::scalar(0, 4)});
      emit(T->Signed ? NdOp::INT_SEXT : NdOp::INT_ZEXT, R, {Narrow});
    }
  } else if (TB > FB) {
    // Widened as the operand reads: by the target's signedness unchecked
    // (conv.u8 widens by zero), by the operand's checked.
    const bool BySign = T->Checked ? !T->FromUnsigned : T->Signed;
    emit(BySign ? NdOp::INT_SEXT : NdOp::INT_ZEXT, R, {V});
  } else {
    emit(NdOp::COPY, R, {V});
  }
  pop(1);
  push(T->Result, R);
  return llvm::Error::success();
}

llvm::Error Lowering::lower(const Instruction &I) {
  const Opcode C = I.Code;
  // A variable whose address the code takes is read and written in its
  // frame slot.
  const auto Load = [&](const NdVar &Var, const SigType &T,
                        std::optional<uint64_t> Slot) {
    if (!Slot) {
      push(*stackKind(T), fromDeclared(Var, T));
      return;
    }
    const NdVar V = temp(declaredBytes(T));
    emit(NdOp::LOAD, V, {slotAddress(int64_t(*Slot))});
    push(*stackKind(T), fromDeclared(V, T));
  };
  const auto Store = [&](const NdVar &Var, const SigType &T,
                         std::optional<uint64_t> Slot) {
    const NdVar V = toDeclared(operand(0), kindAt(0), T);
    if (Slot)
      emit(NdOp::STORE, {}, {slotAddress(int64_t(*Slot)), V});
    else
      emit(NdOp::COPY, Var, {V});
    pop(1);
  };
  const auto SlotOf = [](const std::map<uint32_t, uint64_t> &Slots,
                         uint32_t N) -> std::optional<uint64_t> {
    const auto It = Slots.find(N);
    return It == Slots.end() ? std::nullopt : std::optional(It->second);
  };
  // A value type's argument is the address of the caller's copy, its local
  // a slot of the frame: a load copies the value, a store copies to it.
  const auto ValueKind = [&](const SigType &T) -> std::optional<StackKind> {
    if (stackKind(T) || !isValueTypeSignature(T))
      return std::nullopt;
    return *kindOf(T, I.Offset);
  };
  const auto LoadArg = [&](uint32_t N) {
    if (const auto K = ValueKind(Sig.ParamTypes[N]))
      pushValueCopy(*K, argVar(N), I.Offset);
    else
      Load(argVar(N), Sig.ParamTypes[N], SlotOf(ArgSlots, N));
  };
  const auto LoadLocal = [&](uint32_t N) {
    if (const auto K = ValueKind(Locals[N]))
      pushValueCopy(*K, slotAddress(int64_t(LocalSlots.at(N))), I.Offset);
    else
      Load(localVar(N), Locals[N], SlotOf(LocalSlots, N));
  };
  const auto StoreValue = [&](const NdVar &To) {
    copyBytes(To, operand(0), valueTypeOf(kindAt(0)).Size);
    pop(1);
  };
  const auto StoreLocal = [&](uint32_t N) {
    if (ValueKind(Locals[N]))
      StoreValue(slotAddress(int64_t(LocalSlots.at(N))));
    else
      Store(localVar(N), Locals[N], SlotOf(LocalSlots, N));
  };
  switch (C) {
  case 0x00: // nop
    return llvm::Error::success();
  case 0x02:
  case 0x03:
  case 0x04:
  case 0x05:
    LoadArg(C - 0x02);
    return llvm::Error::success();
  case 0x0E:
  case 0xFE09:
    LoadArg(uint32_t(I.Integer));
    return llvm::Error::success();
  case 0x06:
  case 0x07:
  case 0x08:
  case 0x09:
    LoadLocal(C - 0x06);
    return llvm::Error::success();
  case 0x11:
  case 0xFE0C:
    LoadLocal(uint32_t(I.Integer));
    return llvm::Error::success();
  case 0x0A:
  case 0x0B:
  case 0x0C:
  case 0x0D:
    StoreLocal(C - 0x0A);
    return llvm::Error::success();
  case 0x13:
  case 0xFE0E:
    StoreLocal(uint32_t(I.Integer));
    return llvm::Error::success();
  case 0x10:
  case 0xFE0B: {
    const uint32_t N = uint32_t(I.Integer);
    if (ValueKind(Sig.ParamTypes[N]))
      StoreValue(argVar(N));
    else
      Store(argVar(N), Sig.ParamTypes[N], SlotOf(ArgSlots, N));
    return llvm::Error::success();
  }
  case 0x0F:
  case 0xFE0A: { // ldarga
    const uint32_t N = uint32_t(I.Integer);
    // A value type's argument is at the address the caller passes.
    if (ValueKind(Sig.ParamTypes[N])) {
      const NdVar V = temp(8);
      emit(NdOp::COPY, V, {argVar(N)});
      push(StackKind::Ref, V, true);
    } else {
      push(StackKind::Ref, slotAddress(int64_t(ArgSlots.at(N))), true);
    }
    return llvm::Error::success();
  }
  case 0x12:
  case 0xFE0D: // ldloca
    push(StackKind::Ref,
         slotAddress(int64_t(LocalSlots.at(uint32_t(I.Integer)))), true);
    return llvm::Error::success();
  case 0x14:
    pushNew(StackKind::Ref, NdVar::scalar(0, 8));
    return llvm::Error::success();
  case 0x15:
  case 0x16:
  case 0x17:
  case 0x18:
  case 0x19:
  case 0x1A:
  case 0x1B:
  case 0x1C:
  case 0x1D:
  case 0x1E: // ldc.i4.m1 to ldc.i4.8
    pushNew(StackKind::I4, NdVar::scalar(uint32_t(int32_t(C) - 0x16), 4));
    return llvm::Error::success();
  case 0x1F:
  case 0x20:
    pushNew(StackKind::I4, NdVar::scalar(uint32_t(I.Integer), 4));
    return llvm::Error::success();
  case 0x21:
    pushNew(StackKind::I8, NdVar::scalar(uint64_t(I.Integer), 8));
    return llvm::Error::success();
  case 0x22:
    pushNew(StackKind::F4, NdVar::scalar(uint32_t(I.Integer), 4));
    return llvm::Error::success();
  case 0x23:
    pushNew(StackKind::F8, NdVar::scalar(uint64_t(I.Integer), 8));
    return llvm::Error::success();
  case 0xFE1C: { // sizeof
    auto Size = sizeOf(I);
    if (!Size)
      return Size.takeError();
    pushNew(StackKind::I4, NdVar::scalar(*Size, 4));
    return llvm::Error::success();
  }
  case 0xFE15: // initobj
  case 0x71:   // ldobj
  case 0x81:   // stobj
  case 0x70: { // cpobj
    auto Type = tokenType(I);
    if (!Type)
      return Type.takeError();
    auto K = kindOf(*Type, I.Offset);
    if (!K)
      return K.takeError();
    // The address each reads or writes through, which raises
    // NullReferenceException when null, as ldind's does.
    const auto Checked = [&](unsigned Depth) {
      if (!nonNull(Depth)) {
        const NdVar Null = temp(1);
        emit(NdOp::INT_EQUAL, Null, {operand(Depth), NdVar::scalar(0, 8)});
        throwIf(Null, CILHelper::ThrowNullReference);
      }
      return operand(Depth);
    };
    const bool Value = isValueKind(*K);
    const uint32_t Bytes = Value ? valueTypeOf(*K).Size : declaredBytes(*Type);
    if (C == 0xFE15) {
      const NdVar To = Checked(0);
      if (Value)
        zeroBytes(To, Bytes);
      else
        emit(NdOp::STORE, {}, {To, NdVar::scalar(0, uint16_t(Bytes))});
      pop(1);
    } else if (C == 0x71) {
      const NdVar From = Checked(0);
      pop(1);
      if (Value) {
        pushValueCopy(*K, From, I.Offset);
      } else {
        const NdVar V = temp(uint16_t(Bytes));
        emit(NdOp::LOAD, V, {From});
        push(*K, fromDeclared(V, *Type));
      }
    } else if (C == 0x81) {
      const NdVar To = Checked(1);
      if (Value)
        copyBytes(To, operand(0), Bytes);
      else
        emit(NdOp::STORE, {}, {To, toDeclared(operand(0), kindAt(0), *Type)});
      pop(2);
    } else {
      const NdVar To = Checked(1);
      const NdVar From = Checked(0);
      copyBytes(To, From, Bytes);
      pop(2);
    }
    return llvm::Error::success();
  }
  case 0x46:
  case 0x47:
  case 0x48:
  case 0x49:
  case 0x4A:
  case 0x4B:
  case 0x4C:
  case 0x4D:
  case 0x4E:
  case 0x4F:
  case 0x50: { // ldind: a read through an address
    const SigType T = indirectType(C);
    // A null address raises NullReferenceException (III.3.42); one CIL
    // made from a checked array or object is not null.
    if (!nonNull(0)) {
      const NdVar Null = temp(1);
      emit(NdOp::INT_EQUAL, Null, {operand(0), NdVar::scalar(0, 8)});
      throwIf(Null, CILHelper::ThrowNullReference);
    }
    const NdVar V = temp(declaredBytes(T));
    LowOp &Load = emit(NdOp::LOAD, V, {operand(0)});
    if (I.Volatile)
      Load.MemoryOrdering = NdMemoryOrdering::Acquire;
    pop(1);
    push(*stackKind(T), fromDeclared(V, T));
    return llvm::Error::success();
  }
  case 0x51:
  case 0x52:
  case 0x53:
  case 0x54:
  case 0x55:
  case 0x56:
  case 0x57:
  case 0xDF: { // stind: a write through an address
    const SigType T = indirectType(C);
    if (!nonNull(1)) {
      const NdVar Null = temp(1);
      emit(NdOp::INT_EQUAL, Null, {operand(1), NdVar::scalar(0, 8)});
      throwIf(Null, CILHelper::ThrowNullReference);
    }
    const NdVar V = toDeclared(operand(0), kindAt(0), T);
    LowOp &Store = emit(NdOp::STORE, {}, {operand(1), V});
    if (I.Volatile)
      Store.MemoryOrdering = NdMemoryOrdering::Release;
    pop(2);
    return llvm::Error::success();
  }
  case 0x8D: { // newarr: the runtime's array of the element type
    // A count below zero raises OverflowException (III.4.20).
    const NdVar Count = convertKind(operand(0), kindAt(0), StackKind::I);
    const NdVar Negative = temp(1);
    emit(NdOp::INT_SLESS, Negative, {Count, NdVar::scalar(0, 8)});
    throwIf(Negative, CILHelper::ThrowOverflow);
    emit(NdOp::COPY, NdVar::reg(a64reg::X0, 8),
         {convertKind(operand(0), kindAt(0), StackKind::I)});
    pop(1);
    emit(NdOp::CALL, {}, {NdVar::cst(CILLayout::newArrayAddress(I.Token), 8)});
    push(StackKind::Ref, fromDeclared(NdVar::reg(a64reg::X0, 8), objectType()));
    return llvm::Error::success();
  }
  case 0x8E: { // ldlen: the length before the elements
    const NdVar Null = temp(1);
    emit(NdOp::INT_EQUAL, Null, {operand(0), NdVar::scalar(0, 8)});
    throwIf(Null, CILHelper::ThrowNullReference);
    const NdVar Length = temp(8);
    emit(NdOp::LOAD, Length, {operand(0)});
    pop(1);
    push(StackKind::I, Length);
    return llvm::Error::success();
  }
  case 0x8F:
  case 0x90:
  case 0x91:
  case 0x92:
  case 0x93:
  case 0x94:
  case 0x95:
  case 0x96:
  case 0x97:
  case 0x98:
  case 0x99:
  case 0x9A:
  case 0xA3: { // ldelema, ldelem
    auto Element = elementType(I);
    if (!Element)
      return Element.takeError();
    const ValueLayout *Value =
        !stackKind(*Element) ? &Layouts.valueLayout(*Element) : nullptr;
    const NdVar Address =
        element(1, 0, Value ? uint16_t(Value->Size) : declaredBytes(*Element));
    pop(2);
    if (C == 0x8F) {
      push(StackKind::Ref, Address, true);
      return llvm::Error::success();
    }
    if (Value) {
      pushValueCopy(*kindOf(*Value, I.Offset), Address, I.Offset);
      return llvm::Error::success();
    }
    const NdVar V = temp(declaredBytes(*Element));
    emit(NdOp::LOAD, V, {Address});
    push(*stackKind(*Element), fromDeclared(V, *Element));
    return llvm::Error::success();
  }
  case 0x9B:
  case 0x9C:
  case 0x9D:
  case 0x9E:
  case 0x9F:
  case 0xA0:
  case 0xA1:
  case 0xA2:
  case 0xA4: { // stelem
    auto Element = elementType(I);
    if (!Element)
      return Element.takeError();
    if (!stackKind(*Element)) {
      const ValueLayout &Value = Layouts.valueLayout(*Element);
      const NdVar Address = element(2, 1, uint16_t(Value.Size));
      copyBytes(Address, operand(0), Value.Size);
      pop(3);
      return llvm::Error::success();
    }
    const NdVar Address = element(2, 1, declaredBytes(*Element));
    const NdVar V = toDeclared(operand(0), kindAt(0), *Element);
    // A reference stored to an array of references: the runtime checks the
    // array's element type takes the object's (III.4.26).
    if (*stackKind(*Element) == StackKind::Ref) {
      emit(NdOp::COPY, NdVar::reg(a64reg::X0, 8), {operand(2)});
      emit(NdOp::COPY, NdVar::reg(a64reg::X1, 8), {V});
      emit(NdOp::CALL, {},
           {NdVar::cst(helperAddress(CILHelper::ArrayStoreCheck), 8)});
    }
    emit(NdOp::STORE, {}, {Address, V});
    pop(3);
    return llvm::Error::success();
  }
  case 0x8C: { // box: the runtime's object holding a copy of the value
    auto Type = tokenType(I);
    if (!Type)
      return Type.takeError();
    NdVar Value = operand(0);
    if (!isValueKind(kindAt(0))) {
      const NdVar Slot = slotAddress(int64_t(ValueSlots.at(I.Offset)));
      emit(NdOp::STORE, {}, {Slot, toDeclared(operand(0), kindAt(0), *Type)});
      Value = Slot;
    }
    emit(NdOp::COPY, NdVar::reg(a64reg::X0, 8), {Value});
    pop(1);
    emit(NdOp::CALL, {},
         {NdVar::cst(CILLayout::boxAddress(I.Token, false), 8)});
    push(StackKind::Ref, fromDeclared(NdVar::reg(a64reg::X0, 8), objectType()),
         true);
    return llvm::Error::success();
  }
  case 0x79:   // unbox: the address of the value an object holds
  case 0xA5: { // unbox.any: the value
    auto Type = tokenType(I);
    if (!Type)
      return Type.takeError();
    auto K = kindOf(*Type, I.Offset);
    if (!K)
      return K.takeError();
    emit(NdOp::COPY, NdVar::reg(a64reg::X0, 8), {operand(0)});
    pop(1);
    emit(NdOp::CALL, {}, {NdVar::cst(CILLayout::boxAddress(I.Token, true), 8)});
    const NdVar Address = temp(8);
    emit(NdOp::COPY, Address, {NdVar::reg(a64reg::X0, 8)});
    if (C == 0x79) {
      push(StackKind::Ref, Address, true);
    } else if (isValueKind(*K)) {
      pushValueCopy(*K, Address, I.Offset);
    } else {
      const NdVar V = temp(declaredBytes(*Type));
      emit(NdOp::LOAD, V, {Address});
      push(*K, fromDeclared(V, *Type));
    }
    return llvm::Error::success();
  }
  case 0x74:
  case 0x75: { // castclass, isinst: the runtime's test of the object's type
    emit(NdOp::COPY, NdVar::reg(a64reg::X0, 8), {operand(0)});
    pop(1);
    emit(NdOp::CALL, {},
         {NdVar::cst(CILLayout::typeTestAddress(I.Token, C == 0x74), 8)});
    push(StackKind::Ref, fromDeclared(NdVar::reg(a64reg::X0, 8), objectType()));
    return llvm::Error::success();
  }
  case 0xFE06: { // ldftn: the method's address
    const uint32_t Of = I.Token >> 24, Row = I.Token & 0xFFFFFF;
    const va_t Target = Of == uint32_t(Table::MethodDef)
                            ? CILLayout::methodAddress(Row)
                            : CILLayout::memberRefAddress(Row);
    pushNew(StackKind::I, NdVar::codeAddress(Target, 8));
    return llvm::Error::success();
  }
  case 0x72: // ldstr: the string's characters, which the image holds
    pushNew(StackKind::Ref,
            NdVar::address(CILLayout::stringAddress(I.Token & 0xFFFFFF), 8));
    return llvm::Error::success();
  case 0x25: { // dup
    const StackKind K = kindAt(0);
    // A value type's value is copied: each copy is its own.
    if (isValueKind(K)) {
      pushValueCopy(K, operand(0), I.Offset);
      return llvm::Error::success();
    }
    const bool Checked = nonNull(0);
    const NdVar V = temp(bytesOf(K));
    emit(NdOp::COPY, V, {operand(0)});
    push(K, V, Checked);
    return llvm::Error::success();
  }
  case 0x26: // pop
    pop(1);
    return llvm::Error::success();
  case 0x28:
  case 0x6F:
  case 0x73:
    return call(I);
  case 0x2A:
    ret();
    return llvm::Error::success();
  case 0x7A: { // throw
    const NdVar Object = operand(0);
    pop(1);
    throwHere(CILHelper::Throw, Object);
    return llvm::Error::success();
  }
  case 0x7B:
  case 0x7C:
  case 0x7D: { // ldfld, ldflda, stfld
    auto Field = instanceField(I);
    if (!Field)
      return Field.takeError();
    // The object, which CIL raises NullReferenceException for when null
    // (III.4.10, III.4.28): an object reference or a value type's address,
    // which a value on the stack, a local's or an argument's is not.
    const unsigned Depth = C == 0x7D ? 1 : 0;
    if (!isValueKind(kindAt(Depth)) && !nonNull(Depth)) {
      const NdVar Null = temp(1);
      emit(NdOp::INT_EQUAL, Null, {operand(Depth), NdVar::scalar(0, 8)});
      throwIf(Null, CILHelper::ThrowNullReference);
    }
    const NdVar Address = temp(8);
    emit(NdOp::INT_ADD, Address,
         {operand(Depth), NdVar::scalar(Field->Offset, 8)});
    if (C == 0x7C) {
      pop(1);
      push(StackKind::Ref, Address, true);
      return llvm::Error::success();
    }
    // A field of a value type is the bytes of its value.
    if (Field->Value) {
      auto K = kindOf(*Field->Value, I.Offset);
      if (!K)
        return K.takeError();
      if (C == 0x7B) {
        pop(1);
        pushValueCopy(*K, Address, I.Offset);
      } else {
        copyBytes(Address, operand(0), Field->Value->Size);
        pop(2);
      }
      return llvm::Error::success();
    }
    if (C == 0x7B) {
      const NdVar V = temp(declaredBytes(Field->Type));
      LowOp &Load = emit(NdOp::LOAD, V, {Address});
      if (I.Volatile)
        Load.MemoryOrdering = NdMemoryOrdering::Acquire;
      pop(1);
      push(*stackKind(Field->Type), fromDeclared(V, Field->Type));
      return llvm::Error::success();
    }
    const NdVar V = toDeclared(operand(0), kindAt(0), Field->Type);
    LowOp &Store = emit(NdOp::STORE, {}, {Address, V});
    if (I.Volatile)
      Store.MemoryOrdering = NdMemoryOrdering::Release;
    pop(2);
    return llvm::Error::success();
  }
  case 0x7E:
  case 0x80: { // ldsfld, stsfld
    auto Field = staticField(I);
    if (!Field)
      return Field.takeError();
    const NdVar Address = NdVar::address(Field->Address, 8);
    if (C == 0x7E) {
      const NdVar V = temp(declaredBytes(Field->Type));
      LowOp &Load = emit(NdOp::LOAD, V, {Address});
      // A volatile read acquires; a volatile write releases (I.12.6.7).
      if (I.Volatile)
        Load.MemoryOrdering = NdMemoryOrdering::Acquire;
      push(*stackKind(Field->Type), fromDeclared(V, Field->Type));
      return llvm::Error::success();
    }
    const NdVar V = toDeclared(operand(0), kindAt(0), Field->Type);
    LowOp &Store = emit(NdOp::STORE, {}, {Address, V});
    if (I.Volatile)
      Store.MemoryOrdering = NdMemoryOrdering::Release;
    pop(1);
    return llvm::Error::success();
  }
  case 0x2B:
  case 0x38:
    branchTo(targetBlock(uint64_t(I.Integer)));
    return llvm::Error::success();
  case 0x2C:
  case 0x2D:
  case 0x39:
  case 0x3A: { // brfalse, brtrue
    const StackKind K = kindAt(0);
    const NdVar Truth = temp(1);
    emit(C == 0x2C || C == 0x39 ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL, Truth,
         {operand(0), NdVar::scalar(0, bytesOf(K))});
    pop(1);
    branchIf(Truth, targetBlock(uint64_t(I.Integer)));
    return llvm::Error::success();
  }
  case 0x45: { // switch: the value as an unsigned index of its targets
    // A value the targets' count or above falls through. The value lives in
    // the slot above the stack while the tests branch.
    const StackKind K = kindAt(0);
    const NdVar Index = operand(0);
    pop(1);
    const NdVar Slot = stackVar(uint32_t(Stack.size()), K);
    emit(NdOp::COPY, Slot, {Index});
    for (size_t T = 0; T < I.Targets.size(); ++T) {
      const NdVar Match = temp(1);
      emit(NdOp::INT_EQUAL, Match, {Slot, NdVar::scalar(T, bytesOf(K))});
      branchIf(Match, targetBlock(I.Targets[T]));
    }
    return llvm::Error::success();
  }
  case 0x65: { // neg
    const StackKind K = kindAt(0);
    const NdVar R = temp(bytesOf(K));
    emit(isFloat(K) ? NdOp::FLOAT_NEG : NdOp::INT_NEG2, R, {operand(0)});
    pop(1);
    push(K, R);
    return llvm::Error::success();
  }
  case 0x66: { // not
    const StackKind K = kindAt(0);
    const NdVar R = temp(bytesOf(K));
    emit(NdOp::INT_NOT, R, {operand(0)});
    pop(1);
    push(K, R);
    return llvm::Error::success();
  }
  default:
    break;
  }
  if ((C >= 0x58 && C <= 0x64) || (C >= 0xD6 && C <= 0xDB))
    return binary(I);
  if ((C >= 0x2E && C <= 0x37) || (C >= 0x3B && C <= 0x44)) {
    const BranchForm &Form = BranchForms[C <= 0x37 ? C - 0x2E : C - 0x3B];
    const StackKind KA = kindAt(1);
    NdVar Truth = comparison(isFloat(KA) ? Form.Floats : Form.Integers,
                             operand(1), operand(0), KA, kindAt(0));
    if (Form.Negated) {
      const NdVar Not = temp(1);
      emit(NdOp::BOOL_NOT, Not, {Truth});
      Truth = Not;
    }
    pop(2);
    branchIf(Truth, targetBlock(uint64_t(I.Integer)));
    return llvm::Error::success();
  }
  if (C >= 0xFE01 && C <= 0xFE05) {
    const NdVar Truth =
        comparison(C, operand(1), operand(0), kindAt(1), kindAt(0));
    const NdVar R = temp(4);
    emit(NdOp::INT_ZEXT, R, {Truth});
    pop(2);
    push(StackKind::I4, R);
    return llvm::Error::success();
  }
  return conversion(I);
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

llvm::Expected<LowFunc> Lowering::run() {
  if (auto E = typing())
    return std::move(E);
  // Temporaries of one instruction past every slot of the method.
  NextTemp =
      (StackBase + 128 * (uint64_t(MaxHeight) + 2) + 0xFFF) & ~uint64_t(0xFFF);
  F.Entry = CILLayout::methodAddress(Code.Method);
  F.Name = "method" + std::to_string(Code.Method);
  // The frame holds the stack arguments of the calls the method makes, at
  // its bottom, where each callee finds them above its entry stack pointer.
  uint64_t Outgoing = 0;
  for (size_t Index = 0; Index < Code.Instructions.size(); ++Index) {
    const Instruction &I = Code.Instructions[Index];
    if (!Entry[Index] || (I.Code != 0x28 && I.Code != 0x6F && I.Code != 0x73))
      continue;
    auto Target = calleeSignature(M, I.Token);
    if (!Target) {
      llvm::consumeError(Target.takeError());
      continue;
    }
    // newobj of a class calls the allocation with the arguments, of a
    // value type the constructor with `this` too.
    if (I.Code == 0x73 && !methodValueType(I))
      Target->HasThis = false;
    auto Carried = carrierOf(M, *Target);
    if (!Carried) {
      llvm::consumeError(Carried.takeError());
      continue;
    }
    for (const SourceABIValueLocation &L : Carried->Params)
      if (L.Kind == SourceABICarrierKind::Stack)
        Outgoing = std::max<uint64_t>(Outgoing, L.EntryStackOffset + 8);
    if (Carried->ResultAddress &&
        Carried->ResultAddress->Kind == SourceABICarrierKind::Stack)
      Outgoing = std::max<uint64_t>(
          Outgoing, Carried->ResultAddress->EntryStackOffset + 8);
  }
  // A slot above the outgoing arguments for each variable whose address the
  // code takes, and for each local of a value type, as wide as its value;
  // an argument of one is at the address the caller passes.
  uint64_t Slots = (Outgoing + 7) & ~uint64_t(7);
  const auto Reserve = [&](uint32_t Bytes, uint32_t Align) {
    const uint64_t Alignment = std::clamp<uint64_t>(Align, 8, 16);
    Slots = (Slots + Alignment - 1) / Alignment * Alignment;
    const uint64_t At = Slots;
    Slots += (uint64_t(Bytes) + 7) & ~uint64_t(7);
    return At;
  };
  for (uint32_t K = 0; K < Locals.size(); ++K)
    if (!stackKind(Locals[K]) && isValueTypeSignature(Locals[K])) {
      const ValueLayout &Layout = Layouts.valueLayout(Locals[K]);
      LocalSlots.emplace(K, Reserve(Layout.Size, Layout.Align));
    }
  for (size_t Index = 0; Index < Code.Instructions.size(); ++Index) {
    const Instruction &I = Code.Instructions[Index];
    const bool Argument = I.Code == 0x0F || I.Code == 0xFE0A;
    const bool Local = I.Code == 0x12 || I.Code == 0xFE0D;
    if (!Entry[Index] || (!Argument && !Local))
      continue;
    const uint32_t N = uint32_t(I.Integer);
    if (Argument && N < Sig.ParamTypes.size() && !stackKind(Sig.ParamTypes[N]))
      continue;
    if (!(Argument ? ArgSlots : LocalSlots).count(N))
      (Argument ? ArgSlots : LocalSlots).emplace(N, Reserve(8, 8));
  }
  // A slot for the value type's value each instruction that makes one
  // pushes: control comes back to an instruction only once the stack it
  // pushed to is empty again, so one slot holds each.
  for (size_t Index = 0; Index < Code.Instructions.size(); ++Index) {
    const Instruction &I = Code.Instructions[Index];
    if (!Entry[Index])
      continue;
    const Opcode C = I.Code;
    const bool Makes = (C >= 0x02 && C <= 0x09) || C == 0x0E || C == 0xFE09 ||
                       C == 0x11 || C == 0xFE0C || C == 0x7B || C == 0x71 ||
                       C == 0x28 || C == 0x6F || C == 0x73 || C == 0x25 ||
                       C == 0x7E || C == 0xA3 || C == 0xA5;
    // The box of a built-in type's value takes its address: the value goes
    // to a slot first.
    if (C == 0x8C && !Entry[Index]->empty() &&
        !isValueKind(Entry[Index]->back())) {
      ValueSlots.emplace(I.Offset, Reserve(8, 8));
      continue;
    }
    if (!Makes)
      continue;
    Kinds After = *Entry[Index];
    if (auto E = step(I, After))
      return std::move(E);
    if (!After.empty() && isValueKind(After.back())) {
      const ValueLayout &Layout = valueTypeOf(After.back());
      ValueSlots.emplace(I.Offset, Reserve(Layout.Size, Layout.Align));
    }
  }
  Frame = std::max<uint64_t>(16, (Slots + 15) & ~uint64_t(15));
  SideBase = CILLayout::codeAddress(Code.Method, Code.CodeSize);
  Current = newBlock(F.Entry);
  PC = F.Entry;
  // The frame, each argument in its variable, and the locals zero: CIL
  // zeroes them when the method asks (localsinit), and leaves them
  // unspecified when it does not, which zero is one value of.
  emit(NdOp::INT_SUB, SP, {SP, NdVar::scalar(Frame, 8)});
  if (Sig.ResultAddress) {
    const SourceABIValueLocation &L = *Sig.ResultAddress;
    if (L.Kind == SourceABICarrierKind::Stack) {
      const NdVar V = temp(8);
      emit(NdOp::LOAD, V, {slotAddress(int64_t(Frame) + L.EntryStackOffset)});
      emit(NdOp::COPY, resultAddress(), {V});
    } else {
      emit(NdOp::COPY, resultAddress(), {location(L)});
    }
  }
  for (uint32_t K = 0; K < Sig.ParamTypes.size(); ++K) {
    const SourceABIValueLocation &L = Sig.Params[K];
    if (L.Kind == SourceABICarrierKind::Stack) {
      // Above the frame, where the caller left it.
      const NdVar V = temp(L.ValueBytes);
      emit(NdOp::LOAD, V, {slotAddress(int64_t(Frame) + L.EntryStackOffset)});
      emit(NdOp::COPY, argVar(K), {V});
    } else {
      emit(NdOp::COPY, argVar(K), {location(L)});
    }
    if (const auto Slot = ArgSlots.find(K); Slot != ArgSlots.end())
      emit(NdOp::STORE, {}, {slotAddress(int64_t(Slot->second)), argVar(K)});
  }
  for (uint32_t K = 0; K < Locals.size(); ++K) {
    if (!stackKind(Locals[K])) {
      if (const auto Slot = LocalSlots.find(K); Slot != LocalSlots.end())
        zeroBytes(slotAddress(int64_t(Slot->second)),
                  Layouts.valueLayout(Locals[K]).Size);
      continue;
    }
    const NdVar Zero = NdVar::scalar(0, declaredBytes(Locals[K]));
    if (const auto Slot = LocalSlots.find(K); Slot != LocalSlots.end())
      emit(NdOp::STORE, {}, {slotAddress(int64_t(Slot->second)), Zero});
    else
      emit(NdOp::COPY, localVar(K), {Zero});
  }
  // The arguments, the locals and the stack slots (and the one above the
  // stack a switch tests from) are variables of the whole method, a range
  // at most 0xFFF0 bytes at a time.
  const auto Whole = [&](uint64_t Base, uint64_t Bytes) {
    for (uint64_t At = 0; At < Bytes; At += 0xFFF0)
      F.FunctionTemporaries.push_back(
          {Base + At, uint16_t(std::min<uint64_t>(0xFFF0, Bytes - At))});
  };
  Whole(ArgBase, 16 * (uint64_t(Sig.ParamTypes.size()) + 1));
  Whole(LocalBase, std::max<uint64_t>(16, 16 * Locals.size()));
  Whole(StackBase, 128 * (uint64_t(MaxHeight) + 1));
  for (size_t Index = 0; Index < Code.Instructions.size(); ++Index) {
    const Instruction &I = Code.Instructions[Index];
    if (!Entry[Index])
      continue;
    if (Leader[Index]) {
      const int B = leaderBlock(Index);
      if (Reachable)
        branchTo(B);
      Stack = *Entry[Index];
      enter(B);
    } else if (!Reachable) {
      return fail(I.Offset, "control reaches an instruction the lowering "
                            "left no block for");
    }
    PC = at(I.Offset);
    Kinds Expected = Stack;
    if (auto E = step(I, Expected))
      return std::move(E);
    if (auto E = lower(I))
      return std::move(E);
    if (Reachable && Stack != Expected)
      return fail(I.Offset,
                  "the lowering's stack kinds differ from the typing's");
  }
  prune();
  F.OriginalSize = 1;
  // Every instruction control reaches is lowered: the method's code is all
  // the LowIR says it is.
  const auto Reached = size_t(llvm::count_if(
      Entry, [](const std::optional<Kinds> &K) { return K.has_value(); }));
  F.DecodedInstructionCount = F.LiftedInstructionCount = Reached;
  return std::move(F);
}

} // namespace

std::optional<StackKind> stackKind(const SigType &T) {
  switch (T.Kind) {
  case ElementType::Boolean:
  case ElementType::Char:
  case ElementType::I1:
  case ElementType::U1:
  case ElementType::I2:
  case ElementType::U2:
  case ElementType::I4:
  case ElementType::U4:
    return StackKind::I4;
  case ElementType::I8:
  case ElementType::U8:
    return StackKind::I8;
  case ElementType::I:
  case ElementType::U:
  case ElementType::Ptr:
  case ElementType::FnPtr:
    return StackKind::I;
  case ElementType::R4:
    return StackKind::F4;
  case ElementType::R8:
    return StackKind::F8;
  case ElementType::String:
  case ElementType::Object:
  case ElementType::Class:
  case ElementType::SzArray:
  case ElementType::Array:
  case ElementType::ByRef:
    return StackKind::Ref;
  case ElementType::GenericInst:
    if (!T.Args.empty() && T.Args.front().Kind == ElementType::Class)
      return StackKind::Ref;
    return std::nullopt;
  default:
    return std::nullopt;
  }
}

static const char *const HelperNames[kCILHelperCount] = {
    "throw_DivideByZeroException",
    "throw_OverflowException",
    "throw_NullReferenceException",
    "throw_exception",
    "fmodf",
    "fmod",
    "throw_IndexOutOfRangeException",
    "check_array_store"};

va_t helperAddress(CILHelper H) {
  return CILLayout::HelperBase + 16 * va_t(static_cast<uint8_t>(H));
}
const char *helperName(CILHelper H) {
  return HelperNames[static_cast<uint8_t>(H)];
}
bool helperReturns(CILHelper H) {
  return H == CILHelper::FloatRemainder || H == CILHelper::DoubleRemainder ||
         H == CILHelper::ArrayStoreCheck;
}
bool helperFromCLibrary(CILHelper H) {
  return H == CILHelper::FloatRemainder || H == CILHelper::DoubleRemainder;
}

uint16_t variableBytes(const SigType &T) { return declaredBytes(T); }

const ObjectLayout &ObjectLayouts::of(uint32_t TypeDef) const {
  return compute(TypeDef, 0);
}

const ObjectLayouts &ObjectLayouts::of(const Metadata &Other) const {
  if (&Other == &M)
    return *this;
  std::unique_ptr<ObjectLayouts> &Layouts = Others[&Other];
  if (!Layouts)
    Layouts = std::make_unique<ObjectLayouts>(Other);
  return *Layouts;
}

ObjectLayouts::ResolvedField ObjectLayouts::resolveField(uint32_t Row) const {
  ResolvedField Field;
  auto Parent =
      M.decode(CodedIndex::MemberRefParent, M.cell(Table::MemberRef, Row, 0));
  if (!Parent) {
    Field.Why = llvm::toString(Parent.takeError());
    return Field;
  }
  if (Parent->Of == Table::TypeSpec) {
    Field.Why = "a field of a generic type's instance is not lowered yet";
    return Field;
  }
  if (Parent->Of != Table::TypeRef || !M.Referenced) {
    Field.Why = "a field of another assembly's type is not lowered yet";
    return Field;
  }
  const auto Defined = M.Referenced->resolve(M, Parent->Row);
  if (!Defined) {
    Field.Why = "a field of another assembly's type, which the references "
                "given do not define, is not lowered yet";
    return Field;
  }
  const Metadata &A = *Defined->Assembly;
  if (M.Referenced->isReferenceAssembly(A)) {
    Field.Why = "a field of a reference assembly's type, which keeps no "
                "private fields, is not lowered yet";
    return Field;
  }
  // The field of that name and signature its type declares.
  auto Name = M.string(M.cell(Table::MemberRef, Row, 1));
  auto Signature = M.blob(M.cell(Table::MemberRef, Row, 2));
  if (!Name || !Signature) {
    llvm::consumeError(Name.takeError());
    llvm::consumeError(Signature.takeError());
    Field.Why = "a field reference that does not read";
    return Field;
  }
  auto Wanted = parseFieldSig(*Signature);
  if (!Wanted) {
    Field.Why = llvm::toString(Wanted.takeError());
    return Field;
  }
  const auto [First, End] = A.ownedRange(Table::TypeDef, Defined->TypeDef, 4);
  for (uint32_t F = First; F < End; ++F) {
    auto Declared = A.string(A.cell(Table::Field, F, 1));
    if (!Declared) {
      llvm::consumeError(Declared.takeError());
      continue;
    }
    if (*Declared != *Name)
      continue;
    auto Blob = A.blob(A.cell(Table::Field, F, 2));
    auto Type =
        Blob ? parseFieldSig(*Blob) : llvm::Expected<SigType>(Blob.takeError());
    if (!Type) {
      llvm::consumeError(Type.takeError());
      continue;
    }
    // Its type in its own assembly is the reference's: an enum's
    // underlying type, a built-in type itself.
    if (stackKind(underlyingType(A, *Type)) !=
            stackKind(underlyingType(M, *Wanted)) ||
        declaredBytes(underlyingType(A, *Type)) !=
            declaredBytes(underlyingType(M, *Wanted))) {
      Field.Why = "a field whose type its assembly declares otherwise";
      return Field;
    }
    const ObjectLayout &Layout = of(A).of(Defined->TypeDef);
    if (!Layout.Why.empty()) {
      Field.Why = "a field of " +
                  rowTypeName(A, RowRef{Table::TypeDef, Defined->TypeDef}) +
                  ", " + Layout.Why;
      return Field;
    }
    if (const auto Unplaced = Layout.Unplaced.find(F);
        Unplaced != Layout.Unplaced.end()) {
      Field.Why = Unplaced->second;
      return Field;
    }
    const auto Offset = Layout.Offsets.find(F);
    if (Offset == Layout.Offsets.end()) {
      Field.Why = "a static field as an instance one";
      return Field;
    }
    Field.Offset = Offset->second;
    return Field;
  }
  Field.Why = "a field its type's assembly does not declare";
  return Field;
}

bool isValueTypeSignature(const SigType &T) {
  return T.Kind == ElementType::ValueType ||
         (T.Kind == ElementType::GenericInst && !T.Args.empty() &&
          T.Args.front().Kind == ElementType::ValueType);
}

namespace {
/// The full name of the type that owns the MemberRef \p Row, or empty for
/// a parent that is no type.
std::string memberRefOwnerName(const Metadata &M, uint32_t Row) {
  auto Parent =
      M.decode(CodedIndex::MemberRefParent, M.cell(Table::MemberRef, Row, 0));
  if (!Parent) {
    llvm::consumeError(Parent.takeError());
    return {};
  }
  if (Parent->Of != Table::TypeRef && Parent->Of != Table::TypeDef)
    return {};
  return rowTypeName(M, *Parent);
}

/// Whether the signature types \p A, of \p MA, and \p B, of \p MB, are
/// one type, as two assemblies name it; a parameter of B's type (!0) is the
/// argument \p Arguments, of \p MA, give it.
bool sameType(const Metadata &MA, const SigType &A, const Metadata &MB,
              const SigType &B, llvm::ArrayRef<SigType> Arguments,
              unsigned Depth = 0) {
  if (Depth > limits::loader::kMaxCILSignatureDepth)
    return false;
  if (B.Kind == ElementType::Var && B.Number < Arguments.size())
    return sameType(MA, A, MA, Arguments[B.Number], {}, Depth + 1);
  if (A.Kind != B.Kind || A.Number != B.Number ||
      A.Args.size() != B.Args.size())
    return false;
  if ((A.Kind == ElementType::Class || A.Kind == ElementType::ValueType) &&
      rowTypeName(MA, A.Type) != rowTypeName(MB, B.Type))
    return false;
  for (size_t I = 0; I < A.Args.size(); ++I)
    if (!sameType(MA, A.Args[I], MB, B.Args[I], Arguments, Depth + 1))
      return false;
  return true;
}
} // namespace

const ObjectLayouts::ConstrainedCall &
ObjectLayouts::constrainedCall(uint32_t TypeToken, uint32_t MethodToken) const {
  auto [It, Added] = Constrained.try_emplace(std::pair(TypeToken, MethodToken));
  ConstrainedCall &C = It->second;
  if (!Added)
    return C;
  using Kind = ConstrainedCall::Kind;
  const auto Refuse = [&](std::string Why) -> const ConstrainedCall & {
    C.How = Kind::Refused;
    C.Why = std::move(Why);
    return C;
  };
  const auto Failed = [&](llvm::Error E) -> const ConstrainedCall & {
    return Refuse(llvm::toString(std::move(E)));
  };
  // The type the prefix names, of a generic type's instance the type it
  // instantiates.
  RowRef Type{Table(TypeToken >> 24), TypeToken & 0xFFFFFF};
  std::optional<bool> Value;
  // A generic type's instance's arguments, which its methods' signatures
  // name as its parameters (!0).
  std::vector<SigType> Arguments;
  if (Type.Of == Table::TypeSpec) {
    auto Blob = M.blob(M.cell(Table::TypeSpec, Type.Row, 0));
    if (!Blob)
      return Failed(Blob.takeError());
    auto Spec = parseTypeSpec(*Blob);
    if (!Spec)
      return Failed(Spec.takeError());
    if (Spec->Kind != ElementType::GenericInst || Spec->Args.empty())
      return Refuse("a constrained call on " + typeName(M, *Spec) +
                    " is not lowered yet");
    Value = isValueTypeSignature(*Spec);
    Type = Spec->Args.front().Type;
    Arguments.assign(Spec->Args.begin() + 1, Spec->Args.end());
  }
  if (Type.Of != Table::TypeDef && Type.Of != Table::TypeRef)
    return Refuse("a constrained call names no type");
  // The assembly that defines the type, and its row there.
  const Metadata *Defining = nullptr;
  uint32_t Row = 0;
  if (Type.Of == Table::TypeDef && Type.Row &&
      Type.Row <= M.rows(Table::TypeDef)) {
    Defining = &M;
    Row = Type.Row;
  } else if (Type.Of == Table::TypeRef && M.Referenced) {
    if (const auto Defined = M.Referenced->resolve(M, Type.Row)) {
      Defining = Defined->Assembly;
      Row = Defined->TypeDef;
    }
  }
  if (!Value)
    Value = isValueType(Type);
  if (!Value && Defining) {
    auto Base = Defining->decode(CodedIndex::TypeDefOrRef,
                                 Defining->cell(Table::TypeDef, Row, 3));
    if (!Base)
      return Failed(Base.takeError());
    const std::string Name = *Base ? rowTypeName(*Defining, *Base) : "";
    Value = Name == "System.ValueType" || Name == "System.Enum";
  }
  if (!Value)
    return Refuse("a constrained call on another assembly's type, which "
                  "its references do not give, is not lowered yet");
  // A reference type's pointer holds the object the method is called on.
  if (!*Value) {
    C.How = Kind::Reference;
    return C;
  }
  if (!Defining)
    return Refuse("a constrained call on another assembly's value type, "
                  "whose methods its references do not give, is not "
                  "lowered yet");
  // The method the call names, by its name and its parameters.
  const uint32_t Of = MethodToken >> 24, MethodRow = MethodToken & 0xFFFFFF;
  if (Of != uint32_t(Table::MemberRef) && Of != uint32_t(Table::MethodDef))
    return Refuse("a constrained call of a generic method's instance is not "
                  "lowered yet");
  auto Name = M.string(
      M.cell(Table(Of), MethodRow, Of == uint32_t(Table::MemberRef) ? 1 : 3));
  if (!Name)
    return Failed(Name.takeError());
  auto Called = calleeSignature(M, MethodToken);
  if (!Called)
    return Failed(Called.takeError());
  // The value type's own instance method of that name and those parameters,
  // or its explicit implementation (`System.IDisposable.Dispose`),
  // implements it; a method its type does not have is its base type's,
  // which the call makes on the value boxed.
  std::vector<uint32_t> Found;
  const auto [Begin, End] = Defining->ownedRange(Table::TypeDef, Row, 5);
  for (uint32_t R = Begin; R < End; ++R) {
    auto Method = Defining->string(Defining->cell(Table::MethodDef, R, 3));
    if (!Method)
      return Failed(Method.takeError());
    if (*Method != *Name && !Method->ends_with(("." + *Name).str()))
      continue;
    if (Defining->cell(Table::MethodDef, R, 2) & MethodStatic)
      continue;
    auto Blob = Defining->blob(Defining->cell(Table::MethodDef, R, 4));
    if (!Blob)
      return Failed(Blob.takeError());
    auto Sig = parseMethodSig(*Blob);
    if (!Sig)
      return Failed(Sig.takeError());
    if (Sig->Params.size() != Called->Params.size() ||
        !sameType(M, Called->Return, *Defining, Sig->Return, Arguments))
      continue;
    bool Same = true;
    for (size_t I = 0; Same && I < Sig->Params.size(); ++I)
      Same =
          sameType(M, Called->Params[I], *Defining, Sig->Params[I], Arguments);
    if (Same)
      Found.push_back(R);
  }
  if (Found.empty()) {
    // Only a method System.Object, System.ValueType or System.Enum defines
    // and the value type does not override is called on the value boxed
    // (III.2.1): any other the value type must implement, so a method not
    // found among its own is not guessed at, as a boxed copy would take a
    // change the method makes.
    const std::string Owner = Of == uint32_t(Table::MemberRef)
                                  ? memberRefOwnerName(M, MethodRow)
                                  : std::string();
    if (Owner != "System.Object" && Owner != "System.ValueType" &&
        Owner != "System.Enum")
      return Refuse("a constrained call of a method its value type does not "
                    "implement is not lowered yet");
    C.How = Kind::Boxed;
    return C;
  }
  if (Found.size() > 1)
    return Refuse("a constrained call whose value type implements the "
                  "method more than once is not lowered yet");
  if (Defining == &M) {
    C.How = Kind::Own;
    C.Method = Found.front();
    return C;
  }
  C.How = Kind::Implemented;
  C.Address = CILLayout::constrainedAddress(ConstrainedStandIns++);
  return C;
}

const ValueLayout &ObjectLayouts::valueLayout(const SigType &T) const {
  return valueLayout(M, T, {}, 0);
}

const ValueLayout &
ObjectLayouts::valueLayout(const Metadata &A, const SigType &T,
                           const std::vector<ValueLayout::Field> &Arguments,
                           unsigned Depth) const {
  const auto Refused = [&](std::string Key,
                           const std::string &Why) -> const ValueLayout & {
    std::unique_ptr<ValueLayout> &Made = Values[Key];
    if (!Made) {
      Made = std::make_unique<ValueLayout>();
      Made->Name = typeName(A, T);
      Made->Why = Why;
    }
    return *Made;
  };
  if (Depth > limits::loader::kMaxCILSignatureDepth)
    return Refused("?deep", "a value type nested too deep");
  // The type's definition, in its assembly, and the instance's arguments.
  RowRef Row = T.Kind == ElementType::GenericInst && !T.Args.empty()
                   ? T.Args.front().Type
                   : T.Type;
  const Metadata *Defining = &A;
  if (Row.Of == Table::TypeRef) {
    const auto Defined =
        A.Referenced ? A.Referenced->resolve(A, Row.Row) : std::nullopt;
    if (!Defined)
      return Refused("?ref " + typeName(A, T),
                     A.Referenced ? "another assembly's value type, which the "
                                    "references given do not define"
                                  : "another assembly's value type");
    if (A.Referenced->isReferenceAssembly(*Defined->Assembly))
      return Refused("?refasm " + typeName(A, T),
                     "a reference assembly's value type, which keeps no "
                     "private fields");
    Defining = Defined->Assembly;
    Row = RowRef{Table::TypeDef, Defined->TypeDef};
  }
  if (Row.Of != Table::TypeDef || !Row.Row ||
      Row.Row > Defining->rows(Table::TypeDef))
    return Refused("?row " + typeName(A, T), "a value type no row defines");
  const Metadata &D = *Defining;
  // What a field of type \p F of the definition is: its generic
  // parameters are the instance's arguments.
  std::vector<ValueLayout::Field> Instance;
  if (T.Kind == ElementType::GenericInst)
    for (size_t K = 1; K < T.Args.size(); ++K) {
      ValueLayout::Field Arg;
      const SigType &Type = T.Args[K];
      if (Type.Kind == ElementType::Var && Type.Number < Arguments.size())
        Arg = Arguments[Type.Number];
      else if (isValueTypeSignature(underlyingType(A, Type)))
        Arg.Value =
            &valueLayout(A, underlyingType(A, Type), Arguments, Depth + 1);
      else if (stackKind(underlyingType(A, Type)))
        Arg.Scalar = underlyingType(A, Type);
      else
        return Refused("?arg " + typeName(A, T),
                       "a generic argument of type " + typeName(A, Type));
      if (Arg.Value && !Arg.Value->Why.empty())
        return Refused("?arg " + typeName(A, T), Arg.Value->Why);
      if (!Arg.Value && (Arg.Scalar.Kind == ElementType::Class ||
                         Arg.Scalar.Kind == ElementType::String ||
                         Arg.Scalar.Kind == ElementType::SzArray ||
                         Arg.Scalar.Kind == ElementType::Array ||
                         Arg.Scalar.Kind == ElementType::GenericInst))
        Arg.Scalar = SigType{ElementType::Object};
      Instance.push_back(std::move(Arg));
    }
  std::string Key =
      llvm::utohexstr(uintptr_t(&D)) + "#" + llvm::utostr(Row.Row) + "<";
  for (const ValueLayout::Field &Arg : Instance)
    Key += (Arg.Value ? Arg.Value->Name
                      : "#" + llvm::utostr(unsigned(Arg.Scalar.Kind))) +
           ",";
  Key += ">";
  if (const auto It = Values.find(Key); It != Values.end() && It->second)
    return *It->second;
  auto Made = std::make_unique<ValueLayout>();
  ValueLayout &Layout = *Made;
  Layout.Name = typeName(A, T);
  const auto Done = [&]() -> const ValueLayout & {
    std::unique_ptr<ValueLayout> &Slot = Values[Key];
    Slot = std::move(Made);
    return *Slot;
  };
  constexpr uint32_t LayoutMask = 0x18, Explicit = 0x10;
  if ((D.cell(Table::TypeDef, Row.Row, 0) & LayoutMask) == Explicit) {
    Layout.Why = "a value type whose fields have explicit offsets";
    return Done();
  }
  // A packing or a size the type states (ClassLayout) lays it out another
  // way.
  for (uint32_t R = 1; R <= D.rows(Table::ClassLayout); ++R)
    if (D.cell(Table::ClassLayout, R, 2) == Row.Row &&
        (D.cell(Table::ClassLayout, R, 0) ||
         D.cell(Table::ClassLayout, R, 1))) {
      Layout.Why = "a value type of a stated packing or size";
      return Done();
    }
  // A generic definition used as itself has parameters nothing gives.
  if (T.Kind != ElementType::GenericInst)
    for (uint32_t R = 1; R <= D.rows(Table::GenericParam); ++R) {
      auto Owner = D.decode(CodedIndex::TypeOrMethodDef,
                            D.cell(Table::GenericParam, R, 2));
      if (!Owner) {
        llvm::consumeError(Owner.takeError());
        continue;
      }
      if (Owner->Of == Table::TypeDef && Owner->Row == Row.Row) {
        Layout.Why = "a generic value type without its arguments";
        return Done();
      }
    }
  Layout.Size = 0;
  constexpr uint32_t FieldStaticFlag = 0x0010;
  const auto [First, End] = D.ownedRange(Table::TypeDef, Row.Row, 4);
  for (uint32_t F = First; F < End; ++F) {
    if (D.cell(Table::Field, F, 0) & FieldStaticFlag)
      continue;
    auto Blob = D.blob(D.cell(Table::Field, F, 2));
    auto Name = D.string(D.cell(Table::Field, F, 1));
    if (!Blob || !Name) {
      llvm::consumeError(Blob.takeError());
      llvm::consumeError(Name.takeError());
      Layout.Why = "a field that does not read";
      return Done();
    }
    auto Type = parseFieldSig(*Blob);
    if (!Type) {
      Layout.Why = llvm::toString(Type.takeError());
      return Done();
    }
    ValueLayout::Field Field;
    const SigType Held = underlyingType(D, *Type);
    if (Held.Kind == ElementType::Var && Held.Number < Instance.size())
      Field = Instance[Held.Number];
    else if (isValueTypeSignature(Held))
      Field.Value = &valueLayout(D, Held, Instance, Depth + 1);
    else if (stackKind(Held))
      Field.Scalar = Held;
    else {
      Layout.Why = "a field of type " + typeName(D, *Type);
      return Done();
    }
    if (Field.Value && !Field.Value->Why.empty()) {
      Layout.Why =
          "a field of type " + Field.Value->Name + ", " + Field.Value->Why;
      return Done();
    }
    if (!Field.Value && *stackKind(Field.Scalar) == StackKind::Ref)
      Field.Scalar = SigType{ElementType::Object};
    const uint32_t Bytes =
        Field.Value ? Field.Value->Size : declaredBytes(Field.Scalar);
    const uint32_t Align = Field.Value ? Field.Value->Align : Bytes;
    Layout.Size = (Layout.Size + Align - 1) / Align * Align;
    Field.Offset = Layout.Size;
    Layout.Size += Bytes;
    Layout.Align = std::max(Layout.Align, Align);
    if (!Layout.Fields.emplace(Name->str(), std::move(Field)).second) {
      Layout.Why = "two fields of one name";
      return Done();
    }
  }
  Layout.Size = std::max<uint32_t>(1, (Layout.Size + Layout.Align - 1) /
                                          Layout.Align * Layout.Align);
  return Done();
}

std::optional<bool> ObjectLayouts::isValueType(RowRef Row) const {
  if (Row.Of == Table::TypeDef && Row.Row &&
      Row.Row <= M.rows(Table::TypeDef)) {
    auto Base =
        M.decode(CodedIndex::TypeDefOrRef, M.cell(Table::TypeDef, Row.Row, 3));
    if (!Base) {
      llvm::consumeError(Base.takeError());
      return std::nullopt;
    }
    const std::string Name = *Base ? rowTypeName(M, *Base) : "";
    return Name == "System.ValueType" || Name == "System.Enum";
  }
  if (!Tagged) {
    // Every signature of the assembly, each type in it tagged as a class
    // or a value type.
    Tagged.emplace();
    std::function<void(const SigType &, unsigned)> Walk = [&](const SigType &T,
                                                              unsigned Depth) {
      if (Depth > limits::loader::kMaxCILSignatureDepth)
        return;
      if ((T.Kind == ElementType::Class || T.Kind == ElementType::ValueType) &&
          T.Type)
        Tagged->emplace(std::pair(static_cast<uint8_t>(T.Type.Of), T.Type.Row),
                        T.Kind == ElementType::ValueType);
      for (const SigType &Arg : T.Args)
        Walk(Arg, Depth + 1);
    };
    const auto Blob = [&](uint32_t Index) -> llvm::ArrayRef<uint8_t> {
      auto Bytes = M.blob(Index);
      if (!Bytes) {
        llvm::consumeError(Bytes.takeError());
        return {};
      }
      return *Bytes;
    };
    const auto Method = [&](llvm::ArrayRef<uint8_t> Bytes) {
      auto Sig = parseMethodSig(Bytes);
      if (!Sig) {
        llvm::consumeError(Sig.takeError());
        return;
      }
      Walk(Sig->Return, 0);
      for (const SigType &P : Sig->Params)
        Walk(P, 0);
    };
    const auto Field = [&](llvm::ArrayRef<uint8_t> Bytes) {
      auto Type = parseFieldSig(Bytes);
      if (!Type) {
        llvm::consumeError(Type.takeError());
        return;
      }
      Walk(*Type, 0);
    };
    for (uint32_t R = 1; R <= M.rows(Table::MethodDef); ++R)
      Method(Blob(M.cell(Table::MethodDef, R, 4)));
    for (uint32_t R = 1; R <= M.rows(Table::Field); ++R)
      Field(Blob(M.cell(Table::Field, R, 2)));
    for (uint32_t R = 1; R <= M.rows(Table::MemberRef); ++R) {
      const auto Bytes = Blob(M.cell(Table::MemberRef, R, 2));
      if (!Bytes.empty() && Bytes[0] == 0x06)
        Field(Bytes);
      else
        Method(Bytes);
    }
    for (uint32_t R = 1; R <= M.rows(Table::StandAloneSig); ++R) {
      const auto Bytes = Blob(M.cell(Table::StandAloneSig, R, 0));
      if (Bytes.empty() || Bytes[0] != 0x07)
        continue;
      auto Locals = parseLocalsSig(Bytes);
      if (!Locals) {
        llvm::consumeError(Locals.takeError());
        continue;
      }
      for (const SigType &T : *Locals)
        Walk(T, 0);
    }
    for (uint32_t R = 1; R <= M.rows(Table::TypeSpec); ++R) {
      auto Spec = parseTypeSpec(Blob(M.cell(Table::TypeSpec, R, 0)));
      if (!Spec) {
        llvm::consumeError(Spec.takeError());
        continue;
      }
      Walk(*Spec, 0);
    }
  }
  const auto It =
      Tagged->find(std::pair(static_cast<uint8_t>(Row.Of), Row.Row));
  if (It == Tagged->end())
    return std::nullopt;
  return It->second;
}

const ObjectLayout &ObjectLayouts::compute(uint32_t TypeDef,
                                           unsigned Depth) const {
  if (const auto It = Layouts.find(TypeDef); It != Layouts.end())
    return It->second;
  ObjectLayout Layout;
  const auto Done = [&]() -> const ObjectLayout & {
    return Layouts.insert_or_assign(TypeDef, std::move(Layout)).first->second;
  };
  if (!TypeDef || TypeDef > M.rows(Table::TypeDef)) {
    Layout.Why = "a type the assembly does not define";
    return Done();
  }
  // A class chain deeper than signatures nest is no assembly's.
  if (Depth > limits::loader::kMaxCILSignatureDepth) {
    Layout.Why = "whose base classes nest too deep";
    return Done();
  }
  constexpr uint32_t LayoutMask = 0x18, Explicit = 0x10;
  if ((M.cell(Table::TypeDef, TypeDef, 0) & LayoutMask) == Explicit) {
    Layout.Why = "whose fields have explicit offsets, is not lowered yet";
    return Done();
  }
  // The base class's fields first: none for System.Object or an interface;
  // a value type's are its own (II.13), which the lowering does not read
  // yet; another assembly's class's are that assembly's.
  auto Base =
      M.decode(CodedIndex::TypeDefOrRef, M.cell(Table::TypeDef, TypeDef, 3));
  if (!Base) {
    Layout.Why = llvm::toString(Base.takeError());
    return Done();
  }
  if (*Base) {
    const std::string Name = rowTypeName(M, *Base);
    if (Name == "System.ValueType" || Name == "System.Enum") {
      Layout.Why = "a value type, is not lowered yet";
      return Done();
    }
    if (Base->Of == Table::TypeDef) {
      const ObjectLayout &Inner = compute(Base->Row, Depth + 1);
      if (!Inner.Why.empty()) {
        Layout.Why =
            "whose base class " + Name + " has no layout: " + Inner.Why;
        return Done();
      }
      Layout.Size = Inner.Size;
      Layout.Align = Inner.Align;
      Layout.Whole = Inner.Whole;
      Layout.Offsets = Inner.Offsets;
      Layout.Unplaced = Inner.Unplaced;
    } else if (Name != "System.Object") {
      // Another assembly's class: its fields come first, in the size its
      // assembly lays them out in, where the caller gave it and it is the
      // assembly itself, not a reference assembly, whose types keep only
      // their public members; else in a size the C does not know.
      const auto Defined = M.Referenced && Base->Of == Table::TypeRef
                               ? M.Referenced->resolve(M, Base->Row)
                               : std::nullopt;
      if (Defined && !M.Referenced->isReferenceAssembly(*Defined->Assembly)) {
        const ObjectLayout &Inner =
            of(*Defined->Assembly).compute(Defined->TypeDef, Depth + 1);
        if (!Inner.Why.empty()) {
          Layout.Why =
              "whose base class " + Name + " has no layout: " + Inner.Why;
          return Done();
        }
        Layout.Size = Inner.Size;
        Layout.Align = Inner.Align;
        Layout.Whole = Inner.Whole;
      } else {
        Layout.Whole = false;
      }
    }
  }
  // A field after fields of a size the C does not know has no offset the C
  // knows either.
  const std::string After =
      Layout.Whole ? std::string()
                   : "a field after its base class's, whose size the C does "
                     "not know, is not lowered yet";
  constexpr uint32_t FieldStaticFlag = 0x0010;
  std::vector<uint32_t> Unknown;
  const auto [First, End] = M.ownedRange(Table::TypeDef, TypeDef, 4);
  for (uint32_t Field = First; Field < End; ++Field) {
    if (M.cell(Table::Field, Field, 0) & FieldStaticFlag)
      continue;
    auto Blob = M.blob(M.cell(Table::Field, Field, 2));
    if (!Blob) {
      Layout.Why = llvm::toString(Blob.takeError());
      return Done();
    }
    auto Type = parseFieldSig(*Blob);
    if (!Type) {
      Layout.Why = llvm::toString(Type.takeError());
      return Done();
    }
    const SigType Held = underlyingType(M, *Type);
    if (!After.empty()) {
      Layout.Unplaced.emplace(Field, After);
      continue;
    }
    // A field of a value type holds its value, as wide as its layout.
    const ValueLayout *Value = !stackKind(Held) && isValueTypeSignature(Held)
                                   ? &valueLayout(Held)
                                   : nullptr;
    if (!stackKind(Held) && (!Value || !Value->Why.empty())) {
      Unknown.push_back(Field);
      Layout.Unplaced.emplace(Field, "a field of type " + typeName(M, *Type) +
                                         ", whose size the C does not know, "
                                         "is not lowered yet");
      continue;
    }
    const uint32_t Bytes = Value ? Value->Size : declaredBytes(Held);
    const uint32_t Align = Value ? Value->Align : Bytes;
    Layout.Size = (Layout.Size + Align - 1) & ~(Align - 1);
    Layout.Offsets.emplace(Field, Layout.Size);
    Layout.Size += Bytes;
    Layout.Align = std::max(Layout.Align, Align);
  }
  Layout.Size = (Layout.Size + Layout.Align - 1) & ~(Layout.Align - 1);
  // The fields of a size the C does not know follow the rest, so that the
  // others keep their offsets; nothing after them has one.
  if (!Unknown.empty())
    Layout.Whole = false;
  return Done();
}

llvm::Expected<SourceFunctionTypeHint> carrierSignature(const Metadata &M,
                                                        const MethodSig &Sig) {
  auto Carried = carrierOf(M, Sig);
  if (!Carried)
    return Carried.takeError();
  SourceFunctionTypeHint ABI;
  ABI.Origin = SourceFunctionTypeHint::OriginKind::ExplicitSource;
  ABI.Architecture = Arch::AArch64;
  ABI.HasExplicitABI = true;
  ABI.ReturnType = Carried->ResultType ? sourceType(*Carried->ResultType)
                                       : NdType::makeVoid();
  if (Carried->Result)
    ABI.ReturnLocation = *Carried->Result;
  // A value type's result is written to the storage whose address comes
  // first.
  if (Carried->ResultAddress) {
    SourceParameterTypeHint P;
    P.Name = "result";
    P.Type = NdType::makePtr(NdType::makeVoid());
    P.Location = *Carried->ResultAddress;
    ABI.Parameters.push_back(std::move(P));
  }
  const bool HasThis = Sig.HasThis && !Sig.ExplicitThis;
  for (size_t K = 0; K < Carried->Params.size(); ++K) {
    SourceParameterTypeHint P;
    if (HasThis && K == 0) {
      P.Name = "this";
      P.Type = NdType::makePtr(NdType::makeVoid());
    } else {
      P.Name = "a" + std::to_string(K - (HasThis ? 1 : 0));
      P.Type = sourceType(Carried->ParamTypes[K]);
    }
    P.Location = Carried->Params[K];
    ABI.Parameters.push_back(std::move(P));
  }
  return std::move(ABI);
}

llvm::Expected<LowFunc> lowerMethod(const Metadata &M, const MethodCode &Code,
                                    const ObjectLayouts *Layouts) {
  if (!Code.Clauses.empty())
    return failure("method " + llvm::Twine(Code.Method) +
                   ": exception handling clauses are not lowered yet");
  if (Code.CodeSize > CILLayout::MaxCodeBytes)
    return failure("method " + llvm::Twine(Code.Method) + " holds " +
                   llvm::Twine(Code.CodeSize) + " bytes of code, more than " +
                   llvm::Twine(CILLayout::MaxCodeBytes) +
                   " the layout keeps apart");
  auto Carried = carrierOf(M, Code.Signature);
  if (!Carried)
    return failure("method " + llvm::Twine(Code.Method) + ": " +
                   llvm::toString(Carried.takeError()));
  std::optional<ObjectLayouts> Own;
  if (!Layouts)
    Layouts = &Own.emplace(M);
  Lowering L(M, Code, std::move(*Carried), *Layouts);
  return L.run();
}

} // namespace neverd::cil

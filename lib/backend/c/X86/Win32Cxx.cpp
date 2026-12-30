//===- Win32Cxx.cpp - Closed registration-chain C++ functions -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Recover a structured body only when all reachable paths close over the
/// parent frame. A funclet RET transfers to the address in EAX, whereas
/// a parent RET must restore the registration chain and all saved registers.
/// No value is provided for an unknown register or uninitialized stack slot.
//===----------------------------------------------------------------------===//

#include "Win32Cxx.h"

#include "Win32CxxFrame.h"

#include "neverd/backend/Limits.h"
#include "neverd/loader/COFF/COFFReferenceThrow.h"
#include "neverd/loader/COFF/COFFRegistrationEH.h"
#include "neverd/loader/COFF/MsvcCxxStates.h"
#include "neverd/loader/COFF/RuntimeProviders.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"

#include <algorithm>
#include <capstone/capstone.h>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace neverd::c_stub {
namespace {
using namespace win32_cxx;
namespace bounds = ::neverd::limits::backend;

struct Value {
  enum Kind {
    Unknown,
    Number,
    Pointer,
    Scalar,
    Index,
    Byte,
    Reference,
    VPtr,
    Outgoing
  };
  Kind K = Unknown;
  int32_t N = 0;
  std::string Text;

  bool scalar() const { return K == Number || K == Scalar || K == Index; }
  static Value number(uint32_t N) {
    return {Number, int32_t(N), std::to_string(N) + "u"};
  }
};

struct ActiveCatch {
  int Floor;
  // A rethrow can reach only the next handler of the same object. Zero
  // means that no unchanged enclosing handler has been proved.
  unsigned RethrowTarget;
};

struct State {
  std::map<unsigned, Value> Reg;
  std::map<int, Value> Slots;
  std::vector<Value> Pushed;
  std::vector<ActiveCatch> Catches;
  int Level = -1;
  int Buffer = 0;
  int Size = 0;
  bool ZeroVector = false;
  std::optional<bool> Zero;
  std::string Compared;

  void clobber() {
    Reg.erase(X86_REG_EAX);
    Reg.erase(X86_REG_ECX);
    Reg.erase(X86_REG_EDX);
    Compared.clear();
    Zero.reset();
    ZeroVector = false;
  }

  bool overlapsBuffer(int At) const {
    return Size && At < Buffer + Size && Buffer < At + 4;
  }
};

struct Thrown {
  va_t Object = 0;
  va_t Base = 0;
  std::string Argument;
};

static std::string typeName(va_t Address) {
  return "eh_type_" + llvm::utohexstr(Address);
}

struct BodyText {
  std::string Text;
  unsigned Indent = 1;
  bool Enabled = true;

  void line(const std::string &S) {
    if (!Enabled)
      return;
    Text.append(4 * Indent, ' ');
    Text += S + "\n";
  }
  void open(const std::string &S) {
    line(S);
    ++Indent;
  }
  void close() {
    --Indent;
    line("}");
  }
  void next(const std::string &S) {
    --Indent;
    open("} " + S + " {");
  }
};

class Projection {
  const BinaryImage &Image;
  const ExceptionFunction &Function;
  const CxxExceptionInfo &EH;
  const Frame Layout;
  const csh Decoder;
  cs_insn *Insn;
  unsigned Work = 0;
  BodyText Cxx, Plain;
  unsigned NextLabel = 0;
  std::set<unsigned> Rethrows;
  std::set<va_t> Seen;
  std::set<int> Actions;
  std::map<va_t, va_t> Types;
  Win32CxxBody Result;
  bool NeedsCleanup = false;

public:
  Projection(const BinaryImage &Image, const ExceptionFunction &Function,
             Frame Layout, csh Decoder, cs_insn *Insn)
      : Image(Image), Function(Function), EH(*Function.Cxx), Layout(Layout),
        Decoder(Decoder), Insn(Insn) {}

  std::optional<Win32CxxBody> run(unsigned Arguments, Win32CxxSyntax Syntax);

private:
  void line(const std::string &S) {
    Cxx.line(S);
    Plain.line(S);
  }
  bool bind(va_t Address);
  bool setSlot(State &S, int At, Value V);
  Value read(const State &S, const cs_x86_op &Op);
  bool assign(State &S, const cs_x86_op &To, Value V);
  bool indexedBuffer(State &S, const cs_x86_op &To);
  bool instruction(State &S, unsigned Op, const cs_x86 &X);
  bool call(State &S, va_t Target);
  bool transfer(State S, va_t PC, unsigned Depth);
  bool dispatch(State S, unsigned Depth);
  bool loadThrow(const State &S, Thrown &T);
  bool finish(const State &S, Code C);
  bool recordType(va_t Type, va_t Base);
};

bool Projection::bind(va_t Address) {
  const auto *Owner = Image.getSegmentFor(Address);
  if (!Address || (Address & 3) || Address == Layout.Cookie ||
      Address < Image.Base || !Owner || !Owner->isReadable() ||
      !Owner->isWritable() || Owner->isExecutable() ||
      Owner->ReadOnlyAfterRelocations ||
      Address - Owner->VA + 4 > Owner->Size || Image.findImportAt(Address) ||
      (Result.Word && Result.Word != Address))
    return false;
  Result.Word = Address;
  return true;
}

bool Projection::setSlot(State &S, int At, Value V) {
  if ((At % 4) || (!Layout.local(At, 4) && !(At == 8 && S.Slots.count(8))) ||
      S.overlapsBuffer(At) || V.K == Value::Unknown)
    return false;
  // Scalarized byte addresses remain live across a throw. A partial
  // overlap must not leave an earlier byte readable as a separate object.
  auto B = S.Slots.lower_bound(At);
  if (B != S.Slots.end() && B->first < At + 4 &&
      (B->first != At || B->second.K == Value::Byte))
    return false;
  if (!S.Catches.empty())
    S.Catches.back().RethrowTarget = 0;
  S.Slots[At] = std::move(V);
  return true;
}

static bool general(unsigned Reg) {
  return Reg == X86_REG_EAX || Reg == X86_REG_ECX || Reg == X86_REG_EDX ||
         Reg == X86_REG_ESI;
}

static bool frameOperand(const cs_x86_op &Op) {
  return Op.type == X86_OP_MEM && !Op.mem.segment &&
         Op.mem.base == X86_REG_EBP && !Op.mem.index &&
         Op.mem.disp >= INT8_MIN && Op.mem.disp <= INT8_MAX;
}

static Value reg(const State &S, unsigned Reg) {
  auto It = S.Reg.find(Reg);
  return It == S.Reg.end() ? Value{} : It->second;
}

static Value slot(const State &S, int At) {
  auto It = S.Slots.find(At);
  return It == S.Slots.end() ? Value{} : It->second;
}

static std::string byteAccess(const State &S, const cs_x86_op &Op) {
  if (Op.type != X86_OP_MEM || Op.size != 1 || Op.mem.segment ||
      Op.mem.base != X86_REG_EBP)
    return {};
  if (!Op.mem.index && Op.mem.disp >= INT8_MIN && Op.mem.disp < 0) {
    auto V = slot(S, Op.mem.disp);
    return V.K == Value::Byte ? V.Text : "";
  }
  auto Idx = reg(S, Op.mem.index);
  if (Op.mem.scale != 1 || Idx.K != Value::Index || Idx.N < 0 ||
      Idx.N >= S.Size || Op.mem.disp != S.Buffer)
    return {};
  return "eh_buffer[" + Idx.Text + "]";
}

Value Projection::read(const State &S, const cs_x86_op &Op) {
  if (Op.type == X86_OP_IMM)
    return Value::number(Op.imm);
  if (Op.type == X86_OP_REG) {
    const bool Low = Op.reg == X86_REG_AL || Op.reg == X86_REG_CL;
    auto V = reg(S, Op.reg == X86_REG_AL   ? X86_REG_EAX
                    : Op.reg == X86_REG_CL ? X86_REG_ECX
                                           : Op.reg);
    if (V.K == Value::Outgoing)
      return {};
    if (Op.reg == X86_REG_AL && V.K == Value::Scalar && V.N == 1)
      return {Value::Byte, 0, V.Text};
    if ((general(Op.reg) && Op.size == 4 && V.K != Value::Byte) ||
        (Low && V.K == Value::Byte))
      return V;
    return {};
  }
  if (Op.type != X86_OP_MEM || Op.mem.segment)
    return {};
  if (auto B = byteAccess(S, Op); !B.empty())
    return {Value::Byte, 0, B};
  if (Op.size != 4 || Op.mem.index)
    return {};
  if (frameOperand(Op))
    return slot(S, Op.mem.disp);
  const auto Ref = reg(S, Op.mem.base);
  if (Ref.K == Value::Reference && Op.mem.disp == Ref.N)
    return {Value::Scalar, 0, Ref.Text + ".value"};
  return {};
}

// Clang may zero each part of an inline byte array using vector stores.
// Establish exactly the bytes the masked index can reach, only when every
// word is already known to be zero. No later scalar access may alias it.
bool Projection::indexedBuffer(State &S, const cs_x86_op &To) {
  const auto Idx = reg(S, To.mem.index);
  if (S.Size || !S.Catches.empty() || To.mem.base != X86_REG_EBP ||
      To.mem.scale != 1 || Idx.K != Value::Index || Idx.N < 0 ||
      Idx.N >= INT8_MAX || (Idx.N & (Idx.N + 1)) || (Idx.N + 1) % 4 ||
      To.mem.disp < INT8_MIN || To.mem.disp >= 0 || To.mem.disp % 4 ||
      !Layout.local(To.mem.disp, Idx.N + 1))
    return false;
  const int Begin = To.mem.disp;
  const int Size = Idx.N + 1;
  for (int I = 0; I < Size; I += 4) {
    auto V = slot(S, Begin + I);
    if (V.K != Value::Number || V.N)
      return false;
  }
  for (int I = 0; I < Size; I += 4)
    S.Slots.erase(Begin + I);
  S.Buffer = Begin;
  S.Size = Size;
  line("volatile uint8_t eh_buffer[" + std::to_string(Size) + "] = {0};");
  return true;
}

bool Projection::assign(State &S, const cs_x86_op &To, Value V) {
  if (V.K == Value::Unknown)
    return false;
  if (To.type == X86_OP_REG) {
    if ((To.reg == X86_REG_AL || To.reg == X86_REG_CL) && V.K == Value::Byte)
      S.Reg[To.reg == X86_REG_AL ? X86_REG_EAX : X86_REG_ECX] = std::move(V);
    else if (general(To.reg) && To.size == 4 && V.K != Value::Byte)
      S.Reg[To.reg] = std::move(V);
    else
      return false;
    return true;
  }
  if (To.type != X86_OP_MEM || To.mem.segment)
    return false;
  // A thiscall writes its argument at ESP. A throw fills both words, in
  // either order. Store them in push order, with missing words unknown.
  if (Layout.Outgoing && !To.mem.index &&
      (To.mem.base == X86_REG_ESP ||
       reg(S, To.mem.base).K == Value::Outgoing)) {
    if (To.size != 4 || To.mem.disp < 0 || To.mem.disp % 4 ||
        To.mem.disp >= Layout.Outgoing ||
        (!V.scalar() && V.K != Value::Pointer))
      return false;
    const size_t I = To.mem.disp / 4;
    if (I >= S.Pushed.size())
      S.Pushed.insert(S.Pushed.begin(), I + 1 - S.Pushed.size(), Value{});
    S.Pushed[S.Pushed.size() - 1 - I] = std::move(V);
    return true;
  }
  if (!To.mem.base && !To.mem.index && To.size == 4 && V.scalar() &&
      bind(uint32_t(To.mem.disp))) {
    line("*eh_word = " + V.Text + ";");
    return true;
  }
  if (To.size == 1 && To.mem.index && V.K == Value::Number) {
    if (!S.Size && !indexedBuffer(S, To))
      return false;
    auto Byte = byteAccess(S, To);
    if (Byte.empty())
      return false;
    line(Byte + " = " + std::to_string(uint8_t(V.N)) + ";");
    return true;
  }
  if (!frameOperand(To))
    return false;
  const int At = To.mem.disp;
  if (At == *Function.Registration->TryLevelOffset) {
    if (V.K != Value::Number || V.N < -1 || V.N >= int(EH.MaxState) ||
        (To.size != 4 && !(To.size == 1 && S.Level >= 0 && V.N >= 0)))
      return false;
    S.Level = V.N;
    return true;
  }
  if (To.size == 1 && Layout.local(At, 1) && V.K == Value::Number &&
      !S.overlapsBuffer(At)) {
    // A split, address-independent byte of a scalarized volatile array.
    if (!S.Catches.empty())
      S.Catches.back().RethrowTarget = 0;
    auto &Cell = S.Slots[At];
    const auto Name = "eh_byte_" + std::to_string(-At);
    if (Cell.K == Value::Unknown) {
      if (slot(S, At & ~3).K != Value::Unknown)
        return false;
      line("volatile uint8_t " + Name + " = " + std::to_string(uint8_t(V.N)) +
           ";");
      Cell = {Value::Byte, 0, Name};
    } else if (Cell.K == Value::Byte)
      line(Name + " = " + std::to_string(uint8_t(V.N)) + ";");
    else
      return false;
    return true;
  }
  if (To.size == 2 && V.K == Value::Number && !V.N && Layout.local(At, 2) &&
      !(At % 4) && !S.overlapsBuffer(At) && !S.Slots.count(At)) {
    const auto B = S.Slots.lower_bound(At);
    if (B != S.Slots.end() && B->first < At + 4)
      return false;
    S.Slots[At] = {};
    return true;
  }
  return To.size == 4 &&
         (V.scalar() ||
          (Layout.Outgoing && V.K == Value::Pointer && Layout.local(At, 4))) &&
         setSlot(S, At, std::move(V));
}

bool Projection::instruction(State &S, unsigned Op, const cs_x86 &X) {
  const auto &A = X.operands[0];
  const auto &B = X.operands[1];
  if (Op == X86_INS_PUSH && X.op_count == 1 && A.size == 4 &&
      !Layout.Outgoing) {
    auto V = read(S, A);
    if (!V.scalar() && V.K != Value::Pointer)
      return false;
    S.Pushed.push_back(std::move(V));
    return true;
  }
  if (X.op_count != 2)
    return false;
  if (Layout.Outgoing && Op == X86_INS_MOV && A.type == X86_OP_REG &&
      A.reg == X86_REG_EAX && B.type == X86_OP_REG && B.reg == X86_REG_ESP) {
    S.Reg[A.reg] = {Value::Outgoing, 0, {}};
    return true;
  }
  if (Op == X86_INS_XORPS && A.type == X86_OP_REG && B.type == X86_OP_REG &&
      A.reg == X86_REG_XMM0 && B.reg == A.reg) {
    S.ZeroVector = true;
    return true;
  }
  if (((Op == X86_INS_MOVUPS && A.size == 16) ||
       (Op == X86_INS_MOVSD && A.size == 8)) &&
      S.ZeroVector && B.type == X86_OP_REG && B.reg == X86_REG_XMM0 &&
      frameOperand(A) && !(A.mem.disp % 4) &&
      Layout.local(A.mem.disp, A.size)) {
    for (int I = 0; I < A.size; I += 4)
      if (!setSlot(S, A.mem.disp + I, Value::number(0)))
        return false;
    return true;
  }
  if (Op == X86_INS_LEA && A.type == X86_OP_REG && frameOperand(B) &&
      Layout.local(B.mem.disp, 4))
    return assign(S, A, {Value::Pointer, int32_t(B.mem.disp), {}});
  if (Op == X86_INS_MOV && frameOperand(A) && A.size == 4 &&
      A.mem.disp == *Function.Registration->RegistrationOffset - 4 &&
      B.type == X86_OP_REG && B.reg == X86_REG_ESP && !S.Catches.empty() &&
      S.Pushed.empty())
    return true;
  auto R = read(S, B);
  if ((Op == X86_INS_MOV || Op == X86_INS_MOVZX) && B.type == X86_OP_MEM &&
      R.K == Value::Byte) {
    const auto Name = "eh_read_" + std::to_string(Work);
    line("const uint8_t " + Name + " = " + R.Text + ";");
    R.Text = Name;
  }
  if (Op == X86_INS_MOV)
    return assign(S, A, std::move(R));
  if (Op == X86_INS_MOVZX && R.K == Value::Byte && A.size == 4)
    return assign(S, A, {Value::Scalar, 1, R.Text});
  auto L = read(S, A);
  S.Zero.reset();
  if (Op == X86_INS_TEST && A.type == X86_OP_REG && B.type == X86_OP_REG &&
      A.reg == B.reg && A.size == 4 && L.K == Value::Number) {
    S.Compared.clear();
    S.Zero = L.N == 0;
    return true;
  }
  if (Op == X86_INS_CMP && A.size == 4 && L.scalar() && R.scalar()) {
    S.Compared = L.Text + " == " + R.Text;
    return true;
  }
  S.Compared.clear();
  if (Op == X86_INS_ADD && A.type == X86_OP_REG && A.reg == X86_REG_ESP &&
      R.K == Value::Number && R.N == 12 && S.Pushed.size() == 3 &&
      S.Pushed.back().K == Value::Unknown) {
    S.Pushed.clear();
    return true;
  }
  if (!L.scalar() || !R.scalar() || A.size != 4 || B.size != 4 ||
      L.Text.size() + R.Text.size() > bounds::kMaxWin32CxxSourceExpressionBytes)
    return false;
  if (Op == X86_INS_AND && R.K == Value::Number)
    return assign(S, A,
                  {Value::Index, R.N, "(" + L.Text + " & " + R.Text + ")"});
  if (Op == X86_INS_ADD)
    return assign(S, A,
                  {Value::Scalar, 0, "(" + L.Text + " + " + R.Text + ")"});
  return false;
}

static bool runtimeCall(Code C, bool Throw) {
  if (!C.take({0xff, 0x25}))
    return false;
  const auto Slot = C.word();
  const auto *Import = C.Image.findImportAt(Slot);
  if (!Slot || !Import || Import->IATAddr != Slot || Import->IsDelayImport)
    return false;
  if (Throw)
    return Import->Name == "_CxxThrowException" &&
           coff_loader::isX86CxxExceptionProvider(Import->Module);
  return Import->Name == "memset" &&
         coff_loader::isX86MemoryCleanupProvider(Import->Module);
}

bool Projection::call(State &S, va_t Target) {
  auto &Args = S.Pushed;
  const auto This = reg(S, X86_REG_ECX);
  const auto Second = reg(S, X86_REG_EDX);
  S.clobber();
  if (runtimeCall({Image, Target}, false)) {
    if (Args.size() != 3 || Args[0].K != Value::Number ||
        Args[1].K != Value::Number || Args[1].N ||
        Args[2].K != Value::Pointer || S.Size ||
        !Layout.local(Args[2].N, Args[0].N))
      return false;
    S.Buffer = Args[2].N;
    S.Size = Args[0].N;
    for (const auto &Slot : S.Slots)
      if (S.overlapsBuffer(Slot.first))
        return false;
    line("volatile uint8_t eh_buffer[" + std::to_string(S.Size) + "] = {0};");
    Args.back() = {};
    return true;
  }
  if (This.K != Value::Pointer)
    return false;
  if (auto K = constructor({Image, Target})) {
    if (Args.size() != unsigned(K->Argument == Constructor::Stack))
      return false;
    auto V = K->Argument == Constructor::Stack ? Args.back()
             : K->Argument == Constructor::EDX ? Second
                                               : Value::number(K->Value);
    if (!V.scalar())
      return false;
    Args.clear();
    int At = This.N;
    if (K->Shape == Constructor::WithBase) {
      if (!setSlot(S, At, {Value::VPtr, 0, {}}))
        return false;
      At += 4;
    }
    if (!setSlot(S, At, std::move(V)))
      return false;
    S.Reg[X86_REG_EAX] = This;
    if (K->PreservesECX)
      S.Reg[X86_REG_ECX] = This;
    return true;
  }
  auto Delta = slot(S, This.N);
  if (!Args.empty() || !Delta.scalar() || !bind(incrementWord({Image, Target})))
    return false;
  line("*eh_word = *eh_word + " + Delta.Text + ";");
  return true;
}

bool Projection::recordType(va_t Type, va_t Base) {
  const auto [It, Added] = Types.emplace(Type, Base);
  return Added || It->second == Base;
}

bool Projection::loadThrow(const State &S, Thrown &T) {
  if (S.Pushed.size() != 2 || S.Pushed[0].K != Value::Number ||
      S.Pushed[1].K != Value::Pointer)
    return false;
  const va_t Address = uint32_t(S.Pushed[0].N);
  const int At = S.Pushed[1].N;
  Value V = slot(S, At);
  if (auto Info =
          coff_loader::getCheckedX86SimpleCxxThrowInfo(Image, Address)) {
    if (Info->ObjectSize != 4 || Info->Attributes)
      return false;
    T.Object = Info->TypeDescriptorVA;
  } else {
    auto Pair = coff_loader::getCheckedX86BaseReferenceThrow(Image, Address);
    if (!Pair || Pair->Size != 8 || V.K != Value::VPtr ||
        !emptyDestructor({Image, Pair->Destructor}) ||
        !recordType(Pair->BaseType, 0))
      return false;
    T.Base = Pair->BaseType;
    T.Object = Pair->ObjectType;
    V = slot(S, At + 4);
  }
  if (!V.scalar() || !recordType(T.Object, T.Base))
    return false;
  T.Argument = V.Text;
  return true;
}

bool Projection::dispatch(State S, unsigned Depth) {
  if (S.Pushed.size() != 2 || S.Level < 0)
    return false;
  const int Floor = S.Catches.empty() ? 0 : S.Catches.back().Floor;
  if (std::all_of(S.Pushed.begin(), S.Pushed.end(), [](const Value &V) {
        return V.K == Value::Number && !V.N;
      })) {
    if (S.Catches.empty() || !S.Catches.back().RethrowTarget ||
        S.Level != Floor)
      return false;
    Cxx.line("throw;");
    const unsigned Target = S.Catches.back().RethrowTarget;
    if (Plain.Enabled) {
      Rethrows.insert(Target);
      Plain.line("goto eh_rethrow_" + std::to_string(Target) + ";");
    }
    return true;
  }

  Thrown T;
  if (!loadThrow(S, T))
    return false;
  S.Pushed.clear();
  S.Reg.clear();
  S.clobber();
  // Table order is innermost first. The enclosing catch remains active
  // while a nested handler runs; it must not catch its own rethrow.
  std::vector<const CxxTryBlock *> Tries;
  for (const auto &Try : EH.TryBlocks) {
    if (!coff_loader::msvcCxxTryMeets(Try, S.Level, Floor))
      continue;
    if (Try.Handlers.size() != 1 ||
        (!Tries.empty() && (Try.TryLow >= Tries.back()->TryLow ||
                            Try.TryHigh < Tries.back()->CatchHigh)))
      return false;
    const auto &H = Try.Handlers.front();
    const bool Any = !H.TypeDescriptorVA;
    if (Any ? H.Adjectives != 0x40 || H.CatchObjectOffset
            : ((H.Adjectives & ~1u) != 8 ||
               H.TypeDescriptorVA != (T.Base ? T.Base : T.Object)))
      return false;
    Tries.push_back(&Try);
  }
  if (Tries.empty() || Depth + Tries.size() > bounds::kMaxWin32CxxSourceDepth)
    return false;
  for (size_t I = 0; I < Tries.size(); ++I)
    Cxx.open("try {");
  // The checked object has exactly one readable scalar. Capture it once,
  // before the first unwind. Every accepted reference reads this same
  // payload, including a reference to the checked base subobject.
  const auto Payload = "eh_thrown_" + std::to_string(Work);
  if (llvm::any_of(Tries, [](const auto *Try) {
        return Try->Handlers.front().CatchObjectOffset != 0;
      }))
    Plain.line("const uint32_t " + Payload + " = " + T.Argument + ";");
  unsigned NextCatch = 0;
  int StateIndex = S.Level;
  for (unsigned I = 0; I < Tries.size(); ++I) {
    const auto &Try = *Tries[I];
    const auto &H = Try.Handlers.front();
    // Build destructors in reverse unwind order. At an enclosing handler
    // only exceptional entry runs these actions: its successful inner
    // continuation already contains the ordinary destructor calls.
    std::vector<std::pair<int, std::string>> Deltas;
    while (StateIndex > Try.TryLow) {
      const auto &Action = EH.UnwindMap[StateIndex];
      if (Action.ActionVA) {
        auto C = cleanup({Image, Action.ActionVA}, Layout);
        if (!C || !bind(C->Word))
          return false;
        auto V = slot(S, C->Slot);
        if (!V.scalar())
          return false;
        Deltas.emplace_back(StateIndex, V.Text);
        Actions.insert(StateIndex);
      }
      StateIndex = Action.ToState;
    }
    if (StateIndex != Try.TryLow || EH.UnwindMap[StateIndex].ActionVA)
      return false;
    StateIndex = EH.UnwindMap[StateIndex].ToState;
    if (!I) {
      for (const auto &[Index, Delta] : llvm::reverse(Deltas)) {
        NeedsCleanup = true;
        Cxx.line("eh_cleanup eh_local_" + std::to_string(Index) + "{eh_word, " +
                 Delta + "};");
      }
      auto Argument =
          T.Base ? typeName(T.Base) + "{" + T.Argument + "}" : T.Argument;
      Cxx.line("throw " + typeName(T.Object) + "{" + Argument + "};");
    }
    const auto Name = "caught_" + std::to_string(Try.TryLow);
    auto Clause = H.TypeDescriptorVA
                      ? "const " + typeName(H.TypeDescriptorVA) + " &" +
                            (H.CatchObjectOffset ? Name : "")
                      : "...";
    Cxx.next("catch (" + Clause + ")");
    // The first matching handler is unconditional. An enclosing one is
    // entered only on a proved rethrow. Still check every handler even if
    // no such edge reaches it in C.
    const bool Emit = Plain.Enabled;
    if (I) {
      Plain.Enabled = Emit && Rethrows.count(NextCatch);
      Plain.line("eh_rethrow_" + std::to_string(NextCatch) + ":");
    }
    Plain.open("{");
    for (const auto &D : Deltas) {
      const auto Step = "*eh_word = *eh_word + " + D.second + ";";
      Plain.line(Step);
      if (I)
        Cxx.line(Step);
    }
    State Handler = S;
    Handler.Level = Try.TryHigh + 1;
    // A rethrow inherits the parent state only for an unchanged parent
    // frame. Any local assignment in the funclet invalidates that proof.
    const auto &Exit = EH.UnwindMap[Handler.Level];
    if (Exit.ActionVA || Exit.ToState != StateIndex)
      return false;
    NextCatch = I + 1 < Tries.size() ? ++NextLabel : 0;
    Handler.Catches.push_back({Handler.Level, NextCatch});
    if (H.CatchObjectOffset) {
      Plain.line("const struct { uint32_t value; } " + Name + " = {" + Payload +
                 "};");
      const auto Offset =
          Function.Registration->cxxSourceFrameOffset(H.CatchObjectOffset);
      if (!Offset || !Layout.local(*Offset, 4) ||
          !setSlot(Handler, *Offset, {Value::Reference, T.Base ? 4 : 0, Name}))
        return false;
    }
    Code C{Image, H.HandlerVA};
    Seen.insert(H.HandlerVA);
    if (!Layout.enterCatch(C) || !transfer(std::move(Handler), C.PC, Depth + 1))
      return false;
    Cxx.close();
    Plain.close();
    Plain.Enabled = Emit;
  }
  return StateIndex == (S.Catches.empty() ? -1 : Floor);
}

bool Projection::finish(const State &S, Code C) {
  if (!S.Catches.empty() || !S.Pushed.empty())
    return false;
  auto Return = reg(S, X86_REG_EAX);
  // MSVC may schedule the return load and two pops before the FS store.
  if (C.take(
          {0x8b, 0x4d, uint8_t(*Function.Registration->RegistrationOffset)})) {
    if (C.take({0x64, 0x89, 0x0d, 0, 0, 0, 0})) {
      if (!Layout.finish(C))
        return false;
    } else {
      if (Layout.Bias || Layout.Cookie)
        return false;
      if (C.take({0xb8}))
        Return = Value::number(C.word());
      else {
        if (!C.take({0x8b, 0x45}))
          return false;
        const auto *At = C.read(1);
        if (!At)
          return false;
        Return = slot(S, int8_t(*At));
        ++C.PC;
      }
      if (!C.take({0x5f, 0x5e, 0x64, 0x89, 0x0d, 0, 0, 0, 0, 0x5b, 0x8b, 0xe5,
                   0x5d, 0xc3}))
        return false;
    }
  } else if (Layout.Bias &&
             C.take({0x8b, 0x45, 0xe8, 0x64, 0xa3, 0, 0, 0, 0, 0x8b, 0x45})) {
    const auto *At = C.read(1);
    if (!At)
      return false;
    Return = slot(S, int8_t(*At));
    ++C.PC;
    if (!Layout.finish(C))
      return false;
  } else
    return false;
  if (!Return.scalar())
    return false;
  line("return " + Return.Text + ";");
  return true;
}

bool Projection::transfer(State S, va_t PC, unsigned Depth) {
  if (Depth > bounds::kMaxWin32CxxSourceDepth)
    return false;
  while (++Work <= bounds::kMaxWin32CxxSourceInstructions) {
    Code C{Image, PC};
    if (!S.Catches.empty() &&
        (Layout.Bias ? C.take({0x83, 0xc4, 8, 0x5d, 0xc3}) : C.take({0xc3}))) {
      auto Next = reg(S, X86_REG_EAX);
      if (Next.K != Value::Number || !S.Pushed.empty())
        return false;
      C.PC = uint32_t(Next.N);
      if (!Layout.resume(C))
        return false;
      PC = C.PC;
      S.Catches.pop_back();
      S.Reg.clear();
      S.clobber();
      continue;
    }
    size_t Length = 15;
    auto *Cursor = C.read(Length);
    if (Cursor && *Cursor == 0x8b && finish(S, C))
      return true;
    if (!Cursor || !cs_disasm_iter(Decoder, &Cursor, &Length, &PC, Insn) ||
        !Insn->detail)
      return false;
    const auto &X = Insn->detail->x86;
    const auto Op = Insn->id;
    if (X.addr_size != 4 || X.prefix[1] || X.prefix[3] ||
        (X.prefix[0] && Op != X86_INS_MOVSD) ||
        (X.prefix[2] && Op != X86_INS_MOV))
      return false;
    if (Op == X86_INS_CALL || Op == X86_INS_JMP || Op == X86_INS_JE ||
        Op == X86_INS_JNE) {
      if (X.op_count != 1 || X.operands[0].type != X86_OP_IMM ||
          X.operands[0].size != 4)
        return false;
      const va_t Target = uint32_t(X.operands[0].imm);
      if (Op == X86_INS_CALL) {
        if (runtimeCall({Image, Target}, true))
          return dispatch(std::move(S), Depth);
        const bool PopsWord = Layout.Outgoing && S.Pushed.size() == 1;
        if (!call(S, Target))
          return false;
        if (PopsWord) {
          Code Next{Image, PC};
          if (!Next.take({0x83, 0xec, 4}))
            return false;
          PC = Next.PC;
        }
      } else if (Op == X86_INS_JMP)
        PC = Target;
      else if (S.Zero) {
        if (*S.Zero == (Op == X86_INS_JE))
          PC = Target;
        S.Zero.reset();
      } else {
        if (S.Compared.empty())
          return false;
        const auto Condition = "if (" + S.Compared + ") {";
        Cxx.open(Condition);
        Plain.open(Condition);
        S.Compared.clear();
        if (!transfer(S, Op == X86_INS_JE ? Target : PC, Depth + 1))
          return false;
        Cxx.next("else");
        Plain.next("else");
        if (!transfer(std::move(S), Op == X86_INS_JE ? PC : Target, Depth + 1))
          return false;
        Cxx.close();
        Plain.close();
        return true;
      }
    } else if (!instruction(S, Op, X))
      return false;
  }
  return false;
}

std::optional<Win32CxxBody> Projection::run(unsigned Arguments,
                                            Win32CxxSyntax Syntax) {
  Cxx.Enabled = Syntax != Win32CxxSyntax::C;
  Plain.Enabled = Syntax != Win32CxxSyntax::Cxx;
  for (int I = 0; I < int(EH.MaxState); ++I) {
    const auto &A = EH.UnwindMap[I];
    if (A.ToState >= I || A.ToState < -1 || A.ObjectOffset ||
        A.Kind != (A.ActionVA ? CxxUnwindAction::ActionKind::Direct
                              : CxxUnwindAction::ActionKind::None))
      return std::nullopt;
  }
  for (const auto &Try : EH.TryBlocks)
    if (!Try.hasValidStateRange(EH.MaxState) || Try.Handlers.size() != 1)
      return std::nullopt;
  State Initial;
  if (Arguments)
    Initial.Slots[8] = {Value::Scalar, 0, "(uint32_t)arg0"};
  if (!transfer(std::move(Initial), Layout.Body, 0) || Types.empty())
    return std::nullopt;
  for (const auto &Try : EH.TryBlocks)
    if (!Seen.count(Try.Handlers.front().HandlerVA))
      return std::nullopt;
  for (int I = 0; I < int(EH.MaxState); ++I)
    if (EH.UnwindMap[I].ActionVA && !Actions.count(I))
      return std::nullopt;

  if (!Cxx.Enabled) {
    Result.Text = std::move(Plain.Text);
    return std::move(Result);
  }
  auto Body = std::move(Cxx.Text);
  Cxx.Text.clear();
  Plain.Enabled = false;
  if (NeedsCleanup) {
    line("struct eh_cleanup {");
    line("    volatile uint32_t *word;");
    line("    uint32_t delta;");
    line("    ~eh_cleanup() { *word = *word + delta; }");
    line("};");
  }
  for (const auto &[Type, Base] : Types)
    if (!Base)
      line("struct " + typeName(Type) + " { uint32_t value; };");
  for (const auto &[Type, Base] : Types)
    if (Base)
      line("struct " + typeName(Type) + " : " + typeName(Base) + " {};");
  Cxx.Text += Body;
  if (Syntax == Win32CxxSyntax::Both)
    Result.Text =
        "#ifdef __cplusplus\n" + Cxx.Text + "#else\n" + Plain.Text + "#endif\n";
  else
    Result.Text = std::move(Cxx.Text);
  return std::move(Result);
}

} // namespace

std::string Win32CxxBody::render(const std::string &Address) const {
  std::string Out;
  if (Word)
    Out = "    volatile uint32_t *eh_word = (volatile uint32_t *)(" + Address +
          ");\n";
  return Out + Text + "}\n";
}

std::optional<Win32CxxBody> win32CxxBody(const BinaryImage &Image, va_t Entry,
                                         unsigned Arguments,
                                         Win32CxxSyntax Syntax) {
  if (Image.Format != BinaryFormat::COFF || Image.Arch != Arch::X86 ||
      Image.Bits != Bitness::Bits32 || !Image.Base || Image.IsRelocatable ||
      !Image.BytePatchRanges.empty() || Arguments > 1)
    return std::nullopt;
  const auto *F = Image.ExceptionMetadata.findFunctionEntry(Entry);
  if (!F || !F->Cxx || !F->Registration || F->CodeRange.Begin != Entry ||
      F->ParseStatus != ExceptionParseStatus::Complete || !F->Cxx->MaxState ||
      F->Cxx->MaxState > bounds::kMaxWin32CxxSourceStates ||
      F->Cxx->MaxState != F->Cxx->UnwindMap.size() ||
      F->Cxx->TryBlocks.empty() ||
      F->Cxx->TryBlocks.size() > F->Cxx->MaxState || F->Cxx->Flags != 1 ||
      F->Cxx->ESTypeListVA || F->Cxx->HasDynamicStackAlignment)
    return std::nullopt;
  auto Layout = Frame::read(Image, *F, Arguments);
  if (!Layout)
    return std::nullopt;
  csh Decoder = 0;
  if (cs_open(CS_ARCH_X86, CS_MODE_32, &Decoder) != CS_ERR_OK)
    return std::nullopt;
  auto Close = llvm::scope_exit([&] { cs_close(&Decoder); });
  if (cs_option(Decoder, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK)
    return std::nullopt;
  auto *Insn = cs_malloc(Decoder);
  if (!Insn)
    return std::nullopt;
  auto Free = llvm::scope_exit([&] { cs_free(Insn, 1); });
  return Projection(Image, *F, *Layout, Decoder, Insn).run(Arguments, Syntax);
}

} // namespace neverd::c_stub

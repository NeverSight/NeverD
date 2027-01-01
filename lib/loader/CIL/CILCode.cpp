//===- CILCode.cpp - The instructions of a CIL method --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Decode a method body's CIL and compute each instruction's stack height
/// over the method's control flow and exception handlers.
//===----------------------------------------------------------------------===//

#include "neverd/loader/CIL/CILCode.h"

#include "neverd/loader/Limits.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>

namespace neverd::cil {
namespace {

/// Pops or pushes the instruction's signature decides.
constexpr int Var = -1;

struct OpInfo {
  const char *Name = nullptr;
  OperandKind Operand = OperandKind::None;
  int Pops = 0, Pushes = 0;
  FlowKind Flow = FlowKind::Next;
};

const OpInfo *opInfo(Opcode Code) {
  static const std::array<OpInfo, 512> Table = [] {
    std::array<OpInfo, 512> T{};
#define NEVERD_CIL_OPCODE(Value, Name, Operand, Pops, Pushes, Flow)            \
  T[(Value) >= 0xFE00 ? 256 + ((Value) & 0xFF) : (Value)] =                    \
      OpInfo{Name, OperandKind::Operand, Pops, Pushes, FlowKind::Flow};
#include "neverd/loader/CIL/CILOpcodes.def"
    return T;
  }();
  const size_t Index =
      Code >= 0xFE00 ? 256 + (Code & 0xFF) : (Code < 0x100 ? Code : 512);
  if (Index >= Table.size() || !Table[Index].Name)
    return nullptr;
  return &Table[Index];
}

llvm::Error fail(uint32_t Method, uint64_t Offset, const llvm::Twine &Why) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "CIL method " + llvm::Twine(Method) +
                                     ": at IL_" + llvm::utohexstr(Offset) +
                                     ": " + Why);
}

} // namespace

llvm::StringRef opcodeName(Opcode Code) {
  const OpInfo *Info = opInfo(Code);
  return Info ? Info->Name : "";
}

OperandKind operandOf(Opcode Code) {
  const OpInfo *Info = opInfo(Code);
  return Info ? Info->Operand : OperandKind::None;
}

FlowKind flowOf(Opcode Code) {
  const OpInfo *Info = opInfo(Code);
  return Info ? Info->Flow : FlowKind::Next;
}

std::optional<size_t> MethodCode::at(uint32_t Offset) const {
  const auto It = std::lower_bound(
      Instructions.begin(), Instructions.end(), Offset,
      [](const Instruction &I, uint32_t O) { return I.Offset < O; });
  if (It == Instructions.end() || It->Offset != Offset)
    return std::nullopt;
  return size_t(It - Instructions.begin());
}

namespace {
/// \p Sig with \p Arguments in place of each generic parameter of kind
/// \p Kind (Var, a type's: !0; MVar, a method's own: !!0) its result and
/// parameters name, at any depth (II.23.2.12); false if one names a
/// parameter \p Arguments do not give.
bool substitute(MethodSig &Sig, ElementType Kind,
                llvm::ArrayRef<SigType> Arguments) {
  std::function<bool(SigType &, unsigned)> Walk = [&](SigType &T,
                                                      unsigned Depth) {
    if (Depth > limits::loader::kMaxCILSignatureDepth)
      return false;
    if (T.Kind == Kind) {
      if (T.Number >= Arguments.size())
        return false;
      T = Arguments[T.Number];
      return true;
    }
    for (SigType &Arg : T.Args)
      if (!Walk(Arg, Depth + 1))
        return false;
    return true;
  };
  if (!Walk(Sig.Return, 0))
    return false;
  for (SigType &P : Sig.Params)
    if (!Walk(P, 0))
      return false;
  return true;
}
} // namespace

llvm::Expected<MethodSig> calleeSignature(const Metadata &M, uint32_t Token) {
  const auto Of = Table(Token >> 24);
  const uint32_t Row = Token & 0xFFFFFF;
  const auto Fail = [&](const llvm::Twine &Why) {
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "CIL token 0x" + llvm::utohexstr(Token) +
                                       ": " + Why);
  };
  if (uint32_t(Of) >= kTableCount || !Row || Row > M.rows(Of))
    return Fail("names no row");
  unsigned Column = 0;
  switch (Of) {
  case Table::MethodDef:
    Column = 4;
    break;
  case Table::MemberRef:
    Column = 2;
    break;
  case Table::StandAloneSig:
    Column = 0;
    break;
  case Table::MethodSpec: {
    // A generic method's instance: the method's signature with the
    // instance's arguments in place of the method's parameters (!!0).
    auto Method =
        M.decode(CodedIndex::MethodDefOrRef, M.cell(Table::MethodSpec, Row, 0));
    if (!Method)
      return Method.takeError();
    if (!*Method)
      return Fail("instantiates no method");
    auto Sig = calleeSignature(M, Method->token());
    if (!Sig)
      return Sig;
    auto Blob = M.blob(M.cell(Table::MethodSpec, Row, 1));
    if (!Blob)
      return Blob.takeError();
    auto Arguments = parseInstantiation(*Blob);
    if (!Arguments)
      return Arguments.takeError();
    if (Arguments->size() != Sig->GenericParams)
      return Fail("gives " + llvm::Twine(Arguments->size()) +
                  " arguments to a method of " +
                  llvm::Twine(Sig->GenericParams) + " parameters");
    if (!substitute(*Sig, ElementType::MVar, *Arguments))
      return Fail("names a parameter its instance does not give");
    Sig->GenericParams = 0;
    return Sig;
  }
  default:
    return Fail("is not a method");
  }
  auto Blob = M.blob(M.cell(Of, Row, Column));
  if (!Blob)
    return Blob.takeError();
  if (!Blob->empty() && (*Blob)[0] == 0x06)
    return Fail("is a field, not a method");
  auto Sig = parseMethodSig(*Blob);
  if (!Sig || Of != Table::MemberRef)
    return Sig;
  auto Parent =
      M.decode(CodedIndex::MemberRefParent, M.cell(Table::MemberRef, Row, 0));
  if (!Parent)
    return Parent.takeError();
  if (Parent->Of != Table::TypeSpec || !*Parent)
    return Sig;
  auto Spec = M.blob(M.cell(Table::TypeSpec, Parent->Row, 0));
  if (!Spec)
    return Spec.takeError();
  auto Type = parseTypeSpec(*Spec);
  if (!Type)
    return Type.takeError();
  if (Type->Kind != ElementType::GenericInst || Type->Args.empty())
    return Sig;
  const llvm::ArrayRef<SigType> Arguments =
      llvm::ArrayRef(Type->Args).drop_front();
  if (!substitute(*Sig, ElementType::Var, Arguments))
    return Fail("names a parameter its type's instance does not give");
  return Sig;
}

llvm::Expected<MethodCode> readMethodCode(const Metadata &M, uint32_t Method,
                                          VMInstructionBudget *Budget) {
  if (!Method || Method > M.rows(Table::MethodDef))
    return fail(Method, 0, "no such method");
  MethodCode Code;
  Code.Method = Method;
  const uint32_t RVA = M.cell(Table::MethodDef, Method, 0);
  const uint32_t ImplFlags = M.cell(Table::MethodDef, Method, 1);
  if (!RVA)
    return fail(Method, 0,
                "it has no body (abstract, extern or the "
                "runtime's)");
  if ((ImplFlags & 3) != 0)
    return fail(Method, 0,
                "its body is not CIL (implementation flags 0x" +
                    llvm::utohexstr(ImplFlags) + ")");
  auto Signature = M.blob(M.cell(Table::MethodDef, Method, 4));
  if (!Signature)
    return Signature.takeError();
  auto Sig = parseMethodSig(*Signature);
  if (!Sig)
    return Sig.takeError();
  Code.Signature = std::move(*Sig);
  auto Body = M.methodBody(RVA);
  if (!Body)
    return Body.takeError();
  Code.MaxStack = Body->MaxStack;
  Code.CodeOffset = Body->CodeOffset;
  Code.CodeSize = uint32_t(Body->Code.size());
  Code.InitLocals = Body->InitLocals;
  Code.Clauses = Body->Clauses;
  if (Body->LocalsToken) {
    if (Body->LocalsToken >> 24 != uint32_t(Table::StandAloneSig))
      return fail(Method, 0,
                  "its locals token 0x" + llvm::utohexstr(Body->LocalsToken) +
                      " is no signature");
    auto Row = M.index(Table::StandAloneSig, Body->LocalsToken & 0xFFFFFF);
    if (!Row)
      return Row.takeError();
    if (!*Row)
      return fail(Method, 0, "its locals token names no row");
    auto Blob = M.blob(M.cell(Table::StandAloneSig, Row->Row, 0));
    if (!Blob)
      return Blob.takeError();
    auto Locals = parseLocalsSig(*Blob);
    if (!Locals)
      return Locals.takeError();
    Code.Locals = std::move(*Locals);
  }

  // Decode, each prefix into the instruction after it.
  const llvm::ArrayRef<uint8_t> IL = Body->Code;
  size_t Pos = 0;
  Instruction Next;
  bool Prefixed = false;
  const auto Need = [&](size_t Bytes) -> llvm::Error {
    if (Pos + Bytes > IL.size())
      return fail(Method, Pos,
                  "an operand runs past the code's " + llvm::Twine(IL.size()) +
                      " bytes");
    return llvm::Error::success();
  };
  const size_t Limit =
      Budget ? std::min(Budget->Remaining, limits::loader::kMaxCILInstructions)
             : limits::loader::kMaxCILInstructions;
  while (Pos < IL.size()) {
    if (Code.Instructions.size() >= Limit) {
      if (Budget && Limit == Budget->Remaining) {
        Budget->Exceeded = true;
        return fail(Method, Pos, "document instruction budget exceeded");
      }
      return fail(Method, Pos,
                  "more than " + llvm::Twine(Limit) + " instructions");
    }
    if (!Prefixed) {
      Next = Instruction();
      Next.Offset = uint32_t(Pos);
    }
    const uint64_t At = Pos;
    Opcode Op = IL[Pos++];
    if (Op == 0xFE) {
      if (auto E = Need(1))
        return std::move(E);
      Op = 0xFE00 | IL[Pos++];
    }
    const OpInfo *Info = opInfo(Op);
    if (!Info)
      return fail(Method, At,
                  "opcode 0x" + llvm::utohexstr(Op) + " is not CIL");
    Next.Code = Op;
    switch (Info->Operand) {
    case OperandKind::None:
      break;
    case OperandKind::I1:
    case OperandKind::Br1:
      if (auto E = Need(1))
        return std::move(E);
      Next.Integer = int8_t(IL[Pos]);
      Pos += 1;
      break;
    case OperandKind::U1:
      if (auto E = Need(1))
        return std::move(E);
      Next.Integer = IL[Pos];
      Pos += 1;
      break;
    case OperandKind::U2:
      if (auto E = Need(2))
        return std::move(E);
      Next.Integer = llvm::support::endian::read16le(IL.data() + Pos);
      Pos += 2;
      break;
    case OperandKind::I4:
    case OperandKind::Br4:
      if (auto E = Need(4))
        return std::move(E);
      Next.Integer = int32_t(llvm::support::endian::read32le(IL.data() + Pos));
      Pos += 4;
      break;
    case OperandKind::Token:
      if (auto E = Need(4))
        return std::move(E);
      Next.Token = llvm::support::endian::read32le(IL.data() + Pos);
      Pos += 4;
      break;
    case OperandKind::I8:
      if (auto E = Need(8))
        return std::move(E);
      Next.Integer = int64_t(llvm::support::endian::read64le(IL.data() + Pos));
      Pos += 8;
      break;
    case OperandKind::R4: {
      if (auto E = Need(4))
        return std::move(E);
      const uint32_t Bits = llvm::support::endian::read32le(IL.data() + Pos);
      float F;
      std::memcpy(&F, &Bits, 4);
      Next.Real = F;
      Next.Integer = Bits;
      Pos += 4;
      break;
    }
    case OperandKind::R8: {
      if (auto E = Need(8))
        return std::move(E);
      const uint64_t Bits = llvm::support::endian::read64le(IL.data() + Pos);
      std::memcpy(&Next.Real, &Bits, 8);
      Next.Integer = int64_t(Bits);
      Pos += 8;
      break;
    }
    case OperandKind::Switch: {
      if (auto E = Need(4))
        return std::move(E);
      const uint32_t Count = llvm::support::endian::read32le(IL.data() + Pos);
      Pos += 4;
      if (Count > limits::loader::kMaxCILSwitchTargets)
        return fail(Method, At,
                    "a switch of " + llvm::Twine(Count) + " targets");
      if (auto E = Need(4 * size_t(Count)))
        return std::move(E);
      const uint64_t After = Pos + 4 * uint64_t(Count);
      for (uint32_t K = 0; K < Count; ++K, Pos += 4)
        Next.Targets.push_back(uint32_t(
            After + int32_t(llvm::support::endian::read32le(IL.data() + Pos))));
      break;
    }
    }
    if (Info->Operand == OperandKind::Br1 || Info->Operand == OperandKind::Br4)
      Next.Integer = int64_t(Pos) + Next.Integer;
    if (Info->Flow == FlowKind::Prefix) {
      Prefixed = true;
      switch (Op) {
      case 0xFE12:
        Next.Unaligned = uint8_t(Next.Integer);
        break;
      case 0xFE13:
        Next.Volatile = true;
        break;
      case 0xFE14:
        Next.Tail = true;
        break;
      case 0xFE16:
        Next.Constrained = Next.Token;
        break;
      case 0xFE1E:
        Next.ReadOnly = true;
        break;
      default:
        break; // no.: the checks it waives are the runtime's
      }
      Next.Integer = 0;
      Next.Token = 0;
      continue;
    }
    Prefixed = false;
    Code.Instructions.push_back(std::move(Next));
  }
  if (Prefixed)
    return fail(Method, Pos, "a prefix ends the code");

  // Every target an instruction's start.
  const auto Target = [&](uint64_t Offset,
                          uint64_t From) -> llvm::Expected<size_t> {
    if (Offset >= IL.size())
      return fail(Method, From,
                  "a branch to IL_" + llvm::utohexstr(Offset) +
                      ", past the code");
    const auto Index = Code.at(uint32_t(Offset));
    if (!Index)
      return fail(Method, From,
                  "a branch into the middle of an "
                  "instruction at IL_" +
                      llvm::utohexstr(Offset));
    return *Index;
  };

  // Stack heights over the flow, from the entry and each handler.
  const size_t N = Code.Instructions.size();
  std::vector<int64_t> Height(N, -1);
  std::vector<size_t> Work;
  const auto Reach = [&](size_t Index, int64_t H,
                         uint64_t From) -> llvm::Error {
    if (Height[Index] < 0) {
      Height[Index] = H;
      Work.push_back(Index);
      return llvm::Error::success();
    }
    if (Height[Index] != H)
      return fail(
          Method, From,
          "reaches IL_" + llvm::utohexstr(Code.Instructions[Index].Offset) +
              " with " + llvm::Twine(H) + " values, where another path has " +
              llvm::Twine(Height[Index]));
    return llvm::Error::success();
  };
  if (N)
    if (auto E = Reach(0, 0, 0))
      return std::move(E);
  for (const ExceptionClause &C : Code.Clauses) {
    const bool Catches = C.Flags == ExceptionClause::Kind::Catch ||
                         C.Flags == ExceptionClause::Kind::Filter;
    auto Handler = Target(C.HandlerOffset, C.HandlerOffset);
    if (!Handler)
      return Handler.takeError();
    if (auto E = Reach(*Handler, Catches ? 1 : 0, C.HandlerOffset))
      return std::move(E);
    if (C.Flags == ExceptionClause::Kind::Filter) {
      auto Filter =
          Target(C.ClassTokenOrFilterOffset, C.ClassTokenOrFilterOffset);
      if (!Filter)
        return Filter.takeError();
      if (auto E = Reach(*Filter, 1, C.ClassTokenOrFilterOffset))
        return std::move(E);
    }
  }
  const bool Returns = Code.Signature.Return.Kind != ElementType::Void;
  while (!Work.empty()) {
    const size_t I = Work.back();
    Work.pop_back();
    Instruction &Ins = Code.Instructions[I];
    const OpInfo *Info = opInfo(Ins.Code);
    int64_t H = Height[I];
    int Pops = Info->Pops, Pushes = Info->Pushes;
    if (Pops == Var || Pushes == Var) {
      if (Ins.Code == 0x2A) { // ret
        Pops = Returns ? 1 : 0;
      } else {
        auto Callee = calleeSignature(M, Ins.Token);
        if (!Callee)
          return fail(Method, Ins.Offset, llvm::toString(Callee.takeError()));
        if (Ins.Code == 0x73) { // newobj: no `this` popped, the object pushed
          Pops = int(Callee->Params.size());
          Pushes = 1;
        } else {
          Pops = int(Callee->pops()) + (Ins.Code == 0x29 ? 1 : 0);
          Pushes = int(Callee->pushes());
        }
      }
    }
    if (H < Pops)
      return fail(Method, Ins.Offset,
                  llvm::Twine(opcodeName(Ins.Code)) + " pops " +
                      llvm::Twine(Pops) + " values of " + llvm::Twine(H));
    H = H - Pops + Pushes;
    if (H > int64_t(limits::loader::kMaxCILStackHeight))
      return fail(Method, Ins.Offset,
                  "the stack grows past " +
                      llvm::Twine(limits::loader::kMaxCILStackHeight));
    const auto Fallthrough = [&]() -> llvm::Error {
      if (I + 1 >= N)
        return fail(Method, Ins.Offset, "control falls off the code's end");
      return Reach(I + 1, H, Ins.Offset);
    };
    switch (Info->Flow) {
    case FlowKind::Next:
    case FlowKind::Call:
      if (auto E = Fallthrough())
        return std::move(E);
      break;
    case FlowKind::Branch:
    case FlowKind::Leave: {
      auto To = Target(uint64_t(Ins.Integer), Ins.Offset);
      if (!To)
        return To.takeError();
      // leave empties the stack.
      if (auto E =
              Reach(*To, Info->Flow == FlowKind::Leave ? 0 : H, Ins.Offset))
        return std::move(E);
      break;
    }
    case FlowKind::Cond: {
      std::vector<uint64_t> Targets;
      if (Ins.Code == 0x45)
        Targets.assign(Ins.Targets.begin(), Ins.Targets.end());
      else
        Targets.push_back(uint64_t(Ins.Integer));
      for (uint64_t T : Targets) {
        auto To = Target(T, Ins.Offset);
        if (!To)
          return To.takeError();
        if (auto E = Reach(*To, H, Ins.Offset))
          return std::move(E);
      }
      if (auto E = Fallthrough())
        return std::move(E);
      break;
    }
    case FlowKind::Return:
    case FlowKind::Throw:
    case FlowKind::EndHandler:
    case FlowKind::Prefix:
      break;
    }
  }
  for (size_t I = 0; I < N; ++I) {
    Code.Instructions[I].Dead = Height[I] < 0;
    Code.Instructions[I].Height = Height[I] < 0 ? 0 : uint32_t(Height[I]);
  }
  if (Budget)
    Budget->Remaining -= Code.Instructions.size();
  return std::move(Code);
}

} // namespace neverd::cil

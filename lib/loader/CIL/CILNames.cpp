//===- CILNames.cpp - The names CIL tokens refer to ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Token names, member owners and the listing of a method's instructions.
//===----------------------------------------------------------------------===//

#include "neverd/loader/CIL/CILNames.h"

#include "neverd/loader/CIL/CILSignature.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/raw_ostream.h"

namespace neverd::cil {
namespace {

std::string text(const Metadata &M, uint32_t Index) {
  auto S = M.string(Index);
  if (!S) {
    llvm::consumeError(S.takeError());
    return "?";
  }
  return S->str();
}

} // namespace

std::optional<uint32_t> owningType(const Metadata &M, Table Of, uint32_t Row) {
  if (Of != Table::MethodDef && Of != Table::Field)
    return std::nullopt;
  const unsigned Column = Of == Table::MethodDef ? 5 : 4;
  // The last type whose list starts at or before Row.
  uint32_t Low = 1, High = M.rows(Table::TypeDef);
  std::optional<uint32_t> Found;
  while (Low <= High) {
    const uint32_t Mid = Low + (High - Low) / 2;
    if (M.cell(Table::TypeDef, Mid, Column) <= Row) {
      Found = Mid;
      Low = Mid + 1;
    } else {
      High = Mid - 1;
    }
  }
  if (!Found)
    return std::nullopt;
  const auto [Begin, End] = M.ownedRange(Table::TypeDef, *Found, Column);
  if (Row < Begin || Row >= End)
    return std::nullopt;
  return Found;
}

std::string stringLiteral(llvm::StringRef Text) {
  std::string Out = "\"";
  for (unsigned char C : Text) {
    switch (C) {
    case '"':
      Out += "\\\"";
      break;
    case '\\':
      Out += "\\\\";
      break;
    case '\n':
      Out += "\\n";
      break;
    case '\r':
      Out += "\\r";
      break;
    case '\t':
      Out += "\\t";
      break;
    case '\0':
      Out += "\\0";
      break;
    default:
      if (C < 0x20 || C == 0x7F) {
        Out += "\\u00";
        Out += llvm::hexdigit(C >> 4, true);
        Out += llvm::hexdigit(C & 15, true);
      } else {
        Out += char(C);
      }
    }
  }
  return Out + "\"";
}

std::string tokenName(const Metadata &M, uint32_t Token) {
  const uint32_t Row = Token & 0xFFFFFF;
  const uint32_t Kind = Token >> 24;
  const auto Raw = [&] {
    return "token 0x" + llvm::utohexstr(Token, false, 8);
  };
  if (Kind == 0x70) {
    auto S = M.userString(Row);
    if (!S) {
      llvm::consumeError(S.takeError());
      return Raw();
    }
    return stringLiteral(*S);
  }
  if (Kind >= kTableCount || !Row || Row > M.rows(Table(Kind)))
    return Raw();
  switch (Table(Kind)) {
  case Table::TypeDef:
  case Table::TypeRef:
  case Table::TypeSpec:
    return rowTypeName(M, RowRef{Table(Kind), Row});
  case Table::MethodDef:
  case Table::Field: {
    const unsigned NameColumn = Table(Kind) == Table::MethodDef ? 3 : 1;
    const auto Owner = owningType(M, Table(Kind), Row);
    const std::string Name = text(M, M.cell(Table(Kind), Row, NameColumn));
    return Owner ? rowTypeName(M, RowRef{Table::TypeDef, *Owner}) + "::" + Name
                 : Name;
  }
  case Table::MemberRef: {
    const std::string Name = text(M, M.cell(Table::MemberRef, Row, 1));
    auto Parent =
        M.decode(CodedIndex::MemberRefParent, M.cell(Table::MemberRef, Row, 0));
    if (!Parent) {
      llvm::consumeError(Parent.takeError());
      return Name;
    }
    switch (Parent->Of) {
    case Table::ModuleRef:
      return text(M, M.cell(Table::ModuleRef, Parent->Row, 0)) + "::" + Name;
    case Table::MethodDef:
      return tokenName(M, Parent->token());
    default:
      return rowTypeName(M, *Parent) + "::" + Name;
    }
  }
  case Table::MethodSpec: {
    auto Method =
        M.decode(CodedIndex::MethodDefOrRef, M.cell(Table::MethodSpec, Row, 0));
    if (!Method) {
      llvm::consumeError(Method.takeError());
      return Raw();
    }
    std::string Name = tokenName(M, Method->token()) + "<";
    auto Blob = M.blob(M.cell(Table::MethodSpec, Row, 1));
    if (!Blob) {
      llvm::consumeError(Blob.takeError());
      return Name + "?>";
    }
    auto Args = parseInstantiation(*Blob);
    if (!Args) {
      llvm::consumeError(Args.takeError());
      return Name + "?>";
    }
    for (size_t K = 0; K < Args->size(); ++K)
      Name += (K ? ", " : "") + typeName(M, (*Args)[K]);
    return Name + ">";
  }
  case Table::StandAloneSig:
    return "signature " + std::to_string(Row);
  case Table::ModuleRef:
    return text(M, M.cell(Table::ModuleRef, Row, 0));
  default:
    return Raw();
  }
}

std::string methodDeclaration(const Metadata &M, uint32_t Method) {
  std::string Out;
  if (!Method || Method > M.rows(Table::MethodDef))
    return Out;
  const uint32_t Flags = M.cell(Table::MethodDef, Method, 2);
  static const char *const Access[] = {"",
                                       "private ",
                                       "private protected ",
                                       "internal ",
                                       "protected ",
                                       "protected internal ",
                                       "public ",
                                       ""};
  Out += Access[Flags & 7];
  if (Flags & 0x10)
    Out += "static ";
  if (Flags & 0x400)
    Out += "abstract ";
  else if (Flags & 0x40)
    Out += "virtual ";
  auto Blob = M.blob(M.cell(Table::MethodDef, Method, 4));
  if (!Blob) {
    llvm::consumeError(Blob.takeError());
    return Out + tokenName(M, 0x06000000 | Method) + "(?)";
  }
  auto Sig = parseMethodSig(*Blob);
  if (!Sig) {
    llvm::consumeError(Sig.takeError());
    return Out + tokenName(M, 0x06000000 | Method) + "(?)";
  }
  // Parameter names by their sequence number (0 is the result's).
  std::vector<std::string> Names(Sig->Params.size());
  const auto [Begin, End] = M.ownedRange(Table::MethodDef, Method, 5);
  for (uint32_t P = Begin; P < End; ++P) {
    const uint32_t Sequence = M.cell(Table::Param, P, 1);
    if (Sequence >= 1 && Sequence <= Names.size())
      Names[Sequence - 1] = text(M, M.cell(Table::Param, P, 2));
  }
  Out +=
      typeName(M, Sig->Return) + " " + tokenName(M, 0x06000000 | Method) + "(";
  for (size_t K = 0; K < Sig->Params.size(); ++K) {
    Out += (K ? ", " : "") + typeName(M, Sig->Params[K]);
    Out += " " + (Names[K].empty() ? "A_" + std::to_string(K) : Names[K]);
  }
  return Out + ")";
}

std::string listMethod(const Metadata &M, const MethodCode &Code) {
  std::string Out;
  llvm::raw_string_ostream OS(Out);
  const auto Label = [](uint64_t Offset) {
    return "IL_" + llvm::utohexstr(Offset, false, 4);
  };
  for (const Instruction &I : Code.Instructions) {
    OS << Label(I.Offset) << ": ";
    if (I.Volatile)
      OS << "volatile. ";
    if (I.Tail)
      OS << "tail. ";
    if (I.ReadOnly)
      OS << "readonly. ";
    if (I.Unaligned)
      OS << "unaligned. " << unsigned(I.Unaligned) << " ";
    if (I.Constrained)
      OS << "constrained. " << tokenName(M, I.Constrained) << " ";
    OS << opcodeName(I.Code);
    switch (operandOf(I.Code)) {
    case OperandKind::None:
      break;
    case OperandKind::I1:
    case OperandKind::I4:
    case OperandKind::I8:
    case OperandKind::U1:
    case OperandKind::U2:
      OS << " " << I.Integer;
      break;
    case OperandKind::R4:
    case OperandKind::R8:
      OS << " " << llvm::format("%.17g", I.Real);
      break;
    case OperandKind::Br1:
    case OperandKind::Br4:
      OS << " " << Label(uint64_t(I.Integer));
      break;
    case OperandKind::Switch:
      OS << " (";
      for (size_t K = 0; K < I.Targets.size(); ++K)
        OS << (K ? ", " : "") << Label(I.Targets[K]);
      OS << ")";
      break;
    case OperandKind::Token:
      OS << " " << tokenName(M, I.Token);
      break;
    }
    if (I.Dead)
      OS << "   // unreachable";
    OS << "\n";
  }
  return Out;
}

} // namespace neverd::cil

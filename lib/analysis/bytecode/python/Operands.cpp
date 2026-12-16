//===- Operands.cpp - What CPython instruction operands stand for --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Spell the code-object entries instruction operands designate.
//===----------------------------------------------------------------------===//

#include "Operands.h"

#include "llvm/ADT/StringExtras.h"

#include <array>
#include <charconv>
#include <cmath>

using namespace llvm;
using namespace neverd::python;

namespace {
/// Writes a constant in Python spelling, stopping once it holds more than
/// its cap.
class ConstantWriter {
  std::string &Out;
  size_t Cap;

  void put(StringRef Text) {
    if (!full())
      Out.append(Text.data(), Text.size());
  }
  void sequence(ArrayRef<Object *> Items, unsigned Depth) {
    for (size_t I = 0; I < Items.size() && !full(); ++I) {
      if (I)
        put(", ");
      value(*Items[I], Depth + 1);
    }
  }
  void bytes(StringRef Data) {
    put("b'");
    for (unsigned char B : Data) {
      if (full())
        return;
      if (B == '\\' || B == '\'') {
        Out += '\\';
        Out += char(B);
      } else if (B == '\t')
        Out += "\\t";
      else if (B == '\n')
        Out += "\\n";
      else if (B == '\r')
        Out += "\\r";
      else if (B >= 0x20 && B < 0x7f)
        Out += char(B);
      else {
        Out += "\\x";
        Out += hexdigit(B >> 4, /*LowerCase=*/true);
        Out += hexdigit(B & 15, /*LowerCase=*/true);
      }
    }
    put("'");
  }

public:
  ConstantWriter(std::string &Out, size_t Cap) : Out(Out), Cap(Cap) {}
  bool full() const { return Out.size() > Cap; }

  void value(const Object &O, unsigned Depth) {
    if (full())
      return;
    if (Depth > limits::kDepth) {
      put("...");
      return;
    }
    switch (O.Type) {
    case Object::None:
      return put("None");
    case Object::True:
      return put("True");
    case Object::False:
      return put("False");
    case Object::Ellipsis:
      return put("Ellipsis");
    case Object::StopIteration:
      return put("StopIteration");
    case Object::Int:
      return put(std::to_string(O.Number));
    case Object::Long:
      return put(O.Digits);
    case Object::Float: {
      if (std::isnan(O.Real))
        return put("nan");
      if (std::isinf(O.Real))
        return put(O.Real < 0 ? "-inf" : "inf");
      char Buffer[64];
      auto End = std::to_chars(Buffer, Buffer + sizeof(Buffer), O.Real).ptr;
      std::string Text(Buffer, End);
      if (Text.find_first_of(".eE") == std::string::npos)
        Text += ".0";
      return put(Text);
    }
    case Object::Complex:
      // The reader skips the parts; the constant is known to be complex.
      return put("complex(...)");
    case Object::Unicode: {
      std::string Text;
      raw_string_ostream OS(Text);
      OS << json::Value(json::isUTF8(O.Data) ? O.Data.str()
                                             : json::fixUTF8(O.Data));
      return put(OS.str());
    }
    case Object::Bytes:
      return bytes(O.Data);
    case Object::Tuple:
      put("(");
      sequence(O.Items, Depth);
      return put(O.Items.size() == 1 ? ",)" : ")");
    case Object::List:
      put("[");
      sequence(O.Items, Depth);
      return put("]");
    case Object::Set:
    case Object::FrozenSet: {
      const bool Frozen = O.Type == Object::FrozenSet;
      if (O.Items.empty())
        return put(Frozen ? "frozenset()" : "set()");
      put(Frozen ? "frozenset({" : "{");
      sequence(O.Items, Depth);
      return put(Frozen ? "})" : "}");
    }
    case Object::Dict:
      put("{");
      for (size_t I = 0; I + 1 < O.Items.size() && !full(); I += 2) {
        if (I)
          put(", ");
        value(*O.Items[I], Depth + 1);
        put(": ");
        value(*O.Items[I + 1], Depth + 1);
      }
      return put("}");
    case Object::Slice:
      put("slice(");
      sequence(O.Items, Depth);
      return put(")");
    case Object::CodeObject:
      put("<code ");
      put(O.Body && O.Body->Name ? O.Body->Name->Data : StringRef("?"));
      return put(">");
    case Object::End:
      return put("?");
    }
  }
};

/// \p Text, or a reference to its table entry when it is too long to stand
/// beside an operand.
std::string shown(std::string Text, StringRef Table, uint32_t Index) {
  if (Text.size() <= limits::kOperandTextBytes)
    return Text;
  return (Table + "[" + Twine(Index) + "]").str();
}

json::Array names(const Object &Table) {
  json::Array Names;
  for (const Object *Name : Table.Items)
    Names.emplace_back(Name->Data.str());
  return Names;
}
} // namespace

std::string neverd::python::constantText(const Object &O, size_t Cap) {
  std::string Text;
  ConstantWriter Writer(Text, Cap);
  Writer.value(O, 0);
  if (!Writer.full())
    return Text;
  // Cut at a character boundary, and say so.
  while (Cap && (static_cast<unsigned char>(Text[Cap]) & 0xc0) == 0x80)
    --Cap;
  Text.resize(Cap);
  return Text + " ... (cut)";
}

std::string neverd::python::constantOperand(const Code &C, uint32_t Index) {
  if (Index >= C.Consts->Items.size())
    return {};
  return shown(constantText(*C.Consts->Items[Index], limits::kOperandTextBytes),
               "constants", Index);
}

std::string neverd::python::nameOperand(const Object &Table,
                                        StringRef TableName, uint32_t Index) {
  if (Index >= Table.Items.size())
    return {};
  return shown(Table.Items[Index]->Data.str(), TableName, Index);
}

std::string neverd::python::closureOperand(const Code &C, uint32_t Index) {
  if (C.LocalKinds)
    return nameOperand(*C.Vars, "locals", Index);
  const size_t Cells = C.Cells->Items.size();
  return Index < Cells ? nameOperand(*C.Cells, "cells", Index)
                       : nameOperand(*C.Free, "free", Index - Cells);
}

std::string neverd::python::comparisonOperand(const Code &C, uint32_t Operand) {
  static constexpr std::array<StringRef, 11> Comparisons = {"<",
                                                            "<=",
                                                            "==",
                                                            "!=",
                                                            ">",
                                                            ">=",
                                                            "in",
                                                            "not in",
                                                            "is",
                                                            "is not",
                                                            "exception match"};
  const unsigned Version = C.Version;
  const uint32_t Index =
      Version >= 312 ? Operand >> (Version == 312 ? 4 : 5) : Operand;
  const size_t Count = Version >= 309 ? 6 : Comparisons.size();
  return Index < Count ? Comparisons[Index].str() : std::string();
}

std::string neverd::python::operatorOperand(StringRef Mnemonic,
                                            uint32_t Operand) {
  // CPython's NB_* order: thirteen operations, their in-place forms, then
  // subscription (3.14).
  static constexpr std::array<StringRef, 27> Binary = {
      "+",  "&",  "//", "<<",  "@",   "*",  "%",   "|",   "**",
      ">>", "-",  "/",  "^",   "+=",  "&=", "//=", "<<=", "@=",
      "*=", "%=", "|=", "**=", ">>=", "-=", "/=",  "^=",  "[]"};
  if (Mnemonic == "BINARY_OP")
    return Operand < Binary.size() ? Binary[Operand].str() : std::string();
  if (Mnemonic == "IS_OP" && Operand <= 1)
    return Operand ? "is not" : "is";
  if (Mnemonic == "CONTAINS_OP" && Operand <= 1)
    return Operand ? "not in" : "in";
  return {};
}

void neverd::python::attachOperandTables(Job &J, const Code &C,
                                         json::Object &Row) {
  json::Array Constants;
  bool Complete = true;
  for (const Object *Item : C.Consts->Items) {
    std::string Text =
        Complete ? constantText(*Item, limits::kConstantTextBytes) : "";
    if (!Complete ||
        Text.size() > limits::kConstantTableBytes - J.ConstantTable) {
      Complete = false;
      Constants.emplace_back(nullptr);
      continue;
    }
    J.ConstantTable += Text.size();
    Constants.emplace_back(std::move(Text));
  }
  Row["constants"] = std::move(Constants);
  if (!Complete)
    Row["constants_complete"] = false;
  Row["names"] = names(*C.Names);
  Row["locals"] = names(*C.Vars);
  if (!C.LocalKinds) {
    Row["cells"] = names(*C.Cells);
    Row["free"] = names(*C.Free);
  }
}

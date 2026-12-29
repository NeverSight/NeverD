//===- WasmModule.cpp - The sections of a WebAssembly module --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A module is "\0asm", version 1 as a 32-bit little-endian number, then its
/// sections: each an id byte, its size as an unsigned LEB128 and its
/// contents. Known sections come at most once each and in the order the
/// specification gives (type, import, function, table, memory, tag, global,
/// export, start, element, data count, code, data); a custom section (id 0:
/// a name, then bytes) may come anywhere. A vector is its length as an
/// unsigned LEB128, then its elements; a name is a vector of UTF-8 bytes.
//===----------------------------------------------------------------------===//

#include "neverd/loader/Wasm/WasmModule.h"

#include "WasmReader.h"

#include "neverd/loader/Limits.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/ConvertUTF.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/raw_ostream.h"

#include <array>
#include <cassert>
#include <map>

namespace neverd::wasm {
namespace {

using namespace limits::loader;
using namespace detail;

constexpr std::array<uint8_t, 4> kMagic = {0x00, 0x61, 0x73, 0x6D};
constexpr uint32_t kVersion = 1;
constexpr uint8_t kFunctionForm = 0x60;
constexpr uint8_t kEnd = 0x0B;

enum SectionId : uint8_t {
  CustomId = 0,
  TypeId = 1,
  ImportId = 2,
  FunctionId = 3,
  TableId = 4,
  MemoryId = 5,
  GlobalId = 6,
  ExportId = 7,
  StartId = 8,
  ElementId = 9,
  CodeId = 10,
  DataId = 11,
  DataCountId = 12,
  TagId = 13,
};

/// Where section \p Id must come, from 1; 0 for an unknown one.
unsigned sectionRank(uint8_t Id) {
  switch (Id) {
  case TypeId:
    return 1;
  case ImportId:
    return 2;
  case FunctionId:
    return 3;
  case TableId:
    return 4;
  case MemoryId:
    return 5;
  case TagId:
    return 6;
  case GlobalId:
    return 7;
  case ExportId:
    return 8;
  case StartId:
    return 9;
  case ElementId:
    return 10;
  case DataCountId:
    return 11;
  case CodeId:
    return 12;
  case DataId:
    return 13;
  default:
    return 0;
  }
}

llvm::Expected<Limits> limits(Reader &R, bool Memory, const llvm::Twine &What) {
  auto Flags = R.byte(What);
  if (!Flags)
    return Flags.takeError();
  // Bit 0 says a maximum follows, bit 1 that threads share the memory, bit 2
  // that it is addressed with 64-bit indices.
  if (*Flags > (Memory ? 0x07 : 0x05) || (!Memory && (*Flags & 0x02)))
    return R.fail(What + " flags " + hex(*Flags) + " are not known");
  Limits L;
  L.Shared = *Flags & 0x02;
  L.Is64 = *Flags & 0x04;
  const unsigned Bits = L.Is64 ? 64 : 32;
  auto Min = R.unsignedNumber(Bits, What);
  if (!Min)
    return Min.takeError();
  L.Min = *Min;
  if (*Flags & 0x01) {
    auto Max = R.unsignedNumber(Bits, What);
    if (!Max)
      return Max.takeError();
    if (*Max < L.Min)
      return R.fail(What + " maximum is below its minimum");
    L.Max = *Max;
  }
  if (L.Shared && !L.Max)
    return R.fail("a shared memory states no maximum");
  if (Memory) {
    const uint64_t Pages = L.Is64 ? kMaxWasm64MemoryPages : kMaxWasmMemoryPages;
    if (L.Min > Pages || (L.Max && *L.Max > Pages))
      return R.fail(What + " exceeds " + llvm::Twine(Pages) + " pages");
  }
  return L;
}

llvm::Expected<GlobalType> globalType(Reader &R) {
  auto Type = valueType(R, "a global's type");
  if (!Type)
    return Type.takeError();
  auto Mutability = R.byte("a global's mutability");
  if (!Mutability)
    return Mutability.takeError();
  if (*Mutability > 1)
    return R.fail("a global's mutability " + hex(*Mutability) +
                  " is neither 0 nor 1");
  return GlobalType{*Type, *Mutability == 1};
}

/// The state of the module being read.
struct Parse {
  Module M;
  uint32_t DeclaredFunctions = 0;
  std::optional<uint32_t> DataCount;
  bool SawCode = false;
};

/// A constant expression of type \p Type: its instructions run on a stack,
/// then `end` leaves one value. Integer sums, differences and products of
/// numbers are numbers; a global plus or less a number is that global with
/// an addend (extended constant expressions). Anything else fails.
llvm::Expected<ConstantExpr> constant(Reader &R, const Parse &P, ValueType Type,
                                      const llvm::Twine &What) {
  llvm::SmallVector<ConstantExpr, 4> Stack;
  const auto Wrap = [](ConstantExpr &C) {
    if (C.Type == ValueType::I32) {
      C.Value = uint32_t(C.Value);
      C.Addend = uint32_t(C.Addend);
    }
  };
  for (unsigned Steps = 0;; ++Steps) {
    if (Steps > kMaxWasmConstantSteps)
      return R.fail(What + " is longer than the " +
                    llvm::Twine(kMaxWasmConstantSteps) +
                    " instructions this reader evaluates");
    auto Opcode = R.byte(What);
    if (!Opcode)
      return Opcode.takeError();
    ConstantExpr C;
    switch (*Opcode) {
    case kEnd: {
      if (Stack.size() != 1)
        return R.fail(What + " leaves " + llvm::Twine(Stack.size()) +
                      " values, not one");
      if (Stack[0].Type != Type)
        return R.fail(What + " is " + valueTypeName(Stack[0].Type) + ", not " +
                      valueTypeName(Type));
      return Stack[0];
    }
    case 0x41: { // i32.const
      auto V = R.signedNumber(32, What);
      if (!V)
        return V.takeError();
      C.Value = uint32_t(*V);
      C.Type = ValueType::I32;
      break;
    }
    case 0x42: { // i64.const
      auto V = R.signedNumber(64, What);
      if (!V)
        return V.takeError();
      C.Value = uint64_t(*V);
      C.Type = ValueType::I64;
      break;
    }
    case 0x43:   // f32.const
    case 0x44: { // f64.const
      const unsigned Size = *Opcode == 0x43 ? 4 : 8;
      auto Bits = R.take(Size, What);
      if (!Bits)
        return Bits.takeError();
      for (unsigned I = 0; I < Size; ++I)
        C.Value |= uint64_t((*Bits)[I]) << (8 * I);
      C.Type = Size == 4 ? ValueType::F32 : ValueType::F64;
      break;
    }
    case 0x23: { // global.get
      auto Global = R.index(What);
      if (!Global)
        return Global.takeError();
      if (*Global >= P.M.globalCount())
        return R.fail(What + " reads global " + llvm::Twine(*Global) +
                      ", which the module does not have yet");
      C.What = ConstantExpr::Kind::Global;
      C.Value = *Global;
      if (*Global >= P.M.ImportedGlobals) {
        C.Type = P.M.Globals[*Global - P.M.ImportedGlobals].Type.Type;
      } else {
        uint32_t Seen = 0;
        for (const auto &I : P.M.Imports)
          if (I.Kind == ExternalKind::Global && Seen++ == *Global)
            C.Type = I.Global.Type;
      }
      break;
    }
    case 0xD0: { // ref.null
      auto Ref = referenceType(R, What);
      if (!Ref)
        return Ref.takeError();
      C.What = ConstantExpr::Kind::Null;
      C.Type = *Ref;
      break;
    }
    case 0xD2: { // ref.func
      auto Function = R.index(What);
      if (!Function)
        return Function.takeError();
      if (*Function >= P.M.ImportedFunctions + P.DeclaredFunctions)
        return R.fail(What + " refers to function " + llvm::Twine(*Function) +
                      ", which the module does not have");
      C.What = ConstantExpr::Kind::FunctionRef;
      C.Value = *Function;
      C.Type = ValueType::FuncRef;
      break;
    }
    case 0x6A:   // i32.add
    case 0x6B:   // i32.sub
    case 0x6C:   // i32.mul
    case 0x7C:   // i64.add
    case 0x7D:   // i64.sub
    case 0x7E: { // i64.mul
      const ValueType Operands =
          *Opcode < 0x7C ? ValueType::I32 : ValueType::I64;
      const unsigned Operation = (*Opcode - (*Opcode < 0x7C ? 0x6A : 0x7C));
      if (Stack.size() < 2 || Stack[Stack.size() - 2].Type != Operands ||
          Stack.back().Type != Operands)
        return R.fail(What + " has an operation without two " +
                      valueTypeName(Operands) + " operands");
      ConstantExpr B = Stack.pop_back_val(), A = Stack.pop_back_val();
      const bool ANumber = A.What == ConstantExpr::Kind::Number,
                 BNumber = B.What == ConstantExpr::Kind::Number;
      C = A;
      if (Operation == 0 && ANumber && !BNumber) {
        // A number plus a global is the global with that addend.
        C = B;
        C.Addend += A.Value;
      } else if (Operation == 2) {
        if (!ANumber || !BNumber)
          return R.fail(What + " multiplies a global, which this reader "
                               "does not evaluate");
        C.Value = A.Value * B.Value;
      } else if (!BNumber) {
        return R.fail(What + " adds or subtracts two globals, or subtracts "
                             "a global, which this reader does not "
                             "evaluate");
      } else if (ANumber) {
        C.Value = Operation == 0 ? A.Value + B.Value : A.Value - B.Value;
      } else {
        C.Addend = Operation == 0 ? A.Addend + B.Value : A.Addend - B.Value;
      }
      Wrap(C);
      Stack.push_back(C);
      continue;
    }
    default:
      return R.fail(What + " has opcode " + hex(*Opcode) +
                    ", which no constant expression this reader evaluates "
                    "has");
    }
    Stack.push_back(C);
  }
}

llvm::Error typeSection(Reader &R, Parse &P) {
  auto Count = R.count(kMaxWasmTypes, "types");
  if (!Count)
    return Count.takeError();
  for (uint32_t I = 0; I < *Count; ++I) {
    auto Form = R.byte("a type");
    if (!Form)
      return Form.takeError();
    if (*Form != kFunctionForm)
      return R.fail("type " + llvm::Twine(I) + " has form " + hex(*Form) +
                    "; this reader reads function types (0x60) alone, not "
                    "garbage-collected ones");
    FunctionType T;
    for (auto *List : {&T.Params, &T.Results}) {
      const bool Params = List == &T.Params;
      auto N =
          R.count(Params ? kMaxWasmFunctionParams : kMaxWasmFunctionResults,
                  Params ? "parameters" : "results");
      if (!N)
        return N.takeError();
      for (uint32_t J = 0; J < *N; ++J) {
        auto V = valueType(R, Params ? "a parameter" : "a result");
        if (!V)
          return V.takeError();
        List->push_back(*V);
      }
    }
    P.M.Types.push_back(std::move(T));
  }
  return llvm::Error::success();
}

llvm::Expected<uint32_t> typeIndex(Reader &R, const Parse &P,
                                   const llvm::Twine &What) {
  auto Index = R.index(What);
  if (!Index)
    return Index.takeError();
  if (*Index >= P.M.Types.size())
    return R.fail(What + " names type " + llvm::Twine(*Index) + " of " +
                  llvm::Twine(P.M.Types.size()));
  return *Index;
}

llvm::Error readTag(Reader &R, Parse &P) {
  auto Attribute = R.byte("a tag");
  if (!Attribute)
    return Attribute.takeError();
  if (*Attribute != 0)
    return R.fail("a tag's attribute " + hex(*Attribute) +
                  " is not an exception's");
  auto Type = typeIndex(R, P, "a tag");
  if (!Type)
    return Type.takeError();
  if (!P.M.Types[*Type].Results.empty())
    return R.fail("an exception tag cannot have results");
  if (P.M.TagTypes.size() >= kMaxWasmTags)
    return R.fail("too many imported and defined exception tags");
  P.M.TagTypes.push_back(*Type);
  return llvm::Error::success();
}

llvm::Error importSection(Reader &R, Parse &P) {
  auto Count = R.count(kMaxWasmImports, "imports");
  if (!Count)
    return Count.takeError();
  for (uint32_t I = 0; I < *Count; ++I) {
    Import Imp;
    auto ModuleName = R.name("an import's module name");
    if (!ModuleName)
      return ModuleName.takeError();
    auto Name = R.name("an import's name");
    if (!Name)
      return Name.takeError();
    Imp.Module = std::move(*ModuleName);
    Imp.Name = std::move(*Name);
    auto Kind = R.byte("an import's kind");
    if (!Kind)
      return Kind.takeError();
    switch (*Kind) {
    case uint8_t(ExternalKind::Function): {
      auto Type = typeIndex(R, P, "an imported function");
      if (!Type)
        return Type.takeError();
      Imp.TypeIndex = *Type;
      ++P.M.ImportedFunctions;
      break;
    }
    case uint8_t(ExternalKind::Table): {
      auto Element = referenceType(R, "an imported table's elements");
      if (!Element)
        return Element.takeError();
      auto Size = limits(R, /*Memory=*/false, "an imported table's size");
      if (!Size)
        return Size.takeError();
      Imp.Table = {*Element, *Size};
      ++P.M.ImportedTables;
      break;
    }
    case uint8_t(ExternalKind::Memory): {
      auto Size = limits(R, /*Memory=*/true, "an imported memory's size");
      if (!Size)
        return Size.takeError();
      Imp.Memory = *Size;
      ++P.M.ImportedMemories;
      break;
    }
    case uint8_t(ExternalKind::Global): {
      auto Type = globalType(R);
      if (!Type)
        return Type.takeError();
      Imp.Global = *Type;
      ++P.M.ImportedGlobals;
      break;
    }
    case uint8_t(ExternalKind::Tag): {
      if (auto E = readTag(R, P))
        return E;
      ++P.M.ImportedTags;
      Imp.TypeIndex = P.M.TagTypes.back();
      break;
    }
    default:
      return R.fail("import kind " + hex(*Kind) + " is not known");
    }
    Imp.Kind = ExternalKind(*Kind);
    P.M.Imports.push_back(std::move(Imp));
  }
  return llvm::Error::success();
}

llvm::Error functionSection(Reader &R, Parse &P) {
  auto Count = R.count(kMaxWasmFunctions, "functions");
  if (!Count)
    return Count.takeError();
  if (uint64_t(*Count) + P.M.ImportedFunctions > kMaxWasmFunctions)
    return R.fail("the module's functions are more than the " +
                  llvm::Twine(kMaxWasmFunctions) + " this reader reads");
  for (uint32_t I = 0; I < *Count; ++I) {
    auto Type = typeIndex(R, P, "a function");
    if (!Type)
      return Type.takeError();
    Function F;
    F.TypeIndex = *Type;
    P.M.Functions.push_back(std::move(F));
  }
  P.DeclaredFunctions = *Count;
  return llvm::Error::success();
}

llvm::Error tableSection(Reader &R, Parse &P) {
  auto Count = R.count(kMaxWasmTables, "tables");
  if (!Count)
    return Count.takeError();
  for (uint32_t I = 0; I < *Count; ++I) {
    auto Element = referenceType(R, "a table's elements");
    if (!Element)
      return Element.takeError();
    auto Size = limits(R, /*Memory=*/false, "a table's size");
    if (!Size)
      return Size.takeError();
    P.M.Tables.push_back({*Element, *Size});
  }
  return llvm::Error::success();
}

llvm::Error memorySection(Reader &R, Parse &P) {
  auto Count = R.count(kMaxWasmMemories, "memories");
  if (!Count)
    return Count.takeError();
  for (uint32_t I = 0; I < *Count; ++I) {
    auto Size = limits(R, /*Memory=*/true, "a memory's size");
    if (!Size)
      return Size.takeError();
    P.M.Memories.push_back(*Size);
  }
  return llvm::Error::success();
}

llvm::Error tagSection(Reader &R, Parse &P) {
  auto Count = R.count(kMaxWasmTags, "tags");
  if (!Count)
    return Count.takeError();
  for (uint32_t I = 0; I < *Count; ++I)
    if (auto E = readTag(R, P))
      return E;
  return llvm::Error::success();
}

llvm::Error globalSection(Reader &R, Parse &P) {
  auto Count = R.count(kMaxWasmGlobals, "globals");
  if (!Count)
    return Count.takeError();
  for (uint32_t I = 0; I < *Count; ++I) {
    auto Type = globalType(R);
    if (!Type)
      return Type.takeError();
    auto Init = constant(R, P, Type->Type, "a global's initializer");
    if (!Init)
      return Init.takeError();
    P.M.Globals.push_back({*Type, *Init});
  }
  return llvm::Error::success();
}

llvm::Error exportSection(Reader &R, Parse &P) {
  auto Count = R.count(kMaxWasmExports, "exports");
  if (!Count)
    return Count.takeError();
  llvm::StringSet<> Names;
  for (uint32_t I = 0; I < *Count; ++I) {
    Export E;
    auto Name = R.name("an export's name");
    if (!Name)
      return Name.takeError();
    if (!Names.insert(*Name).second)
      return R.fail("export name \"" + *Name + "\" comes twice");
    E.Name = std::move(*Name);
    auto Kind = R.byte("an export's kind");
    if (!Kind)
      return Kind.takeError();
    if (*Kind > uint8_t(ExternalKind::Tag))
      return R.fail("export kind " + hex(*Kind) + " is not known");
    E.Kind = ExternalKind(*Kind);
    auto Index = R.index("an export's index");
    if (!Index)
      return Index.takeError();
    E.Index = *Index;
    uint64_t Bound = 0;
    switch (E.Kind) {
    case ExternalKind::Function:
      Bound = P.M.ImportedFunctions + P.DeclaredFunctions;
      break;
    case ExternalKind::Table:
      Bound = P.M.ImportedTables + P.M.Tables.size();
      break;
    case ExternalKind::Memory:
      Bound = P.M.ImportedMemories + P.M.Memories.size();
      break;
    case ExternalKind::Global:
      Bound = P.M.globalCount();
      break;
    case ExternalKind::Tag:
      Bound = P.M.TagTypes.size();
      break;
    }
    if (E.Index >= Bound)
      return R.fail("export \"" + E.Name + "\" names " +
                    externalKindName(E.Kind) + " " + llvm::Twine(E.Index) +
                    ", which the module does not have");
    P.M.Exports.push_back(std::move(E));
  }
  return llvm::Error::success();
}

llvm::Error startSection(Reader &R, Parse &P) {
  auto Function = R.index("the start function");
  if (!Function)
    return Function.takeError();
  if (*Function >= P.M.ImportedFunctions + P.DeclaredFunctions)
    return R.fail("the start function " + llvm::Twine(*Function) +
                  " is not in the module");
  const FunctionType *Type = P.M.functionType(*Function);
  if (!Type || !Type->Params.empty() || !Type->Results.empty())
    return R.fail("the start function takes or returns values");
  P.M.Start = *Function;
  return llvm::Error::success();
}

llvm::Expected<uint32_t> functionIndex(Reader &R, const Parse &P,
                                       const llvm::Twine &What) {
  auto Index = R.index(What);
  if (!Index)
    return Index.takeError();
  if (*Index >= P.M.ImportedFunctions + P.DeclaredFunctions)
    return R.fail(What + " names function " + llvm::Twine(*Index) +
                  ", which the module does not have");
  return *Index;
}

llvm::Error elementSection(Reader &R, Parse &P) {
  auto Count = R.count(kMaxWasmElementSegments, "element segments");
  if (!Count)
    return Count.takeError();
  for (uint32_t I = 0; I < *Count; ++I) {
    auto Flags = R.index("an element segment's flags");
    if (!Flags)
      return Flags.takeError();
    if (*Flags > 7)
      return R.fail("element segment flags " + hex(*Flags) + " are not known");
    ElementSegment S;
    // Bit 0: passive or declarative; bit 1: a table index (active) or
    // declarative; bit 2: expressions instead of function indices.
    const bool NotActive = *Flags & 1, Second = *Flags & 2,
               Expressions = *Flags & 4;
    S.Placement = !NotActive ? ElementSegment::Mode::Active
                  : Second   ? ElementSegment::Mode::Declarative
                             : ElementSegment::Mode::Passive;
    if (!NotActive) {
      if (Second) {
        auto Table = R.index("an element segment's table");
        if (!Table)
          return Table.takeError();
        S.Table = *Table;
      }
      if (S.Table >= P.M.ImportedTables + P.M.Tables.size())
        return R.fail("an element segment names table " + llvm::Twine(S.Table) +
                      ", which the module does not "
                      "have");
      auto Offset = constant(R, P, ValueType::I32, "an element offset");
      if (!Offset)
        return Offset.takeError();
      S.Offset = *Offset;
    }
    if (NotActive || Second) {
      if (Expressions) {
        auto Type = referenceType(R, "an element segment's type");
        if (!Type)
          return Type.takeError();
        S.Type = *Type;
      } else {
        auto Kind = R.byte("an element segment's kind");
        if (!Kind)
          return Kind.takeError();
        if (*Kind != 0)
          return R.fail("element kind " + hex(*Kind) + " is not funcref's");
      }
    }
    auto N = R.count(kMaxWasmTableElements, "elements");
    if (!N)
      return N.takeError();
    for (uint32_t J = 0; J < *N; ++J) {
      if (!Expressions) {
        auto Function = functionIndex(R, P, "an element");
        if (!Function)
          return Function.takeError();
        S.Functions.push_back(*Function);
        continue;
      }
      auto Element = constant(R, P, S.Type, "an element");
      if (!Element)
        return Element.takeError();
      if (Element->What == ConstantExpr::Kind::FunctionRef)
        S.Functions.push_back(uint32_t(Element->Value));
      else if (Element->What == ConstantExpr::Kind::Null)
        S.Functions.push_back(std::nullopt);
      else
        return R.fail("an element is a global's reference, which this reader "
                      "does not follow");
    }
    P.M.Elements.push_back(std::move(S));
  }
  return llvm::Error::success();
}

llvm::Error codeSection(Reader &R, Parse &P) {
  auto Count = R.count(kMaxWasmFunctions, "function bodies");
  if (!Count)
    return Count.takeError();
  if (*Count != P.DeclaredFunctions)
    return R.fail(llvm::Twine(*Count) + " function bodies for " +
                  llvm::Twine(P.DeclaredFunctions) + " functions");
  for (uint32_t I = 0; I < *Count; ++I) {
    auto Size = R.unsignedNumber(32, "a function body's size");
    if (!Size)
      return Size.takeError();
    if (*Size > kMaxWasmFunctionBodyBytes)
      return R.fail("function body " + llvm::Twine(I) + " of " +
                    llvm::Twine(*Size) + " bytes is larger than the " +
                    llvm::Twine(kMaxWasmFunctionBodyBytes) +
                    " this reader reads");
    Function &F = P.M.Functions[I];
    F.BodyOffset = R.offset();
    F.BodySize = *Size;
    auto Body = R.take(*Size, "a function body");
    if (!Body)
      return Body.takeError();
    Reader B(*Body, F.BodyOffset);
    auto Runs = B.count(kMaxWasmFunctionLocals, "local declarations");
    if (!Runs)
      return Runs.takeError();
    uint64_t Locals = P.M.Types[F.TypeIndex].Params.size();
    for (uint32_t J = 0; J < *Runs; ++J) {
      auto N = B.unsignedNumber(32, "a run of locals");
      if (!N)
        return N.takeError();
      Locals += *N;
      if (Locals > kMaxWasmFunctionLocals)
        return B.fail(
            "function body " + llvm::Twine(I) + " has more than the " +
            llvm::Twine(kMaxWasmFunctionLocals) + " locals this reader reads");
      auto Type = valueType(B, "a local");
      if (!Type)
        return Type.takeError();
      if (*N)
        F.Locals.push_back({uint32_t(*N), *Type});
    }
    F.CodeOffset = B.offset();
    if (B.done() || Body->back() != kEnd)
      return B.fail("function body " + llvm::Twine(I) +
                    " does not end with end");
  }
  P.SawCode = true;
  return llvm::Error::success();
}

llvm::Error dataSection(Reader &R, Parse &P) {
  auto Count = R.count(kMaxWasmDataSegments, "data segments");
  if (!Count)
    return Count.takeError();
  if (P.DataCount && *P.DataCount != *Count)
    return R.fail(llvm::Twine(*Count) +
                  " data segments where the data count "
                  "section says " +
                  llvm::Twine(*P.DataCount));
  for (uint32_t I = 0; I < *Count; ++I) {
    auto Flags = R.index("a data segment's flags");
    if (!Flags)
      return Flags.takeError();
    if (*Flags > 2)
      return R.fail("data segment flags " + hex(*Flags) + " are not known");
    DataSegment S;
    S.Active = *Flags != 1;
    if (*Flags == 2) {
      auto Memory = R.index("a data segment's memory");
      if (!Memory)
        return Memory.takeError();
      S.Memory = *Memory;
    }
    if (S.Active) {
      const Limits *Memory = P.M.memory(S.Memory);
      if (!Memory)
        return R.fail("a data segment names memory " + llvm::Twine(S.Memory) +
                      ", which the module does not have");
      auto Offset =
          constant(R, P, Memory->Is64 ? ValueType::I64 : ValueType::I32,
                   "a data segment's offset");
      if (!Offset)
        return Offset.takeError();
      S.Offset = *Offset;
    }
    auto Size = R.unsignedNumber(32, "a data segment's size");
    if (!Size)
      return Size.takeError();
    S.FileOffset = R.offset();
    S.Size = *Size;
    if (auto Bytes = R.take(*Size, "a data segment"); !Bytes)
      return Bytes.takeError();
    P.M.Data.push_back(std::move(S));
  }
  return llvm::Error::success();
}

/// The name section's module and function names. A problem stops it without
/// failing the module, since the section is custom.
void nameSection(llvm::ArrayRef<uint8_t> Bytes, uint64_t Base, Parse &P) {
  Reader R(Bytes, Base);
  const auto Problem = [&](llvm::Error E) {
    P.M.NameProblems.push_back(llvm::toString(std::move(E)));
  };
  while (!R.done()) {
    auto Id = R.byte("a name subsection");
    if (!Id)
      return Problem(Id.takeError());
    auto Size = R.unsignedNumber(32, "a name subsection's size");
    if (!Size)
      return Problem(Size.takeError());
    const uint64_t Start = R.offset();
    auto Contents = R.take(*Size, "a name subsection");
    if (!Contents)
      return Problem(Contents.takeError());
    Reader S(*Contents, Start);
    if (*Id == 0) {
      auto Name = S.name("the module's name");
      if (!Name)
        return Problem(Name.takeError());
      P.M.Name = std::move(*Name);
    } else if (*Id == 1) {
      auto Count = S.count(kMaxWasmFunctions, "function names");
      if (!Count)
        return Problem(Count.takeError());
      for (uint32_t I = 0; I < *Count; ++I) {
        auto Index = S.index("a named function");
        if (!Index)
          return Problem(Index.takeError());
        auto Name = S.name("a function's name");
        if (!Name)
          return Problem(Name.takeError());
        if (*Index >= P.M.functionCount())
          return Problem(S.fail("the name section names function " +
                                llvm::Twine(*Index) + " of " +
                                llvm::Twine(P.M.functionCount())));
        P.M.FunctionNames[*Index] = std::move(*Name);
      }
    }
    // Local, label and other names are not read.
  }
}

} // namespace

llvm::StringRef valueTypeName(ValueType Type) {
  switch (Type) {
  case ValueType::I32:
    return "i32";
  case ValueType::I64:
    return "i64";
  case ValueType::F32:
    return "f32";
  case ValueType::F64:
    return "f64";
  case ValueType::V128:
    return "v128";
  case ValueType::FuncRef:
    return "funcref";
  case ValueType::ExternRef:
    return "externref";
  }
  return "?";
}

std::string valueTypeWithArticle(ValueType Type) {
  const llvm::StringRef Name = valueTypeName(Type);
  const bool Vowel = Type == ValueType::I32 || Type == ValueType::I64 ||
                     Type == ValueType::F32 || Type == ValueType::F64 ||
                     Type == ValueType::ExternRef;
  return (Vowel ? "an " : "a ") + Name.str();
}

bool isNumberType(ValueType Type) {
  return Type == ValueType::I32 || Type == ValueType::I64 ||
         Type == ValueType::F32 || Type == ValueType::F64;
}

unsigned numberTypeBytes(ValueType Type) {
  assert(isNumberType(Type) && "a number type's bytes");
  return Type == ValueType::I32 || Type == ValueType::F32 ? 4 : 8;
}

llvm::StringRef externalKindName(ExternalKind Kind) {
  switch (Kind) {
  case ExternalKind::Function:
    return "func";
  case ExternalKind::Table:
    return "table";
  case ExternalKind::Memory:
    return "memory";
  case ExternalKind::Global:
    return "global";
  case ExternalKind::Tag:
    return "tag";
  }
  return "?";
}

uint64_t Function::declaredLocals() const {
  uint64_t Count = 0;
  for (const LocalRun &Run : Locals)
    Count += Run.Count;
  return Count;
}

const FunctionType *Module::functionType(uint32_t Index) const {
  const auto Type = functionTypeIndex(Index);
  return Type ? &Types[*Type] : nullptr;
}

std::optional<uint32_t> Module::functionTypeIndex(uint32_t Index) const {
  if (const Import *Imported = importedFunction(Index))
    return Imported->TypeIndex;
  if (Index < ImportedFunctions ||
      Index - ImportedFunctions >= Functions.size())
    return std::nullopt;
  return Functions[Index - ImportedFunctions].TypeIndex;
}

const Limits *Module::memory(uint32_t Index) const {
  if (Index >= ImportedMemories)
    return Index - ImportedMemories < Memories.size()
               ? &Memories[Index - ImportedMemories]
               : nullptr;
  uint32_t Seen = 0;
  for (const Import &I : Imports)
    if (I.Kind == ExternalKind::Memory && Seen++ == Index)
      return &I.Memory;
  return nullptr;
}

const TableType *Module::table(uint32_t Index) const {
  if (Index >= ImportedTables)
    return Index - ImportedTables < Tables.size()
               ? &Tables[Index - ImportedTables]
               : nullptr;
  uint32_t Seen = 0;
  for (const Import &I : Imports)
    if (I.Kind == ExternalKind::Table && Seen++ == Index)
      return &I.Table;
  return nullptr;
}

const Import *Module::importedFunction(uint32_t Index) const {
  if (Index >= ImportedFunctions)
    return nullptr;
  uint32_t Seen = 0;
  for (const Import &I : Imports)
    if (I.Kind == ExternalKind::Function && Seen++ == Index)
      return &I;
  return nullptr;
}

std::optional<uint32_t> elementBase(const ConstantExpr &Offset,
                                    std::optional<GlobalBinding> Binding) {
  if (Offset.What == ConstantExpr::Kind::Number)
    return uint32_t(Offset.Value);
  if (Offset.What == ConstantExpr::Kind::Global && Binding &&
      Binding->Index == Offset.Value)
    return Binding->Value + uint32_t(Offset.Addend);
  return std::nullopt;
}

llvm::Expected<uint32_t>
initialTableFunction(const Module &M, uint32_t Table, uint32_t Slot,
                     std::optional<GlobalBinding> Binding) {
  const auto *T = M.table(Table);
  auto Fail = [&](const llvm::Twine &Message) {
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "table " + llvm::Twine(Table) + " slot " +
                                       llvm::Twine(Slot) + ": " + Message);
  };
  if (!T || T->Element != ValueType::FuncRef)
    return Fail("no such function table");
  const bool Imported = Table < M.ImportedTables;
  const uint64_t Bound =
      Imported ? T->Size.Max.value_or(uint64_t(1) << 32) : T->Size.Min;
  if (Slot >= Bound)
    return Fail("out of bounds");
  for (auto It = M.Elements.rbegin(); It != M.Elements.rend(); ++It) {
    if (It->Placement != ElementSegment::Mode::Active || It->Table != Table ||
        It->Functions.empty())
      continue;
    auto Base = elementBase(It->Offset, Binding);
    if (!Base)
      return Fail("unresolved element offset (global " +
                  llvm::Twine(It->Offset.Value) + ")");
    if (*Base > Bound || It->Functions.size() > Bound - *Base)
      return Fail("element segment out of bounds");
    if (Slot < *Base || Slot - *Base >= It->Functions.size())
      continue;
    const auto &Target = It->Functions[Slot - *Base];
    if (!Target)
      return Fail("null reference");
    return *Target;
  }
  return Fail(Imported ? "unknown imported slot" : "uninitialized slot");
}

bool isWasmModule(llvm::ArrayRef<uint8_t> Bytes) {
  return Bytes.size() >= 8 &&
         std::equal(kMagic.begin(), kMagic.end(), Bytes.begin());
}

llvm::Expected<Module> parseModule(llvm::ArrayRef<uint8_t> Bytes) {
  Reader R(Bytes, 0);
  if (!isWasmModule(Bytes))
    return R.fail("no \\0asm signature");
  if (Bytes.size() > kMaxWasmModuleBytes)
    return R.fail("the module is larger than the " +
                  llvm::Twine(kMaxWasmModuleBytes) +
                  " bytes this reader "
                  "reads");
  const uint32_t Version = uint32_t(Bytes[4]) | uint32_t(Bytes[5]) << 8 |
                           uint32_t(Bytes[6]) << 16 | uint32_t(Bytes[7]) << 24;
  if (Version != kVersion)
    return R.fail("version " + llvm::Twine(Version) +
                  " is not the binary format's version 1 (a component?)");
  if (auto Header = R.take(8, "the header"); !Header)
    return Header.takeError();
  Parse P;
  unsigned LastRank = 0;
  while (!R.done()) {
    auto Id = R.byte("a section id");
    if (!Id)
      return Id.takeError();
    auto Size = R.unsignedNumber(32, "a section's size");
    if (!Size)
      return Size.takeError();
    const uint64_t Start = R.offset();
    auto Contents = R.take(*Size, "a section");
    if (!Contents)
      return Contents.takeError();
    Reader S(*Contents, Start);
    if (*Id == CustomId) {
      auto Name = S.name("a custom section's name");
      if (!Name)
        return Name.takeError();
      CustomSection C{std::move(*Name), S.offset(), S.left()};
      if (C.Name == "name")
        nameSection(Contents->drop_front(C.Offset - Start), C.Offset, P);
      P.M.Customs.push_back(std::move(C));
      continue;
    }
    const unsigned Rank = sectionRank(*Id);
    if (!Rank)
      return S.fail("section id " + llvm::Twine(unsigned(*Id)) +
                    " is not known");
    if (Rank <= LastRank)
      return S.fail("section id " + llvm::Twine(unsigned(*Id)) +
                    " comes twice or out of order");
    LastRank = Rank;
    llvm::Error E = llvm::Error::success();
    switch (*Id) {
    case TypeId:
      E = typeSection(S, P);
      break;
    case ImportId:
      E = importSection(S, P);
      break;
    case FunctionId:
      E = functionSection(S, P);
      break;
    case TableId:
      E = tableSection(S, P);
      break;
    case MemoryId:
      E = memorySection(S, P);
      break;
    case TagId:
      E = tagSection(S, P);
      break;
    case GlobalId:
      E = globalSection(S, P);
      break;
    case ExportId:
      E = exportSection(S, P);
      break;
    case StartId:
      E = startSection(S, P);
      break;
    case ElementId:
      E = elementSection(S, P);
      break;
    case DataCountId: {
      auto Count = S.index("the data count");
      if (!Count)
        return Count.takeError();
      P.DataCount = *Count;
      break;
    }
    case CodeId:
      E = codeSection(S, P);
      break;
    case DataId:
      E = dataSection(S, P);
      break;
    }
    if (E)
      return std::move(E);
    if (!S.done())
      return S.fail("section id " + llvm::Twine(unsigned(*Id)) + " has " +
                    llvm::Twine(S.left()) + " bytes past its contents");
  }
  if (P.DeclaredFunctions && !P.SawCode)
    return R.fail(llvm::Twine(P.DeclaredFunctions) +
                  " functions but no code section");
  if (P.DataCount && *P.DataCount && P.M.Data.empty())
    return R.fail("the data count section says " + llvm::Twine(*P.DataCount) +
                  " data segments but no data section follows");
  std::map<std::pair<std::vector<ValueType>, std::vector<ValueType>>, uint32_t>
      First;
  for (uint32_t T = 0; T < P.M.Types.size(); ++T)
    P.M.TypeIdentities.push_back(
        First.try_emplace({P.M.Types[T].Params, P.M.Types[T].Results}, T)
            .first->second);
  return std::move(P.M);
}

} // namespace neverd::wasm

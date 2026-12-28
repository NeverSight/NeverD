//===- WasmModuleTests.cpp - Reading WebAssembly modules ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reading WebAssembly modules: each section, malformed modules, names and
/// constant expressions, from modules the tests encode.
//===----------------------------------------------------------------------===//

#include "WasmModuleWriter.h"
#include "gtest/gtest.h"

#include "neverd/loader/Wasm/WasmModule.h"

#include "llvm/Support/Error.h"

#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

using namespace neverd::wasm;

namespace {

using namespace wasm_test;

/// Imports `env.puts` (i32) -> i32 and `env.memory`, defines `add` (i32,
/// i32) -> i32 and an unexported function with two i64 locals and one f64,
/// a table holding add, a global, a data segment at 1024 and names.
Bytes sample() {
  const Bytes Types =
      section(1, vec({Bytes{FuncType} + vec({{I32}, {I32}}) + vec({{I32}}),
                      Bytes{FuncType} + vec({{I32}}) + vec({{I32}}),
                      Bytes{FuncType} + vec({}) + vec({})}));
  const Bytes Imports =
      section(2, vec({name("env") + name("puts") + Bytes{0x00, 0x01},
                      name("env") + name("memory") + Bytes{0x02, 0x00, 0x01}}));
  const Bytes Functions = section(3, vec({{0x00}, {0x02}}));
  const Bytes Tables = section(4, vec({{0x70, 0x01, 0x01, 0x01}}));
  const Bytes Globals =
      section(6, vec({Bytes{I32, 0x01, 0x41} + signedLEB(66560) + Bytes{End}}));
  const Bytes Exports = section(7, vec({name("add") + Bytes{0x00, 0x01},
                                        name("stack") + Bytes{0x03, 0x00}}));
  const Bytes Elements =
      section(9, vec({Bytes{0x00, 0x41, 0x01, End} + vec({{0x01}})}));
  // add: local.get 0, local.get 1, i32.add, end.
  const Bytes Add = body({}, {0x20, 0x00, 0x20, 0x01, 0x6A, End});
  const Bytes Idle =
      body({unsignedLEB(2) + Bytes{I64}, unsignedLEB(1) + Bytes{F64}}, {End});
  const Bytes Code = section(10, vec({Add, Idle}));
  const Bytes Data = section(11, vec({Bytes{0x00, 0x41} + signedLEB(1024) +
                                      Bytes{End} + name("hello")}));
  const Bytes Names =
      section(0, name("name") + section(0, name("sample")) +
                     section(1, vec({unsignedLEB(0) + name("puts"),
                                     unsignedLEB(1) + name("add"),
                                     unsignedLEB(2) + name("idle")})));
  return header() + Types + Imports + Functions + Tables + Globals + Exports +
         Elements + Code + Data + Names;
}

std::string failure(const Bytes &Module) {
  auto Parsed = parseModule(Module);
  return Parsed ? std::string() : llvm::toString(Parsed.takeError());
}

TEST(WasmModule, InitialTableSlotTracksTheLastActiveWrite) {
  auto Parsed = parseModule(sample());
  ASSERT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
  auto &M = *Parsed;
  auto Fail = [&](unsigned Slot) {
    auto Result = initialTableFunction(M, 0, Slot);
    EXPECT_FALSE(bool(Result));
    return llvm::toString(Result.takeError());
  };
  EXPECT_NE(Fail(0).find("out of bounds"), std::string::npos);
  M.Tables[0].Size.Min = 4;
  M.Tables[0].Size.Max = 4;
  auto F = initialTableFunction(M, 0, 1);
  ASSERT_TRUE(bool(F)) << llvm::toString(F.takeError());
  EXPECT_EQ(*F, 1u);
  EXPECT_NE(Fail(0).find("uninitialized"), std::string::npos);
  auto Dynamic = M.Elements.front();
  Dynamic.Offset.What = ConstantExpr::Kind::Global;
  Dynamic.Offset.Value = 2;
  Dynamic.Offset.Addend = 1;
  Dynamic.Functions = {2};
  M.Elements.push_back(Dynamic);
  EXPECT_NE(Fail(1).find("unresolved"), std::string::npos);
  auto Bound = initialTableFunction(M, 0, 1, GlobalBinding{2, 0});
  ASSERT_TRUE(bool(Bound)) << llvm::toString(Bound.takeError());
  EXPECT_EQ(*Bound, 2u);
  M.Elements.push_back(M.Elements.front());
  M.Elements.back().Functions = {std::nullopt};
  EXPECT_NE(Fail(1).find("null"), std::string::npos);
  M.Elements.back().Placement = ElementSegment::Mode::Passive;
  EXPECT_NE(Fail(1).find("unresolved"), std::string::npos);
  M.Elements.pop_back();
  M.Elements.back().Table = 1;
  auto Original = initialTableFunction(M, 0, 1);
  ASSERT_TRUE(bool(Original)) << llvm::toString(Original.takeError());
  EXPECT_EQ(*Original, 1u);
}

TEST(WasmModule, ReadsEverySectionOfAModule) {
  const Bytes Module = sample();
  auto Parsed = parseModule(Module);
  ASSERT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
  const auto &M = *Parsed;
  ASSERT_EQ(M.Types.size(), 3u);
  EXPECT_EQ(M.Types[0].Params,
            (std::vector<ValueType>{ValueType::I32, ValueType::I32}));
  ASSERT_EQ(M.Imports.size(), 2u);
  EXPECT_EQ(M.Imports[0].Module, "env");
  EXPECT_EQ(M.Imports[0].Name, "puts");
  EXPECT_EQ(M.Imports[1].Kind, ExternalKind::Memory);
  EXPECT_EQ(M.Imports[1].Memory.Min, 1u);
  EXPECT_EQ(M.ImportedFunctions, 1u);
  EXPECT_EQ(M.functionCount(), 3u);
  // Function 1 is the first the module defines.
  ASSERT_TRUE(M.functionType(1));
  EXPECT_EQ(M.functionType(1)->Results,
            (std::vector<ValueType>{ValueType::I32}));
  EXPECT_EQ(M.importedFunction(0), &M.Imports[0]);
  EXPECT_EQ(M.importedFunction(1), nullptr);
  ASSERT_EQ(M.Functions.size(), 2u);
  // add's code is its four instructions and end.
  const Function &Add = M.Functions[0];
  EXPECT_EQ(Add.CodeOffset, Add.BodyOffset + 1);
  EXPECT_EQ(Add.BodyOffset + Add.BodySize - Add.CodeOffset, 6u);
  EXPECT_EQ(Module[Add.CodeOffset], 0x20);
  EXPECT_EQ(Module[Add.BodyOffset + Add.BodySize - 1], End);
  EXPECT_EQ(M.Functions[1].declaredLocals(), 3u);
  ASSERT_EQ(M.Functions[1].Locals.size(), 2u);
  EXPECT_EQ(M.Functions[1].Locals[0].Type, ValueType::I64);
  ASSERT_EQ(M.Tables.size(), 1u);
  EXPECT_EQ(M.Tables[0].Size.Max, std::optional<uint64_t>(1));
  ASSERT_EQ(M.Globals.size(), 1u);
  EXPECT_TRUE(M.Globals[0].Type.Mutable);
  EXPECT_EQ(M.Globals[0].Init.Value, 66560u);
  ASSERT_EQ(M.Exports.size(), 2u);
  EXPECT_EQ(M.Exports[0].Name, "add");
  EXPECT_EQ(M.Exports[0].Index, 1u);
  ASSERT_EQ(M.Elements.size(), 1u);
  EXPECT_EQ(M.Elements[0].Offset.Value, 1u);
  EXPECT_EQ(M.Elements[0].Functions,
            (std::vector<std::optional<uint32_t>>{1u}));
  ASSERT_EQ(M.Data.size(), 1u);
  EXPECT_EQ(M.Data[0].Offset.Value, 1024u);
  EXPECT_EQ(std::string(Module.begin() + M.Data[0].FileOffset,
                        Module.begin() + M.Data[0].FileOffset + M.Data[0].Size),
            "hello");
  EXPECT_EQ(M.Name, "sample");
  EXPECT_EQ(M.FunctionNames.at(1), "add");
  EXPECT_EQ(M.FunctionNames.at(2), "idle");
  EXPECT_TRUE(M.NameProblems.empty());
  ASSERT_EQ(M.Customs.size(), 1u);
  EXPECT_EQ(M.Customs[0].Name, "name");
}

TEST(WasmModule, MalformedModulesFailWithWhereAndWhy) {
  EXPECT_NE(failure(Bytes{'M', 'Z', 0, 0, 0, 0, 0, 0}).find("signature"),
            std::string::npos);
  EXPECT_NE(
      failure({0x00, 0x61, 0x73, 0x6D, 0x0D, 0x00, 0x01, 0x00}).find("version"),
      std::string::npos);
  // A type section after the function section.
  EXPECT_NE(failure(header() + section(3, vec({})) + section(1, vec({})))
                .find("out of order"),
            std::string::npos);
  EXPECT_NE(failure(header() + section(14, {})).find("not known"),
            std::string::npos);
  // A count of six LEB128 bytes, and one whose fifth byte sets bit 35.
  EXPECT_NE(failure(header() + section(1, {0x80, 0x80, 0x80, 0x80, 0x80, 0x00}))
                .find("longer than a 32-bit"),
            std::string::npos);
  EXPECT_NE(failure(header() + section(1, {0x80, 0x80, 0x80, 0x80, 0x10}))
                .find("past 32"),
            std::string::npos);
  // A garbage-collected structure type.
  EXPECT_NE(failure(header() + section(1, vec({{0x5F, 0x00}})))
                .find("function types"),
            std::string::npos);
  const Bytes Type = section(1, vec({Bytes{FuncType} + vec({}) + vec({})}));
  // Two functions, one body.
  EXPECT_NE(failure(header() + Type + section(3, vec({{0x00}, {0x00}})) +
                    section(10, vec({body({}, {End})})))
                .find("1 function bodies for 2 functions"),
            std::string::npos);
  // A body whose code does not end with end.
  EXPECT_NE(failure(header() + Type + section(3, vec({{0x00}})) +
                    section(10, vec({body({}, {0x01})})))
                .find("does not end with end"),
            std::string::npos);
  // An export of a function the module does not have.
  EXPECT_NE(failure(header() + Type +
                    section(7, vec({name("f") + Bytes{0x00, 0x05}})))
                .find("does not have"),
            std::string::npos);
  // A section that says it is longer than the file.
  EXPECT_NE(failure(header() + Bytes{0x01, 0x10, 0x00}).find("runs past"),
            std::string::npos);
  // Functions declared and no code.
  EXPECT_NE(failure(header() + Type + section(3, vec({{0x00}})))
                .find("no code section"),
            std::string::npos);
}

TEST(WasmModule, ANameSectionProblemNamesNoMoreButKeepsTheModule) {
  // The name section names function 7 of 3, then nothing more is read.
  Bytes Module = sample();
  Module = Module +
           section(0, name("name") +
                          section(1, vec({unsignedLEB(7) + name("ghost")})));
  auto Parsed = parseModule(Module);
  ASSERT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
  ASSERT_EQ(Parsed->NameProblems.size(), 1u);
  EXPECT_NE(Parsed->NameProblems[0].find("function 7 of 3"), std::string::npos);
  EXPECT_EQ(Parsed->FunctionNames.count(7), 0u);
}

TEST(WasmModule, SignedConstantsReadTheirSign) {
  // A global initialized to -1 and one to INT32_MIN.
  const Bytes Globals = section(
      6, vec({Bytes{I32, 0x00, 0x41} + signedLEB(-1) + Bytes{End},
              Bytes{I32, 0x00, 0x41} + signedLEB(INT32_MIN) + Bytes{End},
              Bytes{I64, 0x00, 0x42} + signedLEB(INT64_MIN) + Bytes{End}}));
  auto Parsed = parseModule(header() + Globals);
  ASSERT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
  EXPECT_EQ(Parsed->Globals[0].Init.Value, 0xFFFFFFFFu);
  EXPECT_EQ(Parsed->Globals[1].Init.Value, 0x80000000u);
  EXPECT_EQ(Parsed->Globals[2].Init.Value, 0x8000000000000000u);
  // An i32 constant whose fifth byte does not repeat its sign.
  EXPECT_NE(
      failure(header() + section(6, vec({Bytes{I32, 0x00, 0x41, 0xFF, 0xFF,
                                               0xFF, 0xFF, 0x4F, End}})))
          .find("sign"),
      std::string::npos);
}

TEST(WasmModule, ExtendedConstantsAreAGlobalAndAnAddend) {
  // A data segment at an imported base plus 16, and a global of 2 * 3 + 4.
  const Bytes Imports =
      section(2, vec({name("env") + name("base") + Bytes{0x03, I32, 0x00},
                      name("env") + name("memory") + Bytes{0x02, 0x00, 0x01}}));
  const Bytes Globals = section(6, vec({Bytes{I32, 0x00, 0x41, 0x02, 0x41, 0x03,
                                              0x6C, 0x41, 0x04, 0x6A, End}}));
  const Bytes Data = section(
      11, vec({Bytes{0x00, 0x23, 0x00, 0x41, 0x10, 0x6A, End} + name("x")}));
  auto Parsed = parseModule(header() + Imports + Globals + Data);
  ASSERT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
  EXPECT_EQ(Parsed->Globals[0].Init.What, ConstantExpr::Kind::Number);
  EXPECT_EQ(Parsed->Globals[0].Init.Value, 10u);
  const ConstantExpr &Offset = Parsed->Data[0].Offset;
  EXPECT_EQ(Offset.What, ConstantExpr::Kind::Global);
  EXPECT_EQ(Offset.Value, 0u);
  EXPECT_EQ(Offset.Addend, 16u);
  // A product with a global is not evaluated.
  EXPECT_NE(
      failure(header() + Imports +
              section(11, vec({Bytes{0x00, 0x23, 0x00, 0x41, 0x10, 0x6C, End} +
                               name("x")})))
          .find("multiplies a global"),
      std::string::npos);
}

} // namespace

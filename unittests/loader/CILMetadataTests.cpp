//===- CILMetadataTests.cpp - Reading CLI assemblies ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reading a CLI assembly's metadata (ECMA-335 partition II): its tables,
/// heaps, signatures and method bodies, from the fixture a C# compiler
/// built (unittests/Inputs/cil), and malformed copies of it.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/loader/CIL/CILMetadata.h"
#include "neverd/loader/CIL/CILNames.h"
#include "neverd/loader/CIL/CILSignature.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

using namespace neverd::cil;

namespace {

/// The fixture's bytes.
std::vector<uint8_t> fixture() {
  const auto Path = std::filesystem::path(__FILE__).parent_path() /
                    "../Inputs/cil/Methods.dll";
  auto Buffer = llvm::MemoryBuffer::getFile(Path.string(), /*IsText=*/false,
                                            /*RequiresNullTerminator=*/false);
  if (!Buffer)
    return {};
  const llvm::StringRef Bytes = (*Buffer)->getBuffer();
  return std::vector<uint8_t>(Bytes.begin(), Bytes.end());
}

/// Why reading \p Bytes fails, or empty when it does not.
std::string failure(const std::vector<uint8_t> &Bytes) {
  auto M = readMetadata(Bytes);
  if (M)
    return {};
  return llvm::toString(M.takeError());
}

/// The file offset of the PE optional header's data directory \p Index.
size_t dataDirectory(const std::vector<uint8_t> &Bytes, unsigned Index) {
  uint32_t PE = 0;
  std::memcpy(&PE, Bytes.data() + 0x3C, 4);
  const size_t Optional = PE + 24;
  const uint16_t Magic = Bytes[Optional] | Bytes[Optional + 1] << 8;
  return Optional + (Magic == 0x20B ? 112 : 96) + 8 * Index;
}

} // namespace

TEST(CILMetadata, ReadsTheTablesHeapsAndBodiesOfAnAssembly) {
  const std::vector<uint8_t> Bytes = fixture();
  ASSERT_FALSE(Bytes.empty());
  EXPECT_TRUE(isCLIAssembly(Bytes));
  auto M = readMetadata(Bytes);
  ASSERT_TRUE(bool(M)) << llvm::toString(M.takeError());
  EXPECT_EQ(M->Version, "v4.0.30319");
  EXPECT_EQ(M->EntryPointToken, 0u);
  EXPECT_EQ(M->rows(Table::TypeDef), 10u);
  EXPECT_EQ(M->rows(Table::MethodDef), 84u);
  EXPECT_EQ(M->rows(Table::Field), 15u);
  EXPECT_EQ(M->rows(Table::MemberRef), 10u);
  // The types in declaration order, then the class the compiler adds to
  // keep L's delegate.
  const char *Types[] = {"<Module>", "Mode", "Counter", "Holder", "Shape",
                         "Square",   "Op",   "Pair",    "L"};
  for (uint32_t R = 1; R <= 9; ++R)
    EXPECT_EQ(rowTypeName(*M, RowRef{Table::TypeDef, R}), Types[R - 1]);
  EXPECT_EQ(tokenName(*M, 0x0A000008), "System.Console::WriteLine");
  EXPECT_EQ(tokenName(*M, 0x0A000007), "System.Object::.ctor");
  // Each method's signature, as C# declares it, and its body.
  const auto Row = [&](llvm::StringRef Name) {
    for (uint32_t R = 1; R <= M->rows(Table::MethodDef); ++R)
      if (tokenName(*M, 0x06000000 | R) == Name)
        return R;
    return 0u;
  };
  EXPECT_EQ(methodDeclaration(*M, Row("L::Add")),
            "public static int L::Add(int a, int b)");
  EXPECT_EQ(methodDeclaration(*M, Row("L::Next")),
            "public static Mode L::Next(Mode m)");
  EXPECT_EQ(methodDeclaration(*M, Row("L::.cctor")),
            "private static void L::.cctor()");
  EXPECT_EQ(methodDeclaration(*M, Row("Square::Corners")),
            "public virtual int Square::Corners()");
  // A delegate's methods the runtime provides, without a body: they are
  // runtime managed (II.23.1.11).
  constexpr uint32_t Runtime = 0x0003;
  for (uint32_t R = 1; R <= M->rows(Table::MethodDef); ++R) {
    SCOPED_TRACE(R);
    const bool Provided =
        (M->cell(Table::MethodDef, R, 1) & Runtime) == Runtime;
    EXPECT_EQ(Provided, tokenName(*M, 0x06000000 | R).starts_with("Op::"));
    if (Provided) {
      EXPECT_EQ(M->cell(Table::MethodDef, R, 0), 0u);
      continue;
    }
    auto Body = M->methodBody(M->cell(Table::MethodDef, R, 0));
    ASSERT_TRUE(bool(Body)) << llvm::toString(Body.takeError());
    EXPECT_FALSE(Body->Code.empty());
  }
  // L::Add's tiny body: ldarg.0, ldarg.1, add, ret.
  auto Add = M->methodBody(M->cell(Table::MethodDef, Row("L::Add"), 0));
  ASSERT_TRUE(bool(Add));
  EXPECT_EQ(std::vector<uint8_t>(Add->Code.begin(), Add->Code.end()),
            (std::vector<uint8_t>{0x02, 0x03, 0x58, 0x2A}));
  EXPECT_TRUE(Add->Clauses.empty());
  // L::Guarded catches a DivideByZeroException.
  auto Guarded = M->methodBody(M->cell(Table::MethodDef, Row("L::Guarded"), 0));
  ASSERT_TRUE(bool(Guarded));
  ASSERT_EQ(Guarded->Clauses.size(), 1u);
  EXPECT_EQ(Guarded->Clauses[0].Flags, ExceptionClause::Kind::Catch);
  EXPECT_EQ(tokenName(*M, Guarded->Clauses[0].ClassTokenOrFilterOffset),
            "System.DivideByZeroException");
  // The string L::Hello loads, and an enum's underlying type.
  auto Hello = M->userString(1);
  ASSERT_TRUE(bool(Hello)) << llvm::toString(Hello.takeError());
  EXPECT_EQ(*Hello, "hello, CIL");
  auto Units = M->userStringUnits(1);
  ASSERT_TRUE(bool(Units));
  EXPECT_EQ(Units->size(), 10u);
  SigType Mode;
  Mode.Kind = ElementType::ValueType;
  Mode.Type = RowRef{Table::TypeDef, 2};
  EXPECT_EQ(underlyingType(*M, Mode).Kind, ElementType::U1);
}

TEST(CILMetadata, MalformedAssembliesFailWithWhereAndWhy) {
  const std::vector<uint8_t> Bytes = fixture();
  ASSERT_FALSE(Bytes.empty());
  EXPECT_NE(failure({}).find("not a PE image"), std::string::npos);
  EXPECT_NE(failure({'M', 'Z', 0, 0}).find("not a PE image"),
            std::string::npos);
  // A PE image without the CLI header's data directory.
  {
    std::vector<uint8_t> Native = Bytes;
    std::memset(Native.data() + dataDirectory(Native, 14), 0, 8);
    EXPECT_FALSE(isCLIAssembly(Native));
    EXPECT_NE(failure(Native).find("no CLI header"), std::string::npos)
        << failure(Native);
  }
  // The metadata root without its signature.
  {
    std::vector<uint8_t> Unsigned = Bytes;
    const auto Root =
        std::search(Unsigned.begin(), Unsigned.end(), "BSJB", "BSJB" + 4);
    ASSERT_NE(Root, Unsigned.end());
    *Root = 'X';
    const std::string Why = failure(Unsigned);
    EXPECT_NE(Why.find("no BSJB metadata signature"), std::string::npos) << Why;
    EXPECT_NE(Why.find("at 0x"), std::string::npos) << Why;
  }
  // A file cut anywhere reads as the whole file does or fails, and one cut
  // inside its metadata fails.
  const auto Root = std::search(Bytes.begin(), Bytes.end(), "BSJB", "BSJB" + 4);
  ASSERT_NE(Root, Bytes.end());
  const size_t Metadata = size_t(Root - Bytes.begin());
  for (size_t Size = 0; Size < Bytes.size(); Size += 7) {
    SCOPED_TRACE(Size);
    auto Cut = readMetadata(llvm::ArrayRef(Bytes).take_front(Size));
    if (!Cut) {
      llvm::consumeError(Cut.takeError());
      continue;
    }
    EXPECT_GT(Size, Metadata + 0x100);
    EXPECT_EQ(Cut->rows(Table::MethodDef), 84u);
  }
  EXPECT_TRUE(failure(Bytes).empty());
}

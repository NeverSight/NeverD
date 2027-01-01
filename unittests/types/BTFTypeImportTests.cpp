//===- BTFTypeImportTests.cpp - Local kernel type graphs
//-------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/types/BTFKernelInfo.h"
#include "neverd/types/BTFTypeImport.h"
#include "neverd/types/Limits.h"
#include "neverd/types/LocalTypes.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

using namespace neverd::types;

namespace {
constexpr char Names[] =
    "\0int\0node\0next\0flags\0count\0code\0big\0callback\0signed char";

std::vector<uint8_t> section(std::initializer_list<uint32_t> Words,
                             llvm::StringRef Strings = {Names, sizeof(Names)}) {
  const uint32_t N = Words.size() * 4;
  std::vector<uint8_t> Buf(24 + N);
  auto Write = [&](size_t At, uint32_t X) {
    llvm::support::endian::write32le(Buf.data() + At, X);
  };
  Write(0, 0x1eb9f);
  Write(4, 24);
  Write(12, N);
  Write(16, N);
  Write(20, Strings.size());
  size_t At = 24;
  for (uint32_t W : Words) {
    Write(At, W);
    At += 4;
  }
  Buf.insert(Buf.end(), Strings.begin(), Strings.end());
  return Buf;
}
} // namespace

TEST(BTFTypeImport, BitmapSignatureAndPerCPUShareTheValidatedTable) {
  constexpr char Str[] = "\0word\0_find_next_bit\0.data..percpu\0cpu0";
  llvm::StringRef Strings(Str, sizeof(Str));
  for (unsigned Width : {4, 8}) {
    for (bool Flat : {false, true}) {
      auto Data = section(
          {
              1,  0x01000000, Width, Width * 8, // 1 unsigned word
              0,  0x0a000000, 1,                // 2 const word
              0,  0x02000000, 2,                // 3 pointer
              1,  0x08000000, 1,                // 4 typedef
              0,  0x0d000003, 4,     0,         3, 0,
              1,  0,          4,        // 5 (const word *, word, word)
              6,  0x0c000001, 5,        // 6 global function
              35, 0x0e000000, 1,     1, // 7 global cpu0
              21, 0x0f000001, 16,    7,         0, Width, // 8 DATASEC
          },
          Strings);
      if (Flat)
        Data.insert(Data.begin(), 3, 0);
      auto Info = llvm::cantFail(readBTFKernelInfo(Data, Flat, Width));
      EXPECT_EQ(Info.NextBitArgs, 3u);
      ASSERT_TRUE(Info.PerCPU);
      ASSERT_EQ(Info.PerCPU->Variables.size(), 1u);
      EXPECT_EQ(Info.PerCPU->Variables[0].Name, "cpu0");
      EXPECT_EQ(Info.PerCPU->Variables[0].Size, Width);
      EXPECT_FALSE(llvm::cantFail(readBTFKernelInfo(Data, Flat, 12 - Width))
                       .NextBitArgs);
    }
    auto Combined =
        section(
            {
                1, 0x01000000, Width,      Width * 8, 0, 0x02000000, 1,
                0, 0x0d000006, 1,          0,         2, 0,          2,
                0, 1,          0,          1,         0, 1,          0,
                1, 6,          0x0c000000, 3, // older producers can mark all
                                              // functions static
            },
            Strings);
    auto Info = llvm::cantFail(readBTFKernelInfo(Combined, false, Width));
    EXPECT_EQ(Info.NextBitArgs, 6u);
    EXPECT_FALSE(Info.PerCPU);
  }
}

TEST(BTFTypeImport, BitmapSelectionRequiresAnExactDefinition) {
  constexpr char Str[] = "\0word\0_find_next_bit";
  llvm::StringRef Strings(Str, sizeof(Str));
  auto Data = section(
      {
          1, 0x01000000, 8, 64,                // word 0
          0, 0x02000000, 1,                    // word 4
          0, 0x0d000003, 1, 0,  2, 0, 1, 0, 1, // word 7
          6, 0x0c000001, 3,                    // word 16
          1, 0x0c000001, 3,                    // word 19
      },
      Strings);
  ASSERT_EQ(llvm::cantFail(readBTFKernelInfo(Data, false, 8)).NextBitArgs, 3u);
  auto Change = [&](unsigned At, uint32_t Value) {
    auto Copy = Data;
    llvm::support::endian::write32le(Copy.data() + 24 + At * 4, Value);
    return readBTFKernelInfo(Copy, false, 8);
  };
  EXPECT_FALSE(llvm::cantFail(Change(3, 0x01000040)).NextBitArgs); // signed
  EXPECT_FALSE(
      llvm::cantFail(Change(3, 32)).NextBitArgs); // only half of the word
  EXPECT_FALSE(llvm::cantFail(Change(6, 2)).NextBitArgs); // pointer to pointer
  EXPECT_FALSE(llvm::cantFail(Change(9, 2)).NextBitArgs); // pointer result
  EXPECT_FALSE(
      llvm::cantFail(Change(11, 1)).NextBitArgs); // first parameter is a word
  EXPECT_FALSE(llvm::cantFail(Change(13, 2))
                   .NextBitArgs); // second pointer in short form
  EXPECT_FALSE(llvm::cantFail(Change(15, 0)).NextBitArgs);          // variadic
  EXPECT_FALSE(llvm::cantFail(Change(17, 0x0c000002)).NextBitArgs); // external
  EXPECT_FALSE(llvm::cantFail(Change(19, 6)).NextBitArgs); // two definitions
  auto Invalid = Change(11, 6);
  ASSERT_FALSE(bool(Invalid));
  llvm::consumeError(Invalid.takeError());
  auto Short = section({1, 0x01000000, 8, 64, 0, 0x02000000, 1, 0, 0x0d000002,
                        1, 0, 2, 0, 1, 6, 0x0c000001, 3},
                       Strings);
  EXPECT_FALSE(llvm::cantFail(readBTFKernelInfo(Short, false, 8)).NextBitArgs);
}

TEST(BTFTypeImport, LinkedVariablesUseTheirDataSectionOffsets) {
  auto Data = section({1,  0x01000000, 4, 0x01000020, 10, 0x0e000000, 1,  1,
                       15, 0x0e000000, 1, 0,          5,  0x0f000002, 16, 2,
                       12, 4,          3, 0,          4});
  for (bool Flat : {false, true}) {
    SCOPED_TRACE(Flat);
    if (Flat)
      Data.insert(Data.begin(), 3, 0);
    auto D = llvm::cantFail(readBTFDataSection(Data, Flat, "node"));
    ASSERT_TRUE(D);
    EXPECT_EQ(D->Size, 16u);
    ASSERT_EQ(D->Variables.size(), 2u);
    EXPECT_EQ(D->Variables[0].Name, "flags");
    EXPECT_EQ(D->Variables[0].Offset, 0u);
    EXPECT_EQ(D->Variables[1].Name, "next");
    EXPECT_EQ(D->Variables[1].Offset, 12u);
    EXPECT_EQ(D->Variables[1].Size, 4u);
    EXPECT_FALSE(llvm::cantFail(readBTFDataSection(Data, Flat, "int")));
  }
}

TEST(BTFTypeImport, InvalidDataSectionsCannotDescribeStorage) {
  auto Reject = [](std::initializer_list<uint32_t> Words) {
    auto Data = section(Words);
    auto Read = readBTFDataSection(Data, false, "node");
    ASSERT_FALSE(bool(Read));
    llvm::consumeError(Read.takeError());
  };
  // An unresolved section, a non-variable ID and an external declaration.
  Reject({5, 0x0f000000, 0});
  Reject({1, 0x01000000, 4, 0x01000020, 5, 0x0f000001, 4, 1, 0, 4});
  Reject({1, 0x01000000, 4, 0x01000020, 10, 0x0e000000, 1, 2, 5, 0x0f000001, 4,
          2, 0, 4});
  Reject({5, 0x0f000001, 4, 7, 0, 4});
  Reject({5, 0x0f000000, 4, 5, 0x0f000000, 8});
  for (uint32_t Offset : {1u, 4u, 0xfffffffdu})
    Reject({1, 0x01000000, 4, 0x01000020, 10, 0x0e000000, 1, 1, 5, 0x0f000001,
            4, 2, Offset, 4});
  Reject({1, 0x01000000, 4, 0x01000020, 10, 0x0e000000, 1, 1, 5, 0x0f000002, 16,
          2, 4, 4, 2, 2, 4});
}

TEST(BTFTypeImport, StandaloneModuleUsesLocalIDsAndDefersSplitTables) {
  auto Full =
      section({1, 0x01000000, 4, 0x01000020, 5, 0x04000001, 4, 10, 1, 0});
  EXPECT_EQ(moduleBTFKind(Full), BTFModuleKind::Standalone);
  for (auto Model : {DataModel::ILP32, DataModel::LP64}) {
    TypeLibrary L(Model);
    auto Stats = importModuleBTFTypes(Full, L);
    ASSERT_TRUE(bool(Stats)) << llvm::toString(Stats.takeError());
    ASSERT_EQ(Stats->Structs, 1u);
    ASSERT_NE(L.find("node"), nullptr);
    EXPECT_EQ(L.find("node")->Origin, TypeOrigin::BTF);

    // Split tables can use only kernel strings or start with a local name.
    for (auto Names : {llvm::StringRef(), llvm::StringRef("module\0", 7)}) {
      TypeLibrary Waiting(Model);
      auto Split = section({5, 0x04000001, 4, 10, 1, 0}, Names);
      EXPECT_EQ(moduleBTFKind(Split), BTFModuleKind::Split);
      auto Deferred = importModuleBTFTypes(Split, Waiting);
      ASSERT_TRUE(bool(Deferred)) << llvm::toString(Deferred.takeError());
      EXPECT_EQ(Waiting.size(), 0u);
    }
  }

  Full.pop_back();
  TypeLibrary Invalid(DataModel::LP64);
  EXPECT_EQ(moduleBTFKind(Full), BTFModuleKind::Invalid);
  auto Failed = importModuleBTFTypes(Full, Invalid);
  EXPECT_FALSE(bool(Failed));
  llvm::consumeError(Failed.takeError());
}

TEST(BTFTypeImport, StandaloneModulePreservesGCCForwardEnumIDs) {
  // ID 1 is an incomplete enum declaration. The member uses ID 2,
  // so omitting the declaration must not renumber any later type.
  auto Full = section({15, 0x06000000, 0, 1, 0x01000000, 4, 0x01000020, 5,
                       0x04000001, 4, 10, 2, 0});
  for (auto Model : {DataModel::ILP32, DataModel::LP64}) {
    TypeLibrary L(Model);
    auto Stats = importModuleBTFTypes(Full, L);
    ASSERT_TRUE(bool(Stats)) << llvm::toString(Stats.takeError());
    EXPECT_EQ(Stats->Structs, 1u);
    EXPECT_EQ(Stats->Enums, 0u);
    EXPECT_FALSE(L.find("flags"));
    ASSERT_TRUE(L.find("node"));
    EXPECT_EQ(L.find("node")->Record->Members.size(), 1u);

    TypeLibrary Kernel(Model);
    auto Bad = importBTFTypes(Full, Kernel, false);
    EXPECT_FALSE(bool(Bad));
    llvm::consumeError(Bad.takeError());
    EXPECT_EQ(Kernel.size(), 0u);
  }
  // A separate definition still supplies its own width and enumerators.
  auto Complete = section({15, 0x06000000, 0, 15, 0x06000001, 4, 21, 7});
  TypeLibrary Both(DataModel::LP64);
  auto Stats = importModuleBTFTypes(Complete, Both);
  ASSERT_TRUE(bool(Stats)) << llvm::toString(Stats.takeError());
  ASSERT_EQ(Stats->Enums, 1u);
  ASSERT_TRUE(Both.find("flags"));
  EXPECT_EQ(Both.find("flags")->Enum->Values.front().Value, 7u);

  for (auto Broken :
       {section({0, 0x06000000, 0}),         // unnamed
        section({15, 0x86000000, 0}),        // signed
        section({15, 0x13000000, 0}),        // enum64
        section({15, 0x06000001, 0, 21, 1}), // value with no storage
        section({15, 0x06000000, 0, 5, 0x04000001, 4, 10, 1, 0}),
        section({0, 0x03000000, 0, 2, 0, 1, 15, 0x06000000, 0}),
        section({15, 0x06000000, 0, 21, 0x08000000, 1, 15, 0x06000001, 4, 21,
                 7})}) {
    TypeLibrary L(DataModel::LP64);
    auto Bad = importModuleBTFTypes(Broken, L);
    EXPECT_FALSE(bool(Bad));
    llvm::consumeError(Bad.takeError());
    EXPECT_EQ(L.size(), 0u);
  }
}

TEST(BTFTypeImport, CallbackCanNameAnIncompleteEnumWithoutGuessingItsSize) {
  for (auto Model : {DataModel::ILP32, DataModel::LP64}) {
    unsigned Width = pointerBytes(Model);
    // Mirrors fwnode_operations.device_get_dma_attr in GCC -O0 output.
    // A second field of the same struct points to the enum directly.
    auto Data = section({
        0,         0x0d000001, 4,          10, 4, // 1 prototype
        0,         0x02000000, 1,                 // 2 callback pointer
        0,         0x02000000, 4,                 // 3 enum pointer
        15,        0x06000000, 0,                 // 4 incomplete enum
        5,         0x04000002, 2 * Width,  36, 2,  0, 10, 3,
        8 * Width, 15,         0x06000001, 4,  21, 7 // unrelated complete
                                                     // definition
    });
    TypeLibrary L(Model);
    auto Stats = importModuleBTFTypes(Data, L);
    ASSERT_TRUE(bool(Stats)) << llvm::toString(Stats.takeError());
    ASSERT_EQ(Stats->Enums, 1u);
    ASSERT_TRUE(L.find("node"));
    const auto &Members = L.find("node")->Record->Members;
    ASSERT_EQ(Members.size(), 2u);
    EXPECT_EQ(L.sizeOf(*Members[0].Type), Width);
    EXPECT_EQ(L.sizeOf(*Members[1].Type), Width);
    const auto &F = Members[0].Type->Element->Function;
    ASSERT_TRUE(F);
    ASSERT_EQ(F->Params.size(), 1u);
    EXPECT_EQ(F->Return->NamedKind, TypeKind::Enum);
    EXPECT_EQ(F->Return->Name, "flags__btf_4");
    EXPECT_EQ(F->Return, F->Params[0].Type);
    EXPECT_EQ(F->Return, Members[1].Type->Element);
    EXPECT_FALSE(L.sizeOf(*F->Return));
  }
}

TEST(BTFTypeImport, SplitTypesUseBothStringTablesAndOneIDSpace) {
  constexpr uint32_t Start = sizeof(Names);
  constexpr char Extra[] = "device\0owner\0state\0on\0notify\0target";
  const auto Base =
      section({1, 0x01000000, 4, 0x01000020, 5, 0x04000001, 4, 15, 1, 0});
  // ID 3 points forward to the module's device, whose owner is a
  // kernel node. The module uses both base and local member names.
  const auto Module = section(
      {0, 0x02000000, 4,          Start, 0x04000002, 16,         Start + 7,
       2, 0,          10,         3,     64,         Start + 13, 0x06000001,
       4, Start + 19, 1,          0,     0x0d000001, 1,          Start + 29,
       3, 0,          0x02000000, 6,     Start + 22, 0x08000000, 7},
      {Extra, sizeof(Extra)});
  for (bool Flat : {false, true}) {
    TypeLibrary L(DataModel::LP64);
    std::vector<uint8_t> Kernel(Flat ? 37 : 0, 0xab);
    Kernel.insert(Kernel.end(), Base.begin(), Base.end());
    auto Stats = importSplitBTFTypes(Kernel, Module, L, Flat);
    ASSERT_TRUE(bool(Stats)) << llvm::toString(Stats.takeError());
    EXPECT_EQ(Stats->Structs, 2u);
    ASSERT_NE(L.find("device"), nullptr);
    const auto &D = *L.find("device");
    EXPECT_EQ(D.Origin, TypeOrigin::BTF);
    ASSERT_TRUE(D.Record);
    ASSERT_EQ(D.Record->Members.size(), 2u);
    const auto &M = D.Record->Members;
    EXPECT_EQ(M[0].Name, "owner");
    EXPECT_EQ(M[0].Type->Name, "node");
    EXPECT_EQ(M[1].Name, "next");
    EXPECT_EQ(M[1].BitOffset, 64u);
    EXPECT_EQ(M[1].Type->Element->Name, "device");
    ASSERT_NE(L.find("state"), nullptr);
    EXPECT_EQ(L.find("state")->Enum->Values.front().Name, "on");
    ASSERT_NE(L.find("notify"), nullptr);
    auto F = L.find("notify")->Target->Element->Function;
    ASSERT_TRUE(F);
    ASSERT_EQ(F->Params.size(), 1u);
    EXPECT_EQ(F->Params[0].Name, "target");
    EXPECT_EQ(F->Params[0].Type->Element->Name, "device");
  }
}

TEST(BTFTypeImport, SplitCanUseOnlyBaseStrings) {
  const auto Base = section({1, 0x01000000, 4, 0x01000020});
  // Type 2 and its member both use base string offsets. The member uses
  // base type 1. The split string section starts at EOF.
  const auto Module = section({5, 0x04000001, 4, 10, 1, 0}, "");
  for (bool Flat : {false, true}) {
    SCOPED_TRACE(Flat);
    auto Kernel = Base;
    if (Flat)
      Kernel.insert(Kernel.begin(), 3, 0);
    TypeLibrary L(DataModel::LP64);
    auto Stats = importSplitBTFTypes(Kernel, Module, L, Flat);
    ASSERT_TRUE(bool(Stats)) << llvm::toString(Stats.takeError());
    EXPECT_EQ(Stats->Structs, 1u);
    auto *T = L.find("node");
    ASSERT_TRUE(T && T->Record);
    ASSERT_EQ(T->Record->Members.size(), 1u);
    EXPECT_EQ(T->Record->Members[0].Name, "next");
  }
}

TEST(BTFTypeImport, DistilledBaseRelocatesStringsTypesAndForwardReferences) {
  // The compact dictionary uses [node, int]. The actual kernel uses
  // [int, pointer, node], with different offsets for both strings.
  constexpr char Compact[] = "\0node\0int";
  constexpr uint32_t S = sizeof(Compact);
  constexpr char Local[] = "device\0next\0state\0on\0notify\0target";
  const auto Base = section({1, 0x01000000, 4, 0x01000020, 0, 0x02000000, 1, 5,
                             0x04000001, 4, 15, 1, 0});
  const auto Dict = section({1, 0x04000000, 4, 6, 0x01000000, 4, 0x01000020},
                            {Compact, sizeof(Compact)});
  auto Module = section(
      {0, 0x02000000, 4, // 3 pointer to the module's own device
       S, 0x04000002, 16,         1,          1,     0,          S + 7,
       3, 64,         S + 12,     0x06000001, 4,     S + 18,     1,
       0, 0x0d000001, 2,          S + 28,     3,     0,          0x02000000,
       6, S + 21,     0x08000000, 7,          S + 7, 0x0e000000, 4,
       1, S + 12,     0x0f000001, 16,         9,     0,          16},
      {Local, sizeof(Local)});
  const auto Original = Module;
  for (auto Model : {DataModel::ILP32, DataModel::LP64}) {
    for (bool Flat : {false, true}) {
      TypeLibrary L(Model);
      std::vector<uint8_t> Kernel(Flat ? 37 : 0, 0xab);
      Kernel.insert(Kernel.end(), Base.begin(), Base.end());
      auto Stats = importDistilledBTFTypes(Kernel, Dict, Module, L, Flat);
      ASSERT_TRUE(bool(Stats)) << llvm::toString(Stats.takeError());
      ASSERT_NE(L.find("device"), nullptr);
      const auto &Members = L.find("device")->Record->Members;
      ASSERT_EQ(Members.size(), 2u);
      EXPECT_EQ(Members[0].Name, "node");
      EXPECT_EQ(Members[0].Type->Name, "node");
      EXPECT_EQ(Members[1].Name, "next");
      EXPECT_EQ(Members[1].Type->Element->Name, "device");
      ASSERT_NE(L.find("state"), nullptr);
      EXPECT_EQ(L.find("state")->Enum->Values.front().Name, "on");
      ASSERT_NE(L.find("notify"), nullptr);
      auto F = L.find("notify")->Target->Element->Function;
      ASSERT_TRUE(F);
      ASSERT_EQ(F->Params.size(), 1u);
      EXPECT_EQ(F->Params[0].Name, "target");
      EXPECT_EQ(F->Params[0].Type->Element->Name, "device");
      EXPECT_EQ(L.sizeOf(*F->Return), 4u);
      EXPECT_EQ(Module, Original);
    }
  }
}

TEST(BTFTypeImport, DistilledRecordsRespectStorageAndRejectAmbiguity) {
  constexpr uint32_t S = sizeof(Names);
  const auto Base = section({5, 0x04000000, 8});
  const auto Dict = section({5, 0x04000000, 4});
  const auto Pointer =
      section({0, 0x02000000, 1, S, 0x08000000, 2}, {"ref", 4});
  auto Reject = [](const auto &Kernel, const auto &Dictionary,
                   const auto &Module) {
    TypeLibrary L(DataModel::LP64);
    auto Stats = importDistilledBTFTypes(Kernel, Dictionary, Module, L, false);
    ASSERT_FALSE(bool(Stats));
    llvm::consumeError(Stats.takeError());
    EXPECT_EQ(L.size(), 0u);
  };
  // A pointer can refer to a uniquely named record whose size changed.
  for (auto D : {Dict, section({5, 0x07000000, 0})}) {
    TypeLibrary L(DataModel::LP64);
    auto Stats = importDistilledBTFTypes(Base, D, Pointer, L, false);
    ASSERT_TRUE(bool(Stats)) << llvm::toString(Stats.takeError());
    ASSERT_NE(L.find("ref"), nullptr);
    EXPECT_EQ(L.sizeOf(*L.find("ref")->Target->Element), 8u);
  }
  // Storing the same type in a record fixes its size, even through a
  // qualifier and an array. A size can also disambiguate repeated tags.
  const auto Array = section(
      {0, 0x0a000000, 1, 0, 0x03000000, 0, 2, 1, 2, S, 0x04000001, 8, 5, 3, 0},
      {"holder", 7});
  Reject(Base, Dict, Array);
  const auto Two = section({5, 0x04000000, 8, 5, 0x04000000, 4});
  TypeLibrary L(DataModel::LP64);
  auto Stats = importDistilledBTFTypes(Two, Dict, Array, L, false);
  ASSERT_TRUE(bool(Stats)) << llvm::toString(Stats.takeError());
  ASSERT_NE(L.find("holder"), nullptr);
  EXPECT_EQ(L.sizeOf(*L.find("holder")->Record->Members[0].Type), 8u);
  Reject(section({5, 0x04000000, 4, 5, 0x04000000, 4}), Dict, Pointer);
  Reject(section({5, 0x05000000, 4}), Dict, Pointer);
  Reject(Base, section({5, 0x87000000, 0}), Pointer);
  Reject(Base, section({0, 0x04000000, 8}), Pointer);
  Reject(Base, section({5, 0x02000000, 0}), Pointer);
  Reject(Base, Dict, section({0, 0x02000000, 3}, ""));
  Reject(Base, Dict, section({S, 0x04000001, 8, 1, 1, 0}, {"mod", 4}));
  auto Trailing = Dict;
  Trailing.push_back(0);
  Reject(Base, Trailing, Pointer);
}

TEST(BTFTypeImport, InvalidSplitCannotRepairOrPublishTheBase) {
  constexpr uint32_t Start = sizeof(Names);
  const auto Base = section({5, 0x04000000, 8});
  const auto Module = section({Start, 0x04000000, 8}, {"extra", 6});
  auto Reject = [](const auto &Kernel, const auto &Split, bool Flat = false) {
    TypeLibrary L(DataModel::LP64);
    auto Stats = importSplitBTFTypes(Kernel, Split, L, Flat);
    ASSERT_FALSE(bool(Stats));
    llvm::consumeError(Stats.takeError());
    EXPECT_EQ(L.size(), 0u);
  };
  Reject(Base, Base);
  Reject(Module, Base);
  Reject(section({0, 0x02000000, 0}, ""), Module);
  Reject(Base, section({Start, 0x04000000, 4}, ""));
  Reject(Base, section({5, 0x04000001, 8, Start, 1, 0}, ""));
  auto Extra = section({0, 0x02000000, 1}, "");
  Extra.push_back(0);
  Reject(Base, Extra);
  Reject(std::vector<uint8_t>(24, 0), Module, true);
  auto Two = Base;
  Two.insert(Two.end(), Base.begin(), Base.end());
  Reject(Two, Module, true);
  auto Truncated = Module;
  Truncated.pop_back();
  Reject(Base, Truncated);
  Reject(Base, section({Start + 6, 0x04000000, 8}, {"extra", 6}));
  Reject(Base, section({Start, 0x04000001, 8, 10, 3, 0}, {"extra", 6}));
  Reject(Base, section({Start, 0x04000001, 8, Start + 6, 1, 0}, {"extra", 6}));
  // Neither a missing type nor a missing member name in the kernel
  // may be satisfied by data from the module.
  Reject(section({5, 0x04000001, 8, 10, 2, 0}), Module);
  Reject(section({1, 0x01000000, 4, 0x01000020, 5, 0x04000001, 4, Start, 1, 0}),
         Module);
}

TEST(BTFTypeImport, ForwardEdgesAnonymousUnionBitfieldsAndWideEnumerators) {
  auto Data = section({1,          0x01000000, 4,          0x01000020, // 1 int
                       0,          0x02000000, 3, // 2 pointer to the later node
                       5,          0x84000003, 16, // 3 struct node
                       10,         2,          0,          15,
                       1,          0x03000043, 0,          4,
                       96,         0,          0x05000001, 4,
                       21,         1,          0, // 4 anonymous union
                       27,         0x13000001, 8,          32,
                       7,          3, // 5 unsigned enum64
                       0,          0x0d000002, 1,          10,
                       2,          0,          0, // 6 int (node *, ...)
                       0,          0x02000000, 6,          36,
                       0x08000000, 7});
  Data.insert(Data.begin(), 33, 0x41);
  TypeLibrary L(DataModel::LP64);
  auto Stats = importBTFTypes(Data, L, true);
  ASSERT_TRUE(static_cast<bool>(Stats)) << llvm::toString(Stats.takeError());
  EXPECT_EQ(Stats->Structs, 1u);
  ASSERT_NE(L.find("node"), nullptr);
  const auto &N = *L.find("node");
  EXPECT_EQ(N.Origin, TypeOrigin::BTF);
  ASSERT_EQ(N.Record->Members.size(), 3u);
  const auto &M = N.Record->Members;
  EXPECT_EQ(M[0].Type->Element->Name, "node");
  EXPECT_EQ(M[0].Type->PointerBytes, 8u);
  EXPECT_EQ(M[1].BitWidth, 3u);
  EXPECT_EQ(M[1].BitOffset, 67u);
  EXPECT_EQ(M[1].StorageBitOffset, 64u);
  ASSERT_TRUE(M[2].isAnonymous());
  EXPECT_TRUE(M[2].Type->Record->Union);
  EXPECT_EQ(M[2].Type->Record->Members.front().Name, "count");
  ASSERT_NE(L.find("code"), nullptr);
  EXPECT_EQ(L.find("code")->Enum->Values.front().Value, 0x300000007ULL);
  ASSERT_NE(L.find("callback"), nullptr);
  auto F = L.find("callback")->Target->Element->Function;
  ASSERT_TRUE(F);
  EXPECT_TRUE(F->Variadic);
  ASSERT_EQ(F->Params.size(), 1u);
  EXPECT_EQ(F->Params.front().Type->Element->Name, "node");
}

TEST(BTFTypeImport, SameSpellingDoesNotRedirectPointersAcrossUnits) {
  auto Data = section({5, 0x04000000, 8, 5, 0x04000000, 12, 0, 0x02000000, 2,
                       36, 0x08000000, 3});
  TypeLibrary L(DataModel::ILP32);
  auto Stats = importBTFTypes(Data, L, false);
  ASSERT_TRUE(static_cast<bool>(Stats)) << llvm::toString(Stats.takeError());
  EXPECT_EQ(Stats->Conflicts.size(), 1u);
  EXPECT_EQ(L.find("node")->Record->Size, 8u);
  const auto Ref = L.find("callback")->Target;
  EXPECT_EQ(Ref->PointerBytes, 4u);
  EXPECT_EQ(L.find(Ref->Element->Name)->Record->Size, 12u);
}

TEST(BTFTypeImport, RecordAndEnumSharingATagKeepTheirOwnIdentities) {
  auto Data = section(
      {5, 0x06000001, 4, 32, 7, 5, 0x04000001, 4, 15, 1, 0, 5, 0x08000000, 2});
  TypeLibrary L(DataModel::LP64);
  auto Stats = importBTFTypes(Data, L, false);
  ASSERT_TRUE(static_cast<bool>(Stats)) << llvm::toString(Stats.takeError());
  ASSERT_NE(L.find("node"), nullptr);
  const auto &N = *L.find("node");
  ASSERT_TRUE(N.Record);
  EXPECT_TRUE(N.TypedefNamed);
  ASSERT_EQ(N.Record->Members.size(), 1u);
  auto *E = L.find(N.Record->Members.front().Type->Name);
  ASSERT_NE(E, nullptr);
  ASSERT_TRUE(E->Enum);
  EXPECT_EQ(E->Enum->Values.front().Value, 7u);
}

TEST(BTFTypeImport, EmbeddedCallTableBorrowsOnlyItsOwnExtent) {
  const auto Payload = section({5, 0x04000000, 8});
  // Partial magic at EOF, wrong version/flags, and overlapping first
  // bytes must not hide the unaligned table or authorize another one.
  std::vector<uint8_t> Image{0x9f, 0xeb, 2, 0, 0x9f, 0xeb, 1, 1};
  Image.resize(31, 0x9f);
  auto None = embeddedBTF(Image);
  ASSERT_TRUE(static_cast<bool>(None));
  EXPECT_TRUE(None->empty());
  Image.insert(Image.end(), Payload.begin(), Payload.end());
  Image.insert(Image.end(), {0x9f, 0xeb, 1});
  auto Only = embeddedBTF(Image);
  ASSERT_TRUE(static_cast<bool>(Only));
  EXPECT_EQ(Only->data(), Image.data() + 31);
  EXPECT_EQ(Only->size(), Payload.size());
  auto Index = indexBTFIntegerCalls(*Only, 8);
  ASSERT_TRUE(static_cast<bool>(Index));
}

TEST(BTFTypeImport, InvalidOrAmbiguousInputPublishesNothing) {
  auto Good = section({5, 0x04000000, 8});
  auto Reject = [](const auto &Data, bool Flat = false) {
    TypeLibrary L(DataModel::LP64);
    auto Stats = importBTFTypes(Data, L, Flat);
    EXPECT_FALSE(static_cast<bool>(Stats));
    if (!Stats)
      llvm::consumeError(Stats.takeError());
    EXPECT_EQ(L.size(), 0u);
  };
  auto Two = Good;
  Two.insert(Two.end(), Good.begin(), Good.end());
  Reject(Two, true);
  Good.pop_back();
  Reject(Good);
  Reject(section({5, 0x04000000, 8, 5, 0x04000001, 8, 10, 99, 0}));
  Reject(section({5, 0x04000001, 8, 10, 1, 128}));
  Reject(section({5, 0x04000001, 8, 10, 2, 0, 0, 0x02000000, 2}));
  Reject(section({5, 0x04000000, 8, 0xffffffff, 0x04000000, 8}));
  Reject(section({1, 0x01000000, 4, 0x01000020, 5, 0x04000001, 8, 10, 1,
                  56})); // field extends past end
  Reject(section({5, 0x0400ffff, 0}));
  Reject(section({0, 0x3f000000, 0}));
}

TEST(BTFTypeImport, SingleIntegerWrapperRequiresTheEntireCarrier) {
  // An integer page-table entry is frequently wrapped in an anonymous
  // struct. Do not extend the integer ABI to padded records or bitfields.
  for (uint32_t PointerBytes : {4u, 8u})
    for (uint32_t Size : {4u, 8u})
      for (uint32_t Info : {0x04000001u, 0x84000001u, 0x05000001u}) {
        const auto Data = section({
            1,  0x01000000, 4,    0x01000020,       // 1 int
            0,  Info,       Size, 0,          1, 0, // 2 record
            5,  0x08000000, 2,                      // 3 typedef
            0,  0x0d000001, 0,    0,          3,    // 4 void(typedef)
            10, 0x0c000001, 4,
        });
        bool Seen = false;
        auto Error = visitBTFIntegerFunctions(
            Data, PointerBytes,
            [&](llvm::StringRef, llvm::ArrayRef<uint16_t> Widths, bool) {
              Seen = true;
              EXPECT_EQ(Widths.vec(), (std::vector<uint16_t>{4}));
            });
        ASSERT_FALSE(Error) << llvm::toString(std::move(Error));
        EXPECT_EQ(Seen, PointerBytes == 8 && Size == 4 && Info == 0x04000001);
      }
}

TEST(BTFTypeImport, VoidParametersRequireTheWholeDeclaredCarrier) {
  for (uint32_t Info : {0x01000020u, 0x0100001fu, 0x0001001fu}) {
    const auto Data = section({
        1,  0x01000000, 4, Info, // 1 signed int or a partial carrier
        0,  0x02000000, 1,       // 2 pointer
        0,  0x0a000000, 2,       // 3 qualified pointer
        1,  0x01000000, 8, 64,   // 4 unsigned word
        0,  0x0d000003, 0, 0,    3, 0, 1, 0, 4, // 5 void(pointer, int, word)
        27, 0x0c000001, 5,                      // 6 code
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    EXPECT_FALSE(btfVoidParameters(**Index, "code", 2));
    const auto Args = btfVoidParameters(**Index, "code", 3);
    ASSERT_EQ(bool(Args), Info == 0x01000020u);
    if (!Args)
      continue;
    ASSERT_EQ(Args->size(), 3u);
    using Kind = BTFScalarParameter::Kind;
    EXPECT_EQ((*Args)[0].Type, Kind::Pointer);
    EXPECT_EQ((*Args)[0].Bytes, 8u);
    EXPECT_EQ((*Args)[1].Type, Kind::Signed);
    EXPECT_EQ((*Args)[1].Bytes, 4u);
    EXPECT_EQ((*Args)[2].Type, Kind::Unsigned);
    EXPECT_EQ((*Args)[2].Bytes, 8u);
  }
}

TEST(BTFTypeImport, WritableExtentStopsAtTheFirstStruct) {
  const auto Data = section({
      1, 0x01000000, 4,  32,       // 1 int
      5, 0x04000001, 24, 0,  1, 0, // 2 struct node
      5, 0x08000000, 2,            // 3 typedef node
      0, 0x02000000, 3,            // 4 node *
      0, 0x0a000000, 3,            // 5 const node
      0, 0x02000000, 5,            // 6 const node *
      0, 0x09000000, 2,            // 7 volatile struct node
      0, 0x02000000, 7,            // 8 volatile struct node *
      0, 0x02000000, 4,            // 9 node **
      0, 0x0a000000, 4,            // 10 node *const
      0, 0x0d000005, 0,  0,  4, 0, 6, 0, 8, 0, 9, 0, 10, 27, 0x0c000001, 11,
  });
  auto Index = indexBTFIntegerCalls(Data, 8);
  ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
  const auto Args = btfVoidParameters(**Index, "code", 5);
  ASSERT_TRUE(Args);
  ASSERT_EQ(Args->size(), 5u);
  EXPECT_EQ((*Args)[0].WritableStructBytes, 24u);
  EXPECT_EQ((*Args)[1].WritableStructBytes, 0u);
  EXPECT_EQ((*Args)[2].WritableStructBytes, 0u);
  EXPECT_EQ((*Args)[2].VolatilePointeeBytes, 24u);
  EXPECT_EQ((*Args)[3].WritableStructBytes, 0u);
  EXPECT_EQ((*Args)[4].WritableStructBytes, 24u);
}

TEST(BTFTypeImport, OnlyTheImmediatePointeeCanQualifyAnAccess) {
  const auto Data = section({
      1, 0x01000000, 4,  32,       // 1 int
      5, 0x05000001, 8,  0,  1, 0, // 2 union node
      0, 0x09000000, 2,            // 3 volatile node
      5, 0x08000000, 3,            // 4 typedef
      0, 0x0a000000, 4,            // 5 const qualified typedef
      0, 0x02000000, 5,            // 6 const volatile node *
      0, 0x02000000, 2,            // 7 node *
      0, 0x09000000, 7,            // 8 node *volatile
      0, 0x02000000, 6,            // 9 const volatile node **
      0, 0x02000000, 8,            // 10 node *volatile *
      0, 0x09000000, 0,            // 11 volatile void
      0, 0x02000000, 11,           // 12 volatile void *
      0, 0x0d000005, 0,  0,  6, 0, 8, 0, 9, 0, 10, 0, 12, 27, 0x0c000001, 13,
  });
  for (unsigned Width : {4u, 8u}) {
    auto Index = indexBTFIntegerCalls(Data, Width);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    const auto Args = btfVoidParameters(**Index, "code", 5);
    ASSERT_TRUE(Args);
    ASSERT_EQ(Args->size(), 5u);
    EXPECT_EQ((*Args)[0].VolatilePointeeBytes, 8u);
    EXPECT_EQ((*Args)[1].VolatilePointeeBytes, 0u);
    EXPECT_EQ((*Args)[2].VolatilePointeeBytes, 0u);
    EXPECT_EQ((*Args)[3].VolatilePointeeBytes, Width);
    EXPECT_EQ((*Args)[4].VolatilePointeeBytes, 0u);
  }
}

TEST(BTFTypeImport, WideRecordResultsNeedARealScalarAndUniqueDefinition) {
  for (uint32_t Size : {16u, 24u}) {
    const auto Data = section({
        1,  0x01000000, 8,    64,                // 1 word
        0,  0x10000000, 8,                       // 2 double
        5,  0x04000001, Size, 10, 1,          0, // 3 struct with integer field
        15, 0x08000000, 3,                       // 4 typedef
        0,  0x0a000000, 4,                       // 5 const
        0,  0x02000000, 5, // 6 pointer, not a record result
        0,  0x04000003, 24,   0,  2,          0,
        0,  2,          64,   0,  2,          128, // 7 FP fields
        0,  0x0d000000, 5,    27, 0x0c000000, 8,   // code
        0,  0x0d000000, 6,    32, 0x0c000001, 10,  // big
        0,  0x0d000000, 7,    36, 0x0c000001, 12,  // callback
        10, 0x0c000000, 8,    10, 0x0c000000, 8,   // next (duplicate)
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    EXPECT_EQ(btfWideRecordResult(**Index, "code"), Size > 16);
    EXPECT_FALSE(btfWideRecordResult(**Index, "big"));
    EXPECT_FALSE(btfWideRecordResult(**Index, "callback"));
    EXPECT_FALSE(btfWideRecordResult(**Index, "next"));
    EXPECT_FALSE(btfWideRecordResult(**Index, "absent"));
  }
}

TEST(BTFTypeImport, UnaryScalarRequiresOneWholeArgumentAndResult) {
  for (uint32_t Info : {0x01000040u, 0x0100003fu, 0x0001003fu}) {
    const auto Data = section({
        1,  0x01000000, 8,  Info,          // 1 signed word or partial carrier
        0,  0x02000000, 0,                 // 2 pointer
        0,  0x0a000000, 2,                 // 3 qualified pointer
        0,  0x0d000001, 1,  0,    3,       // 4 long(pointer)
        27, 0x0c000000, 4,                 // 5 code
        0,  0x0d000001, 3,  0,    1,       // 6 pointer(long)
        32, 0x0c000001, 6,                 // 7 big
        0,  0x0d000001, 0,  0,    3,       // 8 void(pointer)
        36, 0x0c000001, 8,                 // 9 callback
        0,  0x0d000002, 3,  0,    3, 0, 0, // 10 pointer(pointer, ...)
        10, 0x0c000001, 10,                // 11 next
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    EXPECT_FALSE(btfUnaryScalarDefinition(**Index, "callback"));
    EXPECT_FALSE(btfUnaryScalarDefinition(**Index, "next"));
    const auto Code = btfUnaryScalarDefinition(**Index, "code");
    const auto Big = btfUnaryScalarDefinition(**Index, "big");
    ASSERT_EQ(bool(Code), Info == 0x01000040u);
    ASSERT_EQ(bool(Big), Info == 0x01000040u);
    if (!Code)
      continue;
    using Kind = BTFScalarParameter::Kind;
    EXPECT_EQ(Code->Argument.Type, Kind::Pointer);
    EXPECT_EQ(Code->Result.Type, Kind::Signed);
    EXPECT_EQ(Code->Result.Bytes, 8u);
    EXPECT_EQ(Big->Argument.Type, Kind::Signed);
    EXPECT_EQ(Big->Result.Type, Kind::Pointer);
    EXPECT_EQ(Big->Result.Bytes, 8u);
  }
}

TEST(BTFTypeImport, MethodAndPairedBodiesRequireIdenticalParameterTypes) {
  using Kind = BTFScalarParameter::Kind;
  // The implementation's parameter name differs from the member's.
  // Another function takes an integer of the same width as the pointer.
  auto Data = section({
      1,  1 << 24,      8,  64,           // 1 unsigned
      0,  2 << 24,      1,                // 2 unsigned *
      14, 19 << 24 | 1, 8,  27, 1, 0,     // 3 enum64
      0,  13 << 24 | 2, 1,  10, 2, 14, 3, // 4 implementation
      21, 12 << 24,     4,                // 5 count
      0,  13 << 24 | 2, 1,  0,  2, 0,  3, // 6 member
      32, 12 << 24,     6,                // 7 big
      0,  2 << 24,      6,                // 8 callback *
      5,  4 << 24 | 1,  8,  36, 8, 0,     // 9 node.callback
      0,  13 << 24 | 2, 1,  0,  1, 0,  3, // 10 wrong
      27, 12 << 24,     10,               // 11 code
  });
  auto Index = indexBTFIntegerCalls(Data, 8);
  ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
  for (auto API : {btfMethodDefinition(**Index, "count", "node", "callback", 2),
                   btfPairedDefinition(**Index, "count", "big", 2)}) {
    ASSERT_TRUE(API);
    ASSERT_TRUE(API->Result);
    EXPECT_EQ(API->Result->Type, Kind::Unsigned);
    ASSERT_EQ(API->Parameters.size(), 2u);
    EXPECT_EQ(API->Parameters[0].Type, Kind::Pointer);
    EXPECT_EQ(API->Parameters[1].Bytes, 8u);
    EXPECT_EQ(API->Parameters[1].Type, Kind::Unsigned);
  }
  EXPECT_FALSE(btfPairedDefinition(**Index, "count", "count", 2));
  EXPECT_FALSE(btfPairedDefinition(**Index, "count", "code", 2));
  EXPECT_FALSE(btfMethodDefinition(**Index, "code", "node", "callback", 2));
  EXPECT_FALSE(btfMethodDefinition(**Index, "count", "node", "call", 2));
  EXPECT_FALSE(btfMethodDefinition(**Index, "count", "node", "callback", 1));
}

TEST(BTFTypeImport, ARepeatedReceiverOnlySuppliesAnOpaqueFirstPointer) {
  struct Case {
    unsigned Tag, Offset, Pointee, Second;
    bool Matches;
  };
  constexpr Case Cases[] = {
      {5, 0, 4, 3, true},   // duplicate definition of node
      {15, 0, 4, 3, false}, // different tag
      {5, 32, 4, 3, false}, // same size, different member offset
      {5, 0, 5, 3, false},  // changes receiver qualification
      {5, 0, 4, 6, false},  // second parameter must remain identical
  };
  for (auto [Tag, Offset, Pointee, Second, Matches] : Cases) {
    auto Data = section({
        1,   1 << 24,      4,       32,                    // 1 unsigned
        5,   4 << 24 | 1,  8,       10, 1, 0,              // 2 node
        0,   2 << 24,      2,                              // 3 node *
        Tag, 4 << 24 | 1,  8,       10, 1, Offset,         // 4 node copy
        0,   10 << 24,     4,                              // 5 const node
        0,   2 << 24,      Pointee,                        // 6 second pointer
        0,   13 << 24 | 2, 1,       0,  3, 0,      3,      // 7 first
        21,  12 << 24,     7,                              // 8 count
        0,   13 << 24 | 2, 1,       0,  6, 0,      Second, // 9 second
        32,  12 << 24,     9,                              // 10 big
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    EXPECT_FALSE(btfPairedDefinition(**Index, "count", "big", 2));
    EXPECT_FALSE(btfPairedDefinition(**Index, "count", "big", 2, "flags"));
    auto Pair = btfPairedDefinition(**Index, "count", "big", 2, "node");
    ASSERT_EQ(bool(Pair), Matches);
    if (Pair) {
      ASSERT_EQ(Pair->Parameters.size(), 2u);
      EXPECT_EQ(Pair->Parameters[0].Type, BTFScalarParameter::Kind::Pointer);
      EXPECT_EQ(Pair->Parameters[0].WritableStructBytes, 0u);
      EXPECT_EQ(Pair->Parameters[1].WritableStructBytes, 8u);
    }
  }
}

TEST(BTFTypeImport, EmptyDefinitionAndVariadicMarkerAreDistinct) {
  for (uint32_t Result : {0u, 1u}) {
    auto Data = section({
        1,  0x01000000, 4,      0x01000020,    // 1 int
        0,  0x0d000000, Result,                // 2 fixed, no arguments
        0,  0x0d000001, Result, 0,          0, // 3 ellipsis
        27, 0x0c000001, 2,                     // 4 code
        21, 0x0c000001, 3,                     // 5 count
        5,  0x0c000002, 2,                     // 6 external
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    auto D = btfScalarDefinition(**Index, "code", 8);
    ASSERT_TRUE(D);
    EXPECT_TRUE(D->Parameters.empty());
    EXPECT_EQ(D->Result.Bytes, Result ? 4 : 0);
    EXPECT_FALSE(btfScalarDefinition(**Index, "count", 8));
    EXPECT_FALSE(btfScalarDefinition(**Index, "node", 8));
    uint32_t Code = 0, Count = 0, External = 0;
    EXPECT_EQ(btfDefinitionName(**Index, "code", &Code), "code");
    EXPECT_EQ(btfDefinitionName(**Index, "count", &Count), "count");
    EXPECT_TRUE(btfDefinitionName(**Index, "node", &External).empty());
    EXPECT_TRUE(btfSameScalarTypes(**Index, Code, Code));
    EXPECT_FALSE(btfSameScalarTypes(**Index, Count, Count));
    EXPECT_FALSE(btfSameScalarTypes(**Index, Code, External));
  }
}

TEST(BTFTypeImport, ScalarWitnessesCheckPointeesBeforeErasingTheType) {
  for (uint32_t Type : {2u, 4u, 6u, 7u, 8u, 10u, 11u, 13u})
    for (bool Result : {false, true}) {
      auto Data = section({
          5,          0x04000000,
          8, // 1 struct node
          0,          0x02000000,
          1, // 2 node *
          32,         0x04000000,
          8, // 3 struct big (same size)
          0,          0x02000000,
          3, // 4 big *
          0,          0x0a000000,
          1, // 5 const node
          0,          0x02000000,
          5, // 6 const node *
          0,          0x02000000,
          7, // 7 pointer cycle
          0,          0x02000000,
          2, // 8 node **
          5,          0x04000000,
          8, // 9 another copy of node
          0,          0x02000000,
          9, // 10 node *
          0,          0x02000000,
          0, // 11 void *
          5,          0x04000000,
          16, // 12 inconsistent size
          0,          0x02000000,
          12, // 13 node *
          0,          0x0d000001,
          2,          10,
          2,          0,
          0x0d000001, Result ? Type : 2,
          15,         Result ? 2 : Type,
          27,         0x0c000001,
          14, // code
          21,         0x0c000000,
          15, // count
      });
      auto Index = indexBTFIntegerCalls(Data, 8);
      ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
      const auto Def = btfScalarDefinition(**Index, "count", 8);
      ASSERT_TRUE(Def);
      ASSERT_EQ(Def->Parameters.size(), 1u);
      const auto &Scalar = Result ? Def->Result : Def->Parameters[0].Type;
      EXPECT_EQ(Scalar.RecordPointer, Type == 2 || Type == 4 || Type == 6 ||
                                          Type == 10 || Type == 13);
      const bool Match = Type == 2 || Type == 6 || Type == 10;
      uint32_t Code = 0, Count = 0, Missing = 0;
      EXPECT_EQ(btfDefinitionName(**Index, "code", &Code), "code");
      EXPECT_EQ(btfDefinitionName(**Index, "count", &Count), "count");
      EXPECT_TRUE(btfDefinitionName(**Index, "absent", &Missing).empty());
      EXPECT_EQ(btfSameScalarTypes(**Index, Code, Count), Match);
      EXPECT_EQ(btfSameScalarTypes(**Index, Count, Code), Match);
      EXPECT_FALSE(btfSameScalarTypes(**Index, Count, Missing));
    }
}

TEST(BTFTypeImport, ParameterStorageMustCoverOneWholeMember) {
  const auto Data = section({
      1,
      0x01000000,
      4,
      0x01000020, // 1 int
      0,
      0x05000002,
      4,
      15,
      1,
      0,
      21,
      1,
      0, // 2 anonymous
         // union
      5,
      0x84000004,
      24, // 3 node
      10,
      1,
      0,
      15,
      1,
      0x07000020,
      0,
      2,
      64,
      21,
      1,
      128,
      0,
      0x0a000000,
      3, // 4 const node
      0,
      0x02000000,
      4, // 5 pointer to const node
      0,
      0x0d000002,
      1,
      10,
      1,
      15,
      5, // 6 prototype
      27,
      0x0c000000,
      6, // 7 code
  });
  auto Index = indexBTFIntegerCalls(Data, 8);
  ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
  const auto Match = [&](unsigned Offset, unsigned Width) {
    return btfParameterMemberAt(**Index, 7, 1, Offset, Width);
  };
  EXPECT_TRUE(Match(8, 4));
  EXPECT_TRUE(Match(16, 4));
  EXPECT_FALSE(Match(0, 4));
  EXPECT_FALSE(Match(4, 1)); // bit-field
  EXPECT_FALSE(Match(8, 2));
  EXPECT_FALSE(Match(8, 8));
  EXPECT_FALSE(Match(12, 4)); // padding
  EXPECT_FALSE(Match(16, 0));
  EXPECT_FALSE(Match(UINT32_MAX, 4));
  EXPECT_FALSE(btfParameterMemberAt(**Index, 7, 0, 16, 4));
  EXPECT_FALSE(btfParameterMemberAt(**Index, 7, 2, 16, 4));
  EXPECT_FALSE(btfParameterMemberAt(**Index, 6, 1, 16, 4));
  EXPECT_FALSE(btfParameterMemberAt(**Index, 8, 1, 16, 4));
}

TEST(BTFTypeImport, ConsecutiveDefinitionsMayShareAPrototype) {
  const auto Data = section({
      0,  0x0d000000, 0, // 1 void()
      5,  0x0c000001, 1, // 2 node
      10, 0x0c000000, 1, // 3 next
      0,  0x0d000000, 0, // 4 another prototype
      15, 0x0c000001, 4, // 5 flags
      21, 0x0c000002, 4, // 6 count, external
      27, 0x0c000000, 4, // 7 code, duplicated
      27, 0x0c000000, 4, 32, 0x0c000001, 1,
  });
  auto Index = indexBTFIntegerCalls(Data, 8);
  ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
  EXPECT_TRUE(btfAdjacentDefinitions(**Index, 2, 3));
  EXPECT_TRUE(btfAdjacentDefinitions(**Index, 3, 5));
  EXPECT_FALSE(btfAdjacentDefinitions(**Index, 2, 5));
  EXPECT_FALSE(btfAdjacentDefinitions(**Index, 3, 2));
  EXPECT_FALSE(btfAdjacentDefinitions(**Index, 3, 3));
  EXPECT_FALSE(btfAdjacentDefinitions(**Index, 4, 5));
  EXPECT_FALSE(btfAdjacentDefinitions(**Index, 5, 6));
  EXPECT_FALSE(btfAdjacentDefinitions(**Index, 8, 9));
  EXPECT_FALSE(btfAdjacentDefinitions(**Index, 9, UINT32_MAX));
}

TEST(BTFTypeImport, ParameterAccessCanEndAtOneWholeEmbeddedMember) {
  for (unsigned Case = 0; Case < 6; ++Case) {
    const auto Data = section({
        1,
        0x01000000,
        4,
        0x01000020, // 1 int
        5,
        Case == 1 ? 0x05000002u : 0x04000002u,
        Case == 2 ? 24u : 12u, // 2 node
        10,
        1,
        0,
        15,
        1,
        64,
        32,
        0x04000002,
        24, // 3 big
        21,
        Case == 3 ? 4u : 2u,
        64,
        15,
        1,
        Case == 4 ? 128u : 160u, // overlap with node.flags?
        0,
        0x02000000,
        3, // 4 big *
        0,
        0x0d000001,
        1,
        10,
        4, // 5 function prototype
        27,
        0x0c000000,
        5, // 6 code
        Case == 5 ? 32u : 36u,
        0x04000002,
        24,
        21,
        2,
        64,
        15,
        1,
        160,
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    const auto Match = [&](uint32_t Offset, unsigned Width) {
      return btfParameterMemberAt(**Index, 6, 0, Offset, Width);
    };
    EXPECT_EQ(Match(16, 4), Case == 0) << Case;
    EXPECT_FALSE(Match(12, 4)) << Case;
    EXPECT_FALSE(Match(16, 2)) << Case;
    EXPECT_FALSE(Match(16, 8)) << Case;
    if (!Case) {
      EXPECT_TRUE(Match(8, 4));
      EXPECT_TRUE(Match(20, 4));
    }
  }
}

TEST(BTFTypeImport, RepeatedRecordTagsProveOnlyAnAgreedOuterLayout) {
  // Two translation units refer to different copies of the same int
  // type. A third definition can disagree even on a different member.
  for (unsigned Case = 0; Case < 6; ++Case) {
    const auto Data = section({
        1,
        0x01000000,
        4,
        0x01000020, // 1 int
        1,
        0x01000000,
        4,
        0x01000020, // 2 another int
        5,
        0x04000002,
        16,
        10,
        1,
        0,
        15,
        1,
        64, // 3 node
        5,
        0x04000002,
        16,
        10,
        2,
        0,
        15,
        1,
        64, // 4 node
        0,
        0x02000000,
        3, // 5 node *
        0,
        0x0d000001,
        1,
        10,
        5, // 6
        27,
        0x0c000000,
        6, // 7 code
        5,
        Case == 1 ? 0x05000002u : 0x04000002u,
        Case == 2 ? 20u : 16u,
        Case == 3 ? 21u : 10u,
        Case == 4 ? 5u : 1u,
        0,
        15,
        1,
        Case == 5 ? 96u : 64u,
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    EXPECT_EQ(btfParameterMemberAt(**Index, 7, 0, 8, 4), Case == 0) << Case;
    EXPECT_EQ(btfSharedRecordArguments(**Index, "code", "code").Same, 0u);
  }
}

TEST(BTFTypeImport, AForwardedReceiverUsesOneNamedStructure) {
  for (bool Duplicate : {false, true})
    for (uint32_t Arg : {4u, 5u, 7u, 8u, 9u}) {
      auto Data = section({
          1,
          0x01000000,
          4,
          0x01000020, // 1 int
          5,
          0x04000001,
          4,
          15,
          1,
          0, // 2 struct node
          Duplicate ? 5u : 32u,
          0x04000001,
          4,
          15,
          1,
          0, // 3 another record
          0,
          0x02000000,
          2, // 4 node *
          0,
          0x02000000,
          3, // 5 same layout, different record
          0,
          0x0a000000,
          2, // 6 const node
          0,
          0x02000000,
          6, // 7 const node *
          0,
          0x02000000,
          4, // 8 node **
          0,
          0x02000000,
          0, // 9 void *
          0,
          0x0d000001,
          1,
          10,
          4, // 10 public function type
          0,
          0x0d000001,
          1,
          15,
          Arg, // 11 private function type
          27,
          0x0c000001,
          10, // code
          21,
          0x0c000000,
          11, // count
      });
      auto Index = indexBTFIntegerCalls(Data, 8);
      ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
      EXPECT_EQ(btfSharedRecordArguments(**Index, "code", "count").Same,
                !Duplicate && (Arg == 4 || Arg == 7) ? 1u : 0u);
      EXPECT_EQ(btfSharedRecordArguments(**Index, "missing", "code").Same, 0u);
      EXPECT_EQ(btfSharedRecordArguments(**Index, "code", "missing").Same, 0u);
      EXPECT_EQ(btfSharedRecordArguments(**Index, "code", "count").Different,
                !Duplicate && Arg == 5 ? 1u : 0u);
      EXPECT_EQ(btfSharedRecordArguments(**Index, "count", "code").Different,
                !Duplicate && Arg == 5 ? 1u : 0u);
      EXPECT_EQ(btfSharedRecordArguments(**Index, "code", "missing").Different,
                0u);
    }
}

TEST(BTFTypeImport, LeadingRecordIsNeitherSharedNorAConflict) {
  for (uint32_t Offset : {0u, 32u}) {
    auto Data = section({
        1,  0x01000000, 4, 0x01000020,            // 1 int
        5,  0x04000001, 4, 15,         1, 0,      // 2 struct node
        0,  0x05000001, 4, 10,         2, 0,      // 3 anonymous union with node
        32, 0x04000001, 8, 0,          3, Offset, // 4 struct big
        0,  0x02000000, 2,                        // 5 node *
        0,  0x02000000, 4,                        // 6 big *
        0,  0x0d000001, 1, 15,         5,         // 7 function type
        0,  0x0d000001, 1, 15,         6,         // 8 function type
        27, 0x0c000001, 7,                        // code
        21, 0x0c000000, 8,                        // count
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    for (auto Args : {btfSharedRecordArguments(**Index, "code", "count"),
                      btfSharedRecordArguments(**Index, "count", "code")}) {
      EXPECT_EQ(Args.Same, 0u);
      EXPECT_EQ(Args.Moved, 0u);
      EXPECT_EQ(Args.Destinations[0], 0u);
      EXPECT_EQ(Args.Different, Offset ? 1u : 0u);
    }
  }
}

TEST(BTFTypeImport, SharedRecordsDistinguishEqualAndMovedArguments) {
  auto Data = section({
      1,
      0x01000000,
      4,
      0x01000020, // 1 int
      5,
      0x04000001,
      4,
      15,
      1,
      0, // 2 struct node
      0,
      0x02000000,
      2, // 3 node *
      0,
      0x0a000000,
      2, // 4 const node
      0,
      0x02000000,
      4, // 5 const node *
      0,
      0x0d000008,
      1, // 6 arguments 0, 1, 7
      1,
      3,
      5,
      3,
      10,
      1,
      15,
      1,
      21,
      1,
      27,
      1,
      32,
      1,
      36,
      3,
      0,
      0x0d000008,
      1, // 7 arguments 1, 2, 7
      1,
      1,
      5,
      5,
      10,
      5,
      15,
      1,
      21,
      1,
      27,
      1,
      32,
      1,
      36,
      3,
      0,
      0x0d000002,
      1,
      10,
      1,
      15,
      3, // 8
         // only
         // argument
         // 1
      27,
      0x0c000001,
      6, // code
      21,
      0x0c000000,
      7, // count
      32,
      0x0c000000,
      8, // big
  });
  auto Index = indexBTFIntegerCalls(Data, 8);
  ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
  EXPECT_EQ(btfSharedRecordArguments(**Index, "code", "count").Same, 0x82u);
  EXPECT_EQ(btfSharedRecordArguments(**Index, "count", "code").Same, 0x82u);
  EXPECT_EQ(btfSharedRecordArguments(**Index, "code", "big").Same, 2u);
  EXPECT_EQ(btfSharedRecordArguments(**Index, "big", "count").Same, 2u);
}

TEST(BTFTypeImport, MovedRecordRequiresTheSameParameterName) {
  for (uint32_t Name : {0u, 10u, 15u, 0xffffu}) {
    auto Data = section({
        1,  0x01000000, 4, 0x01000020,           // 1 int
        5,  0x04000001, 4, 15,         1, 0,     // 2 struct node
        0,  0x02000000, 2,                       // 3 node *
        0,  0x0d000002, 1, 15,         1, 10, 3, // 4 node * at position 1
        0,  0x0d000001, 1, Name,       3,        // 5 node * at position 0
        27, 0x0c000001, 4,                       // code
        21, 0x0c000000, 5,                       // count
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    const auto Forward = btfSharedRecordArguments(**Index, "code", "count");
    EXPECT_EQ(Forward.Same, 0u);
    EXPECT_EQ(Forward.Moved, Name == 10 ? 2u : 0u);
    EXPECT_EQ(Forward.Destinations[1], Name == 10 ? 1u : 0u);
    const auto Back = btfSharedRecordArguments(**Index, "count", "code");
    EXPECT_EQ(Back.Same, 0u);
    EXPECT_EQ(Back.Moved, Name == 10 ? 1u : 0u);
    EXPECT_EQ(Back.Destinations[0], Name == 10 ? 2u : 0u);
  }
}

TEST(BTFTypeImport, ScalarDeclarationsRequireNamedFixedArguments) {
  // Legacy producers may call every definition static. The caller of
  // this API still has to establish its binding in the image.
  for (uint32_t Linkage : {0u, 1u, 2u})
    for (uint32_t Last : {0u, 1u, 4u, 5u})
      for (uint32_t Name : {0u, 10u, 15u, 0xffffffffu}) {
        auto Data = section({
            1,    0x01000000,           4, 0x01000020, // 1 int
            0,    0x02000000,           1,             // 2 int *
            0,    0x0a000000,           2,             // 3 qualified pointer
            5,    0x04000001,           4, 21,         1, 0, // 4 struct
            0,    0x01000000,           4, 24, // 5 partial integer
            0,    0x0d000002,           1, 10,         3, Name,
            Last,                          // 6 prototype
            27,   0x0c000000 | Linkage, 6, // 7 code
        });
        auto Index = indexBTFIntegerCalls(Data, 8);
        ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
        EXPECT_FALSE(btfScalarDefinition(**Index, "code", 1));
        auto Def = btfScalarDefinition(**Index, "code", 8);
        ASSERT_EQ(bool(Def), Linkage != 2 && Last == 1 && Name == 15);
        EXPECT_EQ(bool(btfScalarDefinition(**Index, "code", 8, true)),
                  Linkage == 0 && Last == 1 && Name == 15);
        if (!Def)
          continue;
        Index->reset();
        std::fill(Data.begin(), Data.end(), 0);
        ASSERT_EQ(Def->Parameters.size(), 2u);
        EXPECT_EQ(Def->Parameters[0].Name, "next");
        EXPECT_EQ(Def->Parameters[0].Type.Bytes, 8);
        EXPECT_TRUE(Def->Parameters[0].Type.Pointer);
        EXPECT_EQ(Def->Parameters[1].Name, "flags");
        EXPECT_EQ(Def->Parameters[1].Type.Bytes, 4);
        EXPECT_TRUE(Def->Parameters[1].Type.Signed);
        EXPECT_EQ(Def->Result.Bytes, 4);
        EXPECT_TRUE(Def->Result.Signed);
      }
}

TEST(BTFTypeImport, ParameterNamesUseBoundedAsciiAndOwnTheirStorage) {
  const auto Check = [](const std::string &Name, bool Valid) {
    SCOPED_TRACE(::testing::PrintToString(Name));
    constexpr char Prefix[] = "\0int\0code\0next";
    std::string Strings(Prefix, sizeof(Prefix));
    Strings += Name;
    Strings += '\0';
    const std::initializer_list<uint32_t> Words{
        1, 0x01000000,     4, 0x01000020, // 1 int
        0, 0x0d000002,     1, 10,
        1, sizeof(Prefix), 1, // 2 two int parameters
        5, 0x0c000000,     2, // 3 code
    };
    auto Data = section(Words, Strings);
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    const auto Def = btfScalarDefinitionByID(**Index, 3, 8);
    ASSERT_EQ(bool(Def), Valid);
    if (!Def)
      return;
    Index->reset();
    std::fill(Data.begin(), Data.end(), 0);
    ASSERT_EQ(Def->Parameters.size(), 2u);
    EXPECT_EQ(Def->Parameters.front().Name, "next");
    EXPECT_EQ(Def->Parameters.back().Name, Name);
  };
  for (unsigned Byte = 1; Byte < 256; ++Byte) {
    const char C = static_cast<char>(Byte);
    Check(std::string(1, C), llvm::isAlpha(C) || C == '_');
    Check(std::string("a") + C, llvm::isAlnum(C) || C == '_');
  }
  Check("_Z9_a", true);
  Check("Next", true);
  Check("next", false);
  Check("", false);
  Check("x.y", false);
  constexpr auto Max = neverd::limits::types::kBTFMaxParameterNameBytes;
  Check(std::string(Max, 'x'), true);
  Check(std::string(Max + 1, 'x'), false);
}

TEST(BTFTypeImport, UnflaggedSignedCharKeepsItsExplicitSign) {
  constexpr uint32_t Signed = sizeof(Names) - sizeof("signed char");
  constexpr uint32_t Plain = sizeof(Names) - sizeof("char");
  for (uint32_t Name : {Signed, Plain, 0u}) {
    auto Data = section({
        Name,
        0x01000000,
        1,
        8, // byte without encoding flags
        0,
        0x0d000001,
        1,
        10,
        1, // byte (byte next)
        27,
        0x0c000001,
        2, // code
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    const auto Def = btfScalarDefinition(**Index, "code", 8);
    ASSERT_TRUE(Def);
    ASSERT_EQ(Def->Parameters.size(), 1u);
    EXPECT_EQ(Def->Result.Signed, Name == Signed);
    EXPECT_EQ(Def->Parameters[0].Type.Signed, Name == Signed);
  }
}

TEST(BTFTypeImport, CallbackRequiresTheWholeTypedPointerPath) {
  for (uint32_t Info : {0x04000001u, 0x05000001u, 0x84000001u})
    for (uint32_t Parameter : {0u, 1u}) {
      const auto Data = section({
          1,          0x01000000, 4,
          0x01000020, // 1 int
          0,          0x0d000001, 0,
          0,          Parameter,     // 2 void(int) or variadic
          0,          0x02000000, 2, // 3 callback pointer
          0,          Info,       8,
          0,          3,          Info >> 31 ? 0x01000000u : 0u, // 4 member
          0,          0x0a000000, 4, // 5 const record
          0,          0x02000000, 5, // 6 pointer to the record
          5,          0x04000001, 16,
          10,         6,          64, // 7 node.next
          0,          0x02000000, 7,  // 8 node *
          0,          0x0d000001, 1,
          0,          8,             // 9 int(node *)
          27,         0x0c000001, 9, // 10 code
      });
      auto Index = indexBTFIntegerCalls(Data, 8);
      ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
      EXPECT_FALSE(btfIntegerCallback(**Index, "code", 1, {8, 0}, 6));
      EXPECT_FALSE(btfIntegerCallback(**Index, "code", 0, {8}, 6));
      EXPECT_FALSE(btfIntegerCallback(**Index, "code", 0, {4, 0}, 6));
      const auto Callback = btfIntegerCallback(**Index, "code", 0, {8, 0}, 6);
      ASSERT_EQ(bool(Callback), Info == 0x04000001u && Parameter == 1);
      EXPECT_EQ(bool(btfRecordCallback(**Index, "node", 16, {8, 0}, 6)),
                bool(Callback));
      EXPECT_FALSE(btfRecordCallback(**Index, "node", 16, {8, 4}, 6));
      EXPECT_FALSE(btfRecordCallback(**Index, "node", 8, {8, 0}, 6));
      EXPECT_FALSE(btfRecordCallback(**Index, "node", 16, {8, 0, 0}, 6));
      if (Callback) {
        EXPECT_EQ(Callback->ResultBytes, 0u);
        ASSERT_EQ(Callback->Widths.size(), 1u);
        EXPECT_EQ(Callback->Widths[0], 4u);
      }
    }
}

TEST(BTFTypeImport, CallbackThroughNamedArgumentOfVariadicOwner) {
  // show(ctx, fmt, ...) dispatches ctx->showfn(ctx, fmt, list).
  // Only the owner is variadic. Its ellipsis is never a receiver.
  const auto Data = section({
      0,  0x02000000, 0,                    // 1 void *
      0,  0x0d000003, 0, 0,  5, 0, 1, 0, 1, // 2 void(node *, void *, void *)
      0,  0x02000000, 2,                    // 3 callback pointer
      5,  0x04000001, 8, 10, 3, 0,          // 4 node
      0,  0x02000000, 4,                    // 5 node *
      0,  0x0d000003, 0, 0,  5, 0, 1, 0, 0, // 6 variadic owner
      27, 0x0c000001, 6,                    // 7 code
  });
  auto Index = indexBTFIntegerCalls(Data, 8);
  ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
  const auto CB = btfIntegerCallback(**Index, "code", 0, {0}, 6);
  ASSERT_TRUE(CB);
  EXPECT_EQ(CB->Widths.size(), 3u);
  EXPECT_EQ(CB->ResultBytes, 0u);
  EXPECT_FALSE(btfIntegerCallback(**Index, "code", 2, {0}, 6));
  EXPECT_FALSE(btfGuardedSelfCallback(**Index, "code", 0, 0, 6));
}

TEST(BTFTypeImport, InlineRecordDoesNotRequireAnotherPointerLoad) {
  // The first parameter is in the first register regardless of a later
  // by-value aggregate. The aggregate itself cannot serve as a pointer.
  for (uint32_t Info : {0x04000001u, 0x05000001u, 0x84000001u}) {
    const auto Data = section({
        1,          0x01000000, 4,
        0x01000020, // 1 int
        0,          0x0d000001, 1,
        0,          1,             // 2 int(int)
        0,          0x02000000, 2, // 3 callback pointer
        0,          0x04000001, 16,
        0,          3,          64, // 4 embedded ops
        0,          0x0a000000, 4,  // 5 const ops
        5,          Info,       24,
        10,         5,          Info >> 31 ? 0x01000040u : 64u, // 6 node
        0,          0x02000000, 6,                              // 7 node *
        0,          0x0d000002, 1,
        0,          7,          0,
        4,                         // 8 int(node *, ops)
        27,         0x0c000001, 8, // 9 code
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    const auto Callback = btfIntegerCallback(**Index, "code", 0, {16}, 6);
    ASSERT_EQ(bool(Callback), Info == 0x04000001u);
    EXPECT_EQ(bool(btfRecordCallback(**Index, "node", 24, 16, 6)),
              bool(Callback));
    EXPECT_FALSE(btfRecordCallback(**Index, "other", 24, 16, 6));
    EXPECT_FALSE(btfRecordCallback(**Index, "node", 32, 16, 6));
    EXPECT_FALSE(btfRecordCallback(**Index, "node", 24, 15, 6));
    EXPECT_FALSE(btfRecordCallback(**Index, "node", 24, 16, 0));
    EXPECT_FALSE(btfIntegerCallback(**Index, "code", 0, {8, 8}, 6));
    EXPECT_FALSE(btfIntegerCallback(**Index, "code", 0, {15}, 6));
    EXPECT_FALSE(btfIntegerCallback(**Index, "code", 1, {8}, 6));
  }
}

TEST(BTFTypeImport, EmbeddedCallbackRequiresAnUnambiguousExtent) {
  for (uint32_t Offset : {0u, 32u, 64u, 96u, 128u}) {
    const auto Data = section({
        0,  0x0d000000, 0,                          // 1 void(void)
        0,  0x02000000, 1,                          // 2 callback pointer
        0,  0x04000001, 8,  0, 2, 0,                // 3 embedded ops
        5,  0x04000002, 24, 0, 3, 64, 0, 2, Offset, // 4 node
        0,  0x02000000, 4,                          // 5 node *
        0,  0x0d000001, 0,  0, 5,                   // 6 void(node *)
        27, 0x0c000001, 6,
    });
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    EXPECT_EQ(bool(btfIntegerCallback(**Index, "code", 0, {8}, 6)),
              Offset == 0 || Offset == 128);
    EXPECT_TRUE(btfReceiverDefinition(**Index, "code", "node", 1));
    EXPECT_FALSE(btfReceiverDefinition(**Index, "code", "other", 1));
    EXPECT_FALSE(btfReceiverDefinition(**Index, "code", "node", 0));
  }
}

TEST(BTFTypeImport, UniqueDefinitionSpellingIsStableAcrossQueryBuffers) {
  const auto Data = section({
      0,
      0x0d000000,
      0, // 1 void()
      5,
      0x0c000000,
      1, // 2 node, local
      10,
      0x0c000001,
      1, // 3 next, global
      15,
      0x0c000002,
      1, // 4 flags, external
      21,
      0x0c000000,
      1, // 5 count, ambiguous
      21,
      0x0c000000,
      1,
  });
  auto Index = indexBTFIntegerCalls(Data, 8);
  ASSERT_TRUE(static_cast<bool>(Index)) << llvm::toString(Index.takeError());
  std::string Query = "node";
  EXPECT_EQ(btfTypeCount(**Index), 7u);
  uint32_t ID = 0;
  const auto Node = btfDefinitionName(**Index, Query, &ID);
  ASSERT_EQ(Node, "node");
  ASSERT_EQ(ID, 2u);
  EXPECT_NE(Node.data(), Query.data());
  EXPECT_TRUE(btfScalarDefinitionByID(**Index, ID, 8, /*RequireStatic=*/true));
  Query = "next";
  EXPECT_EQ(Node.data(), btfDefinitionName(**Index, "node").data());
  EXPECT_EQ(Node, "node");
  EXPECT_EQ(btfDefinitionName(**Index, Query, &ID), "next");
  ASSERT_EQ(ID, 3u);
  EXPECT_TRUE(btfScalarDefinitionByID(**Index, ID, 8));
  EXPECT_FALSE(btfScalarDefinitionByID(**Index, ID, 8, /*RequireStatic=*/true));
  for (const auto *Missing : {"count", "flags", "absent"}) {
    ID = 2;
    EXPECT_TRUE(btfDefinitionName(**Index, Missing, &ID).empty());
    EXPECT_EQ(ID, 0u);
  }
  EXPECT_TRUE(btfSameScalarTypes(**Index, 2, 3));
  for (uint32_t Bad : {0u, 1u, 4u, 5u, 6u, 7u, UINT32_MAX}) {
    EXPECT_FALSE(btfScalarDefinitionByID(**Index, Bad, 8));
    EXPECT_FALSE(btfSameScalarTypes(**Index, 2, Bad));
    EXPECT_FALSE(btfSameScalarTypes(**Index, Bad, 3));
    EXPECT_FALSE(btfSameScalarTypes(**Index, Bad, Bad));
  }
}

TEST(BTFTypeImport, RepeatedSpellingsUseTextAcrossStringOffsets) {
  // A function can have the same spelling as a record. Three separate
  // FUNC strings for "node" must still exclude all three function IDs.
  auto Data = section({
      0,
      0x0d000000,
      0, // 1 void()
      5,
      0x0c000000,
      1, // 2 node
      10,
      0x04000000,
      0, // 3 struct next
      10,
      0x0c000001,
      1, // 4 next
      uint32_t(sizeof(Names)),
      0x0c000001,
      1, // 5 node
      15,
      0x0c000002,
      1, // 6 flags, extern
      uint32_t(sizeof(Names) + 5),
      0x0c000000,
      1, // 7 node
  });
  constexpr char More[] = "node\0node";
  Data.insert(Data.end(), More, More + sizeof(More));
  llvm::support::endian::write32le(Data.data() + 20,
                                   sizeof(Names) + sizeof(More));
  auto Index = indexBTFIntegerCalls(Data, 8);
  ASSERT_TRUE(static_cast<bool>(Index)) << llvm::toString(Index.takeError());
  EXPECT_TRUE(btfDefinitionName(**Index, "node").empty());
  EXPECT_TRUE(btfDefinitionName(**Index, "flags").empty());
  EXPECT_TRUE(btfDefinitionName(**Index, "nex").empty());
  EXPECT_EQ(btfDefinitionName(**Index, "next"), "next");
  for (uint32_t ID : {2u, 5u, 7u})
    EXPECT_FALSE(btfScalarDefinitionByID(**Index, ID, 8));
  unsigned Visits = 0;
  auto Error = visitBTFIntegerFunctions(Data, 8,
                                        [&](llvm::StringRef Name,
                                            llvm::ArrayRef<uint16_t> Widths,
                                            bool Variadic) {
                                          EXPECT_EQ(Name, "next");
                                          EXPECT_TRUE(Widths.empty());
                                          EXPECT_FALSE(Variadic);
                                          ++Visits;
                                        });
  ASSERT_FALSE(Error) << llvm::toString(std::move(Error));
  EXPECT_EQ(Visits, 1u);
}

TEST(BTFTypeImport, PointerPositionsKeepTheirTargetsAndEnumTags) {
  const auto Data = section({
      1,  0x01000000, 4, 0x01000020,    // 1 int
      5,  0x04000000, 0,                // 2 empty struct node
      0,  0x02000000, 2,                // 3 node *
      0,  0x02000000, 1,                // 4 int *
      15, 0x06000001, 4, 32,         1, // 5 enum flags
      0,  0x0d000000, 0,                // 6 void()
      0,  0x02000000, 6,                // 7 void (*)(void)
      0,  0x0d000004, 5, 10,         3,          21, 4,          36,
      7,  32,         3, 27,         0x0c000000, 8,                  // 9 code
      0,  0x0d000001, 3, 10,         3,          10, 0x0c000000, 10, // 11 next
  });
  auto Index = indexBTFIntegerCalls(Data, 8);
  ASSERT_TRUE(static_cast<bool>(Index)) << llvm::toString(Index.takeError());
  using Target = BTFPointerTarget;
  EXPECT_TRUE(btfEmptyStruct(**Index, "node"));
  EXPECT_FALSE(btfEmptyStruct(**Index, "flags"));
  EXPECT_TRUE(btfPointsTo(**Index, "code", 0, Target::Struct, "node"));
  EXPECT_TRUE(btfPointsTo(**Index, "code", 1, Target::Integer, "int"));
  EXPECT_TRUE(btfPointsTo(**Index, "code", 2, Target::Function, ""));
  EXPECT_FALSE(btfPointsTo(**Index, "code", 0, Target::Integer, "node"));
  EXPECT_FALSE(btfPointsTo(**Index, "code", 2, Target::Struct, "node"));
  EXPECT_FALSE(btfPointsTo(**Index, "code", 4, Target::Struct, "node"));
  EXPECT_TRUE(btfReturnsNamedEnum(**Index, "code", "flags"));
  EXPECT_FALSE(btfReturnsNamedEnum(**Index, "code", "count"));
  EXPECT_FALSE(btfReturnsNamedEnum(**Index, "next", "node"));
  EXPECT_TRUE(btfSamePointerPositions(**Index, "code", 1, 4));
  EXPECT_TRUE(btfSamePointerPositions(**Index, "next", 0, 1));
  EXPECT_FALSE(btfSamePointerPositions(**Index, "code", 0, 1));
  EXPECT_FALSE(btfSamePointerPositions(**Index, "code", 1, 2));
  EXPECT_FALSE(btfSamePointerPositions(**Index, "code", 1, 5));
}

TEST(BTFTypeImport, SelfPointerPairChecksNamesLayoutAndIdentity) {
  for (uint32_t Width : {4u, 8u}) {
    const auto Data = section({
        5,
        0x04000002,
        2 * Width,
        10,
        2,
        0,
        15,
        3,
        8 * Width, // node
        0,
        0x02000000,
        1, // node *
        0,
        0x0a000000,
        2, // node *const
    });
    auto Index = indexBTFIntegerCalls(Data, Width);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    EXPECT_TRUE(btfSelfPointerPair(**Index, "node", "next", "flags"));
    EXPECT_FALSE(btfSelfPointerPair(**Index, "node", "flags", "next"));
    EXPECT_FALSE(btfSelfPointerPair(**Index, "node", "next", "flag"));
    EXPECT_FALSE(btfSelfPointerPair(**Index, "node", "next", "next"));
    EXPECT_FALSE(btfSelfPointerPair(**Index, "other", "next", "flags"));
  }
  for (auto Data : {
           section({5, 0x04000002, 16, 10, 2, 0, 15, 2, 32, 0, 0x02000000, 1}),
           section({5, 0x04000002, 24, 10, 2, 0, 15, 2, 64, 0, 0x02000000, 1}),
           section({5, 0x04000002, 16, 10, 2, 0, 15, 3, 64, 0, 0x02000000, 1, 0,
                    0x02000000, 0}),
           section({5, 0x04000002, 16, 10, 2, 0, 15, 2, 64, 0, 0x02000000, 1, 5,
                    0x04000000, 0}),
       }) {
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(bool(Index)) << llvm::toString(Index.takeError());
    EXPECT_FALSE(btfSelfPointerPair(**Index, "node", "next", "flags"));
  }
}

TEST(BTFTypeImport, EmptyStructRequiresAUniqueCompleteDefinition) {
  for (auto Data : {section({5, 0x04000000, 0, 5, 0x04000000, 0}),
                    section({5, 0x04000000, 8}), section({5, 0x07000000, 0}),
                    section({5, 0x05000000, 0})}) {
    auto Index = indexBTFIntegerCalls(Data, 8);
    ASSERT_TRUE(static_cast<bool>(Index)) << llvm::toString(Index.takeError());
    EXPECT_FALSE(btfEmptyStruct(**Index, "node"));
  }
}

TEST(BTFTypeImport, OnlyUniqueScalarDefinitionsBindOperands) {
  auto Data = section({
      1,  0x01000000, 4, 0x01000020,          // 1 int
      0,  0x02000000, 1,                      // 2 pointer
      5,  0x08000000, 1,                      // 3 typedef
      0,  0x0d000002, 0, 0,          2, 0, 3, // 4 void(pointer, typedef)
      5,  0x0c000001, 4,                      // 5 global
      10, 0x0c000002, 4,                      // 6 external
      15, 0x0c000001, 4,                      // 7 ambiguous
      15, 0x0c000001, 4,                      // 8
      0,  0x0d000002, 1, 0,          2, 0, 0, // 9 variadic
      21, 0x0c000001, 9,
  });
  unsigned Visits = 0;
  auto Visit = [&](llvm::StringRef Name, llvm::ArrayRef<uint16_t> Widths,
                   bool Variadic) {
    ++Visits;
    if (Variadic) {
      EXPECT_EQ(Name, "count");
      EXPECT_EQ(Widths.vec(), (std::vector<uint16_t>{8}));
    } else {
      EXPECT_EQ(Name, "node");
      EXPECT_EQ(Widths.vec(), (std::vector<uint16_t>{8, 4}));
    }
  };
  auto Error = visitBTFIntegerFunctions(Data, 8, Visit);
  ASSERT_FALSE(Error) << llvm::toString(std::move(Error));
  EXPECT_EQ(Visits, 2u);
  // A bad type reference at the end invalidates the whole stream.
  llvm::support::endian::write32le(Data.data() + 24 + 38 * 4, 999);
  Error = visitBTFIntegerFunctions(Data, 8, Visit);
  EXPECT_TRUE(bool(Error));
  llvm::consumeError(std::move(Error));
  EXPECT_EQ(Visits, 2u);
}

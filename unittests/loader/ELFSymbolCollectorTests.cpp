//===- ELFSymbolCollectorTests.cpp - ELF identity merging -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../lib/loader/ELF/ELFSymbolCollector.h"

#include "gtest/gtest.h"

#include <utility>

using namespace neverd;
using namespace neverd::elf_loader::detail;

TEST(ELFSymbolCollectorQualification, OrderedCandidateCopyMoveAndBoundaryKeys) {
  BinaryImage Image;
  // Prior symbols are not the collector's own indexed definitions.
  Symbol Prior;
  Prior.Name = "prior";
  Prior.Addr = 19;
  Prior.Size = 7;
  Image.Symbols.push_back(Prior);
  {
    const std::string Pool = "alpha_hidden";
    const llvm::StringRef Name(Pool.data(), 5);
    const std::string Empty;
    ELFSymbolCollector Collector(Image);
    Collector.add(Name, 0, 0, 7, true);
    Collector.add(Name, 1, 0, 7, false);
    // Copy/move into one active collector, preserving the high-water mark.
    auto Copy = Collector;
    ELFSymbolCollector Moved(std::move(Copy));
    Moved.add(Name, UINT64_MAX, 0, 255, true);
    Moved.add(Name, UINT64_MAX, 23, 255, false);
    Moved.add(Name, UINT64_MAX - 1, 3, 255, false);
    Moved.add(llvm::StringRef{}, UINT64_MAX, 0, 255, false);
    Moved.add(llvm::StringRef(Empty), UINT64_MAX, 4, 255, true);
    Moved.add(Name, 0, 11, 7, false);
    Moved.add(Name, 0, 99, 7, false);
    Moved.add(Name, 0, 6, 8, true);
  }
  ASSERT_EQ(Image.Symbols.size(), 7u);
  EXPECT_EQ(Image.Symbols[0].Name, "prior");

  EXPECT_EQ(Image.Symbols[1].Name, "alpha");
  EXPECT_EQ(Image.Symbols[1].Addr, 0u);
  EXPECT_EQ(Image.Symbols[1].Size, 11u);
  EXPECT_TRUE(Image.Symbols[1].IsFunc);

  EXPECT_EQ(Image.Symbols[2].Addr, 1u);
  EXPECT_EQ(Image.Symbols[2].Size, 0u);

  EXPECT_EQ(Image.Symbols[3].Addr, UINT64_MAX);
  EXPECT_EQ(Image.Symbols[3].Size, 23u);
  EXPECT_TRUE(Image.Symbols[3].IsFunc);

  EXPECT_EQ(Image.Symbols[4].Addr, UINT64_MAX - 1);
  EXPECT_EQ(Image.Symbols[4].Size, 3u);

  EXPECT_EQ(Image.Symbols[5].Name, "");
  EXPECT_EQ(Image.Symbols[5].Size, 4u);
  EXPECT_FALSE(Image.Symbols[5].IsFunc);

  EXPECT_EQ(Image.Symbols[6].Name, "alpha");
  EXPECT_EQ(Image.Symbols[6].Size, 6u);
  EXPECT_TRUE(Image.Symbols[6].IsFunc);
}

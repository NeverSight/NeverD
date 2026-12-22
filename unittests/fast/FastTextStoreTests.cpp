//===- FastTextStoreTests.cpp - Function texts kept until written ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The finished texts of a whole image are written in the order of their
/// functions, whether memory or the temporary file kept them, and a text
/// written again replaces the one before it wherever that was.
///
//===----------------------------------------------------------------------===//

#include "../../lib/fast/FastTextStore.h"
#include "gtest/gtest.h"

#include "llvm/ADT/STLExtras.h"

#include <string>
#include <vector>

using namespace neverd::fast;

namespace {

std::string writeAll(TextStore &Store, const std::vector<std::string> &Kept) {
  std::string Out;
  llvm::raw_string_ostream OS(Out);
  for (size_t I = 0; I < Kept.size(); ++I) {
    llvm::Error E = Store.write(I, Kept[I], OS);
    EXPECT_FALSE(static_cast<bool>(E)) << llvm::toString(std::move(E));
  }
  return Out;
}

} // namespace

TEST(FastTextStore, TextsWithinTheBoundStayInMemory) {
  TextStore Store(3, 1 << 20);
  std::vector<std::string> Texts = {"one\n", "", "three\n"};
  for (size_t I = 0; I < Texts.size(); ++I)
    Store.keep(I, Texts[I]);
  EXPECT_FALSE(Store.spilled());
  EXPECT_EQ(Texts[0], "one\n");
  EXPECT_EQ(writeAll(Store, Texts), "one\nthree\n");
}

TEST(FastTextStore, TextsPastTheBoundAreWrittenInOrderFromTheFile) {
  // Kept out of order, as workers finish them, and past a bound of a few
  // bytes, so that all but the first go to the file.
  TextStore Store(4, 8);
  std::vector<std::string> Texts = {"zero\n", "one\n", "two\n", "three\n"};
  for (size_t I : {2, 0, 3, 1})
    Store.keep(I, Texts[I]);
  if (!Store.spilled())
    GTEST_SKIP() << "no temporary file on a disk-backed file system";
  const size_t Moved = static_cast<size_t>(llvm::count_if(
      Texts, [](const std::string &Text) { return Text.empty(); }));
  EXPECT_GE(Moved, 2u);
  EXPECT_EQ(writeAll(Store, Texts), "zero\none\ntwo\nthree\n");
}

TEST(FastTextStore, ATextWrittenAgainReplacesTheOneBefore) {
  // The first text goes to the file; the one that replaces it fits in
  // memory beside the other, and is the one written.
  TextStore Store(2, 8);
  std::vector<std::string> Texts = {"first version\n", "other\n"};
  Store.keep(0, Texts[0]);
  Store.keep(1, Texts[1]);
  if (!Store.spilled())
    GTEST_SKIP() << "no temporary file on a disk-backed file system";
  Texts[0] = "2\n";
  Store.keep(0, Texts[0]);
  EXPECT_EQ(Texts[0], "2\n");
  EXPECT_EQ(writeAll(Store, Texts), "2\nother\n");
}

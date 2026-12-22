//===- FastTextStoreTests.cpp - Function texts kept until written ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The finished texts of a whole image are written in the order of their
/// functions, whether memory, a gathered buffer or the temporary file kept
/// them; a text written again replaces the one before it wherever that
/// was; and a write the file fails leaves the texts in memory.
///
//===----------------------------------------------------------------------===//

#include "../../lib/fast/FastTextStore.h"
#include "gtest/gtest.h"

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

/// A store whose file takes the first \p Successes writes and then fails.
class FailingStore : public TextStore {
public:
  FailingStore(size_t Count, size_t Bound, size_t Buffer, int Successes)
      : TextStore(Count, Bound, Buffer), Left(Successes) {}

protected:
  bool append(llvm::StringRef Bytes) override {
    return Left-- > 0 && TextStore::append(Bytes);
  }

private:
  int Left;
};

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

TEST(FastTextStore, TextsPastTheBoundAreWrittenInOrder) {
  // Kept out of order, as workers finish them, past a bound of a few bytes
  // and gathered a few bytes at a time: the two that would pass the bound
  // leave memory.
  TextStore Store(4, 8, 6);
  std::vector<std::string> Texts = {"zero\n", "one\n", "two\n", "three\n"};
  for (size_t I : {2, 0, 3, 1})
    Store.keep(I, Texts[I]);
  EXPECT_TRUE(Texts[0].empty() && Texts[3].empty());
  EXPECT_EQ(writeAll(Store, Texts), "zero\none\ntwo\nthree\n");
}

TEST(FastTextStore, ATextWrittenAgainReplacesTheOneBefore) {
  // The first text leaves memory; the one that replaces it fits beside the
  // other, and is the one written, whether the first was written to the
  // file at once or was still gathered when a later text was.
  for (const size_t Buffer : {size_t{1}, size_t{16}}) {
    TextStore Store(3, 8, Buffer);
    std::vector<std::string> Texts = {"first version\n", "other\n",
                                      "a long third text\n"};
    Store.keep(0, Texts[0]);
    Store.keep(1, Texts[1]);
    EXPECT_TRUE(Texts[0].empty());
    Texts[0] = "2\n";
    Store.keep(0, Texts[0]);
    EXPECT_EQ(Texts[0], "2\n");
    Store.keep(2, Texts[2]);
    EXPECT_EQ(writeAll(Store, Texts), "2\nother\na long third text\n")
        << Buffer;
  }
}

TEST(FastTextStore, AFailedWriteLeavesTheTextsInMemory) {
  // The file takes no write, or the first and then none: every text is
  // still written, from the file, the buffer memory kept, or its string.
  for (const int Successes : {0, 1}) {
    FailingStore Store(5, 4, 8, Successes);
    std::vector<std::string> Texts = {"alpha\n", "beta\n", "gamma\n", "delta\n",
                                      "epsilon\n"};
    for (size_t I = 0; I < Texts.size(); ++I)
      Store.keep(I, Texts[I]);
    // Where no temporary directory is on disk the file is never made, and
    // memory keeps the texts as it does after a failed write.
    EXPECT_EQ(writeAll(Store, Texts), "alpha\nbeta\ngamma\ndelta\nepsilon\n")
        << Successes;
  }
}

//===- FastTextStoreTests.cpp - Function texts kept until written ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The finished texts of a whole image are written in the order of their
/// functions, whether memory, a gathered buffer or the temporary file kept
/// them, however many threads read the file back; a text written again
/// replaces the one before it wherever that was; a write the file fails
/// leaves the texts in memory; and a read that fails ends the writing.
///
//===----------------------------------------------------------------------===//

#include "../../lib/fast/FastTextStore.h"
#include "gtest/gtest.h"

#include <atomic>
#include <string>
#include <vector>

using namespace neverd::fast;

namespace {

std::string writeAll(TextStore &Store, const std::vector<std::string> &Kept) {
  std::string Out;
  llvm::raw_string_ostream OS(Out);
  llvm::Error E = Store.write(Kept, OS);
  EXPECT_FALSE(static_cast<bool>(E)) << llvm::toString(std::move(E));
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

/// A store that cannot read back what its file holds past \p Readable reads.
class UnreadableStore : public TextStore {
public:
  UnreadableStore(size_t Count, int Readable)
      : TextStore(Count, 0, 16), Left(Readable) {}

protected:
  llvm::Error readBack(uint64_t Offset,
                       llvm::MutableArrayRef<char> Into) const override {
    if (Left-- > 0)
      return TextStore::readBack(Offset, Into);
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "the file is gone");
  }

private:
  mutable std::atomic<int> Left;
};

std::vector<std::string> manyTexts() {
  std::vector<std::string> Texts;
  for (size_t I = 0; I < 5000; ++I)
    Texts.push_back("function " + std::to_string(I) + std::string(I % 37, 'x') +
                    "\n");
  return Texts;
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

TEST(FastTextStore, ThreadsReadTheFileBackAndWriteInOrder) {
  // Hundreds of runs of a few texts each, some still in memory, some
  // gathered and the rest in the file.
  std::vector<std::string> Texts = manyTexts();
  std::string Whole;
  for (const std::string &Text : Texts)
    Whole += Text;
  TextStore Store(Texts.size(), 1000, 200);
  for (size_t I = Texts.size(); I-- > 0;)
    Store.keep(I, Texts[I]);
  EXPECT_EQ(writeAll(Store, Texts), Whole);
}

TEST(FastTextStore, AFailedReadEndsTheWriting) {
  // Whichever of the runs cannot be read, the error is the read's, every
  // thread ends, and what was written is the texts before it.
  std::vector<std::string> Texts = manyTexts();
  std::string Whole;
  for (const std::string &Text : Texts)
    Whole += Text;
  for (const int Readable : {0, 1, 700, 4999}) {
    std::vector<std::string> Kept = Texts;
    UnreadableStore Store(Kept.size(), Readable);
    for (size_t I = 0; I < Kept.size(); ++I)
      Store.keep(I, Kept[I]);
    if (!Store.spilled())
      GTEST_SKIP() << "no temporary directory is on disk";
    std::string Out;
    llvm::raw_string_ostream OS(Out);
    llvm::Error E = Store.write(Kept, OS);
    ASSERT_TRUE(static_cast<bool>(E)) << Readable;
    EXPECT_EQ(llvm::toString(std::move(E)), "the file is gone");
    EXPECT_LT(Out.size(), Whole.size());
    EXPECT_EQ(Out, Whole.substr(0, Out.size()));
  }
}

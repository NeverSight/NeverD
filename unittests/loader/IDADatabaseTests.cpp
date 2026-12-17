// The records of IDA 9 databases, read without IDA, from databases these
// tests lay out.
#include "IDADatabaseWriter.h"
#include "gtest/gtest.h"

#include "neverd/loader/IDA/IDADatabase.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/MemoryBuffer.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

using namespace neverd::ida;
using namespace ida_test;

namespace {

constexpr uint64_t Funcs = FunctionsNode;
constexpr uint64_t Root = RootNode;

Records sample() {
  return {
      {key(0x1000, 'N'), "first"},
      {key(0x1020, 'N'), "second"},
      {key(0x1000, 'S', 0), std::string("checks the input\0", 17)},
      {key(0x1020, 'S', 1), std::string("called twice\0", 13)},
      {key(0x1020, 'S', 1000), std::string("; a line before\0", 16)},
      {"N$ funcs", le64(Funcs)},
      {"NRoot Node", le64(Root)},
      // 0x1000 (0x90 0x00, then high 0) for 0x20 bytes, then the 16-bit
      // flags 0x5400 (0xFF 0x54 0x00); a tail chunk (flags 0x8000) of 8 bytes
      // at 0x1040; 0x123456 needs four bytes (0xC0 0x12 0x34 0x56) for 0x10,
      // flags 0x1400 (0x94 0x00).
      {key(Funcs, 'S', 0x1000),
       std::string("\x90\x00\x00\x20\x00\xFF\x54\x00", 8)},
      {key(Funcs, 'S', 0x1040),
       std::string("\x90\x40\x00\x08\x00\xFF\x80\x00", 8)},
      {key(Funcs, 'S', 0x123456),
       std::string("\xC0\x12\x34\x56\x00\x10\x00\x94\x00", 9)},
      {key(Funcs, 'S', 0x2000), std::string("\xFF", 1)},
      {key(Root, 'S', 0x516), std::string(16, '\x11')},
      {key(Root, 'S', 0x545), std::string(32, '\x22')},
  };
}

TEST(IDADatabase, ReadsWhatTheRecordsStateInKeyOrder) {
  for (const bool Split : {false, true}) {
    SCOPED_TRACE(Split);
    auto Read = Database::parse(database(sample(), Split));
    ASSERT_TRUE(bool(Read)) << llvm::toString(Read.takeError());
    const Database &D = *Read;
    EXPECT_EQ(D.version(), 910);
    std::vector<std::string> Keys;
    ASSERT_FALSE(
        bool(D.forEachRecord([&](llvm::StringRef Key, llvm::StringRef) {
          Keys.push_back(Key.str());
          return true;
        })));
    std::vector<std::string> Expected;
    for (const auto &[Key, Value] : sample())
      Expected.push_back(Key);
    EXPECT_EQ(Keys, Expected);

    auto Names = D.names();
    ASSERT_TRUE(bool(Names)) << llvm::toString(Names.takeError());
    ASSERT_EQ(Names->Items.size(), 2u);
    EXPECT_EQ(Names->Items[0].Address, 0x1000u);
    EXPECT_EQ(Names->Items[0].Name, "first");
    EXPECT_EQ(Names->Items[1].Name, "second");

    auto Comments = D.comments();
    ASSERT_TRUE(bool(Comments)) << llvm::toString(Comments.takeError());
    ASSERT_EQ(Comments->Items.size(), 2u);
    EXPECT_FALSE(Comments->Items[0].Repeatable);
    EXPECT_EQ(Comments->Items[0].Text, "checks the input");
    EXPECT_TRUE(Comments->Items[1].Repeatable);
    EXPECT_EQ(Comments->Items[1].Text, "called twice");

    // A function record that does not unpack is named, not guessed, and a
    // tail chunk is no function of its own.
    auto Functions = D.functions();
    ASSERT_TRUE(bool(Functions)) << llvm::toString(Functions.takeError());
    ASSERT_EQ(Functions->Items.size(), 2u);
    EXPECT_EQ(Functions->Items[0].Start, 0x1000u);
    EXPECT_EQ(Functions->Items[0].End, 0x1020u);
    EXPECT_EQ(Functions->Items[1].Start, 0x123456u);
    EXPECT_EQ(Functions->Items[1].End, 0x123466u);
    ASSERT_EQ(Functions->Unread.size(), 1u);
    EXPECT_NE(Functions->Unread[0].find("0x2000"), std::string::npos);
    auto Tails = D.functionTails();
    ASSERT_TRUE(bool(Tails)) << llvm::toString(Tails.takeError());
    ASSERT_EQ(Tails->Items.size(), 1u);
    EXPECT_EQ(Tails->Items[0].Start, 0x1040u);
    EXPECT_EQ(Tails->Items[0].End, 0x1048u);

    auto MD5 = D.inputMD5();
    auto SHA = D.inputSHA256();
    ASSERT_TRUE(MD5 && SHA);
    EXPECT_EQ(*MD5, std::string(16, '\x11'));
    EXPECT_EQ(*SHA, std::string(32, '\x22'));
    auto Segments = D.segments();
    ASSERT_TRUE(bool(Segments));
    EXPECT_TRUE(Segments->Items.empty());
    EXPECT_EQ(Segments->Unread.size(), 1u);
  }
}

TEST(IDADatabase, OtherFilesAndBrokenTreesFailClearly) {
  const auto Message = [](llvm::Expected<Database> D) {
    return D ? std::string() : llvm::toString(D.takeError());
  };
  EXPECT_NE(
      Message(Database::parse(database(sample(), false, 6))).find("version 6"),
      std::string::npos);
  EXPECT_NE(Message(Database::parse(
                        llvm::MemoryBuffer::getMemBufferCopy("MZ not ida")))
                .find("IDA2"),
            std::string::npos);
  // A record count the tree does not hold, and a record past its page.
  const auto Walk = [](std::string Bytes) {
    auto Read = Database::parse(llvm::MemoryBuffer::getMemBufferCopy(Bytes));
    if (!Read)
      return llvm::toString(Read.takeError());
    llvm::Error Walked = Read->forEachRecord(
        [](llvm::StringRef, llvm::StringRef) { return true; });
    return Walked ? llvm::toString(std::move(Walked)) : std::string();
  };
  std::string Counted = database(sample(), true)->getBuffer().str();
  llvm::support::endian::write32le(&Counted[TreeAt + 10], 99);
  EXPECT_NE(Walk(Counted).find("header states 99"), std::string::npos);
  std::string Past = database(sample(), false)->getBuffer().str();
  llvm::support::endian::write16le(&Past[TreeAt + PageBytes + 6 + 4], 0xFFFF);
  EXPECT_NE(Walk(Past).find("does not fit its page"), std::string::npos);
}

} // namespace

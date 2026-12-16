// An IDA 9 database names the image it describes: its functions and comments
// reach the session, only once its record of the input's SHA-256 is the
// loaded file's, and the names it cannot give are listed with why.
#include "gtest/gtest.h"
#include "loader/IDADatabaseWriter.h"

#include "neverd/sdk/NeverDCAPI.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/SHA256.h"

#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace ida_test;

std::string takeString(const char *Value) {
  std::string Text = Value ? Value : "";
  neverd_free_string(Value);
  return Text;
}

class IDADatabaseCAPI : public ::testing::Test {
protected:
  fs::path Directory;

  void SetUp() override {
    if (std::string(NEVERD_TEST_CLANG).empty())
      GTEST_SKIP() << "Clang is required for the fixture";
    llvm::SmallString<128> Temp;
    ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("neverd-ida", Temp));
    Directory = std::string(Temp.str());
  }
  void TearDown() override {
    std::error_code Ignored;
    if (!Directory.empty())
      fs::remove_all(Directory, Ignored);
  }
};

TEST_F(IDADatabaseCAPI, NamesTheFileItDescribesAndNoOther) {
  const fs::path Source = Directory / "pair.c";
  std::ofstream(Source) << "int inc(int x) { return x + 1; }\n"
                           "int twice(int x) { return inc(x) * 2; }\n";
  const fs::path Library = Directory / "pair.so";
  const std::string Clang = NEVERD_TEST_CLANG;
  // The arguments own their text for as long as the line refers to it.
  const std::vector<std::string> Arguments{"--target=x86_64-linux-gnu",
#if defined(__APPLE__)
                                           "-fuse-ld=lld",
#endif
                                           "-O1",
                                           "-fPIC",
                                           "-shared",
                                           "-nostdlib",
                                           "-o",
                                           Library.string(),
                                           Source.string()};
  std::vector<llvm::StringRef> Line{Clang};
  Line.insert(Line.end(), Arguments.begin(), Arguments.end());
  ASSERT_EQ(llvm::sys::ExecuteAndWait(Clang, Line), 0);

  neverd_session_t Session = neverd_session_create();
  ASSERT_EQ(neverd_session_load(Session, Library.string().c_str()), 1);
  const auto Entry = [&](const char *Name) {
    const int Index = neverd_func_find_by_name(Session, Name);
    return Index < 0 ? neverd_va_t(0) : neverd_func_entry(Session, Index);
  };
  const neverd_va_t Inc = Entry("inc"), Twice = Entry("twice");
  ASSERT_TRUE(Inc && Twice);

  auto Bytes = llvm::MemoryBuffer::getFile(Library.string());
  ASSERT_TRUE(bool(Bytes));
  const auto Digest =
      llvm::SHA256::hash(llvm::arrayRefFromStringRef((*Bytes)->getBuffer()));
  const std::string Hash(Digest.begin(), Digest.end());
  constexpr uint64_t Nowhere = 0x7FFF0000;
  const auto Write = [&](const std::string &InputHash) {
    Records Contents{
        {key(Inc, 'N'), "plus_one"},
        {key(Twice, 'N'), "double_it"},
        {key(Nowhere, 'N'), "nowhere"},
        {key(Inc, 'S', 0), std::string("adds one\0", 9)},
        functionRange(Inc, 4),
        functionRange(Twice, 4),
        functionRange(Nowhere, 4),
        {"N$ funcs", le64(FunctionsNode)},
        {"NRoot Node", le64(RootNode)},
        {key(RootNode, 'S', 0x545), InputHash},
    };
    const fs::path Path = Directory / "pair.i64";
    std::ofstream(Path, std::ios::binary)
        << database(Contents, /*Split=*/true)->getBuffer().str();
    return Path.string();
  };

  const std::string Path = Write(Hash);
  auto Names = llvm::json::parse(takeString(
      neverd_ida_database_json(Path.c_str(), R"({"kind":"names"})")));
  ASSERT_TRUE(bool(Names)) << llvm::toString(Names.takeError());
  ASSERT_TRUE(Names->getAsObject()->getArray("items"));
  EXPECT_EQ(Names->getAsObject()->getArray("items")->size(), 3u);

  // Wrong option types are rejected before importing, even for a matching image.
  for (const auto &[Options, Key] :
       std::initializer_list<std::pair<const char *, const char *>>{
           {R"({"dry_run":"true"})", "dry_run"},
           {R"({"persist":0})", "persist"},
           {R"({"comments":null})", "comments"},
           {R"({"names":false})", "names"}}) {
    SCOPED_TRACE(Options);
    const char *Unexpected =
        neverd_ida_import_json(Session, Path.c_str(), Options);
    EXPECT_EQ(Unexpected, nullptr);
    neverd_free_string(Unexpected);
    EXPECT_NE(std::string(neverd_last_error(Session)).find(Key),
              std::string::npos);
    EXPECT_EQ(Entry("inc"), Inc);
    EXPECT_EQ(Entry("plus_one"), 0u);
    EXPECT_TRUE(takeString(neverd_annotation_get(Session, Inc)).empty());
  }

  auto Preview = llvm::json::parse(takeString(
      neverd_ida_import_json(Session, Path.c_str(), R"({"dry_run":true})")));
  ASSERT_TRUE(bool(Preview)) << llvm::toString(Preview.takeError());
  ASSERT_TRUE(Preview->getAsObject());
  EXPECT_EQ(Preview->getAsObject()->getBoolean("dry_run"), true);
  EXPECT_EQ(Entry("inc"), Inc);
  EXPECT_EQ(Entry("plus_one"), 0u);
  EXPECT_TRUE(takeString(neverd_annotation_get(Session, Inc)).empty());

  // Held for the session: the names and the comment apply, and the address
  // the image does not map is listed, not named.
  auto Imported = llvm::json::parse(takeString(
      neverd_ida_import_json(Session, Path.c_str(), R"({"persist":false})")));
  ASSERT_TRUE(bool(Imported)) << llvm::toString(Imported.takeError());
  const auto *Result = Imported->getAsObject();
  ASSERT_TRUE(Result) << neverd_last_error(Session);
  const auto *Applied = Result->getObject("names");
  ASSERT_TRUE(Applied);
  EXPECT_EQ(Applied->getInteger("applied"), 2);
  ASSERT_TRUE(Applied->getArray("refused"));
  ASSERT_EQ(Applied->getArray("refused")->size(), 1u);
  EXPECT_EQ(
      *(*Applied->getArray("refused"))[0].getAsObject()->getString("name"),
      "nowhere");
  EXPECT_EQ(Result->getObject("comments")->getInteger("applied"), 1);
  EXPECT_EQ(Entry("plus_one"), Inc);
  EXPECT_EQ(Entry("double_it"), Twice);
  EXPECT_EQ(takeString(neverd_annotation_get(Session, Inc)), "adds one");
  neverd_session_destroy(Session);

  // Nothing was saved: a new session of the same file has the old names.
  Session = neverd_session_create();
  ASSERT_EQ(neverd_session_load(Session, Library.string().c_str()), 1);
  EXPECT_EQ(Entry("plus_one"), 0u);
  EXPECT_EQ(Entry("inc"), Inc);
  EXPECT_TRUE(takeString(neverd_annotation_get(Session, Inc)).empty());

  // A database of another input names nothing.
  const std::string Other = Write(std::string(32, '\x5A'));
  EXPECT_EQ(neverd_ida_import_json(Session, Other.c_str(), nullptr), nullptr);
  EXPECT_NE(std::string(neverd_last_error(Session)).find("another input"),
            std::string::npos);
  EXPECT_EQ(Entry("plus_one"), 0u);
  neverd_session_destroy(Session);
}

} // namespace

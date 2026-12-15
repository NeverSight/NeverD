// What callers pass a function, as their decompiled C shows it.
#include "gtest/gtest.h"

#include "neverd/sdk/NeverDCAPI.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/Program.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {
std::string takeString(const char *Value) {
  std::string Text = Value ? Value : "";
  neverd_free_string(Value);
  return Text;
}

TEST(CallArgumentsCAPI, EachCallerShowsWhatItPassesTheCallee) {
#if !(defined(__linux__) && defined(__x86_64__))
  GTEST_SKIP() << "the fixture links an x86-64 ELF shared object";
#endif
  if (std::string(NEVERD_TEST_CLANG).empty())
    GTEST_SKIP() << "Clang is required for the fixture";
  llvm::SmallString<128> Temp;
  ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("neverd-call-args", Temp));
  const std::filesystem::path Directory(std::string(Temp.str()));
  const auto Source = Directory / "calls.c";
  std::ofstream(Source) << R"src(
__attribute__((noinline)) int pick(const char *xs, long i) { return xs[i]; }
__attribute__((noinline)) int first(char **v) { return pick(v[0], 3); }
__attribute__((noinline)) int second(const char *s, long n) {
  return pick(s, n + 1) + pick("literal, (x)", 0);
}
)src";
  const auto Library = Directory / "calls.so";
  const std::string Clang = NEVERD_TEST_CLANG;
  // Hidden symbols are called directly: a call of an exported function in
  // a shared object goes through its PLT stub, which refers to the stub.
  // The arguments own their text: StringRefs to temporaries would dangle.
  const std::string LibraryPath = Library.string(),
                    SourcePath = Source.string();
  std::vector<llvm::StringRef> Compile = {Clang,
                                          "--target=x86_64-linux-gnu",
                                          "-O1",
                                          "-fPIC",
                                          "-fvisibility=hidden",
                                          "-shared",
                                          "-nostdlib",
                                          "-o",
                                          LibraryPath,
                                          SourcePath};
  ASSERT_EQ(llvm::sys::ExecuteAndWait(Clang, Compile), 0);

  neverd_session_t Session = neverd_session_create();
  ASSERT_NE(Session, nullptr);
  ASSERT_EQ(neverd_session_load(Session, Library.string().c_str()), 1);
  const int Index = neverd_func_find_by_name(Session, "pick");
  ASSERT_GE(Index, 0);
  const neverd_va_t Pick = neverd_func_entry(Session, Index);

  auto Parsed = llvm::json::parse(
      takeString(neverd_call_arguments_json(Session, Pick, 8)));
  ASSERT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
  const auto *Result = Parsed->getAsObject();
  ASSERT_NE(Result, nullptr);
  EXPECT_EQ(Result->getBoolean("complete"), true);
  EXPECT_EQ(Result->getInteger("callers"), 2);
  std::vector<std::vector<std::string>> First, Second;
  for (const auto &Call : *Result->getArray("calls")) {
    const auto *Row = Call.getAsObject();
    ASSERT_NE(Row, nullptr);
    const auto *Arguments = Row->getArray("arguments");
    ASSERT_NE(Arguments, nullptr) << llvm::formatv("{0:2}", Call).str();
    std::vector<std::string> Spelled;
    for (const auto &Argument : *Arguments)
      Spelled.push_back(Argument.getAsString()->str());
    (Row->getString("caller_name") == "first" ? First : Second)
        .push_back(std::move(Spelled));
  }
  // A number as the C spells it, without the conversion it may carry.
  const auto Number = [](llvm::StringRef Spelled) {
    if (Spelled.consume_front("("))
      Spelled = Spelled.drop_front(Spelled.find(')') + 1);
    return Spelled.str();
  };
  ASSERT_EQ(First.size(), 1u);
  ASSERT_EQ(First[0].size(), 2u);
  EXPECT_EQ(Number(First[0][1]), "3");
  ASSERT_EQ(Second.size(), 2u);
  // A string's comma and parentheses stay in the argument that holds them.
  const bool Literal =
      (Second[0].size() == 2 && Second[0][0] == "\"literal, (x)\"" &&
       Number(Second[0][1]) == "0") ||
      (Second[1].size() == 2 && Second[1][0] == "\"literal, (x)\"" &&
       Number(Second[1][1]) == "0");
  EXPECT_TRUE(Literal) << llvm::formatv("{0:2}", *Parsed).str();

  for (const int Count : {0, 65})
    EXPECT_EQ(neverd_call_arguments_json(Session, Pick, Count), nullptr);
  neverd_session_destroy(Session);
  std::error_code Ignored;
  std::filesystem::remove_all(Directory, Ignored);
}
} // namespace

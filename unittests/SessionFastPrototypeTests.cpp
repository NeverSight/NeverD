//===- SessionFastPrototypeTests.cpp - Prototypes in fast text -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast text of a session writes a function as its user declares it, or
/// else as the program's debug information does, in every form it is asked
/// for: whole, of one function, and in pages kept between two questions.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/sdk/NeverDCAPI.h"

#include "llvm/Support/Error.h"
#include "llvm/Support/JSON.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>

namespace {

std::string takeText(const char *Value) {
  if (!Value)
    return {};
  std::string Text(Value);
  neverd_free_string(Value);
  return Text;
}

/// The line of \p Text that has \p Part.
std::string lineWith(const std::string &Text, const std::string &Part) {
  const size_t At = Text.find(Part);
  if (At == std::string::npos)
    return {};
  const size_t Break = Text.rfind('\n', At);
  const size_t Start = Break == std::string::npos ? 0 : Break + 1;
  return Text.substr(Start, Text.find('\n', At) - Start);
}

class SessionFastPrototype : public ::testing::Test {
protected:
  void SetUp() override {
    static std::atomic<unsigned> Sequence{0};
    const auto Stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    Directory = std::filesystem::temp_directory_path() /
                ("neverd-fast-prototype-" + std::to_string(Stamp) + "-" +
                 std::to_string(Sequence.fetch_add(1)));
    std::filesystem::create_directories(Directory);
    // Alone in its folder, the image finds no PDB of its own.
    Image = Directory / "cases.exe";
    std::filesystem::copy_file(fixture("safety_cases_pe_x64.exe"), Image);
    Session = neverd_session_create();
  }
  void TearDown() override {
    neverd_session_destroy(Session);
    std::error_code Ignored;
    std::filesystem::remove_all(Directory, Ignored);
  }

  static std::filesystem::path fixture(const char *Name) {
    return std::filesystem::path(__FILE__).parent_path() / "safety" /
           "fixtures" / "binaries" / Name;
  }

  void load(bool WithPDB) {
    if (WithPDB)
      neverd_session_set_pdb_path(
          Session, fixture("safety_cases_pe_x64.pdb").string().c_str());
    ASSERT_EQ(neverd_session_load(Session, Image.string().c_str()), 1)
        << takeText(neverd_last_error(Session));
    ASSERT_GT(neverd_session_discover_functions(Session), 0);
  }

  neverd_va_t entryOf(const char *Name) {
    const int Index = neverd_func_find_by_name(Session, Name);
    EXPECT_GE(Index, 0) << Name;
    return Index < 0 ? 0 : neverd_func_entry(Session, Index);
  }

  /// The heading of the function \p Name at \p Entry, which every form of the
  /// text must give.
  std::string heading(neverd_va_t Entry, const std::string &Name) {
    const std::string Called = Name + "(";
    const std::string One = lineWith(
        takeText(neverd_fast_decompile_function(Session, Entry)), Called);
    // The first line with the name in the whole text may be a call of it.
    EXPECT_NE(takeText(neverd_fast_decompile(Session)).find("\n" + One + "\n"),
              std::string::npos)
        << One;
    // The bounded view is read from the whole one where that is kept.
    for (const char *View : {"fast", "fast-bounded"}) {
      auto Page = llvm::json::parse(
          takeText(neverd_ir_view_json(Session, Entry, View, 0, 8)));
      if (!Page) {
        ADD_FAILURE() << llvm::toString(Page.takeError());
        continue;
      }
      const auto Text = Page->getAsObject()->getString("text");
      EXPECT_EQ(lineWith(Text.value_or("").str(), Called), One) << View;
    }
    return One;
  }

  neverd_session_t Session = nullptr;
  std::filesystem::path Directory, Image;
};

TEST_F(SessionFastPrototype, HeadingsAreWhatTheDebugInformationDeclares) {
  ASSERT_NO_FATAL_FAILURE(load(/*WithPDB=*/true));
  const neverd_va_t Entry = entryOf("interproc_isolation_entry");
  EXPECT_EQ(heading(Entry, "interproc_isolation_entry"),
            "void interproc_isolation_entry()");
  // Its code ends in a call and says no more than that the result may be
  // the called function's.
  neverd_session_destroy(Session);
  Session = neverd_session_create();
  ASSERT_NO_FATAL_FAILURE(load(/*WithPDB=*/false));
  const std::string Name = takeText(
      neverd_func_name(Session, neverd_func_find_by_addr(Session, Entry)));
  EXPECT_EQ(heading(Entry, Name), "uint64_t " + Name + "()");
}

TEST_F(SessionFastPrototype, TheUsersDeclarationComesFirst) {
  ASSERT_NO_FATAL_FAILURE(load(/*WithPDB=*/true));
  const std::string Name = "interproc_isolation_entry";
  const neverd_va_t Entry = entryOf(Name.c_str());
  ASSERT_EQ(neverd_prepare_fast_view(Session), 1);
  EXPECT_EQ(heading(Entry, Name), "void interproc_isolation_entry()");
  const auto Declare = [&](const char *Edit) {
    return neverd_func_edit(Session, Entry, Edit);
  };
  // What was read before the declaration is not shown after it.
  ASSERT_EQ(Declare(R"J({"type":"long long f(int n, double by, char *to)"})J"),
            0)
      << takeText(neverd_last_error(Session));
  EXPECT_EQ(heading(Entry, Name),
            "uint64_t interproc_isolation_entry(uint32_t rcx, uint64_t xmm1_0, "
            "uint64_t r8)");
  ASSERT_EQ(Declare(R"J({"type":"short f(void)"})J"), 0)
      << takeText(neverd_last_error(Session));
  EXPECT_EQ(heading(Entry, Name), "uint16_t interproc_isolation_entry()");
  // The two entries have the same PDB signature. Editing one must leave
  // the other with its original declaration in every view.
  const std::string Other = "interproc_budget_entry";
  const neverd_va_t Peer = entryOf(Other.c_str());
  ASSERT_NE(Peer, Entry);
  EXPECT_EQ(heading(Peer, Other), "void interproc_budget_entry()");
  // Without one the debug information's stands again.
  ASSERT_EQ(Declare(R"J({"type":null})J"), 0)
      << takeText(neverd_last_error(Session));
  EXPECT_EQ(heading(Entry, Name), "void interproc_isolation_entry()");
}

TEST_F(SessionFastPrototype, RestoringAndDroppingSavedDeclarations) {
  ASSERT_NO_FATAL_FAILURE(load(/*WithPDB=*/true));
  const std::string Name = "interproc_isolation_entry";
  const neverd_va_t Entry = entryOf(Name.c_str());
  ASSERT_EQ(neverd_func_edit(Session, Entry, R"J({"type":"short f(void)"})J"),
            0);
  ASSERT_EQ(neverd_functions_save(Session), 0);
  EXPECT_EQ(heading(Entry, Name), "uint16_t " + Name + "()");
  ASSERT_EQ(neverd_func_edit(Session, Entry, R"J({"type":"int f(void)"})J"), 0);
  EXPECT_EQ(heading(Entry, Name), "uint32_t " + Name + "()");
  ASSERT_EQ(neverd_functions_load(Session), 0);
  EXPECT_EQ(heading(Entry, Name), "uint16_t " + Name + "()");
  ASSERT_EQ(neverd_func_delete(Session, Entry), 0);
  ASSERT_EQ(neverd_func_create(Session, Entry), 0);
  EXPECT_EQ(heading(Entry, Name), "void " + Name + "()");
  ASSERT_EQ(neverd_functions_load(Session), 0);
  EXPECT_EQ(heading(Entry, Name), "uint16_t " + Name + "()");
}

TEST_F(SessionFastPrototype, LocalTypeChangesWithTheSameDeclaration) {
  ASSERT_NO_FATAL_FAILURE(load(/*WithPDB=*/true));
  const std::string Name = "interproc_isolation_entry";
  const neverd_va_t Entry = entryOf(Name.c_str());
  const auto Define = [&](const char *Source) {
    auto Result = llvm::json::parse(
        takeText(neverd_local_types_declare(Session, Source, nullptr)));
    if (!Result) {
      ADD_FAILURE() << llvm::toString(Result.takeError());
      return;
    }
    const auto *Report = Result->getAsObject();
    ASSERT_NE(Report, nullptr);
    const auto *Problems = Report->getArray("problems");
    ASSERT_NE(Problems, nullptr);
    ASSERT_TRUE(Problems->empty());
  };
  ASSERT_NO_FATAL_FAILURE(Define("typedef short UserCount;"));
  ASSERT_EQ(
      neverd_func_edit(Session, Entry, R"J({"type":"UserCount f(void)"})J"), 0);
  EXPECT_EQ(heading(Entry, Name), "uint16_t " + Name + "()");
  ASSERT_NO_FATAL_FAILURE(Define("typedef int UserCount;"));
  EXPECT_EQ(heading(Entry, Name), "uint32_t " + Name + "()");
}

} // namespace

//===- IRHelpTests.cpp - Built-in IR reference ----------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise the real C API and CLI against the embedded IR reference: the
/// lookup of an operation as a LowIR or MedIR table spells it, every interface
/// language, the documentation of every operation the engine has, and the
/// agreement of the CLI with the C API.
//===----------------------------------------------------------------------===//

#include "../../TestProcess.h"
#include "gtest/gtest.h"

#include "neverd/ir/NdOps.h"
#include "neverd/sdk/NeverDCAPIIRHelp.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"

#include <array>
#include <filesystem>
#include <set>
#include <string>

namespace {

constexpr std::array<const char *, 11> Languages = {
    "en", "zh-CN", "zh-TW", "ja", "ko", "fr", "de", "es", "it", "ru", "ar"};

std::string take(const char *Text) {
  if (!Text)
    return {};
  std::string Copy(Text);
  neverd_free_string(Text);
  return Copy;
}

bool hasNonAscii(const std::string &Text) {
  for (const unsigned char Byte : Text)
    if (Byte >= 0x80)
      return true;
  return false;
}

class IRHelp : public ::testing::Test {
protected:
  void SetUp() override {
    Session = neverd_session_create();
    ASSERT_NE(Session, nullptr);
  }
  void TearDown() override { neverd_session_destroy(Session); }

  static llvm::json::Object parse(const std::string &Text) {
    EXPECT_FALSE(Text.empty());
    auto Parsed = llvm::json::parse(Text);
    if (!Parsed) {
      ADD_FAILURE() << llvm::toString(Parsed.takeError());
      return {};
    }
    const llvm::json::Object *Object = Parsed->getAsObject();
    if (!Object) {
      ADD_FAILURE() << "the reply is not a JSON object";
      return {};
    }
    return *Object;
  }

  /// The reply for \p Name, parsed; an empty object when the call fails.
  llvm::json::Object ask(const char *Name, const char *Language = "en") {
    const std::string Text = take(neverd_ir_help_json(Session, Name, Language));
    EXPECT_FALSE(Text.empty()) << take(neverd_last_error(Session));
    return parse(Text);
  }

  llvm::json::Object list(const char *Language = "en") {
    const std::string Text = take(neverd_ir_help_list_json(Session, Language));
    EXPECT_FALSE(Text.empty()) << take(neverd_last_error(Session));
    return parse(Text);
  }

  neverd_session_t Session = nullptr;
};

std::string entryText(const llvm::json::Object &Reply, llvm::StringRef Field) {
  const llvm::json::Object *Entry = Reply.getObject("entry");
  if (!Entry)
    return {};
  return Entry->getString(Field).value_or("").str();
}

size_t arraySize(const llvm::json::Object &Reply, llvm::StringRef Field) {
  const llvm::json::Object *Entry = Reply.getObject("entry");
  const llvm::json::Array *Items = Entry ? Entry->getArray(Field) : nullptr;
  return Items ? Items->size() : 0;
}

TEST_F(IRHelp, AnswersWithoutALoadedBinary) {
  EXPECT_EQ(neverd_ir_help_json(nullptr, "INT_ADD", "en"), nullptr);
  EXPECT_EQ(neverd_ir_help_list_json(nullptr, "en"), nullptr);
  const auto Reply = ask("INT_ADD");
  EXPECT_EQ(neverd_session_is_loaded(Session), 0);
  EXPECT_EQ(Reply.getBoolean("found"), true);
  EXPECT_EQ(Reply.getInteger("schema_version"), 1);
  EXPECT_EQ(Reply.getString("kind"), "operation");
  EXPECT_EQ(entryText(Reply, "opcode"), "INT_ADD");
  EXPECT_FALSE(entryText(Reply, "summary").empty());
  EXPECT_NE(entryText(Reply, "operation").find("{out}"), std::string::npos);
  EXPECT_FALSE(entryText(Reply, "group_name").empty());
  EXPECT_EQ(arraySize(Reply, "inputs"), 2u);
  EXPECT_GE(arraySize(Reply, "examples"), 1u);
  EXPECT_EQ(arraySize(Reply, "levels"), 2u);
  // The entry says which levels hold the operation.
  const llvm::json::Array *Levels =
      Reply.getObject("entry")->getArray("levels");
  ASSERT_NE(Levels, nullptr);
  EXPECT_EQ((*Levels)[0].getAsString(), "low");
  EXPECT_EQ((*Levels)[1].getAsString(), "med");
  EXPECT_NE(Reply.getObject("labels"), nullptr);
  // A name is required, and the list needs none.
  EXPECT_EQ(neverd_ir_help_json(Session, nullptr, "en"), nullptr);
  EXPECT_FALSE(take(neverd_last_error(Session)).empty());
}

TEST_F(IRHelp, EveryInterfaceLanguageHasItsOwnText) {
  const std::string English = entryText(ask("INT_ADD", "en"), "summary");
  ASSERT_FALSE(English.empty());
  for (const char *Language : Languages) {
    SCOPED_TRACE(Language);
    const auto Reply = ask("INT_ADD", Language);
    EXPECT_EQ(Reply.getString("language"), Language);
    ASSERT_EQ(Reply.getBoolean("found"), true);
    const llvm::json::Object *Entry = Reply.getObject("entry");
    ASSERT_NE(Entry, nullptr);
    EXPECT_EQ(Entry->getBoolean("fallback"), false);
    const std::string Summary = entryText(Reply, "summary");
    EXPECT_FALSE(Summary.empty());
    const llvm::json::Object *Labels = Reply.getObject("labels");
    ASSERT_NE(Labels, nullptr);
    EXPECT_FALSE(Labels->getString("summary").value_or("").empty());
    const std::string Code = Language;
    if (Code != "en")
      EXPECT_NE(Summary, English);
    // The languages written in another script cannot be English by accident.
    const bool Latin = Code == "en" || Code == "fr" || Code == "de" ||
                       Code == "es" || Code == "it";
    if (!Latin)
      EXPECT_TRUE(hasNonAscii(Summary));
  }
}

TEST_F(IRHelp, LocaleSpellingsNameTheirLanguage) {
  const auto summary = [&](const char *Language) {
    return entryText(ask("INT_ADD", Language), "summary");
  };
  EXPECT_EQ(summary("zh_CN.UTF-8"), summary("zh-CN"));
  EXPECT_EQ(summary("zh_TW"), summary("zh-TW"));
  EXPECT_EQ(summary("zh-Hant"), summary("zh-TW"));
  EXPECT_EQ(summary("zh"), summary("zh-CN"));
  EXPECT_EQ(summary("ja_JP.UTF-8"), summary("ja"));
  EXPECT_EQ(summary("de_DE@euro"), summary("de"));
  EXPECT_EQ(summary("EN"), summary("en"));
  // A language the reference lacks, and no language at all, are English.
  EXPECT_EQ(summary("pt_BR"), summary("en"));
  EXPECT_EQ(summary(""), summary("en"));
  EXPECT_EQ(summary("C"), summary("en"));
}

TEST_F(IRHelp, ReadsTheSpellingATableWrites) {
  const std::string Summary = entryText(ask("INT_ADD"), "summary");
  // The case of a name does not matter, nor the words a row adds after it.
  EXPECT_EQ(entryText(ask("int_add"), "summary"), Summary);
  EXPECT_EQ(entryText(ask("  Int_Add  "), "summary"), Summary);
  EXPECT_EQ(entryText(ask("INT_ADD eax:4"), "summary"), Summary);
  EXPECT_EQ(entryText(ask("NdOp::INT_ADD"), "summary"), Summary);

  // The memory ordering and the address space of an atomic row.
  const auto Atomic = ask("ATOMIC_ADD seq_cst");
  ASSERT_EQ(Atomic.getBoolean("found"), true);
  EXPECT_EQ(entryText(Atomic, "opcode"), "ATOMIC_ADD");

  // MedIR's phi is documented, as an operation of MedIR alone.
  const auto Phi = ask("PHI");
  ASSERT_EQ(Phi.getBoolean("found"), true);
  EXPECT_EQ(arraySize(Phi, "levels"), 1u);
  EXPECT_EQ((*Phi.getObject("entry")->getArray("levels"))[0].getAsString(),
            "med");
  // A variable list of inputs is marked on the last of them.
  const llvm::json::Array *Inputs = Phi.getObject("entry")->getArray("inputs");
  ASSERT_NE(Inputs, nullptr);
  ASSERT_EQ(Inputs->size(), 1u);
  EXPECT_EQ((*Inputs)[0].getAsObject()->getBoolean("variadic"), true);

  // An operation with no output says so by having no output text.
  const auto Store = ask("STORE");
  ASSERT_EQ(Store.getBoolean("found"), true);
  EXPECT_EQ(Store.getObject("entry")->getObject("output"), nullptr);
  EXPECT_NE(ask("LOAD").getObject("entry")->getObject("output"), nullptr);
}

TEST_F(IRHelp, TopicsExplainTheNotation) {
  for (const char *Topic : {"lowir", "medir", "operands", "ordering"}) {
    SCOPED_TRACE(Topic);
    const auto Reply = ask(Topic, "fr");
    ASSERT_EQ(Reply.getBoolean("found"), true);
    EXPECT_EQ(Reply.getString("kind"), "topic");
    EXPECT_EQ(entryText(Reply, "topic"), Topic);
    EXPECT_FALSE(entryText(Reply, "title").empty());
    EXPECT_GE(arraySize(Reply, "paragraphs"), 1u);
  }
  EXPECT_EQ(entryText(ask("LowIR"), "topic"), "lowir");
}

TEST_F(IRHelp, EveryOperationOfTheEngineIsDocumentedInEveryLanguage) {
  std::set<std::string> Operations = {
#define X(Name) #Name,
      ND_OP_LIST(X)
#undef X
  };
  // The reference also documents MedIR's phi.
  Operations.insert("PHI");
  ASSERT_GE(Operations.size(), 70u);
  for (const char *Language : Languages) {
    SCOPED_TRACE(Language);
    for (const std::string &Operation : Operations) {
      const auto Reply = ask(Operation.c_str(), Language);
      ASSERT_EQ(Reply.getBoolean("found"), true) << Operation;
      EXPECT_EQ(entryText(Reply, "opcode"), Operation);
      EXPECT_EQ(Reply.getObject("entry")->getBoolean("fallback"), false)
          << Operation;
      EXPECT_FALSE(entryText(Reply, "summary").empty()) << Operation;
      EXPECT_FALSE(entryText(Reply, "operation").empty()) << Operation;
    }
  }
}

TEST_F(IRHelp, TheListNamesEveryOperationInTeachingOrder) {
  const auto Reply = list("en");
  ASSERT_EQ(Reply.getBoolean("found"), true);
  const llvm::json::Array *Entries = Reply.getArray("entries");
  ASSERT_NE(Entries, nullptr);
  EXPECT_EQ(Reply.getInteger("count"), int64_t(Entries->size()));
  std::set<std::string> Seen;
  for (const llvm::json::Value &Item : *Entries) {
    const llvm::json::Object *Entry = Item.getAsObject();
    ASSERT_NE(Entry, nullptr);
    const std::string Opcode = Entry->getString("opcode").value_or("").str();
    EXPECT_FALSE(Opcode.empty());
    EXPECT_TRUE(Seen.insert(Opcode).second) << Opcode << " is listed twice";
    EXPECT_FALSE(Entry->getString("summary").value_or("").empty()) << Opcode;
    EXPECT_FALSE(Entry->getString("group_name").value_or("").empty()) << Opcode;
  }
  // The teaching order starts with the moves and ends with the specials.
  EXPECT_EQ((*Entries)[0].getAsObject()->getString("opcode"), "COPY");
  EXPECT_EQ(Entries->back().getAsObject()->getString("group"), "special");
  EXPECT_EQ(Seen.count("INT_ADD"), 1u);
  EXPECT_EQ(Seen.count("PHI"), 1u);
  const llvm::json::Array *Topics = Reply.getArray("topics");
  ASSERT_NE(Topics, nullptr);
  EXPECT_EQ(Topics->size(), 4u);
  // Every language lists the same operations in the same order.
  for (const char *Language : Languages) {
    SCOPED_TRACE(Language);
    const auto Other = list(Language);
    const llvm::json::Array *OtherEntries = Other.getArray("entries");
    ASSERT_NE(OtherEntries, nullptr);
    ASSERT_EQ(OtherEntries->size(), Entries->size());
    for (size_t Index = 0; Index < Entries->size(); ++Index)
      EXPECT_EQ((*OtherEntries)[Index].getAsObject()->getString("opcode"),
                (*Entries)[Index].getAsObject()->getString("opcode"));
  }
}

TEST_F(IRHelp, ExamplesCarryTheirValues) {
  const auto Reply = ask("INT_ADD", "ja");
  const llvm::json::Array *Examples =
      Reply.getObject("entry")->getArray("examples");
  ASSERT_NE(Examples, nullptr);
  ASSERT_GE(Examples->size(), 2u);
  const llvm::json::Object *First = (*Examples)[0].getAsObject();
  ASSERT_NE(First, nullptr);
  EXPECT_EQ(First->getString("op"), "INT_ADD eax:4 = ecx:4 edx:4");
  const llvm::json::Array *Before = First->getArray("before");
  const llvm::json::Array *After = First->getArray("after");
  ASSERT_NE(Before, nullptr);
  ASSERT_NE(After, nullptr);
  ASSERT_EQ(Before->size(), 2u);
  ASSERT_EQ(After->size(), 1u);
  // A value is a [name, text] pair.
  const llvm::json::Array *Sum = (*After)[0].getAsArray();
  ASSERT_NE(Sum, nullptr);
  ASSERT_EQ(Sum->size(), 2u);
  EXPECT_EQ((*Sum)[0].getAsString(), "eax");
  EXPECT_EQ((*Sum)[1].getAsString(), "0x30");
  // The note of an example is in the language of the reply.
  bool Noted = false;
  for (const llvm::json::Value &Item : *Examples)
    if (const auto Note = Item.getAsObject()->getString("note")) {
      Noted = true;
      EXPECT_TRUE(hasNonAscii(Note->str()));
    }
  EXPECT_TRUE(Noted);
}

TEST_F(IRHelp, UnknownInputsAreAnsweredNotGuessed) {
  const auto Missing = ask("NO_SUCH_OP", "de");
  EXPECT_EQ(Missing.getBoolean("found"), false);
  EXPECT_EQ(Missing.getString("reason"), "no_entry");
  const std::string Message = Missing.getString("message").value_or("").str();
  EXPECT_FALSE(Message.empty());
  EXPECT_NE(Message.find("NO_SUCH_OP"), std::string::npos);
  // The message is in the language of the reply.
  EXPECT_NE(Message,
            ask("NO_SUCH_OP", "en").getString("message").value_or("").str());

  // A name made of nothing is no name, and a blank one has no entry.
  EXPECT_EQ(neverd_ir_help_json(Session, "", "en"), nullptr);
  EXPECT_FALSE(take(neverd_last_error(Session)).empty());
  const auto Blank = ask("   ");
  EXPECT_EQ(Blank.getBoolean("found"), false);
  EXPECT_EQ(Blank.getString("reason"), "no_entry");
}

TEST_F(IRHelp, RepeatedQueriesAreIdentical) {
  const auto Once = take(neverd_ir_help_json(Session, "INT_SDIV", "ko"));
  ASSERT_FALSE(Once.empty());
  EXPECT_EQ(take(neverd_ir_help_json(Session, "INT_SDIV", "ko")), Once);
  const auto List = take(neverd_ir_help_list_json(Session, "ko"));
  ASSERT_FALSE(List.empty());
  EXPECT_EQ(take(neverd_ir_help_list_json(Session, "ko")), List);
  EXPECT_TRUE(take(neverd_last_error(Session)).empty());
}

std::string runCLI(const std::string &Arguments, int &ExitCode) {
  llvm::SmallString<128> Directory;
  EXPECT_FALSE(
      llvm::sys::fs::createUniqueDirectory("neverd-ir-query", Directory));
  const std::filesystem::path Path(Directory.str().str());
  auto Remove = llvm::scope_exit([&] { std::filesystem::remove_all(Path); });
  const auto Output = (Path / "reply.txt").string();
  const auto Command = neverd::test::shellQuote(NEVERD_IR_CLI) + " ir " +
                       Arguments + neverd::test::redirectStdout(Output) +
                       neverd::test::silenceStderr();
  ExitCode =
      neverd::test::systemExitCode(neverd::test::runShellCommand(Command));
  auto Buffer = llvm::MemoryBuffer::getFile(Output);
  if (!Buffer)
    return {};
  return (*Buffer)->getBuffer().str();
}

TEST(IRHelpPublic, CLIAndCUseIdenticalReplies) {
  auto Session = neverd_session_create();
  ASSERT_NE(Session, nullptr);
  auto Destroy = llvm::scope_exit([&] { neverd_session_destroy(Session); });
  struct Query {
    const char *Name; // As the shell receives it.
    const char *Language;
  };
  for (const Query &Q :
       {Query{"INT_ADD", "zh-CN"}, Query{"ATOMIC_ADD seq_cst", "de"},
        Query{"PHI", "ar"}, Query{"cond_br", "fr"}, Query{"lowir", "ja"},
        Query{"medir", "ko"}, Query{"ordering", "ru"}}) {
    SCOPED_TRACE(std::string(Q.Name) + " " + Q.Language);
    int ExitCode = -1;
    // The shell hands the words to the command one by one, as written.
    const std::string Printed = runCLI(
        std::string("--lang=") + Q.Language + " --json " + Q.Name, ExitCode);
    ASSERT_EQ(ExitCode, 0);
    auto CLI = llvm::json::parse(Printed);
    ASSERT_TRUE(bool(CLI)) << llvm::toString(CLI.takeError());
    auto API = llvm::json::parse(
        take(neverd_ir_help_json(Session, Q.Name, Q.Language)));
    ASSERT_TRUE(bool(API)) << llvm::toString(API.takeError());
    EXPECT_EQ(*CLI, *API);
  }

  // The listing agrees as well.
  int ExitCode = -1;
  const std::string Listed = runCLI("--lang=fr --list --json", ExitCode);
  ASSERT_EQ(ExitCode, 0);
  auto CLI = llvm::json::parse(Listed);
  ASSERT_TRUE(bool(CLI)) << llvm::toString(CLI.takeError());
  auto API = llvm::json::parse(take(neverd_ir_help_list_json(Session, "fr")));
  ASSERT_TRUE(bool(API)) << llvm::toString(API.takeError());
  EXPECT_EQ(*CLI, *API);
}

TEST(IRHelpPublic, CLIPrintsReadableTextAndFailsLoudly) {
  int ExitCode = -1;
  const std::string Text = runCLI("--lang=en INT_ADD", ExitCode);
  EXPECT_EQ(ExitCode, 0);
  EXPECT_NE(Text.find("INT_ADD"), std::string::npos);
  EXPECT_NE(Text.find("LowIR, MedIR"), std::string::npos);
  EXPECT_NE(Text.find("out = a + b"), std::string::npos);
  EXPECT_NE(Text.find("eax=0x30"), std::string::npos);

  // The words of a LowIR row are read as the operation's name and its tail.
  runCLI("--lang=en ATOMIC_ADD seq_cst", ExitCode);
  EXPECT_EQ(ExitCode, 0);

  // An unknown name is an error, and a missing one is too.
  runCLI("NO_SUCH_OP", ExitCode);
  EXPECT_NE(ExitCode, 0);
  runCLI("--lang=en", ExitCode);
  EXPECT_NE(ExitCode, 0);
  runCLI("--list INT_ADD", ExitCode);
  EXPECT_NE(ExitCode, 0);

  // The list prints one operation a line, then the topics.
  const std::string Listing = runCLI("--lang=en --list", ExitCode);
  EXPECT_EQ(ExitCode, 0);
  EXPECT_NE(Listing.find("\nINT_ADD\t"), std::string::npos);
  EXPECT_NE(Listing.find("\nlowir\t"), std::string::npos);
}

} // namespace

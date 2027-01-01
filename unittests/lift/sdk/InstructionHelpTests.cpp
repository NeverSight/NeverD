//===- InstructionHelpTests.cpp - Built-in instruction reference ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise the real C API and CLI against the embedded instruction
/// reference: the lookup of a mnemonic as a listing spells it, every interface
/// language, and the agreement of the CLI with the C API.
//===----------------------------------------------------------------------===//

#include "../../TestProcess.h"
#include "gtest/gtest.h"

#include "neverd/sdk/NeverDCAPIInstructionHelp.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"

#include <array>
#include <filesystem>
#include <string>
#include <utility>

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

class InstructionHelp : public ::testing::Test {
protected:
  void SetUp() override {
    Session = neverd_session_create();
    ASSERT_NE(Session, nullptr);
  }
  void TearDown() override { neverd_session_destroy(Session); }

  /// The reply for \p Mnemonic, parsed; an empty object when the call fails.
  llvm::json::Object ask(const char *Architecture, const char *Mnemonic,
                         const char *Language = "en") {
    const std::string Text = take(neverd_instruction_help_json(
        Session, Architecture, Mnemonic, Language));
    EXPECT_FALSE(Text.empty()) << take(neverd_last_error(Session));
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

  neverd_session_t Session = nullptr;
};

std::string entryText(const llvm::json::Object &Reply, llvm::StringRef Field) {
  const llvm::json::Object *Entry = Reply.getObject("entry");
  if (!Entry)
    return {};
  return Entry->getString(Field).value_or("").str();
}

size_t noteCount(const llvm::json::Object &Reply) {
  const llvm::json::Object *Entry = Reply.getObject("entry");
  const llvm::json::Array *Notes = Entry ? Entry->getArray("notes") : nullptr;
  return Notes ? Notes->size() : 0;
}

TEST_F(InstructionHelp, AnswersWithoutALoadedBinary) {
  EXPECT_EQ(neverd_instruction_help_json(nullptr, "x86_64", "mov", "en"),
            nullptr);
  const auto Reply = ask("x86_64", "mov");
  EXPECT_EQ(neverd_session_is_loaded(Session), 0);
  EXPECT_EQ(Reply.getBoolean("found"), true);
  EXPECT_EQ(Reply.getInteger("schema_version"), 1);
  EXPECT_EQ(Reply.getString("family"), "x86");
  EXPECT_EQ(entryText(Reply, "mnemonic"), "mov");
  EXPECT_FALSE(entryText(Reply, "summary").empty());
  EXPECT_FALSE(entryText(Reply, "operation").empty());
  const llvm::json::Object *Entry = Reply.getObject("entry");
  ASSERT_NE(Entry, nullptr);
  ASSERT_NE(Entry->getArray("examples"), nullptr);
  EXPECT_FALSE(Entry->getArray("examples")->empty());
  // No architecture and no binary: the caller is told what to supply.
  EXPECT_EQ(neverd_instruction_help_json(Session, nullptr, "mov", "en"),
            nullptr);
  EXPECT_FALSE(take(neverd_last_error(Session)).empty());
}

TEST_F(InstructionHelp, EveryInterfaceLanguageHasItsOwnText) {
  const std::string English = entryText(ask("x86_64", "add", "en"), "summary");
  ASSERT_FALSE(English.empty());
  for (const char *Language : Languages) {
    SCOPED_TRACE(Language);
    const auto Reply = ask("x86_64", "add", Language);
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

TEST_F(InstructionHelp, LocaleSpellingsNameTheirLanguage) {
  const auto summary = [&](const char *Language) {
    return entryText(ask("x86_64", "add", Language), "summary");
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

TEST_F(InstructionHelp, ReadsTheSpellingAListingWrites) {
  // An alias leads to the entry that owns the text.
  const auto Je = ask("x86_64", "je");
  EXPECT_EQ(Je.getBoolean("found"), true);
  EXPECT_EQ(entryText(Je, "alias_of"), "jz");
  EXPECT_EQ(entryText(Je, "summary"),
            entryText(ask("x86_64", "jz"), "summary"));
  EXPECT_EQ(Je.getObject("entry")->getBoolean("fallback"), false);

  // Prefix words are explained next to the instruction they precede.
  const auto Rep = ask("x86_64", "rep movsb");
  ASSERT_EQ(Rep.getBoolean("found"), true);
  const llvm::json::Array *Prefixes = Rep.getArray("prefixes");
  ASSERT_NE(Prefixes, nullptr);
  ASSERT_EQ(Prefixes->size(), 1u);
  EXPECT_EQ((*Prefixes)[0].getAsObject()->getString("mnemonic"), "rep");
  EXPECT_EQ(entryText(Rep, "alias_of"), "movs");

  // The AVX spelling is the legacy instruction, said so in a note.
  const auto Vex = ask("x86_64", "vpaddd");
  ASSERT_EQ(Vex.getBoolean("found"), true);
  EXPECT_EQ(entryText(Vex, "mnemonic"), "paddd");
  EXPECT_EQ(noteCount(Vex), 1u);

  // AArch64: a condition after the dot, and the letters of an atomic.
  const auto Beq = ask("aarch64", "b.eq");
  ASSERT_EQ(Beq.getBoolean("found"), true);
  EXPECT_EQ(entryText(Beq, "mnemonic"), "b.cond");
  EXPECT_EQ(noteCount(Beq), 1u);
  const auto Ldaddalb = ask("arm64", "ldaddalb");
  ASSERT_EQ(Ldaddalb.getBoolean("found"), true);
  EXPECT_EQ(entryText(Ldaddalb, "mnemonic"), "ldadd");
  EXPECT_EQ(noteCount(Ldaddalb), 2u);

  // The condition code 0b1111 prints as nv and reads like al.
  const auto Bnv = ask("aarch64", "b.nv");
  ASSERT_EQ(Bnv.getBoolean("found"), true);
  EXPECT_EQ(entryText(Bnv, "mnemonic"), "b.cond");
  EXPECT_EQ(noteCount(Bnv), 1u);

  // The 128-bit and Translation Hardening atomics take an ordering only.
  const auto Ldclrpal = ask("aarch64", "ldclrpal");
  ASSERT_EQ(Ldclrpal.getBoolean("found"), true);
  EXPECT_EQ(entryText(Ldclrpal, "mnemonic"), "ldclrp");
  EXPECT_EQ(noteCount(Ldclrpal), 1u);
  const auto Rcwsswppal = ask("aarch64", "rcwsswppal");
  ASSERT_EQ(Rcwsswppal.getBoolean("found"), true);
  EXPECT_EQ(entryText(Rcwsswppal, "alias_of"), "rcwswp");
  EXPECT_EQ(noteCount(Rcwsswppal), 1u);
  EXPECT_EQ(ask("aarch64", "ldclrpb").getBoolean("found"), false);

  // FEAT_MOPS: a stage letter after the operation, option letters after it.
  const auto Cpyfprtwn = ask("aarch64", "cpyfprtwn");
  ASSERT_EQ(Cpyfprtwn.getBoolean("found"), true);
  EXPECT_EQ(entryText(Cpyfprtwn, "mnemonic"), "cpyfp");
  EXPECT_EQ(noteCount(Cpyfprtwn), 2u);
  const auto Cpymwtrn = ask("aarch64", "cpymwtrn");
  ASSERT_EQ(Cpymwtrn.getBoolean("found"), true);
  EXPECT_EQ(entryText(Cpymwtrn, "alias_of"), "cpyp");
  EXPECT_EQ(noteCount(Cpymwtrn), 2u);
  const auto Setgetn = ask("aarch64", "setgetn");
  ASSERT_EQ(Setgetn.getBoolean("found"), true);
  EXPECT_EQ(entryText(Setgetn, "alias_of"), "setgp");
  EXPECT_EQ(noteCount(Setgetn), 2u);
  // Option letters in the wrong order, or letters that are none, leave the
  // spelling unknown.
  EXPECT_EQ(ask("aarch64", "cpyprn").getBoolean("found"), true);
  EXPECT_EQ(ask("aarch64", "cpypnr").getBoolean("found"), false);
  EXPECT_EQ(ask("aarch64", "setpx").getBoolean("found"), false);

  // EVM: one entry for each numbered family, the number substituted.
  const auto Push = ask("evm", "push20");
  ASSERT_EQ(Push.getBoolean("found"), true);
  EXPECT_EQ(entryText(Push, "mnemonic"), "push");
  EXPECT_EQ(entryText(Push, "variant"), "20");
  EXPECT_NE(entryText(Push, "summary").find("20 bytes"), std::string::npos);
  EXPECT_EQ(ask("evm", "dup16").getBoolean("found"), true);
  EXPECT_EQ(ask("evm", "swap1").getBoolean("found"), true);
  EXPECT_EQ(entryText(ask("evm", "difficulty"), "alias_of"), "prevrandao");

  // The spelling is read case-insensitively and with a tab or spaces.
  EXPECT_EQ(entryText(ask("x86_64", "  REP\tMOVSB "), "alias_of"), "movs");

  // Every spelling of an architecture reaches its family's entries.
  struct Spelling {
    const char *Architecture;
    const char *Mnemonic;
    const char *Family;
  };
  for (const Spelling &S :
       {Spelling{"x86", "add", "x86"}, Spelling{"i386", "add", "x86"},
        Spelling{"amd64", "add", "x86"}, Spelling{"x86-64", "add", "x86"},
        Spelling{"AARCH64", "add", "arm64"}, Spelling{"arm64", "add", "arm64"},
        Spelling{"evm", "add", "evm"}, Spelling{"sbf", "add64", "sbf"}}) {
    SCOPED_TRACE(S.Architecture);
    const auto Reply = ask(S.Architecture, S.Mnemonic);
    EXPECT_EQ(Reply.getBoolean("found"), true);
    EXPECT_EQ(Reply.getString("family"), S.Family);
  }
}

TEST_F(InstructionHelp, ReadsTheSpellingsOfEveryFamily) {
  struct Spelling {
    const char *Architecture;
    const char *Written;
    const char *Family;
    const char *Mnemonic;
    size_t Notes;
  };
  for (const Spelling &S :
       {// One entry per operation; the precision, the ordering bits and
        // the compressed form are said in a note.
        Spelling{"riscv64", "fadd.s", "riscv", "fadd.fmt", 1},
        Spelling{"riscv64", "lr.w.aqrl", "riscv", "lr.w", 1},
        Spelling{"riscv32", "c.addi", "riscv", "addi", 1},
        // The numbered may-be-operations: one entry per set, the number
        // is the variant.
        Spelling{"riscv64", "mop.r.5", "riscv", "mop.r", 0},
        Spelling{"riscv64", "mop.rr.3", "riscv", "mop.rr", 0},
        Spelling{"riscv64", "cmop.3", "riscv", "cmop", 0},
        Spelling{"riscv32", "c.mop.7", "riscv", "cmop", 0},
        Spelling{"mips", "add.s", "mips", "add.fmt", 1},
        Spelling{"mips64", "daddu", "mips", "daddu", 0},
        // The condition and the flag-setting letter of an ARM mnemonic.
        Spelling{"arm", "addeq", "arm", "add", 1},
        Spelling{"thumb", "adds", "arm", "add", 1},
        // sbcs is sbc with the S suffix, not sb (which cannot be conditional)
        // with the cs condition.
        Spelling{"arm", "sbcs", "arm", "sbc", 1},
        Spelling{"thumb", "sbcs.w", "arm", "sbc", 2},
        Spelling{"arm", "sbcseq", "arm", "sbc", 2},
        Spelling{"arm", "sb", "arm", "sb", 0},
        Spelling{"ppc", "lwz", "ppc", "lwz", 0},
        Spelling{"powerpc64", "stwcx.", "ppc", "stwcx.", 0},
        Spelling{"m68k", "move.b", "m68k", "move", 1},
        Spelling{"sparc", "ba,a", "sparc", "ba", 1},
        Spelling{"sparcv9", "ba,a,pn", "sparc", "ba", 2},
        Spelling{"xtensa", "add.n", "xtensa", "add.n", 0},
        Spelling{"xtensa-call0", "add.n", "xtensa", "add.n", 0},
        Spelling{"avr", "breq", "avr", "breq", 0},
        Spelling{"spu", "a", "spu", "a", 0},
        Spelling{"spu", "bie", "spu", "bi", 1}}) {
    SCOPED_TRACE(std::string(S.Architecture) + " " + S.Written);
    const auto Reply = ask(S.Architecture, S.Written);
    ASSERT_EQ(Reply.getBoolean("found"), true);
    EXPECT_EQ(Reply.getString("family"), S.Family);
    EXPECT_EQ(entryText(Reply, "mnemonic"), S.Mnemonic);
    EXPECT_EQ(noteCount(Reply), S.Notes);
    const llvm::json::Object *Entry = Reply.getObject("entry");
    ASSERT_NE(Entry, nullptr);
    EXPECT_EQ(Entry->getBoolean("fallback"), false);
  }
  // The number of a may-be-operation reaches the text.
  const auto Mop = ask("riscv64", "mop.r.5");
  ASSERT_EQ(Mop.getBoolean("found"), true);
  EXPECT_EQ(entryText(Mop, "variant"), "5");
  EXPECT_NE(entryText(Mop, "summary").find("number 5"), std::string::npos);
}

TEST_F(InstructionHelp, PowerPcSuffixesAreExplainedNotListed) {
  struct Spelling {
    const char *Written;
    const char *Mnemonic;
    size_t Notes;
  };
  for (const Spelling &S :
       {// Rc and OE: the dot and the o of the arithmetic forms.
        Spelling{"add.", "add", 1}, Spelling{"addo", "add", 1},
        Spelling{"addo.", "add", 2},
        // LK and AA of the branches, and the static prediction hint.
        Spelling{"beql", "beq", 1}, Spelling{"bdnzl", "bdnz", 1},
        Spelling{"bctrl", "bctr", 1}, Spelling{"blrl", "blr", 1},
        Spelling{"bla", "bl", 1}, Spelling{"ba", "b", 1},
        Spelling{"bnelr-", "bnelr", 1}, Spelling{"bnelrl+", "bnelr", 2}}) {
    SCOPED_TRACE(S.Written);
    const auto Reply = ask("ppc64", S.Written);
    ASSERT_EQ(Reply.getBoolean("found"), true);
    EXPECT_EQ(entryText(Reply, "mnemonic"), S.Mnemonic);
    EXPECT_EQ(noteCount(Reply), S.Notes);
  }
  // The dot records the result in CR0, CR1 or CR6 by kind of instruction: the
  // note an entry gets must name the field its group really writes.
  struct Record {
    const char *Written;
    const char *Field;
    const char *NotField;
  };
  for (const Record &R :
       {Record{"add.", "CR0", "CR1"}, Record{"rlwinm.", "CR0", "CR6"},
        Record{"fadd.", "CR1", "CR0"}, Record{"fctiwz.", "CR1", "CR0"},
        Record{"vcmpequb.", "CR6", "CR0"}}) {
    SCOPED_TRACE(R.Written);
    const auto Reply = ask("ppc", R.Written);
    ASSERT_EQ(Reply.getBoolean("found"), true);
    const llvm::json::Array *Notes =
        Reply.getObject("entry")->getArray("notes");
    ASSERT_NE(Notes, nullptr);
    ASSERT_EQ(Notes->size(), 1u);
    const std::string Note = (*Notes)[0].getAsString().value_or("").str();
    EXPECT_NE(Note.find(R.Field), std::string::npos) << Note;
    EXPECT_EQ(Note.find(R.NotField), std::string::npos) << Note;
  }
  // Every language has the three kinds of record note.
  for (const char *Language : Languages)
    for (const char *Written : {"add.", "fadd.", "vcmpequb."}) {
      SCOPED_TRACE(std::string(Language) + " " + Written);
      const auto Reply = ask("ppc", Written, Language);
      ASSERT_EQ(Reply.getBoolean("found"), true);
      EXPECT_EQ(Reply.getObject("entry")->getBoolean("fallback"), false);
      EXPECT_EQ(noteCount(Reply), 1u);
    }
}

TEST_F(InstructionHelp, BytecodeFamiliesAnswerAListingMnemonic) {
  for (const auto &Q :
       {std::pair{"jvm", "iadd"}, std::pair{"java", "iload_0"},
        std::pair{"dex", "add-int/2addr"}, std::pair{"python", "LOAD_FAST"},
        std::pair{"lua", "MOVE"}, std::pair{"luajit", "ADDVV"},
        std::pair{"luau", "NAMECALL"}, std::pair{"luastack", "PUSHLOCAL0"},
        std::pair{"wasm", "i32.add"}, std::pair{"cil", "ldarg.0"},
        std::pair{"avr", "breq"}, std::pair{"m68k", "move.b"},
        std::pair{"sparc", "ba,a"}, std::pair{"xtensa", "add.n"},
        std::pair{"spu", "a"}}) {
    SCOPED_TRACE(std::string(Q.first) + " " + Q.second);
    const auto Reply = ask(Q.first, Q.second, "zh-CN");
    ASSERT_EQ(Reply.getBoolean("found"), true);
    EXPECT_FALSE(
        Reply.getObject("entry")->getString("summary").value_or("").empty());
    EXPECT_EQ(Reply.getObject("entry")->getBoolean("fallback"), false);
  }
}

TEST_F(InstructionHelp, EvmAndSolanaAreDocumentedInFull) {
  for (const char *Architecture : {"evm", "sbf"}) {
    SCOPED_TRACE(Architecture);
    const std::string Text =
        take(neverd_instruction_help_list_json(Session, Architecture, "en"));
    ASSERT_FALSE(Text.empty()) << take(neverd_last_error(Session));
    auto Parsed = llvm::json::parse(Text);
    ASSERT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
    const llvm::json::Object *List = Parsed->getAsObject();
    ASSERT_NE(List, nullptr);
    EXPECT_EQ(List->getBoolean("found"), true);
    const llvm::json::Array *Entries = List->getArray("entries");
    ASSERT_NE(Entries, nullptr);
    EXPECT_EQ(List->getInteger("count"), int64_t(Entries->size()));
    // The full opcode tables; scripts/isa_help.py check --complete compares
    // each name against the engine's own definitions.
    EXPECT_GE(Entries->size(), std::string(Architecture) == "evm" ? 90u : 80u);
    for (const llvm::json::Value &Item : *Entries) {
      const llvm::json::Object *Entry = Item.getAsObject();
      ASSERT_NE(Entry, nullptr);
      const std::string Mnemonic =
          Entry->getString("mnemonic").value_or("").str();
      EXPECT_FALSE(Mnemonic.empty());
      if (!Entry->getString("alias_of"))
        EXPECT_FALSE(Entry->getString("summary").value_or("").empty())
            << Mnemonic;
    }
  }
}

TEST_F(InstructionHelp, UnknownInputsAreAnsweredNotGuessed) {
  const auto Missing = ask("x86_64", "definitelynotaninstruction", "de");
  EXPECT_EQ(Missing.getBoolean("found"), false);
  EXPECT_EQ(Missing.getString("reason"), "no_entry");
  const std::string Message = Missing.getString("message").value_or("").str();
  EXPECT_FALSE(Message.empty());
  EXPECT_NE(Message.find("definitelynotaninstruction"), std::string::npos);

  const auto Unsupported = ask("z80", "ld");
  EXPECT_EQ(Unsupported.getBoolean("found"), false);
  EXPECT_EQ(Unsupported.getString("reason"), "unsupported_architecture");
  EXPECT_FALSE(Unsupported.getString("message").value_or("").empty());

  EXPECT_EQ(neverd_instruction_help_json(Session, "x86_64", nullptr, "en"),
            nullptr);
  EXPECT_FALSE(take(neverd_last_error(Session)).empty());
  EXPECT_EQ(neverd_instruction_help_json(Session, "x86_64", "", "en"), nullptr);
  EXPECT_FALSE(take(neverd_last_error(Session)).empty());
}

TEST_F(InstructionHelp, RepeatedQueriesAreIdentical) {
  const auto Once =
      take(neverd_instruction_help_json(Session, "aarch64", "add", "ja"));
  ASSERT_FALSE(Once.empty());
  EXPECT_EQ(take(neverd_instruction_help_json(Session, "aarch64", "add", "ja")),
            Once);
  EXPECT_TRUE(take(neverd_last_error(Session)).empty());
}

std::string runCLI(const std::string &Arguments, int &ExitCode) {
  llvm::SmallString<128> Directory;
  EXPECT_FALSE(
      llvm::sys::fs::createUniqueDirectory("neverd-isa-query", Directory));
  const std::filesystem::path Path(Directory.str().str());
  auto Remove = llvm::scope_exit([&] { std::filesystem::remove_all(Path); });
  const auto Output = (Path / "reply.txt").string();
  const auto Command = neverd::test::shellQuote(NEVERD_ISA_CLI) + " isa " +
                       Arguments + neverd::test::redirectStdout(Output) +
                       neverd::test::silenceStderr();
  ExitCode =
      neverd::test::systemExitCode(neverd::test::runShellCommand(Command));
  auto Buffer = llvm::MemoryBuffer::getFile(Output);
  if (!Buffer)
    return {};
  return (*Buffer)->getBuffer().str();
}

TEST(InstructionHelpPublic, CLIAndCUseIdenticalReplies) {
  auto Session = neverd_session_create();
  ASSERT_NE(Session, nullptr);
  auto Destroy = llvm::scope_exit([&] { neverd_session_destroy(Session); });
  struct Query {
    const char *Architecture;
    const char *Mnemonic; // As the shell receives it.
    const char *Language;
  };
  for (const Query &Q :
       {Query{"x86_64", "jz", "zh-CN"}, Query{"x86_64", "rep movsb", "ja"},
        Query{"aarch64", "b.eq", "de"}, Query{"evm", "push20", "ar"},
        Query{"sbf", "add64", "ru"}, Query{"jvm", "iadd", "zh-CN"},
        Query{"wasm", "i32.add", "ja"}, Query{"avr", "breq", "zh-CN"},
        Query{"m68k", "move.b", "ja"}, Query{"sparc", "ba,a", "ar"},
        Query{"xtensa", "add.n", "ru"}, Query{"spu", "a", "zh-CN"}}) {
    SCOPED_TRACE(std::string(Q.Architecture) + " " + Q.Mnemonic + " " +
                 Q.Language);
    int ExitCode = -1;
    const std::string Printed = runCLI(
        std::string("--arch=") + Q.Architecture + " --lang=" + Q.Language +
            " --json " + neverd::test::shellQuote(Q.Mnemonic),
        ExitCode);
    ASSERT_EQ(ExitCode, 0);
    auto CLI = llvm::json::parse(Printed);
    ASSERT_TRUE(bool(CLI)) << llvm::toString(CLI.takeError());
    auto API = llvm::json::parse(take(neverd_instruction_help_json(
        Session, Q.Architecture, Q.Mnemonic, Q.Language)));
    ASSERT_TRUE(bool(API)) << llvm::toString(API.takeError());
    EXPECT_EQ(*CLI, *API);
  }

  // The listing agrees as well.
  int ExitCode = -1;
  const std::string Listed =
      runCLI("--arch=sbf --lang=fr --list --json", ExitCode);
  ASSERT_EQ(ExitCode, 0);
  auto CLI = llvm::json::parse(Listed);
  ASSERT_TRUE(bool(CLI)) << llvm::toString(CLI.takeError());
  auto API = llvm::json::parse(
      take(neverd_instruction_help_list_json(Session, "sbf", "fr")));
  ASSERT_TRUE(bool(API)) << llvm::toString(API.takeError());
  EXPECT_EQ(*CLI, *API);
}

TEST(InstructionHelpPublic, CLIPrintsReadableTextAndFailsLoudly) {
  int ExitCode = -1;
  const std::string Text = runCLI(
      "--arch=x86_64 --lang=en " + neverd::test::shellQuote("jz"), ExitCode);
  EXPECT_EQ(ExitCode, 0);
  EXPECT_NE(Text.find("jz"), std::string::npos);
  EXPECT_NE(Text.find("ZF"), std::string::npos);

  // An unknown mnemonic is an error, and a missing one is too.
  runCLI("--arch=x86_64 nosuchinstruction", ExitCode);
  EXPECT_NE(ExitCode, 0);
  runCLI("--arch=x86_64", ExitCode);
  EXPECT_NE(ExitCode, 0);
  runCLI("jz", ExitCode);
  EXPECT_NE(ExitCode, 0);
  runCLI("--arch=x86_64 --list jz", ExitCode);
  EXPECT_NE(ExitCode, 0);
}

} // namespace

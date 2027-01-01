//===- NeverDCmdIsa.cpp - Instruction reference routing ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// `neverd isa`: what an instruction does, from the reference built into
/// libneverd. The engine's reply carries every word in the reader's language;
/// this file only lays it out, so the workbench and the CLI never disagree.
/// The command takes no binary and no model.
///
//===----------------------------------------------------------------------===//

#include "../NeverDCLI.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdlib>
#include <string>

namespace neverd::cli {
namespace {

using llvm::json::Array;
using llvm::json::Object;
using llvm::json::Value;

/// The language the reader's locale names: LC_ALL, LC_MESSAGES, then LANG.
/// The engine reads the spelling (`zh_CN.UTF-8`) and falls back to English.
std::string environmentLanguage() {
  for (const char *Name : {"LC_ALL", "LC_MESSAGES", "LANG"})
    if (const char *Text = std::getenv(Name); Text && *Text)
      return Text;
  return "en";
}

std::string text(const Object &Fields, llvm::StringRef Key) {
  return Fields.getString(Key).value_or("").str();
}

/// \p Text with its first \p Placeholder replaced by \p Replacement.
std::string replace(std::string Text, llvm::StringRef Placeholder,
                    llvm::StringRef Replacement) {
  const size_t At = Text.find(Placeholder);
  if (At != std::string::npos)
    Text.replace(At, Placeholder.size(), Replacement);
  return Text;
}

/// The strings of \p Items as a comma-separated line.
std::string commaList(const Array *Items) {
  std::string Line;
  if (!Items)
    return Line;
  for (const Value &Item : *Items) {
    const auto Name = Item.getAsString();
    if (!Name)
      continue;
    if (!Line.empty())
      Line += ", ";
    Line += Name->str();
  }
  return Line;
}

/// Machine state as `name=value, ...`, in the order the entry gives it.
std::string stateLine(const Array *Pairs) {
  std::string Line;
  if (!Pairs)
    return Line;
  for (const Value &Item : *Pairs) {
    const Array *Pair = Item.getAsArray();
    if (!Pair || Pair->size() != 2)
      continue;
    const auto Name = (*Pair)[0].getAsString();
    const auto Data = (*Pair)[1].getAsString();
    if (!Name || !Data)
      continue;
    if (!Line.empty())
      Line += ", ";
    Line += (*Name + "=" + *Data).str();
  }
  return Line;
}

void heading(llvm::raw_ostream &OS, const std::string &Label) {
  OS << '\n' << Label << '\n';
}

/// \p Text with \p Indent before every line, so a program of several lines
/// stays one block under its heading.
void indentedLines(llvm::raw_ostream &OS, llvm::StringRef Text,
                   llvm::StringRef Indent) {
  while (!Text.empty()) {
    const auto [Line, Rest] = Text.split('\n');
    OS << Indent << Line << '\n';
    Text = Rest;
  }
}

void printEntry(llvm::raw_ostream &OS, const Object &Reply) {
  const Object *Labels = Reply.getObject("labels");
  const Object *Entry = Reply.getObject("entry");
  if (!Labels || !Entry)
    return;
  const auto label = [&](llvm::StringRef Id) { return text(*Labels, Id); };

  OS << text(*Entry, "mnemonic") << "  [" << text(Reply, "family_name")
     << "]\n";
  if (const auto Target = Entry->getString("alias_of"))
    OS << replace(label("alias_of"), "{target}", *Target) << '\n';
  if (const auto Group = Entry->getString("group_name"))
    OS << label("group") << ": " << *Group << '\n';
  if (const Array *Prefixes = Reply.getArray("prefixes"))
    for (const Value &Item : *Prefixes)
      if (const Object *Prefix = Item.getAsObject())
        OS << label("prefix") << " " << text(*Prefix, "mnemonic") << ": "
           << text(*Prefix, "summary") << '\n';

  heading(OS, label("summary"));
  OS << "  " << text(*Entry, "summary") << '\n';
  if (const auto Operation = Entry->getString("operation")) {
    heading(OS, label("operation"));
    OS << "  " << *Operation << '\n';
  }
  if (const Array *Forms = Entry->getArray("forms"); Forms && !Forms->empty()) {
    heading(OS, label("forms"));
    for (const Value &Form : *Forms)
      if (const auto Line = Form.getAsString())
        OS << "  " << *Line << '\n';
  }
  if (const Object *Flags = Entry->getObject("flags")) {
    const std::pair<const char *, const char *> Rows[] = {
        {"writes", "flags_written"},
        {"reads", "flags_read"},
        {"undefined", "flags_undefined"}};
    bool Spaced = false;
    for (const auto &[Field, Label] : Rows) {
      const std::string Line = commaList(Flags->getArray(Field));
      if (Line.empty())
        continue;
      if (!Spaced)
        OS << '\n';
      Spaced = true;
      OS << label(Label) << ": " << Line << '\n';
    }
  }
  if (const Array *Tips = Entry->getArray("tips"); Tips && !Tips->empty()) {
    heading(OS, label("tips"));
    for (const Value &Tip : *Tips)
      if (const auto Line = Tip.getAsString())
        OS << "  - " << *Line << '\n';
  }
  if (const Array *Examples = Entry->getArray("examples");
      Examples && !Examples->empty()) {
    heading(OS, label("examples"));
    for (const Value &Item : *Examples) {
      const Object *Example = Item.getAsObject();
      if (!Example)
        continue;
      indentedLines(OS, text(*Example, "asm"), "  ");
      const std::string Before = stateLine(Example->getArray("before"));
      const std::string After = stateLine(Example->getArray("after"));
      if (!Before.empty())
        OS << "    " << label("before") << ": " << Before << '\n';
      if (!After.empty())
        OS << "    " << label("after") << ": " << After << '\n';
      if (const auto Note = Example->getString("note"))
        OS << "    " << *Note << '\n';
    }
  }
  if (const Array *Notes = Entry->getArray("notes"); Notes && !Notes->empty()) {
    heading(OS, label("notes"));
    for (const Value &Note : *Notes)
      if (const auto Line = Note.getAsString())
        OS << "  - " << *Line << '\n';
  }
  if (const std::string See = commaList(Entry->getArray("see")); !See.empty())
    OS << '\n' << label("see_also") << ": " << See << '\n';
  if (const auto Fallback = Entry->getBoolean("fallback");
      Fallback && *Fallback)
    OS << '\n' << label("fallback") << '\n';
}

void printList(llvm::raw_ostream &OS, const Object &Reply) {
  const Object *Labels = Reply.getObject("labels");
  const Array *Entries = Reply.getArray("entries");
  if (!Labels || !Entries)
    return;
  OS << text(*Labels, "list_header") << " — " << text(Reply, "family_name")
     << " (" << Entries->size() << ")\n";
  for (const Value &Item : *Entries) {
    const Object *Entry = Item.getAsObject();
    if (!Entry)
      continue;
    OS << text(*Entry, "mnemonic");
    if (const auto Target = Entry->getString("alias_of")) {
      OS << "\t→ " << *Target << '\n';
      continue;
    }
    OS << '\t' << text(*Entry, "group_name") << '\t' << text(*Entry, "summary")
       << '\n';
  }
}

} // namespace

int runIsa() {
  if (IsaArchitecture.empty()) {
    llvm::WithColor::error()
        << "isa needs --arch=<name>: x86_64, x86, aarch64, arm, mips, "
           "riscv64, powerpc, evm, sbf, jvm, dex, python, lua, luajit, "
           "luau, luastack, wasm, cil, avr, m68k, sparc, xtensa or spu\n";
    return 1;
  }
  std::string Mnemonic;
  for (const std::string &Word : IsaMnemonics) {
    if (!Mnemonic.empty())
      Mnemonic += ' ';
    Mnemonic += Word;
  }
  if (IsaList && !Mnemonic.empty()) {
    llvm::WithColor::error() << "--list takes no mnemonic\n";
    return 1;
  }
  if (!IsaList && Mnemonic.empty()) {
    llvm::WithColor::error()
        << "isa needs a mnemonic (for example: neverd isa --arch=x86_64 "
           "\"rep movsb\"), or --list\n";
    return 1;
  }
  const std::string Language =
      IsaLanguage.empty() ? environmentLanguage() : IsaLanguage.getValue();

  auto Session = neverd_session_create();
  if (!Session) {
    llvm::WithColor::error()
        << "could not create an instruction-reference session\n";
    return 1;
  }
  SessionGuard Guard(Session);
  const char *Reply =
      IsaList
          ? neverd_instruction_help_list_json(Session, IsaArchitecture.c_str(),
                                              Language.c_str())
          : neverd_instruction_help_json(Session, IsaArchitecture.c_str(),
                                         Mnemonic.c_str(), Language.c_str());
  if (!Reply) {
    llvm::WithColor::error() << takeLastError(Session) << '\n';
    return 1;
  }
  const std::string Json = Reply;
  neverd_free_string(Reply);

  auto Parsed = llvm::json::parse(Json);
  if (!Parsed || !Parsed->getAsObject()) {
    llvm::WithColor::error()
        << "the instruction reference returned an unreadable reply\n";
    if (!Parsed)
      llvm::consumeError(Parsed.takeError());
    return 1;
  }
  const Object &Fields = *Parsed->getAsObject();
  const bool Found = Fields.getBoolean("found").value_or(false);

  if (IsaJson) {
    llvm::outs() << Json << '\n';
  } else if (!Found) {
    llvm::WithColor::error() << text(Fields, "message") << '\n';
  } else if (IsaList) {
    printList(llvm::outs(), Fields);
  } else {
    printEntry(llvm::outs(), Fields);
  }
  return Found ? 0 : 1;
}

} // namespace neverd::cli

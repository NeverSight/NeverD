//===- NeverDCmdIr.cpp - IR reference routing -----------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// `neverd ir`: what a LowIR or MedIR operation does, from the reference built
/// into libneverd. The engine's reply carries every word in the reader's
/// language; this file only lays it out, so the workbench and the CLI never
/// disagree. The command takes no binary and no model.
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

/// The levels of an operation by the names a reader sees: `low` is LowIR and
/// `med` is MedIR. Both are names of NeverD's own, which no language
/// translates, so the reference does not carry them as labels.
std::string levelsLine(const Array *Levels) {
  std::string Line;
  if (!Levels)
    return Line;
  for (const Value &Item : *Levels) {
    const auto Name = Item.getAsString();
    if (!Name)
      continue;
    if (!Line.empty())
      Line += ", ";
    if (*Name == "low")
      Line += "LowIR";
    else if (*Name == "med")
      Line += "MedIR";
    else
      Line += Name->str();
  }
  return Line;
}

/// Machine state as `name=value, ...`, in the order the example gives it.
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

/// A formula with the braces of its placeholders dropped: `{out} ← {a} + {b}`
/// reads `out ← a + b`.
std::string formula(llvm::StringRef Template) {
  std::string Line;
  for (const char C : Template)
    if (C != '{' && C != '}')
      Line += C;
  return Line;
}

void heading(llvm::raw_ostream &OS, const std::string &Label) {
  OS << '\n' << Label << '\n';
}

void printOperation(llvm::raw_ostream &OS, const Object &Labels,
                    const Object &Entry) {
  const auto label = [&](llvm::StringRef Id) { return text(Labels, Id); };

  OS << text(Entry, "opcode");
  if (const std::string Levels = levelsLine(Entry.getArray("levels"));
      !Levels.empty())
    OS << "  [" << Levels << ']';
  OS << '\n';
  if (const auto Group = Entry.getString("group_name"))
    OS << label("group") << ": " << *Group << '\n';

  heading(OS, label("summary"));
  OS << "  " << text(Entry, "summary") << '\n';
  if (const auto Operation = Entry.getString("operation")) {
    heading(OS, label("operation"));
    OS << "  " << formula(*Operation) << '\n';
  }
  const Array *Inputs = Entry.getArray("inputs");
  const Object *Output = Entry.getObject("output");
  if (Inputs && !Inputs->empty()) {
    heading(OS, label("inputs"));
    for (const Value &Item : *Inputs) {
      const Object *Input = Item.getAsObject();
      if (!Input)
        continue;
      OS << "  " << text(*Input, "name");
      if (Input->getBoolean("variadic").value_or(false))
        OS << "...";
      OS << " — " << text(*Input, "text") << '\n';
    }
  }
  if (Output) {
    heading(OS, label("output"));
    OS << "  " << text(*Output, "text") << '\n';
  }
  if (const Array *Notes = Entry.getArray("notes"); Notes && !Notes->empty()) {
    heading(OS, label("notes"));
    for (const Value &Note : *Notes)
      if (const auto Line = Note.getAsString())
        OS << "  - " << *Line << '\n';
  }
  if (const Array *Examples = Entry.getArray("examples");
      Examples && !Examples->empty()) {
    heading(OS, label("examples"));
    for (const Value &Item : *Examples) {
      const Object *Example = Item.getAsObject();
      if (!Example)
        continue;
      OS << "  " << text(*Example, "op") << '\n';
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
  if (const std::string See = commaList(Entry.getArray("see")); !See.empty())
    OS << '\n' << label("see_also") << ": " << See << '\n';
  if (const auto Fallback = Entry.getBoolean("fallback"); Fallback && *Fallback)
    OS << '\n' << label("fallback") << '\n';
}

void printTopic(llvm::raw_ostream &OS, const Object &Labels,
                const Object &Entry) {
  const auto label = [&](llvm::StringRef Id) { return text(Labels, Id); };

  OS << text(Entry, "title") << '\n';
  if (const Array *Paragraphs = Entry.getArray("paragraphs"))
    for (const Value &Paragraph : *Paragraphs)
      if (const auto Line = Paragraph.getAsString())
        OS << '\n' << "  " << *Line << '\n';
  if (const Array *Items = Entry.getArray("items"); Items && !Items->empty()) {
    OS << '\n';
    for (const Value &Item : *Items) {
      const Object *Term = Item.getAsObject();
      if (!Term)
        continue;
      OS << "  " << text(*Term, "term") << " — " << text(*Term, "text") << '\n';
    }
  }
  if (const std::string See = commaList(Entry.getArray("see")); !See.empty())
    OS << '\n' << label("see_also") << ": " << See << '\n';
  if (const auto Fallback = Entry.getBoolean("fallback"); Fallback && *Fallback)
    OS << '\n' << label("fallback") << '\n';
}

void printList(llvm::raw_ostream &OS, const Object &Reply) {
  const Object *Labels = Reply.getObject("labels");
  const Array *Entries = Reply.getArray("entries");
  if (!Labels || !Entries)
    return;
  OS << text(*Labels, "list_header") << " (" << Entries->size() << ")\n";
  for (const Value &Item : *Entries) {
    const Object *Entry = Item.getAsObject();
    if (!Entry)
      continue;
    OS << text(*Entry, "opcode") << '\t' << text(*Entry, "group_name") << '\t'
       << text(*Entry, "summary") << '\n';
  }
  if (const Array *Topics = Reply.getArray("topics");
      Topics && !Topics->empty()) {
    OS << '\n' << text(*Labels, "topics") << '\n';
    for (const Value &Item : *Topics)
      if (const Object *Topic = Item.getAsObject())
        OS << text(*Topic, "topic") << '\t' << text(*Topic, "title") << '\n';
  }
}

} // namespace

int runIr() {
  std::string Name;
  for (const std::string &Word : IrNames) {
    if (!Name.empty())
      Name += ' ';
    Name += Word;
  }
  if (IrList && !Name.empty()) {
    llvm::WithColor::error() << "--list takes no operation\n";
    return 1;
  }
  if (!IrList && Name.empty()) {
    llvm::WithColor::error()
        << "ir needs an operation or a topic (for example: neverd ir "
           "INT_ADD, or neverd ir lowir), or --list\n";
    return 1;
  }
  const std::string Language =
      IrLanguage.empty() ? environmentLanguage() : IrLanguage.getValue();

  auto Session = neverd_session_create();
  if (!Session) {
    llvm::WithColor::error() << "could not create an IR-reference session\n";
    return 1;
  }
  SessionGuard Guard(Session);
  const char *Reply =
      IrList ? neverd_ir_help_list_json(Session, Language.c_str())
             : neverd_ir_help_json(Session, Name.c_str(), Language.c_str());
  if (!Reply) {
    llvm::WithColor::error() << takeLastError(Session) << '\n';
    return 1;
  }
  const std::string Json = Reply;
  neverd_free_string(Reply);

  auto Parsed = llvm::json::parse(Json);
  if (!Parsed || !Parsed->getAsObject()) {
    llvm::WithColor::error()
        << "the IR reference returned an unreadable reply\n";
    if (!Parsed)
      llvm::consumeError(Parsed.takeError());
    return 1;
  }
  const Object &Fields = *Parsed->getAsObject();
  const bool Found = Fields.getBoolean("found").value_or(false);

  if (IrJson) {
    llvm::outs() << Json << '\n';
  } else if (!Found) {
    llvm::WithColor::error() << text(Fields, "message") << '\n';
  } else if (IrList) {
    printList(llvm::outs(), Fields);
  } else if (const Object *Labels = Fields.getObject("labels"),
             *Entry = Fields.getObject("entry");
             Labels && Entry) {
    if (text(Fields, "kind") == "topic")
      printTopic(llvm::outs(), *Labels, *Entry);
    else
      printOperation(llvm::outs(), *Labels, *Entry);
  }
  return Found ? 0 : 1;
}

} // namespace neverd::cli

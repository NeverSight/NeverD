//===- IRHelp.cpp - Built-in LowIR and MedIR operation reference ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Find the operation or topic a name asks about and write it in a language.
///
/// The reference is data (resources/ir), not code: one document of the
/// operations, and one shared document of the labels, the operand
/// vocabulary, the notes several operations repeat and the topics that explain
/// the notation, each text in every interface language. This file only
/// resolves names, expands the shared texts an entry refers to by key and
/// picks the language, as the instruction reference (InstructionHelp.cpp) does
/// for mnemonics.
///
//===----------------------------------------------------------------------===//

#include "IRHelp.h"

#include "InstructionHelp.h"
#include "JSONText.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Error.h"

#include <cctype>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd::sdk::ir_help {
namespace {

using llvm::json::Array;
using llvm::json::Object;
using llvm::json::Value;

constexpr int SchemaVersion = 1;

// The reference's documents, embedded by cmake/NeverDEmbedBytes.cmake.
constexpr unsigned char CommonData[] = {
#include "ir_common.json.inc"
};
constexpr unsigned char OperationData[] = {
#include "ir_ops.json.inc"
};

template <size_t N> llvm::StringRef bytes(const unsigned char (&Data)[N]) {
  return llvm::StringRef(reinterpret_cast<const char *>(Data), N);
}

//===----------------------------------------------------------------------===//
// The embedded documents
//===----------------------------------------------------------------------===//

struct Database {
  Object Common;
  Object Operations;
  std::string Error; // Why the documents do not load, else empty.
};

std::optional<Object> parseDocument(llvm::StringRef Name, llvm::StringRef Text,
                                    std::string &Error) {
  auto Parsed = llvm::json::parse(Text);
  if (!Parsed) {
    Error = (Name + ": " + llvm::toString(Parsed.takeError())).str();
    return std::nullopt;
  }
  Object *Root = Parsed->getAsObject();
  if (!Root) {
    Error = (Name + ": the document is not an object").str();
    return std::nullopt;
  }
  if (Root->getInteger("schema_version") != SchemaVersion) {
    Error = (Name + ": unsupported schema_version").str();
    return std::nullopt;
  }
  return std::move(*Root);
}

Database load() {
  Database DB;
  auto Common = parseDocument("common", bytes(CommonData), DB.Error);
  if (!Common)
    return DB;
  DB.Common = std::move(*Common);
  auto Operations = parseDocument("ops", bytes(OperationData), DB.Error);
  if (!Operations)
    return DB;
  DB.Operations = std::move(*Operations);
  return DB;
}

const Database &database() {
  static const Database DB = load();
  return DB;
}

//===----------------------------------------------------------------------===//
// Text
//===----------------------------------------------------------------------===//

/// \p Texts is `{language: text}`: the text in \p Language, else the English
/// one, recording in \p Fallback that English stood in.
std::string localized(const Value *Texts, llvm::StringRef Language,
                      bool &Fallback) {
  const Object *Map = Texts ? Texts->getAsObject() : nullptr;
  if (!Map)
    return {};
  if (auto Text = Map->getString(Language))
    return Text->str();
  if (auto Text = Map->getString("en")) {
    if (Language != "en")
      Fallback = true;
    return Text->str();
  }
  return {};
}

/// \p Text with each `{name}` it holds replaced by the value given for it.
std::string
substitute(llvm::StringRef Text,
           llvm::ArrayRef<std::pair<llvm::StringRef, std::string>> Values) {
  std::string Result;
  size_t I = 0;
  while (I < Text.size()) {
    if (Text[I] == '{') {
      const size_t Close = Text.find('}', I);
      if (Close != llvm::StringRef::npos) {
        const llvm::StringRef Name = Text.slice(I + 1, Close);
        const auto *Found = llvm::find_if(
            Values, [&](const auto &Value) { return Value.first == Name; });
        if (Found != Values.end()) {
          Result += Found->second;
          I = Close + 1;
          continue;
        }
      }
    }
    Result += Text[I++];
  }
  return Result;
}

/// A text an entry gives in place (`{language: text}`) or by the key of the
/// shared text it repeats (`"left"`). A key the shared document lacks leaves
/// \p Error set: the data is wrong, not the request.
std::string textOf(const Value *Text, const Object *Shared,
                   llvm::StringRef Language, bool &Fallback,
                   std::string &Error) {
  if (!Text)
    return {};
  if (auto Key = Text->getAsString()) {
    const Value *Found = Shared ? Shared->get(*Key) : nullptr;
    if (!Found) {
      Error = "the shared text '" + Key->str() + "' is missing";
      return {};
    }
    return localized(Found, Language, Fallback);
  }
  return localized(Text, Language, Fallback);
}

Object labelsFor(const Database &DB, llvm::StringRef Language) {
  Object Result;
  bool Fallback = false;
  if (const Object *Labels = DB.Common.getObject("labels"))
    for (const auto &Label : *Labels)
      Result[llvm::StringRef(Label.first)] =
          localized(&Label.second, Language, Fallback);
  return Result;
}

std::string labelText(const Database &DB, llvm::StringRef Id,
                      llvm::StringRef Language) {
  bool Fallback = false;
  if (const Object *Labels = DB.Common.getObject("labels"))
    return localized(Labels->get(Id), Language, Fallback);
  return {};
}

std::string groupName(const Database &DB, llvm::StringRef Group,
                      llvm::StringRef Language) {
  bool Fallback = false;
  if (const Object *Groups = DB.Common.getObject("groups"))
    return localized(Groups->get(Group), Language, Fallback);
  return {};
}

Object failure(Object Reply, llvm::StringRef Reason, std::string Message) {
  Reply["found"] = false;
  Reply["reason"] = Reason.str();
  Reply["message"] = std::move(Message);
  return Reply;
}

Value listOf(const Object &Entry, llvm::StringRef Field) {
  Array Result;
  if (const Array *Items = Entry.getArray(Field))
    for (const Value &Item : *Items)
      Result.push_back(Item);
  return Result;
}

//===----------------------------------------------------------------------===//
// Replies
//===----------------------------------------------------------------------===//

Object exampleReply(const Object &Example, llvm::StringRef Language,
                    bool &Fallback) {
  Object Result;
  if (auto Operation = Example.getString("op"))
    Result["op"] = jsonSafeText(*Operation);
  // The values before and after, as ordered [name, value] pairs: the author
  // puts the result first, which an object's keys could not keep.
  for (const llvm::StringRef State : {"before", "after"})
    if (const Array *Values = Example.getArray(State))
      Result[State] = Array(*Values);
  const std::string Note = localized(Example.get("note"), Language, Fallback);
  if (!Note.empty())
    Result["note"] = Note;
  return Result;
}

/// The reply for operation \p Opcode: its entry in \p Language, with every
/// shared text it names expanded.
Object operationReply(const Database &DB, llvm::StringRef Opcode,
                      const Object &Entry, llvm::StringRef Language,
                      std::string &Error) {
  const Object *Operands = DB.Common.getObject("operands");
  const Object *SharedNotes = DB.Common.getObject("notes");
  bool Fallback = false;

  Object Result;
  Result["opcode"] = Opcode.str();
  if (auto Group = Entry.getString("group")) {
    Result["group"] = Group->str();
    Result["group_name"] = groupName(DB, *Group, Language);
  }
  if (Entry.getArray("levels")) {
    Result["levels"] = listOf(Entry, "levels");
  } else {
    Result["levels"] = Array{"low", "med"};
  }
  Result["summary"] = localized(Entry.get("summary"), Language, Fallback);
  if (auto Operation = Entry.getString("operation"))
    Result["operation"] = Operation->str();

  if (const Array *Inputs = Entry.getArray("inputs")) {
    Array Items;
    for (const Value &Item : *Inputs) {
      const Object *Fields = Item.getAsObject();
      if (!Fields)
        continue;
      Object Input;
      Input["name"] = Fields->getString("name").value_or("").str();
      Input["text"] =
          textOf(Fields->get("text"), Operands, Language, Fallback, Error);
      if (Fields->getBoolean("variadic").value_or(false))
        Input["variadic"] = true;
      Items.push_back(std::move(Input));
    }
    Result["inputs"] = std::move(Items);
  }
  if (const Value *Output = Entry.get("output");
      Output && !Output->getAsNull()) {
    Object Text;
    Text["text"] = textOf(Output, Operands, Language, Fallback, Error);
    Result["output"] = std::move(Text);
  }
  if (const Array *Notes = Entry.getArray("notes")) {
    Array Items;
    for (const Value &Note : *Notes)
      Items.push_back(textOf(&Note, SharedNotes, Language, Fallback, Error));
    Result["notes"] = std::move(Items);
  }
  if (const Array *Examples = Entry.getArray("examples")) {
    Array Items;
    for (const Value &Example : *Examples)
      if (const Object *Fields = Example.getAsObject())
        Items.push_back(exampleReply(*Fields, Language, Fallback));
    Result["examples"] = std::move(Items);
  }
  Result["see"] = listOf(Entry, "see");
  Result["fallback"] = Fallback;
  return Result;
}

/// The reply for topic \p Key: the notation or the level it explains.
Object topicReply(llvm::StringRef Key, const Object &Topic,
                  llvm::StringRef Language) {
  bool Fallback = false;
  Object Result;
  Result["topic"] = Key.str();
  Result["title"] = localized(Topic.get("title"), Language, Fallback);
  Array Paragraphs;
  if (const Array *Body = Topic.getArray("body"))
    for (const Value &Paragraph : *Body)
      Paragraphs.push_back(localized(&Paragraph, Language, Fallback));
  Result["paragraphs"] = std::move(Paragraphs);
  if (const Array *Items = Topic.getArray("items")) {
    Array Terms;
    for (const Value &Item : *Items) {
      const Object *Fields = Item.getAsObject();
      if (!Fields)
        continue;
      Object Term;
      Term["term"] = Fields->getString("term").value_or("").str();
      Term["text"] = localized(Fields->get("text"), Language, Fallback);
      Terms.push_back(std::move(Term));
    }
    Result["items"] = std::move(Terms);
  }
  Result["see"] = listOf(Topic, "see");
  Result["fallback"] = Fallback;
  return Result;
}

Object baseReply(llvm::StringRef Language) {
  Object Reply;
  Reply["schema_version"] = SchemaVersion;
  Reply["language"] = Language.str();
  return Reply;
}

/// The first word of \p Name without a leading `NdOp::`: the opcode a table
/// cell such as `ATOMIC_ADD seq_cst` or `LOAD gs` begins with.
std::string firstWord(llvm::StringRef Name) {
  llvm::StringRef Word = Name.trim();
  const size_t End = Word.find_first_of(" \t\r\n");
  if (End != llvm::StringRef::npos)
    Word = Word.take_front(End);
  Word.consume_front("NdOp::");
  return Word.str();
}

} // namespace

Object lookup(llvm::StringRef Name, llvm::StringRef Language) {
  const std::string Lang = instruction_help::canonicalLanguage(Language);
  Object Reply = baseReply(Lang);
  Reply["requested"] = jsonSafeText(Name.trim());

  const Database &DB = database();
  if (!DB.Error.empty())
    return failure(std::move(Reply), "data_error",
                   "the IR reference does not load: " + DB.Error);
  Reply["labels"] = labelsFor(DB, Lang);

  const std::string Word = firstWord(Name);
  const auto notFound = [&] {
    return failure(
        std::move(Reply), "no_entry",
        substitute(
            labelText(DB, "not_found", Lang),
            {{"name", jsonSafeText(Word.empty() ? Name.trim()
                                                : llvm::StringRef(Word))}}));
  };
  if (Word.empty())
    return notFound();

  const Object *Operations = DB.Operations.getObject("entries");
  if (!Operations)
    return failure(std::move(Reply), "data_error",
                   "the IR reference has no operations");

  std::string Error;
  const std::string Opcode = llvm::StringRef(Word).upper();
  if (const Object *Entry = Operations->getObject(Opcode)) {
    Object Found = operationReply(DB, Opcode, *Entry, Lang, Error);
    if (!Error.empty())
      return failure(std::move(Reply), "data_error", std::move(Error));
    Reply["found"] = true;
    Reply["kind"] = "operation";
    Reply["entry"] = std::move(Found);
    return Reply;
  }

  const std::string Key = llvm::StringRef(Word).lower();
  const Object *Topics = DB.Common.getObject("topics");
  if (const Object *Topic = Topics ? Topics->getObject(Key) : nullptr) {
    Reply["found"] = true;
    Reply["kind"] = "topic";
    Reply["entry"] = topicReply(Key, *Topic, Lang);
    return Reply;
  }
  return notFound();
}

Object list(llvm::StringRef Language) {
  const std::string Lang = instruction_help::canonicalLanguage(Language);
  Object Reply = baseReply(Lang);

  const Database &DB = database();
  if (!DB.Error.empty())
    return failure(std::move(Reply), "data_error",
                   "the IR reference does not load: " + DB.Error);
  Reply["labels"] = labelsFor(DB, Lang);

  const Object *Operations = DB.Operations.getObject("entries");
  const Array *Order = DB.Operations.getArray("order");
  if (!Operations || !Order)
    return failure(std::move(Reply), "data_error",
                   "the IR reference has no operations");

  Array Items;
  for (const Value &Key : *Order) {
    const auto Opcode = Key.getAsString();
    const Object *Entry = Opcode ? Operations->getObject(*Opcode) : nullptr;
    if (!Entry)
      continue;
    bool Fallback = false;
    Object Item;
    Item["opcode"] = Opcode->str();
    if (auto Group = Entry->getString("group")) {
      Item["group"] = Group->str();
      Item["group_name"] = groupName(DB, *Group, Lang);
    }
    Item["levels"] = Entry->getArray("levels") ? listOf(*Entry, "levels")
                                               : Value(Array{"low", "med"});
    Item["summary"] = localized(Entry->get("summary"), Lang, Fallback);
    Items.push_back(std::move(Item));
  }

  Array Topics;
  const Object *TopicTable = DB.Common.getObject("topics");
  if (const Array *TopicOrder = DB.Common.getArray("topic_order"))
    for (const Value &Key : *TopicOrder) {
      const auto Name = Key.getAsString();
      const Object *Topic =
          Name && TopicTable ? TopicTable->getObject(*Name) : nullptr;
      if (!Topic)
        continue;
      bool Fallback = false;
      Object Item;
      Item["topic"] = Name->str();
      Item["title"] = localized(Topic->get("title"), Lang, Fallback);
      Topics.push_back(std::move(Item));
    }

  Reply["found"] = true;
  Reply["count"] = static_cast<int64_t>(Items.size());
  Reply["entries"] = std::move(Items);
  Reply["topics"] = std::move(Topics);
  return Reply;
}

} // namespace neverd::sdk::ir_help

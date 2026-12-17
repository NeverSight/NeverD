//===- NeverDCAPIIDADatabase.cpp - IDA databases --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// What an IDA 9 database states, read without IDA, and the names and
/// comments it gives the input it describes.
//===----------------------------------------------------------------------===//

#include "JSONText.h"
#include "SessionImpl.h"

#include "neverd/debug/MapDebugContextBase.h"
#include "neverd/loader/IDA/IDADatabase.h"
#include "neverd/sdk/Limits.h"
#include "neverd/sdk/NeverDCAPIPersist.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/JSON.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <set>

using namespace neverd;
using namespace neverd::sdk;

namespace {

std::string failure(const llvm::Twine &Why) {
  return jsonToString(llvm::json::Object{{"error", Why.str()}});
}

/// A key or value as text: printable ASCII as it is, any other byte
/// \xNN.
std::string escaped(llvm::StringRef Bytes) {
  std::string Text;
  for (const unsigned char C : Bytes)
    if (C >= 0x20 && C < 0x7F && C != '\\')
      Text += char(C);
    else
      Text += "\\x" + llvm::utohexstr(C, /*LowerCase=*/true, 2);
  return Text;
}

/// \p Text with \xNN escapes read back.
std::optional<std::string> unescaped(llvm::StringRef Text) {
  std::string Bytes;
  for (size_t I = 0; I < Text.size(); ++I) {
    if (Text[I] != '\\') {
      Bytes += Text[I];
      continue;
    }
    unsigned Value = 0;
    if (I + 3 >= Text.size() || Text[I + 1] != 'x' ||
        Text.substr(I + 2, 2).getAsInteger(16, Value))
      return std::nullopt;
    Bytes += char(Value);
    I += 3;
  }
  return Bytes;
}

std::string hexAddress(uint64_t Address) {
  return "0x" + llvm::utohexstr(Address);
}

} // namespace

const char *neverd_ida_database_json(const char *Path,
                                     const char *OptionsJSON) {
  if (!Path)
    return dupStr(failure("no path"));
  auto Parsed = llvm::json::parse(OptionsJSON ? OptionsJSON : "{}");
  if (!Parsed) {
    llvm::consumeError(Parsed.takeError());
    return dupStr(failure("invalid options JSON"));
  }
  const auto *Options = Parsed->getAsObject();
  if (!Options)
    return dupStr(failure("options must be an object"));
  for (const auto &Field : *Options)
    if (Field.first != "kind" && Field.first != "offset" &&
        Field.first != "limit" && Field.first != "prefix")
      return dupStr(failure("unknown option " + Field.first.str()));
  const auto Kind = Options->getString("kind").value_or("summary");
  const int64_t Offset = Options->getInteger("offset").value_or(0);
  const int64_t Limit =
      Options->getInteger("limit").value_or(kDefaultIDADatabasePageItems);
  if (Offset < 0 || Limit < 1 || Limit > kMaxIDADatabasePageItems)
    return dupStr(failure("offset must be at least 0 and limit 1-" +
                          llvm::Twine(kMaxIDADatabasePageItems)));
  auto Database = ida::Database::read(Path);
  if (!Database)
    return dupStr(failure(llvm::toString(Database.takeError())));

  if (Kind == "summary") {
    auto Names = Database->names();
    auto Comments = Names ? Database->comments()
                          : llvm::Expected<ida::Inventory<ida::AddressComment>>(
                                Names.takeError());
    auto Functions = Comments
                         ? Database->functions()
                         : llvm::Expected<ida::Inventory<ida::AddressRange>>(
                               Comments.takeError());
    auto Segments = Functions
                        ? Database->segments()
                        : llvm::Expected<ida::Inventory<ida::AddressRange>>(
                              Functions.takeError());
    auto MD5 = Segments ? Database->inputMD5()
                        : llvm::Expected<std::string>(Segments.takeError());
    auto SHA = MD5 ? Database->inputSHA256()
                   : llvm::Expected<std::string>(MD5.takeError());
    if (!SHA)
      return dupStr(failure(llvm::toString(SHA.takeError())));
    const auto Count = [](const auto &Inventory) {
      return llvm::json::Object{
          {"count", static_cast<int64_t>(Inventory.Items.size())},
          {"partial", !Inventory.Unread.empty()}};
    };
    return dupStr(jsonToString(llvm::json::Object{
        {"version", Database->version()},
        {"records", static_cast<int64_t>(Database->statedRecords())},
        {"input_md5", llvm::toHex(*MD5, /*LowerCase=*/true)},
        {"input_sha256", llvm::toHex(*SHA, /*LowerCase=*/true)},
        {"names", Count(*Names)},
        {"comments", Count(*Comments)},
        {"functions", Count(*Functions)},
        {"segments", Count(*Segments)}}));
  }

  llvm::json::Array Items;
  std::vector<std::string> Unread;
  size_t Total = 0;
  const auto Keep = [&](llvm::json::Object Row) {
    if (Total >= size_t(Offset) && Items.size() < size_t(Limit))
      Items.push_back(std::move(Row));
    ++Total;
  };
  if (Kind == "names") {
    auto Names = Database->names();
    if (!Names)
      return dupStr(failure(llvm::toString(Names.takeError())));
    for (const auto &Name : Names->Items)
      Keep(llvm::json::Object{{"address", hexAddress(Name.Address)},
                              {"name", jsonSafeText(Name.Name)}});
    Unread = std::move(Names->Unread);
  } else if (Kind == "comments") {
    auto Comments = Database->comments();
    if (!Comments)
      return dupStr(failure(llvm::toString(Comments.takeError())));
    for (const auto &Comment : Comments->Items)
      Keep(llvm::json::Object{{"address", hexAddress(Comment.Address)},
                              {"repeatable", Comment.Repeatable},
                              {"text", jsonSafeText(Comment.Text)}});
    Unread = std::move(Comments->Unread);
  } else if (Kind == "functions" || Kind == "segments") {
    auto Ranges =
        Kind == "functions" ? Database->functions() : Database->segments();
    if (!Ranges)
      return dupStr(failure(llvm::toString(Ranges.takeError())));
    for (const auto &Range : Ranges->Items)
      Keep(llvm::json::Object{{"start", hexAddress(Range.Start)},
                              {"end", hexAddress(Range.End)}});
    Unread = std::move(Ranges->Unread);
  } else if (Kind == "records") {
    const auto Prefix = unescaped(Options->getString("prefix").value_or(""));
    if (!Prefix)
      return dupStr(failure("a prefix is text with \\xNN escapes"));
    if (auto E = Database->forEachRecord([&](llvm::StringRef Key,
                                             llvm::StringRef Value) {
          if (!Key.starts_with(*Prefix))
            return Key < *Prefix;
          Keep(llvm::json::Object{
              {"key", escaped(Key)},
              {"value_bytes", static_cast<int64_t>(Value.size())},
              {"value", escaped(Value.take_front(kMaxIDARecordValueBytes))}});
          return true;
        }))
      return dupStr(failure(llvm::toString(std::move(E))));
  } else {
    return dupStr(failure("kind must be summary, names, comments, functions, "
                          "segments or records"));
  }
  const size_t Next = size_t(Offset) + Items.size();
  llvm::json::Array Reasons;
  for (auto &Reason : Unread)
    Reasons.push_back(std::move(Reason));
  return dupStr(jsonToString(llvm::json::Object{
      {"kind", Kind},
      {"total", static_cast<int64_t>(Total)},
      {"offset", Offset},
      {"next_offset", Next < Total ? llvm::json::Value(int64_t(Next))
                                   : llvm::json::Value(nullptr)},
      {"partial", !Reasons.empty()},
      {"unread", std::move(Reasons)},
      {"items", std::move(Items)}}));
}

const char *neverd_ida_import_json(neverd_session_t Sess, const char *Path,
                                   const char *OptionsJSON) {
  auto *S = toSession(Sess);
  S->clearError();
  const auto Fail = [&](const llvm::Twine &Why) -> const char * {
    S->setError(Why.str());
    return nullptr;
  };
  if (!S->Loaded)
    return Fail("no binary loaded");
  if (!Path)
    return Fail("no IDA database path");
  auto Parsed = llvm::json::parse(OptionsJSON ? OptionsJSON : "{}");
  if (!Parsed) {
    llvm::consumeError(Parsed.takeError());
    return Fail("invalid options JSON");
  }
  const auto *Options = Parsed->getAsObject();
  if (!Options)
    return Fail("options must be an object");
  for (const auto &Field : *Options)
    if (Field.first != "names" && Field.first != "comments" &&
        Field.first != "dry_run" && Field.first != "persist")
      return Fail("unknown option " + Field.first.str());
  if (Options->get("names") && !Options->getString("names"))
    return Fail("names must be a string");
  // comments, a mode or a boolean, is checked with its modes below.
  for (const llvm::StringRef Key : {"dry_run", "persist"})
    if (Options->get(Key) && !Options->getBoolean(Key))
      return Fail(Key + " must be a boolean");
  const auto NamesMode = Options->getString("names").value_or("functions");
  if (NamesMode != "functions" && NamesMode != "all" && NamesMode != "none")
    return Fail("names must be functions, all or none");
  // Comments inside the database's functions by default: IDA keeps the
  // comments its loaders write (an ELF header's fields, Go's metadata) as it
  // keeps a user's.
  std::string CommentsMode = "functions";
  if (const auto *Comments = Options->get("comments")) {
    if (const auto Mode = Comments->getAsString())
      CommentsMode = Mode->str();
    else if (const auto All = Comments->getAsBoolean())
      CommentsMode = *All ? "all" : "none";
    else
      CommentsMode.clear();
  }
  if (CommentsMode != "functions" && CommentsMode != "all" &&
      CommentsMode != "none")
    return Fail("comments must be functions, all, none or a boolean");
  const bool DryRun = Options->getBoolean("dry_run").value_or(false);
  const bool Persist = Options->getBoolean("persist").value_or(true);

  auto Database = ida::Database::read(Path);
  if (!Database)
    return Fail(llvm::toString(Database.takeError()));
  // The database must describe this very input.
  auto SHA = Database->inputSHA256();
  if (!SHA)
    return Fail(llvm::toString(SHA.takeError()));
  if (SHA->empty())
    return Fail("the database keeps no SHA-256 of its input, so it cannot be "
                "matched to the loaded file");
  const char *Input = neverd_session_input_sha256(Sess);
  const std::string InputSHA = Input ? Input : "";
  neverd_free_string(Input);
  const std::string DatabaseSHA = llvm::toHex(*SHA, /*LowerCase=*/true);
  if (!llvm::StringRef(InputSHA).equals_insensitive(DatabaseSHA))
    return Fail("the database describes another input (SHA-256 " + DatabaseSHA +
                "), not the loaded one (" + InputSHA + ")");

  auto Names = Database->names();
  auto Functions = Names ? Database->functions()
                         : llvm::Expected<ida::Inventory<ida::AddressRange>>(
                               Names.takeError());
  if (!Functions)
    return Fail(llvm::toString(Functions.takeError()));
  std::set<uint64_t> Starts;
  for (const auto &Range : Functions->Items)
    Starts.insert(Range.Start);
  // Addresses the image does not map mean the database was rebased: none of
  // its addresses would name what they named.
  size_t Mapped = 0;
  for (const uint64_t Start : Starts)
    Mapped += S->Img.getSegmentFor(Start) != nullptr;
  if (!Starts.empty() && Mapped * 2 < Starts.size())
    return Fail("most of the database's functions lie where the image maps "
                "nothing: it was rebased to another address");

  llvm::json::Array Refused;
  size_t Applied = 0, Unchanged = 0;
  if (NamesMode != "none")
    for (const auto &Name : Names->Items) {
      if (NamesMode == "functions" && !Starts.count(Name.Address))
        continue;
      const auto Refuse = [&](llvm::StringRef Why) {
        if (Refused.size() < kMaxIDAImportRefusals)
          Refused.push_back(
              llvm::json::Object{{"address", hexAddress(Name.Address)},
                                 {"name", jsonSafeText(Name.Name)},
                                 {"reason", Why.str()}});
      };
      if (!S->Img.getSegmentFor(Name.Address)) {
        Refuse("the image maps nothing there");
        continue;
      }
      if (isAutomaticNameOf(Name.Name, Name.Address)) {
        Refuse("a name made up from its address");
        continue;
      }
      if (neverd_name_check(Sess, Name.Address, Name.Name.c_str()) != 0) {
        Refuse(neverd_last_error(Sess));
        continue;
      }
      if (const auto Present = S->Renames.find(Name.Address);
          Present != S->Renames.end() && Present->second == Name.Name) {
        ++Unchanged;
        continue;
      }
      if (!DryRun &&
          renameAddress(*S, Sess, Name.Address, Name.Name, Persist) != 0) {
        Refuse(neverd_last_error(Sess));
        continue;
      }
      ++Applied;
    }

  size_t Commented = 0;
  if (CommentsMode != "none") {
    auto Comments = Database->comments();
    if (!Comments)
      return Fail(llvm::toString(Comments.takeError()));
    // The code of each function: its main range and its tail chunks.
    std::map<uint64_t, uint64_t> Code;
    if (CommentsMode == "functions") {
      auto Tails = Database->functionTails();
      if (!Tails)
        return Fail(llvm::toString(Tails.takeError()));
      for (const auto *Ranges : {&Functions->Items, &Tails->Items})
        for (const auto &Range : *Ranges)
          Code[Range.Start] = std::max(Code[Range.Start], Range.End);
    }
    const auto InFunction = [&](uint64_t Address) {
      auto After = Code.upper_bound(Address);
      return After != Code.begin() && Address < std::prev(After)->second;
    };
    // One annotation an address: its regular comment, then its repeatable
    // one.
    std::map<uint64_t, std::string> Texts;
    for (const auto &Comment : Comments->Items) {
      if (!S->Img.getSegmentFor(Comment.Address) || Comment.Text.empty() ||
          (CommentsMode == "functions" && !InFunction(Comment.Address)))
        continue;
      auto &Text = Texts[Comment.Address];
      if (!Text.empty())
        Text += "\n";
      Text += Comment.Text;
    }
    for (auto It = Texts.begin(); It != Texts.end();)
      if (const auto Present = S->Annotations.find(It->first);
          Present != S->Annotations.end() && Present->second == It->second)
        It = Texts.erase(It);
      else
        ++It;
    if (!DryRun) {
      for (const auto &[Address, Text] : Texts)
        neverd_annotation_set(Sess, Address, Text.c_str());
      if (Persist && !Texts.empty() && neverd_annotations_save(Sess) != 0)
        return Fail(neverd_last_error(Sess));
    }
    Commented = Texts.size();
  }
  S->clearError();
  return dupStr(jsonToString(llvm::json::Object{
      {"database", llvm::json::Object{{"version", Database->version()},
                                      {"input_sha256", DatabaseSHA}}},
      {"names",
       llvm::json::Object{{"applied", static_cast<int64_t>(Applied)},
                          {"unchanged", static_cast<int64_t>(Unchanged)},
                          {"refused", std::move(Refused)}}},
      {"comments",
       llvm::json::Object{{"applied", static_cast<int64_t>(Commented)}}},
      {"dry_run", DryRun},
      {"persist", Persist}}));
}

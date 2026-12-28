//===- Queries.cpp - NeverD's read-only MCP server
//-------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// JSON-RPC methods, tool calls, resources and result snapshots.
///
//===----------------------------------------------------------------------===//

#include "Queries.h"

#include "ARMModes.h"
#include "ResourceLimits.h"

#include <algorithm>
#include <cctype>
#include <charconv>

namespace neverd::binary_tools {
namespace {
/// Whether \p Payload is a page of C.
bool cPage(const Json &Payload) {
  if (member(Payload, "representation") == "fast")
    return false;
  const auto &Dialect = member(Payload, "dialect");
  return (truthy(Dialect) ? Dialect : member(Payload, "representation")) == "c";
}

bool succeeded(const Json &Response) {
  const auto &Status = member(Response, "status");
  return Status == "ok" || Status == "success";
}

/// An empty page can echo any numeric query, even outside the image. Use
/// the instruction or function the worker returned, not the input expression.
Json navigationAddress(Backend &Session, const std::string &Operation,
                       const Json &Arguments, const Json &Response) {
  const auto &Payload = member(Response, "payload");
  if (Operation == "disasm") {
    const auto &Items = member(Payload, "items");
    return Items.is_array() && !Items.empty() ? member(Items.front(), "address")
                                              : Json{};
  }
  if (Operation == "cfg")
    return member(Payload, "entry");
  if (Operation == "decompile")
    return member(Payload, "address");
  if (Operation != "xrefs")
    return {};

  // Xrefs describe the other ends of references. Even a valid function can
  // have none. Confirm one byte at the requested end at the same revision.
  const auto &Revision = member(Response, "revision");
  if (!Revision.is_string() || Revision.get_ref<const std::string &>().empty())
    return {};
  try {
    const auto Bytes = Session.query(
        "bytes", {{"address", Arguments.at("address")}, {"size", 1}},
        Revision.get<std::string>());
    const auto &Data = member(Bytes, "payload");
    if (succeeded(Bytes) && member(Bytes, "revision") == Revision &&
        member(Data, "bytes_read") == 1)
      return member(Data, "address");
  } catch (const std::runtime_error &) {
    // A disconnected provider cannot prove a link. Keep the original page.
  }
  return {};
}

// A complete first page already contains the page starting at the definition.
// Use the worker's line offsets (after LF, not a character count). Only the
// local tool's text and header are consumed; resources keep the full page.
bool takeDefinition(Json &Page, const Json &Lines) {
  if (member(Page, "offset") != 0 || member(Page, "complete") != true ||
      !Lines.is_number_integer() || Lines <= 0 ||
      !member(Page, "text").is_string())
    return false;
  auto &Text = Page.at("text").get_ref<std::string &>();
  std::size_t Start = 0;
  for (auto Left = Lines.get<std::size_t>(); Left; --Left) {
    const auto Newline = Text.find('\n', Start);
    if (Newline == std::string::npos)
      return false;
    Start = Newline + 1;
  }
  Text.erase(0, Start);
  Page["offset"] = Lines;
  return true;
}

std::string encode(const Json &Value) {
  return Value.dump(-1, ' ', false, Json::error_handler_t::replace);
}

Json textContent(std::string Text) {
  return {{"type", "text"}, {"text", std::move(Text)}};
}

std::string folded(std::string Text) {
  for (char &C : Text)
    C = static_cast<char>(std::tolower(static_cast<unsigned char>(C)));
  return Text;
}

const Tool *named(const std::vector<const Tool *> &Tools, const Json &Name) {
  if (!Name.is_string())
    return nullptr;
  for (const auto *Candidate : Tools)
    if (Candidate->name() == Name.get_ref<const std::string &>())
      return Candidate;
  return nullptr;
}

const Tool *running(const std::vector<Tool> &Tools,
                    std::string_view Operation) {
  for (const auto &Candidate : Tools)
    if (Candidate.Operation == Operation)
      return &Candidate;
  return nullptr;
}

bool validUTF8(std::string_view Text) {
  for (std::size_t I = 0; I < Text.size();) {
    const auto Lead = static_cast<unsigned char>(Text[I]);
    const std::size_t Length = Lead < 0x80           ? 1
                               : (Lead >> 5) == 0x6  ? 2
                               : (Lead >> 4) == 0xE  ? 3
                               : (Lead >> 3) == 0x1E ? 4
                                                     : 0;
    if (!Length || I + Length > Text.size())
      return false;
    for (std::size_t Next = 1; Next < Length; ++Next)
      if ((static_cast<unsigned char>(Text[I + Next]) & 0xC0) != 0x80)
        return false;
    I += Length;
  }
  return true;
}

/// A query component with its percent escapes, and + for a space, decoded.
std::optional<std::string> decoded(std::string_view Text) {
  std::string Result;
  for (std::size_t I = 0; I < Text.size(); ++I) {
    const auto Hex = [](char C) {
      return (C >= '0' && C <= '9')   ? C - '0'
             : (C >= 'a' && C <= 'f') ? C - 'a' + 10
             : (C >= 'A' && C <= 'F') ? C - 'A' + 10
                                      : -1;
    };
    if (Text[I] == '+')
      Result += ' ';
    else if (Text[I] == '%' && I + 2 < Text.size() && Hex(Text[I + 1]) >= 0 &&
             Hex(Text[I + 2]) >= 0) {
      Result += static_cast<char>(Hex(Text[I + 1]) * 16 + Hex(Text[I + 2]));
      I += 2;
    } else
      Result += Text[I];
  }
  if (!validUTF8(Result))
    return std::nullopt;
  return Result;
}

/// The name=value fields of a URI query, in order.
std::vector<std::pair<std::string, std::string>>
parameters(std::string_view Query) {
  std::vector<std::pair<std::string, std::string>> Fields;
  while (!Query.empty()) {
    const auto End = Query.find('&');
    const auto Field = Query.substr(0, End);
    Query = End == std::string_view::npos ? std::string_view()
                                          : Query.substr(End + 1);
    if (Field.empty())
      continue;
    const auto Equals = Field.find('=');
    auto Name = decoded(Field.substr(0, Equals));
    auto Value =
        decoded(Equals == std::string_view::npos ? std::string_view()
                                                 : Field.substr(Equals + 1));
    if (!Name || !Value)
      throw QueryError{-32602, "Invalid resource parameter"};
    Fields.emplace_back(std::move(*Name), std::move(*Value));
  }
  return Fields;
}

std::optional<std::int64_t> number(std::string_view Text) {
  std::int64_t Value = 0;
  const auto [End, Error] =
      std::from_chars(Text.data(), Text.data() + Text.size(), Value);
  if (Error != std::errc() || End != Text.data() + Text.size() || Text.empty())
    return std::nullopt;
  return Value;
}

Json resourceContents(const std::string &URI, std::string Text) {
  return {{"contents", Json::array({{{"uri", URI},
                                     {"mimeType", "application/json"},
                                     {"text", std::move(Text)}}})}};
}
} // namespace

std::size_t Queries::Snapshot::byteAt(std::size_t Character) const {
  if (Character >= Characters)
    return Text.size();
  std::size_t At = Marks[Character / Stride];
  for (auto Left = Character % Stride; Left; --Left)
    do
      ++At;
    while (At < Text.size() &&
           (static_cast<unsigned char>(Text[At]) & 0xC0) == 0x80);
  return At;
}

Queries::Queries(Backend &Session, bool IncludeNavigation) : Session(Session) {
  for (const auto &Listed : projectTools())
    Tools.push_back(&Listed);
  if (Session.attached())
    for (const auto &Listed : workbenchTools())
      if (IncludeNavigation || Listed.Operation == "selection")
        Tools.push_back(&Listed);
}

Json Queries::listTools() const {
  Json Listed = Json::array();
  for (const auto *Each : Tools)
    if (Session.offers(Each->Operation) &&
        (Each->Operation != arm_modes::AssumeOperation ||
         offersModeAssumption()))
      Listed.push_back(Each->Listed);
  return {{"tools", std::move(Listed)}};
}

bool Queries::offersModeAssumption() const {
  if (!AssumesModes) {
    bool Offered = false;
    if (!Session.attached() && Session.offers(arm_modes::AssumeOperation)) {
      const auto Metadata =
          Session.query("metadata", Json::object(), std::nullopt);
      const auto &Payload = member(Metadata, "payload");
      const auto &Loader = member(member(Payload, "load_options"), "loader");
      Offered = succeeded(Metadata) &&
                member(Payload, "architecture") == "arm" &&
                member(Payload, "bitness") == 32 &&
                (Loader.is_null() || Loader == "auto");
    }
    AssumesModes = Offered;
  }
  return *AssumesModes;
}

Json Queries::assumeModes(const Json &Arguments) {
  const auto Respond = [&](const Json &Response) {
    const bool Failed = !succeeded(Response);
    return textResult(
        compactResult(arm_modes::AssumeOperation, Arguments, Response).first,
        Failed, Response);
  };
  const auto Refuse = [&](const std::string &Message) {
    return Respond(
        {{"status", "error"},
         {"error", {{"code", "invalid_request"}, {"message", Message}}}});
  };
  if (!offersModeAssumption())
    return Refuse("Only a 32-bit ARM image NeverD loads by its own format, "
                  "in a session of its own, decodes with assumed modes.");
  if (!AssertedModes) {
    const auto Metadata =
        Session.query("metadata", Json::object(), std::nullopt);
    if (!succeeded(Metadata))
      return Respond(Metadata);
    AssertedModes = arm_modes::asserted(member(Metadata, "payload"));
  }
  const auto &Listed = Arguments.at("modes");
  // An empty list drops every assumption; otherwise one adds or changes.
  Json Assumed = Listed.empty() ? Json::object() : AssumedModes;
  for (const auto &Entry : Listed) {
    const auto &Address = Entry.at("address").get_ref<const std::string &>();
    const auto Key = arm_modes::entryKey(Address);
    if (Key.empty())
      return Refuse("A function entry is a 32-bit address, such as 0x1874, "
                    "not " +
                    Address + ".");
    const auto &Mode = Entry.at("mode");
    if (AssertedModes->is_object() && AssertedModes->contains(Key)) {
      // The person's word stands; an assumption cannot replace it.
      if (AssertedModes->at(Key) != Mode)
        return Refuse("The person who loaded the image asserted " + Key + ":" +
                      AssertedModes->at(Key).get<std::string>() + ".");
      Assumed.erase(Key);
      continue;
    }
    Assumed[Key] = Mode;
  }
  Json Modes =
      AssertedModes->is_object() ? *AssertedModes : Json(Json::object());
  for (const auto &[Key, Mode] : Assumed.items())
    Modes[Key] = Mode;
  auto Response =
      Session.query(arm_modes::AssumeOperation,
                    {{"arm_function_modes", std::move(Modes)}}, std::nullopt);
  if (succeeded(Response)) {
    AssumedModes = std::move(Assumed);
    Response["payload"] = {{"assumed", AssumedModes},
                           {"asserted", *AssertedModes}};
  }
  return Respond(Response);
}

Json Queries::invoke(const Json &Name, const Json &Arguments, Json *Location) {
  if (Location)
    *Location = nullptr;
  const auto *Selected = named(Tools, Name);
  if (!Selected)
    throw QueryError{-32602, "Unknown tool"};
  validate(Arguments, Selected->schema());
  return callTool(*Selected, Arguments, Location);
}

Json Queries::listResources() const {
  Json Resources = Json::array({{{"uri", "neverd://project/metadata"},
                                 {"name", "Project metadata"},
                                 {"mimeType", "application/json"}}});
  if (Session.offers("functions"))
    Resources.push_back({{"uri", "neverd://project/functions"},
                         {"name", "Functions (first page)"},
                         {"mimeType", "application/json"}});
  if (Session.attached())
    Resources.push_back({{"uri", "neverd://gui/selection"},
                         {"name", "GUI selection"},
                         {"mimeType", "application/json"}});
  for (const auto &Kept : Snapshots)
    Resources.push_back({{"uri", Kept.URI},
                         {"name", "Result snapshot " +
                                      Kept.URI.substr(Kept.URI.rfind('/') + 1)},
                         {"mimeType", Kept.MimeType}});
  return {{"resources", std::move(Resources)}};
}

Json Backend::namedIndexPage(Json &Payload,
                             const std::optional<std::string> &Revision) {
  // Ownership can require recovering nearby CFGs. Read the exact address
  // instead, with the same revision guard on both worker operations.
  auto Resolved = query(
      "resolve", {{"query", Payload.at("address")}, {"address_only", true}},
      Revision);
  if (!succeeded(Resolved))
    return Resolved;
  Payload["address"] = member(member(Resolved, "payload"), "address");
  return query("xrefs", Payload, Revision);
}

std::optional<Json>
Queries::prepareAddress(const std::string &Operation, Json &Arguments,
                        const std::optional<std::string> &Revision) {
  const auto It = Arguments.find("address");
  if (It == Arguments.end() || !It->is_string() ||
      hexAddress(It->get_ref<const std::string &>()))
    return std::nullopt;
  if (Operation == "xrefs" && member(Arguments, "source") == "index")
    return Session.namedIndexPage(Arguments, Revision);
  // A name, resolved as the workbench resolves what it shows; code views
  // take the entry of the function it lies in.
  auto Resolved = Session.query("resolve", {{"query", *It}}, Revision);
  if (!succeeded(Resolved))
    return Resolved;
  const auto &Found = member(Resolved, "payload");
  const bool CodeView =
      Operation == "decompile" || Operation == "cfg" ||
      Operation == "cfg_summary" || Operation == "stack_frame" ||
      Operation == "function_type" || Operation == "source_variables" ||
      Operation == "symbolic_explore" || Operation == "concolic_execute";
  const auto &Entry = member(Found, "function_address");
  Arguments["address"] =
      CodeView && truthy(Entry) ? Entry : member(Found, "address");
  return std::nullopt;
}

Json Queries::callTool(const Tool &Selected, Json Arguments, Json *Location) {
  std::optional<std::string> Revision;
  if (const auto It = Arguments.find("expected_revision");
      It != Arguments.end()) {
    Revision = It->get<std::string>();
    Arguments.erase(It);
  }
  const auto &Operation = Selected.Operation;
  if (Operation == arm_modes::AssumeOperation)
    return assumeModes(Arguments);
  if (Operation == "decompile" && member(Arguments, "representation") == "fast")
    Arguments["function_only"] = true;
  if (Operation == "strings" && !Arguments.contains("text_limit"))
    Arguments["text_limit"] = DefaultStringTextLimit;
  else if (Operation == "call_paths") {
    Json Waypoints = Json::array({Arguments["from"]});
    for (const auto &Via : member(Arguments, "via"))
      Waypoints.push_back(Via);
    Waypoints.push_back(Arguments["to"]);
    for (const char *Key : {"from", "via", "to"})
      Arguments.erase(Key);
    Arguments["waypoints"] = std::move(Waypoints);
  } else if (Operation == "call_tree") {
    const char *Root = Arguments.contains("address") ? "address" : "function";
    Arguments["root"] = Arguments.at(Root);
    Arguments["direction"] =
        truthy(member(Arguments, "callers")) ? "callers" : "callees";
    Arguments.erase(Root);
    Arguments.erase("callers");
  } else if (Operation == "search" && !Arguments.contains("limit"))
    Arguments["limit"] = DefaultSearchLimit;
  else if (Operation == "source_variables" &&
           !Arguments.contains("representation"))
    Arguments["representation"] = "c";
  try {
    auto Prepared = prepareAddress(Operation, Arguments, Revision);
    if (Prepared && !succeeded(*Prepared) &&
        member(*Prepared, "operation") != "xrefs")
      return textResult(
          compactResult("resolve", Json::object(), *Prepared).first, true,
          *Prepared);
    const bool Prelude = truthy(member(Arguments, "prelude"));
    const bool Exact = truthy(member(Arguments, "exact"));
    Arguments.erase("prelude");
    Arguments.erase("exact");
    const bool JSONCode = member(Arguments, "format") == "json";
    Arguments.erase("format");
    const auto Mnemonic = folded(Arguments.value("mnemonic", std::string()));
    const auto Operand =
        folded(Arguments.value("operand_contains", std::string()));
    Arguments.erase("mnemonic");
    Arguments.erase("operand_contains");
    Json Response;
    if (Prepared)
      Response = std::move(*Prepared);
    else if (Operation == "search")
      Response = search(Arguments);
    else if (Operation == "binary_overview")
      Response = overview(Arguments, Revision);
    else if (Operation == "local_type" && Arguments.contains("address"))
      Response = recordAt(Arguments, Revision);
    else
      Response = Operation == "decompile"
                     ? Session.decompileText(Arguments, Revision)
                     : Session.query(Operation, Arguments, Revision);
    if (!succeeded(Response))
      arm_modes::rewordUnknownMode(
          Response,
          [&] {
            const auto Metadata =
                Session.query("metadata", Json::object(), std::nullopt);
            return member(member(Metadata, "payload"), "architecture") == "arm";
          },
          [&] { return offersModeAssumption(); });
    // Capture the decoded window before optional presentation filters.
    Json Target;
    if (Location && succeeded(Response))
      Target = navigationAddress(Session, Operation, Arguments, Response);
    if (Operation == "disasm" && succeeded(Response) &&
        (!Mnemonic.empty() || !Operand.empty())) {
      auto &Items = Response["payload"]["items"];
      for (auto It = Items.begin(); It != Items.end();) {
        const bool Matches =
            (Mnemonic.empty() ||
             folded(It->value("mnemonic", std::string())) == Mnemonic) &&
            (Operand.empty() ||
             folded(It->value("operands", std::string())).find(Operand) !=
                 std::string::npos);
        if (Matches)
          ++It;
        else
          It = Items.erase(It);
      }
    }
    // A page from the first line to the last is the whole function.
    std::optional<std::string> Function;
    if (Operation == "decompile" && !Exact)
      Function = pagedFunction(Response);
    const Json Lines =
        member(member(member(Response, "payload"), "prelude"), "lines");
    if (Operation == "decompile" && !Prelude && truthy(Lines) &&
        !truthy(member(Arguments, "offset"))) {
      // A source page starts at the definition: the lines before it make
      // the file compile and are read on request.
      if (Session.attached() || !succeeded(Response) ||
          !takeDefinition(Response.at("payload"), Lines)) {
        Json Definition = Arguments;
        Definition["offset"] = Lines;
        const auto &Taken = member(Response, "revision");
        Response = Session.decompileText(
            Definition, Taken.is_string()
                            ? std::optional(Taken.get<std::string>())
                            : std::nullopt);
      }
      if (member(Response, "payload").is_object())
        Response["payload"]["prelude_lines"] = Lines;
    }
    const reading::TemporaryNames *Numbers = nullptr;
    reading::TemporaryNames Uncached;
    if (Operation == "decompile" && !Exact && succeeded(Response) &&
        cPage(member(Response, "payload"))) {
      const Json &Payload = member(Response, "payload");
      const auto &Project = member(Response, "project_id");
      const auto &Version = member(Response, "revision");
      const auto &Entry = member(Payload, "address");
      std::optional<std::size_t> Body;
      Json Key;
      if (Project.is_string() && Version.is_string() && Entry.is_string() &&
          truthy(Project) && truthy(Version) && truthy(Entry)) {
        Json Options = Arguments;
        Options.erase("offset");
        Options.erase("limit");
        Key = Json::array(
            {Project, Version, Entry, member(Payload, "total_lines"),
             member(Payload, "representation"), std::move(Options)});
      }
      if (!Key.is_null() && Key == NumberingKey) {
        Numbers = &Numbering;
        Body = BodyOffset;
      } else {
        if (!Function)
          Function = wholeFunction(Arguments, Response);
        if (Function) {
          Uncached = reading::numberTemporaries(*Function);
          Body = reading::bodyOffset(*Function);
          Numbers = &Uncached;
          if (!Key.is_null() &&
              Function->size() <=
                  ::neverd::limits::binary_tools::kServerMaxCachedResults) {
            Numbering = std::move(Uncached);
            BodyOffset = Body;
            NumberingKey = std::move(Key);
            Numbers = &Numbering;
          }
        }
      }
      const auto &Next = member(Payload, "next_offset");
      const auto &Total = member(Payload, "total_lines");
      if (Body && Next.is_number_integer() && Total.is_number_integer() &&
          Next < *Body && *Body < Total)
        Response["payload"]["body_offset"] = *Body;
    }
    Arguments["exact"] = Exact;
    if (JSONCode)
      Arguments["format"] = "json";
    auto [Text, IsError] =
        compactResult(Operation, Arguments, Response, Numbers);
    if (Location && !IsError && Operation == ScriptCodeOperation) {
      // Use only the reader's resolved identifiers. A document row is not
      // an address, nor can an empty page authorize a jump.
      const auto &Page = Response.at("payload");
      if (Page.at("offset") < Page.at("total_lines")) {
        *Location = {{"document", Page.at("language")},
                     {"revision", Response.at("revision")},
                     {"function", Page.at("function")},
                     {"view", Page.at("view")},
                     {"offset", Page.at("offset")}};
        if (Page.contains("component"))
          (*Location)["component"] = Page.at("component");
      }
    } else if (Location && !IsError && Target.is_string())
      *Location = {{"address", std::move(Target)},
                   {"revision", member(Response, "revision")},
                   {"view", Operation == "decompile" ? "pseudocode"
                            : Operation == "cfg"     ? "graph"
                                                     : "disasm"}};
    return textResult(std::move(Text), IsError, Response);
  } catch (const std::exception &Failure) {
    return {{"content", Json::array({textContent(Failure.what())})},
            {"isError", true}};
  }
}

Json Queries::overview(const Json &Arguments,
                       const std::optional<std::string> &Expected) {
  auto Response = Session.query("metadata", Json::object(), Expected);
  if (!succeeded(Response))
    return Response;
  const auto Revision = member(Response, "revision").get<std::string>();
  const auto Limit =
      Arguments.value("limit", limits::binary_tools::DefaultOverviewRows);
  auto Metadata = std::move(Response["payload"]);
  const auto Compact = [](const char *Operation, const Json &Part) {
    auto Shown =
        Json::parse(compactResult(Operation, Json::object(), Part).first);
    // The overview states its revision once, beside its parts.
    Shown.erase("revision");
    return Shown;
  };
  // A file the engine could not load has no sections, functions or imports
  // to list: what it is, and why, is the whole overview.
  if (truthy(member(Metadata, "load_error")) || !Session.offers("functions")) {
    Response["payload"] = {
        {"metadata",
         Compact("metadata", {{"status", "ok"}, {"payload", Metadata}})}};
    return Response;
  }
  Json Sections = Session.query(
      "binary_layout", {{"view", "sections"}, {"limit", Limit}}, Revision);
  Json Functions = Session.sampleFunctions(
      {{"sort", "size"}, {"descending", true}, {"limit", Limit}}, Revision);
  // A peer can discover functions or the shared host can retire between
  // reads without editing the project revision. Use one inventory snapshot.
  const auto &Sample = member(Functions, "payload");
  if (succeeded(Functions) && Sample.contains("function_inventory")) {
    Metadata["function_inventory"] = Sample.at("function_inventory");
    Metadata["function_count"] = Sample.at("total");
  }
  Json Imports = Session.query("imports", {{"limit", Limit}}, Revision);
  Response["payload"] = {
      {"metadata",
       Compact("metadata", {{"status", "ok"}, {"payload", Metadata}})},
      {"sections", Compact("binary_layout", Sections)},
      {"functions", Compact("functions", Functions)},
      {"imports", Compact("imports", Imports)}};
  return Response;
}

Json Queries::recordAt(const Json &Arguments,
                       const std::optional<std::string> &Expected) {
  auto Response =
      Session.query("local_type", {{"name", Arguments.at("name")}}, Expected);
  if (!succeeded(Response))
    return Response;
  auto &Record = Response.at("payload");
  const auto Size = Record.value("size", std::size_t(0));
  if (!Record.value("defined", false) || !Record.contains("members") ||
      Size == 0 ||
      Size > limits::binary_tools::kToolsCatalogReadBytesSizeIntegerMaximum)
    throw std::runtime_error("An address requires a defined record within the "
                             "mapped byte read limit");
  const auto Revision = member(Response, "revision").get<std::string>();
  const auto Bytes = Session.query(
      "bytes", {{"address", Arguments.at("address")}, {"size", Size}},
      Revision);
  if (!succeeded(Bytes))
    return Bytes;
  const auto &Payload = Bytes.at("payload");
  const auto &Hex = Payload.at("data").get_ref<const std::string &>();
  const auto Read = Hex.size() / 2;
  Record["address"] = Arguments.at("address");
  Record["mapping_status"] = Payload.value("mapping_status", "unknown");
  for (auto &Field : Record.at("members")) {
    if (Field.value("kind", std::string()) == "padding")
      continue;
    const auto Offset = Field.at("offset").get<std::size_t>();
    const auto Count = Field.at("size").get<std::size_t>();
    if (Count && Offset <= Read && Count <= Read - Offset) {
      const bool Bitfield = Field.value("kind", std::string()) == "bitfield";
      Field[Bitfield ? "storage_bytes" : "bytes"] =
          Hex.substr(Offset * 2, Count * 2);
    }
  }
  return Response;
}

std::optional<std::string> Queries::pagedFunction(const Json &Response) {
  const auto &Payload = member(Response, "payload");
  const auto &Text = member(Payload, "text");
  if (!succeeded(Response) || !cPage(Payload) || !Text.is_string() ||
      member(Payload, "offset") != 0 || !truthy(member(Payload, "complete")))
    return std::nullopt;
  return Text.get<std::string>();
}

std::optional<std::string> Queries::wholeFunction(const Json &Arguments,
                                                  const Json &Response) {
  if (!succeeded(Response) || !cPage(member(Response, "payload")))
    return std::nullopt;
  // The pages are the function's lines in order; the engine keeps the text
  // it paged.  The page read stands without the whole when that fails.
  const auto &Taken = member(Response, "revision");
  const auto Revision = Taken.is_string()
                            ? std::optional(Taken.get<std::string>())
                            : std::nullopt;
  Json Request = Arguments;
  Request["offset"] = 0;
  Request["limit"] = MaxDecompilationLines;
  std::string Whole;
  try {
    for (unsigned Page = 0; Page < MaxDecompilationPages; ++Page) {
      const auto Reply = Session.decompileText(Request, Revision);
      const auto &Part = member(Reply, "payload");
      const auto &Lines = member(Part, "text");
      if (!succeeded(Reply) || !Lines.is_string() ||
          member(Reply, "revision") != Taken ||
          member(Reply, "project_id") != member(Response, "project_id") ||
          member(Part, "address") !=
              member(member(Response, "payload"), "address"))
        return std::nullopt;
      Whole += Lines.get_ref<const std::string &>();
      if (truthy(member(Part, "complete")))
        return Whole;
      const auto &Next = member(Part, "next_offset");
      if (!Next.is_number_integer() || Next.get<std::int64_t>() <= 0 ||
          Next == member(Request, "offset"))
        return std::nullopt;
      Request["offset"] = Next;
    }
  } catch (const std::exception &) {
  }
  return std::nullopt;
}

Json Queries::search(const Json &Arguments) {
  // An immediate search decodes the image in bounded steps: the same
  // request takes the next step, and a request from next_address the page
  // after a step's end.  The page is filled here, not by more calls.
  const auto Page = [&](const Json &Request) {
    auto Reply = Session.query("search", Request, std::nullopt);
    for (unsigned Step = 0;
         Step < ::neverd::limits::binary_tools::kServerPageStepLimit &&
         succeeded(Reply) &&
         truthy(member(member(Reply, "payload"), "building"));
         ++Step)
      Reply = Session.query("search", Request, std::nullopt);
    return Reply;
  };
  auto Response = Page(Arguments);
  const auto Limit = Arguments.at("limit").get<std::size_t>();
  for (unsigned Step = 0;
       Step < ::neverd::limits::binary_tools::kServerServerSearchStepLimit &&
       succeeded(Response);
       ++Step) {
    auto &Found = Response["payload"];
    const auto &Next = member(Found, "next_address");
    if (truthy(member(Found, "complete")) || !Next.is_string() ||
        !member(Found, "items").is_array() || Found["items"].size() >= Limit)
      break;
    Json Request = Arguments;
    Request["from"] = Next;
    Request["limit"] = Limit - Found["items"].size();
    auto More = Page(Request);
    const auto &Rest = member(More, "payload");
    if (!succeeded(More) || More["revision"] != Response["revision"] ||
        !member(Rest, "items").is_array())
      break;
    for (const auto &Item : Rest["items"])
      Found["items"].push_back(Item);
    Found["complete"] = member(Rest, "complete");
    // A building page can be empty. Resume from the last delivered match,
    // while progress_address describes how far the decoder has searched.
    if (!truthy(member(Rest, "building")) ||
        member(Rest, "next_address").is_string())
      Found["next_address"] = member(Rest, "next_address");
    for (const char *Field :
         {"building", "decoded_bytes", "progress_address", "undecoded_ranges"})
      if (Rest.contains(Field))
        Found[Field] = Rest.at(Field);
    if (member(Rest, "coverage") == "partial")
      Found["coverage"] = "partial";
    if (truthy(member(Rest, "building")))
      break;
  }
  if (!succeeded(Response) || member(Arguments, "kind") == "text" ||
      !member(member(Response, "payload"), "items").is_array())
    return Response;
  // A code match names its function, and an immediate its instruction, at
  // the revision the matches were found at.
  const auto &Taken = member(Response, "revision");
  const auto Revision = Taken.is_string()
                            ? std::optional(Taken.get<std::string>())
                            : std::nullopt;
  const bool Immediate = member(Arguments, "kind") == "immediate";
  for (auto &Item : Response["payload"]["items"]) {
    const auto &Address = member(Item, "address");
    if (!Address.is_string())
      continue;
    const auto Found = Session.query("resolve", {{"query", Address}}, Revision);
    if (const auto &At = member(Found, "payload");
        succeeded(Found) && truthy(member(At, "function_address")))
      Item["function"] = member(At, "name");
    if (!Immediate)
      continue;
    const auto Code =
        Session.query("disasm", {{"address", Address}, {"limit", 1}}, Revision);
    const auto &Lines = member(member(Code, "payload"), "items");
    if (!succeeded(Code) || !Lines.is_array() || Lines.empty())
      continue;
    const auto &Mnemonic = member(Lines[0], "mnemonic");
    const auto &Operands = member(Lines[0], "operands");
    if (Mnemonic.is_string() && Operands.is_string())
      Item["instruction"] =
          Mnemonic.get<std::string>() + " " + Operands.get<std::string>();
  }
  return Response;
}

Json Queries::textResult(std::string Text, bool IsError, const Json &Response,
                         const char *MimeType, const char *Encoding) {
  const auto Size = Text.size();
  if (MaxResult < Size && Size <= MaxCachedResults) {
    while (!Snapshots.empty() && (Snapshots.size() >= MaxSnapshots ||
                                  CachedBytes + Size > MaxCachedResults)) {
      CachedBytes -= Snapshots.front().Text.size();
      Snapshots.pop_front();
    }
    Snapshot Kept;
    Kept.URI = "neverd://result/" + std::to_string(++SnapshotSerial);
    Kept.MimeType = MimeType;
    Kept.Encoding = Encoding;
    Kept.Revision = member(Response, "revision");
    Kept.ProjectID = member(Response, "project_id");
    for (std::size_t I = 0; I < Size; ++I)
      if ((static_cast<unsigned char>(Text[I]) & 0xC0) != 0x80) {
        if (Kept.Characters % Snapshot::Stride == 0)
          Kept.Marks.push_back(I);
        ++Kept.Characters;
      }
    Kept.Text = std::move(Text);
    const Json Reference{{"status", member(Response, "status")},
                         {"project_id", Kept.ProjectID},
                         {"revision", Kept.Revision},
                         {"resource_uri", Kept.URI},
                         {"total_characters", Kept.Characters},
                         {"inline_complete", false}};
    Json Link{{"type", "resource_link"},
              {"uri", Kept.URI},
              {"name", "NeverD result snapshot"},
              {"mimeType", MimeType},
              {"description", "Read this snapshot in character pages using "
                              "offset and limit URI parameters."}};
    CachedBytes += Size;
    Snapshots.push_back(std::move(Kept));
    return {{"content",
             Json::array({std::move(Link), textContent(encode(Reference))})},
            {"structuredContent", Reference},
            {"isError", IsError}};
  }
  if (Size > MaxCachedResults) {
    Text = encode({{"status", "budget_exceeded"},
                   {"revision", member(Response, "revision")},
                   {"error",
                    {{"message", "Result exceeds 8 MiB snapshot budget; "
                                 "request a smaller page/window."}}}});
    IsError = true;
  }
  // No structuredContent: no tool declares an output schema, and a copy of
  // the text would double what a client may forward to its model.
  return {{"content", Json::array({textContent(std::move(Text))})},
          {"isError", IsError}};
}

Json Queries::readResource(const Json &Given) {
  if (!Given.is_string())
    throw QueryError{-32602, "uri must be a string"};
  const auto &URI = Given.get_ref<const std::string &>();
  constexpr std::string_view Scheme = "neverd://";
  if (URI.rfind(Scheme, 0) != 0 || URI.find('#') != std::string::npos)
    throw QueryError{-32602, "Unsupported resource URI"};
  const std::string_view Rest = std::string_view(URI).substr(Scheme.size());
  const auto AuthorityEnd = std::min(Rest.find_first_of("/?"), Rest.size());
  const auto Authority = Rest.substr(0, AuthorityEnd);
  if (Authority.find_first_of("@:") != std::string_view::npos)
    throw QueryError{-32602, "Unsupported resource URI"};
  const auto Remainder = Rest.substr(AuthorityEnd);
  const auto QueryAt = std::min(Remainder.find('?'), Remainder.size());
  const auto Path = Remainder.substr(0, QueryAt);
  const auto Query = Remainder.substr(std::min(QueryAt + 1, Remainder.size()));
  if (Authority == "result")
    return readSnapshot(URI, Path, Query);
  auto Operation = Path;
  while (!Operation.empty() && Operation.front() == '/')
    Operation.remove_prefix(1);
  const Tool *Selected = nullptr;
  if (Authority == "gui" && Operation == "selection" && Session.attached())
    Selected = running(workbenchTools(), Operation);
  else if (Authority == "project")
    Selected = running(projectTools(), Operation);
  // A resource read must never initiate a solver, guest or IR transaction.
  if (!Selected || findAnalysisQuery(Operation))
    throw QueryError{-32002, "Resource not found"};
  Json Arguments = Json::object();
  for (auto &[Key, Value] : parameters(Query)) {
    if (Arguments.contains(Key))
      throw QueryError{-32602, "Repeated resource parameter"};
    if (Key == "offset" || Key == "limit" || Key == "size") {
      const auto Number = number(Value);
      if (!Number)
        throw QueryError{-32602, "Invalid numeric resource parameter"};
      Arguments[Key] = *Number;
    } else
      Arguments[Key] = std::move(Value);
  }
  validate(Arguments, Selected->schema());
  std::optional<std::string> Revision;
  if (const auto It = Arguments.find("expected_revision");
      It != Arguments.end()) {
    Revision = It->get<std::string>();
    Arguments.erase(It);
  }
  // A resource is the worker's complete response.
  auto Response = prepareAddress(Selected->Operation, Arguments, Revision);
  if (!Response)
    Response = Session.query(Selected->Operation, Arguments, Revision);
  auto Text = encode(*Response);
  if (!succeeded(*Response))
    throw QueryError{-32002, std::move(Text)};
  auto Result = textResult(std::move(Text), false, *Response,
                           "application/json", "json-text");
  auto &Content = Result["content"].back();
  return resourceContents(URI, Content["text"].get<std::string>());
}

Json Queries::readSnapshot(const std::string &URI, std::string_view Path,
                           std::string_view Query) {
  if (Path.size() < 2 || Path[0] != '/' || Path[1] == '0' ||
      !std::all_of(Path.begin() + 1, Path.end(),
                   [](char C) { return C >= '0' && C <= '9'; }))
    throw QueryError{-32002, "Result snapshot not found"};
  const auto Key = "neverd://result" + std::string(Path);
  const auto Kept =
      std::find_if(Snapshots.begin(), Snapshots.end(),
                   [&](const Snapshot &Each) { return Each.URI == Key; });
  if (Kept == Snapshots.end())
    throw QueryError{
        -32002,
        "Result snapshot expired or not found; repeat the original query"};
  std::optional<std::string> Offset, Limit, Expected;
  for (auto &[Name, Value] : parameters(Query)) {
    auto *Slot = Name == "offset"              ? &Offset
                 : Name == "limit"             ? &Limit
                 : Name == "expected_revision" ? &Expected
                                               : nullptr;
    if (!Slot || *Slot)
      throw QueryError{-32602, "Invalid result page parameters"};
    *Slot = std::move(Value);
  }
  const auto Start = number(Offset.value_or("0"));
  const auto Count = number(Limit.value_or("32768"));
  if (!Start || !Count)
    throw QueryError{-32602, "Invalid result page range"};
  if (*Start < 0 || static_cast<std::uint64_t>(*Start) > Kept->Characters ||
      *Count < 1 ||
      *Count > ::neverd::limits::binary_tools::kServerReadSnapshotCountLimit)
    throw QueryError{-32602, "Result page is outside its bounds"};
  if (Expected && Kept->Revision != *Expected)
    throw QueryError{-32602, "Result snapshot revision does not match"};
  const auto First = static_cast<std::size_t>(*Start);
  const auto End =
      std::min(First + static_cast<std::size_t>(*Count), Kept->Characters);
  const auto From = Kept->byteAt(First), To = Kept->byteAt(End);
  const Json Page{
      {"project_id", Kept->ProjectID},
      {"revision", Kept->Revision},
      {"encoding", Kept->Encoding},
      {"offset", First},
      {"total_characters", Kept->Characters},
      {"text", Kept->Text.substr(From, To - From)},
      {"next_offset", End < Kept->Characters ? Json(End) : Json(nullptr)},
      {"complete", End == Kept->Characters}};
  return resourceContents(URI, encode(Page));
}

} // namespace neverd::binary_tools

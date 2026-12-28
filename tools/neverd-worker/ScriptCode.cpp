//===- ScriptCode.cpp - Object-bound document tools -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read a source file, archive member or VM function through the same reports
/// as the workbench. Component, function and instruction positions are not
/// virtual addresses. Only the object binding, never tool input, names a file.
//===----------------------------------------------------------------------===//

#include "ScriptCode.h"

#include "DocumentLines.h"
#include "ScriptRecovery.h"

#include "common/DocumentKind.h"
#include "common/binary/ResourceLimits.h"
#include "common/binary/Tools.h"

#include <algorithm>
#include <fstream>
#include <utility>

namespace neverd::worker {
namespace {
using binary_tools::member;
using script::Kind;
namespace limits = neverd::limits::binary_tools;

std::string extension(const std::filesystem::path &path) {
  const auto value = path.extension().u8string();
  std::string suffix;
  if (!value.empty())
    for (auto c : std::u8string_view(value).substr(1))
      suffix += char(c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c);
  return suffix;
}

Kind identify(const std::filesystem::path &path, const std::string &suffix) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec))
    return Kind::None;
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  const auto size = file.tellg();
  if (size <= 0)
    return Kind::None;
  const auto read = [&](std::uint64_t offset, char *out, std::size_t count) {
    return bool(
        file.seekg(std::streamoff(offset)).read(out, std::streamsize(count)));
  };
  char head[script::kHeadBytes];
  const auto count = std::min(std::size_t(size), sizeof(head));
  if (!read(0, head, count))
    return Kind::None;
  return script::probe({head, count}, suffix, std::uint64_t(size), read).Reader;
}

std::string label(const Json &function) {
  std::string name;
  for (const char *key : {"qualified_name", "name"})
    if (const auto &value = member(function, key); value.is_string()) {
      name = value.get<std::string>();
      if (!name.empty())
        break;
    }
  if (name.empty())
    return "#" + function.at("id").dump();
  if (const auto &suffix = member(function, "descriptor"); suffix.is_string())
    name += suffix.get_ref<const std::string &>();
  return name;
}

std::size_t lineCount(std::string_view source, bool web) {
  std::size_t lines = 0;
  for (std::size_t i = 0; i < source.size(); ++i)
    if (i + 1 == source.size() || endsDocumentLine(source, i, web))
      ++lines;
  return lines;
}

// An instruction always takes one row, even if an operand represents a
// multiline string. Use the VM's operand names, not native memory addresses.
std::string instruction(const Json &instructions, std::size_t i) {
  const auto &row = instructions.at(i);
  std::string text =
      row.at("pc").dump() + "  " + row.at("opcode").get<std::string>();
  auto append = [&](const std::string &value) {
    if (!value.empty())
      text += "  " + value;
  };
  auto symbol = [&](const char *key) -> std::string {
    const auto &field = member(row, key);
    if (!field.is_string())
      return {};
    const auto &value = field.get_ref<const std::string &>();
    return value.find_first_of("\r\n") == std::string::npos ? value
                                                            : field.dump();
  };
  if (row.contains("word"))
    append("word=" + row.at("word").dump());
  for (const auto &extra : member(row, "auxiliary_words"))
    append("word=" + extra.dump());
  if (row.contains("pool_index"))
    append("#" + row.at("pool_index").dump());
  for (const char *key : {"local", "increment", "operand"})
    if (row.contains(key))
      append(row.at(key).dump());
  const auto owner = symbol("owner"), name = symbol("name");
  append(owner + (owner.empty() || name.empty() ? "" : ".") + name +
         symbol("descriptor"));
  const auto argument = symbol("argument");
  if (!row.contains("operand") || argument != row.at("operand").dump())
    append(argument);
  const auto &targets = member(row, "successors");
  if (row.contains("default_target")) {
    for (const auto &entry : row.at("cases"))
      append(entry.at("key").dump() + ":" + entry.at("target").dump());
    append("default:" + row.at("default_target").dump());
  } else if (row.contains("target")) {
    append("→ " + row.at("target").dump());
  } else if (!targets.empty() &&
             (targets.size() > 1 || i + 1 == instructions.size() ||
              targets.front() != instructions.at(i + 1).at("pc"))) {
    append("→ " + targets.dump());
  }
  if (member(row, "handler") != member(row, "target") &&
      row.contains("handler"))
    append("handler:" + row.at("handler").dump());
  if (const auto &line = member(row, "source_line"); line.is_number_integer())
    text += "  ; L" + line.dump();
  return text + '\n';
}

/// Bound paging independently of the transport's byte/snapshot limit.
std::pair<std::size_t, std::size_t> range(Json &page, const Json &arguments,
                                          std::size_t total, bool list) {
  const auto offset = arguments.value("offset", std::size_t{0});
  if (offset > total)
    throw Error("invalid_request", "Offset past the end of this document page");
  const auto limit =
      arguments.value("limit", std::size_t(list ? limits::kDocumentRows
                                                : limits::kDocumentLines));
  const auto end = std::min(total, offset + limit);
  page[list ? "total" : "total_lines"] = total;
  page["offset"] = offset;
  page["next_offset"] = end < total ? Json(end) : Json(nullptr);
  page["complete"] = end == total;
  return {offset, end};
}

void list(Json &page, const Json &arguments, const Json &rows,
          bool components) {
  page["part"] = components ? "components" : "functions";
  page["columns"] = components ? Json::array({"id", "name", "kind", "status"})
                               : Json::array({"id", "name", "status",
                                              "source_lines", "instructions"});
  auto &result = page["rows"] = Json::array();
  const auto [first, end] = range(page, arguments, rows.size(), true);
  for (auto i = first; i < end; ++i) {
    const auto &row = rows.at(i);
    if (components) {
      result.push_back(Json::array(
          {row.at("id"), row.at("name"), row.at("kind"), row.at("status")}));
    } else {
      const auto &source = member(row, "source");
      const auto lines = source.is_string()
                             ? lineCount(source.get_ref<const std::string &>(),
                                         page["language"] == "web")
                             : 0;
      auto name = label(row);
      if (page["language"] == "web" && row.at("id") != 0)
        name += " · L" + row.at("original_line").dump();
      result.push_back(
          Json::array({row.at("id"), std::move(name), row.at("status"), lines,
                       member(row, "instructions").size()}));
    }
  }
}

void readBody(Json &page, const Json &arguments, const Json &function) {
  const auto &source = member(function, "source");
  const auto &instructions = member(function, "instructions");
  const auto view =
      arguments.value("view", source.is_string() ? "source" : "instructions");
  page["function"] = function.at("id");
  page["name"] = label(function);
  page["status"] = function.at("status");
  page["view"] = view;
  if (view == "source") {
    if (!source.is_string())
      throw Error("unavailable",
                  "No source for this function; check the instruction count");
    const auto &text = source.get_ref<const std::string &>();
    const bool web = page["language"] == "web";
    const auto [first, end] =
        range(page, arguments, lineCount(text, web), false);
    if (web)
      page["original_line"] =
          function.at("original_line").get<std::size_t>() + first;
    const auto advance = [&](std::size_t at, std::size_t lines) {
      while (at < text.size() && lines)
        if (endsDocumentLine(text, at++, web))
          --lines;
      return at;
    };
    const auto begin = advance(0, first);
    page["text"] = text.substr(begin, advance(begin, end - first) - begin);
  } else {
    if (!instructions.is_array() || instructions.empty())
      throw Error("unavailable", "No VM instructions for this function");
    const auto [first, end] =
        range(page, arguments, instructions.size(), false);
    std::string text;
    for (auto i = first; i < end; ++i)
      text += instruction(instructions, i);
    page["text"] = std::move(text);
  }
}

/// A JAR may contain classes from several releases. Follow the selected
/// release, preferring code to declarations or embedded source files.
int initialClass(const Json &inventory) {
  int first = -1;
  for (const auto &item : member(inventory, "components")) {
    if (!item.value("selected", false))
      continue;
    const auto &methods = member(item, "methods");
    if (methods.empty() && member(item, "status") != "extracted_source")
      continue;
    const int id = item.at("id");
    if (first < 0)
      first = id;
    for (const auto &method : methods)
      if (method.value("code_bytes", 0) > 0)
        return id;
  }
  if (first < 0)
    throw Error("unavailable", "No readable class or source member");
  return first;
}

// Only a document session advertises these tools. It retains the underlying
// file readers (e.g. legacy Python and Wasm) but never adds file operations
// to an ordinary attached image.
class DocumentBackend final : public binary_tools::Backend {
  std::unique_ptr<Backend> inner_;
  Engine &engine_;
  Kind kind_;
  std::string path_, hash_;
  bool jar_;

  Json report(Json input) const {
    input["path"] = path_;
    auto reply = recoverScript(std::string(script::operation(kind_)), input,
                               engine_.cancellationProbe(), false);
    auto &document = reply.value;
    const auto &status = member(document, "status");
    if (status == "cancelled")
      throw Error("cancelled", "Document read cancelled");
    // Some refusals (size, I/O) precede fingerprinting. Never pass a
    // diagnostic containing a host path through the object-scoped tools.
    const auto &digest = member(document, "input_sha256");
    if (digest.is_string() && digest != hash_)
      throw Error("input_changed",
                  "Document changed; reopen the original input");
    if (member(document, "functions").empty()) {
      if (status == "budget_exceeded")
        throw Error("budget_exceeded",
                    "Document exceeds the reader's analysis or output limit");
      if (status == "io_error")
        throw Error("io_error", "Could not read the original document");
      if (status == "malformed")
        throw Error("malformed",
                    "The selected document or member is malformed");
      if (status == "unsupported")
        throw Error("unsupported", "Unsupported document or member format");
    }
    if (!digest.is_string())
      throw Error("unavailable", "Could not verify the original document");
    return std::move(document);
  }

  Json page(bool listing, const Json &args) const {
    const bool components = listing && member(args, "part") == "components";
    const bool archive = kind_ == Kind::Java || kind_ == Kind::Python;
    if ((!archive && (components || args.contains("component"))) ||
        (components && args.contains("component")))
      throw Error("invalid_request", "This view does not take a component");
    int component = args.value("component", -1);
    Json document;
    if (jar_ && component < 0) {
      document = report({{"options", {{"inventory", true}}}});
      if (!components)
        component = initialClass(document);
    }
    if (component >= 0) {
      Json selection{{"component", component}};
      document = report(kind_ == Kind::Java ? Json{{"options", selection}}
                                            : selection);
    } else if (document.is_null()) {
      document = report(Json::object());
    }
    Json output{{"language", std::string(script::languageKey(kind_))},
                {"dialect", member(member(document, "evidence"), "dialect")}};
    const auto &members = member(document, "components");
    if (components) {
      list(output, args, members, true);
      return output;
    }
    const auto &functions = member(document, "functions");
    if (functions.empty())
      throw Error("unavailable",
                  "No readable functions in this document or component");
    if (archive) {
      const auto &id = functions.front().at("component");
      if (component >= 0 && id != component)
        throw Error("not_found", "The requested component was not recovered");
      output["component"] = id;
      for (const auto &item : members)
        if (member(item, "id") == id) {
          output["component_name"] = member(item, "name");
          break;
        }
    }
    if (listing) {
      list(output, args, functions, false);
      return output;
    }
    const auto &id = args.contains("function") ? args.at("function")
                                               : member(document, "root");
    for (const auto &function : functions)
      if (member(function, "id") == id) {
        readBody(output, args, function);
        return output;
      }
    throw Error("not_found",
                "Choose a function id returned by list_script_code");
  }

public:
  DocumentBackend(std::unique_ptr<Backend> inner, Engine &engine, Kind kind,
                  std::string path, std::string hash, bool jar)
      : inner_(std::move(inner)), engine_(engine), kind_(kind),
        path_(std::move(path)), hash_(std::move(hash)), jar_(jar) {}

  bool attached() const override { return inner_->attached(); }
  bool hasIdleWork() const override { return inner_->hasIdleWork(); }
  bool idleStep() override { return inner_->idleStep(); }
  bool offers(const std::string &op) const override {
    if (binary_tools::isDocumentOperation(op))
      return true;
    return attached() ? op == "metadata" || op == "binary_overview"
                      : inner_->offers(op);
  }
  void describe(Json &metadata) const {
    metadata.erase("load_error");
    metadata["document"] = std::string(script::languageKey(kind_));
    auto &readers = metadata["readers"];
    readers.push_back("list_script_code");
    readers.push_back("read_script_code");
  }
  Json query(const std::string &op, const Json &payload,
             const std::optional<std::string> &expected) override {
    const bool read = binary_tools::isDocumentOperation(op);
    if (op != "metadata" && !read)
      return inner_->query(op, payload, expected);
    // Re-check the live binding at each read. A closed document or a new
    // file in the same window cannot answer an earlier conversation.
    auto response = inner_->query("metadata", Json::object(), expected);
    if (response.value("status", "") != "ok")
      return response;
    try {
      auto &meta = response.at("payload");
      if (member(meta, "sha256") != hash_)
        throw Error("stale_project", "The active document changed");
      if (read)
        meta = page(op == binary_tools::ScriptListOperation, payload);
      else
        describe(meta);
    } catch (const Error &error) {
      response["status"] = "error";
      response["payload"] = Json::object();
      response["error"] = {{"code", error.code}, {"message", error.what()}};
    }
    return response;
  }
};
} // namespace

std::unique_ptr<binary_tools::Backend>
openToolInput(Engine &engine, const std::string &path,
              const std::string &sha256, const std::string &attachment,
              Json &metadata) {
  std::unique_ptr<binary_tools::Backend> session;
  const auto bind = [&] {
    auto response = session->query("metadata", Json::object(), std::nullopt);
    if (response.value("status", "") != "ok")
      throw Error(session->attached() ? "workbench_unavailable" : "load_failed",
                  "Could not read the input's metadata");
    metadata = std::move(response.at("payload"));
    if (metadata.value("sha256", "") != sha256)
      throw Error("stale_project", "ND opened a different binary identity");
  };

  if (!attachment.empty()) {
    session =
        std::make_unique<binary_tools::AttachBackend>(std::filesystem::path(
            std::u8string(attachment.begin(), attachment.end())));
    bind();
    // An attached native image is never authority to probe a local file.
    if (!member(metadata, "document").is_string())
      return session;
  }
  const std::filesystem::path file(std::u8string(path.begin(), path.end()));
  const auto suffix = extension(file);
  const auto kind = identify(file, suffix);
  const bool readable =
      kind != Kind::None && scriptAvailable(script::operation(kind));
  if (session) {
    if (!readable ||
        metadata["document"] != std::string(script::languageKey(kind)))
      throw Error("stale_project", "Cannot read the bound workbench document");
  } else {
    // A managed PE may load as an x86 image containing only a CLR bootstrap.
    // Use the same reader as the workbench, not that unrelated native stub.
    if (readable)
      session = std::make_unique<binary_tools::FileBackend>(
          engine, file, "Expected a readable local document");
    else
      session = binary_tools::openInput(engine, path);
    bind();
    if (!readable)
      return session;
  }
  auto document = std::make_unique<DocumentBackend>(
      std::move(session), engine, kind, path, sha256,
      kind == Kind::Java && suffix == "jar");
  document->describe(metadata);
  return document;
}

} // namespace neverd::worker

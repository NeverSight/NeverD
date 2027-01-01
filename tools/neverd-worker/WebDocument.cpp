//===- WebDocument.cpp - A single local Web source document --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Keep the original source even without an optional parser. Navigation
/// entries are byte slices named by the offline engine, not generated code.
///
//===----------------------------------------------------------------------===//

#include "WebDocument.h"

#include "DocumentLines.h"
#include "EngineSymbols.h"
#include "WebEngine.h"
#include "common/ScriptInput.h"
#include "common/web/ResourceLimits.h"

#include "neverd/sdk/NeverDCAPISession.h"
#include "neverd/support/ByteScan.h"
#include "neverd/support/FilePath.h"
#include "neverd/web/Limits.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace neverd::worker {
namespace {
void checkCancelled(const std::function<bool()> &cancelled) {
  if (cancelled && cancelled())
    throw Error("cancelled", "Web document reading cancelled");
}

// Check the opened file rather than checking a path and following it later.
// As with a Web import, never follow a link or wait for a pipe to open.
std::string readDocument(const std::filesystem::path &path) {
#ifdef _WIN32
  if (path.root_name().native().starts_with(L"\\\\"))
    throw Error("invalid_path", "Select a local Web document");
  const auto handle =
      CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                  OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (handle == INVALID_HANDLE_VALUE)
    throw Error("read_failed", "Cannot open the Web document");
  const std::unique_ptr<void, decltype(&CloseHandle)> file(handle, CloseHandle);
  BY_HANDLE_FILE_INFORMATION info{};
  if (GetFileType(handle) != FILE_TYPE_DISK ||
      !GetFileInformationByHandle(handle, &info) ||
      (info.dwFileAttributes &
       (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
      info.nNumberOfLinks != 1)
    throw Error("invalid_path", "Select a regular Web document, not a link");
  const auto size =
      (std::uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  const auto read = [handle](char *out, std::size_t count) {
    DWORD got = 0;
    if (!ReadFile(handle, out, static_cast<DWORD>(count), &got, nullptr))
      throw Error("read_failed", "Cannot read the Web document");
    return got;
  };
#else
  const int fd =
      ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0)
    throw Error("read_failed",
                "Cannot open the Web document without following links");
  struct Descriptor {
    int FD;
    ~Descriptor() { ::close(FD); }
  } file{fd};
  struct stat info{};
  if (::fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_nlink != 1 ||
      info.st_size < 0)
    throw Error("invalid_path", "Select a regular Web document, not a link");
  const auto size = static_cast<std::uint64_t>(info.st_size);
  const auto read = [fd](char *out, std::size_t count) {
    ssize_t got;
    do {
      got = ::read(fd, out, count);
    } while (got < 0 && errno == EINTR);
    if (got < 0)
      throw Error("read_failed", "Cannot read the Web document");
    return static_cast<std::size_t>(got);
  };
#endif
  if (size > web::MaxJavaScriptBytes)
    throw Error("budget_exceeded",
                "Web document exceeds the source byte limit");
  std::string text(size + 1, '\0');
  std::size_t used = 0;
  while (used < text.size()) {
    const auto count = read(text.data() + used, text.size() - used);
    if (!count)
      break;
    used += count;
  }
  if (used != size)
    throw Error("input_changed", "The Web document changed; reopen it");
  text.resize(used);
  if (std::any_of(text.begin(), text.end(), [](unsigned char c) {
        return strings::detail::isNulOrControl(c) && c != '\f';
      }))
    throw Error("unsupported_encoding",
                "The Web document contains binary data");
  // The transport may replace invalid bytes. Require strict UTF-8 before
  // attaching the original byte offsets and digest to the displayed text.
  try {
    (void)Json(text).dump();
  } catch (const Json::type_error &) {
    throw Error("unsupported_encoding", "The Web document is not valid UTF-8");
  }
  return text;
}

std::string digest(const std::string &text) {
  static const auto hash =
      engineSymbol<decltype(&neverd_sha256_hex)>("neverd_sha256_hex");
  if (!hash)
    throw Error("unsupported", "This engine cannot identify a Web document");
  const std::unique_ptr<const char, decltype(&neverd_free_string)> result(
      hash(reinterpret_cast<const unsigned char *>(text.data()), text.size()),
      neverd_free_string);
  if (!result || std::string_view(result.get()).size() != 64)
    throw Error("unsupported", "This engine did not return a SHA-256 digest");
  return result.get();
}

Json section(std::size_t id, std::string name, std::size_t offset,
             std::string source, std::size_t line = 1) {
  return {{"id", id},
          {"name", std::move(name)},
          {"status", "extracted_source"},
          {"original_line", line},
          {"offset", offset},
          {"end_offset", offset + source.size()},
          {"source", std::move(source)},
          {"instructions", Json::array()},
          {"diagnostics", Json::array()}};
}

std::size_t bytePosition(const Json &item, const char *key) {
  const auto &value = item.at(key).get_ref<const std::string &>();
  const auto *end = value.data() + value.size();
  std::size_t offset{};
  const auto parsed = std::from_chars(value.data(), end, offset);
  if (parsed.ec != std::errc{} || parsed.ptr != end)
    throw Error("invalid_backend_response", "Invalid Web source position");
  return offset;
}

// Import only the selected file into a private session. Relative references
// have no directory inventory. No request resolves or executes any of them.
void locateSections(const std::filesystem::path &path, const std::string &text,
                    const std::string &sourceType, Json &report,
                    const std::function<bool()> &cancelled) {
  WebEngine web;
  const Json options{{"schema_version", 1},
                     {"max_entries", 1},
                     {"max_input_bytes", ::neverd::web::MaxJavaScriptBytes},
                     {"max_member_bytes", ::neverd::web::MaxJavaScriptBytes}};
  const auto preview =
      web.execute("web_import_preview", {{"schema_version", 1},
                                         {"path", pathToUTF8(path)},
                                         {"options", options}});
  checkCancelled(cancelled);
  web.execute(
      "web_import_commit",
      {{"schema_version", 1}, {"preview_token", preview.at("preview_token")}});
  const Json snapshot{{"schema_version", 1}, {"revision", web.revision()}};
  const auto artifacts = web.execute("web_artifacts", snapshot);
  const auto &items = artifacts.at("items");
  if (items.size() != 1 ||
      items.front().at("blob_sha256") != report.at("input_sha256"))
    throw Error("input_changed", "The Web document changed; reopen it");
  const bool html = sourceType == "html";
  auto request = snapshot;
  request["artifact_id"] = items.front().at("artifact_id");
  if (!html)
    request["source_type"] = sourceType;
  checkCancelled(cancelled);
  auto summary =
      web.execute(html ? "web_html_analyze" : "web_source_analyze", request);
  auto &evidence = report["evidence"];
  // An ordinary .js file can use either grammar. Only a syntax rejection
  // warrants another parse. Keep explicit .mjs/.cjs and all budget failures
  // authoritative. Both parses use the very same imported bytes.
  if (sourceType == "script" &&
      summary.at("parse_status") == "invalid_syntax") {
    checkCancelled(cancelled);
    request["source_type"] = "module";
    auto module = web.execute("web_source_analyze", request);
    if (module.at("parse_status") == "parsed") {
      summary = std::move(module);
      evidence["source_type"] = "module";
    }
  }
  evidence["analysis_status"] =
      summary.at(html ? "analysis_status" : "parse_status");
  if (html ? summary.at("analysis_status") != "partial"
           : summary.at("parse_status") != "parsed")
    return;

  auto page = snapshot;
  if (html) {
    page["html_id"] = summary.at("html_id");
    page["record_kind"] = "scripts";
  } else {
    page["source_id"] = summary.at("source_id");
  }
  page["limit"] = limits::web_tool::kMaxSessionPageRows;
  evidence["navigation"] =
      html ? "inline_script_candidates" : "top_level_declarations";
  auto &functions = report["functions"];
  std::string program, wrapper, variables;
  std::size_t previous = 0, line = 1, cursor = 0;
  for (;;) {
    checkCancelled(cancelled);
    const auto result =
        web.execute(html ? "web_html_records" : "web_source_nodes", page);
    for (const auto &item : result.at("items")) {
      std::size_t begin, end;
      std::string label;
      if (html) {
        if (item.at("body_status") != "raw_inline_source_candidate" ||
            !item.at("inline_artifact_id").is_string())
          continue;
        begin = bytePosition(item, "body_byte_offset");
        end = begin + bytePosition(item, "body_byte_length");
      } else {
        const auto &kind = item.at("kind");
        if (kind == "Program")
          program = item.at("node_id").get<std::string>();
        const auto &parent = item.at("parent_id");
        if (parent == program && (kind == "ExportNamedDeclaration" ||
                                  kind == "ExportDefaultDeclaration"))
          wrapper = item.at("node_id").get<std::string>();
        const bool top =
            parent == program || (!wrapper.empty() && parent == wrapper);
        if (kind == "VariableDeclaration" && top)
          variables = item.at("node_id").get<std::string>();
        // The parser identifies direct function bindings. A parameter of
        // an anonymous default export is not the name of that function.
        const bool named = item.contains("callable_identifier");
        if (!(kind == "FunctionDeclaration" && top) &&
            !(kind == "VariableDeclarator" && named && !variables.empty() &&
              parent == variables))
          continue;
        begin = bytePosition(item, "start_byte");
        end = bytePosition(item, "end_byte");
        if (named) {
          const auto &span = item.at("callable_identifier");
          const auto first = bytePosition(span, "start_byte");
          const auto last = bytePosition(span, "end_byte");
          if (first < begin || first >= last || last > end ||
              last > text.size())
            throw Error("invalid_backend_response",
                        "Invalid Web identifier range");
          if (last - first <= limits::web_tool::kWebLabelBytes)
            label = text.substr(first, last - first);
        }
      }
      if (begin < previous || end < begin || end > text.size())
        throw Error("invalid_backend_response", "Invalid Web source range");
      if (begin == end)
        continue;
      // One page of non-overlapping excerpts bounds the additional report
      // size by the original bytes plus a page of headings.
      if (functions.size() > limits::web_tool::kMaxSessionPageRows) {
        evidence["navigation_truncated"] = true;
        return;
      }
      previous = end;
      while (cursor < begin)
        line += endsDocumentLine(text, cursor++, true);
      if (label.empty())
        label =
            html ? "<script> " + std::to_string(functions.size()) : "function";
      functions.push_back(section(functions.size(), std::move(label), begin,
                                  text.substr(begin, end - begin), line));
    }
    if (result.at("page_complete") == true)
      break;
    page["offset"] = result.at("next_offset");
  }
}
} // namespace

Json webDocument(const std::filesystem::path &path,
                 const std::function<bool()> &cancelled) {
  checkCancelled(cancelled);
  auto extension = pathToUTF8(path.extension());
  if (extension.starts_with('.'))
    extension.erase(0, 1);
  for (auto &c : extension)
    if (c >= 'A' && c <= 'Z')
      c += 'a' - 'A';
  const std::string dialect(script::webSourceDialect(extension));
  if (dialect.empty())
    throw Error("unsupported", "Unsupported Web document extension");
  std::string sourceType;
  if (dialect == "JavaScript")
    sourceType = extension == "mjs"   ? "module"
                 : extension == "cjs" ? "commonjs"
                                      : "script";
  else if (dialect == "HTML")
    sourceType = "html";
  const auto text = readDocument(path);
  std::size_t lines = 1;
  for (std::size_t i = 0; i < text.size(); ++i)
    if (endsDocumentLine(text, i, true) &&
        ++lines > limits::web_tool::kWebDocumentLines)
      throw Error("budget_exceeded",
                  "Web document exceeds the source line limit");
  checkCancelled(cancelled);
  Json report{{"schema", "language-recovery-v1"},
              {"language", "Web"},
              {"profile", "auto"},
              {"input_bytes", text.size()},
              {"input_sha256", digest(text)},
              {"status", "extracted_source"},
              {"root", 0},
              {"functions", Json::array()},
              {"diagnostics", Json::array()},
              {"evidence",
               {{"dialect", dialect},
                {"identification", "source extension and UTF-8 text"},
                {"navigation", "source_only"},
                {"producer_revision", nullptr}}}};
  report["functions"].push_back(section(0, dialect, 0, text));
  if (!sourceType.empty()) {
    report["evidence"]["source_type"] = sourceType;
    try {
      locateSections(path, text, sourceType, report, cancelled);
    } catch (const Error &error) {
      if (error.code != "capability_unavailable")
        throw;
      report["evidence"]["analysis_status"] = "capability_unavailable";
    }
  }
  checkCancelled(cancelled);
  return report;
}
} // namespace neverd::worker

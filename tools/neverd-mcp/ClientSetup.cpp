//===- ClientSetup.cpp - Registering neverd-mcp with MCP clients ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ClientSetup.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <system_error>

namespace neverd::binmcp {
namespace {

using Ordered = nlohmann::ordered_json;

struct ClientName {
  SetupClient Client;
  const char *Name;
  const char *Title;
};

constexpr ClientName Clients[] = {
    {SetupClient::ClaudeDesktop, "claude-desktop", "Claude Desktop"},
    {SetupClient::ClaudeCode, "claude-code", "Claude Code"},
    {SetupClient::Cursor, "cursor", "Cursor"},
    {SetupClient::Windsurf, "windsurf", "Windsurf"},
    {SetupClient::VSCode, "vscode", "VS Code"},
    {SetupClient::Codex, "codex", "Codex"},
};

std::filesystem::path environmentPath(const char *Name) {
#ifdef _WIN32
  std::wstring Wide(Name, Name + std::char_traits<char>::length(Name));
  if (const wchar_t *Value = _wgetenv(Wide.c_str()); Value && *Value)
    return std::filesystem::path(Value);
#else
  if (const char *Value = std::getenv(Name); Value && *Value)
    return std::filesystem::path(Value);
#endif
  return {};
}

std::string_view trimmed(std::string_view Text) {
  const auto Begin = Text.find_first_not_of(" \t\r\n");
  if (Begin == std::string_view::npos)
    return {};
  return Text.substr(Begin, Text.find_last_not_of(" \t\r\n") - Begin + 1);
}

/// \p Text as a TOML basic string.
std::string tomlString(std::string_view Text) {
  std::string Out = "\"";
  for (const unsigned char Ch : Text) {
    switch (Ch) {
    case '"':
      Out += "\\\"";
      break;
    case '\\':
      Out += "\\\\";
      break;
    case '\b':
      Out += "\\b";
      break;
    case '\t':
      Out += "\\t";
      break;
    case '\n':
      Out += "\\n";
      break;
    case '\f':
      Out += "\\f";
      break;
    case '\r':
      Out += "\\r";
      break;
    default:
      if (Ch < 0x20 || Ch == 0x7F) {
        char Escape[8];
        std::snprintf(Escape, sizeof(Escape), "\\u%04X", Ch);
        Out += Escape;
      } else {
        Out += static_cast<char>(Ch);
      }
    }
  }
  return Out + "\"";
}

/// The JSON configuration: \p Existing with \p Name's entry added under the
/// key the client lists its servers under, or replaced there.
std::string jsonConfig(SetupClient Client, std::string_view Existing,
                       const std::string &Name, const std::string &Command,
                       const std::vector<std::string> &Arguments) {
  Ordered Root = Ordered::object();
  if (!trimmed(Existing).empty()) {
    Root = Ordered::parse(Existing, nullptr, /*allow_exceptions=*/false,
                          /*ignore_comments=*/false);
    if (Root.is_discarded()) {
      if (!Ordered::parse(Existing, nullptr, false, true).is_discarded())
        throw std::runtime_error(
            "it holds comments, which rewriting it would drop");
      throw std::runtime_error("it does not hold JSON");
    }
    if (!Root.is_object())
      throw std::runtime_error("it does not hold a JSON object");
  }
  const char *Key = Client == SetupClient::VSCode ? "servers" : "mcpServers";
  Ordered &Servers = Root[Key];
  if (Servers.is_null())
    Servers = Ordered::object();
  if (!Servers.is_object())
    throw std::runtime_error(std::string("its \"") + Key +
                             "\" is not an object");
  Ordered Entry = Ordered::object();
  if (Client == SetupClient::VSCode || Client == SetupClient::ClaudeCode)
    Entry["type"] = "stdio";
  Entry["command"] = Command;
  Entry["args"] = Arguments;
  Servers[Name] = std::move(Entry);
  return Root.dump(2) + "\n";
}

/// The key a TOML line assigns, before `=` or the first dot of a dotted
/// key, unquoted; empty for a line that assigns none.
std::string tomlKey(std::string_view Line) {
  Line = trimmed(Line);
  if (Line.empty() || Line.front() == '#' || Line.front() == '[')
    return {};
  const auto Equals = Line.find('=');
  if (Equals == std::string_view::npos)
    return {};
  std::string_view Key = trimmed(Line.substr(0, Equals));
  if (!Key.empty() && (Key.front() == '"' || Key.front() == '\'')) {
    const auto Close = Key.find(Key.front(), 1);
    return Close == std::string_view::npos
               ? std::string()
               : std::string(Key.substr(1, Close - 1));
  }
  return std::string(trimmed(Key.substr(0, Key.find('.'))));
}

/// The full dotted key a TOML line assigns, without spaces.
std::string tomlDottedKey(std::string_view Line) {
  Line = trimmed(Line);
  const auto Equals = Line.find('=');
  if (Line.empty() || Line.front() == '#' || Line.front() == '[' ||
      Equals == std::string_view::npos)
    return {};
  std::string Key;
  for (const char Ch : Line.substr(0, Equals))
    if (Ch != ' ' && Ch != '\t')
      Key += Ch;
  return Key;
}

/// The table a TOML header line opens, without brackets or spaces; none for
/// a line that opens none.
std::optional<std::string> tomlTable(std::string_view Line) {
  Line = trimmed(Line);
  if (Line.size() < 2 || Line.front() != '[')
    return std::nullopt;
  // A comment may follow the header.
  const auto Close = Line.rfind(']', Line.find('#'));
  if (Close == std::string_view::npos)
    return std::nullopt;
  std::string Table;
  for (const char Ch : Line.substr(0, Close + 1))
    if (Ch != ' ' && Ch != '\t' && Ch != '[' && Ch != ']')
      Table += Ch;
  return Table;
}

/// The Codex configuration: \p Existing with the `[mcp_servers.NAME]` table
/// added, or its command and arguments replaced and its other keys kept.
std::string tomlConfig(std::string_view Existing, const std::string &Name,
                       const std::string &Command,
                       const std::vector<std::string> &Arguments) {
  const std::string Newline =
      Existing.find("\r\n") != std::string_view::npos ? "\r\n" : "\n";
  std::vector<std::string> Lines;
  for (std::string_view Rest = Existing; !Rest.empty();) {
    const auto End = Rest.find('\n');
    std::string Line(Rest.substr(0, End));
    if (!Line.empty() && Line.back() == '\r')
      Line.pop_back();
    Lines.push_back(std::move(Line));
    Rest = End == std::string_view::npos ? std::string_view()
                                         : Rest.substr(End + 1);
  }
  const std::string Table = "mcp_servers." + Name;
  std::string ArgumentsLine = "args = [";
  for (std::size_t I = 0; I < Arguments.size(); ++I)
    ArgumentsLine += (I ? ", " : "") + tomlString(Arguments[I]);
  ArgumentsLine += "]";
  const std::string CommandLine = "command = " + tomlString(Command);

  std::optional<std::size_t> Begin, End;
  std::string Current;
  for (std::size_t I = 0; I < Lines.size(); ++I) {
    if (const auto Opened = tomlTable(Lines[I])) {
      if (Begin && !End)
        End = I;
      Current = *Opened;
      if (Current == Table) {
        if (Begin)
          throw std::runtime_error("it opens [" + Table + "] twice");
        Begin = I;
      } else if (Current == "mcp_servers.\"" + Name + "\"" ||
                 Current == "mcp_servers.'" + Name + "'") {
        throw std::runtime_error("it names the server " + Name +
                                 " in a quoted key");
      }
      continue;
    }
    // The server defined in another form: under [mcp_servers], as a dotted
    // key at the root, or within an inline table.
    const std::string Dotted = tomlDottedKey(Lines[I]);
    if ((Current == "mcp_servers" && tomlKey(Lines[I]) == Name) ||
        (Current.empty() &&
         (Dotted == Table || Dotted.rfind(Table + ".", 0) == 0)) ||
        (Current.empty() && Dotted == "mcp_servers" &&
         Lines[I].find(Name) != std::string::npos))
      throw std::runtime_error("it defines the server " + Name +
                               " in a form this does not rewrite");
  }
  if (Begin && !End)
    End = Lines.size();

  std::string Out;
  if (!Begin) {
    for (const std::string &Line : Lines)
      Out += Line + Newline;
    while (Out.size() >= 2 * Newline.size() &&
           Out.compare(Out.size() - 2 * Newline.size(), 2 * Newline.size(),
                       Newline + Newline) == 0)
      Out.resize(Out.size() - Newline.size());
    if (!Out.empty())
      Out += Newline;
    return Out + "[" + Table + "]" + Newline + CommandLine + Newline +
           ArgumentsLine + Newline;
  }
  for (std::size_t I = 0; I < Lines.size(); ++I) {
    if (I == *Begin) {
      Out +=
          Lines[I] + Newline + CommandLine + Newline + ArgumentsLine + Newline;
      continue;
    }
    if (I > *Begin && I < *End) {
      const std::string Key = tomlKey(Lines[I]);
      if (Key == "command")
        continue;
      if (Key == "args") {
        const std::string_view Value =
            trimmed(std::string_view(Lines[I]).substr(Lines[I].find('=') + 1));
        if (Value.empty() || Value.front() != '[' || Value.back() != ']')
          throw std::runtime_error("its [" + Table +
                                   "] spreads args over several lines");
        continue;
      }
    }
    Out += Lines[I] + Newline;
  }
  return Out;
}

} // namespace

std::optional<SetupClient> setupClientNamed(std::string_view Name) {
  for (const ClientName &Each : Clients)
    if (Name == Each.Name)
      return Each.Client;
  return std::nullopt;
}

std::string setupClientNames() {
  std::string Names;
  for (const ClientName &Each : Clients)
    Names += (Names.empty() ? "" : ", ") + std::string(Each.Name);
  return Names;
}

std::string_view setupClientTitle(SetupClient Client) {
  for (const ClientName &Each : Clients)
    if (Each.Client == Client)
      return Each.Title;
  return "the client";
}

SetupEnvironment SetupEnvironment::current() {
  SetupEnvironment Environment;
#if defined(_WIN32)
  Environment.OS = System::Windows;
  Environment.Home = environmentPath("USERPROFILE");
  Environment.Config = environmentPath("APPDATA");
#else
#if defined(__APPLE__)
  Environment.OS = System::MacOS;
#endif
  Environment.Home = environmentPath("HOME");
  Environment.Config = environmentPath("XDG_CONFIG_HOME");
  if (Environment.Config.empty() && !Environment.Home.empty())
    Environment.Config = Environment.Home / ".config";
#endif
  Environment.CodexHome = environmentPath("CODEX_HOME");
  std::error_code Failure;
  Environment.Current = std::filesystem::current_path(Failure);
  return Environment;
}

std::filesystem::path setupConfigPath(SetupClient Client,
                                      const SetupEnvironment &Environment) {
  using System = SetupEnvironment::System;
  const auto Required = [](const std::filesystem::path &Folder,
                           const char *What) {
    if (Folder.empty())
      throw std::runtime_error(std::string("the ") + What + " is not known");
    return Folder;
  };
  // The folder application settings live in: Application Support on macOS,
  // the roaming application data on Windows, the configuration folder else.
  const auto Settings = [&]() {
    return Environment.OS == System::MacOS
               ? Required(Environment.Home, "home folder") / "Library" /
                     "Application Support"
               : Required(Environment.Config, "configuration folder");
  };
  switch (Client) {
  case SetupClient::ClaudeDesktop:
    return Settings() / "Claude" / "claude_desktop_config.json";
  case SetupClient::ClaudeCode:
    return Required(Environment.Current, "current folder") / ".mcp.json";
  case SetupClient::Cursor:
    return Required(Environment.Home, "home folder") / ".cursor" / "mcp.json";
  case SetupClient::Windsurf:
    return Required(Environment.Home, "home folder") / ".codeium" / "windsurf" /
           "mcp_config.json";
  case SetupClient::VSCode:
    return Settings() / "Code" / "User" / "mcp.json";
  case SetupClient::Codex:
    return (Environment.CodexHome.empty()
                ? Required(Environment.Home, "home folder") / ".codex"
                : Environment.CodexHome) /
           "config.toml";
  }
  throw std::runtime_error("unknown client");
}

bool validSetupName(std::string_view Name) {
  if (Name.empty())
    return false;
  for (const char Ch : Name)
    if (!((Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') ||
          (Ch >= '0' && Ch <= '9') || Ch == '-' || Ch == '_'))
      return false;
  return true;
}

std::string setupConfigText(SetupClient Client, std::string_view Existing,
                            const std::string &Name, const std::string &Command,
                            const std::vector<std::string> &Arguments) {
  if (!validSetupName(Name))
    throw std::runtime_error("the server name " + Name +
                             " holds characters other than letters, digits, "
                             "- and _");
  if (Client == SetupClient::Codex)
    return tomlConfig(Existing, Name, Command, Arguments);
  return jsonConfig(Client, Existing, Name, Command, Arguments);
}

std::string setupEntryText(SetupClient Client, const std::string &Name,
                           const std::string &Command,
                           const std::vector<std::string> &Arguments) {
  if (Client == SetupClient::Codex)
    return tomlConfig("", Name, Command, Arguments);
  Ordered Servers = Ordered::object();
  Servers[Client == SetupClient::VSCode ? "servers" : "mcpServers"] =
      Ordered::parse(jsonConfig(Client, "", Name, Command, Arguments)).front();
  return Servers.dump(2) + "\n";
}

std::optional<std::filesystem::path>
writeSetupConfig(const std::filesystem::path &Path, const std::string &Text) {
  if (Path.has_parent_path())
    std::filesystem::create_directories(Path.parent_path());
  std::optional<std::filesystem::path> Backup;
  if (std::filesystem::exists(Path)) {
    std::filesystem::path Copy = Path;
    Copy += ".neverd-backup";
    for (unsigned Number = 1; std::filesystem::exists(Copy); ++Number) {
      Copy = Path;
      Copy += ".neverd-backup-" + std::to_string(Number);
    }
    std::filesystem::copy_file(Path, Copy);
    Backup = Copy;
  }
  std::filesystem::path Temporary = Path;
  Temporary += ".neverd-new";
  {
    std::ofstream Out(Temporary, std::ios::binary | std::ios::trunc);
    Out << Text;
    Out.close();
    if (!Out)
      throw std::runtime_error("cannot write " + Temporary.string());
  }
  std::filesystem::rename(Temporary, Path);
  return Backup;
}

} // namespace neverd::binmcp

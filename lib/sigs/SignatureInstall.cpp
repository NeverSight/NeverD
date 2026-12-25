//===- SignatureInstall.cpp - Locate and install signature trees ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/sigs/SignatureInstall.h"

#include "neverd/support/FilePath.h"

#include <cstdlib>
#include <optional>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace neverd::sigs {
namespace {

std::filesystem::path envPath(const char *Name) {
  const char *Value = std::getenv(Name);
  if (!Value || !*Value)
    return {};
  return std::filesystem::u8path(Value);
}

std::filesystem::path homeDirectory() {
#ifdef _WIN32
  if (auto Home = envPath("USERPROFILE"); !Home.empty())
    return Home;
#endif
  return envPath("HOME");
}

bool usableFallback(const std::filesystem::path &Path) {
  return signatureDirectoryPresent(Path) && signatureTreeLooksValid(Path);
}

std::string strip(std::string_view Text) {
  while (!Text.empty() && (Text.front() == ' ' || Text.front() == '\t'))
    Text.remove_prefix(1);
  while (!Text.empty() &&
         (Text.back() == ' ' || Text.back() == '\t' || Text.back() == '\r'))
    Text.remove_suffix(1);
  return std::string(Text);
}

bool hexDigest(std::string_view Text) {
  if (Text.size() != 64)
    return false;
  for (char C : Text) {
    const bool Digit = C >= '0' && C <= '9';
    const bool Lower = C >= 'a' && C <= 'f';
    const bool Upper = C >= 'A' && C <= 'F';
    if (!Digit && !Lower && !Upper)
      return false;
  }
  return true;
}

std::string lowerHex(std::string Text) {
  for (char &C : Text)
    if (C >= 'A' && C <= 'F')
      C = static_cast<char>(C - 'A' + 'a');
  return Text;
}

std::filesystem::path findExtractedTree(const std::filesystem::path &Root) {
  if (signatureTreeLooksValid(Root))
    return Root;
  const auto Nested = Root / "signature";
  if (signatureTreeLooksValid(Nested))
    return Nested;
  return {};
}

void removeTree(const std::filesystem::path &Path) {
  std::error_code EC;
  std::filesystem::remove_all(Path, EC);
}

bool envSet(const char *Name) {
  const char *Value = std::getenv(Name);
  return Value && *Value;
}

bool endsWith(std::string_view Text, std::string_view Suffix) {
  return Text.size() >= Suffix.size() &&
         Text.substr(Text.size() - Suffix.size()) == Suffix;
}

/// Minimal JSON DOM for the GitHub Releases listing. SignatureInstall is
/// compiled into the standalone workbench, which does not link LLVM.
struct JSONValue {
  enum class Kind { Null, Bool, Number, String, Array, Object };
  Kind Type = Kind::Null;
  bool Flag = false;
  std::string Text;
  std::vector<JSONValue> Items;
  std::vector<std::pair<std::string, JSONValue>> Fields;
};

class JSONParser {
public:
  explicit JSONParser(std::string_view Input) : Input(Input) {}

  std::optional<JSONValue> parse() {
    skip();
    auto Value = parseValue();
    skip();
    if (!Value || Pos != Input.size())
      return std::nullopt;
    return Value;
  }

private:
  static constexpr int MaxDepth = 64;

  void skip() {
    while (Pos < Input.size()) {
      const char C = Input[Pos];
      if (C != ' ' && C != '\t' && C != '\n' && C != '\r')
        break;
      ++Pos;
    }
  }

  bool consume(char Expected) {
    skip();
    if (Pos >= Input.size() || Input[Pos] != Expected)
      return false;
    ++Pos;
    return true;
  }

  std::optional<JSONValue> parseValue() {
    skip();
    if (Pos >= Input.size() || Depth > MaxDepth)
      return std::nullopt;
    const char C = Input[Pos];
    if (C == 'n')
      return parseLiteral("null", JSONValue::Kind::Null);
    if (C == 't') {
      auto Value = parseLiteral("true", JSONValue::Kind::Bool);
      if (Value)
        Value->Flag = true;
      return Value;
    }
    if (C == 'f')
      return parseLiteral("false", JSONValue::Kind::Bool);
    if (C == '"')
      return parseStringValue();
    if (C == '[')
      return parseArray();
    if (C == '{')
      return parseObject();
    if (C == '-' || (C >= '0' && C <= '9'))
      return parseNumber();
    return std::nullopt;
  }

  std::optional<JSONValue> parseLiteral(std::string_view Literal,
                                        JSONValue::Kind Type) {
    if (Input.substr(Pos, Literal.size()) != Literal)
      return std::nullopt;
    Pos += Literal.size();
    JSONValue Value;
    Value.Type = Type;
    return Value;
  }

  std::optional<std::string> parseString() {
    if (Pos >= Input.size() || Input[Pos] != '"')
      return std::nullopt;
    ++Pos;
    std::string Out;
    while (Pos < Input.size()) {
      const unsigned char C = static_cast<unsigned char>(Input[Pos++]);
      if (C == '"')
        return Out;
      if (C < 0x20)
        return std::nullopt;
      if (C != '\\') {
        Out.push_back(static_cast<char>(C));
        continue;
      }
      if (Pos >= Input.size())
        return std::nullopt;
      const char Esc = Input[Pos++];
      switch (Esc) {
      case '"':
      case '\\':
      case '/':
        Out.push_back(Esc);
        break;
      case 'b':
        Out.push_back('\b');
        break;
      case 'f':
        Out.push_back('\f');
        break;
      case 'n':
        Out.push_back('\n');
        break;
      case 'r':
        Out.push_back('\r');
        break;
      case 't':
        Out.push_back('\t');
        break;
      case 'u': {
        auto readHex4 = [&](unsigned &OutCode) {
          if (Pos + 4 > Input.size())
            return false;
          OutCode = 0;
          for (int I = 0; I < 4; ++I) {
            const char H = Input[Pos++];
            OutCode <<= 4;
            if (H >= '0' && H <= '9')
              OutCode |= static_cast<unsigned>(H - '0');
            else if (H >= 'a' && H <= 'f')
              OutCode |= static_cast<unsigned>(H - 'a' + 10);
            else if (H >= 'A' && H <= 'F')
              OutCode |= static_cast<unsigned>(H - 'A' + 10);
            else
              return false;
          }
          return true;
        };
        unsigned Code = 0;
        if (!readHex4(Code))
          return std::nullopt;
        if (Code >= 0xD800 && Code <= 0xDBFF) {
          if (Pos + 6 > Input.size() || Input[Pos] != '\\' ||
              Input[Pos + 1] != 'u')
            return std::nullopt;
          Pos += 2;
          unsigned Low = 0;
          if (!readHex4(Low) || Low < 0xDC00 || Low > 0xDFFF)
            return std::nullopt;
          Code = 0x10000 + (((Code - 0xD800) << 10) | (Low - 0xDC00));
        } else if (Code >= 0xDC00 && Code <= 0xDFFF) {
          return std::nullopt;
        }
        if (Code < 0x80) {
          Out.push_back(static_cast<char>(Code));
        } else if (Code < 0x800) {
          Out.push_back(static_cast<char>(0xC0 | (Code >> 6)));
          Out.push_back(static_cast<char>(0x80 | (Code & 0x3F)));
        } else if (Code < 0x10000) {
          Out.push_back(static_cast<char>(0xE0 | (Code >> 12)));
          Out.push_back(static_cast<char>(0x80 | ((Code >> 6) & 0x3F)));
          Out.push_back(static_cast<char>(0x80 | (Code & 0x3F)));
        } else {
          Out.push_back(static_cast<char>(0xF0 | (Code >> 18)));
          Out.push_back(static_cast<char>(0x80 | ((Code >> 12) & 0x3F)));
          Out.push_back(static_cast<char>(0x80 | ((Code >> 6) & 0x3F)));
          Out.push_back(static_cast<char>(0x80 | (Code & 0x3F)));
        }
        break;
      }
      default:
        return std::nullopt;
      }
    }
    return std::nullopt;
  }

  std::optional<JSONValue> parseStringValue() {
    auto Text = parseString();
    if (!Text)
      return std::nullopt;
    JSONValue Value;
    Value.Type = JSONValue::Kind::String;
    Value.Text = std::move(*Text);
    return Value;
  }

  std::optional<JSONValue> parseNumber() {
    const size_t Start = Pos;
    if (Input[Pos] == '-')
      ++Pos;
    if (Pos >= Input.size() || Input[Pos] < '0' || Input[Pos] > '9')
      return std::nullopt;
    if (Input[Pos] == '0') {
      ++Pos;
    } else {
      while (Pos < Input.size() && Input[Pos] >= '0' && Input[Pos] <= '9')
        ++Pos;
    }
    if (Pos < Input.size() && Input[Pos] == '.') {
      ++Pos;
      if (Pos >= Input.size() || Input[Pos] < '0' || Input[Pos] > '9')
        return std::nullopt;
      while (Pos < Input.size() && Input[Pos] >= '0' && Input[Pos] <= '9')
        ++Pos;
    }
    if (Pos < Input.size() && (Input[Pos] == 'e' || Input[Pos] == 'E')) {
      ++Pos;
      if (Pos < Input.size() && (Input[Pos] == '+' || Input[Pos] == '-'))
        ++Pos;
      if (Pos >= Input.size() || Input[Pos] < '0' || Input[Pos] > '9')
        return std::nullopt;
      while (Pos < Input.size() && Input[Pos] >= '0' && Input[Pos] <= '9')
        ++Pos;
    }
    JSONValue Value;
    Value.Type = JSONValue::Kind::Number;
    Value.Text = std::string(Input.substr(Start, Pos - Start));
    return Value;
  }

  std::optional<JSONValue> parseArray() {
    ++Pos;
    ++Depth;
    JSONValue Value;
    Value.Type = JSONValue::Kind::Array;
    skip();
    if (consume(']')) {
      --Depth;
      return Value;
    }
    while (true) {
      auto Item = parseValue();
      if (!Item) {
        --Depth;
        return std::nullopt;
      }
      Value.Items.push_back(std::move(*Item));
      skip();
      if (consume(']')) {
        --Depth;
        return Value;
      }
      if (!consume(',')) {
        --Depth;
        return std::nullopt;
      }
    }
  }

  std::optional<JSONValue> parseObject() {
    ++Pos;
    ++Depth;
    JSONValue Value;
    Value.Type = JSONValue::Kind::Object;
    skip();
    if (consume('}')) {
      --Depth;
      return Value;
    }
    while (true) {
      skip();
      auto Key = parseString();
      if (!Key || !consume(':')) {
        --Depth;
        return std::nullopt;
      }
      auto Field = parseValue();
      if (!Field) {
        --Depth;
        return std::nullopt;
      }
      Value.Fields.emplace_back(std::move(*Key), std::move(*Field));
      skip();
      if (consume('}')) {
        --Depth;
        return Value;
      }
      if (!consume(',')) {
        --Depth;
        return std::nullopt;
      }
    }
  }

  std::string_view Input;
  size_t Pos = 0;
  int Depth = 0;
};

const JSONValue *field(const JSONValue &Object, std::string_view Key) {
  if (Object.Type != JSONValue::Kind::Object)
    return nullptr;
  for (const auto &Entry : Object.Fields)
    if (Entry.first == Key)
      return &Entry.second;
  return nullptr;
}

std::string stringField(const JSONValue &Object, std::string_view Key) {
  const JSONValue *Value = field(Object, Key);
  if (!Value || Value->Type != JSONValue::Kind::String)
    return {};
  return Value->Text;
}

bool boolField(const JSONValue &Object, std::string_view Key) {
  const JSONValue *Value = field(Object, Key);
  return Value && Value->Type == JSONValue::Kind::Bool && Value->Flag;
}

SignatureDownloadSource pinnedSignatureDownload(std::string_view Version) {
  SignatureDownloadSource Source;
  Source.ArchiveName = signatureArchiveName(Version);
  Source.ArchiveURL = signatureArchiveURL(Version);
  Source.SumsURL = signatureSumsURL(Version);
  return Source;
}

bool runTarExtract(const std::filesystem::path &Archive,
                   const std::filesystem::path &Destination,
                   std::string &Error) {
#ifdef _WIN32
  const std::wstring Tar = L"tar.exe";
  std::wstring Command = L"tar.exe -xJf \"" + Archive.wstring() + L"\" -C \"" +
                         Destination.wstring() + L"\"";
  STARTUPINFOW Start{};
  Start.cb = sizeof(Start);
  PROCESS_INFORMATION Process{};
  std::vector<wchar_t> Mutable(Command.begin(), Command.end());
  Mutable.push_back(0);
  if (!CreateProcessW(nullptr, Mutable.data(), nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW, nullptr, nullptr, &Start, &Process)) {
    Error = "cannot start tar.exe to extract the signature archive";
    return false;
  }
  WaitForSingleObject(Process.hProcess, INFINITE);
  DWORD Code = 1;
  GetExitCodeProcess(Process.hProcess, &Code);
  CloseHandle(Process.hThread);
  CloseHandle(Process.hProcess);
  if (Code != 0) {
    Error = "tar.exe could not extract the signature archive";
    return false;
  }
  return true;
#else
  const std::string ArchiveUTF8 = pathToUTF8(Archive);
  const std::string DestinationUTF8 = pathToUTF8(Destination);
  const char *Tar = "/usr/bin/tar";
  if (!std::filesystem::exists(Tar))
    Tar = "tar";
  char *const Args[] = {const_cast<char *>(Tar),
                        const_cast<char *>("-xJf"),
                        const_cast<char *>(ArchiveUTF8.c_str()),
                        const_cast<char *>("-C"),
                        const_cast<char *>(DestinationUTF8.c_str()),
                        nullptr};
  pid_t Pid = 0;
  if (posix_spawnp(&Pid, Tar, nullptr, nullptr, Args, environ) != 0) {
    Error = "cannot start tar to extract the signature archive";
    return false;
  }
  int Status = 0;
  if (waitpid(Pid, &Status, 0) < 0 || !WIFEXITED(Status) ||
      WEXITSTATUS(Status) != 0) {
    Error = "tar could not extract the signature archive";
    return false;
  }
  return true;
#endif
}

} // namespace

bool signatureDirectoryPresent(const std::filesystem::path &Path) {
  std::error_code EC;
  return std::filesystem::is_directory(Path, EC) && !EC;
}

bool signatureTreeLooksValid(const std::filesystem::path &Path) {
  if (!signatureDirectoryPresent(Path))
    return false;
  for (const char *Name : {"pe", "elf", "macho", "features"})
    if (!signatureDirectoryPresent(Path / Name))
      return false;
  return true;
}

std::filesystem::path userSignatureDirectory() {
#ifdef __APPLE__
  const auto Home = homeDirectory();
  if (Home.empty())
    return {};
  return Home / "Library" / "Application Support" / "NeverD" / "signature";
#elif defined(_WIN32)
  if (auto Local = envPath("LOCALAPPDATA"); !Local.empty())
    return Local / "NeverD" / "signature";
  const auto Home = homeDirectory();
  if (Home.empty())
    return {};
  return Home / "AppData" / "Local" / "NeverD" / "signature";
#else
  if (auto Xdg = envPath("XDG_DATA_HOME"); !Xdg.empty())
    return Xdg / "NeverD" / "signature";
  const auto Home = homeDirectory();
  if (Home.empty())
    return {};
  return Home / ".local" / "share" / "NeverD" / "signature";
#endif
}

std::filesystem::path systemSignatureDirectory() {
#ifdef __APPLE__
  return "/Library/Application Support/NeverD/signature";
#else
  return {};
#endif
}

std::filesystem::path resolveSignatureTree(const SignatureTreeQuery &Query) {
  const auto Relative = Query.ExecutableDir / "signature";
  if (signatureDirectoryPresent(Relative))
    return Relative;
  if (Query.LegacyCliPaths) {
    const auto Beside = Query.ExecutableDir / "signatures";
    if (signatureDirectoryPresent(Beside))
      return Beside;
    const auto Working =
        (Query.WorkingDirectory.empty() ? std::filesystem::current_path()
                                        : Query.WorkingDirectory) /
        "signatures";
    if (signatureDirectoryPresent(Working))
      return Working;
  }
  if (auto Override = envPath("NEVERD_SIGNATURE_DIR"); usableFallback(Override))
    return Override;
  if (auto User = userSignatureDirectory(); usableFallback(User))
    return User;
  if (auto System = systemSignatureDirectory(); usableFallback(System))
    return System;
  return {};
}

std::filesystem::path signatureInstallDirectory() {
  return userSignatureDirectory();
}

std::string signatureReleaseTag(std::string_view Version) {
  if (const char *Tag = std::getenv("NEVERD_SIGNATURE_TAG"); Tag && *Tag)
    return Tag;
  return std::string("v") + std::string(Version);
}

std::string signatureArchiveName(std::string_view Version) {
  std::string Tag = signatureReleaseTag(Version);
  if (!Tag.empty() && Tag.front() == 'v')
    Tag.erase(Tag.begin());
  if (Tag.empty())
    Tag = std::string(Version);
  return "neverd-" + Tag + "-signatures.tar.xz";
}

std::string signatureArchiveURL(std::string_view Version) {
  if (const char *URL = std::getenv("NEVERD_SIGNATURE_URL"); URL && *URL)
    return URL;
  return "https://github.com/NeverSight/NeverD/releases/download/" +
         signatureReleaseTag(Version) + "/" + signatureArchiveName(Version);
}

std::string signatureSumsURL(std::string_view Version) {
  if (const char *URL = std::getenv("NEVERD_SIGNATURE_SUMS_URL"); URL && *URL)
    return URL;
  const auto Archive = signatureArchiveURL(Version);
  const auto Slash = Archive.rfind('/');
  if (Slash == std::string::npos)
    return "SHA256SUMS";
  return Archive.substr(0, Slash + 1) + "SHA256SUMS";
}

bool signatureDownloadNeedsReleaseQuery() {
  return !envSet("NEVERD_SIGNATURE_URL") && !envSet("NEVERD_SIGNATURE_TAG");
}

std::string signatureReleasesAPIURL() {
  if (const char *URL = std::getenv("NEVERD_SIGNATURE_RELEASES_API_URL");
      URL && *URL)
    return URL;
  return "https://api.github.com/repos/NeverSight/NeverD/releases?per_page=20";
}

std::string signatureGitHubUserAgent(std::string_view Version) {
  std::string Agent = "NeverD";
  if (!Version.empty()) {
    Agent += "/";
    Agent += Version;
  }
  return Agent;
}

SignatureDownloadSource signatureAssetsFromReleasesJSON(std::string_view JSON) {
  SignatureDownloadSource Source;
  JSONParser Parser(JSON);
  const auto Root = Parser.parse();
  if (!Root || Root->Type != JSONValue::Kind::Array)
    return Source;
  for (const JSONValue &Release : Root->Items) {
    if (Release.Type != JSONValue::Kind::Object)
      continue;
    if (boolField(Release, "draft"))
      continue;
    const JSONValue *Assets = field(Release, "assets");
    if (!Assets || Assets->Type != JSONValue::Kind::Array)
      continue;
    std::string ArchiveName;
    std::string ArchiveURL;
    std::string SumsURL;
    for (const JSONValue &Asset : Assets->Items) {
      if (Asset.Type != JSONValue::Kind::Object)
        continue;
      const std::string Name = stringField(Asset, "name");
      const std::string URL = stringField(Asset, "browser_download_url");
      if (Name.empty() || URL.empty())
        continue;
      if (ArchiveURL.empty() && endsWith(Name, "-signatures.tar.xz")) {
        ArchiveName = Name;
        ArchiveURL = URL;
      } else if (Name == "SHA256SUMS") {
        SumsURL = URL;
      }
    }
    if (ArchiveURL.empty())
      continue;
    Source.ArchiveName = std::move(ArchiveName);
    Source.ArchiveURL = std::move(ArchiveURL);
    Source.SumsURL = std::move(SumsURL);
    return Source;
  }
  return Source;
}

SignatureDownloadSource
resolveSignatureDownload(std::string_view Version,
                         std::string_view ReleasesJSON) {
  if (!signatureDownloadNeedsReleaseQuery())
    return pinnedSignatureDownload(Version);
  auto Discovered = signatureAssetsFromReleasesJSON(ReleasesJSON);
  if (Discovered.ArchiveURL.empty())
    return pinnedSignatureDownload(Version);
  if (envSet("NEVERD_SIGNATURE_SUMS_URL"))
    Discovered.SumsURL = signatureSumsURL(Version);
  return Discovered;
}

std::string sha256FromSums(std::string_view Sums, std::string_view FileName) {
  while (!Sums.empty()) {
    const auto LineEnd = Sums.find('\n');
    const auto Line = strip(Sums.substr(0, LineEnd));
    if (LineEnd == std::string_view::npos)
      Sums = {};
    else
      Sums.remove_prefix(LineEnd + 1);
    if (Line.size() < 66)
      continue;
    const auto Digest = Line.substr(0, 64);
    if (!hexDigest(Digest))
      continue;
    auto Rest = std::string_view(Line).substr(64);
    while (!Rest.empty() && (Rest.front() == ' ' || Rest.front() == '\t'))
      Rest.remove_prefix(1);
    if (!Rest.empty() && Rest.front() == '*')
      Rest.remove_prefix(1);
    if (Rest == FileName)
      return lowerHex(Digest);
  }
  return {};
}

std::string expectedSignatureDigest(std::string_view Sums,
                                    std::string_view ArchiveName) {
  if (const char *Digest = std::getenv("NEVERD_SIGNATURE_SHA256");
      Digest && *Digest) {
    if (hexDigest(Digest))
      return lowerHex(Digest);
  }
  return sha256FromSums(Sums, ArchiveName);
}

bool installSignatureArchive(const std::filesystem::path &Archive,
                             const std::filesystem::path &Destination,
                             std::string &Error) {
  Error.clear();
  if (Destination.empty()) {
    Error = "no signature install directory";
    return false;
  }
  std::error_code EC;
  std::filesystem::create_directories(Destination.parent_path(), EC);
  if (EC) {
    Error = "cannot create " + pathToUTF8(Destination.parent_path()) + ": " +
            EC.message();
    return false;
  }
  const auto Staging = Destination.parent_path() /
                       (Destination.filename().string() + ".partial");
  removeTree(Staging);
  std::filesystem::create_directories(Staging, EC);
  if (EC) {
    Error = "cannot create " + pathToUTF8(Staging) + ": " + EC.message();
    return false;
  }
  if (!runTarExtract(Archive, Staging, Error)) {
    removeTree(Staging);
    return false;
  }
  const auto Extracted = findExtractedTree(Staging);
  if (Extracted.empty()) {
    removeTree(Staging);
    Error =
        "the signature archive does not contain pe, elf, macho and features";
    return false;
  }
  const auto Ready =
      Destination.parent_path() / (Destination.filename().string() + ".ready");
  removeTree(Ready);
  if (Extracted == Staging) {
    std::filesystem::rename(Staging, Ready, EC);
  } else {
    std::filesystem::rename(Extracted, Ready, EC);
    removeTree(Staging);
  }
  if (EC) {
    removeTree(Staging);
    removeTree(Ready);
    Error = "cannot stage the extracted signature tree: " + EC.message();
    return false;
  }
  const auto Previous = Destination.parent_path() /
                        (Destination.filename().string() + ".previous");
  removeTree(Previous);
  if (signatureDirectoryPresent(Destination) ||
      std::filesystem::exists(Destination, EC)) {
    std::filesystem::rename(Destination, Previous, EC);
    if (EC) {
      removeTree(Ready);
      Error = "cannot replace " + pathToUTF8(Destination) + ": " + EC.message();
      return false;
    }
  }
  std::filesystem::rename(Ready, Destination, EC);
  if (EC) {
    if (std::filesystem::exists(Previous))
      std::filesystem::rename(Previous, Destination, EC);
    removeTree(Ready);
    Error = "cannot install " + pathToUTF8(Destination) + ": " + EC.message();
    return false;
  }
  removeTree(Previous);
  return signatureTreeLooksValid(Destination);
}

} // namespace neverd::sigs

//===- FileBackend.cpp - An input the engine could not load ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Open an input for binary queries: the engine's read-only session when the
/// engine loads it, and the file itself when the engine refuses its contents.
/// A reader then still has the file's identity and bytes, and every other
/// query says why no image is there.
///
//===----------------------------------------------------------------------===//

#include "Backend.h"
#include "Tools.h"
#include "neverd-worker/Engine.h"
#include "neverd-worker/EngineSymbols.h"
#include "neverd-worker/InputBytes.h"

#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>
#include <vector>

namespace neverd::binary_tools {
namespace {
namespace fs = std::filesystem;
// The only revision a file read as bytes has: nothing in it changes.
constexpr const char *FileRevision = "1";

std::string utf8(const fs::path &Path) {
  const auto Text = Path.u8string();
  return std::string(Text.begin(), Text.end());
}

fs::path pathOf(const std::string &Text) {
  return fs::path(std::u8string(Text.begin(), Text.end()));
}

std::string sha256(const fs::path &Path, std::uintmax_t Size) {
  using Hash = const char *(*)(const unsigned char *, size_t);
  const auto Digest = worker::engineSymbol<Hash>("neverd_sha256_hex");
  if (!Digest)
    throw std::runtime_error("This engine cannot hash an input it does not "
                             "load");
  std::vector<unsigned char> Bytes(Size);
  std::ifstream Input(Path, std::ios::binary);
  if (Size && !Input.read(reinterpret_cast<char *>(Bytes.data()),
                          static_cast<std::streamsize>(Size)))
    throw std::runtime_error("Cannot read the input to identify it");
  const char *Text = Digest(Bytes.data(), Bytes.size());
  if (!Text)
    throw std::runtime_error("Cannot identify the input");
  std::string Result(Text);
  neverd_free_string(Text);
  return Result;
}

/// \p Text with each occurrence of \p Location replaced by \p Name.
std::string named(std::string Text, const std::string &Location,
                  const std::string &Name) {
  if (Location.empty())
    return Text;
  for (auto At = Text.find(Location); At != std::string::npos;
       At = Text.find(Location, At + Name.size()))
    Text.replace(At, Location.size(), Name);
  return Text;
}

/// The engine's own session of the input, or the file when the engine
/// refuses what it holds.  \p Open runs the engine's open and throws its
/// error; \p Refused makes the file's backend from that reason.
template <typename OpenT, typename LoadedT, typename RefusedT>
std::unique_ptr<Backend> openWith(OpenT Open, LoadedT Loaded,
                                  RefusedT Refused) {
  try {
    Open();
  } catch (const transport::Error &Failure) {
    if (Failure.code != "load_failed")
      throw;
    return Refused(Failure.what());
  }
  return Loaded();
}
} // namespace

FileBackend::FileBackend(worker::Engine &Session, const fs::path &Input,
                         const std::string &Refusal)
    : FileBackend(nullptr, Input, Refusal) {
  Engine = &Session;
}

FileBackend::FileBackend(std::unique_ptr<worker::Engine> Owned,
                         const fs::path &Input, const std::string &Refusal)
    : OwnedEngine(std::move(Owned)), Engine(OwnedEngine.get()), Path(Input) {
  std::error_code Error;
  const bool Regular = fs::is_regular_file(Path, Error);
  if (!Error && Regular)
    Size = fs::file_size(Path, Error);
  if (!Error && Regular)
    Time = fs::last_write_time(Path, Error);
  // Without a file to read, the engine's refusal is the whole answer.
  if (Error || !Regular)
    throw transport::Error("load_failed", Refusal);
  Hash = sha256(Path, Size);
  // The refusal names the file by where the host keeps it; the reader of
  // these answers knows the file by its name. Replace the longer spelling
  // first: /var/... is a suffix of /private/var/... on macOS.
  const auto Name = utf8(Path.filename());
  auto Location = utf8(Path);
  std::string Other;
  if (const auto Canonical = fs::canonical(Path, Error);
      !Error && Canonical != Path) {
    Other = utf8(Canonical);
    if (Other.size() > Location.size())
      Location.swap(Other);
  }
  Failure = named(named(Refusal, Location, Name), Other, Name);
}

FileBackend::~FileBackend() = default;

bool FileBackend::offers(const std::string &Operation) const {
  if (Operation == "metadata" || Operation == "file_bytes" ||
      Operation == "binary_overview")
    return true;
  const auto *Query = findAnalysisQuery(Operation);
  return Query && !Query->ReadsImage && Engine &&
         worker::Engine::offersAnalysis(*Query);
}

Json FileBackend::query(const std::string &Operation, const Json &Payload,
                        const std::optional<std::string> &ExpectedRevision) {
  Json Response{{"protocol_major", 1},
                {"type", "response"},
                {"operation", Operation},
                {"revision", FileRevision},
                {"project_id", "file-" + Hash}};
  try {
    if (ExpectedRevision && *ExpectedRevision != FileRevision)
      throw transport::Error(
          "stale_revision",
          "Project revision changed; refresh before retrying");
    if (Operation == "metadata")
      Response["payload"] = {{"path", utf8(Path)},
                             {"file_size", std::to_string(Size)},
                             {"sha256", Hash},
                             {"load_error", Failure}};
    else if (Operation == "file_bytes")
      Response["payload"] = worker::readInputBytes(Path, Size, Time, Payload);
    else if (const auto *Query = findAnalysisQuery(Operation);
             Query && !Query->ReadsImage && Engine)
      // A constraint, an expression or an IR module the request carries:
      // the engine answers it without an image.
      Response["payload"] = Engine->execute(Operation, Payload);
    else
      throw transport::Error(
          "not_loaded", "The engine could not load this file (" + Failure +
                            "), so it has no image to read. read_file_bytes "
                            "reads its bytes by file offset.");
    Response["status"] = "ok";
  } catch (const transport::Error &Refused) {
    Response["status"] = "error";
    Response["payload"] = Refused.detail;
    Response["error"] = {{"code", Refused.code}, {"message", Refused.what()}};
  } catch (const std::exception &Refused) {
    Response["status"] = "error";
    Response["payload"] = Json::object();
    Response["error"] = {{"code", "read_failed"}, {"message", Refused.what()}};
  }
  return Response;
}

std::unique_ptr<Backend> openInput(worker::Engine &Session,
                                   const std::string &Input) {
  return openWith(
      [&] {
        (void)Session.execute(
            "open", {{"path", Input}, {"read_only", true}, {"warm", true}});
      },
      [&] { return std::make_unique<EngineBackend>(Session); },
      [&](const std::string &Refusal) {
        return std::make_unique<FileBackend>(Session, pathOf(Input), Refusal);
      });
}

std::unique_ptr<Backend> openInput(const fs::path &Input) {
  std::error_code Error;
  if (!fs::is_regular_file(Input, Error))
    throw std::runtime_error("--file must name an existing local input file");
  // The worker records canonical paths, as the workbench opens them.
  auto Path = fs::canonical(Input, Error);
  if (Error)
    Path = fs::absolute(Input);
  auto Owned = std::make_unique<worker::Engine>();
  try {
    // Never written back. Each function's analysis is prepared between
    // requests because this engine answers the decompiles itself; the
    // workbench skips that, as its analysis replicas cannot reuse it.
    return openWith(
        [&] {
          (void)Owned->executeResponse(
              "open",
              {{"path", utf8(Path)}, {"read_only", true}, {"warm", true}});
        },
        [&] { return std::make_unique<EngineBackend>(std::move(Owned)); },
        [&](const std::string &Refusal) {
          return std::make_unique<FileBackend>(std::move(Owned), Path, Refusal);
        });
  } catch (const std::exception &Failure) {
    throw std::runtime_error(std::string("Could not open input: ") +
                             Failure.what());
  }
}

} // namespace neverd::binary_tools

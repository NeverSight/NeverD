//===- PlainFast.cpp - The fast route of a plain input --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "PlainFast.h"

#include "../../../lib/sdk/capi/DebugPrototypes.h"
#include "../../../lib/sdk/capi/FastTextStream.h"
#include "../../../lib/sdk/capi/ImageFunctions.h"
#include "../NeverDRunText.h"
#include "../NeverDSkillHint.h"

#include "neverd/debug/DebugInfoDiscovery.h"
#include "neverd/decode/Decoder.h"
#include "neverd/fast/FastBytecode.h"
#include "neverd/fast/FastDecompile.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Raw/RawLoader.h"
#include "neverd/support/BinaryLoading.h"
#include "neverd/support/FilePath.h"
#include "neverd/support/ProjectFiles.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/BinaryFormat/Magic.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <cerrno>
#include <cstdlib>
#include <exception>
#include <fcntl.h>
#include <filesystem>
#include <optional>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

using namespace llvm;

namespace neverd::cli {
namespace {

constexpr StringLiteral kCommand = "fast-decompile";

struct PlainArguments {
  const char *Input = nullptr;
  /// The file `-o` names, or null for standard output.
  const char *Output = nullptr;
  std::optional<va_t> Entry;
};

/// Whether the option parser takes \p Text for an operand as it stands: not
/// for an option, nor for the name of a file of more arguments.
bool isOperand(const char *Text) {
  return Text[0] && Text[0] != '-' && Text[0] != '@';
}

std::optional<PlainArguments> plainArguments(int Argc, char *const Argv[]) {
  if (Argc < 3 || Argv[1] != kCommand)
    return std::nullopt;
  PlainArguments Plain;
  for (int I = 2; I < Argc; ++I) {
    StringRef Arg(Argv[I]);
    const bool Separate = Arg == "--func";
    if (Separate || Arg.consume_front("--func=")) {
      if (Separate) {
        if (++I == Argc)
          return std::nullopt;
        Arg = Argv[I];
      }
      // Only an explicitly hexadecimal selector always means an address.
      // Names, including strings of hex digits, need the session's index.
      va_t Entry = 0;
      if (Plain.Entry || !Arg.starts_with_insensitive("0x") ||
          Arg.getAsInteger(0, Entry))
        return std::nullopt;
      Plain.Entry = Entry;
      continue;
    }
    const bool Named = StringRef(Argv[I]) == "-o" && I + 1 < Argc;
    const char *&Slot = Named ? Plain.Output : Plain.Input;
    if (Named)
      ++I;
    if (Slot || !isOperand(Argv[I]))
      return std::nullopt;
    Slot = Argv[I];
  }
  return Plain.Input ? std::optional(Plain) : std::nullopt;
}

/// Whether \p Input is a regular file whose first bytes name a format that
/// the loader reads as those bytes say, without a choice of the user's.
bool isPlainImage(const char *Input, bool Selected) {
  const int File = open(Input, O_RDONLY | O_CLOEXEC);
  if (File < 0)
    return false;
  // A PE program's own header lies behind its DOS program, within these.
  char Head[4096];
  struct stat Status;
  const ssize_t Size = fstat(File, &Status) == 0 && S_ISREG(Status.st_mode)
                           ? pread(File, Head, sizeof(Head), 0)
                           : -1;
  close(File);
  if (Size <= 0)
    return false;
  const StringRef Prefix(Head, Size);
  switch (identify_magic(Prefix)) {
  case file_magic::unknown:
    return Status.st_size >= Size &&
           gba::resetTarget(arrayRefFromStringRef(Prefix), Status.st_size)
               .has_value();
  case file_magic::elf_relocatable:
  case file_magic::elf_executable:
  case file_magic::elf_shared_object:
    return true;
  case file_magic::pecoff_executable:
  case file_magic::macho_object:
  case file_magic::macho_executable:
  case file_magic::macho_dynamically_linked_shared_lib:
  case file_magic::macho_bundle:
    return !Selected;
  default:
    return false;
  }
}

/// Whether something is at \p Path, or it cannot be asked about.
bool mayExist(const char *Path) {
  struct stat Status;
  return stat(Path, &Status) == 0 || (errno != ENOENT && errno != ENOTDIR);
}

/// Whether a project says more of \p Input than the file does.
bool hasProject(const char *Input) {
  if (project_files::present(Input, mayExist))
    return true;
  // The sections a user maps into the image lie beside the file itself, which
  // is in another place only where the input is a link to it.
  struct stat Status;
  if (lstat(Input, &Status) == 0 && !S_ISLNK(Status.st_mode))
    return false;
  std::error_code Error;
  const auto File = std::filesystem::canonical(Input, Error);
  return Error || project_files::present(File.native(), mayExist);
}

int failed(const Twine &Why) {
  WithColor::error() << Why << "\n";
  return EXIT_FAILURE;
}

int failedToLoad(const Twine &Why) {
  errs() << "\n";
  return failed("failed to load: " + Why);
}

/// The text of \p Failure as a session keeps it.
std::string errorText(Error Failure) {
  std::string Text;
  raw_string_ostream OS(Text);
  logAllUnhandledErrors(std::move(Failure), OS);
  return Text;
}

/// Writes the route's text of \p Image, which gives up its copy of the file.
int writeText(BinaryImage &Image, const fast::StatedFunctions &Stated,
              llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
              const PlainArguments &Plain) {
  // The route reads code from the image's segments.
  std::vector<uint8_t>().swap(Image.Raw);
  FastTextOutput Text(Plain.Output ? Plain.Output : "");
  try {
    if (Plain.Entry) {
      fast::FastDecompileOutput View;
      if (Error Failure = fast::fastDecompileFunction(
              Image, Functions, *Plain.Entry, View, nullptr, nullptr, &Stated))
        return failed("fast decompile failed: " + toString(std::move(Failure)));
      const auto &Page = View.Functions.front();
      if (!Page.LeftOut.empty())
        return failed("fast decompile failed: " + Page.LeftOut);
      return Text.writeFunction(Page.Text);
    }
    sdk::FastTextStream OS(FastTextOutput::write, &Text);
    if (Error Failure = fast::fastDecompile(Image, Functions, OS, nullptr,
                                            nullptr, &Stated))
      return failed("fast decompile failed: " + toString(std::move(Failure)));
  } catch (const std::exception &E) {
    return failed(Twine("fast decompile failed: fast decompile failed: ") +
                  E.what());
  }
  return Text.finish();
}

std::optional<int> runPlain(PlainArguments Plain) {
  const auto Input = pathFromUTF8(Plain.Input);
  // Do not print twice if the selected address needs a temporary entry
  // or the session's diagnostic for an address inside a function.
  std::string Pending;
  if (!Plain.Entry)
    sayLoading(Input);
  LoadProgress Progress;
  if (Plain.Entry)
    Progress.User = &Pending;
  Progress.Callback = showLoadProgress;
  Progress.report("image", 0, 1, "reading binary");
  BinaryLoadOptions Options;
  Options.Progress = Progress;
  if (Plain.Entry && *Plain.Entry)
    Options.OnlyFunctionEntries.insert(*Plain.Entry);
  // Nothing below asks which file the image was read from.
  Options.DigestInput = false;
  Expected<BinaryImage> Image = loadBinary(Input, Options);
  if (!Image) {
    if (Plain.Entry) {
      consumeError(Image.takeError());
      return std::nullopt;
    }
    return failedToLoad(errorText(Image.takeError()));
  }
  DebugInfoRequest Request;
  Request.FrameVariables = false;
  DebugInfoResult Debug = loadDebugInfo(Input, *Image, Request, Progress);
  if (!Debug.Error.empty()) {
    if (Plain.Entry)
      return std::nullopt;
    return failedToLoad(Debug.Error);
  }
  applyDebugInfo(*Image, Debug);
  Progress.report("ready", 1, 1);
  if (Decoder Dec; !Dec.init(*Image)) {
    if (Plain.Entry)
      return std::nullopt;
    return failedToLoad("failed to init decoder for arch");
  }

  const auto Announce = [&] {
    if (Plain.Entry) {
      sayLoading(Input);
      errs() << Pending;
    }
    maybeShowUpdatedSkill();
    std::vector<NamesSource> Names;
    for (const DebugInfoFile &File : Debug.Files)
      Names.push_back(
          {debugInfoKindName(File.Kind), pathToUTF8(File.Path.filename())});
    printRunHeading(kCommand, Input, getArchName(Image->Arch), Names);
  };
  if (!Plain.Entry)
    Announce();
  if (const std::optional<std::string> Why =
          fast::fastDecompileRefusal(*Image)) {
    if (Plain.Entry)
      return std::nullopt;
    return failed("fast decompile failed: " + *Why);
  }
  std::vector<std::pair<va_t, std::string>> Functions;
  try {
    Functions = sdk::imageFunctions(*Image, sdk::detectsFunctions(*Image)
                                                ? sdk::detectFunctions(*Image)
                                                : std::nullopt);
  } catch (const std::exception &E) {
    if (Plain.Entry)
      return std::nullopt;
    return failed(Twine("fast decompile failed: function discovery failed: ") +
                  E.what());
  }
  if (Plain.Entry) {
    if (const auto Code = sdk::thumbFunctionAddress(*Image, *Plain.Entry))
      Plain.Entry = *Code;
    const auto It = llvm::lower_bound(
        Functions, *Plain.Entry,
        [](const auto &F, va_t Entry) { return F.first < Entry; });
    if (It == Functions.end() || It->first != *Plain.Entry)
      return std::nullopt;
    Announce();
  }
  const auto Stated =
      sdk::debugInfoPrototypes(*Image, Debug.Kind, Debug.Context.get());
  const int Status = writeText(*Image, *Stated, Functions, Plain);
  outs().flush();
  // Everything is written, so the process ends without freeing the image and
  // what the route read of it. A failed write is left to the stream's own
  // end, which reports it.
#ifndef NEVERD_RECORDS_PROFILE
  if (!outs().has_error())
    std::_Exit(Status);
#endif
  return Status;
}

} // namespace

bool readsPlainly(int Argc, char *const Argv[]) {
  const auto Plain = plainArguments(Argc, Argv);
  // Without HOME the symbol cache is looked for in the user database, which
  // the C library reads by libraries that a static program must not load.
  return Plain && !std::getenv("NEVERD_NATIVE_PHASES") && std::getenv("HOME") &&
         isPlainImage(Plain->Input, Plain->Entry.has_value()) &&
         !hasProject(Plain->Input);
}

std::optional<int> runPlainFast(int Argc, char *Argv[]) {
  InitLLVM X(Argc, Argv, /*InstallPipeSignalExitHandler=*/true,
             /*NeedsPOSIXUtilitySignalHandling=*/true);
  installOutOfMemoryReport();
  const auto Plain = plainArguments(Argc, Argv);
  try {
    return runPlain(*Plain);
  } catch (const std::filesystem::filesystem_error &E) {
    return failedToLoad(E.what());
  }
}

} // namespace neverd::cli

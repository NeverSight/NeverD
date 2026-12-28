//===- NeverDRunText.h - What a command says of its run ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The text around a command's result, which the whole command line and its
/// light entry (entry/NeverDEntry.cpp) print alike: a load's progress, the
/// lines a command's text opens with, the end of a run that is out of
/// memory, and the file a whole image's pseudocode goes to.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERDRUNTEXT_H
#define NEVERD_TOOLS_NEVERDRUNTEXT_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>

namespace neverd::cli {

/// Says on standard error that \p Input is being loaded.
void sayLoading(const std::filesystem::path &Input);

/// Shows a load's progress on standard error (LoadProgress::Fn).
void showLoadProgress(void *Context, const char *Phase, unsigned long long Done,
                      unsigned long long Total, const char *Detail);

/// A file the names of a run come from.
struct NamesSource {
  /// The kind of its debug information (debugInfoKindName).
  std::string Kind;
  std::string FileName;
};

/// Prints the lines the text of \p Command opens with: the input, its
/// processor \p Arch, and which names the run works from, as that explains
/// why a function reads as `parse_header` in one run and `sub_140001A20` in
/// the next.
void printRunHeading(llvm::StringRef Command,
                     const std::filesystem::path &Input, llvm::StringRef Arch,
                     llvm::ArrayRef<NamesSource> Names);

/// Makes a failed allocation of LLVM's end the run with the ways to lower
/// its memory.
void installOutOfMemoryReport();

/// Where the pseudocode of a whole image goes: the file `-o` names, opened
/// when the route gives its first bytes, or standard output. The route gives
/// them once it has read every function, so a read that fails leaves an
/// existing file as it was.
class WholeImageText {
public:
  /// Empty \p Path is standard output.
  explicit WholeImageText(std::string Path) : Path(std::move(Path)) {}

  /// Takes a piece of the text (sdk::FastTextWrite); \p Text is this.
  static void write(void *Text, const char *Bytes, std::size_t Size);

  /// Ends the text and says where it went. The run's exit status.
  int finish();

private:
  void open();

  std::string Path;
  std::optional<llvm::raw_fd_ostream> OS;
  std::error_code Failure;
};

} // namespace neverd::cli

#endif // NEVERD_TOOLS_NEVERDRUNTEXT_H

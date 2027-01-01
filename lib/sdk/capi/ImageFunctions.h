//===- ImageFunctions.h - The functions an image lists ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The functions of an image and the name each is listed under before any
/// edit of a user: those the image's tables state, and those its code shows
/// (FuncDetector). A session makes its list by these rules, and
/// imageFunctions() gives the list of a session without edits to a program
/// that has no session, as the command line's light entry.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SDK_CAPI_IMAGEFUNCTIONS_H
#define NEVERD_LIB_SDK_CAPI_IMAGEFUNCTIONS_H

#include "neverd/loader/BinaryImage.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"

#include <functional>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace neverd::sdk {

/// A candidate instruction address for a Thumb function selector, with or
/// without the interworking bit. A pointer cannot establish the instruction
/// mode by itself. The caller must also check the list of function starts.
inline std::optional<va_t> thumbFunctionAddress(const BinaryImage &Img,
                                                va_t Address) {
  if (Img.Arch != Arch::ARM)
    return std::nullopt;
  const va_t Code = clearThumbBit(Address);
  if (Img.instructionModeAt(Code) != InstructionMode::Thumb)
    return std::nullopt;
  return Code;
}

/// The name a function is listed under and where the image has it from.
struct ListedFunctionName {
  std::string Name;
  NameOrigin Origin = NameOrigin::Synthesized;
};

/// The names an image's function symbols give the list.
class FunctionSymbolNames {
public:
  explicit FunctionSymbolNames(const BinaryImage &Img);

  /// The name of the function that \p Function names. A name that states
  /// nothing gives way to the export there, as the analysis names the
  /// function (getFunctionNameAt): a PE names its functions by exports, and
  /// one entry several times where its linker folded identical functions
  /// (ObDereferenceObject, ObfDereferenceObject). A name functions at lower
  /// addresses take is numbered, as the analysis numbers it (`helper_0`).
  ListedFunctionName operator()(const Symbol &Function) const;

private:
  const BinaryImage &Img;
  /// The export each address names first, as findExportAt finds it, for
  /// every symbol at once: an image can hold thousands of both.
  std::unordered_map<va_t, const Export *> ExportAt;
};

/// The loader's guesses of function boundaries that \p Discovered, the
/// functions of a completed detector run, refutes. Such a guess is
/// provisional, as the image keeps it (boundaryGuessFunctionStarts): the
/// detector withdraws it, but neither a stated symbol nor a guess that
/// debug information names.
std::set<va_t>
refutedBoundaryGuesses(const BinaryImage &Img,
                       llvm::ArrayRef<std::pair<va_t, std::string>> Discovered);

/// Calls \p Add with each of \p Discovered whose entry no function of
/// \p Listed has. Both are in address order, as the detector and
/// getFunctionSymbols return them, and \p EntryOf gives a listed one's.
template <typename ListT, typename DiscoveredT, typename EntryFn,
          typename AddFn>
void forEachUnlistedFunction(const ListT &Listed, DiscoveredT &&Discovered,
                             EntryFn EntryOf, AddFn Add) {
  auto At = std::begin(Listed);
  for (auto &Function : Discovered) {
    while (At != std::end(Listed) && EntryOf(*At) < Function.first)
      ++At;
    if (At == std::end(Listed) || EntryOf(*At) != Function.first)
      Add(Function);
  }
}

/// The name C gives the function a program's start routine runs
/// (findProgramMain), which is listed under it where the image leaves the
/// function without a name (unnamedInImage).
inline constexpr llvm::StringLiteral kProgramMainName = "main";

/// Whether \p Name of origin \p Origin only stands for a name the image
/// does not have.
inline bool unnamedInImage(llvm::StringRef Name, NameOrigin Origin) {
  return Origin < NameOrigin::Stated && isSynthesizedFuncName(Name);
}

/// Whether the functions of \p Img are also looked for in its code, beyond
/// those its tables state.
bool detectsFunctions(const BinaryImage &Img);

/// The functions the detector finds in \p Img, by entry with their names.
/// Nothing when \p Cancelled, where it is given, stops the run. Throws
/// std::runtime_error when no decoder reads the image.
std::optional<std::vector<std::pair<va_t, std::string>>>
detectFunctions(BinaryImage &Img, const std::function<bool()> &Cancelled = {});

/// The functions of \p Img with their names in address order, as a session
/// without edits lists them. \p Discovered are the detector's, or nothing
/// for an image whose functions are not detected.
std::vector<std::pair<va_t, std::string>> imageFunctions(
    const BinaryImage &Img,
    std::optional<std::vector<std::pair<va_t, std::string>>> Discovered);

} // namespace neverd::sdk

#endif // NEVERD_LIB_SDK_CAPI_IMAGEFUNCTIONS_H

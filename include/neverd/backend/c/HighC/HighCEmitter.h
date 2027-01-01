//===- HighCEmitter.h - High IR to C emitter -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Emitter that translates HighIR to structured C source code.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_HIGHC_HIGHCEMITTER_H
#define NEVERD_BACKEND_C_HIGHC_HIGHCEMITTER_H
#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/loader/DataSymbolBinding.h"
#include "neverd/loader/ItaniumVTable.h"

#include "llvm/ADT/StringSet.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace neverd {

/// What an emission reads of an image's data symbols to bound the objects
/// the code reaches: each object a symbol sizes (the largest at an address),
/// the furthest any object at or before each one reaches, and where each data
/// symbol starts.  It depends on the image alone.
struct HighCImageDataObjects {
  std::vector<std::pair<va_t, uint64_t>> SizedObjects;
  std::vector<va_t> SizedObjectReach;
  std::vector<va_t> DataSymbolStarts;
  /// Where function symbols start, which end data placed among code.
  std::vector<va_t> CodeSymbolStarts;
};

/// \p Image's data objects, as every emission over it reads them.
HighCImageDataObjects collectImageDataObjects(const BinaryImage &Image);

/// The first function symbol with a name at each address of \p Image, in
/// the order of its symbols: the one an address the code takes names.
using HighCImageFunctionSymbols = std::unordered_map<va_t, const Symbol *>;
HighCImageFunctionSymbols collectImageFunctionSymbols(const BinaryImage &Image);

/// What \p Image's name lookups read at each address, which go through its
/// symbols one by one, for emissions that ask them over and over: the first
/// export there, the symbol BinaryImage::functionNameSymbolAt chooses there,
/// the one BinaryImage::findSymbolAt finds there, every symbol at an
/// import's slot in the order of the image's symbols, and the first symbol
/// of each name a format's linker gives an import's slot (importSlotPrefix).
/// Pointers into the image, valid while it stays unchanged.
struct HighCImageNameIndex {
  std::unordered_map<va_t, const Export *> FirstExports;
  std::unordered_map<va_t, const Symbol *> FunctionNameSymbols;
  std::unordered_map<va_t, const Symbol *> FirstSymbols;
  /// Only for naming storage. Do not change label or call target lookup.
  std::unordered_map<va_t, const Symbol *> SizedELFAliases;
  std::unordered_map<va_t, std::vector<const Symbol *>> ImportSlotSymbols;
  std::unordered_map<std::string_view, const Symbol *> ImportSlotNamed;
  ItaniumVTableIndex VirtualTables;
  /// In a prepared image of named functions only, FirstSymbols also
  /// indexes functions. FunctionNameSymbols then holds only better names.
  bool NamedFunctionsOnly = false;

  /// \p Image.getFunctionNameAt(\p Addr), \p Image the image the index was
  /// read from.
  std::string functionNameAt(const BinaryImage &Image, va_t Addr) const;
  /// BinaryImage::findSymbolAt(\p Addr) of the image the index was read
  /// from.
  const Symbol *symbolAt(va_t Addr) const {
    const auto First = FirstSymbols.find(Addr);
    return First == FirstSymbols.end() ? nullptr : First->second;
  }
};
HighCImageNameIndex collectImageNameIndex(const BinaryImage &Image);

/// The C names of \p Image's named function symbols as \p Format and
/// \p Target spell them (cNameOfSymbol): views into its symbols, valid while
/// they stay unchanged.
std::unordered_set<std::string_view>
collectImageFunctionLinkNames(const BinaryImage &Image, BinaryFormat Format,
                              Arch Target);

class PreparedPortableX87Function;
class RelocationProvenanceIndex;

class HighCEmitter {
  const HighFunc *PortableBody = nullptr;
  const PreparedPortableX87Function *PortableInterface = nullptr;
  const BinaryImage *PreparedImage = nullptr;
  std::unordered_set<std::string_view> PreparedImageFunctionNames;
  HighCImageDataObjects PreparedDataObjects;
  HighCImageFunctionSymbols PreparedFunctionSymbols;
  HighCImageNameIndex PreparedNameIndex;
  std::shared_ptr<const RelocationProvenanceIndex> PreparedRelocations;
  /// C names of the image's function symbols. An emission asks whether a
  /// data object's linker spelling is one of them; the image holds more
  /// symbols than one function's objects.
  llvm::StringSet<> PreparedImageFunctionLinkNames;
  /// Loader bindings of the image's data-pointer slots. An emission asks
  /// which slots are bound; the image holds more slots than one function.
  std::shared_ptr<const std::map<va_t, DataSymbolBinding>>
      PreparedDataSymbolBindings;

public:
  /// Reuse the image's defined-function index and data objects across a
  /// batch of emissions: an image holds tens of thousands of symbols.  The
  /// image and its symbols must remain unchanged until the batch ends.
  void prepareImageFunctionNames(const BinaryImage &Image);

  bool emit(const std::vector<HighFunc> &Funcs, llvm::raw_ostream &OS,
            const CEmitterOptions &Opts = {}, DebugContext *Dbg = nullptr);

  /// Emit an isolated prepared portable leaf. Source/debug state on this
  /// emitter is not part of the alternate explicit C interface.
  llvm::Expected<std::string>
  emitPortableX87(const PreparedPortableX87Function &Prepared,
                  llvm::StringRef OutputTriple);

  bool emitToFile(const std::vector<HighFunc> &Funcs, const std::string &Path,
                  const CEmitterOptions &Opts = {},
                  DebugContext *Dbg = nullptr);
};

} // namespace neverd

#endif // NEVERD_BACKEND_C_HIGHC_HIGHCEMITTER_H

//===- VitaNames.cpp - Names of PlayStation Vita libraries ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/Vita/VitaNames.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <cstddef>
#include <tuple>
#include <vector>

namespace neverd::vita {
namespace {

#define NEVERD_VITA_JOIN(A, B) A##B
#define NEVERD_VITA_MEMBER_AT(Line) NEVERD_VITA_JOIN(Row, Line)
#define NEVERD_VITA_MEMBER NEVERD_VITA_MEMBER_AT(__LINE__)

/// The names of all rows, each a member by the line of its row. A row states
/// the offset of its name: a shared library would have to relocate a pointer
/// each time it is loaded.
struct Names {
#define NEVERD_VITA_LIBRARY(NID, Name) char NEVERD_VITA_MEMBER[sizeof(Name)];
#define NEVERD_VITA_FUNCTION(NID, Name) char NEVERD_VITA_MEMBER[sizeof(Name)];
#define NEVERD_VITA_VARIABLE(NID, Name) char NEVERD_VITA_MEMBER[sizeof(Name)];
#include "VitaNames.inc"
};

constexpr Names kNames = {
#define NEVERD_VITA_LIBRARY(NID, Name) Name,
#define NEVERD_VITA_FUNCTION(NID, Name) Name,
#define NEVERD_VITA_VARIABLE(NID, Name) Name,
#include "VitaNames.inc"
};

enum class RowKind : uint8_t { Library, Function, Variable };

struct Row {
  uint32_t NID;
  uint32_t NameAt;
  RowKind Kind;
};

constexpr Row kRows[] = {
#define NEVERD_VITA_LIBRARY(NID, Name)                                         \
  {NID, offsetof(Names, NEVERD_VITA_MEMBER), RowKind::Library},
#define NEVERD_VITA_FUNCTION(NID, Name)                                        \
  {NID, offsetof(Names, NEVERD_VITA_MEMBER), RowKind::Function},
#define NEVERD_VITA_VARIABLE(NID, Name)                                        \
  {NID, offsetof(Names, NEVERD_VITA_MEMBER), RowKind::Variable},
#include "VitaNames.inc"
};

#undef NEVERD_VITA_MEMBER
#undef NEVERD_VITA_MEMBER_AT
#undef NEVERD_VITA_JOIN

llvm::StringRef nameOf(const Row &R) {
  return reinterpret_cast<const char *>(&kNames) + R.NameAt;
}

/// The rows of the symbols of the library whose row is \p First.
llvm::ArrayRef<Row> symbolsOf(const Row &First) {
  const Row *Begin = &First + 1;
  const Row *End = std::find_if(Begin, std::end(kRows), [](const Row &R) {
    return R.Kind == RowKind::Library;
  });
  return {Begin, End};
}

/// The rows of the libraries, by their number.
const std::vector<const Row *> &libraries() {
  static const std::vector<const Row *> Rows = [] {
    std::vector<const Row *> Found;
    for (const Row &R : kRows)
      if (R.Kind == RowKind::Library)
        Found.push_back(&R);
    return Found;
  }();
  return Rows;
}

/// The row of the symbol \p NID of kind \p Kind in the library of \p First.
const Row *findSymbol(const Row &First, RowKind Kind, uint32_t NID) {
  const llvm::ArrayRef<Row> Symbols = symbolsOf(First);
  const auto At = llvm::partition_point(Symbols, [&](const Row &R) {
    return std::tie(R.Kind, R.NID) < std::tie(Kind, NID);
  });
  return At != Symbols.end() && At->Kind == Kind && At->NID == NID ? &*At
                                                                   : nullptr;
}

/// What the system asks of a module by numbers of its own: these are exported
/// without a library's name.
llvm::StringRef nameOfModulePart(const LibrarySymbol &Symbol) {
  struct Part {
    uint32_t NID;
    SymbolKind Kind;
    llvm::StringLiteral Name;
  };
  static constexpr Part Parts[] = {
      {0x935CD196, SymbolKind::Function, "module_start"},
      {0x79F8E492, SymbolKind::Function, "module_stop"},
      {0x913482A9, SymbolKind::Function, "module_exit"},
      {0x5C424D40, SymbolKind::Function, "module_bootstart"},
      {0xDD42FA37, SymbolKind::Function, "module_suspend"},
      {0xE640E30C, SymbolKind::Function, "module_proc_create"},
      {0x4F0EE5BD, SymbolKind::Function, "module_proc_exit"},
      {0xDF0212B9, SymbolKind::Function, "module_proc_kill"},
      {0x6C2224BA, SymbolKind::Variable, "module_info"},
      {0x70FBA1E7, SymbolKind::Variable, "module_proc_param"},
      {0x936C8A78, SymbolKind::Variable, "module_sdk_version"},
      {0x9318D9DD, SymbolKind::Variable, "module_dtrace_probes_info"},
      {0x8CE938B1, SymbolKind::Variable, "module_dtrace_probes"},
      {0x1A9822A4, SymbolKind::Variable, "sce_module_start_thread_parameter"},
      {0xD20886EB, SymbolKind::Variable, "sce_module_stop_thread_parameter"},
  };
  for (const Part &P : Parts)
    if (P.NID == Symbol.NID && P.Kind == Symbol.Kind)
      return P.Name;
  return {};
}

} // namespace

llvm::StringRef publishedName(const Library &Of, const LibrarySymbol &Symbol) {
  if (Of.Name.empty())
    return nameOfModulePart(Symbol);
  if (Symbol.Kind == SymbolKind::ThreadLocal)
    return {};
  const RowKind Kind = Symbol.Kind == SymbolKind::Function ? RowKind::Function
                                                           : RowKind::Variable;
  if (Of.NID) {
    const auto At = llvm::partition_point(
        libraries(), [&](const Row *R) { return R->NID < *Of.NID; });
    if (At != libraries().end() && (*At)->NID == *Of.NID) {
      const Row *Found = findSymbol(**At, Kind, Symbol.NID);
      return Found ? nameOf(*Found) : llvm::StringRef();
    }
  }
  // The number of a library changes with the system's version. That of a
  // symbol comes from its name and stays.
  llvm::StringRef Name;
  for (const Row *Library : libraries()) {
    if (nameOf(*Library) != Of.Name)
      continue;
    const Row *Found = findSymbol(*Library, Kind, Symbol.NID);
    if (!Found)
      continue;
    if (!Name.empty() && Name != nameOf(*Found))
      return {};
    Name = nameOf(*Found);
  }
  return Name;
}

std::string symbolName(const Library &Of, const LibrarySymbol &Symbol) {
  if (const llvm::StringRef Name = publishedName(Of, Symbol); !Name.empty())
    return Name.str();
  return (Of.Name.empty() ? std::string("module") : Of.Name) + "_" +
         llvm::utohexstr(Symbol.NID, /*LowerCase=*/false, /*Width=*/8);
}

} // namespace neverd::vita

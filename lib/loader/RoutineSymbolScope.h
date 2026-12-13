//===- RoutineSymbolScope.h - Repeated routine name queries -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Address lookup during an analysis of an unchanged symbol table.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_ROUTINESYMBOLSCOPE_H
#define NEVERD_LIB_LOADER_ROUTINESYMBOLSCOPE_H

#include "neverd/Common.h"

#include "llvm/ADT/DenseMap.h"

#include <optional>

namespace neverd {
struct BinaryImage;

/// Index the first usable symbol at each address on the first query.
/// The image's symbols must stay unchanged for this thread-local scope.
/// Imports, slots and other providers keep their normal lookup order.
class RoutineSymbolScope {
public:
  explicit RoutineSymbolScope(const BinaryImage &Image);
  ~RoutineSymbolScope();
  RoutineSymbolScope(const RoutineSymbolScope &) = delete;
  RoutineSymbolScope &operator=(const RoutineSymbolScope &) = delete;

  static const Symbol *find(const BinaryImage &Img, va_t Address);

private:
  const BinaryImage &Image;
  RoutineSymbolScope *Previous;
  std::optional<llvm::DenseMap<va_t, const Symbol *>> Symbols;
};
} // namespace neverd

#endif // NEVERD_LIB_LOADER_ROUTINESYMBOLSCOPE_H

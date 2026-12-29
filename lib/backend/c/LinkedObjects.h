//===- LinkedObjects.h - Objects a function's C names by symbol -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// How both C writers find the program's objects that one function's C names
/// by their symbols, never as a copy of their bytes
/// (collectLinkedDataObjects).
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIB_BACKEND_C_LINKEDOBJECTS_H
#define NEVERD_LIB_BACKEND_C_LINKEDOBJECTS_H

#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/loader/DataSymbolBinding.h"

#include <map>
#include <optional>

namespace neverd {

using LinkedObjectMap = std::map<va_t, LinkedDataObject>;

/// \p Image's linked objects: those the caller of the emission keeps for the
/// image (CEmitterOptions::ReadLinkedObjects), else \p Own, collected the
/// first time.
const LinkedObjectMap &linkedObjects(const BinaryImage &Image,
                                     const CEmitterOptions &Opts,
                                     std::optional<LinkedObjectMap> &Own);

/// The object of \p Objects, linked objects of \p Image, that holds
/// \p Addr, with its base; null where none does.  An object a C library
/// header declares is the header's, as `stdout` the loader copied, and holds
/// nothing here.
const LinkedObjectMap::value_type *
linkedObjectHolding(const BinaryImage &Image, const LinkedObjectMap &Objects,
                    va_t Addr);

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_LINKEDOBJECTS_H

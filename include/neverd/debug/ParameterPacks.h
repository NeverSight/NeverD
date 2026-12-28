//===- ParameterPacks.h - Names of a pack's parameters ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Names for the parameters a C++ compiler makes of a parameter pack, which
/// the source names as one.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DEBUG_PARAMETERPACKS_H
#define NEVERD_DEBUG_PARAMETERPACKS_H

#include "neverd/ir/NdTypes.h"

#include <string>
#include <utility>
#include <vector>

namespace neverd {

/// Gives each of \p Params that a parameter pack expands to the pack's name
/// and its number there, `args_0`: Microsoft's compiler calls it `<args_0>`,
/// and Clang gives all of them the pack's name. One that would take another
/// parameter's name so has none.
void namePackParameters(std::vector<std::pair<std::string, TypeRef>> &Params);

} // namespace neverd

#endif // NEVERD_DEBUG_PARAMETERPACKS_H

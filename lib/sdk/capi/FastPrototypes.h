//===- FastPrototypes.h - What is stated to the fast route ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the user of a session and its debug information state of its
/// functions, as the fast route takes it (neverd/fast/FastPrototype.h). The
/// user's declaration of a function comes before the debug information's.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SDK_CAPI_FASTPROTOTYPES_H
#define NEVERD_LIB_SDK_CAPI_FASTPROTOTYPES_H

#include "neverd/Common.h"
#include "neverd/fast/FastPrototype.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>

namespace neverd {
namespace sdk {

struct Session;

/// What is stated of a session's functions, and what it was made from.
struct FastPrototypes {
  /// The debug information's, which only a load changes.
  std::shared_ptr<const fast::StatedFunctions> DebugInfo;
  /// With the user's declarations in place of it where they give one.
  std::shared_ptr<const fast::StatedFunctions> All;
  /// The declarations All was made with, by entry, and which of the
  /// session's contexts read their types (Session::LocalTypesContexts).
  std::map<va_t, std::string> Declarations;
  uint64_t Context = 0;
};

/// What the user and the debug information state of \p S's functions; the
/// same table until that changes. Never null.
std::shared_ptr<const fast::StatedFunctions> statedFunctions(Session &S);

} // namespace sdk
} // namespace neverd

#endif // NEVERD_LIB_SDK_CAPI_FASTPROTOTYPES_H

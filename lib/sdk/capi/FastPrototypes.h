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

#include "neverd/fast/FastPrototype.h"

#include <memory>

namespace neverd {
namespace sdk {

struct Session;

/// What the user and the debug information state of \p S's functions; the
/// same table until that changes. Never null.
std::shared_ptr<const fast::StatedFunctions> statedFunctions(Session &S);

} // namespace sdk
} // namespace neverd

#endif // NEVERD_LIB_SDK_CAPI_FASTPROTOTYPES_H

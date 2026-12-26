//===- FastView.h - Fast pseudocode pages of a session ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The "fast" representation of neverd_ir_view_json(): the fast decompile
/// route's text of one function, paged as the other views are, each line
/// that starts a statement anchored to the instruction it was made from.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SDK_CAPI_FASTVIEW_H
#define NEVERD_LIB_SDK_CAPI_FASTVIEW_H

#include "neverd/Common.h"
#include "neverd/fast/FastDecompile.h"
#include "neverd/fast/FastPrototype.h"
#include "neverd/fast/FastViewPages.h"
#include "neverd/sdk/NeverDCAPISession.h"

#include "llvm/ADT/DenseMap.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd {
namespace sdk {

struct Session;

/// Cached pseudocode for the selected route and function inventory.
struct FastFunctionsView {
  /// Set for an explicitly local view. Its output can use fewer facts.
  std::optional<va_t> Only;
  /// Every function in the requested scope has been read.
  bool Complete = false;
  /// Session::FunctionListRevision it was last found current at. The
  /// revision also moves where nothing the route reads changes, such as a
  /// function's extent: the functions it was read for are then compared.
  uint64_t Revision = 0;
  /// The entries and names it was read for.
  std::vector<std::pair<va_t, std::string>> Listed;
  /// What was stated of them, which the reader refers to.
  std::shared_ptr<const fast::StatedFunctions> Stated;
  std::optional<fast::FastViewReader> Reader;
  fast::FastViewPages Pages;
  /// Oldest independently prepared page when the foreground cache is full.
  size_t NextPage = 0;
  /// Independent pages are in cache order. A complete view is already
  /// in entry order and needs no separate index.
  llvm::DenseMap<va_t, size_t> ByEntry;
  /// By function, where each line of its text starts, made when a page of
  /// it is first asked for.
  llvm::DenseMap<size_t, std::vector<size_t>> LineStarts;
};

/// The page of the fast text of the function at \p Entry from line
/// \p Offset, at most \p Limit lines, as neverd_ir_view_json() returns it;
/// null with the session's error.
const char *fastViewPage(Session &S, neverd_session_t Handle, va_t Entry,
                         size_t Offset, size_t Limit, bool Local, bool Bounded);

} // namespace sdk
} // namespace neverd

#endif // NEVERD_LIB_SDK_CAPI_FASTVIEW_H

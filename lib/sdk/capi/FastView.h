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
#include "neverd/fast/Limits.h"
#include "neverd/sdk/NeverDCAPISession.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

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

/// Entries that could not supply a page under one particular read policy.
/// Keep only the addresses, for the same lifetime as the function inventory.
class FastViewMisses {
public:
  bool contains(va_t Entry) const { return llvm::is_contained(Entries, Entry); }

  void remember(va_t Entry) {
    if (Entries.size() < fast::limits::kMaxIndependentViewFunctions) {
      Entries.push_back(Entry);
      return;
    }
    Entries[Next] = Entry;
    Next = (Next + 1) % Entries.size();
  }

private:
  llvm::SmallVector<va_t, fast::limits::kMaxIndependentViewFunctions> Entries;
  size_t Next = 0;
};

/// Only the most recently paged function can retain a group index. The
/// same slot may have new contents when its line starts are rebuilt.
struct FastPageWindows {
  struct Span {
    size_t First = SIZE_MAX;
    size_t End = 0;
  };
  size_t Page = 0;
  bool Local = false;
  std::vector<Span> Groups;
};

/// Cached pseudocode for one function inventory. Only the image index can
/// be shared between a local reading and a whole-program view.
struct FastFunctionsView {
  explicit FastFunctionsView(
      std::vector<std::pair<va_t, std::string>> Functions)
      : Listed(std::move(Functions)) {}

  /// Every listed function has been read together.
  bool Complete = false;
  /// Local was populated by the budgeted preview, not an explicit local read.
  bool LocalIsPreview = false;
  /// Session::FunctionListRevision it was last found current at. The
  /// revision also moves where nothing the route reads changes, such as a
  /// function's extent: the functions it was read for are then compared.
  uint64_t Revision = 0;
  /// Reader borrows names from this snapshot, never from the session's
  /// editable function list. Replace the entire view when names change.
  const std::vector<std::pair<va_t, std::string>> Listed;
  /// What was stated of them, which the reader refers to.
  std::shared_ptr<const fast::StatedFunctions> Stated;
  std::optional<fast::FastViewReader> Reader;
  /// Just the most recent local entry. Its text can use fewer facts, so it
  /// must never answer a request for an exact page.
  fast::FastViewPages Local;
  std::vector<size_t> LocalLineStarts;
  fast::FastViewPages Pages;
  /// A preview can run out of instructions even when an independent page
  /// fits. A page needing caller facts may still have a local preview.
  FastViewMisses PreviewMisses;
  FastViewMisses NeedsWhole;
  /// Oldest independently prepared page when the foreground cache is full.
  size_t NextPage = 0;
  /// Independent pages are in cache order. A complete view is already
  /// in entry order and needs no separate index.
  llvm::DenseMap<va_t, size_t> ByEntry;
  /// By function, where each line of its text starts, made when a page of
  /// it is first asked for.
  llvm::DenseMap<size_t, std::vector<size_t>> LineStarts;
  FastPageWindows Windows;
};

/// A bounded page must match Fast. A preview may only stand for itself.
enum class FastPageKind { Fast, Bounded, Local, Preview };

/// The page of the fast text of the function at \p Entry from line
/// \p Offset, at most \p Limit lines, as neverd_ir_view_json() returns it;
/// null with the session's error.
const char *fastViewPage(Session &S, neverd_session_t Handle, va_t Entry,
                         size_t Offset, size_t Limit, FastPageKind Kind);

} // namespace sdk
} // namespace neverd

#endif // NEVERD_LIB_SDK_CAPI_FASTVIEW_H

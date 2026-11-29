//===- X64PagedDispatchFrames.h - Offline PE dispatch frames ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Extend a paged source selection with the dispatcher encoded by each root.
/// The original instruction bodies and paged executor own all runtime effects.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_PIPELINE_X86_X64PAGEDDISPATCHFRAMES_H
#define NEVERD_PIPELINE_X86_X64PAGEDDISPATCHFRAMES_H

#include "neverd/loader/X86/X64DispatchFrame.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Errc.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/JSON.h"

#include <set>
#include <vector>

namespace neverd {
inline constexpr char kX64PagedDispatchFrames[] = "dispatch_frames";

inline llvm::Expected<llvm::json::Array> selectX64PagedDispatchFrames(
    const BinaryImage &Image, llvm::ArrayRef<va_t> Roots,
    std::vector<va_t> &RegionEntries, bool RequireFrames) {
  llvm::json::Array Frames;
  std::set<va_t> Targets;
  for (va_t Root : Roots) {
    const auto Frame = decodeX64DispatchFrame(Image, Root);
    if (!Frame) {
      if (!RequireFrames)
        continue;
      return llvm::createStringError(llvm::errc::invalid_argument,
                                     "dispatch_frames requires an original "
                                     "linked x64 dispatch frame at 0x%s",
                                     llvm::utohexstr(Root).c_str());
    }
    Targets.insert(Frame->Target);
    Frames.push_back(llvm::json::Object{
        {"entry", "0x" + llvm::utohexstr(Root)},
        {"selector", int64_t(Frame->Selector)},
        {"linkage", "0x" + llvm::utohexstr(Frame->Linkage)},
        {"dispatcher", "0x" + llvm::utohexstr(Frame->Target)}});
  }
  RegionEntries.insert(RegionEntries.end(), Targets.begin(), Targets.end());
  return Frames;
}
} // namespace neverd

#endif // NEVERD_PIPELINE_X86_X64PAGEDDISPATCHFRAMES_H

//===- HybridView.h - Views of hybrid PE images -----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The load option that chooses the view of a hybrid PE image, ARM64EC or
/// ARM64X, a load reads (Loader::setHybridView): absent for its native
/// view, AArch64 code, and `x64` for the code an x64 process runs.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_COFF_HYBRIDVIEW_H
#define NEVERD_LOADER_COFF_HYBRIDVIEW_H

namespace neverd::coff_loader {

inline constexpr char kHybridViewKey[] = "hybrid_view";
inline constexpr char kHybridX64View[] = "x64";

} // namespace neverd::coff_loader

#endif // NEVERD_LOADER_COFF_HYBRIDVIEW_H

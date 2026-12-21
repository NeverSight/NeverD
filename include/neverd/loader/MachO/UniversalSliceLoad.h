//===- UniversalSliceLoad.h - Universal Mach-O slice choice ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared loader, CLI and SDK spellings for choosing the slice of a universal
/// Mach-O file a load reads.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_MACHO_UNIVERSALSLICELOAD_H
#define NEVERD_LOADER_MACHO_UNIVERSALSLICELOAD_H

namespace neverd::macho_loader {
/// The load options' key for the slice, by the architecture name its header
/// gives it, and a project input's key for the slice its files describe.
inline constexpr char kSliceKey[] = "macho_slice";
/// What the project files of a slice other than the one read by default are
/// named by, after the input's name and before the slice's.
inline constexpr char kSliceProjectSuffix[] = ".slice-";
} // namespace neverd::macho_loader

#endif // NEVERD_LOADER_MACHO_UNIVERSALSLICELOAD_H

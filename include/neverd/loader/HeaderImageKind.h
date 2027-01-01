//===- HeaderImageKind.h - What headers describe an image -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The kind of an image as the rows of HeaderLibraryImages.def tell it from
/// what its own headers say: the system, and on Linux the C library, whose
/// headers declare the routines the image calls.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_HEADERIMAGEKIND_H
#define NEVERD_LOADER_HEADERIMAGEKIND_H

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ELF/ELFOperatingSystem.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/MachO/DarwinOperatingSystem.h"
#include "neverd/types/HeaderLibrary.h"

#include <cstdint>
#include <optional>

namespace neverd {

/// The kind of \p Image, a PE image of the subsystem \p Subsystem where one
/// is given; none for an image no header library describes.
inline std::optional<types::HeaderImageKind>
headerImageKind(const BinaryImage &Image, std::optional<uint16_t> Subsystem) {
  using types::HeaderImageKind;
  // A Linux EFI stub is not a UEFI application. A vmlinux GNU ABI tag
  // does not identify the user-space C library either.
  if (isLinuxKernelTypeImage(Image))
    return HeaderImageKind::LinuxKernel;
  if (Subsystem)
    if (const std::optional<HeaderImageKind> Kind =
            types::peHeaderImageKind(*Subsystem))
      return Kind;
  if (const std::optional<LinuxLibC> LibC = linuxLibC(Image)) {
#define NEVERD_HEADER_LINUX_LIBC(Library, Kind)                                \
  if (*LibC == LinuxLibC::Library)                                             \
    return HeaderImageKind::Kind;
#include "neverd/types/HeaderLibraryImages.def"
  }
  if (const std::optional<DarwinPlatform> Platform = darwinPlatform(Image)) {
#define NEVERD_HEADER_DARWIN_PLATFORM(Name, Kind)                              \
  if (*Platform == DarwinPlatform::Name)                                       \
    return HeaderImageKind::Kind;
#include "neverd/types/HeaderLibraryImages.def"
  }
  if (const std::optional<ELFSystem> System = elfSystem(Image)) {
#define NEVERD_HEADER_ELF_SYSTEM(Name, Kind)                                   \
  if (*System == ELFSystem::Name)                                              \
    return HeaderImageKind::Kind;
#include "neverd/types/HeaderLibraryImages.def"
  }
  return std::nullopt;
}

} // namespace neverd

#endif // NEVERD_LOADER_HEADERIMAGEKIND_H

//===- MegaDrive.h - Linear Mega Drive cartridge images --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared placement evidence for identifying and loading a linear cartridge.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_RAW_MEGADRIVE_H
#define NEVERD_LIB_LOADER_RAW_MEGADRIVE_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <map>
#include <optional>

namespace neverd::mega_drive {

#define NEVERD_MEGA_DRIVE_FIELD(Id, Value)                                     \
  inline constexpr uint32_t k##Id = Value;
#include "neverd/loader/Raw/RawFingerprints.def"

struct Header {
  va_t Entry;
  llvm::StringRef Diagnostic;
};

/// No match means no system signature. Preserve the reason a recognized
/// cartridge cannot be mapped, without advertising a usable entry for it.
std::optional<Header> readHeader(llvm::ArrayRef<uint8_t> Bytes);

/// The first assigned vector naming each aligned program address. An unused
/// exception slot cannot invalidate an otherwise bootable cartridge.
std::map<va_t, unsigned> readHandlers(llvm::ArrayRef<uint8_t> Bytes);

} // namespace neverd::mega_drive

#endif // NEVERD_LIB_LOADER_RAW_MEGADRIVE_H

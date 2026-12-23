//===- PEHybrid.h - Hybrid PE images ---------------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The CHPE metadata of an ARM64EC or ARM64X image: the machine each range
/// of its code is for, and where its x64 thunks lead in its ARM64EC code.
/// NeverD reads such an image as AArch64 code and leaves its x64 code out.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LOADER_COFF_PEHYBRID_H
#define NEVERD_LOADER_COFF_PEHYBRID_H

#include "neverd/Common.h"

#include "llvm/Object/COFF.h"
#include "llvm/Support/Error.h"

#include <cstdint>

namespace neverd {
struct BinaryImage;
namespace coff_loader {

/// Reads the CHPE metadata of \p Obj into \p Img: HybridMachine, the code
/// map as HybridCodeRanges and the redirection metadata as
/// HybridRedirections. Nothing for an image without the metadata; an error
/// where it names bytes outside the image, a machine of no known kind, or
/// ranges that overlap.
llvm::Error readHybridMetadata(const llvm::object::COFFObjectFile &Obj,
                               BinaryImage &Img, uint64_t ImageBase);

/// The names of ARM64EC's call checkers, which an ARM64EC object calls
/// through as externs.
inline constexpr llvm::StringLiteral HybridCallCheckerNames[] = {
    "__os_arm64x_check_call", "__os_arm64x_check_icall",
    "__os_arm64x_check_icall_cfg"};

/// Records the slots of the auxiliary IAT of \p Obj, a hybrid image whose
/// imports \p Img holds, by the IAT slots they mirror: the IAT directory's
/// layout, from the auxiliary IAT's start. ARM64EC code calls imports
/// through them.
void readHybridImportSlots(const llvm::object::COFFObjectFile &Obj,
                           BinaryImage &Img, uint64_t ImageBase);

/// The address of an entry \p Img names at \p Address: the ARM64EC code an
/// x64 thunk of a hybrid image leads to, or \p Address itself.
va_t hybridEntry(const BinaryImage &Img, va_t Address);

/// Adds to \p Img the exports of the x64 view of \p Obj, an ARM64X image,
/// whose own export table is its native view's: each at the ARM64EC code
/// its thunk leads to, named `#` and its name, as ARM64EC names its code,
/// where the native view exports the name elsewhere.
llvm::Error addHybridViewExports(const llvm::object::COFFObjectFile &Obj,
                                 BinaryImage &Img, uint64_t ImageBase);

} // namespace coff_loader
} // namespace neverd

#endif // NEVERD_LOADER_COFF_PEHYBRID_H

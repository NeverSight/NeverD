//===- DarwinThreadLocal.h - Darwin thread-local descriptors ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The descriptors through which Darwin code reaches its thread-local
/// variables.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_MACHO_DARWINTHREADLOCAL_H
#define NEVERD_LOADER_MACHO_DARWINTHREADLOCAL_H

#include "neverd/Common.h"

namespace neverd {
struct BinaryImage;

/// Whether \p Slot is the thunk of one of the image's thread-local variable
/// descriptors: the first of the three pointer-sized words (thunk, key,
/// offset) of an entry of an S_THREAD_LOCAL_VARIABLES section, which the
/// image binds to `__tlv_bootstrap` and dyld points at `tlv_get_addr` when it
/// loads the image.  Called with the descriptor's address in the first
/// argument register, the thunk returns the address of the calling thread's
/// copy of the variable in the integer result register and changes no other
/// register but the flags and the link register the call writes (LLVM's
/// `TLSCall_64` on x86-64, its TLS call preserved mask on arm64).
bool isDarwinThreadLocalThunkSlot(const BinaryImage &Img, va_t Slot);

} // namespace neverd

#endif // NEVERD_LOADER_MACHO_DARWINTHREADLOCAL_H

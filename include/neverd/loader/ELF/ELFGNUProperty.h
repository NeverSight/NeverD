//===- ELFGNUProperty.h - An ELF image's GNU properties ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// What the GNU property note of an ELF image says its code was built with.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ELF_ELFGNUPROPERTY_H
#define NEVERD_LOADER_ELF_ELFGNUPROPERTY_H

#include "neverd/loader/BinaryImage.h"

#include <cstdint>

namespace neverd {

/// The x86 features every object of \p Image was built with, as its GNU
/// property note (PT_GNU_PROPERTY) says (GNU_PROPERTY_X86_FEATURE_1_AND):
/// GNU_PROPERTY_X86_FEATURE_1_IBT where every function an indirect branch
/// may reach starts with `endbr`. Zero for an image that names none, and
/// for a note that is malformed.
uint32_t elfX86FeatureAnd(const BinaryImage &Image);

} // namespace neverd

#endif // NEVERD_LOADER_ELF_ELFGNUPROPERTY_H

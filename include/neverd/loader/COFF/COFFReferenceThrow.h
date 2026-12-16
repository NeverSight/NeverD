//===- COFFReferenceThrow.h - PE32 base reference catches -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// An unadjusted base reference to a thrown object. This does not authorize
/// a by-value copy, an escaping exception or eliding a destructor.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_COFF_COFFREFERENCETHROW_H
#define NEVERD_LOADER_COFF_COFFREFERENCETHROW_H

#include "neverd/Common.h"

#include <cstdint>
#include <optional>

namespace neverd {
struct BinaryImage;
namespace coff_loader {

struct X86BaseReferenceThrow {
  va_t ObjectType;
  va_t BaseType;
  uint32_t Size;
  va_t Destructor;
};

std::optional<X86BaseReferenceThrow>
getCheckedX86BaseReferenceThrow(const BinaryImage &Img, va_t Address);

} // namespace coff_loader
} // namespace neverd

#endif // NEVERD_LOADER_COFF_COFFREFERENCETHROW_H

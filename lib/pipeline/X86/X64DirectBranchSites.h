//===- X64DirectBranchSites.h - Direct branches to chosen code -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The x86-64 direct branch encodings an image's executable bytes hold that
/// reach chosen code, whether or not a lifted function holds them.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_PIPELINE_X86_X64DIRECTBRANCHSITES_H
#define NEVERD_LIB_PIPELINE_X86_X64DIRECTBRANCHSITES_H

#include "neverd/Common.h"

#include <set>
#include <vector>

namespace neverd {
struct BinaryImage;

/// A direct branch encoding found in executable bytes.
struct X64DirectBranchSite {
  /// The address of its opcode byte, past any prefix.
  va_t Opcode = 0;
  va_t Target = 0;
  /// A call, not a jump.
  bool Call = false;
};

/// Every position of \p Img's executable bytes that encodes a call, jump or
/// conditional jump by displacement to one of \p Targets, or a call or jump
/// through a RIP-relative constant code slot holding one
/// (BinaryImage::ConstantCodeSlots).  Bytes inside other instructions and
/// data count too: the result holds every such branch and may hold more.
std::vector<X64DirectBranchSite>
findX64DirectBranchSites(const BinaryImage &Img, const std::set<va_t> &Targets);

} // namespace neverd

#endif // NEVERD_LIB_PIPELINE_X86_X64DIRECTBRANCHSITES_H

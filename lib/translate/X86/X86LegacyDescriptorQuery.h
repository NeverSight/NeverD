//===- X86LegacyDescriptorQuery.h - Protected table queries ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read-only selector visibility and descriptor values over owned paged RAM.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_TRANSLATE_X86_X86LEGACYDESCRIPTORQUERY_H
#define NEVERD_LIB_TRANSLATE_X86_X86LEGACYDESCRIPTORQUERY_H

#include "neverd/translate/X86/X86DescriptorQuery.h"
#include "neverd/translate/X86/X86LegacySegmentExecution.h"

#include "llvm/Support/Error.h"

#include <cstdint>

namespace neverd::translate::detail {

using X86LegacyDescriptorQuery = X86DescriptorQuery;
using X86LegacyDescriptorQueryResult = X86DescriptorQueryResult;

inline llvm::Expected<X86DescriptorQueryResult>
queryLegacyDescriptor(const X86LegacySegmentState &S, X86PagedMemory &M,
                      X86DescriptorQuery Q, uint16_t Selector) {
  return queryX86Descriptor({S.GDTRBase, S.LDTR.Base, S.GDTRLimit, S.LDTR.Limit,
                             S.CPL, S.LDTR.Unusable, true},
                            M, Q, Selector);
}

} // namespace neverd::translate::detail

#endif // NEVERD_LIB_TRANSLATE_X86_X86LEGACYDESCRIPTORQUERY_H

//===- PartialSource.h - Instruction-local pseudocode ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SDK_CAPI_PARTIALSOURCE_H
#define NEVERD_LIB_SDK_CAPI_PARTIALSOURCE_H

#include "neverd/Common.h"

#include <string>
#include <utility>
#include <vector>

namespace neverd {
struct PipelineFunctionAudit;

namespace sdk {
struct Session;

/// A reading aid, not a C definition. A row's byte offset and original
/// address allow navigation without inventing an IR operation or sequence.
struct PartialSource {
  std::string Text;
  std::vector<std::pair<size_t, va_t>> Rows;
};

PartialSource renderPartialSource(Session &S,
                                  const PipelineFunctionAudit &Audit);

} // namespace sdk
} // namespace neverd

#endif // NEVERD_LIB_SDK_CAPI_PARTIALSOURCE_H

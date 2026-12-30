//===- ProcessReportStream.h - In-tree process reports ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Borrow a completed process report in the CLI without creating an owned
/// JSON string. This same-build bridge is not part of the public C API.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SDK_CAPI_PROCESSREPORTSTREAM_H
#define NEVERD_LIB_SDK_CAPI_PROCESSREPORTSTREAM_H

#include "neverd/sdk/NeverDCAPITypes.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>
#include <optional>

namespace llvm {
class raw_ostream;
}

namespace neverd::emulation {
enum class ProcessStopReason;
}

namespace neverd::sdk {

struct ProcessReportView {
  emulation::ProcessStopReason Stop;
  std::optional<uint32_t> ExitStatus;
  llvm::function_ref<bool(llvm::raw_ostream &)> WriteJSON;
};

/// Publish runs synchronously only after successful setup and execution.
/// It must not retain the view or reenter the session. If WriteJSON returns
/// false, discard the output. Setup and serialization failures return false
/// from withProcessReport and set the session error.
NEVERD_API bool
withProcessReport(neverd_session_t Sess, const char *Path, const char *Profile,
                  const char *OptionsJSON,
                  llvm::function_ref<void(const ProcessReportView &)> Publish);

} // namespace neverd::sdk

#endif // NEVERD_LIB_SDK_CAPI_PROCESSREPORTSTREAM_H

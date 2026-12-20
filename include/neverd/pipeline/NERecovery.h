//===- NERecovery.h - C for a 16-bit NE entry -----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Project the AX result of the module entry or an exported routine to
/// portable C. Refuse the entire request if any reached path is unsupported.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PIPELINE_NERECOVERY_H
#define NEVERD_PIPELINE_NERECOVERY_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <optional>
#include <string>

namespace neverd {

llvm::Expected<std::string>
recoverNEWordSource(llvm::ArrayRef<uint8_t> File,
                    std::optional<uint16_t> Ordinal = std::nullopt);

} // namespace neverd

#endif // NEVERD_PIPELINE_NERECOVERY_H

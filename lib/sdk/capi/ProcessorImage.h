//===- ProcessorImage.h - Session-bound processor plugins -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_CAPI_PROCESSORIMAGE_H
#define NEVERD_SDK_CAPI_PROCESSORIMAGE_H

#include "../plugin/PluginRuntime.h"

#include "neverd/support/BinaryLoading.h"

#include "llvm/Support/JSON.h"

#include <map>
#include <memory>
#include <optional>
#include <string>

namespace neverd::sdk {

struct Session;

/// Only original processor PCs live here. The state ABI used to emit C is
/// never a native architecture, a fallback decoder, or an editable image.
struct ProcessorImage {
  struct Instruction {
    unsigned Size;
    std::string Text;
    std::string Unsupported;
    llvm::StringRef Flow;
    std::optional<va_t> Target;
  };
  std::unique_ptr<ProcessorMapping> Mapping;
  bool Lift = false;
  bool GraphOnly = false;
  llvm::json::Object Reports;
  bool BigEndian = false;
  std::map<va_t, va_t> Ranges;
  /// Spelling and boundaries from the very callbacks that built the
  /// selected function. Published only after complete validation.
  std::map<va_t, Instruction> Instructions;
};

llvm::Expected<BinaryImage>
loadProcessorImage(Session &S, const std::filesystem::path &Path,
                   const LoaderChoice &Choice,
                   std::shared_ptr<ProcessorImage> &Processor);

bool prepareProcessorView(Session &S, va_t Entry, llvm::StringRef Stage);

llvm::Expected<std::string> processorDisassemblyText(Session &S, va_t Start);

/// Linear disassembly, or a page of checked reachable instructions when
/// Entry is present. Unlifted instructions may only appear in linear mode.
llvm::Expected<llvm::json::Value>
processorDisassembly(Session &S, va_t Start, int Limit, unsigned Options,
                     std::optional<va_t> Entry = std::nullopt);

} // namespace neverd::sdk

#endif // NEVERD_SDK_CAPI_PROCESSORIMAGE_H

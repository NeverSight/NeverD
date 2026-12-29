//===- WindowsPrintf.h - Win32 and Win64 printf calls ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// C argument projection for Win32 and Win64 printf calls.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_WINDOWSPRINTF_H
#define NEVERD_BACKEND_C_WINDOWSPRINTF_H

#include "neverd/Common.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/WindowsPrintf.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace neverd {
struct BinaryImage;

namespace c_detail {

struct PrintfOperand {
  unsigned Bytes = 0;
  bool Pointer = false;
  /// Only a constant expression, never a load, call or computed value.
  std::optional<va_t> Immediate;
};

struct WindowsPrintfCall {
  size_t Printed;
  size_t Fixed = 0;
  std::vector<libc::WindowsPrintfArgument> Tail;

  const libc::WindowsPrintfArgument *argument(size_t I) const {
    return I >= Fixed && I - Fixed < Tail.size() ? &Tail[I - Fixed] : nullptr;
  }
};

/// Recover a source argument list without changing the machine call or the
/// stores that set up its stack area. A failed proof keeps the original call.
WindowsPrintfCall
windowsPrintfCall(const BinaryImage *Image, llvm::StringRef Callee,
                  size_t Count, llvm::function_ref<PrintfOperand(size_t)> At);

/// The consumer can choose the signedness of a raw integer read, not its
/// width. A pointer conversion still needs an actual C pointer argument.
inline std::optional<bool>
printfIntegerSign(const libc::WindowsPrintfArgument &Expected, unsigned Bytes) {
  if (Expected.Bytes != Bytes || libc::isPointerType(Expected.Type))
    return std::nullopt;
  return Expected.Type == "int32_t" || Expected.Type == "int64_t";
}

/// No declared parameter converts an unnamed argument to the type va_arg
/// reads. Even a null pointer has to be passed as a pointer, not as int 0.
inline std::string printfArgument(const libc::WindowsPrintfArgument &Expected,
                                  const std::string &Value,
                                  bool PointerSpelling) {
  const bool Bridge = PointerSpelling != libc::isPointerType(Expected.Type);
  return "(" + std::string(Expected.Type) + ")" +
         (Bridge ? "(uintptr_t)" : "") + "(" + Value + ")";
}

} // namespace c_detail
} // namespace neverd

#endif // NEVERD_BACKEND_C_WINDOWSPRINTF_H

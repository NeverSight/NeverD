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
  bool Address = false;
};

struct WindowsPrintfCall {
  struct Argument : libc::WindowsPrintfArgument {
    size_t Operand;
    bool Split;
  };

  /// Indices and the exclusive end refer to the original operands. A
  /// split Win32 integer has just one entry, at its low word.
  size_t Printed;
  size_t Fixed = 0;
  std::vector<Argument> Tail;

  const Argument *argument(size_t I) const;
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

/// Preserve the type named by the conversion after obtaining the
/// signed or unsigned value of the right width.
inline std::string
printfTypedArgument(const libc::WindowsPrintfArgument &Expected,
                    const std::string &Value) {
  if (!Expected.IsLong)
    return Value;
  return (Expected.Type == "int32_t" ? "(long)(" : "(unsigned long)(") + Value +
         ")";
}

/// No declared parameter converts an unnamed argument to the type va_arg
/// reads. Even a null pointer has to be passed as a pointer, not as int 0.
inline std::string printfArgument(const libc::WindowsPrintfArgument &Expected,
                                  const std::string &Value,
                                  bool PointerSpelling) {
  const bool Bridge = PointerSpelling != libc::isPointerType(Expected.Type);
  return printfTypedArgument(Expected, "(" + std::string(Expected.Type) + ")" +
                                           (Bridge ? "(uintptr_t)" : "") + "(" +
                                           Value + ")");
}

/// The low word is at the lower address on x86. Convert it to unsigned
/// before widening so its sign cannot set bits in the high word.
inline std::string printfWordPair(const WindowsPrintfCall::Argument &Expected,
                                  const std::string &Low,
                                  const std::string &High) {
  std::string Bits =
      "((uint32_t)(" + Low + ") | ((uint64_t)(uint32_t)(" + High + ") << 32))";
  return Expected.Type == "int64_t" ? "(int64_t)" + Bits : Bits;
}

} // namespace c_detail
} // namespace neverd

#endif // NEVERD_BACKEND_C_WINDOWSPRINTF_H

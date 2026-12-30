//===- Win32Cxx.h - Closed registration-chain C++ functions ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A whole, checked PE32 C++ body for the two source writers.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_X86_WIN32CXX_H
#define NEVERD_LIB_BACKEND_C_X86_WIN32CXX_H

#include "neverd/Common.h"

#include <optional>
#include <string>

namespace neverd {
struct BinaryImage;
namespace c_stub {

/// LLVM C can expose the original clauses to a C++ reader while retaining
/// the closed transfers for a C compiler.
enum class Win32CxxSyntax { C, Cxx, Both };

struct Win32CxxBody {
  // The caller supplies this word from its existing image storage.
  va_t Word = 0;
  std::string Text;
  std::string render(const std::string &Address) const;
};

std::optional<Win32CxxBody>
win32CxxBody(const BinaryImage &Image, va_t Entry, unsigned Arguments,
             Win32CxxSyntax Syntax = Win32CxxSyntax::Cxx);

} // namespace c_stub
} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_X86_WIN32CXX_H

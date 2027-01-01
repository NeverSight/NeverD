//===- X86LinuxNativeFrame.h - Physical Linux transfers --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Source-only projection for linked transfers without a C call frame.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_IR_MED_X86_X86LINUXNATIVEFRAME_H
#define NEVERD_IR_MED_X86_X86LINUXNATIVEFRAME_H

#include "neverd/Common.h"

#include "llvm/ADT/StringRef.h"

#include <string>

namespace neverd {
struct BinaryImage;

/// A linked VERW operand in .entry.text is a word, not a callable entry.
bool x86LinuxVerwSelector(const BinaryImage &Image, va_t Entry,
                          llvm::StringRef Name);

/// Physical helper whose single C argument arrives in ECX, not EAX.
/// An empty result supplies neither an entry contract nor a body.
std::string i386LinuxECXFrame(const BinaryImage &Image, va_t Entry,
                              llvm::StringRef Name);

/// Empty for ordinary entries or an unproved physical interface.
std::string x86LinuxNativeFrame(const BinaryImage &Image, va_t Entry,
                                llvm::StringRef Name);
} // namespace neverd

#endif // NEVERD_IR_MED_X86_X86LINUXNATIVEFRAME_H

//===- Win32CxxFrame.h - Fixed PE32 C++ frames and callees ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Contracts for the machine operations around a registration-chain body.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_X86_WIN32CXXFRAME_H
#define NEVERD_LIB_BACKEND_C_X86_WIN32CXXFRAME_H

#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <optional>

namespace neverd::c_stub::win32_cxx {

struct Code {
  const BinaryImage &Image;
  va_t PC;

  const uint8_t *read(unsigned Size) const;
  bool take(llvm::ArrayRef<uint8_t> Bytes);
  uint32_t word();
  va_t target();
};

struct Frame {
  va_t Body = 0;
  va_t Cookie = 0;
  int Bottom = 0;
  int Top = 0;
  int Bias = 0;
  bool CheckOnReturn = false;
  bool LoadsFirstArgument = false;
  bool ReservedArguments = false;
  // A Clang frame with fixed outgoing slots reserves two words for the
  // throw call. Neither word can also serve as a recovered local.
  static constexpr int OutgoingBytes = 8;
  bool local(int Offset, int Size) const {
    return Size > 0 &&
           Offset >= Bottom + (ReservedArguments ? OutgoingBytes : 0) &&
           Offset <= int64_t(Top) - Size;
  }

  static std::optional<Frame> read(const BinaryImage &Image,
                                   const ExceptionFunction &Function);
  bool finish(Code Cursor) const;
  bool enterCatch(Code &Cursor) const;
  bool resume(Code &Cursor) const;
};

struct Constructor {
  enum Kind { Word, WithBase } Shape;
  enum Source { Stack, EDX, Immediate } Argument;
  uint32_t Value = 0;
  bool PreservesECX = false;
};

std::optional<Constructor> constructor(Code Cursor);
bool emptyDestructor(Code Cursor);
va_t incrementWord(Code Cursor);

struct Cleanup {
  int Slot;
  va_t Word;
};
std::optional<Cleanup> cleanup(Code Cursor, const Frame &Layout);

} // namespace neverd::c_stub::win32_cxx

#endif // NEVERD_LIB_BACKEND_C_X86_WIN32CXXFRAME_H

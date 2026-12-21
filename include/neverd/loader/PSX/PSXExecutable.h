//===- PSXExecutable.h - PlayStation executables ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read a PS-X EXE, the executable of the original PlayStation: a header of
/// 0x800 bytes that names where execution starts, the value the global
/// pointer starts with, the address the program's bytes are loaded at and
/// how many follow the header, the region the system fills with zeros and
/// where the stack starts, and then the program. Every address and size the
/// header gives is checked against the file and against each other; a
/// header the file does not hold whole, or an entry outside the program,
/// fails to read.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_PSX_PSXEXECUTABLE_H
#define NEVERD_LOADER_PSX_PSXEXECUTABLE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <string>

namespace neverd::psx {

/// Where the program's bytes start in the file: past the header.
inline constexpr uint32_t kProgramOffset = 0x800;

struct Executable {
  /// Where execution starts, and what the global pointer (r28) starts with,
  /// zero for nothing.
  uint32_t Entry = 0;
  uint32_t GlobalPointer = 0;
  /// The address the program's bytes are loaded at, and how many there are.
  uint32_t ProgramAddress = 0;
  uint32_t ProgramSize = 0;
  /// The region the system fills with zeros, empty for none.
  uint32_t ZeroFillAddress = 0;
  uint32_t ZeroFillSize = 0;
  /// The stack pointer (r29) and frame pointer (r30) start at the base plus
  /// the offset; a zero base leaves them as the caller had them.
  uint32_t StackBase = 0;
  uint32_t StackOffset = 0;
  /// The text the header carries after its fields, as a licensed program's
  /// names the region it is for.
  std::string Marker;
};

/// Whether \p Bytes start with the ID of a PS-X EXE header ("PS-X EXE").
bool hasPSXHeader(llvm::ArrayRef<uint8_t> Bytes);

/// Read the PS-X EXE \p Bytes.
llvm::Expected<Executable> readPSX(llvm::ArrayRef<uint8_t> Bytes);

} // namespace neverd::psx

#endif // NEVERD_LOADER_PSX_PSXEXECUTABLE_H

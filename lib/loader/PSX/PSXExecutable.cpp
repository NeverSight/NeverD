//===- PSXExecutable.cpp - PlayStation executables ------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read a PS-X EXE header. Its fields are little-endian words.
//===----------------------------------------------------------------------===//

#include "neverd/loader/PSX/PSXExecutable.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <cstring>

namespace neverd::psx {
namespace {

constexpr char kID[] = "PS-X EXE";
constexpr unsigned kIDBytes = 8;
// The header's fields, by their offsets from its start.
constexpr unsigned kEntryAt = 0x10;
constexpr unsigned kGlobalPointerAt = 0x14;
constexpr unsigned kProgramAddressAt = 0x18;
constexpr unsigned kProgramSizeAt = 0x1C;
constexpr unsigned kZeroFillAddressAt = 0x28;
constexpr unsigned kZeroFillSizeAt = 0x2C;
constexpr unsigned kStackBaseAt = 0x30;
constexpr unsigned kStackOffsetAt = 0x34;
constexpr unsigned kMarkerAt = 0x4C;

llvm::Error failure(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "PS-X EXE: " + Message);
}

std::string hex(uint64_t Value) {
  return "0x" + llvm::utohexstr(Value, /*LowerCase=*/false);
}

uint32_t word(llvm::ArrayRef<uint8_t> Bytes, unsigned At) {
  return llvm::support::endian::read32le(Bytes.data() + At);
}

} // namespace

bool hasPSXHeader(llvm::ArrayRef<uint8_t> Bytes) {
  return Bytes.size() >= kIDBytes &&
         std::memcmp(Bytes.data(), kID, kIDBytes) == 0;
}

llvm::Expected<Executable> readPSX(llvm::ArrayRef<uint8_t> Bytes) {
  if (!hasPSXHeader(Bytes))
    return failure("the file does not start with PS-X EXE");
  if (Bytes.size() < kProgramOffset)
    return failure("the file holds " + llvm::Twine(Bytes.size()) +
                   " bytes, fewer than the header's " +
                   llvm::Twine(kProgramOffset));
  Executable E;
  E.Entry = word(Bytes, kEntryAt);
  E.GlobalPointer = word(Bytes, kGlobalPointerAt);
  E.ProgramAddress = word(Bytes, kProgramAddressAt);
  E.ProgramSize = word(Bytes, kProgramSizeAt);
  E.ZeroFillAddress = word(Bytes, kZeroFillAddressAt);
  E.ZeroFillSize = word(Bytes, kZeroFillSizeAt);
  E.StackBase = word(Bytes, kStackBaseAt);
  E.StackOffset = word(Bytes, kStackOffsetAt);
  const uint64_t ProgramEnd = uint64_t(E.ProgramAddress) + E.ProgramSize;
  if (E.ProgramSize == 0)
    return failure("the header names no program bytes");
  if (E.ProgramSize > Bytes.size() - kProgramOffset)
    return failure("the program's " + hex(E.ProgramSize) +
                   " bytes run past the end of the file");
  if (ProgramEnd > UINT32_MAX + uint64_t(1))
    return failure("the program at " + hex(E.ProgramAddress) +
                   " ends past the address space");
  if (E.Entry < E.ProgramAddress || E.Entry >= ProgramEnd || E.Entry % 4)
    return failure("the entry " + hex(E.Entry) +
                   " is no instruction of the program at " +
                   hex(E.ProgramAddress));
  if (E.ZeroFillSize) {
    const uint64_t FillEnd = uint64_t(E.ZeroFillAddress) + E.ZeroFillSize;
    if (FillEnd > UINT32_MAX + uint64_t(1))
      return failure("the region filled with zeros ends past the address "
                     "space");
    if (E.ZeroFillAddress < ProgramEnd && FillEnd > E.ProgramAddress)
      return failure("the region filled with zeros at " +
                     hex(E.ZeroFillAddress) + " lies over the program");
  }
  // The marker: printable text up to a zero or the program.
  for (unsigned At = kMarkerAt; At < kProgramOffset && Bytes[At]; ++At) {
    if (!llvm::isPrint(Bytes[At]))
      break;
    E.Marker.push_back(static_cast<char>(Bytes[At]));
  }
  return E;
}

} // namespace neverd::psx

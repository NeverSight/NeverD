//===- ESPAppImage.h - Espressif app images ---------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read an app image of an Espressif chip, as its bootloader loads it from
/// flash: a header that names the chip, the entry and how many segments
/// follow, each segment's load address and size before its bytes, a checksum
/// of the segments' bytes, and a SHA-256 digest of all of it where the
/// header says one is appended. The reader takes the chips whose code is
/// Xtensa, ESP32, ESP32-S2 and ESP32-S3, and checks every segment against
/// the chip's memory map, the checksum and the digest; an image that fails
/// any check fails to read.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ESP_ESPAPPIMAGE_H
#define NEVERD_LOADER_ESP_ESPAPPIMAGE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <string>
#include <vector>

namespace neverd::esp {

/// What a segment of the chip's memory holds, by the bus its address is on.
enum class Memory : uint8_t {
  /// Code: the instruction bus, mapped from flash or internal RAM.
  Code,
  /// Read-only data mapped from flash.
  Constant,
  /// Data in RAM.
  Data,
  /// RAM that the instruction and the data bus both reach at the same
  /// addresses, so that a segment there may hold code or data.
  SharedRAM,
};

/// The instruction set of a chip's cores.
enum class Cores : uint8_t {
  /// Xtensa LX6 or LX7, which ESP-IDF builds for the windowed ABI.
  Xtensa,
  /// RISC-V with the M and C extensions and the CSR instructions.
  RV32IMC,
  /// RISC-V with the M, A and C extensions and the CSR instructions.
  RV32IMAC,
};

struct Segment {
  uint32_t Address = 0;
  uint32_t Size = 0;
  /// Where its bytes start in the file.
  uint32_t FileOffset = 0;
  Memory Kind = Memory::Data;
};

struct AppImage {
  /// The chip's ID in the extended header: 0 for ESP32, 2 for ESP32-S2, 5
  /// for ESP32-C3, 9 for ESP32-S3, 12 for ESP32-C2, 13 for ESP32-C6 and 16
  /// for ESP32-H2.
  uint16_t Chip = 0;
  uint32_t Entry = 0;
  std::vector<Segment> Segments;
  bool DigestAppended = false;
  /// What the app's description, at the start of its read-only data, names
  /// it, empty where it has none.
  std::string Project;
  std::string Version;
};

/// The name of chip \p Chip, as "ESP32-S3", or empty for one the reader
/// does not take.
const char *chipName(uint16_t Chip);

/// The instruction set of chip \p Chip's cores, which the reader takes.
Cores coresOf(uint16_t Chip);

/// Whether \p Bytes start with an app image header the reader takes: the
/// magic byte, a segment count, a known chip and the extended header's
/// reserved bytes clear.
bool hasAppImageHeader(llvm::ArrayRef<uint8_t> Bytes);

/// Read the app image \p Bytes.
llvm::Expected<AppImage> readAppImage(llvm::ArrayRef<uint8_t> Bytes);

/// Whether \p Bytes read as an app image: its header and every check of
/// readAppImage hold, so a raw file that only starts the same way is not
/// taken for one.
bool isAppImage(llvm::ArrayRef<uint8_t> Bytes);

} // namespace neverd::esp

#endif // NEVERD_LOADER_ESP_ESPAPPIMAGE_H

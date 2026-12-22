//===- ESPImageLoader.h - Espressif app images ------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Load an ESP app image as its bootloader loads it: each segment at its
/// address, code where the chip's instruction bus reads it, constants where
/// its flash is mapped for data, and execution starting at the entry. The
/// cores of the ESP32, ESP32-S2 and ESP32-S3 are Xtensa LX6 and LX7, whose
/// code ESP-IDF builds for the windowed ABI; those of the ESP32-C2, C3, C6
/// and H2 are RISC-V, whose code it builds for the integer ABI.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ESP_ESPIMAGELOADER_H
#define NEVERD_LOADER_ESP_ESPIMAGELOADER_H

#include "neverd/loader/BinaryImage.h"

namespace neverd {

class ESPImageLoader final : public Loader {
public:
  llvm::Expected<BinaryImage> load(const std::filesystem::path &Path) override;
  llvm::Expected<BinaryImage> loadBuffer(llvm::MemoryBufferRef Buffer) override;
};

} // namespace neverd

#endif // NEVERD_LOADER_ESP_ESPIMAGELOADER_H

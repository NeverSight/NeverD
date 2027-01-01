//===- RawFingerprints.cpp - Structures that name a binary file's code ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// Readers of the structures RawFingerprints.def lists.  Each reads the start
// of a binary file and names the processor its code runs on and where.
//
//===----------------------------------------------------------------------===//

#include "../AArch64LinuxKallsyms.h"
#include "GameBoyAdvance.h"
#include "MegaDrive.h"

#include "neverd/loader/Raw/CortexM.h"
#include "neverd/loader/Raw/ISAIdentify.h"

namespace neverd {
namespace {

std::optional<RawFingerprint> readLinuxArm64Image(llvm::ArrayRef<uint8_t> Bytes,
                                                  llvm::StringRef Name,
                                                  llvm::StringRef Processor) {
  if (!linux_arm64::flatBootEntry(Bytes))
    return std::nullopt;
  // Boot starts at the branch itself. text_offset is not a load address.
  return RawFingerprint{Name, Processor};
}

std::optional<RawFingerprint> readGameBoyAdvance(llvm::ArrayRef<uint8_t> Bytes,
                                                 llvm::StringRef Name,
                                                 llvm::StringRef Processor) {
  if (!gba::hasCartridgeHeader(Bytes))
    return std::nullopt;
  return RawFingerprint{Name, Processor, gba::kBase, gba::kBase};
}

std::optional<RawFingerprint> readMegaDriveROM(llvm::ArrayRef<uint8_t> Bytes,
                                               llvm::StringRef Name,
                                               llvm::StringRef Processor) {
  const auto ROM = mega_drive::readHeader(Bytes);
  if (!ROM || !ROM->Diagnostic.empty())
    return std::nullopt;
  return RawFingerprint{Name, Processor, ROM->Entry};
}

/// An ARMv6-M/ARMv7-M vector table opens the image: it names Thumb, the
/// Reset handler and, with the image's own addresses, where the image runs
/// (CortexM.h).
std::optional<RawFingerprint>
readCortexMVectorTable(llvm::ArrayRef<uint8_t> Bytes, llvm::StringRef Name,
                       llvm::StringRef Processor) {
  const auto Placement = placeCortexMImage(Bytes);
  if (!Placement)
    return std::nullopt;
  RawFingerprint Found;
  Found.Name = Name;
  Found.Processor = Processor;
  Found.Entry = Placement->Entry;
  Found.Base = Placement->Base;
  return Found;
}

} // namespace

std::optional<RawFingerprint>
readRawFingerprint(llvm::ArrayRef<uint8_t> Bytes) {
#define NEVERD_RAW_FINGERPRINT(Id, Name, Processor)                            \
  if (auto Found = read##Id(Bytes, Name, Processor))                           \
    return Found;
#include "neverd/loader/Raw/RawFingerprints.def"
  return std::nullopt;
}

} // namespace neverd

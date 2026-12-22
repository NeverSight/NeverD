//===- ESPImageLoader.cpp - Espressif app images --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Map an ESP app image's segments and name its entry.
//===----------------------------------------------------------------------===//

#include "neverd/loader/ESP/ESPImageLoader.h"

#include "neverd/Limits.h"
#include "neverd/loader/ESP/ESPAppImage.h"
#include "neverd/loader/FunctionDiscovery.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Path.h"

namespace neverd {
namespace {

// What the loader names the entry: as IDA names the entry of an image no
// symbol names.
constexpr llvm::StringLiteral kEntryName = "start";

const char *segmentName(esp::Memory Kind) {
  switch (Kind) {
  case esp::Memory::Code:
    return "code";
  case esp::Memory::Constant:
    return "constants";
  case esp::Memory::Data:
    return "data";
  case esp::Memory::SharedRAM:
    return "ram";
  }
  return "data";
}

} // namespace

llvm::Expected<BinaryImage>
ESPImageLoader::load(const std::filesystem::path &Path) {
  auto Buffer = readFileBuffer(Path, BinaryFormat::Raw, Progress);
  if (!Buffer)
    return Buffer.takeError();
  return loadBuffer((*Buffer)->getMemBufferRef());
}

llvm::Expected<BinaryImage>
ESPImageLoader::loadBuffer(llvm::MemoryBufferRef Buffer) {
  BinaryImage Img;
  initializeImage(Buffer, Img, BinaryFormat::Raw, true, Progress);
  llvm::Expected<esp::AppImage> App = esp::readAppImage(Img.Raw);
  if (!App)
    return App.takeError();
  switch (esp::coresOf(App->Chip)) {
  case esp::Cores::Xtensa:
    // ESP-IDF builds the Xtensa chips' code for the windowed ABI.
    Img.Arch = Arch::XTENSA;
    break;
  case esp::Cores::RV32IMAC:
    Img.RISCV.Atomic = true;
    [[fallthrough]];
  case esp::Cores::RV32IMC:
    // The RISC-V chips have no floating-point unit: ESP-IDF builds their
    // code for the integer ABI.
    Img.Arch = Arch::RISCV32;
    Img.RISCV.Multiply = true;
    Img.RISCV.Compressed = true;
    Img.RISCV.Zicsr = true;
    break;
  }
  Img.Bits = Bitness::Bits32;
  Img.Entry = App->Entry;
  // ESP-IDF builds the chips' code for the C conventions of its ELF files.
  Img.ConventionFormat = BinaryFormat::ELF;
  Img.IsRelocatable = false;
  Img.LoadsAtLinkAddress = true;
  Img.Base = UINT64_MAX;
  const llvm::ArrayRef<uint8_t> File(Img.Raw);
  for (const esp::Segment &S : App->Segments) {
    auto &Seg = Img.Segments.emplace_back();
    auto &Sec = Img.Sections.emplace_back();
    Seg.Name = Sec.Name = Sec.SegmentName =
        std::string(segmentName(S.Kind)) + "_" +
        llvm::utohexstr(S.Address, /*LowerCase=*/true);
    Seg.VA = Sec.VA = S.Address;
    Seg.Size = Sec.Size = S.Size;
    Seg.FileOff = Sec.FileOff = S.FileOffset;
    Seg.FileSz = Sec.FileSz = S.Size;
    Seg.Flags = Sec.Flags =
        S.Kind == esp::Memory::Code
            ? SegmentFlags::Readable | SegmentFlags::Executable
        : S.Kind == esp::Memory::Constant ? SegmentFlags::Readable
        : S.Kind == esp::Memory::SharedRAM
            ? SegmentFlags::Readable | SegmentFlags::Writable |
                  SegmentFlags::Executable
            : SegmentFlags::Readable | SegmentFlags::Writable;
    const auto Bytes = File.slice(S.FileOffset, S.Size);
    copyImageBytes(Bytes, Seg.Data, Progress);
    copyImageBytes(Bytes, Sec.Data, Progress);
    Img.Base = std::min<uint64_t>(Img.Base, S.Address);
  }
  Img.addSymbol(kEntryName, Img.Entry, 0, /*IsFunc=*/true);
  runPostLoadDiscovery(
      Img,
      "esp: loaded " +
          llvm::sys::path::filename(Buffer.getBufferIdentifier()).str(),
      Progress);
  return Img;
}

} // namespace neverd

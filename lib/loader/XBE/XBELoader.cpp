//===- XBELoader.cpp - Original Xbox executables --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Map an XBE image's headers and sections, bind its kernel table and name
/// its entry.
//===----------------------------------------------------------------------===//

#include "neverd/loader/XBE/XBELoader.h"

#include "neverd/Limits.h"
#include "neverd/loader/COFF/COFFLoaderUtils.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/loader/XBE/XBEModule.h"

#include "llvm/Support/Path.h"

#include <algorithm>

namespace neverd {
namespace {

// What the loader names the headers it maps and the entry: the entry as
// IDA names the entry of an image no symbol names.
constexpr llvm::StringLiteral kHeadersName = "XBE headers";
constexpr llvm::StringLiteral kEntryName = "start";

} // namespace

llvm::Expected<BinaryImage> XBELoader::load(const std::filesystem::path &Path) {
  auto Buffer = readFileBuffer(Path, BinaryFormat::Raw, Progress);
  if (!Buffer)
    return Buffer.takeError();
  return loadBuffer((*Buffer)->getMemBufferRef());
}

llvm::Expected<BinaryImage>
XBELoader::loadBuffer(llvm::MemoryBufferRef Buffer) {
  BinaryImage Img;
  initializeImage(Buffer, Img, BinaryFormat::Raw, true, Progress);
  llvm::Expected<xbe::Module> Module = xbe::readXBE(Img.Raw);
  if (!Module)
    return Module.takeError();
  Img.Arch = Arch::X86;
  Img.Bits = Bitness::Bits32;
  Img.Base = Module->Base;
  Img.Entry = Module->Entry;
  // Microsoft's compilers built it, for Windows' conventions.
  Img.ConventionFormat = BinaryFormat::COFF;
  Img.IsRelocatable = false;
  const llvm::ArrayRef<uint8_t> File(Img.Raw);
  const auto Map = [&](llvm::StringRef Name, va_t VA, uint64_t Size,
                       uint64_t FileOff, uint64_t FileSize,
                       SegmentFlags Flags) {
    auto &Seg = Img.Segments.emplace_back();
    auto &Sec = Img.Sections.emplace_back();
    Seg.Name = Sec.Name = Sec.SegmentName = Name.str();
    Seg.VA = Sec.VA = VA;
    Seg.Size = Sec.Size = Size;
    Seg.FileOff = Sec.FileOff = FileOff;
    Seg.FileSz = Sec.FileSz = FileSize;
    Seg.Flags = Sec.Flags = Flags;
    const auto Bytes = File.slice(FileOff, FileSize);
    copyImageBytes(Bytes, Seg.Data, Progress);
    copyImageBytes(Bytes, Sec.Data, Progress);
    // The system fills what the file does not hold with zeros.
    if (Size > FileSize && Size <= limits::kMaxSegmentZeroFill)
      Seg.Data.resize(Size, 0);
  };
  Map(kHeadersName, Module->Base, Module->HeadersSize, 0, Module->HeadersSize,
      SegmentFlags::Readable);
  for (const xbe::Section &S : Module->Sections) {
    if (!S.VirtualSize)
      continue;
    SegmentFlags Flags = SegmentFlags::Readable;
    if (S.Flags & xbe::section_flags::Writable)
      Flags = Flags | SegmentFlags::Writable;
    if (S.Flags & xbe::section_flags::Executable)
      Flags = Flags | SegmentFlags::Executable;
    Map(S.Name, S.VirtualAddress, S.VirtualSize, S.RawAddress,
        std::min(S.RawSize, S.VirtualSize), Flags);
  }
  // Each slot of the kernel table holds, once the system loads the image,
  // the address of the routine its ordinal names.
  for (const xbe::KernelImport &Kernel : Module->KernelImports) {
    Import Bound;
    Bound.Module = xbe::kKernelModule.str();
    Bound.Ordinal = Kernel.Ordinal;
    Bound.Name = coff_loader::ordinalImportName(Img.Arch, xbe::kKernelModule,
                                                Kernel.Ordinal);
    Bound.IATAddr = Kernel.Slot;
    Img.Imports.push_back(std::move(Bound));
  }
  Img.addSymbol(kEntryName, Img.Entry, 0, /*IsFunc=*/true);
  runPostLoadDiscovery(
      Img,
      "xbe: loaded " +
          llvm::sys::path::filename(Buffer.getBufferIdentifier()).str(),
      Progress);
  return Img;
}

} // namespace neverd

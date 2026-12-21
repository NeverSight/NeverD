//===- PSXLoader.cpp - PlayStation executables ----------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Map a PS-X EXE's program and zero-filled region, and name its entry.
//===----------------------------------------------------------------------===//

#include "neverd/loader/PSX/PSXLoader.h"

#include "neverd/Limits.h"
#include "neverd/loader/ELF/MIPSImageMetadata.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/loader/PSX/PSXExecutable.h"

#include "llvm/Support/Path.h"

namespace neverd {
namespace {

// What the loader names what it maps and the entry: the entry as IDA names
// the entry of an image no symbol names.
constexpr llvm::StringLiteral kProgramName = "program";
constexpr llvm::StringLiteral kZeroFillName = "zero fill";
constexpr llvm::StringLiteral kEntryName = "start";

} // namespace

llvm::Expected<BinaryImage> PSXLoader::load(const std::filesystem::path &Path) {
  auto Buffer = readFileBuffer(Path, BinaryFormat::Raw, Progress);
  if (!Buffer)
    return Buffer.takeError();
  return loadBuffer((*Buffer)->getMemBufferRef());
}

llvm::Expected<BinaryImage>
PSXLoader::loadBuffer(llvm::MemoryBufferRef Buffer) {
  BinaryImage Img;
  initializeImage(Buffer, Img, BinaryFormat::Raw, true, Progress);
  llvm::Expected<psx::Executable> Exe = psx::readPSX(Img.Raw);
  if (!Exe)
    return Exe.takeError();
  Img.Arch = Arch::MIPS32EL;
  Img.Bits = Bitness::Bits32;
  Img.Base = Exe->ProgramAddress;
  Img.Entry = Exe->Entry;
  // The compilers for the console followed the o32 conventions, those of
  // System V.
  Img.ConventionFormat = BinaryFormat::ELF;
  Img.IsRelocatable = false;
  Img.LoadsAtLinkAddress = true;
  // A MIPS I processor: the historical ISA, with no release of MIPS32.
  MIPSImageMetadata MIPS;
  MIPS.ABI = MIPSABI::O32;
  MIPS.ISARevision = 0;
  MIPS.HistoricalISA = 1;
  if (Exe->GlobalPointer)
    MIPS.EntryGP = Exe->GlobalPointer;
  Img.MIPS = std::move(MIPS);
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
    if (Size > FileSize && Size <= limits::kMaxSegmentZeroFill)
      Seg.Data.resize(Size, 0);
  };
  // The program's code and data share the console's memory, which code may
  // write.
  Map(kProgramName, Exe->ProgramAddress, Exe->ProgramSize, psx::kProgramOffset,
      Exe->ProgramSize,
      SegmentFlags::Readable | SegmentFlags::Writable |
          SegmentFlags::Executable);
  if (Exe->ZeroFillSize)
    Map(kZeroFillName, Exe->ZeroFillAddress, Exe->ZeroFillSize, 0, 0,
        SegmentFlags::Readable | SegmentFlags::Writable);
  Img.addSymbol(kEntryName, Img.Entry, 0, /*IsFunc=*/true);
  runPostLoadDiscovery(
      Img,
      "psx: loaded " +
          llvm::sys::path::filename(Buffer.getBufferIdentifier()).str(),
      Progress);
  return Img;
}

} // namespace neverd

//===- MachOFileset.cpp - Images of a Mach-O file set -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "MachOFileset.h"

#include "MachODyldFixups.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Limits.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/MachO.h"
#include "llvm/Object/MachO.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace neverd::macho_loader {

namespace {

using llvm::object::MachOObjectFile;

llvm::Error malformed(const llvm::Twine &Why) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "macho: file set: " + Why);
}

/// A segment of the collection: where its bytes lie in the file.
struct Region {
  va_t VA = 0;
  uint64_t Size = 0;
  uint64_t FileOff = 0;
  uint64_t FileSize = 0;
};

std::vector<Region> collectionRegions(const MachOObjectFile &Obj) {
  std::vector<Region> Regions;
  for (const auto &LC : Obj.load_commands()) {
    if (LC.C.cmd == llvm::MachO::LC_SEGMENT_64 &&
        LC.C.cmdsize >= sizeof(llvm::MachO::segment_command_64)) {
      const auto Seg = Obj.getSegment64LoadCommand(LC);
      Regions.push_back({Seg.vmaddr, Seg.vmsize, Seg.fileoff, Seg.filesize});
    } else if (LC.C.cmd == llvm::MachO::LC_SEGMENT &&
               LC.C.cmdsize >= sizeof(llvm::MachO::segment_command)) {
      const auto Seg = Obj.getSegmentLoadCommand(LC);
      Regions.push_back({Seg.vmaddr, Seg.vmsize, Seg.fileoff, Seg.filesize});
    }
  }
  return Regions;
}

/// The file offset of the \p Bytes bytes at \p VA, where a segment of the
/// collection holds them in the file.
std::optional<uint64_t> fileOffsetOf(llvm::ArrayRef<Region> Regions, va_t VA,
                                     uint64_t Bytes) {
  for (const Region &R : Regions)
    if (VA >= R.VA && VA - R.VA <= R.FileSize &&
        R.FileSize - (VA - R.VA) >= Bytes)
      return R.FileOff + (VA - R.VA);
  return std::nullopt;
}

/// Whether \p Img maps all of the \p Bytes bytes at \p VA in one segment.
bool mapsWhole(const BinaryImage &Img, va_t VA, uint64_t Bytes) {
  const Segment *Seg = Img.getSegmentFor(VA);
  return Seg && VA - Seg->VA <= Seg->Data.size() &&
         Seg->Data.size() - (VA - Seg->VA) >= Bytes;
}

} // namespace

bool isFileset(const MachOObjectFile &Obj) {
  return (Obj.is64Bit() ? Obj.getHeader64().filetype
                        : Obj.getHeader().filetype) == llvm::MachO::MH_FILESET;
}

llvm::Expected<std::vector<FilesetEntry>>
filesetEntries(const MachOObjectFile &Obj) {
  std::vector<FilesetEntry> Entries;
  const uint64_t FileSize = Obj.getData().size();
  for (const auto &LC : Obj.load_commands()) {
    if (LC.C.cmd != llvm::MachO::LC_FILESET_ENTRY)
      continue;
    if (LC.C.cmdsize < sizeof(llvm::MachO::fileset_entry_command))
      return malformed("an LC_FILESET_ENTRY is shorter than its fields");
    const auto Cmd = Obj.getFilesetEntryLoadCommand(LC);
    const uint32_t IdAt = Cmd.entry_id.offset;
    if (IdAt < sizeof(llvm::MachO::fileset_entry_command) ||
        IdAt >= LC.C.cmdsize)
      return malformed("an LC_FILESET_ENTRY names its id outside itself");
    const llvm::StringRef Rest(LC.Ptr + IdAt, LC.C.cmdsize - IdAt);
    const size_t End = Rest.find('\0');
    if (End == llvm::StringRef::npos || End == 0)
      return malformed("an LC_FILESET_ENTRY's id is empty or unterminated");
    if (Cmd.fileoff >= FileSize)
      return malformed("the image " + Rest.take_front(End) +
                       " has its header past the end of the file");
    Entries.push_back({Rest.take_front(End).str(), Cmd.vmaddr, Cmd.fileoff});
  }
  if (Entries.empty())
    return malformed("it names no image");
  return Entries;
}

llvm::Expected<FilesetEntry>
chooseFilesetEntry(llvm::ArrayRef<FilesetEntry> Entries,
                   const archive::MemberChoice &Choice) {
  const auto Ids = [&] {
    std::string Names;
    for (const FilesetEntry &E : Entries)
      Names += (Names.empty() ? "" : ", ") + E.Id;
    return Names;
  };
  if (Choice.Index) {
    if (*Choice.Index >= Entries.size())
      return malformed("it has " + llvm::Twine(Entries.size()) +
                       " images; there is no image " +
                       llvm::Twine(*Choice.Index));
    return Entries[*Choice.Index];
  }
  const FilesetEntry *Found = nullptr;
  for (const FilesetEntry &E : Entries)
    if (E.Id == Choice.Name) {
      if (Found)
        return malformed("two of its images have the id " + Choice.Name +
                         "; choose one by its position");
      Found = &E;
    }
  if (!Found)
    return malformed("it has no image " + Choice.Name + "; its images are " +
                     Ids());
  return *Found;
}

llvm::Error applyKernelCollectionFixups(const MachOObjectFile &Collection,
                                        llvm::ArrayRef<uint8_t> File,
                                        BinaryImage &Img) {
  std::optional<llvm::MachO::linkedit_data_command> Fixups;
  for (const auto &LC : Collection.load_commands()) {
    if (LC.C.cmd != llvm::MachO::LC_DYLD_CHAINED_FIXUPS)
      continue;
    if (LC.C.cmdsize < sizeof(llvm::MachO::linkedit_data_command))
      return malformed("its LC_DYLD_CHAINED_FIXUPS is too short");
    if (Fixups)
      return malformed("it has two LC_DYLD_CHAINED_FIXUPS");
    Fixups = Collection.getLinkeditDataLoadCommand(LC);
  }
  if (!Fixups)
    return llvm::Error::success();
  const uint64_t DataOff = Fixups->dataoff;
  const uint64_t DataEnd = DataOff + Fixups->datasize;
  if (DataEnd > File.size() ||
      Fixups->datasize < sizeof(llvm::MachO::dyld_chained_fixups_header))
    return malformed("its chained fixups lie outside the file");

  const std::vector<Region> Regions = collectionRegions(Collection);
  // Targets count from the collection's lowest address; segment starts from
  // the address of the segment that holds its header, at file offset 0.
  // The two differ where a hibernation segment comes first.
  va_t TargetBase = InvalidVA;
  std::optional<va_t> HeaderVA;
  for (const Region &R : Regions) {
    if (R.Size)
      TargetBase = std::min(TargetBase, R.VA);
    if (R.FileOff == 0 && R.FileSize)
      HeaderVA = R.VA;
  }
  if (TargetBase == InvalidVA || !HeaderVA)
    return malformed("no segment maps its header");

  llvm::MachO::dyld_chained_fixups_header Header;
  std::memcpy(&Header, File.data() + DataOff, sizeof(Header));
  if (Header.fixups_version != 0)
    return malformed("its chained fixups are of version " +
                     llvm::Twine(Header.fixups_version));
  const uint64_t Starts = DataOff + Header.starts_offset;
  if (Header.starts_offset < sizeof(Header) || Starts + 4 > DataEnd)
    return malformed("its chained fixups name no segment starts");
  uint32_t SegCount;
  std::memcpy(&SegCount, File.data() + Starts, sizeof(SegCount));
  if (Starts + 4 + uint64_t(SegCount) * 4 > DataEnd)
    return malformed("its segment starts run past the chained fixups");

  constexpr size_t StartsHeader =
      offsetof(llvm::MachO::dyld_chained_starts_in_segment, page_start);
  for (uint32_t S = 0; S < SegCount; ++S) {
    uint32_t Info;
    std::memcpy(&Info, File.data() + Starts + 4 + uint64_t(S) * 4,
                sizeof(Info));
    if (!Info)
      continue;
    const uint64_t At = Starts + Info;
    if (At + StartsHeader > DataEnd)
      return malformed("a segment's starts run past the chained fixups");
    llvm::MachO::dyld_chained_starts_in_segment Seg;
    std::memcpy(&Seg, File.data() + At, StartsHeader);
    if (Seg.size < StartsHeader || At + Seg.size > DataEnd ||
        StartsHeader + uint64_t(Seg.page_count) * 2 > Seg.size)
      return malformed("a segment's starts run past their size");
    unsigned Stride;
    if (Seg.pointer_format == llvm::MachO::DYLD_CHAINED_PTR_64_KERNEL_CACHE)
      Stride = 4;
    else if (Seg.pointer_format ==
             llvm::MachO::DYLD_CHAINED_PTR_X86_64_KERNEL_CACHE)
      Stride = 1;
    else
      return malformed("its chained fixups have pointer format " +
                       llvm::Twine(Seg.pointer_format) +
                       ", which is no kernel cache's");
    const uint32_t PageSize = Seg.page_size ? Seg.page_size : 0x1000;
    for (uint16_t P = 0; P < Seg.page_count; ++P) {
      uint16_t Start;
      std::memcpy(&Start, File.data() + At + StartsHeader + uint64_t(P) * 2,
                  sizeof(Start));
      if (Start == llvm::MachO::DYLD_CHAINED_PTR_START_NONE)
        continue;
      if (Start & llvm::MachO::DYLD_CHAINED_PTR_START_MULTI)
        return malformed("a page of its chained fixups has several starts, "
                         "which no 64-bit format has");
      va_t Loc =
          *HeaderVA + Seg.segment_offset + uint64_t(P) * PageSize + Start;
      for (uint32_t Guard = 0;; ++Guard) {
        if (Guard >= limits::loader::
                         kMachOChainedFixupsParseChainedFixupsRebasesGuardLimit)
          return malformed("a chain of its fixups does not end");
        const std::optional<uint64_t> Off = fileOffsetOf(Regions, Loc, 8);
        if (!Off)
          return malformed("a chain of its fixups leaves its segments at 0x" +
                           llvm::utohexstr(Loc));
        uint64_t Raw;
        std::memcpy(&Raw, File.data() + *Off, sizeof(Raw));
        // dyld_chained_ptr_64_kernel_cache_rebase: target 30, cacheLevel 2,
        // diversity 16, addrDiv 1, key 2, next 12, isAuth 1.
        const uint64_t Target = Raw & ((uint64_t(1) << 30) - 1);
        const unsigned Level = (Raw >> 30) & 3;
        const unsigned Next = (Raw >> 51) & 0xFFF;
        if (Level != 0)
          return malformed("the pointer at 0x" + llvm::utohexstr(Loc) +
                           " leads into another kernel collection, of level " +
                           llvm::Twine(Level) + ", which NeverD does not read");
        const va_t Value = TargetBase + Target;
        if (mapsWhole(Img, Loc, 8)) {
          detail::clearLocalPointerClassification(Img, Loc);
          if (Raw >> 63) {
            MachOAuthenticatedPointer Auth;
            Auth.Target = Value;
            Auth.EncodedValue = Raw;
            Auth.Diversity = static_cast<uint16_t>((Raw >> 32) & 0xFFFF);
            Auth.AddressDiversity = (Raw >> 48) & 1;
            Auth.Key = static_cast<uint8_t>((Raw >> 49) & 3);
            Img.MachOAuthenticatedPointers.emplace(Loc, std::move(Auth));
          } else {
            detail::recordAbsolutePointerSlot(Img, Loc, Value);
            Img.patchPtr(Loc, Value);
            Img.MachOResolvedChainedPointerSlots.insert(Loc);
          }
        }
        if (!Next)
          break;
        Loc += uint64_t(Next) * Stride;
      }
    }
  }
  Img.MachOHasChainedFixups = true;
  return llvm::Error::success();
}

} // namespace neverd::macho_loader

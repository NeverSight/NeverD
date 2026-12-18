//===- LinuxFileMappings.cpp - Placement and private file mappings -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// mmap placement, MAP_FIXED replacement and private mappings of catalogue
/// files, following do_mmap and the page cache's view of a private file
/// mapping: bytes up to the end of the file, zeros after it in the last
/// page, and no access to pages wholly past it.
///
//===----------------------------------------------------------------------===//

#include "LinuxMemory.h"

#include "llvm/Support/FormatVariadic.h"

namespace neverd::emulation::linux_model {
namespace {
uint64_t errorValue(uint64_t Errno) { return uint64_t(0) - Errno; }
} // namespace

llvm::Expected<LinuxMemory::Placement>
LinuxMemory::place(const ProcessServiceEvent &Event, uint64_t Size,
                   ProcessResult &Result) {
  const uint64_t Hint = Event.Arguments[0];
  if (!(Event.Arguments[3] & MapFixed)) {
    auto Address = placement(Hint, Size);
    if (!Address)
      return Address.takeError();
    if (!*Address)
      return Placement{0, errorValue(NoMemory)};
    return Placement{**Address};
  }
  // __get_unmapped_area refuses a fixed range past the user limit, then an
  // unaligned address, then one below mmap_min_addr.
  if (!validRange(Hint, Size))
    return Placement{0, errorValue(NoMemory)};
  if (Hint % PageSize)
    return Placement{0, errorValue(InvalidArgument)};
  if (Hint < MinimumAddress)
    return Placement{0, errorValue(PermissionDenied)};
  // Linux would replace these too; their owners cannot retire them here.
  if ((Hint < GuardEnd && Hint + Size > GuardBase) ||
      firstDeviceByte(Hint, Hint + Size) || overlapsGPUObject(Hint, Size)) {
    Result.Stop = ProcessStopReason::UnsupportedService;
    Result.Diagnostic = MemoryFixedOverlap;
    return Placement{0, 0, true};
  }
  return Placement{Hint, 0, false, true};
}

llvm::Expected<bool> LinuxMemory::replace(const Placement &Where,
                                          uint64_t Size) {
  if (!Where.Fixed)
    return true;
  // mmap_region checks the address space limit with the replaced pages
  // released and restores them when it fails; only a later failure leaves
  // the range empty.
  auto Ranges = Space.mappings();
  if (!Ranges)
    return Ranges.takeError();
  uint64_t Replaced = 0;
  for (const auto &Range : *Ranges) {
    const uint64_t Begin = std::max(Where.Address, Range.Address);
    const uint64_t End =
        std::min(Where.Address + Size, Range.Address + Range.Size);
    if (Begin < End)
      Replaced += End - Begin;
  }
  const uint64_t Kept = Space.mappedBytes() - Replaced;
  if (Kept > Limit || Size > Limit - Kept)
    return false;
  auto Removed = unmapPages(Where.Address, Size);
  if (!Removed)
    return Removed.takeError();
  return true;
}

llvm::Expected<std::optional<uint64_t>>
LinuxMemory::mapAnonymous(const ProcessServiceEvent &Event,
                          ProcessResult &Result) {
  const auto [Hint, Length, Protection, Flags, FD, Offset] = Event.Arguments;
  if (!Length || Offset % PageSize)
    return std::optional<uint64_t>(errorValue(InvalidArgument));
  // The memory budget is checked where mmap_region checks its limits, after
  // every address check.
  auto Size = roundSize(Length);
  if (!Size)
    return std::optional<uint64_t>(errorValue(NoMemory));
  auto Where = place(Event, *Size, Result);
  if (!Where)
    return Where.takeError();
  if (Where->Stopped)
    return std::nullopt;
  if (Where->Error)
    return std::optional<uint64_t>(Where->Error);
  auto Replaced = replace(*Where, *Size);
  if (!Replaced)
    return Replaced.takeError();
  if (!*Replaced)
    return std::optional<uint64_t>(errorValue(NoMemory));
  auto Mapped = mapPages(Where->Address, *Size, permissions(Protection));
  if (!Mapped)
    return Mapped.takeError();
  if (*Mapped)
    setMergeable(Where->Address, *Size, false);
  return std::optional<uint64_t>(*Mapped ? Where->Address
                                         : errorValue(NoMemory));
}

llvm::Expected<std::optional<uint64_t>>
LinuxMemory::mapFile(const ProcessServiceEvent &Event,
                     llvm::ArrayRef<uint8_t> File, uint64_t SizeLimit,
                     std::optional<uint64_t> AccessError,
                     ProcessResult &Result) {
  const auto [Hint, Length, Protection, Flags, FD, Offset] = Event.Arguments;
  if (!supportedProtection(Protection) ||
      (Flags & ~uint64_t(MapFixed | MapDenyWrite | MapNoReserve)) !=
          MapPrivate) {
    Result.Stop = ProcessStopReason::UnsupportedService;
    Result.Diagnostic =
        llvm::formatv(MemoryOperation, Event.Number, Protection, Flags).str();
    return std::nullopt;
  }
  if (!Length || Offset % PageSize)
    return std::optional<uint64_t>(errorValue(InvalidArgument));
  auto Size = roundSize(Length);
  if (!Size)
    return std::optional<uint64_t>(errorValue(NoMemory));
  auto Where = place(Event, *Size, Result);
  if (!Where)
    return Where.takeError();
  if (Where->Stopped)
    return std::nullopt;
  if (Where->Error)
    return std::optional<uint64_t>(Where->Error);
  // After placement, file_mmap_ok bounds the last mapped byte by the file
  // kind's largest offset; do_mmap then checks the open mode and whether the
  // file can be mapped at all.
  if (*Size > SizeLimit || Offset / PageSize > (SizeLimit - *Size) / PageSize)
    return std::optional<uint64_t>(errorValue(ValueOverflow));
  if (AccessError)
    return std::optional<uint64_t>(*AccessError);
  auto Replaced = replace(*Where, *Size);
  if (!Replaced)
    return Replaced.takeError();
  if (!*Replaced)
    return std::optional<uint64_t>(errorValue(NoMemory));
  auto Mapped = mapFilePages(Where->Address, *Size, File, Offset,
                             permissions(Protection));
  if (!Mapped)
    return Mapped.takeError();
  return std::optional<uint64_t>(*Mapped ? Where->Address
                                         : errorValue(NoMemory));
}

llvm::Expected<bool> LinuxMemory::mapFilePages(uint64_t Address, uint64_t Size,
                                               llvm::ArrayRef<uint8_t> File,
                                               uint64_t Offset,
                                               unsigned Permissions) {
  auto RAM = Space.physicalMemory();
  if (Space.mappedBytes() > Limit || Size > Limit - Space.mappedBytes() ||
      RAM->allocatedBytes() > Limit || Size > Limit - RAM->allocatedBytes())
    return false;
  // Allocate every owner before publishing a page; a predictable shortage has
  // no effects.
  std::vector<std::shared_ptr<MemoryRegion>> Pages;
  Pages.reserve(Size / PageSize);
  for (uint64_t At = 0; At < Size; At += PageSize) {
    auto Region = RAM->allocate(PageSize);
    if (!Region) {
      auto E = Region.takeError();
      if (!E.isA<GuestMemoryLimitError>())
        return std::move(E);
      llvm::consumeError(std::move(E));
      return false;
    }
    Pages.push_back(std::move(*Region));
  }
  for (uint64_t Index = 0; Index < Pages.size(); ++Index) {
    const uint64_t At = Address + Index * PageSize;
    const uint64_t From = Offset + Index * PageSize;
    if (auto E = Space.mapRegion(At, Pages[Index], 0, PageSize,
                                 Read | Write | UserAccessible))
      return std::move(E);
    if (From >= File.size()) {
      if (auto E = Space.protect(At, PageSize, UserAccessible))
        return std::move(E);
      BeyondFilePages.insert(At);
      continue;
    }
    if (auto E = Space.write(
            At,
            File.slice(From, std::min<uint64_t>(PageSize, File.size() - From))))
      return std::move(E);
    if (auto E = Space.protect(At, PageSize, Permissions))
      return std::move(E);
  }
  // Private file pages are not anonymous allocations, so madvise DONTNEED,
  // which would reread the file, keeps refusing them.
  setMergeable(Address, Size, false);
  return true;
}
} // namespace neverd::emulation::linux_model

//===- LinuxRemap.cpp - Private anonymous memory resizing ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "LinuxMemory.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::emulation::linux_model {
llvm::Expected<std::optional<uint64_t>>
LinuxMemory::remap(const ProcessServiceEvent &Event, ProcessResult &Result) {
  const auto [Source, Before, After, Flags, Hint, Unused] = Event.Arguments;
  const bool MayMove = Flags & RemapMayMove;
  const bool Fixed = Flags & RemapFixed;
  const bool Keep = Flags & RemapDontUnmap;
  auto Error = [](uint64_t Code) {
    return std::optional<uint64_t>(uint64_t(0) - Code);
  };
  auto Unsupported = [&](const char *Reason) -> std::optional<uint64_t> {
    Result.Stop = ProcessStopReason::UnsupportedService;
    Result.Diagnostic = Reason;
    return std::nullopt;
  };
  const uint64_t Old = roundSize(Before).value_or(0);
  const uint64_t New = roundSize(After).value_or(0);
  if (Flags & ~(RemapMayMove | RemapFixed | RemapDontUnmap) ||
      Source % PageSize || !New || ((Fixed || Keep) && !MayMove) ||
      (Keep && Before != After))
    return Error(InvalidArgument);
  if (!validRange(Source, Old))
    return Error(BadAddress);
  const uint64_t End = Source + Old;
  if (Fixed || Keep) {
    if (Hint % PageSize || !validRange(Hint, New) ||
        (Source < Hint + New && Hint < End))
      return Error(InvalidArgument);
  }

  auto Ranges = Space.mappings();
  if (!Ranges)
    return Ranges.takeError();
  auto Mapping =
      std::find_if(Ranges->begin(), Ranges->end(), [&](const auto &M) {
        return Source >= M.Address && Source - M.Address < M.Size;
      });
  if (Mapping == Ranges->end())
    return Error(BadAddress);
  // Allocation provenance is independent of access permissions. Neither
  // an image page nor a private copy of a file becomes anonymous via mprotect.
  auto Owned = [&](uint64_t Begin, uint64_t Limit) {
    return std::any_of(
        AnonymousAllocationRanges.begin(), AnonymousAllocationRanges.end(),
        [&](const auto &R) { return R.first <= Begin && Limit <= R.second; });
  };
  if (!Owned(Source, Source + 1))
    return Unsupported("mremap requires private anonymous pages");
  if (!Old)
    return Error(InvalidArgument);
  if (!Fixed && !Keep && Old == New)
    return std::optional<uint64_t>(Source);
  if (End > Mapping->Address + Mapping->Size || !Owned(Source, End)) {
    if (New > Old)
      return Error(BadAddress);
    return Unsupported("mremap across distinct mappings is unmodeled");
  }
  const uint64_t HeapEnd = *roundSize(ProgramBreak);
  if (Source < HeapEnd && MinimumBreak < End)
    return Unsupported("mremap of the program break is unmodeled");

  // A differently named or differently advised subrange is a separate VMA.
  uint64_t Name = 0;
  for (const auto &N : AnonymousVMANames) {
    if (N.End <= Source || N.Begin >= End)
      continue;
    if (N.Begin > Source || N.End < End)
      return Unsupported("mremap across anonymous names is unmodeled");
    Name = N.Name;
  }
  const bool Mergeable = isMergeable(Source);
  for (const auto &[Begin, Limit] : MergeableRanges)
    if (Begin < End && Source < Limit && (Source < Begin || Limit < End))
      return Unsupported("mremap across different KSM policies is unmodeled");

  uint64_t Target = Source;
  if (Fixed) {
    if (Hint < MinimumAddress)
      return Error(PermissionDenied);
    Target = Hint;
    if ((Hint < GuardEnd && GuardBase < Hint + New) ||
        (Hint < HeapEnd && MinimumBreak < Hint + New))
      return Unsupported("mremap onto stack or program break is unmodeled");
    for (const auto &M : *Ranges) {
      const auto Begin = std::max(Hint, M.Address);
      const auto Limit = std::min(Hint + New, M.Address + M.Size);
      if (Begin < Limit && !Owned(Begin, Limit))
        return Unsupported("mremap can only replace private anonymous pages");
    }
  } else {
    bool Move = Keep;
    if (New > Old) {
      auto Tail = placement(End, New - Old);
      if (!Tail)
        return Tail.takeError();
      Move = !*Tail || **Tail != End;
    }
    if (Move) {
      if (!MayMove)
        return Error(NoMemory);
      auto Gap = placement(Keep ? Hint : 0, New);
      if (!Gap)
        return Gap.takeError();
      if (!*Gap)
        return Error(NoMemory);
      Target = **Gap;
    }
  }

  auto Names = keptAnonymousVMANames(AnonymousVMANames, Target, New);
  if (!Keep)
    Names = keptAnonymousVMANames(Names, Source, Old);
  if (Name)
    Names.push_back({Target, Target + New, Name});
  if (!normalizeNames(Names))
    return Unsupported("anonymous VMA name metadata budget exhausted");

  // Reserve only growth or the zero replacement for DONTUNMAP. A move
  // retains the original physical owners, including inaccessible pages.
  const auto Common = std::min(Old, New);
  std::vector<MemorySlice> Fresh;
  auto Ready = allocatePages(Keep ? Old : New - Common, Fresh);
  if (!Ready)
    return Ready.takeError();
  if (!*Ready)
    return Error(NoMemory);
  const auto Permissions = Mapping->Permissions;
  if (Target != Source) {
    auto Retained = Space.pinBacking(Source, Common);
    if (!Retained)
      return Retained.takeError();
    if (Fixed)
      if (auto Removed = unmapPages(Target, New); !Removed)
        return Removed.takeError();
    if (auto Removed = unmapPages(Source, Old); !Removed)
      return Removed.takeError();
    if (auto E = publishPages(Target, Permissions, Retained->slices()))
      return std::move(E);
  } else if (Old > New) {
    if (auto Removed = unmapPages(Source + New, Old - New); !Removed)
      return Removed.takeError();
  }
  if (!Fresh.empty())
    if (auto E =
            publishPages(Keep ? Source : Target + Common, Permissions, Fresh))
      return std::move(E);
  setMergeable(Target, New, Mergeable);
  if (Keep)
    setMergeable(Source, Old, Mergeable);
  AnonymousVMANames = std::move(Names);
  return std::optional<uint64_t>(Target);
}
} // namespace neverd::emulation::linux_model

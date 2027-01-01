//===- AArch64LinuxKernel.cpp - arm64 Linux patchable branches -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Resolves linked arm64 Linux alternatives and the ABI of named cache
/// routines.
///
//===----------------------------------------------------------------------===//

#include "neverd/loader/AArch64LinuxKernel.h"

#include "AArch64LinuxEFI.h"
#include "AArch64LinuxKallsyms.h"

#include "neverd/Limits.h"
#include "neverd/libc/LinuxKernelNoReturn.h"
#include "neverd/loader/AArch64LinuxTrace.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/object/PELayout.h"
#include "neverd/object/SectionNames.h"
#include "neverd/support/AArch64LinuxBug.h"
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ISAEncoding.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/ELF.h"

#include <algorithm>
#include <iterator>
#include <memory>
#include <optional>

namespace neverd {

const uint8_t *linux_arm64::fileBytes(const BinaryImage &Image, va_t Address,
                                      uint64_t Size, bool Code) {
  const Segment *Segment = Image.getSegmentFor(Address);
  if (!Segment || (Code && !Segment->isExecutable()))
    return nullptr;
  const uint64_t Offset = Address - Segment->VA;
  if (!rangeInBounds(Offset, Size,
                     std::min<uint64_t>(Segment->FileSz, Segment->Data.size())))
    return nullptr;
  return Segment->Data.data() + Offset;
}

namespace {
using linux_arm64::fileBytes;

constexpr size_t MagicOffset = 0x38;
constexpr uint32_t ImageMagic = 0x644d5241;
constexpr unsigned RecordSize = 12;
constexpr unsigned VerboseBugSize = 12;

bool hasImageMagic(const BinaryImage &Image, va_t Header) {
  if (Header > InvalidVA - MagicOffset)
    return false;
  const uint8_t *Word = Image.readVA(Header + MagicOffset, 4);
  return Word && readLE<uint32_t>(Word) == ImageMagic;
}

std::optional<va_t> relativeAddress(va_t Field, int64_t Offset) {
  const auto Bits = static_cast<uint64_t>(Offset);
  if (Offset < 0 ? Field < uint64_t(0) - Bits : Field > InvalidVA - Bits)
    return std::nullopt;
  return Field + Bits;
}

using PatchRanges = std::vector<std::pair<va_t, va_t>>;

// The gap, argument and general data exclusions form nested sets.
// Collect their differences so that a common address is sorted only once.
struct PendingPatches {
  PatchRanges Gaps, Callbacks, ThreadPointers, Control;
  std::optional<PatchRanges> TraceData;
  unsigned AcquireCapability = 0;

  enum class Patch { Other, ThreadPointer, LinearCallback, AcquireLoad };
  void excludeData(va_t Begin, va_t End, Patch Kind = Patch::Other) {
    if (Kind == Patch::ThreadPointer)
      ThreadPointers.emplace_back(Begin, End);
    else if (Kind == Patch::LinearCallback)
      Callbacks.emplace_back(Begin, End);
    else
      Gaps.emplace_back(Begin, End);
    if (TraceData && Kind != Patch::AcquireLoad)
      TraceData->emplace_back(Begin, End);
  }

  linux_arm64::AlternativeExclusions finish();
};

void readJumpTable(const BinaryImage &Image, va_t Start, va_t End,
                   AArch64LinuxKernelMetadata &Metadata,
                   PendingPatches *Excluded = nullptr) {
  constexpr unsigned EntrySize = 16;
  const uint64_t Size = End - Start;
  if (Start >= End || Start % 8 || Size % EntrySize)
    return;
  const uint8_t *Records = fileBytes(Image, Start, Size);
  if (!Records)
    return;
  auto &Jumps = Metadata.JumpLabels;
  Jumps.reserve(Size / EntrySize);
  // A rejected selector must not turn its NOP into evidence of a
  // stable path. Keep doubtful sites out of the embedded proofs.
  const auto Reject = [&](va_t Site) {
    if (Excluded) {
      Excluded->Control.emplace_back(Site, Site + 4);
      Excluded->excludeData(Site, Site + 4);
    }
  };
  for (uint64_t I = 0; I < Size; I += EntrySize) {
    const uint8_t *Bytes = Records + I;
    const va_t Record = Start + I;
    const auto Site = relativeAddress(Record, readLE<int32_t>(Bytes));
    const auto Target = relativeAddress(Record + 4, readLE<int32_t>(Bytes + 4));
    const auto Key = relativeAddress(Record + 8, readLE<int64_t>(Bytes + 8));
    if (!Site || !Target || !Key || ((*Site | *Target) & 3) ||
        *Target == *Site || *Target == *Site + 4 ||
        !Image.getSegmentFor(*Key & ~va_t(3)) ||
        !fileBytes(Image, *Target, 4, true) ||
        Metadata.isReplacementStorage(*Site))
      continue;
    const uint8_t *Code = fileBytes(Image, *Site, 4, true);
    if (!Code)
      continue;
    const uint32_t Word = readLE<uint32_t>(Code);
    const bool Taken = branch::A64BranchOrLink.matches(Word) && !(Word >> 31);
    const auto Delta = aarch64::addressDisplacement<28>(*Site, *Target);
    if (!Delta || (Taken ? branch::a64BranchDisplacement(Word) != *Delta
                         : Word != 0xd503201f))
      continue;
    if (Metadata.isReplacementStorage(*Target)) {
      Reject(*Site);
      continue;
    }
    Jumps.push_back({*Site, *Target, *Key, Record, Taken});
  }
  llvm::sort(Jumps,
             [](const auto &L, const auto &R) { return L.Site < R.Site; });
  size_t Kept = 0;
  for (size_t I = 0; I < Jumps.size();) {
    size_t Next = I + 1;
    while (Next < Jumps.size() && Jumps[Next].Site == Jumps[I].Site)
      ++Next;
    if (Next == I + 1)
      Jumps[Kept++] = Jumps[I];
    else
      Reject(Jumps[I].Site);
    I = Next;
  }
  Jumps.resize(Kept);
}

void readBugTable(const BinaryImage &Image, va_t Start, va_t End,
                  AArch64LinuxKernelMetadata &Metadata,
                  bool RequireUniqueSites = false,
                  std::optional<va_t> LinkText = std::nullopt) {
  if (Start >= End || Start % 4)
    return;
  const uint64_t Size = End - Start;
  const uint8_t *Records = fileBytes(Image, Start, Size);
  if (!Records)
    return;
  using Sites = std::vector<std::pair<va_t, bool>>;
  const auto read = [&](unsigned Stride,
                        unsigned FlagsAt) -> std::optional<Sites> {
    const unsigned Used = FlagsAt + sizeof(uint16_t);
    // Each record starts aligned. The last compact record can omit its pad.
    if (Size % Stride && Size % Stride != Used)
      return std::nullopt;
    Sites Found;
    Found.reserve(llvm::divideCeil(Size, Stride));
    constexpr uint16_t Warning = 1;
    for (uint64_t Offset = 0; Offset < Size; Offset += Stride) {
      const auto Site =
          relativeAddress(Start + Offset, readLE<int32_t>(Records + Offset));
      const auto *Code =
          Site && *Site % 4 == 0 ? fileBytes(Image, *Site, 4, true) : nullptr;
      if (!Code || readLE<uint32_t>(Code) != kAArch64LinuxBugWord)
        return std::nullopt;
      const uint16_t Flags = readLE<uint16_t>(Records + Offset + FlagsAt);
      Found.emplace_back(*Site, !(Flags & Warning));
    }
    return Found;
  };
  // CONFIG_DEBUG_BUGVERBOSE adds a four-byte file delta and a two-byte line.
  // Admit exactly one layout, with every target matching a BRK instruction.
  auto Compact = read(8, 4);
  auto Verbose = read(VerboseBugSize, 10);
  // Before arm64 switched to BRK and relative offsets, DEBUG_BUGVERBOSE
  // emitted absolute pointers to the instruction and filename and two
  // words for line and padding. There were no resumable WARN records.
  if (!Compact && !Verbose && !RequireUniqueSites && Size % 24 == 0 &&
      (LinkText || Image.isELF())) {
    const va_t Origin = LinkText.value_or(Image.Base);
    const auto address = [&](const uint8_t *Field) {
      const va_t VA = readLE<va_t>(Field);
      return VA >= Origin && VA - Origin < InvalidVA - Image.Base
                 ? Image.Base + (VA - Origin)
                 : InvalidVA;
    };
    Verbose.emplace();
    Verbose->reserve(Size / 24);
    for (uint64_t I = 0; I < Size; I += 24) {
      const va_t Site = address(Records + I);
      const auto *Code = fileBytes(Image, Site, 4, true);
      const auto *File = fileBytes(Image, address(Records + I + 8), 1);
      if (Site % 4 || !Code ||
          readLE<uint32_t>(Code) != kAArch64LegacyBugWord || !File || !*File ||
          !readLE<uint32_t>(Records + I + 16) ||
          readLE<uint32_t>(Records + I + 20))
        return;
      Verbose->emplace_back(Site, true);
    }
    RequireUniqueSites = true;
  }
  if (Compact.has_value() == Verbose.has_value() ||
      (RequireUniqueSites && !Verbose))
    return;
  auto &Found = Compact ? *Compact : *Verbose;
  llvm::sort(Found);
  if (RequireUniqueSites)
    for (size_t I = 1; I < Found.size(); ++I)
      if (Found[I - 1].first == Found[I].first)
        return;
  Metadata.BugTableStart = Start;
  Metadata.BugTableSize = Size;
  va_t Previous = InvalidVA;
  for (const auto &[Site, Fatal] : Found) {
    // A warning sorts first at a shared site and keeps the possible resume.
    if (Site != Previous)
      (Fatal ? Metadata.FatalBugSites : Metadata.WarningSites).push_back(Site);
    Previous = Site;
  }
}

// Text-only kallsyms omits both __bug_table bounds. Find the unique
// self-relative reference to the first BRK, then require a single contiguous
// verbose table covering *every* aligned BRK exactly once. A stray BRK, a
// truncated table or ambiguous evidence must leave the resume edges intact.
void readTextOnlyBugTable(const BinaryImage &Image,
                          llvm::ArrayRef<uint8_t> Bytes,
                          AArch64LinuxKernelMetadata &Metadata) {
  if (Bytes.size() > InvalidVA - Image.Base)
    return;
  size_t First = 0, Count = 0;
  std::optional<size_t> Anchor;
  for (size_t I = 0; I + 4 <= Bytes.size(); I += 4) {
    const auto Word = readLE<uint32_t>(&Bytes[I]);
    if (Word == kAArch64LinuxBugWord) {
      if (!Count)
        First = I;
      ++Count;
    } else if (Count && Word == uint32_t(First - I) &&
               I - First <= uint64_t{1} << 31) {
      if (Anchor)
        return;
      Anchor = I;
    }
  }
  if (!Anchor || Count < 2 || Count > Bytes.size() / VerboseBugSize)
    return;
  const auto IsSite = [&](size_t At) {
    const auto Site = relativeAddress(At, readLE<int32_t>(&Bytes[At]));
    return Site && *Site % 4 == 0 && *Site <= Bytes.size() - 4 &&
           readLE<uint32_t>(&Bytes[*Site]) == kAArch64LinuxBugWord;
  };
  size_t Begin = *Anchor;
  while (Begin >= VerboseBugSize && IsSite(Begin - VerboseBugSize))
    Begin -= VerboseBugSize;
  const size_t Size = Count * VerboseBugSize;
  if (Size > Bytes.size() - Begin || *Anchor >= Begin + Size ||
      (Begin + Size <= Bytes.size() - 4 && IsSite(Begin + Size)))
    return;
  // Older arm64 assemblers used the record start for the file displacement;
  // newer ones use the file field itself. One layout must explain all rows.
  const auto File = llvm::toStringRef(Bytes);
  const auto ValidFile = [&](size_t Field, int32_t Delta) {
    const auto Pos = relativeAddress(Field, Delta);
    if (!Pos || *Pos >= Bytes.size())
      return false;
    const auto Text = File.substr(*Pos, limits::kMaxStringScanLen);
    const auto End = Text.find('\0');
    if (End == Text.npos)
      return false;
    const auto Name = Text.take_front(End);
    return (Name.ends_with(".c") || Name.ends_with(".h") ||
            Name.ends_with(".S")) &&
           llvm::all_of(Name, llvm::isPrint);
  };
  bool RecordRelative = true, FieldRelative = true;
  for (size_t At = Begin; At < Begin + Size; At += VerboseBugSize) {
    const auto Delta = readLE<int32_t>(&Bytes[At + 4]);
    RecordRelative = RecordRelative && ValidFile(At, Delta);
    FieldRelative = FieldRelative && ValidFile(At + 4, Delta);
    if ((!RecordRelative && !FieldRelative) ||
        !readLE<uint16_t>(&Bytes[At + 8]))
      return;
  }
  readBugTable(Image, Image.Base + Begin, Image.Base + Begin + Size, Metadata,
               /*RequireUniqueSites=*/true);
}

std::optional<int64_t> branchDisplacement(uint32_t Word) {
  if (branch::A64BranchOrLink.matches(Word))
    return branch::a64BranchDisplacement(Word);
  return branch::a64ConditionalBranchDisplacement(Word);
}

struct ColdFragment {
  const Symbol *Part = nullptr;
  const Symbol *Owner = nullptr;
};

// The machine function splitter emits a non-function label with its own
// FDE. That frame starts in the middle of the owner's invocation. Require
// a jump to the label and a jump back inside the same function.
bool continuesKernelFrame(const BinaryImage &Image, const Symbol &Hot,
                          const Symbol &Cold) {
  if (!Hot.Size || !Cold.Size ||
      ((Hot.Addr | Hot.Size | Cold.Addr | Cold.Size) & 3) ||
      Hot.Size > InvalidVA - Hot.Addr || Cold.Size > InvalidVA - Cold.Addr ||
      (Hot.Addr < Cold.Addr + Cold.Size && Cold.Addr < Hot.Addr + Hot.Size) ||
      (Image.Format == BinaryFormat::ELF &&
       !llvm::binary_search(Image.KnownCodeRanges,
                            std::pair{Cold.Addr, Cold.Addr + Cold.Size})))
    return false;
  const auto *Code = fileBytes(Image, Hot.Addr, Hot.Size, true);
  const auto *Part = fileBytes(Image, Cold.Addr, Cold.Size, true);
  if (!Code || !Part ||
      isFunctionEntryMarkerWordAArch64(readLE<uint32_t>(Part)))
    return false;
  bool Enters = false;
  for (uint64_t I = 0; I < Hot.Size; I += 4) {
    const auto Word = readLE<uint32_t>(Code + I);
    if (const auto Delta = branchDisplacement(Word)) {
      const auto Target = relativeAddress(Hot.Addr + I, *Delta);
      if (!Target || *Target - Cold.Addr >= Cold.Size)
        continue;
      if (branch::A64BranchOrLink.matches(Word) && (Word >> 31))
        return false;
      Enters |= *Target == Cold.Addr;
    }
  }
  if (!Enters)
    return false;
  for (uint64_t I = 0; I < Cold.Size; I += 4) {
    const auto Word = readLE<uint32_t>(Part + I);
    if (branch::A64BranchOrLink.matches(Word) && !(Word >> 31)) {
      const auto Target =
          relativeAddress(Cold.Addr + I, branch::a64BranchDisplacement(Word));
      if (Target && *Target > Hot.Addr && *Target - Hot.Addr < Hot.Size)
        return true;
    }
  }
  return false;
}

bool hasControlTransfer(uint32_t Word) {
  return isAArch64BlockEndWord(Word) || branchDisplacement(Word).has_value() ||
         aarch64::isBranchRegisterGroup(Word);
}

// A separately requested cold label has no C call frame. A linear
// fragment can replay the incoming physical registers and exact jump back.
std::optional<va_t> linearColdExit(const BinaryImage &Image,
                                   const Symbol &Cold) {
  if (!Cold.Size || Cold.Size % 4 || Cold.Size > InvalidVA - Cold.Addr)
    return std::nullopt;
  const auto *Code = fileBytes(Image, Cold.Addr, Cold.Size, true);
  if (!Code)
    return std::nullopt;
  const uint64_t Last = Cold.Size - 4;
  const auto Word = readLE<uint32_t>(Code + Last);
  if (!branch::A64Branch.matches(Word))
    return std::nullopt;
  for (uint64_t I = 0; I < Last; I += 4)
    if (hasControlTransfer(readLE<uint32_t>(Code + I)))
      return std::nullopt;
  return branch::a64BranchTarget(Word, Cold.Addr + Last);
}

// CONFIG_LIST_HARDENED can give the list validation slow paths Clang's
// preserve_most ABI. CONFIG_DEBUG_LIST can give the same names the normal
// ABI. Require the extra x9-x15 frame and its inverse on every return.
bool hasListPreserveMostFrame(const BinaryImage &Image, va_t Entry,
                              uint64_t Size) {
  if (Size % 4 || Size < 11 * 4)
    return false;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code)
    return false;
  const auto word = [&](uint64_t I) { return readLE<uint32_t>(Code + 4 * I); };
  // PACIASP; STR x15, [sp, #-frame]!; STP x14,x13 / x12,x11 / x10,x9.
  if (word(0) != 0xd503233f || (word(1) & 0xffe00fff) != 0xf8000fef ||
      word(2) != 0xa90137ee || word(3) != 0xa9022fec || word(4) != 0xa90327ea)
    return false;
  const unsigned Frame = 512 - ((word(1) >> 12) & 511);
  if (Frame < 64 || Frame > 240 || Frame % 16)
    return false;
  bool Returns = false;
  for (uint64_t I = 5; I < Size / 4; ++I) {
    const uint32_t Word = word(I);
    if (Word == 0xd65f03c0) { // RET after LDPs, LDR x15,[sp],#frame; AUTIASP
      if (I < 10 || word(I - 5) != 0xa94327ea || word(I - 4) != 0xa9422fec ||
          word(I - 3) != 0xa94137ee ||
          word(I - 2) != (0xf84007ef | (Frame << 12)) ||
          word(I - 1) != 0xd50323bf)
        return false;
      Returns = true;
    } else if (!Word || isAArch64CallWord(Word) ||
               (Word & 0xffe0001f) == 0xd4200000) {
      continue; // Padding, a nested call or an error path ending in BRK.
    } else if (const auto Delta = branchDisplacement(Word)) {
      const auto Target = relativeAddress(Entry + 4 * I, *Delta);
      if (!Target || *Target - Entry >= Size || *Target - Entry < 20)
        return false;
      // Reject edges skipping any of the restores.
      const uint64_t J = (*Target - Entry) / 4;
      for (uint64_t K = J; K < std::min(Size / 4, J + 5); ++K)
        if (word(K) == 0xd65f03c0)
          return false;
    } else if (hasControlTransfer(Word)) {
      return false;
    }
  }
  return Returns;
}

// With x18 reserved the out-of-line LL/SC fetch helpers borrow w8 for
// STXR. Callers can keep a mask in x8 across the entire retry loop. Prove
// the saved slot, the single back edge, and the restore on the only exit.
bool savesAtomicScratch(const BinaryImage &Image, va_t Entry, uint64_t Size,
                        bool Wide) {
  if (Size != 9 * 4 && Size != 10 * 4)
    return false;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code)
    return false;
  const auto word = [&](size_t I) { return readLE<uint32_t>(Code + 4 * I); };
  const unsigned Result = Size / 4 - 3;
  const uint32_t Width = Wide ? 0x40000000 : 0;
  if (word(0) != 0xf81f0fe8 ||
      word(1) != 0xf9800031 ||                        // str x8,[sp,#-16]!; prfm
      (word(2) & ~0x8000u) != (0x885f7c30 | Width) || // ld[a]xr [wx]16,[x1]
      (word(4) & ~0x8000u) != (0x88087c31 | Width) || // st[l]xr w8,[wx]17,[x1]
      word(5) != 0x35ffffa8 ||                        // cbnz w8, retry
      (Result == 7 && word(6) != 0xd5033bbf) ||       // optional dmb ish
      word(Result) != (Wide ? 0xaa1003e0 : 0x2a1003e0) ||
      word(Result + 1) != 0xf84107e8 || word(Result + 2) != 0xd65f03c0)
    return false;
  // add, sub, and, bic, orr or eor [wx]17, [wx]16, [wx]0.
  switch (word(3) ^ (Wide ? 0x80000000u : 0)) {
  case 0x0b000211:
  case 0x4b000211:
  case 0x0a000211:
  case 0x0a200211:
  case 0x2a000211:
  case 0x4a000211:
    return true;
  default:
    return false;
  }
}

struct LinuxRelease {
  bool Linux510 = false;
  bool Android12 = false;
  bool Android13HostSetup = false;
  unsigned Major = 0;
  unsigned Minor = 0;
  unsigned Android = 0;
  llvm::StringRef Name;

  // kvm_hyp.h added a third argument even on configurations where the
  // assembly overwrites X2 before reading it. Those bodies alone cannot
  // establish the source declaration. Limit this to known common ABIs.
  linux_arm64::GuestSVE guestSVE() const {
    using ABI = linux_arm64::GuestSVE;
    if (Android == 16 && Major == 6 && Minor == 12)
      return ABI::WithFFR;
    if (Android == 13 && Major == 5 && (Minor == 10 || Minor == 15))
      return ABI::RestoreOnly;
    if ((Android == 12 && Linux510) ||
        (Android == 14 && Major == 5 && Minor == 15) ||
        (Android == 14 && Major == 6 && Minor == 1) ||
        (Android == 15 && Major == 6 && Minor == 6))
      return ABI::SaveAndRestore;
    return ABI::Unknown;
  }

  bool atLeast(unsigned M, unsigned N) const {
    return Major > M || (Major == M && Minor >= N);
  }

  AArch64LinuxRoutineABI signature(AArch64LinuxRoutineABI ABI) const {
    using Kind = AArch64LinuxRoutineABI;
    if (ABI == Kind::PendingWakeups && !atLeast(5, 8))
      return Kind::VoidFunction;
    if (ABI == Kind::RCUPrepareForIdle)
      return Kind::VoidFunction;
    if (ABI == Kind::Schedule) {
      if (!atLeast(4, 4))
        return Kind::VoidFunction;
      if (!atLeast(5, 15))
        return Kind::SchedulePreempt;
      if (atLeast(6, 12))
        return Kind::ScheduleSignedMode;
    }
    if (ABI == Kind::RCUNoteContextSwitch && Major && !atLeast(4, 12))
      return atLeast(3, 19) ? Kind::VoidFunction : Kind::RCUContextSwitchCPU;
    if (ABI == Kind::FinishTaskSwitch && Major && !atLeast(3, 19))
      return Kind::FinishTaskSwitchWithRQ;
    if (ABI == Kind::FlushSMPCallQueue && !atLeast(5, 19))
      return Kind::FlushSMPCallQueuePrivate;
    if (ABI == Kind::SwitchMemoryContext && !atLeast(5, 9))
      return Kind::SwitchMemoryContextCPU;
    if (ABI == Kind::CPUIdleSelect && Major && !atLeast(4, 17))
      return Kind::CPUIdleSelectLegacy;
    return ABI;
  }
};

// If linux_banner was not emitted in kallsyms, accept a unique numeric
// release only when the independent struct new_utsname confirms its release,
// build version and arm64 machine. A release-looking format string is not
// sufficient to select a different calling convention.
std::optional<size_t> textOnlyBanner(llvm::StringRef File) {
  constexpr llvm::StringLiteral Prefix = "Linux version ";
  constexpr size_t Field = 65; // __NEW_UTS_LEN + terminating NUL
  std::optional<size_t> Banner;
  llvm::StringRef Release, Line;
  for (size_t At = File.find(Prefix); At != File.npos;
       At = File.find(Prefix, At + Prefix.size())) {
    if (At + Prefix.size() == File.size() ||
        !llvm::isDigit(File[At + Prefix.size()]))
      continue;
    // A build can keep both the weak and the final version objects.
    // Their build counters differ, but the release must agree.
    const auto Text =
        File.substr(At + Prefix.size(), limits::kMaxStringScanLen);
    const auto End = Text.find('\0');
    if (!End || End == Text.npos || Text[End - 1] != '\n')
      return std::nullopt;
    Line = Text.take_front(End - 1);
    const auto Candidate = Line.split(' ').first;
    if (Candidate.size() >= Field || (Banner && Release != Candidate))
      return std::nullopt;
    Release = Candidate;
    Banner = At;
  }
  if (!Banner)
    return std::nullopt;
  constexpr auto Linux = llvm::StringLiteral::withInnerNUL("Linux\0");
  for (size_t At = File.find(Linux); At != File.npos;
       At = File.find(Linux, At + Linux.size())) {
    if (File.size() - At < 6 * Field)
      break;
    const auto FieldAt = [&](unsigned Index) {
      return File.substr(At + Index * Field, Field).split('\0').first;
    };
    const auto Version = FieldAt(3);
    const auto Machine = FieldAt(4);
    if (FieldAt(2) == Release && (Machine == "aarch64" || Machine == "arm64") &&
        !Version.empty() && Version.size() < Field && Line.ends_with(Version) &&
        Line.size() > Version.size() &&
        Line[Line.size() - Version.size() - 1] == ' ')
      return Banner;
  }
  return std::nullopt;
}

LinuxRelease linuxReleaseAt(const BinaryImage &Image, va_t Address) {
  const auto *Seg = Image.getSegmentFor(Address);
  if (!Seg)
    return {};
  const uint64_t Offset = Address - Seg->VA;
  const uint64_t End = std::min<uint64_t>(Seg->FileSz, Seg->Data.size());
  if (Offset >= End)
    return {};
  llvm::StringRef Banner(
      reinterpret_cast<const char *>(Seg->Data.data() + Offset), End - Offset);
  unsigned Major, Minor, Patch, Android;
  if (!Banner.consume_front("Linux version "))
    return {};
  // UTS_RELEASE has 64 bytes before its terminator. Only a complete,
  // space-delimited field can select a build's tracepoint declarations.
  const auto Field = Banner.take_front(65);
  const auto EndOfName = Field.find(' ');
  const auto Name = EndOfName == llvm::StringRef::npos
                        ? llvm::StringRef()
                        : Field.take_front(EndOfName);
  if (Banner.consumeInteger(10, Major) || !Banner.consume_front(".") ||
      Banner.consumeInteger(10, Minor) || !Banner.consume_front(".") ||
      Banner.consumeInteger(10, Patch))
    return {};
  const bool Linux510 = Major == 5 && Minor == 10;
  const bool Common = Banner.consume_front("-android") &&
                      !Banner.consumeInteger(10, Android) &&
                      Banner.starts_with("-");
  return {Linux510,
          Linux510 && Common && Android == 12,
          Common && Android == 13 && Major == 5 && (Minor == 10 || Minor == 15),
          Major,
          Minor,
          Common ? Android : 0,
          Name};
}

struct KVMHostService {
  llvm::StringLiteral Name;
  uint8_t Inputs;
};

// Android common android12-5.10, arch/arm64/include/asm/kvm_asm.h and
// arch/arm64/kvm/hyp/nvhe/hyp-main.c. Stripped Images identify this ABI by
// their kernel banner. Linked kernels resolve the names at their own slots.
constexpr KVMHostService Android12HostServices[] = {
    {"__kvm_hyp_init", 2},           {"__kvm_vcpu_run", 2},
    {"__kvm_flush_vm_context", 1},   {"__kvm_tlb_flush_vmid_ipa", 4},
    {"__kvm_tlb_flush_vmid", 2},     {"__kvm_flush_cpu_context", 2},
    {"__kvm_timer_set_cntvoff", 2},  {"__kvm_enable_ssbs", 1},
    {"__vgic_v3_get_gic_config", 1}, {"__vgic_v3_read_vmcr", 1},
    {"__vgic_v3_write_vmcr", 2},     {"__vgic_v3_init_lrs", 1},
    {"__kvm_get_mdcr_el2", 1},       {"__vgic_v3_save_aprs", 2},
    {"__vgic_v3_restore_aprs", 2},   {"__pkvm_init", 6},
    {"__pkvm_create_mappings", 5},   {"__pkvm_create_private_mapping", 4},
    {"__pkvm_cpu_set_vector", 2},    {"__pkvm_prot_finalize", 1},
    {"__pkvm_mark_hyp", 3},
};

// Additional contracts verified in Linux v6.12's nVHE dispatch handlers.
constexpr KVMHostService KVMHostServices[] = {
    {"__kvm_adjust_pc", 2},
    {"__kvm_tlb_flush_vmid_ipa_nsh", 4},
    {"__kvm_tlb_flush_vmid_range", 4},
    {"__vgic_v3_save_vmcr_aprs", 2},
    {"__vgic_v3_restore_vmcr_aprs", 2},
    {"__pkvm_host_share_hyp", 2},
    {"__pkvm_host_unshare_hyp", 2},
};

constexpr uint64_t KVMHostCallBase = 0xc6000000;
constexpr uint64_t KVMHostCallSlots = 1 << 16;

llvm::StringRef nvheSymbolName(llvm::StringRef Name) {
  Name.consume_front("__kvm_nvhe_");
  return linux_arm64::unhashedName(Name, '$');
}

constexpr unsigned RelaSize = 24;

llvm::ArrayRef<uint8_t>
bootRelocations(const BinaryImage &Image,
                const linux_arm64::KernelSymbols &Embedded) {
  if (!Embedded.RelaStart || !Embedded.RelaEnd ||
      *Embedded.RelaStart >= *Embedded.RelaEnd || *Embedded.RelaStart % 8)
    return {};
  const auto Length = *Embedded.RelaEnd - *Embedded.RelaStart;
  if (Length % RelaSize)
    return {};
  if (const uint8_t *Data = fileBytes(Image, *Embedded.RelaStart, Length))
    return {Data, size_t(Length)};
  return {};
}

std::optional<va_t>
relocatedLinkText(const linux_arm64::KernelSymbols &Embedded,
                  llvm::ArrayRef<uint8_t> Relas) {
  if (!Embedded.RelativeBaseField || Relas.empty() ||
      (Embedded.RelativeBase && Embedded.LinkText))
    return Embedded.LinkText;
  // The on-disk kallsyms_relative_base can be zero. In a text-only Image
  // its normalized value may already include the distance to _stext.
  // A unique RELATIVE record must give both the field and that base the
  // same displacement from the validated kallsyms coordinates.
  std::optional<va_t> LinkText;
  for (size_t Offset = 0; Offset < Relas.size(); Offset += RelaSize) {
    const va_t Field = readLE<uint64_t>(&Relas[Offset]);
    const va_t Addend = readLE<uint64_t>(&Relas[Offset + 16]);
    if (readLE<uint64_t>(&Relas[Offset + 8]) != llvm::ELF::R_AARCH64_RELATIVE ||
        Field < *Embedded.RelativeBaseField || Addend < Embedded.RelativeBase)
      continue;
    const va_t Origin = Field - *Embedded.RelativeBaseField;
    if (Origin % 4096 || Origin < Embedded.LinkText ||
        Origin - Embedded.LinkText != Addend - Embedded.RelativeBase)
      continue;
    if (LinkText)
      return std::nullopt;
    LinkText = Origin;
  }
  return LinkText;
}

// Compact kallsyms stores a displacement from each word, with no
// kallsyms_relative_base pointer. arm64 vmlinux.lds.S links _text at
// KIMAGE_VADDR. Require a unique 2 MiB aligned origin for the entire
// RELATIVE range and corroborate it with two distinct PC-relative text
// labels. A zero addend contributes no address evidence.
std::optional<va_t> compactLinkText(const AArch64LinuxKernelMetadata &Metadata,
                                    llvm::ArrayRef<uint8_t> Relas,
                                    va_t ImageBase, uint64_t ImageSize) {
  constexpr va_t Alignment = 2u << 20;
  if (!ImageSize || ImageSize > InvalidVA - ImageBase)
    return std::nullopt;
  va_t Lowest = InvalidVA, Highest = 0;
  for (size_t Offset = 0; Offset < Relas.size(); Offset += RelaSize) {
    if (readLE<uint64_t>(&Relas[Offset + 8]) != llvm::ELF::R_AARCH64_RELATIVE)
      continue;
    const va_t Slot = readLE<uint64_t>(&Relas[Offset]);
    const va_t Value = readLE<uint64_t>(&Relas[Offset + 16]);
    if (Slot % 8 || Slot > InvalidVA - 8)
      return std::nullopt;
    Lowest = std::min(Lowest, Value ? std::min(Slot, Value) : Slot);
    Highest = std::max(Highest, std::max(Slot + 8, Value));
  }
  const va_t Origin = llvm::alignDown(Lowest, Alignment);
  if (Origin < 0xffff000000000000ULL || Highest < Origin ||
      ImageSize > InvalidVA - Origin || Highest - Origin > ImageSize ||
      ImageSize - (Highest - Origin) >= Alignment)
    return std::nullopt;
  std::optional<va_t> First;
  for (size_t Offset = 0; Offset < Relas.size(); Offset += RelaSize) {
    if (readLE<uint64_t>(&Relas[Offset + 8]) != llvm::ELF::R_AARCH64_RELATIVE)
      continue;
    const va_t Value = readLE<uint64_t>(&Relas[Offset + 16]);
    if (!Value || First == Value ||
        !Metadata.hasEmbeddedTextStart(ImageBase + (Value - Origin)))
      continue;
    if (First)
      return Origin;
    First = Value;
  }
  return std::nullopt;
}

// __kvm_hyp_init is an exception vector table, often STT_NOTYPE. Check
// the current-EL and lower-EL synchronous vector branches before accepting
// an untyped symbol as the slot-zero setup handler.
bool isHypInitVector(const BinaryImage &Image, const Symbol &Sym) {
  if (Sym.IsFunc)
    return fileBytes(Image, Sym.Addr, 4, true);
  if ((Sym.Addr & 0x7ff) || Sym.Size < 0x404)
    return false;
  const auto *Bytes = fileBytes(Image, Sym.Addr, Sym.Size, true);
  if (!Bytes)
    return false;
  for (unsigned Offset : {0u, 0x400u}) {
    const auto Word = readLE<uint32_t>(Bytes + Offset);
    const auto Target = branch::a64BranchTarget(Word, Sym.Addr + Offset);
    if (!branch::A64Branch.matches(Word) || !Target ||
        *Target - Sym.Addr >= Sym.Size)
      return false;
  }
  return true;
}

void readKVMHostCalls(const BinaryImage &Image, const Symbol &Table,
                      llvm::ArrayRef<Symbol> Symbols,
                      AArch64LinuxKernelMetadata &Metadata,
                      llvm::ArrayRef<uint8_t> Relas = {}) {
  if (Table.IsFunc || !Table.Size || Table.Size % 8 ||
      Table.Size / 8 > KVMHostCallSlots)
    return;
  const uint8_t *Bytes = fileBytes(Image, Table.Addr, Table.Size);
  if (!Bytes)
    return;
  llvm::DenseMap<va_t, unsigned> HandlerInputs;
  va_t HypInit = InvalidVA;
  for (const Symbol &Sym : Symbols) {
    if (Sym.Origin != NameOrigin::Stated || Sym.IsSection || Sym.Addr % 4 ||
        (!Sym.IsFunc && !Sym.Name.ends_with("__kvm_hyp_init")))
      continue;
    llvm::StringRef Name = nvheSymbolName(Sym.Name);
    if (Name == "__kvm_hyp_init" && isHypInitVector(Image, Sym))
      HypInit = Sym.Addr;
    if (!Sym.IsFunc || !Name.consume_front("handle_") ||
        !Name.starts_with("__") || !fileBytes(Image, Sym.Addr, 4, true))
      continue;
    for (const llvm::ArrayRef<KVMHostService> Services :
         {llvm::ArrayRef(Android12HostServices),
          llvm::ArrayRef(KVMHostServices)})
      for (const auto &Service : Services)
        if (Service.Name == Name) {
          const auto [It, Inserted] =
              HandlerInputs.try_emplace(Sym.Addr, Service.Inputs);
          if (!Inserted && It->second != Service.Inputs)
            It->second = 0;
        }
  }
  const auto LinkText = Metadata.LinkedTextBase;
  const auto loadedTarget = [&](va_t Target) -> va_t {
    if (!Target)
      return InvalidVA;
    if (!LinkText)
      return Target;
    if (Target < *LinkText || Target - *LinkText > InvalidVA - Image.Base)
      return InvalidVA;
    return Image.Base + (Target - *LinkText);
  };
  bool EmptySetupSlot = readLE<uint64_t>(Bytes) == 0;
  llvm::SmallVector<va_t, 32> Targets(Table.Size / 8);
  for (size_t Slot = 0; Slot < Targets.size(); ++Slot)
    Targets[Slot] = loadedTarget(readLE<uint64_t>(Bytes + Slot * 8));
  if (!Relas.empty()) {
    for (size_t Offset = 0; Offset < Relas.size(); Offset += RelaSize) {
      const va_t Field = loadedTarget(readLE<uint64_t>(&Relas[Offset]));
      if (Field < Table.Addr || Field - Table.Addr >= Table.Size ||
          (Field - Table.Addr) % 8)
        continue;
      if (Field == Table.Addr)
        EmptySetupSlot = false;
      Targets[(Field - Table.Addr) / 8] =
          readLE<uint64_t>(&Relas[Offset + 8]) == llvm::ELF::R_AARCH64_RELATIVE
              ? loadedTarget(readLE<uint64_t>(&Relas[Offset + 16]))
              : InvalidVA;
    }
    Metadata.KVMHostCallRelocations = Metadata.BootRelocations;
  }
  Metadata.KVMHostCallTable = Table.Addr;
  auto &Calls = Metadata.KVMHostCalls;
  Calls.resize(Targets.size());
  // Slot zero is dispatched by the setup vector before the table is in use.
  if (EmptySetupSlot && HypInit != InvalidVA)
    Calls.front() = {HypInit, Android12HostServices[0].Inputs};
  for (size_t Slot = 0; Slot < Targets.size(); ++Slot) {
    const va_t Target = Targets[Slot];
    // A missing target is InvalidVA, also DenseMap's empty key. Only
    // aligned code addresses can name handlers. In particular a hole must
    // never overwrite the vector-derived input count for slot zero.
    if (Target % 4 || !fileBytes(Image, Target, 4, true)) {
      // Embedded bounds include padding beyond the consecutive handlers.
      if (LinkText && Slot)
        break;
      continue;
    }
    if (const unsigned Inputs = HandlerInputs.lookup(Target))
      Calls[Slot] = {Target, static_cast<uint8_t>(Inputs)};
  }
}

// The kernel keeps offsets to labels in the replacement sequence, including
// its end label. External branches and ADRP keep their original destinations.
std::optional<uint32_t>
relocateReplacementWord(uint32_t Word, const AArch64LinuxAlternative &Alt,
                        unsigned Offset) {
  const va_t From = Alt.Replacement + Offset, At = Alt.Site + Offset;
  if (const auto Delta = branchDisplacement(Word)) {
    const auto Target = relativeAddress(From, *Delta);
    if (!Target)
      return std::nullopt;
    if (*Target - Alt.Replacement <= Alt.Size)
      return Word;
    const auto Distance = aarch64::addressDisplacement<28>(At, *Target);
    if (!Distance)
      return std::nullopt;
    if (branch::A64BranchOrLink.matches(Word))
      return branch::withA64BranchDisplacement(Word, *Distance);
    return branch::withA64ConditionalBranchDisplacement(Word, *Distance);
  }
  if (const auto Target = aarch64::decodePCRelativeAddress(Word, From)) {
    if ((Word & aarch64::kADRP_Mask) != aarch64::kADRP_Op)
      return std::nullopt;
    return aarch64::encodePCRelativeAddress(aarch64::AddressInstruction::ADRP,
                                            Word & aarch64::kRdMask, At,
                                            *Target);
  }
  // Linux rejects replacement instructions with an unhandled PC-relative
  // literal, including LDR/LDRSW and PRFM (literal).
  if ((Word & 0x3b000000u) == 0x18000000u)
    return std::nullopt;
  return Word;
}

void coalescePatchRanges(PatchRanges &Storage) {
  size_t Ranges = 0;
  for (const auto &Span : Storage) {
    if (Ranges && Span.first <= Storage[Ranges - 1].second)
      Storage[Ranges - 1].second =
          std::max(Storage[Ranges - 1].second, Span.second);
    else
      Storage[Ranges++] = Span;
  }
  Storage.resize(Ranges);
}

constexpr auto EarlierPatch = [](const auto &L, const auto &R) {
  return L.first < R.first;
};

void mergePatchRanges(PatchRanges &Storage) {
  // Linker tables contain long ordered runs. Equal starts always merge.
  llvm::stable_sort(Storage, EarlierPatch);
  coalescePatchRanges(Storage);
}

PatchRanges extendPatchRanges(const PatchRanges &Base, PatchRanges Extra) {
  if (Extra.empty())
    return Base;
  mergePatchRanges(Extra);
  if (Base.empty())
    return Extra;
  PatchRanges Result;
  Result.reserve(Base.size() + Extra.size());
  std::merge(Base.begin(), Base.end(), Extra.begin(), Extra.end(),
             std::back_inserter(Result), EarlierPatch);
  coalescePatchRanges(Result);
  return Result;
}

linux_arm64::AlternativeExclusions PendingPatches::finish() {
  mergePatchRanges(Gaps);
  mergePatchRanges(Control);
  if (TraceData)
    mergePatchRanges(*TraceData);
  auto Arguments = extendPatchRanges(Gaps, std::move(Callbacks));
  auto Data = extendPatchRanges(Arguments, std::move(ThreadPointers));
  return {std::move(Data), std::move(Control), std::move(Gaps),
          std::move(Arguments), std::move(TraceData)};
}

// arm64 KVM rewrites the immediates in these sequences, or replaces
// the address calculation by NOPs. Neither form branches. Match the
// complete placeholder and the unique callback before using that fact
// for control flow. Keep every byte out of register and value proofs.
bool linearKVMCallback(const BinaryImage &Image,
                       const linux_arm64::KernelSymbols &Symbols, va_t Callback,
                       const uint8_t *Code, unsigned Size) {
  const auto Matches = [&](const auto &Bound) {
    return Bound.first == Callback && Bound.second >= 4 &&
           fileBytes(Image, Callback, Bound.second, true);
  };
  const auto Word = [&](unsigned Index) {
    return readLE<uint32_t>(Code + Index * 4);
  };
  const uint32_t Rd = Word(0) & 31;
  if (Rd == 31)
    return false;
  if (Size == 20 && Matches(Symbols.MaskCallback)) {
    // and xN,xN,#1; ror #1; add #0; add #0,lsl #12; ror #63
    const uint32_t Pair = Rd | (Rd << 5);
    const uint32_t Rotate = Pair | (Rd << 16);
    return Word(0) == (0x92400000u | Pair) &&
           Word(1) == (0x93c00400u | Rotate) &&
           Word(2) == (0x91000000u | Pair) && Word(3) == (0x91400000u | Pair) &&
           Word(4) == (0x93c0fc00u | Rotate);
  }
  // movz xN,#0; movk xN,#0,lsl #16 / #32 / #48
  return Size == 16 && Matches(Symbols.CtrCallback) &&
         Word(0) == (0xd2800000u | Rd) && Word(1) == (0xf2a00000u | Rd) &&
         Word(2) == (0xf2c00000u | Rd) && Word(3) == (0xf2e00000u | Rd);
}

void readAlternatives(BinaryImage &Image, va_t Start, uint64_t Size,
                      AArch64LinuxKernelMetadata &Metadata,
                      PendingPatches *Excluded = nullptr,
                      const linux_arm64::KernelSymbols *Symbols = nullptr) {
  auto &Alternatives = Metadata.Alternatives;
  const uint8_t *Records = fileBytes(Image, Start, Size);
  if ((Start & 3) || Size % RecordSize || Size > InvalidVA - Start ||
      !Records) {
    Image.addLoadDiagnostic(
        "linux.arm64.invalid_alternatives",
        "The alternatives range does not hold complete file-backed records");
    return;
  }
  Metadata.TableStart = Start;
  Metadata.TableSize = Size;
  auto &Storage = Metadata.ReplacementRanges;
  const auto [Callback, Extent] = Metadata.NopCallback;
  const bool HasNopCallback =
      Extent >= 4 && fileBytes(Image, Callback, Extent, true);
  // A valid site can overwrite evidence even when no single selector
  // describes it. Keep the range if a later conflict drops the record.
  const auto ExcludeControl = [&](va_t Site, uint64_t Bytes) {
    if (Excluded) {
      Excluded->Control.emplace_back(Site, Site + Bytes);
      Excluded->excludeData(Site, Site + Bytes);
    }
  };
  unsigned Unsupported = 0;
  for (size_t I = 0; I < Size; I += RecordSize) {
    const uint8_t *Record = Records + I;
    uint16_t Cap = readLE<uint16_t>(Record + 8);
    const uint8_t Bytes = Record[10];
    const bool PatchNop = Cap & kAArch64LinuxAlternativeCallback;
    if (!Bytes || (Bytes & 3))
      continue;
    const auto Site = relativeAddress(Start + I, readLE<int32_t>(Record));
    if (!Site || (*Site & 3) || Bytes > InvalidVA - *Site)
      continue;
    const uint8_t *Old = fileBytes(Image, *Site, Bytes, true);
    if (!Old)
      continue;
    const auto Replacement =
        relativeAddress(Start + I + 4, readLE<int32_t>(Record + 4));
    const bool Separate =
        Replacement && !(*Replacement & 3) &&
        Bytes <= InvalidVA - *Replacement &&
        (*Site >= *Replacement + Bytes || *Replacement >= *Site + Bytes);
    const uint32_t Original = readLE<uint32_t>(Old);
    const uint8_t *New = nullptr;
    bool Nops = true, LinearReplacement = false;
    if (PatchNop) {
      // cpus_have_cap() uses B -> NOP. The second displacement names
      // executable callback code, not bytes to copy into the patch site.
      // Other callbacks can overwrite whole instruction sequences. Keep
      // their sites out of caller and ABI proofs even without a model.
      if (Separate && Record[11] == 0 && Excluded && Symbols &&
          linearKVMCallback(Image, *Symbols, *Replacement, Old, Bytes)) {
        Excluded->excludeData(*Site, *Site + Bytes,
                              PendingPatches::Patch::LinearCallback);
        continue;
      }
      if (!Separate || !HasNopCallback || *Replacement != Callback ||
          Bytes != 4 || Record[11] != 0) {
        ExcludeControl(*Site, Bytes);
        continue;
      }
      if (!branch::A64Branch.matches(Original)) {
        // DSB SY and NOP both preserve general registers and fall
        // through. Leave the barrier visible in the stored image.
        if (Original != 0xd5033f9fu) {
          if (hasControlTransfer(Original))
            ExcludeControl(*Site, Bytes);
          else if (Excluded)
            Excluded->excludeData(*Site, *Site + Bytes);
        }
        continue;
      }
      Cap &= ~kAArch64LinuxAlternativeCallback;
    } else {
      if (!Separate || Record[11] != Bytes)
        continue;
      New = fileBytes(Image, *Replacement, Bytes);
      if (!New)
        continue;
      // Storage is reserved even when neither arm changes control flow.
      Storage.emplace_back(*Replacement, *Replacement + Bytes);
      bool Controls = false;
      LinearReplacement = !hasControlTransfer(Original);
      for (unsigned At = 0; At < Bytes; At += 4) {
        const uint32_t Installed = readLE<uint32_t>(New + At);
        Nops &= Installed == aarch64::kNop;
        const bool Transfer = hasControlTransfer(Installed);
        LinearReplacement &= !Transfer;
        Controls |= Transfer || hasControlTransfer(readLE<uint32_t>(Old + At));
      }
      if (!Controls) {
        // Even a straight-line alternative may change an argument or the
        // access itself. The arm64 io.h LDR -> LDAR pair keeps both
        // registers, the unsigned width and zero displacement. Only the
        // ordering differs. This exception applies to the ABI proof only.
        if (Excluded &&
            !(Bytes == 4 && (Original & 0x3ffffc00u) == 0x39400000u &&
              readLE<uint32_t>(New) ==
                  ((Original & 0xc00003ffu) | 0x08dffc00u))) {
          // MRS TPIDR_EL1 -> MRS TPIDR_EL2 with the same destination
          // always falls through. Keep the data-flow exclusion.
          const bool ThreadPointer =
              Bytes == 4 && (Original & 0xffffffe0u) == 0xd538d080u &&
              (Original & 31) != 31 &&
              readLE<uint32_t>(New) == (0xd53cd040u | (Original & 31));
          using Patch = PendingPatches::Patch;
          // In the checked iterator only, rwonce.h may relax LDAR to
          // LDAPR on ARM64_HAS_LDAPR. Require the same X registers.
          const bool AcquireLoad =
              Excluded->TraceData && Bytes == 4 &&
              Cap == Excluded->AcquireCapability &&
              (Original & 0xfffffc00u) == 0xc8dffc00u &&
              readLE<uint32_t>(New) == ((Original & 0x3ffu) | 0xf8bfc000u);
          Excluded->excludeData(*Site, *Site + Bytes,
                                ThreadPointer ? Patch::ThreadPointer
                                : AcquireLoad ? Patch::AcquireLoad
                                              : Patch::Other);
        }
        continue;
      }
    }
    AArch64LinuxAlternative Alt{.Site = *Site,
                                .Replacement = *Replacement,
                                .Capability = Cap,
                                .Size = Bytes,
                                .ReplacementNops = Nops,
                                .LinearReplacement = LinearReplacement};
    const uint32_t Patched = Nops ? aarch64::kNop : readLE<uint32_t>(New);
    if (Bytes == 4 &&
        ((Original == aarch64::kNop && branch::A64Branch.matches(Patched)) ||
         (Nops && branch::A64Branch.matches(Original)))) {
      Alt.BranchWhenApplied = !Nops;
      const auto Word = Nops ? std::optional(Original)
                             : relocateReplacementWord(Patched, Alt, 0);
      const auto Target =
          Word ? branch::a64BranchTarget(*Word, *Site) : std::nullopt;
      if (!Target || *Target == Alt.continuation() ||
          !fileBytes(Image, *Target, 4, true)) {
        ExcludeControl(*Site, Bytes);
        continue;
      }
      Alt.DirectTarget = *Target;
    } else {
      // A selector can guard a fallthrough instruction, a direct returning
      // call, RET through LR or BRK. Other first transfers need an explicit
      // default edge.
      const bool Call = branch::A64BranchOrLink.matches(Original) &&
                        !branch::A64Branch.matches(Original);
      const bool Break = (Original & 0xffe0001fu) == 0xd4200000u;
      const bool Return = Original == 0xd65f03c0u; // ret x30
      if ((hasControlTransfer(Original) && !Call && !Break && !Return) ||
          // A conditional call's ordinary continuation is shared with a NOP.
          (Call && (!Nops || Bytes != 4))) {
        ++Unsupported;
        ExcludeControl(*Site, Bytes);
        continue;
      }
      if (Nops) {
        Alternatives.push_back(Alt);
        continue;
      }
      llvm::SmallVector<uint32_t, 16> Relocated;
      for (unsigned At = 0; At < Bytes; At += 4) {
        const auto Word =
            relocateReplacementWord(readLE<uint32_t>(New + At), Alt, At);
        if (!Word)
          break;
        Relocated.push_back(*Word);
      }
      if (Relocated.size() * sizeof(uint32_t) != Bytes) {
        ++Unsupported;
        ExcludeControl(*Site, Bytes);
        continue;
      }
      Alt.CodeOffset = Metadata.ReplacementCode.size();
      Metadata.ReplacementCode.resize(Alt.CodeOffset + Bytes);
      uint8_t *Output = Metadata.ReplacementCode.data() + Alt.CodeOffset;
      for (uint32_t Word : Relocated) {
        writeLE<uint32_t>(Output, Word);
        Output += sizeof(uint32_t);
      }
    }
    Alternatives.push_back(Alt);
  }
  mergePatchRanges(Storage);
  if (Unsupported)
    Image.addLoadDiagnostic("linux.arm64.unsupported_alternatives_control",
                            std::to_string(Unsupported) +
                                " control-flow alternatives have an unhandled "
                                "first transfer or relocation");
  llvm::sort(Alternatives,
             [](const auto &L, const auto &R) { return L.Site < R.Site; });
  // An overlapping patch does not give either record one independent selector.
  if (Alternatives.empty())
    return;
  std::vector<unsigned> Owners(Alternatives.size());
  unsigned MaxWidth = 0;
  for (const auto &Alt : Alternatives)
    MaxWidth = std::max<unsigned>(MaxWidth, Alt.Size);
  for (size_t I = 0; I < Size; I += RecordSize) {
    const auto Site = relativeAddress(Start + I, readLE<int32_t>(Records + I));
    const unsigned Length = Records[I + 10];
    if (!Site || !Length)
      continue;
    const va_t Begin = *Site - std::min<va_t>(*Site, MaxWidth - 1);
    auto It = std::lower_bound(
        Alternatives.begin(), Alternatives.end(), Begin,
        [](const auto &A, va_t Address) { return A.Site < Address; });
    for (; It != Alternatives.end(); ++It) {
      if (It->Site >= *Site && It->Site - *Site >= Length)
        break;
      if (It->continuation() > *Site)
        ++Owners[It - Alternatives.begin()];
    }
  }
  size_t I = 0;
  llvm::erase_if(Alternatives, [&](const auto &Alt) {
    if (Owners[I++] == 1)
      return false;
    ExcludeControl(Alt.Site, Alt.Size);
    return true;
  });
  // Distinct runtime copies cannot share one CFG address in replacement
  // storage. Single-word NOP selectors never decode storage as a CFG block.
  std::vector<size_t> ByStorage;
  for (size_t Index = 0; Index < Alternatives.size(); ++Index) {
    const auto &Alt = Alternatives[Index];
    if (Alt.DirectTarget == InvalidVA && !Alt.ReplacementNops)
      ByStorage.push_back(Index);
  }
  llvm::sort(ByStorage, [&](size_t L, size_t R) {
    return Alternatives[L].Replacement < Alternatives[R].Replacement;
  });
  std::vector<bool> SharedStorage(Alternatives.size());
  std::optional<size_t> Farthest;
  for (size_t Index : ByStorage) {
    const auto &Alt = Alternatives[Index];
    if (Farthest && Alt.Replacement < Alternatives[*Farthest].Replacement +
                                          Alternatives[*Farthest].Size) {
      SharedStorage[Index] = true;
      SharedStorage[*Farthest] = true;
    }
    if (!Farthest ||
        Alt.Replacement + Alt.Size >
            Alternatives[*Farthest].Replacement + Alternatives[*Farthest].Size)
      Farthest = Index;
  }
  for (size_t Index : ByStorage) {
    const auto &Alt = Alternatives[Index];
    if (!SharedStorage[Index])
      Metadata.ReplacementContinuations.try_emplace(Alt.Replacement + Alt.Size,
                                                    Alt.continuation());
  }
  I = 0;
  llvm::erase_if(Alternatives, [&](const auto &Alt) {
    if (!SharedStorage[I++])
      return false;
    ExcludeControl(Alt.Site, Alt.Size);
    return true;
  });

  for (const auto &Alt : Alternatives) {
    if (Alt.DirectTarget != InvalidVA || Alt.ReplacementNops)
      continue;
    const auto Bytes = Metadata.replacementBytes(Alt);
    for (size_t At = 0; At < Bytes.size(); At += 4) {
      const uint32_t Word = readLE<uint32_t>(&Bytes[At]);
      const auto Delta = branchDisplacement(Word);
      if (!Delta)
        continue;
      const va_t Instruction = Alt.Site + At;
      if (const auto Target = relativeAddress(Instruction, *Delta);
          Target && *Target - Alt.Site >= Alt.Size)
        Metadata.ReplacementTransfers.push_back(
            {Alt.Site, Instruction, *Target,
             branch::A64BranchOrLink.matches(Word) &&
                 !branch::A64Branch.matches(Word)});
    }
  }
}

// Embedded kallsyms supplies the distance to the next symbol. When the
// linker placed a replacement subsection in that gap, the stored bytes can
// bound the entry's contiguous extent earlier.
uint64_t kernelTextSize(const AArch64LinuxKernelMetadata &Metadata, va_t Entry,
                        uint64_t Size) {
  const auto &Ranges = Metadata.ReplacementRanges;
  const auto First = std::lower_bound(
      Ranges.begin(), Ranges.end(), Entry,
      [](const auto &Range, va_t VA) { return Range.first < VA; });
  return First == Ranges.end() ? Size : std::min(Size, First->first - Entry);
}

// The local labels surround a single ISB. KVM reports an asynchronous
// abort at either PC and resumes at a shared handler after the ordinary
// return. Neither a label nor an adjacent run of instructions proves that
// handler belongs to the exit. Each table field is relative to itself.
std::optional<va_t> guestExitEnd(const BinaryImage &Image,
                                 AArch64LinuxKernelMetadata &Metadata,
                                 va_t Entry, va_t Site, va_t Limit, va_t Table,
                                 va_t TableEnd) {
  constexpr unsigned RecordSize = 8;
  if (Entry >= Site || Entry % 4 || Site % 4 || Site >= Limit ||
      Limit - Site < 5 * 4 || Table >= TableEnd || Table % RecordSize ||
      (TableEnd - Table) % RecordSize)
    return std::nullopt;
  const auto *Records = fileBytes(Image, Table, TableEnd - Table);
  const auto *Code = fileBytes(Image, Site - 4, Limit - (Site - 4), true);
  if (!Records || !Code ||
      readLE<uint32_t>(Code) != 0xd50344ff ||      // msr daifclr, #4
      readLE<uint32_t>(Code + 4) != 0xd5033fdf ||  // isb
      readLE<uint32_t>(Code + 8) != 0xd50344df ||  // msr daifset, #4
      readLE<uint32_t>(Code + 12) != 0xd65f03c0 || // ret
      readLE<uint32_t>(Code + 16) != 0xd50344df)   // msr daifset, #4
    return std::nullopt;
  const va_t Fixup = Site + 12;
  va_t First = InvalidVA, Last = InvalidVA;
  for (va_t At = Table; At != TableEnd; At += RecordSize) {
    const uint8_t *Row = Records + (At - Table);
    const auto PC = relativeAddress(At, readLE<int32_t>(Row));
    if (PC != Site && PC != Site + 4)
      continue;
    auto &Record = PC == Site ? First : Last;
    if (Record != InvalidVA ||
        relativeAddress(At + 4, readLE<int32_t>(Row + 4)) != Fixup)
      return std::nullopt;
    Record = At;
  }
  if (First == InvalidVA || Last == InvalidVA)
    return std::nullopt;

  // Only the straight-line fixup ending in RET belongs to this window.
  // Do not absorb alignment, another entry, or replacement storage.
  for (va_t At = Fixup + 4; At <= Limit - 4; At += 4) {
    const auto Word = readLE<uint32_t>(Code + (At - Site) + 4);
    if (Word == 0xd65f03c0) {
      Metadata.GuestExitWindows.push_back({Site, Fixup, At + 4, First, Last});
      return At + 4;
    }
    if (!Word || hasControlTransfer(Word) ||
        isFunctionEntryMarkerWordAArch64(Word))
      break;
  }
  return std::nullopt;
}

// work_pending is also used as an ordinary name elsewhere in the kernel.
// The return-to-user path branches over its fast exit to this label and
// the slow path rejoins at finish_ret_to_user.
std::optional<uint64_t> userReturnWorkSize(const BinaryImage &Image,
                                           const Symbol &Start,
                                           const Symbol &Finish,
                                           const Symbol &Work) {
  if (Start.Addr >= Finish.Addr || Finish.Addr >= Work.Addr ||
      (Work.Addr - Start.Addr) % 4 || (Finish.Addr - Start.Addr) % 4)
    return std::nullopt;
  const uint64_t PrefixSize = Finish.Addr - Start.Addr;
  if (PrefixSize > Start.Size)
    return std::nullopt;
  const auto *Prefix = fileBytes(Image, Start.Addr, PrefixSize, true);
  if (!Prefix)
    return std::nullopt;
  bool HasEntry = false;
  for (uint64_t Offset = 0; Offset != PrefixSize; Offset += 4)
    if (const auto Displacement = branch::a64ConditionalBranchDisplacement(
            readLE<uint32_t>(Prefix + Offset));
        Displacement &&
        relativeAddress(Start.Addr + Offset, *Displacement) == Work.Addr) {
      HasEntry = true;
      break;
    }
  if (!HasEntry)
    return std::nullopt;

  // In vmlinux, the local label may have no size of its own. The enclosing
  // ret_to_user declaration then bounds the scan of its slow path.
  const uint64_t WorkOffset = Work.Addr - Start.Addr;
  const uint64_t Bound = Work.Size                 ? Work.Size
                         : WorkOffset < Start.Size ? Start.Size - WorkOffset
                                                   : 0;
  if (!Bound || Bound % 4)
    return std::nullopt;
  const auto *Body = fileBytes(Image, Work.Addr, Bound, true);
  if (!Body)
    return std::nullopt;
  for (uint64_t Offset = 0; Offset != Bound; Offset += 4) {
    const uint32_t Word = readLE<uint32_t>(Body + Offset);
    if (branch::A64Branch.matches(Word) &&
        branch::a64BranchTarget(Word, Work.Addr + Offset) == Finish.Addr)
      return Offset + 4;
    if (isAArch64BlockEndWord(Word))
      break;
  }
  return std::nullopt;
}

void publishAlternativeEntries(BinaryImage &Image,
                               const linux_arm64::KernelSymbols &Symbols,
                               const AArch64LinuxKernelMetadata &Metadata,
                               size_t FirstRoutine) {
  // A no-return label can be a patch owner without a source ABI. Keep
  // just the symbol whose size is refined by the subsequent extent walk.
  llvm::DenseSet<va_t> Published;
  for (size_t I = FirstRoutine; I != Image.Symbols.size(); ++I)
    Published.insert(Image.Symbols[I].Addr);
  const auto publish = [&](const Symbol &Sym) {
    if (Published.contains(Sym.Addr) || Metadata.isReplacementStorage(Sym.Addr))
      return;
    const auto *Bytes = fileBytes(Image, Sym.Addr, 4, true);
    if (!Bytes)
      return;
    const uint32_t Word = readLE<uint32_t>(Bytes);
    if (!isFunctionEntryMarkerWordAArch64(Word) && Word != aarch64::kBTI_JC)
      return;
    Published.insert(Sym.Addr);
    const auto Size = kernelTextSize(Metadata, Sym.Addr, Sym.Size);
    Image.addSymbol(Sym.Name, Sym.Addr,
                    fileBytes(Image, Sym.Addr, Size, true) ? Size : 0, true);
  };
  std::optional<Symbol> Owner;
  for (const auto &Alt : Metadata.Alternatives) {
    if (!Owner || Alt.Site - Owner->Addr >= Owner->Size) {
      Owner = Symbols.textSymbolAtOrBefore(Alt.Site);
      if (Owner)
        publish(*Owner);
    }
    const auto publishTarget = [&](va_t Address) {
      if (Owner && Address - Owner->Addr < Owner->Size)
        return;
      if (const auto Target = Symbols.textSymbolAtOrBefore(Address);
          Target && Target->Addr == Address)
        publish(*Target);
    };
    if (Alt.DirectTarget != InvalidVA) {
      publishTarget(Alt.DirectTarget);
      continue;
    }
    const auto *Original = fileBytes(Image, Alt.Site, Alt.Size, true);
    const auto publishBranchTargets = [&](llvm::ArrayRef<uint8_t> Bytes) {
      for (size_t I = 0; I < Bytes.size(); I += 4)
        if (const auto Delta = branchDisplacement(readLE<uint32_t>(&Bytes[I])))
          if (const auto Address = relativeAddress(Alt.Site + I, *Delta))
            publishTarget(*Address);
    };
    publishBranchTargets(llvm::ArrayRef(Original, Alt.Size));
    for (const auto &Transfer : Metadata.replacementTransfersAt(Alt.Site))
      publishTarget(Transfer.Target);
  }
}

// A signed EFI stub can append a file-only certificate table at _edata.
// Its PE directory uses a file offset, not an RVA. Do not accept an
// arbitrary trailer or map any of the certificate over zero-fill storage.
bool endsAtKernelData(BinaryImage &Image, uint64_t DataEnd) {
  if (DataEnd == Image.Raw.size())
    return true;
  if (DataEnd > Image.Raw.size() || DataEnd % 8 ||
      !llvm::toStringRef(Image.Raw).starts_with("MZ"))
    return false;
  const auto PE = locatePEHeaders(Image.Raw.data(), Image.Raw.size());
  if (!PE.Is64 ||
      PE.FileHeader->Machine != llvm::COFF::IMAGE_FILE_MACHINE_ARM64)
    return false;
  return linux_arm64::hasCertificateSuffix(PE, DataEnd, Image.Raw.size());
}

// Text-only builds omit BSS bounds. The final writable EFI section gives
// an independent zero-fill extent when its file and virtual coordinates
// match the flat mapping and both headers agree on the allocation.
bool hasRawEFITail(BinaryImage &Image, uint64_t ImageSize) {
  if (!llvm::toStringRef(Image.Raw).starts_with("MZ"))
    return false;
  const auto PE = locatePEHeaders(Image.Raw.data(), Image.Raw.size());
  if (!PE.Is64 ||
      PE.FileHeader->Machine != llvm::COFF::IMAGE_FILE_MACHINE_ARM64 ||
      getPESizeOfImage(PE) != ImageSize)
    return false;
  bool Tail = false;
  uint64_t Limit = getPESizeOfHeaders(PE);
  forEachPESection(PE, [&](const PESectionFields &S, uint16_t I) {
    if (I + 1 != PE.NumSections) {
      Limit = std::max(Limit, uint64_t(S.VirtualAddress) +
                                  std::max(S.SizeOfRawData, S.VirtualSize));
      return;
    }
    constexpr unsigned RW =
        llvm::COFF::IMAGE_SCN_MEM_READ | llvm::COFF::IMAGE_SCN_MEM_WRITE;
    Tail =
        (S.Characteristics & RW) == RW && S.VirtualAddress >= Limit &&
        S.PointerToRawData == S.VirtualAddress &&
        uint64_t(S.VirtualAddress) + S.VirtualSize == ImageSize &&
        endsAtKernelData(Image, uint64_t(S.PointerToRawData) + S.SizeOfRawData);
  });
  return Tail;
}

void appendBSS(BinaryImage &Image, va_t Begin, va_t End) {
  if (Begin >= End)
    return;
  Segment BSS;
  BSS.Name = section_names::elf::Bss;
  BSS.VA = Begin;
  BSS.Size = End - Begin;
  BSS.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  if (BSS.Size <= limits::kMaxSegmentZeroFill)
    BSS.Data.resize(static_cast<size_t>(BSS.Size), 0);
  Section Sec;
  Sec.Name = Sec.SegmentName = BSS.Name;
  Sec.VA = BSS.VA;
  Sec.Size = BSS.Size;
  Sec.Flags = BSS.Flags;
  Image.Segments.push_back(std::move(BSS));
  Image.Sections.push_back(std::move(Sec));
}

// Older head.S clears [__bss_start, __bss_stop) with __pi_memset. The
// file can end before the aligned _edata, or lack data symbols entirely.
// Use the actual two adr_l operands, not the remaining boot allocation.
void mapStartupBSS(BinaryImage &Image,
                   const linux_arm64::KernelSymbols &Symbols,
                   uint64_t ImageSize) {
  const auto &Routines = Symbols.Routines;
  const auto Boot = llvm::find_if(Routines, [](const auto &R) {
    return R.Name == "__primary_switched" || R.Name == "__mmap_switched";
  });
  if (Boot == Routines.end() || Boot->Entry % 4)
    return;
  const auto *Code = fileBytes(Image, Boot->Entry, Boot->Size, true);
  if (!Code)
    return;
  const auto word = [&](size_t At) { return readLE<uint32_t>(Code + At); };
  const auto address = [&](size_t At, unsigned Reg) -> std::optional<va_t> {
    return linux_arm64::bootDataAddress(word(At), word(At + 4),
                                        Boot->Entry - Image.Base + At, Reg);
  };
  for (size_t I = 0; I + 32 <= Boot->Size; I += 4) {
    if (word(I + 8) != 0xaa1f03e1 ||  // mov x1, xzr
        word(I + 20) != 0xcb000042 || // sub x2, x2, x0
        !branch::A64BranchLink.matches(word(I + 24)) ||
        word(I + 28) != 0xd5033a9f) // dsb ishst
      continue;
    const auto Target =
        branch::a64BranchTarget(word(I + 24), Boot->Entry + I + 24);
    if (!Target || !llvm::any_of(Routines, [&](const auto &R) {
          return R.Entry == *Target &&
                 R.ABI == AArch64LinuxRoutineABI::MemorySet;
        }))
      continue;
    const auto Start = address(I, 0), Stop = address(I + 12, 2);
    if (!Start || !Stop || *Start < Image.Raw.size() ||
        *Start > llvm::alignTo(Image.Raw.size(), branch::A64PageBytes) ||
        *Start >= *Stop || *Stop > ImageSize)
      return;
    const va_t Begin = Image.Base + *Start, End = Image.Base + *Stop;
    if ((Symbols.EData && *Symbols.EData != Begin) ||
        (Symbols.BSSStart && *Symbols.BSSStart != Begin) ||
        (Symbols.BSSStop && *Symbols.BSSStop != End))
      return;
    appendBSS(Image, Begin, End);
    return;
  }
}

void mapRawBSS(BinaryImage &Image, const linux_arm64::KernelSymbols &Symbols,
               uint64_t ImageSize) {
  if (ImageSize > InvalidVA - Image.Base || ImageSize <= Image.Raw.size())
    return;
  va_t Begin = Image.Base + Image.Raw.size(), End = Image.Base + ImageSize;
  if (Symbols.EData && *Symbols.EData > Begin)
    return mapStartupBSS(Image, Symbols, ImageSize);
  if (Symbols.EData || Symbols.BSSStart || Symbols.BSSStop) {
    if (!Symbols.EData || !Symbols.BSSStart || !Symbols.BSSStop ||
        !endsAtKernelData(Image, *Symbols.EData - Image.Base) ||
        *Symbols.BSSStart < *Symbols.EData || *Symbols.BSSStop > End)
      return;
    // A forced raw load keeps all file bytes. Only the unoccupied suffix
    // can be mapped if a certificate covers the start of the EFI tail.
    if (*Symbols.BSSStart < Begin && !hasRawEFITail(Image, ImageSize))
      return;
    Begin = std::max(Begin, *Symbols.BSSStart);
    End = *Symbols.BSSStop;
  } else if (!hasRawEFITail(Image, ImageSize)) {
    return mapStartupBSS(Image, Symbols, ImageSize);
  }
  appendBSS(Image, Begin, End);
}

// Before the arm64 header carried image_size, head.S placed seven linked
// pointers immediately before __mmap_switched. The first points at the code;
// ADR and LDP load the next two (__bss_start and _end) for its zeroing loop.
// Only map what the loop actually clears, never an inferred ADRP page range.
void mapLegacyBSS(BinaryImage &Image, const linux_arm64::KernelSymbols &Symbols,
                  llvm::ArrayRef<uint8_t> Bytes) {
  if (Symbols.Addresses != linux_arm64::KernelSymbols::Encoding::Absolute ||
      Symbols.BSSStart || Symbols.BSSStop || Symbols.EData ||
      Bytes.size() > InvalidVA - Image.Base ||
      Bytes.size() > InvalidVA - Symbols.LinkText || Bytes.size() % 8)
    return;
  const auto Text = llvm::find_if(Symbols.LinkerAddresses, [](const auto &S) {
    return S.second == "_stext";
  });
  if (Text == Symbols.LinkerAddresses.end() ||
      Text->first - Image.Base > Bytes.size())
    return;
  const va_t Begin = Image.Base + Bytes.size();
  for (const auto &Seg : Image.Segments)
    if (Seg.VA > Begin || Seg.Size > Begin - Seg.VA)
      return;
  constexpr size_t TableSize = 7 * sizeof(uint64_t);
  constexpr uint32_t Clear[] = {
      0xa8c11c66, // ldp x6, x7, [x3], #16
      0xeb0700df, // cmp x6, x7
      0x54000062, // b.hs done
      0xf80084df, // str xzr, [x6], #8
      0x17fffffd, // b cmp
  };
  va_t End = 0;
  for (size_t At = 64;
       At + TableSize + 4 + sizeof(Clear) <= Text->first - Image.Base;
       At += 8) {
    const size_t Code = At + TableSize;
    if (readLE<uint64_t>(&Bytes[At]) != Symbols.LinkText + Code ||
        readLE<uint64_t>(&Bytes[At + 8]) != Symbols.LinkText + Bytes.size() ||
        readLE<uint32_t>(&Bytes[Code]) !=
            aarch64::encodePCRelativeAddress(aarch64::AddressInstruction::ADR,
                                             3, Code, At + 8))
      continue;
    for (size_t I = 0; I < std::size(Clear); ++I)
      if (readLE<uint32_t>(&Bytes[Code + 4 + 4 * I]) != Clear[I])
        return;
    const auto Stop = readLE<uint64_t>(&Bytes[At + 16]);
    if (End || Stop % 8 || Stop <= Symbols.LinkText + Bytes.size() ||
        Stop - Symbols.LinkText > InvalidVA - Image.Base)
      return;
    End = Image.Base + (Stop - Symbols.LinkText);
  }
  if (End)
    appendBSS(Image, Begin, End);
}

} // namespace

llvm::ArrayRef<AArch64LinuxAlternativeTransfer>
AArch64LinuxKernelMetadata::replacementTransfersAt(va_t Site) const {
  if (ReplacementTransfers.empty() ||
      Site < ReplacementTransfers.front().Site ||
      Site > ReplacementTransfers.back().Site)
    return {};
  const auto Begin =
      std::lower_bound(ReplacementTransfers.begin(), ReplacementTransfers.end(),
                       Site, [](const auto &Transfer, va_t Address) {
                         return Transfer.Site < Address;
                       });
  const auto End =
      std::find_if(Begin, ReplacementTransfers.end(),
                   [&](const auto &Transfer) { return Transfer.Site != Site; });
  return llvm::ArrayRef(ReplacementTransfers)
      .slice(Begin - ReplacementTransfers.begin(), End - Begin);
}

bool AArch64LinuxKernelMetadata::isReplacementStorage(va_t Address) const {
  const auto Past = std::upper_bound(
      ReplacementRanges.begin(), ReplacementRanges.end(), Address,
      [](va_t VA, const auto &Range) { return VA < Range.first; });
  return Past != ReplacementRanges.begin() && Address < std::prev(Past)->second;
}

std::optional<std::pair<va_t, uint64_t>>
AArch64LinuxKernelMetadata::embeddedDataAt(va_t Address) const {
  const auto After =
      llvm::upper_bound(EmbeddedData, Address, [](va_t VA, const auto &Span) {
        return VA < Span.first;
      });
  if (After != EmbeddedData.begin()) {
    const auto &Span = *std::prev(After);
    if (Address - Span.first < Span.second)
      return Span;
  }
  return std::nullopt;
}

llvm::StringRef
AArch64LinuxKernelMetadata::formatString(const BinaryImage &Image, va_t Target,
                                         unsigned Argument, va_t Addr) const {
  const auto It = RoutineABIs.find(Target);
  const unsigned Prefix =
      It == RoutineABIs.end() ? 0 : aarch64LinuxFormatPrefix(It->second);
  if (!Prefix || Argument != Prefix - 1 || !Image.BytePatchRanges.empty() ||
      Image.IsRelocatable || Image.Format != BinaryFormat::COFF ||
      Image.Arch != Arch::AArch64)
    return {};

  // EFI .text holds the kernel's string pool too. A pair of kallsyms
  // labels bounds storage, not an individual string. Only this parameter
  // proves a read through its terminator and no use of the other bytes.
  const auto *Seg = Image.getSegmentFor(Addr);
  if (!Seg || !Seg->isReadable() || Seg->isWritable() ||
      Addr - Seg->VA >= Seg->Data.size())
    return {};
  const size_t Offset = Addr - Seg->VA;
  uint64_t Room =
      std::min<uint64_t>(limits::kMaxStringScanLen, Seg->Data.size() - Offset);
  const auto Span = embeddedDataAt(Addr);
  const bool ReadOnly =
      ReadOnlyData.first <= Addr && Addr < ReadOnlyData.second;
  if (!Span && !ReadOnly)
    return {};
  if (Span)
    Room = std::min(Room, Span->second - (Addr - Span->first));
  if (ReadOnly)
    Room = std::min(Room, ReadOnlyData.second - Addr);

  const auto Bytes = llvm::toStringRef(Seg->Data).substr(Offset, Room);
  const size_t N = Bytes.find('\0');
  if (!N || N == llvm::StringRef::npos || N + 1 > InvalidVA - Addr ||
      !Image.readOnlyAfterRelocations(Addr, N + 1) ||
      overlapsRuntimeCallablePointerSlot(Image, Addr, N + 1) ||
      hasRelocationProvenanceIn(Image, Addr > 7 ? Addr - 7 : 0, Addr + N + 1))
    return {};
  const auto Text = Bytes.take_front(N);
  for (unsigned char C : Text)
    if ((C < 32 || C > 126) && C != '\n' && C != '\r' && C != '\t')
      return {};
  return Text;
}

bool AArch64LinuxKernelMetadata::supportsTextLabel(va_t Address,
                                                   llvm::StringRef Name,
                                                   uint64_t Length) const {
  if (!EmbeddedTextNames)
    return false;
  const auto It = llvm::lower_bound(EmbeddedTextStarts, Address);
  return It != EmbeddedTextStarts.end() && *It == Address &&
         EmbeddedTextNames->supports(It - EmbeddedTextStarts.begin(), Address,
                                     Length, Name);
}

bool AArch64LinuxKernelMetadata::isNoReturnTextLabel(
    va_t Address, llvm::StringRef Name) const {
  if (!libc::isLinuxKernelNoReturnName(Name))
    return false;
  // An exact public definition keeps its termination contract when an
  // alias shares its address. A private homonym at another address does not.
  if (!EmbeddedTextNames ||
      libc::isLinuxKernelNoReturnName(Name, /*GlobalText=*/false))
    return true;
  const auto It = llvm::lower_bound(EmbeddedTextStarts, Address);
  return It != EmbeddedTextStarts.end() && *It == Address &&
         EmbeddedTextNames->anyName(
             It - EmbeddedTextStarts.begin(),
             [&](llvm::StringRef Label, bool Global) {
               return Global && Label == Name;
             },
             /*RequireUniqueGlobal=*/false);
}

bool AArch64LinuxKernelMetadata::hasEmbeddedTextStart(va_t Address) const {
  return std::binary_search(EmbeddedTextStarts.begin(),
                            EmbeddedTextStarts.end(), Address);
}

bool AArch64LinuxKernelMetadata::hasEmbeddedFunctionStart(va_t Address) const {
  return std::binary_search(EmbeddedFunctionStarts.begin(),
                            EmbeddedFunctionStarts.end(), Address);
}

bool AArch64LinuxKernelMetadata::isFatalBugAt(va_t Address,
                                              const BinaryImage &Image) const {
  return std::binary_search(FatalBugSites.begin(), FatalBugSites.end(),
                            Address) &&
         (Image.BytePatchRanges.empty() ||
          !Image.hasBytePatchIn(BugTableStart, BugTableSize));
}

bool AArch64LinuxKernelMetadata::isWarningAt(va_t Address,
                                             const BinaryImage &Image) const {
  return std::binary_search(WarningSites.begin(), WarningSites.end(),
                            Address) &&
         (Image.BytePatchRanges.empty() ||
          (!Image.hasBytePatchIn(BugTableStart, BugTableSize) &&
           !Image.hasBytePatchIn(Address, 4)));
}

std::optional<std::vector<AArch64LinuxPhysicalPatch>>
aarch64LinuxPhysicalPatches(const BinaryImage &Image, va_t Begin, va_t End) {
  std::vector<AArch64LinuxPhysicalPatch> Patches;
  const auto *Kernel = Image.AArch64LinuxKernel.get();
  if (!Kernel || !Kernel->TableSize)
    return Patches;
  const va_t Start = Kernel->TableStart;
  const auto *Records = fileBytes(Image, Start, Kernel->TableSize);
  if (!Records)
    return std::nullopt;
  for (size_t Offset = 0; Offset != Kernel->TableSize; Offset += RecordSize) {
    const auto *Record = Records + Offset;
    const auto Site = relativeAddress(Start + Offset, readLE<int32_t>(Record));
    const uint8_t Size = Record[10];
    if (!Site || *Site >= End || (*Site < Begin && Begin - *Site >= Size))
      continue;
    const auto Replacement =
        relativeAddress(Start + Offset + 4, readLE<int32_t>(Record + 4));
    const uint16_t Cap = readLE<uint16_t>(Record + 8);
    const bool Callback = Record[11] == 0;
    if (*Site < Begin || !Size || Size > End - *Site || !Replacement ||
        ((*Site | *Replacement | Size) & 3))
      return std::nullopt;
    if (Callback
            ? !fileBytes(Image, *Replacement, sizeof(uint32_t), true)
            : Size != Record[11] || !isAArch64LinuxAlternativeCapability(Cap) ||
                  !fileBytes(Image, *Replacement, Size))
      return std::nullopt;
    Patches.push_back({*Site, *Replacement, Cap, Size, Callback});
  }
  llvm::SmallVector<std::pair<va_t, va_t>, 8> Ranges;
  for (const auto &Patch : Patches)
    Ranges.emplace_back(Patch.Site, Patch.Site + Patch.Size);
  llvm::sort(Ranges);
  for (size_t I = 1; I < Ranges.size(); ++I)
    if (Ranges[I - 1].second > Ranges[I].first)
      return std::nullopt;
  return Patches;
}

bool linux_arm64::hasImageHeader(llvm::ArrayRef<uint8_t> Bytes) {
  return Bytes.size() >= 64 &&
         readLE<uint32_t>(Bytes.data() + MagicOffset) == ImageMagic;
}

uint64_t aarch64LinuxImageSize(llvm::ArrayRef<uint8_t> Header) {
  return linux_arm64::hasImageHeader(Header)
             ? readLE<uint64_t>(Header.data() + 16)
             : 0;
}

// A non-EFI head.S starts with B and a reserved word. LLVM can mistake
// the first two zero bytes of that branch for a COFF object. Check the
// boot fields and the actual displacement before preferring this format.
std::optional<uint64_t>
linux_arm64::flatBootEntry(llvm::ArrayRef<uint8_t> Bytes) {
  const uint64_t Size = aarch64LinuxImageSize(Bytes);
  if (!Size || Size < Bytes.size() || Size % branch::A64PageBytes)
    return std::nullopt;
  const auto *Header = Bytes.data();
  const auto Word = readLE<uint32_t>(Header);
  if (!branch::A64Branch.matches(Word) || readLE<uint32_t>(Header + 4) ||
      readLE<uint64_t>(Header + 8) % branch::A64PageBytes ||
      (readLE<uint64_t>(Header + 24) & ~uint64_t(0xe)) ||
      readLE<uint64_t>(Header + 32) || readLE<uint64_t>(Header + 40) ||
      readLE<uint64_t>(Header + 48) || readLE<uint32_t>(Header + 60))
    return std::nullopt;
  const auto Target = branch::a64BranchTarget(Word, 0);
  if (!Target || *Target < 64 || !rangeInBounds(*Target, 4, Bytes.size()))
    return std::nullopt;
  return Target;
}

std::vector<std::pair<va_t, va_t>>
aarch64LinuxTraceSystemPointers(const BinaryImage &Image) {
  if (!Image.AArch64LinuxKernel || !Image.isELF() || Image.IsRelocatable ||
      !Image.BytePatchRanges.empty())
    return {};
  // include/trace/stages/init.h emits the system string. trace_events.h
  // initializes the first two fields of each event class to its address
  // and the probe for that class. Require the whole relation, not a string
  // looking like a subsystem name at the next byte after a table.
  llvm::DenseSet<va_t> Systems;
  llvm::DenseMap<va_t, llvm::StringRef> Probes;
  llvm::SmallVector<std::pair<va_t, llvm::StringRef>> Classes;
  for (const Symbol &S : Image.Symbols) {
    if (S.Origin != NameOrigin::Stated || S.IsSection || !S.Size)
      continue;
    llvm::StringRef Name = S.Name;
    if (S.IsFunc) {
      if (Name.consume_front("trace_event_raw_event_") && !Name.empty())
        Probes.try_emplace(S.Addr, Name);
    } else if (Name.consume_front("event_class_") && !Name.empty() &&
               S.Size >= 16 && S.Addr % 8 == 0) {
      Classes.emplace_back(S.Addr, Name);
    } else if (Name.consume_front("str__") &&
               Name.consume_back("__trace_system_name") && !Name.empty() &&
               S.Size == Name.size() + 1) {
      const auto *Bytes = Image.readVA(S.Addr, S.Size);
      if (Bytes && !Bytes[Name.size()] &&
          llvm::StringRef(reinterpret_cast<const char *>(Bytes), Name.size()) ==
              Name)
        Systems.insert(S.Addr);
    }
  }
  std::vector<std::pair<va_t, va_t>> Fields;
  for (const auto &[Slot, Event] : Classes) {
    if (!Image.DataPtrRelocSlots.count(Slot) ||
        !Image.CodePtrRelocSlots.count(Slot + 8))
      continue;
    const uint8_t *Data = Image.readVA(Slot, 16);
    if (!Data)
      continue;
    const va_t System = readLE<uint64_t>(Data);
    const auto Probe = Probes.find(readLE<uint64_t>(Data + 8));
    if (Probe != Probes.end() && Probe->second == Event &&
        Systems.contains(System))
      Fields.emplace_back(Slot, System);
  }
  llvm::sort(Fields);
  return Fields;
}

bool isAArch64LinuxKernelImage(const BinaryImage &Image) {
  return Image.Arch == Arch::AArch64 &&
         (Image.Format == BinaryFormat::Raw ||
          Image.Format == BinaryFormat::COFF) &&
         hasImageMagic(Image, Image.Base);
}

bool aarch64LinuxExceptionReturnToCaller(const BinaryImage &Image, va_t Entry) {
  const auto *Kernel = Image.AArch64LinuxKernel.get();
  if (!Kernel)
    return false;
  const auto ABI = Kernel->RoutineABIs.find(Entry);
  return ABI != Kernel->RoutineABIs.end() &&
         ABI->second == AArch64LinuxRoutineABI::BootModeInit &&
         !Image.functionHasBytePatch(Entry);
}

unsigned
AArch64LinuxKernelMetadata::kvmHostCallInputCount(const BinaryImage &Image,
                                                  uint64_t FunctionId) const {
  const uint64_t Slot = FunctionId - KVMHostCallBase;
  if (!KVMHostCalls.empty()) {
    if (Slot >= KVMHostCalls.size() || !KVMHostCalls[Slot].Inputs)
      return 0;
    const auto &Call = KVMHostCalls[Slot];
    const va_t Field = KVMHostCallTable + Slot * 8;
    const auto [RelaStart, RelaSize] = KVMHostCallRelocations;
    if (Image.hasBytePatchIn(Field, 8) ||
        Image.hasBytePatchIn(RelaStart, RelaSize) ||
        Image.functionHasBytePatch(Call.Handler))
      return 0;
    return Call.Inputs;
  }
  // android13-5.10 and android13-5.15 omit nVHE names in kallsyms.
  // The setup prefix in asm/kvm_asm.h is hyp_init, get_mdcr_el2, pkvm_init.
  // Never apply these positions to a named dispatch table or another release.
  if (Android13HostSetup) {
    constexpr uint8_t Inputs[] = {2, 1, 6};
    return Slot < std::size(Inputs) ? Inputs[Slot] : 0;
  }
  return Android12 && Slot < std::size(Android12HostServices)
             ? Android12HostServices[Slot].Inputs
             : 0;
}

void readAArch64LinuxKernelMetadata(BinaryImage &Image,
                                    llvm::ArrayRef<uint8_t> ImageBytes) {
  if (Image.Arch != Arch::AArch64 || Image.IsRelocatable)
    return;
  if (Image.Format == BinaryFormat::ELF)
    return linux_arm64::populateKernelMetadata(Image, ImageBytes, nullptr);
  // Early arm64 EFI stubs can omit the mapping for the PE headers.
  if (!isAArch64LinuxKernelImage(Image) &&
      !(Image.Format == BinaryFormat::COFF &&
        linux_arm64::hasImageHeader(ImageBytes)))
    return;
  if (auto Symbols = linux_arm64::readKallsyms(ImageBytes, Image.Base))
    linux_arm64::populateKernelMetadata(Image, ImageBytes, &*Symbols);
}

void linux_arm64::populateKernelMetadata(BinaryImage &Image,
                                         llvm::ArrayRef<uint8_t> ImageBytes,
                                         const KernelSymbols *Symbols) {
  AArch64LinuxKernelMetadata Metadata;
  PendingPatches Excluded;
  std::optional<size_t> FirstAlternativeSymbol;
  LinuxRelease Release;
  // Linker assignments can inherit the preceding section's type. They
  // establish a single address, not the contents of a loadable segment.
  const auto recordAddress = [&](va_t Address, const std::string &Name,
                                 uint64_t Size, uint64_t Extent = 0) {
    if (Address < Image.Base || (Address == Image.Base) != (Name == "_text") ||
        Size < 4096 || Size > InvalidVA - Image.Base)
      return;
    const va_t End = Image.Base + Size;
    if (Address > End || Extent > End - Address)
      return;
    const auto *Seg = Image.getSegmentFor(Address);
    if (Seg && !Seg->isReadable())
      return;
    if (Name == "_end") {
      if (Address != End)
        return;
      Metadata.BootEnd = End;
    } else if (linux_arm64::isVectorTable(Name)) {
      if (Address % 2048 || !Seg || !Seg->isExecutable() ||
          Extent > Seg->Size - (Address - Seg->VA))
        return;
    } else if (Name == "kallsyms_names") {
      if (!Seg || Address % 4)
        return;
    } else if (Name == "__hibernate_exit_text_start" ||
               Name == "__hyp_text_start") {
      if (!Seg || !Seg->isExecutable())
        return;
    } else if (Name == "_einittext" || Name == "__hibernate_exit_text_end" ||
               Name == "__hyp_text_end" || Name == "__bss_stop" ||
               Name == "__kvm_nvhe___per_cpu_end") {
      if (!Image.getSegmentFor(Address - 1))
        return;
    } else if (Address % 4096 || End - Address < 4096) {
      return;
    }
    using Link = AArch64LinuxKernelMetadata::LinkerAddress;
    Metadata.LinkerAddresses.try_emplace(Address, Link{Name});
    // Vector selection can publish the table's one-past address. Only a
    // sized symbol provides the bound, never a nearby label or padding.
    if (Extent && Name == "__bp_harden_el1_vectors" && Extent % 2048 == 0)
      Metadata.LinkerAddresses.try_emplace(Address + Extent,
                                           Link{Name, Extent});
  };
  const auto knownABI = [&](AArch64LinuxRoutineABI ABI) {
    if (ABI == AArch64LinuxRoutineABI::RCUEnterCommon)
      return Release.atLeast(4, 14);
    if (ABI == AArch64LinuxRoutineABI::PendingWakeups)
      return Release.atLeast(3, 16);
    if (ABI == AArch64LinuxRoutineABI::RCUPrepareForIdle ||
        ABI == AArch64LinuxRoutineABI::KernelTime)
      return Release.atLeast(4, 4);
    // Android common 5.10 derives the instruction width from the vCPU.
    if (ABI == AArch64LinuxRoutineABI::KVMSkipInstruction32)
      return Release.Android12;
    if (ABI == AArch64LinuxRoutineABI::FlushSMPCallQueue ||
        ABI == AArch64LinuxRoutineABI::Schedule)
      return Release.atLeast(3, 16);
    // arm64 dropped the explicit CPU number in 5.9.
    if (ABI == AArch64LinuxRoutineABI::SwitchMemoryContext)
      return Release.atLeast(3, 18);
    // These signatures differ across Linux releases. Bind their 5.10 forms
    // when the banner identifies that ABI.
    return Release.Linux510 ||
           (ABI != AArch64LinuxRoutineABI::ApplyAlternatives &&
            ABI != AArch64LinuxRoutineABI::PSCICpuSuspendEnter &&
            ABI != AArch64LinuxRoutineABI::KVMHypMappings &&
            ABI != AArch64LinuxRoutineABI::KVMTimerReadSysreg &&
            ABI != AArch64LinuxRoutineABI::KVMTimerWriteSysreg);
  };
  std::optional<Symbol> UserReturn, UserReturnFinish;
  llvm::SmallVector<Symbol, 2> UserReturnWork;
  const auto registerRoutine =
      [&](llvm::StringRef Name, va_t Entry, uint64_t Size,
          std::optional<AArch64LinuxRoutineABI> Signature) {
        if (!fileBytes(Image, Entry, 4, true) ||
            Metadata.isReplacementStorage(Entry))
          return false;
        if (!Signature)
          return true;
        const auto ABI = *Signature;
        if (!knownABI(ABI))
          return false;
        if (ABI == AArch64LinuxRoutineABI::UserReturnWork) {
          UserReturnWork.push_back({Name.str(), Entry, Size});
          return false;
        }
        if (Name == "ret_to_user")
          UserReturn = Symbol{Name.str(), Entry, Size};
        else if (Name == "finish_ret_to_user")
          UserReturnFinish = Symbol{Name.str(), Entry, Size};
        if ((ABI == AArch64LinuxRoutineABI::ListAddCheck ||
             ABI == AArch64LinuxRoutineABI::ListDeleteCheck) &&
            hasListPreserveMostFrame(Image, Entry, Size))
          Metadata.PreservedGPRs.emplace_back(Entry, 0xfe00u); // x9-x15
        if ((ABI == AArch64LinuxRoutineABI::AtomicFetch ||
             ABI == AArch64LinuxRoutineABI::AtomicFetch64) &&
            savesAtomicScratch(Image, Entry, Size,
                               ABI == AArch64LinuxRoutineABI::AtomicFetch64))
          Metadata.PreservedGPRs.emplace_back(Entry, 1u << 8);
        Metadata.RoutineABIs.emplace(Entry, Release.signature(ABI));
        return true;
      };
  const auto recordColdPart = [&](const Symbol &Cold, const Symbol &Owner,
                                  std::optional<va_t> Rejoin) {
    if (!continuesKernelFrame(Image, Owner, Cold))
      return;
    Image.ContinuationCodeStarts.insert(Cold.Addr);
    if (Rejoin && *Rejoin > Owner.Addr && *Rejoin - Owner.Addr < Owner.Size &&
        !Metadata.isReplacementStorage(Cold.Addr))
      Metadata.ColdContinuations.emplace(
          Cold.Addr, AArch64LinuxKernelMetadata::ColdContinuation{
                         Cold.Addr + Cold.Size, Owner.Addr, Owner.Size});
  };
  const auto publishUserReturnWork = [&] {
    if (!UserReturn || !UserReturnFinish)
      return;
    for (const auto &Work : UserReturnWork)
      if (const auto Size =
              userReturnWorkSize(Image, *UserReturn, *UserReturnFinish, Work)) {
        Metadata.RoutineABIs.emplace(Work.Addr,
                                     AArch64LinuxRoutineABI::UserReturnWork);
        Image.addSymbol(Work.Name, Work.Addr, *Size, true);
        if (!UserReturnFinish->Size)
          Image.addSymbol(UserReturnFinish->Name, UserReturnFinish->Addr,
                          Work.Addr - UserReturnFinish->Addr, true);
        break;
      }
  };
  if (Image.Format == BinaryFormat::ELF) {
    const Section *Alt = Image.getSectionByName(".altinstructions");
    const Section *Bugs = Image.getSectionByName("__bug_table");
    const Section *Jumps = Image.getSectionByName("__jump_table");
    // vmlinux linker scripts may collect the records into a larger output
    // section. In that case the linker symbols bound them inside that section.
    const auto headerIn = [&](llvm::StringRef Name) {
      const Section *Section = Image.getSectionByName(Name);
      return Section && hasImageMagic(Image, Section->VA);
    };
    bool BootImage = headerIn(".head.text") || headerIn(".text");
    if (!Alt && !Bugs && !Jumps && !BootImage)
      return;
    std::optional<va_t> Start, End, BugStart, BugEnd;
    std::optional<va_t> JumpStart, JumpEnd, ReadOnlyStart, ReadOnlyEnd;
    struct GuestLabels {
      const Symbol *Owner = nullptr;
      Symbol *Exit = nullptr;
      va_t Site = InvalidVA, AfterISB = InvalidVA;
    } Guests[2];
    va_t KVMExStart = InvalidVA, KVMExEnd = InvalidVA;
    const Symbol *HostCalls = nullptr;
    const Symbol *NopCallback = nullptr;
    llvm::DenseMap<llvm::StringRef, ColdFragment> ColdParts;
    for (const Symbol &Sym : Image.Symbols) {
      if (Sym.Origin != NameOrigin::Stated)
        continue;
      if (Sym.Name == "_text")
        BootImage |= hasImageMagic(Image, Sym.Addr);
      else if (Sym.Name == "__alt_instructions")
        Start = Sym.Addr;
      else if (Sym.Name == "__alt_instructions_end")
        End = Sym.Addr;
      else if (Sym.IsFunc && Sym.Name == "alt_cb_patch_nops")
        NopCallback = &Sym;
      else if (Sym.Name == "__start___kvm_ex_table")
        KVMExStart = Sym.Addr;
      else if (Sym.Name == "__stop___kvm_ex_table")
        KVMExEnd = Sym.Addr;
      else if (Sym.Name == "__start___bug_table")
        BugStart = Sym.Addr;
      else if (Sym.Name == "__stop___bug_table")
        BugEnd = Sym.Addr;
      else if (Sym.Name == "__start___jump_table")
        JumpStart = Sym.Addr;
      else if (Sym.Name == "__stop___jump_table")
        JumpEnd = Sym.Addr;
      else if (Sym.Name == "__start_ro_after_init")
        ReadOnlyStart = Sym.Addr;
      else if (Sym.Name == "__end_ro_after_init")
        ReadOnlyEnd = Sym.Addr;
      else if (Sym.Name == "linux_banner" && !Sym.IsFunc)
        Release = linuxReleaseAt(Image, Sym.Addr);
      else if (Sym.Size && nvheSymbolName(Sym.Name) == "host_hcall")
        HostCalls = &Sym;
      else if (!Sym.IsFunc && Sym.Size && Sym.Name.ends_with(".cold")) {
        const auto [It, Unique] = ColdParts.try_emplace(
            llvm::StringRef(Sym.Name).drop_back(5), ColdFragment{&Sym});
        if (!Unique)
          It->second.Part = nullptr;
      }
    }
    if (BootImage && NopCallback)
      Metadata.NopCallback = {NopCallback->Addr, NopCallback->Size};
    if (BootImage && Start && End && *Start <= *End) {
      if (*Start != *End)
        readAlternatives(Image, *Start, *End - *Start, Metadata);
    } else if (Alt)
      readAlternatives(Image, Alt->VA, Alt->Size, Metadata);
    if (BootImage) {
      if (ReadOnlyStart && ReadOnlyEnd && *ReadOnlyStart < *ReadOnlyEnd)
        Metadata.ReadOnlyAfterInit = {*ReadOnlyStart, *ReadOnlyEnd};
      if (HostCalls)
        readKVMHostCalls(Image, *HostCalls, Image.Symbols, Metadata);
      if (BugStart && BugEnd)
        readBugTable(Image, *BugStart, *BugEnd, Metadata);
      else if (Bugs && Bugs->Size <= InvalidVA - Bugs->VA)
        readBugTable(Image, Bugs->VA, Bugs->VA + Bugs->Size, Metadata);
      if (JumpStart && JumpEnd)
        readJumpTable(Image, *JumpStart, *JumpEnd, Metadata);
      else if (Jumps && Jumps->Size <= InvalidVA - Jumps->VA)
        readJumpTable(Image, Jumps->VA, Jumps->VA + Jumps->Size, Metadata);
      const auto *Header = Image.readVA(Image.Base, 64);
      const uint64_t ImageSize =
          Header ? aarch64LinuxImageSize({Header, 64}) : 0;
      for (Symbol &Sym : Image.Symbols)
        if (!Sym.IsSection && Sym.Origin == NameOrigin::Stated) {
          if (!Sym.IsFunc && Sym.Name == "kallsyms_relative_base" &&
              (!Sym.Size || Sym.Size == 8) && Sym.Addr % 8 == 0 &&
              fileBytes(Image, Sym.Addr, 8))
            Metadata.KallsymsRelativeBase = Sym.Addr;
          if (!Sym.IsFunc && Sym.Size == 8 &&
              Sym.Name == "__kvm_nvhe_hyp_physvirt_offset")
            Metadata.HypPhysvirtOffset = Sym.Addr;
          if (Sym.IsFunc && !ColdParts.empty())
            if (auto It = ColdParts.find(Sym.Name); It != ColdParts.end()) {
              if (It->second.Owner)
                It->second.Part = nullptr;
              It->second.Owner = &Sym;
            }
          if (!Sym.IsFunc &&
              ((!Sym.Size && linux_arm64::isLinkerAddress(Sym.Name)) ||
               linux_arm64::isVectorTable(Sym.Name)))
            recordAddress(Sym.Addr, Sym.Name, ImageSize, Sym.Size);
          if (KVMExStart < KVMExEnd && KVMExEnd != InvalidVA) {
            const auto Name = nvheSymbolName(Sym.Name);
            auto &Guest =
                Guests[llvm::StringRef(Sym.Name).starts_with("__kvm_nvhe_")];
            if (Name == "__guest_enter" && Sym.IsFunc)
              Guest.Owner = &Sym;
            else if (Name == "__guest_exit" && !Sym.Size)
              Guest.Exit = &Sym;
            else if (Name == "abort_guest_exit_start" && !Sym.IsFunc)
              Guest.Site = Sym.Addr;
            else if (Name == "abort_guest_exit_end" && !Sym.IsFunc)
              Guest.AfterISB = Sym.Addr;
          }
          if (const auto ABI = linux_arm64::routineABI(Sym.Name);
              ABI && (Sym.IsFunc || aarch64LinuxHasPhysicalEntry(*ABI)) &&
              registerRoutine(Sym.Name, Sym.Addr, Sym.Size, *ABI) && Sym.Size)
            Sym.IsFunc = true;
        }
      // Preserve the declared size of __guest_enter. __guest_exit is a
      // separately selectable global inner label, not a new C call.
      for (const auto &[Owner, Exit, Site, AfterISB] : Guests) {
        if (!Owner || !Exit || Owner->Addr >= Exit->Addr ||
            Owner->Size > InvalidVA - Owner->Addr ||
            Site >= Owner->Addr + Owner->Size || Site > InvalidVA - 4 ||
            AfterISB != Site + 4)
          continue;
        const va_t Limit =
            Owner->Addr + kernelTextSize(Metadata, Owner->Addr, Owner->Size);
        if (const auto After = guestExitEnd(Image, Metadata, Exit->Addr, Site,
                                            Limit, KVMExStart, KVMExEnd)) {
          Exit->Size = *After - Exit->Addr;
          Exit->IsFunc = true;
        }
      }
      for (const auto &[Name, Fragment] : ColdParts)
        if (Fragment.Part && Fragment.Owner)
          recordColdPart(*Fragment.Part, *Fragment.Owner,
                         linearColdExit(Image, *Fragment.Part));
      publishUserReturnWork();
    }
  } else if (Symbols) {
    if (Symbols->RelativeBaseField)
      Metadata.KallsymsRelativeBase = Image.Base + *Symbols->RelativeBaseField;
    Metadata.HypPhysvirtOffset = Symbols->HypPhysvirtOffset;
    Metadata.UnnamedHypROData = Symbols->UnnamedHypROData;
    if (Symbols->ReadOnlyStart && Symbols->ReadOnlyEnd &&
        *Symbols->ReadOnlyStart < *Symbols->ReadOnlyEnd)
      Metadata.ReadOnlyAfterInit = {*Symbols->ReadOnlyStart,
                                    *Symbols->ReadOnlyEnd};
    const uint64_t ImageSize = aarch64LinuxImageSize(ImageBytes);
    if (!ImageSize)
      mapLegacyBSS(Image, *Symbols, ImageBytes);
    else if (Image.Format == BinaryFormat::Raw &&
             ImageBytes.size() == Image.Raw.size() &&
             (Image.Segments.size() == 1 || Symbols->Regions))
      mapRawBSS(Image, *Symbols, ImageSize);
    for (const auto &[Page, Name] : Symbols->LinkerAddresses) {
      if (linux_arm64::isExportBoundary(Name)) {
        auto [It, Inserted] = Metadata.ExportBoundaries.emplace(Name, Page);
        if (!Inserted && It->second != Page)
          It->second = InvalidVA;
      } else
        recordAddress(Page, Name, ImageSize);
    }
    // KALLSYMS_ALL=n can omit _end. Only a complete flat input and
    // both page directories proved from startup code can stand in for it.
    if (Symbols->InferredBootTables && Image.Format == BinaryFormat::Raw &&
        ImageBytes.size() == Image.Raw.size() && Image.Base % 4096 == 0)
      Metadata.BootEnd = Image.Base + ImageSize;
    if (Symbols->VersionBanner)
      Release = linuxReleaseAt(Image, *Symbols->VersionBanner);
    else if (Symbols->TextOnly)
      if (const auto At = textOnlyBanner(llvm::toStringRef(ImageBytes));
          At && *At < InvalidVA - Image.Base)
        Release = linuxReleaseAt(Image, Image.Base + *At);
    if ((!Symbols->TextOnly ||
         (Image.Format == BinaryFormat::COFF && Release.atLeast(6, 1))) &&
        Symbols->RodataStart && Symbols->RodataEnd &&
        *Symbols->RodataStart < *Symbols->RodataEnd &&
        fileBytes(Image, *Symbols->RodataStart,
                  *Symbols->RodataEnd - *Symbols->RodataStart))
      Metadata.ReadOnlyData = {*Symbols->RodataStart, *Symbols->RodataEnd};
    else if (Symbols->Regions && Symbols->TextOnly) {
      // The mapping calls prove a read-only interval, not the size of any
      // object within it. A raw slice or an overridden entry can stay flat.
      const va_t Start = Image.Base + Symbols->Regions->Rodata;
      const va_t End = Image.Base + Symbols->Regions->Init;
      if (const auto *Seg = Image.getSegmentFor(Start);
          Seg && !Seg->isExecutable() && !Seg->isWritable() &&
          Seg->contains(End - 1))
        Metadata.ReadOnlyData = {Start, End};
    }
    Metadata.Android13HostSetup =
        Release.Android13HostSetup && !Symbols->KVMHostTable &&
        Symbols->UnnamedHypROData.first < Symbols->UnnamedHypROData.second;
    const auto Relas = bootRelocations(Image, *Symbols);
    Metadata.LinkedTextBase = relocatedLinkText(*Symbols, Relas);
    if (!Relas.empty())
      Metadata.BootRelocations = {*Symbols->RelaStart, Relas.size()};
    Metadata.NopCallback = Symbols->NopCallback;
    // ARM64_HAS_LDAPR moved between arm64 capability tables.
    // Only the checked LDAR to LDAPR load with unchanged registers is
    // eligible. Other branches use the full data exclusions.
    if (Symbols->HasBTFLabel && Release.Major == 5) {
      if (Release.Android == 13 && Release.Minor == 10)
        Excluded.AcquireCapability = 59;
      else if (Release.Android == 13 && Release.Minor == 15)
        Excluded.AcquireCapability = 20;
      else if (Release.Android == 14 && Release.Minor == 15)
        Excluded.AcquireCapability = 23;
    }
#if defined(NEVERD_ANDROID12_GKI_BUILD)
    if (Release.Android12 && !Symbols->HasBTFLabel)
      Excluded.AcquireCapability = 59;
#endif
    if (Excluded.AcquireCapability)
      Excluded.TraceData.emplace();
    // Unmodelled patches can invalidate extent evidence even without BTF.
    if (Symbols->Alternatives && Symbols->AlternativesEnd &&
        *Symbols->Alternatives < *Symbols->AlternativesEnd) {
      readAlternatives(Image, *Symbols->Alternatives,
                       *Symbols->AlternativesEnd - *Symbols->Alternatives,
                       Metadata, &Excluded, &*Symbols);
    }
    if (Symbols->BugTable && Symbols->BugTableEnd)
      readBugTable(Image, *Symbols->BugTable, *Symbols->BugTableEnd, Metadata,
                   false, Symbols->LinkText);
    else if (Symbols->TextOnly)
      readTextOnlyBugTable(Image, ImageBytes, Metadata);
    if (Symbols->JumpTable && Symbols->JumpTableEnd)
      readJumpTable(Image, *Symbols->JumpTable, *Symbols->JumpTableEnd,
                    Metadata, &Excluded);
    const size_t FirstRoutine = Image.Symbols.size();
    for (const auto &Routine : Symbols->Routines) {
      uint64_t Size = kernelTextSize(Metadata, Routine.Entry, Routine.Size);
      if (Symbols->KVMExStart && Symbols->KVMExEnd &&
          nvheSymbolName(Routine.Name) == "__guest_exit" && Size &&
          Routine.Entry <= InvalidVA - 4 &&
          Size <= InvalidVA - 4 - Routine.Entry) {
        const va_t Site = Routine.Entry + Size;
        const auto First =
            Symbols->textSymbolAtOrBefore(Site, /*LocalLabel=*/true);
        const auto Last =
            Symbols->textSymbolAtOrBefore(Site + 4, /*LocalLabel=*/true);
        const auto sameContext = [&](llvm::StringRef Name) {
          return Name.starts_with("__kvm_nvhe_") ==
                 llvm::StringRef(Routine.Name).starts_with("__kvm_nvhe_");
        };
        if (First && First->Size == 4 && sameContext(First->Name) &&
            nvheSymbolName(First->Name) == "abort_guest_exit_start" && Last &&
            sameContext(Last->Name) &&
            nvheSymbolName(Last->Name) == "abort_guest_exit_end" &&
            Last->Size <= InvalidVA - Last->Addr) {
          const auto Limit =
              Last->Addr + kernelTextSize(Metadata, Last->Addr, Last->Size);
          if (const auto After =
                  guestExitEnd(Image, Metadata, Routine.Entry, Site, Limit,
                               *Symbols->KVMExStart, *Symbols->KVMExEnd))
            Size = *After - Routine.Entry;
        }
      }
      if (registerRoutine(Routine.Name, Routine.Entry, Size, Routine.ABI))
        Image.addSymbol(Routine.Name, Routine.Entry, Size, true);
    }
    publishUserReturnWork();
    FirstAlternativeSymbol = Image.Symbols.size();
    publishAlternativeEntries(Image, *Symbols, Metadata, FirstRoutine);
    for (const auto &Part : Symbols->ColdParts)
      if (const auto Exit = linearColdExit(Image, Part))
        if (const auto Owner = Symbols->textSymbolAtOrBefore(*Exit);
            Owner && Owner->Name == llvm::StringRef(Part.Name).drop_back(5))
          recordColdPart(Part, *Owner, Exit);
    auto TextNames = std::make_shared<linux_arm64::KernelTextNames>(*Symbols);
    // Both indexes and the validated symbol groups are in address order.
    // A range that ends at a label no longer contains it.
    auto Storage = llvm::ArrayRef(Metadata.ReplacementRanges);
    auto Linker = Metadata.LinkerAddresses.begin();
    const auto LastLinker = Metadata.LinkerAddresses.end();
    Symbols->forEachAddress([&](va_t Begin, va_t End,
                                linux_arm64::KernelAddressKind Kind,
                                llvm::ArrayRef<uint8_t> Group) {
      const bool Local = Kind == linux_arm64::KernelAddressKind::LocalText;
      if (Local || Kind == linux_arm64::KernelAddressKind::Text) {
        if (Local &&
            llvm::any_of(Metadata.GuestExitWindows, [&](const auto &Window) {
              return Begin == Window.Start || Begin == Window.Start + 4;
            }))
          return;
        while (Linker != LastLinker && Linker->first < Begin)
          ++Linker;
        if (Begin != Image.Base && Linker != LastLinker &&
            Linker->first == Begin)
          return;
        while (!Storage.empty() && Storage.front().second <= Begin)
          Storage = Storage.drop_front();
        if ((Storage.empty() || Begin < Storage.front().first) &&
            Begin % 4 == 0 && fileBytes(Image, Begin, 4, true)) {
          Metadata.EmbeddedTextStarts.push_back(Begin);
          Metadata.LocalTextStarts.push_back(Local);
          TextNames->append(End, Group);
        }
      } else if (Begin < End && !Image.imageBaseOffset(Begin)) {
        const Segment *Segment = Image.getSegmentFor(Begin);
        if (Segment && Segment->isReadable() && Segment->contains(End - 1))
          Metadata.EmbeddedData.emplace_back(Begin, End - Begin);
      }
    });
    if (!Metadata.EmbeddedTextStarts.empty())
      Metadata.EmbeddedTextNames = std::move(TextNames);
    if (Symbols->Addresses ==
            linux_arm64::KernelSymbols::Encoding::PCRelative &&
        !Symbols->LinkText && !Relas.empty())
      Metadata.LinkedTextBase =
          compactLinkText(Metadata, Relas, Image.Base, ImageSize);
    if (Symbols->KVMHostTable && Metadata.LinkedTextBase)
      readKVMHostCalls(Image, *Symbols->KVMHostTable, Symbols->KVMHostHandlers,
                       Metadata, Relas);
    if (Symbols->TextOnly && Release.atLeast(6, 1))
      recoverTextOnlyExportTables(Image, Metadata);
  }
  // Use the displayed declared name at a shared entry. Some kernel builds
  // put the void icache wrapper and the error-returning entry at the same VA.
  Metadata.Android12 = Release.Android12;
  for (auto &[Entry, ABI] : Metadata.RoutineABIs)
    if (const auto Chosen =
            linux_arm64::routineABI(Image.statedFunctionNameAt(Entry));
        Chosen && knownABI(*Chosen) &&
        (*Chosen != AArch64LinuxRoutineABI::UserReturnWork || *Chosen == ABI))
      ABI = Release.signature(*Chosen);
  // The general pass preserves these specialized entries. Resolve their
  // shared spellings before appending the rest of the kernel symbol table.
  if (Symbols && Metadata.EmbeddedTextNames)
    linux_arm64::publishEmbeddedFunctions(Image, *Symbols, Metadata,
                                          Excluded.finish(), Release.guestSVE(),
                                          Release.Name, FirstAlternativeSymbol);
  // The stored bytes become code only when copied to a selected patch site.
  // An executable output section alone does not give them function entries.
  for (const auto &[Start, End] : Metadata.ReplacementRanges) {
    auto Hint = Image.DataInCode.lower_bound(Start);
    for (va_t Address = Start; Address != End; Address += 4)
      Hint = std::next(Image.DataInCode.emplace_hint(Hint, Address));
  }
  if (!Metadata.LinkerAddresses.empty() || Metadata.ReadOnlyAfterInit.second ||
      Metadata.KallsymsRelativeBase || Metadata.HypPhysvirtOffset ||
      Metadata.UnnamedHypROData.second || Metadata.TableSize ||
      !Metadata.RoutineABIs.empty() || !Metadata.KVMHostCalls.empty() ||
      !Metadata.EmbeddedData.empty() || !Metadata.EmbeddedTextStarts.empty() ||
      !Metadata.FatalBugSites.empty() || !Metadata.WarningSites.empty() ||
      !Metadata.JumpLabels.empty())
    Image.AArch64LinuxKernel =
        std::make_shared<const AArch64LinuxKernelMetadata>(std::move(Metadata));
}

} // namespace neverd

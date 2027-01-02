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
#include "AArch64LinuxEL1Vectors.h"
#include "AArch64LinuxEntry.h"
#include "AArch64LinuxFrames.h"
#include "AArch64LinuxGuest.h"
#include "AArch64LinuxKallsyms.h"
#include "AArch64LinuxKernelInternal.h"
#include "AArch64LinuxVectors.h"

#include "neverd/Limits.h"
#include "neverd/libc/LinuxKernelNoReturn.h"
#include "neverd/loader/AArch64LinuxTrace.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/object/PELayout.h"
#include "neverd/object/SectionNames.h"
#include "neverd/support/AArch64LinuxBug.h"
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/BTFTable.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ISAEncoding.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/BinaryFormat/ELF.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <memory>
#include <optional>

namespace neverd {
using linux_arm64::branchDisplacement;
using linux_arm64::BugInstruction;
using linux_arm64::fileBytes;
using linux_arm64::FrameRanges;
using linux_arm64::hasControlTransfer;
using linux_arm64::hasPatch;
using linux_arm64::kernelTextSize;
using linux_arm64::PatchRanges;
using linux_arm64::physicalPatches;
using linux_arm64::RecordSize;
using linux_arm64::relativeAddress;

namespace {

constexpr size_t MagicOffset = 0x38;
constexpr uint32_t ImageMagic = 0x644d5241;
constexpr unsigned VerboseBugSize = 12;

bool hasImageMagic(const BinaryImage &Image, va_t Header) {
  if (Header > InvalidVA - MagicOffset)
    return false;
  const uint8_t *Word = Image.readVA(Header + MagicOffset, 4);
  return Word && readLE<uint32_t>(Word) == ImageMagic;
}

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
  // Only the validated record extent names both linker assignments.
  // In particular __stop___bug_table need not point at a storage object.
  using Link = AArch64LinuxKernelMetadata::LinkerAddress;
  Metadata.LinkerAddresses.try_emplace(Start, Link{"__start___bug_table"});
  Metadata.LinkerAddresses.try_emplace(End, Link{"__stop___bug_table"});
  for (size_t I = 0; I < Found.size(); ++I) {
    const auto [Site, Fatal] = Found[I];
    if (I && Found[I - 1].first == Site)
      continue;
    // A warning sorts first at a shared site and keeps the possible
    // resume. Only a unique record authenticates the WARN handler.
    if (Fatal)
      Metadata.FatalBugSites.push_back(Site);
    else if (I + 1 == Found.size() || Found[I + 1].first != Site)
      Metadata.WarningSites.push_back(Site);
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

struct ColdFragment {
  const Symbol *Part = nullptr;
  const Symbol *Owner = nullptr;
};

struct ColdRoundTrip {
  va_t PC;
  AArch64LinuxKernelMetadata::ColdContinuation Frame;
  std::optional<va_t> LinearExit;
};

bool rejoinsKernelFrame(const uint8_t *Code, va_t Part, uint64_t Size,
                        va_t Start, va_t End) {
  for (uint64_t I = 0; I < Size; I += 4) {
    const auto Word = readLE<uint32_t>(Code + I);
    if (!branch::A64Branch.matches(Word))
      continue;
    const auto Target = branch::a64BranchTarget(Word, Part + I);
    if (Target && *Target > Start && *Target < End)
      return true;
  }
  return false;
}

// TEXT_SPLIT in vmlinux.lds.h collects compiler-generated .text.split
// fragments. A slow path may have its own shrink-wrapped PAC prologue or
// return without jumping back. Match a branch between two bounded frames,
// not a name alone: different translation units can use the same spelling.
void recordColdFrames(BinaryImage &Image, AArch64LinuxKernelMetadata &Metadata,
                      std::pair<va_t, va_t> Split, const FrameRanges &Frames,
                      const linux_arm64::KernelSymbols *Flat,
                      llvm::ArrayRef<ColdRoundTrip> RoundTrips) {
  const auto [Begin, End] = Split;
  const auto *Code = Begin < End && (Begin | End) % 4 == 0 && !Frames.empty()
                         ? fileBytes(Image, Begin, End - Begin, true)
                         : nullptr;
  if (!Code && RoundTrips.empty())
    return;
  using Frame = FrameRanges::value_type;
  const auto frameAt = [&](va_t PC) -> const Frame * {
    auto It = llvm::upper_bound(Frames, Frame{PC, InvalidVA});
    if (It == Frames.begin())
      return nullptr;
    --It;
    if (It->second <= PC || (It->first | It->second) % 4 ||
        (It != Frames.begin() && std::prev(It)->second > It->first) ||
        (std::next(It) != Frames.end() && std::next(It)->first < It->second))
      return nullptr;
    return &*It;
  };
  struct Part {
    va_t PC, End;
    llvm::StringRef Name;
    const ColdRoundTrip *Unmarked = nullptr;
    const Frame *Hot = nullptr;
    bool Entered = false, Conflict = false;
    llvm::SmallVector<va_t, 1> InteriorMarkers{};
  };
  llvm::SmallVector<Part, 4> Parts;
  if (Code) {
    for (const auto &Sym : Flat ? Flat->ColdParts : Image.Symbols) {
      if (Sym.Addr < Begin || Sym.Addr >= End || Sym.IsFunc || Sym.IsSection ||
          Sym.Origin != NameOrigin::Stated || !Sym.Name.ends_with(".cold"))
        continue;
      const auto *Cold = frameAt(Sym.Addr);
      // Replacement words can sit in the gaps between consecutive FDEs.
      if (!Cold || Cold->first != Sym.Addr || Cold->second > End ||
          Cold->second - Sym.Addr != Sym.Size ||
          kernelTextSize(Metadata, Sym.Addr, Sym.Size) != Sym.Size)
        continue;
      Parts.push_back(
          {Sym.Addr, Cold->second, llvm::StringRef(Sym.Name).drop_back(5)});
    }
  }
  // A matching name and jump back can establish ownership without linker
  // bounds, but must not bypass a conflicted or malformed split frame.
  for (const auto &R : RoundTrips)
    if (R.Frame.End <= Begin || R.PC >= End || Begin >= End)
      Parts.push_back({R.PC, R.Frame.End, {}, &R});
  if (Parts.empty())
    return;

  // Index the candidate intervals, not every instruction in a cold part.
  // Duplicate or overlapping definitions cannot establish a unique owner.
  llvm::sort(Parts, [](const Part &A, const Part &B) { return A.PC < B.PC; });
  Part *Last = &Parts.front();
  for (auto &P : llvm::drop_begin(Parts)) {
    if (P.PC < Last->End)
      P.Conflict = Last->Conflict = true;
    if (P.End > Last->End)
      Last = &P;
  }
  const auto partAt = [&](va_t PC) -> Part * {
    if (PC < Parts.front().PC || PC >= Last->End)
      return nullptr;
    auto It = llvm::upper_bound(Parts, PC,
                                [](va_t V, const Part &P) { return V < P.PC; });
    --It;
    return PC < It->End && !It->Conflict ? &*It : nullptr;
  };
  // Test the runtime edge, not the PC of a copy in alternative storage.
  // A BL to any word or a second owner vetoes the whole part.
  const auto noteEdge = [&](va_t PC, va_t Target, bool Call, bool Conditional) {
    auto *Cold = partAt(Target);
    if (!Cold || Image.DataInCode.contains(PC) ||
        Metadata.isReplacementStorage(PC))
      return;
    auto &P = *Cold;
    if (Call) {
      P.Conflict = true;
      return;
    }
    if (PC >= P.PC && PC < P.End)
      return;
    if (P.Unmarked) {
      const auto &F = P.Unmarked->Frame;
      if (PC - F.Owner >= F.OwnerSize) {
        if (!Conditional || frameAt(PC))
          P.Conflict = true;
        return;
      }
    } else {
      const auto *Hot = frameAt(PC);
      // A KCFI type word between frames can encode CBZ or TBNZ. Such
      // a conditional encoding alone is not evidence for another owner.
      if (!Hot && Conditional)
        return;
      if (!Hot || (Hot->first < End && Hot->second > Begin) ||
          (P.Hot && P.Hot != Hot)) {
        P.Conflict = true;
        return;
      }
      P.Hot = Hot;
      // A split FDE can contain a second shrink-wrapped arm after a BUG
      // or return. Retain actual incoming edges, not arbitrary markers.
      if (Target != P.PC && isFunctionEntryMarkerWordAArch64(
                                readLE<uint32_t>(Code + (Target - Begin))))
        P.InteriorMarkers.push_back(Target);
    }
    P.Entered |= Target == P.PC;
  };
  // Scan executable bytes once, including direct calls outside any FDE.
  for (const auto &Seg : Image.Segments) {
    if (!Seg.isExecutable() || Seg.VA % 4)
      continue;
    const auto Size = std::min<uint64_t>(Seg.FileSz, Seg.Data.size());
    for (uint64_t I = 0; I + 4 <= Size; I += 4) {
      const auto Word = readLE<uint32_t>(&Seg.Data[I]);
      const auto Delta = branchDisplacement(Word);
      if (!Delta)
        continue;
      const va_t PC = Seg.VA + I;
      if (const auto Target = relativeAddress(PC, *Delta)) {
        const bool Direct = branch::A64BranchOrLink.matches(Word);
        noteEdge(PC, *Target, Direct && (Word >> 31), !Direct);
      }
    }
  }
  for (const auto &Alt : Metadata.Alternatives)
    if (Alt.BranchWhenApplied && Alt.DirectTarget != InvalidVA)
      noteEdge(Alt.Site, Alt.DirectTarget, false, false);
  for (const auto &Edge : Metadata.ReplacementTransfers)
    noteEdge(Edge.Instruction, Edge.Target, Edge.IsCall, false);
  for (const auto &Jump : Metadata.JumpLabels)
    if (!Jump.InitiallyTaken)
      noteEdge(Jump.Site, Jump.Target, false, false);
  llvm::DenseMap<va_t, const Symbol *> Owners;
  if (!Flat) {
    for (const auto &P : Parts)
      if (!P.Conflict && P.Entered && !P.Unmarked)
        Owners.try_emplace(P.Hot->first, nullptr);
    for (const auto &Sym : Image.Symbols) {
      if (!Sym.IsFunc)
        continue;
      if (auto *P = partAt(Sym.Addr))
        P->Conflict = true;
      if (auto It = Owners.find(Sym.Addr); It != Owners.end())
        It->second = &Sym;
    }
  }
  for (const auto &P : Parts) {
    if (!P.Entered || P.Conflict)
      continue;
    const va_t PC = P.PC;
    if (P.Unmarked) {
      Image.ContinuationCodeStarts.insert(PC);
      continue;
    }
    const auto [Start, Limit] = *P.Hot;
    const auto Label = Flat ? Flat->textSymbolAtOrBefore(Start) : std::nullopt;
    const Symbol *Hot = Label ? &*Label : Owners.lookup(Start);
    if (!Hot || Hot->Addr != Start || Hot->Name != P.Name ||
        (Flat ? Hot->Size < Limit - Start : Hot->Size != Limit - Start) ||
        kernelTextSize(Metadata, Start, Limit - Start) != Limit - Start)
      continue;
    Image.ContinuationCodeStarts.insert(PC);
    Image.ContinuationCodeStarts.insert(P.InteriorMarkers.begin(),
                                        P.InteriorMarkers.end());
    if (!Metadata.exceptionSitesIn(Start, Limit).empty() &&
        rejoinsKernelFrame(Code + (PC - Begin), PC, P.End - PC, Start, Limit))
      Metadata.SplitContinuations.emplace(
          PC, AArch64LinuxKernelMetadata::ColdContinuation{P.End, Start,
                                                           Limit - Start});
  }
  for (const auto &R : RoundTrips) {
    if (!R.LinearExit || !Image.ContinuationCodeStarts.contains(R.PC))
      continue;
    // An interior marker or a different function of the same name is
    // not proof that this linear path returns to its incoming frame.
    const auto *P = partAt(R.PC);
    if (!P || P->PC != R.PC || !P->Entered)
      continue;
    auto Frame = R.Frame;
    if (P->Hot) {
      if (Frame.Owner != P->Hot->first || *R.LinearExit >= P->Hot->second)
        continue;
      Frame.OwnerSize = P->Hot->second - Frame.Owner;
    }
    Metadata.ColdContinuations.emplace(R.PC, Frame);
  }
}

// A named fragment outside a declared split section needs a jump back
// inside its owner. The shared edge scan proves the incoming direction.
bool rejoinsOwner(const BinaryImage &Image, const Symbol &Hot,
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
  return rejoinsKernelFrame(Part, Cold.Addr, Cold.Size, Hot.Addr,
                            Hot.Addr + Hot.Size);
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
    if (Major == 6 &&
        ((Android == 16 && Minor == 12) || (Android == 17 && Minor == 18)))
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
    if (ABI == Kind::RCUPrepareForIdle || ABI == Kind::RCUQuiescentState)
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
    if (ABI == Kind::TCPTasklet && Linux510)
      return Kind::TCPTaskletData;
    if (ABI == Kind::MgmtDeviceFound && atLeast(6, 1))
      return Kind::MgmtDeviceFoundWithInstant;
    // PCP lists first gained higher-order pages in 5.14. The old helper
    // always freed a single page and didn't consume W1.
    if (ABI == Kind::FreeUnrefPage && atLeast(5, 14))
      return Kind::FreePageOrder;
    // mm/page_alloc.c gained the free-page flags and meminit context
    // independently. In both old forms only (page, order) was passed.
    if ((ABI == Kind::FreePagesOK && !atLeast(5, 10)) ||
        (ABI == Kind::FreePagesCore && !atLeast(6, 11)))
      return Kind::FreePageOrder;
    if (ABI == Kind::KVMIOMMUIdmap && atLeast(6, 18))
      return Kind::KVMIOMMUIdmapStatus;
    if (ABI == Kind::DummyKeyIdentifier && !atLeast(6, 18))
      return Kind::DummyKeyIdentifierStatus;
    return ABI;
  }
};

llvm::StringRef nvheSymbolName(llvm::StringRef Name) {
  Name.consume_front("__kvm_nvhe_");
  return linux_arm64::unhashedName(Name, '$');
}

std::optional<linux_arm64::KernelEntryMatch>
vectorStateEntry(const BinaryImage &Image, llvm::StringRef Name, va_t Entry,
                 uint64_t Size, AArch64LinuxRoutineABI ABI,
                 const LinuxRelease &Release) {
  using Kind = AArch64LinuxRoutineABI;
  if (Size < 4 || Size % 4)
    return std::nullopt;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code)
    return std::nullopt;
  // Advance only on a complete match. Do not inspect the next routine.
  uint64_t Pos = 0;
  const auto matched = [&](Kind Signature) {
    return linux_arm64::KernelEntryMatch{4 * Pos, Signature};
  };
  const auto take = [&](llvm::ArrayRef<uint32_t> Words) {
    if (Words.size() > Size / 4 - Pos)
      return false;
    auto I = Pos;
    for (uint32_t W : Words)
      if (readLE<uint32_t>(Code + 4 * I++) != W)
        return false;
    Pos = I;
    return true;
  };
  take({aarch64::kBTI_C});
  constexpr uint32_t Ret = 0xd65f03c0, ReadFFR = 0x2519f000,
                     WriteFFR = 0x25289000;
  if (ABI == Kind::FPSIMDContext) {
    // KVM's paired Q transfers write X0 back on Q30:Q31. The following
    // FPSR/FPCR accesses use that cursor, not the original buffer base.
    if (Pos == Size / 4)
      return std::nullopt;
    const bool Load = readLE<uint32_t>(Code + 4 * Pos) == 0xad400400;
    const uint32_t Op = Load ? 0xad400400 : 0xad000400;
    for (unsigned I = 0; I < 16; ++I)
      if (!take({Op | I << 16 | I << 11 | I << 1 | (I == 15 ? 1u << 23 : 0)}))
        return std::nullopt;
    if (Load ? !take({0xb9402001, 0xd51b4421, 0xb9402401, 0xd53b4400,
                      0xeb01001f, 0x54000040, 0xd51b4401, Ret})
             : !take({0xd53b4421, 0xb9002001, 0xd53b4401, 0xb9002401, Ret}))
      return std::nullopt;
    return matched(Kind::FPSIMDContext);
  }
  if (ABI == Kind::SMEStateZT) {
    // RDSVL; walk all ZA rows with W12. The same direction must be
    // used for the optional ZT0 transfer guarded by CBZ W1 or CBZ X1.
    if (!take({0x04bf5822, 0x5280000c}))
      return std::nullopt;
    const bool Store = take({0xe1200000});
    if ((!Store && !take({0xe1000000})) ||
        !take({0x8b020000, 0x9100058c, 0xeb0c005f, 0x54ffff81}) ||
        !(take({0x34000041}) || take({0xb4000041})) ||
        !take({Store ? 0xe13f8000u : 0xe11f8000u, Ret}))
      return std::nullopt;
    return matched(Kind::SMEStateZT);
  }

  constexpr unsigned Z = 32, P = 16;
  if (ABI == Kind::SVEFlushFFR) {
    // CBZ Xn skips the Z bank at minimum VQ. Only the X1 variant tests
    // bit zero of W0 before WRFFR; the oldest form reads neither input.
    const bool FFR = take({0xb4000421});
    const bool Quads = !FFR && take({0xb4000420});
    for (unsigned I = 0; I < Z; ++I)
      if (!take({0x4ea01c00u | I << 16 | I << 5 | I}))
        return std::nullopt;
    for (unsigned I = 0; I < P; ++I)
      if (!take({0x2518e400u | I}))
        return std::nullopt;
    if ((FFR && !take({0x36000040})) || !take({WriteFFR, Ret}))
      return std::nullopt;
    if (FFR)
      return matched(Kind::SVEFlushFFR);
    return matched(Quads ? Kind::SetVectorQuads : Kind::VoidFunction);
  }

  const bool Hyp = ABI == Kind::SVEStatePair;
  const bool FixedFFR = Hyp && take({0xd2800022}); // MOV X2, #1
  // Older host restores merge all of X2 into ZCR_EL1, not an int flag.
  const bool Quads = ABI == Kind::SVELoadFFR && take({0xd5381203});
  if (Quads && (!(take({0x9277d864}) || take({0x927cec64})) ||
                !take({0xaa020084, 0xeb03009f, 0x54000040, 0xd5181204})))
    return std::nullopt;
  // X0 points at the saved FFR. Z0 is 34 VL below it, P0 is 16 PL
  // below it. Check the full banks, including the split 6:3 displacement.
  const auto bank = [&](bool Store, bool Vector) {
    const auto Op =
        (Store ? 0xe5800000u : 0x85800000u) | (Vector ? 0x4000u : 0u);
    const unsigned Count = Vector ? Z : P;
    for (unsigned I = 0; I < Count; ++I) {
      const unsigned D = (I - (Vector ? Z + 2 : P)) & 0x1ff;
      if (!take({Op | (D >> 3) << 16 | (D & 7) << 10 | I}))
        return false;
    }
    return true;
  };
  const bool Save =
      ABI == Kind::SVESaveFFR ||
      (Hyp && Pos < Size / 4 && readLE<uint32_t>(Code + 4 * Pos) == 0xe5bb5800);
  if (Hyp && nvheSymbolName(Name) !=
                 (Save ? "__sve_save_state" : "__sve_restore_state"))
    return std::nullopt;
  if (!bank(Save, true) || (Save && !bank(true, false)))
    return std::nullopt;
  const bool Guarded = take({0xb4000062}); // CBZ X2
  if ((FixedFFR && !Guarded) || (Quads && Guarded))
    return std::nullopt;
  if (Save) {
    if (!take({ReadFFR}) || (Guarded && !take({0x14000002, 0x2518e400})) ||
        !take({0xe5800000, 0x85be0000}))
      return std::nullopt;
  } else if (!take({0x85800000, WriteFFR}) || !bank(false, false)) {
    return std::nullopt;
  }
  // FPSR and FPCR follow the scalable registers. Their scratch register
  // varies with the number of macro operands; it must not be X0 or X1.
  if (Pos + 5 > Size / 4)
    return std::nullopt;
  const auto T = readLE<uint32_t>(Code + 4 * Pos) & 31u;
  if (T < 2 || T > 4)
    return std::nullopt;
  if (Save ? !take({0xd53b4420 | T, 0xb9000020 | T, 0xd53b4400 | T,
                    0xb9000420 | T, Ret})
           : !take({0xb9400020 | T, 0xd51b4420 | T, 0xb9400420 | T,
                    0xd51b4400 | T, Ret}))
    return std::nullopt;
  if (Quads)
    return matched(Kind::SVELoadQuads);
  bool PassFFR = Guarded;
  if (Hyp && Release.Android) {
    // The two common-kernel declarations have the same MOV X2, #1.
    // Use the common release even for an ELF or an unnamed nVHE copy.
    using Guest = linux_arm64::GuestSVE;
    const auto Convention = Release.guestSVE();
    if (Convention == Guest::Unknown ||
        (Save && Convention == Guest::RestoreOnly) || Guarded != FixedFFR ||
        (Convention == Guest::WithFFR && !FixedFFR))
      return std::nullopt;
    PassFFR = Convention == Guest::WithFFR;
  } else if (FixedFFR) {
    // Upstream KVM added an int argument in 6.10 even on builds where
    // the assembly overwrites X2. No release means no declaration.
    if (!Release.Major)
      return std::nullopt;
    PassFFR = Release.atLeast(6, 10);
  }
  if (!PassFFR)
    return matched(Hyp ? Kind::SVEHypStatePair : Kind::SVEStatePair);
  if (Hyp)
    return matched(Save ? Kind::SVEHypSaveFFR : Kind::SVEHypRestoreFFR);
  return matched(Save ? Kind::SVESaveFFR : Kind::SVELoadFFR);
}

bool fixedVectorState(const AArch64LinuxKernelMetadata &Metadata,
                      const PatchRanges &Rejected, va_t Begin, uint64_t Size) {
  const auto End = Begin + Size;
  return kernelTextSize(Metadata, Begin, Size) == Size &&
         !hasPatch(Metadata.AlternativeSites, Begin, End) &&
         !hasPatch(Rejected, Begin, End) &&
         Metadata.exceptionSitesIn(Begin, End).empty();
}

// Older kernels omit the nVHE symbols. Both entry.S copies end in a
// validated guest exception window followed by replacement storage. Only
// propagate an adjacent, byte-identical run of complete state transfers.
// Neither the spelling of the VHE symbol nor the next page is an extent.
void publishGuestStateCopies(BinaryImage &Image,
                             AArch64LinuxKernelMetadata &Metadata,
                             const linux_arm64::KernelSymbols &Symbols,
                             const LinuxRelease &Release,
                             const PatchRanges &Rejected, va_t NamedEnd,
                             va_t CopyEnd, va_t Limit) {
  const auto afterStorage = [&](va_t End) {
    const auto &Ranges = Metadata.ReplacementRanges;
    const auto I = llvm::lower_bound(Ranges, std::pair{End, va_t{0}});
    return I != Ranges.end() && I->first == End ? I->second : InvalidVA;
  };
  va_t From = afterStorage(NamedEnd), To = afterStorage(CopyEnd);
  if (From == InvalidVA || From == To || To >= Limit)
    return;
  const auto &Routines = Symbols.Routines;
  auto R = std::lower_bound(Routines.begin(), Routines.end(), From,
                            [](const auto &F, va_t A) { return F.Entry < A; });
  using Kind = AArch64LinuxRoutineABI;
  for (; R != Routines.end() && R->Entry == From; ++R) {
    if (R->ABI != Kind::FPSIMDContext && R->ABI != Kind::SVEStatePair)
      break;
    const auto Match =
        vectorStateEntry(Image, R->Name, From, R->Size, *R->ABI, Release);
    if (!Match || Match->Size > Limit - To)
      break;
    const auto Size = Match->Size;
    if (!fixedVectorState(Metadata, Rejected, From, Size) ||
        !fixedVectorState(Metadata, Rejected, To, Size))
      break;
    const auto *Bytes = fileBytes(Image, From, Size, true);
    const auto *Copy = fileBytes(Image, To, Size, true);
    if (!Copy || !std::equal(Bytes, Bytes + Size, Copy))
      break;
    Image.Symbols.push_back(Symbol::makeFunc(To, Size));
    Metadata.RoutineABIs.emplace(To, Match->ABI);
    From += Size;
    To += Size;
  }
}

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

// android13-5.10 and android13-5.15 share this order in asm/kvm_asm.h.
// The counts include the selector and the host context registers consumed
// by each handler in kvm/hyp/nvhe/hyp-main.c, not its return bindings.
constexpr KVMHostService Android13HostServices[] = {
    {"__kvm_hyp_init", 2},
    {"__kvm_get_mdcr_el2", 1},
    {"__pkvm_init", 6},
    {"__pkvm_create_private_mapping", 4},
    {"__pkvm_cpu_set_vector", 2},
    {"__kvm_enable_ssbs", 1},
    {"__vgic_v3_init_lrs", 1},
    {"__vgic_v3_get_gic_config", 1},
    {"__pkvm_prot_finalize", 1},
    {"__pkvm_host_share_hyp", 2},
    {"__pkvm_host_unshare_hyp", 2},
    {"__pkvm_host_reclaim_page", 2},
    {"__pkvm_host_donate_guest", 3},
    {"__kvm_adjust_pc", 2},
    {"__kvm_vcpu_run", 2},
    {"__kvm_flush_vm_context", 1},
    {"__kvm_tlb_flush_vmid_ipa", 4},
    {"__kvm_tlb_flush_vmid", 2},
    {"__kvm_flush_cpu_context", 2},
    {"__kvm_timer_set_cntvoff", 2},
    {"__vgic_v3_save_vmcr_aprs", 2},
    {"__vgic_v3_restore_vmcr_aprs", 2},
    {"__pkvm_init_shadow", 5},
    {"__pkvm_init_shadow_vcpu", 4},
    {"__pkvm_teardown_shadow", 2},
    {"__pkvm_vcpu_load", 4},
    {"__pkvm_vcpu_put", 1},
    {"__pkvm_vcpu_sync_state", 1},
    {"__pkvm_iommu_driver_init", 4},
    {"__pkvm_iommu_register", 8},
    {"__pkvm_iommu_pm_notify", 3},
    {"__pkvm_iommu_finalize", 1},
};

// Additional contracts for named nVHE dispatch handlers only.
constexpr KVMHostService KVMHostServices[] = {
    {"__kvm_adjust_pc", 2},
    {"__kvm_tlb_flush_vmid_ipa_nsh", 4},
    {"__kvm_tlb_flush_vmid_range", 4},
    {"__vgic_v3_save_vmcr_aprs", 2},
    {"__vgic_v3_restore_vmcr_aprs", 2},
    {"__pkvm_host_share_hyp", 2},
    {"__pkvm_host_unshare_hyp", 2},
    // The host wrapper takes a physical address and force_nc; the nVHE
    // handler reads them from X1 and X2 after the selector.
    {"__pkvm_host_set_stage2_memattr", 3},
    // Stable host-context reads in arch/arm64/kvm/hyp/nvhe/hyp-main.c.
    // Include X0 in the count. The ordinals move between builds. Do not
    // infer variable contracts (e.g. __pkvm_init_vm) or operation-specific
    // inputs (__pkvm_ptdump) from a name alone. Writes of encoded requests
    // to X1-X3 by hyp_reqs_smccc_encode/errno_to_smccc are outputs.
    {"__pkvm_alloc_module_va", 2},
    {"__pkvm_devices_init", 1},
    {"__pkvm_dirty_log", 3},
    {"__pkvm_enable_event", 3},
    {"__pkvm_enable_tracing", 2},
    {"__pkvm_finalize_teardown_vm", 2},
    {"__pkvm_host_donate_guest_sglist", 1},
    {"__pkvm_host_donate_hyp_mmio", 3},
    {"__pkvm_host_get_ffa_version", 1},
    {"__pkvm_host_hvc_pd", 3},
    {"__pkvm_host_iommu_attach_dev_nested", 8},
    {"__pkvm_host_iommu_detach_dev", 5},
    {"__pkvm_host_iommu_detach_dev_nested", 5},
    {"__pkvm_host_iommu_free_domain", 2},
    {"__pkvm_host_iommu_iotlb_inv_nested_domain", 6},
    {"__pkvm_host_iommu_iotlb_sync_map", 4},
    {"__pkvm_host_iommu_iova_to_phys", 3},
    {"__pkvm_host_iommu_map_pages", 7},
    {"__pkvm_host_iommu_map_sg", 6},
    {"__pkvm_host_iommu_page_response", 7},
    {"__pkvm_host_iommu_set_identity", 6},
    {"__pkvm_host_iommu_unmap_pages", 5},
    {"__pkvm_host_map_guest_mmio", 3},
    {"__pkvm_host_mkyoung_guest", 2},
    {"__pkvm_host_reclaim_hyp_mmio", 3},
    {"__pkvm_host_relax_perms_guest", 3},
    {"__pkvm_host_share_guest", 5},
    {"__pkvm_host_test_clear_young_guest", 5},
    {"__pkvm_host_unmap_guest", 5},
    {"__pkvm_host_unshare_guest", 4},
    {"__pkvm_host_wrprotect_guest", 4},
    {"__pkvm_hyp_alloc_mgt_refill", 4},
    {"__pkvm_init_its_emulation", 5},
    {"__pkvm_init_module", 2},
    {"__pkvm_init_redist_emulation", 3},
    {"__pkvm_iommu_driver_init", 4},
    {"__pkvm_iommu_init_atomic_pool", 3},
    {"__pkvm_iommu_pm_notify", 3},
    {"__pkvm_iommu_register", 8},
    {"__pkvm_iommu_register_ops", 2},
    {"__pkvm_load_tracing", 3},
    {"__pkvm_map_module_page", 4},
    {"__pkvm_notify_guest_vm_avail", 2},
    {"__pkvm_pviommu_add_vsid", 6},
    {"__pkvm_pviommu_attach", 3},
    {"__pkvm_rb_swap_reader_page", 2},
    {"__pkvm_rb_update_footers", 2},
    {"__pkvm_reclaim_dying_guest_ffa_resources", 2},
    {"__pkvm_register_hcall", 2},
    {"__pkvm_relax_perms", 5},
    {"__pkvm_reserve_vm", 1},
    {"__pkvm_reset_tracing", 2},
    {"__pkvm_start_teardown_vm", 2},
    {"__pkvm_swap_reader_tracing", 2},
    {"__pkvm_teardown_tracing", 1},
    {"__pkvm_tlb_flush_vmid", 2},
    {"__pkvm_unmap_module_page", 3},
    {"__pkvm_unreserve_vm", 2},
    {"__pkvm_update_clock_tracing", 5},
    {"__pkvm_vcpu_sync_state", 1},
    {"__pkvm_wrprotect", 5},
    // In Android common's hyp-main.c, load reads the handle, vCPU index
    // and HCR from X1-X3; put reads no host register beyond the selector.
    {"__pkvm_vcpu_load", 4},
    {"__pkvm_vcpu_put", 1},
};

constexpr uint64_t KVMHostCallBase = 0xc6000000;
constexpr uint64_t KVMHostCallSlots = 1 << 16;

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

// With no nVHE symbols, require a unique, complete relocated dispatch
// array before using the Android 13 ordinals beyond the setup prefix. The
// first slot belongs to the setup vector and is empty. Each following
// PREL32 points to a pointer slot, not to the code itself.
void readAnonymousHostCalls(const BinaryImage &Image,
                            const linux_arm64::KernelSymbols &Symbols,
                            va_t Begin, va_t End,
                            AArch64LinuxKernelMetadata &Metadata) {
  constexpr size_t Count = std::size(Android13HostServices);
  constexpr size_t Records = (Count - 1) * 4;
  const auto [RO, Limit] = Symbols.UnnamedHypROData;
  va_t Rel = InvalidVA, RelEnd = 0;
  for (const auto &[At, Name] : Symbols.LinkerAddresses) {
    if (Name == "__hyp_reloc_begin")
      Rel = At;
    else if (Name == "__hyp_reloc_end")
      RelEnd = At;
  }
  if (Begin >= End || Rel >= RelEnd || (Rel | RelEnd | Begin | End) % 4 ||
      RelEnd - Rel < Records || Limit - RO < Count * 8 ||
      !fileBytes(Image, Begin, End - Begin, true))
    return;
  const auto *Bytes = fileBytes(Image, Rel, RelEnd - Rel);
  const auto *Data = fileBytes(Image, RO, Limit - RO);
  if (!Bytes || !Data)
    return;
  const auto fieldAt = [&](va_t At) {
    return relativeAddress(At, readLE<int32_t>(Bytes + (At - Rel)));
  };
  va_t Table = InvalidVA;
  for (va_t At = Rel; At <= RelEnd - Records; At += 4) {
    const auto First = fieldAt(At);
    if (!First || *First % 8 || *First < RO + 8 ||
        *First - 8 > Limit - Count * 8 ||
        readLE<uint64_t>(Data + (*First - 8 - RO)))
      continue;
    const auto *Slots = Data + (*First - RO);
    // The handlers in this layout are distinct and in dispatch order.
    // Reject gaps, duplicates and any pointer outside the hyp text.
    va_t Previous = 0;
    size_t I = 0;
    for (; I < Count - 1; ++I) {
      const va_t Target = readLE<uint64_t>(Slots + I * 8);
      if (fieldAt(At + I * 4) != *First + I * 8 || Target < Symbols.LinkText ||
          Target <= Previous || Target % 4 ||
          Target - Symbols.LinkText < Begin - Image.Base ||
          Target - Symbols.LinkText >= End - Image.Base)
        break;
      Previous = Target;
    }
    if (I != Count - 1)
      continue;
    if (Table != InvalidVA)
      return;
    Table = *First - 8;
  }
  if (Table == InvalidVA)
    return;
  Metadata.KVMHostCallTable = Table;
  Metadata.KVMHostCallRelocations = {Rel, RelEnd - Rel};
  Metadata.KVMHostCalls.resize(Count);
  for (size_t I = 1; I < Count; ++I) {
    const va_t Target = readLE<uint64_t>(Data + (Table - RO) + I * 8);
    Metadata.KVMHostCalls[I] = {Image.Base + (Target - Symbols.LinkText),
                                Android13HostServices[I].Inputs};
  }
}

// arch/arm64/kvm/hyp/nvhe/hyp-main.c: these named handlers changed
// DECLARE_REG lists without changing their names. Distinguish the known
// layouts by the complete group of host-context loads before the first
// call, address check or guest-mode branch. A store to the same context
// later encodes a result or a request, never another input.
struct HostContextLayout {
  unsigned Short, Long; // Includes the service selector in X0.
  enum EndKind { Call, AddressCheck, GuestGuard } End = Call;
};

HostContextLayout hostContextLayout(llvm::StringRef Name) {
  using Layout = HostContextLayout;
  return llvm::StringSwitch<Layout>(Name)
      .Case("__pkvm_init_vm", {3, 5, Layout::AddressCheck})
      .Case("__pkvm_init_vcpu", {3, 4, Layout::AddressCheck})
      .Case("__pkvm_host_map_guest", {3, 5, Layout::GuestGuard})
      .Cases({"__pkvm_host_donate_guest", "__pkvm_host_split_guest"},
             {3, 4, Layout::GuestGuard})
      .Cases({"__pkvm_reclaim_dying_guest_page", "__pkvm_iommu_init",
              "__pkvm_host_iommu_nested_cfg_sync"},
             {4, 5})
      .Case("__pkvm_iommu_finalize", {1, 2})
      .Case("__pkvm_hyp_alloc_mgt_reclaim", {2, 3})
      .Case("__pkvm_host_iommu_alloc_domain", {3, 5})
      .Case("__pkvm_host_iommu_attach_dev", {6, 7})
      .Default({0, 0});
}

unsigned hostContextInputs(const BinaryImage &Image, const Symbol &Handler,
                           HostContextLayout Layout) {
  if (!Handler.Size || Handler.Size % 4 ||
      Image.hasBytePatchIn(Handler.Addr, Handler.Size))
    return 0;
  const auto *Code = fileBytes(Image, Handler.Addr, Handler.Size, true);
  if (!Code)
    return 0;
  const auto Bytes = std::min<uint64_t>(
      Handler.Size, 4 * limits::loader::kMaxKVMHostInputInstructions);
  const auto Bit = [](unsigned R) { return uint32_t{1} << R; };
  const auto AddressCheck = [](uint32_t W) {
    return (W & 0xfffeffff) == 0xeb00211f; // CMP X8, X0/X1, LSL #8
  };
  uint32_t Context = 1, Inputs = 1;
  for (uint64_t Offset = 0; Offset < Bytes; Offset += 4) {
    const auto W = readLE<uint32_t>(Code + Offset);
    const unsigned Rd = W & 31, Rn = (W >> 5) & 31;
    if (isFunctionEntryMarkerWordAArch64(W) || W == aarch64::kNop ||
        (W & 0xffc003e0) == 0xa90003e0 || // STP [SP, #imm]
        (W & 0xffc003e0) == 0xf90003e0 || // STR [SP, #imm]
        (W & 0xffc003ff) == 0xd10003ff)   // SUB SP, SP, #imm
      continue;
    if ((W & 0xffffffe0) == 0xaa0003e0 && Rd >= 19 && Rd <= 28 &&
        (Context & 1)) { // MOV Xsaved, X0
      Context |= Bit(Rd);
      continue;
    }
    const bool Pair = (W & 0xffc00000) == 0xa9400000; // LDP X, X
    if (Pair || (W & 0x3fc00000) == 0x39400000) {     // LDR[BH] W/X
      if (!(Context & Bit(Rn)) || Rd == 31)
        return 0;
      const unsigned Second = (W >> 10) & 31;
      const unsigned Disp =
          Pair ? ((W >> 15) & 127) * 8 : ((W >> 10) & 4095) << (W >> 30);
      if (Disp % 8 || Disp / 8 + unsigned(Pair) >= Layout.Long ||
          (Pair && (Second == Rd || Second == 31)))
        return 0;
      const unsigned Fields = (Pair ? 3u : 1u) << (Disp / 8);
      if (Inputs & Fields)
        return 0;
      Inputs |= Fields;
      Context &= ~Bit(Rd);
      if (Pair)
        Context &= ~Bit(Second);
      continue;
    }
    // Set up an SP-relative argument or translate a loaded pointer in
    // place. Do not follow arithmetic on the context pointer itself.
    if (((W & 0xff800000) == 0x91000000 && (Rn == 31 || Rn == Rd)) ||
        (W & 0xff800000) == 0x92800000 ||               // MOVN
        (W & 0xff800000) == 0xf2800000 ||               // MOVK
        ((W & 0xffc00000) == 0x92400000 && Rd == Rn) || // AND
        ((W & 0xffe00000) == 0x93c00000 && Rd == Rn &&
         ((W >> 16) & 31) == Rd)) { // ROR
      if (Rn != 31 && (Context & Bit(Rd)))
        return 0;
      Context &= ~Bit(Rd);
      continue;
    }
    if (Layout.End == HostContextLayout::AddressCheck && AddressCheck(W))
      continue;
    const bool Short = Inputs == Bit(Layout.Short) - 1;
    if (!Short && Inputs != Bit(Layout.Long) - 1)
      return 0;
    if (Layout.End == HostContextLayout::GuestGuard) {
      if (!(Context & 1) || !branch::A64Branch.matches(W))
        return 0;
    } else {
      if (!(Context & ~1u))
        return 0;
      if (Short && Layout.End == HostContextLayout::AddressCheck) {
        if (!Offset || (W & 0xff00001f) != 0x54000008 || // B.HI
            !AddressCheck(readLE<uint32_t>(Code + Offset - 4)))
          return 0;
      } else if (!branch::A64BranchLink.matches(W))
        return 0;
    }
    // The guest-mode and address checks branch forward within the handler.
    // A helper call may instead leave its recorded extent.
    if (!branch::A64BranchLink.matches(W)) {
      const auto Delta = branchDisplacement(W);
      if (!Delta || *Delta <= 0 || uint64_t(*Delta) >= Handler.Size - Offset)
        return 0;
    }
    return Short ? Layout.Short : Layout.Long;
  }
  return 0;
}

void readKVMHostCalls(const BinaryImage &Image, const Symbol &Table,
                      llvm::ArrayRef<Symbol> Symbols,
                      AArch64LinuxKernelMetadata &Metadata,
                      const LinuxRelease &Release,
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
    const auto Record = [&](unsigned Inputs) {
      const auto [It, Inserted] = HandlerInputs.try_emplace(Sym.Addr, Inputs);
      if (!Inserted && It->second != Inputs)
        It->second = 0;
    };
    if (const auto Layout = hostContextLayout(Name); Layout.Short) {
      Record(hostContextInputs(Image, Sym, Layout));
      continue;
    }
    for (const llvm::ArrayRef<KVMHostService> Services :
         {Release.Android13HostSetup ? llvm::ArrayRef(Android13HostServices)
                                     : llvm::ArrayRef(Android12HostServices),
          llvm::ArrayRef(KVMHostServices)})
      for (const auto &Service : Services)
        if (Service.Name == Name)
          Record(Service.Inputs);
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

// In start order the intersection with the preceding union is exactly
// the newly observed shared storage. Keep only those bytes: a third,
// adjacent replacement can still belong exclusively to its own site.
void recordSharedStorage(PatchRanges &Shared, va_t Begin, va_t End) {
  if (!Shared.empty() && Begin <= Shared.back().second)
    Shared.back().second = std::max(Shared.back().second, End);
  else
    Shared.emplace_back(Begin, End);
}

void coalescePatchRanges(PatchRanges &Storage, PatchRanges *Shared = nullptr) {
  size_t Ranges = 0;
  for (const auto &Span : Storage) {
    if (Ranges && Span.first <= Storage[Ranges - 1].second) {
      auto &End = Storage[Ranges - 1].second;
      if (Shared && Span.first < End)
        recordSharedStorage(*Shared, Span.first, std::min(End, Span.second));
      End = std::max(End, Span.second);
    } else
      Storage[Ranges++] = Span;
  }
  Storage.resize(Ranges);
}

// A chain of BL .+4 falls through without calling another function.
// Require a matching MOV pair around the entire chain, not an arbitrary
// internal call. The caller has checked PAC, AUT and RET.
bool savedLinkChain(const uint8_t *Code, uint64_t Size, uint32_t LinkNext) {
  if (Size < 7 * 4)
    return false;
  const auto Save = readLE<uint32_t>(Code + 4);
  const auto Temp = Save & 31;
  if (Temp >= 30 || Save != (0xaa1e03e0u | Temp) ||
      readLE<uint32_t>(Code + Size - 12) != (0xaa0003feu | Temp << 16))
    return false;
  for (uint64_t I = 8; I < Size - 12; I += 4)
    if (readLE<uint32_t>(Code + I) != LinkNext)
      return false;
  return true;
}

// The linker can collect replacements for earlier functions immediately
// after a CFI destination. That suffix says nothing about the destination's
// size. Require an unpatched signed body with one matching AUT/RET exit.
// Only a forward test or a returning external call may interrupt the
// fallthrough path, so every word in the prefix is accounted for.
bool signedCFIEnd(const BinaryImage &Image,
                  const AArch64LinuxKernelMetadata &Metadata,
                  const llvm::SmallDenseSet<va_t, 16> &NoReturn, va_t Begin,
                  va_t Limit, uint32_t First) {
  const auto Size = Limit - Begin;
  if (!AArch64SignLR.matches(First) || Size < 12 || Size % 4 ||
      hasPatch(Metadata.AlternativeSites, Begin, Limit) ||
      linux_arm64::hasForeignSite(Metadata, Begin, Limit) ||
      Image.hasUnappliedCodeRelocation(Begin, Size))
    return false;
  const auto Data = Image.DataInCode.lower_bound(Begin);
  if (Data != Image.DataInCode.end() && *Data < Limit)
    return false;
  const auto *Code = fileBytes(Image, Begin, Size, true);
  if (!Code || readLE<uint32_t>(Code + Size - 8) != (First | 0x80u) ||
      readLE<uint32_t>(Code + Size - 4) != 0xd65f03c0)
    return false;
  for (uint64_t I = 4; I < Size - 8; I += 4) {
    const auto Word = readLE<uint32_t>(Code + I);
    if (branch::A64BranchLink.matches(Word)) {
      const auto Target = branch::a64BranchTarget(Word, Begin + I);
      if (Target == Begin + I + 4)
        return I == 8 && savedLinkChain(Code, Size, Word);
      if (!Target || *Target - Begin < Size || NoReturn.contains(*Target) ||
          Metadata.isReplacementStorage(*Target) ||
          !fileBytes(Image, *Target, 4, true))
        return false;
    } else if (branch::A64CompareBranch.matches(Word) ||
               branch::A64TestBranch.matches(Word)) {
      const auto Delta = *branch::a64ConditionalBranchDisplacement(Word);
      if ((Word & 31) == 31 || Delta <= 0 || uint64_t(Delta) > Size - 8 - I)
        return false;
    } else if (hasControlTransfer(Word) || isAArch64UnallocatedWord(Word) ||
               AArch64SignLR.matches(Word & ~0x80u) ||
               Word == aarch64::kBTI_C || Word == aarch64::kBTI_JC)
      return false;
  }
  return true;
}

bool hasInlineEnd(const BinaryImage &Image,
                  const AArch64LinuxKernelMetadata &Metadata,
                  const llvm::SmallDenseSet<va_t, 16> &NoReturn, va_t Begin,
                  va_t Limit, uint32_t First, std::pair<va_t, va_t> Sites,
                  bool CFITarget) {
  if (Sites.second <= Begin)
    return CFITarget &&
           signedCFIEnd(Image, Metadata, NoReturn, Begin, Limit, First);
  if (Sites.first < Begin || Sites.second > Limit || Limit - Begin < 8 ||
      !(First == aarch64::kBTI_JC || (isFunctionEntryMarkerWordAArch64(First) &&
                                      !isAArch64FramePushWord(First))) ||
      hasPatch(Metadata.AlternativeSites, Begin, Begin + 4) ||
      hasPatch(Metadata.AlternativeSites, Limit - 4, Limit) ||
      linux_arm64::hasForeignSite(Metadata, Begin, Begin + 4) ||
      linux_arm64::hasForeignSite(Metadata, Limit - 4, Limit))
    return false;
  const auto *Code = fileBytes(Image, Begin, Limit - Begin, true);
  if (!Code)
    return false;
  const uint32_t Last = readLE<uint32_t>(Code + (Limit - Begin - 4));
  if (Last == BugInstruction)
    return Metadata.isFatalBugAt(Limit - 4, Image);
  if (branch::A64BranchOrLink.matches(Last) && (Last >> 31)) {
    const auto Target =
        relativeAddress(Limit - 4, branch::a64BranchDisplacement(Last));
    return Target && NoReturn.contains(*Target);
  }
  // Neither a conditional exit nor zero fill (UDF) proves a boundary.
  return (Last >> 16) && isAArch64BlockEndWord(Last);
}

// hyp_virt_to_phys adds the offset; hyp_phys_to_virt subtracts it. The
// callback supplies only Xt. The actual arithmetic stays at its own PC.
bool physvirtTranslation(const uint8_t *Code) {
  const uint32_t Mov = readLE<uint32_t>(Code);
  const uint32_t Op = readLE<uint32_t>(Code + 16);
  const unsigned Offset = Mov & 31, Value = Op & 31;
  return Offset != 31 && Value != 31 && Offset != Value &&
         Mov == (0xd2800000u | Offset) &&
         readLE<uint32_t>(Code + 4) == aarch64::kNop &&
         readLE<uint32_t>(Code + 8) == aarch64::kNop &&
         readLE<uint32_t>(Code + 12) == aarch64::kNop &&
         (Op & ~0x40000000u) ==
             (0x8b000000u | (Offset << 16) | (Value << 5) | Value);
}

// __kern_hyp_va uses a single tied X register throughout. The callback
// reads Rd and Rn in each word and rewrites all five, including both RORs.
bool hypVAUpdate(const uint8_t *Code) {
  const uint32_t And = readLE<uint32_t>(Code);
  const unsigned X = And & 31;
  const uint32_t Tied = X | (X << 5);
  const uint32_t Rotate = Tied | (X << 16);
  return X != 31 && And == (0x92400000u | Tied) &&
         readLE<uint32_t>(Code + 4) == (0x93c00400u | Rotate) &&
         readLE<uint32_t>(Code + 8) == (0x91000000u | Tied) &&
         readLE<uint32_t>(Code + 12) == (0x91400000u | Tied) &&
         readLE<uint32_t>(Code + 16) == (0x93c0fc00u | Rotate);
}

// A single NOP may become a write of one PSTATE bit on a capable
// CPU. Limit this to the decoded #0/#1 forms; other immediates and
// register operands have different effects or are unallocated.
bool pstateAlternative(uint32_t Original, const uint8_t *New, unsigned Size) {
  if (Size != 4 || Original != aarch64::kNop)
    return false;
  switch (readLE<uint32_t>(New) & ~0x100u) {
  case 0xd500407fu: // MSR UAO
  case 0xd500409fu: // MSR PAN
  case 0xd503405fu: // MSR DIT
  case 0xd503409fu: // MSR TCO
    return true;
  default:
    return false;
  }
}

// arm64 irqflags before the branch-based priority-mask helpers. The
// alternative reads ICC_PMR_EL1 instead of DAIF, tests the enabled PMR
// value instead of PSR_I_BIT, and saves/restores the matching register.
// DAIFSet/Clr take immediates; their replacements consume a live Xt.
bool priorityMaskAlternative(uint32_t Old, const uint8_t *New, unsigned Size) {
  if (Size != 4)
    return false;
  const uint32_t Word = readLE<uint32_t>(New);
  const unsigned Rt = Old & 31;
  if (Old == 0xd50342dfu || Old == 0xd50343dfu || // DAIFSet #2/#3
      Old == 0xd50342ffu || Old == 0xd50343ffu)   // DAIFClr #2/#3
    return (Word & ~31u) == 0xd5184600u && (Word & 31) != 31;
  if (Rt == 31)
    return false;
  if ((Old & ~31u) == 0xd53b4220u) // MRS Xt, DAIF
    return Word == (0xd5384600u | Rt);
  if ((Old & ~31u) == 0xd51b4220u) // MSR DAIF, Xt
    return Word == (0xd5184600u | Rt);
  // AND Wd, Wn, #0x80 -> EOR Wd, Wn, #0xe0.
  return (Old & ~1023u) == 0x12190000u && ((Old >> 5) & 31) != 31 &&
         Word == (0x521b0800u | (Old & 1023u));
}

// A single MRS/MSR may substitute the VHE register encoding without
// changing the GPR or the direction of the transfer.
bool registerAlternative(uint32_t Old, const uint8_t *New, unsigned Size) {
  if (Size != 4 || (Old & 0xffd00000u) != 0xd5100000u || (Old & 31) == 31)
    return false;
  const auto Word = readLE<uint32_t>(New);
  return Old != Word && !((Old ^ Word) & 0xfff0001fu);
}

bool perCPUOffsetAlternative(uint32_t Old, uint32_t New) {
  return (Old & ~31u) ==
             (0xd5200000u | (uint32_t(kAArch64LinuxPerCPUField) << 5)) &&
         (Old & 31) != 31 && New == (0xd53cd040u | (Old & 31));
}

// Linux READ_ONCE and relaxed MMIO reads can switch ordering without
// changing the value path. Require an unsigned zero-offset load, including
// matching size, base and destination. No signed or writeback variants.
bool loadAlternative(uint32_t Old, uint32_t New) {
  if ((Old ^ New) & 0xc00003ffu)
    return false;
  const auto From = Old & 0x3ffffc00u;
  const auto To = New & 0x3ffffc00u;
  return (From == 0x39400000u && To == 0x08dffc00u) || // LDR -> LDAR
         (From == 0x08dffc00u && To == 0x38bfc000u);   // LDAR -> LDAPR
}

// A repeated invalidation, a cache-operation substitution or a barrier
// changes system state even though both paths fall through. Only select
// the instruction classes here: the ordinary decoder owns each operation
// and its register operand, including the register on a repeated TLBI.
bool maintenanceWord(uint32_t Word) {
  if (Word == aarch64::kNop || Word == 0xd5033fdfu || // ISB
      Word == 0xd50330ffu ||                          // SB
      Word == 0xd508751fu || Word == 0xd508711fu)     // IC IALLU/IS
    return true;
  if ((Word & ~0xf00u) == 0xd503309fu ||   // DSB
      (Word & ~0xf00u) == 0xd50330bfu ||   // DMB
      (Word & 0xfff8f000u) == 0xd5088000u) // SYS #op1, C8 (TLBI)
    return true;
  switch (Word & ~31u) {
  case 0xd50b7520u: // IC IVAU
  case 0xd50b7a20u: // DC CVAC
  case 0xd50b7b20u: // DC CVAU
  case 0xd50b7c20u: // DC CVAP
  case 0xd50b7d20u: // DC CVADP
  case 0xd50b7e20u: // DC CIVAC
    return true;
  default:
    return false;
  }
}

// nVHE spinlock and rwlock unlock have no branch in either arm, but
// STADDLH and SWPL perform an atomic read-modify-write. Keep both arms,
// including the scratch-register write, using the ordinary ALT selector.
bool releaseAlternative(const uint8_t *Old, const uint8_t *New, unsigned Size) {
  const auto W = readLE<uint32_t>(Old);
  const unsigned Base = (W >> 5) & 31;
  if (Size == 4)
    return W == (0x889ffc1fu | Base << 5) && // STLR WZR,[Xn]
           readLE<uint32_t>(New) ==
               (0xb87f801fu | Base << 5);        // SWPL WZR,WZR,[Xn]
  if (Size != 12 || (W & ~1023u) != 0x79400000u) // LDRH Wt,[Xn]
    return false;
  const unsigned Temp = W & 31;
  return Temp != 31 && Temp != Base &&
         readLE<uint32_t>(Old + 4) == (0x11000400u | Temp << 5 | Temp) &&
         readLE<uint32_t>(Old + 8) == (0x489ffc00u | Base << 5 | Temp) &&
         readLE<uint32_t>(New) == (0x52800020u | Temp) &&
         readLE<uint32_t>(New + 4) == (0x7860001fu | Temp << 16 | Base << 5) &&
         readLE<uint32_t>(New + 8) == aarch64::kNop;
}

// For a flat Image, keep a source envelope per merged storage range.
// Only an unshared run installed within one body can corroborate its end.
// Use the storage sort, not a second index of all the patch sites or a
// table scan for each destination.
struct StoredAlternative {
  va_t Begin, Site;
  uint8_t Size;
};

void mergeInlineStorage(std::vector<StoredAlternative> &Parts,
                        PatchRanges &Storage, PatchRanges &Sites,
                        PatchRanges &Shared) {
  llvm::sort(Parts,
             [](const auto &A, const auto &B) { return A.Begin < B.Begin; });
  for (const auto &[Begin, Site, Size] : Parts) {
    if (Storage.empty() || Begin > Storage.back().second) {
      Storage.emplace_back(Begin, Begin + Size);
      Sites.emplace_back(Site, Site + Size);
      continue;
    }
    auto &End = Storage.back().second;
    auto &[Low, High] = Sites.back();
    if (Begin < End) {
      High = InvalidVA;
      recordSharedStorage(Shared, Begin, std::min(End, Begin + Size));
    }
    Low = std::min(Low, Site);
    High = std::max(High, Site + Size);
    End = std::max(End, Begin + Size);
  }
}

constexpr auto EarlierPatch = [](const auto &L, const auto &R) {
  return L.first < R.first;
};

void mergePatchRanges(PatchRanges &Storage, PatchRanges *Shared = nullptr) {
  // Linker tables contain long ordered runs. Equal starts always merge.
  llvm::stable_sort(Storage, EarlierPatch);
  coalescePatchRanges(Storage, Shared);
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
  if (Size == 20 && Matches(Symbols.MaskCallback))
    return hypVAUpdate(Code);
  // movz xN,#0; movk xN,#0,lsl #16 / #32 / #48
  return Size == 16 && Matches(Symbols.CtrCallback) &&
         Word(0) == (0xd2800000u | Rd) && Word(1) == (0xf2a00000u | Rd) &&
         Word(2) == (0xf2c00000u | Rd) && Word(3) == (0xf2e00000u | Rd);
}

void readAlternatives(BinaryImage &Image, va_t Start, uint64_t Size,
                      AArch64LinuxKernelMetadata &Metadata,
                      PatchRanges &Rejected, PatchRanges *InlineSites = nullptr,
                      PendingPatches *Excluded = nullptr,
                      const linux_arm64::KernelSymbols *Symbols = nullptr) {
  auto &Alternatives = Metadata.Alternatives;
  auto &Loads = Metadata.LoadAlternatives;
  auto &PatchWords = Metadata.AlternativeSites;
  const uint8_t *Records = fileBytes(Image, Start, Size);
  if ((Start & 3) || Size % RecordSize || Size > InvalidVA - Start ||
      !Records) {
    Image.addLoadDiagnostic(
        "linux.arm64.invalid_alternatives",
        "The alternatives range does not hold complete file-backed records");
    Rejected.emplace_back(0, InvalidVA);
    if (Excluded) {
      Excluded->Control.emplace_back(0, InvalidVA);
      Excluded->excludeData(0, InvalidVA);
    }
    return;
  }
  Metadata.TableStart = Start;
  Metadata.TableSize = Size;
  auto &Storage = Metadata.ReplacementRanges;
  std::vector<StoredAlternative> Parts;
  const auto [Callback, Extent] = Metadata.NopCallback;
  const bool HasNopCallback =
      Extent >= 4 && fileBytes(Image, Callback, Extent, true);
  const auto [Physvirt, PhysvirtSize] = Metadata.PhysvirtCallback;
  const bool HasPhysvirt = PhysvirtSize >= 4 && !(PhysvirtSize & 3) &&
                           fileBytes(Image, Physvirt, PhysvirtSize, true);
  const auto [Update, UpdateSize] = Metadata.HypVAUpdateCallback;
  const bool HasUpdate = UpdateSize >= 4 && !(UpdateSize & 3) &&
                         (!HasPhysvirt || Update != Physvirt) &&
                         fileBytes(Image, Update, UpdateSize, true);
  // Before the callback bit, every callback used ARM64_NCAPS. Require an
  // independent callback target, a uniform tag, and a strictly lower range
  // for ordinary capabilities. A lone record cannot establish that ABI.
  uint16_t MaxOrdinary = 0;
  std::optional<uint16_t> LegacyTag;
  llvm::SmallDenseSet<va_t, 16> Peers;
  bool Legacy = true;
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
    const bool IsCallback = Record[11] == 0;
    const auto Site = relativeAddress(Start + I, readLE<int32_t>(Record));
    if (!Site)
      continue;
    const auto Replacement =
        relativeAddress(Start + I + 4, readLE<int32_t>(Record + 4));
    // An empty expansion owns no instructions. A malformed record at
    // the same address still invalidates a fixed-instruction proof.
    if (!Bytes && !Record[11] && Replacement && !((*Site | *Replacement) & 3) &&
        isAArch64LinuxAlternativeCapability(Cap) &&
        fileBytes(Image, *Replacement, 0))
      continue;
    const uint8_t *Old = nullptr;
    if (!Bytes || (Bytes & 3) ||
        (!IsCallback &&
         (Record[11] != Bytes || !isAArch64LinuxAlternativeCapability(Cap))) ||
        !Replacement || ((*Site | *Replacement) & 3) ||
        Bytes > InvalidVA - std::max(*Site, *Replacement) ||
        !(Old = fileBytes(Image, *Site, Bytes, true))) {
      const va_t Width = Bytes ? Bytes : 1;
      const va_t Span = std::min(Width, InvalidVA - *Site);
      Rejected.emplace_back(*Site, *Site + Span);
      ExcludeControl(*Site, Span);
      continue;
    }
    // Even an opaque callback makes this site mutable. It cannot prove a
    // fixed dispatch branch, a register restore or a type hash. Its target
    // is executable code, not storage to reserve as replacement bytes.
    PatchWords.emplace_back(*Site, *Site + Bytes);
    const uint32_t Original = readLE<uint32_t>(Old);
    const uint8_t *New = nullptr;
    bool Nops = true;
    bool StraightLine = false, LinearReplacement = false;
    if (!IsCallback)
      MaxOrdinary = std::max(MaxOrdinary, Cap);
    if (*Site < *Replacement + Bytes && *Replacement < *Site + Bytes) {
      ExcludeControl(*Site, Bytes);
      continue;
    }
    if (IsCallback) {
      const bool Linear =
          (Cap & kAArch64LinuxAlternativeCallback) && Excluded && Symbols &&
          linearKVMCallback(Image, *Symbols, *Replacement, Old, Bytes);
      if (Linear)
        Excluded->excludeData(*Site, *Site + Bytes,
                              PendingPatches::Patch::LinearCallback);
      if (HasUpdate && Legacy) {
        // A conflicting tag invalidates the table regardless of whether
        // it precedes or follows the first independent callback.
        if ((Cap & kAArch64LinuxAlternativeCallback) ||
            (LegacyTag && *LegacyTag != Cap)) {
          Legacy = false;
        } else {
          LegacyTag = Cap;
          if (*Replacement < Update || *Replacement - Update >= UpdateSize)
            Peers.insert(*Replacement);
        }
      }
      if (HasUpdate && *Replacement == Update && Bytes == 20 &&
          isAArch64LinuxHypVACapability(Cap) && hypVAUpdate(Old)) {
        if (!Linear)
          ExcludeControl(*Site, Bytes);
        // Mark the transient data record through the shared ownership
        // pass. Only the original capability is exported afterwards.
        Alternatives.push_back(
            {.Site = *Site,
             .Replacement = Update,
             .Capability = uint16_t(Cap | kAArch64LinuxAlternativeCallback),
             .Size = Bytes});
        continue;
      }
      if (HasPhysvirt && *Replacement == Physvirt && Bytes == 20 &&
          Cap == kAArch64LinuxAlwaysCallback && physvirtTranslation(Old)) {
        ExcludeControl(*Site, Bytes);
        // Share the unique-owner check below. Preserve the callback bit
        // until extraction; the callback is never replacement storage.
        Alternatives.push_back({.Site = *Site,
                                .Replacement = Physvirt,
                                .Capability = Cap,
                                .Size = Bytes});
        continue;
      }
      if (Linear)
        continue;
      // cpus_have_cap() uses B -> NOP. A callback address is executable
      // code and must not be treated as replacement storage.
      if (!(Cap & kAArch64LinuxAlternativeCallback) || !HasNopCallback ||
          Bytes != 4 || *Replacement != Callback) {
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
      New = fileBytes(Image, *Replacement, Bytes);
      if (!New) {
        ExcludeControl(*Site, Bytes);
        continue;
      }
      // Storage is reserved even when neither arm changes control flow.
      if (InlineSites)
        Parts.push_back({*Replacement, *Site, Bytes});
      else
        Storage.emplace_back(*Replacement, *Replacement + Bytes);
      const bool PerCPU = Bytes == 4 && perCPUOffsetAlternative(
                                            Original, readLE<uint32_t>(New));
      if (PerCPU ||
          (Bytes == 4 && loadAlternative(Original, readLE<uint32_t>(New)))) {
        // Carry the record through the same site and storage ownership
        // checks as selectors. The instruction needs no PC relocation.
        using Load = AArch64LinuxKernelMetadata::LoadAlternative;
        const auto Kind = PerCPU ? Load::Form::PerCPU
                          : (Original & 0x3ffffc00u) == 0x08dffc00u
                              ? Load::Form::RCpc
                              : Load::Form::Acquire;
        const uint8_t Width = PerCPU ? 8 : 1u << (Original >> 30);
        // LDR -> LDAR preserves the unsigned value and register inputs.
        // Only the checked iterator can also ignore a 64-bit LDAR -> LDAPR
        // change under the verified capability for this release.
        if (Excluded && Kind != Load::Form::Acquire) {
          using Patch = PendingPatches::Patch;
          const bool AcquireLoad = Kind == Load::Form::RCpc && Width == 8 &&
                                   Excluded->TraceData &&
                                   Cap == Excluded->AcquireCapability;
          Excluded->excludeData(*Site, *Site + Bytes,
                                PerCPU        ? Patch::ThreadPointer
                                : AcquireLoad ? Patch::AcquireLoad
                                              : Patch::Other);
        }
        Loads.try_emplace(*Site, Load{*Replacement, Cap, Width, Kind});
        Alternatives.push_back({.Site = *Site,
                                .Replacement = *Replacement,
                                .Capability = Cap,
                                .Size = Bytes,
                                .StraightLine = true,
                                .LinearReplacement = true});
        continue;
      }
      bool Controls = false;
      bool Maintenance = true;
      bool Changed = false;
      LinearReplacement = !hasControlTransfer(Original);
      for (unsigned At = 0; At < Bytes; At += 4) {
        const uint32_t Prior = readLE<uint32_t>(Old + At);
        const uint32_t Installed = readLE<uint32_t>(New + At);
        Nops &= Installed == aarch64::kNop;
        Changed |= Installed != Prior;
        const bool Transfer = hasControlTransfer(Installed);
        LinearReplacement &= !Transfer;
        Controls |= hasControlTransfer(Prior) || Transfer;
        Maintenance =
            Maintenance && maintenanceWord(Prior) && maintenanceWord(Installed);
      }
      // A data-only alternative still changes the argument evidence.
      if (!Controls && Excluded)
        Excluded->excludeData(*Site, *Site + Bytes);
      if (!Controls && !(Maintenance && Changed) &&
          !pstateAlternative(Original, New, Bytes) &&
          !priorityMaskAlternative(Original, New, Bytes) &&
          !registerAlternative(Original, New, Bytes) &&
          !releaseAlternative(Old, New, Bytes))
        continue;
      StraightLine = !Controls;
    }
    AArch64LinuxAlternative Alt{.Site = *Site,
                                .Replacement = *Replacement,
                                .Capability = Cap,
                                .Size = Bytes,
                                .ReplacementNops = Nops,
                                .StraightLine = StraightLine,
                                .LinearReplacement = LinearReplacement};
    const uint32_t Patched = Nops ? aarch64::kNop : readLE<uint32_t>(New);
    if (Bytes == 4 &&
        ((Original == aarch64::kNop && branch::A64Branch.matches(Patched)) ||
         (Nops && branch::A64Branch.matches(Original)))) {
      Alt.BranchWhenApplied = !Nops;
      const auto Word = Nops ? std::optional(Original)
                             : relocateReplacementWord(Patched, Alt, 0);
      const auto RelocatedTarget =
          Word ? branch::a64BranchTarget(*Word, *Site) : std::nullopt;
      const auto InstalledTarget = branch::a64BranchTarget(Patched, *Site);
      const auto inText = [&](va_t Target) {
        if (!Symbols)
          return false;
        const auto Owner = Symbols->textSymbolAtOrBefore(Target);
        return Owner && Target - Owner->Addr < Owner->Size;
      };
      // Replacement storage normally uses storage-relative branch
      // encodings. Some one-word NOP/branch selectors are linked for
      // their installed PC instead. Prefer the spelling that lands in a
      // known text extent; identical or unproven encodings keep the
      // storage-relative interpretation.
      std::optional<va_t> Target = RelocatedTarget;
      if (InstalledTarget && inText(*InstalledTarget) &&
          (!RelocatedTarget || !inText(*RelocatedTarget) ||
           *RelocatedTarget == *InstalledTarget))
        Target = InstalledTarget;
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
      const bool ReplacementCall =
          Bytes == 4 && !Nops && branch::A64BranchLink.matches(Patched);
      if ((hasControlTransfer(Original) && !Call && !Break && !Return) ||
          // A conditional call's ordinary continuation is shared with a NOP
          // or a relocated one-word call.
          (Call && (!Nops || Bytes != 4) && !ReplacementCall)) {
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
  // Reserve every validated copy, including instructions with no
  // high-level patch model. Callback targets are code, not copies.
  PatchRanges SharedStorage;
  if (InlineSites)
    mergeInlineStorage(Parts, Storage, *InlineSites, SharedStorage);
  else
    mergePatchRanges(Storage, &SharedStorage);
  mergePatchRanges(PatchWords);
  // A storage-relative target inside replacement storage cannot execute
  // there. Some one-word NOP/branch selectors are instead linked for
  // their installed PC. Prefer that unambiguous encoding when it lands
  // in a known text extent outside the copies.
  for (auto &Alt : Alternatives) {
    if (Alt.Size != 4 || Alt.DirectTarget == InvalidVA ||
        !hasPatch(Storage, Alt.DirectTarget, Alt.DirectTarget + 4))
      continue;
    const auto *Bytes = fileBytes(Image, Alt.Replacement, 4, true);
    if (!Bytes)
      continue;
    const auto Installed =
        branch::a64BranchTarget(readLE<uint32_t>(Bytes), Alt.Site);
    if (!Installed || *Installed == Alt.continuation() ||
        hasPatch(Storage, *Installed, *Installed + 4) ||
        !fileBytes(Image, *Installed, 4, true))
      continue;
    if (Symbols) {
      const auto Owner = Symbols->textSymbolAtOrBefore(*Installed);
      if (!Owner || *Installed - Owner->Addr >= Owner->Size)
        continue;
    }
    Alt.DirectTarget = *Installed;
  }
  Legacy = Legacy && LegacyTag && *LegacyTag > MaxOrdinary &&
           llvm::any_of(Peers, [&](va_t Peer) {
             return !hasPatch(PatchWords, Peer, Peer + 4) &&
                    !hasPatch(Storage, Peer, Peer + 4) &&
                    fileBytes(Image, Peer, 4, true);
           });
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
    if (Owners[I++] != 1) {
      Loads.erase(Alt.Site);
      ExcludeControl(Alt.Site, Alt.Size);
      return true;
    }
    if (!(Alt.Capability & kAArch64LinuxAlternativeCallback))
      return false;
    if (linux_arm64::hasPatch(Storage, Alt.Site, Alt.continuation())) {
      ExcludeControl(Alt.Site, Alt.Size);
      return true;
    }
    if (Alt.Replacement == Physvirt) {
      Metadata.PhysvirtOffsetSites.push_back(Alt.Site);
    } else if (Alt.Capability == kAArch64LinuxAlwaysCallback) {
      Metadata.HypVAUpdateSites.emplace_back(Alt.Site, Alt.Capability);
    } else if (Legacy) {
      Metadata.HypVAUpdateSites.emplace_back(Alt.Site, *LegacyTag);
    }
    return true;
  });
  // Single-word selectors do not use a storage PC as a CFG block.
  llvm::erase_if(Alternatives, [&](const auto &Alt) {
    if (Alt.DirectTarget != InvalidVA || Alt.ReplacementNops)
      return false;
    if (!SharedStorage.empty() &&
        hasPatch(SharedStorage, Alt.Replacement, Alt.Replacement + Alt.Size)) {
      Loads.erase(Alt.Site);
      ExcludeControl(Alt.Site, Alt.Size);
      return true;
    }
    // A load's replacement is reserved data, not an out-of-line block.
    if (Loads.contains(Alt.Site)) {
      if (hasPatch(Storage, Alt.Site, Alt.continuation()) ||
          hasPatch(PatchWords, Alt.Replacement, Alt.Replacement + Alt.Size)) {
        Loads.erase(Alt.Site);
        ExcludeControl(Alt.Site, Alt.Size);
      }
      return true;
    }
    Metadata.ReplacementContinuations.try_emplace(Alt.Replacement + Alt.Size,
                                                  Alt.continuation());
    return false;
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

bool AArch64LinuxKernelMetadata::ownsSplitContinuation(va_t Entry,
                                                       va_t Target) const {
  const auto Past = SplitContinuations.upper_bound(Target);
  if (Past == SplitContinuations.begin() || Target % 4)
    return false;
  const auto &Part = std::prev(Past)->second;
  return Part.Owner == Entry && Target < Part.End;
}

std::optional<va_t>
AArch64LinuxKernelMetadata::vectorEnd(const BinaryImage &Image,
                                      va_t Entry) const {
  const auto It = VectorEnds.find(Entry);
  if (It == VectorEnds.end() || Image.hasBytePatchIn(Entry, It->second - Entry))
    return std::nullopt;
  return It->second;
}

bool AArch64LinuxKernelMetadata::isReplacementStorage(va_t Address) const {
  const auto Past = std::upper_bound(
      ReplacementRanges.begin(), ReplacementRanges.end(), Address,
      [](va_t VA, const auto &Range) { return VA < Range.first; });
  return Past != ReplacementRanges.begin() && Address < std::prev(Past)->second;
}

static bool currentDataPatch(const BinaryImage &Image, va_t Site,
                             unsigned Bytes,
                             const AArch64LinuxKernelMetadata &Kernel,
                             std::pair<va_t, uint64_t> Replacement) {
  return Image.BytePatchRanges.empty() ||
         (!Image.hasBytePatchIn(Site, Bytes) &&
          !Image.hasBytePatchIn(Replacement.first, Replacement.second) &&
          !Image.hasBytePatchIn(Kernel.TableStart, Kernel.TableSize));
}

const AArch64LinuxKernelMetadata::LoadAlternative *
AArch64LinuxKernelMetadata::loadAlternative(const BinaryImage &Image,
                                            va_t Site) const {
  const auto It = LoadAlternatives.find(Site);
  if (It == LoadAlternatives.end() ||
      !currentDataPatch(Image, Site, 4, *this, {It->second.Replacement, 4}))
    return nullptr;
  return &It->second;
}

bool AArch64LinuxKernelMetadata::isPhysvirtOffsetSite(const BinaryImage &Image,
                                                      va_t Site) const {
  return std::binary_search(PhysvirtOffsetSites.begin(),
                            PhysvirtOffsetSites.end(), Site) &&
         currentDataPatch(Image, Site, 20, *this, PhysvirtCallback);
}

std::optional<uint16_t>
AArch64LinuxKernelMetadata::hypVAUpdateCapability(const BinaryImage &Image,
                                                  va_t Site) const {
  const auto It = llvm::lower_bound(
      HypVAUpdateSites, Site,
      [](const auto &Entry, va_t Address) { return Entry.first < Address; });
  if (It == HypVAUpdateSites.end() || It->first != Site ||
      !currentDataPatch(Image, Site, 20, *this, HypVAUpdateCallback))
    return std::nullopt;
  return It->second;
}

bool AArch64LinuxKernelMetadata::mayPatchInstructions(const BinaryImage &Image,
                                                      va_t Begin,
                                                      va_t End) const {
  if (Image.hasBytePatchIn(TableStart, TableSize) ||
      Image.hasBytePatchIn(Begin, End - Begin))
    return true;
  if (!AlternativeSites.empty())
    return linux_arm64::hasPatch(AlternativeSites, Begin, End);
  // A directly supplied image can carry the physical records without a
  // loader-built source index. An empty control-flow index proves nothing.
  if (TableSize) {
    const auto Patches = linux_arm64::physicalPatches(Image, this, Begin, End);
    return !Patches ||
           llvm::any_of(*Patches, [](const auto &P) { return P.Size != 0; });
  }
  const auto Past = llvm::lower_bound(
      Alternatives, End, [](const auto &A, va_t PC) { return A.Site < PC; });
  return Past != Alternatives.begin() &&
         std::prev(Past)->continuation() > Begin;
}

bool AArch64LinuxKernelMetadata::onlyPerCPUOffsetPatches(
    const BinaryImage &Image, va_t Begin, va_t End) const {
  if (Image.hasBytePatchIn(TableStart, TableSize) ||
      Image.hasBytePatchIn(Begin, End - Begin))
    return false;
  const auto Patches = linux_arm64::physicalPatches(Image, this, Begin, End);
  if (!Patches)
    return false;
  bool Found = false;
  for (const auto &P : *Patches) {
    if (!P.Size)
      continue;
    if (P.Callback || P.Size != 4 ||
        mayPatchInstructions(Image, P.Replacement, P.Replacement + 4))
      return false;
    const auto *Old = Image.readVA(P.Site, 4);
    const auto *New = Image.readVA(P.Replacement, 4);
    if (!Old || !New ||
        !perCPUOffsetAlternative(readLE<uint32_t>(Old), readLE<uint32_t>(New)))
      return false;
    Found = true;
  }
  return Found;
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
                                                   uint64_t Length,
                                                   bool Discovered) const {
  if (!EmbeddedTextNames)
    return false;
  const auto It = llvm::lower_bound(EmbeddedTextStarts, Address);
  return It != EmbeddedTextStarts.end() && *It == Address &&
         EmbeddedTextNames->supports(It - EmbeddedTextStarts.begin(), Address,
                                     Length, Name, Discovered);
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

std::optional<AArch64LinuxLegacyBoot>
AArch64LinuxKernelMetadata::legacyBoot() const {
  return EmbeddedTextNames ? EmbeddedTextNames->LegacyBoot : std::nullopt;
}

bool AArch64LinuxKernelMetadata::hasSingleGlobalTextLabel(va_t Address) const {
  if (!EmbeddedTextNames)
    return false;
  const auto It = llvm::lower_bound(EmbeddedTextStarts, Address);
  return It != EmbeddedTextStarts.end() && *It == Address &&
         EmbeddedTextNames->anyName(It - EmbeddedTextStarts.begin(),
                                    [](llvm::StringRef Name, bool Global) {
                                      return Global && !Name.empty();
                                    });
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
linux_arm64::physicalPatches(const BinaryImage &Image,
                             const AArch64LinuxKernelMetadata *Kernel,
                             va_t Begin, va_t End) {
  std::vector<AArch64LinuxPhysicalPatch> Patches;
  if (!Kernel || !Kernel->TableSize)
    return Patches;
  if (Kernel->TableSize % RecordSize)
    return std::nullopt;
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
    // A macro can expand to zero bytes in both arms. It owns no code
    // or callback, but it still has a pair of section-relative labels.
    const bool Callback = Size && Record[11] == 0;
    if (*Site < Begin || Size > End - *Site || !Replacement ||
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
    if (Patch.Size)
      Ranges.emplace_back(Patch.Site, Patch.Site + Patch.Size);
  llvm::sort(Ranges);
  for (size_t I = 1; I < Ranges.size(); ++I)
    if (Ranges[I - 1].second > Ranges[I].first)
      return std::nullopt;
  return Patches;
}

std::optional<std::vector<AArch64LinuxPhysicalPatch>>
aarch64LinuxPhysicalPatches(const BinaryImage &Image, va_t Begin, va_t End) {
  return physicalPatches(Image, Image.AArch64LinuxKernel.get(), Begin, End);
}

unsigned linux_arm64::exclusiveWordUse(const BinaryImage &Image, va_t Addr) {
  // ADR; [CBNZ; SEVL; WFE]; LD[A]XR Wt,[Xn]. The entry can start
  // with BTI and read a system register before forming the address.
  if (Addr > InvalidVA - 8 * 4)
    return 0;
  const auto *Code = fileBytes(Image, Addr + 4, 7 * 4, true);
  if (!Code)
    return 0;
  const auto word = [&](unsigned I) { return readLE<uint32_t>(Code + 4 * I); };
  unsigned I = word(0) == aarch64::kBTI_C;
  if ((word(I) & 0xfff00000) == 0xd5300000)
    ++I;
  const auto Adr = word(I);
  const auto Reg = Adr & 31u;
  if (Reg == 31 || (Adr & aarch64::kADRP_Mask) != aarch64::kADR_Op ||
      aarch64::decodePCRelativeAddress(Adr, Addr + 4 + 4 * I) != Addr)
    return 0;
  ++I;
  if ((word(I) & 0x7f000000) == 0x35000000 && word(I + 1) == 0xd50320bf &&
      word(I + 2) == 0xd503205f)
    I += 3;
  return (word(I) & 0xffff7fe0) == (0x885f7c00 | Reg << 5) ? 4 * (I + 1) : 0;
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
         aarch64LinuxResumesCaller(ABI->second) &&
         !Image.functionHasBytePatch(Entry);
}

unsigned AArch64LinuxKernelMetadata::smcccCallInputCount(
    const BinaryImage &Image, va_t Caller, std::optional<uint64_t> Selector,
    bool IsHVC) const {
  using Kind = AArch64LinuxRoutineABI;
  const auto Role = RoutineABIs.find(Caller);
  const auto hasABI = [&](Kind ABI) {
    return Role != RoutineABIs.end() && Role->second == ABI;
  };
  // hyp/nvhe/psci-relay.c passes fn and three words to psci_call, even
  // when it forwards the guest's ID or inlines the SMC into a handler.
  if (!IsHVC && (hasABI(Kind::KVMPSCIRelay) || hasABI(Kind::KVMPSCIHandler) ||
                 hasABI(Kind::KVMPSCICPUOn) || hasABI(Kind::KVMPSCICall)))
    return 4;
  if (!Selector)
    return 0;
  // SMCCC 1.3 bit 16 is the SVE hint, not part of the service number.
  const auto FunctionId = *Selector & ~uint64_t{0x10000};
  // Gunyah's last C parameter is an output pointer, not an HVC input.
  // The wrappers pass a reserved zero after the last payload word.
  if (IsHVC && FunctionId == 0xc600801b && hasABI(Kind::GunyahMsgSend))
    return 6;
  if (IsHVC && FunctionId == 0xc600801c && hasABI(Kind::GunyahMsgRecv))
    return 5;
  const uint64_t Slot = FunctionId - KVMHostCallBase;
  const bool Guest =
      hasABI(Kind::KVMGuestSMCCC) || hasABI(Kind::KVMGuestInitHook);
  // drivers/firmware/smccc/kvm_guest.c passes only the selector. This
  // vendor number is not a generic SMCCC contract or a host table slot.
  if (FunctionId == 0x86000000) // ARM_SMCCC_VENDOR_HYP_KVM_FEATURES_FUNC_ID
    return Guest ? 1 : 0;
  if (Slot >= KVMHostCallSlots)
    return 0;
  // include/linux/arm-smccc.h: ARM_SMCCC_KVM_FUNC_* are public IDs.
  // A host can also run as a guest. Its private table is not evidence
  // about these calls, even when the chosen conduit is HVC. Count the
  // selector and the reserved zero arguments passed by the wrappers.
  if (Guest) {
    switch (Slot) {
    case 2:  // HYP_MEMINFO
    case 3:  // MEM_SHARE
    case 4:  // MEM_UNSHARE
    case 5:  // MMIO_GUARD_INFO
    case 9:  // MEM_RELINQUISH
    case 10: // MMIO_RGUARD_MAP
    case 11: // MMIO_RGUARD_UNMAP
    case 65: // DISCOVER_IMPL_CPUS
      return 4;
    case 6: // MMIO_GUARD_ENROLL
      return 1;
    case 7:  // MMIO_GUARD_MAP (phys, prot)
    case 60: // DEV_REQ_PWR
      return 3;
    case 8:  // MMIO_GUARD_UNMAP (phys)
    case 64: // DISCOVER_IMPL_VER
      return 2;
    case 62: // PVIOMMU_OP
      return 7;
    default:
      return 0;
    }
  }
  if (!IsHVC)
    return 0;
  // The setup vector consumes slot zero before the table is active.
  if (Android13HostSetup && !Slot)
    return Android13HostServices[0].Inputs;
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
  if (Android13HostSetup)
    return Slot < 3 ? Android13HostServices[Slot].Inputs : 0;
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

static bool hasPackedBTF(const BinaryImage &Image,
                         const linux_arm64::KernelSymbols &Symbols) {
  const auto [Begin, End] = Symbols.BTF;
  if (Begin >= End)
    return false;
  const auto *Data = fileBytes(Image, Begin, End - Begin);
  return Data && btf::isPackedTable({Data, size_t(End - Begin)});
}

void linux_arm64::populateKernelMetadata(BinaryImage &Image,
                                         llvm::ArrayRef<uint8_t> ImageBytes,
                                         const KernelSymbols *Symbols) {
  AArch64LinuxKernelMetadata Metadata;
  using Link = AArch64LinuxKernelMetadata::LinkerAddress;
  PatchRanges Rejected;
  PendingPatches Excluded;
  AlternativeSymbolRange AlternativeSymbols;
  FrameRanges Frames;
  LinuxRelease Release;
  struct Bounds {
    va_t Begin = 0, End = 0;
  };
  std::array<Bounds, std::size(LinkedRegions)> Regions{};
  // Linker assignments can inherit the preceding section's type. They
  // establish a single address, not the contents of a loadable segment.
  const auto recordAddress = [&](va_t Address, const std::string &Name,
                                 uint64_t Size, uint64_t Extent = 0) {
    if (auto Label = linkedRegionBoundary(Name)) {
      auto &Range = Regions[Label->Index];
      auto &Bound = Label->Start ? Range.Begin : Range.End;
      Bound = Bound || Address <= Image.Base ? InvalidVA : Address;
      return;
    }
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
    } else if (Name == "__start___kvm_ex_table" ||
               Name == "__stop___kvm_ex_table") {
      // readExceptionTables owns both bounds, even when page-aligned.
      return;
    } else if (Name == "__pi_relr_start" || Name == "__relr_start" ||
               Name == "__pi_relr_end" || Name == "__relr_end") {
      if (Address % 8 ||
          !Image.getSegmentFor(Name.ends_with("_end") ? Address - 1 : Address))
        return;
    } else if (Name == "kallsyms_names") {
      if (!Seg || Address % 4)
        return;
    } else if (Name == "__hibernate_exit_text_start" ||
               Name == "__hyp_text_start") {
      if (!Seg || !Seg->isExecutable())
        return;
    } else if (Name == "_edata" || Name == "_einittext" ||
               Name == "__hibernate_exit_text_end" ||
               Name == "__hyp_text_end" || Name == "__bss_stop" ||
               Name == "__kvm_nvhe___per_cpu_end") {
      if (!Image.getSegmentFor(Address - 1))
        return;
    } else if (Address % 4096 || End - Address < 4096) {
      return;
    }
    auto [It, Inserted] =
        Metadata.LinkerAddresses.try_emplace(Address, Link{Name});
    // Prefer the externally linkable name when both spellings exist.
    if (!Inserted && isInitPageTable(Name)) {
      llvm::StringRef Alias = It->second.Name;
      if (Alias.consume_front("__pi_") && Alias == Name)
        It->second = Link{Name};
    }
    // Vector selection can publish the table's one-past address. Only a
    // sized symbol provides the bound, never a nearby label or padding.
    if (Extent && Name == "__bp_harden_el1_vectors" && Extent % 2048 == 0)
      Metadata.LinkerAddresses.try_emplace(Address + Extent,
                                           Link{Name, Extent});
  };
  // These C interfaces identify an entry, not the ownership of the
  // following bytes. They can precede padding, KCFI words and anonymous
  // text. As for the CFI dispatcher, leave sizing to unwind data or CFG.
  const auto signatureOnly = [](AArch64LinuxRoutineABI ABI) {
    using Kind = AArch64LinuxRoutineABI;
    return aarch64LinuxESRDispatch(ABI) || aarch64LinuxIRQDispatch(ABI) ||
           aarch64LinuxTProxy(ABI) || aarch64LinuxInetLookup(ABI) ||
           aarch64LinuxMMIOTrace(ABI) || ABI == Kind::AuditSyscallEntry ||
           ABI == Kind::AuditSyscallExit || ABI == Kind::TimekeepingRead ||
           ABI == Kind::TimekeepingClockRead || ABI == Kind::CollectSignal ||
           ABI == Kind::AddSITEntry || ABI == Kind::TimerCheckWorkaround ||
           ABI == Kind::CheckUsemapSection || ABI == Kind::SetSMPIpiRange ||
           ABI == Kind::PCIFixupDevice || ABI == Kind::PCIFixupDebugStart ||
           ABI == Kind::PCIFixupDebugReport || ABI == Kind::OptionalCPU ||
           ABI == Kind::DebugRegisterRead || ABI == Kind::DebugRegisterWrite ||
           ABI == Kind::EFIRuntimeWork || ABI == Kind::NullaryVoidHook ||
           ABI == Kind::EFIReboot || ABI == Kind::EFIResetSystem ||
           ABI == Kind::CPUIdleReflect || ABI == Kind::RateLimit ||
           ABI == Kind::TickUserMode || ABI == Kind::AccountProcessTick ||
           ABI == Kind::RaiseSoftIRQ || ABI == Kind::TimerMigrationCheck ||
           ABI == Kind::EFISaveFlags || ABI == Kind::EFICheckFlags ||
           ABI == Kind::KernelNEON || ABI == Kind::OptionalTracePointer ||
           ABI == Kind::ArmPMUFreeIRQ || ABI == Kind::DRMGTFModeComplex ||
           ABI == Kind::DRMPrivateObjectInit ||
           ABI == Kind::AllocateExactPages || ABI == Kind::FreeExactPages ||
           ABI == Kind::KVMDestroyHypVM || ABI == Kind::KVMGuestInitHook ||
           ABI == Kind::KVMHostDonateGuestSGList ||
           ABI == Kind::KVMIOMMUInitHyp || ABI == Kind::KVMStage2Map ||
           ABI == Kind::KVMStage2Unmap || ABI == Kind::KVMStage2Split ||
           ABI == Kind::IRQModifyStatus || ABI == Kind::KVMArchInit ||
           ABI == Kind::KVMInitStatus || ABI == Kind::MgmtDeviceFound ||
           ABI == Kind::MgmtDeviceFoundWithInstant || ABI == Kind::DeviceLog ||
           ABI == Kind::KeyLink || ABI == Kind::WakeIRQInsert ||
           ABI == Kind::KVMHypExecMappings || ABI == Kind::KVMHypIOMappings ||
           ABI == Kind::KVMHypPrivateMapping || ABI == Kind::LockClassInit ||
           ABI == Kind::FrequencyConstraintsInit ||
           ABI == Kind::DeviceQoSAllocate || ABI == Kind::SVEProbeVQs ||
           ABI == Kind::CurrentAllocFlags || ABI == Kind::StaticKeyCount ||
           ABI == Kind::PageFragCacheRefill;
  };
  const auto knownABI = [&](AArch64LinuxRoutineABI ABI) {
    // Limit the architecture setup interface and the Bluetooth timestamp
    // transition to release families with a known declaration.
    if (ABI == AArch64LinuxRoutineABI::KVMArchInit ||
        ABI == AArch64LinuxRoutineABI::MgmtDeviceFound) {
      if (Release.Major == 5 && (Release.Minor == 10 || Release.Minor == 15))
        return true;
      if (ABI == AArch64LinuxRoutineABI::KVMArchInit)
        return Release.Major == 6 && Release.Minor == 1;
      return Release.atLeast(6, 1);
    }
    if (ABI == AArch64LinuxRoutineABI::CurrentAllocFlags)
      return Release.Linux510;
    if (signatureOnly(ABI))
      return Release.atLeast(5, 10);
    // drivers/android/binder.c: the older macro has no callable ABI.
    if (ABI == AArch64LinuxRoutineABI::BinderDebug)
      return Release.atLeast(6, 1);
    if (ABI == AArch64LinuxRoutineABI::FreeUnrefPage)
      return Release.atLeast(5, 9) && !Release.atLeast(6, 14);
    if (ABI == AArch64LinuxRoutineABI::FreePagesCore ||
        ABI == AArch64LinuxRoutineABI::FreePagesOK)
      return Release.atLeast(5, 9);
    // Android common's nVHE callback changed from void to int. Don't
    // extrapolate either contract to an unverified vendor generation.
    if (ABI == AArch64LinuxRoutineABI::KVMIOMMUIdmap && Release.Major == 6 &&
        Release.Minor == 6)
      return true;
    if (ABI == AArch64LinuxRoutineABI::KVMIOMMUIdmap ||
        ABI == AArch64LinuxRoutineABI::KVMIOMMUIdmapComplete)
      return Release.Major == 6 && (Release.Minor == 12 || Release.Minor == 18);
    // tcp_output.c uses tasklet_init(data) in 5.10 and tasklet_setup(t)
    // in 5.15 and later. Don't guess the ABI on an unverified release.
    if (ABI == AArch64LinuxRoutineABI::TCPTasklet)
      return Release.Linux510 || Release.atLeast(5, 15);
    // Before the conversion to an infallible helper, the policy caller
    // tests a signed int status. Do not infer void from an ignored result
    // on releases outside the verified signature families.
    if (ABI == AArch64LinuxRoutineABI::DummyKeyIdentifier)
      return (Release.atLeast(5, 15) && !Release.atLeast(6, 13)) ||
             Release.atLeast(6, 18);
    if (ABI == AArch64LinuxRoutineABI::CheckClassChanging)
      return Release.atLeast(6, 12);
    if (ABI == AArch64LinuxRoutineABI::RCUEnterCommon)
      return Release.atLeast(4, 14);
    if (ABI == AArch64LinuxRoutineABI::PendingWakeups)
      return Release.atLeast(3, 16);
    // tree.h declares rcu_qs(void) from the merged TREE_RCU API.
    if (ABI == AArch64LinuxRoutineABI::RCUQuiescentState)
      return Release.atLeast(4, 20);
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
  HypVectorTables Vectors;
  EL1VectorTables EL1;
  std::optional<Symbol> UserReturn, UserReturnFinish;
  llvm::SmallVector<Symbol, 2> UserReturnWork;
  // kallsyms initially extends a routine to the next name. A frame or a
  // proven KCFI prefix can shorten that interval below. Keep the exact
  // symbol index (not just the address: aliases may have different sizes).
  llvm::SmallVector<std::pair<size_t, AArch64LinuxRoutineABI>, 4> CallFrames;
  const auto rememberCallFrame = [&](const Symbol &Sym,
                                     AArch64LinuxRoutineABI ABI) {
    if (ABI == AArch64LinuxRoutineABI::ListAddCheck ||
        ABI == AArch64LinuxRoutineABI::ListDeleteCheck ||
        ABI == AArch64LinuxRoutineABI::AtomicFetch ||
        ABI == AArch64LinuxRoutineABI::AtomicFetch64)
      CallFrames.emplace_back(&Sym - Image.Symbols.data(), ABI);
  };
  const auto registerRoutine =
      [&](llvm::StringRef Name, va_t Entry, uint64_t &Size,
          std::optional<AArch64LinuxRoutineABI> Signature) {
        if (!fileBytes(Image, Entry, 4, true) ||
            Metadata.isReplacementStorage(Entry))
          return false;
        if (!Signature)
          return true;
        if (hasVectorABIVariants(*Signature)) {
          const auto Match =
              vectorStateEntry(Image, Name, Entry, Size, *Signature, Release);
          if (!Match)
            return true;
          // The next kallsyms label can start on another page. The matched
          // macro accounts for each path through RET, not the gap after it.
          // Keep explicit ELF extents and any additional possible paths.
          if (Image.Format != BinaryFormat::ELF && Match->Size < Size &&
              fixedVectorState(Metadata, Rejected, Entry, Match->Size))
            Size = Match->Size;
          // The embedded label pass verifies the name and the direction
          // together. Do not preempt its GKI declaration with a generic
          // signature before the symbol index has been built.
          if (*Signature == AArch64LinuxRoutineABI::SVEStatePair &&
              Release.Android && !Image.isELF())
            return true;
          Signature = Match->ABI;
        }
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
        if (ABI == AArch64LinuxRoutineABI::ExceptionVectors) {
          Metadata.VectorEnds.emplace(Entry, Entry + Size);
          if (Name == "vectors")
            Metadata.EL1Vectors = Entry;
          else if (Name == "tramp_vectors")
            Metadata.TrampVectors = Entry;
        }
        Metadata.RoutineABIs.emplace(Entry, Release.signature(ABI));
        return true;
      };
  llvm::SmallVector<KernelRoutine, 6> Poly1305;
  llvm::SmallVector<ColdRoundTrip, 2> RoundTrips;
  const auto considerColdPart = [&](const Symbol &Cold, const Symbol &Owner,
                                    std::optional<va_t> Rejoin) {
    if (!rejoinsOwner(Image, Owner, Cold) ||
        kernelTextSize(Metadata, Cold.Addr, Cold.Size) != Cold.Size)
      return;
    RoundTrips.push_back(
        {Cold.Addr, {Cold.Addr + Cold.Size, Owner.Addr, Owner.Size}, Rejoin});
  };
  const auto publishUserReturnWork = [&](const PatchRanges &PatchWords) {
    if (!UserReturn || !UserReturnFinish)
      return;
    for (const auto &Work : UserReturnWork)
      if (const auto Size =
              userReturnWorkSize(Image, *UserReturn, *UserReturnFinish, Work)) {
        Metadata.RoutineABIs.emplace(Work.Addr,
                                     AArch64LinuxRoutineABI::UserReturnWork);
        Image.addSymbol(Work.Name, Work.Addr, *Size, true);
        if (!UserReturnFinish->Size) {
          const auto Extent = Work.Addr - UserReturnFinish->Addr;
          Image.addSymbol(UserReturnFinish->Name, UserReturnFinish->Addr,
                          Extent, true);
          if (userRestoreSize(Image, Metadata, PatchWords,
                              UserReturnFinish->Addr, Extent) == Extent)
            Metadata.RoutineABIs[UserReturnFinish->Addr] =
                AArch64LinuxRoutineABI::ExceptionFrame;
        }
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
    std::optional<va_t> RodataStart, RodataEnd;
    std::optional<va_t> HoldingPenRelease, TransferTable;
    struct GuestLabels {
      const Symbol *Owner = nullptr;
      Symbol *Restore = nullptr, *Panic = nullptr, *Exit = nullptr;
      va_t Site = InvalidVA, AfterISB = InvalidVA;
    } Guests[2];
    std::optional<va_t> ExStart, ExEnd, HypStart, HypEnd, TrampEnd, TextEnd;
    std::optional<va_t> SplitStart, SplitEnd, IdmapStart, IdmapEnd;
    const auto bound = [](std::optional<va_t> &Slot, va_t Address) {
      Slot = Slot ? InvalidVA : Address;
    };
    const auto interval =
        [](std::optional<va_t> First,
           std::optional<va_t> Last) -> std::pair<va_t, va_t> {
      if (!First || !Last || *First >= *Last || *Last == InvalidVA)
        return {};
      return {*First, *Last};
    };
    va_t CFIStart = 0, CFIEnd = 0;
    const Symbol *HostCalls = nullptr;
    const Symbol *HostExit = nullptr, *HostEnter = nullptr,
                 *HostPanic = nullptr;
    const Symbol *HostHVC = nullptr, *HostVector = nullptr;
    const Symbol *NopCallback = nullptr;
    const Symbol *PhysvirtCallback = nullptr;
    bool AmbiguousPhysvirt = false;
    const Symbol *HypVAUpdateCallback = nullptr;
    bool AmbiguousHypVA = false;
    ExceptionLabels Labels;
    llvm::DenseMap<llvm::StringRef, ColdFragment> ColdParts;
    for (const Symbol &Sym : Image.Symbols) {
      if (Sym.Origin != NameOrigin::Stated)
        continue;
      if (!Sym.IsSection)
        EL1.record(Sym.Name, Sym.Addr);
      if (!Sym.IsSection &&
          (linux_arm64::isVectorTable(Sym.Name) || Sym.Name == "enter_vhe" ||
           (!Sym.IsFunc && Sym.Name.ends_with("_panic"))))
        Vectors.record(Sym.Name, Sym.Addr);
      if (Sym.Name == "_text")
        BootImage |= hasImageMagic(Image, Sym.Addr);
      else if (!Sym.IsSection && Sym.Name == "trans_pgd_stub_vectors")
        bound(TransferTable,
              Sym.Size == HypVectorTables::Bytes ? Sym.Addr : InvalidVA);
      else if (!Sym.IsFunc && Sym.Name == "el0_sync_invalid")
        bound(Labels.Invalid, Sym.Addr);
      else if (!Sym.IsFunc && Sym.Name == "ret_to_user")
        bound(Labels.Return, Sym.Addr);
      else if (!Sym.IsFunc && Sym.Name == "el0_irq")
        Labels.IRQ = &Sym;
      else if (!Sym.IsFunc && Sym.Name == "el0_error")
        Labels.Error = &Sym;
      else if (Sym.Name == "__alt_instructions")
        Start = Sym.Addr;
      else if (Sym.Name == "__alt_instructions_end")
        End = Sym.Addr;
      else if (Sym.IsFunc && Sym.Name == "__kvm_nvhe___host_exit")
        HostExit = &Sym;
      else if (Sym.IsFunc && Sym.Name == "__kvm_nvhe___host_enter")
        HostEnter = &Sym;
      else if (Sym.IsFunc && Sym.Name == "__kvm_nvhe___hyp_do_panic")
        HostPanic = &Sym;
      else if (Sym.IsFunc && Sym.Name == "__kvm_nvhe___host_hvc")
        HostHVC = &Sym;
      else if (Sym.Name == "__kvm_nvhe___kvm_hyp_host_vector")
        HostVector = &Sym;
      else if (Sym.IsFunc && Sym.Name == "alt_cb_patch_nops")
        NopCallback = &Sym;
      else if (Sym.IsFunc && Sym.Name == "kvm_patch_physvirt_offset") {
        AmbiguousPhysvirt = PhysvirtCallback != nullptr;
        PhysvirtCallback = &Sym;
      } else if (Sym.IsFunc && Sym.Name == "kvm_update_va_mask") {
        AmbiguousHypVA = HypVAUpdateCallback != nullptr;
        HypVAUpdateCallback = &Sym;
      } else if (!Sym.IsFunc && !Sym.Size && Sym.Name == "__cfi_jt_start")
        CFIStart = CFIStart ? InvalidVA : Sym.Addr;
      else if (!Sym.IsFunc && !Sym.Size && Sym.Name == "__cfi_jt_end")
        CFIEnd = CFIEnd ? InvalidVA : Sym.Addr;
      else if (!Sym.IsFunc && !Sym.Size && Sym.Name == "__split_text_start")
        bound(SplitStart, Sym.Addr);
      else if (!Sym.IsFunc && !Sym.Size && Sym.Name == "__split_text_end")
        bound(SplitEnd, Sym.Addr);
      else if (Sym.Name == "__hyp_idmap_text_start")
        bound(IdmapStart, Sym.Addr);
      else if (Sym.Name == "__hyp_idmap_text_end")
        bound(IdmapEnd, Sym.Addr);
      else if (Sym.Name == "__start___kvm_ex_table")
        bound(HypStart, Sym.Addr);
      else if (Sym.Name == "__stop___kvm_ex_table")
        bound(HypEnd, Sym.Addr);
      else if (Sym.Name == "__start___ex_table")
        bound(ExStart, Sym.Addr);
      else if (Sym.Name == "__stop___ex_table")
        bound(ExEnd, Sym.Addr);
      else if (Sym.Name == "__entry_tramp_text_end")
        bound(TrampEnd, Sym.Addr);
      else if (Sym.Name == "_etext")
        bound(TextEnd, Sym.Addr);
      else if (Sym.Name == "__start___bug_table")
        BugStart = Sym.Addr;
      else if (Sym.Name == "__stop___bug_table")
        BugEnd = Sym.Addr;
      else if (Sym.Name == "__start___jump_table")
        JumpStart = Sym.Addr;
      else if (Sym.Name == "__stop___jump_table")
        JumpEnd = Sym.Addr;
      else if (!Sym.IsFunc && Sym.Size == 8 &&
               Sym.Name == "secondary_holding_pen_release")
        bound(HoldingPenRelease, Sym.Addr);
      else if (Sym.Name == "__start_ro_after_init")
        bound(ReadOnlyStart, Sym.Addr);
      else if (Sym.Name == "__end_ro_after_init")
        bound(ReadOnlyEnd, Sym.Addr);
      else if (!Sym.IsFunc && !Sym.Size && Sym.Name == "__start_rodata")
        bound(RodataStart, Sym.Addr);
      else if (!Sym.IsFunc && !Sym.Size && Sym.Name == "__end_rodata")
        bound(RodataEnd, Sym.Addr);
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
    if (BootImage && PhysvirtCallback && !AmbiguousPhysvirt)
      Metadata.PhysvirtCallback = {PhysvirtCallback->Addr,
                                   PhysvirtCallback->Size};
    if (BootImage && HypVAUpdateCallback && !AmbiguousHypVA)
      Metadata.HypVAUpdateCallback = {HypVAUpdateCallback->Addr,
                                      HypVAUpdateCallback->Size};
    const auto &PatchWords = Metadata.AlternativeSites;
    if (BootImage && Start && End && *Start <= *End) {
      if (*Start != *End)
        readAlternatives(Image, *Start, *End - *Start, Metadata, Rejected);
    } else if (Alt)
      readAlternatives(Image, Alt->VA, Alt->Size, Metadata, Rejected);
    if (BootImage) {
      // The ELF loader recorded only named $d/$x storage; these words
      // can change at boot despite the executable mapping.
      for (va_t Addr : Image.DataInCode)
        if (linux_arm64::exclusiveWordUse(Image, Addr))
          Metadata.EmbeddedData.emplace_back(Addr, 4);
      const auto [KVMExStart, KVMExEnd] = interval(HypStart, HypEnd);
      auto Table = interval(ExStart, ExEnd);
      if (!ExStart && !ExEnd)
        if (const auto *Section = Image.getSectionByName("__ex_table");
            Section && Section->Size < InvalidVA - Section->VA)
          Table = {Section->VA, Section->VA + Section->Size};
      readExceptionTables(Image, Metadata, Table, {KVMExStart, KVMExEnd});
      const auto FixupText = interval(TrampEnd, TextEnd);
      Metadata.FixupText = FixupText;
      Metadata.ReadOnlyAfterInit = interval(ReadOnlyStart, ReadOnlyEnd);
      // RO_DATA merges constants and .data..ro_after_init. LLD can mark
      // the whole output section writable. Only the file-backed prefix
      // before the latter is evidence for a constant printk format.
      const auto [Begin, End] = interval(RodataStart, RodataEnd);
      const auto [Mutable, MutableEnd] = Metadata.ReadOnlyAfterInit;
      if (Begin < Mutable && MutableEnd <= End)
        if (const auto *Data = Image.getSectionByName(".rodata");
            Data && Data->VA == Begin && !Data->isExecutable() &&
            Data->Size <= End - Begin && MutableEnd - Begin <= Data->Size &&
            fileBytes(Image, Begin, Mutable - Begin))
          Metadata.ReadOnlyData = {Begin, Mutable};
      if (HostCalls)
        readKVMHostCalls(Image, *HostCalls, Image.Symbols, Metadata, Release);
      if (BugStart && BugEnd)
        readBugTable(Image, *BugStart, *BugEnd, Metadata);
      else if (Bugs && Bugs->Size <= InvalidVA - Bugs->VA)
        readBugTable(Image, Bugs->VA, Bugs->VA + Bugs->Size, Metadata);
      if (JumpStart && JumpEnd)
        readJumpTable(Image, *JumpStart, *JumpEnd, Metadata);
      else if (Jumps && Jumps->Size <= InvalidVA - Jumps->VA)
        readJumpTable(Image, Jumps->VA, Jumps->VA + Jumps->Size, Metadata);
      EL1.indexDispatch(Image, Metadata);
      // The ELF local el1_sync is STT_NOTYPE and can precede the global
      // table in the symbol list. Prove the full table before a generic
      // handler name can promote its alignment padding to a function.
      if (TransferTable &&
          !Vectors.extent(Image, Metadata, PatchWords, "trans_pgd_stub_vectors",
                          *TransferTable, HypVectorTables::Bytes))
        TransferTable.reset();
      const auto VHE = Vectors.handlers(Image, Metadata, PatchWords, false);
      const auto NVHE = Vectors.handlers(Image, Metadata, PatchWords, true);
      const auto *Header = Image.readVA(Image.Base, 64);
      const uint64_t ImageSize =
          Header ? aarch64LinuxImageSize({Header, 64}) : 0;
      llvm::SmallVector<const Symbol *> EFI;
      va_t Handoff = InvalidVA;
      for (Symbol &Sym : Image.Symbols)
        if (!Sym.IsSection && Sym.Origin == NameOrigin::Stated) {
          if (Sym.IsFunc && Sym.Size && Sym.Name.starts_with("__efistub_"))
            EFI.push_back(&Sym);
          if (Sym.IsFunc && Sym.Size && Sym.Name.starts_with("poly1305_"))
            Poly1305.push_back({Sym.Name, Sym.Addr, Sym.Size, std::nullopt});
          if (!Sym.IsFunc && Sym.Name == "kallsyms_relative_base" &&
              (!Sym.Size || Sym.Size == 8) && Sym.Addr % 8 == 0 &&
              fileBytes(Image, Sym.Addr, 8))
            Metadata.KallsymsRelativeBase = Sym.Addr;
          if (!Sym.IsFunc && Sym.Size == 8 &&
              Sym.Name == "__kvm_nvhe_hyp_physvirt_offset")
            Metadata.HypPhysvirtOffset = Sym.Addr;
          if (!Sym.IsFunc) {
            auto record = [&](std::pair<va_t, uint64_t> &Slot) {
              Slot = Slot.first || Slot.second
                         ? std::pair<va_t, uint64_t>{InvalidVA, 0}
                         : std::pair<va_t, uint64_t>{Sym.Addr, Sym.Size};
            };
            if (Sym.Name == "kimage_voffset")
              record(Metadata.HypAlias.KimageVoffset);
            else if (Sym.Name == "memstart_addr")
              record(Metadata.HypAlias.MemstartAddr);
            else if (Sym.Name == "__kvm_nvhe_kvm_arm_hyp_percpu_base")
              record(Metadata.HypAlias.PerCPUBase);
          }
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
            else if (Name == "__guest_exit_restore_elr_and_panic" && !Sym.Size)
              Guest.Restore = &Sym;
            else if (Name == "__guest_exit_panic" && !Sym.Size)
              Guest.Panic = &Sym;
            else if (Name == "__guest_exit" && !Sym.Size)
              Guest.Exit = &Sym;
            else if (Name == "abort_guest_exit_start" && !Sym.IsFunc)
              Guest.Site = Sym.Addr;
            else if (Name == "abort_guest_exit_end" && !Sym.IsFunc)
              Guest.AfterISB = Sym.Addr;
          }
          auto ABI = linux_arm64::routineABI(Sym.Name);
          if (TransferTable && Sym.Name == "el1_sync" &&
              Sym.Addr - *TransferTable < HypVectorTables::Bytes)
            continue;
          if (!Sym.IsFunc && !Sym.Size &&
              (Sym.Name.starts_with("el") ||
               Sym.Name.starts_with("__kvm_nvhe_el"))) {
            const auto &Dispatch =
                Sym.Name.starts_with("__kvm_nvhe_") ? NVHE : VHE;
            if (const auto Size =
                    Dispatch.size(nvheSymbolName(Sym.Name), Sym.Addr)) {
              Sym.Size = Size;
              ABI = Sym.Addr == Dispatch.EL2Error
                        ? AArch64LinuxRoutineABI::ExceptionFrame
                        : AArch64LinuxRoutineABI::MachineContinuation;
            }
          }
          if (!Sym.IsFunc && !Sym.Size && Sym.Name == "__swpan_entry_el0")
            Sym.Size =
                sharedPANSize(Image, Metadata, PatchWords, Sym.Addr, nullptr);
          if (!ABI && !Sym.IsFunc && Sym.Size &&
              EL1.isFrame(Image, Metadata, PatchWords, Sym.Name, Sym.Addr,
                          Sym.Size, nullptr))
            ABI = AArch64LinuxRoutineABI::ExceptionFrame;
          if (isEL2VectorTable(Sym.Name) && Sym.Size &&
              (Sym.Name == "trans_pgd_stub_vectors"
                   ? TransferTable == Sym.Addr
                   : Vectors.extent(Image, Metadata, PatchWords, Sym.Name,
                                    Sym.Addr, Sym.Size) == Sym.Size))
            ABI = AArch64LinuxRoutineABI::ExceptionVectors;
          if (isStubContinuation(Sym.Name) &&
              Vectors.stubContinuation(Image, Metadata, PatchWords, Sym.Name,
                                       Sym.Addr, Sym.Size))
            ABI = AArch64LinuxRoutineABI::MachineContinuation;
          if ((isEL1VectorTable(Sym.Name) || Sym.Name == "tramp_exit") &&
              Sym.Size &&
              EL1.extent(Image, Metadata, PatchWords, Sym.Name, Sym.Addr,
                         Sym.Size) == Sym.Size)
            ABI = Sym.Name == "tramp_exit"
                      ? AArch64LinuxRoutineABI::ExceptionTrampoline
                      : AArch64LinuxRoutineABI::ExceptionVectors;
          if (ABI == AArch64LinuxRoutineABI::MachineContinuation)
            if (const auto Frame =
                    vectorFrameSize(Image, Metadata, PatchWords, Sym.Name,
                                    Sym.Addr, Sym.Size, nullptr, &Labels);
                Frame && (!Sym.Size || Frame == Sym.Size)) {
              Sym.Size = Frame;
              ABI = AArch64LinuxRoutineABI::ExceptionFrame;
            }
          if (!ABI && Sym.Size &&
              linux_arm64::isFirmwareEntryCandidate(Sym.Name))
            ABI = linux_arm64::firmwareEntryABI(Image, Metadata, PatchWords,
                                                Sym.Name, Sym.Addr, Sym.Size);
          if (Sym.IsFunc && Sym.Size && Sym.Name == "dummy_tramp" &&
              dummyTrampolineSize(Image, Metadata, PatchWords, Sym.Addr,
                                  Sym.Size) == Sym.Size)
            ABI = AArch64LinuxRoutineABI::MachineContinuation;
          if (Sym.IsFunc && linux_arm64::isKPTIEntry(Sym.Name))
            if (auto Match = kptiEntry(Image, Metadata, nullptr, Sym.Name,
                                       Sym.Addr, Sym.Size))
              ABI = Match->ABI;
          if (Sym.IsFunc && Sym.Size &&
              Sym.Name == "__kvm_nvhe___pkvm_init_switch_pgd")
            if (auto Match = switchPGDEntry(Image, Metadata, PatchWords,
                                            Sym.Addr, Sym.Size);
                Match && Match->Size == Sym.Size)
              ABI = Match->ABI;
          if (auto Bank = smcccBankABI(Sym.Name);
              Bank && Sym.Size &&
              (Sym.IsFunc || *Bank == AArch64LinuxRoutineABI::KVMForwardSMC) &&
              smcccBankSize(Image, Metadata, PatchWords, Sym.Addr, Sym.Size,
                            *Bank, Sym.Name.ends_with("_hvc")) == Sym.Size)
            ABI = Bank;
          if (!ABI && Sym.Size == 4 && Sym.Name.ends_with("_invalid") &&
              Vectors.reaches(Image, Metadata, Sym.Name, Sym.Addr))
            ABI = AArch64LinuxRoutineABI::MachineContinuation;
          if (!ABI && Sym.IsFunc && Sym.Size &&
              Sym.Name == "secondary_holding_pen" &&
              holdingPenSize(Image, Metadata, nullptr, HoldingPenRelease,
                             PatchWords, Sym.Addr, Sym.Size) == Sym.Size)
            ABI = AArch64LinuxRoutineABI::MachineContinuation;
          if (!ABI && bootBlockName(Sym.Name) &&
              hasBootBlock(Image, Metadata, Header, Sym.Name, Sym.Addr,
                           Sym.Size))
            ABI = bootBlockABI(Sym.Name);
          if (!ABI && (Sym.Name == "__efistub_efi_enter_kernel" ||
                       Sym.Name == "efi_enter_kernel")) {
            ABI =
                efiHandoffABI(Image, Metadata, PatchWords, Sym.Addr, Sym.Size);
            if (ABI)
              Handoff = Sym.Addr;
          }
          if (ABI && Sym.IsFunc)
            userAccessSize(Image, Metadata, Sym.Addr, Sym.Size, *ABI);
          if (ABI == AArch64LinuxRoutineABI::BootModeInit && Sym.IsFunc &&
              Sym.Name == "init_kernel_el")
            if (auto Boot =
                    bootModeEntry(Image, Metadata, nullptr, Sym.Addr, Sym.Size))
              ABI = Boot->ABI;
          if (ABI && (Sym.IsFunc || aarch64LinuxHasPhysicalEntry(*ABI)) &&
              registerRoutine(Sym.Name, Sym.Addr, Sym.Size, *ABI) && Sym.Size) {
            Sym.IsFunc = true;
            rememberCallFrame(Sym, *ABI);
          }
        }
      publishPoly1305Assembly(Image, Metadata, Poly1305);
      if (Handoff != InvalidVA && !EFI.empty())
        publishEFICallbacks(Image, Metadata, PatchWords, Handoff, EFI);
      if (HostHVC && HostVector && HostHVC->Addr < HostVector->Addr &&
          HostHVC->Size <= HostVector->Addr - HostHVC->Addr &&
          splitHostHVCEnd(Image, Metadata, {}, HostHVC->Addr, HostVector->Addr,
                          Image.Base) == HostHVC->Addr + HostHVC->Size &&
          hostHVCDispatch(Image, Metadata, HostHVC->Addr,
                          HostHVC->Addr + HostHVC->Size, Image.Base))
        Metadata.RoutineABIs.emplace(
            HostHVC->Addr, AArch64LinuxRoutineABI::MachineContinuation);
      if (HostExit && HostEnter &&
          hasHostRestore(Image, Metadata, PatchWords, nullptr, HostExit->Addr,
                         HostExit->Size, HostEnter->Addr, HostEnter->Size)) {
        Metadata.RoutineABIs.emplace(HostExit->Addr,
                                     AArch64LinuxRoutineABI::KVMHostExit);
        Metadata.RoutineABIs.emplace(HostEnter->Addr,
                                     AArch64LinuxRoutineABI::KVMHostEnter);
        if (HostPanic && HostPanic->Size &&
            HostPanic->Addr == HostEnter->Addr + HostEnter->Size &&
            hostPanicSize(Image, Metadata, HostEnter->Addr, HostPanic->Addr,
                          HostPanic->Size) == HostPanic->Size)
          Metadata.RoutineABIs.emplace(HostPanic->Addr,
                                       AArch64LinuxRoutineABI::KVMHostPanic);
      }
      // Preserve the declared size of __guest_enter. __guest_exit is a
      // separately selectable global inner label, not a new C call.
      for (const auto &[Owner, Restore, Panic, Exit, Site, AfterISB] : Guests) {
        if (!Owner || !Exit || Owner->Addr >= Exit->Addr ||
            Owner->Size > InvalidVA - Owner->Addr ||
            Site >= Owner->Addr + Owner->Size || Site > InvalidVA - 4 ||
            AfterISB != Site + 4)
          continue;
        const va_t Limit =
            Owner->Addr + kernelTextSize(Metadata, Owner->Addr, Owner->Size);
        auto Window = guestExitWindow(Image, Metadata, Exit->Addr, Site, Limit);
        if (!Window)
          continue;
        Exit->Size = Window->End - Exit->Addr;
        Exit->IsFunc = true;
        if (Panic && guestFramePanic(Image, Metadata, Owner->Addr,
                                     Restore ? Restore->Addr : InvalidVA,
                                     Panic->Addr, Exit->Addr, Window->End)) {
          Window->Owner = Owner->Addr;
          Window->Panic = Panic->Addr;
          Panic->Size = Exit->Addr - Panic->Addr;
          Panic->IsFunc = true;
          if (Restore) {
            Window->Restore = Restore->Addr;
            Restore->Size = Panic->Addr - Restore->Addr;
            Restore->IsFunc = true;
            Metadata.RoutineABIs.emplace(
                Restore->Addr, AArch64LinuxRoutineABI::MachineContinuation);
          }
        }
        Metadata.GuestExitWindows.push_back(*Window);
      }
      const auto Split = interval(SplitStart, SplitEnd);
      for (const auto &[Name, Fragment] : ColdParts)
        if (Fragment.Part && Fragment.Owner)
          considerColdPart(*Fragment.Part, *Fragment.Owner,
                           linearColdExit(Image, *Fragment.Part));
      recordColdFrames(Image, Metadata, Split, Image.KnownCodeRanges, nullptr,
                       RoundTrips);
      publishUserReturnWork(PatchWords);
      publishELFCFIJumpSlots(
          Image, Metadata, readCFIJumpSlots(Image, Metadata, CFIStart, CFIEnd));
      NVHE.publishNVHE(Image, Metadata, nullptr);
      const auto [First, Last] = interval(IdmapStart, IdmapEnd);
      linux_arm64::publishHypInit(Image, Metadata, nullptr, PatchWords, First,
                                  Last);
    }
  } else if (Symbols) {
    if (Symbols->RelativeBaseField)
      Metadata.KallsymsRelativeBase = Image.Base + *Symbols->RelativeBaseField;
    Metadata.HypPhysvirtOffset = Symbols->HypPhysvirtOffset;
    Metadata.HypAlias = Symbols->HypAlias;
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
    Vectors.Slide = Image.Base - Symbols->LinkText;
    EL1.Slide = Vectors.Slide;
    auto [InitStart, InitEnd] = Symbols->InitData;
    if (InitEnd && InitEnd - Image.Base < ImageSize &&
        fileBytes(Image, InitStart, InitEnd - InitStart)) {
      Metadata.LinkerAddresses.try_emplace(InitStart, Link{"__initdata_begin"});
      Metadata.LinkerAddresses.try_emplace(InitEnd, Link{"__initdata_end"});
    } else {
      InitEnd = 0;
    }
    va_t HypBegin = InvalidVA, HypLimit = 0;
    Bounds HypPerCPU;
    for (const auto &[Page, Name] : Symbols->LinkerAddresses) {
      if (Name == "__kvm_nvhe___per_cpu_start")
        HypPerCPU.Begin =
            HypPerCPU.Begin || Page <= Image.Base ? InvalidVA : Page;
      else if (Name == "__kvm_nvhe___per_cpu_end")
        HypPerCPU.End = HypPerCPU.End || Page <= Image.Base ? InvalidVA : Page;
      if (Name == "__hyp_text_start")
        HypBegin = Page;
      else if (Name == "__hyp_text_end")
        HypLimit = Page;
      // These describe nVHE's link layout, not a separately addressable
      // page. The section start can alias its first function.
      else if (Name == "__kvm_nvhe___hyp_section_.hyp.text" ||
               Name == "__hyp_reloc_begin" || Name == "__hyp_reloc_end")
        continue;
      Vectors.record(Name, Page);
      EL1.record(Name, Page);
      if (linux_arm64::isExportBoundary(Name)) {
        auto [It, Inserted] = Metadata.ExportBoundaries.emplace(Name, Page);
        if (!Inserted && It->second != Page)
          It->second = InvalidVA;
      } else
        recordAddress(Page, Name, ImageSize);
    }
    // nVHE adds TPIDR_EL2 to the linked address of each per-CPU member.
    // Only a complete template and both validated bounds prove this anchor.
    const auto HypAnchor = Metadata.LinkerAddresses.find(HypPerCPU.Begin);
    if (HypAnchor == Metadata.LinkerAddresses.end() ||
        HypAnchor->second.Name != "__kvm_nvhe___per_cpu_start" ||
        HypPerCPU.Begin >= HypPerCPU.End || HypPerCPU.End == InvalidVA ||
        !Metadata.LinkerAddresses.contains(HypPerCPU.End) ||
        !fileBytes(Image, HypPerCPU.Begin, HypPerCPU.End - HypPerCPU.Begin))
      HypPerCPU = {};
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
    if (!Symbols->KVMHostTable && Metadata.Android13HostSetup)
      readAnonymousHostCalls(Image, *Symbols, HypBegin, HypLimit, Metadata);
    Metadata.NopCallback = Symbols->NopCallback;
    Metadata.PhysvirtCallback = Symbols->PhysvirtCallback;
    Metadata.HypVAUpdateCallback = Symbols->MaskCallback;
    const auto &PatchWords = Metadata.AlternativeSites;
    PatchRanges InlineSites;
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
                       Metadata, Rejected, &InlineSites, &Excluded, Symbols);
    }
    if (!Rejected.empty())
      mergePatchRanges(Rejected);
    readExceptionTables(
        Image, Metadata, Symbols->ExceptionTable,
        {Symbols->KVMExStart.value_or(0), Symbols->KVMExEnd.value_or(0)});
    Metadata.FixupText = Symbols->FixupText;
    if (Symbols->BugTable && Symbols->BugTableEnd)
      readBugTable(Image, *Symbols->BugTable, *Symbols->BugTableEnd, Metadata,
                   false, Symbols->LinkText);
    else if (Symbols->TextOnly)
      readTextOnlyBugTable(Image, ImageBytes, Metadata);
    if (Symbols->JumpTable && Symbols->JumpTableEnd)
      readJumpTable(Image, *Symbols->JumpTable, *Symbols->JumpTableEnd,
                    Metadata, &Excluded);
    // kallsyms splits the outer function at each inner label. Recover the
    // spans before publishing symbols so every entry remains selectable.
    FlatGuest Guests[2];
    for (const auto &Routine : Symbols->Routines) {
      if (Routine.Name == "__bad_stack" || Routine.Name == "ret_to_user" ||
          Routine.Name == "ret_to_kernel")
        EL1.record(Routine.Name, Routine.Entry);
      else if (Routine.Name == "enter_vhe")
        Vectors.record(Routine.Name, Routine.Entry);
      const auto Name = nvheSymbolName(Routine.Name);
      auto &Guest =
          Guests[llvm::StringRef(Routine.Name).starts_with("__kvm_nvhe_")];
      if (Name == "__guest_enter")
        Guest.Owner = &Routine;
      else if (Name == "__guest_exit_restore_elr_and_panic")
        Guest.Restore = &Routine;
      else if (Name == "__guest_exit_panic") {
        Guest.Panic = &Routine;
        Vectors.record(Routine.Name, Routine.Entry);
      } else if (Name == "__guest_exit")
        Guest.Exit = &Routine;
    }
    if (Symbols->KVMExStart && Symbols->KVMExEnd) {
      for (auto &Guest : Guests) {
        const auto *Exit = Guest.Exit;
        if (!Exit || !Exit->Size || Exit->Entry > InvalidVA - 4 ||
            Exit->Size > InvalidVA - 4 - Exit->Entry ||
            kernelTextSize(Metadata, Exit->Entry, Exit->Size) != Exit->Size)
          continue;
        const va_t Site = Exit->Entry + Exit->Size;
        const auto First =
            Symbols->textSymbolAtOrBefore(Site, /*LocalLabel=*/true);
        const auto Last =
            Symbols->textSymbolAtOrBefore(Site + 4, /*LocalLabel=*/true);
        const auto sameContext = [&](llvm::StringRef Name) {
          return Name.starts_with("__kvm_nvhe_") ==
                 llvm::StringRef(Exit->Name).starts_with("__kvm_nvhe_");
        };
        if (!First || First->Size != 4 || !sameContext(First->Name) ||
            nvheSymbolName(First->Name) != "abort_guest_exit_start" || !Last ||
            !sameContext(Last->Name) ||
            nvheSymbolName(Last->Name) != "abort_guest_exit_end" ||
            Last->Size > InvalidVA - Last->Addr)
          continue;
        const auto Limit =
            Last->Addr + kernelTextSize(Metadata, Last->Addr, Last->Size);
        auto Window =
            guestExitWindow(Image, Metadata, Exit->Entry, Site, Limit);
        if (!Window)
          continue;
        Guest.End = Window->End;
        Guest.Site = Site;
        const auto *Owner = Guest.Owner, *Restore = Guest.Restore,
                   *Panic = Guest.Panic;
        const auto *Next = Restore ? Restore : Panic;
        Guest.Complete =
            Owner && Panic && Owner->Size == Next->Entry - Owner->Entry &&
            (!Restore || Restore->Size == Panic->Entry - Restore->Entry) &&
            Panic->Size == Exit->Entry - Panic->Entry &&
            guestFramePanic(Image, Metadata, Owner->Entry,
                            Restore ? Restore->Entry : InvalidVA, Panic->Entry,
                            Exit->Entry, Window->End);
        if (Guest.Complete) {
          Window->Owner = Owner->Entry;
          Window->Panic = Panic->Entry;
          Window->Restore = Restore ? Restore->Entry : InvalidVA;
        }
        Metadata.GuestExitWindows.push_back(*Window);
      }
    }
    EL1.indexDispatch(Image, Metadata);
    const auto VHE = Vectors.handlers(Image, Metadata, PatchWords, false);
    const auto NVHE = Vectors.handlers(Image, Metadata, PatchWords, true);
    Frames = readKernelFrames(Image, *Symbols);
    struct AssemblyOwner {
      va_t Start = 0, End = 0;
      bool inner(va_t At) const { return Start < At && At < End; }
    } Boot, Host;
    va_t HostPanic = InvalidVA;
    va_t OwnedGuestTrap = InvalidVA;
    va_t TransferTable = InvalidVA;
    llvm::SmallDenseSet<va_t, 16> NoReturn;
    const auto TransferLabel = [&](va_t Entry) {
      return Entry > TransferTable &&
             Entry - TransferTable < HypVectorTables::Bytes;
    };
    for (const auto &Routine : Symbols->Routines) {
      // Routines are in kallsyms address order. Only unique local labels
      // within a previously validated owner lose their independent ABI.
      if (Boot.inner(Routine.Entry) || TransferLabel(Routine.Entry))
        continue;
      if (!Routine.ABI && Routine.Name.starts_with("poly1305_")) {
        Poly1305.push_back(Routine);
        continue;
      }
      uint64_t Size = kernelTextSize(Metadata, Routine.Entry, Routine.Size);
      auto Signature = Routine.ABI;
      const bool OwnsGuestTrap =
          Routine.Entry == VHE.Sync && Routine.Name == "el1_sync" &&
          localLabelEnd(*Symbols, Routine.Entry + Size, "wa_epilogue") ==
              VHE.Trap &&
          localLabelEnd(*Symbols, VHE.Trap, "el1_trap") == VHE.IRQ;
      if (OwnsGuestTrap)
        Size = VHE.IRQ - VHE.Sync;
      if (Routine.Entry == OwnedGuestTrap && Routine.Name == "el1_trap")
        continue;
      if (Routine.Name == "__swpan_entry_el1" && Size == 5 * 4)
        if (const auto Shared = sharedPANSize(Image, Metadata, PatchWords,
                                              Routine.Entry, Symbols))
          Size = Shared;
      if (Routine.Name == "ret_to_kernel" || el1HandlerSlot(Routine.Name)) {
        if (!EL1.isFrame(Image, Metadata, PatchWords, Routine.Name,
                         Routine.Entry, Size, Symbols))
          continue;
        Signature = AArch64LinuxRoutineABI::ExceptionFrame;
      } else if (isStubContinuation(Routine.Name)) {
        if (!Vectors.stubContinuation(Image, Metadata, PatchWords, Routine.Name,
                                      Routine.Entry, Size))
          continue;
        Signature = AArch64LinuxRoutineABI::MachineContinuation;
      } else if (isEL2VectorTable(Routine.Name)) {
        Size = Vectors.extent(Image, Metadata, PatchWords, Routine.Name,
                              Routine.Entry, Size, Symbols);
        if (!Size)
          continue;
        if (Routine.Name == "trans_pgd_stub_vectors")
          TransferTable = Routine.Entry;
        Signature = AArch64LinuxRoutineABI::ExceptionVectors;
      } else if (isEL1VectorTable(Routine.Name) ||
                 Routine.Name == "tramp_exit") {
        Size = EL1.extent(Image, Metadata, PatchWords, Routine.Name,
                          Routine.Entry, Size);
        if (!Size)
          continue;
        Signature = Routine.Name == "tramp_exit"
                        ? AArch64LinuxRoutineABI::ExceptionTrampoline
                        : AArch64LinuxRoutineABI::ExceptionVectors;
      }
      if (Signature == AArch64LinuxRoutineABI::MachineContinuation)
        if (const auto Frame =
                vectorFrameSize(Image, Metadata, PatchWords, Routine.Name,
                                Routine.Entry, Size, Symbols, nullptr)) {
          Size = Frame;
          Signature = AArch64LinuxRoutineABI::ExceptionFrame;
        }
      if (auto Bank = smcccBankABI(Routine.Name); !Signature && Bank) {
        Size = smcccBankSize(Image, Metadata, PatchWords, Routine.Entry, Size,
                             *Bank, Routine.Name.ends_with("_hvc"));
        if (!Size)
          continue;
        Signature = Bank;
      }
      if (!Signature && Routine.Name == "secondary_holding_pen") {
        Size =
            holdingPenSize(Image, Metadata, Symbols, Symbols->HoldingPenRelease,
                           PatchWords, Routine.Entry, Size);
        if (!Size)
          continue;
        Signature = AArch64LinuxRoutineABI::MachineContinuation;
      }
      if (!Signature && bootBlockName(Routine.Name)) {
        if (!hasBootBlock(Image, Metadata,
                          ImageBytes.size() >= 64 ? ImageBytes.data() : nullptr,
                          Routine.Name, Routine.Entry, Size))
          continue;
        Signature = bootBlockABI(Routine.Name);
      }
      if (Signature) {
        Size = flatAssemblySize(Image, *Symbols, Metadata, Routine, Size,
                                PatchWords, Frames);
        Size = userAccessSize(Image, Metadata, Routine.Entry, Size, *Signature,
                              PatchWords);
      }
      if (Signature == AArch64LinuxRoutineABI::MachineContinuation &&
          Symbols->KVMExStart && Symbols->KVMExEnd &&
          *Symbols->KVMExStart < *Symbols->KVMExEnd &&
          Routine.Entry < *Symbols->KVMExStart && Routine.Entry % 4 == 0 &&
          Size > 4 && Routine.Size == *Symbols->KVMExStart - Routine.Entry &&
          localLabelEnd(*Symbols, Routine.Entry, Routine.Name) ==
              Symbols->KVMExStart) {
        // The last named vector parks in B . before the unnamed hyp text.
        // Its kallsyms gap is not part of the vector.
        const auto *Code = fileBytes(Image, Routine.Entry, 4, true);
        if (Code && readLE<uint32_t>(Code) == branch::A64Branch.Match &&
            !llvm::any_of(Metadata.Alternatives, [&](const auto &Alt) {
              return Routine.Entry - Alt.Site < Alt.Size;
            })) {
          if (publishUnnamedHost(Image, Metadata, Routine.Entry,
                                 Symbols->LinkText +
                                     (Routine.Entry - Image.Base),
                                 Size, PatchWords)) {
            // The first replacement caps the vector, not all nVHE text.
            readUnnamedPSCIRelay(Image, Metadata, PatchWords, Routine.Entry,
                                 *Symbols->KVMExStart);
            const auto First = Metadata.GuestExitWindows.size();
            publishUnnamedGuest(Image, Metadata, *Symbols, Guests[0], Vectors,
                                PatchWords, Routine.Entry,
                                *Symbols->KVMExStart);
            for (const auto &Window :
                 llvm::ArrayRef(Metadata.GuestExitWindows).drop_front(First))
              publishGuestStateCopies(Image, Metadata, *Symbols, Release,
                                      Rejected, Guests[0].End, Window.End,
                                      *Symbols->KVMExStart);
            publishUnnamedTranslations(Image, Metadata, Routine.Entry,
                                       *Symbols->KVMExStart);
          }
          Size = 4;
        }
      } else if (!Signature &&
                 linux_arm64::isFirmwareEntryCandidate(Routine.Name)) {
        Signature = linux_arm64::firmwareEntryABI(
            Image, Metadata, PatchWords, Routine.Name, Routine.Entry, Size);
        if (!Signature)
          continue;
      } else if (Routine.Name == "dummy_tramp") {
        Size = dummyTrampolineSize(Image, Metadata, PatchWords, Routine.Entry,
                                   Size);
        if (!Size)
          continue;
        Signature = AArch64LinuxRoutineABI::MachineContinuation;
      } else if (Routine.Name == "__hyp_idmap_text_start") {
        if (HypBegin != InvalidVA)
          linux_arm64::publishHypInit(Image, Metadata, Symbols, PatchWords,
                                      Routine.Entry, HypBegin);
        publishUnnamedSwitchPGD(Image, Metadata, *Symbols, PatchWords,
                                Routine.Entry, Routine.Size);
        continue;
      } else if (linux_arm64::isKPTIEntry(Routine.Name)) {
        const auto Match = kptiEntry(Image, Metadata, Symbols, Routine.Name,
                                     Routine.Entry, Size);
        if (!Match)
          continue;
        Size = Match->Size;
        Signature = Match->ABI;
      } else if (Routine.Name == "__kvm_nvhe___pkvm_init_switch_pgd") {
        const auto Match =
            switchPGDEntry(Image, Metadata, PatchWords, Routine.Entry, Size);
        if (!Match)
          continue;
        Size = Match->Size;
        Signature = Match->ABI;
      } else if (Routine.Name == "init_kernel_el") {
        if (const auto Match =
                bootModeEntry(Image, Metadata, Symbols, Routine.Entry, Size)) {
          Size = Match->Size;
          Signature = Match->ABI;
          Boot = {Routine.Entry, Routine.Entry + Size};
        }
      } else if (Routine.Name == "__kvm_nvhe___host_exit") {
        const auto Enter = llvm::find_if(Symbols->Routines, [](const auto &R) {
          return R.Name == "__kvm_nvhe___host_enter";
        });
        if (Enter == Symbols->Routines.end() ||
            !hasHostRestore(Image, Metadata, PatchWords, Symbols, Routine.Entry,
                            Size, Enter->Entry, Enter->Size))
          continue;
        Host = {Routine.Entry, Enter->Entry};
        HostPanic = Enter->Entry + Enter->Size;
        Size = Enter->Entry - Routine.Entry;
        Signature = AArch64LinuxRoutineABI::KVMHostExit;
        Metadata.RoutineABIs.emplace(Enter->Entry,
                                     AArch64LinuxRoutineABI::KVMHostEnter);
      } else if (Routine.Name == "__kvm_nvhe___hyp_do_panic") {
        if (Routine.Entry != HostPanic)
          continue;
        Size = hostPanicSize(Image, Metadata, Host.End, Routine.Entry, Size);
        if (!Size)
          continue;
        Signature = AArch64LinuxRoutineABI::KVMHostPanic;
      }
      const auto &Guest =
          Guests[llvm::StringRef(Routine.Name).starts_with("__kvm_nvhe_")];
      if (Guest.End && (&Routine == Guest.Exit ||
                        (Guest.Complete && &Routine == Guest.Owner)))
        Size = Guest.End - Routine.Entry;
      if (nvheSymbolName(Routine.Name) ==
          "__guest_exit_restore_elr_and_panic") {
        if (&Routine != Guest.Restore || !Guest.Complete)
          continue;
        Signature = AArch64LinuxRoutineABI::MachineContinuation;
      }
      if (Routine.Name.ends_with("_invalid") && Size >= 4 &&
          Vectors.reaches(Image, Metadata, Routine.Name, Routine.Entry)) {
        Size = 4;
        Signature = AArch64LinuxRoutineABI::MachineContinuation;
      } else if (!Signature && isEL2InvalidVector(Routine.Name)) {
        continue;
      }
      if (registerRoutine(Routine.Name, Routine.Entry, Size, Signature)) {
        if (Signature ? aarch64LinuxNoReturnRoutine(*Signature)
                      : libc::isLinuxKernelNoReturnName(Routine.Name))
          NoReturn.insert(Routine.Entry);
        // The linker can place unnamed trap stubs after its CFI dispatcher.
        // kallsyms proves the entry and ABI, not that it owns this gap.
        // Leave the extent to unwind, inline storage or CFG discovery.
        if (Signature && (*Signature == AArch64LinuxRoutineABI::CFICheck ||
                          signatureOnly(*Signature)))
          Size = 0;
        const auto &Sym =
            Image.addSymbol(Routine.Name, Routine.Entry, Size, true);
        if (Signature)
          rememberCallFrame(Sym, *Signature);
        if (OwnsGuestTrap)
          OwnedGuestTrap = VHE.Trap;
      }
    }
    publishPoly1305Assembly(Image, Metadata, Poly1305);
    NVHE.publishNVHE(Image, Metadata, Symbols);
    publishUserReturnWork(PatchWords);
    publishEFIHandoff(Image, Metadata, *Symbols, PatchWords);
    llvm::DenseMap<va_t, size_t> Existing;
    llvm::SmallVector<std::pair<size_t, size_t>, 4> Aliases;
    for (size_t I = 0; I < Image.Symbols.size(); ++I) {
      const auto &Sym = Image.Symbols[I];
      if (!Sym.IsFunc)
        continue;
      const auto [It, Inserted] = Existing.try_emplace(Sym.Addr, I);
      if (!Inserted && Image.Symbols[It->second].Size == Sym.Size)
        Aliases.emplace_back(I, It->second);
    }
    AlternativeSymbols.Begin = Image.Symbols.size();
    publishAlternativeEntries(Image, *Symbols, Metadata, Existing, Aliases);
    AlternativeSymbols.End = Image.Symbols.size();
    for (const auto &Part : Symbols->ColdParts)
      if (const auto Exit = linearColdExit(Image, Part))
        if (const auto Owner = Symbols->textSymbolAtOrBefore(*Exit);
            Owner && Owner->Name == llvm::StringRef(Part.Name).drop_back(5))
          considerColdPart(Part, *Owner, Exit);
    recordColdFrames(Image, Metadata, Symbols->SplitText, Frames, Symbols,
                     RoundTrips);
    const auto [CFIStart, CFIEnd] = Symbols->CFIJumpTable;
    const auto CFI = readCFIJumpSlots(Image, Metadata, CFIStart, CFIEnd);
    auto Frame = Frames.begin();
    auto Storage = Metadata.ReplacementRanges.begin();
    auto Jump = Metadata.JumpLabels.begin();
    auto HypCode = readHypText(Image, *Symbols, Metadata, HypBegin, HypLimit);
    const auto TypeWords =
        recordFrameTypes(Image, *Symbols, Metadata, PatchWords, Frames);
    auto TextNames = std::make_shared<linux_arm64::KernelTextNames>(*Symbols);
    const auto [BTFBegin, BTFEnd] = Symbols->BTF;
    const bool PackedBTF = hasPackedBTF(Image, *Symbols);
    // Both indexes and the validated symbol groups are in address order.
    // A range that ends at a label no longer contains it.
    auto NextLinker = Metadata.LinkerAddresses.begin();
    const auto LastLinker = Metadata.LinkerAddresses.end();
    Symbols->forEachAddress([&](va_t Begin, va_t End,
                                linux_arm64::KernelAddressKind Kind,
                                llvm::ArrayRef<uint8_t> Group) {
      const bool Local = Kind == linux_arm64::KernelAddressKind::LocalText;
      if (Local || Kind == linux_arm64::KernelAddressKind::Text) {
        if (Local &&
            (Boot.inner(Begin) || Host.inner(Begin) || TransferLabel(Begin)))
          return;
        if (Boot.End && Begin == Boot.Start)
          End = Boot.End;
        if (Host.End && Begin == Host.Start)
          End = Host.End;
        for (const auto &Guest : Guests)
          if (Guest.End && (Begin == Guest.Exit->Entry ||
                            (Guest.Complete && Begin == Guest.Owner->Entry)))
            End = Guest.End;
        if (Local &&
            llvm::any_of(Metadata.GuestExitWindows, [&](const auto &Window) {
              return Begin == Window.Start || Begin == Window.Start + 4;
            }))
          return;
        // Merge the ordered streams. Even a discovered function cannot
        // extend a literal signature into separately stored replacements.
        while (Storage != Metadata.ReplacementRanges.end() &&
               Storage->second <= Begin)
          ++Storage;
        va_t Bound = Storage == Metadata.ReplacementRanges.end()
                         ? InvalidVA
                         : Storage->first;
        const auto *Code = fileBytes(Image, Begin, 4, true);
        if (Begin % 4 == 0 && Begin < Bound && Code) {
          // When the separately linked .hyp.text starts with a type already
          // witnessed between two unwind frames, its first word is data.
          if (Begin == HypCode.Start && End - Begin == 4 &&
              TypeWords.contains(readLE<uint32_t>(Code)) &&
              !hasPatch(PatchWords, Begin, End)) {
            HypCode.Typed = true;
            Image.DataInCode.insert(Begin);
          }
          while (Frame != Frames.end() && Frame->first < Begin)
            ++Frame;
          // A section boundary may be an alias of its first routine.
          // Require an independent text name and proof of a callable start.
          // An unwind record can prove the size; a CFI slot alone cannot.
          while (NextLinker != LastLinker && NextLinker->first < Begin)
            ++NextLinker;
          const bool Linker = Begin != Image.Base && NextLinker != LastLinker &&
                              NextLinker->first == Begin;
          const bool HasFrame = Frame != Frames.end() &&
                                Frame->first == Begin &&
                                Frame->second <= std::min(Bound, End) &&
                                !Image.isFunctionContinuationAt(Begin);
          const bool CFITarget =
              !HasFrame && CFI.Targets.contains(Begin) &&
              !Image.DataInCode.contains(Begin) &&
              (Frame == Frames.begin() || std::prev(Frame)->second <= Begin) &&
              !Image.isFunctionContinuationAt(Begin);
          if (Linker && !HasFrame && !CFITarget)
            return;
          if (CFI.contains(Begin) && End - Begin >= CFI.Width) {
            Bound = Begin + CFI.Width;
            if (auto Name = Symbols->entryName(Group); !Name.empty()) {
              CFI.bindCallback(Image, Metadata, Begin, Name);
              Image.Symbols.push_back(
                  {std::move(Name), Begin, CFI.Width, true});
            }
          } else if (HasFrame) {
            if (auto Name = Symbols->entryName(Group); !Name.empty()) {
              if (End - Frame->second >= 8 && !TypeWords.empty())
                publishTypedFrames(Image, *Symbols, Metadata, PatchWords,
                                   TypeWords, Frame, Frames.end(), End);
              Bound = Frame->second;
              if (const auto It = Existing.find(Begin); It != Existing.end())
                Image.Symbols[It->second].Size = Bound - Begin;
              else
                Image.Symbols.push_back(
                    {std::move(Name), Begin, Bound - Begin, true});
            } else if (Linker)
              return;
          } else if (Begin < End) {
            while (Jump != Metadata.JumpLabels.end() && Jump->Site < Begin)
              ++Jump;
            const va_t Limit = std::min(Bound, End);
            auto Exit = Jump == Metadata.JumpLabels.end()
                            ? std::nullopt
                            : staticKeyExit(Image, *Jump, Begin, Limit);
            if (Exit && hasPatch(PatchWords, Begin, *Exit))
              Exit.reset();
            const auto It = Existing.find(Begin);
            Symbol *Owner =
                It == Existing.end() ? nullptr : &Image.Symbols[It->second];
            const auto First = readLE<uint32_t>(Code);
            if (Owner ? Owner->Name == "__kvm_nvhe___host_hvc"
                      : First == 0xa94007e0 && Symbols->entryName(Group) ==
                                                   "__kvm_nvhe___host_hvc")
              Exit = splitHostHVCEnd(Image, Metadata, PatchWords, Begin, Limit,
                                     Symbols->LinkText);
            const auto typeSuffix = [&](bool NVHE) {
              return Limit == End &&
                     kernelTypeWord(Image, *Symbols, Metadata, TypeWords,
                                    PatchWords, HypCode, NVHE,
                                    Frame != Frames.end() &&
                                        Frame->first == End,
                                    Begin, End);
            };
            const bool Hyp = HypBegin <= Begin && Limit <= HypLimit;
            const bool NoFrame =
                (Frame == Frames.end() || Frame->first >= Limit) &&
                (Frame == Frames.begin() || std::prev(Frame)->second <= Begin);
            // A run of replacements after a terminal instruction must
            // account for the entire suffix to establish a new owner.
            // Where a signature already proves the entry, it suffices
            // to prove that owner's own inline run, not the bytes after it.
            const bool Inline =
                Limit < End && (!Owner || !Owner->Size) && NoFrame && !Hyp &&
                !Exit && Storage->second <= End &&
                (Owner || Storage->second == End) &&
                !Image.DataInCode.contains(Begin) &&
                !Image.isFunctionContinuationAt(Begin) &&
                !hasPatch(Rejected, Begin, Storage->second) &&
                !hasPatch(PatchWords, Limit, Storage->second) &&
                hasInlineEnd(
                    Image, Metadata, NoReturn, Begin, Limit, First,
                    InlineSites[Storage - Metadata.ReplacementRanges.begin()],
                    CFITarget && !Owner);
            if (Inline && Owner) {
              const auto ABI = Metadata.RoutineABIs.find(Begin);
              if (ABI != Metadata.RoutineABIs.end() &&
                  signatureOnly(ABI->second) &&
                  Owner->Name == Symbols->entryName(Group))
                Owner->Size = Limit - Begin;
            }
            if (!Owner) {
              const bool Branch = branch::A64Branch.matches(First) &&
                                  branch::a64BranchDisplacement(First) > 0;
              if (Local && !Hyp && NoFrame && !Exit && Limit == End &&
                  End - Begin == 4 && !(First >> 16) &&
                  !TypeWords.contains(First) &&
                  flatExclusiveWord(Image, *Symbols, Metadata, PatchWords,
                                    Begin)) {
                if (auto Name = Symbols->entryName(Group); !Name.empty()) {
                  Image.addSymbol(Name, Begin, 4);
                  Image.DataInCode.insert(Begin);
                  Metadata.EmbeddedData.emplace_back(Begin, 4);
                  return;
                }
              }
              std::optional<va_t> Closed;
              const auto hypSuffix = [&] { return typeSuffix(true); };
              const bool Mapped =
                  !Local && !Metadata.EmbeddedTextStarts.empty() &&
                  Begin - Metadata.EmbeddedTextStarts.back() == 4;
              if ((Mapped || (Local && !TypeWords.empty())) && !Hyp && !Exit &&
                  NoFrame && Limit == End)
                Closed = piEntryEnd(Image, *Symbols, Metadata, TypeWords,
                                    PatchWords, Group, Begin, End, Mapped);
              const bool PI = Closed.has_value();
              if (Hyp && !Exit && !Branch && NoFrame)
                Closed = hypEntryEnd(Image, Metadata, PatchWords, HypCode,
                                     Local, Begin, Limit, hypSuffix);
              if (!Closed && !Exit && !Branch && (Hyp || !Local) &&
                  !isFunctionEntryMarkerWordAArch64(First) &&
                  First != aarch64::kBTI_JC && NoFrame)
                Closed = closedReturnEnd(Image, Metadata, PatchWords, Begin,
                                         Limit, Hyp, hypSuffix);
              // A switch default can branch to the apparent type prefix.
              // Its reachability belongs to the CFG's guard proof. Retain
              // the independently callable entry without claiming either
              // a data word or an end at that target.
              const bool GuardedEntry =
                  !Exit && !Closed && !Branch && Hyp && HypCode.Typed &&
                  NoFrame && Limit == End && End - Begin >= 8 &&
                  HypCode.contains(Begin) && HypCode.contains(End) &&
                  (HypCode.at(End - 4) & (HypText::Branch | HypText::Entry)) ==
                      HypText::Branch &&
                  (First == aarch64::kBTI_C ||
                   (HypCode.at(Begin) & HypText::Entry)) &&
                  !Image.DataInCode.contains(Begin);
              if (Inline)
                Closed = Limit;
              // The next label may instead be an internal loop; keep
              // normal CFG discovery instead of cutting the loop off.
              const bool Forwarded = !Hyp && !Exit && !Closed && CFITarget;
              if ((Exit || Branch || Closed || Forwarded || GuardedEntry) &&
                  !Image.isFunctionContinuationAt(Begin)) {
                auto Name = Symbols->entryName(
                    Group, Closed && !Hyp && !PI && !CFITarget && !Inline);
                const bool NVHE =
                    llvm::StringRef(Name).starts_with("__kvm_nvhe_");
                if (!Name.empty() &&
                    (Exit ||
                     ((Closed || Forwarded || GuardedEntry) && NVHE == Hyp) ||
                     (Branch && NVHE &&
                      nvheBranchEntry(Metadata, Begin, Limit) &&
                      fileBytes(Image, Begin, Limit - Begin, true)))) {
                  if (Closed) {
                    Bound = *Closed;
                    if (Bound + 4 == Limit &&
                        readLE<uint32_t>(Code + (Bound - Begin)))
                      Image.DataInCode.insert(Bound);
                  }
                  const auto Size = Forwarded || GuardedEntry
                                        ? 0
                                        : Closed.value_or(Limit) - Begin;
                  Image.Symbols.push_back({std::move(Name), Begin, Size, true});
                  Owner = &Image.Symbols.back();
                }
              }
            }
            if (Owner && Owner->Size == Limit - Begin) {
              if (Exit) {
                Bound = *Exit;
                Owner->Size = Bound - Begin;
                if (Owner->Name == "__kvm_nvhe___host_hvc" &&
                    hostHVCDispatch(Image, Metadata, Begin, Bound,
                                    Symbols->LinkText))
                  Metadata.RoutineABIs.emplace(
                      Begin, AArch64LinuxRoutineABI::MachineContinuation);
              } else if (typeSuffix(llvm::StringRef(Owner->Name)
                                        .starts_with("__kvm_nvhe_"))) {
                Bound = End - 4;
                Image.DataInCode.insert(Bound);
                Owner->Size = Bound - Begin;
              }
            }
            if (Owner && Limit == End &&
                (!Owner->Size || Owner->Size == End - Begin) &&
                guardedHypEnd(Image, *Symbols, Metadata, HypCode, Frames,
                              TypeWords, *Owner, End)) {
              // Do not make a branch target non-executable. The CFG
              // still has to establish reachability independently.
              Bound = End - 4;
              Owner->Size = Bound - Begin;
            }
          }
          Metadata.EmbeddedTextStarts.push_back(Begin);
          Metadata.LocalTextStarts.push_back(Local);
          TextNames->append(End, Bound, Group);
        }
      } else if (Begin < End && !Image.imageBaseOffset(Begin)) {
        const Segment *Segment = Image.getSegmentFor(Begin);
        if (Segment && Segment->isReadable() && Segment->contains(End - 1)) {
          // A malformed optional type table cannot authenticate its bytes as
          // data in the executable flat mapping.
          if (Begin == BTFBegin && End == BTFEnd && !PackedBTF)
            Metadata.UnauthenticatedBTF = {Begin, End};
          else
            Metadata.EmbeddedData.emplace_back(Begin, End - Begin);
          if (End <= HypPerCPU.End && Begin > HypPerCPU.Begin &&
              Symbols->hasDataPrefix(Group, "__kvm_nvhe_"))
            Metadata.LinkerAddresses.try_emplace(
                Begin, Link{HypAnchor->second.Name, Begin - HypPerCPU.Begin});
          // A named, private PI object is addressable as a displacement
          // from the start of .init.data. Do not anchor arbitrary bytes,
          // mapping symbols, or the next section's first object this way.
          if (End <= InitEnd && Begin > InitStart &&
              Symbols->hasDataPrefix(Group, "__pi_", true))
            Metadata.LinkerAddresses.try_emplace(
                Begin, Link{"__initdata_begin", Begin - InitStart});
        }
      }
    });
    // Only aliases that shared the original extent share a correction.
    // Follow later ALT declarations first; retain independently sized entries.
    for (const auto &[Alias, Primary] : llvm::reverse(Aliases)) {
      const auto Size = Image.Symbols[Primary].Size;
      if (Size && Size < Image.Symbols[Alias].Size)
        Image.Symbols[Alias].Size = Size;
    }
    if (!Metadata.EmbeddedTextStarts.empty())
      Metadata.EmbeddedTextNames = std::move(TextNames);
    if (Symbols->Addresses ==
            linux_arm64::KernelSymbols::Encoding::PCRelative &&
        !Symbols->LinkText && !Relas.empty())
      Metadata.LinkedTextBase =
          compactLinkText(Metadata, Relas, Image.Base, ImageSize);
    if (Symbols->KVMHostTable && Metadata.LinkedTextBase)
      readKVMHostCalls(Image, *Symbols->KVMHostTable, Symbols->KVMHostHandlers,
                       Metadata, Release, Relas);
    if (Symbols->TextOnly && Release.atLeast(6, 1))
      recoverTextOnlyExportTables(Image, Metadata);
  }
  for (const auto &[Index, ABI] : CallFrames) {
    const auto &Sym = Image.Symbols[Index];
    if (ABI == AArch64LinuxRoutineABI::ListAddCheck ||
        ABI == AArch64LinuxRoutineABI::ListDeleteCheck) {
      if (hasListPreserveMostFrame(Image, Sym.Addr, Sym.Size))
        Metadata.PreservedGPRs.emplace_back(Sym.Addr, 0xfe00u); // x9-x15
    } else if (savesAtomicScratch(Image, Sym.Addr, Sym.Size,
                                  ABI ==
                                      AArch64LinuxRoutineABI::AtomicFetch64)) {
      Metadata.PreservedGPRs.emplace_back(Sym.Addr, 1u << 8);
    }
  }
  // The ends of these regions are not objects to read from the following
  // section, and do not imply an entry or remove an established one. An
  // adjacent pair may share an address; prefer the named start at a join.
  llvm::SmallVector<std::pair<va_t, llvm::StringRef>, std::size(LinkedRegions)>
      RegionEnds;
  const auto regionName = [](llvm::StringRef Name, bool Start) {
    if (Name.starts_with("pci_fixups_"))
      return (Start ? "__start_" : "__end_") + Name.str();
    return Name.str() + (Start ? "_start" : "_end");
  };
  for (size_t I = 0; I != Regions.size(); ++I) {
    const auto [Begin, End] = Regions[I];
    const auto Name = LinkedRegions[I];
    // The ARM/Thumb signal return and kuser templates moved from .text
    // to .rodata. They are copied into a process, not called as A64 code.
    const bool Text = Name.ends_with("_text");
    if (!Begin || Begin >= End || End == InvalidVA ||
        (Name != "__per_cpu" && ((Begin | End) % 4)) ||
        !fileBytes(Image, Begin, End - Begin, Text))
      continue;
    if (Name == "__per_cpu" && Image.isELF()) {
      const Section *Sec = Image.getSectionFor(Begin);
      if (!Sec || Sec->Name != ".data..percpu" || Sec->VA != Begin ||
          Sec->Size != End - Begin)
        continue;
    }
    Metadata.LinkerAddresses.try_emplace(Begin, Link{regionName(Name, true)});
    RegionEnds.emplace_back(End, Name);
  }
  for (const auto &[End, Name] : RegionEnds)
    Metadata.LinkerAddresses.try_emplace(End, Link{regionName(Name, false)});
  // Use the displayed declared name at a shared entry. Some kernel builds
  // put the void icache wrapper and the error-returning entry at the same VA.
  Metadata.Android12 = Release.Android12;
  for (auto &[Entry, ABI] : Metadata.RoutineABIs)
    if (const auto Chosen =
            linux_arm64::routineABI(Image.statedFunctionNameAt(Entry));
        Chosen && knownABI(*Chosen) && !hasVectorABIVariants(*Chosen) &&
        (*Chosen != AArch64LinuxRoutineABI::BootModeInit ||
         !aarch64LinuxBootModeRoutine(ABI)) &&
        (*Chosen != AArch64LinuxRoutineABI::MachineContinuation ||
         ABI != AArch64LinuxRoutineABI::ExceptionFrame) &&
        (*Chosen != AArch64LinuxRoutineABI::UserReturnWork || *Chosen == ABI))
      ABI = Release.signature(*Chosen);
  // Foreign transfer and exception targets need not appear in this
  // function's CFG. A root strictly inside the template prevents replay
  // as one tied expression, even when the unpatched bytes are straight-line.
  const auto RejectPartial = [&](auto &Sites, auto Site) {
    if (Sites.empty())
      return;
    llvm::SmallDenseSet<va_t, 4> Split;
    const auto RejectInterior = [&](va_t PC) {
      if (PC <= Site(Sites.front()) || PC >= Site(Sites.back()) + 20)
        return;
      auto It =
          llvm::lower_bound(Sites, PC, [&](const auto &Entry, va_t Address) {
            return Site(Entry) < Address;
          });
      const auto Start = Site(*std::prev(It));
      if (PC - Start < 20)
        Split.insert(Start);
    };
    for (const auto &Jump : Metadata.JumpLabels)
      RejectInterior(Jump.Target);
    for (const auto &Transfer : Metadata.ReplacementTransfers)
      RejectInterior(Transfer.Target);
    for (const auto &Fault : Metadata.ExceptionSites)
      RejectInterior(Fault.Fixup);
    llvm::erase_if(Sites, [&](const auto &Entry) {
      const auto Start = Site(Entry);
      const auto &Text = Metadata.EmbeddedTextStarts;
      const auto Next = llvm::upper_bound(Text, Start);
      return Split.contains(Start) ||
             (Next != Text.end() && *Next - Start < 20) ||
             linux_arm64::hasForeignSite(Metadata, Start, Start + 20);
    });
  };
  RejectPartial(Metadata.PhysvirtOffsetSites, [](va_t PC) { return PC; });
  RejectPartial(Metadata.HypVAUpdateSites,
                [](const auto &S) { return S.first; });
  // The general pass preserves these specialized entries. Resolve their
  // shared spellings before appending the rest of the kernel symbol table.
  if (Symbols && Metadata.EmbeddedTextNames)
    linux_arm64::publishEmbeddedFunctions(
        Image, *Symbols, Metadata, Excluded.finish(), Release.guestSVE(),
        Release.Name, AlternativeSymbols, Frames);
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
      !Metadata.JumpLabels.empty() || !Metadata.ExceptionSites.empty()) {
    // Only valid sites may identify a kernel routine above. Include
    // rejected records now, exclusively to rule out immutable code.
    if (!Rejected.empty()) {
      auto &Sites = Metadata.AlternativeSites;
      Sites.insert(Sites.end(), Rejected.begin(), Rejected.end());
      mergePatchRanges(Sites);
    }
    linux_arm64::publishPGDTransfer(Image, Metadata);
    Image.AArch64LinuxKernel =
        std::make_shared<const AArch64LinuxKernelMetadata>(std::move(Metadata));
  }
}

} // namespace neverd

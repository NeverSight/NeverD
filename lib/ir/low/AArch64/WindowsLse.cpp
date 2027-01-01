//===- WindowsLse.cpp - Windows ARM64 interlocked retry --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A Windows ARM64 interlocked helper branches to a shared feature probe
/// with its retry address in X15. The probe publishes an in-progress value,
/// reads the feature, publishes the result and branches back through X15.
/// A language handler resumes the CurrentEL read with zero on an illegal
/// instruction. An ordinary tail call would lose both the retry and the
/// helper's arguments, which the dispatcher leaves intact.
///
//===----------------------------------------------------------------------===//

#include "WindowsProcedure.h"

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/AArch64WindowsLse.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/RelocationProvenance.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <optional>
#include <vector>

namespace neverd {

namespace {

using windows_arm64::adrpPage;
using windows_arm64::InsnBytes;
using windows_arm64::procedure;

constexpr uint32_t kInitialized = 0x80000000;
constexpr uint32_t WordBytes = sizeof(uint32_t);

/// No loader fixup may rewrite a checked byte, even a fixup beginning in
/// the preceding pointer. Code and unwind data must be immutable.
bool immutable(const BinaryImage &Image, va_t Start, uint64_t Size) {
  const auto *Section = Image.getSegmentFor(Start);
  return Size && Size <= std::numeric_limits<va_t>::max() - Start && Section &&
         Section->isReadable() && !Section->isWritable() &&
         Section->contains(Start + Size - 1) && Start >= sizeof(va_t) &&
         !hasRelocationProvenanceIn(Image, Start - sizeof(va_t) + 1,
                                    Start + Size);
}

/// A primary runtime function without a frame, prologue, epilogue scopes
/// or chained entries. The one optional language handler belongs to the
/// dispatcher. Bind it to the original xdata as well as the decoded record.
bool leaf(const BinaryImage &Image, const ExceptionFunction &EH, bool Handler) {
  const auto Code = EH.CodeRange;
  const auto Data = EH.UnwindInfoVA;
  const unsigned Length = Handler ? 3 * WordBytes : 2 * WordBytes;
  if (EH.Kind != RuntimeFunctionKind::Primary ||
      EH.Encoding != ExceptionEncoding::ARM64Unpacked ||
      EH.ParseStatus != ExceptionParseStatus::Complete ||
      !EH.FragmentRanges.empty() || EH.SEH || EH.Cxx || EH.GSCookie ||
      Code.End <= Code.Begin || Code.Begin % InsnBytes ||
      Code.End % InsnBytes || !llvm::isUInt<18>(Code.size() / InsnBytes) ||
      !Image.hasExecutableCodeOwnerRange(Code.Begin, Code.size()) ||
      !immutable(Image, Code.Begin, Code.size()) || Data % WordBytes ||
      !immutable(Image, Data, Length) || bool(EH.PersonalityVA) != Handler)
    return false;
  const auto *Bytes = Image.readVA(Data, Length);
  // One word of unwind codes, consisting of END and zero padding.
  const uint32_t Header = (1u << 27) | (uint32_t(Handler) << 20) |
                          uint32_t(Code.size() / InsnBytes);
  if (!Bytes || readLE<uint32_t>(Bytes) != Header ||
      readLE<uint32_t>(Bytes + WordBytes) != 0xe4)
    return false;
  return !Handler || (EH.PersonalityVA >= Image.Base &&
                      EH.PersonalityVA - Image.Base ==
                          readLE<uint32_t>(Bytes + 2 * WordBytes));
}

/// Check both tests in the handler, the PC adjustment and both dispositions.
/// A handler which swallowed a different exception or changed another
/// register would not have the support routine's contract.
bool resumesCurrentEL(const BinaryImage &Image, va_t At) {
  constexpr uint32_t Code[] = {
      0xb9400010, 0xd28003b1, 0xf2b80011, 0x6b11021f, 0x54000181, 0xf9408450,
      0xb9400211, 0x121b6a31, 0x5288480f, 0x72baa70f, 0x6b1101ff, 0x540000a1,
      0x91001210, 0xf9008450, 0x52800000, 0xd65f03c0, 0x52800020, 0xd65f03c0};
  auto Words = procedure(Image, At, std::size(Code));
  return Words && llvm::ArrayRef(*Words) == llvm::ArrayRef(Code) &&
         leaf(Image, *Image.ExceptionMetadata.findFunctionEntry(At), false);
}

struct Probe {
  va_t Page;
  va_t Slot;
};

/// Require the complete dispatcher, including the initial publication, the
/// two sources of the feature value, both stores to the same writable word
/// and the final BR X15. Only the page and word displacement vary.
std::optional<Probe> dispatcher(const BinaryImage &Image, va_t At) {
  constexpr uint32_t Code[] = {
      0xd2b00010, 0x90000011, 0xb9000230, 0xd2800010, 0xd5384250, 0xd3420e10,
      0xb4000110, 0xd5380610, 0xd3545e10, 0xf1000a1f, 0x9a9f37f0, 0xb2610210,
      0xb9000230, 0xd61f01e0, 0xd2afffd0, 0x394a5a10, 0x17fffffb};
  auto Words = procedure(Image, At, std::size(Code));
  if (!Words || (*Words)[2] != (*Words)[12])
    return std::nullopt;
  const auto Page = adrpPage((*Words)[1], At + InsnBytes);
  const auto Offset = ((*Words)[2] >> 10 & 0xfff) * WordBytes;
  (*Words)[1] &= 0x9f00001f;
  (*Words)[2] &= 0xffc003ff;
  (*Words)[12] &= 0xffc003ff;
  if (!Page || llvm::ArrayRef(*Words) != llvm::ArrayRef(Code) ||
      Page->first > std::numeric_limits<va_t>::max() - Offset - WordBytes)
    return std::nullopt;
  const auto &EH = *Image.ExceptionMetadata.findFunctionEntry(At);
  if (!leaf(Image, EH, true) || !resumesCurrentEL(Image, EH.PersonalityVA))
    return std::nullopt;
  const va_t Slot = Page->first + Offset;
  const auto *Storage = Image.getSegmentFor(Slot);
  if (!Storage || !Storage->isReadable() || !Storage->isWritable() ||
      Storage->isExecutable() || !Storage->contains(Slot + WordBytes - 1) ||
      Slot < sizeof(va_t) || Image.hasPointerStorageProvenanceAt(Slot) ||
      Image.hasPointerStorageProvenanceAt(Slot - WordBytes) ||
      hasRelocationProvenanceIn(Image, Slot - sizeof(va_t) + 1,
                                Slot + WordBytes))
    return std::nullopt;
  return Probe{Page->first, Slot};
}

/// At higher exception levels the probe compares the ISAR field. Refuse
/// a retry from which any of those flags can be read before being defined.
/// Each bit can reach each block once. A comparison in the helper itself
/// may provide a flag to an exclusive loop's exit block.
bool flagsAreDead(const LowFunc &F, va_t Retry) {
  auto Mask = [](NdVar V) {
    unsigned Bits = 0;
    if (V.isReg())
      for (uint64_t I = a64reg::NFLAG; I <= a64reg::VFLAG; ++I)
        if (V.Offset <= I && I - V.Offset < V.Size)
          Bits |= 1u << (I - a64reg::NFLAG);
    return Bits;
  };
  std::vector<unsigned> Seen(F.Blocks.size());
  std::vector<std::pair<int, unsigned>> Work{{0, 15}};
  while (!Work.empty()) {
    auto [Index, Pending] = Work.back();
    Work.pop_back();
    Pending &= ~Seen[Index];
    if (!Pending)
      continue;
    Seen[Index] |= Pending;
    const auto &Block = F.Blocks[Index];
    for (const auto &Op : Block.Ops) {
      if (!Index && Op.Addr < Retry)
        continue;
      for (unsigned J = 0; J < Op.NumInputs; ++J)
        if (Mask(Op.Inputs[J]) & Pending)
          return false;
      Pending &= ~Mask(Op.Output);
      if (!Pending)
        break;
    }
    if (Pending)
      for (int To : Block.Succs)
        Work.emplace_back(To, Pending);
  }
  return true;
}

bool validBlocks(const LowFunc &F, va_t End) {
  if (auto Error = validateLowInstructionBoundaries(
          F, LowInstructionBoundaryRequirement::Required)) {
    llvm::consumeError(std::move(Error));
    return false;
  }
  for (size_t I = 0; I < F.Blocks.size(); ++I) {
    const auto &B = F.Blocks[I];
    if (B.Id != int(I) || B.StartAddr < F.Entry || B.EndAddr > End ||
        !B.ExceptionalPreds.empty() || !B.ExceptionalSuccs.empty() ||
        llvm::any_of(B.InstructionBoundaries, [](const auto &A) {
          return A.Size != InsnBytes || A.DelaySlot.has_value();
        }))
      return false;
    for (int To : B.Succs)
      if (size_t(To) >= F.Blocks.size() ||
          !llvm::is_contained(F.Blocks[To].Preds, B.Id))
        return false;
    for (int From : B.Preds)
      if (size_t(From) >= F.Blocks.size() || !F.Blocks[From].hasSucc(B.Id))
        return false;
  }
  return true;
}

struct RetryEdge {
  va_t Address;
  size_t Load;
  int Tail;
  Probe Feature;
};

/// Check ADR X15 followed by a non-linking branch to the dispatcher. Only a
/// zero state word takes this edge, after TBZ W16, #0 and CBZ X16. The retry
/// starts at ADRP, which may follow argument setup in the first block.
std::optional<RetryEdge> retryEdge(const BinaryImage &Image, const LowFunc &F) {
  const auto &First = F.Blocks.front();
  const auto &EH = *F.ExceptionMetadata;
  const auto End = EH.CodeRange.End;
  if (First.StartAddr != F.Entry || !First.Preds.empty() ||
      First.Succs.size() != 2 || First.InstructionBoundaries.size() < 3 ||
      EH.CodeRange.Begin != F.Entry || End <= F.Entry ||
      End - F.Entry < 6 * InsnBytes)
    return std::nullopt;
  const va_t Tail = End - 2 * InsnBytes;
  const auto Last = llvm::find_if(
      F.Blocks, [&](const auto &Block) { return Block.StartAddr == Tail; });
  if (Last == F.Blocks.end() || Last->EndAddr != End || Last->Ops.size() != 3 ||
      Last->Preds.size() != 1 || !Last->Succs.empty() ||
      Last->InstructionBoundaries.size() != 2 || !validBlocks(F, End))
    return std::nullopt;
  const auto &Exit = Last->InstructionBoundaries.back();
  const auto &Adr = Last->Ops[0], &Call = Last->Ops[1], &Ret = Last->Ops[2];
  if (Exit.Control != LowInstructionControl::TailCall || Exit.FirstOp != 1 ||
      Exit.OpCount != 2 || Adr.Opcode != NdOp::COPY ||
      Adr.Output != NdVar::reg(a64reg::X15, 8) || Adr.NumInputs != 1 ||
      !Adr.Inputs[0].isConst() || Adr.Inputs[0].Size != 8 ||
      Call.Opcode != NdOp::CALL || Call.NumInputs != 1 ||
      !Call.Inputs[0].isConst() || Call.Inputs[0].Size != 8 ||
      Exit.Immediate != Call.Inputs[0].Offset || Ret.Opcode != NdOp::RETURN ||
      Ret.NumInputs != 1 || Ret.Inputs[0] != Call.Output)
    return std::nullopt;

  const auto &Slow = F.Blocks[Last->Preds.front()];
  const va_t Retry = Adr.Inputs[0].Offset;
  if (Retry < F.Entry || Retry >= End || First.EndAddr < Retry ||
      First.EndAddr - Retry != 3 * InsnBytes ||
      Slow.StartAddr < First.EndAddr ||
      Slow.EndAddr - Slow.StartAddr != InsnBytes || Slow.EndAddr > Tail ||
      Slow.Preds.size() != 1 || Slow.Preds.front() != First.Id ||
      Slow.Succs.size() != 2 ||
      First.InstructionBoundaries.back().Immediate != Slow.StartAddr ||
      Slow.InstructionBoundaries.back().Immediate != Tail ||
      !flagsAreDead(F, Retry))
    return std::nullopt;

  const auto *Bytes = Image.readVA(F.Entry, End - F.Entry);
  if (!Bytes || !leaf(Image, EH, false))
    return std::nullopt;
  auto Word = [&](va_t At) { return readLE<uint32_t>(Bytes + (At - F.Entry)); };
  const uint32_t A = Word(Tail), B = Word(Tail + InsnBytes);
  const auto Delta = ((A >> 3) & 0x1ffffc) | ((A >> 29) & 3);
  if ((A & 0x9f00001f) != 0x1000000f ||
      Tail + llvm::SignExtend64<21>(Delta) != Retry ||
      (B & 0xfc000000) != 0x14000000 ||
      Tail + InsnBytes + llvm::SignExtend64<28>((B & 0x03ffffff) << 2) !=
          Call.Inputs[0].Offset)
    return std::nullopt;
  const auto Page = adrpPage(Word(Retry), Retry);
  const uint32_t Ldr = Word(Retry + InsnBytes);
  const uint32_t Test = Word(Retry + 2 * InsnBytes);
  const uint32_t Zero = Word(Slow.StartAddr);
  if (!Page || Page->second != 16 || (Ldr & 0xffc003ff) != 0xb9400210 ||
      (Test & 0xfff8001f) != 0x36000010 || (Zero & 0xff00001f) != 0xb4000010 ||
      Retry + 2 * InsnBytes + llvm::SignExtend64<16>((Test >> 3) & 0xfffc) !=
          Slow.StartAddr ||
      Slow.StartAddr + llvm::SignExtend64<21>((Zero >> 3) & 0x1ffffc) != Tail)
    return std::nullopt;

  const auto Feature = dispatcher(Image, Call.Inputs[0].Offset);
  if (!Feature ||
      Feature->Slot - Page->first != ((Ldr >> 10) & 0xfff) * WordBytes)
    return std::nullopt;
  const auto &Read =
      First.InstructionBoundaries[First.InstructionBoundaries.size() - 2];
  std::optional<size_t> Load;
  for (size_t I = Read.FirstOp; I < Read.FirstOp + Read.OpCount; ++I) {
    const auto &Op = First.Ops[I];
    if (Op.Opcode != NdOp::LOAD)
      continue;
    if (Load || Op.Output.Size != WordBytes || Op.NumInputs != 1 ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return std::nullopt;
    Load = I;
  }
  if (!Load)
    return std::nullopt;
  return RetryEdge{Retry, *Load, Last->Id, *Feature};
}

/// Keep argument setup outside the loop. For an entry retry LowToMed's
/// ordinary entry-loop preheader already carries the incoming values.
int splitRetry(LowFunc &F, va_t Retry) {
  if (F.Entry == Retry)
    return 0;
  const int Id = int(F.Blocks.size());
  LowBlock Header;
  auto &Entry = F.Blocks.front();
  auto &Instructions = Entry.InstructionBoundaries;
  const auto At = Instructions.end() - 3;
  const auto Begin = At->FirstOp;
  Header.Id = Id;
  Header.StartAddr = Retry;
  Header.EndAddr = Entry.EndAddr;
  Header.Ops.assign(Entry.Ops.begin() + Begin, Entry.Ops.end());
  Header.InstructionBoundaries.assign(At, Instructions.end());
  for (auto &A : Header.InstructionBoundaries)
    A.FirstOp -= Begin;
  Header.Succs = std::move(Entry.Succs);
  for (const int To : Header.Succs)
    llvm::replace(F.Blocks[To].Preds, 0, Id);
  Header.Preds.push_back(0);
  Entry.Succs = {Id};
  Entry.Ops.resize(Begin);
  Instructions.erase(At, Instructions.end());
  Entry.EndAddr = Retry;
  F.Blocks.push_back(std::move(Header));
  return Id;
}

void expand(LowFunc &F, const RetryEdge &Edge) {
  // A competitor can change the slot between the second store and the retry.
  // Do not substitute the just-computed value for the original load.
  F.Blocks.front().Ops[Edge.Load].MemoryOrdering = NdMemoryOrdering::Relaxed;
  const int Header = splitRetry(F, Edge.Address);
  auto &Tail = F.Blocks[Edge.Tail];
  F.Blocks[Header].Preds.push_back(Tail.Id);
  Tail.Succs = {Header};
  auto &Exit = Tail.InstructionBoundaries.back();
  Tail.Ops.resize(Exit.FirstOp);
  auto Emit = [&](NdOp Opcode, NdVar Out,
                  std::initializer_list<NdVar> Inputs) -> LowOp & {
    auto &Op = Tail.Ops.emplace_back();
    Op.Addr = Exit.Address;
    Op.Seq = int(Tail.Ops.size() - Exit.FirstOp - 1);
    Op.Opcode = Opcode;
    Op.Output = Out;
    for (NdVar V : Inputs)
      Op.addInput(V);
    return Op;
  };
  const auto Slot = NdVar::dataAddress(Edge.Feature.Slot, 8);
  const auto Value = NdVar::reg(a64reg::X16, WordBytes);
  const auto Started = NdVar::scalar(kInitialized, WordBytes);
  Emit(NdOp::COPY, NdVar::reg(a64reg::X17, 8),
       {NdVar::cst(Edge.Feature.Page, 8)});
  Emit(NdOp::STORE, {}, {Slot, Started}).MemoryOrdering =
      NdMemoryOrdering::Relaxed;
  Emit(NdOp::INTRINSIC, Value,
       {NdVar::scalar(unsigned(Intrinsic::A64_WindowsLseProbe), 2)});
  Emit(NdOp::INT_OR, Value, {Value, Started});
  Emit(NdOp::INT_ZEXT, NdVar::reg(a64reg::X16, 8), {Value});
  Emit(NdOp::STORE, {}, {Slot, Value}).MemoryOrdering =
      NdMemoryOrdering::Relaxed;
  Emit(NdOp::BRANCH, {}, {NdVar::codeAddress(Edge.Address, 8)});
  Exit.Control = LowInstructionControl::Branch;
  Exit.ControlFlags = LowInstructionControlFlag::Branch;
  Exit.Immediate = Edge.Address;
  Exit.OpCount = Tail.Ops.size() - Exit.FirstOp;
}

} // namespace

std::optional<LowFunc> projectWindowsArm64Lse(const BinaryImage &Image,
                                              const LowFunc &Function) {
  const auto Subsystem = Image.DynInfo.PESubsystem;
  if (Image.Arch != Arch::AArch64 || Image.Format != BinaryFormat::COFF ||
      Image.Bits != Bitness::Bits64 || Image.IsRelocatable ||
      (Subsystem != llvm::COFF::IMAGE_SUBSYSTEM_WINDOWS_GUI &&
       Subsystem != llvm::COFF::IMAGE_SUBSYSTEM_WINDOWS_CUI) ||
      !Image.BytePatchRanges.empty() || !Function.ExceptionMetadata ||
      Function.ExceptionMetadata->Encoding !=
          ExceptionEncoding::ARM64Unpacked ||
      Function.ExceptionMetadata->PersonalityVA || Function.Blocks.empty() ||
      Function.Blocks.size() >= size_t(std::numeric_limits<int>::max() - 1) ||
      !Function.hasCompleteLiftCoverage() ||
      !Function.UnsafeIndirectBranchAddresses.empty() ||
      !Function.UnprovenReturnAddresses.empty())
    return std::nullopt;
  const auto Edge = retryEdge(Image, Function);
  if (!Edge)
    return std::nullopt;
  LowFunc Result = Function;
  expand(Result, *Edge);
  if (!validBlocks(Result, Function.ExceptionMetadata->CodeRange.End))
    return std::nullopt;
  return Result;
}

} // namespace neverd

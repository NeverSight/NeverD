//===- FastDecompile.cpp - Fast whole-image pseudocode --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route's driver. Two passes over the functions on the
/// worker threads: the first reads each function to learn what it takes and
/// whether it returns, the second writes each function's text with what
/// the first learned about its callees. The text is put together in address
/// order.
///
//===----------------------------------------------------------------------===//

#include "neverd/fast/FastDecompile.h"

#include "FastBytecode.h"
#include "FastCodeLabels.h"
#include "FastEvaluate.h"
#include "FastExplore.h"
#include "FastFixedAddresses.h"
#include "FastFlow.h"
#include "FastGivenArguments.h"
#include "FastGraph.h"
#include "FastImageBytes.h"
#include "FastJumps.h"
#include "FastKept.h"
#include "FastKeys.h"
#include "FastLoopTests.h"
#include "FastPrint.h"
#include "FastPropagation.h"
#include "FastPrototype.h"
#include "FastRegisters.h"
#include "FastResultBytes.h"
#include "FastStructure.h"
#include "FastSummary.h"
#include "FastTextStore.h"
#include "FastValue.h"
#include "FastWalk.h"
#include "PowerPC/FastPowerPCLinkage.h"
#include "SPU/FastSPUArguments.h"
#include "X86/FastWin64Arguments.h"
#include "X86/FastX86Gaps.h"

#include "neverd/ArchSupport.h"
#include "neverd/Limits.h"
#include "neverd/decode/X86/X86LinuxHweight.h"
#include "neverd/fast/FastBytecode.h"
#include "neverd/fast/FastViewPages.h"
#include "neverd/fast/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/X86/X86FloatingEnvironment.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/AArch64/AArch64SVEState.h"
#include "neverd/libc/LibCLibintl.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCNoWrite.h"
#include "neverd/libc/LibCResult.h"
#include "neverd/libc/LibCVariant.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ELF/ELFLoaderUtils.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"
#include "neverd/loader/LinkerThunk.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/loader/ReadOnlyBytesScope.h"
#include "neverd/object/SectionNames.h"
#include "neverd/support/Parallel.h"
#include "neverd/support/WorkerThreadCount.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/Support/Allocator.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/xxhash.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace neverd;
using namespace neverd::fast;

namespace {

// Most per-function edge lists are empty. Keep a pointer and two compact
// counts, with no inline elements in every summary and listing.
using AddressList = llvm::SmallVector<va_t, 0>;

/// The \p Word bytes at \p At as a number.
uint64_t wordAt(const uint8_t *At, unsigned Word, bool Little) {
  using namespace llvm::support;
  if (Word == 8)
    return Little ? endian::read64le(At) : endian::read64be(At);
  if (Word == 4)
    return Little ? endian::read32le(At) : endian::read32be(At);
  uint64_t Bits = 0;
  for (unsigned K = 0; K < Word; ++K)
    Bits |= uint64_t(At[K]) << (8 * (Little ? K : Word - 1 - K));
  return Bits;
}

/// Whether \p Image was made from a language that has numbers narrower than
/// an int of its own, as C++ has its truth values, by its exception machinery.
bool returnsNarrowNumbers(const BinaryImage &Image) {
  const SourceLanguageRuntime Runtime = Image.ExceptionMetadata.Runtime.Runtime;
  return Runtime != SourceLanguageRuntime::Unknown &&
         Runtime != SourceLanguageRuntime::C;
}

/// What the first pass keeps of one function.
struct Summary {
  /// The argument cells it reads as passed.
  ArgumentShape Arguments;
  /// Of the integer positions Arguments counts, those whose cells it
  /// reads: the others are counted because ones after them are read.
  uint8_t IntegerReads = 0;
  /// It reads an argument that is not among what is stated of it. Whatever
  /// else is kept here was then read without that statement.
  bool Contradicts = false;
  /// The only read of incoming x0 is a possible return of that value.
  /// Recheck the argument shape when a caller needs the result.
  bool InputOnlyForResult = false;
  /// The callback keeps x0 in its own declaration, even when only
  /// a hypothetical return would use the value passed in it.
  bool ContextOnlyForResult = false;
  /// Ignoring only the implicit x1 input at direct recursive calls
  /// removes the last read of x1. Other transfers still need checking.
  bool SecondOnlyToSelf = false;
  /// Whether it saves the argument registers for a variable argument
  /// list, and then how many leading integer argument cells it takes by
  /// name.
  bool Variadic = false;
  uint8_t Named = 0;
  /// Each transfer to a known destination that passes on what the function
  /// itself was passed: the destination, whether it is a slot, and the
  /// positions, integer ones from bit 0 and floating ones from bit 8.
  struct Forward {
    va_t Target;
    bool ThroughSlot;
    uint16_t Positions;
    /// It also passes on the address of a result it was passed.
    bool ResultAddress;
    /// Where the destination's facts were still to come: the positions it
    /// passes on should a call of it list what the call itself shows.
    uint16_t Shown;
  };
  llvm::SmallVector<Forward, 0> Forwards;
  /// Each value it passes, in a register it set, to a function of the
  /// image whose facts were still to come when it was read: the function,
  /// the argument position, and what the value is made from of what the
  /// function itself was passed, as FunctionFlow::laterFrom() numbers it.
  /// It reads that only where the function called takes the argument.
  struct LaterPass {
    /// The first word passed on the stack, past the positions of registers.
    static constexpr unsigned StackWord = 32;
    va_t Target;
    uint8_t Position;
    /// Not every path to the call set it for that: it is passed only to a
    /// function known to take it, not to one that may take any.
    bool BySome;
    uint32_t From;
  };
  llvm::SmallVector<LaterPass, 0> LaterPasses;
  /// The functions it calls or jumps to, and the slots it does so through.
  AddressList Callees;
  AddressList SlotCallees;
  /// The import slot it does nothing but jump through, or InvalidVA.
  va_t ThunkSlot = InvalidVA;
  /// Where the convention passes arguments on the stack: the bytes its
  /// return instructions take off beside the address they return to,
  /// NoReturns where it has none and CallFacts::UnknownPops where they
  /// disagree or the function was not walked; and the functions it leaves
  /// for by a jump, which return for it.
  static constexpr int NoReturns = -2;
  int OwnPops = NoReturns;
  AddressList Tails;
  /// Where the words a call lists lie in room the caller keeps for them:
  /// bit K set where word K, as the function was passed it, reaches a jump
  /// of it that leaves for another function on some path. It takes of
  /// what that function takes only those words.
  uint32_t StackPassedOn = ~uint32_t(0);
  /// Where a callee may take its arguments off the stack: the import slots
  /// it leaves through by a jump, and whether it leaves by a jump to what
  /// nothing is known of, or one the walk did not follow.
  AddressList SlotTails;
  bool UnknownTail = false;
  /// Either failure leaves the cleanup of a call unknown. Only a
  /// proven displacement rules out a symbolic cleanup in its caller.
  ReturnStackFailure FailedReturn = ReturnStackFailure::None;
  /// Whether it takes a value on the register stack or returns one.
  bool TakesStackInput = false;
  bool ReturnsOnStack = false;
  /// A result passed to a later call or jump as an argument.
  struct PassedHigh {
    va_t From;
    va_t To;
    bool FromSlot;
    bool ToSlot;
    bool Stack;
    uint8_t Position;
    /// What is passed on is what the call left in the second integer
    /// result cell.
    bool Second = false;
  };
  /// Whether it returns anything: the calls whose results it reads, by the
  /// function or stub called and by the slot called through; the calls and
  /// jumps whose integer result it hands back as its own, likewise; whether
  /// a way out leaves in the integer result cell nothing it wrote there to
  /// return, whether one leaves the cell as the function found it, where
  /// that is nothing it could return, and whether one leaves what a call
  /// returned that an instruction then read; and whether one hands back
  /// what nothing is known of, or a floating result.
  struct ResultRead {
    va_t From;
    /// The most bytes of it an instruction reads (Statement::ResultBytes).
    uint8_t Bytes;
    bool AsAddress = false;
    /// A direct branch tests the sign of the low word of this result.
    bool TestsSign = false;
  };
  llvm::SmallVector<ResultRead, 0> ResultReads;
  AddressList SlotResultReads;
  /// The functions and stubs of whose calls it reads what they leave in the
  /// second integer result cell alone: a result where the one called writes
  /// that cell.
  AddressList SecondReads;
  AddressList ResultFrom;
  AddressList SlotResultFrom;
  bool ResultUnset = false;
  bool BIOSClobbersResult = false;
  bool ResultAsFound = false;
  /// A path to a return preserved the incoming integer result register.
  /// A different assignment or indirect tail exit defeats the check.
  bool PreservesInputOnExit = false;
  bool OtherDispatchExit = false;
  /// An untouched exit or a call to __warn_printk at a resumable WARN.
  bool WarningExit = false;
  bool ResultUsed = false;
  bool ResultUnknown = false;
  /// An unknown result may come from a call through a base restored from
  /// a word whose use by an earlier callee has yet to be settled.
  bool RecheckResult = false;
  bool ResultFloats = false;
  /// A complete scalar kernel body, with no observed floating return.
  bool CheckVoidExit = false;
  /// A way out leaves in it what the function wrote there to return, and
  /// one leaves a constant: any other value may have been written for a store
  /// as well, which leaves it there.
  bool ResultSet = false;
  bool ResultConstant = false;
  /// Different exits supply a Linux error and zero or another error.
  bool KernelStatus = false;
  /// A non-sentinel, in-range errno with no incompatible constant exit.
  bool ReturnsKernelError = false;
  /// Every value it wrote to return also forms an address on a sibling
  /// edge. A void call on that edge can explain the write on both paths.
  bool SharedAddressesOnly = true;
  /// How many bytes the result has by what is written there to return, and
  /// the functions of whose calls it may hand back the result after it read
  /// it.
  fast::ResultShape Shape;
  AddressList ResultAgain;
  /// The integer results it passes on in a register to a call or a jump,
  /// as PassedHigh has them: a read where that callee takes the argument.
  llvm::SmallVector<PassedHigh, 0> ResultPassed;
  /// The functions whose entries its values hold, as addresses.
  AddressList Addresses;
  /// It calls through a pointer, and reads the result of such a call.
  bool CallsPointer = false;
  bool PointerResultRead = false;
  /// The tables of functions it passes a function of the image, from the
  /// first word to behind the last, as its first two arguments.
  struct FunctionTable {
    va_t Begin;
    va_t End;
    va_t PassedTo;
  };
  llvm::SmallVector<FunctionTable, 0> Tables;
  /// The register cells below 64 its own operations write, and whether it
  /// makes a call whose callee is not one of Callees.
  uint64_t Writes = 0;
  bool CallsUnknown = false;
  /// What it returns in the integer result cell, where every way it leaves
  /// gives a constant there or what a function of the image returns: the
  /// largest constant, those functions, and the fewest bytes the values
  /// pass through on the way, as sourcesOf counts them.
  bool ResultSourced = false;
  uint64_t ResultLargest = 0;
  AddressList ResultCallees;
  uint8_t ResultNarrowest = 8;
  uint8_t ResultNarrowestSigned = 8;
  /// What its own body does with each integer argument register it is
  /// entered with (ParameterFact), each whole one it passes on to a known
  /// destination set apart: Passes has those, and OnlyPassed a bit for
  /// each position whose register it reads nowhere itself.
  ParameterFacts Parameters{};
  uint8_t OnlyPassed = 0;
  /// A wider read of an incoming subword, independently of any callees.
  uint8_t WiderInputs = 0;
  /// Declared registers the kernel body does not read. Check any
  /// forwarding of these positions before omitting them at a call.
  uint8_t UnreadKernelInputs = 0;
  bool SetsSecondOnExit = false;
  llvm::SmallVector<ParameterPass, 0> Passes;
  /// What it gives functions of the image, as far as that can say something
  /// of their parameters (Worker::givenArguments).
  llvm::SmallVector<fast::GivenArgument, 0> Given;
  bool Read = false;
  /// It was not read because its walk failed. The walk of a function runs
  /// on past a call that is not yet known never to return, into whatever
  /// follows the call, which need not be code.
  bool WalkFailed = false;
  /// It was not read because a computed jump of it reads a register a call
  /// was taken to leave anything in (ResolvedJump::LeftByCall).
  bool JumpLost = false;
  bool MayReturn = true;
  /// It may return, but only by a path through a call of itself: once
  /// that call is taken never to return, nothing of it does. Then it never
  /// returns, since each return would need an earlier one.
  bool ReturnsOnlyThroughItself = false;

  /// What earlier callers already relied on about this return.
  bool keepsReturnOf(const Summary &Was) const {
    return MayReturn && !ReturnsOnlyThroughItself && OwnPops == Was.OwnPops &&
           ReturnsOnStack == Was.ReturnsOnStack &&
           TakesStackInput == Was.TakesStackInput;
  }

  void refineResultSources(Summary &&Again) {
    const auto Keeps = [](const AddressList &All, const AddressList &Old) {
      return std::includes(All.begin(), All.end(), Old.begin(), Old.end());
    };
    if (!Again.keepsReturnOf(*this) || Again.ResultFloats ||
        Again.ResultSet != ResultSet || !Again.SharedAddressesOnly ||
        (Again.SlotResultFrom.empty() && Again.ResultFrom.empty()) ||
        !Keeps(Again.ResultFrom, ResultFrom) ||
        !Keeps(Again.SlotResultFrom, SlotResultFrom))
      return;
    // Match the newly identified callees against reads on both passes.
    // Keep the argument and register facts the callers were analyzed with.
    llvm::append_range(ResultReads, Again.ResultReads);
    llvm::append_range(SlotResultReads, Again.SlotResultReads);
    llvm::append_range(SecondReads, Again.SecondReads);
    llvm::append_range(ResultPassed, Again.ResultPassed);
    SlotResultFrom = std::move(Again.SlotResultFrom);
    ResultFrom = std::move(Again.ResultFrom);
    ResultUnknown = Again.ResultUnknown;
  }
};

/// What names each listed entry directly and what could reach it without
/// a direct call. The argument and result passes can share this evidence.
struct EntryReferences {
  const llvm::DenseMap<va_t, size_t> &IndexOf;
  std::vector<uint8_t> Called, Held;

  EntryReferences(const BinaryImage &Image, size_t Count,
                  const llvm::DenseMap<va_t, size_t> &Index)
      : IndexOf(Index), Called(Count), Held(Count) {
    for (const Export &Exported : Image.Exports)
      if (!Exported.StaticOnly)
        hold(Exported.Addr);
  }

  void hold(va_t Address) {
    if (auto It = IndexOf.find(Address); It != IndexOf.end())
      Held[It->second] = 1;
  }

  void record(const Summary &S) {
    for (va_t Address : S.Callees)
      if (auto It = IndexOf.find(Address); It != IndexOf.end())
        Called[It->second] = 1;
    for (va_t Address : S.Addresses)
      hold(Address);
  }

  /// Words of data that name entries, including relocated addresses.
  /// A table whose handler calls were accounted for separately is skipped.
  void readData(const BinaryImage &Image, llvm::ArrayRef<va_t> Entries,
                const RegisterModel &Registers,
                llvm::function_ref<bool(va_t)> InWalked) {
    const unsigned Word = Image.getPointerSize();
    const bool Little = archLittleEndian(Image.Arch);
    const auto TakenAt = [&](va_t At) {
      At &= ~Registers.JumpClears;
      if (At >= Entries.front() && At <= Entries.back())
        hold(At);
    };
    // Workers look up the entry indices in parallel. Merge their reads
    // only after every piece is finished.
    struct DataPiece {
      const Segment *Seg;
      size_t Begin;
      size_t End;
    };
    std::vector<DataPiece> Pieces;
    const auto AddPieces = [&](const Segment &Seg, size_t Begin, size_t End) {
      for (size_t Off = Begin; Off + Word <= End;
           Off += fast::limits::kDataScanPieceBytes)
        Pieces.push_back(
            {&Seg, Off,
             std::min(End, Off + fast::limits::kDataScanPieceBytes)});
    };
    for (const Segment &Seg : Image.Segments)
      if (!Seg.isExecutable())
        AddPieces(Seg, 0, Seg.Data.size());
    // The sections of data in a segment that also holds code, as .rodata
    // beside .text, or SPARC's GOT and .data beside its writable PLT.
    for (const Section &Sec : Image.Sections) {
      if (!Sec.isReadable() || Sec.isExecutable() || Sec.Size == 0)
        continue;
      const Segment *Seg = Image.getSegmentFor(Sec.VA);
      if (!Seg || !Seg->isExecutable() || Image.isCodeAddress(Sec.VA) ||
          Sec.VA - Seg->VA >= Seg->Data.size())
        continue;
      const size_t Begin = Sec.VA - Seg->VA;
      AddPieces(*Seg, Begin,
                static_cast<size_t>(
                    std::min<uint64_t>(Seg->Data.size(), Begin + Sec.Size)));
    }
    std::vector<std::vector<size_t>> InData(Pieces.size());
    parallelForEach(Pieces.size(), [&](auto Claim, size_t Total) {
      for (size_t P = Claim(); P < Total; P = Claim()) {
        const DataPiece &Piece = Pieces[P];
        const std::vector<uint8_t> &Data = Piece.Seg->Data;
        // A mapped segment can continue beyond its data section.
        // Only a complete word in this section can name an entry.
        for (size_t Off = Piece.Begin; Off + Word <= Piece.End; Off += Word) {
          const va_t At =
              wordAt(Data.data() + Off, Word, Little) & ~Registers.JumpClears;
          if (At >= Entries.front() && At <= Entries.back())
            if (auto It = IndexOf.find(At);
                It != IndexOf.end() && !InWalked(Piece.Seg->VA + Off))
              InData[P].push_back(It->second);
        }
      }
    });
    for (const auto &Found : InData)
      for (size_t I : Found)
        Held[I] = 1;
    for (const RelocationEntry &Entry : Image.Relocations)
      if (!InWalked(Entry.Address))
        for (const va_t At :
             {va_t(Entry.Addend), va_t(Entry.Addend) + Image.Base})
          TakenAt(At);
  }
};

/// Evidence for a second integer result, including a separate word of a
/// returned record. Keep it out of the hot summary on other targets.
struct PairSummary {
  /// Where a function may return a value of two registers: the calls
  /// whose second integer result it reads, by the function or stub called
  /// and by the slot called through; whether each way it leaves has the
  /// second result cell set, by an instruction or by a call or a jump to
  /// what returns a result there; and those calls and jumps, by function
  /// or stub and by slot.
  AddressList HighReads;
  AddressList SlotHighReads;
  /// The second results it passes on to a call or a jump: a call's of what
  /// it calls, by function or stub or by slot, as argument Position of a
  /// transfer to another, a read where that one takes the argument.
  llvm::SmallVector<Summary::PassedHigh, 0> HighPassed;
  /// The integer argument positions whose registers, as the function was
  /// passed them, the second result cell holds or is made from where it
  /// returns: what it takes besides, where it returns both halves.
  uint16_t HighArguments = 0;
  bool HighSet = false;
  AddressList HighFrom;
  AddressList SlotHighFrom;
  /// The calls, by function or stub, that come after the second result cell
  /// was set on a way out and leave it alone: where one of them is passed
  /// what the cell holds, the cell was set for the call.
  AddressList HighPast;
};

/// Both passes scan the same ranges of callers. Printing still revisits
/// callers after their summaries have been released.
template <class Fn> void eachCallerRange(size_t Count, Fn Work) {
  constexpr size_t Width = fast::limits::kCallersPerPiece;
  const size_t Ranges = Count / Width + (Count % Width != 0);
  parallelForEach(Ranges, [&](auto Claim, size_t Total) {
    for (size_t P = Claim(); P < Total; P = Claim())
      Work(P * Width, std::min(Count, (P + 1) * Width));
  });
}

/// Give each worker its own cursor within the current batch. Keep this
/// loop outside the generic scheduling lambda. MSVC 19.52 crashes while
/// instantiating the third nested closure there.
template <class Fn>
void eachWalk(llvm::ArrayRef<size_t> Order, size_t SingleWalkCount, Fn &Work) {
  const size_t Count = Order.size();
  constexpr size_t WalkBatchSize = fast::limits::kShortWalkBatch;
  const size_t Short = Count - SingleWalkCount;
  const size_t WalkClaims =
      SingleWalkCount + Short / WalkBatchSize + (Short % WalkBatchSize != 0);
  parallelForEach(WalkClaims, [&](auto Claim, size_t Total) {
    size_t WalkCursor = 0, End = 0;
    auto Next = [&] {
      if (WalkCursor == End) {
        const size_t I = Claim();
        if (I >= Total)
          return Count;
        if (I < SingleWalkCount)
          return Order[I];
        WalkCursor = SingleWalkCount + (I - SingleWalkCount) * WalkBatchSize;
        End = std::min(WalkCursor + WalkBatchSize, Count);
      }
      return Order[WalkCursor++];
    };
    Work(Next, Count);
  });
}

/// One private register layout per active worker. A page reader can keep a
/// single copy of its image's model once it reuses lifts. Concurrent reads
/// take independent copies and never share the mutable vector layout.
class WorkerRegisters {
public:
  struct Slot {
    std::atomic_flag Busy{};
    std::unique_ptr<RegisterModel> Copy;
  };

  explicit WorkerRegisters(Slot *Page)
      : Page(Page && !Page->Busy.test_and_set(std::memory_order_acquire)
                 ? Page
                 : nullptr) {}
  ~WorkerRegisters() {
    if (Page)
      Page->Busy.clear(std::memory_order_release);
  }
  WorkerRegisters(const WorkerRegisters &) = delete;
  WorkerRegisters &operator=(const WorkerRegisters &) = delete;

  RegisterModel &get(const RegisterModel &Model) {
    if (!Page)
      return Local.emplace(Model);
    if (!Page->Copy)
      Page->Copy = std::make_unique<RegisterModel>(Model);
    else if (Page->Copy->heldVectors() != Model.heldVectors())
      Page->Copy->holdVectors(Model.heldVectors());
    return *Page->Copy;
  }

private:
  Slot *Page;
  std::optional<RegisterModel> Local;
};

/// The walks of the workers of one reading, handed from those of one pass
/// to those of the next: a worker starts with the room the walks before it
/// grew, instead of growing its operations again from nothing each pass. Only
/// room is handed on; each walk starts empty. The scalar template table
/// outlives both passes and may be shared with other pages of the image.
class WalkStorage {
public:
  /// Merge the two ordered lists once. With disjoint valid ranges the
  /// containing record is unique, even for an entry inside a frame. A gap
  /// therefore needs no backwards search through the widest frame on each
  /// pass. Leave nested, tied and malformed ranges to the loader's lookup.
  void indexUnwind(const ExceptionInfo &Info, llvm::ArrayRef<va_t> Entries) {
    if (Info.FunctionIndex.empty())
      return;
    std::vector<const ExceptionFunction *> Records(Entries.size());
    size_t Next = 0;
    va_t End = 0;
    for (size_t I : Info.FunctionIndex) {
      if (I >= Info.Functions.size())
        return;
      const ExceptionFunction &F = Info.Functions[I];
      if (!F.CodeRange.isValid() || F.CodeRange.Begin < End)
        return;
      End = F.CodeRange.End;
      while (Next < Entries.size() && Entries[Next] < End) {
        if (Entries[Next] >= F.CodeRange.Begin)
          Records[Next] = &F;
        ++Next;
      }
    }
    UnwindRecords = std::move(Records);
  }

  ExploredFunction take(FunctionExplorer &Explorer, BlockEvaluator &Evaluator,
                        const RegisterModel &Registers) {
    std::lock_guard<std::mutex> Hold(Lock);
    Explorer.setUnwindRecords(UnwindRecords);
    Explorer.shareTemplates(Templates, LocalBytes);
    if (Templates)
      Evaluator.shareLiveness(*Templates, Registers);
    if (Returns)
      Explorer.shareReturns(*Returns);
    if (Free.empty())
      return ExploredFunction();
    ExploredFunction Kept = std::move(Free.back());
    Free.pop_back();
    return Kept;
  }
  /// Share lifts for bounded walks and for small local readings. A larger
  /// local body can fill a dedicated table with its own repeated operations.
  bool canUsePageLifts(ViewRead View) const {
    return View != ViewRead::None ||
           (LocalBytes &&
            X64Templates::Storage::indexBits(*LocalBytes, false) ==
                fast::limits::kMinWideTemplateIndexBits);
  }

  /// Install the prepared viewer's table before creating any worker.
  void usePageLifts(X64Templates::Table Table) { Templates = std::move(Table); }

  /// Size the template table for a local read. The distance to the
  /// following entry is a hint only. It never bounds the walk.
  std::optional<uint64_t> LocalBytes;
  WorkerRegisters::Slot *PageRegisters = nullptr;
  std::optional<FunctionExplorer::ReturnCache> Returns;
  /// The shared lifts of the reading's walks.
  const LiftTemplates::Table &templates() const { return Templates; }

  void give(ExploredFunction &&Function) {
    // Do not seed an unrelated worker with a single outlier's buffers.
    if (Function.Instructions.capacity() >=
        fast::limits::kRetainedListingInstructions)
      return;
    Function.clear();
    std::lock_guard<std::mutex> Hold(Lock);
    Free.push_back(std::move(Function));
  }

private:
  std::mutex Lock;
  LiftTemplates::Table Templates;
  std::vector<ExploredFunction> Free;
  std::vector<const ExceptionFunction *> UnwindRecords;
};

// A foreground page that reads only its own x64 body can account for a
// repeated walk before it evaluates that body.
static bool singleBodyPage(Arch A, ViewRead Request) {
  return A == Arch::X64 &&
         (Request == ViewRead::Preview || Request == ViewRead::Independent);
}

enum class PageCalls { None, Direct, Returning };

// A closed walk of the same x64 body costs one charge per instruction
// again in the listing. Require contiguous starts and direct, internal
// edges. Computed transfers and additional entries can change which
// instructions the listing visits after the summary.
static bool repeatsPageWalk(const ExploredFunction &Function, size_t Spent,
                            PageCalls Calls = PageCalls::None) {
  const auto &Insns = Function.Instructions;
  if (Insns.empty() || Insns.size() != Spent || !Function.Refusal.empty() ||
      Insns.back().Leaves != Transfer::Return || !Function.FusedRuns.empty() ||
      !Function.WalkPlaces::empty())
    return false;
  va_t Next = Function.Entry;
  for (const auto &Insn : Insns) {
    if (Insn.Address != Next || Insn.Gap || Insn.Leaves == Transfer::Stop)
      return false;
    // Before evaluation any call can end a path. A returning indirect
    // call can still resolve to the entry itself. Do not rely on its
    // continuation to refuse a listing before the summary settles.
    if (Insn.preventsIndependentRead() &&
        (Calls == PageCalls::None || !Insn.Calls ||
         (Calls == PageCalls::Direct && Insn.Target == InvalidVA) ||
         Insn.LeavesFunction || Insn.Leaves != Transfer::None ||
         !Insn.fallsThrough() ||
         (Insn.Target >= Function.Entry &&
          Insn.Target <= Insns.back().Address)))
      return false;
    if ((Insn.Leaves == Transfer::Jump ||
         Insn.Leaves == Transfer::ConditionalJump) &&
        Function.indexOf(Insn.Target) == UINT32_MAX)
      return false;
    Next += Insn.Size;
  }
  return true;
}

/// What one worker thread holds: everything is reused from one function to
/// the next.
class Worker {
public:
  Worker(const BinaryImage &Image, llvm::ArrayRef<va_t> Entries,
         const ExecutableCodeOwnerIndex &Owners,
         const libc::NoReturnTargetIndex &NoReturn, const RegisterModel &Model,
         const ImageNames &Names, const llvm::DenseSet<va_t> &NeverReturns,
         size_t *InstructionBudget = nullptr, WalkStorage *Storage = nullptr,
         ViewRead Request = ViewRead::None)
      : Image(Image), Entries(Entries),
        Layout(Storage ? Storage->PageRegisters : nullptr),
        Registers(Layout.get(Model)), Names(Names), NeverReturns(NeverReturns),
        Storage(Storage),
        PageBudget(singleBodyPage(Image.Arch, Request) ? InstructionBudget
                                                       : nullptr),
        ReturnsNarrow(returnsNarrowNumbers(Image)),
        Explorer(Image, Entries, Owners, NoReturn),
        Evaluator(Registers, Values), Flow(Registers, Values, &Image),
        ParameterReader(Image, Registers, Values),
        Printer(Image, Registers, Values, Names, NeverReturns) {
    Explorer.setRegisters(Model);
    // A code address held as a value may carry the low bits a jump
    // through it clears.
    if (!Entries.empty())
      Values.watch(Entries.front(), Entries.back() | Registers.JumpClears);
    Explorer.setAlsoNeverReturn(&NeverReturns);
    Explorer.setReadBudget(InstructionBudget, Names.ImportReads, Request);
    if (Storage)
      Function = Storage->take(Explorer, Evaluator, Model);
    Explorer.setImportStubs(Names.Bound.ImportStubs);
    Explorer.setStubSlots(&Names.Bound.StubSlots,
                          &Names.Bound.NeverReturningStubs);
    Explorer.setWalk(Registers.ModeByAddress, Registers.GuardsInstructions,
                     Registers.InstructionFollowers, Registers.GuardFlags,
                     Registers.GuardFlagsEnd, Registers.IllegalInstruction);
    Explorer.setFollowsInferredEnds(Registers.FollowsInferredEnds);
    if (Registers.NamesElements) {
      Explorer.keepElementRuns();
      Values.nameElements();
    }
    if (Registers.Vectors.Count) {
      Explorer.setVectorBytes(Registers.Vectors.Stride);
      Evaluator.holdVectorsIn(Registers);
    }
    Evaluator.setImportSlots(&Names);
    Explorer.setReturnPops(Registers.ReturnPops, Registers.TakesNextAddress,
                           Registers.ReturnsCallAddress,
                           Registers.CallAddressAdds,
                           Registers.CallAddressLink);
    Explorer.setResolver(Registers.ResolveTarget, Registers.ModuleRegisterAt,
                         Registers.StackRegisterAt, Registers.ModuleSaveOffset,
                         Registers.ModuleSave != UINT32_MAX
                             ? Registers.cellBytes(Registers.ModuleSave)
                             : 0);
    if (Registers.ModuleAddress || Registers.EntryRegisterAddress ||
        Registers.LinkageSlot)
      Evaluator.setModuleImage(&Image, Names.SharedModule);
    if (Registers.ReadsLiteralsAmongCode)
      Evaluator.setLiterals(&Image, Names.RelocatedAt);
    Evaluator.setFixedBytes(&Image, Names.RelocatedAt);
    if (Registers.OwnAddressTable)
      if (const Section *Table =
              Image.getSectionByName(Registers.OwnAddressTable))
        Evaluator.setOwnAddressTable(&Image, Table->VA,
                                     Table->VA + Table->Size);
    Explorer.setUnfollowedRegisters(Registers.UnfollowedBegin,
                                    Registers.UnfollowedEnd);
  }
  ~Worker() {
    if (Storage)
      Storage->give(std::move(Function));
  }
  /// Readies a worker that served one pass for the next, before which stubs
  /// of imports may have been named and functions found never to return.
  void nextPass() {
    Explorer.setImportStubs(Names.Bound.ImportStubs);
    Explorer.setAlsoNeverReturn(&NeverReturns);
  }
  /// Whether one function has grown the worker's buffers past what the
  /// others need.
  bool outgrown() const {
    return Function.Instructions.capacity() >=
           fast::limits::kRetainedListingInstructions;
  }
  Worker(const Worker &) = delete;
  Worker &operator=(const Worker &) = delete;

  /// What was assumed for a function's computed jumps and found not to
  /// hold: register cells, and frame slots by their offset.
  struct Refused {
    uint64_t Cells = 0;
    llvm::SmallVector<int64_t, 4> Slots;
    bool empty() const { return Cells == 0 && Slots.empty(); }
  };
  /// What a reading learned of a function's computed jumps. The rounds that
  /// found it evaluate a function of many jumps many times over, and what a
  /// later reading finds is most often the same.
  struct JumpFindings {
    Refused NotHeld;
    /// Everything assumed held and nothing found on the way was dropped
    /// again: the function read with what follows known from the start is
    /// what the rounds made it.
    bool Settled = false;
    std::vector<JumpCases> Cases;
    std::vector<va_t> EndingCalls;
    Assumptions Given;
    /// The walk went on after calls that were found never to return.
    bool FollowedEnds = false;
    /// The function could not be read with the cases of a table whose index
    /// nothing checks.
    bool LeavesTablesOpen = false;
  };
  enum class Purpose { Summary, Listing, Walk, EntryCall };
  /// Reads the function at \p Entry: its instructions, its computed jumps
  /// and the code they name, its values, with what \p Facts says of its
  /// callees. False with refusal() set when the route does not take it.
  /// \p Known, when given, is what an earlier reading of the function
  /// learned: this one starts from it, and does not assume again what did
  /// not hold.
  bool read(va_t Entry, const CallFacts &Facts, Purpose Use,
            const JumpFindings *Known = nullptr,
            const KeptWalk *Start = nullptr);
  bool hasRuntimeJump() const {
    return llvm::any_of(Jumps, [](const ResolvedJump &J) {
      return J.Kind == JumpKind::Runtime;
    });
  }
  /// What the last reading learned of the function's computed jumps; null
  /// for most functions, which have none.
  std::unique_ptr<JumpFindings> findings() const {
    const bool Settled = JumpsSettled && NotHeld.empty() &&
                         (!CaseTargets.empty() || !EndingCalls.empty() ||
                          !Given.empty() || FollowedEnds);
    if (!Settled && NotHeld.empty() && !LeavesTablesOpen)
      return nullptr;
    auto Found = std::make_unique<JumpFindings>();
    Found->NotHeld = NotHeld;
    // A first reading may have counted a local store as an argument to a
    // callee not yet read. Its next reading must check the actual words.
    if (RecheckSlots)
      Found->NotHeld.Slots.clear();
    Found->LeavesTablesOpen = LeavesTablesOpen;
    if (Settled) {
      Found->Settled = true;
      Found->Cases = CaseTargets;
      Found->EndingCalls = EndingCalls;
      Found->Given = Given;
      Found->FollowedEnds = FollowedEnds;
    }
    return Found;
  }
  const std::string &refusal() const { return Function.Refusal; }
  /// Walks the function at \p Entry and says in \p Out what its walk alone
  /// shows: the functions it calls or leaves for, the register cells its
  /// operations write, and whether a path of it may return. A computed call,
  /// or a jump whose cases the walk did not find, may do anything. The walk
  /// is kept in \p Kept, as function \p I's, for its first evaluation. True
  /// where the function only jumps on, as the stub of an import does: that
  /// is all there is to read of it, and it was read as readSummary() does.
  bool walkOnly(va_t Entry, const CallFacts &Facts, Summary &Out,
                PairSummary *High, KeptReadings &Kept, size_t I);
  /// Read the function and retain its first-pass facts. Under other facts
  /// than an earlier reading's, what \p Known says did not hold may. Where
  /// \p Kept is given, the function is evaluated from the walk kept there as
  /// function \p I's, if there is one, and its body kept there for the text,
  /// unless a listing could read it otherwise.
  bool readSummary(va_t Entry, const CallFacts &Facts, Summary &Out,
                   PairSummary *High, const JumpFindings *Known = nullptr,
                   KeptReadings *Kept = nullptr, size_t I = 0,
                   bool PreferWalk = false);
  /// Puts \p Kept, the body the first pass read of the function at \p Entry,
  /// in place of a reading, where one with \p Facts of the functions and
  /// slots it calls would evaluate the function to the same. False, changing
  /// nothing, where it might not.
  bool restore(const KeptBody &Kept, va_t Entry, const CallFacts &Facts,
               llvm::ArrayRef<va_t> Callees, llvm::ArrayRef<va_t> SlotCallees);
  /// Whether no path of the function returns once a call of itself is
  /// taken to end its path, and it has such a call.
  bool returnsOnlyThroughItself();
  /// Whether the function or the import's slot that \p S, a jump that leaves
  /// or a call, goes to never returns: by the image's names, or as found of
  /// it.
  bool neverReturnsFrom(const Statement &S) {
    if (S.A != NoValue)
      return false;
    if (S.ThroughSlot)
      return Explorer.neverReturnsThrough(S.Target);
    return S.Kind != StatementKind::ComputedJump &&
           Explorer.neverReturnsFrom(S.Target);
  }
  /// Whether the function saves its argument registers for a variable
  /// argument list: it stores the trailing integer argument cells in its
  /// frame, in order, never reads them back by address, and keeps the
  /// address of the arguments passed on the stack; or it reads every
  /// floating argument cell and does not compute with the last. \p Named is
  /// then how many leading integer argument cells it takes by name.
  bool savesArguments(unsigned &Named) const;
  /// Whether the last floating argument register brings the function a number
  /// it uses. One with a variable argument list and one that keeps every
  /// register for its callers only store the whole register in the frame.
  bool computesWithLastFloat() const;
  /// Whether the function takes the address of a place in its frame: stores
  /// one, passes one on, counts from one what varies, or keeps one in a
  /// register other than those that hold the frame.
  bool pointsIntoFrame() const;
  /// Write the text after analyzeReturns, mapping it to the current walk.
  void print(llvm::StringRef Name, std::string &Text, FastFunctionText *Page,
             FastViewPages::ShortMap *Map,
             const llvm::DenseSet<va_t> *Empty = nullptr);
  bool printedVoid() const { return Printer.printedVoid(); }
  llvm::ArrayRef<va_t> valueResultReads() const {
    return Printer.valueResultReads();
  }
  llvm::ArrayRef<va_t> voidResultReads() const {
    return Printer.voidResultReads();
  }
  /// Analyze the final argument reads with the proposed return convention:
  /// \p Nothing is returned, or \p Bytes of the integer result cell, zero
  /// where nothing says how many.
  void analyzeReturns(const CallFacts &Facts, bool Nothing, unsigned Bytes) {
    Flow.setReturns(Nothing, Facts.stated(Function.Entry), /*Read=*/true,
                    Bytes);
    Flow.analyze(Graph, Body, &Facts, Function.Entry);
    // What a block writes of a register for later ones is read as narrow as
    // they read it.
    if (Flow.narrowWrites(Graph, Body, Values))
      Flow.analyze(Graph, Body, &Facts, Function.Entry);
  }
  /// The argument cells the function last analyzed reads as passed.
  ArgumentShape takes() const { return Flow.parameters(Graph); }
  /// What the body last analyzed does with each integer argument register
  /// it is entered with. With \p Passes given, a whole register it passes
  /// on to a known destination is listed there and read as nothing, and
  /// \p OnlyPassed gets the positions it reads nowhere itself; without,
  /// the facts say what each destination does with what it is passed.
  void readParameters(ParameterFacts &Own, uint8_t *OnlyPassed = nullptr,
                      llvm::SmallVectorImpl<ParameterPass> *Passes = nullptr);
  /// Lists what the calls and jumps to functions of the image give them in
  /// integer argument registers: their strings and other constants but zero,
  /// and where the convention has a caller widen a narrower argument to the
  /// register, everything else. After readParameters().
  void givenArguments(llvm::SmallVectorImpl<fast::GivenArgument> &Given) const;
  /// The low bytes the body last analyzed reads of each integer argument
  /// register, by position, with what the facts say each destination
  /// reads of one passed on: 1, 2 or 4, or zero for the whole register.
  /// \p Printed says the text was just written, which found them. Returns
  /// a bit for each position whose register something reads as the
  /// function was entered with it: the others are read by nothing.
  /// \p Narrowed gets each destination, with whether it is a slot, that
  /// one of the registers is passed on to whole and read at its low bytes.
  uint8_t bytesRead(bool Printed, std::array<uint8_t, kParameterFacts> &Bytes,
                    llvm::SmallVectorImpl<std::pair<va_t, bool>> &Narrowed);
  /// What the function last walked takes off the stack as it returns, and
  /// where it leaves for by a jump, as Summary keeps them.
  void stackEffect(Summary &Out, bool Read) const;
  /// Fills what \p Out says of a value of two registers, for a function
  /// summarize() read.
  void pairEvidence(PairSummary &Out, va_t ThunkSlot) const;
  /// PairSummary::HighArguments of the function last read.
  uint16_t highArguments() const;
  /// Whether \p From and \p To are the ends of a table of functions of the
  /// image, each word of which is one or empty.
  bool isFunctionTable(fast::Value From, fast::Value To) const;
  /// The branch compares the result with the value the other arm
  /// substitutes for it.
  bool selectsResult(uint32_t Id, fast::Value V) const;
  /// Whether \p V loads a complete stack argument as wide as the result cell.
  bool resultStackWord(fast::Value V) const;
  /// Fills in \p Out what \p V, which a way out leaves in the integer
  /// result cell, shows of how many bytes the result has; and that one hands
  /// back what \p Call returned, which the function read.
  void resultShape(fast::Value V, Summary &Out) const;
  void handsBackAgain(const Statement &Call, Summary &Out) const;
  /// Fills what \p Out says of whether the function returns anything, for
  /// a function summarize() read.
  void resultEvidence(Summary &Out);
  /// The first pass treated calls as clobbering the result register. Check
  /// for newly live results once the actual write sets are available.
  void usedResults(const CallFacts &Facts,
                   llvm::SmallVectorImpl<va_t> &Needed) const;
  /// Whether an instruction of a later block reads what the result cell
  /// \p K, as BlockBody::ResultOf numbers them, holds where block \p From
  /// ends, through the blocks that leave it alone. A return that takes it
  /// hands it back instead. \p From itself may be one, around a loop.
  bool readsResultLater(uint32_t From, unsigned K) const;
  /// The place in BlockBody::ResultUses of each cell BlockBody::ResultOf
  /// numbers.
  static constexpr unsigned UseOf[3] = {0, 2, 1};
  /// Fills what \p Out says of what the function returns in its integer
  /// result cell, for a function summarize() read.
  void resultSources(Summary &Out);
  /// The functions the walk shows the function last walked to call or
  /// jump to, as Summary keeps them: what is known of a function that is
  /// left out for what it does.
  void walkedCallees(Summary &Out) const;
  /// Dependencies for reprinting a body that only the listing can read.
  void listedCallees(AddressList &Direct, AddressList &Slots) const;
  /// The words above the address its caller's call returns to that the
  /// function reads or writes, or, where they lie in room the caller keeps
  /// for them, those it reads before it stores to them (incomingWordsRead);
  /// \p Reaches is set where it takes the address of one, or reads one past
  /// the words a call lists. Where \p Widths is given, it says what each
  /// word passes as ArgumentShape::StackWidths does: less than a word where
  /// every access of it starts at its first byte and the widest is
  /// narrower. \p PassedOn, where given, is what incomingWords() says it
  /// passes on where the words lie in such room, and every word elsewhere.
  unsigned stackWords(bool &Reaches, uint64_t *Widths = nullptr,
                      uint32_t *PassedOn = nullptr,
                      uint32_t *Takes = nullptr) const;
  /// Of the words above the address its caller is returned to, bit K the
  /// word K: in \p Read those the function reads on some path from its
  /// start before it stores to them (BlockBody::IncomingRead), and in
  /// \p PassedOn those that reach, as it was passed them, a jump of it
  /// that leaves for another function on some path, as Summary keeps them.
  /// \p Leaves says whether it has such a jump.
  void incomingWords(uint32_t &Read, uint32_t &PassedOn, bool &Leaves) const;
  /// The function's instructions and where each leads, as FastWalk.h
  /// describes.
  void walk(std::string &Text) const;

  const ExploredFunction &function() const { return Function; }
  /// Keep the largest arrays for a second walk of the same entry.
  /// Exchange only scratch space. No decoded instruction, register value,
  /// call assumption or decoder state crosses the pass boundary.
  struct WalkBuffers {
    std::vector<ExploredInstruction> Instructions;
    std::vector<Statement> Statements;
    std::vector<Value> Operands;
  };
  void exchangeBuffers(WalkBuffers &SpareWalkBuffers) {
    Function.Instructions.clear();
    Function.Instructions.swap(SpareWalkBuffers.Instructions);
    Body.Statements.clear();
    Body.Statements.swap(SpareWalkBuffers.Statements);
    Body.Operands.clear();
    Body.Operands.swap(SpareWalkBuffers.Operands);
  }
  /// Flow and the printer read values by number. Release the operations
  /// and any large walk's lookup table before building the text, which only
  /// needs to know of the operations where they leave the frame pointer.
  void finishWalk() {
    countOperations();
    Function.Ops.clear();
    if (Function.Instructions.size() >= fast::limits::kLargeListingInstructions)
      Values.releaseValueIndex();
  }
  bool needsPartialListingNote() const {
    return Function.ShowEntryRegisters || Body.UnverifiedReturn ||
           Body.ConditionalStack || !Function.Gaps.empty() ||
           !Function.FloatingFailure.empty() || !Body.Unknowns.empty() ||
           !Function.MissingStackInputs.empty();
  }
  /// Whether \p S leaves the function for another.
  static bool leavesFor(const Statement &S) {
    return S.Kind == StatementKind::TailCall ||
           S.Kind == StatementKind::RunsInto ||
           (S.Kind == StatementKind::ComputedJump && S.Jump == JumpKind::Tail);
  }
  bool leavesOutSigning() const { return Body.LeavesOutSigning; }
  bool leavesOutChecks() const { return Body.LeavesOutChecks; }

private:
  /// ExploredFunction::FrameBase, from the operations.
  int64_t frameBase() const;
  /// What the walk's marks say of its operations once they are released.
  void countOperations() {
    Function.FrameBase = frameBase();
    Function.Operations = Function.Ops.size();
    Function.Evaluated = Evaluator.seenOperations();
  }
  ReadParts parts() { return {Function, Graph, Values, Body}; }
  /// Whether the function at \p Entry only gives its caller the address it
  /// was called from, in a register a call otherwise keeps: every call of it
  /// is read as that.
  bool givesCallAddress(va_t Entry) const {
    uint64_t Register = 0;
    return Registers.ReturnsCallAddress &&
           Registers.ReturnsCallAddress(Image, Entry, Register);
  }
  /// The walk readRounds() starts from in place of one of its own.
  const KeptWalk *Walked = nullptr;
  /// Whether Function holds that walk, which walkOnly() has just made of a
  /// function that only jumps on.
  bool JustWalked = false;
  KeptRoom Room;
  /// Whether the cases a walk was given did not come out of the values.
  bool GuessFailed = false;
  /// Whether the function walked jumps to an address it computes.
  bool jumpsByValue() const;
  /// Whether that is all it does, as the stub of an import.
  bool onlyJumpsOn() const;
  /// What came of going on with a walk: whether every computed jump has its
  /// cases, whether it went on after a call only a finding says never
  /// returns, and whether a kept copy of it can be gone on with.
  struct WalkedOn {
    bool Closed = false;
    bool Followed = false;
    bool Resumes = false;
  };
  /// Goes on with the walk just made of the function at \p Entry as far as
  /// it can before anything is evaluated: to the cases of its jump tables,
  /// left in CaseTargets, and to the code after the calls only a finding
  /// says never return. The first evaluation starts from there, whether or
  /// not the walk was kept for it.
  WalkedOn walkOn(va_t Entry, const CallFacts &Facts);
  /// Goes on with the walk to the cases of its jump tables, as the code on
  /// the way to each jump shows them, and leaves them in CaseTargets. False
  /// where a computed jump is left without any.
  bool followTables(const CallFacts &Facts);
  /// The cases that code shows of the jump that ends block \p Id of Graph.
  bool guessCases(uint32_t Id, const CallFacts &Facts,
                  std::vector<JumpCase> &Cases);
  /// Whether the listing reads the function just read for its summary as
  /// that did, as far as only the function itself can say.
  bool listsAlike() const;
  /// KeptBody::Facts, of the function at \p Entry that calls these.
  uint64_t factsTaken(const KeptBody &Kept, va_t Entry, const CallFacts &Facts,
                      llvm::ArrayRef<va_t> Callees,
                      llvm::ArrayRef<va_t> SlotCallees);
  /// Says whether the function returns a value on the register stack, where
  /// it has one.
  void setStackResult() {
    if (Registers.RebaseStack)
      Flow.setStackResult(Registers.StackResultsReturned
                              ? static_cast<int8_t>(ReturnsOnStack)
                              : -1);
  }
  bool readBody(va_t Entry, const CallFacts &Facts, Purpose Use,
                const JumpFindings *Known,
                const std::string *FloatingFailure = nullptr);
  /// The rounds of a reading. From what an earlier one found, which
  /// \p Settled is, they end in the first that shows something else. With
  /// \p Guess set they start from a walk gone on with as walkOn() does, the
  /// one kept or one of their own; GuessFailed says that they have to be
  /// made without.
  bool readRounds(va_t Entry, const CallFacts &Facts, Purpose Use,
                  const JumpFindings *Known, const JumpFindings *Settled,
                  const std::string *FloatingFailure, bool Guess);
  void foldKernelBranches();
  bool readIndependentArm(va_t Entry, const CallFacts &Facts,
                          const JumpFindings *Known,
                          const std::string *FloatingFailure = nullptr);
  bool keepEntryCall(const CallFacts &Facts);
  bool readBeforeStackFailure(va_t Entry, const CallFacts &Facts,
                              const JumpFindings *Known,
                              const std::string *FloatingFailure,
                              bool CutShared);
  void refusePageListing() {
    *PageBudget = 0;
    Function.Refusal =
        "the foreground FAST instruction budget cannot cover the listing";
    WalkFailed = true;
  }

  bool FailedFloating = false;
  bool secondOnlyToSelf(const CallFacts &Facts) const;
  void summarize(const CallFacts &Facts, Summary &Out);
  uint8_t unreadKernelInputs(const Summary &Out,
                             const CalleeFacts &Known) const;
  const BinaryImage &Image;
  llvm::ArrayRef<va_t> Entries;
  /// The worker's own copy: how it has the vector registers changes with the
  /// function being read (BlockEvaluator::holdVectorsIn()).
  WorkerRegisters Layout;
  RegisterModel &Registers;
  const ImageNames &Names;
  const llvm::DenseSet<va_t> &NeverReturns;
  WalkStorage *Storage;
  size_t *const PageBudget;
  /// The program is of a language that has numbers narrower than an int of
  /// its own, truth values first, and returns them as such.
  const bool ReturnsNarrow;
  FunctionExplorer Explorer;
  ExploredFunction Function;
  FunctionGraph Graph;
  /// The way to one computed jump of Graph (guessCases()).
  FunctionGraph Way;
  ValueGraph Values;
  BlockEvaluator Evaluator;
  FunctionBody Body;
  FunctionFlow Flow;
  /// What pairEvidence() walks back over, kept from one function to the
  /// next.
  mutable std::vector<uint32_t> PairSeen;
  /// By block, the search of readsResultLater() that last came by it, and
  /// the number of the last one.
  mutable std::vector<uint32_t> LaterSeen;
  mutable uint32_t LaterSearch = 0;
  /// What readParameters() reads the body with, and its scratch: the
  /// body's calls and jumps to named destinations, by statement, and
  /// whether it has an instruction that was skipped or a jump whose
  /// destinations are not all known, which may read anything.
  ParameterReads ParameterReader;
  std::vector<uint8_t> ParameterBytes;
  std::vector<MemoryAccess> ParameterAccesses;
  std::vector<uint32_t> NamedTransfers;
  bool OpaqueBody = false;
  /// Finds NamedTransfers and OpaqueBody for the body last analyzed.
  void findNamedTransfers();
  /// Whether the block that ends with \p S, a jump through a slot, leaves
  /// each argument as the function was passed it, as the linkage code of an
  /// import does, which stands for that import. One that sets an argument
  /// is a function of its own that calls it.
  bool leavesArguments(const Statement &S) const;
  FunctionPrinter Printer;
  /// The loops of the function being printed whose opening line may carry
  /// their test.
  std::vector<fast::LoopTest> LoopTests;
  /// Scratch for the current page, reused by the next function.
  std::vector<std::pair<size_t, va_t>> Marks;
  std::vector<std::pair<va_t, uint32_t>> ByAddress;
  FunctionStructure Structure;
  std::vector<ResolvedJump> Jumps;
  /// Scratch of factsTaken().
  llvm::SmallVector<uint64_t, 64> TakenFacts;
  /// Whether what factsTaken() last gave leaves out words a callee takes on
  /// the stack.
  bool LacksWords = false;
  std::vector<JumpCases> CaseTargets, NewCases;
  std::vector<WalkTarget> NewTargets;
  /// Takes for the cases of \p Jump, which is at \p From, the code that the
  /// run of code it jumps into passes on to.
  void passOn(va_t From, ResolvedJump &Jump) {
    if (Jump.IntoCode)
      for (JumpCase &C : Jump.Targets)
        C.Target = Explorer.passesOnTo({From, C.Target, C.LowBit});
  }
  /// The calls through a register of the function being read that the walk
  /// ends a path at, by the address of their instruction.
  std::vector<va_t> EndingCalls;
  /// What the function being read is evaluated as holding, for a computed
  /// transfer that is not read without it; what was assumed so and found not
  /// to hold, which is not assumed again; and how often the function was
  /// evaluated again for it.
  Assumptions Given;
  Refused NotHeld;
  bool RecheckSlots = false;
  unsigned AssumptionRounds = 0;
  /// The function was read, and each round found all the earlier ones did.
  bool JumpsSettled = false;
  bool FollowedEnds = false;
  /// Whether the last rounds read a table whose index nothing checks, and
  /// whether such tables are left alone.
  bool ReadOpenTable = false;
  bool LeavesTablesOpen = false;
  /// What the function is left out for where nothing assumed for the transfer
  /// that asked is left.
  std::string Unassumed;
  /// Adds to Given the cells and frame slots \p Destination is computed
  /// from that may hold a constant there; false when there are none new.
  bool assume(Value Destination, bool PreferSlots);
  bool WalkFailed = false;
  bool JumpLost = false;
  ReturnStackFailure FailedReturn = ReturnStackFailure::None;
  /// The function returns a value on the register stack, as its reading
  /// of that stack found.
  bool ReturnsOnStack = false;
  /// For returnsOnlyThroughItself: the blocks reached, and those whose
  /// successors are still to be reached.
  std::vector<uint8_t> Reached;
  llvm::SmallVector<uint32_t, 32> Pending;
};

bool Worker::read(va_t Entry, const CallFacts &Facts, Purpose Use,
                  const JumpFindings *Known, const KeptWalk *Start) {
  Explorer.setListing(Use == Purpose::Listing);
  Walked = Start;
  const bool Read = readBody(Entry, Facts, Use, Known);
  Walked = nullptr;
  if (Read)
    return true;
  if (Use != Purpose::Listing || Function.Refusal.empty() || Function.Assembly)
    return false;
  const bool Floating = FailedFloating;
  if (readIndependentArm(Entry, Facts, Known))
    return true;
  if (!Floating || Image.Format != BinaryFormat::COFF ||
      (Image.Arch != Arch::X86 && Image.Arch != Arch::X64))
    return false;
  // No independent exit survived. Retry just this listing with the
  // floating bank opaque, keeping the original reason on either outcome.
  auto Why = std::move(Function.Refusal);
  Explorer.setListing(true);
  if (readBody(Entry, Facts, Use, Known, &Why))
    return true;
  // Opaque floating operands may expose a failing call or a shared
  // continuation. Try the local paths only after the full listing.
  if ((Function.UnprovedStackAt != InvalidVA || Explorer.reachedSharedCode()) &&
      readIndependentArm(Entry, Facts, Known, &Why))
    return true;
  Function.Refusal = std::move(Why);
  return false;
}

bool Worker::readIndependentArm(va_t Entry, const CallFacts &Facts,
                                const JumpFindings *Known,
                                const std::string *FloatingFailure) {
  if (!Explorer.reachedSharedCode())
    return readBeforeStackFailure(Entry, Facts, Known, FloatingFailure, false);

  // Removing shared code can leave a local stack failure.
  // Retry the local boundaries without reintroducing the shared paths.
  // A floating failure still gets its full opaque listing first.
  const bool TryFloating = FailedFloating && !FloatingFailure;
  auto Why = std::move(Function.Refusal);
  Explorer.setListing(true, true);
  bool Read = readBody(Entry, Facts, Purpose::Listing, Known, FloatingFailure);
  // A failure in a shared stream can hide an unrelated local x87
  // failure. Keep the shared boundary closed while reading the local
  // operands again. An originally floating failure still gets its full
  // retry first, so a readable shared path is never shortened here.
  std::string LocalFloating;
  if (!Read && !TryFloating && FailedFloating && !FloatingFailure) {
    LocalFloating = std::move(Function.Refusal);
    FloatingFailure = &LocalFloating;
    Read = readBody(Entry, Facts, Purpose::Listing, Known, FloatingFailure);
  }
  if (!Read &&
      (TryFloating || FailedFloating ||
       !readBeforeStackFailure(Entry, Facts, Known, FloatingFailure, true))) {
    Function.Refusal = std::move(Why);
    return false;
  }
  if (Explorer.reachedSharedCode())
    Function.SharedFailure = std::move(Why);
  return true;
}

static bool canQuoteCall(const ExploredFunction &Function,
                         const ExploredInstruction &Call) {
  return Call.Calls && !Call.CallNeverReturns && !Call.FallsIntoEntry &&
         Call.Leaves == Transfer::None && Function.ExceptionEntries.empty() &&
         !Function.OverlappingStreams;
}

// Only indirect calls can be reproduced byte for byte at a different PC.
static std::optional<std::vector<uint8_t>>
indirectCallBytes(const BinaryImage &Image, const ExploredFunction &Function,
                  const ExploredInstruction &Call) {
  if (Call.Size < 2 || !canQuoteCall(Function, Call))
    return std::nullopt;
  const auto Ops = Function.Ops[Call];
  if (Ops.empty() || Ops.back().Opcode != NdOp::INDIR_CALL)
    return std::nullopt;
  auto Bytes = readImmutableCodeBytes(Image, Call.Address, Call.Size);
  if (!Bytes || (*Bytes)[0] != 0xff || ((*Bytes)[1] & 0x38) != 0x10)
    return std::nullopt;
  return Bytes;
}

// A contradictory cleanup can belong to the first instruction itself.
// Keep only the call, never its guessed arguments or a successor.
bool Worker::keepEntryCall(const CallFacts &Facts) {
  const va_t Entry = Function.Entry;
  const uint32_t I = Function.indexOf(Entry);
  if (I == UINT32_MAX)
    return false;
  const auto &Call = Function.Instructions[I];
  const uint16_t Size = Call.Size;
  std::string Note;
  if (auto Bytes = indirectCallBytes(Image, Function, Call)) {
    Note = x86AssemblyBytes(*Bytes) + " // Indirect call.";
  } else {
    // A displaced callee rules out replaying the continuation. Preserve
    // the decoded destination only if it agrees with the original rel32.
    if (Size != 5 || !canQuoteCall(Function, Call) || Call.Target == Entry ||
        !Facts.UnbalancedStack.contains(Call.Target))
      return false;
    const auto Ops = Function.Ops[Call];
    if (Ops.empty() || Ops.back().Opcode != NdOp::CALL ||
        Ops.back().NumInputs != 1 ||
        Function.Ops.expand(Call, Ops.back()).Inputs[0] !=
            NdVar::cst(Call.Target, 4))
      return false;
    auto Code = readImmutableCodeBytes(Image, Entry, Size);
    if (!Code || Code->front() != 0xe8)
      return false;
    const uint32_t Delta = llvm::support::endian::read32le(Code->data() + 1);
    if (static_cast<uint32_t>(Entry + Size + Delta) != Call.Target)
      return false;
    Note = "__asm__(\"call 0x" + llvm::utohexstr(Call.Target) +
           "\"); // Direct call.";
  }

  auto Why = std::move(Function.Refusal);
  Function.clear();
  Function.Entry = Entry;
  auto &Stop = Function.Instructions.emplace_back();
  Stop.Address = Entry;
  Stop.Size = Size;
  Stop.Gap = true;
  Stop.Leaves = Transfer::Stop;
  Function.Ops.append(Stop, {});
  Function.RuntimeNotes[Entry] = Note + " Incomplete path, " + Why + ".";
  Function.Gaps[Entry].Reason = std::move(Why);
  return true;
}

bool Worker::readBeforeStackFailure(va_t Entry, const CallFacts &Facts,
                                    const JumpFindings *Known,
                                    const std::string *FloatingFailure,
                                    bool CutShared) {
  if (Image.Arch != Arch::X86 || Image.Format != BinaryFormat::COFF ||
      Function.UnprovedStackAt == InvalidVA)
    return false;
  if (Function.UnprovedStackAt == Entry && !FailedFloating && !FloatingFailure)
    return readBody(Entry, Facts, Purpose::EntryCall, Known);
  const bool IntegerStack = !FailedFloating;
  const bool Large =
      Function.Instructions.size() >= fast::limits::kLargeListingInstructions;
  bool KeepStackWork = IntegerStack;
  bool CutReturn = false;
  llvm::SmallVector<va_t, 2> StackCutPoints;
  llvm::SmallVector<std::string, 2> Reasons;
  // Require effects from the shortened listing itself. A bare return on
  // another arm cannot justify discarding an unverified return.
  const auto HasIndependentWork = [&] {
    if (IntegerStack && Body.hasIndependentEffect(Values, KeepStackWork))
      return true;
    if (KeepStackWork && CutReturn && Body.FirstExposedSlot < 0)
      return true;
    const auto FrameWord = [&](const Statement &S, int64_t Offset) {
      if (S.Kind != StatementKind::Store || S.Space ||
          S.Size != Registers.AddressBytes || !Values.isStack(S.A) ||
          Values.stackOffset(S.A) != Offset)
        return false;
      const ValueNode &Word = Values.node(S.B);
      return Values.isConstant(S.B) ||
             (Word.Kind == ValueKind::Entry && Word.B == S.Block &&
              Word.Size == S.Size && Word.A != Registers.StackPointer);
    };
    // A lone word or a run of register saves can be just frame setup.
    // A literal or an incoming argument among contiguous full words
    // gives a value to show. No store proves the callee consumes it.
    if (IntegerStack && !CutReturn) {
      const int64_t Slot = -int64_t(Registers.AddressBytes);
      uint32_t Block = NoBlock;
      int64_t Next = Slot;
      bool Literal = false, Argument = false;
      for (const auto &S : Body.Statements) {
        if (S.Block == Block && (Literal || Argument) && Next < 2 * Slot &&
            S.Kind == StatementKind::Gap &&
            llvm::is_contained(StackCutPoints, S.Address)) {
          // Keep these writes visible even though the replay stops
          // before the call. They establish no calling convention.
          if (Argument)
            Body.FirstExposedSlot =
                std::min(Body.FirstExposedSlot, Next - Slot);
          return true;
        }
        if (Block != S.Block || !FrameWord(S, Next)) {
          if (!FrameWord(S, Slot)) {
            Block = NoBlock;
            continue;
          }
          Block = S.Block;
          Next = Slot;
          Literal = Argument = false;
        }
        const ValueNode &Word = Values.node(S.B);
        Literal |= Values.isConstant(S.B);
        Argument |= Graph.Order.size() == 1 && Word.Kind == ValueKind::Entry &&
                    !Registers.CallPreserved[Word.A] &&
                    llvm::is_contained(Registers.IntegerArguments, Word.A);
        Next += Slot;
      }
    }
    return llvm::any_of(Body.Statements, [&](const Statement &S) {
      if (S.Kind == StatementKind::Gap &&
          llvm::is_contained(StackCutPoints, S.Address))
        return IntegerStack && S.Block == Body.BeforeCall.Block;
      // The disputed call is outside this prefix. Earlier calls have
      // passed the prefix's own checks, with cleanup still symbolic
      // where necessary.
      if (IntegerStack && S.Kind == StatementKind::Call)
        return true;
      if (CutReturn)
        return false;
      return S.Kind == StatementKind::Return ||
             S.Kind == StatementKind::TailCall ||
             S.Kind == StatementKind::RunsInto ||
             S.Kind == StatementKind::Stop ||
             S.Kind == StatementKind::ComputedJump;
    });
  };
  // Independent paths can each expose a different contradiction. Rebuild
  // from the entry with all previous stops, never reusing failed equations.
  size_t Remaining = fast::limits::kListingStackReplayInstructions;
  for (;;) {
    const va_t Before = Function.UnprovedStackAt;
    if (Before == InvalidVA || Before == Entry || Graph.Entry == NoBlock ||
        llvm::is_contained(StackCutPoints, Before) ||
        StackCutPoints.size() == fast::limits::kMaxListingStackCuts ||
        (!StackCutPoints.empty() &&
         (FailedFloating || !IntegerStack || Large ||
          Function.Instructions.size() > Remaining ||
          Function.Instructions.size() >=
              fast::limits::kLargeListingInstructions)))
      break;
    Remaining -= std::min(Remaining, Function.Instructions.size());
    const uint32_t Index = Function.indexOf(Before);
    if (Index == UINT32_MAX)
      break;
    const Block &Start = Graph.Blocks[Graph.Entry];
    if (FailedFloating && Index >= Start.First &&
        Index - Start.First < Start.Count)
      break;
    KeepStackWork &= Evaluator.hasUnbalancedCallee() ||
                     FailedReturn == ReturnStackFailure::Displaced;
    CutReturn |= FailedReturn != ReturnStackFailure::None;
    const bool CutCall = Function.Instructions[Index].Calls;
    // A register-based pointer read is an independent effect even
    // after a straight prefix of saves. A register call has no load,
    // and a fixed slot can be an import with its own call evidence.
    std::optional<std::vector<uint8_t>> MemoryCall;
    if (IntegerStack && !CutReturn && StackCutPoints.empty() &&
        !FloatingFailure && !CutShared && Index >= Start.First &&
        Index - Start.First < Start.Count) {
      MemoryCall =
          indirectCallBytes(Image, Function, Function.Instructions[Index]);
      if (MemoryCall) {
        const uint8_t ModRM = (*MemoryCall)[1];
        const unsigned Mode = ModRM >> 6;
        const unsigned Base = (ModRM & 7) == 4 && MemoryCall->size() > 2
                                  ? (*MemoryCall)[2] & 7
                                  : ModRM & 7;
        if (Mode == 3 || (!Mode && Base == 5))
          MemoryCall.reset();
      }
    }
    StackCutPoints.push_back(Before);
    Reasons.push_back(std::move(Function.Refusal));
    // An interior cut on an x87 failure would preempt the opaque retry
    // that can retain the rest of the overlapping instruction stream.
    Explorer.setListing(true, CutShared, StackCutPoints,
                        /*AllowInteriorStackStops=*/IntegerStack);
    if (!readBody(Entry, Facts, Purpose::Listing, Known, FloatingFailure))
      continue;
    const auto Boundary = Function.Gaps.find(Before);
    if (Boundary == Function.Gaps.end())
      break;
    // The prefix and the memory read have independent evidence. Keep
    // the call even when the replay also exposed incoming stack words.
    const bool Independent = HasIndependentWork();
    auto &Insns = Function.Instructions;
    const bool SingleStop =
        Graph.Order.size() == 1 && !Function.OverlappingStreams &&
        Function.MissingInstructions == 1 && StackCutPoints.size() == 1 &&
        Boundary->second.StackBoundary && !Insns.empty() &&
        Insns.back().Address == Before && !Insns.back().Size &&
        Insns.back().Gap;
    if (MemoryCall && SingleStop) {
      Insns.back().Size = static_cast<uint16_t>(MemoryCall->size());
      --Function.MissingInstructions;
      Function.RuntimeNotes[Before] = x86AssemblyBytes(*MemoryCall) +
                                      " // Indirect call. Incomplete path, " +
                                      Reasons.front() + ".";
    } else if (!Independent) {
      if (!IntegerStack || !SingleStop)
        break;
      if (CutCall && !CutReturn)
        Body.recordIncomingCopy(Function, Values, Registers, KeepStackWork);
      // Check the actual stack position in the replay, independently
      // of the instruction at which the original evaluation failed.
      int64_t Advance = 0;
      for (const auto &Out : Body.outs(Body.Blocks[Graph.Entry]))
        if (Out.Cell == Registers.StackPointer && Values.isStack(Out.V))
          Advance = Values.stackOffset(Out.V);
      if (Body.BeforeCall.Block == NoBlock &&
          (!KeepStackWork || Advance <= 0 ||
           (!CutReturn && Body.Outs.size() != 1)))
        break;
      if (Advance > 0)
        Reasons.front() = "stack pointer advanced by " +
                          std::to_string(Advance) + " bytes, " +
                          Reasons.front();
    }
    for (size_t I = 0; I < StackCutPoints.size(); ++I) {
      const auto Gap = Function.Gaps.find(StackCutPoints[I]);
      if (Gap != Function.Gaps.end() && Gap->second.StackBoundary)
        Gap->second.Reason = std::move(Reasons[I]);
    }
    return true;
  }
  if (!Reasons.empty())
    Function.Refusal = std::move(Reasons.front());
  return false;
}

bool Worker::readBody(va_t Entry, const CallFacts &Facts, Purpose Use,
                      const JumpFindings *Known,
                      const std::string *FloatingFailure) {
  LeavesTablesOpen = Known && Known->LeavesTablesOpen;
  // Nothing is known of a function a summary reads for the first time: what
  // its walk guesses of its computed jumps is tried first.
  const bool Guess = Use == Purpose::Summary && !Known;
  if ((Known && Known->Settled && !FloatingFailure &&
       Use != Purpose::EntryCall &&
       readRounds(Entry, Facts, Use, Known, Known, nullptr, false)) ||
      readRounds(Entry, Facts, Use, Known, nullptr, FloatingFailure, Guess) ||
      (GuessFailed && readRounds(Entry, Facts, Use, Known, nullptr,
                                 FloatingFailure, /*Guess=*/false)))
    return true;
  // The cases found for a table whose index nothing checks have to read as
  // one function. Where they do not, its jump goes where nothing is known.
  if (!ReadOpenTable)
    return false;
  LeavesTablesOpen = true;
  return readRounds(Entry, Facts, Use, Known, nullptr, FloatingFailure,
                    /*Guess=*/false);
}

bool Worker::readRounds(va_t Entry, const CallFacts &Facts, Purpose Use,
                        const JumpFindings *Known, const JumpFindings *Settled,
                        const std::string *FloatingFailure, bool Guess) {
  FailedFloating = JumpLost = GuessFailed = ReadOpenTable = false;
  JumpsSettled = FollowedEnds = false;
  FailedReturn = ReturnStackFailure::None;
  ReturnsOnStack = false;
  // What was said of the function read before this one.
  Flow.setReturns(false);
  // As a function it would be written doing nothing.
  if (givesCallAddress(Entry)) {
    Function.clear();
    Function.Entry = Entry;
    Function.Refusal =
        Registers.CallAddressAdds
            ? "it only adds the address it was called from to a register"
            : "it only gives its caller the address it was called from, in "
              "a register";
    WalkFailed = false;
    return false;
  }
  EndingCalls.clear();
  CaseTargets.clear();
  Given = Assumptions();
  NotHeld = Known && Use != Purpose::Summary ? Known->NotHeld : Refused();
  RecheckSlots = false;
  AssumptionRounds = 0;
  if (Settled) {
    EndingCalls = Settled->EndingCalls;
    Given = Settled->Given;
  }
  Evaluator.setAssumptions(Given.empty() ? nullptr : &Given);
  Explorer.setEndingCalls(EndingCalls);
  if (Use == Purpose::EntryCall) {
    if (!keepEntryCall(Facts))
      return false;
    Use = Purpose::Listing;
  } else if (const KeptWalk *Walk = std::exchange(Walked, nullptr)) {
    Walk->restore(Function, Storage->templates(), Room.Items);
    Explorer.resume(Function, Walk->Ends);
    FollowedEnds = Walk->FollowedEnds;
    CaseTargets = Walk->Cases;
  } else if (!(Guess && std::exchange(JustWalked, false))) {
    const size_t Before = PageBudget ? *PageBudget : 0;
    Explorer.explore(Entry, Function);
    // The page needs a positive balance after the listing too. Stop a
    // proved miss before building a graph or evaluating either pass.
    if (Guess && PageBudget && Function.Instructions.size() >= *PageBudget &&
        repeatsPageWalk(Function, Before - *PageBudget)) {
      refusePageListing();
      return false;
    }
    // As the walk that is not kept did.
    if (Guess && !onlyJumpsOn())
      FollowedEnds = walkOn(Entry, Facts).Followed;
  }
  // Until the values bear them out, the cases a walk went on to are a guess.
  // Where they do not, or the reading ends early, it is made without them.
  bool Guessed = Guess && !CaseTargets.empty();
  if (Settled) {
    CaseTargets = Settled->Cases;
    NewTargets.clear();
    for (const JumpCases &Jump : CaseTargets)
      for (const JumpCase &C : Jump.second)
        NewTargets.push_back({Jump.first, C.Target, C.LowBit});
    Explorer.extend(Function, NewTargets);
    FollowedEnds =
        Settled->FollowedEnds && Explorer.followInferredEnds(Function);
  }
  WalkFailed = !Function.Refusal.empty();
  if (Function.Refusal.empty() && Function.UsesUnfollowed &&
      !Registers.RebaseStack)
    Function.Refusal = std::string("it uses ") + Registers.Unfollowed;
  // Read the function, say what its computed jumps are, read the code its
  // jump tables name, and again until nothing is new.
  va_t OpenDispatch = InvalidVA;
  bool FollowEnds = true;
  // Whether each round found all that the ones before it did.
  bool Grows = true;
  // A call may keep its original fallthrough when its target cannot be
  // proved. Keep those requests separate from a jump's required ones.
  uint64_t ForCalls = 0;
  const auto RetryTarget = [&](Value Destination, bool ForCall = false) {
    const uint64_t Before = Given.Cells;
    if (Destination == NoValue ||
        AssumptionRounds >= fast::limits::kMaxAssumptionRounds ||
        !assume(Destination, /*PreferSlots=*/ForCall))
      return false;
    if (ForCall)
      ForCalls |= Given.Cells & ~Before;
    ++AssumptionRounds;
    Evaluator.setAssumptions(&Given);
    return true;
  };
  const auto BuildGraph = [&]() {
    Graph.build(Function, CaseTargets);
    // A register stack's registers named in the order control reaches
    // them, as they are read; and what it holds where the function leaves,
    // which its calls change even where nothing else of it uses the stack.
    if (Registers.RebaseStack) {
      if (FloatingFailure) {
        Function.FloatingFailure = *FloatingFailure;
        if (!listUnplacedX87(Function, Image, Registers, Facts)) {
          Function.Refusal = *FloatingFailure;
          return false;
        }
      } else if (!Registers.RebaseStack(Function, Graph, &Facts,
                                        Registers.hasStackInputSlot(),
                                        Use == Purpose::Listing, ReturnsOnStack,
                                        Function.Refusal)) {
        FailedFloating = true;
        return false;
      }
      setStackResult();
      if (ReturnsOnStack && !Registers.StackResultsReturned) {
        Function.Refusal = std::string("it returns a value on ") +
                           Registers.Unfollowed +
                           ", which the text does "
                           "not write";
        return false;
      }
    }
    if (Registers.KeepsConvention) {
      const std::string *Name = Names.functionAt(Function.Entry);
      if (!Registers.KeepsConvention(Function, Name ? *Name : "", Image,
                                     Function.Refusal))
        return false;
    }
    if (Registers.SettleGraph &&
        !Registers.SettleGraph(Function, Graph, Image, Function.Refusal))
      return false;
    return true;
  };
  unsigned TableRounds = 0;
  bool SameGraph = false;
  while (Function.Refusal.empty()) {
    // A new walk changes the code or edges. A different assumption
    // changes only the values and leaves the operation marks intact.
    const bool Repeat = std::exchange(SameGraph, false);
    if (!Repeat && !BuildGraph())
      break;
    const bool Read =
        Repeat ? Evaluator.reevaluate(Function.Refusal)
               : Evaluator.evaluate(Function, Graph, &Facts, Body,
                                    Function.Refusal, Use == Purpose::Listing);
    if (!Read) {
      FailedReturn = Evaluator.returnStackFailure();
      Function.UnprovedStackAt = Evaluator.unprovedStackAt();
      // None of the assumptions about the transfer target held.
      if (Function.Refusal.empty()) {
        NotHeld.Cells |= Evaluator.droppedCells();
        if (!Settled && (ForCalls & Evaluator.droppedCells())) {
          Given = Assumptions();
          Evaluator.setAssumptions(nullptr);
          SameGraph = true;
          continue;
        }
        Function.Refusal = Unassumed;
      }
      break;
    }
    normalizeFrameByteStores(Image, Registers, Names, Graph, Body, Values);
    // What the evaluation was given to assume has to hold of the values
    // it made. A cell is checked around its loops by the evaluation, which
    // went on without the ones that failed. A slot is checked by every
    // store, call and frame address of the function; where one fails, the
    // function is evaluated again without that slot. Every remaining
    // slot has to pass the checks again on the new body.
    if (!Given.empty()) {
      Given.LostAt = Evaluator.lostAt();
      NotHeld.Cells |= Evaluator.droppedCells();
      Given.Cells &= ~NotHeld.Cells;
      if (!Given.Slots.empty()) {
        Flow.analyze(Graph, Body, &Facts, Function.Entry);
        if (auto Bad =
                Flow.unprovedSlot(Graph, Body, Given.Slots, RecheckSlots)) {
          if (Settled)
            return false;
          NotHeld.Slots.push_back(Given.Slots[*Bad].Offset);
          Given.Slots.erase(Given.Slots.begin() + *Bad);
          SameGraph = true;
          continue;
        }
      }
    }
    if (Settled && !NotHeld.empty())
      return false;
    // A call through a register that the values show to be a direct call of
    // something that never returns ends its path, which the walk did not
    // know: the function is walked again from its start with that said.
    // A call the walk went on after, to the code the compiler put after
    // it, is one the walk knew of.
    const size_t Known = EndingCalls.size();
    bool RecheckCall = false;
    for (const auto &[I, S] : llvm::enumerate(Body.Statements)) {
      if (S.Kind != StatementKind::Call || S.NeverReturns)
        continue;
      if (S.A != NoValue) {
        // A fallthrough into the next procedure can give this function
        // all its parameters. Padding may put that fallthrough on a
        // later instruction in the same block. A call through the image's
        // address table can also have a saved base earlier in the code.
        // Only a proved no-return target can remove either continuation.
        if (!Settled && !RecheckCall) {
          const bool FallsIntoNext =
              I + 1 < Body.Statements.size() &&
              Body.Statements[I + 1].Kind == StatementKind::RunsInto &&
              Body.Statements[I + 1].Block == S.Block;
          if (FallsIntoNext || Evaluator.mayReadAddressTable(S))
            RecheckCall = RetryTarget(S.A, /*ForCall=*/true);
        }
        continue;
      }
      if ((S.ThroughSlot
               ? Explorer.neverReturnsThrough(S.Target)
               : Explorer.neverReturnsFrom(S.Target, S.BoundModuleImport)) &&
          !llvm::is_contained(Function.FollowedCalls, S.Address))
        EndingCalls.push_back(S.Address);
    }
    if (EndingCalls.size() != Known) {
      if (Settled)
        return false;
      const va_t Site = EndingCalls.back();
      llvm::sort(EndingCalls);
      Explorer.setEndingCalls(EndingCalls);
      // At a procedure boundary the walk already stopped at the call,
      // including its delay slot. Neither exit has a successor in this
      // graph. Rebuild the values without the apparent tail call, keeping
      // only a walk that has no speculative edges or target tables.
      if (EndingCalls.size() == Known + 1 && !Guessed && !FollowedEnds &&
          Grows && CaseTargets.empty() && isMIPS(Image.Arch) &&
          !Registers.RebaseStack && !Registers.SettleGraph &&
          !Function.Instructions.empty()) {
        auto &Last = Function.Instructions.back();
        if (Last.Calls && Last.Address == Site && Last.FallsIntoEntry) {
          Last.FallsIntoEntry = false;
          Last.CallNeverReturns = true;
          SameGraph = true;
          continue;
        }
      }
      Guessed = false;
      Grows = true;
      FollowedEnds = false;
      Explorer.explore(Entry, Function);
      WalkFailed = !Function.Refusal.empty();
      if (Function.Refusal.empty() && Function.UsesUnfollowed &&
          !Registers.RebaseStack)
        Function.Refusal = std::string("it uses ") + Registers.Unfollowed;
      CaseTargets.clear();
      continue;
    }
    if (RecheckCall) {
      SameGraph = true;
      continue;
    }
    resolveComputedJumps(Image, Registers, Names, Graph, Body, Values, Function,
                         Jumps, &Facts, !LeavesTablesOpen);
    NewCases.clear();
    NewTargets.clear();
    bool Again = false;
    for (ResolvedJump &Jump : Jumps) {
      ReadOpenTable |= Jump.OpenTable;
      const Statement &S = Body.Statements[Jump.Statement];
      // The reader can show a runtime transfer. It supplies no summary
      // to callers and no closed list of successors to the walk checker.
      if (Jump.Kind == JumpKind::Unresolved ||
          (Jump.Kind == JumpKind::Runtime && Use != Purpose::Listing)) {
        if (Settled)
          return false;
        // A destination of no form a jump table has may be computed from
        // a register whose constant was not followed around a loop, or
        // from a slot of the frame the constant was kept in: the function
        // is evaluated again with those taken to hold it.
        if (Jump.Unmatched && RetryTarget(S.A)) {
          Unassumed = "the computed jump at 0x" + llvm::utohexstr(S.Address) +
                      ": " + Jump.Why;
          Again = true;
          break;
        }
        // A loop the jump is read in gave up what it asked for, and nothing
        // more is there to ask for: as where nothing it asked for is left,
        // the function is read as it was before the jump asked.
        if (const uint64_t Refused =
                Evaluator.refusedGivenCells() & Given.Cells & ~ForCalls;
            Jump.Unmatched && Refused) {
          NotHeld.Cells |= Refused;
          Function.Refusal = Unassumed;
          break;
        }
        if (Use == Purpose::Listing && Jump.OpenTarget) {
          // Keep the destination, with no guessed cases or call contract.
          // Only the final round contributes diagnostics to the listing.
          Jump.Kind = JumpKind::Runtime;
          continue;
        }
        Function.Refusal = "the computed jump at 0x" +
                           llvm::utohexstr(S.Address) + ": " + Jump.Why;
        JumpLost = Jump.LeftByCall;
        break;
      }
      // Another entry is not a local case. Keep its original selector
      // value on the runtime arm, without claiming it is a tail call.
      // Indices on the remaining local cases must not be renumbered.
      if (Use == Purpose::Listing && Image.Arch == Arch::X86 &&
          Image.Format == BinaryFormat::COFF && S.A != NoValue &&
          !Jump.Targets.empty()) {
        // Adding these edges invalidated the proof for this dispatch.
        // Keep the machine operand and discard the unverified cases.
        if (S.Address == OpenDispatch) {
          Jump.Kind = JumpKind::Runtime;
          Jump.OpenTarget = true;
          Jump.Index = NoValue;
          Jump.Targets.clear();
          Jump.Why = "jump table no longer verified after following its cases";
          continue;
        }
        const size_t Before = Jump.Targets.size();
        llvm::erase_if(Jump.Targets, [&](const JumpCase &C) {
          return Explorer.startsAnotherFunction(C.Target);
        });
        if (Before != Jump.Targets.size()) {
          Jump.Kind = JumpKind::Runtime;
          Jump.OpenTarget = true;
          Jump.Why = "destination at another function entry";
        }
      }
      if (!Jump.Targets.empty()) {
        // A transfer into another routine's interior can be followed in
        // the listing, but its live registers do not prove arguments of
        // this entry. Keep that evidence out of callers' summaries.
        if (Use == Purpose::Summary && Jump.Index == NoValue &&
            !Explorer.inEntryRange(Jump.Targets.front().Target)) {
          Function.Refusal = "it continues in a shared instruction sequence";
          break;
        }
        passOn(S.Address, Jump);
        for (const JumpCase &C : Jump.Targets)
          NewTargets.push_back({S.Address, C.Target, C.LowBit});
        NewCases.emplace_back(S.Address, std::move(Jump.Targets));
      }
    }
    if (!Function.Refusal.empty())
      break;
    // By address: what a jump's cases add changes the order control reaches
    // the others in, and says nothing new of them.
    llvm::sort(NewCases, llvm::less_first());
    if (Again)
      continue;
    if (Settled) {
      if (NewCases != CaseTargets)
        return false;
      // The rounds that found it end where this one does.
      Settled = nullptr;
    }
    if (Guessed && !llvm::all_of(CaseTargets, [&](const JumpCases &Earlier) {
          return llvm::is_contained(NewCases, Earlier);
        }))
      break;
    Guessed = false;
    if (NewCases == CaseTargets) {
      // Nothing is new. What a call comes back to could not be read, and
      // the values did not show that call to stay away.
      if (Function.Unread != InvalidVA) {
        Function.Refusal = Function.UnreadWhy;
        WalkFailed = true;
        break;
      }
      // With the function's computed jumps known, the walk goes on after
      // the calls only a finding says never return, to the code the
      // compiler put after them, and the function is read again.
      const size_t Gaps = Function.Gaps.size();
      if (FollowEnds && Explorer.followInferredEnds(Function)) {
        // What cannot be read is no code the compiler put there: the calls
        // end their paths, as they were found to. A listing notes such a
        // place and goes on, where any other reading leaves the function
        // out.
        FollowedEnds = Function.Refusal.empty() && Function.Gaps.size() == Gaps;
        if (!FollowedEnds) {
          FollowEnds = Grows = false;
          CaseTargets.clear();
          Explorer.explore(Entry, Function);
        }
        WalkFailed = !Function.Refusal.empty();
        if (WalkFailed)
          break;
        continue;
      }
      // The paths the walk ended at calls by earlier values of the
      // function: the values it has now have to say the same of each.
      bool Confirmed = true;
      for (const Statement &S : Body.Statements)
        if (S.Kind == StatementKind::Call && S.NeverReturns &&
            std::binary_search(EndingCalls.begin(), EndingCalls.end(),
                               S.Address) &&
            !(S.A == NoValue &&
              (S.ThroughSlot ? Explorer.neverReturnsThrough(S.Target)
                             : Explorer.neverReturnsFrom(
                                   S.Target, S.BoundModuleImport)))) {
          // A switch case can restore the target's base from the frame.
          // Recheck the saved value on every path, just as for a computed
          // jump. The earlier finding alone cannot end this call.
          std::string Why = "the call at 0x" + llvm::utohexstr(S.Address) +
                            " goes to different places by different paths";
          if (RetryTarget(S.A)) {
            Unassumed = std::move(Why);
            Again = true;
            break;
          }
          Function.Refusal = std::move(Why);
          Confirmed = false;
          break;
        }
      if (Again)
        continue;
      if (!Confirmed)
        break;
      // ARM64EC passes a variadic call's integer arguments in four
      // registers and the rest on the stack, x4 pointing at them; the route
      // reads calls by the Windows ARM64 rules, which pass eight.
      if (Image.HybridMachine && Image.Arch == Arch::AArch64)
        for (const Statement &S : Body.Statements) {
          if ((S.Kind != StatementKind::Call &&
               S.Kind != StatementKind::TailCall) ||
              S.A != NoValue)
            continue;
          const CalleeFacts *Callee = Facts.find(S.Target, S.ThroughSlot);
          if (!Callee || !Callee->Variadic ||
              !llvm::any_of(
                  Image.HybridCodeRanges, [&](const HybridCodeRange &Range) {
                    return Range.Kind == HybridCodeKind::Arm64EC &&
                           S.Address >= Range.Start && S.Address < Range.End;
                  }))
            continue;
          Function.Refusal =
              "the variadic call at 0x" + llvm::utohexstr(S.Address) +
              " passes its arguments as ARM64EC does: four registers, then "
              "the stack through x4, which the route does not read";
          Confirmed = false;
          break;
        }
      if (!Confirmed)
        break;
      for (const ResolvedJump &Jump : Jumps) {
        Statement &S = Body.Statements[Jump.Statement];
        S.Jump = Jump.Kind;
        if (Jump.OpenTarget)
          Function.Gaps[S.Address].Reason = Jump.Why;
        else if (Jump.Describe)
          Function.RuntimeNotes[S.Address] = Jump.Why;
        if (Jump.Kind == JumpKind::Table || Jump.Kind == JumpKind::Runtime)
          S.B = Jump.Index;
      }
      if (Image.Arch == Arch::SPU) {
        Flow.analyze(Graph, Body, &Facts, Function.Entry);
        // Keep broader inputs out of summaries and respect declared
        // signatures. A register save can be shown as machine state
        // even when a caller was not known to pass every saved word.
        if (spuArguments(Flow, Graph.Entry).needsWiderSignature(Registers)) {
          const auto View =
              Use == Purpose::Listing && !Facts.find(Function.Entry, false)
                  ? spuLeafEntryView(Function, Graph, Image)
                  : SPUEntryView::Unavailable;
          if (View == SPUEntryView::Unavailable ||
              (View == SPUEntryView::Parameters &&
               Facts.ScalarSPUCallees.contains(Function.Entry))) {
            Function.Refusal =
                "it reads words outside the scalar SPU arguments";
            break;
          }
          Function.ShowEntryRegisters = View == SPUEntryView::Registers;
        }
      }
      if (Image.Arch == Arch::AArch64 && Image.AArch64LinuxKernel)
        foldKernelBranches();
      JumpsSettled = Grows;
      if (Names.Fixed)
        Names.Fixed->mark(Values, Body);
      return true;
    }
    // Re-evaluating the same edges to prove a transfer does not expose
    // another table. Only a new set of targets consumes a table round.
    if (TableRounds++ == fast::limits::kMaxJumpTableRounds) {
      Function.Refusal = "its jump tables kept naming new code";
      break;
    }
    // The only table in the graph can add a path that bypasses its
    // guard or changes its base. Removing the edges alone can bring
    // the table back, or leave instruction marks from discarded cases.
    // Replay once from the entry with this dispatch open. Do not carry
    // over speculative registers, inferred stops or other tables.
    if (Use == Purpose::Listing && Image.Arch == Arch::X86 &&
        Image.Format == BinaryFormat::COFF && OpenDispatch == InvalidVA &&
        CaseTargets.size() == 1 && NewCases.empty() && Jumps.size() == 1 &&
        Jumps.front().Kind == JumpKind::Runtime && Jumps.front().OpenTarget &&
        Given.empty() && EndingCalls.empty() &&
        Body.Statements[Jumps.front().Statement].Address ==
            CaseTargets.front().first &&
        Body.Statements[Jumps.front().Statement].A != NoValue) {
      OpenDispatch = CaseTargets.front().first;
      Grows = false;
      CaseTargets.clear();
      Explorer.explore(Entry, Function);
    } else {
      Grows &= !FollowedEnds &&
               llvm::all_of(CaseTargets, [&](const JumpCases &Earlier) {
                 return llvm::is_contained(NewCases, Earlier);
               });
      CaseTargets.swap(NewCases);
      Explorer.extend(Function, NewTargets);
    }
    WalkFailed = !Function.Refusal.empty();
    if (Function.Refusal.empty() && Function.UsesUnfollowed &&
        !Registers.RebaseStack)
      Function.Refusal = std::string("it uses ") + Registers.Unfollowed;
  }
  GuessFailed = Guessed;
  return false;
}

// A listing starts without what an earlier reading assumed in vain, and
// drops the cases of a jump that lead into another function where the
// format's code is known to share its parts.
// A selector written before a conditional jump can make one arm
// impossible. Keep it out of the backwards result walk and the listing.
// The jump targets and the evaluation's inputs have been checked by now.
void Worker::foldKernelBranches() {
  if (Function.OverlappingStreams || !Function.Gaps.empty() ||
      !CaseTargets.empty() || !Jumps.empty())
    return;
  llvm::SmallVector<fast::FunctionGraph::Choice, 4> Selected;
  for (uint32_t Id : Graph.Order) {
    const Block &B = Graph.Blocks[Id];
    if (B.Taken == NoBlock || B.Next == NoBlock || B.CaseCount)
      continue;
    BlockBody &R = Body.Blocks[Id];
    const auto Ops = Body.statements(R);
    if (Ops.empty() || Ops.back().Kind != StatementKind::Branch)
      continue;
    if (auto C = Values.asConstant(Ops.back().A)) {
      Selected.push_back({Id, *C != 0});
      // Leave statement indices stable, including those of later calls.
      --R.StatementCount;
    }
  }
  if (!Selected.empty())
    Graph.build(Function, CaseTargets, /*SplitGaps=*/false, Selected);
}

bool Worker::listsAlike() const {
  return NotHeld.empty() && !Registers.LinkageSlot &&
         (Jumps.empty() || Image.Arch != Arch::X86 ||
          Image.Format != BinaryFormat::COFF);
}

uint64_t Worker::factsTaken(const KeptBody &Kept, va_t Entry,
                            const CallFacts &Facts,
                            llvm::ArrayRef<va_t> Callees,
                            llvm::ArrayRef<va_t> SlotCallees) {
  TakenFacts.clear();
  LacksWords = false;
  Evaluator.ownFactsTaken(Facts, Entry, Kept.Leaves, TakenFacts);
  for (va_t Callee : Callees)
    LacksWords |=
        Evaluator.factsTaken(Facts, Callee, /*ThroughSlot=*/false,
                             Kept.AsksResults, Kept.AsksWords, TakenFacts);
  for (va_t Slot : SlotCallees)
    Evaluator.factsTaken(Facts, Slot, /*ThroughSlot=*/true, Kept.AsksResults,
                         Kept.AsksWords, TakenFacts);
  return llvm::xxh3_64bits(llvm::ArrayRef<uint8_t>(
      reinterpret_cast<const uint8_t *>(TakenFacts.data()),
      TakenFacts.size() * sizeof(uint64_t)));
}

bool Worker::restore(const KeptBody &Kept, va_t Entry, const CallFacts &Facts,
                     llvm::ArrayRef<va_t> Callees,
                     llvm::ArrayRef<va_t> SlotCallees) {
  // An indirect call may have resolved to the very entry that the
  // summary found does not return. Its continuation must be read again.
  if (PageBudget && NeverReturns.contains(Entry))
    return false;
  if (factsTaken(Kept, Entry, Facts, Callees, SlotCallees) != Kept.Facts)
    return false;
  Kept.restore(parts(), Room.Items);
  Registers.holdVectors(Body.Vectors);
  if (LacksWords)
    Evaluator.tellStackArguments(Graph, Facts, Body);
  // None of its jumps goes where only the running program says: a summary
  // is not read of such a function.
  Jumps.clear();
  ReturnsOnStack = Kept.ReturnsOnStack;
  setStackResult();
  return true;
}

bool Worker::guessCases(uint32_t Id, const CallFacts &Facts,
                        std::vector<JumpCase> &Cases) {
  const Block &B = Graph.Blocks[Id];
  const va_t At = Function.Instructions[B.First + B.Count - 1].Address;
  Evaluator.setAssumptions(nullptr);
  for (size_t Length : {fast::limits::kJumpWayInstructions,
                        fast::limits::kLongJumpWayInstructions}) {
    const bool More = Way.wayTo(Graph, Id, Length);
    std::string Why;
    // As where the walk is made before anything is known of the callees.
    Evaluator.setCallsWriteAll(true);
    const bool Evaluated = Evaluator.evaluate(Function, Way, &Facts, Body, Why);
    Evaluator.setCallsWriteAll(false);
    if (!Evaluated)
      return false;
    resolveComputedJumps(Image, Registers, Names, Way, Body, Values, Function,
                         Jumps, &Facts);
    for (ResolvedJump &Jump : Jumps)
      if (Body.Statements[Jump.Statement].Address == At &&
          Jump.Kind == JumpKind::Table && Jump.Index != NoValue) {
        passOn(At, Jump);
        Cases = std::move(Jump.Targets);
        return true;
      }
    if (!More)
      break;
  }
  return false;
}

bool Worker::followTables(const CallFacts &Facts) {
  llvm::SmallVector<va_t, 4> Open;
  for (unsigned Round = 0;; ++Round) {
    NewTargets.clear();
    Graph.build(Function, CaseTargets);
    for (uint32_t Id : Graph.Order) {
      const Block &B = Graph.Blocks[Id];
      const ExploredInstruction &Last =
          Function.Instructions[B.First + B.Count - 1];
      if (Last.Leaves != Transfer::IndirectJump || B.CaseCount ||
          llvm::is_contained(Open, Last.Address))
        continue;
      std::vector<JumpCase> Cases;
      if (Round == fast::limits::kMaxJumpTableRounds ||
          !guessCases(Id, Facts, Cases)) {
        Open.push_back(Last.Address);
        continue;
      }
      for (const JumpCase &C : Cases)
        NewTargets.push_back({Last.Address, C.Target, C.LowBit});
      CaseTargets.emplace_back(Last.Address, std::move(Cases));
    }
    if (NewTargets.empty())
      break;
    llvm::sort(CaseTargets, llvm::less_first());
    Explorer.extend(Function, NewTargets);
    if (!Function.Refusal.empty())
      return false;
  }
  return Open.empty();
}

bool Worker::jumpsByValue() const {
  return llvm::any_of(Function.Instructions, [](const auto &Insn) {
    return Insn.Leaves == Transfer::IndirectJump;
  });
}

bool Worker::onlyJumpsOn() const {
  return Function.Instructions.size() <= fast::limits::kStubInstructions &&
         Explorer.resumes(Function) && jumpsByValue() &&
         llvm::none_of(Function.Instructions, [](const auto &Insn) {
           return Insn.Calls || Insn.Leaves == Transfer::ConditionalJump;
         });
}

Worker::WalkedOn Worker::walkOn(va_t Entry, const CallFacts &Facts) {
  // Where every computed jump has its cases, no more code is named, and the
  // walk goes on at once after the calls only a finding says never return,
  // as readRounds() has it. A walk that fails so is made again without.
  WalkedOn On;
  On.Resumes = Explorer.resumes(Function);
  CaseTargets.clear();
  On.Closed = !jumpsByValue();
  if (!Function.Refusal.empty())
    return On;
  if (!On.Closed && On.Resumes)
    On.Closed = followTables(Facts);
  while (On.Closed && Explorer.followInferredEnds(Function)) {
    // The code it went on to may end at another such call.
    On.Followed = true;
    On.Closed =
        Function.Refusal.empty() && (!jumpsByValue() || followTables(Facts));
  }
  if (!Function.Refusal.empty()) {
    CaseTargets.clear();
    Explorer.explore(Entry, Function);
    On = {!jumpsByValue(), /*Followed=*/false, /*Resumes=*/false};
  }
  return On;
}

bool Worker::walkOnly(va_t Entry, const CallFacts &Facts, Summary &Out,
                      PairSummary *High, KeptReadings &Kept, size_t I) {
  Out = Summary();
  Kept.dropWalk(I);
  if (givesCallAddress(Entry))
    return false;
  Explorer.setListing(false);
  Explorer.setEndingCalls({});
  Explorer.explore(Entry, Function);
  if (onlyJumpsOn()) {
    JustWalked = true;
    readSummary(Entry, Facts, Out, High, nullptr, &Kept, I);
    assert(!JustWalked && "its first reading starts from the walk");
    return true;
  }
  const auto [Closed, Followed, Resumes] = walkOn(Entry, Facts);
  Out.WalkFailed = !Function.Refusal.empty();
  Out.Read = !Out.WalkFailed &&
             (!Function.UsesUnfollowed || Registers.RebaseStack != nullptr);
  if (Out.WalkFailed)
    return false;
  // Two instructions made one may write less than each of them did.
  Out.Writes = Function.FusedRuns.empty() ? Function.Writes
                                          : Evaluator.operationWrites(Function);
  assert(Out.Writes == Evaluator.operationWrites(Function));
  // What a call comes back to could not be read: nobody knows what is there.
  // The cases found so far do not prove where a computed jump goes, which
  // what the values say later has to bear out of the registers written.
  Out.CallsUnknown = !Closed || Function.Unread != InvalidVA;
  Out.MayReturn = Out.CallsUnknown || jumpsByValue();
  const auto LeavesFor = [&](va_t Target) {
    Out.Callees.push_back(Target);
    Out.MayReturn |= !Explorer.neverReturnsFrom(Target);
  };
  for (const ExploredInstruction &Insn : Function.Instructions) {
    if (Insn.Calls) {
      if (Insn.Target != InvalidVA)
        Out.Callees.push_back(Insn.Target);
      else
        Out.CallsUnknown = true;
    } else if (Insn.LeavesFunction) {
      LeavesFor(Insn.Target);
    }
    if (Insn.FallsIntoEntry)
      LeavesFor(Insn.Address + Insn.Size);
    Out.MayReturn |= Insn.Leaves == Transfer::Return;
  }
  llvm::sort(Out.Callees);
  Out.Callees.erase(std::unique(Out.Callees.begin(), Out.Callees.end()),
                    Out.Callees.end());
  if (!Resumes || !Out.Read)
    return false;
  llvm::SmallVector<FunctionExplorer::InferredEnd, 4> Ends(
      Explorer.inferredEnds());
  if (KeptWalk *Walk = Kept.keepWalk(I, Function, Room)) {
    Walk->Ends.assign(Ends.begin(), Ends.end());
    Walk->FollowedEnds = Followed;
    Walk->Cases = std::move(CaseTargets);
  }
  return false;
}

bool Worker::readSummary(va_t Entry, const CallFacts &Facts, Summary &Out,
                         PairSummary *High, const JumpFindings *Known,
                         KeptReadings *Kept, size_t I, bool PreferWalk) {
  if (Kept)
    Kept->dropBody(I);
  const auto *Start = Kept && !Known ? Kept->walk(I) : nullptr;
  const size_t Before = PageBudget ? *PageBudget : 0;
  const bool Read = read(Entry, Facts, Purpose::Summary, Known, Start);
  // Keep only the initial instruction walk, never a guessed jump or a
  // path after an inferred end. A listing still evaluates it with the
  // final register writes, arguments and returns.
  const bool KeepWalk = Read && PreferWalk && Start && Start->Ends.empty() &&
                        !Start->FollowedEnds && Start->Cases.empty() &&
                        !FollowedEnds && !LeavesTablesOpen &&
                        CaseTargets.empty() && EndingCalls.empty() &&
                        Given.empty() && Function.Gaps.empty() &&
                        Function.Unread == InvalidVA && listsAlike();
  if (KeepWalk)
    Kept->keepForListing(I);
  else if (Kept)
    Kept->dropWalk(I);
  // With space for the whole listing, restoration can check a returning
  // indirect call against the final facts. An early budget refusal needs
  // a fixed cost even if this entry turns out never to return.
  const bool Fits = !PageBudget || Function.Instructions.size() < *PageBudget;
  const PageCalls Calls = !EndingCalls.empty() ? PageCalls::None
                          : Fits               ? PageCalls::Returning
                                               : PageCalls::Direct;
  const bool Save =
      Read && !KeepWalk && Kept && listsAlike() &&
      (!PageBudget || repeatsPageWalk(Function, Before - *PageBudget, Calls));
  if (Save && !Fits) {
    refusePageListing();
  } else if (Read) {
    // Before the summary analyzes the body, which is the text's to do anew.
    KeptBody *Body = nullptr;
    if (Save) {
      countOperations();
      Body = Kept->keepBody(I, parts(), Room);
    }
    summarize(Facts, Out);
    stackEffect(Out, true);
    if (Body) {
      Body->AsksResults = llvm::any_of(
          Jumps, [](const ResolvedJump &Jump) { return Jump.AsksResults; });
      Body->AsksWords = !Given.Slots.empty();
      Body->Leaves =
          !Out.Tails.empty() || !Out.SlotTails.empty() || Out.UnknownTail;
      Body->ReturnsOnStack = ReturnsOnStack;
      Body->Facts =
          factsTaken(*Body, Entry, Facts, Out.Callees, Out.SlotCallees);
    }
    if (High)
      pairEvidence(*High, Out.ThunkSlot);
    resultEvidence(Out);
    Out.RecheckResult = RecheckSlots && Out.ResultUnknown &&
                        !Out.ResultFloats && Out.SharedAddressesOnly &&
                        isMIPSO32(Image.Arch) && Image.isELF();
    resultSources(Out);
    if (Facts.CheckKernelCalls && Out.CheckVoidExit && !Out.CallsUnknown &&
        !Out.Contradicts && (Out.IntegerReads & 2) &&
        llvm::is_contained(Out.Callees, Entry))
      Out.SecondOnlyToSelf = secondOnlyToSelf(Facts);
    // A resumable WARN is a real exit path. Its variadic logger leaves
    // no result in x0. Require the embedded warning entry for each call
    // and an independent path carrying the incoming x0 to the return.
    if (!Facts.CheckKernelCalls && Out.CheckVoidExit && Out.MayReturn &&
        Out.PreservesInputOnExit && !Out.OtherDispatchExit && !Out.ResultSet &&
        !Out.ResultUnknown && !Out.ResultUsed && !Out.CallsUnknown &&
        Out.SlotResultFrom.empty() && Out.ResultFrom.size() == 1 &&
        Out.ResultAgain.empty() && Out.Tails.empty() && Out.SlotTails.empty() &&
        !Out.UnknownTail && !Function.OverlappingStreams &&
        Image.BytePatchRanges.empty()) {
      const va_t Target = Out.ResultFrom.front();
      const auto &Kernel = *Image.AArch64LinuxKernel;
      const auto It = Kernel.RoutineABIs.find(Target);
      if (It != Kernel.RoutineABIs.end() &&
          It->second == AArch64LinuxRoutineABI::WarnPrintk) {
        const auto Reads = [Target](const auto &Use) {
          return Use.From == Target;
        };
        const auto *Logger = Facts.stated(Target);
        Out.WarningExit =
            Logger && Logger->Variadic &&
            Logger->Stated->Returns == StatedFunction::Result::Nothing &&
            llvm::none_of(Out.ResultReads, Reads) &&
            llvm::none_of(Out.ResultPassed, Reads) &&
            llvm::all_of(this->Body.Statements, [&](const Statement &Call) {
              return Call.Kind != StatementKind::Call ||
                     Call.Target != Target ||
                     (Call.A == NoValue && !Call.ThroughSlot &&
                      Kernel.isWarningAt(Call.Address + 4, Image));
            });
      }
    }
    // A return after a conditional write of x0 can make its incoming
    // value live on the other arm solely to return it. Keep the original
    // result and transfer evidence, then check for any other use.
    // A genuine read, including a test of the incoming x0, still wins.
    if (Image.AArch64LinuxKernel && Image.Arch == Arch::AArch64 &&
        Out.IntegerReads == 1 && Out.Arguments.Integers == 1 &&
        !Out.Arguments.Floats && !Out.Arguments.Stack &&
        !Out.Arguments.ResultAddress && !Out.Variadic &&
        Out.ThunkSlot == InvalidVA && !needsPartialListingNote()) {
      const CalleeFacts *Known = Facts.stated(Entry);
      const bool DeclaredVoid =
          Known && !Known->Variadic &&
          Known->Stated->Returns == StatedFunction::Result::Nothing &&
          (Known->Stated->Arguments.empty() ||
           (Image.AArch64LinuxKernel->UnusedArgumentRegisters.lookup(Entry) &
            1));
      const bool Untyped = (Facts.CheckKernelCalls || Out.WarningExit) &&
                           !Known && Out.CheckVoidExit && Out.ResultUnset &&
                           !Out.ResultSet && !Out.ResultUnknown &&
                           !Out.CallsUnknown && Out.SlotCallees.empty();
      if (DeclaredVoid || Untyped) {
        Flow.setReturns(true, Known);
        Flow.analyze(Graph, this->Body, &Facts, Function.Entry);
        const ArgumentShape Unused = Flow.parameters(Graph);
        const bool NoRead = !Flow.integerReads(Graph) && !Unused.Integers &&
                            !Unused.Floats && !Unused.Stack &&
                            !Unused.ResultAddress;
        if (Untyped || Known->Stated->Arguments.empty())
          Out.InputOnlyForResult = NoRead;
        else
          Out.ContextOnlyForResult = NoRead;
      }
    }
    return true;
  }
  Out = Summary();
  if (High)
    *High = PairSummary();
  Out.WalkFailed = WalkFailed;
  Out.JumpLost = JumpLost;
  // A function the evaluator left out may still show what it calls or takes
  // off the stack. A failed walk supplies no such first-pass facts.
  if (WalkFailed) {
    Out.OwnPops = CallFacts::UnknownPops;
  } else {
    stackEffect(Out, false);
    walkedCallees(Out);
  }
  return false;
}

bool Worker::assume(Value Destination, bool PreferSlots) {
  bool New = false;
  // Try a constant stored in the slot. If two constants disagree, only
  // propose the last one stored in the block of this read. The evaluation
  // and its subsequent check still have to account for every other write.
  const auto Slot = [&](int64_t Offset, uint8_t Word, uint32_t ReadOrder) {
    if (Given.Slots.size() + NotHeld.Slots.size() >=
            fast::limits::kMaxAssumedSlots ||
        llvm::is_contained(NotHeld.Slots, Offset) ||
        llvm::any_of(Given.Slots, [&](const Assumptions::Slot &Known) {
          return Known.Offset == Offset;
        }))
      return;
    std::optional<Assumptions::Slot> Found;
    bool Different = false;
    const Statement *Local = nullptr;
    for (const Statement &S : Body.Statements) {
      if (S.Kind != StatementKind::Store || S.Space != 0 || S.Size != Word ||
          !Values.isStack(S.A) || Values.stackOffset(S.A) != Offset)
        continue;
      const ValueNode &Stored = Values.node(S.B);
      if (Stored.Kind != ValueKind::Constant)
        continue;
      const uint64_t Bits = Values.constantBits(S.B);
      const auto &Block = Body.Blocks[S.Block];
      if (S.Order < ReadOrder && Block.FirstOrder <= ReadOrder &&
          ReadOrder <= Block.OrderOut)
        Local = &S;
      if (Found && (Found->Bits != Bits || Found->Address != Stored.Aux)) {
        Different = true;
        continue;
      }
      if (!Found)
        Found =
            Assumptions::Slot{Offset, Bits, Stored.Aux, Word, S.Address, {}};
      else if (!Found->namesStore(S.Address))
        Found->Others.push_back(S.Address);
    }
    if (Different) {
      if (!Local)
        return;
      Found = Assumptions::Slot{Offset,
                                Values.constantBits(Local->B),
                                Values.node(Local->B).Aux,
                                Word,
                                Local->Address,
                                {}};
    }
    if (Found) {
      Given.Slots.push_back(*Found);
      New = true;
    }
  };
  // The cell \p Cell, where it held an address of the image as a loop
  // started and the loop writes it.
  uint64_t Candidates = 0;
  const auto Cell = [&](uint32_t Cell) {
    if (Cell >= 64 || (((Given.Cells | NotHeld.Cells) >> Cell) & 1) ||
        !((Evaluator.lostAddresses() >> Cell) & 1))
      return;
    Candidates |= uint64_t(1) << Cell;
  };
  llvm::SmallVector<std::pair<Value, unsigned>, 16> Work;
  // Visit shallower operands first so tracing a distant index origin does
  // not exhaust the block budget before we check a nearby base reload.
  // A shared operand is first queued at its shortest distance.
  llvm::SmallDenseSet<Value, 32> Seen;
  const auto Enqueue = [&](Value V, unsigned Depth) {
    if (V != NoValue && Seen.insert(V).second)
      Work.emplace_back(V, Depth);
  };
  // What a cell holds where a block starts is what the blocks before it
  // leave there: the cells looked up so, each with its block.
  llvm::SmallVector<std::pair<uint32_t, uint32_t>, 16> Entered;
  Enqueue(Destination, 0);
  for (size_t J = 0; J < Work.size(); ++J) {
    const auto [V, Depth] = Work[J];
    const ValueNode &N = Values.node(V);
    const bool Deeper = Depth < fast::limits::kMaxAssumptionDepth;
    switch (N.Kind) {
    case ValueKind::Entry: {
      Cell(N.A);
      if (!Deeper)
        break;
      // A block that does not write the cell passes on what it was
      // entered with.
      llvm::SmallVector<uint32_t, 8> Blocks;
      Blocks.push_back(N.B);
      while (!Blocks.empty() &&
             Entered.size() < 2 * fast::limits::kMaxAssumptionDepth) {
        const uint32_t At = Blocks.pop_back_val();
        if (llvm::is_contained(Entered, std::make_pair(N.A, At)))
          continue;
        Entered.emplace_back(N.A, At);
        for (uint32_t Pred : Graph.preds(Graph.Blocks[At])) {
          bool Wrote = false;
          for (const CellValue &Out : Body.outs(Body.Blocks[Pred]))
            if (Out.Cell == N.A) {
              Enqueue(Out.V, Depth + 1);
              Wrote = true;
            }
          if (!Wrote)
            Blocks.push_back(Pred);
        }
      }
      break;
    }
    case ValueKind::Load:
      if (N.Aux == 0 && Values.isStack(N.A) &&
          (N.Size == Registers.AddressBytes ||
           (Registers.SignedPointerBytes &&
            N.Size == Registers.SignedPointerBytes)))
        Slot(Values.stackOffset(N.A), N.Size, N.B);
      else if (Deeper)
        Enqueue(N.A, Depth + 1);
      break;
    case ValueKind::Operation:
      if (Deeper)
        for (Value Operand : {N.A, N.B, N.C})
          Enqueue(Operand, Depth + 1);
      break;
    case ValueKind::Piece:
      if (Deeper)
        for (Value Operand : {N.A, N.B})
          Enqueue(Operand, Depth + 1);
      break;
    default:
      break;
    }
  }
  if (New && PreferSlots)
    return true;
  Given.Cells |= Candidates;
  return New || Candidates;
}

bool Worker::computesWithLastFloat() const {
  const llvm::ArrayRef<uint32_t> Cells =
      llvm::ArrayRef(Registers.FloatArguments)
          .take_front(Registers.positionalFloats());
  const uint32_t Last = Cells.back();
  // A vector register keeps a floating argument in the first of its cells.
  const bool Vector = Cells.size() > 1 && Cells[Cells.size() - 2] + 1 != Last;
  const auto CameIn = [&](Value V, uint32_t Cell) {
    if (V == NoValue)
      return false;
    const ValueNode &N = Values.node(V);
    return N.Kind == ValueKind::Entry && N.A == Cell &&
           !Flow.writtenOnEntry(N.B, Cell);
  };
  for (Value V = 1; V < Values.size(); ++V) {
    const ValueNode &N = Values.node(V);
    if (N.Kind != ValueKind::Operation && N.Kind != ValueKind::Piece)
      continue;
    // The register as a whole, of which only a store is looked at.
    if (Vector && N.Kind == ValueKind::Operation && N.Opcode == NdOp::CONCAT &&
        CameIn(N.B, Last) && CameIn(N.A, Last + 1))
      continue;
    if (CameIn(N.A, Last) || CameIn(N.B, Last) ||
        (N.Kind == ValueKind::Operation && CameIn(N.C, Last)))
      return true;
  }
  // A list keeps all of the register, of a vector register too. The frame
  // holds the argument alone where a parameter has its place there; where a
  // register is no wider, the code reads that place by its address, or takes
  // no address of its frame, while the arguments of a list are reached by a
  // pointer.
  llvm::SmallVector<std::pair<int64_t, int64_t>, 4> Kept;
  bool Used = false;
  const auto Use = [&](Value V) { Used |= CameIn(V, Last); };
  for (const uint32_t Id : Graph.Order)
    for (const Statement &S : Body.statements(Body.Blocks[Id]))
      if (S.Kind == StatementKind::Store && S.Space == 0 && !Vector &&
          Values.isStack(S.A) && CameIn(S.B, Last))
        Kept.emplace_back(Values.stackOffset(S.A),
                          Values.stackOffset(S.A) + S.Size);
      else
        Flow.forEachUse(Body, S, Use);
  if (Used || Kept.empty())
    return Used;
  if (!pointsIntoFrame())
    return true;
  return llvm::any_of(Values.loads(), [&](Value V) {
    const ValueNode &N = Values.node(V);
    if (N.Aux != 0 || !Values.isStack(N.A))
      return false;
    const int64_t At = Values.stackOffset(N.A);
    return llvm::any_of(Kept, [&](const std::pair<int64_t, int64_t> &Place) {
      return At < Place.second && At + int64_t(N.Size) > Place.first;
    });
  });
}

bool Worker::pointsIntoFrame() const {
  const auto IsPlace = [&](Value V) {
    return V != NoValue && Values.isStackRelative(V);
  };
  for (Value V = 1; V < Values.size(); ++V)
    if (const ValueNode &N = Values.node(V);
        N.Kind == ValueKind::Operation &&
        (IsPlace(N.A) || IsPlace(N.B) || IsPlace(N.C)))
      return true;
  bool Points = false;
  const auto Use = [&](Value V) { Points |= IsPlace(V); };
  for (const uint32_t Id : Graph.Order) {
    const BlockBody &B = Body.Blocks[Id];
    for (const Statement &S : Body.statements(B))
      if (S.Kind != StatementKind::Store)
        Flow.forEachUse(Body, S, Use);
      // A frame that is linked to its caller's holds where that one starts.
      else if (!(Registers.LinksFrames && Values.isStack(S.B) &&
                 Values.stackOffset(S.B) == 0))
        Use(S.B);
    for (const CellValue &Out : Body.outs(B))
      if (Out.Cell != Registers.StackPointer &&
          Out.Cell != Registers.FramePointer && Flow.liveOut(Id, Out.Cell))
        Use(Out.V);
  }
  return Points;
}

bool Worker::savesArguments(unsigned &Named) const {
  const llvm::ArrayRef<uint32_t> Cells = Registers.IntegerArguments;
  const unsigned Width = Cells.empty() ? 0 : Registers.cellBytes(Cells[0]);
  // By argument position: its incoming value is used for more than one
  // store into the frame, and where that store puts it.
  constexpr int64_t Nowhere = INT64_MIN;
  llvm::SmallVector<uint8_t, 8> Used(Cells.size(), 0);
  llvm::SmallVector<int64_t, 8> SavedAt(Cells.size(), Nowhere);
  // By argument position: where the one whole store of its incoming value
  // into the frame puts it, read back or not; and the frame addresses that
  // are stored or passed on as values.
  constexpr int64_t Twice = INT64_MAX;
  llvm::SmallVector<int64_t, 8> HomedAt(Cells.size(), Nowhere);
  llvm::SmallVector<int64_t, 16> Escaped;
  // The position of the argument cell whose incoming value \p V is.
  auto Position = [&](Value V) -> int {
    if (V == NoValue)
      return -1;
    const ValueNode &N = Values.node(V);
    if (N.Kind != ValueKind::Entry || Flow.writtenOnEntry(N.B, N.A))
      return -1;
    for (unsigned I = 0; I < Cells.size(); ++I)
      if (Cells[I] == N.A)
        return static_cast<int>(I);
    return -1;
  };
  const bool SavesFloats =
      Registers.ListsUseFloatRegisters && Registers.positionalFloats() &&
      Flow.parameters(Graph).Floats >= Registers.positionalFloats() &&
      !computesWithLastFloat();
  // Every list found below but by its floating cells goes on to the last
  // register the convention has: that one is stored whole into the frame,
  // which few functions do.
  const int Last = static_cast<int>(Cells.size()) - 1;
  if (!SavesFloats &&
      (Last < 0 ||
       llvm::none_of(
           Graph.Order,
           [&](uint32_t Id) {
             return llvm::any_of(
                 Body.statements(Body.Blocks[Id]), [&](const Statement &S) {
                   return S.Kind == StatementKind::Store && S.Space == 0 &&
                          S.Size == Width && Position(S.B) == Last &&
                          Values.isStack(S.A);
                 });
           })))
    return false;
  auto Use = [&](Value V) {
    if (const int P = Position(V); P >= 0)
      Used[P] = 1;
    if (V != NoValue && Values.isStack(V))
      Escaped.push_back(Values.stackOffset(V));
  };
  // Frame slots read by their own address: where each read starts and
  // ends.
  llvm::SmallVector<std::pair<int64_t, int64_t>, 32> Reads;
  for (Value V = 1; V < Values.size(); ++V) {
    const ValueNode &N = Values.node(V);
    switch (N.Kind) {
    case ValueKind::Load:
      Use(N.A);
      if (N.Aux == 0 && Values.isStack(N.A))
        Reads.emplace_back(Values.stackOffset(N.A),
                           Values.stackOffset(N.A) + N.Size);
      break;
    case ValueKind::Operation:
      Use(N.A);
      Use(N.B);
      Use(N.C);
      break;
    case ValueKind::Piece:
      Use(N.A);
      Use(N.B);
      break;
    default:
      break;
    }
  }
  llvm::sort(Reads);
  // Whether the frame is given the address of the arguments passed on the
  // stack, where a variable argument list goes on once the registers are
  // used up. They lie where the function's stack pointer starts, past the
  // return address where a call puts that on the stack.
  const int64_t StackArguments =
      Registers.LinkRegister == UINT32_MAX ? Registers.AddressBytes : 0;
  bool KeepsStackArguments = false;
  for (uint32_t Id : Graph.Order) {
    const BlockBody &B = Body.Blocks[Id];
    for (const Statement &S : Body.statements(B)) {
      if (S.Kind == StatementKind::Store && S.Space == 0 &&
          Values.isStack(S.A)) {
        if (Values.isStack(S.B)) {
          Escaped.push_back(Values.stackOffset(S.B));
          if (Values.stackOffset(S.B) >= StackArguments)
            KeepsStackArguments = true;
        }
        // A store into the frame uses the value when the slot is read
        // back by address, or when it is not the one place the value is
        // kept whole.
        const int64_t Offset = Values.stackOffset(S.A);
        const int64_t End = Offset + S.Size;
        bool ReadBack = false;
        // No read is wider than a register of the widest kind.
        for (auto Near = llvm::lower_bound(
                 Reads, std::pair<int64_t, int64_t>(Offset - 64, INT64_MIN));
             Near != Reads.end() && Near->first < End && !ReadBack; ++Near)
          ReadBack = Near->second > Offset;
        if (const int P = Position(S.B); P >= 0) {
          if (S.Size == Width)
            HomedAt[P] = HomedAt[P] == Nowhere ? Offset : Twice;
          if (ReadBack || S.Size != Width || SavedAt[P] != Nowhere)
            Used[P] = 1;
          else
            SavedAt[P] = Offset;
        }
        continue;
      }
      Flow.forEachUse(Body, S, Use);
    }
    // Moved to another register that is read later.
    for (const CellValue &Out : Body.outs(B))
      if (const int P = Position(Out.V);
          P >= 0 && Cells[P] != Out.Cell && Flow.liveOut(Id, Out.Cell))
        Used[P] = 1;
  }
  // A convention that passes every variable argument as an integer keeps
  // the registers that may hold one right below the stack arguments, in
  // order, so that one walk reads them all; the walk starts at the address
  // of the first, which the function therefore takes. What it reads of
  // them afterwards it reads as variable arguments.
  {
    unsigned First = Cells.size();
    while (First != 0 && HomedAt[First - 1] != Nowhere &&
           HomedAt[First - 1] != Twice &&
           (First == Cells.size()
                ? HomedAt[First - 1] + int64_t(Width) == StackArguments
                : HomedAt[First] == HomedAt[First - 1] + int64_t(Width)))
      --First;
    if (First != Cells.size() && llvm::is_contained(Escaped, HomedAt[First])) {
      Named = First;
      return true;
    }
  }
  // The trailing cells only saved, each a register's width past the one
  // before it, as the area a variable argument list reads is laid out.
  Named = Cells.size();
  while (Named != 0 && !Used[Named - 1] && SavedAt[Named - 1] != Nowhere &&
         (Named == Cells.size() ||
          SavedAt[Named] == SavedAt[Named - 1] + int64_t(Width)))
    --Named;
  const bool SavesIntegers = Named != Cells.size() && KeepsStackArguments;
  if (!SavesIntegers && SavesFloats) {
    // Every floating cell is read: the integer ones past the last one
    // used are not named either.
    Named = Cells.size();
    while (Named != 0 && !Used[Named - 1])
      --Named;
  }
  return SavesIntegers || SavesFloats;
}

bool Worker::returnsOnlyThroughItself() {
  // The blocks reached from where the function starts and from where
  // unwinding enters it, when a call of the function itself ends its path;
  // false as soon as one of them returns or leaves for something that may.
  bool CallsItself = false;
  Reached.assign(Graph.Blocks.size(), 0);
  Pending.clear();
  for (uint32_t Id : Graph.Order)
    if (Id == Graph.Entry || Graph.Blocks[Id].ExceptionEntry) {
      Reached[Id] = 1;
      Pending.push_back(Id);
    }
  while (!Pending.empty()) {
    const uint32_t Id = Pending.pop_back_val();
    bool Ends = false;
    for (const Statement &S : Body.statements(Body.Blocks[Id])) {
      const bool Direct = S.A == NoValue && !S.ThroughSlot;
      const bool Itself = Direct && S.Target == Function.Entry;
      switch (S.Kind) {
      case StatementKind::Return:
        return false;
      case StatementKind::Call:
        Ends = Itself;
        CallsItself |= Itself;
        break;
      case StatementKind::TailCall:
      case StatementKind::RunsInto:
        if (Itself) {
          CallsItself = true;
          break;
        }
        if (!neverReturnsFrom(S))
          return false;
        break;
      case StatementKind::ComputedJump:
        // One that leaves, or whose destinations are not known.
        if (S.Jump != JumpKind::Table && !neverReturnsFrom(S))
          return false;
        break;
      default:
        break;
      }
      if (Ends)
        break;
    }
    if (Ends)
      continue;
    Graph.forEachSuccessor(Graph.Blocks[Id], [&](uint32_t Next) {
      if (!Reached[Next]) {
        Reached[Next] = 1;
        Pending.push_back(Next);
      }
    });
  }
  return CallsItself;
}

uint8_t Worker::unreadKernelInputs(const Summary &Out,
                                   const CalleeFacts &Known) const {
  const auto &Args = Known.Arguments;
  if (Out.CallsUnknown || Out.Variadic || Known.Variadic ||
      !Out.SlotCallees.empty() ||
      readsUnstated(Registers, Known, Out.IntegerReads, Out.Arguments))
    return 0;
  unsigned Unused =
      lowWords(Args.Integers) & ~unsigned(Args.Skipped | Out.IntegerReads);
  // The result register may go back unchanged even without an explicit
  // read. A leaf cannot prove it unused.
  if (!Unused || Out.Callees.empty())
    return static_cast<uint8_t>(Unused & ~1u);
  if (Graph.Entry == NoBlock)
    return 0;
  for (unsigned Bits = Unused; Bits; Bits &= Bits - 1) {
    const unsigned P = llvm::countr_zero(Bits);
    if (P >= Registers.IntegerArguments.size() ||
        Flow.liveIn(Graph.Entry, Registers.IntegerArguments[P]))
      Unused &= ~(1u << P);
  }
  // Require a fresh assignment to x0 for the first direct call in
  // the entry block. A call reached on just one path cannot prove it.
  if (Unused & 1) {
    Unused &= ~1u;
    for (const Statement &S : Body.statements(Body.Blocks[Graph.Entry])) {
      if (S.Kind == StatementKind::ComputedJump)
        break;
      if (S.Kind == StatementKind::Call || S.Kind == StatementKind::TailCall ||
          S.Kind == StatementKind::RunsInto) {
        if (S.A == NoValue && !S.ThroughSlot && (S.ArgumentsWritten & 1))
          Unused |= 1;
        break;
      }
    }
  }
  return static_cast<uint8_t>(Unused);
}

bool Worker::secondOnlyToSelf(const CallFacts &Facts) const {
  const auto Entry = Function.Entry;
  const auto *Known = Facts.stated(Entry);
  constexpr unsigned X1 = 1u << 1;
  if (!Known || !Known->ArgumentsKnown || Known->Variadic ||
      Known->Arguments.Integers < 2 || (Known->Arguments.Skipped & X1) ||
      Graph.Entry == NoBlock || Function.OverlappingStreams)
    return false;
  // The declaration can make an unchanged register live through its own
  // callback. Reread only this body with that one use omitted. Retain the
  // actual declaration, instruction reads and all other call arguments.
  auto Self = *Known;
  Self.Arguments.Skipped |= X1;
  const auto Lookup = [&](va_t Target) -> const CalleeFacts * {
    return Target == Entry ? &Self : Facts.find(Target, false);
  };
  CallFacts Probe;
  Probe.Stated = Lookup;
  Probe.Later = Facts.Later;
  FunctionFlow Check(Registers, Values, &Image);
  Check.setReturns(Known->Stated->Returns == StatedFunction::Result::Nothing,
                   Known);
  Check.analyze(Graph, Body, &Probe, Entry);
  return !(Check.integerReads(Graph) & X1) &&
         !Check.liveIn(Graph.Entry, Registers.IntegerArguments[1]);
}

void Worker::summarize(const CallFacts &Facts, Summary &Out) {
  Out = Summary();
  Out.Read = true;
  const auto ReadArguments = [&](const CalleeFacts *Known) {
    // Where what it returns is stated, a return reads that and no more: a
    // register it leaves as it came is not an argument for it.
    Flow.setReturns(Known && Known->Stated->Returns ==
                                 StatedFunction::Result::Nothing,
                    Known);
    Flow.analyze(Graph, Body, &Facts, Function.Entry);
    Out.Arguments = Flow.parameters(Graph);
    Out.IntegerReads = Flow.integerReads(Graph);
  };
  const CalleeFacts *Known = Facts.stated(Function.Entry);
  // A conditional write can leave the incoming x0 on one return path.
  // Record that input before applying the void declaration. The second
  // reading without a result below separates it from an instruction read.
  const bool CheckInput =
      Facts.CheckKernelCalls && Known && !Known->Variadic &&
      Known->Stated->Returns == StatedFunction::Result::Nothing &&
      Known->Stated->Arguments.empty();
  ReadArguments(CheckInput ? nullptr : Known);
  if (Known &&
      readsUnstated(Registers, *Known, Out.IntegerReads, Out.Arguments)) {
    Out.Contradicts = true;
    if (!CheckInput)
      ReadArguments(nullptr);
  }
  // The convention with a register save area in the callee's frame.
  if (unsigned Named = 0;
      !Registers.CallerHomesArguments && savesArguments(Named)) {
    Out.Variadic = true;
    Out.Named = static_cast<uint8_t>(Named);
  }
  // Where arguments are passed on the stack: the words above the address
  // the call returns to that it reads or writes. Where it takes the
  // address of one, it may reach any number of them. Where the caller's
  // frame keeps room for the words, as on x86-64, so may a structure
  // passed in that room: how many words the function takes is then not
  // known, and it names none.
  if (Registers.ListsStackArguments) {
    bool Reaches = false;
    uint64_t Widths = 0;
    uint32_t Takes = 0;
    const unsigned Words =
        stackWords(Reaches, &Widths, &Out.StackPassedOn, &Takes);
    if (!Registers.ArgumentsOnStack) {
      Out.Arguments.Stack = static_cast<uint8_t>(Reaches ? 0 : Words);
      Out.Arguments.StackWidths = Reaches ? 0 : Widths;
      // The words below its last that it does not read are none it takes.
      Out.Arguments.StackSkipped =
          !Reaches && Registers.LeavesOutUntakenStackWords
              ? lowWords(Words) & ~Takes
              : 0;
      // Nor does it take any through a function it leaves for.
      if (Reaches)
        Out.StackPassedOn = 0;
    } else {
      Out.Arguments.Stack = static_cast<uint8_t>(Words);
      if (Reaches && !Out.Variadic) {
        Out.Variadic = true;
        Out.Named = static_cast<uint8_t>(Out.Arguments.Integers);
      }
    }
  }
  Out.MayReturn = false;
  // Where each position has one register, the ones whose floating register its
  // own instructions read and whose integer one they do not: the integer one
  // it leaves alone for a function it calls is none it was passed.
  const uint8_t Floats = Registers.SharesArgumentPositions
                             ? Flow.floatReads(Graph) & ~Out.IntegerReads
                             : 0;
  size_t Count = 0;
  const Statement *Only = nullptr;
  bool SecondSet = Image.AArch64LinuxKernel && Image.Arch == Arch::AArch64;
  NamedTransfers.clear();
  OpaqueBody = false;
  // The arguments it does not read itself that the block stored in its frame
  // since the last call, as laterFromSome() numbers them, and where. The text
  // of a call lists such a word where the function called takes it.
  struct StoredArgument {
    int64_t Offset;
    uint32_t After;
    uint32_t From;
  };
  llvm::SmallVector<StoredArgument, 8> Stored;
  const bool ListsWords =
      Registers.ListsStackArguments && !Registers.ArgumentsOnStack;
  const int64_t Word = Registers.stackWord();
  const auto StoresArgument = [&](const Statement &S, uint32_t Id) {
    if (S.Kind != StatementKind::Store || S.Space != 0 ||
        !Values.isStackRelative(S.A)) {
      Stored.clear();
      return;
    }
    const uint32_t From =
        S.Size == Word ? Flow.laterFromSome(S.B, Id) : uint32_t(0);
    if (!From && Stored.empty())
      return;
    const int64_t Offset = Values.stackOffset(S.A);
    llvm::erase_if(Stored, [&](const StoredArgument &Before) {
      return Before.Offset < Offset + S.Size && Offset < Before.Offset + Word;
    });
    if (From)
      Stored.push_back({Offset, Values.stackAfter(S.A), From});
  };
  for (uint32_t Id : Graph.Order) {
    Stored.clear();
    const bool StoresWords = ListsWords && Flow.leavesAny(Id);
    for (const Statement &S : Body.statements(Body.Blocks[Id])) {
      // What readParameters() goes by.
      if (S.isNamedTransfer())
        NamedTransfers.push_back(
            static_cast<uint32_t>(&S - Body.Statements.data()));
      OpaqueBody |= S.Kind == StatementKind::Gap || S.hasUnknownSuccessor();
      // Linkage code may keep the module register for its caller before
      // it jumps: that store is the convention's, and the callers of the
      // code are read with it.
      if (!(S.Kind == StatementKind::Store && S.Space == 0 &&
            Body.Module != NoValue && S.B == Body.Module &&
            Registers.ModuleSave != UINT32_MAX && Values.isStack(S.A))) {
        ++Count;
        Only = &S;
      }
      const bool Direct = S.A == NoValue && !S.ThroughSlot;
      const bool Leaves = leavesFor(S);
      // ownWrites includes conditional writes. A predecessor's argument
      // may survive on the other path. Require an assignment in each
      // exit block, including one passed to the last call of that block.
      if (SecondSet && (Leaves || S.Kind == StatementKind::Return)) {
        const auto &B = Body.Blocks[Id];
        SecondSet = (B.ArgumentsSet & 2u) ||
                    llvm::any_of(Body.statements(B), [](const Statement &Call) {
                      return Call.ArgumentsWritten & 2u;
                    });
      }
      switch (S.Kind) {
      case StatementKind::Return:
        Out.MayReturn = true;
        break;
      case StatementKind::Call:
      case StatementKind::TailCall:
      case StatementKind::RunsInto:
      case StatementKind::ComputedJump:
        if (S.Kind == StatementKind::ComputedJump && !Leaves)
          break;
        if (Direct)
          Out.Callees.push_back(S.Target);
        else
          Out.CallsUnknown = true;
        if (S.A == NoValue && S.ThroughSlot)
          Out.SlotCallees.push_back(S.Target);
        // It returns when what it jumps to does.
        if (Leaves && !neverReturnsFrom(S))
          Out.MayReturn = true;
        if (S.A == NoValue) {
          const uint16_t Forwarded = Flow.forwarded(S);
          const uint16_t Positions = Forwarded & ~Floats;
          const bool Address = Flow.forwardsResultAddress(S);
          const bool Later = Flow.later(S);
          if (Positions || Address)
            Out.Forwards.push_back(
                {S.Target, S.ThroughSlot, Positions, Address,
                 Later ? Flow.forwardedAsShown(S, Positions) : uint16_t(0)});
          if (Later) {
            const auto Pass = [&](unsigned Position, bool BySome,
                                  uint32_t From) {
              if (From)
                Out.LaterPasses.push_back(
                    {S.Target, static_cast<uint8_t>(Position), BySome, From});
            };
            if (Flow.defersAny())
              for (uint16_t Set = Flow.passed(S); Set; Set &= Set - 1) {
                const unsigned Position = llvm::countr_zero(Set);
                Pass(Position, false, Flow.laterFrom(Body, S, Position));
              }
            Flow.forEachPassedBySome(
                Body, S, Forwarded, [&](unsigned Position, uint32_t From) {
                  if (Position < 8)
                    From &= ~(uint32_t(1) << Position & Floats);
                  Pass(Position, true, From);
                });
            const fast::Value Top = Body.operands(S).back();
            if (!Stored.empty() && Values.isStackRelative(Top)) {
              const int64_t First = Values.stackOffset(Top) +
                                    (Leaves ? Registers.StackArgumentsAtEntry
                                            : Registers.StackArgumentsFrom);
              for (const auto &[Offset, After, From] : Stored)
                if (const int64_t Past = Offset - First;
                    After == Values.stackAfter(Top) && Past >= 0 &&
                    Past % Word == 0 &&
                    Past / Word < fast::limits::kMaxStackArguments)
                  Pass(Summary::LaterPass::StackWord + Past / Word, true, From);
            }
          }
        }
        break;
      default:
        break;
      }
      if (StoresWords && S.ChangesMemory)
        StoresArgument(S, Id);
    }
  }
  if (Count == 1 && Only->Kind == StatementKind::ComputedJump &&
      Only->Jump == JumpKind::Tail && Only->A == NoValue &&
      Names.findImport(Only->Target) && leavesArguments(*Only))
    Out.ThunkSlot = Only->Target;
  // Linkage code that jumps through a slot it finds by a register of its
  // caller's does not show which slot. The loader knows the stub of each
  // import by where it stands, and the slot with it.
  else if (Count == 1 && Only->Kind == StatementKind::ComputedJump &&
           Only->Jump == JumpKind::Tail &&
           std::binary_search(Names.Bound.ImportStubs.begin(),
                              Names.Bound.ImportStubs.end(), Function.Entry))
    if (const Import *Bound = Image.findImportStubAt(Function.Entry);
        Bound && Names.findImport(Bound->IATAddr))
      Out.ThunkSlot = Bound->IATAddr;
  Out.ReturnsOnlyThroughItself = Out.MayReturn && returnsOnlyThroughItself();
  readParameters(Out.Parameters, &Out.OnlyPassed, &Out.Passes);
  if (fast::readsCallers(Image))
    givenArguments(Out.Given);
  if (Image.AArch64LinuxKernel && Image.Arch == Arch::AArch64 && !OpaqueBody &&
      !needsPartialListingNote()) {
    Out.SetsSecondOnExit =
        SecondSet && Out.MayReturn && !Function.OverlappingStreams;
    Out.CheckVoidExit = Out.ThunkSlot == InvalidVA && !Out.Variadic &&
                        !Out.Arguments.ResultAddress && !Out.Arguments.Floats &&
                        !Out.Arguments.Stack;
    if (const CalleeFacts *Known = Facts.stated(Function.Entry)) {
      Out.UnreadKernelInputs = unreadKernelInputs(Out, *Known);
      // A declaration can say "byte" where a leaf tests, for example,
      // bit 13 of a copy of w0. Preserve a wider slice unless all uses
      // discard the upper bytes. A later assignment is unrelated.
      const auto &Args = Known->Arguments;
      const unsigned Count =
          NamedTransfers.empty()
              ? std::min<unsigned>(Args.Integers, kParameterFacts)
              : 0;
      for (unsigned P = 0; P < Count; ++P) {
        const uint8_t Bytes = Args.RegisterBytes[P];
        if (!Bytes || Bytes >= Out.Parameters[P].bytes())
          continue;
        const auto Cell = Registers.IntegerArguments[P];
        if (!ParameterReader.assigns(Cell) &&
            !ParameterReader.usesOnlyLowBytes(Cell, Bytes))
          Out.WiderInputs |= static_cast<uint8_t>(1u << P);
      }
    }
  }
  llvm::sort(Out.Callees);
  Out.Callees.erase(std::unique(Out.Callees.begin(), Out.Callees.end()),
                    Out.Callees.end());
  llvm::sort(Out.SlotCallees);
  Out.SlotCallees.erase(
      std::unique(Out.SlotCallees.begin(), Out.SlotCallees.end()),
      Out.SlotCallees.end());
  Out.Writes = Evaluator.ownWrites();
}

bool Worker::leavesArguments(const Statement &S) const {
  return llvm::none_of(
      Body.outs(Body.Blocks[S.Block]), [&](const CellValue &Left) {
        const ValueNode &N = Values.node(Left.V);
        // The slot's own address or word may pass through any register.
        if ((N.Kind == ValueKind::Entry && N.A == Left.Cell &&
             N.B == Graph.Entry) ||
            (N.Kind == ValueKind::Load && Values.asConstant(N.A) == S.Target) ||
            Values.asConstant(Left.V) == S.Target)
          return false;
        return Left.Cell == Registers.FloatArgumentCount ||
               Left.Cell == Registers.ResultAddress ||
               llvm::is_contained(Registers.IntegerArguments, Left.Cell) ||
               llvm::is_contained(Registers.FloatArguments, Left.Cell);
      });
}

void Worker::findNamedTransfers() {
  NamedTransfers.clear();
  OpaqueBody = false;
  for (uint32_t Id : Graph.Order)
    for (const Statement &S : Body.statements(Body.Blocks[Id])) {
      if (S.isNamedTransfer())
        NamedTransfers.push_back(
            static_cast<uint32_t>(&S - Body.Statements.data()));
      OpaqueBody |= S.Kind == StatementKind::Gap || S.hasUnknownSuccessor();
    }
}

uint8_t
Worker::bytesRead(bool Printed, std::array<uint8_t, kParameterFacts> &Bytes,
                  llvm::SmallVectorImpl<std::pair<va_t, bool>> &Narrowed) {
  Bytes = {};
  if (Graph.Entry == NoBlock)
    return 0;
  const unsigned Integers =
      std::min<unsigned>(Registers.IntegerArguments.size(), kParameterFacts);
  uint8_t Live = 0;
  for (unsigned P = 0; P < Integers; ++P)
    if (Flow.liveIn(Graph.Entry, Registers.IntegerArguments[P]))
      Live |= static_cast<uint8_t>(1u << P);
  if (Printed) {
    llvm::copy(Printer.parameterBytesRead(), Bytes.begin());
    llvm::append_range(Narrowed, Printer.narrowedDestinations());
    return Live;
  }
  // A body with a skipped instruction reads what nobody knows.
  findNamedTransfers();
  if (OpaqueBody)
    return Live;
  ParameterReader.start(Graph, Body, Flow, /*Settled=*/true, NamedTransfers);
  ParameterReader.widths({}, {}, ParameterBytes, &Narrowed);
  for (unsigned P = 0; P < Integers; ++P)
    Bytes[P] = ParameterBytes[Registers.IntegerArguments[P]];
  return Live;
}

void Worker::givenArguments(
    llvm::SmallVectorImpl<fast::GivenArgument> &Given) const {
  using Origin = fast::GivenArgument::Origin;
  const size_t Integers = std::min(size_t(Registers.IntegerArguments.size()),
                                   size_t(kParameterFacts));
  // Whether the function gives a register another value anywhere, by cell.
  llvm::SmallDenseMap<uint32_t, bool, 8> Assigned;
  for (uint32_t I : NamedTransfers) {
    const Statement &S = Body.Statements[I];
    if (S.ThroughSlot)
      continue;
    const llvm::ArrayRef<Value> Operands = Body.operands(S);
    const uint16_t Passed = Flow.passed(S), HandedOn = Flow.forwarded(S);
    for (unsigned P = 0; P < Integers; ++P) {
      // How wide a value is says something of the argument only where the
      // convention has the caller widen a narrower one to the register.
      const uint32_t Cell = Registers.IntegerArguments[P];
      const bool Widens =
          Registers.ExtendedArgumentBytes >= Registers.cellBytes(Cell);
      fast::GivenArgument G{S.Target, static_cast<uint8_t>(P)};
      if (P < Operands.size() && Operands[P] != NoValue &&
          ((Passed >> P) & 1)) {
        const Value V = Operands[P];
        fast::describeGiven(Values, V, G);
        unsigned Own = 0;
        if (const std::optional<uint64_t> Bits = Values.asConstant(V)) {
          // Zero may be a null pointer, and is a number of any width.
          if (*Bits == 0)
            continue;
          G.By = Values.node(V).Aux == ValueGraph::IsAddress &&
                         !stringAt(Image, *Bits,
                                   /*AmongCode=*/Names.Fixed != nullptr)
                              .empty()
                     ? Origin::String
                     : Origin::Constant;
        } else if (Widens && ParameterReader.isPassedOn(V, Own, Assigned) &&
                   Own < kParameterFacts) {
          G.By = Origin::Parameter;
          G.Own = static_cast<uint8_t>(Own);
        }
      } else if (Widens && ((HandedOn >> P) & 1)) {
        G.By = Origin::Parameter;
        G.Own = G.Position;
      }
      if (Widens || G.By == Origin::String || G.By == Origin::Constant)
        Given.push_back(G);
    }
  }
  fast::sortGiven(Given);
}

void Worker::readParameters(ParameterFacts &Own, uint8_t *OnlyPassed,
                            llvm::SmallVectorImpl<ParameterPass> *Passes) {
  Own = {};
  if (OnlyPassed)
    *OnlyPassed = 0;
  if (Graph.Entry == NoBlock)
    return;
  const unsigned Integers =
      std::min<unsigned>(Registers.IntegerArguments.size(), kParameterFacts);
  // An instruction that was skipped, or a jump whose destinations are not
  // all known, may read anything: such a body says nothing its callers can
  // rely on.
  if (OpaqueBody)
    return;
  ParameterReader.start(Graph, Body, Flow, /*Settled=*/!Passes, NamedTransfers);
  ParameterReader.widths({}, {}, ParameterBytes, nullptr, Passes,
                         Passes ? OnlyPassed : nullptr);
  // The registers as wide as an address that it is entered with a value
  // in may be pointers.
  llvm::SmallVector<ParameterReads::Candidate, kParameterFacts> Candidates;
  for (unsigned P = 0; P < Integers; ++P)
    if (const uint32_t Cell = Registers.IntegerArguments[P];
        Registers.cellBytes(Cell) == Registers.AddressBytes &&
        Flow.liveIn(Graph.Entry, Cell))
      Candidates.push_back({Cell, 0, false, 0});
  // What it does with the words as wide as an address one points to.
  llvm::SmallVector<ParameterReads::Candidate, kParameterFacts> Words(
      Candidates.size(), {ParameterReads::NoCell, 0, true, 0});
  if (!Candidates.empty()) {
    ParameterReader.accesses(Candidates, ParameterAccesses);
    ParameterReader.pointers(Candidates, ParameterAccesses, {}, 0, {},
                             Registers.AddressBytes > 4);
    if (Function.Floating || Body.ReadIntrinsics)
      ParameterReader.floatingElements(Candidates);
    ParameterReader.words(
        Candidates, Words,
        [&](const ParameterReads::Candidate &W) {
          return W.mayPointToWords(Registers.AddressBytes) &&
                 !(W.Seen & ParameterFact::IsIndex);
        },
        [&](Value V) -> uint8_t {
          return Values.isStack(V) ? uint8_t(ParameterFact::IsPointer)
                                   : ParameterReader.givenResult(V);
        },
        ParameterAccesses, {});
  }
  for (unsigned P = 0; P < Integers; ++P) {
    const uint32_t Cell = Registers.IntegerArguments[P];
    unsigned Uses = 0;
    ElementFact At;
    RecordName Record = RecordName::None;
    for (const ParameterReads::Candidate &W : Candidates)
      if (W.Cell == Cell) {
        Uses = W.Seen;
        if (const CallFacts *Known = Flow.facts())
          Record = W.record(Known->Records);
        At =
            W.told(Words[&W - Candidates.begin()].Seen, Registers.AddressBytes);
        // A pointer to bytes by what the function does itself is one to its
        // callers, whatever a destination it is passed on to does with it.
        if (Passes && W.isBytes())
          for (ParameterPass &Pass : *Passes)
            if (Pass.From == P)
              Pass.Certain = false;
      }
    Own[P] = ParameterFact(ParameterBytes[Cell], Uses, At, Record);
  }
}

void Worker::incomingWords(uint32_t &Read, uint32_t &PassedOn,
                           bool &Leaves) const {
  Read = 0;
  PassedOn = ~uint32_t(0);
  Leaves = false;
  // A jump that leaves the function ends its block, past every store of
  // the block.
  const auto EndsLeaving = [&](uint32_t Id) {
    const llvm::ArrayRef<Statement> Statements =
        Body.statements(Body.Blocks[Id]);
    return !Statements.empty() && leavesFor(Statements.back());
  };
  uint32_t AnyStored = 0;
  for (uint32_t Id : Graph.Order) {
    Read |= Body.Blocks[Id].IncomingRead;
    AnyStored |= Body.Blocks[Id].IncomingStored;
    Leaves |= EndsLeaving(Id);
  }
  // Where the function stores none, it reads each as it was passed and
  // leaves each in place.
  if (!AnyStored)
    return;
  // The words stored to on every path from the start to where each block
  // starts; a path starts at the entry and where unwinding enters.
  llvm::SmallVector<uint32_t, 64> Stored(Graph.Blocks.size(), ~uint32_t(0));
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (uint32_t Id : Graph.Order) {
      const Block &B = Graph.Blocks[Id];
      uint32_t In = 0;
      if (Id != Graph.Entry && !B.ExceptionEntry) {
        In = ~uint32_t(0);
        for (uint32_t Pred : Graph.preds(B))
          if (Graph.Blocks[Pred].OrderIndex != NoBlock)
            In &= Stored[Pred] | Body.Blocks[Pred].IncomingStored;
      }
      if (In != Stored[Id]) {
        Stored[Id] = In;
        Changed = true;
      }
    }
  }
  Read = 0;
  for (uint32_t Id : Graph.Order)
    Read |= Body.Blocks[Id].IncomingRead & ~Stored[Id];
  if (!Leaves)
    return;
  PassedOn = 0;
  for (uint32_t Id : Graph.Order)
    if (EndsLeaving(Id))
      PassedOn |= ~(Stored[Id] | Body.Blocks[Id].IncomingStored);
}

unsigned Worker::stackWords(bool &Reaches, uint64_t *Widths, uint32_t *PassedOn,
                            uint32_t *Takes) const {
  const unsigned Word = Registers.stackWord();
  unsigned Words = 0;
  // Where the words lie in room the caller keeps for them, as on x86-64,
  // the function takes those it reads before it stores to them on some
  // path from its start, as it takes a register it reads before it writes
  // it: a word it stores to first is room it uses, as the one Go spills a
  // register argument to. The accesses then say only how wide each is.
  const bool InRoom = !Registers.ArgumentsOnStack;
  uint32_t Taken = 0, Passed = ~uint32_t(0);
  bool Leaves = false;
  if (InRoom)
    incomingWords(Taken, Passed, Leaves);
  if (PassedOn)
    *PassedOn = Passed;
  if (Takes)
    *Takes = Taken;
  // A function that reads none takes none, and where it leaves for no
  // other function, whether it takes the address of one changes nothing.
  if (InRoom && !Taken && !Leaves)
    return 0;
  // The widest access of each word, where every one starts at its first
  // byte and stays in it; a word accessed otherwise is whole.
  std::array<uint8_t, fast::limits::kMaxStackArguments> Widest{};
  // An access of the bytes [Offset, Offset + Size) from the stack pointer
  // the function starts with. The words start above the address the call
  // returns to, past any room the convention keeps there for registers.
  const int64_t First = Registers.StackArgumentsAtEntry;
  const auto Access = [&](int64_t Offset, unsigned Size) {
    if (Offset + int64_t(Size) <= First)
      return;
    const uint64_t Past = static_cast<uint64_t>(Offset + Size - First);
    const uint64_t Count = (Past + Word - 1) / Word;
    if (Count > fast::limits::kMaxStackArguments) {
      Reaches = true;
      return;
    }
    Words = std::max(Words, static_cast<unsigned>(Count));
    const uint64_t Start =
        Offset > First ? static_cast<uint64_t>(Offset - First) : 0;
    const uint64_t Low = Start / Word;
    // A narrow argument must occupy the low bytes of its slot. On a
    // big-endian machine a read at the slot base takes its high bytes.
    if (Registers.LittleEndian && Offset >= First && Start % Word == 0 &&
        Size < Word && Low < Count)
      Widest[Low] = std::max<uint8_t>(Widest[Low], static_cast<uint8_t>(Size));
    else
      for (uint64_t K = Low; K < Count; ++K)
        Widest[K] = static_cast<uint8_t>(Word);
  };
  // The address of a word up there, used as a value.
  const auto Value = [&](fast::Value V) {
    if (V != NoValue && Values.isStack(V) && Values.stackOffset(V) >= First &&
        Values.stackOffset(V) < fast::limits::kMaxStackReach)
      Reaches = true;
  };
  for (fast::Value V = 1; V < Values.size(); ++V) {
    const ValueNode &N = Values.node(V);
    switch (N.Kind) {
    case ValueKind::Load:
      if (N.Aux == 0 && Values.isStack(N.A) &&
          (!InRoom || Values.stackAfter(N.A) == 0))
        Access(Values.stackOffset(N.A), N.Size);
      break;
    case ValueKind::Operation:
      // An address a lifter widened to read through it is no value.
      if (N.Opcode == NdOp::INT_ZEXT && N.Size > Word &&
          Values.node(N.A).Size == Word)
        break;
      Value(N.A);
      Value(N.B);
      Value(N.C);
      break;
    case ValueKind::Piece:
      Value(N.A);
      Value(N.B);
      break;
    default:
      break;
    }
  }
  for (const Statement &S : Body.Statements) {
    if (S.Kind == StatementKind::Store) {
      if (S.Space == 0 && Values.isStack(S.A)) {
        if (!InRoom)
          Access(Values.stackOffset(S.A), S.Size);
      } else {
        Value(S.A);
      }
      Value(S.B);
      continue;
    }
    if (S.A != NoValue && S.Kind != StatementKind::Return)
      Value(S.A);
    if (S.Kind == StatementKind::Return || S.Kind == StatementKind::Stop)
      continue;
    // What a transfer passes: every operand but the stack pointer.
    const llvm::ArrayRef<fast::Value> Operands = Body.operands(S);
    const bool Transfers = S.Kind == StatementKind::Call ||
                           S.Kind == StatementKind::TailCall ||
                           S.Kind == StatementKind::RunsInto ||
                           S.Kind == StatementKind::ComputedJump;
    const size_t Pointer =
        Operands.size() - S.StackArguments - (Transfers ? 1 : 0);
    for (size_t K = 0; K < Operands.size(); ++K)
      if (!Transfers || K != Pointer)
        Value(Operands[K]);
  }
  // A register that carries such an address out of a block; out of one
  // that returns, only one the caller reads: a result, or a register the
  // call keeps.
  const auto ReadAfterReturn = [&](uint32_t Cell) {
    return Cell == Registers.IntegerResult ||
           Cell == Registers.IntegerResultHigh ||
           Cell == Registers.FloatResult || Cell == Registers.ResultAddress ||
           (Cell < Registers.CallPreserved.size() &&
            Registers.CallPreserved[Cell]);
  };
  for (uint32_t Id = 0; Id < Body.Blocks.size(); ++Id) {
    const llvm::ArrayRef<Statement> Statements =
        Body.statements(Body.Blocks[Id]);
    const bool Returns =
        !Statements.empty() && Statements.back().Kind == StatementKind::Return;
    for (const CellValue &Out : Body.outs(Body.Blocks[Id]))
      if (Out.Cell != Registers.StackPointer &&
          Out.Cell != Registers.FramePointer &&
          Out.Cell != Registers.CallerStackPointer &&
          (!Returns || ReadAfterReturn(Out.Cell)))
        Value(Out.V);
  }
  if (InRoom)
    Words = static_cast<unsigned>(32 - llvm::countl_zero(Taken));
  if (Widths) {
    ArgumentShape Shape;
    for (unsigned K = 0; K < Words; ++K)
      if (Widest[K] != 0 && Widest[K] < Word)
        setStackArgumentBytes(Shape, K, Widest[K], Word);
    *Widths = Shape.StackWidths;
  }
  return Words;
}

void Worker::pairEvidence(PairSummary &Out, va_t ThunkSlot) const {
  Out.HighReads.clear();
  Out.SlotHighReads.clear();
  Out.HighPassed.clear();
  Out.HighArguments = 0;
  Out.HighFrom.clear();
  Out.SlotHighFrom.clear();
  Out.HighPast.clear();
  Out.HighSet = false;
  const auto Unique = [](AddressList &List) {
    llvm::sort(List);
    List.erase(std::unique(List.begin(), List.end()), List.end());
  };
  // A call whose second result a caller reads returns a value there: the
  // cell is the callee's to change, so nothing else of the caller's can be
  // in it. Only a call of a known destination says of which.
  llvm::SmallVector<uint32_t, 8> Calls;
  llvm::SmallVector<FunctionFlow::PassedResult, 8> Passed;
  Flow.secondResultsRead(Graph, Body, Calls, Passed);
  for (uint32_t Id : Calls) {
    const Statement &S = Body.Statements[Id];
    if (S.Kind == StatementKind::Call && S.A == NoValue)
      (S.ThroughSlot ? Out.SlotHighReads : Out.HighReads).push_back(S.Target);
  }
  for (const FunctionFlow::PassedResult &P : Passed) {
    const Statement &From = Body.Statements[P.From];
    const Statement &To = Body.Statements[P.To];
    if (From.Kind == StatementKind::Call && From.A == NoValue &&
        To.A == NoValue)
      Out.HighPassed.push_back({From.Target, To.Target, From.ThroughSlot,
                                To.ThroughSlot, P.Stack, P.Position});
  }
  Unique(Out.HighReads);
  Unique(Out.SlotHighReads);
  // A function that does nothing but jump through an import's slot
  // returns what the import does, whether or not its jump shows the slot.
  if (ThunkSlot != InvalidVA) {
    Out.HighSet = true;
    Out.SlotHighFrom.push_back(ThunkSlot);
    return;
  }
  // What leaves the cell set where the function leaves: a call or a jump
  // to a known destination leaves what that returns there.
  bool Set = true, Leaves = false;
  const auto From = [&](const Statement &S) {
    if (S.A != NoValue ||
        (S.Kind == StatementKind::ComputedJump && !S.ThroughSlot)) {
      Set = false;
      return;
    }
    (S.ThroughSlot ? Out.SlotHighFrom : Out.HighFrom).push_back(S.Target);
  };
  const uint32_t High = Registers.IntegerResultHigh;
  const auto Writes = [&](const BlockBody &B) {
    return llvm::any_of(Body.outs(B),
                        [&](const CellValue &C) { return C.Cell == High; });
  };
  std::vector<uint32_t> &Seen = PairSeen;
  Seen.assign(Graph.Blocks.size(), NoBlock);
  llvm::SmallVector<uint32_t, 16> Work;
  for (uint32_t Id : Graph.Order) {
    for (const Statement &S : Body.statements(Body.Blocks[Id])) {
      if (S.Kind == StatementKind::TailCall ||
          S.Kind == StatementKind::RunsInto ||
          (S.Kind == StatementKind::ComputedJump && S.Jump == JumpKind::Tail)) {
        Leaves = true;
        From(S);
        continue;
      }
      if (S.Kind != StatementKind::Return)
        continue;
      // Back from the return over the blocks that leave the cell as they
      // find it: each path has to set it before the function starts.
      Leaves = true;
      Work.clear();
      Work.push_back(Id);
      Seen[Id] = Id;
      while (!Work.empty() && Set) {
        const uint32_t At = Work.pop_back_val();
        const BlockBody &B = Body.Blocks[At];
        // The block's calls leave alone what the cell held before them. It is
        // what the function returns if none of them was passed it, which is
        // known when the arguments of each are.
        if (B.ResultUses[2] & ResultPastCall)
          for (const Statement &Call : Body.statements(B)) {
            if (Call.Kind != StatementKind::Call)
              continue;
            if (Call.A != NoValue || Call.ThroughSlot)
              Set = false;
            else
              Out.HighPast.push_back(Call.Target);
          }
        // What an instruction last wrote there, nothing read before the
        // function returns: optimized code keeps no such write but for the
        // result.
        if (Writes(B)) {
          if (B.ResultUses[2] & ResultReadSince)
            Set = false;
          continue;
        }
        if (B.ResultOf[1] != NoStatement) {
          From(Body.Statements[B.ResultOf[1]]);
          continue;
        }
        if (B.ResultUses[2] & ResultReadFirst) {
          Set = false;
          break;
        }
        const Block &Node = Graph.Blocks[At];
        if (At == Graph.Entry || Node.ExceptionEntry ||
            Graph.preds(Node).empty()) {
          Set = false;
          break;
        }
        for (uint32_t Pred : Graph.preds(Node))
          if (Seen[Pred] != Id) {
            Seen[Pred] = Id;
            Work.push_back(Pred);
          }
      }
    }
  }
  Out.HighSet = Set && Leaves;
  Unique(Out.HighFrom);
  Unique(Out.SlotHighFrom);
  Unique(Out.HighPast);
  if (Out.HighSet)
    Out.HighArguments = highArguments();
}

void Worker::resultSources(Summary &Out) {
  Out.ResultSourced = false;
  Out.ResultLargest = 0;
  Out.ResultCallees.clear();
  llvm::SmallVector<uint64_t, 8> Constants;
  llvm::SmallVector<uint32_t, 4> Calls;
  unsigned Narrowest = 8, NarrowestSigned = 8;
  bool Leaves = false;
  for (const Statement &S : Body.Statements) {
    switch (S.Kind) {
    case StatementKind::Return:
      if (!sourcesOf(Registers, Graph, Body, Values, Body.operands(S)[0],
                     Constants, Calls, Narrowest, NarrowestSigned))
        return;
      Leaves = true;
      break;
    // What a function it jumps or runs into returns, it returns.
    case StatementKind::TailCall:
    case StatementKind::RunsInto:
      if (S.ThroughSlot || S.A != NoValue)
        return;
      Out.ResultCallees.push_back(S.Target);
      Leaves = true;
      break;
    case StatementKind::ComputedJump:
      if (S.Jump != JumpKind::Table)
        return;
      break;
    default:
      break;
    }
  }
  if (!Leaves)
    return;
  for (uint64_t Constant : Constants)
    Out.ResultLargest = std::max(Out.ResultLargest, Constant);
  for (uint32_t Call : Calls)
    Out.ResultCallees.push_back(Body.Statements[Call].Target);
  llvm::sort(Out.ResultCallees);
  Out.ResultCallees.erase(llvm::unique(Out.ResultCallees),
                          Out.ResultCallees.end());
  Out.ResultNarrowest = static_cast<uint8_t>(Narrowest);
  Out.ResultNarrowestSigned = static_cast<uint8_t>(NarrowestSigned);
  Out.ResultSourced = true;
}

/// A function that only jumps through an import's slot is that import: gives
/// each the import's name and what is known of it. What is stated of the
/// function itself outranks that.
void nameStubs(llvm::ArrayRef<va_t> Entries, llvm::ArrayRef<Summary> Summaries,
               ImageNames &Names, CallFacts &Facts) {
  for (size_t I = 0; I < Entries.size(); ++I)
    if (const va_t Slot = Summaries[I].ThunkSlot; Slot != InvalidVA) {
      Names.nameThunk(Entries[I], Slot);
      if (const CalleeFacts *Known = Facts.find(Slot, true);
          Known && !Facts.stated(Entries[I]))
        Facts.Functions.try_emplace(Entries[I], *Known);
    }
}

/// Bound results in callee-first order. Each frame resumes at the callee it
/// needs. A cycle has no independently established bound, even if one of
/// its members also returns a constant on another path.
void collectResultBounds(llvm::ArrayRef<Summary> Summaries,
                         llvm::ArrayRef<va_t> Entries,
                         const llvm::DenseMap<va_t, size_t> &IndexOf,
                         llvm::DenseMap<va_t, uint64_t> &Bounds) {
  struct Frame {
    size_t Function;
    size_t NextCallee;
    uint64_t Largest;
  };
  llvm::SmallVector<Frame> Pending;
  std::vector<uint8_t> Visited(Entries.size());
  const auto Visit = [&](size_t I) {
    const Summary &S = Summaries[I];
    if (Visited[I] || !S.Read || !S.ResultSourced)
      return false;
    Visited[I] = true;
    Pending.push_back({I, 0, S.ResultLargest});
    return true;
  };
  for (size_t I = 0; I < Entries.size(); ++I) {
    if (!Visit(I))
      continue;
    while (!Pending.empty()) {
      Frame &F = Pending.back();
      const Summary &S = Summaries[F.Function];
      if (F.NextCallee == S.ResultCallees.size()) {
        if (sourcesFit(F.Largest, S.ResultNarrowest, S.ResultNarrowestSigned))
          Bounds.try_emplace(Entries[F.Function], F.Largest);
        Pending.pop_back();
        continue;
      }
      const va_t Callee = S.ResultCallees[F.NextCallee];
      if (const auto Bound = Bounds.find(Callee); Bound != Bounds.end()) {
        F.Largest = std::max(F.Largest, Bound->second);
        ++F.NextCallee;
        continue;
      }
      // An unlisted, unread or already visited callee with no bound
      // leaves this function unbounded too.
      const auto Found = IndexOf.find(Callee);
      if (Found == IndexOf.end() || !Visit(Found->second))
        Pending.pop_back();
    }
  }
}

bool Worker::readsResultLater(uint32_t From, unsigned K) const {
  if (LaterSeen.size() < Graph.Blocks.size())
    LaterSeen.resize(Graph.Blocks.size(), 0);
  if (++LaterSearch == 0) {
    std::fill(LaterSeen.begin(), LaterSeen.end(), 0);
    LaterSearch = 1;
  }
  llvm::SmallVector<uint32_t, 16> Later{From};
  bool Read = false;
  while (!Later.empty() && !Read)
    Graph.forEachSuccessor(
        Graph.Blocks[Later.pop_back_val()], [&](uint32_t To) {
          if (Read || LaterSeen[To] == LaterSearch)
            return;
          LaterSeen[To] = LaterSearch;
          const uint8_t Uses = Body.Blocks[To].ResultUses[UseOf[K]];
          if (Uses & ResultReadFirst)
            Read = true;
          else if (!(Uses & (ResultWritten | ResultLeftByCall)))
            Later.push_back(To);
        });
  return Read;
}

void Worker::usedResults(const CallFacts &Facts,
                         llvm::SmallVectorImpl<va_t> &Needed) const {
  const uint32_t Cell = Registers.IntegerResult;
  if (Cell == UINT32_MAX)
    return;
  // One stated to return nothing leaves in the cell nothing it returns:
  // what is handed back of that is not read by it. Only an instruction that
  // reads it says otherwise.
  const auto StatedNothing = [&](const Statement &S) {
    const CalleeFacts *Known = Facts.stated(S.Target);
    return Known && Known->Stated->Returns == StatedFunction::Result::Nothing;
  };
  for (uint32_t Id : Graph.Order) {
    const BlockBody &B = Body.Blocks[Id];
    const auto Statements = Body.statements(B);
    for (const Statement &S : Statements) {
      if (S.Kind == StatementKind::Call) {
        // A value can be read by an instruction here, carried to a later
        // block, or returned directly without a further instruction read.
        if (!S.ResultRead) {
          const auto Index = static_cast<uint32_t>(&S - Body.Statements.data());
          if (B.ResultOf[0] != Index)
            continue;
          const Statement &Last = Statements.back();
          if (!Flow.liveOut(Id, Cell) && !(Last.Kind == StatementKind::Return &&
                                           Flow.returnsInteger(Last)))
            continue;
          if (StatedNothing(S) &&
              !(Flow.liveOut(Id, Cell) && readsResultLater(Id, 0)))
            continue;
        }
      } else if ((S.Kind != StatementKind::TailCall &&
                  S.Kind != StatementKind::RunsInto) ||
                 Flow.returnsNothing() || StatedNothing(S)) {
        continue;
      }
      if (!S.ThroughSlot && S.A == NoValue &&
          Facts.VoidResults.contains(S.Target))
        Needed.push_back(S.Target);
    }
  }
}

bool Worker::isFunctionTable(fast::Value From, fast::Value To) const {
  const auto IsAddress = [&](fast::Value V) {
    return V != NoValue && Values.isConstant(V) &&
           Values.node(V).Aux == ValueGraph::IsAddress;
  };
  if (!IsAddress(From) || !IsAddress(To))
    return false;
  const va_t Begin = Values.constantBits(From), End = Values.constantBits(To);
  const unsigned Word = Image.getPointerSize();
  if (End <= Begin || (End - Begin) % Word != 0 ||
      (End - Begin) / Word > fast::limits::kMaxFunctionTable)
    return false;
  const Segment *Seg = Image.getSegmentFor(Begin);
  if (!Seg || End - Seg->VA > Seg->Data.size())
    return false;
  bool Any = false;
  for (va_t At = Begin; At != End; At += Word) {
    const uint64_t Bits = wordAt(Seg->Data.data() + (At - Seg->VA), Word,
                                 archLittleEndian(Image.Arch));
    if (Bits == 0)
      continue;
    if (!std::binary_search(Entries.begin(), Entries.end(),
                            Bits & ~Registers.JumpClears))
      return false;
    Any = true;
  }
  return Any;
}

void Worker::handsBackAgain(const Statement &Call, Summary &Out) const {
  if (Call.Kind == StatementKind::Call && Call.A == NoValue &&
      !Call.ThroughSlot)
    Out.ResultAgain.push_back(Call.Target);
  else
    Out.Shape.Open = true;
}

// A compare can be the last use of a value in the result register
// because it selects between that value and the other operand. Require
// a direct join and an arm that only puts the other operand in the
// result register. A test followed by a conditional store proves no result.
bool Worker::selectsResult(uint32_t Id, fast::Value V) const {
  const Block &B = Graph.Blocks[Id];
  if (B.Next == NoBlock || B.Taken == NoBlock || B.Next == B.Taken ||
      B.Next == Id || B.Taken == Id)
    return false;
  const auto Statements = Body.statements(Body.Blocks[Id]);
  if (Statements.empty() || Statements.back().Kind != StatementKind::Branch)
    return false;
  const auto &Test = Values.node(Statements.back().A);
  if (Test.Kind != ValueKind::Operation ||
      (Test.Opcode != NdOp::INT_LESS && Test.Opcode != NdOp::INT_LESSEQUAL &&
       Test.Opcode != NdOp::INT_SLESS && Test.Opcode != NdOp::INT_SLESSEQUAL))
    return false;
  const auto Other = Test.A == V ? Test.B : Test.B == V ? Test.A : NoValue;
  const uint32_t Result = Registers.IntegerResult;
  if (Other == NoValue || Other == V ||
      Values.node(V).Size != Registers.cellBytes(Result) ||
      Values.node(Other).Size != Values.node(V).Size)
    return false;
  const auto Copies = [&](uint32_t Arm, uint32_t Join) {
    const Block &Step = Graph.Blocks[Arm];
    const BlockBody &Move = Body.Blocks[Arm];
    if (Step.PredCount != 1 || Step.ExceptionEntry || Step.Next != Join ||
        Step.Taken != NoBlock || Step.CaseCount ||
        !Body.statements(Move).empty() || Move.ResultUses[0] != ResultWritten)
      return false;
    for (const auto &Out : Body.outs(Move)) {
      if (Out.Cell != Result)
        continue;
      if (Out.V == Other)
        return true;
      const auto &In = Values.node(Out.V);
      if (In.Kind != ValueKind::Entry || In.B != Arm ||
          In.Size != Values.node(Other).Size)
        return false;
      return llvm::any_of(Body.outs(Body.Blocks[Id]), [&](const CellValue &C) {
        return C.Cell == In.A && C.V == Other;
      });
    }
    return false;
  };
  return Copies(B.Next, B.Taken) || Copies(B.Taken, B.Next);
}

bool Worker::resultStackWord(fast::Value V) const {
  const auto &Word = Values.node(V);
  return Registers.ListsStackArguments && Word.Kind == ValueKind::Load &&
         Word.Aux == 0 &&
         Word.Size == Registers.cellBytes(Registers.IntegerResult) &&
         Word.Size == Registers.stackWord() && Values.isStack(Word.A) &&
         Values.stackOffset(Word.A) >= Registers.StackArgumentsAtEntry &&
         (Values.stackOffset(Word.A) - Registers.StackArgumentsAtEntry) %
                 Word.Size ==
             0;
}

void Worker::resultShape(fast::Value V, Summary &Out) const {
  const unsigned Cell = Registers.cellBytes(Registers.IntegerResult);
  // C's int is as wide as the register, or its low half.
  constexpr unsigned Int = 4;
  fast::ResultShape &Shape = Out.Shape;
  if (Cell < Int)
    return;
  if (const fast::Value Low = Values.lowOnly(V); Low != NoValue) {
    Shape.Low = std::max(Shape.Low, Values.node(Low).Size);
    return;
  }
  // Where the convention widens an int by its sign, a number so widened may be
  // one.
  const bool Widens = Registers.widensResults();
  const ValueNode &N = Values.node(V);
  if (Values.isConstant(V)) {
    // An address, or a number no int holds. Any other may be of any type.
    if (N.Aux != ValueGraph::NotAddress ||
        (Values.constantBits(V) >> 32 &&
         !(Widens && llvm::isInt<32>(Values.signedConstant(V)))))
      Shape.Whole = std::max(Shape.Whole, N.Size);
    else
      Shape.leaves(Int, /*Zero=*/Values.constantBits(V) == 0);
    return;
  }
  // All of what a call returned says as much of it as the one called does.
  if (N.Kind == ValueKind::Result) {
    if (N.B == 0)
      handsBackAgain(Body.Statements[N.A], Out);
    else
      Shape.Open = true;
    return;
  }
  // What a value is made of below the zeros it is widened with and the low
  // bytes taken of it.
  const auto Inside = [&](fast::Value Of) {
    while (Values.isOperation(Of, NdOp::INT_ZEXT) ||
           (Values.isOperation(Of, NdOp::SUBBYTES) &&
            Values.asConstant(Values.node(Of).B) == 0))
      Of = Values.node(Of).A;
    return Of;
  };
  // The low bytes written over the rest of a value the function made are all
  // of the result, but for those put where a shift made room for them and for
  // bits of the value changed in place. A mask that also clears the highest
  // of the bits below leaves nothing the value above them could mean.
  fast::Value Old = NoValue, Low = NoValue;
  if (Values.lowBytesWritten(V, Old, Low)) {
    const ValueNode &L = Values.node(Low);
    const bool InPlace =
        L.Kind == ValueKind::Operation &&
        (L.Opcode == NdOp::INT_AND || L.Opcode == NdOp::INT_OR ||
         L.Opcode == NdOp::INT_XOR || L.Opcode == NdOp::INT_NOT) &&
        (Inside(L.A) == Inside(Old) ||
         (L.B != NoValue && Inside(L.B) == Inside(Old)));
    const bool Part =
        InPlace ? L.Opcode != NdOp::INT_AND || !Values.isConstant(L.B) ||
                      Values.signedConstant(L.B) < 0
                : Values.knownTrailingZeros(
                      Old, fast::limits::kMaxAlignmentDepth) >= L.Size * 8u;
    // A whole argument loaded into the result register and then
    // patched in its low bytes supplies the high bytes too. Values
    // that only preserve an old destination were handled by lowOnly.
    if (L.Size < Int && !Part && !resultStackWord(Old)) {
      Shape.leaves(L.Size);
      return;
    }
    V = Old;
  }
  while (Values.isOperation(V, NdOp::INT_ZEXT))
    V = Values.node(V).A;
  if (Widens && Values.isOperation(V, NdOp::INT_SEXT) &&
      Values.node(Values.node(V).A).Size <= Int) {
    Shape.Whole = std::max<uint8_t>(Shape.Whole, Int);
    return;
  }
  const unsigned Bytes = Values.node(V).Size;
  if (Bytes >= Int)
    Shape.Whole = std::max<uint8_t>(
        Shape.Whole, std::min<unsigned>(llvm::bit_ceil(Bytes), Cell));
  // A number narrower than an int, widened to one: C widens a truth value it
  // computes, and in a program with narrower types of its own a number read
  // is returned as what it is.
  else
    Shape.leaves(ReturnsNarrow && !Values.isTruth(V) ? Bytes : Int);
}

void Worker::resultEvidence(Summary &Out) {
  Out.ResultReads.clear();
  Out.SlotResultReads.clear();
  Out.SecondReads.clear();
  Out.ResultFrom.clear();
  Out.SlotResultFrom.clear();
  Out.ResultUnset = Out.ResultAsFound = Out.ResultUsed = false;
  Out.PreservesInputOnExit = Out.OtherDispatchExit = false;
  Out.BIOSClobbersResult = false;
  Out.ResultUnknown = Out.ResultFloats = false;
  Out.ResultSet = Out.ResultConstant = false;
  Out.KernelStatus = false;
  Out.ReturnsKernelError = false;
  Out.WarningExit = false;
  Out.SharedAddressesOnly = true;
  Out.Shape = {};
  Out.ResultAgain.clear();
  Out.ResultPassed.clear();
  Out.Addresses.clear();
  Out.CallsPointer = Out.PointerResultRead = false;
  Out.Tables.clear();
  const auto Unique = [](AddressList &List) {
    llvm::sort(List);
    List.erase(std::unique(List.begin(), List.end()), List.end());
  };
  // The functions whose addresses its values hold.
  for (const fast::Value V : Values.watched())
    if (Values.node(V).Size == Registers.AddressBytes)
      if (const va_t Bits = Values.constantBits(V) & ~Registers.JumpClears;
          std::binary_search(Entries.begin(), Entries.end(), Bits))
        Out.Addresses.push_back(Bits);
  Unique(Out.Addresses);
  const uint32_t Result = Registers.IntegerResult;
  if (Result == UINT32_MAX) {
    Out.ResultUnknown = true;
    return;
  }
  const uint32_t Cells[3] = {Registers.IntegerResult,
                             Registers.IntegerResultHigh,
                             Registers.FloatResult};
  // The calls whose results it reads: in the block, or as a later block
  // finds them in the result cells.
  for (uint32_t Id : Graph.Order) {
    const BlockBody &B = Body.Blocks[Id];
    for (const Statement &S : Body.statements(B)) {
      if (S.Kind != StatementKind::Call)
        continue;
      const auto Index = static_cast<uint32_t>(&S - Body.Statements.data());
      if (S.A != NoValue) {
        Out.CallsPointer = true;
        Out.PointerResultRead |= S.ResultRead || (B.ResultOf[0] == Index &&
                                                  Flow.liveOut(Id, Result) &&
                                                  readsResultLater(Id, 0));
        continue;
      }
      if (const llvm::ArrayRef<fast::Value> Operands = Body.operands(S);
          !S.ThroughSlot && Registers.IntegerArguments.size() >= 2 &&
          Operands.size() >= 2 && isFunctionTable(Operands[0], Operands[1]))
        Out.Tables.push_back({Values.constantBits(Operands[0]),
                              Values.constantBits(Operands[1]), S.Target});
      // A floating result read says only that the callee returns one,
      // which its own returns say: compilers keep a floating register
      // across a call of a function they know leaves it alone.
      const auto ReadLater = [&](unsigned K) {
        return Cells[K] != UINT32_MAX && B.ResultOf[K] == Index &&
               Flow.liveOut(Id, Cells[K]) && readsResultLater(Id, K);
      };
      if (S.ResultRead || ReadLater(0)) {
        if (S.ThroughSlot)
          Out.SlotResultReads.push_back(S.Target);
        else
          Out.ResultReads.push_back({S.Target, S.ResultBytes});
      } else if (S.SecondRead || ReadLater(1))
        (S.ThroughSlot ? Out.SlotResultReads : Out.SecondReads)
            .push_back(S.Target);
    }
  }
  // One of each function, with the most bytes of it read.
  llvm::sort(Out.ResultReads, [](const auto &A, const auto &B) {
    return A.From != B.From ? A.From < B.From : A.Bytes > B.Bytes;
  });
  Out.ResultReads.erase(std::unique(Out.ResultReads.begin(),
                                    Out.ResultReads.end(),
                                    [](const auto &A, const auto &B) {
                                      return A.From == B.From;
                                    }),
                        Out.ResultReads.end());
  // A call result used directly as the base of a memory access is
  // independent evidence about a full-width result. Stripping a constant
  // field displacement is safe. Do not follow an index, a masked value
  // or the bits of another register used to build the address.
  if (Flow.facts() && Flow.facts()->CheckKernelCalls &&
      !Out.ResultReads.empty()) {
    const auto ReadOf = [&](fast::Value V) -> Summary::ResultRead * {
      const ValueNode &R = Values.node(V);
      if (R.Kind != ValueKind::Result || R.B != 0)
        return nullptr;
      const Statement &Call = Body.Statements[R.A];
      if (Call.Kind != StatementKind::Call || Call.A != NoValue ||
          Call.ThroughSlot)
        return nullptr;
      auto It = llvm::lower_bound(Out.ResultReads, Call.Target,
                                  [](const Summary::ResultRead &Use, va_t At) {
                                    return Use.From < At;
                                  });
      return It != Out.ResultReads.end() && It->From == Call.Target ? &*It
                                                                    : nullptr;
    };
    // Test the actual branch, not every temporary produced while decoding
    // flags. A word compared with zero as signed, or its isolated sign bit,
    // can corroborate an error returned on only one path of the callee.
    const auto SignTest = [&](fast::Value V) {
      if (V == NoValue)
        return;
      const ValueNode *Test = &Values.node(V);
      if (Test->Kind == ValueKind::Operation && Test->Opcode == NdOp::BOOL_NOT)
        Test = &Values.node(Test->A);
      if (Test->Kind != ValueKind::Operation)
        return;
      const auto Equal = [&](fast::Value X, uint64_t Bits) {
        return X != NoValue && Values.isConstant(X) &&
               Values.constantBits(X) == Bits;
      };
      if (Test->Opcode == NdOp::INT_SLESS && Equal(Test->B, 0)) {
        V = Test->A;
      } else if (Test->Opcode == NdOp::INT_SLESSEQUAL && Equal(Test->A, 0)) {
        V = Test->B;
      } else {
        // TBZ/TBNZ of bit 31 compares (result >> 31) & 1 against zero.
        if ((Test->Opcode == NdOp::INT_EQUAL ||
             Test->Opcode == NdOp::INT_NOTEQUAL) &&
            Equal(Test->B, 0))
          Test = &Values.node(Test->A);
        if (Test->Kind == ValueKind::Operation &&
            Test->Opcode == NdOp::INT_AND && Equal(Test->B, 1))
          Test = &Values.node(Test->A);
        // The bit test can take the low byte of the shifted word
        // before applying its mask. A different byte is not bit 31.
        if (Test->Kind == ValueKind::Operation && Test->Size == 1 &&
            Test->Opcode == NdOp::SUBBYTES && Equal(Test->B, 0))
          Test = &Values.node(Test->A);
        if (Test->Kind != ValueKind::Operation ||
            (Test->Opcode != NdOp::INT_RIGHT &&
             Test->Opcode != NdOp::INT_ASHR) ||
            !Equal(Test->B, 31))
          return;
        V = Test->A;
      }
      const auto &Word = Values.node(V);
      if (Word.Size != 4)
        return;
      if (Word.Kind == ValueKind::Operation && Word.Opcode == NdOp::SUBBYTES &&
          Equal(Word.B, 0))
        V = Word.A;
      if (auto *Read = ReadOf(V); Read && Read->Bytes >= 4)
        Read->TestsSign = true;
    };
    const auto Address = [&](fast::Value V) {
      if (V == NoValue)
        return;
      const ValueNode &X = Values.node(V);
      if (X.Size != Registers.AddressBytes)
        return;
      if (X.Kind == ValueKind::Operation && X.Opcode == NdOp::INT_ADD &&
          Values.isConstant(X.B) && llvm::isInt<13>(Values.signedConstant(X.B)))
        V = X.A;
      if (Values.node(V).Size == Registers.AddressBytes)
        if (auto *Read = ReadOf(V);
            Read && Read->Bytes == Registers.AddressBytes)
          Read->AsAddress = true;
    };
    for (auto V : Values.loads())
      if (const ValueNode &L = Values.node(V); !L.Aux)
        Address(L.A);
    for (const Statement &S : Body.Statements)
      if (S.Kind == StatementKind::Store && !S.Space)
        Address(S.A);
      else if (S.Kind == StatementKind::Branch)
        SignTest(S.A);
  }
  Unique(Out.SlotResultReads);
  Unique(Out.SecondReads);
  // A result left where it is, in a result cell that is also an argument
  // register, that a later transfer may pass on: a read only where its
  // callee takes that argument, which is known once the first pass is
  // done. A result an instruction moved elsewhere was read by it. What the
  // cell holds where a later block begins is the result of each call that
  // left it there on a path into that block. The second result cell also
  // holds what a call left there where the calls after it are known not to
  // write it: they left it alone by chance, and it is there for no other.
  uint32_t Stamp = static_cast<uint32_t>(Graph.Blocks.size());
  std::vector<uint32_t> &Visited = PairSeen;
  llvm::SmallVector<uint32_t, 16> Later;
  unsigned Positions[2];
  unsigned PositionCount = 0;
  for (unsigned P = 0; P < Registers.IntegerArguments.size(); ++P)
    if (Registers.IntegerArguments[P] == Cells[0] ||
        Registers.IntegerArguments[P] == Cells[1])
      if (PositionCount < 2)
        Positions[PositionCount++] = P;
  if (PositionCount)
    Visited.assign(Graph.Blocks.size(), NoBlock);
  for (const Statement &S : Body.Statements) {
    if (PositionCount == 0)
      break;
    if (S.A != NoValue ||
        !(S.Kind == StatementKind::Call || S.Kind == StatementKind::TailCall ||
          S.Kind == StatementKind::RunsInto))
      continue;
    const llvm::ArrayRef<fast::Value> Operands = Body.operands(S);
    for (unsigned Q = 0; Q < PositionCount; ++Q) {
      const unsigned P = Positions[Q];
      if (P >= Operands.size())
        continue;
      // Where a register before it has what a call left there too, the
      // code set none of them for this call.
      if (llvm::any_of(Operands.take_front(P), [&](fast::Value Before) {
            return Before != NoValue &&
                   Values.node(Before).Kind == ValueKind::Clobbered;
          }))
        continue;
      const auto Passed = [&](const Statement &From, bool Second) {
        if (From.Kind == StatementKind::Call && From.A == NoValue)
          Out.ResultPassed.push_back({From.Target, S.Target, From.ThroughSlot,
                                      S.ThroughSlot, false,
                                      static_cast<uint8_t>(P), Second});
      };
      const ValueNode &N = Values.node(Operands[P]);
      fast::Value Whole = Operands[P];
      if (N.Kind == ValueKind::Operation && N.Opcode == NdOp::SUBBYTES)
        Whole = N.A;
      const ValueNode &R = Values.node(Whole);
      if (R.Kind == ValueKind::Result) {
        const bool Second = R.B == ValueGraph::SecondResult;
        if (R.B <= 1 && (!Second || S.PassesSecond))
          Passed(Body.Statements[R.A], Second);
        continue;
      }
      const uint32_t Cell = Registers.IntegerArguments[P];
      if (R.Kind != ValueKind::Entry || R.A != Cell || R.B == Graph.Entry ||
          R.B >= Graph.Blocks.size())
        continue;
      const unsigned K = Cell == Cells[0] ? 0 : 1;
      if (K == 1 && S.AfterCall)
        continue;
      // The block itself may be on a path into it, around a loop.
      Later.clear();
      Later.push_back(R.B);
      ++Stamp;
      while (!Later.empty())
        for (uint32_t Pred : Graph.preds(Graph.Blocks[Later.pop_back_val()])) {
          if (Visited[Pred] == Stamp)
            continue;
          Visited[Pred] = Stamp;
          const BlockBody &B = Body.Blocks[Pred];
          if (K == 1 && B.LastCall != B.ResultOf[K])
            continue;
          if (B.ResultOf[K] != NoStatement)
            Passed(Body.Statements[B.ResultOf[K]], K == 1);
          else if (!(B.ResultUses[UseOf[K]] &
                     (ResultWritten | ResultLeftByCall)))
            Later.push_back(Pred);
        }
    }
  }
  // What each way out hands back: what a jump or a call there returns, or
  // what the function wrote to return. A value written and read again
  // before the return is a place it worked in, and the cell as the
  // function found it is its caller's.
  const auto From = [&](const Statement &S) {
    if (S.A != NoValue ||
        (S.Kind == StatementKind::ComputedJump && !S.ThroughSlot)) {
      Out.ResultUnknown = Out.Shape.Open = true;
      Out.OtherDispatchExit |= S.Kind != StatementKind::Call;
      return;
    }
    Out.Shape.Open |= S.ThroughSlot;
    (S.ThroughSlot ? Out.SlotResultFrom : Out.ResultFrom).push_back(S.Target);
  };
  // What the ways out hand back is the same whichever return a block is
  // walked back from: one walk from all of them, which goes through a block
  // once for the ways on which a later block reads the cell and once for
  // the others.
  // Keep just enough information to distinguish a status from a
  // single sentinel such as UINT32_MAX. Only consider constants that
  // the return walk actually reaches as definitions of the result.
  uint32_t Error = 0;
  bool Alternative = false, Conflict = false;
  const bool Kernel = Flow.facts() && Flow.facts()->CheckKernelCalls;
  enum : uint32_t { ReadLater = 1, NotReadLater = 2 };
  std::vector<uint32_t> &Seen = PairSeen;
  Seen.assign(Graph.Blocks.size(), 0);
  llvm::SmallVector<std::pair<uint32_t, uint32_t>, 16> Work;
  const auto Visit = [&](uint32_t Id, uint32_t Way) {
    if (Seen[Id] & Way)
      return;
    Seen[Id] |= Way;
    Work.push_back({Id, Way});
  };
  for (uint32_t Id : Graph.Order)
    for (const Statement &S : Body.statements(Body.Blocks[Id])) {
      if (S.Kind == StatementKind::TailCall ||
          S.Kind == StatementKind::RunsInto ||
          (S.Kind == StatementKind::ComputedJump && S.Jump == JumpKind::Tail)) {
        // What never returns hands nothing back.
        if (!neverReturnsFrom(S))
          From(S);
        continue;
      }
      if (S.Kind != StatementKind::Return)
        continue;
      if (Flow.returnsFloat(S)) {
        Out.ResultFloats = true;
        Out.CheckVoidExit = false;
        continue;
      }
      Visit(Id, NotReadLater);
    }
  // A function can compare two arguments, return one unchanged on
  // equality and jump to a callee otherwise. Reading the result for
  // that test is compatible with handing it back. Leave the other
  // exit to decide whether a caller might be given a result.
  // Capture the direct tail exits before visiting ordinary returns,
  // which can add calls to ResultFrom in any order.
  const bool HasTail = !Out.ResultFrom.empty();
  const auto TestsArgument = [&](const BlockBody &Block, fast::Value V) {
    if (!HasTail || !resultStackWord(V))
      return false;
    const auto Statements = Body.statements(Block);
    if (Statements.size() != 1 ||
        Statements.front().Kind != StatementKind::Branch)
      return false;
    const auto &Condition = Values.node(Statements.front().A);
    return Condition.Kind == ValueKind::Operation &&
           (Condition.Opcode == NdOp::INT_EQUAL ||
            Condition.Opcode == NdOp::INT_NOTEQUAL) &&
           ((Condition.A == V && resultStackWord(Condition.B)) ||
            (Condition.B == V && resultStackWord(Condition.A)));
  };
  while (!Work.empty()) {
    const auto [At, Way] = Work.pop_back_val();
    const BlockBody &B = Body.Blocks[At];
    // What the block wrote before its last call it did not write to return,
    // though the call leaves it alone: it hands back what the call does.
    const bool Past = B.ResultUses[0] & ResultPastCall;
    if (const auto Left = llvm::find_if(
            Body.outs(B), [&](const CellValue &C) { return C.Cell == Result; });
        !Past && Left != Body.outs(B).end()) {
      Out.OtherDispatchExit = true;
      // The check of a stack protector is computed in a register the
      // function has nothing to hand back in: a compiler keeps a result
      // out of the way of the check. What the check left there is nothing
      // the function wrote to return; nor is a value the block wrote that
      // it or a later block read, which was written for that read; nor the
      // zero a compiler told to clear the registers a call may change left
      // there with the argument registers; nor the room of the frame a pop
      // took back.
      // An unspecified r0 is a clobber, not a result of a void SWI.
      // A later calculation or a move from another register is a real use.
      const auto BIOSClobber = [&] {
        const auto &N = Values.node(Left->V);
        if (N.Kind != ValueKind::Result)
          return false;
        const auto &Write = Body.Statements[N.A];
        if (Write.Kind != StatementKind::Intrinsic ||
            Write.Target != unsigned(Intrinsic::ArmGBAUnspecified))
          return false;
        const auto Args = Body.operands(Write);
        return Args.size() == 2 && Values.asConstant(Args[1]) == 0;
      };
      if (Image.ARMGameBoyAdvance && BIOSClobber())
        Out.BIOSClobbersResult = Out.ResultUnset = true;
      else if (Way == NotReadLater && (B.ResultUses[0] & ResultReadSince) &&
               !(B.ResultUses[0] & ResultLeftOver) && TestsArgument(B, Left->V))
        Out.ResultUsed = true;
      else if (Way == ReadLater || (B.ResultUses[0] & ResultLeftOver) ||
               ((B.ResultUses[0] & ResultReadSince) &&
                !selectsResult(At, Left->V)) ||
               Registers.isProtectorCheck(
                   Values, Left->V,
                   [&](va_t Slot) { return Names.importAt(Slot); }) ||
               (Flow.clearedResults(At) & FunctionFlow::IntegerResultCleared))
        Out.ResultUnset = true;
      else {
        Out.ResultSet = true;
        Out.ResultConstant |= Values.isConstant(Left->V);
        if (Kernel && Values.isConstant(Left->V)) {
          const uint64_t Bits = Values.constantBits(Left->V);
          if (Values.node(Left->V).Aux != ValueGraph::NotAddress ||
              Bits > UINT32_MAX) {
            Conflict = true;
          } else if (!Bits) {
            Alternative = true;
          } else if (Bits > INT32_MAX && Bits != UINT32_MAX) {
            // Linux reserves -4095 through -1 for errors. Exclude -1
            // as independent evidence: it is also the all-ones mask.
            const uint32_t Code = 0u - static_cast<uint32_t>(Bits);
            Conflict |= Code > 4095;
            Alternative |= Error != 0 && Error != Code;
            Error = Code;
          }
        }
        if (Out.SharedAddressesOnly) {
          bool Shared = false;
          // A delay slot can set up an address for one path and leave it
          // in v0 on the other. Require a read of that very definition.
          if (isMIPS(Image.Arch) && Values.isConstant(Left->V) &&
              (Values.node(Left->V).Aux == ValueGraph::IsAddress ||
               isGlobalPointerHigh(Image, Function.Entry,
                                   Values.constantBits(Left->V))))
            Graph.forEachSuccessor(Graph.Blocks[At], [&](uint32_t Next) {
              const BlockBody &Other = Body.Blocks[Next];
              if (Other.ResultUses[0] & ResultReadFirst)
                Shared |=
                    llvm::any_of(Body.known(Other), [&](const CellValue &C) {
                      return C.Cell == Result && C.V == Left->V;
                    });
            });
          Out.SharedAddressesOnly = Shared;
        }
      }
      // Where the function returns something, it returns this, read or not.
      resultShape(Left->V, Out);
      continue;
    }
    if (Past || B.ResultOf[0] != NoStatement) {
      // What a call left and an instruction then read may have been called
      // for to be read there, as a register an instruction wrote and
      // another read was written for that one: it is left over, not handed
      // back. A function that tests what it got before it returns it leaves
      // the same.
      const Statement &Call =
          Body.Statements[Past ? B.LastCall : B.ResultOf[0]];
      if (Way == ReadLater ||
          (B.ResultUses[0] & (Past ? ResultReadPastCall : ResultReadSince))) {
        Out.ResultUsed = true;
        handsBackAgain(Call, Out);
      } else {
        From(Call);
      }
      continue;
    }
    const Block &Node = Graph.Blocks[At];
    if (At == Graph.Entry || Node.ExceptionEntry || Graph.preds(Node).empty()) {
      Out.ResultUnset = true;
      Out.PreservesInputOnExit |= At == Graph.Entry;
      Out.OtherDispatchExit |= At != Graph.Entry;
      Out.ResultAsFound |=
          At == Graph.Entry && Registers.DedicatedIntegerResult;
      continue;
    }
    const uint32_t Before = B.ResultUses[0] & ResultReadFirst ? ReadLater : Way;
    for (uint32_t Pred : Graph.preds(Node))
      Visit(Pred, Before);
  }
  Unique(Out.ResultFrom);
  Unique(Out.SlotResultFrom);
  Unique(Out.ResultAgain);
  Out.ReturnsKernelError = Error && !Conflict;
  Out.KernelStatus = Out.ReturnsKernelError && Alternative;
}

uint16_t Worker::highArguments() const {
  // Back from what each return leaves in the second result cell, through
  // the values it is made of and the registers that carry them into each
  // block, to the function's start.
  uint16_t Positions = 0;
  const auto Position = [&](uint32_t Cell) {
    const auto At = llvm::find(Registers.IntegerArguments, Cell);
    return At == Registers.IntegerArguments.end()
               ? -1
               : static_cast<int>(At - Registers.IntegerArguments.begin());
  };
  llvm::SmallDenseSet<fast::Value, 32> Seen;
  llvm::SmallDenseSet<std::pair<uint32_t, uint32_t>, 16> Carried;
  llvm::SmallVector<fast::Value, 32> Work;
  llvm::SmallVector<std::pair<uint32_t, uint32_t>, 16> Into;
  const auto Push = [&](fast::Value V) {
    if (V != NoValue && Seen.size() < fast::limits::kMaxPassedResultNodes &&
        Seen.insert(V).second)
      Work.push_back(V);
  };
  for (const Statement &S : Body.Statements)
    if (S.Kind == StatementKind::Return && S.OperandCount > 1)
      Push(Body.operands(S)[1]);
  while (!Work.empty() || !Into.empty()) {
    if (!Into.empty()) {
      // What a register holds where a block starts: what each block
      // before it left there.
      const auto [Cell, Block] = Into.pop_back_val();
      if (Block == Graph.Entry) {
        if (const int At = Position(Cell); At >= 0)
          Positions |= uint16_t(1) << At;
        continue;
      }
      for (uint32_t Pred : Graph.preds(Graph.Blocks[Block])) {
        const BlockBody &B = Body.Blocks[Pred];
        const auto Held = llvm::find_if(
            Body.outs(B), [&](const CellValue &C) { return C.Cell == Cell; });
        if (Held != Body.outs(B).end())
          Push(Held->V);
        else if (!(Cell < 64 && ((B.Lost >> Cell) & 1)) &&
                 Carried.size() < fast::limits::kMaxPassedResultNodes &&
                 Carried.insert({Cell, Pred}).second)
          Into.push_back({Cell, Pred});
      }
      continue;
    }
    const fast::Value V = Work.pop_back_val();
    const ValueNode &N = Values.node(V);
    switch (N.Kind) {
    case ValueKind::Entry:
      if (Carried.size() < fast::limits::kMaxPassedResultNodes &&
          Carried.insert({N.A, N.B}).second)
        Into.push_back({N.A, N.B});
      break;
    case ValueKind::Operation:
      Push(N.A);
      Push(N.B);
      Push(N.C);
      break;
    case ValueKind::Piece:
      Push(N.A);
      Push(N.B);
      break;
    default:
      break;
    }
  }
  return Positions;
}

void Worker::stackEffect(Summary &Out, bool Read) const {
  Out.OwnPops = Summary::NoReturns;
  Out.Tails.clear();
  Out.SlotTails.clear();
  Out.UnknownTail = false;
  for (const ExploredInstruction &Insn : Function.Instructions) {
    if (Insn.Leaves == Transfer::Return)
      Out.OwnPops =
          Out.OwnPops == Summary::NoReturns || Out.OwnPops == Insn.Pops
              ? Insn.Pops
              : CallFacts::UnknownPops;
    else if (Insn.LeavesFunction && Insn.Target != InvalidVA)
      Out.Tails.push_back(Insn.Target);
    if (Insn.FallsIntoEntry)
      Out.Tails.push_back(Insn.Address + Insn.Size);
    // Where a callee may take its arguments: a computed jump of a function
    // that was not read may leave it for anything.
    if (Registers.CalleesMayTakeArguments && !Read &&
        Insn.Leaves == Transfer::IndirectJump)
      Out.UnknownTail = true;
  }
  // And one left out because a return found the stack pointer moved, as
  // a routine that sets up its caller's frame does, takes off what is not
  // known from a call of it.
  Out.FailedReturn = Registers.CalleesMayTakeArguments && !Read
                         ? FailedReturn
                         : ReturnStackFailure::None;
  Out.ReturnsOnStack = ReturnsOnStack;
  Out.TakesStackInput = Read && Function.TakesStackInput;
  // The computed jumps the reading found to leave the function: through an
  // import's slot, or to a destination it computes.
  if (Registers.CalleesMayTakeArguments && Read)
    for (const Statement &S : Body.Statements)
      if (S.Kind == StatementKind::ComputedJump && S.Jump == JumpKind::Tail) {
        if (S.A == NoValue && S.ThroughSlot)
          Out.SlotTails.push_back(S.Target);
        else
          Out.UnknownTail = true;
      }
  llvm::sort(Out.Tails);
  Out.Tails.erase(std::unique(Out.Tails.begin(), Out.Tails.end()),
                  Out.Tails.end());
  llvm::sort(Out.SlotTails);
  Out.SlotTails.erase(std::unique(Out.SlotTails.begin(), Out.SlotTails.end()),
                      Out.SlotTails.end());
}

void Worker::walkedCallees(Summary &Out) const {
  Out.Callees.clear();
  for (const ExploredInstruction &Insn : Function.Instructions) {
    if (Insn.Target != InvalidVA && (Insn.Calls || Insn.LeavesFunction))
      Out.Callees.push_back(Insn.Target);
    if (Insn.FallsIntoEntry)
      Out.Callees.push_back(Insn.Address + Insn.Size);
  }
  llvm::sort(Out.Callees);
  Out.Callees.erase(std::unique(Out.Callees.begin(), Out.Callees.end()),
                    Out.Callees.end());
}

void Worker::listedCallees(AddressList &Direct, AddressList &Slots) const {
  Direct.clear();
  Slots.clear();
  for (const Statement &S : Body.Statements)
    if (S.A == NoValue &&
        (S.Kind == StatementKind::Call || S.Kind == StatementKind::TailCall ||
         S.Kind == StatementKind::RunsInto ||
         (S.Kind == StatementKind::ComputedJump && S.Jump == JumpKind::Tail)))
      (S.ThroughSlot ? Slots : Direct).push_back(S.Target);
}

/// The register file of a Linux context switch is visible to the caller.
/// A scalar listing cannot stand in for the incoming Z, P or FFR values.
template <typename Lookup>
bool printSVEBank(const BinaryImage &Image, const ExploredFunction &Function,
                  const std::string &Name, std::string &Text,
                  FastFunctionText *Page, Lookup Declaration) {
  if (!Function.Intrinsics || Function.MissingInstructions ||
      Function.UsesUnfollowed || Function.AssemblyExit ||
      !Function.Gaps.empty() || Function.OverlappingStreams ||
      Function.OverlappingEntry || !Function.ExceptionEntries.empty() ||
      !Function.GuardedCode.empty() || !Function.RuntimeNotes.empty())
    return false;
  const auto &Instructions = Function.Instructions;
  const auto Body =
      recoverAArch64LinuxSVEBank(Image, Function.Entry, Instructions.size());
  if (!Body)
    return false;
  va_t Next = Function.Entry;
  for (const auto &I : Instructions) {
    if (I.Address != Next || I.Size != sizeof(uint32_t) || I.Gap || I.Calls ||
        I.LeavesFunction || I.FallsIntoEntry)
      return false;
    Next += I.Size;
  }
  Text = "// 0x" + llvm::utohexstr(Function.Entry, /*LowerCase=*/true) +
         "\n// Assembly only, physical SVE register state.\n"
         "__attribute__((naked))\nvoid " +
         Name + "(";
  // Only present a fixed parameter list from a checked kernel declaration.
  if (const auto *Known = Declaration();
      Known && Known->Stated->Returns == StatedFunction::Result::Nothing) {
    const auto &Args = Known->Stated->Arguments;
    if (Args.empty())
      Text += "void";
    for (const auto &[I, Arg] : llvm::enumerate(Args)) {
      if (I)
        Text += ", ";
      if (Arg.Pointer)
        Text += "void *";
      else {
        FunctionPrinter::typeName(Text, Arg.Bytes, Arg.Signed);
        Text += " ";
      }
      Text += Arg.Name.str();
    }
  }
  Text += ")\n{\n    __asm__(\n";
  uint32_t Line = llvm::count(Text, '\n');
  llvm::raw_string_ostream OS(Text);
  Next = Function.Entry;
  llvm::StringRef Assembly(*Body);
  while (!Assembly.empty()) {
    auto [Part, Rest] = Assembly.split('\n');
    if (!Part.starts_with(".") && Page) {
      Page->Lines.emplace_back(Line, Next);
      Page->Instructions.emplace_back(Next, Line);
      Next += sizeof(uint32_t);
    }
    OS << "        \"";
    OS.write_escaped(Part);
    OS << (Rest.empty() ? "\");\n" : "\\n\"\n");
    ++Line;
    Assembly = Rest;
  }
  OS << "}\n\n";
  return true;
}

/// A display-only leaf, with no LowIR, inferred arguments or return
/// contract. Give each instruction its own line for viewer navigation.
void printAssemblyLeaf(const ExploredFunction &Function,
                       const std::string &Name, std::string &Text,
                       FastFunctionText *Page) {
  const auto &Leaf = *Function.Assembly;
  Text = "// 0x" + llvm::utohexstr(Function.Entry, /*LowerCase=*/true) +
         "\n// Assembly only, hypervisor ABI unspecified.\n"
         "__attribute__((naked))\nvoid " +
         Name + "()\n{\n    __asm__(\n";
  if (Page) {
    const uint32_t Line = llvm::count(Text, '\n');
    Page->Lines = {{Line, Function.Entry}, {Line + 1, Leaf.Return}};
    Page->Instructions = {{Function.Entry, Line}, {Leaf.Return, Line + 1}};
  }
  Text += "        \"";
  Text += Leaf.Mnemonic;
  Text += "\\n\"\n        \"ret\");\n}\n\n";
}

int64_t Worker::frameBase() const {
  const uint64_t Stack = Registers.Target->StackPointer;
  const uint64_t Frame = Registers.Target->FramePointer;
  if (Graph.Entry == NoBlock || !Frame)
    return 0;
  const int64_t Saved = -int64_t(Registers.AddressBytes);
  // Where the first block does not save the caller's frame pointer, as in
  // most optimized functions, its operations need not be read.
  if (llvm::none_of(Body.statements(Body.Blocks[Graph.Entry]),
                    [&](const Statement &S) {
                      if (S.Kind != StatementKind::Store || S.Space != 0 ||
                          !Values.isStack(S.A))
                        return false;
                      const ValueNode &Kept = Values.node(S.B);
                      return Kept.Kind == ValueKind::Entry &&
                             Kept.A == Registers.FramePointer;
                    }))
    return 0;
  const Block &First = Graph.Blocks[Graph.Entry];
  int64_t Depth = 0;
  // The temporary last given an address of the stack, and that address:
  // `enter`, and a store that moves the stack pointer, go through one.
  uint64_t Temp = 0;
  std::optional<int64_t> TempDepth;
  for (const ExploredInstruction &Insn :
       llvm::ArrayRef(Function.Instructions).slice(First.First, First.Count))
    for (const WalkOp &Walked : Function.Ops[Insn]) {
      const bool ToTemp = Walked.Output.isTemp();
      if (!ToTemp &&
          (!Walked.Output.isReg() ||
           (Walked.Output.Offset != Stack && Walked.Output.Offset != Frame)))
        continue;
      std::optional<int64_t> Address;
      if (!Walked.Elements &&
          (Walked.Opcode == NdOp::COPY || Walked.Opcode == NdOp::INT_ADD ||
           Walked.Opcode == NdOp::INT_SUB)) {
        const LowOp Op = Function.Ops.expand(Insn, Walked);
        const NdVar &From = Op.Inputs[0];
        if (From.Size == Registers.AddressBytes) {
          if (From.isReg() && From.Offset == Stack)
            Address = Depth;
          else if (From.isTemp() && From.Offset == Temp)
            Address = TempDepth;
        }
        if (Address && Op.Opcode != NdOp::COPY) {
          if (Op.Inputs[1].isConst()) {
            const int64_t Bytes =
                llvm::SignExtend64(Op.Inputs[1].Offset, From.Size * 8);
            *Address += Op.Opcode == NdOp::INT_ADD ? Bytes : -Bytes;
          } else {
            Address.reset();
          }
        }
      }
      if (ToTemp) {
        if (Address || Walked.Output.Offset == Temp) {
          Temp = Walked.Output.Offset;
          TempDepth = Address;
        }
        continue;
      }
      if (Walked.Output.Offset == Frame)
        return Address == Saved ? Saved : 0;
      if (!Address)
        return 0;
      Depth = *Address;
    }
  return 0;
}

void Worker::print(llvm::StringRef Name, std::string &Text,
                   FastFunctionText *Page, FastViewPages::ShortMap *Map,
                   const llvm::DenseSet<va_t> *Empty) {
  Structure.build(Graph);
  // The tests the lines that open loops may carry are new values: made
  // before the printer sizes what it keeps by value. Where instructions
  // were passed over, what leads to a loop's head is not all known.
  LoopTests.clear();
  if (Function.Gaps.empty())
    fast::findLoopTests(Graph, Body, Structure, Flow, Values, LoopTests);
  Printer.setLoopTests(LoopTests);
  if (Page)
    Marks.clear();
  Printer.setLineMarks(Page ? &Marks : nullptr);
  if (Function.Instructions.size() >= fast::limits::kLargeListingInstructions) {
    constexpr size_t Bytes = fast::limits::kLargeStatementBytes;
    constexpr size_t Max = fast::limits::kMaxListingReserveBytes / Bytes;
    Text.reserve(std::min(Body.Statements.size(), Max) * Bytes);
  }
  Printer.print(Function, Graph, Body, Flow, Structure, Name, Text, Empty);
  Printer.setLineMarks(nullptr);
  if (!Page || Marks.empty())
    return;

  // The printer marks statement starts in text order, in bytes.
  ByAddress.clear();
  ByAddress.reserve(Marks.size());
  uint32_t Line = 0;
  size_t Scanned = 0;
  for (const auto &[Byte, Address] : Marks) {
    const size_t Until = std::min(Byte, Text.size());
    if (Scanned < Until) {
      Line += static_cast<uint32_t>(
          std::count(Text.begin() + Scanned, Text.begin() + Until, '\n'));
      Scanned = Until;
    }
    if (ByAddress.empty() || ByAddress.back().second != Line)
      ByAddress.emplace_back(Address, Line);
  }

  // Discontiguous code can precede the entry. Check both lists before
  // narrowing either, then store both in a single allocation.
  const auto &Insns = Function.Instructions;
  const bool Compact =
      Map && !Insns.empty() && Line <= UINT16_MAX &&
      Insns.back().Address - Insns.front().Address <= UINT16_MAX &&
      llvm::all_of(ByAddress, [&](const auto &Mark) {
        return Mark.first - Insns.front().Address <= UINT16_MAX;
      });
  if (Compact) {
    Map->Base = Insns.front().Address;
    Map->Anchors = ByAddress.size();
    Map->Positions.reserve(ByAddress.size() + Insns.size());
    for (auto [Address, Row] : ByAddress)
      Map->Positions.emplace_back(Address - Map->Base, Row);
  } else {
    Page->Lines.reserve(ByAddress.size());
    for (auto [Address, Row] : ByAddress)
      Page->Lines.emplace_back(Row, Address);
    Page->Instructions.reserve(Insns.size());
  }

  // The walk is already in address order. Advance to the first statement
  // at or after each instruction, keeping the last if none follows. Ties
  // go to the earliest line at that address.
  if (!llvm::is_sorted(ByAddress))
    llvm::sort(ByAddress);
  const auto Record = [&](auto &Positions, va_t Base) {
    auto Into = ByAddress.begin();
    for (const ExploredInstruction &Insn : Insns) {
      if (!Insn.Size)
        continue;
      while (Into + 1 != ByAddress.end() && Into->first < Insn.Address)
        ++Into;
      Positions.emplace_back(Insn.Address - Base, Into->second);
    }
  };
  if (Compact)
    Record(Map->Positions, Map->Base);
  else
    Record(Page->Instructions, 0);
}

void Worker::walk(std::string &Text) const {
  Text = "F " + llvm::utohexstr(Function.Entry) + "\n";
  for (va_t Address : Function.ExceptionEntries)
    Text += "E " + llvm::utohexstr(Address) + "\n";
  // The constants a computed jump of it was read by, in a slot of the
  // frame or in a register around a loop.
  llvm::SmallVector<uint64_t, 4> Constants;
  for (const Assumptions::Slot &Slot : Given.Slots)
    Constants.push_back(Slot.Bits);
  Constants.append(Evaluator.assumedConstants().begin(),
                   Evaluator.assumedConstants().end());
  llvm::sort(Constants);
  Constants.erase(std::unique(Constants.begin(), Constants.end()),
                  Constants.end());
  for (uint64_t Constant : Constants)
    Text += "A " + llvm::utohexstr(Constant) + "\n";
  const auto Cases = [&](va_t Jump) -> const std::vector<JumpCase> * {
    for (const auto &[At, Targets] : CaseTargets)
      if (At == Jump)
        return &Targets;
    return nullptr;
  };
  // A line for the instruction at \p Address. Where it carries the
  // instruction of its delay slot along, \p Slot bytes on, the two are
  // written in the order of their addresses: the first runs on into the
  // second, and the transfer is the second's.
  const auto Line = [&](va_t Address, unsigned Slot, const std::string &Rest) {
    if (Slot != 0) {
      Text += "I " + llvm::utohexstr(Address) + " N - " +
              llvm::utohexstr(Address + Slot) + " -\n";
      Address += Slot;
    }
    Text += "I " + llvm::utohexstr(Address) + " " + Rest + "\n";
  };
  // A machine instruction that runs under a condition, at \p Address, of
  // which \p Part is what runs: it leads past itself where the condition
  // fails, and wherever that part leads on its own. A jump the walk gave
  // the part, to the next part that runs with it, is not the machine's.
  const auto Conditional = [&](va_t Address, unsigned Slot,
                               const ExploredInstruction &Part) {
    const std::string Next = llvm::utohexstr(Part.Address + Part.Size);
    std::string Rest;
    const std::vector<JumpCase> *Table =
        Part.Leaves == Transfer::IndirectJump ? Cases(Part.Address) : nullptr;
    if (Table) {
      Rest = "X - " + Next + " - table";
      for (const JumpCase &C : *Table)
        Rest += " " + llvm::utohexstr(C.Target);
      Rest += " " + Next;
    } else if ((Part.Leaves == Transfer::Jump ||
                Part.Leaves == Transfer::ConditionalJump) &&
               !Part.Threaded && Part.Target != InvalidVA) {
      Rest = "C " + llvm::utohexstr(Part.Target) + " " + Next +
             (Part.LeavesFunction ? " L" : " -");
    } else {
      Rest = "N - " + Next + (Part.Calls ? " c" : " -");
    }
    Line(Address, Slot, Rest);
  };
  for (size_t I = 0; I != Function.Instructions.size(); ++I) {
    const ExploredInstruction &Insn = Function.Instructions[I];
    if (Insn.GuardsNext && I + 1 != Function.Instructions.size()) {
      // One machine instruction in two parts.
      Conditional(Insn.Address, Insn.SlotAt, Function.Instructions[++I]);
      continue;
    }
    if (Insn.Joined) {
      Conditional(Insn.Address, Insn.SlotAt, Insn);
      continue;
    }
    std::string Rest(1, "NJCXRS"[static_cast<unsigned>(Insn.Leaves)]);
    Rest += " " +
            (Insn.Target == InvalidVA ? std::string("-")
                                      : llvm::utohexstr(Insn.Target)) +
            " " + llvm::utohexstr(Insn.Address + Insn.Size) + " ";
    const size_t Marks = Rest.size();
    if (Insn.Calls)
      Rest += 'c';
    if (Insn.CallNeverReturns)
      Rest += 'K';
    if (Insn.LeavesFunction)
      Rest += 'L';
    if (Insn.FallsIntoEntry)
      Rest += 'F';
    if (Rest.size() == Marks)
      Rest += '-';
    if (Insn.Leaves == Transfer::IndirectJump) {
      if (const std::vector<JumpCase> *Table = Cases(Insn.Address)) {
        Rest += " table";
        for (const JumpCase &C : *Table)
          Rest += " " + llvm::utohexstr(C.Target);
      } else {
        Rest += " tail";
      }
    }
    Line(Insn.Address, Insn.SlotAt, Rest);
  }
}

/// What a routine declared by the Windows headers takes, by its name.
/// The prototype outranks what its body reads. The
/// parameters past the registers are words on the stack after the home
/// area, each as wide as the prototype says.
std::optional<ArgumentShape> declaredArguments(const BinaryImage &Image,
                                               const RegisterModel &Registers,
                                               llvm::StringRef Name) {
  if (Image.Format != BinaryFormat::COFF || Image.Arch != Arch::X64)
    return std::nullopt;
  const libc::WindowsKernelPrototype *Prototype =
      libc::windowsKernelPrototype(std::string_view(Name.data(), Name.size()));
  const unsigned Positions = Registers.IntegerArguments.size();
  std::optional<Win64Arguments> FromHeaders;
  llvm::ArrayRef<uint8_t> Widths;
  if (Prototype)
    Widths =
        llvm::ArrayRef(Prototype->ArgWidths).take_front(Prototype->ArgCount);
  else {
    FromHeaders = x64WindowsKernelArguments(Image, Name);
    if (!FromHeaders ||
        FromHeaders->size() > Positions + fast::limits::kMaxStackArguments)
      return std::nullopt;
    Widths = *FromHeaders;
  }
  ArgumentShape Shape;
  Shape.Integers = std::min<unsigned>(Widths.size(), Positions);
  std::copy_n(Widths.begin(),
              std::min<size_t>(Shape.Integers, Shape.RegisterBytes.size()),
              Shape.RegisterBytes.begin());
  // The arguments past the registers are words on the stack, each as wide
  // as the prototype says.
  if (Registers.ListsStackArguments && Widths.size() > Positions) {
    Shape.Stack = static_cast<uint8_t>(std::min<unsigned>(
        Widths.size() - Positions, fast::limits::kMaxStackArguments));
    for (unsigned K = 0; K < Shape.Stack; ++K)
      setStackArgumentBytes(Shape, K, Widths[Positions + K],
                            Registers.stackWord());
  }
  return Shape;
}

/// What the headers of a library list of \p Routine as the positions it takes,
/// where each argument takes one and registers hold them all. False where they
/// do not list all it is passed.
bool listedPositions(const LibraryRecords::Routine &Routine,
                     const RegisterModel &Registers,
                     RegisterModel::DeclaredPositions &Positions) {
  if (!Routine.Complete ||
      Routine.Arguments.size() > Registers.IntegerArguments.size())
    return false;
  Positions.Count = Routine.Arguments.size();
  for (const auto &[P, Argument] : llvm::enumerate(Routine.Arguments))
    if (isFloating(Argument.Kind))
      Positions.Floating |= 1u << P;
  return true;
}

/// The same where integers and floating numbers have registers of their own:
/// how many of each it takes. None where one takes more than a register, or is
/// passed as the machine decides.
std::optional<CalleeFacts>
listedArguments(const LibraryRecords::Routine &Routine,
                const RegisterModel &Registers) {
  if (!Routine.Complete)
    return std::nullopt;
  CalleeFacts Known;
  for (const LibraryRecords::Argument &Argument : Routine.Arguments) {
    const unsigned Bytes = bytesOf(Argument.Kind, Registers.AddressBytes);
    if (Bytes == 0 || Bytes > Registers.AddressBytes)
      return std::nullopt;
    ++(isFloating(Argument.Kind) ? Known.Arguments.Floats
                                 : Known.Arguments.Integers);
  }
  return Known;
}

/// What the C library catalog says a routine of this name takes, on a target
/// whose argument words are \p WordBytes wide.
std::optional<CalleeFacts> catalogFacts(llvm::StringRef Name,
                                        libc::LibCVariant Variant,
                                        unsigned WordBytes) {
  const std::string_view Spelling(Name.data(), Name.size());
  if (const std::optional<libc::LibCArity> Arity =
          libc::libcArityForSymbol(Spelling, Variant, WordBytes)) {
    if (Arity->IntArgs < 0 || Arity->FpArgs < 0)
      return std::nullopt;
    CalleeFacts Known;
    Known.Arguments = {unsigned(Arity->IntArgs), unsigned(Arity->FpArgs)};
    Known.Messages = libc::libintlFormatArguments(Spelling);
    Known.WritesNoMemory = libc::writesNoMemory(Spelling);
    return Known;
  }
  if (const unsigned Fixed = libc::varArgFixedCount(Spelling, Variant)) {
    CalleeFacts Known;
    Known.Arguments = {Fixed, 0};
    Known.Variadic = true;
    // The last of the counted arguments is the format of a routine of the
    // printf family.
    if (const libc::LibCPrintfFormat *Routine =
            libc::libcPrintfFormat(Spelling);
        Routine && Routine->ParamCount == Fixed)
      Known.Format = static_cast<uint8_t>(Fixed);
    return Known;
  }
  return std::nullopt;
}

} // namespace

std::optional<std::string>
neverd::fast::fastDecompileRefusal(const BinaryImage &Image) {
  if (Image.Arch == Arch::M68K && Image.Format == BinaryFormat::Raw &&
      Image.abiFormat() != BinaryFormat::ELF)
    return std::string("fast decompile needs a calling convention for raw "
                       "M68K code. Use --platform=sysv for System V code");
  switch (Image.Arch) {
#define NEVERD_FAST_TARGET(Id, Model) case Arch::Id:
#include "FastTargets.def"
  case Arch::EVM:
  case Arch::SBF:
    return std::nullopt;
  default:
    return std::string("fast decompile needs a recognized processor");
  }
}

namespace neverd::fast {

using DefinitionIndex = llvm::DenseMap<llvm::StringRef, va_t>;

/// A thunk discovered while walking reuses one of the original import names.
static std::optional<llvm::DenseSet<llvm::StringRef>>
importSpellings(const ImageImports *Queries, size_t Entries, size_t Exports) {
  // For one body it can be cheaper to keep every alias than to collect
  // all possible import spellings.
  if (!Queries || (Entries == 1 && Exports < Queries->Imports.size()))
    return std::nullopt;
  llvm::DenseSet<llvm::StringRef> Wanted;
  Wanted.reserve(Queries->Imports.size());
  for (const auto &Import : Queries->Imports)
    Wanted.insert(Import.second);
  return Wanted;
}

/// Match each spelling to its first listed entry. Export aliases only fill
/// names the listing did not claim.
static DefinitionIndex indexDefinitions(llvm::ArrayRef<va_t> Entries,
                                        const ListedNames &Names,
                                        llvm::ArrayRef<Export> Exports,
                                        const ImageImports *Queries = nullptr) {
  const auto Wanted = importSpellings(Queries, Entries.size(), Exports.size());
  const auto Need = [&](llvm::StringRef Name) {
    return !Wanted || Wanted->contains(Name);
  };
  DefinitionIndex Definitions;
  Definitions.reserve(Wanted ? std::min<size_t>(Entries.size(), Wanted->size())
                             : Entries.size());
  const bool All = Entries.size() == Names.Spellings.size();
  for (size_t I = 0; I < Entries.size(); ++I) {
    const llvm::StringRef Name =
        All ? *Names.Spellings[I] : *Names.lookup(Entries[I]);
    if (Need(Name))
      Definitions.try_emplace(Name, Entries[I]);
  }
  for (const Export &Exported : Exports)
    if (!Exported.Name.empty() && Need(Exported.Name) &&
        std::binary_search(Entries.begin(), Entries.end(), Exported.Addr))
      Definitions.try_emplace(Exported.Name, Exported.Addr);
  return Definitions;
}

/// Build independent indexes from immutable input. Workers own disjoint
/// outputs and finish before any consumer can see them.
static void buildFastIndexes(size_t Count,
                             llvm::ArrayRef<llvm::function_ref<void()>> Build) {
  if (Count < fast::limits::kMinParallelIndexFunctions ||
      workerThreadCount() == 1) {
    for (auto Make : Build)
      Make();
    return;
  }
  std::atomic<size_t> Next{0};
  auto Work = [&] {
    for (;;) {
      const size_t I = Next.fetch_add(1, std::memory_order_relaxed);
      if (I >= Build.size())
        break;
      Build[I]();
    }
  };
  runPipelineWorkers(std::min<unsigned>(workerThreadCount(), Build.size()),
                     Work);
}

using NameLifetime = FastViewReader::NameLifetime;

static ImageImports importNames(const BinaryImage &Image) {
  ImageImports Names;
  for (const auto &[Address, Name] : Image.getImportAddressNames())
    Names.Imports.try_emplace(Address, Name);
  {
    // The pointer slots the loader binds to imports.
    const ImportStorageSlotCollection Storage =
        Image.collectImportStorageSlots();
    for (const auto &[Address, Slot] : Storage.Slots)
      if (!Storage.Conflicts.count(Address) && Slot.Addend == 0 &&
          !Slot.Name.empty())
        Names.Imports.try_emplace(Address, Slot.Name);
  }
  // The slots the dynamic linker binds by name to a function the image
  // defines, as the stubs of .plt.got jump through: a module loaded before
  // may define the name too, so a call through one calls the name, as
  // through an import's slot, and not for certain the image's own function.
  if (Image.Format == BinaryFormat::ELF)
    for (const RelocationEntry &R : Image.Relocations)
      if (R.ELF && R.ELF->Symbol && R.ELF->Symbol->isDefined() &&
          R.ELF->Symbol->isFunction() && !R.SymbolName.empty() &&
          (!R.HasExplicitAddend || R.Addend == 0) &&
          elf_loader::isELFSlotBinding(Image.Arch, R.Type))
        Names.Imports.try_emplace(R.Address, R.SymbolName);
  // An x86 PLT stub that jumps through one of those slots no import of the
  // loader's owns, as the stubs of .plt.got jump through a slot that only a
  // GLOB_DAT relocation binds: a call of the stub calls the slot's name.
  if (Image.Format == BinaryFormat::ELF &&
      (Image.Arch == Arch::X64 || Image.Arch == Arch::X86))
    for (const Section &Sec : Image.Sections) {
      const llvm::StringRef SectionName = Sec.Name;
      if (SectionName != section_names::elf::Plt &&
          SectionName != section_names::elf::Iplt &&
          !SectionName.starts_with(section_names::elf::PltPrefix))
        continue;
      if (Sec.Size == 0 || Sec.Size > std::numeric_limits<size_t>::max())
        continue;
      const size_t Size = !Sec.Data.empty()
                              ? std::min<size_t>(Sec.Data.size(), Sec.Size)
                              : static_cast<size_t>(Sec.Size);
      const uint8_t *Bytes =
          !Sec.Data.empty() ? Sec.Data.data() : Image.readVA(Sec.VA, Size);
      forEachX86ImportThunk(Image, Bytes, Size, Sec.VA,
                            [&](uint64_t Thunk, size_t, uint64_t Slot) {
                              const auto Named = Names.Imports.find(Slot);
                              if (Named == Names.Imports.end() ||
                                  Names.Imports.count(Thunk))
                                return;
                              std::string Name = Named->second;
                              if (libc::isNoReturnWhereverDefined(Name))
                                Names.NeverReturningStubs.insert(Thunk);
                              Names.Imports.try_emplace(Thunk, std::move(Name));
                              Names.StubSlots.try_emplace(Thunk, Slot);
                            });
    }
  // ELFv1 binds a TOC-relative veneer to this name only for the expected
  // r2. The evaluator checks the live register before using the import slot.
  if (isPowerPC64ELFv1(Image.Arch))
    for (const auto &[Address, Stub] : Image.PPC64LinkageStubs)
      if (descriptorImportTOC(Image, Address))
        Names.Imports.erase(Address);
  // The stubs among them: the addresses that are code. A slot may lie in a
  // segment that also holds code, as SPARC's GOT does beside its PLT. An
  // object file's undefined function has a slot of no bytes that its calls
  // reach directly, as they reach a stub.
  for (const auto &[Address, Name] : Names.Imports)
    if (Image.isCodeAddress(Address) ||
        Image.ObjectExternFunctionEntries.count(Address))
      Names.ImportStubs.push_back(Address);
  llvm::sort(Names.ImportStubs);
  return Names;
}

// What is said of an import by its name. A slot and the stub that jumps
// through it share one, which is looked up once.
struct NamedImport {
  // Most imported spellings have no declaration in the catalog.
  std::unique_ptr<CalleeFacts> Known;
  /// Where a register stack carries floating results: whether the catalog
  /// says that it returns on it.
  bool ReturnsOnStack = false;
  bool FloatingEnvironment = false;
};

/// Per-image catalog facts. A view only needs to bind the declared stubs
/// and the few names with additional effects to its own set of entries.
struct ImportDeclarations {
  llvm::DenseMap<va_t, CalleeFacts> Slots;
  std::vector<va_t> Stubs;
  std::vector<va_t> UnresolvedStubs;
  std::vector<va_t> StackResults;
  std::vector<va_t> FloatingEnvironment;

  // Spellings in the prepared index remain stable across readers.
  llvm::DenseMap<llvm::StringRef, llvm::SmallVector<va_t, 1>> ByName;

  /// A single body can own only stubs of its own names. A short list is
  /// cheaper to scan than a longer list of aliases.
  llvm::ArrayRef<va_t> candidates(llvm::StringRef Name,
                                  llvm::ArrayRef<llvm::StringRef> Aliases,
                                  llvm::SmallVectorImpl<va_t> &Matches) const {
    if (Aliases.size() >= UnresolvedStubs.size())
      return UnresolvedStubs;
    const auto Append = [&](llvm::StringRef Spelling) {
      if (auto It = ByName.find(Spelling); It != ByName.end())
        Matches.append(It->second.begin(), It->second.end());
    };
    Append(Name);
    // aliasesFor returns sorted, nonempty names. Several exports may
    // name the same address, or repeat its listed spelling.
    llvm::StringRef Previous;
    for (llvm::StringRef Alias : Aliases) {
      if (Alias != Name && Alias != Previous)
        Append(Alias);
      Previous = Alias;
    }
    // Preserve the order of a scan even when different spellings match.
    llvm::sort(Matches);
    return Matches;
  }
};

struct NativeFunctionIndex {
  NativeFunctionIndex(
      const BinaryImage &Image,
      llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
      NameLifetime Lifetime, const StatedFunctions *Prototypes, bool WholeImage,
      llvm::function_ref<void(llvm::ArrayRef<va_t>)> Ready = nullptr);

  void indexListedNames(llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
                        NameLifetime Lifetime,
                        const std::set<va_t> *Declared = nullptr);

  /// Whether another module can bind to this listed entry. A static alias
  /// must not hide a dynamic one, even one without a name.
  bool exported(va_t Entry) const {
    if (Exports.empty())
      return false;
    std::call_once(VisibleOnce, [&] {
      Visible.resize(Listed.size());
      for (const Export &E : Exports)
        if (!E.StaticOnly && isAddressKey(E.Addr))
          if (auto It = Names.Index.find(E.Addr); It != Names.Index.end())
            Visible[It->second] = true;
    });
    return Visible[Names.Index.find(Entry)->second];
  }

  /// A local read can bind an import only to the selected body. Keep all
  /// matching aliases, even static ones and ones shared by several bodies.
  llvm::ArrayRef<llvm::StringRef>
  aliasesFor(va_t Entry, const ImageImports &Queries) const {
    if (Exports.empty())
      return {};
    std::call_once(AliasesOnce, [&] {
      const auto Wanted = importSpellings(&Queries, 1, Exports.size());
      for (const Export &E : Exports)
        if (!E.Name.empty() && (!Wanted || Wanted->contains(E.Name)) &&
            isAddressKey(E.Addr) && Names.count(E.Addr))
          Aliases[E.Addr].push_back(E.Name);
      for (auto &Group : Aliases)
        llvm::sort(Group.second);
    });
    if (auto It = Aliases.find(Entry); It != Aliases.end())
      return It->second;
    return {};
  }

  /// Bounded pages match import slots against the complete inventory.
  const DefinitionIndex &definitions() const {
    std::call_once(DefinitionsOnce, [&] {
      Definitions = indexDefinitions(Listed, Names, Exports);
    });
    return Definitions;
  }

  const ImageImports &importNamesForView(const BinaryImage &Image) const {
    std::call_once(NamesOnce, [&] { Imports.emplace(importNames(Image)); });
    return *Imports;
  }

  /// Only the catalog part of a register pair decision is invariant.
  /// Observed reads and owners of slots depend on the current view.
  llvm::ArrayRef<va_t> doubleWordImports(
      const ImageImports &Initial,
      llvm::function_ref<bool(llvm::StringRef)> IsDoubleWord) const {
    std::call_once(DoubleWordsOnce, [&] {
      for (const auto &[Address, Name] : Initial.Imports)
        if (IsDoubleWord(Name))
          DoubleWords.push_back(Address);
    });
    return DoubleWords;
  }

  /// Store only what the image and catalog say. Which stubs are bodies of
  /// the requested view, and which declarations win, depend on the read.
  const ImportDeclarations &declaredImports(
      const ImageImports &Initial, bool IndexNames,
      llvm::function_ref<NamedImport(llvm::StringRef)> Lookup) const {
    std::call_once(DeclarationsOnce, [&] {
      llvm::StringMap<NamedImport, llvm::BumpPtrAllocator> Named;
      for (const auto &[Address, Name] : Initial.Imports) {
        auto [It, New] = Named.try_emplace(Name);
        if (New)
          It->second = Lookup(Name);
        const NamedImport &Import = It->second;
        if (Import.FloatingEnvironment)
          Declarations.FloatingEnvironment.push_back(Address);
        if (Import.ReturnsOnStack)
          Declarations.StackResults.push_back(Address);
        if (Import.Known)
          Declarations.Slots.try_emplace(Address, *Import.Known);
      }
      // Retain the sorted order for direct calls and for matching the
      // remaining stubs against the definitions of this reading.
      for (va_t Stub : Initial.ImportStubs) {
        if (Declarations.Slots.count(Stub)) {
          Declarations.Stubs.push_back(Stub);
          continue;
        }
        Declarations.UnresolvedStubs.push_back(Stub);
      }
      if (IndexNames && !Declarations.UnresolvedStubs.empty()) {
        Declarations.ByName.reserve(std::min<size_t>(
            Named.size(), Declarations.UnresolvedStubs.size()));
        for (va_t Stub : Declarations.UnresolvedStubs)
          Declarations.ByName[Initial.Imports.find(Stub)->second].push_back(
              Stub);
      }
    });
    return Declarations;
  }

  /// Reuse instruction lifts and a register layout for an unchanged
  /// image. Each walk owns its targets, facts, mappings and budget.
  void preparePage(const BinaryImage &Image, WalkStorage &Walks) const {
    // A reader opened for a single page has no lifts to reuse. Only
    // call_once publishes the table; this flag merely detects reuse.
    if (!ReadBefore.test_and_set(std::memory_order_relaxed))
      return;
    std::call_once(PageOnce, [&] {
      X64Templates Maker;
      Maker.enable(Image, nullptr, &PageLifts, std::nullopt, &Registers);
    });
    Walks.usePageLifts(PageLifts);
    Walks.PageRegisters = &PageRegisters;
  }

  // Register layout and calling convention depend only on the image.
  // Share the same immutable model for prototypes and all function reads.
  const RegisterModel Registers;
  std::optional<ExecutableCodeOwnerIndex> Owners;
  std::optional<libc::NoReturnTargetIndex> NoReturn;
  std::optional<ReadOnlyBytesIndex> Fixups;
  std::vector<va_t> RelocatedAt;
  std::vector<va_t> RelativeAt;
  std::vector<va_t> Listed;
  ListedNames Names;
  /// Names which identify floating environment operations, independent of
  /// the entry being read and of any facts inferred from its instructions.
  std::vector<va_t> FloatingEnvironment;
  /// A unique spelling is a candidate only. Check the code for each read.
  std::optional<va_t> I386HweightEntry;
  CodeLabels Labels;
  /// What is stated of functions of the image, by entry, where the places
  /// it puts their arguments in are ones the route names.
  llvm::DenseMap<va_t, CalleeFacts> Stated;
  /// Single-function reads place only declarations they consult.
  const StatedFunctions *Deferred = nullptr;
  bool HasOverrides = false;
  std::optional<KernelViewPrototypes> ViewPrototypes;

  // Only declarations supplied for this exact entry by the unmodified
  // kernel. Analyst overrides and aliases are not evidence about its code.
  const CalleeFacts *kernelDeclaration(const CallFacts &Facts,
                                       va_t Entry) const {
    const auto *Known = Facts.stated(Entry);
    if (!Known || Known->Variadic || !KernelPrototypes ||
        (Known->Stated != KernelPrototypes->find(Entry) &&
         (!ViewPrototypes || !ViewPrototypes->declares(Entry, Known->Stated))))
      return nullptr;
    return Known;
  }

private:
  // CalleeFacts borrows its declaration, including across paged reads.
  std::optional<StatedFunctions> KernelPrototypes;
  // Appending a disambiguated spelling must not invalidate earlier ones.
  std::deque<std::string> OwnedNames;
  // Keys borrow the stable spellings of the inventory and its image.
  llvm::ArrayRef<Export> Exports;
  mutable std::once_flag VisibleOnce;
  mutable std::vector<bool> Visible;
  mutable std::once_flag AliasesOnce;
  mutable llvm::DenseMap<va_t, llvm::SmallVector<llvm::StringRef, 1>> Aliases;
  mutable std::once_flag DefinitionsOnce;
  mutable DefinitionIndex Definitions;
  mutable std::once_flag NamesOnce, DeclarationsOnce, DoubleWordsOnce;
  mutable std::vector<va_t> DoubleWords;
  mutable std::optional<ImageImports> Imports;
  mutable ImportDeclarations Declarations;
  mutable WorkerRegisters::Slot PageRegisters;
  mutable std::atomic_flag ReadBefore{};
  mutable std::once_flag PageOnce;
  mutable X64Templates::Table PageLifts;
};

NativeFunctionIndex::NativeFunctionIndex(
    const BinaryImage &Image,
    llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
    NameLifetime Lifetime, const StatedFunctions *Prototypes, bool WholeImage,
    llvm::function_ref<void(llvm::ArrayRef<va_t>)> Ready)
    : Registers(registerModel(Image)), Labels(Image, Names),
      HasOverrides(Prototypes && !Prototypes->empty()), Exports(Image.Exports) {
  const auto Code = [&] { Owners.emplace(Image); };
  const auto Targets = [&] { NoReturn.emplace(Image); };
  const auto Relocations = [&] {
    Fixups.emplace(Image);
    // Mach-O reads use the loader's immutable fixups directly.
    if (Image.Format != BinaryFormat::MachO && !Image.IsRelocatable)
      RelocatedAt = relocatedAddresses(Image);
    RelativeAt = relativeAddresses(Image);
  };
  const auto Inventory = [&] {
    // An object file's undefined functions are declarations, as are the
    // imports a module's code branches to: the loader gives each a slot of no
    // bytes for its calls to reach, and the route names those calls by their
    // imports without writing a body.
    indexListedNames(Functions, Lifetime, &Image.ObjectExternFunctionEntries);
    if (Ready)
      Ready(Listed);
    for (size_t I = 0; I < Listed.size(); ++I) {
      const llvm::StringRef Name = *Names.Spellings[I];
      if (isFloatingEnvironmentRoutine(Name))
        FloatingEnvironment.push_back(Listed[I]);
      if (Image.Arch == Arch::X86 && Name == kI386LinuxHweight32)
        I386HweightEntry = I386HweightEntry ? InvalidVA : Listed[I];
    }
  };
  const auto Statements = [&] {
    if (Image.AArch64LinuxKernel &&
        (!Image.AArch64LinuxKernel->RoutineABIs.empty() ||
         !Image.AArch64LinuxKernel->ScalarDefinitions.empty())) {
      // Only a bounded reader borrows the immutable scalar declarations
      // by address. Preserve the complete merge for analyst input.
      if (!WholeImage && !HasOverrides && Image.BytePatchRanges.empty() &&
          !Image.AArch64LinuxKernel->ScalarDefinitions.empty())
        ViewPrototypes.emplace();
      addLinuxKernelPrototypes(Image, KernelPrototypes.emplace(),
                               !ViewPrototypes);
    }
    if ((!Prototypes || Prototypes->empty()) && !KernelPrototypes)
      return;
    if (!WholeImage && !KernelPrototypes) {
      Deferred = Prototypes;
      return;
    }
    const auto Forwarders =
        KernelPrototypes && !ViewPrototypes && Image.BytePatchRanges.empty()
            ? llvm::ArrayRef(Image.AArch64LinuxKernel->ScalarForwarders)
            : llvm::ArrayRef<std::pair<va_t, va_t>>{};
    Stated.reserve((Prototypes ? Prototypes->size() : 0) +
                   (KernelPrototypes ? KernelPrototypes->size() : 0) +
                   Forwarders.size());
    const auto Add = [&](va_t Entry, const StatedFunction &Function) {
      if (std::optional<CalleeFacts> Known = statedFacts(Registers, Function))
        Stated.try_emplace(Entry, std::move(*Known));
    };
    if (Prototypes)
      Prototypes->forEach(Add);
    if (KernelPrototypes) {
      const auto AddKernel = [&](va_t Entry, const StatedFunction &Function) {
        // Even a user declaration this register model cannot express
        // rules out replacing it with a kernel default.
        if (!Prototypes || !Prototypes->find(Entry))
          Add(Entry, Function);
      };
      KernelPrototypes->forEach(AddKernel);
      // Share the declaration and its argument strings across the two
      // entries. A user override remains specific to its address.
      for (const auto &[Local, Public] : Forwarders)
        if (const auto *F = KernelPrototypes->find(Public))
          AddKernel(Local, *F);
    }
  };
  buildFastIndexes(Functions.size(),
                   {Targets, Code, Inventory, Relocations, Statements});
}

void NativeFunctionIndex::indexListedNames(
    llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
    NameLifetime Lifetime, const std::set<va_t> *Declared) {
  // The functions in address order, one for each entry, but for those only
  // \p Declared, which have no body.
  std::vector<size_t> Order;
  Order.reserve(Functions.size());
  for (size_t I = 0; I < Functions.size(); ++I)
    if (!Declared || !Declared->count(Functions[I].first))
      Order.push_back(I);
  const auto ByEntry = [&](size_t A, size_t B) {
    return Functions[A].first < Functions[B].first;
  };
  if (!std::is_sorted(Order.begin(), Order.end(), ByEntry))
    std::stable_sort(Order.begin(), Order.end(), ByEntry);
  Order.erase(std::unique(Order.begin(), Order.end(),
                          [&](size_t A, size_t B) {
                            return Functions[A].first == Functions[B].first;
                          }),
              Order.end());
  Listed.reserve(Order.size());
  for (size_t I : Order)
    Listed.push_back(Functions[I].first);

  // A name that starts with a digit, as a linker gives the code it adds,
  // would read as a number: it is written with an underscore before it,
  // and with its address after it where another function has that name.
  Names.Index.reserve(Order.size());
  Names.Spellings.reserve(Order.size());
  llvm::DenseSet<llvm::StringRef> Given;
  for (size_t I : Order) {
    Names.Index.try_emplace(Functions[I].first, Names.Spellings.size());
    const std::string &Name = Functions[I].second;
    if (Name.empty() || Name[0] < '0' || Name[0] > '9') {
      Names.Spellings.push_back(Lifetime == NameLifetime::Borrow
                                    ? &Name
                                    : &OwnedNames.emplace_back(Name));
      continue;
    }
    // Only a leading digit needs a collision check. Include names at
    // later entries and borrow their spelling from the input listing.
    if (Given.empty()) {
      Given.reserve(Order.size());
      for (size_t ListedIndex : Order)
        Given.insert(Functions[ListedIndex].second);
    }
    std::string Spelled = "_" + Name;
    if (Given.count(Spelled))
      Spelled += "_" + llvm::utohexstr(Functions[I].first, /*LowerCase=*/true);
    Names.Spellings.push_back(&OwnedNames.emplace_back(std::move(Spelled)));
  }
}

} // namespace neverd::fast

namespace {

/// What a page of one function of \p Image is read with: the functions it
/// calls, or nothing, and then one that calls another has no page.
ViewRead exactViewOf(const BinaryImage &Image) {
  return fast::readsCallers(Image) ? ViewRead::Independent : ViewRead::Callees;
}

/// A prepared reader can reject a missing entry before acquiring a
/// pipeline stack. A one-off read selects it when its index is ready.
struct PageEntry {
  const NativeFunctionIndex *Index = nullptr;
  size_t Position = 0;

  llvm::Error select(const BinaryImage &Image, const NativeFunctionIndex &From,
                     va_t Entry) {
    // An object file's undefined function has a slot and no body.
    if (Image.ObjectExternFunctionEntries.count(Entry))
      return llvm::createStringError(
          llvm::inconvertibleErrorCode(),
          (Image.IsRelocatable ? "the object file declares the function at 0x"
                               : "the module imports the function at 0x") +
              llvm::utohexstr(Entry, /*LowerCase=*/true) +
              " and does not define it: it has no body to read");
    const auto &Entries = From.Names.Index;
    const auto It = isAddressKey(Entry) ? Entries.find(Entry) : Entries.end();
    if (It == Entries.end())
      return llvm::createStringError(
          "no listed function starts at this address");
    Index = &From;
    Position = It->second;
    return llvm::Error::success();
  }
};

/// Reads the functions and writes the text of each to \p OS, or with
/// \p Walk set its walk; or, where \p Apart is given, gives each text apart
/// in it and writes nothing.
llvm::Error run(const BinaryImage &Image,
                llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
                llvm::raw_ostream *OS, FastDecompileStats *Stats, bool Walk,
                FastDecompileOutput *Apart,
                std::optional<va_t> Only = std::nullopt,
                const FastBytecodeOptions *Options = nullptr,
                ViewRead View = ViewRead::None, PageEntry Page = {},
                std::vector<FastViewPages::ShortMap> *Maps = nullptr,
                const StatedFunctions *Stated = nullptr);

llvm::Error runSingle(const BinaryImage &Image,
                      llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
                      va_t Entry, FastDecompileOutput &Output, ViewRead View,
                      const NativeFunctionIndex *Prepared,
                      FastDecompileStats *Stats = nullptr,
                      const FastBytecodeOptions *Options = nullptr,
                      const StatedFunctions *Stated = nullptr) {
  PageEntry Page;
  if (Prepared)
    if (llvm::Error Failure = Page.select(Image, *Prepared, Entry))
      return Failure;
  const auto Read = [&] {
    return run(Image, Functions, nullptr, Stats, false, &Output, Entry, Options,
               View, Page, nullptr, Stated);
  };
  if (Image.Arch == Arch::EVM || Image.Arch == Arch::SBF)
    return Read();
  // Even one function can require several serial worker batches. Lend
  // a small caller the same stack for discovery, summaries and printing.
  return runWithPipelineStack(Read);
}

} // namespace

llvm::Error neverd::fast::fastDecompile(
    const BinaryImage &Image,
    llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
    llvm::raw_ostream &OS, FastDecompileStats *Stats) {
  return fastDecompile(Image, Functions, OS, Stats, nullptr);
}

llvm::Error neverd::fast::fastDecompileFunctions(
    const BinaryImage &Image,
    llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
    FastDecompileOutput &Output, FastDecompileStats *Stats) {
  return fastDecompileFunctions(Image, Functions, Output, Stats, nullptr);
}

llvm::Error neverd::fast::fastDecompileFunction(
    const BinaryImage &Image,
    llvm::ArrayRef<std::pair<va_t, std::string>> Functions, va_t Entry,
    FastDecompileOutput &Output, FastDecompileStats *Stats) {
  return fastDecompileFunction(Image, Functions, Entry, Output, Stats, nullptr);
}

llvm::Error neverd::fast::fastDecompile(
    const BinaryImage &Image,
    llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
    llvm::raw_ostream &OS, FastDecompileStats *Stats,
    const FastBytecodeOptions *Options, const StatedFunctions *Stated) {
  return run(Image, Functions, &OS, Stats, /*Walk=*/false, nullptr,
             std::nullopt, Options, ViewRead::None, {}, nullptr, Stated);
}

llvm::Error neverd::fast::fastDecompileFunctions(
    const BinaryImage &Image,
    llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
    FastDecompileOutput &Output, FastDecompileStats *Stats,
    const FastBytecodeOptions *Options, const StatedFunctions *Stated) {
  Output = FastDecompileOutput();
  return run(Image, Functions, nullptr, Stats, /*Walk=*/false, &Output,
             std::nullopt, Options, ViewRead::None, {}, nullptr, Stated);
}

llvm::Error neverd::fast::fastDecompileFunction(
    const BinaryImage &Image,
    llvm::ArrayRef<std::pair<va_t, std::string>> Functions, va_t Entry,
    FastDecompileOutput &Output, FastDecompileStats *Stats,
    const FastBytecodeOptions *Options, const StatedFunctions *Stated) {
  Output = FastDecompileOutput();
  return runSingle(Image, Functions, Entry, Output, ViewRead::None, nullptr,
                   Stats, Options, Stated);
}

namespace {

llvm::Expected<std::optional<FastFunctionText>>
viewFunction(const BinaryImage &Image,
             llvm::ArrayRef<std::pair<va_t, std::string>> Functions, va_t Entry,
             ViewRead View, const NativeFunctionIndex *Prepared = nullptr) {
  if (Image.Arch == Arch::EVM || Image.Arch == Arch::SBF)
    return std::nullopt;
  FastDecompileOutput Output;
  if (llvm::Error Failure =
          runSingle(Image, Functions, Entry, Output, View, Prepared))
    return std::move(Failure);
  if (Output.Functions.empty())
    return std::nullopt;
  return std::move(Output.Functions.front());
}

} // namespace

llvm::Expected<std::optional<FastFunctionText>>
neverd::fast::fastDecompileIndependentFunction(
    const BinaryImage &Image,
    llvm::ArrayRef<std::pair<va_t, std::string>> Functions, va_t Entry) {
  return viewFunction(Image, Functions, Entry, ViewRead::Independent);
}

llvm::Expected<std::optional<FastFunctionText>>
neverd::fast::fastDecompileViewFunction(
    const BinaryImage &Image,
    llvm::ArrayRef<std::pair<va_t, std::string>> Functions, va_t Entry) {
  return FastViewReader(Image, Functions).read(Entry);
}

FastViewReader::FastViewReader(
    const BinaryImage &Image,
    llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
    const StatedFunctions *Stated)
    : FastViewReader(Image, Functions, Stated, NameLifetime::Copy) {}

FastViewReader::FastViewReader(
    const BinaryImage &Image,
    llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
    const StatedFunctions *Stated, NameLifetime Lifetime)
    : Image(Image) {
  if (Image.Arch != Arch::EVM && Image.Arch != Arch::SBF &&
      !fastDecompileRefusal(Image))
    Index = std::make_unique<NativeFunctionIndex>(Image, Functions, Lifetime,
                                                  Stated, /*WholeImage=*/false);
}

FastViewReader::~FastViewReader() = default;

llvm::Error
FastViewPages::read(const BinaryImage &Image,
                    llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
                    const FastBytecodeOptions *Options,
                    const StatedFunctions *Stated) {
  Output = {};
  Maps.clear();
  return run(Image, Functions, nullptr, nullptr, false, &Output, std::nullopt,
             Options, ViewRead::None, {}, &Maps, Stated);
}

llvm::Expected<std::optional<FastFunctionText>>
FastViewReader::read(va_t Entry) const {
  return viewFunction(Image, {}, Entry, exactViewOf(Image), Index.get());
}

llvm::Expected<std::optional<FastFunctionText>>
FastViewReader::preview(va_t Entry) const {
  return viewFunction(Image, {}, Entry, ViewRead::Preview, Index.get());
}

llvm::Error FastViewReader::readLocal(va_t Entry,
                                      FastDecompileOutput &Output) const {
  Output = {};
  if (Image.Arch == Arch::EVM || Image.Arch == Arch::SBF)
    return llvm::createStringError(
        "a local reader requires a native processor");
  return runSingle(Image, {}, Entry, Output, ViewRead::None, Index.get());
}

llvm::Error
neverd::fast::fastWalk(const BinaryImage &Image,
                       llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
                       llvm::raw_ostream &OS) {
  if (Image.Arch == Arch::EVM || Image.Arch == Arch::SBF)
    return llvm::createStringError(
        "the native LowIR walk requires a native processor");
  return run(Image, Functions, &OS, nullptr, /*Walk=*/true, nullptr);
}

namespace {

llvm::Error run(const BinaryImage &Image,
                llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
                llvm::raw_ostream *OS, FastDecompileStats *Stats, bool Walk,
                FastDecompileOutput *Apart, std::optional<va_t> Only,
                const FastBytecodeOptions *Options, ViewRead View,
                PageEntry Page, std::vector<FastViewPages::ShortMap> *Maps,
                const StatedFunctions *Stated) {
  const bool IndependentOnly = View == ViewRead::Independent;
  const bool CalledFunctions = View == ViewRead::Callees;
  const bool Preview = View == ViewRead::Preview;
  if (const std::optional<std::string> Why = fastDecompileRefusal(Image))
    return llvm::createStringError(llvm::inconvertibleErrorCode(), "%s",
                                   Why->c_str());

  if (Image.Arch == Arch::EVM || Image.Arch == Arch::SBF) {
    FastDecompileOutput Local;
    FastDecompileOutput &Output = Apart ? *Apart : Local;
    if (llvm::Error Failure =
            renderBytecode(Image, Functions, Only, Options, Output))
      return Failure;
    if (Stats)
      *Stats = {};
    for (const FastFunctionText &Function : Output.Functions) {
      if (Stats) {
        ++Stats->Functions;
        Stats->LeftOut += !Function.LeftOut.empty();
        Stats->Instructions += Function.Instructions.size();
      }
      if (OS)
        *OS << Function.Text;
    }
    return llvm::Error::success();
  }

  WalkStorage Walks;
  std::vector<Summary> Summaries;
  // The ordered entries suffice for the unwind scan and summary storage.
  // Start both as soon as names are ready, alongside the other indexes.
  // A bounded view learns the actual work set only after following calls.
  const auto PrepareWalks = [&](llvm::ArrayRef<va_t> Entries) {
    if (!Only) {
      Walks.indexUnwind(Image.ExceptionMetadata, Entries);
      Summaries.resize(Entries.size());
    }
  };
  const NativeFunctionIndex *Prepared = Page.Index;
  std::optional<NativeFunctionIndex> LocalIndex;
  if (!Prepared)
    Prepared = &LocalIndex.emplace(Image, Functions, NameLifetime::Borrow,
                                   Stated, /*WholeImage=*/!Only, PrepareWalks);
  else
    PrepareWalks(Prepared->Listed);
  const auto &Listed = Prepared->Listed;
  const auto &Owners = *Prepared->Owners;
  const auto &NoReturn = *Prepared->NoReturn;
  const auto &Fixups = *Prepared->Fixups;
  llvm::ArrayRef<va_t> Entries(Listed);
  if (Only) {
    if (LocalIndex)
      if (llvm::Error Failure = Page.select(Image, *Prepared, *Only))
        return Failure;
    if (!CalledFunctions) {
      Entries = llvm::ArrayRef<va_t>(*Only);
      const size_t Next = Page.Position + 1;
      if (Next != Listed.size())
        Walks.LocalBytes = Listed[Next] - *Only;
      if (!LocalIndex && Image.Arch == Arch::X64 && Walks.canUsePageLifts(View))
        Prepared->preparePage(Image, Walks);
    }
  }
  // A bounded reading numbers its selected entries locally. Whole-image
  // reads already have exactly this numbering from the name index.
  llvm::DenseMap<va_t, size_t> SubsetEntryIndex;
  const auto &IndexOf = Only ? SubsetEntryIndex : Prepared->Names.Index;
  if (Only && !CalledFunctions)
    SubsetEntryIndex.try_emplace(*Only, 0);
  const auto SpellingAtIndex = [&](size_t I) -> const std::string & {
    return *(Only ? Prepared->Names.lookup(Entries[I])
                  : Prepared->Names.Spellings[I]);
  };

  // The whole-image index is final here. A bounded view still discovers
  // its callees and records each query through its local explorer.
  if (!Only && Image.decodesImportThunks())
    Walks.Returns.emplace(IndexOf);
  const auto HasEntry = [&](va_t Address) {
    return CalledFunctions ? Prepared->Names.count(Address) != 0
                           : IndexOf.count(Address) != 0;
  };

  const RegisterModel &Registers = Prepared->Registers;
  if (CalledFunctions && (Registers.returnsPairs() ||
                          Registers.ArgumentsOnStack || Registers.RebaseStack))
    return llvm::Error::success();
  ImageNames Names(Prepared->Names, Prepared->importNamesForView(Image));
  Names.Owners = &Owners;
  // Where the loader's reads of immutable memory do not take the image's
  // machine, the route reads a jump table's offsets itself and has to know
  // where the loader relocates; so it does to read the constants a machine
  // keeps among its code.
  if (Registers.SharedModuleAddress)
    Names.SharedModule = Registers.SharedModuleAddress(Image);
  Names.ReadsOwnTables = !supportsImmutableImageReads(Image);
  Names.RelocatedAt = Prepared->RelocatedAt;
  // A jump table of addresses in an ELF image is read by what the loader
  // does to each entry.
  Names.RelativeAt = Prepared->RelativeAt;
  std::optional<fast::FixedAddresses> Fixed;
  if (fast::FixedAddresses::apply(Image))
    Names.Fixed = &Fixed.emplace(Image, Names);
  Names.Labels = &Prepared->Labels;
  // What the C library declares for the imports. A stub that is not one of
  // the functions written is called by its address like one.
  const libc::LibCVariant Variant = libc::libcVariantOf(Image);
  CallFacts Facts;
  Facts.CheckKernelCalls =
      !Only && !Prepared->HasOverrides && Image.Arch == Arch::AArch64 &&
      Image.AArch64LinuxKernel && Image.BytePatchRanges.empty();
  Facts.Records = LibraryRecords(Image);
  Facts.CookieChecks = Image.DynInfo.SecurityCookieCheckVAs;
  // A whole image uses its eagerly placed declarations. A viewer may only
  // ever ask for one leaf of a large image. Place the declarations that
  // reading consults, with stable addresses and no shared mutable state
  // between concurrent reads of the same index.
  std::map<va_t, std::optional<CalleeFacts>> Placed;
  std::mutex PlacementMutex;
  const auto Statement = [&](va_t Entry) -> const CalleeFacts * {
    if (Prepared->ViewPrototypes)
      if (const auto *Known =
              Prepared->ViewPrototypes->lookup(Image, Registers, Entry))
        return Known;
    if (!Prepared->Deferred) {
      const auto It = Prepared->Stated.find(Entry);
      return It == Prepared->Stated.end() ? nullptr : &It->second;
    }
    const auto *Function = Prepared->Deferred->find(Entry);
    if (!Function)
      return nullptr;
    std::lock_guard Lock(PlacementMutex);
    auto [It, New] = Placed.try_emplace(Entry);
    if (New)
      It->second = statedFacts(Registers, *Function);
    return It->second ? &*It->second : nullptr;
  };
  if (LocalIndex && !Only)
    Facts.Functions = std::move(LocalIndex->Stated);
  else if (Prepared->Deferred || Prepared->ViewPrototypes ||
           !Prepared->Stated.empty()) {
    Facts.Stated = Statement;
    // A local read can refine its own declaration. Keep those refinements
    // in the local facts, leaving the image index immutable.
    if (View == ViewRead::None || Preview)
      if (const auto *Known = Facts.stated(*Only))
        Facts.Functions.try_emplace(*Only, *Known);
  }
  // The catalog counts arguments. Where the convention passes them on the
  // stack each integer one is at least a word there, and an integer of
  // 64 bits is two: the routine is passed at least as many words as it
  // has arguments, and more where the call shows more. How many words a
  // floating one takes the catalog does not say either, so a routine with
  // one is passed what the call shows.
  const auto CatalogArguments = [&](llvm::StringRef Name) {
    auto FromPrototype = declaredArguments(Image, Registers, Name);
    if (!FromPrototype)
      FromPrototype = typedImportArguments(Image, Registers, Name);
    if (FromPrototype) {
      CalleeFacts Known;
      Known.Arguments = *FromPrototype;
      Known.Declared = true;
      Known.WritesNoMemory =
          libc::writesNoMemory(std::string_view(Name.data(), Name.size()));
      return std::optional<CalleeFacts>(Known);
    }
    std::optional<CalleeFacts> Known =
        catalogFacts(Name, Variant, Image.getPointerSize());
    // What declarations the route carries for the image say of a routine
    // the catalog does not know. Each argument takes a position of its own,
    // in an integer or a floating register for the first ones and in a word
    // on the stack past them. Where the two have registers of their own, the
    // headers' count of each says what the catalog's does.
    RegisterModel::DeclaredPositions Declaration;
    if (!Known && !Registers.SharesArgumentPositions)
      Known = listedArguments(Facts.Records.find(Name), Registers);
    if (!Known && Registers.SharesArgumentPositions &&
        ((Registers.DeclaredImportPositions &&
          Registers.DeclaredImportPositions(Image, Name, Declaration)) ||
         listedPositions(Facts.Records.find(Name), Registers, Declaration))) {
      const unsigned Positions = Declaration.Count;
      const unsigned Floating = Declaration.Floating;
      CalleeFacts Declared;
      Declared.Declared = true;
      ArgumentShape &Shape = Declared.Arguments;
      const unsigned Registered =
          std::min<unsigned>(Positions, Registers.IntegerArguments.size());
      for (unsigned P = 0; P < Registered; ++P)
        ((Floating >> P) & 1 ? Shape.Floats : Shape.Integers) = P + 1;
      for (unsigned P = 0; P < Shape.Integers; ++P)
        if ((Floating >> P) & 1)
          Shape.Skipped |= static_cast<uint8_t>(1u << P);
      sharedArgumentPositions(Registers, Shape);
      if (Registers.ListsStackArguments && Positions > Registered) {
        Shape.Stack = static_cast<uint8_t>(std::min<unsigned>(
            Positions - Registered, fast::limits::kMaxStackArguments));
        for (unsigned K = 0; K < Shape.Stack; ++K)
          if (Registered + K < Declaration.Bytes.size())
            setStackArgumentBytes(Shape, K, Declaration.Bytes[Registered + K],
                                  Registers.stackWord());
      }
      return std::optional<CalleeFacts>(Declared);
    }
    if (Known && Registers.ArgumentsOnStack) {
      if (Known->Arguments.Floats != 0)
        return std::optional<CalleeFacts>();
      Known->Arguments.Stack = static_cast<uint8_t>(std::min<unsigned>(
          Known->Arguments.Integers, fast::limits::kMaxStackArguments));
      Known->Arguments.Integers = 0;
      Known->Counted = true;
    } else if (Known) {
      // Where it passes them in registers, the ones past the registers go
      // on the stack, at places the convention sets and the catalog's
      // counts do not give: the routine is told to take the registers'
      // worth, as there are cells to name them. Where each argument takes
      // a position of its own, as on Win64, and all are of one kind, the
      // positions past the registers are the words there. Where each kind
      // has registers of its own, as System V gives them, the words are the
      // arguments past either kind's registers, in whatever order: each
      // takes one. Where an argument of 64 bits takes two words from an
      // even one, as with registers of four bytes, the counts do not say
      // which words, and the routine is told to take none; nor do they
      // where a floating argument takes a position but may go in a
      // floating register past the integer ones, unless it takes none.
      const unsigned Integers = Known->Arguments.Integers;
      const unsigned Floats = Known->Arguments.Floats;
      const unsigned InRegisters = Registers.IntegerArguments.size();
      const unsigned InFloatRegisters = Registers.positionalFloats();
      if (Registers.ListsStackArguments && Registers.SharesArgumentPositions &&
          (Floats == 0 || Integers == 0) && Integers + Floats > InRegisters)
        Known->Arguments.Stack = static_cast<uint8_t>(std::min<unsigned>(
            Integers + Floats - InRegisters, fast::limits::kMaxStackArguments));
      else if (Registers.ListsStackArguments &&
               !Registers.SharesArgumentPositions &&
               !Registers.PadsArgumentPairs &&
               (Floats == 0 || !Registers.FloatsTakeArgumentPositions)) {
        const unsigned FloatsPast =
            Floats > InFloatRegisters ? Floats - InFloatRegisters : 0;
        const unsigned Words =
            Registers.FloatsPastRegistersTakeIntegerRegisters
                ? (Integers + FloatsPast > InRegisters
                       ? Integers + FloatsPast - InRegisters
                       : 0)
                : (Integers > InRegisters ? Integers - InRegisters : 0) +
                      FloatsPast;
        Known->Arguments.Stack = static_cast<uint8_t>(
            std::min<unsigned>(Words, fast::limits::kMaxStackArguments));
      }
      Known->Arguments.Integers =
          std::min<unsigned>(Integers, Registers.IntegerArguments.size());
      Known->Arguments.Floats =
          std::min<unsigned>(Floats, Registers.positionalFloats());
    }
    return Known;
  };
  // And what the library's declarations say of the arguments a routine
  // takes in registers: where it takes a string, and, of a routine of the
  // GNU library on a target whose registers are eight bytes wide, how wide
  // each integer is and which pointers are to characters or to anything.
  const auto CatalogUses = [&](llvm::StringRef Name) {
    std::optional<CalleeFacts> Known = CatalogArguments(Name);
    const std::string_view Routine(Name.data(), Name.size());
    if (Known)
      switch (libc::libcResultPointee(Routine, Variant)) {
      case libc::LibCPointee::Characters:
        Known->Returns = DeclaredResult::String;
        break;
      case libc::LibCPointee::Anything:
        Known->Returns = DeclaredResult::Pointer;
        break;
      case libc::LibCPointee::Other:
        break;
      case libc::LibCPointee::NoPointer:
        if (libc::libcResult(Routine, Variant) == libc::LibCResult::Value)
          Known->Returns = DeclaredResult::Number;
        break;
      }
    if (!Known || Registers.ArgumentsOnStack)
      return Known;
    const uint8_t Strings = libc::cStringParameters(Routine);
    for (unsigned K = 0; K < kParameterFacts; ++K)
      if ((Strings >> K) & 1)
        Known->Parameters[K].Uses |= ParameterFact::IsString;
    if (Registers.AddressBytes != 8)
      return Known;
    unsigned Position = 0;
    for (const char Shape : libc::libcParameterShapes(Routine, Variant)) {
      // Past a parameter the letters do not place, nothing is known.
      if (Shape == '?')
        break;
      if (Shape == 'F') {
        // A floating argument goes in a register of its own, or takes the
        // position an integer would.
        if (Registers.SharesArgumentPositions ||
            Registers.FloatsTakeArgumentPositions)
          ++Position;
        continue;
      }
      if (Position >= kParameterFacts || Position >= Known->Arguments.Integers)
        break;
      ParameterFact &Fact = Known->Parameters[Position++];
      Fact =
          ParameterFact(Shape == 'b'   ? 1
                        : Shape == 'h' ? 2
                        : Shape == 'i' ? 4
                                       : 0,
                        Fact.Uses | (Shape == 's'   ? ParameterFact::IsString
                                     : Shape == 'v' ? ParameterFact::IsPointer
                                                    : 0),
                        Fact.At);
    }
    return Known;
  };
  // And which of its pointers, and whether its result, point to a record of
  // the library's headers.
  const auto Catalog = [&](llvm::StringRef Name) {
    std::optional<CalleeFacts> Known = CatalogUses(Name);
    if (!Known)
      return Known;
    const LibraryRecords::Routine Declared = Facts.Records.find(Name);
    Known->ReturnsRecord = Declared.Result;
    if (Registers.ArgumentsOnStack)
      return Known;
    unsigned Position = 0;
    for (const LibraryRecords::Argument &Argument : Declared.Arguments) {
      if (!Registers.SharesArgumentPositions) {
        // A floating number goes in a register of its own, or takes the
        // position an integer would.
        if (isFloating(Argument.Kind) && !Registers.FloatsTakeArgumentPositions)
          continue;
        // Past one that takes more, or as much as the machine decides,
        // nothing is known.
        const unsigned Bytes = bytesOf(Argument.Kind, Registers.AddressBytes);
        if (Bytes == 0 || Bytes > Registers.AddressBytes)
          break;
      }
      if (Position >= kParameterFacts || Position >= Known->Arguments.Integers)
        break;
      Known->Parameters[Position++].Record = Argument.Record;
    }
    return Known;
  };
  const auto ImportNamed = [&](llvm::StringRef Name) {
    NamedImport Import;
    if (Registers.CatalogReturnsOnStack)
      if (const std::optional<libc::LibCArity> Arity = libc::libcArityForSymbol(
              std::string_view(Name.data(), Name.size()), Variant,
              Image.getPointerSize()))
        Import.ReturnsOnStack = Registers.CatalogReturnsOnStack(*Arity);
    Import.FloatingEnvironment = isFloatingEnvironmentRoutine(Name);
    if (auto Known = Catalog(Name))
      Import.Known = std::make_unique<CalleeFacts>(std::move(*Known));
    return Import;
  };
  const auto &ImportFacts =
      Prepared->declaredImports(Names.Bound, !LocalIndex, ImportNamed);
  Facts.DeclaredSlots = &ImportFacts.Slots;
  Facts.FloatingEnvironment.insert(ImportFacts.FloatingEnvironment.begin(),
                                   ImportFacts.FloatingEnvironment.end());
  for (va_t Address : ImportFacts.StackResults) {
    const bool IsStub =
        !HasEntry(Address) &&
        std::binary_search(Names.Bound.ImportStubs.begin(),
                           Names.Bound.ImportStubs.end(), Address);
    (IsStub ? Facts.StackResults : Facts.SlotStackResults).insert(Address);
  }
  // The same code address may be a body in one read and an import stub
  // in another. A declaration of the body still wins over the catalog.
  const auto PageDeclaration = [&](va_t Address) -> const CalleeFacts * {
    if (Prepared->Deferred)
      if (const auto *Known = Statement(Address))
        return Known;
    if (Address == *Only ||
        !std::binary_search(ImportFacts.Stubs.begin(), ImportFacts.Stubs.end(),
                            Address))
      return nullptr;
    return &ImportFacts.Slots.find(Address)->second;
  };
  // A single body does not refine its callees. Keep their declarations
  // in the image index, except where a helper can acquire local facts.
  if (Only && !CalledFunctions && !Prepared->I386HweightEntry &&
      !ImportFacts.Stubs.empty()) {
    Facts.Stated = PageDeclaration;
  } else {
    if (Only)
      Facts.Functions.reserve(Facts.Functions.size() +
                              ImportFacts.Stubs.size());
    for (va_t Address : ImportFacts.Stubs)
      if (!HasEntry(Address) && !Facts.stated(Address))
        Facts.Functions.try_emplace(Address,
                                    ImportFacts.Slots.find(Address)->second);
  }
  Facts.FloatingEnvironment.insert(Prepared->FloatingEnvironment.begin(),
                                   Prepared->FloatingEnvironment.end());
  const auto HweightEntry = Prepared->I386HweightEntry;
  // Only inspect one unambiguous definition. The caller keeps the high
  // input in EDX across the first call and the low count in ECX across
  // the second. Neither register is an input to the helper.
  uint64_t HweightPreserved = 0;
  if (HweightEntry && *HweightEntry != InvalidVA &&
      !Facts.stated(*HweightEntry))
    if (const Symbol *S = Image.functionNameSymbolAt(*HweightEntry);
        S && isI386LinuxHweight32(Image, *S)) {
      HweightPreserved = (uint64_t(1) << Registers.IntegerArguments[1]) |
                         (uint64_t(1) << Registers.IntegerArguments[2]);
      CalleeFacts &Known = Facts.Functions[*HweightEntry];
      Known.Arguments.Integers = 1;
      Known.WritesKnown = true;
      Known.Writes = ~HweightPreserved;
    }
  // Where a callee may take its arguments off the stack: what each import
  // takes off, through its slot or a call of its stub. A stub of an import
  // nothing says it of may take off anything.
  if (Registers.ImportPops) {
    llvm::DenseMap<va_t, int> Known;
    Registers.ImportPops(Image, Names.Bound.Imports, Known);
    for (const auto &[Address, Name] : Names.Bound.Imports) {
      const auto Pops = Known.find(Address);
      if (!HasEntry(Address) &&
          std::binary_search(Names.Bound.ImportStubs.begin(),
                             Names.Bound.ImportStubs.end(), Address))
        Facts.Pops[Address] =
            Pops != Known.end() ? Pops->second : CallFacts::UnknownPops;
      else if (Pops != Known.end())
        Facts.SlotPops[Address] = Pops->second;
    }
  }
  // The functions of the image by name, with the further names they are
  // exported under: made when a stub is first matched with one.
  const llvm::ArrayRef<va_t> NamedEntries = Entries;
  std::optional<DefinitionIndex> LocalDefinitions;
  const DefinitionIndex *ByName = nullptr;
  const std::string *BodyName = nullptr;
  llvm::ArrayRef<llvm::StringRef> Aliases;
  const auto ReadBodyNames = [&] {
    if (!BodyName) {
      BodyName = &SpellingAtIndex(0);
      Aliases = Prepared->aliasesFor(*Only, Names.Bound);
    }
  };
  const auto NamedLike = [&](llvm::StringRef Name) -> std::optional<va_t> {
    if (Only && !CalledFunctions) {
      ReadBodyNames();
      if (Name == *BodyName ||
          std::binary_search(Aliases.begin(), Aliases.end(), Name))
        return *Only;
      return std::nullopt;
    }
    if (!ByName)
      ByName = CalledFunctions ? &Prepared->definitions()
                               : &LocalDefinitions.emplace(indexDefinitions(
                                     NamedEntries, Names.Functions,
                                     Image.Exports, &Names.Bound));
    const auto Own = ByName->find(Name);
    return Own == ByName->end() ? std::nullopt
                                : std::optional<va_t>(Own->second);
  };
  // A stub that is not one of the functions written, of an import nothing
  // is known of that the image itself defines: the slot is filled with
  // that definition unless another image defines the name first, and the
  // two take the same arguments either way. Nothing else is carried over.
  // A call of such a stub waits for the definition's facts as a call of
  // the definition does.
  // Entries already have an index. Only aliases need extra storage.
  constexpr size_t NoFunction = ~size_t(0);
  llvm::DenseMap<va_t, size_t> StubOwners;
  std::vector<std::pair<va_t, size_t>> StubsOfOwn;
  llvm::ArrayRef<va_t> Candidates = ImportFacts.UnresolvedStubs;
  llvm::SmallVector<va_t> MatchingStubs;
  if (!Candidates.empty() && Only && !CalledFunctions && !LocalIndex) {
    ReadBodyNames();
    Candidates = ImportFacts.candidates(*BodyName, Aliases, MatchingStubs);
  }
  for (va_t Stub : Candidates)
    if (!HasEntry(Stub) && !Facts.Functions.count(Stub))
      if (const auto Own = NamedLike(Names.Bound.Imports.find(Stub)->second);
          Own && !Facts.stated(Stub)) {
        const size_t I = CalledFunctions
                             ? llvm::lower_bound(Listed, *Own) - Listed.begin()
                             : IndexOf.find(*Own)->second;
        StubOwners.try_emplace(Stub, I);
        StubsOfOwn.emplace_back(Stub, I);
      }
  const auto Defined = [&](va_t Address) -> size_t {
    if (const auto Entry = IndexOf.find(Address); Entry != IndexOf.end())
      return Entry->second;
    if (!StubOwners.empty())
      if (const auto Stub = StubOwners.find(Address); Stub != StubOwners.end())
        return Stub->second;
    return NoFunction;
  };
  const auto IndexedDefinition = [&](va_t Address) {
    return Defined(Address) != NoFunction;
  };
  Facts.Later = IndexedDefinition;

  // On AArch64 there are no caller-inferred register-pair results, stack
  // pops or x87 effects. Follow the inputs of the ordinary analysis, keeping
  // the complete inventory for code boundaries, late callees and names.
  // Reads from outside the resulting set in either pass invalidate the page.
  FunctionDependencies Dependencies;
  size_t RemainingInstructions = Preview ? fast::limits::kMaxPreviewInstructions
                                         : fast::limits::kMaxViewInstructions;
  size_t *Budget = View == ViewRead::None ? nullptr : &RemainingInstructions;
  // A bounded view already has an exact inventory in Names. Only the
  // import stubs need another address lookup while discovering dependencies.
  llvm::DenseMap<va_t, size_t> AllStubOwners;
  llvm::DenseSet<va_t> Needed;
  std::vector<va_t> Selected;
  llvm::DenseMap<va_t, va_t> SlotDefinitions;
  const auto FindDefinition = [&](va_t Address) -> std::optional<va_t> {
    if (Prepared->Names.count(Address))
      return Address;
    const auto Stub = AllStubOwners.find(Address);
    if (Stub != AllStubOwners.end())
      return Listed[Stub->second];
    return std::nullopt;
  };
  const auto ListedDefinition = [&](va_t Address) {
    return FindDefinition(Address).has_value();
  };
  const auto Follow = [&](va_t Address, bool Discover) {
    const auto Entry = FindDefinition(Address);
    if (!Entry)
      return true;
    if (!Discover)
      return Needed.contains(*Entry);
    if (Needed.insert(*Entry).second)
      Selected.push_back(*Entry);
    return Selected.size() <= fast::limits::kMaxViewDependencies;
  };
  const auto CheckReads = [&](bool Discover) {
    if (!RemainingInstructions)
      return false;
    if (!CalledFunctions)
      return true;
    for (va_t Address : Dependencies.Functions)
      if (!Follow(Address, Discover))
        return false;
    for (va_t Slot : Dependencies.Slots) {
      if (!Follow(Slot, Discover))
        return false;
      const auto *Import = Names.findImport(Slot);
      if (!Import || Catalog(*Import))
        continue;
      if (const auto Own = NamedLike(*Import)) {
        if (!Follow(*Own, Discover))
          return false;
        SlotDefinitions.try_emplace(Slot, *Own);
      }
    }
    Dependencies.Functions.clear();
    Dependencies.Slots.clear();
    return true;
  };
  // A caller can observe a second result without the printer joining
  // the registers into one integer. Track the inputs to that result too.
  const bool TrackSecond =
      (Registers.returnsPairs() ||
       (Registers.IntegerResult != UINT32_MAX &&
        Registers.IntegerResultHigh != UINT32_MAX &&
        Registers.cellBytes(Registers.IntegerResult) ==
            Registers.cellBytes(Registers.IntegerResultHigh) &&
        Registers.cellBytes(Registers.IntegerResult) == 8));
  struct FirstSummary {
    va_t Entry;
    Summary Result;
    PairSummary High;
    std::unique_ptr<Worker::JumpFindings> Jumps;
  };
  std::vector<FirstSummary> FirstSummaries;
  if (CalledFunctions) {
    AllStubOwners.swap(StubOwners);
    Facts.Later = ListedDefinition;
    Facts.Dependencies = &Dependencies;
    Names.ImportReads = &Dependencies.Functions;
    if (!Follow(*Only, true))
      return llvm::Error::success();
    llvm::DenseSet<va_t> NoInferredReturns;
    ReadOnlyBytesScope Reads(Fixups);
    Worker W(Image, Listed, Owners, NoReturn, Registers, Names,
             NoInferredReturns, Budget, &Walks);
    // Discovery also supplies the first summary pass. Its instructions
    // count twice, and a page needs a positive balance after both. Stop
    // at the first charge that cannot leave that balance, even for an odd
    // allowance.
    const size_t Before = RemainingInstructions;
    const size_t DiscoveryBudget = Before - Before / 2;
    RemainingInstructions = DiscoveryBudget;
    for (size_t I = 0; I < Selected.size(); ++I) {
      auto &First = FirstSummaries.emplace_back();
      First.Entry = Selected[I];
      Summary &S = First.Result;
      W.readSummary(First.Entry, Facts, S, TrackSecond ? &First.High : nullptr);
      if (!RemainingInstructions)
        return llvm::Error::success();
      First.Jumps = W.findings();
      // A partial walk can still name dependencies for the closure.
      if (S.WalkFailed)
        W.walkedCallees(S);
      for (va_t Address : S.Callees)
        if (!Follow(Address, true))
          return llvm::Error::success();
      for (va_t Slot : S.SlotCallees)
        Dependencies.Slots.insert(Slot);
      if (!CheckReads(true))
        return llvm::Error::success();
      if (S.WalkFailed)
        S.Callees.clear();
    }
    const size_t FirstPassCost = DiscoveryBudget - RemainingInstructions;
    RemainingInstructions = Before - 2 * FirstPassCost;

    llvm::sort(Selected);
    Entries = Selected;
    SubsetEntryIndex.reserve(Entries.size());
    for (size_t I = 0; I < Entries.size(); ++I)
      SubsetEntryIndex.try_emplace(Entries[I], I);
    const auto AllStubs = std::move(StubsOfOwn);
    StubsOfOwn.clear();
    for (const auto &[Stub, I] : AllStubs) {
      const auto Owner = IndexOf.find(Listed[I]);
      if (Owner != IndexOf.end()) {
        StubsOfOwn.emplace_back(Stub, Owner->second);
        StubOwners.try_emplace(Stub, Owner->second);
      }
    }
  }
  const size_t Count = Entries.size();
  // The distance to the next entry stands for size when scheduling workers.
  std::vector<uint64_t> Weight(Count, 1);
  for (size_t I = 0; I + 1 < Count; ++I)
    Weight[I] = Entries[I + 1] - Entries[I];
  // What is stated of the function at \p Entry, unless its body, which \p S
  // is of, reads an argument that is not among what is stated.
  const auto StatedOf = [&](va_t Entry, const Summary &S) {
    return S.Contradicts && !S.InputOnlyForResult ? nullptr
                                                  : Facts.stated(Entry);
  };
  // The result it is stated to have. That a caller reads the result of a
  // function stated to have none only the whole image can tell.
  const auto StatedResultOf = [&](va_t Entry, const Summary &S) {
    const CalleeFacts *Known = StatedOf(Entry, S);
    return Known ? Known->Stated->Returns : StatedFunction::Result::Unknown;
  };
  const auto StatesResultOf = [&](va_t Entry, const Summary &S) {
    return StatedResultOf(Entry, S) != StatedFunction::Result::Unknown;
  };
  // What the processor calls itself reads no result.
  llvm::DenseSet<va_t> Handlers;
  for (const auto &[Begin, End] : Registers.HandlerTables)
    if (const uint8_t *Words = Image.readVA(Begin, End - Begin))
      for (va_t At = 0; At < End - Begin; At += Image.getPointerSize())
        Handlers.insert(wordAt(Words + At, Image.getPointerSize(),
                               archLittleEndian(Image.Arch)) &
                        ~Registers.JumpClears);
  // Whether the whole image can find that the function at \p Entry returns
  // nothing where its own code leaves nothing on some way out. \p Never says
  // it cannot of a function this one hands back the result of.
  const auto NeverNothing = [&](va_t Entry, const Summary &S,
                                llvm::function_ref<bool(va_t)> Never) {
    if (StatesResultOf(Entry, S))
      return StatedResultOf(Entry, S) != StatedFunction::Result::Nothing;
    return !S.Read || S.ResultFloats || Entry == Image.Entry ||
           (S.ResultConstant && Prepared->exported(Entry)) ||
           (!S.ResultAsFound && llvm::all_of(S.ResultFrom, [&](va_t Target) {
             return Target == Entry || Never(Target);
           }));
  };
  // A cartridge entry may only forward the result of a Thumb stub. Let the
  // ordinary call graph decide whether that stub supplies a result.
  const auto CheckCartridgeResult = [&](va_t Entry, const Summary &S) {
    return Image.ARMGameBoyAdvance && Entry == Image.Entry && !S.ResultSet &&
           !S.ResultUnknown && S.SlotResultFrom.empty() &&
           (S.BIOSClobbersResult || !S.ResultFrom.empty());
  };
  // Whether the function returns something though no caller the image shows
  // reads it: \p Handed says that one hands it on that others may call, and
  // \p Returns the same as this of what it hands back.
  const auto ReturnsAnyway = [&](va_t Entry, const Summary &S, bool Handed,
                                 llvm::function_ref<bool(va_t)> Returns) {
    if (StatesResultOf(Entry, S))
      return StatedResultOf(Entry, S) != StatedFunction::Result::Nothing;
    if (Entry == Image.Entry)
      return !Registers.EntryResultUnread && !CheckCartridgeResult(Entry, S);
    if (Handlers.contains(Entry))
      return false;
    if (!S.Read || S.ResultFloats)
      return true;
    const bool Known = !Prepared->exported(Entry);
    if (Known && (S.ResultUnset || S.ResultUsed))
      return false;
    if (S.ResultSet)
      return true;
    return (!Known || Handed) && !S.ResultUnset &&
           (S.ResultUnknown || !S.SlotResultFrom.empty() ||
            (S.ResultFrom.empty() ? S.ResultUsed
                                  : llvm::any_of(S.ResultFrom, Returns)));
  };
  // Whether how many bytes of the register the result has is known whoever
  // calls the function, or it returns no integer. \p Bytes is how many its
  // code says.
  const bool NarrowsResults =
      Registers.IntegerResult != UINT32_MAX &&
      Registers.cellBytes(Registers.IntegerResult) >= sizeof(int32_t);
  const auto WidthKnown = [&](va_t Entry, const Summary &S, unsigned Bytes) {
    return Bytes != 0 || !NarrowsResults || StatesResultOf(Entry, S) ||
           (S.ResultFloats && !S.ResultSet && !S.ResultUnset && !S.ResultUsed &&
            !S.ResultUnknown && S.ResultFrom.empty() &&
            S.SlotResultFrom.empty());
  };
  uint64_t CodeBytes = 0;
  for (const Segment *S : Image.getExecutableSegments())
    CodeBytes += S->Data.size();
  const unsigned Threads =
      CalledFunctions ? 1
                      : static_cast<unsigned>(std::min<uint64_t>(
                            CodeBytes / fast::limits::kCodeBytesPerWorker + 1,
                            workerThreadCount()));

  // The first pass: what each function takes and whether it returns. A
  // function found never to return ends the paths of its callers, which
  // are read again, until no more are found.
  if (Only)
    Summaries.resize(Count);
  std::vector<PairSummary> High(TrackSecond ? Count : 0);
  // What each function's last reading here learned of its computed jumps:
  // the next one starts from it. The second pass does not assume again what
  // did not hold, so it reads no function this pass left out for it. Most
  // functions have no such jump, and nothing is kept for them.
  std::vector<std::unique_ptr<Worker::JumpFindings>> JumpsFound(Count);
  for (FirstSummary &First : FirstSummaries) {
    const size_t I = IndexOf.find(First.Entry)->second;
    Summaries[I] = std::move(First.Result);
    if (TrackSecond)
      High[I] = std::move(First.High);
    JumpsFound[I] = std::move(First.Jumps);
  }
  llvm::DenseSet<va_t> NeverReturns;
  std::vector<size_t> Todo(Count);
  for (size_t I = 0; I < Count; ++I)
    Todo[I] = I;
  std::vector<uint64_t> TodoWeight;
  // Summary and listing rounds both revisit callers in entry order.
  // Inspect disjoint ranges and gather only the changed callers.
  std::vector<uint8_t> Revisit;
  const auto SelectCallers = [&](auto Changed) {
    Revisit.resize(Count);
    eachCallerRange(Count, [&](size_t Begin, size_t End) {
      for (size_t I = Begin; I < End; ++I)
        Revisit[I] = Changed(I);
    });
    for (size_t I = 0; I < Count; ++I)
      if (Revisit[I]) {
        Todo.push_back(I);
        TodoWeight.push_back(Weight[I]);
      }
  };
  // Both full visits see the same entries with the same weights.
  std::vector<size_t> Order;
  size_t SingleWalkCount = Count;
  const auto Schedule = [&](auto Work) {
    if (Todo.size() != Count || CalledFunctions ||
        Threads < workerThreadCount() ||
        Count < neverd::limits::kMinParallelIRWorkItems) {
      // A full visit always uses entry order. Only a subset needs a
      // separate array of weights.
      parallelForEachWeighted(Todo.size() == Count ? Weight : TodoWeight, Work,
                              fast::limits::kMinParallelFunctions, Threads);
      return;
    }
    if (Order.empty()) {
      // Start the longest walks first, keeping nearby functions of
      // comparable size in address order. The same order serves both passes.
      std::array<size_t, std::numeric_limits<uint64_t>::digits + 1> Starts{};
      for (uint64_t Size : Weight)
        ++Starts[llvm::countl_zero(Size)];
      size_t Next = 0;
      for (size_t &Start : Starts) {
        const size_t Length = Start;
        Start = Next;
        Next += Length;
      }
      // Preserve individual claims for outliers. Short walks occupy a
      // contiguous suffix in this order. Group them only when there are
      // enough claims to keep the parallel loop above its serial cutoff.
      constexpr uint64_t SeparateWalkSize = fast::limits::kSeparateWalkBytes;
      static_assert(SeparateWalkSize > 1 &&
                    (SeparateWalkSize & (SeparateWalkSize - 1)) == 0);
      if (Count >= neverd::limits::kMinParallelIRWorkItems *
                       fast::limits::kShortWalkBatch)
        SingleWalkCount = Starts[llvm::countl_zero(SeparateWalkSize - 1)];
      Order.resize(Count);
      for (size_t I = 0; I < Count; ++I)
        Order[Starts[llvm::countl_zero(Weight[I])]++] = I;
    }
    eachWalk(Order, SingleWalkCount, Work);
  };
  // Both passes start the longest walks first. Keep one outlier's
  // arrays for its own listing, even if a different worker claims it.
  std::atomic<size_t> LargeEntry{NoFunction};
  Worker::WalkBuffers SpareWalkBuffers;
  bool Independent = false;
  const bool CheckKernelCalls = Facts.CheckKernelCalls;
  bool CheckedKernelInputs = false;
  // A local listing can reuse the same checked body as a whole-image
  // read, but need only keep one small body. A foreground request must
  // still charge every walk, and a walk of operations needs the lifts.
  const size_t KeptBytes = keptBound(CodeBytes);
  KeptReadings Readings(
      (Budget && !singleBodyPage(Image.Arch, View)) || Walk ? 0 : Count,
      Only ? std::min(KeptBytes, fast::limits::kLocalKeptReadingBytes)
           : KeptBytes);
  // The register cells below 64 each function or what it calls may write.
  std::vector<uint64_t> Writes(Count);
  const auto ResolveWrites = [&] {
    // The i386 hweight helper restores the input registers it saves.
    // In particular its temporary EDX is not a high result on return.
    if (HweightPreserved)
      if (const auto It = IndexOf.find(*HweightEntry); It != IndexOf.end()) {
        const size_t I = It->second;
        Summaries[I].Writes &= ~HweightPreserved;
        if (!High.empty())
          High[I].HighSet = false;
      }
    // A callee that never returns cannot change the registers the caller
    // sees on return. Keep the edge for argument and reachability analysis
    // but exclude it from the transitive write set. The caller's code may
    // still go on after a call of one: what it finds in the result register
    // is then what the last of the callee's own calls left there.
    for (size_t I = 0; I < Count; ++I) {
      const Summary &S = Summaries[I];
      Writes[I] = S.Read && !S.CallsUnknown && S.ThunkSlot == InvalidVA
                      ? S.Writes
                      : ~uint64_t(0);
      if ((!S.MayReturn || S.ReturnsOnlyThroughItself) && !S.Callees.empty() &&
          Registers.IntegerResult < 64)
        Writes[I] |= uint64_t(1) << Registers.IntegerResult;
    }
    // The functions each one calls, found once; one that calls something
    // not known may write anything.
    fast::IndexLists Callees;
    Callees.reserve(Count);
    for (size_t I = 0; I < Count; ++I) {
      if (Writes[I] == ~uint64_t(0)) {
        Callees.close();
        continue;
      }
      for (va_t Callee : Summaries[I].Callees) {
        if (NeverReturns.contains(Callee))
          continue;
        const auto Index = IndexOf.find(Callee);
        if (Index == IndexOf.end()) {
          Writes[I] = ~uint64_t(0);
          break;
        }
        Callees.add(Index->second);
      }
      Callees.close();
    }
    const auto Update = [&](size_t I) {
      uint64_t Mask = Writes[I];
      if (Mask == ~uint64_t(0))
        return fast::IndexLists::None;
      for (const size_t Callee : Callees[I])
        Mask |= Writes[Callee];
      if (Mask == Writes[I])
        return fast::IndexLists::None;
      Writes[I] = Mask;
      return I;
    };
    for (unsigned Round = 0; Round < fast::limits::kDenseCallRounds; ++Round) {
      bool Changed = false;
      for (size_t I = 0; I < Count; ++I)
        Changed |= Update(I) != fast::IndexLists::None;
      if (!Changed)
        return;
    }
    fast::propagateChanges(Count, Callees, Update);
  };
  // The functions last read, of \p Read, that are found never to return.
  const auto FindNeverReturning = [&](llvm::ArrayRef<size_t> Read) {
    std::vector<va_t> Found;
    for (size_t I : Read)
      if (Summaries[I].Read &&
          (!Summaries[I].MayReturn || Summaries[I].ReturnsOnlyThroughItself) &&
          !NeverReturns.count(Entries[I])) {
        // Where the image's names already say so, as of the stub of an
        // import that never returns, its callers ended their paths at it
        // when they were first read.
        if (NoReturn.contains(Image, Entries[I]))
          NeverReturns.insert(Entries[I]);
        else
          Found.push_back(Entries[I]);
      }
    NeverReturns.insert(Found.begin(), Found.end());
    return Found;
  };
  // The calling thread has a share of every pass, the whole of it where the
  // image is small, and keeps its worker from one to the next: a worker is
  // made of the same things in all of them, and copies the registers' model.
  std::unique_ptr<Worker> Resident;
  const auto OnCaller = [Caller = std::this_thread::get_id()] {
    return std::this_thread::get_id() == Caller;
  };
  const auto TakeWorker = [&] {
    if (OnCaller() && Resident) {
      Resident->nextPass();
      return std::move(Resident);
    }
    return std::make_unique<Worker>(Image, Listed, Owners, NoReturn, Registers,
                                    Names, NeverReturns, Budget, &Walks, View);
  };
  const auto KeepWorker = [&](std::unique_ptr<Worker> W) {
    // A local x64 read and a single-body page share one model and template
    // table across passes. Keep small buffers only within this request.
    if ((!Only || (Image.Arch == Arch::X64 && !CalledFunctions)) &&
        OnCaller() && !W->outgrown())
      Resident = std::move(W);
  };
  // The walks alone say which functions no path returns from, but for what
  // computed jumps and calls hide, and what each may write. With that known,
  // most functions are evaluated once: a value kept across a call in a
  // register the callee leaves alone is still there, and no path goes on
  // after a call that does not come back.
  std::vector<uint64_t> WalkWrites;
  // The stubs of imports are read whole.
  std::vector<uint8_t> Stub(Only ? 0 : Count);
  const auto WalkWritesOf = [&](va_t Callee) {
    const auto Index = IndexOf.find(Callee);
    return Index == IndexOf.end() ? ~uint64_t(0) : WalkWrites[Index->second];
  };
  if (!Only) {
    while (!Todo.empty()) {
      Schedule([&](auto Claim, size_t Total) {
        ReadOnlyBytesScope Reads(Fixups);
        std::unique_ptr<Worker> Own = TakeWorker();
        Worker &W = *Own;
        for (size_t Slot = Claim(); Slot < Total; Slot = Claim()) {
          const size_t I = Todo[Slot];
          Stub[I] = W.walkOnly(Entries[I], Facts, Summaries[I],
                               High.empty() ? nullptr : &High[I], Readings, I);
          if (Stub[I])
            JumpsFound[I] = W.findings();
        }
        KeepWorker(std::move(Own));
      });
      const std::vector<va_t> Found = FindNeverReturning(Todo);
      Todo.clear();
      TodoWeight.clear();
      if (Found.empty())
        break;
      const llvm::DenseSet<va_t> Ends(Found.begin(), Found.end());
      SelectCallers([&](size_t I) {
        return Summaries[I].WalkFailed ||
               llvm::any_of(Summaries[I].Callees,
                            [&](va_t Callee) { return Ends.contains(Callee); });
      });
    }
    ResolveWrites();
    WalkWrites = Writes;
    // Whether a function returns anything is still to be found. Where the
    // result register is the first argument's as well, what a call leaves
    // there is the call's until then: a function that hands its argument back
    // writes nothing. In a register of its own nothing is handed back that
    // was not written.
    if (Registers.IntegerResult < 64 && !Registers.DedicatedIntegerResult)
      for (uint64_t &Mask : WalkWrites)
        Mask |= uint64_t(1) << Registers.IntegerResult;
    Facts.LaterWrites = WalkWritesOf;
    // What is known of an import is known of its stubs, whose callers then
    // pass them what the import takes.
    nameStubs(Entries, Summaries, Names, Facts);
    for (size_t I = 0; I < Count; ++I)
      if (!Stub[I]) {
        Todo.push_back(I);
        TodoWeight.push_back(Weight[I]);
      }
  }
  // A call whose walk leaves x0 untouched still counts as writing
  // the result until return inference finishes. Its callers are likely
  // to need another evaluation. Keep their lifts in the same budget
  // instead of packing an evaluated body that may be discarded.
  const bool KeepKernelWalks =
      !Only && !Walk && !Budget && !WalkWrites.empty() &&
      Image.Arch == Arch::AArch64 && Image.AArch64LinuxKernel &&
      Image.BytePatchRanges.empty();
  const auto PreferWalk = [&](size_t I) {
    return KeepKernelWalks && !JumpsFound[I] && Readings.walk(I) &&
           llvm::any_of(Summaries[I].Callees, [&](va_t Address) {
             const auto It = IndexOf.find(Address);
             return It != IndexOf.end() &&
                    WalkWrites[It->second] != Writes[It->second];
           });
  };
  std::vector<std::pair<va_t, int>> RejectedPops;
  for (bool Reuse = CalledFunctions; !Todo.empty(); Reuse = false) {
    if (!Reuse)
      Schedule([&](auto Claim, size_t Total) {
        ReadOnlyBytesScope Reads(Fixups);
        std::unique_ptr<Worker> Own = TakeWorker();
        Worker &W = *Own;
        for (size_t Slot = Claim(); Slot < Total; Slot = Claim()) {
          const size_t I = Todo[Slot];
          const bool Read =
              W.readSummary(Entries[I], Facts, Summaries[I],
                            High.empty() ? nullptr : &High[I],
                            JumpsFound[I].get(), &Readings, I, PreferWalk(I));
          JumpsFound[I] = W.findings();
          if (!Only && !Walk &&
              W.function().Instructions.size() >=
                  fast::limits::kLargeListingInstructions) {
            size_t Empty = NoFunction;
            if (LargeEntry.compare_exchange_strong(Empty, I,
                                                   std::memory_order_relaxed))
              W.exchangeBuffers(SpareWalkBuffers);
          }
          if (Read && IndependentOnly) {
            // The whole image finds the same result where callers have no
            // say in it, and none in one that leaves its register alone.
            // Exclude possible pair results and check the original
            // transfers too, before relying on the statements the
            // evaluator retained.
            const Summary &S = Summaries[I];
            const va_t Entry = Entries[I];
            const bool Untouched =
                Registers.DedicatedIntegerResult && !S.ResultFloats &&
                Registers.IntegerResult < 64 &&
                !((S.Writes >> Registers.IntegerResult) & 1) &&
                (Entry == Image.Entry || Prepared->exported(Entry));
            const bool Settled =
                (StatesResultOf(Entry, S) || High.empty() ||
                 !High[I].HighSet) &&
                S.ResultFrom.empty() &&
                (Untouched ||
                 (NeverNothing(Entry, S, nullptr) &&
                  ReturnsAnyway(Entry, S, /*Handed=*/false, nullptr) &&
                  WidthKnown(Entry, S, S.Shape.settled())));
            Independent = S.MayReturn && Settled && !S.CallsUnknown &&
                          S.Callees.empty() && S.SlotCallees.empty() &&
                          S.Addresses.empty() &&
                          !Names.findImport(Entries[I]) &&
                          llvm::none_of(W.function().Instructions,
                                        [](const ExploredInstruction &Insn) {
                                          return Insn.preventsIndependentRead();
                                        });
          }
        }
        KeepWorker(std::move(Own));
      });
    if (CalledFunctions) {
      for (size_t I : Todo) {
        const Summary &S = Summaries[I];
        Dependencies.Functions.insert(S.Callees.begin(), S.Callees.end());
        Dependencies.Functions.insert(S.ResultCallees.begin(),
                                      S.ResultCallees.end());
        Dependencies.Slots.insert(S.SlotCallees.begin(), S.SlotCallees.end());
      }
      if (!CheckReads(false))
        return llvm::Error::success();
    }
    if ((IndependentOnly && !Independent) || !RemainingInstructions)
      return llvm::Error::success();
    const std::vector<va_t> Found = FindNeverReturning(Todo);

    // Where arguments are passed on the stack: what each function takes
    // off it as it returns, its own returns' count or that of a function
    // it leaves for by a jump. A caller was read with what was known of
    // that; where it is known better now, the caller is read again.
    std::vector<va_t> Moved;
    std::vector<std::pair<va_t, int>> LostPops;
    if (Registers.ArgumentsOnStack) {
      constexpr int None = Summary::NoReturns, Unknown = CallFacts::UnknownPops;
      std::vector<int> Takes(Count, None);
      for (bool Changed = true; Changed;) {
        Changed = false;
        for (size_t I = 0; I < Count; ++I) {
          int Now = Summaries[I].OwnPops;
          const auto Join = [&](int Theirs) {
            if (Theirs != None)
              Now = Now == None || Now == Theirs ? Theirs : Unknown;
          };
          for (va_t Tail : Summaries[I].Tails) {
            // A jump to what is no function of the list leaves for a
            // stub of an import, which takes off what the import does:
            // nothing, unless callees may take their arguments.
            const auto Index = IndexOf.find(Tail);
            if (Index != IndexOf.end()) {
              Join(Takes[Index->second]);
              continue;
            }
            const auto Stub = Facts.Pops.find(Tail);
            Join(Stub == Facts.Pops.end() ? 0 : Stub->second);
          }
          for (va_t Slot : Summaries[I].SlotTails) {
            const auto Known = Facts.SlotPops.find(Slot);
            Join(Known == Facts.SlotPops.end() ? Unknown : Known->second);
          }
          if (Summaries[I].UnknownTail)
            Join(Unknown);
          if (Now != Takes[I]) {
            Takes[I] = Now;
            Changed = true;
          }
        }
      }
      for (size_t I = 0; I < Count; ++I) {
        const int Now = Summaries[I].FailedReturn != ReturnStackFailure::None
                            ? Unknown
                        : Takes[I] == None ? 0
                                           : Takes[I];
        const int Before = Facts.Pops.lookup(Entries[I]);
        if (Now == Before)
          continue;
        if (Now == Unknown && Found.empty())
          LostPops.emplace_back(Entries[I], Before);
        if (Now == 0)
          Facts.Pops.erase(Entries[I]);
        else
          Facts.Pops[Entries[I]] = Now;
        Moved.push_back(Entries[I]);
      }
    }
    // Where a register stack carries floating results: what each function
    // returns on it, as its reading showed.
    if (Registers.RebaseStack) {
      // And a stub of an import the image itself defines returns as the
      // definition does.
      const auto Set = [&](auto &Members, va_t Address, bool Now) {
        if (Now == Members.contains(Address))
          return;
        if (Now)
          Members.insert(Address);
        else
          Members.erase(Address);
        Moved.push_back(Address);
      };
      for (size_t I : Todo) {
        Set(Facts.StackResults, Entries[I], Summaries[I].ReturnsOnStack);
        Set(Facts.StackInputs, Entries[I], Summaries[I].TakesStackInput);
      }
      for (const auto &[Stub, Own] : StubsOfOwn)
        Set(Facts.StackResults, Stub, Summaries[Own].ReturnsOnStack);
    }
    Todo.clear();
    TodoWeight.clear();
    if (!Found.empty() || !Moved.empty()) {
      // A recursive return can invalidate its own cleanup. Reading it with
      // unknown cleanup can then fail earlier and propose the same RET count
      // again. Only stop on an exact reversal of the entire previous round:
      // all changes then were losses, and restoring every count leaves no
      // room for a different callee or x87 fact to have changed. The current
      // summaries were computed with those amounts unknown.
      if (Found.empty() && RejectedPops.size() == Moved.size() &&
          llvm::all_of(RejectedPops, [&](const auto &Old) {
            return Facts.Pops.lookup(Old.first) == Old.second;
          })) {
        for (const auto &Old : RejectedPops) {
          Facts.Pops[Old.first] = CallFacts::UnknownPops;
          Facts.UnbalancedStack.insert(Old.first);
        }
        break;
      }
      if (LostPops.size() == Moved.size())
        RejectedPops = std::move(LostPops);
      else
        RejectedPops.clear();
      llvm::DenseSet<va_t> Changed;
      Changed.reserve(Found.size() + Moved.size());
      Changed.insert(Found.begin(), Found.end());
      Changed.insert(Moved.begin(), Moved.end());
      // A function whose walk failed is read again too: it may have failed
      // past a call of one of those found. One that was left out for what
      // it does is read again as its callers are, for the path that it was
      // left out for may end at such a call, or find its stack pointer
      // elsewhere past one.
      SelectCallers([&](size_t I) {
        return (!Found.empty() && Summaries[I].WalkFailed) ||
               llvm::any_of(Summaries[I].Callees, [&](va_t Callee) {
                 return Changed.contains(Callee);
               });
      });
    }
    // A newly discovered non-returning function may have no callers.
    // Once no earlier summary needs another read, even in that round,
    // check whether a kernel declaration has a compiled-out parameter.
    if (Todo.empty() && !CheckedKernelInputs && Image.AArch64LinuxKernel &&
        Image.Arch == Arch::AArch64 && Image.BytePatchRanges.empty() &&
        !IndependentOnly) {
      CheckedKernelInputs = true;
      // A typed public entry and its single-transfer stub must agree
      // before an implicit pass to a callback can be reconsidered.
      std::optional<llvm::DenseSet<va_t>> Confirmed;
      const auto HasTypedStub = [&](va_t Entry) {
        if (!Confirmed) {
          Confirmed.emplace();
          for (const auto &[From, To] :
               Image.AArch64LinuxKernel->ScalarForwarders) {
            const auto It = IndexOf.find(From);
            if (It == IndexOf.end())
              continue;
            const auto &Stub = Summaries[It->second];
            const auto *Alias = Facts.stated(From);
            const auto *Body = Prepared->kernelDeclaration(Facts, To);
            if (From != To && Alias && Body && Body->ArgumentsKnown &&
                !Body->Arguments.Skipped && !Body->Arguments.IntegerPairs &&
                Alias->Stated == Body->Stated && Stub.CheckVoidExit &&
                !Stub.Contradicts && !Stub.CallsUnknown &&
                Stub.Callees.size() == 1 && Stub.Callees.front() == To &&
                Stub.ResultFrom.size() == 1 && Stub.ResultFrom.front() == To)
              Confirmed->insert(To);
          }
        }
        return Confirmed->contains(Entry);
      };
      // With a call through a pointer we cannot prove an argument
      // unused. An unassigned register between actual arguments does
      // not by itself establish an extra parameter of the caller.
      const auto IsCallbackGap = [&](size_t I, va_t Target,
                                     const Summary &Callee, unsigned Extra) {
        if (Only || Prepared->HasOverrides || (Extra & 3) ||
            !llvm::has_single_bit(Extra) || !Summaries[I].CheckVoidExit ||
            Summaries[I].UnknownTail || !Callee.CheckVoidExit ||
            !Callee.CallsPointer || Callee.UnknownTail ||
            !Callee.SlotCallees.empty() || Callee.Contradicts ||
            (Callee.IntegerReads & Extra))
          return false;
        const auto *Callback = Prepared->kernelDeclaration(Facts, Target);
        if (!Callback || !Callback->ArgumentsKnown ||
            Callback->Arguments.Skipped || Callback->Arguments.IntegerPairs ||
            (Callee.IntegerReads & lowWords(Callback->Arguments.Integers)) <=
                Extra ||
            !HasTypedStub(Entries[I]))
          return false;
        // Preserve any direct or delayed pass. An independently typed
        // destination may exclude the register if its body agrees.
        for (const auto &F : Callee.Forwards) {
          if (!(F.Positions & Extra))
            continue;
          const auto *Next = Prepared->kernelDeclaration(Facts, F.Target);
          const auto At = IndexOf.find(F.Target);
          if (F.ThroughSlot || !Next || !Next->ArgumentsKnown ||
              At == IndexOf.end() ||
              (lowWords(Next->Arguments.Integers) & Extra))
            return false;
          const auto &Out = Summaries[At->second];
          if (!Out.CheckVoidExit || Out.Contradicts || Out.UnknownTail ||
              (Out.IntegerReads & Extra) ||
              llvm::any_of(
                  Out.Forwards,
                  [&](const auto &G) { return G.Positions & Extra; }) ||
              llvm::any_of(Out.LaterPasses,
                           [&](const auto &L) { return L.From & Extra; }))
            return false;
        }
        return llvm::none_of(Callee.LaterPasses,
                             [&](const auto &L) { return L.From & Extra; });
      };
      // A build may compile out the only uses of a helper's trailing
      // parameters. A caller then need not supply them. Recheck just the
      // conflicting callers, leaving out only those positions still holding
      // the incoming register. An instruction read anywhere still counts.
      for (size_t I = 0; I != Count; ++I) {
        const auto &S = Summaries[I];
        if (!S.Read || !S.IntegerReads || S.Callees.empty() || S.Variadic)
          continue;
        const auto *Known = Prepared->kernelDeclaration(Facts, Entries[I]);
        if (!Known)
          continue;
        const unsigned Extra =
            S.IntegerReads & ~lowWords(Known->Arguments.Integers);
        if (!Extra)
          continue;
        bool Check = false;
        for (va_t Target : S.Callees) {
          auto It = IndexOf.find(Target);
          // A single-function read has no callee summary. It may still
          // have a build-dependent declaration from the image itself.
          // A body in the analysis always takes precedence.
          unsigned Unread = 0, Unspecified = 0;
          if (It != IndexOf.end()) {
            const auto &Callee = Summaries[It->second];
            Unread = Callee.UnreadKernelInputs & Extra;
            if (!Unread && IsCallbackGap(I, Target, Callee, Extra))
              Unspecified = Extra;
            if (Unread && !Callee.Callees.empty()) {
              // A register can reach a second call without an instruction
              // explicitly reading it. Keep it unless the destination has
              // an independent declaration that excludes that position.
              for (const auto &F : Callee.Forwards) {
                if (!(F.Positions & Unread))
                  continue;
                const auto *Next =
                    F.ThroughSlot
                        ? nullptr
                        : Prepared->kernelDeclaration(Facts, F.Target);
                if (!Next) {
                  Unread &= ~unsigned(F.Positions);
                  continue;
                }
                unsigned Taken = lowWords(Next->Arguments.Integers);
                if (auto J = IndexOf.find(F.Target); J != IndexOf.end()) {
                  const auto &Body = Summaries[J->second];
                  if (!Body.Read || Body.Variadic || Body.CallsUnknown)
                    Taken = UINT8_MAX;
                  else
                    Taken |= Body.IntegerReads;
                }
                Unread &= ~(Taken & F.Positions);
              }
              for (const auto &P : Callee.LaterPasses)
                Unread &= ~P.From;
            }
          }
          // Lockdep can remove the only use of trailing arguments.
          // For x0, require a separate proof over the callback and its
          // outgoing calls. The caller must supply a fresh result with
          // no use of what the callback left in x0.
          const bool Local = It == IndexOf.end() && Only && !CalledFunctions &&
                             Prepared->Names.count(Target);
          if (Local || ((Extra & 1) && It != IndexOf.end())) {
            const auto Proven =
                Image.AArch64LinuxKernel->UnusedArgumentRegisters.lookup(
                    Target);
            if (Local)
              Unread = Proven & ~1u;
            if ((Proven & 1) && !Prepared->HasOverrides &&
                S.Callees.size() == 1 && !S.CallsUnknown &&
                S.SlotCallees.empty() && S.ResultSet && !S.ResultUnset &&
                !S.ResultUnknown && S.ResultFrom.empty() &&
                S.ResultReads.empty() && S.ResultPassed.empty()) {
              if (Local)
                Unread |= 1;
              else {
                const auto &Body = Summaries[It->second];
                if (Body.Read && !Body.Variadic && !Body.CallsUnknown &&
                    Body.SlotCallees.empty() &&
                    (!(Body.IntegerReads & 1) || Body.ContextOnlyForResult))
                  Unread |= 1;
              }
            }
          }
          const unsigned Unused = Extra & Unread;
          if ((Unused || Unspecified) &&
              Prepared->kernelDeclaration(Facts, Target)) {
            Facts.KernelGaps.try_emplace(
                std::make_pair(Entries[I], Target),
                KernelArgumentGaps{static_cast<uint8_t>(Unused),
                                   static_cast<uint8_t>(Unspecified)});
            Check = true;
          }
        }
        if (Check) {
          // A call can preserve an earlier setup of x1. Treat it as
          // clobbering that register at a merge only with a body write.
          const auto X1 = Registers.IntegerArguments[1];
          for (va_t Target : S.Callees) {
            const auto It = IndexOf.find(Target);
            if (It != IndexOf.end()) {
              const auto &Callee = Summaries[It->second];
              if (Callee.SetsSecondOnExit && X1 < 64 &&
                  ((Callee.Writes >> X1) & 1))
                Facts.KernelSecondWrites.insert(Target);
            }
          }
          Todo.push_back(I);
          TodoWeight.push_back(Weight[I]);
        }
      }
    }
  }

  Facts.LaterWrites = nullptr;

  // A compiler that sees a function and what it calls keeps values across
  // the call in registers the convention lets any function change. One left
  // out because a computed jump reads such a register is read once more, now
  // that what each function writes is known. What its callers were read with
  // stays as it was: a reading that says otherwise of the function is not
  // taken.
  // So is a caller of a function that writes more than its walk showed.
  ResolveWrites();
  llvm::DenseSet<va_t> WriteMore;
  for (size_t I = 0; I < WalkWrites.size(); ++I)
    if (Writes[I] & ~WalkWrites[I])
      WriteMore.insert(Entries[I]);
  for (size_t I = 0; I < Count; ++I)
    if (Summaries[I].JumpLost ||
        (!WriteMore.empty() &&
         llvm::any_of(Summaries[I].Callees, [&](va_t Callee) {
           return WriteMore.contains(Callee);
         }))) {
      Todo.push_back(I);
      TodoWeight.push_back(Weight[I]);
    }
  if (!Todo.empty()) {
    const auto WritesOf = [&](va_t Callee) {
      const auto Index = IndexOf.find(Callee);
      return Index == IndexOf.end() ? ~uint64_t(0) : Writes[Index->second];
    };
    Facts.LaterWrites = WritesOf;
    Schedule([&](auto Claim, size_t Total) {
      ReadOnlyBytesScope Reads(Fixups);
      std::unique_ptr<Worker> Own = TakeWorker();
      Worker &W = *Own;
      for (size_t Slot = Claim(); Slot < Total; Slot = Claim()) {
        const size_t I = Todo[Slot];
        Summary Again;
        PairSummary AgainHigh;
        const Summary &Was = Summaries[I];
        if (!W.readSummary(Entries[I], Facts, Again,
                           High.empty() ? nullptr : &AgainHigh,
                           JumpsFound[I].get(), &Readings, I) ||
            !Again.keepsReturnOf(Was)) {
          Readings.dropBody(I);
          continue;
        }
        Summaries[I] = std::move(Again);
        if (!High.empty())
          High[I] = std::move(AgainHigh);
        JumpsFound[I] = W.findings();
      }
      KeepWorker(std::move(Own));
    });
    Facts.LaterWrites = nullptr;
    Todo.clear();
    TodoWeight.clear();
  }

  // An unseen thunk of an import may bind its slot to the argument shape
  // of a same-named definition. Another jump through the very same slot
  // provides no such evidence. Other bindings need the whole-image read.
  const auto SlotsSettled = [&](const auto &Functions) {
    for (const auto &[Slot, Entry] : SlotDefinitions) {
      const auto &Own = Functions[IndexOf.find(Entry)->second];
      if (Own.Read && Own.ThunkSlot != Slot)
        return false;
    }
    return true;
  };
  // How many bytes each result has by the code of the functions, and the
  // functions each one hands back the result of.
  std::vector<fast::ResultShape> Shapes(Count);
  fast::IndexLists HandsBack;
  std::vector<uint8_t> ResultBytes(Count, 0);

  // Of the functions a bounded view reads, those that return something
  // whoever calls them.
  std::vector<uint8_t> Returns(CalledFunctions ? Count : 0, 0);
  if (CalledFunctions) {
    // It cannot tell of any other that it returns nothing.
    std::vector<size_t> Here;
    for (size_t I = 0; I < Count; ++I)
      if (Summaries[I].Read)
        Here.push_back(I);
    // Marks those that hold until none does that is not marked, and says
    // whether it marked any.
    const auto Grow = [&](std::vector<uint8_t> &Marked, auto Holds) {
      bool Any = false;
      for (bool Changed = true; Changed;) {
        Changed = false;
        for (const size_t I : Here)
          if (!Marked[I] && Holds(I))
            Marked[I] = Changed = Any = true;
      }
      return Any;
    };
    std::vector<uint8_t> Never(Count, 1);
    for (const size_t I : Here)
      Never[I] = 0;
    const auto NeverOf = [&](va_t Target) {
      const size_t I = Defined(Target);
      return I == NoFunction || Never[I];
    };
    Grow(Never, [&](size_t I) {
      return NeverNothing(Entries[I], Summaries[I], NeverOf);
    });
    // Those that return something where one that others may call hands their
    // result on, and those that do without that.
    std::vector<uint8_t> Shared(Count, 0), HandedOn(Count, 1);
    for (const size_t I : Here) {
      Shared[I] = Prepared->exported(Entries[I]);
      HandedOn[I] = 0;
    }
    const auto ReturnsAs = [&](size_t I, bool Handed) {
      return Never[I] &&
             ReturnsAnyway(Entries[I], Summaries[I], Handed, [&](va_t Target) {
               const size_t Source = Defined(Target);
               return Source == NoFunction || !Summaries[Source].Read ||
                      (Shared[I] ? HandedOn : Returns)[Source];
             });
    };
    // Each of the two may add to the other.
    do
      Grow(HandedOn, [&](size_t I) { return ReturnsAs(I, /*Handed=*/true); });
    while (Grow(Returns,
                [&](size_t I) { return ReturnsAs(I, /*Handed=*/false); }));
    for (size_t I = 0; I < Count; ++I) {
      const Summary &S = Summaries[I];
      if (S.Read &&
          StatedResultOf(Entries[I], S) == StatedFunction::Result::Integer) {
        Shapes[I].Low = Facts.stated(Entries[I])->Stated->ResultBytes;
      } else if (S.Read && !StatesResultOf(Entries[I], S)) {
        Shapes[I] = S.Shape;
        for (const AddressList *From : {&S.ResultFrom, &S.ResultAgain})
          for (const va_t Target : *From)
            HandsBack.add(Defined(Target));
      }
      HandsBack.close();
    }
    ResultBytes =
        fast::settledResultBytes(Shapes, HandsBack, HandsBack.inverted(Count));
    const size_t Root = IndexOf.find(*Only)->second;
    const Summary &S = Summaries[Root];
    if (!S.Read || !S.MayReturn || !Returns[Root] ||
        !WidthKnown(*Only, S, ResultBytes[Root]) || !SlotsSettled(Summaries))
      return llvm::Error::success();
  }

  // Where nothing is known of the import and the image itself has a
  // function of its name, the slot is filled with that function unless
  // another image defines the name first: the two take the same
  // arguments either way, and nothing else is carried over.
  nameStubs(Entries, Summaries, Names, Facts);
  std::vector<size_t> SameName(Count, NoFunction);
  for (size_t I = 0; I < Count; ++I)
    if (const va_t Slot = Summaries[I].ThunkSlot;
        Slot != InvalidVA && !Facts.find(Slot, true)) {
      const std::string &Import = *Names.findImport(Slot);
      if (const std::optional<va_t> Own = NamedLike(Import)) {
        const auto J = IndexOf.find(*Own);
        if (J == IndexOf.end())
          return llvm::Error::success();
        if (Summaries[J->second].Read && Summaries[J->second].ThunkSlot != Slot)
          SameName[I] = J->second;
      }
    }
  // The stubs that stand for each function, found once, in the order the
  // passes below that tell them what it takes go through them: those that
  // only jump to it by its name, by entry, and the stubs of its own.
  std::vector<size_t> NamedStubFrom, OwnStubFrom, NamedStubs;
  std::vector<va_t> OwnStubs;
  if (llvm::any_of(SameName, [](size_t I) { return I != NoFunction; })) {
    NamedStubFrom.resize(Count + 1);
    for (size_t I : SameName)
      if (I != NoFunction)
        ++NamedStubFrom[I + 1];
    for (size_t I = 0; I < Count; ++I)
      NamedStubFrom[I + 1] += NamedStubFrom[I];
    NamedStubs.resize(NamedStubFrom.back());
    std::vector<size_t> Next(NamedStubFrom.begin(), NamedStubFrom.end() - 1);
    for (size_t T = 0; T < Count; ++T)
      if (SameName[T] != NoFunction)
        NamedStubs[Next[SameName[T]]++] = T;
  }
  if (!StubsOfOwn.empty()) {
    OwnStubFrom.resize(Count + 1);
    for (const auto &[Stub, Own] : StubsOfOwn)
      ++OwnStubFrom[Own + 1];
    for (size_t I = 0; I < Count; ++I)
      OwnStubFrom[I + 1] += OwnStubFrom[I];
    OwnStubs.resize(OwnStubFrom.back());
    std::vector<size_t> Next(OwnStubFrom.begin(), OwnStubFrom.end() - 1);
    for (const auto &[Stub, Own] : StubsOfOwn)
      OwnStubs[Next[Own]++] = Stub;
  }
  const auto NamedStubsOf = [&](size_t I) {
    if (NamedStubs.empty())
      return llvm::ArrayRef<size_t>();
    return llvm::ArrayRef<size_t>(NamedStubs)
        .slice(NamedStubFrom[I], NamedStubFrom[I + 1] - NamedStubFrom[I]);
  };
  const auto OwnStubsOf = [&](size_t I) {
    if (OwnStubs.empty())
      return llvm::ArrayRef<va_t>();
    return llvm::ArrayRef<va_t>(OwnStubs).slice(
        OwnStubFrom[I], OwnStubFrom[I + 1] - OwnStubFrom[I]);
  };
  std::optional<EntryReferences> Preliminary;
  std::vector<uint8_t> BeforeData;
  llvm::DenseSet<va_t> Discarded;
  if (CheckKernelCalls && llvm::any_of(Summaries, [](const Summary &S) {
        return S.InputOnlyForResult;
      })) {
    auto &Uses = Preliminary.emplace(Image, Count, IndexOf);
    std::vector<uint8_t> ReadBy(Count);
    const auto Keep = [&](size_t I) {
      if (I != NoFunction)
        ReadBy[I] = 1;
    };
    for (const Summary &S : Summaries) {
      Uses.record(S);
      for (const Summary::ResultRead &Read : S.ResultReads)
        Keep(Defined(Read.From));
      if (!S.Read)
        for (va_t Address : S.Callees)
          Keep(Defined(Address));
    }
    BeforeData = Uses.Held;
    Uses.readData(Image, Entries, Registers, [](va_t) { return false; });

    // Keep the input of a possible identity function if anyone reads,
    // forwards or could indirectly consume what it hands back. For the
    // remaining bodies x0 need not be passed just to return it unobserved.
    {
      for (size_t I = 0; I < Count; ++I)
        if (Summaries[I].InputOnlyForResult && !Facts.stated(Entries[I]) &&
            Uses.Called[I] && !ReadBy[I] && !Uses.Held[I] &&
            Entries[I] != Image.Entry)
          Discarded.insert(Entries[I]);
      if (!Discarded.empty()) {
        for (const auto &S : Summaries) {
          for (va_t Target : S.ResultFrom)
            Discarded.erase(Target);
          for (const auto &Pass : S.ResultPassed)
            if (!Pass.FromSlot)
              Discarded.erase(Pass.From);
        }
      }
    }
  }
  // What a function passes on to a callee it reads as passed if the callee
  // does: to a fixed point.
  if (Only && !CalledFunctions && !Prepared->HasOverrides &&
      *Only != Image.Entry && !Facts.stated(*Only)) {
    Summary &S = Summaries[IndexOf.find(*Only)->second];
    if (S.WarningExit) {
      Facts.VoidResults.insert(*Only);
      if (S.InputOnlyForResult)
        S.Arguments = {};
    }
  }
  std::vector<ArgumentShape> Shape(Count);
  // A function that saves its argument registers for a variable argument
  // list takes the cells it names; past them, what it is passed is what
  // each call sets, and no floating cell is passed on to it by position.
  std::vector<uint8_t> SavesAll(Count);
  // A function a prototype declares takes what it declares, whatever its
  // body reads or passes on.
  std::vector<uint8_t> Declared(Count);
  // What is stated of each function, unless its body reads an argument that
  // is not among what is stated: such a function is read from its code, as
  // one nothing is stated of.
  std::vector<const StatedFunction *> Prototype(Count);
  std::atomic<size_t> Contradicted{0};
  // A declaration also describes calls to a function whose first walk
  // failed. It supplies no evidence about the body or its register writes.
  const auto HasArguments = [&](size_t I) {
    return Summaries[I].Read || Declared[I];
  };
  // The integer positions counted only because ones after them are taken,
  // whose cells the function neither reads nor passes on itself: a floating
  // argument at such a position takes it.
  std::vector<uint8_t> Implied(Count);
  // Where each argument position has one register, a function that takes
  // words on the stack takes every position before them: the floating cell
  // at one where it takes that, and otherwise the integer cell, which it is
  // counted at only where it neither reads nor passes the cell on.
  const auto TakeStackPositions = [&](size_t I) {
    ArgumentShape &Of = Shape[I];
    if (!Registers.SharesArgumentPositions || !Registers.ListsStackArguments ||
        Of.Stack == 0 || SavesAll[I] || Declared[I])
      return;
    const unsigned Positions = Registers.IntegerArguments.size();
    for (unsigned K = Of.Integers; K < Positions && K < 8; ++K) {
      if (K < Of.Floats && !((Of.FloatSkipped >> K) & 1))
        Of.Skipped |= static_cast<uint8_t>(1u << K);
      else
        Implied[I] |= static_cast<uint8_t>(1u << K);
    }
    Of.Integers = std::max(Of.Integers, Positions);
  };
  // Count edges while the workers already have each summary in hand.
  // Filtering during resolution may leave a shorter list.
  std::atomic<size_t> WithArguments{0}, ForwardCount{0}, LaterCount{0};
  std::atomic<bool> WiderInputs{false};
  eachCallerRange(Count, [&](size_t Begin, size_t End) {
    size_t Local = 0, Forwards = 0, Later = 0, Against = 0;
    for (size_t I = Begin; I < End; ++I) {
      SavesAll[I] = Summaries[I].Variadic;
      Shape[I] = Summaries[I].Arguments;
      if (SavesAll[I])
        Shape[I] = ArgumentShape{Summaries[I].Named, 0,
                                 Summaries[I].Arguments.ResultAddress, 0,
                                 Summaries[I].Arguments.Stack};
      if (const CalleeFacts *Known = StatedOf(Entries[I], Summaries[I])) {
        Prototype[I] = Known->Stated;
        Shape[I] = Known->Arguments;
        // The call sites and the heading must agree before propagating
        // argument widths to their callers.
        if (unsigned Bits = Summaries[I].WiderInputs) {
          WiderInputs.store(true, std::memory_order_relaxed);
          for (; Bits; Bits &= Bits - 1) {
            const unsigned P = llvm::countr_zero(Bits);
            Shape[I].RegisterBytes[P] = Summaries[I].Parameters[P].bytes();
          }
        }
        SavesAll[I] = Known->Variadic;
        // Leave this shape open to the usual argument refinement. A caller
        // that consumes the old register forces the input back into the
        // function and every call to it, even through a forwarding chain.
        Declared[I] = !Summaries[I].InputOnlyForResult;
      } else {
        Against += Facts.stated(Entries[I]) != nullptr;
        if (const std::optional<ArgumentShape> Named =
                declaredArguments(Image, Registers, SpellingAtIndex(I))) {
          Shape[I] = *Named;
          SavesAll[I] = 0;
          Declared[I] = 1;
        } else if (Summaries[I].InputOnlyForResult &&
                   Discarded.contains(Entries[I])) {
          Shape[I] = {};
        }
      }
      if (Registers.SharesArgumentPositions && !SavesAll[I] && !Declared[I])
        Implied[I] = static_cast<uint8_t>(
            ((1u << std::min(Shape[I].Integers, 8u)) - 1) &
            ~unsigned(Shape[I].Skipped) & ~unsigned(Summaries[I].IntegerReads));
      TakeStackPositions(I);
      sharedArgumentPositions(Registers, Shape[I]);
      Local += HasArguments(I);
      if (!Declared[I]) {
        Forwards += Summaries[I].Forwards.size();
        if (!SavesAll[I])
          Later += Summaries[I].LaterPasses.size();
      }
    }
    Contradicted.fetch_add(Against, std::memory_order_relaxed);
    ForwardCount.fetch_add(Forwards, std::memory_order_relaxed);
    LaterCount.fetch_add(Later, std::memory_order_relaxed);
    WithArguments.fetch_add(Local, std::memory_order_relaxed);
  });
  // Only checked kernel forwarders share the same declaration object.
  // An explicit override of either address has its own identity.
  if (WiderInputs.load(std::memory_order_relaxed) && Image.AArch64LinuxKernel &&
      !Image.AArch64LinuxKernel->ScalarForwarders.empty()) {
    llvm::SmallDenseMap<const StatedFunction *, size_t, 8> Wider;
    for (size_t I = 0; I != Count; ++I)
      if (Prototype[I] && Summaries[I].WiderInputs)
        Wider.try_emplace(Prototype[I], I);
    for (size_t I = 0; I != Count; ++I)
      if (const auto It = Wider.find(Prototype[I]); It != Wider.end())
        Shape[I].RegisterBytes = Shape[It->second].RegisterBytes;
  }
  // Raises the words function I takes on the stack to the first \p Words
  // of those \p From takes, where it leaves for that function with them in
  // place: a word it takes itself is as wide as the wider of the two, and
  // one it only leaves in place as wide as \p From takes it.
  const auto RaiseStack = [&](size_t I, const ArgumentShape &From,
                              unsigned Words) {
    ArgumentShape &Of = Shape[I];
    const unsigned Word = Registers.stackWord();
    for (unsigned K = 0; K < Words; ++K) {
      unsigned Bytes = stackArgumentBytes(From, K, Word);
      if (K < Of.Stack)
        Bytes = std::max(Bytes, stackArgumentBytes(Of, K, Word));
      setStackArgumentBytes(Of, K, Bytes, Word);
    }
    Of.Stack = std::max<uint8_t>(Of.Stack, static_cast<uint8_t>(Words));
  };
  // Where each argument position has one register, a function that takes
  // an integer at a position takes no floating argument there.
  const auto TakesIntegerAt = [&](size_t I, unsigned P) {
    return Registers.SharesArgumentPositions && P < Shape[I].Integers &&
           !((Shape[I].Skipped >> P) & 1) && !((Implied[I] >> P) & 1);
  };
  // Counting integer arguments up to one at position \p To - 1 counts the
  // positions below it too: where the function takes the floating cell of
  // such a position the integer cell there is not passed, and otherwise it
  // is counted only.
  const auto RaiseIntegers = [&](size_t I, unsigned To,
                                 bool LastImplied = false) {
    ArgumentShape &Of = Shape[I];
    const unsigned Counted = LastImplied ? To : To - 1;
    if (Registers.SharesArgumentPositions)
      for (unsigned K = Of.Integers; K < Counted && K < 8; ++K) {
        if (K < Of.Floats && !((Of.FloatSkipped >> K) & 1))
          Of.Skipped |= static_cast<uint8_t>(1u << K);
        else
          Implied[I] |= static_cast<uint8_t>(1u << K);
      }
    // Where the registers are not filled in order, those between are not
    // passed.  One that is comes before the last, and was raised to first.
    if (Registers.TakesAnyArgumentRegister)
      for (unsigned K = Of.Integers; K + 1 < To && K < 8; ++K)
        Of.Skipped |= static_cast<uint8_t>(1u << K);
    Of.Integers = To;
  };
  // The floating cell at position \p P is one the function takes, unless an
  // integer it reads or passes on takes the position; one only counted
  // there is not passed then. True where that changes what it takes.
  const auto TakeFloat = [&](size_t I, unsigned P) {
    if (TakesIntegerAt(I, P))
      return false;
    ArgumentShape &Of = Shape[I];
    bool Grew = false;
    if (Registers.SharesArgumentPositions && P < Of.Integers &&
        !((Of.Skipped >> P) & 1)) {
      Of.Skipped |= static_cast<uint8_t>(1u << P);
      Implied[I] &= static_cast<uint8_t>(~(1u << P));
      Grew = true;
    }
    if ((Of.FloatSkipped >> P) & 1) {
      Of.FloatSkipped &= static_cast<uint8_t>(~(1u << P));
      Grew = true;
    }
    if (Of.Floats < P + 1) {
      Of.Floats = P + 1;
      Grew = true;
    }
    return Grew;
  };
  // What each forward's callee takes, found once: the facts and the
  // definitions it is looked up in do not change below, only Shape does.
  // A callee is a definition whose Shape is read as it stands, or one whose
  // facts are known; a callee nothing is known of is left out.
  // Facts and Shape have stable storage until propagation finishes.
  struct ResolvedForward {
    size_t Function;
    const ArgumentShape *Callee;
    uint16_t Positions;
    bool ResultAddress;
    // Only a callee in Shape can change or have provisional positions.
    bool ReadsShape;
  };
  std::vector<ResolvedForward> Forwards;
  const auto ResolveForwards = [&] {
    Forwards.reserve(ForwardCount.load(std::memory_order_relaxed));
    for (size_t I = 0; I < Count; ++I)
      for (const Summary::Forward &F : Summaries[I].Forwards) {
        const ArgumentShape *Callee = nullptr;
        bool ReadsShape = false;
        const CalleeFacts *Known = Facts.find(F.Target, F.ThroughSlot);
        if (Known)
          Callee = &Known->Arguments;
        // Of a function something is stated of, its shape says whether its
        // code bears that out.
        if (!F.ThroughSlot && (!Known || Known->Stated)) {
          const size_t Index = Defined(F.Target);
          if (Index != NoFunction && HasArguments(Index)) {
            Callee = &Shape[Index];
            ReadsShape = true;
          }
        }
        if (Callee && !Declared[I])
          Forwards.push_back(
              {I, Callee, F.Positions, F.ResultAddress, ReadsShape});
      }
  };
  const unsigned Integers = Registers.IntegerArguments.size();
  const auto Positions = [](unsigned Count, uint8_t Skipped) {
    return ((1u << std::min(Count, 8u)) - 1) & ~unsigned(Skipped);
  };
  const auto Takes = [&](const ArgumentShape &Of, unsigned Position) {
    if (Position >= Summary::LaterPass::StackWord) {
      const unsigned K = Position - Summary::LaterPass::StackWord;
      return K < Of.Stack && !stackWordSkipped(Of, K);
    }
    if (Position < Integers)
      return Position < Of.Integers && !((Of.Skipped >> Position) & 1);
    const unsigned P = Position - Integers;
    return P < Of.Floats && !((floatingSkips(Registers, Of) >> P) & 1);
  };
  // What the callee of each later pass takes, found once as the forwards'
  // are: whether it takes the position whatever its shape, or does as the
  // shape of the function the pass reaches says.
  struct ResolvedLater {
    size_t Function;
    // Shape has stable storage. A null pointer denotes a pass that
    // always reads the value. Never-read imports have no edge.
    const ArgumentShape *Callee;
    uint32_t From;
    uint8_t Position;
  };
  std::vector<ResolvedLater> Laters;
  // Those of what only some path to a call set for the function called, and
  // what is left in its registers for one whose calls list what they show.
  std::vector<ResolvedLater> SomeLaters;
  // A call lists what it shows where the function called is left out, takes a
  // variable list or is the stub of an import nothing is known of, as the
  // facts below have it.
  const auto ListsWhatIsShown = [&](va_t Target) {
    const size_t I = Defined(Target);
    if (I == NoFunction || !HasArguments(I))
      return true;
    const va_t Slot = Summaries[I].ThunkSlot;
    if (Prototype[I] || Slot == InvalidVA)
      return SavesAll[I] != 0;
    if (SameName[I] != NoFunction)
      return SavesAll[SameName[I]] != 0;
    return !Facts.find(Slot, true);
  };
  const auto ResolveLater = [&] {
    Laters.reserve(LaterCount.load(std::memory_order_relaxed));
    for (size_t I = 0; I < Count; ++I) {
      if (SavesAll[I] || Declared[I])
        continue;
      for (const Summary::Forward &F : Summaries[I].Forwards)
        if (F.Shown && ListsWhatIsShown(F.Target))
          SomeLaters.push_back({I, nullptr, F.Shown, 0});
      for (const Summary::LaterPass &L : Summaries[I].LaterPasses) {
        const ArgumentShape *Target = nullptr;
        const size_t Callee = Defined(L.Target);
        // Whether the function called is known to take the position.
        bool Known = false;
        if (Callee != NoFunction && HasArguments(Callee)) {
          if (Summaries[Callee].ThunkSlot == InvalidVA) {
            if (!SavesAll[Callee] || L.BySome)
              Target = &Shape[Callee];
          } else if (SameName[Callee] != NoFunction) {
            if (!SavesAll[SameName[Callee]] || L.BySome)
              Target = &Shape[Callee];
          } else {
            const CalleeFacts *Import =
                Facts.find(Summaries[Callee].ThunkSlot, true);
            Known = Import && Import->ArgumentsKnown &&
                    Takes(Import->Arguments, L.Position);
            if (Import && Import->ArgumentsKnown && !Import->Variadic && !Known)
              continue;
          }
        }
        if (!L.BySome)
          Laters.push_back({I, Target, L.From, L.Position});
        else if (Target || Known)
          SomeLaters.push_back({I, Target, L.From, L.Position});
      }
    }
  };
  // Stack words and named stubs propagate in the original entry order.
  // The eligible edges and their destinations stay fixed across rounds.
  struct StackEdge {
    size_t From;
    size_t To;
    uint32_t Passed;
  };
  std::vector<StackEdge> StackEdges;
  std::vector<size_t> NamedAliases;
  const auto ResolveTails = [&] {
    for (size_t I = 0; I < Count; ++I) {
      if (Declared[I])
        continue;
      if (SameName[I] != NoFunction)
        NamedAliases.push_back(I);
      if (Registers.ListsStackArguments)
        for (va_t Tail : Summaries[I].Tails)
          if (const auto Index = IndexOf.find(Tail); Index != IndexOf.end())
            StackEdges.push_back(
                {I, Index->second, Summaries[I].StackPassedOn});
    }
  };
  const auto Bounds = [&] {
    collectResultBounds(Summaries, Entries, IndexOf, Facts.ResultBounds);
  };
  // A bounded reading also records each facts lookup in one dependency set.
  buildFastIndexes(
      Facts.Dependencies ? 0 : Count,
      {ResolveForwards, ResolveWrites, ResolveLater, Bounds, ResolveTails});
  // At shared register positions a real integer read permanently wins
  // over a float. A float wins over an implied integer until such a read.
  // Either way, applying the same evidence again cannot change the caller.
  // Named stubs can replace both skip masks, so keep replaying their edges.
  const bool RetireApplied =
      Registers.SharesArgumentPositions && NamedAliases.empty();
  // A jump passes the words the callee takes on the stack as far as
  // the caller leaves them in place.
  const auto PassStack = [&](const StackEdge &Edge) {
    const auto &[I, Target, Passed] = Edge;
    // A word the caller already takes remains an argument.
    const ArgumentShape &To = Shape[Target];
    const uint32_t Takes =
        stackWordsTaken(Shape[I]) | (Passed & stackWordsTaken(To));
    const unsigned Reach = std::max<unsigned>(
        Shape[I].Stack, static_cast<unsigned>(32 - llvm::countl_zero(Takes)));
    const uint32_t Skipped =
        Registers.LeavesOutUntakenStackWords ? lowWords(Reach) & ~Takes : 0;
    if (Shape[I].Stack < Reach || Shape[I].StackSkipped != Skipped) {
      RaiseStack(I, To, Reach);
      Shape[I].StackSkipped = Skipped;
      TakeStackPositions(I);
      return true;
    }
    return false;
  };
  const auto PassAlias = [&](size_t I) {
    const ArgumentShape &Own = Shape[SameName[I]];
    // The stub takes what the definition takes, its words as well.
    const uint32_t Skipped =
        lowWords(std::max(Shape[I].Stack, Own.Stack)) &
        ~(stackWordsTaken(Shape[I]) | stackWordsTaken(Own));
    if (Shape[I].Integers < Own.Integers || Shape[I].Floats < Own.Floats ||
        Shape[I].ResultAddress < Own.ResultAddress ||
        Shape[I].Stack < Own.Stack || Shape[I].StackSkipped != Skipped) {
      RaiseStack(I, Own, Own.Stack);
      Shape[I].StackSkipped = Skipped;
      // The stub only jumps there: what the definition leaves out it
      // leaves out.
      Shape[I].Skipped = Own.Skipped;
      Shape[I].FloatSkipped = Own.FloatSkipped;
      Shape[I].Integers = std::max(Shape[I].Integers, Own.Integers);
      Shape[I].Floats = std::max(Shape[I].Floats, Own.Floats);
      Shape[I].ResultAddress |= Own.ResultAddress;
      return true;
    }
    return false;
  };
  const auto PassRegisters = [&](ResolvedForward &F) {
    bool Changed = false;
    const size_t I = F.Function;
    const ArgumentShape &Callee = *F.Callee;
    // A self-edge must see the positions from before any updates.
    const unsigned Taken =
        Positions(Callee.Integers, Callee.Skipped) |
        (Positions(Callee.Floats, floatingSkips(Registers, Callee)) << 8);
    const unsigned Ready = F.Positions & Taken;
    if (F.ResultAddress && Callee.ResultAddress && !Shape[I].ResultAddress) {
      Shape[I].ResultAddress = true;
      Changed = true;
    }
    // The cells past the named ones are the variable arguments.
    if (!Ready || SavesAll[I])
      return Changed;
    // A position counted only to reach a later argument remains
    // provisional in the caller. Keep the edge until the callee actually
    // reads the integer cell or takes its floating counterpart.
    const unsigned CountedOnly =
        F.ReadsShape && Registers.SharesArgumentPositions
            ? Implied[F.Callee - Shape.data()]
            : 0;
    if (RetireApplied)
      F.Positions &= ~(Ready & ~CountedOnly);
    // A cell the callee reads and the function passes on as it was
    // passed is one the function takes, also where its own reads
    // left it out as padding.
    for (unsigned Left = Ready & UINT8_MAX; Left; Left &= Left - 1) {
      const unsigned P = llvm::countr_zero(Left);
      const bool LastImplied = (CountedOnly >> P) & 1;
      if (Shape[I].Integers < P + 1) {
        RaiseIntegers(I, P + 1, LastImplied);
        Changed = true;
      }
      if (LastImplied)
        continue;
      // Confirming a position can affect an earlier caller even when
      // neither the argument count nor the skip mask changes.
      Changed |= ((Implied[I] >> P) & 1) != 0;
      Implied[I] &= static_cast<uint8_t>(~(1u << P));
      if ((Shape[I].Skipped >> P) & 1) {
        Shape[I].Skipped &= static_cast<uint8_t>(~(1u << P));
        Changed = true;
      }
    }
    for (unsigned Left = Ready >> 8; Left; Left &= Left - 1)
      Changed |= TakeFloat(I, llvm::countr_zero(Left));
    return Changed;
  };
  // What it passes a function whose facts came later, made from what it
  // was passed, it reads where that function takes the argument.
  const auto PassLater = [&](const ResolvedLater &L) {
    bool Changed = false;
    const size_t I = L.Function;
    ArgumentShape &Own = Shape[I];
    for (unsigned Left = L.From & UINT8_MAX; Left; Left &= Left - 1) {
      const unsigned P = llvm::countr_zero(Left);
      if (Own.Integers < P + 1) {
        RaiseIntegers(I, P + 1);
        Changed = true;
      }
      Changed |= ((Implied[I] >> P) & 1) != 0;
      Implied[I] &= static_cast<uint8_t>(~(1u << P));
      if ((Own.Skipped >> P) & 1) {
        Own.Skipped &= static_cast<uint8_t>(~(1u << P));
        Changed = true;
      }
    }
    for (unsigned Left = (L.From >> 8) & UINT8_MAX; Left; Left &= Left - 1)
      Changed |= TakeFloat(I, llvm::countr_zero(Left));
    if (((L.From >> 16) & 1) && !Own.ResultAddress) {
      Own.ResultAddress = true;
      Changed = true;
    }
    return Changed;
  };
  const auto Share = [&](ArgumentShape &Of) {
    const uint8_t Before = Of.FloatSkipped;
    sharedArgumentPositions(Registers, Of);
    return Of.FloatSkipped != Before;
  };
  const auto PassOn = [&] {
    for (unsigned Round = 0; Round < fast::limits::kDenseCallRounds; ++Round) {
      bool Changed = false;
      for (const auto &Edge : StackEdges)
        Changed |= PassStack(Edge);
      for (size_t I : NamedAliases)
        Changed |= PassAlias(I);
      for (ResolvedForward &F : Forwards)
        Changed |= PassRegisters(F);
      size_t UnresolvedPassCount = 0;
      for (const ResolvedLater &L : Laters) {
        if (L.Callee && !Takes(*L.Callee, L.Position)) {
          if (RetireApplied)
            Laters[UnresolvedPassCount++] = L;
          continue;
        }
        Changed |= PassLater(L);
      }
      if (RetireApplied)
        Laters.resize(UnresolvedPassCount);
      if (Registers.SharesArgumentPositions)
        for (ArgumentShape &Of : Shape)
          Changed |= Share(Of);
      if (!Changed)
        return;
    }

    // Keep exactly the order above on long chains. Each step reads and
    // updates its caller. The other input, if any, is a callee whose shape
    // can still change. A declaration outside Shape is already settled.
    fast::IndexLists Inputs;
    const auto Step = [&](size_t I, size_t Target = fast::IndexLists::None) {
      Inputs.add(I);
      if (Target != fast::IndexLists::None && Target != I)
        Inputs.add(Target);
      Inputs.close();
    };
    for (const auto &Edge : StackEdges)
      Step(Edge.From, Edge.To);
    const size_t AliasesAt = Inputs.size();
    for (size_t I : NamedAliases)
      Step(I, SameName[I]);
    const size_t ForwardsAt = Inputs.size();
    for (const auto &F : Forwards)
      Step(F.Function,
           F.ReadsShape ? F.Callee - Shape.data() : fast::IndexLists::None);
    const size_t LaterAt = Inputs.size();
    for (const auto &L : Laters)
      Step(L.Function,
           L.Callee ? L.Callee - Shape.data() : fast::IndexLists::None);
    const size_t SharedAt = Inputs.size();
    if (Registers.SharesArgumentPositions)
      for (size_t I = 0; I < Count; ++I)
        Step(I);
    fast::propagateChanges(Count, Inputs, [&](size_t K) {
      const size_t I = Inputs[K].front();
      bool Changed = false;
      if (K < AliasesAt)
        Changed = PassStack(StackEdges[K]);
      else if (K < ForwardsAt)
        Changed = PassAlias(I);
      else if (K < LaterAt)
        Changed = PassRegisters(Forwards[K - ForwardsAt]);
      else if (K < SharedAt) {
        ResolvedLater &L = Laters[K - LaterAt];
        if (!L.Callee || Takes(*L.Callee, L.Position)) {
          Changed = PassLater(L);
          // Step numbers stay fixed during the walk.
          if (RetireApplied)
            L.From = 0;
        }
      } else
        Changed = Share(Shape[I]);
      return Changed ? I : fast::IndexLists::None;
    });
    if (RetireApplied)
      std::erase_if(Laters, [](const ResolvedLater &L) { return !L.From; });
  };
  PassOn();
  // A text lists all that the functions it calls take, and so reads what
  // only some path to a call set for one, or what a call before it left
  // alone by chance. That says what the text takes, which its callers are
  // told before any is written; it is too little to go by where the program
  // is asked what it does with its results.
  std::vector<std::pair<size_t, ArgumentShape>> TextTakes;
  if (!SomeLaters.empty()) {
    std::vector<ArgumentShape> Certain = Shape;
    // A position taken by its floating register stays so, as
    // refineArguments() has it, and no caller is asked for the integer one.
    if (Registers.SharesArgumentPositions) {
      for (ResolvedForward &F : Forwards)
        F.Positions &= ~floatingPositions(Registers, Certain[F.Function]);
      for (std::vector<ResolvedLater> *Passes : {&Laters, &SomeLaters})
        for (ResolvedLater &L : *Passes)
          L.From &= ~floatingPositions(Registers, Certain[L.Function]);
    }
    Laters.insert(Laters.end(), SomeLaters.begin(), SomeLaters.end());
    PassOn();
    for (size_t I = 0; I < Count; ++I)
      if (ArgumentShape Told = Certain[I];
          Summaries[I].Read && !SavesAll[I] && !Declared[I] &&
          Summaries[I].ThunkSlot == InvalidVA &&
          refineArguments(Registers, Told, Shape[I]))
        TextTakes.push_back({I, Told});
    std::copy(Certain.begin(), Certain.end(), Shape.begin());
  }
  // Drop the propagation edges before adding to the maps they refer to.
  std::vector<ResolvedForward>().swap(Forwards);
  std::vector<ResolvedLater>().swap(Laters);
  std::vector<ResolvedLater>().swap(SomeLaters);
  std::vector<StackEdge>().swap(StackEdges);
  std::vector<size_t>().swap(NamedAliases);
  Facts.Functions.reserve(Facts.Functions.size() + WithArguments);
  for (size_t I = 0; I < Count; ++I)
    if (HasArguments(I)) {
      // What was stated is read before the facts below take its place.
      ParameterFacts Widths{};
      if (Prototype[I])
        Widths = Facts.stated(Entries[I])->Parameters;
      const auto [At, Later] = Facts.Functions.try_emplace(Entries[I]);
      CalleeFacts &Known = At->second;
      Known.CameLater = Later;
      if (Prototype[I] || Known.Stated)
        Known.Parameters = Widths;
      Known.Stated = Prototype[I];
      if (Prototype[I] || Summaries[I].ThunkSlot == InvalidVA) {
        Known.Arguments = Shape[I];
        Known.ResultAddressKnown = Summaries[I].Read || Prototype[I];
        Known.Variadic = SavesAll[I];
        Known.Declared = Declared[I];
      } else if (SameName[I] != NoFunction) {
        Known.Arguments = Shape[I];
        Known.ResultAddressKnown = true;
        Known.Variadic = SavesAll[SameName[I]];
        CalleeFacts &Slot = Facts.editSlot(Summaries[I].ThunkSlot);
        Slot.Arguments = Known.Arguments;
        Slot.ResultAddressKnown = true;
        Slot.Variadic = Known.Variadic;
      } else if (!Facts.find(Summaries[I].ThunkSlot, true)) {
        // A stub of an import nothing is known of: what a call of it
        // passes is read from the call.
        Known.ArgumentsKnown = false;
      }
      Known.WritesKnown = Summaries[I].Read;
      Known.Writes = Writes[I];
    }
  for (const auto &[Stub, Own] : StubsOfOwn)
    if (HasArguments(Own)) {
      CalleeFacts &Known = Facts.Functions[Stub];
      Known.CameLater = true;
      Known.Arguments = Shape[Own];
      Known.ResultAddressKnown = Summaries[Own].Read || Prototype[Own];
      Known.Variadic = SavesAll[Own];
    }

  // What each function does with the integer argument registers it takes:
  // what its own body does with one, and what each destination does with
  // one the function passes on to it whole, to a fixed point. The low bytes
  // read only widen and the ways memory is reached, with what lies there,
  // only add up, so this ends; a register only passed around a cycle is
  // read by nothing.
  {
    // By function and position: the low bytes read, zero while nothing
    // reads the register and Whole for all of it; the uses seen; and what
    // lies where it points.
    constexpr uint8_t Whole = 8;
    struct Seen {
      std::array<uint8_t, kParameterFacts> Low, Uses;
      std::array<ElementFact, kParameterFacts> At;
      std::array<RecordName, kParameterFacts> Record;
    };
    std::vector<Seen> Of(Count);
    // The bytes a prototype gives the argument at position P.
    const auto StatedLow = [&](size_t I, unsigned P) {
      const uint8_t Bytes = Shape[I].RegisterBytes[P];
      return Bytes && Bytes < Whole ? Bytes : Whole;
    };
    struct Edge {
      uint32_t From, To;
      uint8_t FromPosition, ToPosition;
      bool Certain;
    };
    std::vector<Edge> Edges;
    // The slot of a stub that stands for a function of the image by its
    // name is that function.
    llvm::DenseMap<va_t, size_t> NamedSlots;
    for (size_t I = 0; I < Count; ++I)
      if (Summaries[I].ThunkSlot != InvalidVA && SameName[I] != NoFunction)
        NamedSlots.try_emplace(Summaries[I].ThunkSlot, SameName[I]);
    for (size_t I = 0; I < Count; ++I) {
      const Summary &S = Summaries[I];
      // A declared pointer still arrives as one when the body never
      // dereferences it. Seed the uses before forwarding them to callers,
      // so settling the widths cannot erase that part of the prototype.
      const CalleeFacts *Told =
          Prototype[I] ? Facts.stated(Entries[I]) : nullptr;
      for (unsigned P = 0; P < kParameterFacts; ++P) {
        const unsigned Bytes = S.Parameters[P].bytes();
        Of[I].Low[P] = Prototype[I]
                           ? StatedLow(I, P)
                           : static_cast<uint8_t>(((S.OnlyPassed >> P) & 1) ? 0
                                                  : Bytes ? Bytes
                                                          : Whole);
        Of[I].Uses[P] = S.Parameters[P].Uses;
        Of[I].At[P] = S.Parameters[P].At;
        Of[I].Record[P] = S.Parameters[P].Record;
        if (Told)
          Of[I].Uses[P] |= Told->Parameters[P].Uses & ParameterFact::IsPointer;
      }
      for (const ParameterPass &Pass : S.Passes) {
        const auto Reads = [&](unsigned Bytes, unsigned Uses,
                               const ElementFact &At = {},
                               RecordName Record = RecordName::None) {
          uint8_t &Low = Of[I].Low[Pass.From];
          if (!Prototype[I])
            Low = std::max<uint8_t>(
                Low, static_cast<uint8_t>(Bytes ? Bytes : Whole));
          Of[I].Record[Pass.From] = joined(Of[I].Record[Pass.From], Record);
          if (!Pass.Certain)
            return;
          Of[I].Uses[Pass.From] |= static_cast<uint8_t>(Uses);
          Of[I].At[Pass.From].add(At, Registers.AddressBytes);
        };
        size_t Callee = NoFunction;
        if (!Pass.ThroughSlot)
          Callee = Defined(Pass.Target);
        else if (const auto Named = NamedSlots.find(Pass.Target);
                 Named != NamedSlots.end())
          Callee = Named->second;
        if (Callee != NoFunction && HasArguments(Callee)) {
          // One that takes no argument there reads nothing of it, unless
          // it takes whatever follows the arguments it names.
          if (!Takes(Shape[Callee], Pass.To)) {
            if (SavesAll[Callee])
              Reads(Whole, 0);
          } else if (SavesAll[Callee]) {
            Reads(Whole, 0);
          } else if (Declared[Callee] && !Prototype[Callee]) {
            // A prototype says how wide, and nothing else.
            Reads(Pass.To < Shape[Callee].RegisterBytes.size()
                      ? Shape[Callee].RegisterBytes[Pass.To]
                      : 0,
                  0);
          } else {
            Edges.push_back({static_cast<uint32_t>(I),
                             static_cast<uint32_t>(Callee), Pass.From, Pass.To,
                             Pass.Certain});
          }
        } else if (const CalleeFacts *Known =
                       Callee == NoFunction
                           ? Facts.find(Pass.Target, Pass.ThroughSlot)
                           : nullptr;
                   Known && Known->ArgumentsKnown) {
          // A routine of the library, by its declaration.
          if (Takes(Known->Arguments, Pass.To))
            Reads(Known->Parameters[Pass.To].bytes(),
                  Known->Parameters[Pass.To].Uses,
                  Known->Parameters[Pass.To].At,
                  Known->Parameters[Pass.To].Record);
          else if (Known->Variadic)
            Reads(Whole, 0);
        } else {
          Reads(Whole, 0);
        }
      }
    }
    const auto Update = [&](const Edge &E) {
      bool Changed = false;
      uint8_t &Low = Of[E.From].Low[E.FromPosition];
      if (const uint8_t Read = Of[E.To].Low[E.ToPosition];
          Read > Low && !Prototype[E.From]) {
        Low = Read;
        Changed = true;
      }
      RecordName &Record = Of[E.From].Record[E.FromPosition];
      if (const RecordName Both = joined(Record, Of[E.To].Record[E.ToPosition]);
          Both != Record) {
        Record = Both;
        Changed = true;
      }
      if (!E.Certain)
        return Changed;
      uint8_t &Uses = Of[E.From].Uses[E.FromPosition];
      if (const uint8_t Read = Of[E.To].Uses[E.ToPosition]; Read & ~Uses) {
        Uses |= Read;
        Changed = true;
      }
      ElementFact &At = Of[E.From].At[E.FromPosition];
      const ElementFact Was = At;
      At.add(Of[E.To].At[E.ToPosition], Registers.AddressBytes);
      return Changed || !(At == Was);
    };
    const auto Settle = [&] {
      for (unsigned Round = 0; Round < fast::limits::kDenseCallRounds;
           ++Round) {
        bool Changed = false;
        for (const Edge &E : Edges)
          Changed |= Update(E);
        if (!Changed)
          return;
      }
      fast::IndexLists Inputs;
      Inputs.reserve(Edges.size());
      for (const Edge &E : Edges) {
        Inputs.add(E.To);
        Inputs.close();
      }
      fast::propagateChanges(Count, Inputs, [&](size_t K) {
        return Update(Edges[K]) ? Edges[K].From : fast::IndexLists::None;
      });
    };
    Settle();
    const auto Settled = [&](size_t I) {
      ParameterFacts Told{};
      for (unsigned P = 0; P < kParameterFacts; ++P)
        Told[P] = ParameterFact(Of[I].Low[P] == Whole ? 0 : Of[I].Low[P],
                                Of[I].Uses[P], Of[I].At[P], Of[I].Record[P]);
      return Told;
    };
    // A prototype's widths are told with it, a function that was not read
    // says nothing, and what one that takes whatever follows its named
    // arguments does with a register is not told: the text pass does not
    // check it again. The declaration supplies widths and pointer types,
    // and the body supplies observed uses.
    const auto Tells = [&](size_t I) {
      return Summaries[I].Read && !SavesAll[I] &&
             (!Declared[I] || Prototype[I]);
    };
    for (size_t I = 0; I < Count; ++I)
      if (Tells(I))
        Facts.Functions[Entries[I]].Parameters = Settled(I);
    for (const auto &[Slot, Own] : NamedSlots)
      if (Tells(Own))
        Facts.editSlot(Slot).Parameters = Settled(Own);
    for (const auto &[Stub, Own] : StubsOfOwn)
      if (Tells(Own))
        Facts.Functions[Stub].Parameters = Settled(Own);
  }

  // The result a function is stated to have, which no evidence of its
  // callers changes but one that reads a result it is said not to have.
  const auto ResultOf = [&](size_t I) {
    return Prototype[I] ? Prototype[I]->Returns
                        : StatedFunction::Result::Unknown;
  };
  const auto StatesResult = [&](size_t I) {
    return ResultOf(I) != StatedFunction::Result::Unknown;
  };

  // Retain inputs needed only for a second result when the callee
  // sets it on every returning path and a caller observes it.
  if (TrackSecond) {
    // System V x86-64 returns two integer fields in RAX and RDX. A
    // uint128_t carries their bits without guessing the record type. The
    // Go register convention can also pass an argument in RAX.
    const bool JoinWideResults = Image.Arch == Arch::X64 &&
                                 Registers.DedicatedIntegerResult &&
                                 (Registers.Convention == BinaryFormat::ELF ||
                                  Registers.Convention == BinaryFormat::MachO);
    llvm::DenseSet<va_t> Read, SlotRead;
    for (size_t I = 0; I < Count; ++I) {
      const PairSummary &S = High[I];
      Read.insert(S.HighReads.begin(), S.HighReads.end());
      SlotRead.insert(S.SlotHighReads.begin(), S.SlotHighReads.end());
      // A second result passed on is read where the callee takes the
      // argument it is passed as: its count is known now.
      for (const Summary::PassedHigh &P : S.HighPassed) {
        const CalleeFacts *Callee = Facts.find(P.To, P.ToSlot);
        if (!Callee || !Callee->ArgumentsKnown)
          continue;
        const ArgumentShape &Takes = Callee->Arguments;
        const unsigned Integers = Registers.IntegerArguments.size();
        const bool Taken =
            P.Stack ? P.Position < Takes.Stack
            : P.Position < Integers
                ? P.Position < Takes.Integers &&
                      !((Takes.Skipped >> P.Position) & 1)
                : P.Position - Integers < Takes.Floats &&
                      !((Takes.FloatSkipped >> (P.Position - Integers)) & 1);
        if (Taken)
          (P.FromSlot ? SlotRead : Read).insert(P.From);
      }
    }
    // An import: a compiler runtime routine the catalog lists as returning
    // a double word, or one whose callers read its second result where the
    // catalog does not say it returns a pointer or nothing.
    const auto DoubleWord = [&](llvm::StringRef Name) {
      return libc::returnsDoubleWord(
          std::string_view(Name.data(), Name.size()),
          Registers.cellBytes(Registers.IntegerResult));
    };
    const auto ImportPair = [&](llvm::StringRef Name, bool ReadByCallers) {
      if (DoubleWord(Name))
        return true;
      // Reading RDX alone cannot establish a 16-byte return from an
      // unknown import. Require the definition or a stated double word.
      if (!ReadByCallers || JoinWideResults)
        return false;
      const std::optional<libc::LibCResult> Kind =
          libc::libcResult(std::string_view(Name.data(), Name.size()), Variant);
      return !Kind || *Kind == libc::LibCResult::Value;
    };
    // A slot the image's own function of the import's name fills returns
    // as that function does.
    // The callers of a function that only jumps through an import's slot
    // call the import.
    llvm::DenseMap<va_t, size_t> SlotOwner;
    for (size_t I = 0; I < Count; ++I)
      if (const va_t Slot = Summaries[I].ThunkSlot; Slot != InvalidVA) {
        if (SameName[I] != NoFunction)
          SlotOwner.try_emplace(Slot, SameName[I]);
        if (Read.count(Entries[I]))
          SlotRead.insert(Slot);
      }
    // Additional thunks were named only for entries in IndexOf.
    // Their results are determined below as functions of this image.
    const auto ConsiderImport = [&](va_t Address, llvm::StringRef Name) {
      if (IndexOf.count(Address) || SlotOwner.count(Address))
        return;
      if (std::binary_search(Names.Bound.ImportStubs.begin(),
                             Names.Bound.ImportStubs.end(), Address)) {
        if (!IndexedDefinition(Address) &&
            ImportPair(Name, Read.count(Address)))
          Facts.PairResults.insert(Address);
      } else if (ImportPair(Name, SlotRead.count(Address))) {
        Facts.SlotPairResults.insert(Address);
      }
    };
    const auto &Imports = Names.Bound.Imports;
    if (LocalIndex ||
        (!JoinWideResults && Read.size() + SlotRead.size() >= Imports.size())) {
      for (const auto &[Address, Name] : Imports)
        ConsiderImport(Address, Name);
    } else {
      // A reusable reader need only revisit declared pairs and the
      // addresses observed this time. Both sets can contain an address.
      const auto Visit = [&](va_t Address) {
        if (const auto I = Imports.find(Address); I != Imports.end())
          ConsiderImport(Address, I->second);
      };
      for (va_t Address : Prepared->doubleWordImports(Names.Bound, DoubleWord))
        Visit(Address);
      if (!JoinWideResults) {
        for (va_t Address : Read)
          Visit(Address);
        for (va_t Address : SlotRead)
          Visit(Address);
      }
    }
    // The image's functions: one whose second result a caller reads, or
    // whose value of two registers such a function returns by calling or
    // jumping to it, returns one where each way it leaves sets the cell,
    // and what it calls or jumps to there returns one too. A stub of an
    // import the image defines returns as the definition does.
    const unsigned SecondAt =
        llvm::find(Registers.IntegerArguments, Registers.IntegerResultHigh) -
        Registers.IntegerArguments.begin();
    const auto TakesSecond = [&](va_t Target) {
      const CalleeFacts *Callee = Facts.find(Target, false);
      if (!Callee || !Callee->ArgumentsKnown || Callee->Variadic)
        return SecondAt < Registers.IntegerArguments.size();
      return SecondAt < Callee->Arguments.Integers &&
             !((Callee->Arguments.Skipped >> SecondAt) & 1);
    };
    const auto Owner = [&](va_t Slot) {
      const auto Own = SlotOwner.find(Slot);
      return Own == SlotOwner.end() ? NoFunction : Own->second;
    };
    // Number only the candidate pairs that a reader can reach. Check each
    // definition once, including a failed one reached by several wrappers.
    llvm::SmallDenseMap<size_t, size_t, 8> Indexed;
    std::vector<size_t> Candidates;
    const auto Candidate = [&](size_t I) {
      if (I == NoFunction)
        return fast::IndexLists::None;
      const auto [It, Added] = Indexed.try_emplace(I, fast::IndexLists::None);
      if (Added && Summaries[I].Read && High[I].HighSet && !StatesResult(I) &&
          (!JoinWideResults ||
           (!Summaries[I].ResultUnset && !Summaries[I].ResultFloats)) &&
          llvm::none_of(High[I].HighPast, TakesSecond)) {
        It->second = Candidates.size();
        Candidates.push_back(I);
      }
      return It->second;
    };
    for (va_t Address : Read)
      Candidate(Defined(Address));
    for (va_t Slot : SlotRead)
      Candidate(Owner(Slot));
    // A stub of a known double-word import returns its pair even when no
    // caller of this image reads it.
    for (size_t I = 0; I < Count; ++I)
      if (const va_t Slot = Summaries[I].ThunkSlot;
          Slot != InvalidVA && Facts.SlotPairResults.contains(Slot))
        Candidate(I);

    const size_t Observed = Candidates.size();
    fast::IndexLists Sources;
    const auto Source = [&](va_t Target, bool ThroughSlot) {
      const size_t Own = ThroughSlot ? Owner(Target) : Defined(Target);
      if (Own != NoFunction)
        Sources.add(Candidate(Own));
      else if (!(ThroughSlot ? Facts.SlotPairResults : Facts.PairResults)
                    .contains(Target))
        Sources.add(fast::IndexLists::None);
    };
    for (size_t K = 0; K < Candidates.size(); ++K) {
      const PairSummary &S = High[Candidates[K]];
      for (va_t Target : S.HighFrom)
        Source(Target, false);
      for (va_t Slot : S.SlotHighFrom)
        Source(Slot, true);
      Sources.close();
    }
    const auto Kept = fast::observedPairResults(Sources, Observed);
    std::vector<uint8_t> Pair(Count, 0);
    for (size_t K = 0; K < Candidates.size(); ++K)
      Pair[Candidates[K]] = Kept[K];
    for (size_t I = 0; I < Count; ++I)
      if (Pair[I]) {
        Facts.PairResults.insert(Entries[I]);
        // A call directly through the slot need not visit its named stub.
        // The stub still hands back the same pair as the definition.
        if (JoinWideResults)
          for (size_t T : NamedStubsOf(I))
            if (!StatesResult(T))
              Facts.PairResults.insert(Entries[T]);
      }
    for (const auto &[Stub, Own] : StubsOfOwn)
      if (Pair[Own])
        Facts.PairResults.insert(Stub);
    for (const auto &[Slot, Own] : SlotOwner)
      if (Pair[Own])
        Facts.SlotPairResults.insert(Slot);
    Facts.JoinPairs =
        (Registers.returnsPairs() || JoinWideResults) &&
        (!Facts.PairResults.empty() || !Facts.SlotPairResults.empty());
    // A function can use an argument only for its second result. Tell
    // its callers about those inputs before writing their listings.
    for (size_t I = 0; I < Count; ++I) {
      if (!Pair[I] || SavesAll[I] || Declared[I] || !High[I].HighArguments)
        continue;
      const unsigned Takes =
          16 - llvm::countl_zero(static_cast<uint16_t>(High[I].HighArguments));
      ArgumentShape &Told = Shape[I];
      if (Takes <= Told.Integers)
        continue;
      Told.Integers = Takes;
      Facts.Functions[Entries[I]].Arguments = Told;
      for (size_t T : NamedStubsOf(I)) {
        Shape[T] = Told;
        Facts.Functions[Entries[T]].Arguments = Told;
        if (Summaries[T].ThunkSlot != InvalidVA)
          Facts.editSlot(Summaries[T].ThunkSlot).Arguments = Told;
      }
      for (va_t Stub : OwnStubsOf(I))
        Facts.Functions[Stub].Arguments = Told;
    }
  }

  std::vector<PairSummary>().swap(High);

  // A function that leaves the result cell on some way out as its caller
  // had it returns nothing, unless an instruction of a caller reads the
  // cell: what callees left there on the other ways out is left over. So
  // does one that hands back on some way out what such a function left
  // there. Where it writes a constant there on another way out, which it
  // could only do to return it, the source has no `return` at the end of a
  // function that returns something: that one returns nothing only where
  // every caller is known.
  //
  // Of the others, one returns nothing where no caller reads what it leaves
  // in the result cells, and some way out of it leaves the integer one with
  // nothing it wrote there to return, or none leaves there anything but
  // what a callee left. Only a function the image calls,
  // does not export, and whose address nothing in code or data holds is
  // known to have no other callers. One that may have others returns
  // nothing where its own code says so: no way out of it leaves in the
  // cell a value it wrote there to return, only what its caller had
  // there, a value it wrote and then read itself, which it wrote for
  // that read, or what functions that return nothing left. What a call
  // left there and the function then read says so only where every caller
  // is known: a function also tests what it got before it returns it. A
  // single-body reading cannot exclude result uses in the other listed
  // functions, even for a recursive call.
  if (!Only && Count != 0) {
    // Only listed entries can lose their result. A call of a stub reads
    // through to its owner, but only a direct call counts for Called.
    // Held are those other callers may reach: by an address, or by name
    // from another module.
    // An instruction of a caller reads the result (SeenRead), or a caller
    // nothing is known of, or that passes it on to a function nothing is
    // known of, may read it.
    // MSVC rejects a local constexpr in a lambda default argument. Use 1
    // for the may-read flag in both default arguments below.
    constexpr uint8_t SeenRead = 2;
    const bool ReuseReferences = Preliminary.has_value();
    EntryReferences Uses = ReuseReferences
                               ? std::move(*Preliminary)
                               : EntryReferences(Image, Count, IndexOf);
    auto &Called = Uses.Called;
    auto &Held = Uses.Held;
    std::vector<uint8_t> ReadBy(Count);
    // Those also called with what no call of the image shows: the image's
    // entry, and what a table or a slot names. They return nothing more to
    // such a caller, but may be given anything.
    std::vector<uint8_t> Entered(Count);
    const auto Keep = [&](size_t I, uint8_t How = 1) {
      if (I != NoFunction)
        ReadBy[I] |= How;
    };
    // What a function leaves in a result cell is a result only where it
    // writes the cell: a compiler that sees both functions leaves a value
    // of its caller's there across the call. In the second cell it is the
    // rest of a result that starts in the first, so a function with a way
    // out that puts nothing in the first returns nothing in the second.
    const auto KeepCell = [&](size_t I, bool Second, uint8_t How = 1) {
      const uint32_t Cell =
          Second ? Registers.IntegerResultHigh : Registers.IntegerResult;
      if (I != NoFunction && (Cell >= 64 || (Writes[I] >> Cell) & 1) &&
          !(Second && Summaries[I].ResultUnset))
        Keep(I, How);
    };
    llvm::DenseSet<va_t> SlotRead;
    // The most bytes a caller reads of each result, and the functions that
    // may hand back a result they read before.
    std::vector<uint8_t> ReadBytes(Count, 0);
    llvm::SmallVector<size_t, 0> Dereferenced;
    std::vector<size_t> ReadAndHandBack;
    for (size_t I = 0; I < Count; ++I) {
      // On o32 the first stack argument can instead be the saved gp.
      // Recheck its stores against the actual callee's argument words
      // before deciding what a call through that gp hands back.
      if (Summaries[I].RecheckResult && !StatesResult(I) &&
          !Image.functionHasBytePatch(Entries[I])) {
        ReadOnlyBytesScope Reads(Fixups);
        auto Own = TakeWorker();
        Summary Again;
        if (Own->readSummary(Entries[I], Facts, Again, nullptr,
                             JumpsFound[I].get()))
          Summaries[I].refineResultSources(std::move(Again));
        KeepWorker(std::move(Own));
      }
      const Summary &S = Summaries[I];
      for (const Summary::ResultRead &Read : S.ResultReads)
        if (const size_t From = Defined(Read.From); From != NoFunction) {
          KeepCell(From, /*Second=*/false, SeenRead);
          ReadBytes[From] = std::max(ReadBytes[From], Read.Bytes);
          if (Read.TestsSign && From != I && Summaries[From].ReturnsKernelError)
            Summaries[From].KernelStatus = true;
          if (Read.AsAddress && From != I && !Declared[From] &&
              !StatesResult(From))
            Dereferenced.push_back(From);
        }
      if (ResultOf(I) == StatedFunction::Result::Integer) {
        Shapes[I].Low = Prototype[I]->ResultBytes;
      } else if (!StatesResult(I) && S.Read) {
        Shapes[I] = S.Shape;
        if (!S.ResultAgain.empty())
          ReadAndHandBack.push_back(I);
      }
      for (va_t Address : S.SecondReads)
        KeepCell(Defined(Address), /*Second=*/true, SeenRead);
      SlotRead.insert(S.SlotResultReads.begin(), S.SlotResultReads.end());
      if (!ReuseReferences)
        Uses.record(S);
      if (!S.Read)
        for (va_t Address : S.Callees)
          if (const size_t To = Defined(Address); To != NoFunction) {
            Keep(To);
            Entered[To] = 1;
          }
    }
    const unsigned Word = Image.getPointerSize();
    const bool Little = archLittleEndian(Image.Arch);
    // Functions that code calls one after the other out of a table, reading
    // no result of any, as a C runtime goes through the initializers of a
    // program, a platform's loader through those its format lists, and a
    // processor through the handlers of its interrupts: the table is no
    // place another caller takes them from.
    std::vector<std::pair<va_t, va_t>> Walked;
    const auto GoThrough = [&](va_t Begin, va_t End) {
      const Segment *Seg = Image.getSegmentFor(Begin);
      if (!Seg || End < Begin || End - Seg->VA > Seg->Data.size())
        return;
      Walked.emplace_back(Begin, End);
      for (va_t At = Begin; End - At >= Word; At += Word)
        if (const auto It = IndexOf.find(
                wordAt(Seg->Data.data() + (At - Seg->VA), Word, Little) &
                ~Registers.JumpClears);
            It != IndexOf.end())
          Called[It->second] = Entered[It->second] = 1;
    };
    for (const Summary &S : Summaries)
      for (const Summary::FunctionTable &T : S.Tables)
        if (const size_t By = Defined(T.PassedTo);
            By != NoFunction && Summaries[By].Read &&
            Summaries[By].CallsPointer && !Summaries[By].PointerResultRead &&
            !(ReadBy[By] && Summaries[By].ResultUnknown))
          GoThrough(T.Begin, T.End);
    for (const auto &[Begin, End] : Registers.HandlerTables)
      GoThrough(Begin, End);
    if (Image.Format == BinaryFormat::ELF) {
      for (const Section &Sec : Image.Sections)
        if (elf_loader::runtimeArrayOf(Sec) != elf_loader::RuntimeArray::None)
          Walked.emplace_back(Sec.VA, Sec.VA + Sec.Size);
      for (const std::vector<va_t> *List :
           {&Image.DynInfo.PreinitArray, &Image.DynInfo.InitArray,
            &Image.DynInfo.FiniArray})
        for (const va_t Address : *List)
          if (const auto It = IndexOf.find(Address & ~Registers.JumpClears);
              It != IndexOf.end())
            Called[It->second] = Entered[It->second] = 1;
    }
    // In order, and with no table inside another.
    llvm::sort(Walked);
    size_t Kept = 0;
    for (const auto &Table : Walked)
      if (Kept != 0 && Table.first <= Walked[Kept - 1].second)
        Walked[Kept - 1].second =
            std::max(Walked[Kept - 1].second, Table.second);
      else
        Walked[Kept++] = Table;
    Walked.resize(Kept);
    const auto InWalked = [&](va_t At) {
      const auto After =
          llvm::upper_bound(Walked, At, [](va_t A, const auto &Table) {
            return A < Table.first;
          });
      return After != Walked.begin() && At < std::prev(After)->second;
    };
    if (!ReuseReferences || !Walked.empty()) {
      // Handler ownership was unknown while checking the arguments.
      // Restore just the direct references before excluding those tables.
      if (ReuseReferences)
        Held = std::move(BeforeData);
      Uses.readData(Image, Entries, Registers, InWalked);
    }
    std::vector<uint8_t>().swap(BeforeData);
    llvm::DenseMap<va_t, size_t> SlotOwns;
    for (size_t I = 0; I < Count; ++I)
      if (Summaries[I].ThunkSlot != InvalidVA && SameName[I] != NoFunction)
        SlotOwns.try_emplace(Summaries[I].ThunkSlot, SameName[I]);
    // On arm64 an argument count can reach x2 without a single use of
    // x1. What a previous call left there is then neither a second result
    // for this call nor evidence that the previous call returned x0.
    // Require the receiving body, including any forwarding, to confirm it.
    const auto UnreadSecond = [&](const Summary::PassedHigh &P) {
      if (P.Position != 1 || P.FromSlot || P.ToSlot ||
          !Image.AArch64LinuxKernel || !Image.BytePatchRanges.empty() ||
          Prepared->HasOverrides || Facts.PairResults.contains(P.From) ||
          Facts.PairResults.contains(P.To))
        return false;
      const auto It = IndexOf.find(P.To);
      if (It == IndexOf.end())
        return false;
      const auto &Receiver = Summaries[It->second];
      constexpr unsigned X1 = 1u << 1;
      if (!Receiver.CheckVoidExit || Receiver.CallsUnknown ||
          llvm::any_of(Receiver.LaterPasses,
                       [](const auto &L) { return L.From & X1; }))
        return false;
      const bool Self =
          Receiver.SecondOnlyToSelf && Prepared->kernelDeclaration(Facts, P.To);
      if ((Receiver.IntegerReads & X1) && !Self)
        return false;
      for (const auto &F : Receiver.Forwards) {
        if (!(F.Positions & X1))
          continue;
        if (!Self || F.ThroughSlot)
          return false;
        if (F.Target == P.To)
          continue;
        // A different destination must independently exclude x1 in both
        // its signature and its body. Do not assume a cycle is harmless.
        const auto *Next = Prepared->kernelDeclaration(Facts, F.Target);
        const auto J = IndexOf.find(F.Target);
        if (!Next || Next->Variadic || Next->Arguments.Integers >= 2 ||
            J == IndexOf.end())
          return false;
        const auto &Body = Summaries[J->second];
        if (!Body.CheckVoidExit || Body.CallsUnknown || Body.Contradicts ||
            (Body.IntegerReads & X1) ||
            llvm::any_of(Body.Forwards,
                         [](const auto &G) { return G.Positions & X1; }) ||
            llvm::any_of(Body.LaterPasses,
                         [](const auto &L) { return L.From & X1; }))
          return false;
      }
      return true;
    };
    // A result passed on where the callee takes the argument, or may: one
    // nothing is known of. A call passes the further arguments of one that
    // takes more than it counts in registers it sets for them.
    for (size_t I = 0; I < Count; ++I)
      for (const Summary::PassedHigh &P : Summaries[I].ResultPassed) {
        const CalleeFacts *Callee = Facts.find(P.To, P.ToSlot);
        if (!Callee || !Callee->ArgumentsKnown ||
            (P.Position < Callee->Arguments.Integers &&
             !((Callee->Arguments.Skipped >> P.Position) & 1))) {
          if (Callee && Callee->ArgumentsKnown && UnreadSecond(P)) {
            Facts.KernelGaps[{Entries[I], P.To}].Unused |= 1u << 1;
            continue;
          }
          if (P.FromSlot)
            SlotRead.insert(P.From);
          else
            KeepCell(Defined(P.From), P.Second);
        }
      }
    for (va_t Slot : SlotRead)
      if (const auto Found = SlotOwns.find(Slot); Found != SlotOwns.end())
        Keep(Found->second);
    // Whether every caller is one of the image's own direct calls.
    const auto Closed = [&](size_t I) { return Called[I] && !Held[I]; };
    // What the callers show of a function's parameters. One that calls
    // nothing is told by its own code: a page of it is written without its
    // callers (ViewRead::Independent).
    if (fast::readsCallers(Image)) {
      if (const auto It = IndexOf.find(Image.Entry); It != IndexOf.end())
        Entered[It->second] = 1;
      for (const size_t Own : llvm::make_second_range(SlotOwns))
        Entered[Own] = 1;
      const std::vector<GivenFacts> Given = fast::settleGiven(
          Count,
          [&](size_t I) -> llvm::ArrayRef<fast::GivenArgument> {
            return Summaries[I].Given;
          },
          Defined, [&](size_t I) { return Closed(I) && !Entered[I]; });
      for (size_t I = 0; I < Count; ++I)
        if (const Summary &S = Summaries[I];
            Given[I] && (S.CallsUnknown || !S.Callees.empty()))
          Facts.Given.try_emplace(Entries[I], Given[I]);
    }
    // One stated to return nothing does, unless an instruction of a caller
    // reads what it leaves.
    const auto StatedNothing = [&](size_t I) {
      return I != NoFunction && !(ReadBy[I] & SeenRead) &&
             ResultOf(I) == StatedFunction::Result::Nothing;
    };
    // The functions each one hands back the result of, by index, looked up
    // once: the passes below go over them again.
    fast::IndexLists From;
    From.reserve(Count);
    std::vector<size_t> ReadThrough;
    for (size_t I = 0; I < Count; ++I) {
      for (va_t Target : Summaries[I].ResultFrom)
        From.add(Defined(Target));
      From.close();
      if (CheckKernelCalls && (ReadBy[I] & SeenRead) &&
          Summaries[I].CheckVoidExit && !From[I].empty())
        ReadThrough.push_back(I);
    }
    // An instruction may read x0 through one or more wrappers. Follow
    // their direct return sources before treating a declared void exit
    // as conclusive. A possible external use alone does not start a walk.
    while (!ReadThrough.empty()) {
      const size_t I = ReadThrough.back();
      ReadThrough.pop_back();
      for (size_t Source : From[I]) {
        if (Source == NoFunction || (ReadBy[Source] & SeenRead))
          continue;
        KeepCell(Source, /*Second=*/false, SeenRead);
        if ((ReadBy[Source] & SeenRead) && Summaries[Source].CheckVoidExit &&
            !From[Source].empty())
          ReadThrough.push_back(Source);
      }
    }
    // Those that leave nothing in the cell on some way out: found from the
    // ones whose own code shows it to the ones that hand back what these
    // left. Where the one called does not write the cell, what stands there
    // is what was there before.
    std::vector<uint8_t> Nothing(Count, 0);
    {
      const fast::IndexLists Users = From.inverted(Count);
      const uint32_t Cell = Registers.IntegerResult;
      const auto CanBeNothing = [&](size_t I, bool ViaCall) {
        const Summary &S = Summaries[I];
        return S.Read && !S.ResultFloats && !StatesResult(I) &&
               !(S.CheckVoidExit && S.ResultUnknown) &&
               !(ReadBy[I] & SeenRead) && Entries[I] != Image.Entry &&
               (!S.ResultConstant || Closed(I) ||
                (ViaCall && S.SharedAddressesOnly &&
                 !Image.functionHasBytePatch(Entries[I]))) &&
               !Facts.PairResults.count(Entries[I]) &&
               !Facts.StackResults.count(Entries[I]);
      };
      // As for a local callee, one way out through a void import has no
      // result to hand back. Keep independent writes and actual reads.
      const auto ForwardsVoidImport = [&](size_t I) {
        const Summary &S = Summaries[I];
        if (S.SlotResultFrom.empty() || !S.SharedAddressesOnly ||
            !CanBeNothing(I, /*ViaCall=*/true) ||
            Image.functionHasBytePatch(Entries[I]))
          return false;
        return llvm::any_of(S.SlotResultFrom, [&](va_t Slot) {
          const auto &Imports = Names.Bound.Imports;
          const auto Import = Imports.find(Slot);
          return Import != Imports.end() && !SlotOwns.count(Slot) &&
                 !SlotRead.count(Slot) &&
                 typedVoidImport(Image, Slot, Import->second) &&
                 !NamedLike(Import->second);
        });
      };
      std::vector<size_t> Found;
      for (size_t I = 0; I < Count; ++I)
        if (StatedNothing(I) ||
            (Summaries[I].ResultAsFound &&
             CanBeNothing(I, /*ViaCall=*/false)) ||
            ForwardsVoidImport(I)) {
          Nothing[I] = 1;
          Found.push_back(I);
        }
      while (!Found.empty()) {
        const size_t Source = Found.back();
        Found.pop_back();
        if (Cell < 64 && !((Writes[Source] >> Cell) & 1) &&
            !(CheckKernelCalls && !ReadBy[Source] && StatedNothing(Source) &&
              Prepared->kernelDeclaration(Facts, Entries[Source])))
          continue;
        for (const size_t I : Users[Source])
          if (!Nothing[I] && CanBeNothing(I, /*ViaCall=*/true)) {
            Nothing[I] = 1;
            Found.push_back(I);
          }
      }
    }
    // From every function that may return nothing, to a fixed point: one
    // goes that hands back something of its own, which is neither what
    // its caller left in the cell nor only what functions that return
    // nothing leave there; and what a function that returns something
    // hands back from its callees is read.
    std::vector<uint8_t> Void(Count, 0);
    std::vector<size_t> PendingResultSources;
    // Whether a function that may have callers the image does not show
    // hands back what this one leaves.
    std::vector<uint8_t> HandedOn(Count, 0);
    for (size_t I = 0; I < Count; ++I) {
      // One stated to return no integer hands back none of theirs.
      if (Closed(I) || ResultOf(I) == StatedFunction::Result::Nothing ||
          ResultOf(I) == StatedFunction::Result::Floating)
        continue;
      for (size_t Source : From[I])
        if (Source != NoFunction)
          HandedOn[Source] = 1;
      for (va_t Slot : Summaries[I].SlotResultFrom)
        if (const auto Found = SlotOwns.find(Slot); Found != SlotOwns.end())
          HandedOn[Found->second] = 1;
    }
    // What only hands back what one stated to return nothing left returns
    // nothing either: the way out has nothing there the function would
    // return.
    const auto Unset = [&](size_t I) {
      return Summaries[I].ResultUnset || llvm::any_of(From[I], StatedNothing);
    };
    // The image's entry where the processor reads nothing it hands back,
    // and a handler nothing but the processor and calls of it take the
    // address of: a result of one is what a call of it in the image reads.
    const auto Unread = [&](size_t I) {
      return ResultOf(I) == StatedFunction::Result::Nothing ||
             (!StatesResult(I) &&
              ((Registers.EntryResultUnread && Entries[I] == Image.Entry) ||
               (Handlers.contains(Entries[I]) && Closed(I))));
    };
    // An indirect exit alone says nothing about x0. Corroborate a
    // separate direct void exit with either a static void candidate
    // or an independent empty return in a body with known callers.
    const auto LocalVoidExit = [&](size_t I, const Summary &S, va_t Entry) {
      if (!S.CheckVoidExit || HandedOn[I] || Declared[I] ||
          S.ResultFrom.empty() || !S.SlotResultFrom.empty() ||
          (S.ResultSet && !S.ResultUnset) || Facts.stated(Entry) ||
          !Image.BytePatchRanges.empty())
        return false;
      const auto &Candidates = Image.AArch64LinuxKernel->LocalVoidCandidates;
      const auto It =
          llvm::lower_bound(Candidates, Entry, [](const auto &P, va_t At) {
            return P.first < At;
          });
      const bool Hint = It != Candidates.end() && It->first == Entry;
      if (Hint) {
        if (S.IntegerReads & ~lowWords(It->second))
          return false;
      } else if (!CheckKernelCalls || !Closed(I) || !S.ResultUnset ||
                 S.ResultSet)
        return false;
      bool Found = false;
      for (va_t Target : S.ResultFrom) {
        const size_t J = Defined(Target);
        if (J == NoFunction || !StatesResult(J))
          continue;
        if (ResultOf(J) != StatedFunction::Result::Nothing)
          return false;
        // With no candidate for this function, the declared callee
        // must itself have a resolved scalar return path.
        if (!Hint &&
            (Summaries[J].ResultUnknown || !Summaries[J].CheckVoidExit))
          continue;
        Found |= !ReadBy[J] && Prepared->kernelDeclaration(Facts, Target);
      }
      return Found;
    };
    // A local with a scalar declaration can lose its result when all
    // callers discard it. Retain the source type, but do not infer results
    // for the void calls that happen to leave the last value in x0.
    const auto DiscardedKernelResult = [&](size_t I) {
      const auto &S = Summaries[I];
      const auto Entry = Entries[I];
      if (!S.CheckVoidExit || !S.Read || !Closed(I) || HandedOn[I] ||
          ReadBy[I] || S.ResultUnknown || S.ResultSet || S.ResultFrom.empty() ||
          !S.SlotResultFrom.empty() || !Image.BytePatchRanges.empty() ||
          Facts.PairResults.count(Entry) || Facts.StackResults.count(Entry) ||
          !Prepared->kernelDeclaration(Facts, Entry))
        return false;
      const auto &Kernel = *Image.AArch64LinuxKernel;
      const auto It = llvm::lower_bound(Kernel.EmbeddedTextStarts, Entry);
      const size_t Pos = It - Kernel.EmbeddedTextStarts.begin();
      if (It == Kernel.EmbeddedTextStarts.end() || *It != Entry ||
          Pos >= Kernel.LocalTextStarts.size() || !Kernel.LocalTextStarts[Pos])
        return false;
      // If another arm leaves a scalar call in x0, it alone cannot
      // establish a return value for the arm ending in a void call.
      // Check every source against this image before dropping the result.
      bool Missing = false;
      for (va_t Target : S.ResultFrom) {
        const size_t J = Defined(Target);
        if (J == NoFunction || !Prepared->kernelDeclaration(Facts, Target))
          return false;
        if (ResultOf(J) == StatedFunction::Result::Nothing) {
          if (ReadBy[J])
            return false;
          Missing = true;
        } else if (ResultOf(J) != StatedFunction::Result::Integer)
          return false;
      }
      return Missing;
    };
    for (size_t I = 0; I < Count; ++I) {
      Summary &S = Summaries[I];
      const va_t Entry = Entries[I];
      if (Nothing[I] || StatesResult(I)) {
        Void[I] =
            Nothing[I] || (ResultOf(I) == StatedFunction::Result::Integer &&
                           DiscardedKernelResult(I));
        continue;
      }
      // What an unknown callee returned may be a result: not where another
      // way out has none, or where every caller is known to leave it and
      // hands it to none that may not.
      // An indirect kernel exit needs the independent evidence checked
      // by LocalVoidExit, even if another arm has a known void callee.
      const bool Unknown =
          S.ResultUnknown && (S.CheckVoidExit || S.ResultSet ||
                              !(S.ResultUnset || (Closed(I) && !HandedOn[I])));
      Void[I] = S.Read && !ReadBy[I] && !Facts.PairResults.count(Entry) &&
                !Facts.StackResults.count(Entry) &&
                (Unread(I) ||
                 (!S.ResultFloats && !Unknown && (Closed(I) || !S.ResultSet) &&
                  (Entry != Image.Entry || CheckCartridgeResult(Entry, S))));
      if (Void[I] || !S.CheckVoidExit || !S.Read || S.ResultFloats ||
          Entry == Image.Entry || ReadBy[I] ||
          Facts.PairResults.contains(Entry) ||
          Facts.StackResults.contains(Entry))
        continue;
      if (S.ResultUnknown) {
        // An indirect call may leave x0 holding an arbitrary value. On
        // a separate exit the incoming x0 may itself be the result. Only
        // discard both when all known callers ignore them and no address
        // escapes. A local function may have had a real result optimized
        // away, so require an unaliased global definition.
        if (CheckKernelCalls && Closed(I) && !HandedOn[I] && !Declared[I] &&
            !Facts.stated(Entry) && S.ResultUnset && !S.ResultSet &&
            !S.ResultUsed && S.PreservesInputOnExit && !S.OtherDispatchExit &&
            S.ResultFrom.empty() && S.SlotResultFrom.empty() &&
            Image.AArch64LinuxKernel->hasSingleGlobalTextLabel(Entry)) {
          Void[I] = 1;
          continue;
        }
        if (LocalVoidExit(I, S, Entry)) {
          Void[I] = 1;
          S.ResultUnset = true;
        }
        continue;
      }
      // An open caller set normally keeps a result that is assigned on
      // one exit. An independent void declaration on another exit is
      // evidence against that result, unless any caller consumes it.
      if (S.ResultSet && !Closed(I) && !HandedOn[I] && CheckKernelCalls &&
          llvm::any_of(S.ResultFrom, [&](va_t Target) {
            const size_t J = Defined(Target);
            return J != NoFunction && !ReadBy[J] &&
                   ResultOf(J) == StatedFunction::Result::Nothing &&
                   Prepared->kernelDeclaration(Facts, Target);
          })) {
        Void[I] = 1;
        S.ResultUnset = true;
      }
    }

    for (bool Changed = true; Changed;) {
      Changed = false;
      const auto Drop = [&](size_t I) {
        if (I != NoFunction && Void[I] && !Nothing[I] &&
            ResultOf(I) != StatedFunction::Result::Nothing) {
          Void[I] = 0;
          Changed = true;
        }
      };
      // Void only shrinks. Once a non-void function has marked its
      // sources, repeating those lookups can never change another result.
      const size_t Total =
          PendingResultSources.empty() ? Count : PendingResultSources.size();
      size_t Kept = 0;
      const bool Initial = PendingResultSources.empty();
      for (size_t K = 0; K < Total; ++K) {
        const size_t I = Initial ? K : PendingResultSources[K];
        const Summary &S = Summaries[I];
        if (Void[I] && (Nothing[I] || Unread(I)))
          continue;
        if (Void[I]) {
          const auto FromNothing = [&] {
            return !S.ResultUnknown && S.SlotResultFrom.empty() &&
                   llvm::all_of(From[I], [&](size_t Source) {
                     return Source != NoFunction && Void[Source];
                   });
          };
          // With every caller known and none reading, what a way out
          // hands back from a callee is read by nobody: only a value the
          // function wrote there to return on every way out is a result.
          // Handed on by a function with callers the image does not show,
          // it may be read by one of those, and is a result where the
          // callee's is. Such a function itself returns nothing where a
          // way out leaves the cell with nothing put there to return, as
          // no function that returns a value does: what a callee left on
          // another way out is then no result of it either.
          if (Closed(I) ? Unset(I) || S.ResultUsed ||
                              (!S.ResultSet &&
                               (!HandedOn[I] ||
                                (!S.ResultFrom.empty() && FromNothing())))
                        : (S.CheckVoidExit && S.ResultUnset) ||
                              (!S.ResultSet &&
                               (Unset(I) ||
                                ((!S.ResultUsed || !S.ResultFrom.empty()) &&
                                 FromNothing())))) {
            if (!S.ResultFrom.empty() || !S.SlotResultFrom.empty()) {
              if (Initial)
                PendingResultSources.push_back(I);
              else
                PendingResultSources[Kept] = I;
              ++Kept;
            }
            continue;
          }
          Drop(I);
        }
        if (ResultOf(I) == StatedFunction::Result::Floating)
          continue;
        for (size_t Source : From[I])
          Drop(Source);
        for (va_t Slot : S.SlotResultFrom)
          if (const auto Found = SlotOwns.find(Slot); Found != SlotOwns.end())
            Drop(Found->second);
      }
      PendingResultSources.resize(Kept);
      if (!Kept)
        break;
    }
    // A caller may discard a status even though every exit supplies one.
    // A constant or a shared producer must corroborate the checked
    // result on another path. Require a scalar result from each source.
    // A read of an otherwise untouched register is insufficient.
    const auto CheckedKernelStatus = [&](size_t I, const Summary &S) {
      if (!CheckKernelCalls || !S.CheckVoidExit || !S.ResultUsed ||
          S.ResultUnset || S.ResultUnknown || S.Shape.Open ||
          S.ResultAgain.empty() || !S.SlotResultFrom.empty() || Unread(I))
        return false;
      const auto Scalar = [&](size_t J) {
        if (J == NoFunction || J == I || Void[J] || Nothing[J] ||
            !Summaries[J].Read || Summaries[J].ResultFloats)
          return false;
        if (StatesResult(J))
          return ResultOf(J) == StatedFunction::Result::Integer;
        return (ReadBy[J] & SeenRead) && Summaries[J].CheckVoidExit &&
               !Summaries[J].ResultUnset && !Summaries[J].ResultUnknown;
      };
      if (!S.ResultConstant) {
        // A wrapper can test a result on one path and call the same
        // producer directly on the other. Require the tested function
        // to forward exactly that producer. An unrelated call made
        // under a guard alone provides no evidence of a result.
        if (!HandedOn[I] || S.ResultSet || S.ResultAgain.size() != 1 ||
            From[I].size() != 1)
          return false;
        const size_t Tested = Defined(S.ResultAgain.front());
        const size_t Producer = From[I].front();
        if (Tested == Producer || !Scalar(Tested) || !Scalar(Producer))
          return false;
        const Summary &Forwarder = Summaries[Tested];
        return Forwarder.CheckVoidExit && !Forwarder.ResultSet &&
               !Forwarder.ResultUsed && !Forwarder.ResultUnset &&
               !Forwarder.ResultUnknown && Forwarder.SlotResultFrom.empty() &&
               From[Tested].size() == 1 && From[Tested].front() == Producer;
      }
      return llvm::all_of(From[I], Scalar) &&
             llvm::all_of(S.ResultAgain,
                          [&](va_t Target) { return Scalar(Defined(Target)); });
    };
    for (size_t I = 0; I < Count; ++I) {
      if (!Void[I])
        continue;
      // A caller that only ends with this call may discard its status.
      // Resolve this local evidence after propagating actual reads so
      // that the caller does not acquire a result just by forwarding x0.
      if (!Nothing[I] && !StatesResult(I) &&
          CheckedKernelStatus(I, Summaries[I]))
        Void[I] = 0;
      else
        Facts.VoidResults.insert(Entries[I]);
    }
    // How many bytes the results have: by what callers read of them where the
    // code of the functions does not say. One that returns nothing says
    // nothing of what it hands on.
    if (NarrowsResults) {
      auto Again = ReadAndHandBack.begin();
      for (size_t I = 0; I < Count; ++I) {
        const bool Asked = Again != ReadAndHandBack.end() && *Again == I;
        Again += Asked;
        // What it hands back of a call of itself is one of the others.
        const auto Hand = [&](size_t Source) {
          if (Source != I)
            HandsBack.add(Source);
        };
        if (Void[I]) {
          Shapes[I] = {};
        } else if (!StatesResult(I)) {
          for (const size_t Source : From[I])
            Hand(Source);
          if (Asked)
            for (const va_t Target : Summaries[I].ResultAgain)
              Hand(Defined(Target));
        }
        HandsBack.close();
      }
      const fast::IndexLists Users = HandsBack.inverted(Count);
      ResultBytes =
          fast::resultBytes(Shapes, HandsBack, Users,
                            fast::settledResultBytes(Shapes, HandsBack, Users),
                            std::move(ReadBytes));
      // One of two registers has all of both.
      for (const va_t Entry : Facts.PairResults)
        if (const auto It = IndexOf.find(Entry); It != IndexOf.end())
          ResultBytes[It->second] = 0;
      // Require a full register written by the producer itself. Leave
      // untyped tail transfers, narrow integers and open exits alone.
      for (size_t I : Dereferenced) {
        const Summary &S = Summaries[I];
        if (S.Read && S.CheckVoidExit && S.ResultSet && !S.ResultUnset &&
            !S.ResultUnknown && !S.ResultUsed && !S.ResultFloats &&
            !S.Contradicts && !S.Shape.Open && !S.Shape.Number &&
            S.Shape.Whole == Registers.AddressBytes &&
            ResultBytes[I] == Registers.AddressBytes && S.ResultFrom.empty() &&
            S.SlotResultFrom.empty() && S.ResultAgain.empty() &&
            !Facts.VoidResults.contains(Entries[I]) &&
            !Facts.stated(Entries[I]) &&
            // A recursive consumer may compute different kinds of values.
            // An address use outside the recursion cannot settle those.
            llvm::none_of(S.ResultReads, [&](const Summary::ResultRead &Read) {
              return Read.From == Entries[I];
            }))
          Facts.KernelPointerResults.insert(Entries[I]);
      }
    }
  } else {
    // A local read has no callee summaries.
    if (!CalledFunctions && Only) {
      const size_t I = IndexOf.find(*Only)->second;
      const Summary &S = Summaries[I];
      if (ResultOf(I) == StatedFunction::Result::Integer)
        Shapes[I].Low = Prototype[I]->ResultBytes;
      else if (!StatesResult(I) && S.Read)
        Shapes[I] = S.Shape;
      ResultBytes[I] = Shapes[I].settled();
      // A direct kernel call can still have a declaration in the image.
      // When it supplies every return, x0 can simply hold its argument.
      // Preserve an instruction read or a result passed on to another call.
      if (View == ViewRead::None && S.CheckVoidExit && S.Read && S.MayReturn &&
          !S.ResultSet && !S.ResultUsed && !S.ResultUnset && !S.ResultUnknown &&
          S.SlotResultFrom.empty() && S.ResultFrom.size() == 1 &&
          *Only != Image.Entry && !Prepared->HasOverrides &&
          Image.BytePatchRanges.empty() && !Facts.stated(*Only)) {
        const va_t Target = S.ResultFrom.front();
        const auto *Known = Prepared->kernelDeclaration(Facts, Target);
        const auto Reads = [Target](const auto &Use) {
          return Use.From == Target;
        };
        if (Known &&
            Known->Stated->Returns == StatedFunction::Result::Nothing &&
            llvm::none_of(S.ResultReads, Reads) &&
            llvm::none_of(S.ResultPassed, Reads))
          Facts.VoidResults.insert(*Only);
      }
    }
    for (size_t I = 0; I < Count; ++I)
      if (ResultOf(I) == StatedFunction::Result::Nothing)
        Facts.VoidResults.insert(Entries[I]);
  }

  // Wait for width, call and void decisions. A status says nothing
  // about a transfer of all eight bytes, in particular an error pointer.
  if (CheckKernelCalls)
    for (size_t I = 0; I < Count; ++I) {
      const Summary &S = Summaries[I];
      if (S.KernelStatus && S.Read && S.CheckVoidExit && !S.ResultFloats &&
          !S.ResultUnset && !S.ResultUnknown && !S.Shape.Open &&
          ResultBytes[I] == 4 && !Declared[I] && !StatesResult(I) &&
          !Facts.VoidResults.contains(Entries[I]))
        Facts.SignedKernelResults.insert(Entries[I]);
    }

  // For the text pass retain the calls that can require another reading,
  // and the result decision for a bounded view. Release the evidence used
  // to infer the facts before allocating the text and line maps.
  struct PrintCalls {
    AddressList Callees, SlotCallees;
    va_t ThunkSlot;
    bool Read;
    bool CanRefine;
    bool CheckVoid;
    bool CheckResults;
    bool Listed = false;
    bool Grew = false;
    /// Its text reads more bytes of an integer argument register than its
    /// callers were told.
    bool Widened = false;
    bool EmptyResult = false;
    /// The destinations, each with whether it is a slot, that the text
    /// last written passes one of the function's own argument registers
    /// on to whole, taking it to be read there at its low bytes.
    llvm::SmallVector<std::pair<va_t, bool>, 0> Narrowed;
  };
  std::vector<PrintCalls> Calls(Count);
  if (Image.Arch == Arch::SPU)
    for (const Summary &S : Summaries)
      Facts.ScalarSPUCallees.insert(S.Callees.begin(), S.Callees.end());
  if (Registers.ArgumentsOnStack)
    for (size_t I = 0; I < Count; ++I)
      if (Summaries[I].FailedReturn == ReturnStackFailure::Displaced)
        Facts.UnbalancedStack.insert(Entries[I]);
  eachCallerRange(Count, [&](size_t Begin, size_t End) {
    for (size_t I = Begin; I < End; ++I) {
      Summary &S = Summaries[I];
      const bool CanRefine =
          S.Read && !SavesAll[I] && !Declared[I] && S.ThunkSlot == InvalidVA;
      const bool CheckVoid = CalledFunctions && CanRefine && !Returns[I];
      const bool CheckResults =
          !Facts.VoidResults.empty() &&
          (!S.Read || llvm::any_of(S.Callees, [&](va_t Target) {
            return Facts.VoidResults.contains(Target);
          }));
      Calls[I] = {std::move(S.Callees),
                  std::move(S.SlotCallees),
                  S.ThunkSlot,
                  S.Read,
                  CanRefine,
                  CheckVoid,
                  CheckResults};
    }
  });
  std::vector<Summary>().swap(Summaries);
  std::vector<size_t>().swap(SameName);
  std::vector<uint64_t>().swap(Writes);
  std::vector<uint8_t>().swap(Declared);
  std::vector<uint8_t>().swap(SavesAll);
  std::vector<uint8_t>().swap(Implied);

  const size_t BufferedWalkIndex = LargeEntry.load(std::memory_order_relaxed);
  // The second pass: the text.
  Facts.Later = nullptr;
  std::vector<std::string> Text(Apart ? 0 : Count);
  // What memory need not hold of the finished texts until all are written.
  std::optional<TextStore> Kept;
  if (!Apart)
    Kept.emplace(Count, fast::limits::kHeldTextBytes);
  std::vector<FastFunctionText> Pages(Apart ? Count : 0);
  if (Maps)
    Maps->resize(Count);
  std::atomic<size_t> LeftOut{0};
  std::atomic<size_t> RuntimeJumps{0};
  std::atomic<size_t> AssemblyLeaves{0}, AssemblyExits{0}, Partial{0};
  std::atomic<uint64_t> Instructions{0}, Operations{0}, Evaluated{0};
  size_t Rewritten = 0;
  std::atomic<bool> Signing{false}, Checks{false};
  // What each function's own text reads as passed. The callers were told
  // what the first pass can find of it: what a call of a function that is left
  // out, or of an import nothing is known of, is seen to pass only the text
  // tells. Then the function takes more than its callers were told, and they
  // are written again with that said, until every heading and every call
  // agree.
  bool CallerDependent = false;
  // And what its callers were told it does with each integer argument
  // register, which its text may likewise go beyond.
  std::vector<ParameterFacts> ToldParameters(Count);
  for (size_t I = 0; I < Count; ++I)
    if (const auto Known = Facts.Functions.find(Entries[I]);
        Known != Facts.Functions.end())
      ToldParameters[I] = Known->second.Parameters;
  // Tells the callers of function \p I, and those of the stubs that stand for
  // it, what it takes and reads now. \p Told gets the address of each, or the
  // slot it is called through.
  const auto Tell = [&](size_t I, auto Told) {
    const auto Known = [&](CalleeFacts &Facts) {
      Facts.Arguments = Shape[I];
      Facts.Parameters = ToldParameters[I];
    };
    const auto Function = [&](size_t Of) {
      Known(Facts.Functions[Entries[Of]]);
      Told(Entries[Of], /*Slot=*/false);
      if (const va_t Slot = Calls[Of].ThunkSlot; Slot != InvalidVA) {
        Known(Facts.editSlot(Slot));
        Told(Slot, /*Slot=*/true);
      }
    };
    Function(I);
    // A stub that only jumps to it takes what it takes.
    for (size_t T : NamedStubsOf(I)) {
      Shape[T] = Shape[I];
      ToldParameters[T] = ToldParameters[I];
      Function(T);
    }
    for (va_t Stub : OwnStubsOf(I)) {
      Known(Facts.Functions[Stub]);
      Told(Stub, /*Slot=*/false);
    }
  };
  for (const auto &[I, Takes] : TextTakes)
    if (refineArguments(Registers, Shape[I], Takes))
      Tell(I, [](va_t, bool) {});
  // Refinement changes register argument reads and result liveness, not
  // stack widths, control flow or the evaluated operations of a listing
  // with no summary. Keep one large such body through the barrier. Every
  // round still analyzes its uses before the next facts are published.
  std::atomic<size_t> DeferredBodyIndex{NoFunction};
  std::unique_ptr<Worker> Saved;
  Todo.resize(Count);
  for (size_t I = 0; I < Count; ++I)
    Todo[I] = I;
  TodoWeight.clear();
  // A provisional void result can become a value in a later round.
  // Only texts that referred to the residual register need to follow
  // that change. Keep those dependencies sparse, like the result worklist.
  using ResultUse = std::pair<va_t, size_t>;
  llvm::DenseMap<va_t, llvm::SmallVector<size_t, 1>> VoidUsers;
  // A listing can have no value to declare even when the walk did not
  // prove the result dead. Keep these dependencies separate from the
  // liveness worklist. Only the final spelling can change here.
  llvm::SmallVector<ResultUse, 0> ValueUsers;
  std::optional<llvm::DenseSet<va_t>> EmptyResults;
  for (bool First = true; !Todo.empty(); First = false) {
    if (!First)
      Rewritten += Todo.size();
    llvm::DenseSet<va_t> Needed;
    std::mutex NeededLock;
    Schedule([&](auto Claim, size_t Total) {
      // Fixup access is thread-local. A retained body can be revisited
      // by another thread after this task has joined.
      ReadOnlyBytesScope Reads(Fixups);
      std::unique_ptr<Worker> Local;
      // Grow one buffer per worker. Each finished text keeps just its
      // contents while the next function uses the same spare room.
      std::string Rendered;
      llvm::SmallVector<va_t, 8> Used;
      llvm::SmallVector<ResultUse, 4> Printed, Values;
      size_t Left = 0;
      uint64_t Insns = 0, Ops = 0, Seen = 0;
      for (size_t Slot = Claim(); Slot < Total; Slot = Claim()) {
        const size_t I = Todo[Slot];
        Calls[I].Grew = false;
        FastFunctionText *Page = Apart ? &Pages[I] : nullptr;
        if (Page) {
          // A caller may be printed again after its callee takes more
          // arguments. Replace its previous lines and instruction map.
          Page->Entry = Entries[I];
          Page->Lines.clear();
          Page->Instructions.clear();
          if (Maps) {
            (*Maps)[I].Anchors = 0;
            (*Maps)[I].Positions.clear();
          }
          Page->LeftOut.clear();
          Page->Partial = false;
        }
        std::string &Output = Page ? Page->Text : Text[I];
        // However the function's turn ends, its text is finished for now.
        const auto Finished = llvm::make_scope_exit([&] {
          if (Kept)
            Kept->keep(I, Output);
        });
        // As every mention of the function spells it.
        const std::string &Name = SpellingAtIndex(I);
        const bool Reuse =
            !First && DeferredBodyIndex.load(std::memory_order_relaxed) == I;
        // Longest walks run first. Release their graph, statements and
        // printer scratch before accumulating the rest of the output.
        // A deferred listing owns its worker separately until rendering.
        if (!Reuse && Local &&
            Local->function().Instructions.size() >=
                fast::limits::kRetainedListingInstructions) {
          Local.reset();
          std::string().swap(Rendered);
        }
        if (!Reuse && !Local)
          Local = TakeWorker();
        Worker &W = Reuse ? *Saved : *Local;
        if (First && I == BufferedWalkIndex)
          W.exchangeBuffers(SpareWalkBuffers);
        const KeptBody *Earlier = Reuse ? nullptr : Readings.body(I);
        const bool Restored =
            Earlier && W.restore(*Earlier, Entries[I], Facts, Calls[I].Callees,
                                 Calls[I].SlotCallees);
        // Paged output retains all the text. Release the packed arrays
        // as soon as the worker has copied the body or rejected its facts.
        // A caller revisited after refinement can be read again.
        if (Apart && Earlier)
          Readings.dropBody(I);
        if (Restored && Budget) {
          // The same walk still counts against the foreground limit.
          const size_t Cost = W.function().Instructions.size();
          if (Cost >= *Budget) {
            *Budget = 0;
            continue;
          }
          *Budget -= Cost;
        }
        const bool Read =
            Reuse || Restored ||
            W.read(Entries[I], Facts,
                   Walk ? Worker::Purpose::Walk : Worker::Purpose::Listing,
                   JumpsFound[I].get(),
                   KeepKernelWalks && !JumpsFound[I]
                       ? Readings.walk(I, /*Listing=*/true)
                       : nullptr);
        // A scalar walk can also succeed on a load with opaque SVE
        // transfers. Prefer the physical leaf in either case.
        if (!Walk && Image.AArch64LinuxKernel &&
            printSVEBank(Image, W.function(), Name, Output, Page, [&] {
              return Prepared->kernelDeclaration(Facts, Entries[I]);
            })) {
          if (First)
            AssemblyLeaves.fetch_add(1, std::memory_order_relaxed);
          Insns += W.function().Instructions.size();
          continue;
        }
        if (!Read) {
          if (!Walk && W.function().Assembly) {
            printAssemblyLeaf(W.function(), Name, Output, Page);
            if (First)
              AssemblyLeaves.fetch_add(1, std::memory_order_relaxed);
            Insns += 2;
            continue;
          }
          ++Left;
          if (Page)
            Page->LeftOut = W.refusal();
          Output = Walk
                       ? "X " + llvm::utohexstr(Entries[I]) + " " +
                             W.refusal() + "\n"
                       : "// " + Name + " at 0x" + llvm::utohexstr(Entries[I]) +
                             " is left out: " + W.refusal() + "\n\n";
          continue;
        }
        if (First && W.function().AssemblyExit)
          AssemblyExits.fetch_add(1, std::memory_order_relaxed);
        if (First && (W.hasRuntimeJump() || W.function().AssemblyExit))
          RuntimeJumps.fetch_add(1, std::memory_order_relaxed);
        const bool IsPartial = W.needsPartialListingNote();
        if (Page)
          Page->Partial = IsPartial;
        if (First && IsPartial)
          Partial.fetch_add(1, std::memory_order_relaxed);
        if (First) {
          const auto &Code = W.function().Instructions;
          Insns += Code.size() - W.function().MissingInstructions;
          // A guard and the operations it skips share one encoding.
          if (Registers.GuardsInstructions)
            Insns -= llvm::count_if(Code, [](const ExploredInstruction &Part) {
              return Part.GuardsNext;
            });
        }
        if (Walk)
          W.walk(Output);
        // The operations of a body that was kept are gone already.
        if (!Reuse && !Restored)
          W.finishWalk();
        Ops += W.function().Operations;
        Seen += W.function().Evaluated;
        if (W.leavesOutSigning())
          Signing.store(true, std::memory_order_relaxed);
        if (W.leavesOutChecks())
          Checks.store(true, std::memory_order_relaxed);
        if (!Walk) {
          // A listing can reach calls beyond a transfer at which
          // the summary stopped. Follow their argument refinements
          // without making this body a source of callee facts.
          if (!Calls[I].Read && !Reuse) {
            W.listedCallees(Calls[I].Callees, Calls[I].SlotCallees);
            Calls[I].Listed = true;
          }
          const bool Emit = !CalledFunctions || Entries[I] == *Only;
          bool Defer = Reuse;
          if (First && !Only && !Calls[I].Read &&
              W.function().Instructions.size() >=
                  fast::limits::kLargeListingInstructions) {
            size_t Empty = NoFunction;
            if (DeferredBodyIndex.compare_exchange_strong(
                    Empty, I, std::memory_order_relaxed)) {
              Saved = std::move(Local);
              Defer = true;
            }
          }
          W.analyzeReturns(Facts,
                           Emit && Facts.VoidResults.contains(Entries[I]),
                           ResultBytes[I]);
          if (Emit && !Defer) {
            // A large listing relinquishes its worker before the next
            // function. Build it in its destination and reuse that space
            // if argument refinement asks for another rendering.
            const bool RenderLargeBody =
                W.function().Instructions.size() >=
                fast::limits::kLargeListingInstructions;
            std::string &Buffer = RenderLargeBody ? Output : Rendered;
            Buffer.clear();
            W.print(Name, Buffer, Page, Maps ? &(*Maps)[I] : nullptr,
                    EmptyResults ? &*EmptyResults : nullptr);
            // A large body without a summary can be held until the end.
            // Do not depend on which worker happened to retain it.
            if (CheckKernelCalls && !EmptyResults) {
              Calls[I].EmptyResult = (Calls[I].Read || !RenderLargeBody) &&
                                     W.printedVoid() &&
                                     !Facts.VoidResults.contains(Entries[I]);
              for (va_t Target : W.valueResultReads())
                Values.emplace_back(Target, I);
            }
            for (va_t Target : W.voidResultReads())
              Printed.emplace_back(Target, I);
            if (!RenderLargeBody)
              Output = Rendered;
            // Every text is kept until the last is written: each keeps no
            // more room than its own, which a buffer grown by doubling or
            // left by a longer earlier rendering would.
            if (Output.capacity() > Output.size() + Output.size() / 8)
              Output.shrink_to_fit();
          }
          if (Calls[I].CheckResults)
            W.usedResults(Facts, Used);
          // What the text reads of each integer argument register, and the
          // destinations whose facts it took a register passed on to be
          // read narrowly by: it is written again when one of them turns
          // out to read more.
          std::array<uint8_t, kParameterFacts> Now;
          Calls[I].Narrowed.clear();
          Calls[I].Widened = false;
          const uint8_t Live =
              W.bytesRead(Emit && !Defer, Now, Calls[I].Narrowed);
          if (!Calls[I].CanRefine)
            continue;
          // Workers own disjoint shapes. All call sites still read the
          // previous round's facts until the workers have joined.
          ArgumentShape &Told = Shape[I];
          const ArgumentShape Reads = W.takes();
          if (!Emit && Calls[I].CheckVoid) {
            // Outside callers may decide whether this body returns void.
            // Its callers only observe the argument refinement. Prove
            // both choices refine it identically before publishing.
            W.analyzeReturns(Facts, true, 0);
            ArgumentShape WithValue = Told, WithoutValue = Told;
            refineArguments(Registers, WithValue, Reads);
            refineArguments(Registers, WithoutValue, W.takes());
            CallerDependent |=
                WithValue.Integers != WithoutValue.Integers ||
                WithValue.Floats != WithoutValue.Floats ||
                WithValue.FloatSkipped != WithoutValue.FloatSkipped ||
                WithValue.Skipped != WithoutValue.Skipped ||
                WithValue.ResultAddress != WithoutValue.ResultAddress;
            W.analyzeReturns(Facts, false, ResultBytes[I]);
          }
          Calls[I].Grew = refineArguments(Registers, Told, Reads);
          // Nor may the text read more bytes of a register than its
          // callers were told it reads: they pass it no more. What it
          // reaches memory through says only how a caller's own parameter
          // is declared, and stays as the first pass found it.
          for (unsigned P = 0; P < kParameterFacts; ++P) {
            ParameterFact &Was = ToldParameters[I][P];
            const unsigned Before = Was.bytes(), Bytes = Now[P];
            if (!Before || !((Live >> P) & 1) ||
                Bytes == FunctionPrinter::NoBytesRead ||
                (Bytes && Bytes <= Before))
              continue;
            Was = ParameterFact(Bytes, Was.Uses, Was.At, Was.Record);
            Calls[I].Widened = true;
          }
        }
      }
      if (Local)
        KeepWorker(std::move(Local));
      if (!Used.empty() || !Printed.empty() || !Values.empty()) {
        std::lock_guard Guard(NeededLock);
        llvm::append_range(ValueUsers, Values);
        Needed.insert(Used.begin(), Used.end());
        for (auto [Target, By] : Printed)
          VoidUsers[Target].push_back(By);
      }
      if (First) {
        LeftOut += Left;
        Instructions += Insns;
        Operations += Ops;
        Evaluated += Seen;
      }
    });
    if (CallerDependent || !CheckReads(false) || !SlotsSettled(Calls))
      return llvm::Error::success();
    if (Walk)
      break;
    // The functions whose text takes more than their callers were told,
    // and with each the stubs that stand for it.
    // And those whose text reads more bytes of a register than their
    // callers were told: only a caller that passed one of its own
    // parameters on to such a function, taking it for as narrow, has a
    // text that says otherwise.
    llvm::DenseSet<va_t> Grown, GrownSlots, Widened, WidenedSlots;
    for (size_t I : Todo)
      if (Calls[I].Grew)
        Tell(I, [&](va_t Of, bool Slot) {
          (Slot ? GrownSlots : Grown).insert(Of);
        });
      else if (Calls[I].Widened)
        Tell(I, [&](va_t Of, bool Slot) {
          (Slot ? WidenedSlots : Widened).insert(Of);
        });
    Todo.clear();
    TodoWeight.clear();
    if (Grown.empty() && Needed.empty() && Widened.empty()) {
      if (!CheckKernelCalls || EmptyResults)
        break;
      // Check the final headings once, after all result and argument
      // decisions. Revisit only expressions that read such a result.
      EmptyResults.emplace();
      for (size_t I = 0; I < Count; ++I)
        if (Calls[I].EmptyResult)
          EmptyResults->insert(Entries[I]);
      if (EmptyResults->empty())
        break;
      llvm::SmallDenseSet<size_t, 4> Changed;
      for (auto [Target, By] : ValueUsers)
        if (EmptyResults->contains(Target))
          Changed.insert(By);
      llvm::append_range(Todo, Changed);
      llvm::sort(Todo);
      for (size_t I : Todo)
        TodoWeight.push_back(Weight[I]);
      continue;
    }
    // A result can only become live. Revisit its producer, whose own
    // return may in turn expose an earlier call's result.
    llvm::SmallDenseSet<size_t, 4> Reprint;
    for (va_t Entry : Needed) {
      Facts.VoidResults.erase(Entry);
      auto It = VoidUsers.find(Entry);
      if (It == VoidUsers.end())
        continue;
      for (size_t By : It->second)
        if (!Needed.contains(Entries[By]))
          Reprint.insert(By);
      VoidUsers.erase(It);
    }
    if (Grown.empty() && Widened.empty()) {
      // A chain of forwarded results need not rescan the whole image
      // at every step. These entries came from VoidResults itself.
      for (va_t Entry : Needed)
        Todo.push_back(IndexOf.find(Entry)->second);
      llvm::append_range(Todo, Reprint);
      llvm::sort(Todo);
      for (size_t I : Todo)
        TodoWeight.push_back(Weight[I]);
      continue;
    }
    SelectCallers([&](size_t I) {
      return (Calls[I].Read || Calls[I].Listed) &&
             (Needed.contains(Entries[I]) ||
              (!Reprint.empty() && Reprint.contains(I)) ||
              llvm::any_of(
                  Calls[I].Callees,
                  [&](va_t Callee) { return Grown.contains(Callee); }) ||
              llvm::any_of(
                  Calls[I].SlotCallees,
                  [&](va_t Slot) { return GrownSlots.contains(Slot); }) ||
              llvm::any_of(Calls[I].Narrowed,
                           [&](const std::pair<va_t, bool> &From) {
                             return (From.second ? WidenedSlots : Widened)
                                 .contains(From.first);
                           }));
    });
  }

  if (Saved) {
    const size_t I = DeferredBodyIndex.load(std::memory_order_relaxed);
    parallelForEach(1, [&](auto, size_t) {
      ReadOnlyBytesScope Reads(Fixups);
      FastFunctionText *Page = Apart ? &Pages[I] : nullptr;
      Saved->print(SpellingAtIndex(I), Page ? Page->Text : Text[I], Page,
                   Maps ? &(*Maps)[I] : nullptr,
                   EmptyResults ? &*EmptyResults : nullptr);
    });
    Saved.reset();
  }

  std::string Heading;
  if (!Walk) {
    llvm::raw_string_ostream Head(Heading);
    Head << "// NeverD fast decompile: " << Count << " functions, "
         << LeftOut.load() << " left out; " << Instructions.load()
         << " instructions. For reading only: not recompilable.\n";
    if (RuntimeJumps.load())
      Head << "// " << RuntimeJumps.load()
           << " functions have runtime jumps. Targets beyond the shown cases "
              "are not followed.\n";
    if (Contradicted.load())
      Head << "// " << Contradicted.load()
           << " functions read an argument their prototypes do not have and "
              "are shown as their code reads.\n";
    if (Partial.load())
      Head << "// Partial listings: " << Partial.load()
           << ". See the instruction and path notes inside each function.\n";
    if (AssemblyExits.load())
      Head << "// Functions with unlifted far jumps preserved in assembly: "
           << AssemblyExits.load() << ".\n";
    if (AssemblyLeaves.load())
      Head << "// Assembly-only functions without lifted semantics: "
           << AssemblyLeaves.load() << ".\n";
    Head << (Signing.load() ? "// Pointer signing is left out: a pointer that "
                              "is signed, authenticated or stripped\n// is "
                              "written as the pointer.\n"
                            : "")
         << (Checks.load() ? "// " : "")
         << (Checks.load() ? Registers.LeftOutNote : "")
         << (Checks.load() ? "\n" : "") << "\n";
  }
  if (Apart) {
    Apart->Heading = std::move(Heading);
    if (CalledFunctions) {
      for (FastFunctionText &Page : Pages)
        if (Page.Entry == *Only)
          Apart->Functions.push_back(std::move(Page));
    } else {
      Apart->Functions = std::move(Pages);
    }
  } else {
    if (!Kept->spilled()) {
      size_t Bytes = Heading.size();
      for (const std::string &Function : Text)
        Bytes += Function.size();
      OS->reserveExtraSpace(Bytes);
    }
    *OS << Heading;
    if (llvm::Error E = Kept->write(Text, *OS))
      return E;
  }
  if (Stats) {
    Stats->Functions = Count;
    Stats->LeftOut = LeftOut;
    Stats->Contradicted = Contradicted;
    Stats->Instructions = Instructions;
    Stats->Operations = Operations;
    Stats->Evaluated = Evaluated;
    Stats->Rewritten = Rewritten;
  }
  return llvm::Error::success();
}

} // namespace

//===- FastExplore.h - Function exploration for the fast route -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Decodes and lifts the instructions one function reaches from its entry.
/// The decoder and the lifter are the default pipeline's; the walk is this
/// route's own and proves nothing: it follows direct transfers, stops at
/// other functions' entries, and keeps incomplete paths only for explicitly
/// requested listings. A machine instruction that runs under a
/// condition is two entries of the walk: the jump over it and what runs.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTEXPLORE_H
#define NEVERD_LIB_FAST_FASTEXPLORE_H

#include "AArch64/FastAArch64Templates.h"
#include "FastElements.h"
#include "FastOperation.h"
#include "X86/FastX64Templates.h"

#include "neverd/Common.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/support/ItemPacking.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Allocator.h"

#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace neverd {

struct BinaryImage;
struct ExceptionFunction;
class ExecutableCodeOwnerIndex;

namespace libc {
class NoReturnTargetIndex;
} // namespace libc

namespace fast {

struct RegisterModel;

/// Which foreground read a walk serves. A preview walks one local body
/// under a budget but makes no claim about the whole program.
enum class ViewRead : uint8_t { None, Independent, Callees, Preview };

/// How control leaves an instruction.
enum class Transfer : uint8_t {
  /// Falls through to the next instruction.
  None,
  /// Jumps to Target.
  Jump,
  /// Jumps to Target or falls through.
  ConditionalJump,
  /// Jumps to a computed address.
  IndirectJump,
  /// Returns to the caller.
  Return,
  /// Ends the path without a transfer the lifter models, such as a trap.
  Stop,
};

/// A place in a function that no instruction names, where a computed jump of
/// it goes on: a case of a jump table, or the one address the jump has.
struct WalkTarget {
  /// The jump.
  va_t From = 0;
  va_t Address = 0;
  /// The lowest bit of what the jump takes for the address, on a machine
  /// that has two instruction sets and may choose by it.
  bool LowBit = false;
};

/// One decoded instruction and the operations the lifter gave for it.
struct ExploredInstruction {
  va_t Address = 0;
  /// A direct jump's or call's destination; InvalidVA otherwise.
  va_t Target = InvalidVA;
  /// Its operations occupy one contiguous part of a chunk. For an
  /// immutable template First indexes the separate evaluation bits.
  union {
    uint32_t Chunk = 0;
    /// Shared lifts have no chunk. Keep their signed disp8/disp32 here.
    int32_t Displacement;
  };
  uint32_t First = 0;
  uint32_t Count = 0;
  uint16_t Size = 0;
  /// Where in it the instruction of its delay slot starts, for a transfer
  /// that carries the instruction after it along; zero for any other.
  uint16_t SlotAt = 0;
  Transfer Leaves = Transfer::None;
  /// Calls a function, directly at Target or through a computed address.
  bool Calls : 1 = false;
  /// The call does not come back: nothing after it belongs to this path.
  bool CallNeverReturns : 1 = false;
  /// The jump's Target is another function's entry.
  bool LeavesFunction : 1 = false;
  /// The next instruction is another function's entry, which this one falls
  /// into.
  bool FallsIntoEntry : 1 = false;
  /// It is the first part of a machine instruction that runs under a
  /// condition: the jump, one byte long, over the rest of the instruction,
  /// which is the entry after it.
  bool GuardsNext : 1 = false;
  /// It is a machine instruction that runs under a condition and has no
  /// test of its own: it comes right after one whose test also decides it,
  /// and that one's parts lead to it or past it.
  bool Joined : 1 = false;
  /// The jump it ends with is the walk's, to where the instructions that
  /// run with it go on: the machine instruction itself runs on.
  bool Threaded : 1 = false;
  /// What it calls returns with the module register as it found it.
  bool KeepsModule : 1 = false;
  /// Where the lifter's register stack started and ended for it, x87's
  /// TOP, as the instruction's operations now name its registers: the
  /// lifter names one by where it lies from the top, counting the top in
  /// the order the walk lifted the instructions, so a name holds for the
  /// order of the walk until rebaseX87Stack moves it to the order of
  /// control, and these with it.
  uint8_t StackIn : 3 = 0;
  uint8_t StackOut : 3 = 0;
  /// One of its operations is an intrinsic.
  uint8_t Intrinsic : 1 = 0;
  /// A listing-only instruction with no LowIR. A zero size denotes a
  /// diagnostic where there was no trustworthy instruction boundary.
  uint8_t Gap : 1 = 0;
  /// One of its operations names a register UsesUnfollowed is about, as a
  /// few of the instructions of a function that uses them do.
  bool NamesUnfollowed : 1 = false;
  /// A return: the bytes it takes off the stack beside the address it
  /// returns to.
  uint16_t Pops = 0;
  /// One-based number of a shared lift. The operations stay immutable.
  /// Address and Displacement supply any site-specific constants.
  uint16_t Template = 0;

  bool fallsThrough() const {
    return !CallNeverReturns && !FallsIntoEntry &&
           (Leaves == Transfer::None || Leaves == Transfer::ConditionalJump);
  }
  /// An independent page excludes these transfers even when evaluating the
  /// function later removes the corresponding statement.
  bool preventsIndependentRead() const {
    return Calls || LeavesFunction || FallsIntoEntry ||
           Leaves == Transfer::IndirectJump;
  }
};
// Every instruction a walk reads is one of these, copied and sorted:
// the flags above share a byte to make room for the chunk index.
static_assert(sizeof(ExploredInstruction) <= 40,
              "an explored instruction grew past forty bytes");

/// Keep each instruction's operations together without copying those of
/// earlier instructions whenever a large walk needs more storage. Only
/// chunks through Current belong to the walk. The rest are reused on demand.
class WalkOperations {
public:
  /// Keep the operations of one instruction or one part of a guarded
  /// instruction. Its range initially refers to the lifter's scratch space.
  void append(ExploredInstruction &Insn, llvm::ArrayRef<LowOp> Lifted);
  /// The same where every run of operations on the elements of a vector is
  /// kept as one.
  void appendRuns(ExploredInstruction &Insn, llvm::ArrayRef<LowOp> Lifted,
                  ElementRuns &Runs);
  /// Copy an address-independent sequence with its new instruction address.
  void appendTemplate(ExploredInstruction &Insn, llvm::ArrayRef<WalkOp> Ops);
  /// Bind once per walk. An extension must keep all prior references valid.
  bool bind(const LiftTemplates::Table &Table) {
    if (Templates != Table) {
      if (SharedSize)
        return false;
      Templates = Table;
    }
    return Templates != nullptr;
  }
  /// Retain a shared lift. No two occurrences share evaluation bits.
  bool use(ExploredInstruction &Insn, const LiftTemplates::Entry &Slot,
           int64_t Delta) {
    if (SharedSize > UINT32_MAX)
      return false;
    Insn.Displacement = static_cast<int32_t>(Delta);
    Insn.Template = Slot.Number;
    Insn.First = static_cast<uint32_t>(SharedSize);
    Insn.Count = static_cast<uint32_t>(Slot.Count);
    SharedSize += Insn.Count;
    return true;
  }
  llvm::ArrayRef<WalkOp> operator[](const ExploredInstruction &Insn) const {
    assert(Insn.First + Insn.Count <= (Insn.Template ? SharedSize : size()) &&
           "operations read after they were released");
    if (Insn.Template)
      return Templates->Lifts[Insn.Template - 1].ops();
    return llvm::ArrayRef<WalkOp>(Chunks[Insn.Chunk].Ops)
        .slice(Insn.First, Insn.Count);
  }
  /// Bind only the operand validated at publication.
  static WalkVar boundInput(const ExploredInstruction &Insn, const WalkOp &Op) {
    assert(Insn.Template && Op.Bind != WalkOp::Binding::None);
    if (Op.Bind == WalkOp::Binding::Immediate32)
      return NdVar::cst(static_cast<uint32_t>(Insn.Displacement), 4);
    if (Op.Bind == WalkOp::Binding::Target)
      return NdVar::cst(Insn.Target, Op.Inputs[0].Size);
    const bool PC = Op.Bind == WalkOp::Binding::NextPC;
    WalkVar V = Op.Inputs[PC ? 0 : 1];
    V.Offset = PC ? Insn.Address + Insn.Size
                  : static_cast<uint64_t>(Insn.Displacement);
    return V;
  }
  /// The operation \p Op of \p Insn as LowIR, with its address, its number
  /// and the operands that belong to the occurrence, as the emulator in
  /// neverd-fast-check replays it.
  LowOp expand(const ExploredInstruction &Insn, const WalkOp &Op) const {
    LowOp Copy = Op.expand();
    Copy.Addr = Insn.Address + (Op.InDelaySlot ? Insn.SlotAt : 0);
    Copy.Seq = static_cast<int>(&Op - (*this)[Insn].begin());
    if (Insn.Template && Op.Bind != WalkOp::Binding::None)
      Copy.Inputs[Op.Bind == WalkOp::Binding::Displacement ? 1 : 0] =
          boundInput(Insn, Op).expand();
    return Copy;
  }
  llvm::MutableArrayRef<WalkOp> edit(const ExploredInstruction &Insn) {
    assert(!Insn.Template);
    return llvm::MutableArrayRef<WalkOp>(Chunks[Insn.Chunk].Ops)
        .slice(Insn.First, Insn.Count);
  }
  /// Puts \p Ops in place of the operations of \p Run, instructions whose
  /// operations lie one after another in one chunk: the first holds them
  /// and the others none. False, changing nothing, where theirs do not lie
  /// so or \p Ops would not fit where they were.
  bool fuse(llvm::MutableArrayRef<ExploredInstruction> Run,
            llvm::ArrayRef<LowOp> Ops);
  /// A later instruction can change where a guarded part leads.
  void replaceLast(const ExploredInstruction &Insn, const LowOp &Op) {
    WalkOp &Last = edit(Insn).back();
    const bool InDelaySlot = Last.InDelaySlot;
    Last = WalkOp(Op, extraInputs(Op));
    Last.InDelaySlot = InDelaySlot;
  }
  /// Give every occurrence its own evaluation bits, even where two
  /// instructions refer to the same lift. The evaluator assigns these
  /// positions after each extension. Put shared lifts first so their offsets
  /// need no lookup in the arena of stored operations.
  size_t offset(const ExploredInstruction &Insn) const {
    if (Insn.Template)
      return Insn.First;
    return SharedSize + Chunks[Insn.Chunk].Base + Insn.First;
  }
  /// Template numbers are local to this reading.
  const LiftTemplates::Table &templates() const { return Templates; }
  size_t size() const { return SharedSize + storedSize(); }

  /// What pack() does not say of the operations: how many of them are shared
  /// lifts, how many chunks the others lie in, and how many inputs lie apart
  /// from those.
  struct Lying {
    size_t Shared;
    size_t Extra;
    uint32_t Chunks;
  };
  Lying lying() const;
  /// Adds the operations the walk holds itself to \p To, chunk by chunk, and
  /// the inputs that lie apart from them.
  void pack(packing::Packer &To) const;
  /// Takes up those pack() added next to what \p From gives back, of
  /// instructions that use the shared lifts of \p Table, in place of any it
  /// holds.
  void unpack(const Lying &As, packing::Unpacker &From,
              const LiftTemplates::Table &Table);
  /// What the operations the walk holds itself take.
  size_t storedBytes() const { return storedSize() * sizeof(WalkOp); }
  void clear() {
    // Release surplus chunks between functions. Reuse a small prefix
    // across the common short walks on each worker.
    if (Chunks.size() > limits::kRetainedWalkChunks)
      Chunks.resize(limits::kRetainedWalkChunks);
    SharedSize = 0;
    Extra.Reset();
    Current = 0;
    if (!Chunks.empty())
      Chunks.front().Ops.clear();
  }

private:
  struct Chunk {
    size_t Base = 0;
    std::vector<WalkOp> Ops;
  };
  llvm::ArrayRef<Chunk> chunksInUse() const {
    return llvm::ArrayRef(Chunks).take_front(Chunks.empty() ? 0 : Current + 1);
  }
  size_t storedSize() const {
    return Chunks.empty() ? 0
                          : Chunks[Current].Base + Chunks[Current].Ops.size();
  }
  std::vector<WalkOp> &start(ExploredInstruction &Insn, size_t Count);
  WalkVar *extraInputs(const LowOp &Op);
  llvm::BumpPtrAllocator Extra;
  LiftTemplates::Table Templates;
  size_t SharedSize = 0;
  std::vector<Chunk> Chunks;
  uint32_t Current = 0;
};

/// What a walk says of the function as a whole. All of it is plain data:
/// a member added here is cleared with the rest and copied with it.
struct WalkMarks {
  /// What the block the function starts with leaves in the frame pointer,
  /// as an offset from the entry stack pointer, where that is the word right
  /// below it, the one the caller's frame pointer is saved in; zero for any
  /// other function. Read from the operations as they are released.
  int64_t FrameBase = 0;
  /// How many operations the walk lifted, and how many of them were
  /// evaluated, counted as they are released.
  uint64_t Operations = 0;
  uint64_t Evaluated = 0;
  /// A listing can preserve an exact far transfer in assembly. Neither
  /// this nor overlapping instruction streams are used in summaries.
  bool AssemblyExit = false;
  bool OverlappingEntry = false;
  /// Distinct instruction starts reached on different paths share bytes.
  bool OverlappingStreams = false;
  /// A listing may read physical entry words when a register save does
  /// not establish a parameter list. Such a view supplies no call facts.
  bool ShowEntryRegisters = false;
  size_t MissingInstructions = 0;
  bool PushedArgumentBytesKnown = true;
  /// The processor enters the function below the error code of an exception
  /// (x64EntersBelowAnErrorCode()): on an aligned stack and on no return
  /// address, as the kernel starts a program.
  bool EntersBelowErrorCode = false;
  /// Whether only calls raise into the function's landing pads, as the
  /// personalities of C, C++, Objective-C and Rust have it. Those of Ada and
  /// D, and one not known, may enter them from a fault of any instruction of
  /// the guarded code, where a register need not hold what it held at the
  /// calls.
  bool LandingFromCallsOnly = false;
  /// An operation reads or writes a register the route does not follow.
  bool UsesUnfollowed = false;
  /// An operation reads or makes a floating value, or may, as a bitwise
  /// operation of a vector register; one is an intrinsic.
  bool Floating = false;
  bool Intrinsics = false;
  /// An operation writes a whole vector register.
  bool WritesVectors = false;
  /// The register cells below 64 the operations write, but for what a call
  /// returns, where the walk is told of the cells
  /// (FunctionExplorer::setRegisters()).
  uint64_t Writes = 0;
  /// The first stack register supplies a proven floating argument.
  bool TakesStackInput = false;
  /// An instruction whose stack inputs or continuation could not be
  /// established. A partial listing can stop before it on a separate arm.
  va_t UnprovedStackAt = InvalidVA;
  /// The first place a call comes back to that could not be read, and why
  /// (WalkPlaces::UnreadWhy): the walk stopped that path there. Whoever reads
  /// the function's values either finds that the call does not come back, and
  /// walks again with that said, or leaves the function out for this reason.
  va_t Unread = InvalidVA;
};

/// What a walk says of single places of the function, and why it is left
/// out. Most functions have none of this.
struct WalkPlaces {
  /// Only populated for a partial listing. A skipped scalar invalidates
  /// whole cells by register-file offset. A path end has no successor.
  struct Gap {
    std::string Reason;
    llvm::SmallVector<uint64_t, 2> Writes;
    /// An unplaced floating instruction may observe or change memory
    /// in addition to the named registers. Reason holds assembly only
    /// when the instruction bytes are immutable.
    bool OpaqueFloating = false;
    /// The undecoded suffix belongs in part to another entry. A prefix
    /// without statements can still anchor this diagnostic.
    bool CrossesEntry = false;
    /// A retry stops here before using an unproved stack position.
    bool StackBoundary = false;
  };
  llvm::DenseMap<va_t, Gap> Gaps;
  /// Proven runtime exits with a source worth recording at the transfer.
  llvm::DenseMap<va_t, std::string> RuntimeNotes;
  /// Where unwinding enters the function, as its exception tables name them:
  /// handlers and the places a handler resumes at. Ascending.
  std::vector<va_t> ExceptionEntries;
  /// Those of them the runtime enters with the frame the function set up,
  /// as 32-bit SEH enters an __except body. Ascending.
  std::vector<va_t> FrameEntries;
  /// Those of them that are landing pads of an Itanium table of call sites,
  /// each with code a call in which lands there: the runtime enters one with
  /// the exception object and its selector in the registers
  /// landingPadRegisters() names, and each register a call keeps as it held
  /// it at the call that threw. By pad, then by Begin.
  struct LandingRange {
    va_t Begin = 0;
    va_t End = 0;
    va_t Pad = 0;
  };
  std::vector<LandingRange> LandingRanges;
  /// The code a landing pad covers: the ranges of LandingRanges, joined
  /// where they meet or overlap, by Begin.
  std::vector<std::pair<va_t, va_t>> GuardedCode;
  /// Where the unwinder, entering a landing pad from a call at or past each
  /// address, takes this many bytes of arguments pushed for the call off the
  /// stack, as DWARF's GNU_args_size says; by address. Known unless the
  /// frame's description could not be read whole
  /// (WalkMarks::PushedArgumentBytesKnown).
  std::vector<std::pair<va_t, uint64_t>> PushedArgumentBytes;
  /// Listing only. Transfers missing a proved floating argument.
  llvm::DenseSet<va_t> MissingStackInputs;
  /// Why the function is left out. Partial listings keep reasons in Gaps.
  std::string Refusal;
  /// The original failure when the listing stops at a shared continuation.
  std::string SharedFailure;
  /// Listing only. No x87 value or depth is inferred after this failure.
  std::string FloatingFailure;
  /// The reader can display an exact assembly leaf even when the lifter
  /// cannot assign a calling convention to the machine interaction.
  struct AssemblyLeaf {
    const char *Mnemonic;
    va_t Return;
  };
  std::optional<AssemblyLeaf> Assembly;
  /// See WalkMarks::Unread.
  std::string UnreadWhy;
  /// Calls of functions found never to return that the walk went on after,
  /// to the code the compiler put after them.
  std::vector<va_t> FollowedCalls;

  bool empty() const {
    return Gaps.empty() && RuntimeNotes.empty() && ExceptionEntries.empty() &&
           FrameEntries.empty() && LandingRanges.empty() &&
           GuardedCode.empty() && PushedArgumentBytes.empty() &&
           MissingStackInputs.empty() && Refusal.empty() &&
           SharedFailure.empty() && FloatingFailure.empty() && !Assembly &&
           UnreadWhy.empty() && FollowedCalls.empty();
  }
  void clear() {
    Gaps.clear();
    RuntimeNotes.clear();
    ExceptionEntries.clear();
    FrameEntries.clear();
    LandingRanges.clear();
    GuardedCode.clear();
    PushedArgumentBytes.clear();
    MissingStackInputs.clear();
    Refusal.clear();
    SharedFailure.clear();
    FloatingFailure.clear();
    Assembly.reset();
    UnreadWhy.clear();
    FollowedCalls.clear();
  }
};

/// What a walk from one entry found.
struct ExploredFunction : WalkMarks, WalkPlaces {
  va_t Entry = 0;
  /// The instructions, by address.
  std::vector<ExploredInstruction> Instructions;
  /// The permutation used to order a dense walk also maps branch targets
  /// to instruction indices. Empty on ordered and sparse walks.
  std::vector<uint32_t> Starts;
  /// Their operations, in the order the walk lifted them. They are released
  /// before the text is written.
  WalkOperations Ops;
  /// The runs of instructions a model fused into their first one
  /// (RegisterModel::SettleGraph): its address and how many instructions.
  struct FusedRun {
    va_t Head;
    uint8_t Taken;
  };
  std::vector<FusedRun> FusedRuns;

  /// Sort by address, using the byte span of the start bitmap when dense.
  void orderInstructions(size_t Span);
  /// Look up an exact instruction start, or return UINT32_MAX.
  uint32_t indexOf(va_t Address) const;
  void clearInstructions() {
    Instructions.clear();
    Starts.clear();
    Ops.clear();
    FusedRuns.clear();
  }

  void clear() {
    Entry = 0;
    clearInstructions();
    static_cast<WalkMarks &>(*this) = {};
    WalkPlaces::clear();
  }
};

/// Walks functions of one image. Not shared between threads: each worker
/// owns one, with its decoder.
class FunctionExplorer {
public:
  /// \p SortedEntries holds every function entry of \p Image in ascending
  /// order; \p Owners and \p NoReturn are the image's code-owner and
  /// no-return indexes. All three outlive the explorer.
  FunctionExplorer(const BinaryImage &Image, llvm::ArrayRef<va_t> SortedEntries,
                   const ExecutableCodeOwnerIndex &Owners,
                   const libc::NoReturnTargetIndex &NoReturn);

  /// A disjoint table has at most one unwind record per listed entry.
  void setUnwindRecords(llvm::ArrayRef<const ExceptionFunction *> Records) {
    UnwindRecords = Records;
  }

  /// Whether a decoder for the image could be set up.
  bool ready() const { return Ready; }

  /// The run of the register file the route does not follow: a function
  /// with an operation on it is marked.
  void setUnfollowedRegisters(uint64_t Begin, uint64_t End) {
    UnfollowedBegin = Begin;
    UnfollowedEnd = End;
  }

  /// Has every run of operations on the elements of a vector kept as the one
  /// operation it is (ElementRuns).
  void keepElementRuns() { KeepsRuns = true; }
  /// The bytes of a whole vector register, which the walk notes writes of
  /// (WalkMarks::WritesVectors); zero where it need not.
  void setVectorBytes(unsigned Bytes) { VectorBytes = Bytes; }
  /// Has the walk note which cells of \p Model, which outlives the explorer,
  /// the operations write (WalkMarks::Writes).
  void setRegisters(const RegisterModel &Model) { Registers = &Model; }

  /// Has every instruction lifted where it lies, with no lift of the same
  /// bytes elsewhere taken for it: what a check of those holds them against.
  void liftEach() { ReusesLifts = false; }

  /// How the machine's code is walked: whether the image has code of more
  /// than one instruction mode and says which one an address is in;
  /// whether the lifter writes an instruction that runs under a condition
  /// as a jump over the rest of its own operations; and how many of the
  /// instructions after one the decoder reads in that one's light, which
  /// are then decoded right after it and in order. Null where none are.
  /// \p Flags and \p FlagsEnd bound the run of the register file that
  /// holds the flags such conditions test.
  /// \p Illegal gives the size of bytes the architecture promises to trap
  /// on, or zero.
  void setWalk(bool ByAddress, bool Guards,
               unsigned (*Followers)(InstructionMode Mode, const uint8_t *Bytes,
                                     unsigned Size),
               uint64_t Flags, uint64_t FlagsEnd,
               unsigned (*Illegal)(const uint8_t *Bytes,
                                   size_t Available) = nullptr) {
    IllegalInstruction = Illegal;
    ModeByAddress = ByAddress;
    GuardsInstructions = Guards;
    InstructionFollowers = Followers;
    FlagBegin = Flags;
    FlagEnd = FlagsEnd;
  }

  /// Says what a return instruction takes off the stack beside the address
  /// it returns to, from its bytes; null where returns take nothing.
  /// \p Next says whether an instruction only takes the address of the
  /// one after it, and \p Gives whether the code at an address only
  /// gives its caller the address it was called from, in a register;
  /// null where nothing does.
  /// \p Adds says that code adds the address of its call, which the call
  /// leaves in the register at \p Link, to the register instead.
  void setReturnPops(unsigned (*Pops)(const uint8_t *Bytes, unsigned Size),
                     bool (*Next)(const uint8_t *Bytes, unsigned Size),
                     bool (*Gives)(const BinaryImage &Image, va_t Target,
                                   uint64_t &Register),
                     bool Adds, uint64_t Link) {
    ReturnPops = Pops;
    TakesNextAddress = Next;
    ReturnsCallAddress = Gives;
    CallAddressAdds = Adds;
    LinkRegister = Link;
  }

  /// Says where a direct call or jump to an address goes, for a machine
  /// whose functions have more than one way in; null where it goes there.
  /// Linkage code on the way may store the register at \p Module of
  /// \p Bytes bytes \p Offset past the one at \p Stack, which the walk
  /// then writes out before the transfer.
  void setResolver(va_t (*Resolve)(const BinaryImage &Image, va_t Target,
                                   bool &SavesModule, bool &KeepsModule),
                   uint64_t Module, uint64_t Stack, int64_t Offset,
                   unsigned Bytes) {
    ResolveTarget = Resolve;
    ModuleRegisterAt = Module;
    StackRegisterAt = Stack;
    ModuleSaveOffset = Offset;
    ModuleBytes = static_cast<uint16_t>(Bytes);
  }

  /// The stubs of the image's imports, ascending; they outlive the
  /// explorer. A jump to one leaves the function, whether or not the stub
  /// is among the entries.
  void setImportStubs(llvm::ArrayRef<va_t> Stubs) { ImportStubs = Stubs; }
  /// The slots the stubs of ImageNames::StubSlots go through, and those of
  /// them that never return by their slot's name.
  void setStubSlots(const llvm::DenseMap<va_t, va_t> *Slots,
                    const llvm::DenseSet<va_t> *NeverReturning) {
    StubSlots = Slots;
    NeverReturningStubs = NeverReturning;
  }

  /// Functions of the image, by entry, that never return, beyond those the
  /// image's names say. The set outlives the explorer and does not change
  /// while it walks.
  void setAlsoNeverReturn(const llvm::DenseSet<va_t> *Entries) {
    AlsoNeverReturn = Entries;
    NoReturnTargets.clear();
  }

  /// Whether the walk goes on after a call that only those say never
  /// returns, where RegisterModel::FollowsInferredEnds says it may.
  void setFollowsInferredEnds(bool Follows) { FollowsInferredEnds = Follows; }
  /// Once the function's computed jumps are known, goes on to the code the
  /// compiler put after the calls whose paths the walks ended only because
  /// what they call was found never to return, where nothing else of the
  /// function reaches it, and walks it. Whether it went on after any.
  bool followInferredEnds(ExploredFunction &Function);

  /// A foreground page shares one instruction budget across all walks and
  /// records every inferred noreturn lookup, including walks that later fail.
  /// An independent summary can stop on the first transfer that rules it out.
  void setReadBudget(size_t *Budget, llvm::DenseSet<va_t> *Reads,
                     ViewRead Read = ViewRead::None) {
    InstructionBudget = Budget;
    NoReturnReads = Reads;
    Request = Read;
  }

  /// Called under the reading's storage lock after setting the budget.
  void shareTemplates(LiftTemplates::Table &Table,
                      std::optional<uint64_t> LocalBytes = std::nullopt) {
    if (!ReusesLifts)
      return;
    if (Image.Arch == Arch::AArch64)
      KernelTemplates.enable(Image, InstructionBudget, Table);
    else
      Templates.enable(Image, InstructionBudget, &Table, LocalBytes);
  }

  /// One reading's immutable image and stub bindings. Each listed entry
  /// has a dense index and a single answer shared across workers and passes.
  /// Whether a pass has proved more functions never return is separate.
  struct ReturnCache {
    enum Answer : uint8_t { Unknown, Unproved, Never };
    const llvm::DenseMap<va_t, size_t> &Index;
    std::vector<std::atomic<Answer>> Answers;

    explicit ReturnCache(const llvm::DenseMap<va_t, size_t> &Index)
        : Index(Index), Answers(Index.size()) {}
  };
  void shareReturns(ReturnCache &Cache) { SharedReturns = &Cache; }

  /// Only a listing can contain gaps. Summaries and independent checks
  /// must see the original failure, including on a repeated walk.
  void setListing(bool Enabled, bool StopAtSharedBoundary = false,
                  llvm::ArrayRef<va_t> Before = {},
                  bool AllowInteriorStackStops = false) {
    Listing = Enabled;
    StopAtSharedCode = StopAtSharedBoundary;
    InteriorStackStops = AllowInteriorStackStops;
    StackStops.assign(Before.begin(), Before.end());
    ReachedSharedCode = false;
  }
  bool reachedSharedCode() const { return ReachedSharedCode; }

  /// Walks the function at \p Entry into \p Function, replacing what it held.
  void explore(va_t Entry, ExploredFunction &Function);

  /// A direct call whose path a walk ended only because the function it
  /// calls was found never to return, and where the path would go on.
  struct InferredEnd {
    va_t Call = 0;
    va_t Next = 0;
    std::optional<InstructionMode> Mode;
  };
  /// Those of the last walk that followInferredEnds() has not looked at.
  llvm::ArrayRef<InferredEnd> inferredEnds() const { return InferredEnds; }
  /// Whether a walk of explore() can be taken up again by resume(): where one
  /// instruction mode serves the whole image, and nothing the decoder keeps
  /// from one instruction to the next was in use.
  bool resumes(const ExploredFunction &Function) const {
    return !ModeByAddress && !GuardsInstructions && !InstructionFollowers &&
           !Function.UsesUnfollowed;
  }
  /// Goes on with \p Function, which holds what a walk of explore() left of
  /// it, and \p Ends, what inferredEnds() were: it can be extended as after
  /// that walk.
  void resume(const ExploredFunction &Function,
              llvm::ArrayRef<InferredEnd> Ends);

  /// Whether a transfer through the constant slot \p Slot goes to something
  /// that never returns, by the image's names; and whether a call to
  /// \p Target does.
  bool neverReturnsThrough(va_t Slot);
  bool neverReturnsFrom(va_t Target, bool BoundModuleImport = false);

  /// The calls, by the address of their instruction and ascending, that
  /// the walks to come end a path at: the values of the function show such
  /// a call, through a register or through linkage code that reads one, to
  /// go to something that never returns, which the walk itself cannot
  /// see.
  void setEndingCalls(llvm::ArrayRef<va_t> Calls) {
    EndingCalls.assign(Calls.begin(), Calls.end());
  }

  /// The place in the function that the code at \p Target jumps to, where a
  /// direct jump is all that it is: a compiler that has the machine jump into
  /// a run of code puts one there for each case. The address of \p Target
  /// where it is anything else.
  va_t passesOnTo(const WalkTarget &Target);

  /// Continues the walk of the function last given to explore() from
  /// \p Targets, addresses inside it.
  void extend(ExploredFunction &Function, llvm::ArrayRef<WalkTarget> Targets);

  /// The part before the next independent function entry. A transfer to
  /// a shared suffix outside it does not establish a caller's convention.
  bool inEntryRange(va_t Target) const {
    return Target >= Current && Target < EntryBoundary;
  }

  /// Whether \p Address starts another function: an entry of the image that
  /// is neither this function's own nor a part the image gives to it.
  bool startsAnotherFunction(va_t Address);

private:
  void walk(ExploredFunction &Function);
  /// The cells below 64 that \p Ops write (WalkMarks::Writes).
  uint64_t cellsWritten(llvm::ArrayRef<WalkOp> Ops) const;
  /// Sets the bounds of the code around the entry the walk is at. \p After
  /// is the first listed entry past it.
  void bound(const va_t *After) {
    // Every path starting in [Entry, EntryBoundary) has the same
    // fall-through boundary. Only [Entry, NextEntry) is free of other
    // listed entries. A jump in that gap can still name an import stub.
    NextEntry = After == Entries.end() ? InvalidVA : *After;
    EntryBoundary = boundaryFrom(After);
  }
  /// Whether a known entry belongs to another function.
  bool separateEntry(va_t Address);
  /// Whether this walk has already started an instruction at \p Address.
  bool seen(va_t Address) const;
  /// Records that it starts one at \p Address, in \p Mode; false, with the
  /// mode of the earlier visit in \p Before, where it already did.
  bool visit(va_t Address, InstructionMode Mode, InstructionMode &Before);
  /// The mode that the jump to \p Target leaves the code there in, where the
  /// walk notes that of its jumps.
  std::optional<InstructionMode> modeAt(const WalkTarget &Target) const;
  /// Forgets the walk before and sets out on that of \p Function, with its
  /// entry given: the state no walk of a function shares with another's.
  void begin(const ExploredFunction &Function);
  /// Writes the instruction at index \p At, where it is a conditional jump to
  /// another function, as the jump there under a condition: the jump over the
  /// rest of it where the condition fails, and the rest, which leaves as any
  /// jump to a function does.
  void splitLeavingJump(ExploredFunction &Function, size_t At) const;
  /// Sets the decoder up for the image, as the route reads it.
  bool initDecoder();
  /// The first separate entry from \p Next onwards, or InvalidVA.
  va_t boundaryFrom(const va_t *Next);
  /// Makes [CodeBegin, CodeEnd) a run of code that holds \p Address, as the
  /// loader owns it; false when the address is not code with bytes.
  bool enterCode(va_t Address);

  const BinaryImage &Image;
  llvm::ArrayRef<va_t> Entries;
  llvm::ArrayRef<const ExceptionFunction *> UnwindRecords;
  llvm::ArrayRef<va_t> ImportStubs;
  const llvm::DenseMap<va_t, va_t> *StubSlots = nullptr;
  const llvm::DenseSet<va_t> *NeverReturningStubs = nullptr;
  std::vector<va_t> EndingCalls;
  const ExecutableCodeOwnerIndex &Owners;
  const libc::NoReturnTargetIndex &NoReturn;
  const llvm::DenseSet<va_t> *AlsoNeverReturn = nullptr;
  bool FollowsInferredEnds = false;
  uint64_t UnfollowedBegin = 0;
  uint64_t UnfollowedEnd = 0;
  /// The decoder's x87 TOP after the instruction lifted last, which no
  /// instruction but a lifted one changes.
  uint8_t StackTop = 0;
  Decoder Dec;
  X64Templates Templates;
  AArch64Templates KernelTemplates;
  /// Reused for one execution unit at a time, including any delay slot.
  std::vector<LowOp> Lifted;
  bool Ready = false;
  bool Listing = false;
  ViewRead Request = ViewRead::None;
  bool StopAtSharedCode = false;
  bool InteriorStackStops = false;
  /// Boundaries to stop at before executing the disputed instruction.
  llvm::SmallVector<va_t, 2> StackStops;
  bool stopsBeforeStackUse(va_t Address) const;
  bool ReachedSharedCode = false;
  /// The image has code of more than one instruction mode, and says which
  /// one an address is in.
  bool ModeByAddress = false;
  /// Of such an image, each computed jump of the walk by its address: the
  /// mode it is in, and what decides the mode of the code it leads to.
  llvm::SmallDenseMap<va_t,
                      std::pair<InstructionMode, LowInstructionTargetMode>, 4>
      JumpModes;
  /// The lifter writes an instruction that runs under a condition as a
  /// jump over the rest of its own operations.
  bool GuardsInstructions = false;
  bool KeepsRuns = false;
  unsigned VectorBytes = 0;
  const RegisterModel *Registers = nullptr;
  bool ReusesLifts = true;
  ElementRuns Runs;
  va_t (*ResolveTarget)(const BinaryImage &Image, va_t Target,
                        bool &SavesModule, bool &KeepsModule) = nullptr;
  uint64_t ModuleRegisterAt = 0;
  uint64_t StackRegisterAt = 0;
  int64_t ModuleSaveOffset = 0;
  uint16_t ModuleBytes = 0;
  unsigned (*IllegalInstruction)(const uint8_t *Bytes,
                                 size_t Available) = nullptr;
  unsigned (*ReturnPops)(const uint8_t *Bytes, unsigned Size) = nullptr;
  bool (*TakesNextAddress)(const uint8_t *Bytes, unsigned Size) = nullptr;
  bool (*ReturnsCallAddress)(const BinaryImage &Image, va_t Target,
                             uint64_t &Register) = nullptr;
  bool CallAddressAdds = false;
  uint64_t LinkRegister = 0;
  unsigned (*InstructionFollowers)(InstructionMode Mode, const uint8_t *Bytes,
                                   unsigned Size) = nullptr;
  uint64_t FlagBegin = 0;
  uint64_t FlagEnd = 0;
  /// Instructions under one condition or its opposite, each right after
  /// the one before, while none of them changes the flags or calls: only
  /// the first is tested.
  static constexpr size_t NoPart = ~size_t(0);
  struct {
    /// Whether the instruction that comes next may still join it.
    bool Open = false;
    /// By the state of the flags, as flagTable() numbers them: whether the
    /// first instruction is jumped over.
    uint16_t Skips = 0;
    /// Among the instructions: the jump over the first; then the last
    /// that runs where the first is jumped over and the last that runs
    /// where it runs, NoPart for none.
    size_t Guard = 0;
    size_t Last[2] = {NoPart, NoPart};
    /// The address after the last instruction of the run.
    va_t End = 0;
  } Run;
  /// How many instructions the decoder still reads in the light of an
  /// earlier one, and where the next of them is.
  unsigned Following = 0;
  va_t FollowedAt = 0;
  /// The run of code the last instruction lay in: most lie in the same one.
  /// CodeBytes holds the bytes from CodeBase up to CodeLimit.
  va_t CodeBegin = 0;
  va_t CodeEnd = 0;
  va_t CodeBase = 0;
  va_t CodeLimit = 0;
  const uint8_t *CodeBytes = nullptr;
  /// The function being walked, and for each entry of the image a jump of
  /// it has named, whether the image gives that part to the function.
  va_t Current = 0;
  const std::vector<va_t> *CurrentExceptionEntries = nullptr;
  llvm::DenseMap<va_t, bool> OwnedParts;
  /// The next listed entry, and the first one belonging to a different
  /// function. An intervening entry can be a fragment or an exception pad.
  va_t NextEntry = InvalidVA;
  va_t EntryBoundary = InvalidVA;
  /// Instruction starts near the entry when every path uses the same
  /// mode. Other addresses need the full map.
  std::vector<uint64_t> SeenWords;
  llvm::DenseMap<va_t, InstructionMode> Seen;
  struct PathEntry {
    va_t Address;
    std::optional<InstructionMode> Incoming;
  };
  llvm::SmallVector<PathEntry, 64> Pending;
  /// Answers of the no-return index, which serves some under a lock.
  size_t *InstructionBudget = nullptr;
  llvm::DenseSet<va_t> *NoReturnReads = nullptr;
  ReturnCache *SharedReturns = nullptr;
  llvm::DenseMap<va_t, bool> NoReturnTargets;
  llvm::DenseMap<va_t, bool> NoReturnSlots;
  llvm::SmallVector<InferredEnd, 4> InferredEnds;
  /// Whether the image's names say \p Target never returns.
  bool neverReturnsByImage(va_t Target);
  /// The words the function's instructions read by an offset from the
  /// program counter, which the walks of the function remember, and
  /// whether one is at \p At, or at \p Cur at once or past the filler that
  /// aligns it.
  llvm::SmallVector<std::pair<va_t, va_t>, 8> Literals;
  bool inLiteral(va_t At) const;
  bool literalAt(va_t Cur, InstructionMode Mode) const;
  /// Whether \p Address holds what pads code out to the next function: no-ops
  /// up to a trap, bytes that are no code or the end of the code, and with
  /// \p UpToKnown up to another function's entry or code the walk reached
  /// otherwise, which a compiler aligns with them; or a trap itself.
  bool fillerAt(va_t Address, std::optional<InstructionMode> Mode,
                bool UpToKnown);
};

} // namespace fast
} // namespace neverd

#endif // NEVERD_LIB_FAST_FASTEXPLORE_H

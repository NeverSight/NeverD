//===- RegistrationDisplayFrame.cpp - x86 SEH in the decompile view -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The decompile view of an x86 SEH frame defers the native registration
/// proofs, so nothing else says which scope each stretch of code runs under or
/// how control moves between the function and its handlers.  The code does:
///
/// - It stores the try level into its frame before it enters and after it
///   leaves each `__try`, and `_local_unwind4(cookie, frame, stop)` or
///   `_local_unwind2(frame, stop)` leaves the level at `stop`, having run the
///   finally handlers on the way.  A runtime entry to a handler or filter runs
///   at the level enclosing the scope.
/// - A `__finally` is one body inside the function, entered by the runtime at
///   its handler and on the normal path by a `call`.  It returns with a `ret`
///   its own frame stays through; a `ret` after the frame pointer goes back
///   leaves the function, as a `return` in a `__finally` compiles to.  A body
///   only that way never returns to its `call`, and what follows the `call` is
///   then not what runs next.
/// - An `__except` handler starts with `mov esp, [ebp + k]` since the runtime
///   enters it on its own stack.  Where the prologue is the slot's only writer,
///   what comes back is a constant distance from EBP, the one register the
///   runtime restores.
///
//===----------------------------------------------------------------------===//

#include "RegistrationDisplayFrame.h"

#include "OutlinedFilterFrame.h"
#include "RegistrationABIPrivate.h"
#include "RegistrationAddress.h"
#include "RegistrationBorrowedCall.h"

#include "neverd/Limits.h"
#include "neverd/ir/RegistrationDisplay.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/ir/low/LowMaskedMerges.h"
#include "neverd/ir/low/RegistrationABI.h"
#include "neverd/ir/low/SEHLocalUnwindProtocol.h"
#include "neverd/ir/low/SourceFrameAnalysis.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/COFF/COFFSEH4Entry.h"
#include "neverd/loader/COFF/RuntimeProviders.h"
#include "neverd/loader/ExceptionFunction.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <compare>
#include <initializer_list>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd::x86_registration {

namespace {

using Location = std::pair<VnodeSpace, uint64_t>;

Location locationOf(const NdVar &V) { return {V.Space, V.Offset}; }

int64_t signedValue(const NdVar &V) {
  return V.Size >= 8 ? static_cast<int64_t>(V.Offset)
                     : llvm::SignExtend64(V.Offset, V.Size * 8);
}

/// The value of \p Op's output as a distance from a base some of \p Known
/// holds, through what an address computation goes through.
std::optional<int64_t> distanceOf(const LowOp &Op,
                                  const std::map<Location, int64_t> &Known) {
  auto Read = [&](const NdVar &V) -> std::optional<int64_t> {
    const auto It = Known.find(locationOf(V));
    return It == Known.end() ? std::nullopt
                             : std::optional<int64_t>(It->second);
  };
  switch (Op.Opcode) {
  case NdOp::COPY:
  case NdOp::INT_ZEXT:
    return Op.NumInputs == 1 ? Read(Op.Inputs[0]) : std::nullopt;
  case NdOp::SUBBYTES:
    return Op.NumInputs == 2 && Op.Inputs[1].isConst() && !Op.Inputs[1].Offset
               ? Read(Op.Inputs[0])
               : std::nullopt;
  case NdOp::INT_ADD:
  case NdOp::INT_SUB: {
    if (Op.NumInputs != 2 || !Op.Inputs[1].isConst())
      return std::nullopt;
    const auto Base = Read(Op.Inputs[0]);
    if (!Base)
      return std::nullopt;
    const int64_t Step = signedValue(Op.Inputs[1]);
    return Op.Opcode == NdOp::INT_ADD ? *Base + Step : *Base - Step;
  }
  default:
    return std::nullopt;
  }
}

void note(const LowOp &Op, std::map<Location, int64_t> &Known) {
  if (Op.Output.Size == 0 || (!Op.Output.isReg() && !Op.Output.isTemp()))
    return;
  if (const auto Distance = distanceOf(Op, Known))
    Known[locationOf(Op.Output)] = *Distance;
  else
    Known.erase(locationOf(Op.Output));
}

/// Notes in \p Indexed what \p Op makes of a distance in \p Known and an
/// unknown number, or of such a sum and a constant.
void noteIndexed(const LowOp &Op, const std::map<Location, int64_t> &Known,
                 std::map<Location, int64_t> &Indexed) {
  if (Op.Output.Size == 0 || (!Op.Output.isReg() && !Op.Output.isTemp()))
    return;
  std::optional<int64_t> Sum = distanceOf(Op, Indexed);
  if (!Sum && Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2)
    for (const unsigned K : {0u, 1u}) {
      const NdVar &Index = Op.Inputs[1 - K];
      const auto Base = Known.find(locationOf(Op.Inputs[K]));
      if (Base != Known.end() && !Index.isConst() &&
          !Known.count(locationOf(Index)))
        Sum = Base->second;
      if (const auto It = Indexed.find(locationOf(Op.Inputs[K]));
          It != Indexed.end())
        Sum = It->second;
    }
  if (Sum)
    Indexed[locationOf(Op.Output)] = *Sum;
  else
    Indexed.erase(locationOf(Op.Output));
}

bool isCall(const LowOp &Op) {
  return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
}

bool isFlag(const NdVar &V) {
  return V.isReg() && V.Offset >= x86reg::CF && V.Offset <= x86reg::DF;
}

/// Whether \p V is the register \p Reg or a part of it.
bool overlaps(const NdVar &V, const NdVar &Reg) {
  return V.isReg() && V.Offset < Reg.Offset + Reg.Size &&
         Reg.Offset < V.Offset + V.Size;
}

/// Whether \p Op writes any part of \p Reg.
bool writes(const LowOp &Op, const NdVar &Reg) {
  return overlaps(Op.Output, Reg);
}

/// Whether \p Op is `wait`, which writes no register and no memory.
bool isWait(const LowOp &Op) {
  return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 1 &&
         Op.Inputs[0].isConst() &&
         Op.Inputs[0].Offset == static_cast<uint64_t>(Intrinsic::X87Wait);
}

/// A value a register can be known to hold.
struct Held {
  enum class Kind : uint8_t {
    Constant,
    /// The address \p At bytes from the frame pointer.
    FrameAddress,
    /// What the loader left in the import slot at \p At.
    ImportSlot,
    /// What the frame word \p At bytes from the frame pointer holds.
    FrameWord,
  };
  Kind What = Kind::FrameWord;
  int64_t At = 0;
  /// What a constant, or an import slot's address, stands for.
  ConstantAddressProvenance Provenance = ConstantAddressProvenance::Unknown;
  uint64_t AddressOwnerVA = InvalidVA;

  static Held word(int64_t At) { return {Kind::FrameWord, At}; }
  static constexpr Held frameAddress(int64_t At) {
    return {Kind::FrameAddress, At};
  }
  static Held constant(const NdVar &V) {
    return {Kind::Constant, int64_t(static_cast<uint32_t>(V.Offset)),
            V.Provenance, V.AddressOwnerVA};
  }

  bool isWord() const { return What == Kind::FrameWord; }
  /// The constant, or the import slot's address.
  NdVar asConstant() const {
    return {VnodeSpace::CONST, static_cast<uint64_t>(At), sizeof(uint32_t),
            Provenance, AddressOwnerVA};
  }

  auto operator<=>(const Held &) const = default;
};

/// The frame's own address, which only a routine that is part of the function
/// is handed.
constexpr Held OwnFrame = Held::frameAddress(0);

void erase(LowOp &Op) {
  const va_t Address = Op.Addr;
  const int Seq = Op.Seq;
  Op = LowOp{};
  Op.Addr = Address;
  Op.Seq = Seq;
}

using registration_display::RuntimeFrameAboveRecord;
/// Where `__SEH_prolog4` saves the stack pointer, from the frame pointer.
constexpr int64_t kSavedStackSlot = -24;
/// The most clang-cl's prologue pushes after setting EBP: EBX, EDI and ESI.
constexpr int64_t kMaxRuntimeFrameBias = 12;

/// What an instruction changes the try level to.  The instruction goes, so what
/// it runs under does not matter: the level changes where it starts.
struct LevelChange {
  int32_t Level = 0;
  uint8_t Width = sizeof(int32_t);

  /// \p Level after the change, whose narrow form keeps the bytes it leaves.
  int32_t applyTo(int32_t Before) const {
    if (Width >= sizeof(int32_t))
      return Level;
    const uint32_t Mask = (uint32_t(1) << (Width * 8)) - 1;
    return static_cast<int32_t>((static_cast<uint32_t>(Before) & ~Mask) |
                                (static_cast<uint32_t>(Level) & Mask));
  }
};

class DisplayFrame {
public:
  DisplayFrame(LowFunc &Func, const BinaryImage *Image)
      : Func(Func), Image(Image), EH(*Func.ExceptionMetadata),
        Chain(*EH.Registration), SP(NdVar::reg(x86reg::RSP, sizeof(uint32_t))),
        FP(NdVar::reg(x86reg::RBP, sizeof(uint32_t))) {
    for (LowBlock &Block : Func.Blocks) {
      ById.emplace(Block.Id, &Block);
      ByStart.emplace(Block.StartAddr, &Block);
    }
  }

  void run() {
    // Bound the byte index before changing any handler entry or prologue.
    for (const auto &Block : Func.Blocks)
      for (const auto &Op : Block.Ops) {
        if (Op.Opcode == NdOp::LOAD &&
            (Op.NumInputs != 1 || !chargeAccess(Op.Output.Size)))
          return;
        if (Op.Opcode == NdOp::STORE &&
            (Op.NumInputs != 2 || !chargeAccess(Op.Inputs[1].Size)))
          return;
      }
    readSharedPrologue();
    if (!readsLikeItsRuntime())
      return;
    // The loader's bound stops at what looks like padding, as a `__debugbreak`
    // in a handler does; the blocks say how far the code runs.
    for (const LowBlock &Block : Func.Blocks)
      Func.ExceptionMetadata->CodeRange.End =
          std::max(Func.ExceptionMetadata->CodeRange.End, Block.EndAddr);
    popImportArguments();
    restoreStackPointers();
    const std::set<int> RanBefore = runByEntries();
    // A `__finally` that reloads the stack pointer has left its clause, as
    // `goto` or `return` out of it does, and what follows is the function's.
    for (const va_t Reload : StackReloads)
      if (const LowBlock *Block = Func.blockFor(Reload))
        if (const auto [It, New] = ClauseEnds.try_emplace(Block->Id, Reload);
            !New)
          It->second = std::min(It->second, Reload);
    readFinallyBodies();
    readOutlinedBodies();
    dropWhatRanOnlyPastACall(RanBefore);
    readInteriorCalls();
    readLevelStores();
    readLocalUnwinds();
    moveLevelChangesToCalls();
    if (!readLevels())
      return;
    // Prove each exit against the instructions that run before the call.
    // A saved register may need a synthetic frame load at the call site.
    // That capture models a load inside the finally, not a separate
    // faulting instruction that can bypass it.
    const auto FilterRuns = readOwners();
    readWaysOut(FilterRuns);
    if (!reloadFinallyRegisters())
      return;
    writeStretches();
    Func.RegistrationStates->Display = std::move(Facts);
  }

private:
  LowFunc &Func;
  const BinaryImage *Image;
  const ExceptionFunction &EH;
  const RegistrationChainInfo &Chain;
  const NdVar SP;
  const NdVar FP;
  std::map<int, LowBlock *> ById;
  std::map<va_t, LowBlock *> ByStart;
  std::map<va_t, LevelChange> Changes;
  /// Those of them a local unwind makes, which has run the bodies on its way.
  std::set<va_t> UnwoundTo;
  std::map<int, std::set<int32_t>> LevelsIn;
  std::map<int, va_t> Owners;
  std::optional<uint64_t> NextTemporary;
  /// Where each block's stack reload is.
  std::map<int, va_t> ClauseEnds;
  /// Where the function reloads the stack pointer it saved, as it does to go on
  /// from a handler.
  std::set<va_t> StackReloads;
  /// Where `__SEH_prolog4` left the stack pointer, from the frame pointer: what
  /// it saves in the frame for a handler to reload.
  std::optional<int64_t> SharedSave;
  /// How far below the frame's EBP the runtime's is.
  int64_t RuntimeBias = 0;
  const NdVar LocalBase = NdVar::reg(x86reg::RSI, sizeof(uint32_t));
  std::set<uint64_t> InstallerAliases;
  /// A place for the private local area in the source frame. Padding
  /// between that area and the saved registers varies at run time.
  std::optional<int64_t> LocalOffset;
  size_t AccessBudget = limits::kMaxRegistrationEHStateWork;

  /// The blocks of the filters clang-cl compiled to functions of their own, in
  /// which EBP is not this frame's, and what those do with this frame.
  std::set<int> FilterBlocks;
  /// Frame accesses made by filters and by leaves borrowing local storage.
  std::vector<OutlinedFilterUse> IndirectUses;
  /// The blocks that call `__SEH_epilog4`.
  std::set<int> Epilogues;
  /// What the frame's `__finally` scopes run.
  struct FinallyBody {
    va_t Root = 0;
    std::set<int> Blocks;
    /// The union of the blocks' half-open address ranges. Calls can enter a
    /// body's interior, including an overlapping instruction stream.
    std::vector<ExceptionAddressRange> Ranges;
    const LowBlock *SingleBlock = nullptr;
    bool Back = false;
    /// The blocks with a `call` of this body, on the normal path.
    std::vector<LowBlock *> Calls;
    /// Those calls of the function clang-cl made of it that say the scope was
    /// left normally, by address.
    std::set<va_t> Outlined;

    bool contains(va_t Address) const {
      if (SingleBlock)
        return Address >= SingleBlock->StartAddr &&
               Address < SingleBlock->EndAddr;
      const auto After =
          std::upper_bound(Ranges.begin(), Ranges.end(), Address,
                           [](va_t At, const ExceptionAddressRange &Range) {
                             return At < Range.Begin;
                           });
      return After != Ranges.begin() && std::prev(After)->contains(Address);
    }
  };
  std::vector<FinallyBody> Bodies;
  /// What is known of the values a register holds: the set, or nothing yet,
  /// which a way in that has not been reached leaves (any value).
  using HeldValues = std::optional<std::set<Held>>;
  /// The answers of valuesLeftBy, by the body, the operation of its first block
  /// a call runs it from, the register and what it held at the call: good until
  /// the code or what is known of the calls changes.
  using LeftKey = std::tuple<va_t, size_t, Location, HeldValues>;
  mutable std::map<LeftKey, HeldValues> Left;
  /// The bodies whose answer is being worked out.
  mutable std::set<va_t> Leaving;
  RegistrationDisplayFacts Facts;

  /// The blocks \p First runs through ordinary edges, short of \p Stop.
  /// A temporary no operation names yet.
  uint64_t nextTemporary() {
    if (!NextTemporary) {
      NextTemporary = 0;
      for (const LowBlock &Block : Func.Blocks)
        for (const LowOp &Op : Block.Ops) {
          if (Op.Output.isTemp())
            NextTemporary = std::max(*NextTemporary, Op.Output.Offset + 1);
          for (unsigned K = 0; K < Op.NumInputs; ++K)
            if (Op.Inputs[K].isTemp())
              NextTemporary = std::max(*NextTemporary, Op.Inputs[K].Offset + 1);
        }
    }
    return (*NextTemporary)++;
  }

  bool chargeAccess(uint16_t Bytes) {
    if (!Bytes || Bytes > AccessBudget)
      return false;
    AccessBudget -= Bytes;
    return true;
  }

  std::set<int> reachedFrom(int First, const std::set<int> &Stop = {},
                            const std::map<int, va_t> *Ends = nullptr) const {
    std::set<int> Reached;
    std::vector<int> Work{First};
    while (!Work.empty()) {
      const int Id = Work.back();
      Work.pop_back();
      if (Stop.count(Id) || !Reached.insert(Id).second)
        continue;
      if (Ends && Ends->count(Id))
        continue;
      if (const auto It = ById.find(Id); It != ById.end())
        Work.insert(Work.end(), It->second->Succs.begin(),
                    It->second->Succs.end());
    }
    return Reached;
  }

  /// Whether lowering the call of the import at \p Slot pops its arguments, as
  /// it does for every routine with a Windows API prototype.
  bool popsByItsPrototype(va_t Slot) const {
    for (const Import &Entry : Image->Imports)
      if (Entry.IATAddr == Slot) {
        const libc::LibCPrototype *Prototype =
            libc::libcPrototype(Entry.Name, Image->abiFormat());
        return Prototype && Prototype->Winapi && !Prototype->Variadic &&
               Prototype->ParamCount;
      }
    return false;
  }

  /// A stdcall import pops what the caller pushed, which the other way to the
  /// code after a `__try`, through its handler, knows from the saved stack
  /// pointer.  Without this the two disagree where the stack pointer is.
  void popImportArguments() {
    if (!Image)
      return;
    for (LowBlock &Block : Func.Blocks)
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        const LowOp &Op = Block.Ops[I];
        if (Op.Opcode != NdOp::INDIR_CALL || Op.NumInputs != 1 ||
            !Op.Inputs[0].isConst() || Op.Inputs[0].Size != sizeof(uint32_t))
          continue;
        const auto Pop = registration_abi::checkedRegistrationImportStackPop(
            *Image, Op.Inputs[0].Offset);
        if (!Pop || !*Pop || popsByItsPrototype(Op.Inputs[0].Offset))
          continue;
        LowOp Adjust = Op;
        Adjust.Opcode = NdOp::INT_ADD;
        Adjust.NumInputs = 0;
        Adjust.Output = SP;
        Adjust.addInput(SP);
        Adjust.addInput(NdVar::scalar(*Pop, sizeof(uint32_t)));
        Block.Ops.insert(Block.Ops.begin() + static_cast<ptrdiff_t>(I) + 1,
                         Adjust);
        ++I;
      }
  }

  /// At /O1 and /O2 a frame calls `__SEH_prolog4` to build itself and
  /// `__SEH_epilog4` to take itself down.  Neither returns to code the ordinary
  /// call effects describe, so the two calls become what they do to the frame.
  void readSharedPrologue() {
    if (!Image)
      return;
    const auto Prologue = coff_loader::getX86SEH4PrologueShape(*Image, EH);
    if (!Prologue)
      return;
    for (LowBlock &Block : Func.Blocks)
      for (LowOp &Op : Block.Ops) {
        if (Op.Opcode != NdOp::CALL)
          continue;
        if (Op.Addr == Prologue->CallVA) {
          // ESP at the first push is where EBP goes: the helper leaves the
          // saved EBP there, in the slot of the first argument it took.
          bool FirstPush = true;
          for (LowOp &Before : Block.Ops) {
            if (&Before == &Op)
              break;
            if (Before.Opcode != NdOp::STORE)
              continue;
            erase(Before);
            if (FirstPush) {
              Before.Opcode = NdOp::COPY;
              Before.Output = FP;
              Before.addInput(SP);
            }
            FirstPush = false;
          }
          LowOp Stack = Op;
          Stack.Opcode = NdOp::INT_ADD;
          Stack.NumInputs = 0;
          Stack.Output = SP;
          Stack.addInput(FP);
          Stack.addInput(NdVar::scalar(
              static_cast<uint64_t>(int64_t(Prologue->PostCallStackOffset)),
              sizeof(uint32_t)));
          Op = Stack;
          SharedSave = int64_t(Prologue->PostCallStackOffset);
          continue;
        }
        if (Op.NumInputs != 1 || !Op.Inputs[0].isConst() ||
            !coff_loader::getX86SEH4EpilogueShape(*Image, EH, *Prologue,
                                                  Op.Addr))
          continue;
        // The frame comes down and the `ret` after it leaves the function.
        LowOp Stack = Op;
        Stack.Opcode = NdOp::INT_ADD;
        Stack.NumInputs = 0;
        Stack.Output = SP;
        Stack.addInput(FP);
        Stack.addInput(NdVar::scalar(4, sizeof(uint32_t)));
        Op = Stack;
        Epilogues.insert(Block.Id);
      }
  }

  /// A write of the prologue: where it lands, from the entry stack pointer, and
  /// whether it saves a register the function has not touched.
  struct PrologueStore {
    LowOp *Op;
    int64_t Slot;
    bool SavesRegister;
  };

  /// Distances from the stack pointer at entry after the prologue, up to its
  /// first call.  Installing the record ends a block; what runs straight on is
  /// still the prologue.  \p Builds gets the writes before the record goes into
  /// FS:[0], and \p Installed its address.
  std::map<Location, int64_t>
  walkPrologue(std::map<int64_t, int64_t> &Saved,
               std::vector<PrologueStore> &Builds, va_t &Installed,
               std::optional<int64_t> &InstalledRecord,
               std::optional<int64_t> &InstalledStack) {
    std::map<Location, int64_t> Known{{locationOf(SP), 0}};
    const auto First = ByStart.find(Func.Entry);
    std::set<const LowBlock *> Walked;
    std::set<Location> Written;
    Installed = 0;
    for (LowBlock *Block = First == ByStart.end() ? nullptr : First->second;
         Block && Walked.insert(Block).second;) {
      for (LowOp &Op : Block->Ops) {
        // Straight on from a frame without a call runs into its epilogue.
        if (isCall(Op) || (Op.Output == FP && Known.count(locationOf(FP))))
          return Known;
        if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2) {
          if (!Installed &&
              Op.MemoryAddressSpace != NdMemoryAddressSpace::Default) {
            Installed = Op.Addr;
            if (LocalOffset)
              for (const auto Reg : {x86reg::RAX, x86reg::RCX, x86reg::RDX,
                                     x86reg::RBX, x86reg::RDI})
                if (Known.count(locationOf(NdVar::reg(Reg, sizeof(uint32_t)))))
                  InstallerAliases.insert(Reg);
            if (const auto Record = Known.find(locationOf(Op.Inputs[1]));
                Record != Known.end())
              InstalledRecord = Record->second;
            if (const auto Stack = Known.find(locationOf(SP));
                Stack != Known.end())
              InstalledStack = Stack->second;
            continue;
          }
          const auto Address = Known.find(locationOf(Op.Inputs[0]));
          if (Address == Known.end())
            continue;
          const auto Value = Known.find(locationOf(Op.Inputs[1]));
          if (Value != Known.end())
            Saved[Address->second] = Value->second;
          if (!Installed)
            Builds.push_back({&Op, Address->second,
                              Op.Inputs[1].isReg() &&
                                  !Written.count(locationOf(Op.Inputs[1]))});
          continue;
        }
        if (Op.Output.isReg())
          Written.insert(locationOf(Op.Output));
        if (LocalOffset && Op.Addr == Chain.RealignedFrame->DefinitionVA &&
            Op.Output == LocalBase && Known.count(locationOf(FP)))
          Known[locationOf(SP)] = Known.at(locationOf(FP)) + *LocalOffset;
        note(Op, Known);
      }
      const auto Next = Block->Succs.size() == 1
                            ? ById.find(Block->Succs.front())
                            : ById.end();
      Block = Next == ById.end() ? nullptr : Next->second;
    }
    return Known;
  }

  /// A direct access can carry its PE32 address through an instruction-local
  /// copy and zero extension. Check the complete range and its permissions
  /// independently of the value being stored or read.
  bool accessesImage(const LowBlock &Block, const LowOp &Op,
                     size_t &Work) const {
    const bool Write = Op.Opcode == NdOp::STORE;
    if (!Image || (!Write && Op.Opcode != NdOp::LOAD) ||
        Op.NumInputs != (Write ? 2 : 1) ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Op.MemoryOrdering != NdMemoryOrdering::None)
      return false;
    NdVar Value = Op.Inputs[0];
    const LowOp *At = &Op;
    const auto Unwrap = [&](NdOp Opcode) {
      if (At == Block.Ops.data())
        return false;
      --At;
      if (At->Addr != Op.Addr || At->Opcode != Opcode || At->NumInputs != 1 ||
          At->Output != Value || !Value.isTemp())
        return false;
      Value = At->Inputs[0];
      return true;
    };
    if (Value.isTemp()) {
      if (At != Block.Ops.data() && (At - 1)->Opcode == NdOp::INT_ZEXT &&
          (Value.Size != sizeof(uint64_t) || !Unwrap(NdOp::INT_ZEXT) ||
           Value.Size != sizeof(uint32_t)))
        return false;
      const auto Width = Value.Size;
      if (!Unwrap(NdOp::COPY) || Value.Size != Width)
        return false;
    }
    const auto Address = registration_state::imageAddressConstant(Value);
    const auto Size = Write ? Op.Inputs[1].Size : Op.Output.Size;
    return Address && registration_abi::hasSEHCallbackImageMemory(
                          *Image, *Address, Size, Write, Work);
  }

  /// A private pointer installed before the first try level becomes active.
  /// A checked callee can store another private address into the same word.
  /// Retain both targets because an exception may precede that store.
  struct PrivatePointer {
    struct Update {
      int64_t Target;
      std::set<va_t> Calls;
      bool Callback = false;
    };
    int64_t Slot;
    int64_t Target;
    bool Tested = false;
    std::optional<Update> Replacement = std::nullopt;
    std::vector<OutlinedFilterUse> Accesses = {};
    std::set<va_t> CalleeReads = {};

    bool touches(int64_t At, uint16_t Bytes) const {
      return At < Slot + int64_t(sizeof(uint32_t)) && Slot < At + Bytes;
    }

    bool changedBy(va_t Addr) const {
      return Replacement && Replacement->Calls.count(Addr);
    }
  };

  /// Keep every word in its stack position. An immediate has no parent
  /// offset and can only be consumed as a scalar by the leaf.
  using BorrowedOffset = std::optional<int32_t>;

  struct BorrowedLocal {
    llvm::ArrayRef<BorrowedOffset> Offsets;
    int64_t Bias;
    std::vector<OutlinedFilterUse> &Uses;
    std::set<uint64_t> &FaultRegisters;
    PrivatePointer *Pointer = nullptr;
    bool Filter = false;
    std::set<uint64_t> Carriers = {};

    /// Compare the pointer itself with a complete argument naming one
    /// of its possible targets. No relation between addresses other
    /// than equality survives choosing a different layout for the frame.
    bool canCompare(int64_t Loaded, int64_t Other) const {
      if (!Filter || !Pointer || Loaded + Bias != Pointer->Target ||
          Other + Bias == Pointer->Slot || !llvm::is_contained(Offsets, Other))
        return false;
      // The reload already established the argument naming the slot.
      // Each remaining argument must name a distinct possible target.
      const auto Names = [&](int64_t At) {
        return llvm::is_contained(Offsets, At - Bias);
      };
      size_t Count = 1 + Names(Pointer->Target);
      if (const auto &Update = Pointer->Replacement;
          Update && Update->Target != Pointer->Target)
        Count += Names(Update->Target);
      return Count == Offsets.size();
    }
  };

  static bool isWordZeroTest(const LowOp &Op) {
    return Op.Opcode == NdOp::INT_EQUAL && Op.NumInputs == 2 &&
           Op.Inputs[1].isConst() && Op.Inputs[1].Size == sizeof(uint32_t) &&
           !Op.Inputs[1].Offset;
  }

  /// A filter or the protected body passed local addresses on the stack.
  /// Distinguish the stack slot from the pointer it holds. Allow only
  /// constant displacements into the private part of the parent and
  /// scalar data in the opposite direction. A protected call may also
  /// store one argument into the private pointer named by the other.
  /// An unbound register could still point at the installation.
  bool leafBorrow(const LowBlock &Body, va_t Begin, va_t Past, bool Framed,
                  const LowOp &Call, BorrowedLocal &Local, size_t &Work) const {
    constexpr uint16_t Word = sizeof(uint32_t);
    enum Origin { Scalar, Stack, Parent, ThroughPointer, Difference };
    struct Value {
      Origin Base;
      uint16_t Width;
      int64_t Offset = 0;
      const LowOp *FromLoad = nullptr;
    };
    // A frameless leaf may save one nonvolatile register to hold a
    // scalar or a checked argument. The matching push and pop bracket the
    // entire body. Nothing in between may use the incoming value,
    // move ESP or access the saved word.
    std::optional<NdVar> Saved;
    if (!Framed && Past - Begin > 2) {
      const auto *Push = codeAt(Begin, 1);
      if (Push && (*Push == 0x53 || *Push == 0x56 || *Push == 0x57)) {
        const unsigned Register = *Push - 0x50;
        Saved = NdVar::reg(x86reg::generalReg(Register), Word);
        const auto *Pop = codeAt(Past - 1, 1);
        if (!Pop || *Pop != 0x58 + Register ||
            llvm::none_of(Body.Ops, [&](const LowOp &Op) {
              return Op.Addr == Past - 1 && Op.Output == *Saved;
            }))
          return false;
        ++Begin;
        --Past;
      }
    }
    // A framed leaf may keep the pointer loaded from the slot in one
    // word below EBP. Only a complete store can initialize it.
    bool SpillWord = false, ReadSpill = false;
    std::optional<Value> Spilled;
    if (Framed && !Local.Filter && Local.Pointer && Past - Begin > 4) {
      const auto *Push = codeAt(Begin, 1);
      if (Push && *Push == 0x50) {
        constexpr uint8_t Restore[] = {0x83, 0xc4, Word};
        const auto *Add = codeAt(Past - sizeof(Restore), sizeof(Restore));
        if (!Add || !std::equal(std::begin(Restore), std::end(Restore), Add))
          return false;
        ++Begin;
        Past -= sizeof(Restore);
        SpillWord = true;
      }
    }
    const int64_t FirstArgument = Framed || Saved ? 2 * Word : Word;
    std::map<Location, Value> Known;
    Known.emplace(locationOf(Framed ? FP : SP), Value{Stack, Word});
    const auto Read = [&](const NdVar &V) -> std::optional<Value> {
      if (V.isConst())
        return Value{Scalar, V.Size};
      const auto It = Known.find(locationOf(V));
      if (It == Known.end() || !V.Size || V.Size > It->second.Width ||
          (It->second.Base != Scalar && V.Size != It->second.Width))
        return {};
      return It->second;
    };
    const auto IsScalar = [&](const NdVar &V) {
      const auto Found = Read(V);
      return Found && Found->Base == Scalar;
    };
    const auto First = Local.Uses.size();
    const LowOp *Reload = nullptr;
    bool Used = false, Compared = false, ComparedDX = false;
    const auto DX = NdVar::reg(x86reg::RDX, Word);
    va_t Instruction = InvalidVA, Comparison = InvalidVA;
    std::map<size_t, uint8_t> PartialWrites;
    std::set<size_t> Preserved;
    for (const auto &[Index, Op] : llvm::enumerate(Body.Ops)) {
      if (Op.Addr < Begin || Op.Addr >= Past)
        continue;
      if (!registration_abi::chargeCalleeWork(Work, 1) ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return false;
      if (Op.Opcode == NdOp::NOP)
        continue;
      if (Instruction != Op.Addr) {
        Instruction = Op.Addr;
        std::erase_if(Known, [](const auto &Entry) {
          return Entry.first.first != VnodeSpace::REG;
        });
      }
      const auto &Out = Op.Output;
      const bool Store = Op.Opcode == NdOp::STORE;
      if (!Store && !Out.isTemp() && !isFlag(Out) &&
          !(Saved && Out == *Saved) &&
          !(Out.isReg() && Out.Size <= Word &&
            (Out.Offset == x86reg::RAX || Out.Offset == x86reg::RCX ||
             Out.Offset == x86reg::RDX)))
        return false;
      if (writes(Op, DX))
        ComparedDX = false;
      if (Op.Addr == Comparison) {
        // The lifter also computes carry, overflow, sign, parity and
        // auxiliary carry from the addresses. Leave all those results
        // unbound. Only ZF from the exact difference is scalar.
        if ((!Out.isTemp() && !isFlag(Out)) ||
            !isSourceFrameScalarTransfer(Op.Opcode))
          return false;
        if (Out == NdVar::reg(x86reg::ZF, 1)) {
          if (Compared || !isWordZeroTest(Op))
            return false;
          const auto Test = Read(Op.Inputs[0]);
          if (!Test || Test->Base != Difference)
            return false;
          Compared = true;
          Used = true;
          Known.insert_or_assign(locationOf(Out), Value{Scalar, Out.Size});
        } else
          Known.erase(locationOf(Out));
        continue;
      }
      const auto V = Op.NumInputs ? Read(Op.Inputs[0]) : std::nullopt;
      if (!V)
        return false;
      Value Next{Scalar, Out.Size};
      if (Store || Op.Opcode == NdOp::LOAD) {
        if (Op.NumInputs != (Store ? 2 : 1))
          return false;
        const auto Bytes = Store ? Op.Inputs[1].Size : Out.Size;
        if (Store && V->Base == Scalar) {
          if (!IsScalar(Op.Inputs[1]) || !accessesImage(Body, Op, Work))
            return false;
          continue;
        }
        if (V->Base == Stack && SpillWord && V->Offset == -int64_t(Word)) {
          if (Bytes != Word || ReadSpill)
            return false;
          if (Store) {
            if (Spilled)
              return false;
            Spilled = Read(Op.Inputs[1]);
            if (!Spilled || Spilled->Base != ThroughPointer ||
                Spilled->Width != Word || Spilled->FromLoad != Reload ||
                Spilled->Offset + Local.Bias != Local.Pointer->Target)
              return false;
            continue;
          }
          if (!Spilled)
            return false;
          ReadSpill = true;
          Next = *Spilled;
        } else if (V->Base == Stack) {
          const int64_t At = V->Offset - FirstArgument;
          if (Store || Bytes != Word || At < 0 || At % Word ||
              static_cast<uint64_t>(At / Word) >= Local.Offsets.size())
            return false;
          if (const auto Offset = Local.Offsets[At / Word]) {
            Next.Base = Parent;
            Next.Offset = *Offset;
          }
        } else if (V->Base == Parent && !Store && Local.Pointer &&
                   V->Offset + Local.Bias == Local.Pointer->Slot) {
          // In a filter either target can be current. A protected leaf
          // can load the original pointer before it changes the slot.
          if (Bytes != Word || (!Local.Filter && Local.Pointer->Replacement) ||
              !llvm::is_contained(Local.Offsets, V->Offset))
            return false;
          // After comparing, the leaf may reload the same word to do
          // the access. Require a use of each load, even if another
          // register still holds an earlier copy. recordPointerAccesses
          // excludes writes that could change the slot under the leaf.
          if (Reload && (!Compared || !Used))
            return false;
          Reload = &Op;
          Used = false;
          Next = {ThroughPointer, Word, Local.Pointer->Target - Local.Bias,
                  Reload};
        } else if (V->Base == ThroughPointer) {
          const auto At = V->Offset + Local.Bias;
          if (!privateBytes(At, Bytes) || Local.Pointer->touches(At, Bytes) ||
              (Store && !IsScalar(Op.Inputs[1])))
            return false;
          const auto Kind = Store ? OutlinedFilterUse::Kind::Write
                                  : OutlinedFilterUse::Kind::Read;
          auto &Uses = Local.Filter ? Local.Pointer->Accesses : Local.Uses;
          Uses.push_back({Kind, int32_t(V->Offset), Call.Addr, Bytes});
          Used |= V->FromLoad == Reload;
          if (Store)
            continue;
        } else {
          const auto At = V->Offset + Local.Bias;
          if (V->Base != Parent || !privateBytes(At, Bytes))
            return false;
          if (Store && !IsScalar(Op.Inputs[1])) {
            const auto Address = Read(Op.Inputs[1]);
            auto *P = Local.Pointer;
            if (Local.Filter || !P || P->Replacement || At != P->Slot ||
                Bytes != Word || !Address || Address->Base != Parent ||
                llvm::count_if(Local.Offsets,
                               [](const auto &O) { return O.has_value(); }) !=
                    2 ||
                !llvm::is_contained(Local.Offsets, Address->Offset) ||
                !llvm::is_contained(Local.Offsets, V->Offset))
              return false;
            const int64_t Target = Address->Offset + Local.Bias;
            if (!privateBytes(Target, 1) || P->touches(Target, 1))
              return false;
            P->Replacement = PrivatePointer::Update{Target, {Call.Addr}};
            continue;
          }
          const auto Kind = Store ? OutlinedFilterUse::Kind::Write
                                  : OutlinedFilterUse::Kind::Read;
          Local.Uses.push_back({Kind, int32_t(V->Offset), Call.Addr, Bytes});
          if (Store)
            continue;
        }
      } else if (V->Base == Difference) {
        // SUB EAX,ECX followed by SETE AL preserves the upper bytes of
        // the difference. They must not become a scalar or an address.
        if (!Compared || !Preserved.count(Index))
          return false;
      } else if (V->Base != Scalar && Op.Opcode == NdOp::INT_SUB &&
                 Op.NumInputs == 2 && !Op.Inputs[1].isConst()) {
        const auto Other = Read(Op.Inputs[1]);
        if (Comparison != InvalidVA || !Reload || !Other || V->Width != Word ||
            Other->Width != Word || Out.Size != Word ||
            (!Out.isTemp() && Out != NdVar::reg(x86reg::RAX, Word)))
          return false;
        const auto &Loaded = V->Base == ThroughPointer ? *V : *Other;
        const auto &Address = V->Base == ThroughPointer ? *Other : *V;
        if (Loaded.Base != ThroughPointer || Address.Base != Parent ||
            !Local.canCompare(Loaded.Offset, Address.Offset))
          return false;
        Comparison = Op.Addr;
        ComparedDX = Op.Inputs[0] == DX || Op.Inputs[1] == DX;
        Next.Base = Difference;
        if (Out.isReg()) {
          if (!registration_abi::chargeCalleeWork(Work, Body.Ops.size()))
            return false;
          findMaskedMerges(Body, PartialWrites, Preserved);
        }
      } else if (V->Base != Scalar) {
        if ((Out.Size != Word && Out.Size != sizeof(va_t)) ||
            (V->Base == Stack && !Out.isTemp()))
          return false;
        Next = *V;
        Next.Width = Out.Size;
        if ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
            Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
            Op.Inputs[1].Size == Word) {
          const auto Step = signedValue(Op.Inputs[1]);
          Next.Offset += Op.Opcode == NdOp::INT_ADD ? Step : -Step;
          if (!llvm::isInt<32>(Next.Offset))
            return false;
        } else if ((Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_ZEXT) ||
                   Op.NumInputs != 1 || Out.Size < V->Width)
          return false;
      } else {
        if (!isSourceFrameScalarTransfer(Op.Opcode))
          return false;
        for (unsigned I = 1; I < Op.NumInputs; ++I)
          if (!IsScalar(Op.Inputs[I]))
            return false;
      }
      if (Saved && Out == *Saved && Next.Base != Scalar &&
          (Local.Filter || !Local.Pointer || Next.Base != Parent))
        return false;
      // A fault may bypass both a later assignment and the restoring
      // pop. Check every register that held a private address on entry
      // to each handler, even if the normal return kills the address.
      if (!Local.Filter && Out.isReg() &&
          (Next.Base == Parent || Next.Base == ThroughPointer))
        Local.FaultRegisters.insert(Out.Offset);
      // A byte read through EAX may replace AL. Read only accepts the
      // new low bytes until a wider definition, and the return requires
      // a complete scalar in EAX. Other registers have no such check.
      if (Out.isReg() && Out.Size < Word && Out.Offset != x86reg::RAX) {
        const auto It = Known.find(locationOf(Out));
        if (It != Known.end() && It->second.Base != Scalar)
          return false;
      }
      if (const auto It = PartialWrites.find(Index);
          It != PartialWrites.end()) {
        const auto Old = Known.find(locationOf(Out));
        if (Old != Known.end() && Old->second.Base == Difference)
          Next.Width = It->second;
      }
      Known.insert_or_assign(locationOf(Out), Next);
    }
    if (SpillWord != ReadSpill)
      return false;
    if (Reload) {
      if (!Used || (Local.Filter ? !Compared && Local.Offsets.size() != 1
                                 : !Local.Pointer->changedBy(Call.Addr)))
        return false;
      Local.Pointer->CalleeReads.insert(Call.Addr);
    }
    if (Saved)
      Known.erase(locationOf(*Saved));
    const bool Changed = Local.Pointer && Local.Pointer->changedBy(Call.Addr);
    for (const auto &[Place, V] : Known) {
      if (Place.first != VnodeSpace::REG ||
          (V.Base != Parent && V.Base != ThroughPointer))
        continue;
      // EDX may still hold the precise operand of the comparison.
      // Reject further copies of a pointer into that register.
      if ((!Changed && !Compared) ||
          (Place.second != x86reg::RCX &&
           !(Place.second == x86reg::RDX &&
             (ComparedDX || (Changed && Reload && V.Base == ThroughPointer)))))
        return false;
      Local.Carriers.insert(Place.second);
    }
    return (Local.Uses.size() != First || Changed || Reload) &&
           IsScalar(NdVar::reg(x86reg::RAX, Word));
  }

  enum class LeafInput { ECX, StackWord, FilterWords };

  /// A scratch register can hold an address into the installation even
  /// at a call. Check the leaf's reads independently of its stack balance.
  /// A borrowed pointer needs its own slot and bounds proof. Otherwise
  /// check ECX, the outgoing word or the filter's two scalar words.
  bool ignoresLocalBase(const LowOp &Call, LeafInput Input, size_t &Work,
                        BorrowedLocal *Local = nullptr) const {
    if (Call.Opcode != NdOp::CALL || Call.NumInputs != 1 ||
        !Call.Inputs[0].isConst())
      return false;
    const va_t Target = Call.Inputs[0].Offset;
    if (!registration_abi::isPlainRegistrationCalleeEntry(*Image, Target) ||
        getCheckedX86CalleeStackPop(*Image, Target, &Work) != 0)
      return false;
    const auto F =
        registration_abi::readPlainCalleeGraph(*Image, Target, "aligned-local");
    std::vector<ExceptionAddressRange> Code;
    if (!F || F->Blocks.size() != 1 ||
        !registration_abi::collectCalleeCodeRanges(*F, *Image, Work, Code))
      return false;
    const auto &Body = F->Blocks.front();
    if (!Body.Succs.empty() || Body.Ops.empty() ||
        Body.Ops.back().Opcode != NdOp::RETURN)
      return false;
    constexpr int64_t Word = sizeof(uint32_t);
    constexpr uint8_t Setup[] = {0x55, 0x89, 0xe5}; // push ebp; mov ebp,esp
    const auto *Entry = codeAt(Target, sizeof(Setup));
    const bool HasSetup =
        Entry && std::equal(std::begin(Setup), std::end(Setup), Entry);
    const bool Framed = Local ? HasSetup : Input != LeafInput::ECX;
    const int64_t Arguments = Input == LeafInput::FilterWords ? 2 : 1;
    const va_t Begin = Target + (Framed ? sizeof(Setup) : 0);
    const va_t Past = Body.EndAddr - (Framed ? 2 : 1);
    if (Body.StartAddr != Target || Begin >= Past || Body.EndAddr <= Past ||
        Body.Ops.back().Addr != Body.EndAddr - 1)
      return false;
    const auto *Exit = codeAt(Past, Body.EndAddr - Past);
    if (!Exit || Exit[Body.EndAddr - Past - 1] != 0xc3)
      return false;
    if (Framed) {
      if (!HasSetup || Exit[0] != 0x5d ||
          llvm::none_of(Body.Ops, [&](const LowOp &Op) {
            return Op.Addr == Past && Op.Output == FP;
          }))
        return false;
    }
    if (Local)
      return leafBorrow(Body, Begin, Past, Framed, Call, *Local, Work);
    std::map<Location, int64_t> Incoming;
    va_t Instruction = InvalidVA;
    std::set<uint64_t> Defined;
    for (const LowOp &Op : Body.Ops) {
      if (Op.Addr < Begin || Op.Addr >= Past)
        continue;
      if (!registration_abi::chargeCalleeWork(Work, 1) || isCall(Op) ||
          Op.Opcode == NdOp::INTRINSIC || writes(Op, LocalBase) ||
          writes(Op, SP) || writes(Op, FP) ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return false;
      if (Op.Addr != Instruction) {
        Incoming = {{locationOf(FP), 0}};
        Instruction = Op.Addr;
      }
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        const auto &V = Op.Inputs[I];
        if (overlaps(V, SP) || (overlaps(V, FP) && (!Framed || V.Size != Word)))
          return false;
        const auto It = Incoming.find(locationOf(V));
        if (It == Incoming.end())
          continue;
        if (I || !Framed)
          return false;
        if (Op.Opcode == NdOp::LOAD) {
          if (It->second < 2 * Word ||
              It->second + Op.Output.Size > (2 + Arguments) * Word)
            return false;
        } else if (!Op.Output.isTemp() || Op.Output.Size < Word ||
                   !distanceOf(Op, Incoming))
          return false;
      }
      if (Op.Opcode == NdOp::STORE && !accessesImage(Body, Op, Work))
        return false;
      note(Op, Incoming);
      for (const uint64_t R : {x86reg::RAX, x86reg::RCX, x86reg::RDX,
                               x86reg::RBX, x86reg::RSI, x86reg::RDI}) {
        if (Defined.count(R) || (!Framed && R == x86reg::RCX))
          continue;
        const auto Reg = NdVar::reg(R, sizeof(uint32_t));
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (overlaps(Op.Inputs[I], Reg))
            return false;
        if (Op.Output == Reg)
          Defined.insert(R);
      }
    }
    return Defined.count(x86reg::RAX);
  }

  /// Check accesses in the runtime's coordinate. These locals are below
  /// the saved ESP and exclude the word that restores the entry EBP.
  bool privateBytes(int64_t Begin, uint16_t Width) const {
    const auto &Layout = *Chain.RealignedFrame;
    const int64_t End = Begin + Width;
    const int64_t Parent = Layout.SavedParentFrameOffset;
    return Width && Begin >= Layout.BaseOffset && End <= kSavedStackSlot &&
           (End <= Parent || Begin >= Parent + int64_t(sizeof(uint32_t)));
  }

  /// In an unoptimized parent each incoming path can spill its selected
  /// address before the common block copies it into the outgoing area.
  struct SelectionSpill {
    int64_t Slot;
    int Join;
    std::map<int, int64_t> Targets = {};
    bool Reloaded = false;

    bool touches(int64_t At, uint16_t Width) const {
      return At < Slot + int64_t(sizeof(uint32_t)) && Slot < At + Width;
    }
  };

  struct PointerSite {
    const LowBlock *Block;
    size_t Index;
    NdVar Reg;
  };

  /// A reserved outgoing area can retain pointers past a call. Keep it
  /// disjoint from all reads and borrowed objects. A pointer in ECX must
  /// be overwritten before its value can be used again.
  // The first call can use a selected value in EAX while retaining
  // the original target and the address of its slot for a later call.
  struct SavedPair {
    NdVar Target;
    NdVar Slot = {};
    const LowOp *Push = nullptr;
  };

  struct LocalCalls {
    int64_t Bias;
    std::vector<OutlinedFilterUse> &Uses;
    int64_t ReservedBytes = 0;
    std::optional<int64_t> LowestRead = std::nullopt;
    bool UsesCarrier = false;
    bool ReadsCarrier = false;
    std::set<uint64_t> FaultRegisters = {};
    std::vector<const LowBlock *> BeforeReplacement = {};
    std::vector<PointerSite> Returned = {};
    std::set<const LowOp *> IgnoreCX = {};
    std::set<const LowOp *> IgnoreDX = {};
    std::optional<PrivatePointer> Pointer = std::nullopt;
    const LowOp *Selection = nullptr;
    std::optional<SavedPair> Saved = std::nullopt;
    std::map<int, PointerSite> Reloads = {};
    std::optional<PointerSite> Test = std::nullopt;
    const LowBlock *Exit = nullptr;
    decltype(RegistrationDisplayFacts::PrivateStackCalls) Outgoing = {};
    std::optional<SelectionSpill> Spill = std::nullopt;
    std::vector<std::pair<int64_t, uint16_t>> Direct = {};

    void noteRead(int64_t At) {
      if (!LowestRead || At < *LowestRead)
        LowestRead = At;
    }
  };

  /// Follow a displacement from Base through the instruction's
  /// temporaries to its load, store or final register copy.
  static bool localAddress(llvm::ArrayRef<LowOp> Ops, size_t &Index,
                           const NdVar &Base, int64_t &Offset) {
    constexpr int64_t Word = sizeof(uint32_t);
    std::map<Location, int64_t> Known{{locationOf(Base), 0}};
    const va_t At = Ops[Index].Addr;
    while (Index < Ops.size() && Ops[Index].Addr == At) {
      const auto &Op = Ops[Index];
      if (!Op.NumInputs || Op.Inputs[0].Size < Word ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Op.MemoryOrdering != NdMemoryOrdering::None)
        return false;
      if (!Op.Output.isTemp() || Op.Opcode == NdOp::LOAD) {
        const auto It = Known.find(locationOf(Op.Inputs[0]));
        if (It == Known.end())
          return false;
        Offset = It->second;
        return true;
      }
      if (Op.Output.Size < Word ||
          (Op.NumInputs == 2 && Op.Inputs[1].Size != Word))
        return false;
      const auto Next = distanceOf(Op, Known);
      if (!Next || !llvm::isInt<32>(*Next))
        return false;
      Known[locationOf(Op.Output)] = *Next;
      ++Index;
    }
    return false;
  }

  bool protectedBorrow(const LowOp &Call, BorrowedLocal &Local,
                       const std::optional<CallbackArgument> &Callback,
                       size_t &Work) const {
    if (!Callback)
      return ignoresLocalBase(Call, LeafInput::StackWord, Work, &Local);
    auto *P = Local.Pointer;
    if (!P || (P->Replacement && !P->Replacement->Callback) ||
        !llvm::isInt<32>(P->Slot - Local.Bias))
      return false;
    const auto Check = [&](int64_t Initial) -> std::optional<int64_t> {
      if (!llvm::isInt<32>(Initial - Local.Bias))
        return std::nullopt;
      const auto Effects =
          checkedBorrowedCall(*Image, Call, *Callback, Local.Offsets,
                              P->Slot - Local.Bias, Initial - Local.Bias, Work);
      if (!Effects)
        return std::nullopt;
      for (const auto &Use : Effects->Uses) {
        if (!privateBytes(Use.FromFrame + Local.Bias, Use.Size))
          return std::nullopt;
        Local.Uses.push_back(Use);
      }
      // The runtime supplies EBP at every arm. readOutlinedEntries has
      // already checked its relation to the saved parent frame.
      for (auto Reg : Effects->FaultRegisters)
        if (Reg != FP.Offset)
          Local.FaultRegisters.insert(Reg);
      return Effects->Replacement + Local.Bias;
    };
    const auto Target = Check(P->Target);
    if (!Target || !privateBytes(*Target, 1) || P->touches(*Target, 1))
      return false;
    if (auto &Update = P->Replacement) {
      // A prior call may have installed either object. Check this
      // invocation with both inputs. An exception during either call
      // can expose either address, even after a later restoration.
      if ((*Target != P->Target && *Target != Update->Target) ||
          (P->Target != Update->Target && Check(Update->Target) != Target))
        return false;
      Update->Calls.insert(Call.Addr);
    } else {
      P->Replacement = PrivatePointer::Update{*Target, {Call.Addr}, true};
    }
    Local.Carriers.insert(x86reg::RDX);
    P->CalleeReads.insert(Call.Addr);
    return true;
  }

  /// A conditional argument can keep the original target or name a new
  /// one. Prove the call with each argument list. Either execution must
  /// update the same slot, and both sets of accesses belong to the call.
  bool checkSelection(const LowOp &Call, std::vector<BorrowedOffset> Arguments,
                      const std::optional<CallbackArgument> &Callback,
                      int64_t Offset, LocalCalls &Calls, size_t &Work) const {
    const auto &P = *Calls.Pointer;
    const int32_t Other = Offset - Calls.Bias;
    if (P.Replacement || P.Target == Offset ||
        std::count(Arguments.begin(), Arguments.end(), Other) != 1)
      return false;
    const int32_t Original = P.Target - Calls.Bias;
    std::replace(Arguments.begin(), Arguments.end(), Other, Original);
    Calls.Uses.push_back(
        {OutlinedFilterUse::Kind::Address, Original, Call.Addr});
    PrivatePointer Kept{P.Slot, P.Target};
    BorrowedLocal First{Arguments, Calls.Bias, Calls.Uses, Calls.FaultRegisters,
                        &Kept};
    return protectedBorrow(Call, First, Callback, Work) &&
           Kept.changedBy(Call.Addr) && Kept.Replacement->Target == P.Target;
  }

  bool changesSP(const LowOp &Op, NdOp Code, uint64_t Bytes) const {
    return Op.Opcode == Code && Op.Output == SP && Op.NumInputs == 2 &&
           Op.Inputs[0] == SP && Op.Inputs[1].isConst() &&
           Op.Inputs[1].Size == sizeof(uint32_t) &&
           Op.Inputs[1].Offset == Bytes;
  }

  static bool savedAddressRegister(const NdVar &V) {
    return V == NdVar::reg(x86reg::RBX, sizeof(uint32_t)) ||
           V == NdVar::reg(x86reg::RDI, sizeof(uint32_t));
  }

  const LowBlock *nextInLine(const LowBlock &Block) const {
    const auto Next = ByStart.find(Block.EndAddr);
    if (Next == ByStart.end() || Block.Succs.size() != 1 ||
        Block.Succs.front() != Next->second->Id ||
        Next->second->Preds.size() != 1 ||
        Next->second->Preds.front() != Block.Id ||
        !Next->second->ExceptionalPreds.empty())
      return nullptr;
    return Next->second;
  }

  /// checkedBorrowedCall proves restoration of both nonvolatile
  /// registers. Neither address can escape or change on the way to
  /// the second argument list, including across a try-level change.
  const LowOp *nextPush(const LowBlock &Start, size_t First,
                        const SavedPair &Pair, size_t &Work) const {
    for (auto *Block = &Start; Block; Block = nextInLine(*Block)) {
      if (!registration_abi::chargeCalleeWork(Work, 1 + Block->Ops.size()))
        return nullptr;
      for (size_t I = First; I < Block->Ops.size(); ++I) {
        const auto &Op = Block->Ops[I];
        if (changesSP(Op, NdOp::INT_SUB, sizeof(uint32_t)))
          return &Op;
        if (isCall(Op) || Op.Opcode == NdOp::INTRINSIC ||
            Op.Opcode == NdOp::RETURN || writes(Op, Pair.Target) ||
            writes(Op, Pair.Slot))
          return nullptr;
        for (unsigned K = 0; K < Op.NumInputs; ++K)
          if (overlaps(Op.Inputs[K], Pair.Target) ||
              overlaps(Op.Inputs[K], Pair.Slot))
            return nullptr;
      }
      First = 0;
    }
    return nullptr;
  }

  enum class ArgumentSetup { Push, Reserved, ConditionalMove, Spill, Reused };

  /// Collect whole, consecutive arguments passed to a checked leaf.
  /// Pushes and stores into a reserved area can put the last argument
  /// first. Order the arguments by their addresses at the call.
  bool bodyBorrow(const LowBlock &Block, size_t &Index, int64_t Offset,
                  ArgumentSetup Setup, LocalCalls &Calls, bool &UnboundCX,
                  size_t &Work) const {
    constexpr int64_t Word = sizeof(uint32_t);
    const bool Reserved =
        Setup == ArgumentSetup::Reserved || Setup == ArgumentSetup::Spill;
    const bool Selected = Setup == ArgumentSetup::ConditionalMove ||
                          Setup == ArgumentSetup::Spill;
    const auto &Ops = Block.Ops;
    const auto &Layout = *Chain.RealignedFrame;
    const auto AX = NdVar::reg(x86reg::RAX, Word);
    const auto CX = NdVar::reg(x86reg::RCX, Word);
    bool PassedCX = false;
    std::map<Location, int32_t> Pending;
    std::map<int64_t, BorrowedOffset> Slots;
    const LowOp *Code = nullptr;
    int64_t CodeOffset = 0;
    auto &Saved = Calls.Saved;
    const bool Reused = Setup == ArgumentSetup::Reused;
    if (Saved && !Reused && Setup != ArgumentSetup::ConditionalMove)
      return false;
    const auto Take = [&](const LowOp &Op, int64_t At) {
      if (!privateBytes(At, 1) || !llvm::isInt<32>(At - Calls.Bias))
        return false;
      const int32_t FromFrame = At - Calls.Bias;
      Calls.Uses.push_back(
          {OutlinedFilterUse::Kind::Address, FromFrame, Op.Addr});
      Calls.FaultRegisters.insert(Op.Output.Offset);
      if (Op.Output == CX) {
        PassedCX = true;
        UnboundCX = true;
      }
      return Pending.emplace(locationOf(Op.Output), FromFrame).second;
    };
    size_t Next = Index;
    if (Reused) {
      // The first call already checked both displacements and recorded
      // their address uses. Only the two incoming registers are live.
      if (!Saved || !Calls.Pointer || Saved->Push != &Ops[Index])
        return false;
      Pending.emplace(locationOf(Saved->Target),
                      Calls.Pointer->Target - Calls.Bias);
      Pending.emplace(locationOf(Saved->Slot),
                      Calls.Pointer->Slot - Calls.Bias);
    } else {
      if (!Take(Ops[Index], Offset))
        return false;
      // reloadSelection checked the intervening MOV EAX,ESP.
      Next += Setup == ArgumentSetup::Spill ? 2 : 1;
    }
    int64_t Stack = 0;
    while (Next < Ops.size() && !isCall(Ops[Next])) {
      int64_t At = 0;
      if (!Reserved && changesSP(Ops[Next], NdOp::INT_SUB, Word)) {
        const va_t Push = Ops[Next++].Addr;
        if (Next == Ops.size() || Ops[Next].Addr != Push ||
            Ops[Next].NumInputs != 2 || Ops[Next].Inputs[0] != SP)
          return false;
        Stack -= Word;
        At = Stack;
      } else {
        if (Reused)
          return false;
        size_t Last = Next;
        if (localAddress(Ops, Last, LocalBase, At)) {
          const auto &Copy = Ops[Last];
          if (Saved) {
            if (Saved->Slot.isReg() || !savedAddressRegister(Copy.Output) ||
                Copy.Output == Saved->Target ||
                Layout.BaseOffset + At != Calls.Pointer->Slot)
              return false;
            Saved->Slot = Copy.Output;
          } else if (Copy.Output != CX && (Reserved || Copy.Output != AX))
            return false;
          if (Copy.Opcode != NdOp::COPY || Copy.NumInputs != 1 ||
              Copy.Inputs[0].Size != Word ||
              !Take(Copy, Layout.BaseOffset + At))
            return false;
          Next = Last + 1;
          continue;
        }
        if (!Reserved || !localAddress(Ops, Next, AX, At) || At < 0 ||
            At % Word || !privateBytes(Layout.BaseOffset + At, Word))
          return false;
      }
      const auto &Store = Ops[Next++];
      if (Store.Opcode != NdOp::STORE || Store.NumInputs != 2 ||
          Store.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Store.MemoryOrdering != NdMemoryOrdering::None ||
          Store.Inputs[1].Size != Word || Slots.size() >= limits::kMaxCallArgs)
        return false;
      if (Store.Inputs[1].isConst()) {
        if (isCodeAddressProvenance(Store.Inputs[1].Provenance)) {
          if (Code)
            return false;
          Code = &Store;
          CodeOffset = At;
        }
        if (!Slots.emplace(At, std::nullopt).second)
          return false;
        continue;
      }
      const auto Value = Pending.find(locationOf(Store.Inputs[1]));
      if (Value == Pending.end() || !Slots.emplace(At, Value->second).second)
        return false;
      Pending.erase(Value);
    }
    if (Next == Ops.size() || Slots.empty() || !Pending.empty())
      return false;
    std::optional<CallbackArgument> Callback;
    std::vector<BorrowedOffset> Arguments;
    for (const auto &[At, Value] : Slots) {
      if (Code && At == CodeOffset)
        Callback.emplace(Block, *Code, Arguments.size());
      if (At != Stack)
        return false;
      Arguments.push_back(Value);
      Stack += Word;
    }
    const int64_t Bytes = static_cast<int64_t>(Arguments.size()) * Word;
    const auto &Call = Ops[Next++];
    if (Saved && (!Callback || !Saved->Slot.isReg()))
      return false;
    if (Selected &&
        !checkSelection(Call, Arguments, Callback, Offset, Calls, Work))
      return false;
    BorrowedLocal Local{Arguments, Calls.Bias, Calls.Uses, Calls.FaultRegisters,
                        Calls.Pointer ? &*Calls.Pointer : nullptr};
    if (!protectedBorrow(Call, Local, Callback, Work))
      return false;
    if (Selected && (!Local.Pointer->changedBy(Call.Addr) ||
                     Local.Pointer->Replacement->Target != Offset))
      return false;
    if (Local.Pointer && Local.Pointer->changedBy(Call.Addr)) {
      // The leaf may leave either address in ECX. It must die on both
      // the normal path and every entry to an exception handler.
      Calls.Returned.push_back({&Block, Next, CX});
      if (Callback) {
        // Both activations have been checked without incoming ECX
        // or EDX. An earlier address still has to die past this call.
        Calls.IgnoreCX.insert(&Call);
        Calls.IgnoreDX.insert(&Call);
      }
      if (Local.Pointer->CalleeReads.count(Call.Addr)) {
        if (Calls.BeforeReplacement.empty() ||
            Calls.BeforeReplacement.back() != &Block)
          Calls.BeforeReplacement.push_back(&Block);
        // A framed leaf may restore ESP with ADD. A reserved argument
        // area has no caller cleanup to replace the resulting flags.
        if (Reserved)
          for (auto Flag = x86reg::CF; Flag <= x86reg::OF; ++Flag)
            if (isReadPast(Block, Next, NdVar::reg(Flag, 1), &Work))
              return false;
      }
      if (Local.Carriers.count(x86reg::RDX))
        Calls.Returned.push_back({&Block, Next, NdVar::reg(x86reg::RDX, Word)});
    } else
      Calls.UsesCarrier |= PassedCX;
    if (Reserved) {
      Calls.ReservedBytes = std::max(Calls.ReservedBytes, Bytes);
      Index = Next - 1;
      return true;
    }
    Index = Next - 1;
    if (!restoreArguments(Block, Index, Bytes, Work))
      return false;
    if (!Saved)
      return true;
    if (!Reused) {
      Saved->Push = nextPush(Block, Index + 1, *Saved, Work);
      return Saved->Push != nullptr;
    }
    if (isReadPast(Block, Index + 1, Saved->Target, &Work, true) ||
        isReadPast(Block, Index + 1, Saved->Slot, &Work, true))
      return false;
    Saved.reset();
    return true;
  }

  bool restoreArguments(const LowBlock &Block, size_t &Index, int64_t Bytes,
                        size_t &Work) const {
    const auto &Ops = Block.Ops;
    size_t Next = Index + 1;
    if (Next >= Ops.size())
      return false;
    // The add restoring ESP can set flags derived from the alignment.
    // A later observation of any of them makes the padding significant.
    const va_t Restore = Ops[Next].Addr;
    const size_t First = Next;
    while (Next < Ops.size() && Ops[Next].Addr == Restore)
      ++Next;
    bool Restored = false;
    for (size_t I = First; I != Next; ++I) {
      const auto &Op = Ops[I];
      if (changesSP(Op, NdOp::INT_ADD, Bytes) && !Restored) {
        Restored = true;
        continue;
      }
      if (!isSourceFrameScalarTransfer(Op.Opcode) ||
          (!Op.Output.isTemp() && !isFlag(Op.Output)) ||
          (isFlag(Op.Output) && isReadPast(Block, Next, Op.Output, &Work)))
        return false;
      for (unsigned K = 0; K < Op.NumInputs; ++K) {
        const auto &V = Op.Inputs[K];
        if (!V.isTemp() && !V.isConst() && V != SP)
          return false;
      }
    }
    Index = Next - 1;
    return Restored;
  }

  /// Accept an initialization in the installer's straight-line prefix.
  /// A handler and the body can then use the same value without relying
  /// on the physical amount of alignment padding.
  bool followsInstall(const LowBlock &Block) const {
    if (!Block.ExceptionalPreds.empty())
      return false;
    if (Block.StartAddr <= Chain.ChainInstallVA)
      return Chain.ChainInstallVA < Block.EndAddr;
    if (Block.Preds.size() != 1)
      return false;
    const auto Pred = ById.find(Block.Preds.front());
    if (Pred == ById.end())
      return false;
    const auto &Prev = *Pred->second;
    return Prev.EndAddr == Block.StartAddr && Prev.Succs.size() == 1 &&
           Prev.Succs.front() == Block.Id && !Prev.Ops.empty() &&
           Prev.Ops.back().Addr == Chain.ChainInstallVA;
  }

  /// The installer can keep the address in EAX or copy a saved
  /// address to EAX immediately before the conditional move.
  const LowOp *savedSelection(const LowBlock &Start, size_t First,
                              const NdVar &Reg, size_t &Work) const {
    const auto AX = NdVar::reg(x86reg::RAX, sizeof(uint32_t));
    const auto CX = NdVar::reg(x86reg::RCX, sizeof(uint32_t));
    const auto ZF = NdVar::reg(x86reg::ZF, 1);
    bool Compared = false;
    for (auto *Block = &Start; Block; Block = nextInLine(*Block)) {
      if (!registration_abi::chargeCalleeWork(Work, 1 + Block->Ops.size()))
        return nullptr;
      for (size_t I = First; I < Block->Ops.size(); ++I) {
        const auto &Op = Block->Ops[I];
        if (writes(Op, ZF))
          Compared = Op.Output == ZF && isWordZeroTest(Op);
        if (Compared &&
            (Reg == AX || (Op.Opcode == NdOp::COPY && Op.Output == AX &&
                           Op.NumInputs == 1 && Op.Inputs[0] == Reg))) {
          const auto Select = I + (Reg == AX ? 0 : 2);
          if (Select < Block->Ops.size()) {
            const auto &Move = Block->Ops[Select];
            if (Move.Opcode == NdOp::SELECT && Move.Output == AX &&
                Move.NumInputs == 3 && Move.Inputs[1] == CX &&
                Move.Inputs[2] == AX)
              return &Move;
          }
        }
        if (writes(Op, Reg) || isCall(Op) || Op.Opcode == NdOp::INTRINSIC ||
            Op.Opcode == NdOp::RETURN)
          return nullptr;
        for (unsigned K = 0; K < Op.NumInputs; ++K)
          if (overlaps(Op.Inputs[K], Reg))
            return nullptr;
      }
      First = 0;
    }
    return nullptr;
  }

  bool savePrivatePointer(const LowBlock &Block, size_t &Index, int64_t Target,
                          LocalCalls &Calls, size_t &Work) const {
    constexpr int64_t Word = sizeof(uint32_t);
    const auto &Ops = Block.Ops;
    size_t Next = Index + 1;
    int64_t Delta = 0;
    if (Calls.Pointer || !privateBytes(Target, 1) || Next == Ops.size() ||
        Ops[Next].Addr == Ops[Index].Addr ||
        !localAddress(Ops, Next, LocalBase, Delta))
      return false;
    const int64_t Slot = Chain.RealignedFrame->BaseOffset + Delta;
    const PrivatePointer Candidate{Slot, Target};
    const auto &Store = Ops[Next];
    const auto &Reg = Ops[Index].Output;
    if (Store.Opcode != NdOp::STORE || Store.NumInputs != 2 ||
        Store.Inputs[1] != Reg || Slot % Word || !privateBytes(Slot, Word) ||
        Candidate.touches(Target, 1))
      return false;
    const bool Saved = savedAddressRegister(Reg);
    if (Saved || isReadPast(Block, Next + 1, Reg, &Work, true)) {
      Calls.Selection = savedSelection(Block, Next + 1, Reg, Work);
      if (!Calls.Selection)
        return false;
      if (Saved) {
        Calls.Saved = SavedPair{Reg};
        Calls.FaultRegisters.insert(Reg.Offset);
      }
    }
    Calls.Pointer = Candidate;
    Index = Next;
    return true;
  }

  /// SETcc can write the low byte over an address or a difference.
  /// Prove that the high bytes it preserves die on every successor.
  bool keepsOnlyEquality(const LowBlock &Block, size_t First, const NdVar &Reg,
                         size_t &Work) const {
    const auto &Ops = Block.Ops;
    if (First == Ops.size() ||
        !registration_abi::chargeCalleeWork(Work, Ops.size()))
      return false;
    std::map<size_t, uint8_t> Writes;
    std::set<size_t> Preserved;
    findMaskedMerges(Block, Writes, Preserved);
    const va_t Set = Ops[First].Addr;
    bool ReadsZero = false, WritesByte = false;
    size_t Next = First;
    for (; Next < Ops.size() && Ops[Next].Addr == Set; ++Next) {
      const auto &Op = Ops[Next];
      if (!isSourceFrameScalarTransfer(Op.Opcode))
        return false;
      for (unsigned I = 0; I != Op.NumInputs; ++I) {
        const auto &V = Op.Inputs[I];
        if (V.isTemp() || V.isConst())
          continue;
        if (V == NdVar::reg(x86reg::ZF, 1))
          ReadsZero = true;
        else if (V != Reg || !Preserved.count(Next))
          return false;
      }
      if (!Op.Output.isTemp()) {
        const auto It = Writes.find(Next);
        if (WritesByte || Op.Output != Reg || It == Writes.end() ||
            It->second != 1)
          return false;
        WritesByte = true;
      }
    }
    const auto Kept = NdVar::reg(Reg.Offset + 1, Reg.Size - 1);
    return ReadsZero && WritesByte &&
           !isReadPast(Block, Next, Kept, &Work, true);
  }

  /// Both MOV followed by a register comparison and CMP with a
  /// memory operand test a private word against the address at Index.
  /// Only equality survives changing the frame layout.
  bool testPrivatePointer(const LowBlock &Block, size_t &Index, int64_t At,
                          std::optional<NdVar> Loaded, LocalCalls &Calls,
                          bool &UnboundCX, std::set<uint64_t> &Aliases,
                          size_t &Work) const {
    constexpr uint16_t Word = sizeof(uint32_t);
    const auto &Ops = Block.Ops;
    auto &Pointer = *Calls.Pointer;
    const auto &Copy = Ops[Index];
    const auto &Other = Copy.Output;
    size_t Next = Index + 1;
    if (Copy.Opcode != NdOp::COPY || Copy.NumInputs != 1 ||
        Copy.Inputs[0].Size != Word || !Other.isReg() || Other.Size != Word ||
        Other.Offset > x86reg::RDI || Other.Offset % x86reg::GeneralRegStride ||
        Other == Loaded || Other == LocalBase || Other == SP || Other == FP ||
        (At != Pointer.Target &&
         (!Pointer.Replacement || At != Pointer.Replacement->Target)) ||
        Next == Ops.size() || Ops[Next].Addr == Copy.Addr)
      return false;

    // There may be a zero idiom clearing a separate result register
    // before the comparison, e.g. XOR EDX,EDX before SETE DL.
    const auto &Clear = Ops[Next];
    const auto &Result = Clear.Output;
    const bool Clears =
        Result.isReg() && Result.Size == Word &&
        (Result.Offset == x86reg::RAX || Result.Offset == x86reg::RCX ||
         Result.Offset == x86reg::RDX || Result.Offset == x86reg::RBX) &&
        Clear.Opcode == NdOp::COPY && Clear.NumInputs == 1 &&
        Clear.Inputs[0].isConst() && Clear.Inputs[0].Size == Word &&
        !Clear.Inputs[0].Offset && Result != Loaded && Result != Other;
    if (Clears) {
      ++Next;
      while (Next < Ops.size() && Ops[Next].Addr == Clear.Addr) {
        const auto &Op = Ops[Next++];
        if (!isFlag(Op.Output) || Op.Opcode != NdOp::COPY ||
            Op.NumInputs != 1 || !Op.Inputs[0].isConst())
          return false;
      }
    }

    if (Next == Ops.size())
      return false;
    const auto &Start = Ops[Next];
    const bool Shared =
        !Loaded && Start.Opcode == NdOp::INT_SUB && Start.NumInputs == 2;
    if (Shared) {
      const auto &Reg = Start.Inputs[Start.Inputs[0] == Other ? 1 : 0];
      if (Calls.Test || Reg == Other ||
          (Reg != NdVar::reg(x86reg::RAX, Word) &&
           Reg != NdVar::reg(x86reg::RCX, Word)))
        return false;
      Loaded = Reg;
    } else if (!Loaded) {
      int64_t Delta = 0;
      if (!localAddress(Ops, Next, LocalBase, Delta) ||
          Chain.RealignedFrame->BaseOffset + Delta != Pointer.Slot)
        return false;
      const auto &Read = Ops[Next++];
      if (Read.Opcode != NdOp::LOAD || Read.NumInputs != 1 ||
          !Read.Output.isTemp() || Read.Output.Size != Word ||
          Next == Ops.size() || Ops[Next].Addr != Read.Addr)
        return false;
      Loaded = Read.Output;
    }

    const auto First = Next;
    const va_t Test = Ops[Next].Addr;
    while (Next < Ops.size() && Ops[Next].Addr == Test)
      ++Next;
    const LowOp *Difference = nullptr;
    bool Equal = false;
    for (size_t I = First; I < Next; ++I) {
      const auto &Op = Ops[I];
      for (unsigned K = 0; K != Op.NumInputs; ++K) {
        const auto &V = Op.Inputs[K];
        if (!V.isTemp() && !V.isConst() && V != *Loaded && V != Other)
          return false;
      }
      if (!Difference && Op.Opcode == NdOp::INT_SUB && Op.NumInputs == 2 &&
          Op.Output.Size == Word &&
          (Op.Output.isTemp() || Op.Output == *Loaded) &&
          ((Op.Inputs[0] == *Loaded && Op.Inputs[1] == Other) ||
           (Op.Inputs[0] == Other && Op.Inputs[1] == *Loaded))) {
        Difference = &Op;
        continue;
      }
      if (!isSourceFrameScalarTransfer(Op.Opcode) ||
          (!Op.Output.isTemp() && !isFlag(Op.Output)))
        return false;
      if (isFlag(Op.Output)) {
        if (Op.Output == NdVar::reg(x86reg::ZF, 1)) {
          if (!Difference || !isWordZeroTest(Op) ||
              Op.Inputs[0] != Difference->Output)
            return false;
          Equal = true;
        } else if (isReadPast(Block, Next, Op.Output, &Work))
          return false;
      }
    }
    if (!Equal || !Difference)
      return false;
    for (const auto &Reg : {*Loaded, Other}) {
      if (Reg.isTemp() || (Reg != Difference->Output &&
                           !isReadPast(Block, Next, Reg, &Work, true)))
        continue;
      if (!keepsOnlyEquality(Block, Next, Reg, Work))
        return false;
    }
    if (Clears) {
      Aliases.erase(Result.Offset);
      if (Result.Offset == x86reg::RCX)
        UnboundCX = false;
    }
    for (const auto &Reg : {*Loaded, Other}) {
      if (Reg.isTemp())
        continue;
      Aliases.erase(Reg.Offset);
      Calls.FaultRegisters.insert(Reg.Offset);
      if (Reg.Offset == x86reg::RCX)
        UnboundCX = true;
    }
    if (Shared)
      Calls.Test = PointerSite{&Block, First, *Loaded};
    Calls.noteRead(Pointer.Slot);
    Pointer.Tested = true;
    Index = Next - 1;
    return true;
  }

  /// Each predecessor must end in a whole store followed only by the
  /// transfer to the join. The pointer in EAX cannot escape either arm.
  bool spillSelection(const LowBlock &Block, size_t &Index, int64_t Target,
                      LocalCalls &Calls, size_t &Work) const {
    constexpr int64_t Word = sizeof(uint32_t);
    const auto &Ops = Block.Ops;
    size_t Next = Index + 1;
    int64_t Delta = 0;
    if (Block.Succs.size() != 1 || Calls.Pointer->Replacement ||
        !privateBytes(Target, 1) || Calls.Pointer->touches(Target, 1) ||
        Next == Ops.size() || Ops[Next].Addr == Ops[Index].Addr ||
        !localAddress(Ops, Next, LocalBase, Delta))
      return false;
    const int64_t Slot = Chain.RealignedFrame->BaseOffset + Delta;
    const auto Join = ById.find(Block.Succs.front());
    const auto &Store = Ops[Next];
    if (Join == ById.end() || Join->second->StartAddr < Block.EndAddr ||
        Join->second->Preds.size() != 2 ||
        !llvm::is_contained(Join->second->Preds, Block.Id) ||
        Store.Opcode != NdOp::STORE || Store.NumInputs != 2 ||
        Store.Inputs[1] != Ops[Index].Output || Slot % Word ||
        !privateBytes(Slot, Word) || Calls.Pointer->touches(Slot, Word) ||
        (Next + 1 != Ops.size() &&
         (Next + 2 != Ops.size() || Ops.back().Opcode != NdOp::BRANCH)) ||
        isReadPast(Block, Next + 1, Ops[Index].Output, &Work, true))
      return false;
    if (!Calls.Spill)
      Calls.Spill = SelectionSpill{Slot, Join->first};
    auto &Spill = *Calls.Spill;
    if (Slot != Spill.Slot || Join->first != Spill.Join ||
        !Spill.Targets.emplace(Block.Id, Target).second)
      return false;
    Index = Next;
    return true;
  }

  bool reloadSelection(const LowBlock &Block, size_t &Index, LocalCalls &Calls,
                       bool &UnboundCX, size_t &Work) const {
    constexpr int64_t Word = sizeof(uint32_t);
    auto &Spill = *Calls.Spill;
    const auto &Ops = Block.Ops;
    const auto &Load = Ops[Index];
    if (Block.Id != Spill.Join || Spill.Reloaded ||
        !Block.ExceptionalPreds.empty() || Spill.Targets.size() != 2 ||
        Index + 2 >= Ops.size() || !Load.Output.isTemp() ||
        Load.MemoryOrdering != NdMemoryOrdering::None)
      return false;
    const auto &Copy = Ops[Index + 1];
    const auto &Base = Ops[Index + 2];
    if (Copy.Addr != Load.Addr || Copy.Opcode != NdOp::COPY ||
        Copy.NumInputs != 1 || Copy.Inputs[0] != Load.Output ||
        Copy.Output != NdVar::reg(x86reg::RCX, Word) ||
        Base.Addr == Load.Addr || Base.Opcode != NdOp::COPY ||
        Base.NumInputs != 1 || Base.Inputs[0] != SP ||
        Base.Output != NdVar::reg(x86reg::RAX, Word))
      return false;
    const int64_t First = Spill.Targets.begin()->second;
    const int64_t Last = Spill.Targets.rbegin()->second;
    const int64_t Original = Calls.Pointer->Target;
    if (First != Original && Last != Original)
      return false;
    Spill.Reloaded = true;
    ++Index;
    return bodyBorrow(Block, Index, First == Original ? Last : First,
                      ArgumentSetup::Spill, Calls, UnboundCX, Work);
  }

  /// Every path into a shared comparison must carry a complete reload
  /// of the private pointer. Walk backwards only through blocks with
  /// that one continuation. No other read or write may intervene.
  bool reachesPointerTest(const LocalCalls &Calls, const std::set<va_t> &Arms,
                          size_t &Work) const {
    if (!Calls.Test)
      return Calls.Reloads.empty();
    const auto &Test = *Calls.Test;
    std::vector<std::pair<const LowBlock *, size_t>> Pending{
        {Test.Block, Test.Index}};
    std::set<int> Seen;
    size_t Matched = 0;
    while (!Pending.empty()) {
      const auto [Block, End] = Pending.back();
      Pending.pop_back();
      if (!Seen.insert(Block->Id).second ||
          !registration_abi::chargeCalleeWork(Work,
                                              1 + End + Block->Preds.size()))
        return false;
      const auto It = Calls.Reloads.find(Block->Id);
      size_t First = 0;
      if (It != Calls.Reloads.end()) {
        if (It->second.Reg != Test.Reg || It->second.Index > End)
          return false;
        First = It->second.Index;
        ++Matched;
      } else {
        if (Block->StartAddr == Func.Entry || Arms.count(Block->StartAddr) ||
            Block->Preds.empty() || !Block->ExceptionalPreds.empty())
          return false;
        for (int Id : Block->Preds) {
          const auto Pred = ById.find(Id);
          if (Pred == ById.end() || FilterBlocks.count(Id) ||
              Pred->second->Succs.size() != 1 ||
              Pred->second->Succs.front() != Block->Id)
            return false;
          Pending.emplace_back(Pred->second, Pred->second->Ops.size());
        }
      }
      for (size_t I = First; I < End; ++I) {
        const auto &Op = Block->Ops[I];
        if (writes(Op, Test.Reg) || isCall(Op) ||
            Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::RETURN)
          return false;
        for (unsigned K = 0; K < Op.NumInputs; ++K)
          if (overlaps(Op.Inputs[K], Test.Reg))
            return false;
      }
    }
    return Matched == Calls.Reloads.size();
  }

  /// A reload may feed a single adjacent access and a subsequent
  /// equality test. Keep the address private along every path to it.
  bool usePrivatePointer(const LowBlock &Block, size_t &Index,
                         LocalCalls &Calls, bool &UnboundCX,
                         std::set<uint64_t> &Aliases, size_t &Work) const {
    constexpr uint16_t Word = sizeof(uint32_t);
    const auto &Ops = Block.Ops;
    const auto &Load = Ops[Index];
    if (Index + 1 >= Ops.size() || !Load.Output.isTemp() ||
        Load.MemoryOrdering != NdMemoryOrdering::None)
      return false;
    const auto &Copy = Ops[Index + 1];
    const auto &Reg = Copy.Output;
    const auto AX = NdVar::reg(x86reg::RAX, Word);
    const auto CX = NdVar::reg(x86reg::RCX, Word);
    size_t Next = Index + 2;
    int64_t Delta = 0;
    if (Copy.Addr != Load.Addr || Copy.Opcode != NdOp::COPY ||
        Copy.NumInputs != 1 || Copy.Inputs[0] != Load.Output ||
        (Reg != AX && Reg != CX) ||
        (Next < Ops.size() && Ops[Next].Addr == Load.Addr))
      return false;
    const auto Keep = [&](size_t Last) {
      Calls.FaultRegisters.insert(Reg.Offset);
      Aliases.erase(Reg.Offset);
      if (Reg == CX)
        UnboundCX = true;
      Index = Last;
      return Calls.Reloads.emplace(Block.Id, PointerSite{&Block, Last + 1, Reg})
          .second;
    };
    if (Next == Ops.size())
      return Keep(Index + 1);
    if (Ops[Next].NumInputs && Ops[Next].Inputs[0] == LocalBase) {
      if (!localAddress(Ops, Next, LocalBase, Delta) ||
          Ops[Next].Opcode != NdOp::COPY)
        return Keep(Index + 1);
      Index = Next;
      return testPrivatePointer(Block, Index,
                                Chain.RealignedFrame->BaseOffset + Delta, Reg,
                                Calls, UnboundCX, Aliases, Work);
    }
    if (!localAddress(Ops, Next, Reg, Delta))
      return Keep(Index + 1);
    const auto &Access = Ops[Next];
    const bool Store = Access.Opcode == NdOp::STORE;
    if ((!Store && (Access.Opcode != NdOp::LOAD || !Access.Output.isTemp())) ||
        Access.NumInputs != (Store ? 2 : 1))
      return false;
    auto &Pointer = *Calls.Pointer;
    const int64_t At = Pointer.Target + Delta;
    const auto Width = Store ? Access.Inputs[1].Size : Access.Output.Size;
    if (!privateBytes(At, Width) || Pointer.touches(At, Width))
      return false;
    if (Store) {
      const auto &Source = Access.Inputs[1];
      if (!Source.isConst() && (!Source.isReg() || Width > Word ||
                                Source.Offset != (Reg == AX ? CX : AX).Offset ||
                                Aliases.count(Source.Offset)))
        return false;
      if (UnboundCX && overlaps(Source, CX))
        Calls.ReadsCarrier = true;
    }
    if (Reg == CX) {
      Calls.FaultRegisters.insert(x86reg::RCX);
      UnboundCX = true;
    }
    Aliases.erase(Reg.Offset);
    const auto Kind =
        Store ? OutlinedFilterUse::Kind::Write : OutlinedFilterUse::Kind::Read;
    Pointer.Accesses.push_back(
        {Kind, int32_t(At - Calls.Bias), Access.Addr, Width});
    if (isReadPast(Block, Next + 1, Reg, &Work, true))
      return Keep(Next);
    Index = Next;
    return true;
  }

  /// A register argument must be defined after installation on each
  /// incoming path. The ordinary body walk independently rules out uses
  /// of private addresses as scalars.
  bool definesPrintWord(const LowBlock &Exit, const NdVar &Reg,
                        size_t &Work) const {
    std::vector<const LowBlock *> Pending{&Exit};
    std::set<int> Seen;
    while (!Pending.empty()) {
      const auto *Block = Pending.back();
      Pending.pop_back();
      if (!Seen.insert(Block->Id).second ||
          !registration_abi::chargeCalleeWork(Work, 1 + Block->Ops.size() +
                                                        Block->Preds.size()))
        return false;
      bool Defined = false;
      for (const auto &Op : llvm::reverse(Block->Ops)) {
        if (Op.Addr <= Chain.ChainInstallVA)
          return false;
        if (Op.Output == Reg) {
          if (Op.Opcode == NdOp::COPY && Op.NumInputs && Op.Inputs[0] == SP)
            return false;
          Defined = true;
          break;
        }
        if (isCall(Op) && isScratch(Reg))
          return false;
      }
      if (Defined)
        continue;
      if (Block->Preds.empty() || !Block->ExceptionalPreds.empty())
        return false;
      for (int Id : Block->Preds) {
        const auto Pred = ById.find(Id);
        if (Pred == ById.end() || FilterBlocks.count(Id))
          return false;
        Pending.push_back(Pred->second);
      }
    }
    return true;
  }

  /// After a reset to the outer level the caller can print integer
  /// results. Accept either a consecutive run of pushes or complete
  /// stores through a copy of ESP. All local reads are still charged to
  /// the parent and checked against the private pointer and spill.
  bool printArguments(const LowBlock &Block, size_t &Index, LocalCalls &Calls,
                      size_t &Work) const {
    constexpr int64_t Word = sizeof(uint32_t);
    const auto &Ops = Block.Ops;
    const auto AX = NdVar::reg(x86reg::RAX, Word);
    const auto &First = Ops.front();
    const bool Reserved = First.Opcode == NdOp::COPY && First.Output == AX &&
                          First.NumInputs == 1 && First.Inputs[0] == SP;
    const auto CanPass = [&](const NdVar &V) {
      return V.isReg() && V.Size == Word && V.Offset <= x86reg::RDI &&
             !(V.Offset % x86reg::GeneralRegStride) && V != SP && V != FP &&
             V != LocalBase && !(Reserved && V == AX);
    };
    std::set<uint64_t> Defined;
    std::map<int64_t, const LowOp *> Words;
    const auto Base = Chain.RealignedFrame->BaseOffset;
    int64_t Stack = 0;
    size_t Next = Reserved ? 1 : 0;
    while (Next < Index) {
      const auto Addr = Ops[Next].Addr;
      std::optional<NdVar> Loaded;
      int64_t At = 0;
      if (Ops[Next].NumInputs && Ops[Next].Inputs[0] == LocalBase) {
        if (!localAddress(Ops, Next, LocalBase, At) || Next >= Index)
          return false;
        const auto &Read = Ops[Next++];
        At += Base;
        if (Read.Opcode != NdOp::LOAD || Read.NumInputs != 1 ||
            !Read.Output.isTemp() || Read.Output.Size != Word ||
            !privateBytes(At, Word) ||
            (Calls.Pointer && Calls.Pointer->touches(At, Word)) ||
            Next >= Index || Ops[Next].Addr != Addr)
          return false;
        Calls.noteRead(At);
        Calls.Direct.emplace_back(At, Word);
        if (Reserved) {
          const auto &Copy = Ops[Next++];
          if (Copy.Opcode != NdOp::COPY || Copy.NumInputs != 1 ||
              Copy.Inputs[0] != Read.Output || !CanPass(Copy.Output))
            return false;
          Defined.insert(Copy.Output.Offset);
          continue;
        }
        Loaded = Read.Output;
      }
      if (Reserved) {
        if (!localAddress(Ops, Next, AX, At) || At < 0 || At % Word ||
            !privateBytes(Base + At, Word))
          return false;
      } else {
        if (!changesSP(Ops[Next++], NdOp::INT_SUB, Word))
          return false;
        At = Stack -= Word;
      }
      if (Next >= Index || Words.size() >= limits::kMaxCallArgs)
        return false;
      const auto &Store = Ops[Next++];
      if (Store.Addr != Addr || Store.Opcode != NdOp::STORE ||
          Store.NumInputs != 2 || (!Reserved && Store.Inputs[0] != SP) ||
          Store.MemoryOrdering != NdMemoryOrdering::None ||
          Store.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          !Words.emplace(At, &Store).second)
        return false;
      const auto &Value = Store.Inputs[1];
      if (Value.Size != Word || (Loaded && Value != *Loaded))
        return false;
      if (!Loaded && !Value.isConst()) {
        if (!CanPass(Value) || (!Defined.count(Value.Offset) &&
                                !definesPrintWord(*Calls.Exit, Value, Work)))
          return false;
        Defined.insert(Value.Offset);
      }
    }
    const auto &Call = Ops[Index];
    if (Words.empty() || Call.Seq < 0 ||
        !registration_abi::isCheckedRegistrationPrint(
            *Image, Call, *Words.begin()->second, Words.size(), Work))
      return false;
    RegistrationDisplayFacts::PrivateStackCall Out{Call.Inputs[0].Offset, {}};
    for (const auto &[At, Store] : Words) {
      if (At != Stack || Store->Seq < 0)
        return false;
      Out.Stores.emplace_back(Store->Addr, Store->Seq);
      Stack += Word;
    }
    if (!Calls.Outgoing.emplace(std::pair{Call.Addr, Call.Seq}, std::move(Out))
             .second)
      return false;
    for (const auto Reg : {x86reg::RCX, x86reg::RDX})
      if (isReadPast(Block, Index + 1, NdVar::reg(Reg, Word), &Work))
        return false;
    for (auto Flag = x86reg::CF; Flag <= x86reg::OF; ++Flag)
      if (isReadPast(Block, Index + 1, NdVar::reg(Flag, 1), &Work))
        return false;
    const int64_t Bytes = int64_t(Words.size()) * Word;
    if (!Reserved)
      return restoreArguments(Block, Index, Bytes, Work);
    Calls.ReservedBytes = std::max(Calls.ReservedBytes, Bytes);
    return true;
  }

  /// The last two pushes can read an incoming object. The source register
  /// must have been loaded from a full incoming argument immediately before
  /// the first push. A register that still names a private local cannot do.
  bool incomingPairSource(const LowBlock &Block, size_t First) const {
    if (!First)
      return false;
    constexpr int64_t Word = sizeof(uint32_t);
    const auto &Ops = Block.Ops;
    const auto &Copy = Ops[First - 1];
    if (Copy.Opcode != NdOp::COPY || Copy.NumInputs != 1 ||
        Copy.Output != NdVar::reg(x86reg::RAX, Word) ||
        !Copy.Inputs[0].isTemp() || Copy.Inputs[0].Size != Word)
      return false;
    size_t Next = First - 1;
    while (Next && Ops[Next - 1].Addr == Copy.Addr)
      --Next;
    int64_t At;
    if (!localAddress(Ops, Next, FP, At) || At < 2 * Word || At % Word ||
        At + Word > limits::kMaxSourceCallBorrowedBytes || Next + 2 != First)
      return false;
    const auto &Read = Ops[Next];
    return Read.Opcode == NdOp::LOAD && Read.NumInputs == 1 &&
           Read.Output == Copy.Inputs[0];
  }

  /// A direct wrapper can call the one function passed on the stack and
  /// then adjust its EDX:EAX result. Account for each pushed word here.
  /// Neither activation may take any private parent address as an input.
  bool forwardedPair(const LowBlock &Block, size_t &Index, LocalCalls &Calls,
                     size_t &Work) const {
    constexpr int64_t Word = sizeof(uint32_t);
    if (!Image || Calls.Pointer || Calls.Saved || Calls.Selection)
      return false;
    const auto &Ops = Block.Ops;
    const auto AX = NdVar::reg(x86reg::RAX, Word);
    size_t Next = Index;
    std::vector<const LowOp *> Pushes;
    unsigned Loads = 0;
    while (Next < Ops.size() && Ops[Next].Opcode != NdOp::CALL) {
      if (Pushes.size() >= limits::kMaxCallArgs)
        return false;
      const va_t At = Ops[Next].Addr;
      std::optional<NdVar> Loaded;
      if (!changesSP(Ops[Next], NdOp::INT_SUB, Word)) {
        int64_t Offset;
        if (Pushes.empty() || Loads >= 2 ||
            (!Loads && !incomingPairSource(Block, Index)) ||
            !localAddress(Ops, Next, AX, Offset) ||
            Offset != (Loads ? 0 : Word))
          return false;
        const auto &Read = Ops[Next++];
        if (Read.Opcode != NdOp::LOAD || Read.NumInputs != 1 ||
            !Read.Output.isTemp() || Read.Output.Size != Word)
          return false;
        Loaded = Read.Output;
        ++Loads;
      } else if (Loads)
        return false;
      if (Next + 1 >= Ops.size() || Ops[Next].Addr != At ||
          !changesSP(Ops[Next], NdOp::INT_SUB, Word))
        return false;
      ++Next;
      const auto &Store = Ops[Next++];
      if (Store.Addr != At || Store.Opcode != NdOp::STORE ||
          Store.NumInputs != 2 || Store.Inputs[0] != SP || Store.Seq < 0 ||
          Store.MemoryOrdering != NdMemoryOrdering::None ||
          Store.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return false;
      const auto &Value = Store.Inputs[1];
      if (Value.Size != Word ||
          (Loaded
               ? Value != *Loaded
               : !Value.isConst() || (!Pushes.empty() &&
                                      isAddressProvenance(Value.Provenance))))
        return false;
      Pushes.push_back(&Store);
    }
    if (Next == Ops.size() || Pushes.empty() || Loads == 1)
      return false;
    std::reverse(Pushes.begin(), Pushes.end());
    Index = Next;
    return finishForwardedPair(Block, Index, Pushes, 0, Calls, Work);
  }

  /// At -O0 the caller builds its arguments in a reserved area and leaves
  /// a dead spill of ESP above them. Check the incoming loads in order.
  /// Require a single complete definition of each word, independent of
  /// the order of the stores.
  bool reservedPair(const LowBlock &Block, size_t &Index, bool FromPointer,
                    LocalCalls &Calls, size_t &Work) const {
    constexpr int64_t Word = sizeof(uint32_t);
    if (!Image || Calls.Pointer || Calls.Saved || Calls.Selection)
      return false;
    const auto &Ops = Block.Ops;
    const auto AX = NdVar::reg(x86reg::RAX, Word);
    const auto CX = NdVar::reg(x86reg::RCX, Word);
    const auto DX = NdVar::reg(x86reg::RDX, Word);
    size_t Next = Index;
    if (FromPointer) {
      for (const auto Reg : {CX, DX}) {
        int64_t At;
        if (Next >= Ops.size() || !localAddress(Ops, Next, AX, At) ||
            At != (Reg == CX ? 0 : Word) || Next + 1 >= Ops.size())
          return false;
        const auto &Read = Ops[Next++];
        const auto &Copy = Ops[Next++];
        if (Read.Opcode != NdOp::LOAD || Read.NumInputs != 1 ||
            !Read.Output.isTemp() || Read.Output.Size != Word ||
            Copy.Addr != Read.Addr || Copy.Opcode != NdOp::COPY ||
            Copy.NumInputs != 1 || Copy.Inputs[0] != Read.Output ||
            Copy.Output != Reg)
          return false;
      }
    }
    if (Next >= Ops.size())
      return false;
    const auto &Base = Ops[Next++];
    if (Base.Opcode != NdOp::COPY || Base.NumInputs != 1 ||
        Base.Inputs[0] != SP || Base.Output != AX)
      return false;
    const int64_t Bottom = Chain.RealignedFrame->BaseOffset;
    int64_t Spill;
    if (Next >= Ops.size() || !localAddress(Ops, Next, LocalBase, Spill) ||
        Spill < 0 || Spill % Word || !privateBytes(Bottom + Spill, Word))
      return false;
    const auto &Save = Ops[Next++];
    if (Save.Opcode != NdOp::STORE || Save.NumInputs != 2 ||
        Save.Inputs[1] != AX)
      return false;
    std::map<int64_t, const LowOp *> Slots;
    while (Next < Ops.size() && Ops[Next].Opcode != NdOp::CALL) {
      int64_t At;
      if (Slots.size() >= limits::kMaxCallArgs ||
          !localAddress(Ops, Next, AX, At) || At < 0 || At >= Spill ||
          At % Word || !privateBytes(Bottom + At, Word))
        return false;
      const auto &Store = Ops[Next++];
      if (Store.Opcode != NdOp::STORE || Store.NumInputs != 2 ||
          Store.Seq < 0 || Store.Inputs[1].Size != Word ||
          !Slots.emplace(At, &Store).second)
        return false;
    }
    if (Next == Ops.size() || Slots.empty())
      return false;
    std::vector<const LowOp *> Words;
    for (const auto &[At, Store] : Slots) {
      if (At != int64_t(Words.size()) * Word)
        return false;
      const auto &V = Store->Inputs[1];
      if (FromPointer && At < 2 * Word) {
        if (V != (At ? DX : CX))
          return false;
      } else if (!V.isConst() || (Words.size() + 1 < Slots.size() &&
                                  isAddressProvenance(V.Provenance)))
        return false;
      Words.push_back(Store);
    }
    Index = Next;
    return finishForwardedPair(Block, Index, Words, Spill + Word, Calls, Work);
  }

  bool finishForwardedPair(const LowBlock &Block, size_t &Index,
                           llvm::ArrayRef<const LowOp *> Words,
                           int64_t Reserved, LocalCalls &Calls,
                           size_t &Work) const {
    constexpr int64_t Word = sizeof(uint32_t);
    const auto &Call = Block.Ops[Index];
    const CallbackArgument Callback{Block, *Words.back(), Words.size() - 1};
    const auto Carriers =
        checkedForwardedPair(*Image, Call, Callback, Words.size(), Work);
    if (!Carriers || Call.Seq < 0)
      return false;
    for (auto Reg : *Carriers)
      if (Reg != FP.Offset)
        Calls.FaultRegisters.insert(Reg);
    Calls.Returned.push_back(
        {&Block, Index + 1, NdVar::reg(x86reg::RCX, Word)});
    Calls.IgnoreCX.insert(&Call);
    Calls.IgnoreDX.insert(&Call);
    RegistrationDisplayFacts::PrivateStackCall Out{Call.Inputs[0].Offset, {}};
    for (const auto *Store : Words)
      Out.Stores.emplace_back(Store->Addr, Store->Seq);
    if (!Calls.Outgoing.emplace(std::pair{Call.Addr, Call.Seq}, std::move(Out))
             .second)
      return false;
    if (!Reserved)
      return restoreArguments(Block, Index, int64_t(Words.size()) * Word, Work);
    // With no argument cleanup a caller can still see the wrapper's flags.
    for (auto Flag = x86reg::CF; Flag <= x86reg::OF; ++Flag)
      if (isReadPast(Block, Index + 1, NdVar::reg(Flag, 1), &Work))
        return false;
    // The final frame check rejects every read in this area, including
    // through a filter or a handler, up to and including the spill.
    Calls.ReservedBytes = std::max(Calls.ReservedBytes, Reserved);
    Calls.FaultRegisters.insert(x86reg::RAX);
    return true;
  }

  /// Once the record is installed, every use of ESI must be a bounded
  /// reference to this allocation. EBP-relative accesses must stay in
  /// the separate incoming argument area. In particular, an offset that
  /// happens to land in the right place for one padding is not enough.
  bool privateBody(const LowBlock &Block, bool Arm, LocalCalls &Calls,
                   size_t &Work) const {
    constexpr int64_t Word = sizeof(uint32_t);
    constexpr uint8_t Epilogue[] = {0x8d, 0x65, 0xf4, 0x5e,
                                    0x5f, 0x5b, 0x5d, 0xc3};
    va_t End = Block.EndAddr;
    if (Block.Succs.empty()) {
      if (End - Block.StartAddr < sizeof(Epilogue))
        return false;
      End -= sizeof(Epilogue);
      const uint8_t *Bytes = codeAt(End, sizeof(Epilogue));
      if (!Bytes ||
          !std::equal(std::begin(Epilogue), std::end(Epilogue), Bytes))
        return false;
    }
    const auto &Layout = *Chain.RealignedFrame;
    std::map<Location, int64_t> Locals, Incoming;
    const auto AX = NdVar::reg(x86reg::RAX, Word);
    va_t Instruction = InvalidVA;
    bool StackArgument = false;
    bool WroteArgument = false;
    bool Initializing = !Arm && followsInstall(Block);
    // The register used to install the record can still name the
    // allocation. Only a full overwrite kills such an alias.
    auto Aliases = InstallerAliases;
    const auto CX = NdVar::reg(x86reg::RCX, Word);
    bool UnboundCX = true;
    size_t Begin = 0;
    if (const auto *Exit = Calls.Exit;
        Exit && !Arm && Exit->EndAddr == Block.StartAddr &&
        Exit->Succs.size() == 1 && Exit->Succs.front() == Block.Id &&
        Block.Preds.size() == 1 && Block.Preds.front() == Exit->Id &&
        Block.ExceptionalPreds.empty()) {
      const auto Call = llvm::find_if(Block.Ops, isCall);
      if (Call != Block.Ops.end() && Call->Opcode == NdOp::CALL &&
          Call->NumInputs == 1 && Call->Inputs[0].isConst() &&
          Image->findImportStubAt(Call->Inputs[0].Offset)) {
        size_t Last = Call - Block.Ops.begin();
        if (!printArguments(Block, Last, Calls, Work) ||
            Block.Ops[Last].Addr >= End)
          return false;
        Begin = Last + 1;
        Aliases.erase(x86reg::RAX);
        Initializing = false;
      }
    }
    for (size_t Index = Begin; Index < Block.Ops.size(); ++Index) {
      const auto &Op = Block.Ops[Index];
      if (Op.Addr <= Chain.ChainInstallVA || Op.Addr >= End ||
          (Arm && Op.Addr < Block.StartAddr + 9))
        continue;
      if (Calls.Saved && Calls.Saved->Push == &Op) {
        if (Arm || WroteArgument || StackArgument ||
            !bodyBorrow(Block, Index, Calls.Pointer->Target,
                        ArgumentSetup::Reused, Calls, UnboundCX, Work) ||
            Block.Ops[Index].Addr >= End)
          return false;
        Aliases.erase(x86reg::RAX);
        Initializing = false;
        continue;
      }
      size_t Access = Index;
      int64_t At;
      const bool LoadPair = Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
                            Op.Inputs[0] == AX && Op.Output.isTemp() &&
                            incomingPairSource(Block, Index) &&
                            localAddress(Block.Ops, Access, AX, At) &&
                            Block.Ops[Access].Opcode == NdOp::LOAD;
      // A following LEA can instead begin a borrowed pointer argument.
      Access = Index + 1;
      const bool SpillSP =
          Op.Opcode == NdOp::COPY && Op.NumInputs == 1 && Op.Inputs[0] == SP &&
          Op.Output == AX && Access < Block.Ops.size() &&
          localAddress(Block.Ops, Access, LocalBase, At) &&
          Block.Ops[Access].Opcode == NdOp::STORE &&
          Block.Ops[Access].NumInputs == 2 && Block.Ops[Access].Inputs[1] == AX;
      if (LoadPair || SpillSP) {
        if (WroteArgument || StackArgument ||
            !reservedPair(Block, Index, LoadPair, Calls, Work) ||
            Block.Ops[Index].Addr >= End)
          return false;
        Aliases.erase(x86reg::RAX);
        Aliases.erase(x86reg::RDX);
        if (LoadPair) {
          Aliases.erase(x86reg::RCX);
          UnboundCX = false;
        }
        Initializing = false;
        continue;
      }
      if (changesSP(Op, NdOp::INT_SUB, Word)) {
        if (WroteArgument || StackArgument ||
            !forwardedPair(Block, Index, Calls, Work) ||
            Block.Ops[Index].Addr >= End)
          return false;
        Aliases.erase(x86reg::RAX);
        Aliases.erase(x86reg::RDX);
        Initializing = false;
        continue;
      }
      if (Op.Opcode == NdOp::INTRINSIC || writes(Op, LocalBase) ||
          writes(Op, SP) || writes(Op, FP))
        return false;
      for (const auto Reg : Aliases)
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (overlaps(Op.Inputs[I], NdVar::reg(Reg, Word)))
            return false;
      if (UnboundCX) {
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (overlaps(Op.Inputs[I], CX))
            Calls.ReadsCarrier = true;
        if (isCall(Op) && !StackArgument)
          Calls.ReadsCarrier = true;
        if (Op.Output == CX)
          UnboundCX = false;
      }
      if (Op.Output.isReg() && Op.Output.Size == Word)
        Aliases.erase(Op.Output.Offset);
      if (isCall(Op)) {
        Initializing = false;
        if (StackArgument != WroteArgument ||
            (!StackArgument && Aliases.count(x86reg::RCX)) ||
            !ignoresLocalBase(
                Op, StackArgument ? LeafInput::StackWord : LeafInput::ECX,
                Work))
          return false;
        // This leaf never reads incoming EDX. It need not overwrite it.
        Calls.IgnoreDX.insert(&Op);
        StackArgument = false;
        WroteArgument = false;
        continue;
      }
      // At -O0 clang-cl can address a reserved outgoing word via EAX.
      // The following leaf takes no incoming EAX and returns a fresh one.
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 && Op.Output == AX &&
          Op.Inputs[0] == SP) {
        StackArgument = true;
        continue;
      }
      if (Instruction != Op.Addr) {
        Locals = {{locationOf(LocalBase), Layout.BaseOffset}};
        if (StackArgument)
          Locals.emplace(locationOf(AX), Layout.BaseOffset);
        Incoming = {{locationOf(FP), 0}};
        Instruction = Op.Addr;
      }
      if (StackArgument && writes(Op, AX))
        return false;
      if (!WroteArgument && Op.Output.isReg() && Op.Output.Size == Word &&
          Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          Op.Inputs[0].Size == Word) {
        if (const auto At = distanceOf(Op, Locals)) {
          const size_t Select = Index + (Calls.Saved ? 3 : 2);
          if (!StackArgument && Calls.Selection && Op.Output == CX &&
              Select < Block.Ops.size() &&
              &Block.Ops[Select] == Calls.Selection) {
            const auto &Cond = Block.Ops[Select - 1];
            if (Cond.Addr == Op.Addr || Cond.Addr != Calls.Selection->Addr ||
                Cond.Opcode != NdOp::COPY || Cond.NumInputs != 1 ||
                Cond.Inputs[0] != NdVar::reg(x86reg::ZF, 1) ||
                !Cond.Output.isTemp() || Cond.Output.Size != 1 ||
                Cond.Output != Calls.Selection->Inputs[0])
              return false;
            Index = Select;
            Calls.Selection = nullptr;
            if (!bodyBorrow(Block, Index, *At, ArgumentSetup::ConditionalMove,
                            Calls, UnboundCX, Work) ||
                Block.Ops[Index].Addr >= End)
              return false;
            // The checked call returns a full scalar in EAX. It has
            // overwritten any address left by the installation.
            Aliases.erase(x86reg::RAX);
            Initializing = false;
            continue;
          }
          if (!StackArgument && Calls.Pointer &&
              testPrivatePointer(Block, Index, *At, std::nullopt, Calls,
                                 UnboundCX, Aliases, Work)) {
            if (Block.Ops[Index].Addr >= End)
              return false;
            continue;
          }
          if (!StackArgument && Initializing &&
              (Op.Output == AX || savedAddressRegister(Op.Output)) &&
              savePrivatePointer(Block, Index, *At, Calls, Work)) {
            if (Block.Ops[Index].Addr >= End)
              return false;
            continue;
          }
          if (Op.Output != (StackArgument ? CX : AX))
            return false;
          if (!StackArgument && !Arm && Calls.Pointer &&
              spillSelection(Block, Index, *At, Calls, Work)) {
            if (Block.Ops[Index].Addr >= End)
              return false;
            continue;
          }
          const auto Setup =
              StackArgument ? ArgumentSetup::Reserved : ArgumentSetup::Push;
          if (!bodyBorrow(Block, Index, *At, Setup, Calls, UnboundCX, Work) ||
              Block.Ops[Index].Addr >= End)
            return false;
          Initializing = false;
          StackArgument = false;
          continue;
        }
      }
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        const auto &V = Op.Inputs[I];
        if (overlaps(V, SP) || ((overlaps(V, LocalBase) || overlaps(V, FP) ||
                                 (StackArgument && overlaps(V, AX))) &&
                                V.Size != Word))
          return false;
        if (!Locals.count(locationOf(V)) && !Incoming.count(locationOf(V)))
          continue;
        if (I != 0)
          return false;
        if (Op.Opcode != NdOp::LOAD && Op.Opcode != NdOp::STORE &&
            (!Op.Output.isTemp() || Op.Output.Size < Word ||
             (!distanceOf(Op, Locals) && !distanceOf(Op, Incoming))))
          return false;
      }
      if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) {
        const bool Store = Op.Opcode == NdOp::STORE;
        const auto Key = locationOf(Op.Inputs[0]);
        const uint16_t Size = Store ? Op.Inputs[1].Size : Op.Output.Size;
        if (Op.MemoryAddressSpace == NdMemoryAddressSpace::X86FS && Store &&
            Size == Word && !Locals.count(Key) && !Incoming.count(Key))
          continue;
        if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          return false;
        if (const auto It = Locals.find(Key); It != Locals.end()) {
          const int64_t Offset = It->second;
          if (!Store)
            Calls.noteRead(Offset);
          if (Store && Offset == -Word) {
            Initializing = false;
            if (Size == Word && Op.Inputs[1].isConst() &&
                signedValue(Op.Inputs[1]) == -1 &&
                Index + 1 == Block.Ops.size())
              Calls.Exit = &Block;
          }
          if (Calls.Spill && Calls.Spill->touches(Offset, Size)) {
            if (Store || StackArgument || Arm || Size != Word ||
                Offset != Calls.Spill->Slot ||
                !reloadSelection(Block, Index, Calls, UnboundCX, Work) ||
                Block.Ops[Index].Addr >= End)
              return false;
            // reloadSelection also consumed the checked call.
            Aliases.erase(x86reg::RAX);
            Initializing = false;
            continue;
          }
          Calls.Direct.emplace_back(Offset, Size);
          if (Calls.Pointer && Calls.Pointer->touches(Offset, Size)) {
            if (Store || StackArgument || Size != Word ||
                Offset != Calls.Pointer->Slot ||
                !usePrivatePointer(Block, Index, Calls, UnboundCX, Aliases,
                                   Work) ||
                Block.Ops[Index].Addr >= End)
              return false;
            continue;
          }
          if (StackArgument && Store && Offset < Layout.BaseOffset + Word)
            WroteArgument = Offset == Layout.BaseOffset && Size == Word;
          if (!privateBytes(Offset, Size) &&
              !(Size == Word && !Store && Offset == -RuntimeFrameAboveRecord) &&
              !(Size == Word && Store && Offset == -Word &&
                Op.Inputs[1].isConst()))
            return false;
        } else if (Store || !Incoming.count(Key)) {
          if ((Store && !Op.Inputs[1].isConst()) ||
              !accessesImage(Block, Op, Work))
            return false;
        } else if (Incoming.at(Key) < 2 * Word ||
                   Incoming.at(Key) + Size >
                       limits::kMaxSourceCallBorrowedBytes)
          return false;
      }
      note(Op, Locals);
      note(Op, Incoming);
    }
    return !StackArgument;
  }

  /// First exclude unrelated accesses to the pointer itself. The only
  /// borrowed write allowed there is the checked replacement. At a reload
  /// either value can still reach a handler, so check both destinations.
  bool recordPointerAccesses(const PrivatePointer &Pointer, int64_t Bias,
                             std::vector<OutlinedFilterUse> &Borrowed) const {
    const auto TouchesPointer = [&](const OutlinedFilterUse &Use) {
      return Pointer.touches(Use.FromFrame + Bias, Use.Size);
    };
    if ((!Pointer.Tested && Pointer.Accesses.empty() &&
         Pointer.CalleeReads.empty()) ||
        llvm::any_of(IndirectUses, TouchesPointer) ||
        llvm::any_of(Borrowed, TouchesPointer))
      return false;
    Borrowed.insert(Borrowed.end(), Pointer.Accesses.begin(),
                    Pointer.Accesses.end());
    for (const auto Site : Pointer.CalleeReads)
      Borrowed.push_back({OutlinedFilterUse::Kind::Read,
                          int32_t(Pointer.Slot - Bias), Site,
                          sizeof(uint32_t)});
    const auto &Update = Pointer.Replacement;
    if (!Update)
      return true;
    for (const auto Site : Update->Calls)
      Borrowed.push_back({OutlinedFilterUse::Kind::Write,
                          int32_t(Pointer.Slot - Bias), Site,
                          sizeof(uint32_t)});
    if (Update->Target == Pointer.Target)
      return true;
    for (auto Use : Pointer.Accesses) {
      const int64_t At = Use.FromFrame + Bias + Update->Target - Pointer.Target;
      if (!privateBytes(At, Use.Size) || Pointer.touches(At, Use.Size))
        return false;
      Use.FromFrame = int32_t(At - Bias);
      Borrowed.push_back(Use);
    }
    return true;
  }

  /// Repeated calls name distinct sites. Require every path into each
  /// site to come forward from the installation. Revisiting the first
  /// site could expose an object it never checked.
  bool seesInitialPointer(const LowBlock &Site, const std::set<va_t> &Arms,
                          size_t &Work) const {
    std::vector<const LowBlock *> Pending{&Site};
    std::set<int> Seen;
    while (!Pending.empty()) {
      const auto *Block = Pending.back();
      Pending.pop_back();
      if (!Seen.insert(Block->Id).second)
        continue;
      if (!registration_abi::chargeCalleeWork(Work, 1 + Block->Preds.size()) ||
          !Block->ExceptionalPreds.empty() || Arms.count(Block->StartAddr) ||
          FilterBlocks.count(Block->Id))
        return false;
      if (Block->StartAddr <= Chain.ChainInstallVA &&
          Chain.ChainInstallVA < Block->EndAddr)
        continue;
      if (Block->Preds.empty())
        return false;
      for (const int Id : Block->Preds) {
        const auto Pred = ById.find(Id);
        if (Pred == ById.end() || Pred->second->StartAddr >= Block->StartAddr)
          return false;
        Pending.push_back(Pred->second);
      }
    }
    return true;
  }

  bool onlyPrivateLocals(int64_t Bias) {
    std::map<va_t, std::vector<BorrowedOffset>> Arguments;
    std::vector<OutlinedFilterUse> Borrowed;
    LocalCalls Calls{Bias, Borrowed};
    std::set<va_t> Arms;
    for (const auto &S : Chain.Scopes)
      Arms.insert(S.HandlerVA);
    for (const auto &Use : IndirectUses) {
      const int64_t At = Use.FromFrame + Bias;
      if (Use.What == OutlinedFilterUse::Kind::Read &&
          At == -RuntimeFrameAboveRecord - int64_t(sizeof(uint32_t)) &&
          Use.Size == sizeof(uint32_t))
        continue;
      if (Use.What == OutlinedFilterUse::Kind::Address) {
        auto &Slots = Arguments[Use.Addr];
        if (!Use.StackArgument || *Use.StackArgument != Slots.size() ||
            !privateBytes(At, 1))
          return false;
        Slots.push_back(Use.FromFrame);
      } else if (!privateBytes(At, Use.Size))
        return false;
    }
    size_t Work = 0;
    va_t End = 0;
    for (const auto &[Start, Block] : ByStart) {
      if (Start < End || Start >= Block->EndAddr ||
          (Start != Func.Entry &&
           Func.OrdinaryModuleAnalysisRoots.count(Start)) ||
          !registration_abi::chargeCalleeWork(Work, 1 + Block->Ops.size()))
        return false;
      End = Block->EndAddr;
      if (FilterBlocks.count(Block->Id)) {
        if (Start == Func.Entry || Arms.count(Start))
          return false;
        for (const auto &[Index, Op] : llvm::enumerate(Block->Ops)) {
          if (Op.Opcode == NdOp::INTRINSIC)
            return false;
          if (!isCall(Op))
            continue;
          const auto Arg = Arguments.find(Op.Addr);
          if (Arg == Arguments.end()) {
            if (!ignoresLocalBase(Op, LeafInput::FilterWords, Work))
              return false;
            continue;
          }
          BorrowedLocal Local{Arg->second,
                              Bias,
                              Borrowed,
                              Calls.FaultRegisters,
                              Calls.Pointer ? &*Calls.Pointer : nullptr,
                              true};
          if (!ignoresLocalBase(Op, LeafInput::StackWord, Work, &Local))
            return false;
          // A comparison can leave private addresses in scratch registers.
          // Check both the caller and every handler.
          for (const auto Carrier : Local.Carriers) {
            const auto Reg = NdVar::reg(Carrier, sizeof(uint32_t));
            if (isReadPast(*Block, Index + 1, Reg, &Work, true))
              return false;
            Calls.FaultRegisters.insert(Carrier);
          }
          Arguments.erase(Arg);
        }
        continue;
      }
      if (Start < Func.Entry ||
          (Arms.count(Start) && Start <= Chain.ChainInstallVA) ||
          (Block->Preds.empty() && Start != Func.Entry && !Arms.count(Start)) ||
          !privateBody(*Block, Arms.count(Start), Calls, Work))
        return false;
    }
    if (!Arguments.empty() || Calls.Selection || Calls.Saved ||
        !reachesPointerTest(Calls, Arms, Work))
      return false;
    if (Calls.UsesCarrier && Calls.ReadsCarrier)
      return false;
    for (const auto *Site : Calls.BeforeReplacement)
      if (!seesInitialPointer(*Site, Arms, Work))
        return false;
    for (const auto &Site : Calls.Returned) {
      const auto &Ignore =
          Site.Reg.Offset == x86reg::RCX ? Calls.IgnoreCX : Calls.IgnoreDX;
      if (isReadPast(*Site.Block, Site.Index, Site.Reg, &Work, true, &Ignore))
        return false;
    }
    if (Calls.Pointer) {
      if (!recordPointerAccesses(*Calls.Pointer, Bias, Borrowed))
        return false;
      Calls.FaultRegisters.insert(x86reg::RAX);
    }
    if (!Calls.FaultRegisters.empty()) {
      // An exception can transfer control before the next ordinary
      // definition. Check the handler paths independently as well.
      for (const auto Root : Arms) {
        const auto It = ByStart.find(Root);
        if (It == ByStart.end())
          return false;
        const auto Reads = [&](uint64_t Reg) {
          // A checked scalar wrapper takes no incoming ECX. Still follow
          // an interrupted activation's stack address past it.
          const auto *NoInput =
              Reg == x86reg::RCX && !Calls.Pointer ? &Calls.IgnoreCX : nullptr;
          return isReadPast(*It->second, 0, NdVar::reg(Reg, sizeof(uint32_t)),
                            &Work, true, NoInput);
        };
        if (llvm::any_of(Calls.FaultRegisters, Reads))
          return false;
      }
    }
    if (const auto &Spill = Calls.Spill) {
      // No direct, borrowed or handler access can alias the spill,
      // including accesses seen before either predecessor.
      const auto Touches = [&](const OutlinedFilterUse &Use) {
        return Spill->touches(Use.FromFrame + Bias, Use.Size ? Use.Size : 1);
      };
      if (!Spill->Reloaded ||
          llvm::any_of(Calls.Direct,
                       [&](const auto &Access) {
                         return Spill->touches(Access.first, Access.second);
                       }) ||
          llvm::any_of(IndirectUses, Touches) ||
          llvm::any_of(Borrowed, Touches))
        return false;
    }
    if (Calls.ReservedBytes) {
      const int64_t End =
          Chain.RealignedFrame->BaseOffset + Calls.ReservedBytes;
      const auto TouchesSlot = [&](const OutlinedFilterUse &Use) {
        return Use.FromFrame + Bias < End;
      };
      if ((Calls.LowestRead && *Calls.LowestRead < End) ||
          llvm::any_of(IndirectUses, TouchesSlot) ||
          llvm::any_of(Borrowed, TouchesSlot))
        return false;
    }
    for (const auto &Use : Borrowed)
      if (Use.What != OutlinedFilterUse::Kind::Address &&
          !chargeAccess(Use.Size))
        return false;
    Facts.PrivateStackCalls = std::move(Calls.Outgoing);
    IndirectUses.insert(IndirectUses.end(), Borrowed.begin(), Borrowed.end());
    return true;
  }

  /// The loader checked the installer's bytes up to its store to FS:[0].
  /// Require the same ESI definition on one path, with no second way into
  /// that prefix. The entry EBP and the runtime EBP are distinct.
  LowOp *localBaseDefinition() {
    const auto &Layout = *Chain.RealignedFrame;
    constexpr int64_t Word = sizeof(uint32_t);
    if (!Layout.hasSavedParentFrame() || SharedSave ||
        Layout.Alignment < limits::kMinRegistrationFrameAlignment ||
        Layout.Alignment > limits::kMaxRegistrationFrameAlignment ||
        (Layout.Alignment & (Layout.Alignment - 1)) ||
        Layout.AllocationBytes > limits::kMaxSourceCallBorrowedBytes ||
        int64_t(Layout.AllocationBytes) + Layout.BaseOffset < 0 ||
        Layout.SavedParentFrameOffset < Layout.BaseOffset ||
        Layout.SavedParentFrameOffset + Word > kSavedStackSlot ||
        Chain.RegistrationOffset != -RuntimeFrameAboveRecord ||
        Chain.TryLevelOffset != -Word || Chain.SeededTryLevel != -1 ||
        Func.Entry != EH.CodeRange.Begin || Func.Entry >= Layout.DefinitionVA ||
        Layout.DefinitionVA >= Chain.ChainInstallVA || Chain.Scopes.empty() ||
        llvm::any_of(
            Chain.Scopes,
            [](const auto &Scope) {
              return Scope.IsFinally || !Scope.HandlerVA;
            }) ||
        ByStart.size() != Func.Blocks.size() ||
        ById.size() != Func.Blocks.size() || !ByStart.count(Func.Entry))
      return nullptr;
    LowBlock *Block = ByStart.at(Func.Entry);
    if (!Block->Preds.empty())
      return nullptr;
    LowOp *Definition = nullptr;
    for (;;) {
      if (Block->EndAddr <= Block->StartAddr)
        return nullptr;
      for (LowOp &Op : Block->Ops) {
        if (Op.Addr == Layout.DefinitionVA && Op.Output == LocalBase) {
          if (Definition || Op.Opcode != NdOp::COPY || Op.NumInputs != 1 ||
              Op.Inputs[0] != SP)
            return nullptr;
          Definition = &Op;
        } else if (Definition && Op.Addr <= Chain.ChainInstallVA &&
                   (writes(Op, LocalBase) || writes(Op, FP) || writes(Op, SP)))
          return nullptr;
      }
      if (Block->EndAddr > Chain.ChainInstallVA)
        return Definition;
      const auto Next = ByStart.find(Block->EndAddr);
      if (Next == ByStart.end() || Block->Succs.size() != 1 ||
          Block->Succs.front() != Next->second->Id ||
          Next->second->Preds.size() != 1 ||
          Next->second->Preds.front() != Block->Id)
        return nullptr;
      Block = Next->second;
    }
  }

  /// The runtime enters a handler with EBP sixteen bytes above the record.
  /// Where that is not the frame's EBP, as clang-cl has it, or nothing says
  /// where the record is, the handlers' code cannot be read as this function's.
  bool readsLikeItsRuntime() {
    LowOp *Definition = nullptr;
    if (Chain.RealignedFrame) {
      Definition = localBaseDefinition();
      if (!Definition)
        return false;
      LocalOffset =
          -int64_t(Chain.RealignedFrame->AllocationBytes) -
          int64_t(registration_display::EH3SaveWords * sizeof(uint32_t));
    }
    if (SharedSave)
      return true;
    std::map<int64_t, int64_t> Saved;
    std::vector<PrologueStore> Builds;
    va_t Installed = 0;
    std::optional<int64_t> Record;
    std::optional<int64_t> Stack;
    const std::map<Location, int64_t> Prologue =
        walkPrologue(Saved, Builds, Installed, Record, Stack);
    const auto Frame = Prologue.find(locationOf(FP));
    if (Frame == Prologue.end() || !Record)
      return false;
    const int64_t Bias = Frame->second - RuntimeFrameAboveRecord - *Record;
    if (LocalOffset) {
      const auto &Layout = *Chain.RealignedFrame;
      const auto Parent =
          Saved.find(Frame->second - Bias + Layout.SavedParentFrameOffset);
      const auto SavedSP = Saved.find(Frame->second - Bias + kSavedStackSlot);
      if (Frame->second != -int64_t(sizeof(uint32_t)) || Bias <= 0 ||
          Bias != Layout.BaseOffset - *LocalOffset ||
          Installed != Chain.ChainInstallVA ||
          Stack != Frame->second + *LocalOffset || Parent == Saved.end() ||
          Parent->second != Frame->second || SavedSP == Saved.end() ||
          SavedSP->second != *Stack || !readOutlinedEntries(Bias) ||
          !onlyPrivateLocals(Bias))
        return false;
      // ESI now names only storage inside the local area. No use can
      // distinguish the two possible amounts of alignment padding.
      Definition->Opcode = NdOp::INT_ADD;
      Definition->Inputs[0] = FP;
      Definition->addInput(
          NdVar::scalar(static_cast<uint64_t>(*LocalOffset), sizeof(uint32_t)));
    } else if (!Bias)
      return true;
    else if (Bias < 0 || Bias > kMaxRuntimeFrameBias ||
             Bias % int64_t(sizeof(uint32_t)) || !readOutlinedEntries(Bias))
      return false;
    RuntimeBias = Bias;
    Facts.RecordFromFrame =
        static_cast<int32_t>(-RuntimeFrameAboveRecord - Bias);
    return true;
  }

  /// What the handlers of a frame clang-cl compiled do about it:
  ///
  ///     mov  esp, [ebp - 0x18]        ; an `__except` arm
  ///     add  ebp, 0xc
  ///
  ///     push ebp                      ; a `__finally` handler
  ///     sub  esp, 0x10                ; or push eax
  ///     add  ebp, 0xc
  ///     ...
  ///     call <the body>
  ///     add  esp, 0x10
  ///     pop  ebp
  ///     ret
  ///
  ///     push ebp                      ; a filter
  ///     mov  ebp, esp
  ///     mov  eax, [ebp]               ; what the runtime left in EBP
  ///
  /// With those instructions gone an arm and a `__finally` handler run in the
  /// frame as MSVC's do.  A handler of any other shape leaves the whole frame
  /// as it was.  A filter is a function like any other and keeps all its code:
  /// the one thing it knows of this frame is what the runtime left in EBP.
  bool readOutlinedEntries(int64_t Bias) {
    std::vector<LowOp *> Erased;
    std::vector<std::pair<LowOp *, LowOp>> Replaced;
    for (const RegistrationScopeRecord &Scope : Chain.Scopes)
      if (Scope.IsFinally
              ? !readOutlinedFinally(Scope.HandlerVA, Bias, Erased)
              : !readOutlinedArm(Scope.HandlerVA, Bias, Erased, Replaced) ||
                    (Scope.FilterVA &&
                     !readOutlinedFilter(Scope.FilterVA, Bias)))
        return false;
    for (auto &[Op, New] : Replaced)
      *Op = New;
    for (LowOp *Op : Erased)
      erase(*Op);
    return true;
  }

  /// The bytes at \p Address, when the image can say.
  const uint8_t *codeAt(va_t Address, size_t Size) const {
    return Image ? Image->readVA(Address, Size) : nullptr;
  }

  /// The address after `add ebp, Bias` at \p Address.
  std::optional<va_t> afterFrameAdd(va_t Address, int64_t Bias) const {
    const uint8_t *Code = codeAt(Address, 3);
    if (!Code || Code[0] != 0x83 || Code[1] != 0xc5 || int64_t(Code[2]) != Bias)
      return std::nullopt;
    return Address + 3;
  }

  /// `push ebp` at \p Address: the store goes, and the stack stays as it was
  /// for what the handler keeps on it.
  bool erasePushOfFrame(LowBlock &Block, va_t Address,
                        std::vector<LowOp *> &Erased) const {
    return erasePush(Block, Address, {0x55}, Erased);
  }

  /// The same for a push at \p Address of one of the registers \p Opcodes push.
  bool erasePush(LowBlock &Block, va_t Address,
                 std::initializer_list<uint8_t> Opcodes,
                 std::vector<LowOp *> &Erased) const {
    const uint8_t *Code = codeAt(Address, 1);
    if (!Code || !llvm::is_contained(Opcodes, Code[0]))
      return false;
    bool Found = false;
    for (LowOp &Op : Block.Ops)
      if (Op.Addr == Address && Op.Opcode == NdOp::STORE) {
        Erased.push_back(&Op);
        Found = true;
      }
    return Found;
  }

  void eraseInstruction(LowBlock &Block, va_t Address,
                        std::vector<LowOp *> &Erased) const {
    for (LowOp &Op : Block.Ops)
      if (Op.Addr == Address)
        Erased.push_back(&Op);
  }

  /// mov esp,[ebp-24]; lea esi,[ebp+base]; mov ebp,[esi+parent].
  /// In the display frame EBP already denotes the caller-facing frame,
  /// so rebase the LEA and consume the reload of that same EBP.
  bool
  restoreLocalBase(LowBlock &Block, va_t Root, std::vector<LowOp *> &Erased,
                   std::vector<std::pair<LowOp *, LowOp>> &Replaced) const {
    const auto &Layout = *Chain.RealignedFrame;
    const uint8_t *Code = codeAt(Root, 9);
    if (!Code || !Block.Preds.empty() || Block.EndAddr - Root < 9 ||
        int8_t(Code[2]) != kSavedStackSlot || Code[3] != 0x8d ||
        Code[4] != 0x75 || int8_t(Code[5]) != Layout.BaseOffset ||
        Code[6] != 0x8b || Code[7] != 0x6e ||
        int8_t(Code[8]) + int64_t(Layout.BaseOffset) !=
            Layout.SavedParentFrameOffset)
      return false;
    LowOp *Local = nullptr;
    bool Stack = false, Base = false, Parent = false;
    for (LowOp &Op : Block.Ops) {
      Stack |= Op.Addr == Root && Op.Output == SP;
      Base |= Op.Addr == Root + 3 && Op.Output == LocalBase;
      Parent |= Op.Addr == Root + 6 && Op.Output == FP;
      if (Op.Addr == Root + 3 && Op.Opcode == NdOp::INT_ADD &&
          Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
          signedValue(Op.Inputs[1]) == Layout.BaseOffset)
        Local = &Op;
    }
    if (!Local || !Stack || !Base || !Parent)
      return false;
    LowOp New = *Local;
    New.Inputs[1].Offset = static_cast<uint64_t>(*LocalOffset);
    Replaced.emplace_back(Local, New);
    eraseInstruction(Block, Root + 6, Erased);
    return true;
  }

  bool readOutlinedArm(va_t Root, int64_t Bias, std::vector<LowOp *> &Erased,
                       std::vector<std::pair<LowOp *, LowOp>> &Replaced) const {
    const auto It = ByStart.find(Root);
    const uint8_t *Code = codeAt(Root, 3);
    if (It == ByStart.end() || !Code || Code[0] != 0x8b || Code[1] != 0x65)
      return false;
    if (LocalOffset) {
      if (!restoreLocalBase(*It->second, Root, Erased, Replaced))
        return false;
    } else if (!afterFrameAdd(Root + 3, Bias))
      return false;
    LowOp *Slot = nullptr;
    for (LowOp &Op : It->second->Ops)
      if (Op.Addr == Root && Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 &&
          Op.Inputs[1].isConst()) {
        Slot = &Op;
        break;
      }
    if (!Slot)
      return false;
    LowOp New = *Slot;
    New.Inputs[1].Offset =
        static_cast<uint64_t>(signedValue(Slot->Inputs[1]) - Bias);
    Replaced.emplace_back(Slot, New);
    if (!LocalOffset)
      eraseInstruction(*It->second, Root + 3, Erased);
    return true;
  }

  /// The writes of the frame pointer past the handler's start: its `pop ebp`.
  void erasePopsOfFrame(int First, std::vector<LowOp *> &Erased) const {
    for (const int Id : reachedFrom(First))
      for (LowOp &Op : ById.at(Id)->Ops)
        if (Op.Output == FP)
          Erased.push_back(&Op);
  }

  bool readOutlinedFinally(va_t Root, int64_t Bias,
                           std::vector<LowOp *> &Erased) const {
    const auto It = ByStart.find(Root);
    if (It == ByStart.end() || !erasePushOfFrame(*It->second, Root, Erased))
      return false;
    va_t At = Root + 1;
    // It makes room for its calls, one word of it with a push of EAX, ECX or
    // EDX, whose value means nothing there.
    if (const uint8_t *Code = codeAt(At, 2);
        Code && Code[1] == 0xec && (Code[0] == 0x83 || Code[0] == 0x81))
      At += Code[0] == 0x83 ? 3 : 6;
    else if (erasePush(*It->second, At, {0x50, 0x51, 0x52}, Erased))
      ++At;
    if (!afterFrameAdd(At, Bias))
      return false;
    const size_t Before = Erased.size();
    erasePopsOfFrame(It->second->Id, Erased);
    // The `add ebp` itself is one of those writes.
    return Erased.size() > Before;
  }

  bool readOutlinedFilter(va_t Root, int64_t Bias) {
    const auto It = ByStart.find(Root);
    if (It == ByStart.end())
      return false;
    if (FilterBlocks.count(It->second->Id))
      return true;
    const std::set<int> Reached = reachedFrom(It->second->Id);
    std::vector<const LowBlock *> Blocks;
    for (const int Id : Reached)
      Blocks.push_back(ById.at(Id));
    const auto Uses =
        outlinedFilterUses(Blocks, *It->second, -Bias, LocalOffset.has_value());
    if (!Uses)
      return false;
    // Distinct filter entries can share a suffix. Count each visit.
    for (const auto &Use : *Uses)
      if (Use.What != OutlinedFilterUse::Kind::Address &&
          !chargeAccess(Use.Size))
        return false;
    FilterBlocks.insert(Reached.begin(), Reached.end());
    IndirectUses.insert(IndirectUses.end(), Uses->begin(), Uses->end());
    return true;
  }

  /// Where a call is passed a word: in a register, or at a distance above its
  /// stack pointer.
  using PassedAt = std::pair<VnodeSpace, int64_t>;
  using PassedWords = std::map<PassedAt, Held>;

  /// The words the call at \p Index of \p Block can be passed that are a
  /// number or the frame's own address.
  PassedWords passedTo(const LowBlock &Block, size_t Index) const {
    const auto Known = [](const std::set<Held> &Values) -> std::optional<Held> {
      for (const Held &Value : Values)
        if (Value.What == Held::Kind::Constant || Value == OwnFrame)
          return Value;
      return std::nullopt;
    };
    const auto ValueAt = [&](const NdVar &V, size_t At) -> std::optional<Held> {
      if (V.isConst())
        return Held::constant(V);
      if (V == FP)
        return OwnFrame;
      return V.isReg() ? Known(heldValues(Block, At, V)) : std::nullopt;
    };
    PassedWords Words;
    for (const uint64_t Reg : {x86reg::RCX, x86reg::RDX}) {
      auto Value = ValueAt(NdVar::reg(Reg, sizeof(uint32_t)), Index);
      if (!Value) // `mov cl, 1`
        Value = ValueAt(NdVar::reg(Reg, 1), Index);
      if (Value)
        Words.emplace(PassedAt{VnodeSpace::REG, Reg}, *Value);
    }
    std::map<Location, int64_t> Stack{{locationOf(SP), 0}};
    std::map<int64_t, Held> Stored;
    for (size_t I = 0; I < Index; ++I) {
      const LowOp &Op = Block.Ops[I];
      if (isCall(Op)) {
        Stored.clear();
        for (const uint64_t Scratch : {x86reg::RAX, x86reg::RCX, x86reg::RDX})
          Stack.erase(locationOf(NdVar::reg(Scratch, sizeof(uint32_t))));
      } else if (Op.Opcode == NdOp::STORE) {
        const auto At = Op.NumInputs == 2 && Op.Inputs[0].Size >= SP.Size
                            ? Stack.find(locationOf(Op.Inputs[0]))
                            : Stack.end();
        // A byte store can change either the frame pointer or the flag.
        // Do not retain a word after an unplaced or overlapping write.
        if (At == Stack.end() || !Op.Inputs[1].Size ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Op.MemoryOrdering != NdMemoryOrdering::None ||
            At->second < -limits::kMaxFrameSize ||
            At->second > limits::kMaxFrameSize) {
          Stored.clear();
          continue;
        }
        constexpr int64_t Word = sizeof(uint32_t);
        const int64_t Start = At->second;
        Stored.erase(Stored.upper_bound(Start - Word),
                     Stored.lower_bound(Start + Op.Inputs[1].Size));
        if (Op.Inputs[1].Size == Word)
          if (const auto Value = ValueAt(Op.Inputs[1], I))
            Stored.emplace(Start, *Value);
      } else {
        if (mayStoreUnnamed(Op))
          Stored.clear();
        note(Op, Stack);
      }
    }
    if (const auto Top = Stack.find(locationOf(SP)); Top != Stack.end())
      for (const auto &[At, Value] : Stored)
        if (At >= Top->second && Top->second >= -limits::kMaxFrameSize)
          Words.emplace(PassedAt{VnodeSpace::STACK, At - Top->second}, Value);
    return Words;
  }

  /// The index of the one `call` \p Body does, when that is all it does: it
  /// writes registers and that call's own arguments besides.
  std::optional<size_t> onlyCallOf(const FinallyBody &Body) const {
    if (Body.Blocks.size() != 1)
      return std::nullopt;
    const LowBlock &Block = *ById.at(*Body.Blocks.begin());
    std::optional<size_t> Call;
    std::map<Location, int64_t> Stack{{locationOf(SP), 0}};
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const LowOp &Op = Block.Ops[I];
      if (isCall(Op)) {
        if (Call || Op.Opcode != NdOp::CALL || Op.NumInputs != 1 ||
            !Op.Inputs[0].isConst())
          return std::nullopt;
        Call = I;
      } else if (Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::LOAD) {
        if (Op.NumInputs != (Op.Opcode == NdOp::STORE ? 2 : 1) ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Op.MemoryOrdering != NdMemoryOrdering::None ||
            !Stack.count(locationOf(Op.Inputs[0])) ||
            (Op.Opcode == NdOp::STORE && Call))
          return std::nullopt;
      } else if (opcodeMayRaise(Op.Opcode) || mayStoreUnnamed(Op)) {
        return std::nullopt;
      }
      note(Op, Stack);
    }
    return Call;
  }

  /// clang-cl compiles a `__finally` body to a function of its own, which its
  /// handler calls with the frame's address and a 1 that says the scope
  /// unwinds, where the body asks.  The normal path calls it with the same
  /// address and a 0, or with what tells its ways out apart.  A handler can
  /// also hold the body itself: a function that calls is one like any other,
  /// and no source hands it the address of the frame.
  void readOutlinedBodies() {
    if (!RuntimeBias)
      return;
    for (FinallyBody &Body : Bodies) {
      const auto Index = onlyCallOf(Body);
      if (!Index)
        continue;
      const LowBlock &Handler = *ById.at(*Body.Blocks.begin());
      const PassedWords Unwinds = passedTo(Handler, *Index);
      const auto Frame = llvm::find_if(
          Unwinds, [](const auto &Word) { return Word.second == OwnFrame; });
      if (Frame == Unwinds.end())
        continue;
      // Whether what a call passes says it runs the body once a scope is left
      // normally: the frame in one of the same places, and 0 for each 1.
      const auto RunsAsLeft = [&](const PassedWords &Words) {
        bool HasFrame = false;
        for (const auto &[At, Value] : Unwinds) {
          const auto Same = Words.find(At);
          if (Value == OwnFrame) {
            const bool Matches =
                Same != Words.end() && Same->second == OwnFrame;
            if (At.first == VnodeSpace::STACK && !Matches)
              return false;
            HasFrame |= Matches;
          } else if (Value.At == 1 &&
                     (Same == Words.end() ||
                      Same->second.What != Held::Kind::Constant ||
                      Same->second.At != 0))
            return false;
        }
        return HasFrame;
      };
      const va_t Target = Handler.Ops[*Index].Inputs[0].Offset;
      Facts.OutlinedBodies[Body.Root] = Target;
      Facts.NoValueCalls.insert(Handler.Ops[*Index].Addr);
      for (LowBlock &Block : Func.Blocks) {
        if (Body.Blocks.count(Block.Id) || FilterBlocks.count(Block.Id))
          continue;
        for (size_t I = 0; I < Block.Ops.size(); ++I) {
          const LowOp &Op = Block.Ops[I];
          if (Op.Opcode != NdOp::CALL || Op.NumInputs != 1 ||
              !Op.Inputs[0].isConst() || Op.Inputs[0].Offset != Target)
            continue;
          if (!RunsAsLeft(passedTo(Block, I)))
            continue;
          Body.Outlined.insert(Op.Addr);
          Body.Calls.push_back(&Block);
        }
      }
    }
  }

  void restoreStackPointers() {
    std::map<int64_t, int64_t> Saved;
    std::vector<PrologueStore> Builds;
    va_t Installed = 0;
    std::optional<int64_t> InstalledRecord;
    std::optional<int64_t> InstalledStack;
    const std::map<Location, int64_t> Prologue =
        walkPrologue(Saved, Builds, Installed, InstalledRecord, InstalledStack);
    const auto Frame = Prologue.find(locationOf(FP));
    if (Frame == Prologue.end())
      return;
    Facts.FrameFromEntry = static_cast<int32_t>(Frame->second);
    if (SharedSave)
      Saved[Frame->second + kSavedStackSlot] = Frame->second + *SharedSave;
    if (const auto Stack =
            Saved.find(Frame->second + kSavedStackSlot - RuntimeBias);
        Stack != Saved.end())
      Facts.StackFromEntry = static_cast<int32_t>(Stack->second);
    else if (InstalledStack)
      Facts.StackFromEntry = static_cast<int32_t>(*InstalledStack);

    struct Slot {
      std::vector<LowOp *> Writes;
      std::vector<LowOp *> Reloads;
      unsigned Reads = 0;
      bool IndirectWrites = false;
    };
    std::map<int64_t, Slot> Slots;
    // A handler can read a word after a filter changed just one byte.
    // Record every byte touched in the body, its filters and borrowed calls.
    const auto NoteAccess = [](auto &Uses, int64_t Offset, uint16_t Size,
                               va_t Address) {
      for (unsigned I = 0; I < Size; ++I)
        Uses[static_cast<int32_t>(uint32_t(Offset) + I)].push_back(Address);
    };
    for (const OutlinedFilterUse &Use : IndirectUses)
      switch (Use.What) {
      case OutlinedFilterUse::Kind::Read:
        ++Slots[Use.FromFrame].Reads;
        NoteAccess(Facts.FrameReads, Use.FromFrame, Use.Size, Use.Addr);
        break;
      case OutlinedFilterUse::Kind::Write:
        Slots[Use.FromFrame].IndirectWrites = true;
        NoteAccess(Facts.FrameWrites, Use.FromFrame, Use.Size, Use.Addr);
        break;
      case OutlinedFilterUse::Kind::Address:
        Facts.FrameAddressesTaken.insert(Use.FromFrame);
        break;
      }
    for (LowBlock &Block : Func.Blocks) {
      if (FilterBlocks.count(Block.Id))
        continue;
      // Distances from the frame pointer, within each instruction, and those
      // an index is added to: `[ebp + ecx * 4 - 48]` reaches the object at -48.
      std::map<Location, int64_t> Local;
      std::map<Location, int64_t> Indexed;
      va_t Instruction = InvalidVA;
      LowOp *Load = nullptr;
      int64_t LoadSlot = 0;
      bool InPrologue = false;
      const auto NoteIndexed = [&](const NdVar &Address) {
        if (const auto It = Indexed.find(locationOf(Address));
            It != Indexed.end())
          Facts.FrameAddressesTaken.insert(static_cast<int32_t>(It->second));
      };
      for (LowOp &Op : Block.Ops) {
        if (Op.Addr != Instruction) {
          Instruction = Op.Addr;
          Local = {{locationOf(FP), 0}};
          if (LocalOffset)
            Local.emplace(locationOf(LocalBase), *LocalOffset);
          Indexed.clear();
          Load = nullptr;
        }
        if (Op.Opcode == NdOp::STORE || mayStoreUnnamed(Op))
          for (unsigned K = 0; K < Op.NumInputs; ++K)
            NoteIndexed(Op.Inputs[K]);
        if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2) {
          if (const auto It = Local.find(locationOf(Op.Inputs[0]));
              It != Local.end()) {
            Slots[It->second].Writes.push_back(&Op);
            NoteAccess(Facts.FrameWrites, It->second, Op.Inputs[1].Size,
                       Op.Addr);
          }
          continue;
        }
        if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1) {
          if (const auto It = Local.find(locationOf(Op.Inputs[0]));
              It != Local.end()) {
            Load = &Op;
            LoadSlot = It->second;
            NoteAccess(Facts.FrameReads, LoadSlot, Op.Output.Size, Op.Addr);
            // The prologue's own reads, such as encoding the table pointer.
            if (Op.Addr < Func.Entry || Op.Addr >= Installed)
              ++Slots[LoadSlot].Reads;
            InPrologue = Op.Addr >= Func.Entry && Op.Addr < Installed;
          }
        } else if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 && Load &&
                   Op.Output == SP && Op.Inputs[0] == Load->Output) {
          Slot &Reloaded = Slots[LoadSlot];
          Reloaded.Reloads.push_back(Load);
          if (!InPrologue)
            --Reloaded.Reads;
        }
        noteIndexed(Op, Local, Indexed);
        note(Op, Local);
        // `lea r32, [ebp + k]`: what the register points at can change.
        if (Op.Output.isReg() && Op.Output != FP && Op.Output != SP) {
          if (const auto It = Local.find(locationOf(Op.Output));
              It != Local.end())
            Facts.FrameAddressesTaken.insert(static_cast<int32_t>(It->second));
          NoteIndexed(Op.Output);
        }
      }
    }
    for (auto &[Offset, Slot] : Slots) {
      const auto Value = Saved.find(Frame->second + Offset);
      // The function saves it again where a `setjmp` could come back, with its
      // pushes popped: the same stack pointer.  The prologue can save it from a
      // copy, as clang-cl -O0 does.
      if (Value == Saved.end() || Slot.IndirectWrites ||
          !llvm::all_of(Slot.Writes, [&](const LowOp *Write) {
            return Write->Inputs[1] == SP ||
                   llvm::any_of(Builds, [&](const PrologueStore &Store) {
                     return Store.Op == Write;
                   });
          }))
        continue;
      for (LowOp *Load : Slot.Reloads) {
        StackReloads.insert(Load->Addr);
        LowOp Reload = *Load;
        Reload.Opcode = NdOp::INT_ADD;
        Reload.NumInputs = 0;
        Reload.addInput(FP);
        Reload.addInput(
            NdVar::scalar(static_cast<uint64_t>(Value->second - Frame->second),
                          sizeof(uint32_t)));
        *Load = Reload;
      }
      // Nothing else read the save, nor does the runtime.
      if (!Slot.Reads)
        for (LowOp *Write : Slot.Writes)
          erase(*Write);
    }
    // What only builds the frame goes: the record, the table pointer's
    // encoding, the cookie the runtime alone reads, and the saved registers,
    // whose restores then write what nothing reads.  A slot the function reads
    // back stays, as a /GS cookie does, except the link the epilogue puts back
    // into FS:[0].
    if (!Installed)
      return;
    const int64_t Link = Frame->second - RuntimeFrameAboveRecord - RuntimeBias;
    for (const PrologueStore &Store : Builds) {
      const auto Slot = Slots.find(Store.Slot - Frame->second);
      if (Store.SavesRegister || Store.Slot == Link || Slot == Slots.end() ||
          !Slot->second.Reads)
        erase(*Store.Op);
    }
  }

  /// Whether \p Block's `ret` leaves the function: the frame pointer goes back
  /// first.
  bool leavesFunction(const LowBlock &Block) const {
    return Epilogues.count(Block.Id) ||
           llvm::any_of(Block.Ops,
                        [&](const LowOp &Op) { return Op.Output == FP; });
  }

  void readFinallyBodies() {
    std::map<va_t, const RegistrationScopeRecord *> Roots;
    for (const RegistrationScopeRecord &Scope : Chain.Scopes)
      if (Scope.IsFinally)
        Roots.emplace(Scope.HandlerVA, &Scope);
    for (const auto &[RootVA, Scope] : Roots) {
      const auto Root = ByStart.find(RootVA);
      if (Root == ByStart.end())
        continue;
      FinallyBody Body;
      Body.Root = RootVA;
      Body.Blocks = reachedFrom(Root->second->Id, {}, &ClauseEnds);
      if (Body.Blocks.size() == 1 && !ClauseEnds.count(Root->second->Id))
        Body.SingleBlock = ById.at(*Body.Blocks.begin());
      else
        Body.Ranges.reserve(Body.Blocks.size());
      for (int Id : Body.Blocks) {
        const LowBlock &Block = *ById.at(Id);
        const auto Exit = ClauseEnds.find(Id);
        va_t End = Exit == ClauseEnds.end() ? Block.EndAddr : Exit->second;
        if (!Body.SingleBlock && Block.StartAddr < End)
          Body.Ranges.push_back({Block.StartAddr, End});
        if (Exit != ClauseEnds.end() || leavesFunction(Block))
          continue;
        for (const LowOp &Op : Block.Ops)
          if (Op.Opcode == NdOp::RETURN) {
            Facts.FinallyReturns.insert(Op.Addr);
            Body.Back = true;
          }
      }
      llvm::sort(Body.Ranges, [](const ExceptionAddressRange &A,
                                 const ExceptionAddressRange &B) {
        return A.Begin < B.Begin;
      });
      size_t Count = 0;
      for (const ExceptionAddressRange Range : Body.Ranges) {
        if (Count && Range.Begin <= Body.Ranges[Count - 1].End)
          Body.Ranges[Count - 1].End =
              std::max(Body.Ranges[Count - 1].End, Range.End);
        else
          Body.Ranges[Count++] = Range;
      }
      Body.Ranges.resize(Count);
      Bodies.push_back(std::move(Body));
    }
    for (LowBlock &Block : Func.Blocks)
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        const LowOp &Op = Block.Ops[I];
        if (Op.Opcode != NdOp::CALL || Op.NumInputs != 1 ||
            !Op.Inputs[0].isConst())
          continue;
        const auto Called = llvm::find_if(Bodies, [&](const FinallyBody &Body) {
          return Body.contains(Op.Inputs[0].Offset);
        });
        if (Called == Bodies.end())
          continue;
        Facts.NoValueCalls.insert(Op.Addr);
        Called->Calls.push_back(&Block);
        if (Called->Back)
          continue;
        // Nothing runs after the call.  The instructions the compiler left
        // there, such as a jump to where the source would go on, are not code.
        for (size_t J = I + 1; J < Block.Ops.size(); ++J)
          erase(Block.Ops[J]);
        for (int Succ : Block.Succs)
          if (const auto It = ById.find(Succ); It != ById.end())
            std::erase(It->second->Preds, Block.Id);
        Block.Succs.clear();
        break;
      }
  }

  /// The register the instruction \p Boundary of \p Block sets and the value
  /// that says: `mov r, [ebp + k]`, `lea r, [ebp + k]`, `mov r, 16` or `xor r,
  /// r`, where `r` can be a part such as BL.  Nothing for an instruction that
  /// does anything else but set flags.
  std::optional<std::pair<NdVar, Held>>
  registerSetup(const LowBlock &Block,
                const LowInstructionBoundary &Boundary) const {
    const size_t End = std::min<uint64_t>(Boundary.FirstOp + Boundary.OpCount,
                                          Block.Ops.size());
    std::optional<NdVar> Reg;
    for (size_t I = Boundary.FirstOp; I < End; ++I) {
      const LowOp &Op = Block.Ops[I];
      if (Op.Opcode == NdOp::NOP)
        continue;
      if (isCall(Op) || mayStoreUnnamed(Op) || !Op.Output.Size)
        return std::nullopt;
      if (Op.Output.isTemp() || isFlag(Op.Output))
        continue;
      if (Reg || !Op.Output.isReg() || Op.Output.Size > sizeof(uint32_t) ||
          writes(Op, FP) || writes(Op, SP))
        return std::nullopt;
      Reg = Op.Output;
    }
    if (!Reg)
      return std::nullopt;
    const HeldValues Set =
        throughBlock(Block, End, *Reg, std::set<Held>{}, Boundary.FirstOp);
    if (Set->empty())
      return std::nullopt;
    return std::pair(*Reg, *Set->begin());
  }

  /// The body \p Op calls as its start does: from the start, or past what
  /// sets the registers a proven interior call holds already.
  const FinallyBody *bodyRunBy(const LowOp &Op) const {
    if (Op.Opcode != NdOp::CALL || Op.NumInputs != 1 || !Op.Inputs[0].isConst())
      return nullptr;
    const auto It = Facts.InteriorCalls.find(Op.Addr);
    const va_t Root =
        It == Facts.InteriorCalls.end() ? Op.Inputs[0].Offset : It->second;
    for (const FinallyBody &Body : Bodies)
      if (Root == Body.Root)
        return &Body;
    return nullptr;
  }

  /// The body \p Op calls, at its start or anywhere inside it.
  const FinallyBody *bodyCalledBy(const LowOp &Op) const {
    if (const FinallyBody *Run = bodyRunBy(Op))
      return Run;
    if (Op.Opcode == NdOp::CALL && Op.NumInputs == 1 && Op.Inputs[0].isConst())
      for (const FinallyBody &Body : Bodies)
        if (Body.contains(Op.Inputs[0].Offset))
          return &Body;
    return nullptr;
  }

  /// Whether \p Op calls `_local_unwind2` or `_local_unwind4`, as their
  /// checked contract names them.
  bool unwindsLocally(const LowOp &Op) const {
    return Image && isCall(Op) && Op.NumInputs == 1 && Op.Inputs[0].isConst() &&
           Op.Inputs[0].Size == sizeof(uint32_t) &&
           getCheckedX86LocalUnwindContract(*Image, Op.Inputs[0].Offset,
                                            Op.Opcode == NdOp::INDIR_CALL);
  }

  /// Whether \p Reg is, or is a part of, one the callee of a call need not
  /// keep.
  static bool isScratch(const NdVar &Reg) {
    return isFlag(Reg) ||
           llvm::any_of(
               std::array<uint64_t, 3>{x86reg::RAX, x86reg::RCX, x86reg::RDX},
               [&](uint64_t Whole) {
                 return overlaps(Reg, NdVar::reg(Whole, sizeof(uint32_t)));
               });
  }

  /// Whether \p Address is an import's slot, which the loader fills once.
  bool isImportSlot(const NdVar &Address) const {
    return Image && Address.isConst() &&
           Image->findImportAt(static_cast<uint32_t>(Address.Offset));
  }

  bool reachable(int64_t Word) const {
    return registration_display::isFrameWordReachable(Facts, Word);
  }

  /// \p In after the ops before \p End of \p Block run: a register is set to
  /// what the op that writes it says, or to nothing known; storing it into a
  /// frame word adds that word, and another store to a word, or one through
  /// another address or a call that can reach it, drops it. A call keeps the
  /// registers its callee preserves, EBX, ESI and EDI. A call of one of the
  /// frame's bodies leaves what its returns leave. With \p Begin, only the ops
  /// from there on run.
  HeldValues throughBlock(const LowBlock &Block, size_t End, const NdVar &Reg,
                          HeldValues In, size_t Begin = 0) const {
    const auto IsReg = [&](const NdVar &V) {
      return locationOf(V) == locationOf(Reg) && V.Size == Reg.Size;
    };
    const auto DropWords = [&](auto Pred) {
      if (In)
        std::erase_if(*In,
                      [&](const Held &H) { return H.isWord() && Pred(H.At); });
    };
    // Within one instruction: distances from the frame pointer, what each
    // temporary holds, and the temporaries that copy the register.
    std::map<Location, int64_t> Local;
    std::map<Location, Held> Known;
    std::set<Location> Copies;
    va_t Instruction = InvalidVA;
    const auto ValueOf = [&](const LowOp &Op) -> std::optional<Held> {
      const NdVar &From = Op.Inputs[0];
      if (Op.NumInputs != 1 || Op.Output.Size < Reg.Size ||
          From.Size < Reg.Size)
        return std::nullopt;
      const auto It = Known.find(locationOf(From));
      const std::optional<Held> Read =
          It == Known.end() ? std::nullopt : std::optional(It->second);
      if (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT) {
        if (From.isConst() && From.Size == Reg.Size)
          return Held::constant(From);
        return Read;
      }
      if (Op.Opcode != NdOp::LOAD || Op.Output.Size != Reg.Size ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return std::nullopt;
      if (const auto Slot = Local.find(locationOf(From)); Slot != Local.end())
        return Held::word(Slot->second);
      const NdVar Address = Read && Read->What == Held::Kind::Constant
                                ? Read->asConstant()
                                : From;
      if (!isImportSlot(Address))
        return std::nullopt;
      Held Slot = Held::constant(Address);
      Slot.What = Held::Kind::ImportSlot;
      return Slot;
    };
    for (size_t I = Begin; I < End && I < Block.Ops.size(); ++I) {
      const LowOp &Op = Block.Ops[I];
      if (Op.Addr != Instruction) {
        Instruction = Op.Addr;
        Local = {{locationOf(FP), 0}};
        Known.clear();
        Copies.clear();
      }
      if (const FinallyBody *Called = bodyCalledBy(Op)) {
        In = valuesLeftBy(Op, *Called, Reg, std::move(In));
        continue;
      }
      if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2) {
        const auto Slot = Local.find(locationOf(Op.Inputs[0]));
        if (Slot == Local.end()) {
          DropWords([&](int64_t Word) { return reachable(Word); });
        } else {
          const int64_t At = Slot->second;
          const uint16_t Size = Op.Inputs[1].Size;
          DropWords([&](int64_t Word) {
            return At < Word + Reg.Size && Word < At + Size;
          });
          if (In &&
              (IsReg(Op.Inputs[1]) || (Copies.count(locationOf(Op.Inputs[1])) &&
                                       Op.Inputs[1].Size == Reg.Size)))
            In->insert(Held::word(At));
        }
        continue;
      }
      if (isCall(Op)) {
        // A local unwind runs the frame's own termination handlers, which
        // store into its words; the routine keeps the caller's registers.
        const bool Unwinds = unwindsLocally(Op);
        if (isScratch(Reg))
          In = std::set<Held>{};
        else
          DropWords([&](int64_t Word) {
            return reachable(Word) ||
                   (Unwinds && llvm::any_of(Bodies, [&](const FinallyBody &B) {
                      return !keepsWord(B, Reg, Word);
                    }));
          });
      } else if (mayStoreUnnamed(Op)) {
        DropWords([&](int64_t Word) { return reachable(Word); });
      }
      const std::optional<Held> Value = ValueOf(Op);
      const bool Copied =
          Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          (IsReg(Op.Inputs[0]) || (Copies.count(locationOf(Op.Inputs[0])) &&
                                   Op.Inputs[0].Size == Reg.Size));
      note(Op, Local);
      if (writes(Op, Reg)) {
        // Writing back a copy of the register changes nothing.
        if (IsReg(Op.Output) && Copied)
          continue;
        In = std::set<Held>{};
        Copies.clear();
        if (IsReg(Op.Output)) {
          if (Value)
            In->insert(*Value);
          if (const auto At = Local.find(locationOf(Reg)); At != Local.end())
            In->insert(Held::frameAddress(At->second));
        }
      } else if (Op.Output.isTemp()) {
        Known.erase(locationOf(Op.Output));
        Copies.erase(locationOf(Op.Output));
        if (Value)
          Known.emplace(locationOf(Op.Output), *Value);
        if (Copied)
          Copies.insert(locationOf(Op.Output));
      }
    }
    return In;
  }

  /// Whether something other than the function's own code can enter \p Block:
  /// the caller, or the runtime at a handler or a filter.
  bool isEnteredFromOutside(const LowBlock &Block) const {
    return Block.Preds.empty() || Block.StartAddr == Func.Entry ||
           llvm::any_of(Chain.Scopes, [&](const RegistrationScopeRecord &S) {
             return S.HandlerVA == Block.StartAddr ||
                    S.FilterVA == Block.StartAddr;
           });
  }

  /// The values \p Reg holds where the op at \p Before of \p Site runs, as
  /// every way there says: the greatest solution, so that a value a loop keeps
  /// stays held round it. A block entered from outside starts knowing nothing.
  std::set<Held> heldValues(const LowBlock &Site, size_t Before,
                            const NdVar &Reg) const {
    // An unconditional definition in the site or its sole predecessor
    // cuts off all earlier dependencies. Start at the lattice top, not
    // an empty set: a store alone cannot establish a path into a loop.
    HeldValues Local;
    if (isEnteredFromOutside(Site))
      Local.emplace();
    else if (Site.Preds.size() == 1)
      if (const auto Pred = ById.find(Site.Preds.front()); Pred != ById.end())
        Local = throughBlock(*Pred->second, Pred->second->Ops.size(), Reg, {});
    if (auto Known = throughBlock(Site, Before, Reg, std::move(Local)))
      return *Known;
    // Only predecessors of the query can affect its meet. A transfer
    // that maps top to a concrete set overwrites the incoming register
    // on every path, so no edge into that block can affect this query.
    // Retain the top value for an unseeded cycle, as in the full solve.
    std::map<int, HeldValues> Out;
    std::vector<int> Pending(Site.Preds.begin(), Site.Preds.end());
    std::vector<const LowBlock *> Dependent;
    while (!Pending.empty()) {
      const int Id = Pending.back();
      Pending.pop_back();
      const auto It = ById.find(Id);
      if (It == ById.end() || Out.count(Id))
        continue;
      const LowBlock &Block = *It->second;
      HeldValues In;
      if (isEnteredFromOutside(Block))
        In.emplace();
      auto &Known = Out[Id];
      Known = throughBlock(Block, Block.Ops.size(), Reg, std::move(In));
      if (!Known) {
        Dependent.push_back(&Block);
        Pending.insert(Pending.end(), Block.Preds.begin(), Block.Preds.end());
      }
    }
    auto InOf = [&](const LowBlock &Block) {
      HeldValues In;
      for (const int Pred : Block.Preds)
        if (const auto It = Out.find(Pred); It != Out.end())
          meet(In, It->second);
      return In;
    };
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (const LowBlock *Block : llvm::reverse(Dependent)) {
        HeldValues In = InOf(*Block);
        if (!In)
          continue;
        HeldValues Next =
            throughBlock(*Block, Block->Ops.size(), Reg, std::move(In));
        HeldValues &Known = Out.at(Block->Id);
        if (Next != Known) {
          Known = std::move(Next);
          Changed = true;
        }
      }
    }
    return throughBlock(Site, Before, Reg, InOf(Site))
        .value_or(std::set<Held>{});
  }

  /// Keeps in \p To what \p From says too.  \returns whether that changed it.
  static bool meet(HeldValues &To, const HeldValues &From) {
    if (!From)
      return false;
    if (!To) {
      To = From;
      return true;
    }
    return std::erase_if(*To, [&](const Held &H) { return !From->count(H); });
  }

  /// Whether \p Op, which is no STORE, may write memory at an address it does
  /// not name as one.
  static bool mayStoreUnnamed(const LowOp &Op) {
    switch (Op.Opcode) {
    case NdOp::ATOMIC_XCHG:
    case NdOp::ATOMIC_ADD:
    case NdOp::ATOMIC_CMPXCHG:
      return true;
    case NdOp::INTRINSIC:
      return !isWait(Op) && !lowIntrinsicHasOnlyValueEffects(Op);
    default:
      return false;
    }
  }

  /// Where in its first block \p Body starts to run when \p Call enters it.
  /// The normal path skips what sets registers for the runtime's call. Nothing
  /// where the call enters another block.
  std::optional<size_t> firstOpRunBy(const LowOp &Call,
                                     const FinallyBody &Body) const {
    const LowBlock &First = *ByStart.at(Body.Root);
    const va_t Entry = Call.Inputs[0].Offset;
    if (Entry < First.StartAddr || Entry >= First.EndAddr)
      return std::nullopt;
    return llvm::find_if(First.Ops,
                         [&](const LowOp &Op) { return Op.Addr >= Entry; }) -
           First.Ops.begin();
  }

  /// Calls \p Visit with the operations of each block that run, in order, when
  /// \p Body is entered at the operation \p Begin of its first block, and so
  /// for each body it calls inside itself.  \returns whether \p Visit answered
  /// true every time.
  template <typename Fn>
  bool eachBlockRun(const FinallyBody &Body, size_t Begin, Fn Visit) const {
    std::set<std::pair<va_t, size_t>> Seen{{Body.Root, Begin}};
    std::vector<std::pair<const FinallyBody *, size_t>> Work{{&Body, Begin}};
    while (!Work.empty()) {
      const auto [Now, From] = Work.back();
      Work.pop_back();
      for (const int Id : Now->Blocks) {
        const LowBlock &Block = *ById.at(Id);
        // A way back to the first block runs all of it.
        const bool Skips = Block.StartAddr == Now->Root &&
                           llvm::none_of(Block.Preds, [&](int Pred) {
                             return Now->Blocks.count(Pred);
                           });
        const auto Ops =
            llvm::ArrayRef<LowOp>(Block.Ops).drop_front(Skips ? From : 0);
        if (!Visit(Ops))
          return false;
        for (const LowOp &Op : Ops)
          if (const FinallyBody *Called = bodyCalledBy(Op)) {
            const size_t At = firstOpRunBy(Op, *Called).value_or(0);
            if (Seen.emplace(Called->Root, At).second)
              Work.emplace_back(Called, At);
          }
      }
    }
    return true;
  }

  /// Whether running \p Body from the operation \p Begin of its first block
  /// leaves \p Reg as it was: no view of it is written, and nothing the body
  /// calls may change a register the callee need not keep.
  bool keepsRegister(const FinallyBody &Body, size_t Begin,
                     const NdVar &Reg) const {
    return eachBlockRun(Body, Begin, [&](llvm::ArrayRef<LowOp> Ops) {
      return llvm::none_of(Ops, [&](const LowOp &Op) {
        return writes(Op, Reg) || (isCall(Op) && isScratch(Reg));
      });
    });
  }

  /// Whether running \p Body from its start keeps the frame word \p Word,
  /// which \p Reg holds.
  bool keepsWord(const FinallyBody &Body, const NdVar &Reg,
                 int64_t Word) const {
    return eachBlockRun(Body, 0, [&](llvm::ArrayRef<LowOp> Ops) {
      std::map<Location, int64_t> Local;
      va_t Instruction = InvalidVA;
      for (const LowOp &Op : Ops) {
        if (Op.Addr != Instruction) {
          Instruction = Op.Addr;
          Local = {{locationOf(FP), 0}};
        }
        if ((mayStoreUnnamed(Op) || (isCall(Op) && !bodyCalledBy(Op))) &&
            reachable(Word))
          return false;
        if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2) {
          const auto Slot = Local.find(locationOf(Op.Inputs[0]));
          if (Slot == Local.end() ? reachable(Word)
                                  : Slot->second < Word + Reg.Size &&
                                        Word < Slot->second + Op.Inputs[1].Size)
            return false;
        }
        note(Op, Local);
      }
      return true;
    });
  }

  // A plain cdecl fill leaves ESP at the arguments. The word proof
  // starts afresh after the call, regardless of what the fill changed.
  bool callsFrameFill(const LowOp &Op) const {
    if (!Image || Op.Opcode != NdOp::CALL || Op.NumInputs != 1 ||
        !Op.Inputs[0].isConst() || Op.Inputs[0].Size != sizeof(uint32_t) ||
        Image->functionHasBytePatch(Op.Inputs[0].Offset))
      return false;
    const Import *Callee = Image->findImportStubAt(Op.Inputs[0].Offset);
    return Callee && Callee->Name == "memset" &&
           coff_loader::isX86MemoryCleanupProvider(Callee->Module) &&
           registration_abi::checkedImportSlot(*Image, Callee->IATAddr) ==
               Callee;
  }

  // An exact sequence of immediate pushes supplies the argument words.
  // Delegate the import, machine operand and absence of an argument
  // array to the same ABI proof as native registration analysis.
  bool raisesWithoutArray(const LowBlock &Block, size_t Index) const {
    using namespace registration_state;
    constexpr unsigned Words = 4;
    constexpr unsigned Width = sizeof(uint32_t);
    constexpr unsigned OpsPerPush = 2;
    if (!Image || Index < Words * OpsPerPush)
      return false;
    FrameState Arguments;
    Arguments.Registers[x86reg::RSP / x86reg::GeneralRegStride] =
        FrameValue::frame(0);
    for (unsigned K = 0; K < Words; ++K) {
      const size_t At = Index - OpsPerPush * (K + 1);
      const auto &Push = Block.Ops[At];
      const auto &Store = Block.Ops[At + 1];
      if (Push.Opcode != NdOp::INT_SUB || Push.Output != SP ||
          Push.NumInputs != 2 || Push.Inputs[0] != SP ||
          !Push.Inputs[1].isConst() || Push.Inputs[1].Offset != Width ||
          Push.Addr != Store.Addr || Store.Opcode != NdOp::STORE ||
          Store.NumInputs != 2 || Store.Inputs[0] != SP ||
          !Store.Inputs[1].isConst() || Store.Inputs[1].Size != Width)
        return false;
      Arguments.store(
          K * Width, Width,
          FrameValue::constant(static_cast<uint32_t>(Store.Inputs[1].Offset)));
    }
    return registration_abi::hasClosedRegistrationRaise(
        *Image, Block.Ops[Index], Arguments);
  }

  /// A frame can lend a buffer to memset before populating the saved
  /// registers. Prove a word along the unique straight-line prefix without
  /// treating every use of that buffer as a write to every later word.
  bool heldOnLinearPath(const LowBlock &Site, size_t End, const NdVar &Reg,
                        int64_t Word) const {
    if (!Image || !Facts.FrameFromEntry || !Facts.StackFromEntry ||
        isScratch(Reg) || Reg.Size != sizeof(uint32_t) ||
        Word < int64_t(*Facts.StackFromEntry) - *Facts.FrameFromEntry)
      return false;
    size_t Budget = limits::kMaxRegistrationEHStateWork;
    std::vector<const LowBlock *> Path;
    const LowBlock *Current = &Site;
    while (Current) {
      if (Path.size() >= Func.Blocks.size())
        return false;
      const auto Cost = Current->Ops.size() + Chain.Scopes.size() + 1;
      if (Cost > Budget)
        return false;
      Budget -= Cost;
      Path.push_back(Current);
      if (Current->StartAddr == Func.Entry)
        break;
      if (Current->Preds.size() != 1)
        return false;
      Current = ById.at(Current->Preds.front());
      if (Current->Succs.size() != 1)
        return false;
    }
    if (!Path.back()->Preds.empty())
      return false;
    // Exact distances start as equal bounds. A register masked by a
    // constant may index a store anywhere in the resulting interval.
    // A partial write or a store that might overlap cancels the equality.
    std::map<Location, int64_t> Lower{
        {locationOf(SP), -int64_t(*Facts.FrameFromEntry)}};
    auto Upper = Lower;
    std::map<Location, int64_t> Mask;
    bool Holds = false;
    bool Frame = false;
    bool Initialized = false;
    bool Raised = false;
    va_t Address = InvalidVA;
    for (const LowBlock *B : llvm::reverse(Path)) {
      for (const RegistrationScopeRecord &S : Chain.Scopes)
        if (S.FilterVA == B->StartAddr || S.HandlerVA == B->StartAddr)
          return false;
      for (size_t I = 0; I < (&Site == B ? End : B->Ops.size()); ++I) {
        const LowOp &Op = B->Ops[I];
        if (Address != Op.Addr) {
          // Temporaries are local to their instruction.
          Address = Op.Addr;
          auto DropTemp = [](const auto &E) {
            return E.first.first == VnodeSpace::TEMP;
          };
          std::erase_if(Lower, DropTemp);
          std::erase_if(Upper, DropTemp);
        }
        if (isCall(Op)) {
          if (!Frame || Raised)
            return false;
          if (!Initialized && callsFrameFill(Op)) {
            Initialized = true;
            Holds = false;
          } else if (Initialized && Holds && raisesWithoutArray(*B, I)) {
            // Only a continuation returns to this path. Dispatch to a
            // handler enters a separate root with its own register loads.
            Raised = true;
            Lower.erase(locationOf(SP));
            Upper.erase(locationOf(SP));
          } else
            return false;
          for (uint64_t R : {x86reg::RAX, x86reg::RCX, x86reg::RDX}) {
            auto Key = locationOf(NdVar::reg(R, 4));
            Mask.erase(Key);
            Lower.erase(Key);
            Upper.erase(Key);
          }
          continue;
        }
        if (Op.Opcode == NdOp::INTRINSIC &&
            !lowIntrinsicHasOnlyValueEffects(Op))
          return false;
        if (Op.Opcode == NdOp::STORE) {
          if (Op.NumInputs != 2 || !Op.Inputs[1].Size)
            return false;
          if (!Initialized)
            continue;
          const auto At = locationOf(Op.Inputs[0]);
          if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
              !Lower.count(At) || !Upper.count(At))
            return false;
          const int64_t L = Lower.at(At), H = Upper.at(At);
          if (L < INT32_MIN || H > INT32_MAX || H < L)
            return false;
          if (L < Word + Reg.Size && Word < H + Op.Inputs[1].Size)
            Holds = L == H && L == Word && Op.Inputs[1] == Reg;
          continue;
        }
        if (!Op.Output.Size)
          continue;
        if (Raised && Op.Output == SP)
          return false;
        auto Out = locationOf(Op.Output);
        if (Out == locationOf(Reg))
          Holds = false;
        if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 &&
            Op.Output.isTemp() && Op.Output.Size == 4 &&
            Op.Inputs[1].Size == 4 && Op.Inputs[1].isReg() &&
            Mask.count(locationOf(Op.Inputs[1])) &&
            Lower.count(locationOf(Op.Inputs[0])) &&
            Upper.count(locationOf(Op.Inputs[0]))) {
          Lower[Out] = Lower.at(locationOf(Op.Inputs[0]));
          Upper[Out] = Upper.at(locationOf(Op.Inputs[0])) +
                       Mask.at(locationOf(Op.Inputs[1]));
        } else {
          if (Op.Output.Size < sizeof(uint32_t)) {
            Lower.erase(Out);
            Upper.erase(Out);
          } else {
            note(Op, Lower);
            note(Op, Upper);
          }
        }
        if (Op.Output.isReg()) {
          Mask.erase(Out);
          if (Op.Opcode == NdOp::INT_AND && Op.NumInputs == 2 &&
              Op.Output.Size == 4 && Op.Inputs[1].isConst() &&
              Op.Inputs[1].Offset <= INT32_MAX)
            Mask.emplace(Out, Op.Inputs[1].Offset);
          if (Out == locationOf(FP)) {
            if (Frame || !Lower.count(Out) || Lower.at(Out) != 0 ||
                Upper.at(Out) != 0)
              return false;
            Frame = true;
          }
        }
      }
    }
    return Holds && Raised;
  }

  /// Recover a value observed immediately before a call that bypasses a
  /// reload. Restrict this to a single edge with no intervening writes,
  /// including writes of a smaller view. Check the surviving SSA use or
  /// call result separately when mapping the normal copy to LLVM.
  std::optional<RegistrationDisplayFacts::BoundInteriorCall>
  bindNormalEntry(const LowBlock &Site, size_t Before, const NdVar &Reg,
                  va_t Handler, va_t Reload) const {
    if (Reg.Size != sizeof(uint32_t) || Site.Preds.size() != 1 ||
        Site.Ops[Before].Addr != Site.StartAddr ||
        !ById.count(Site.Preds.front()))
      return std::nullopt;
    const auto &Pred = *ById.at(Site.Preds.front());
    if (Pred.Succs.size() != 1 || Pred.Succs.front() != Site.Id ||
        Pred.EndAddr != Site.StartAddr)
      return std::nullopt;
    for (size_t I = 0; I < Before; ++I)
      if (Site.Ops[I].Opcode != NdOp::NOP)
        return std::nullopt;
    for (const LowOp &Op : llvm::reverse(Pred.Ops)) {
      if (Op.Opcode == NdOp::NOP)
        continue;
      if (isCall(Op)) {
        if (Op.Opcode == NdOp::CALL && Reg.Offset == x86reg::RAX &&
            !Facts.NoValueCalls.count(Op.Addr))
          return RegistrationDisplayFacts::BoundInteriorCall{
              Handler, Reload, Op.Addr, Reg.Offset, true};
        return std::nullopt;
      }
      if (Op.Opcode == NdOp::INTRINSIC && !isWait(Op))
        return std::nullopt;
      if (Op.Output.isReg() && Op.Output.Offset < Reg.Offset + Reg.Size &&
          Reg.Offset < Op.Output.Offset + Op.Output.Size)
        return std::nullopt;
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (Op.Inputs[I] == Reg)
          return RegistrationDisplayFacts::BoundInteriorCall{
              Handler, Reload, Op.Addr, Reg.Offset, false};
    }
    return std::nullopt;
  }

  /// The normal path of an optimized frame calls a `__finally` body past what
  /// its handler does first: it sets the registers the body reads, `mov r, [ebp
  /// + k]` or `xor r, r`, which the runtime's call finds unset and the path
  /// holds already.  Where each such register holds its value at the call, the
  /// call runs as a call of the body's start does.
  void readInteriorCalls() {
    struct Candidate {
      const FinallyBody *Body = nullptr;
      const LowBlock *First = nullptr;
      // What the handler sets, by the address past each.
      std::vector<std::pair<NdVar, Held>> Setups;
      std::vector<const LowInstructionBoundary *> Boundaries;
      std::map<va_t, size_t> Past;
    };
    std::vector<Candidate> Candidates;
    for (const FinallyBody &Body : Bodies) {
      const auto Start = ByStart.find(Body.Root);
      if (Start == ByStart.end())
        continue;
      Candidate C;
      C.Body = &Body;
      C.First = Start->second;
      for (const LowInstructionBoundary &Boundary :
           C.First->InstructionBoundaries) {
        if (Boundary.Address !=
            (C.Setups.empty() ? Body.Root : std::prev(C.Past.end())->first))
          break;
        const auto Setup = registerSetup(*C.First, Boundary);
        if (!Setup)
          break;
        C.Boundaries.push_back(&Boundary);
        C.Setups.push_back(*Setup);
        C.Past[Boundary.Address + Boundary.Size] = C.Setups.size();
      }
      if (!C.Setups.empty())
        Candidates.push_back(std::move(C));
    }
    // A call can follow another body's, whose returns say what it leaves
    // where it ran as its start does: prove again until nothing more is.
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (const Candidate &C : Candidates)
        for (LowBlock *Site : C.Body->Calls)
          for (size_t I = 0; I < Site->Ops.size(); ++I) {
            const LowOp &Op = Site->Ops[I];
            if (Op.Opcode != NdOp::CALL || Op.NumInputs != 1 ||
                !Op.Inputs[0].isConst() || Facts.InteriorCalls.count(Op.Addr))
              continue;
            const auto Entered = C.Past.find(Op.Inputs[0].Offset);
            if (Entered == C.Past.end())
              continue;
            Facts.BoundInteriorCalls.erase(Op.Addr);
            Left.clear();
            std::optional<RegistrationDisplayFacts::BoundInteriorCall> Bound;
            bool Holds = true;
            bool ReturnsFromRaise = false;
            for (size_t K = 0; K < Entered->second && Holds; ++K) {
              const auto &[Reg, Value] = C.Setups[K];
              if (setsFlagsReadPast(*C.First, *C.Boundaries[K])) {
                Holds = false;
                break;
              }
              if (Value.isWord() && !Facts.FrameAddressesTaken.empty() &&
                  heldOnLinearPath(*Site, I, Reg, Value.At)) {
                ReturnsFromRaise = true;
                continue;
              }
              if (heldValues(*Site, I, Reg).count(Value))
                continue;
              if (Bound || !Value.isWord()) {
                Holds = false;
                break;
              }
              Bound = bindNormalEntry(*Site, I, Reg, C.Body->Root,
                                      C.Boundaries[K]->Address);
              Holds = Bound.has_value();
            }
            if (Holds && Bound) {
              if (!ReturnsFromRaise)
                Facts.BoundInteriorCalls.emplace(Op.Addr, *Bound);
            } else if (Holds) {
              Facts.InteriorCalls[Op.Addr] = C.Body->Root;
              Changed = true;
            }
          }
    }
  }

  /// Whether the instruction \p Boundary of \p Block sets a flag the code
  /// after it reads.
  bool setsFlagsReadPast(const LowBlock &Block,
                         const LowInstructionBoundary &Boundary) const {
    const size_t End = std::min<uint64_t>(Boundary.FirstOp + Boundary.OpCount,
                                          Block.Ops.size());
    for (size_t I = Boundary.FirstOp; I < End; ++I)
      if (isFlag(Block.Ops[I].Output) &&
          isReadPast(Block, End, Block.Ops[I].Output))
        return true;
    return false;
  }

  /// The values \p Reg holds whenever a `ret` of \p Body goes back to
  /// \p Call, on every way there from where the call enters it with \p AtCall
  /// in the register.  Nothing, any value, where none does.
  HeldValues valuesLeftBy(const LowOp &Call, const FinallyBody &Body,
                          const NdVar &Reg, HeldValues AtCall) const {
    const LowBlock &First = *ByStart.at(Body.Root);
    // A register that skips what sets it with a value of its own starts the
    // body with that; every other one is set there to what it holds.
    size_t Begin = 0;
    const auto Bound = Facts.BoundInteriorCalls.find(Call.Addr);
    if (!bodyRunBy(Call) && (Bound == Facts.BoundInteriorCalls.end() ||
                             Bound->second.Register == Reg.Offset)) {
      const std::optional<size_t> Entry = firstOpRunBy(Call, Body);
      if (!Entry)
        return std::set<Held>{};
      Begin = *Entry;
    }
    const LeftKey Key{Body.Root, Begin, locationOf(Reg), AtCall};
    if (const auto Known = Left.find(Key); Known != Left.end())
      return Known->second;
    // Nothing is known of what a body that runs itself leaves.
    if (!Leaving.insert(Body.Root).second)
      return std::set<Held>{};
    // The greatest solution: what every way into a block says.
    std::map<int, HeldValues> In;
    HeldValues AtReturns;
    std::vector<int> Work;
    const auto Run = [&](const LowBlock &Block, HeldValues Before,
                         size_t From) {
      const auto Return = llvm::find_if(
          Block.Ops, [](const LowOp &Op) { return Op.Opcode == NdOp::RETURN; });
      const HeldValues After = throughBlock(Block, Return - Block.Ops.begin(),
                                            Reg, std::move(Before), From);
      if (Return != Block.Ops.end() && !leavesFunction(Block))
        meet(AtReturns, After);
      for (const int Next : Block.Succs) {
        if (!Body.Blocks.count(Next))
          continue;
        const auto [To, Entered] = In.try_emplace(Next);
        if (meet(To->second, After) || Entered)
          Work.push_back(Next);
      }
    };
    Run(First, std::move(AtCall), Begin);
    while (!Work.empty()) {
      const int Id = Work.back();
      Work.pop_back();
      Run(*ById.at(Id), In.at(Id), 0);
    }
    Leaving.erase(Body.Root);
    return Left[Key] = AtReturns;
  }

  /// Whether \p Body, run from the operation \p Begin of its first block,
  /// gives \p Reg back as it got it: it pushes the register before anything
  /// writes it, and each of its returns follows a `pop` of it.
  bool popsBack(const FinallyBody &Body, size_t Begin, const NdVar &Reg) const {
    const auto Writes = [&](const LowOp &Op) { return writes(Op, Reg); };
    bool Pushed = false;
    for (const LowOp &Op :
         llvm::ArrayRef<LowOp>(ByStart.at(Body.Root)->Ops).drop_front(Begin)) {
      Pushed |= Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
                Op.Inputs[0] == SP && Op.Inputs[1] == Reg;
      if (Pushed || Writes(Op))
        break;
    }
    return Pushed && llvm::all_of(Body.Blocks, [&](int Id) {
             const LowBlock &Block = *ById.at(Id);
             const auto Return = llvm::find_if(Block.Ops, [](const LowOp &Op) {
               return Op.Opcode == NdOp::RETURN;
             });
             if (Return == Block.Ops.end() || leavesFunction(Block))
               return true;
             const auto Last = std::find_if(std::make_reverse_iterator(Return),
                                            Block.Ops.rend(), Writes);
             return Last != Block.Ops.rend() && Last->Opcode == NdOp::COPY &&
                    llvm::any_of(Block.Ops, [&](const LowOp &Op) {
                      return Op.Addr == Last->Addr && Op.Opcode == NdOp::LOAD &&
                             Op.NumInputs == 1 && Op.Inputs[0] == SP &&
                             Op.Output == Last->Inputs[0];
                    });
           });
  }

  /// What ordinary flow runs from the function's entry and each runtime entry.
  std::set<int> runByEntries() const {
    std::set<int> Ran;
    auto Run = [&](va_t Entry) {
      if (const auto It = ByStart.find(Entry); It != ByStart.end()) {
        const std::set<int> From = reachedFrom(It->second->Id);
        Ran.insert(From.begin(), From.end());
      }
    };
    Run(Func.Entry);
    for (const RegistrationScopeRecord &Scope : Chain.Scopes) {
      Run(Scope.HandlerVA);
      Run(Scope.FilterVA);
    }
    return Ran;
  }

  /// Code only the path past the `call` of a body that never comes back ran
  /// does not run.  Left in, it would join what does as a path that knows
  /// nothing.
  void dropWhatRanOnlyPastACall(const std::set<int> &RanBefore) {
    const std::set<int> Ran = runByEntries();
    for (const int Id : RanBefore) {
      if (Ran.count(Id))
        continue;
      LowBlock &Block = *ById.at(Id);
      for (LowOp &Op : Block.Ops)
        erase(Op);
      for (int Succ : Block.Succs)
        if (const auto It = ById.find(Succ); It != ById.end())
          std::erase(It->second->Preds, Id);
      Block.Succs.clear();
    }
  }

  /// Whether some way on from the op at \p First of \p Site reads \p Reg
  /// before anything writes it. A private address in EAX must not
  /// reach the return value or survive a call without a full overwrite.
  /// A call can also consume implicit ECX and EDX arguments.
  bool isReadPast(const LowBlock &Site, size_t First, const NdVar &Reg,
                  size_t *CalleeWork = nullptr, bool PrivateAddress = false,
                  const std::set<const LowOp *> *NoInput = nullptr) const {
    std::set<int> Walked;
    std::vector<std::pair<const LowBlock *, size_t>> Work{{&Site, First}};
    while (!Work.empty()) {
      const auto [Block, Begin] = Work.back();
      Work.pop_back();
      if (CalleeWork &&
          !registration_abi::chargeCalleeWork(
              *CalleeWork, 1 + Block->Ops.size() + Block->Succs.size()))
        return true;
      bool Ended = false;
      for (size_t I = Begin; I < Block->Ops.size() && !Ended; ++I) {
        const LowOp &Op = Block->Ops[I];
        // A body going back to its own `call`: that path may read it.  Leaving
        // the function is no read; whether a caller reads the register is the
        // return contract's question.
        if (Op.Opcode == NdOp::RETURN) {
          // A filter returns one scalar. On a handler path EDX can
          // supply the high word of the enclosing function's return.
          const bool Result =
              overlaps(Reg, NdVar::reg(x86reg::RAX, sizeof(uint32_t))) ||
              (overlaps(Reg, NdVar::reg(x86reg::RDX, sizeof(uint32_t))) &&
               !FilterBlocks.count(Block->Id));
          if ((PrivateAddress && Result) ||
              (Facts.FinallyReturns.count(Op.Addr) && !isFlag(Reg)))
            return true;
          Ended = true;
          continue;
        }
        for (uint8_t K = 0; K < Op.NumInputs; ++K)
          if (overlaps(Op.Inputs[K], Reg))
            return true;
        if (const FinallyBody *Called = bodyCalledBy(Op)) {
          const LowBlock &Root = *ByStart.at(Called->Root);
          if (Walked.insert(Root.Id).second)
            Work.push_back({&Root, 0});
        }
        // Some checked callees take no input in this register. Follow
        // its value across them until a full definition, even on return.
        if (NoInput && NoInput->count(&Op))
          continue;
        if (PrivateAddress && isCall(Op) &&
            (Reg.Offset == x86reg::RCX || Reg.Offset == x86reg::RDX ||
             Op.Output != Reg))
          return true;
        Ended = (isCall(Op) && isScratch(Reg)) ||
                (Op.Output.isReg() && Op.Output.Offset <= Reg.Offset &&
                 Op.Output.Offset + Op.Output.Size >= Reg.Offset + Reg.Size);
      }
      if (Ended)
        continue;
      for (const int Next : Block->Succs)
        if (const auto It = ById.find(Next);
            It != ById.end() && Walked.insert(Next).second)
          Work.push_back({It->second, 0});
    }
    return false;
  }

  /// What runs between leaving a `__try` and the `call` of its body cannot
  /// raise and runs before the body, as the abnormal flag's clearing does.  C
  /// says that at the end of the `__try`, so the level changes at the call.
  void moveLevelChangesToCalls() {
    for (const FinallyBody &Body : Bodies)
      for (const LowBlock *Site : Body.Calls) {
        const auto Call = llvm::find_if(Site->Ops, [&](const LowOp &Op) {
          return Op.Opcode == NdOp::CALL &&
                 (Body.Outlined.count(Op.Addr) || bodyCalledBy(Op) == &Body);
        });
        if (Call == Site->Ops.end())
          continue;
        const va_t CallAt = Call->Addr;
        auto ChangeIn = [&](const LowBlock &Block, va_t End) {
          auto It = Changes.lower_bound(End);
          if (It == Changes.begin())
            return Changes.end();
          --It;
          return It->first >= Block.StartAddr ? It : Changes.end();
        };
        auto Change = ChangeIn(*Site, CallAt);
        if (Change == Changes.end()) {
          // A level store ends its block.
          if (Site->Preds.size() != 1 ||
              !isQuiet(*Site, Site->StartAddr, CallAt, /*OrArguments=*/true))
            continue;
          const LowBlock &Pred = *ById.at(Site->Preds.front());
          Change = ChangeIn(Pred, Pred.EndAddr);
          if (Change == Changes.end() ||
              !isQuiet(Pred, Change->first, Pred.EndAddr, true))
            continue;
        } else if (!isQuiet(*Site, Change->first, CallAt, true)) {
          continue;
        }
        const LevelChange Moved = Change->second;
        Changes.erase(Change);
        Changes[CallAt] = Moved;
      }
  }

  // The other arm of a join reloads a preserved register from the frame.
  // On the normal arm the finally itself does that load, then may store
  // through the pointer it read. A reload after the call can see a
  // different value. Snapshot the word before the call only when it is
  // already in the live frame and unchanged up to the body's actual load.
  std::optional<std::pair<NdVar, Held>>
  joinedFinallyLoad(const FinallyBody &Body, const LowBlock &Site,
                    const LowOp &Call) const {
    const auto Interior = Facts.InteriorCalls.find(Call.Addr);
    if (Interior == Facts.InteriorCalls.end() ||
        Interior->second != Body.Root || !Facts.FrameFromEntry ||
        !Facts.StackFromEntry || Body.Blocks.size() != 1 ||
        Site.Succs.size() != 1)
      return std::nullopt;
    const auto &Tail = *ById.at(Site.Succs.front());
    if (Tail.Succs.size() != 1 || Tail.Preds.size() != 1)
      return std::nullopt;
    const auto &Join = *ById.at(Tail.Succs.front());
    if (Join.Preds.size() != 2 || !llvm::is_contained(Join.Preds, Tail.Id))
      return std::nullopt;
    const auto &Other = *ById.at(
        Join.Preds.front() == Tail.Id ? Join.Preds.back() : Join.Preds.front());
    if (Other.Id == Tail.Id || Other.InstructionBoundaries.size() != 1 ||
        Other.Succs.size() != 1 || Other.Succs.front() != Join.Id)
      return std::nullopt;
    const auto Reload =
        registerSetup(Other, Other.InstructionBoundaries.front());
    if (!Reload || !Reload->second.isWord())
      return std::nullopt;
    const NdVar Reg = Reload->first;
    const int64_t Word = Reload->second.At;
    if (Reg.Size != sizeof(uint32_t) ||
        (Reg.Offset != x86reg::RSI && Reg.Offset != x86reg::RDI &&
         Reg.Offset != x86reg::RBX) ||
        Word < int64_t(*Facts.StackFromEntry) - *Facts.FrameFromEntry ||
        Word > -int64_t(*Facts.FrameFromEntry) - Reg.Size)
      return std::nullopt;

    const auto &B = *ById.at(*Body.Blocks.begin());
    bool Entered = false;
    bool Loaded = false;
    for (const auto &Boundary : B.InstructionBoundaries) {
      Entered |= Boundary.Address == Call.Inputs[0].Offset;
      if (!Entered)
        continue;
      if (Boundary.FirstOp > B.Ops.size() ||
          Boundary.OpCount > B.Ops.size() - Boundary.FirstOp)
        return std::nullopt;
      if (!Loaded && registerSetup(B, Boundary) == Reload) {
        Loaded = true;
        continue;
      }
      std::map<Location, int64_t> Local{{locationOf(FP), 0}};
      for (uint64_t I = Boundary.FirstOp;
           I < Boundary.FirstOp + Boundary.OpCount; ++I) {
        const auto &Op = B.Ops[I];
        if (isCall(Op) || writes(Op, Reg) || writes(Op, FP))
          return std::nullopt;
        if (Loaded)
          continue;
        for (uint8_t J = 0; J < Op.NumInputs; ++J)
          if (overlaps(Op.Inputs[J], Reg))
            return std::nullopt;
        if (Op.Opcode == NdOp::STORE) {
          if (Op.NumInputs != 2 || !Op.Inputs[1].Size)
            return std::nullopt;
          const auto Slot = Local.find(locationOf(Op.Inputs[0]));
          if (Slot == Local.end() || (Slot->second < Word + Reg.Size &&
                                      Slot->second > Word - Op.Inputs[1].Size))
            return std::nullopt;
        }
        note(Op, Local);
      }
    }
    return Loaded ? Reload : std::nullopt;
  }

  /// An optimized normal path goes on using what a `__finally` body leaves in a
  /// register, as `add $3, %ecx` after `call body`, where the body wrote the
  /// register to a frame word as it ended.  C says that by reading the word
  /// back once the clause has run.  \returns whether that says every register
  /// a body changes: one it leaves with a value no word has, which the path
  /// goes on to read, would seem to keep what it held before the call.
  bool reloadFinallyRegisters() {
    // A body nested in a body passes the register on: the outer one reads the
    // inner's reload, so inner calls come first, whatever order the table has.
    bool Complete = true;
    for (size_t Pass = 0; Pass < Bodies.size(); ++Pass) {
      const auto [Changed, Said] =
          reloadFinallyRegistersOnce(/*FirstPass=*/Pass == 0);
      Complete = Said;
      if (!Changed)
        break;
    }
    return Complete;
  }

  /// \returns whether it added a reload, and whether each register a body
  /// changes that is read past a call of the body has a reload or an
  /// explicit clobber bound to the normal return of that call.
  std::pair<bool, bool> reloadFinallyRegistersOnce(bool FirstPass) {
    // An inner body's new reload can resolve an outer return on the next
    // pass. Only publish the clobbers that remain after propagation.
    Facts.FinallyClobbers.clear();
    bool Changed = false;
    bool Complete = true;
    const std::array<uint64_t, 6> Registers = {x86reg::RAX, x86reg::RCX,
                                               x86reg::RDX, x86reg::RBX,
                                               x86reg::RSI, x86reg::RDI};
    for (const FinallyBody &Body : Bodies) {
      if (!Body.Back)
        continue;
      for (LowBlock *Site : Body.Calls) {
        const auto CallAt = llvm::find_if(Site->Ops, [&](const LowOp &Op) {
          return Op.Opcode == NdOp::CALL && Op.NumInputs == 1 &&
                 Op.Inputs[0].isConst() && Body.contains(Op.Inputs[0].Offset);
        });
        if (CallAt == Site->Ops.end())
          continue;
        const size_t Index = CallAt - Site->Ops.begin();
        const LowOp Call = *CallAt;
        // `r = 16`, `r = ebp + k` or `t = ebp + k; r = load t`, at the call.
        const auto SetTo = [&](std::vector<LowOp> &Out, NdVar Reg,
                               const Held &Value) {
          const auto Add = [&](NdOp Opcode, NdVar Output,
                               std::initializer_list<NdVar> Inputs) {
            LowOp Op = Call;
            Op.Opcode = Opcode;
            Op.Output = Output;
            Op.NumInputs = 0;
            for (const NdVar &Input : Inputs)
              Op.addInput(Input);
            Out.push_back(Op);
          };
          const NdVar Distance =
              NdVar::scalar(static_cast<uint64_t>(Value.At), sizeof(uint32_t));
          switch (Value.What) {
          case Held::Kind::Constant:
            return Add(NdOp::COPY, Reg, {Value.asConstant()});
          case Held::Kind::FrameAddress:
            return Add(NdOp::INT_ADD, Reg, {FP, Distance});
          case Held::Kind::ImportSlot:
          case Held::Kind::FrameWord:
            const NdVar Address = NdVar::tmp(nextTemporary(), sizeof(uint32_t));
            if (Value.isWord())
              Add(NdOp::INT_ADD, Address, {FP, Distance});
            else
              Add(NdOp::COPY, Address, {Value.asConstant()});
            return Add(NdOp::LOAD, Reg, {Address});
          }
        };
        const size_t From = firstOpRunBy(Call, Body).value_or(0);
        std::vector<LowOp> Before;
        std::vector<LowOp> Reloads;
        // A temporary survives the local call. Only an ordinary return
        // publishes the result to the caller's register.
        std::optional<std::pair<NdVar, Held>> Capture;
        if (FirstPass)
          Capture = joinedFinallyLoad(Body, *Site, Call);
        for (const uint64_t Offset : Registers) {
          const NdVar Reg = NdVar::reg(Offset, sizeof(uint32_t));
          if (Capture && Capture->first == Reg)
            continue;
          if ((!isScratch(Reg) &&
               (keepsRegister(Body, From, Reg) || popsBack(Body, From, Reg))) ||
              !isReadPast(*Site, Index + 1, Reg))
            continue;
          const HeldValues After =
              valuesLeftBy(Call, Body, Reg, heldValues(*Site, Index, Reg));
          if (After && !After->empty())
            SetTo(Reloads, Reg, *After->begin());
          else if (After && !isScratch(Reg)) {
            // Keeping the normal i386 convention here would present the
            // caller's stale value as the result of the finally.
            const auto Family = gprFamilyOf(Arch::X86, Offset);
            if (!Family || !Facts.NoValueCalls.count(Call.Addr)) {
              Complete = false;
              continue;
            }
            auto [It, Inserted] = Facts.FinallyClobbers.try_emplace(
                std::pair{Call.Addr, Call.Seq},
                RegistrationDisplayFacts::FinallyClobber{Call.Inputs[0].Offset,
                                                         0});
            if (!Inserted && It->second.Target != Call.Inputs[0].Offset)
              Complete = false;
            It->second.Families |= uint8_t(1U << *Family);
          }
        }
        if (Capture) {
          const auto &[Reg, Word] = *Capture;
          const auto Saved = NdVar::tmp(nextTemporary(), Reg.Size);
          SetTo(Before, Saved, Word);
          LowOp Copy = Call;
          Copy.Opcode = NdOp::COPY;
          Copy.NumInputs = 0;
          Copy.Output = Reg;
          Copy.addInput(Saved);
          Reloads.push_back(Copy);
        }
        if (Reloads.empty())
          continue;
        Changed = true;
        Left.clear();
        Site->Ops.insert(Site->Ops.begin() + static_cast<ptrdiff_t>(Index) + 1,
                         Reloads.begin(), Reloads.end());
        if (!Before.empty())
          Site->Ops.insert(Site->Ops.begin() + static_cast<ptrdiff_t>(Index),
                           Before.begin(), Before.end());
        const auto Added = Before.size() + Reloads.size();
        for (LowInstructionBoundary &Boundary : Site->InstructionBoundaries) {
          if (Boundary.FirstOp > Index)
            Boundary.FirstOp += Added;
          else if (Index - Boundary.FirstOp < Boundary.OpCount)
            Boundary.OpCount += Added;
        }
      }
    }
    return {Changed, Complete};
  }

  /// The stores into the try-level slot: those the loader's byte scan named,
  /// and any the scan's bound left out, by what the instructions write.
  void readLevelStores() {
    std::map<va_t, const RegistrationTryLevelStore *> Scanned;
    for (const RegistrationTryLevelStore &Store : Chain.TryLevelStores)
      Scanned.emplace(Store.StoreVA, &Store);
    const int64_t LevelSlot =
        Chain.TryLevelOffset.value_or(-4) - (LocalOffset ? RuntimeBias : 0);
    // The constants each block leaves in the registers a call does not change.
    std::map<int, std::map<Location, int64_t>> Left;
    for (LowBlock &Block : Func.Blocks) {
      if (FilterBlocks.count(Block.Id))
        continue;
      std::map<Location, int64_t> Frame{{locationOf(FP), 0}};
      if (LocalOffset)
        Frame.emplace(locationOf(LocalBase), *LocalOffset);
      std::map<Location, int64_t> Constants;
      // One way in that has run says what the registers hold.
      if (Block.Preds.size() == 1)
        if (const auto Came = Left.find(Block.Preds.front());
            Came != Left.end())
          Constants = Came->second;
      for (LowOp &Op : Block.Ops) {
        if (isCall(Op)) {
          for (const uint64_t Scratch : {x86reg::RAX, x86reg::RCX, x86reg::RDX})
            Constants.erase(locationOf(NdVar::reg(Scratch, sizeof(uint32_t))));
          continue;
        }
        if (Op.Opcode != NdOp::STORE || Op.NumInputs != 2) {
          note(Op, Frame);
          // The prologue sets the frame pointer, and the level can change in
          // the block it ends.
          if (Op.Output == FP && Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
              Op.Inputs[0] == SP)
            Frame[locationOf(FP)] = 0;
          if (Op.Output.Size && (Op.Output.isReg() || Op.Output.isTemp())) {
            // `and dword ptr [ebp - 4], 0`, `or dword ptr [ebp - 4], -1` and
            // `xor reg, reg` before a store of the register.
            std::optional<int64_t> Value;
            if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1) {
              if (Op.Inputs[0].isConst())
                Value = signedValue(Op.Inputs[0]);
              else if (const auto It = Constants.find(locationOf(Op.Inputs[0]));
                       It != Constants.end())
                Value = It->second;
            } else if (Op.NumInputs == 2 && Op.Inputs[1].isConst()) {
              const int64_t Right = signedValue(Op.Inputs[1]);
              const auto Before = Constants.find(locationOf(Op.Inputs[0]));
              if ((Op.Opcode == NdOp::INT_AND && Right == 0) ||
                  (Op.Opcode == NdOp::INT_OR && Right == -1))
                Value = Right;
              // `inc edi` after `xor edi, edi`.
              else if (Before != Constants.end() && Op.Opcode == NdOp::INT_ADD)
                Value = Before->second + Right;
              else if (Before != Constants.end() && Op.Opcode == NdOp::INT_SUB)
                Value = Before->second - Right;
            } else if (Op.Opcode == NdOp::INT_XOR && Op.NumInputs == 2 &&
                       Op.Inputs[0] == Op.Inputs[1]) {
              Value = 0;
            }
            if (Value)
              Constants[locationOf(Op.Output)] = *Value;
            else
              Constants.erase(locationOf(Op.Output));
          }
          continue;
        }
        const auto It = Scanned.find(Op.Addr);
        if (It != Scanned.end()) {
          Changes[Op.Addr] = {It->second->Level,
                              static_cast<uint8_t>(It->second->Width)};
          erase(Op);
          continue;
        }
        const auto Slot = Frame.find(locationOf(Op.Inputs[0]));
        if (Slot == Frame.end() || Slot->second != LevelSlot ||
            Op.Inputs[1].Size != sizeof(int32_t))
          continue;
        std::optional<int64_t> Value;
        if (Op.Inputs[1].isConst())
          Value = signedValue(Op.Inputs[1]);
        else if (const auto Known = Constants.find(locationOf(Op.Inputs[1]));
                 Known != Constants.end())
          Value = Known->second;
        if (!Value)
          continue;
        Changes[Op.Addr] = {static_cast<int32_t>(*Value), sizeof(int32_t)};
        erase(Op);
      }
      Left.emplace(Block.Id, std::move(Constants));
    }
  }

  void readLocalUnwinds() {
    if (!Image)
      return;
    for (LowBlock &Block : Func.Blocks) {
      // The stack pointer can come from the frame pointer at a handler's start.
      // Distances from either base compare only within it.
      constexpr int64_t kFrameBase = int64_t(1) << 40;
      std::map<Location, int64_t> Known{{locationOf(SP), 0},
                                        {locationOf(FP), kFrameBase}};
      std::vector<std::pair<LowOp *, int64_t>> Pushes;
      for (LowOp &Op : Block.Ops) {
        if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2) {
          if (const auto It = Known.find(locationOf(Op.Inputs[0]));
              It != Known.end())
            Pushes.emplace_back(&Op, It->second);
          continue;
        }
        if (isCall(Op) && Op.NumInputs == 1 && Op.Inputs[0].isConst() &&
            Op.Inputs[0].Size == sizeof(uint32_t))
          if (const auto Contract = getCheckedX86LocalUnwindContract(
                  *Image, Op.Inputs[0].Offset, Op.Opcode == NdOp::INDIR_CALL))
            readLocalUnwind(Block, Op, *Contract, Known, Pushes);
        if (isCall(Op))
          Pushes.clear();
        note(Op, Known);
      }
    }
  }

  /// The constant \p Push stores, which /O2 can keep in a register: `mov esi,
  /// -2` at the top of a function that pushes esi at each local unwind.
  std::optional<int32_t> constantPushed(const LowBlock &Block,
                                        const LowOp &Push) const {
    NdVar Value = Push.Inputs[1];
    const LowBlock *At = &Block;
    va_t Before = Push.Addr;
    for (size_t Step = 0; Step < ById.size(); ++Step) {
      if (Value.isConst())
        return static_cast<int32_t>(Value.Offset);
      if (!Value.isReg())
        return std::nullopt;
      const LowOp *Written = nullptr;
      for (const LowOp &Op : At->Ops) {
        if (Op.Addr >= Before)
          break;
        if (Op.Output == Value)
          Written = &Op;
      }
      if (Written) {
        // `xor r, r` zeroes; a plain move goes on from what it copies.
        if (Written->Opcode == NdOp::INT_XOR && Written->NumInputs == 2 &&
            Written->Inputs[0] == Written->Inputs[1])
          return 0;
        if (Written->Opcode != NdOp::COPY || Written->NumInputs != 1)
          return std::nullopt;
        Before = Written->Addr;
        Value = Written->Inputs[0];
        continue;
      }
      if (At->Preds.size() != 1)
        return std::nullopt;
      const LowBlock &Pred = *ById.at(At->Preds.front());
      // `cmp eax, 1; jne past; push eax`: the branch says what it holds.
      if (const auto Known = comparedConstant(Pred, *At, Value))
        return Known;
      At = &Pred;
      Before = At->EndAddr;
    }
    return std::nullopt;
  }

  /// What \p Value equals on the edge from \p Pred to \p Next, when the branch
  /// that ends \p Pred compares it with a constant and takes that edge if
  /// equal.
  std::optional<int32_t> comparedConstant(const LowBlock &Pred,
                                          const LowBlock &Next,
                                          const NdVar &Value) const {
    const auto DefOf = [&](const NdVar &V) -> const LowOp * {
      for (auto Op = Pred.Ops.rbegin(); Op != Pred.Ops.rend(); ++Op)
        if (Op->Output == V)
          return &*Op;
      return nullptr;
    };
    const auto Branch =
        llvm::find_if(llvm::reverse(Pred.Ops), [](const LowOp &Op) {
          return Op.Opcode == NdOp::COND_BR;
        });
    if (Branch == llvm::reverse(Pred.Ops).end() || Branch->NumInputs != 2 ||
        !Branch->Inputs[0].isConst())
      return std::nullopt;
    bool Holds = Branch->Inputs[0].Offset == Next.StartAddr;
    NdVar Condition = Branch->Inputs[1];
    for (size_t Step = 0; Step < Pred.Ops.size(); ++Step) {
      const LowOp *Def = DefOf(Condition);
      if (!Def)
        return std::nullopt;
      if (Def->Opcode == NdOp::BOOL_NOT && Def->NumInputs == 1) {
        Holds = !Holds;
        Condition = Def->Inputs[0];
        continue;
      }
      if (Def->Opcode == NdOp::COPY && Def->NumInputs == 1) {
        Condition = Def->Inputs[0];
        continue;
      }
      if ((Def->Opcode != NdOp::INT_EQUAL &&
           Def->Opcode != NdOp::INT_NOTEQUAL) ||
          Def->NumInputs != 2 || !Def->Inputs[1].isConst() ||
          (Def->Opcode == NdOp::INT_EQUAL) != Holds)
        return std::nullopt;
      const auto Compared = static_cast<int32_t>(Def->Inputs[1].Offset);
      if (Def->Inputs[0] == Value)
        return Compared;
      // `cmp` compares by subtracting.
      const LowOp *Difference = DefOf(Def->Inputs[0]);
      if (Difference && Difference->Opcode == NdOp::INT_SUB && !Compared &&
          Difference->NumInputs == 2 && Difference->Inputs[0] == Value &&
          Difference->Inputs[1].isConst())
        return static_cast<int32_t>(Difference->Inputs[1].Offset);
      return std::nullopt;
    }
    return std::nullopt;
  }

  void readLocalUnwind(const LowBlock &Block, const LowOp &Call,
                       const RegistrationLocalUnwindContract &Contract,
                       const std::map<Location, int64_t> &Known,
                       const std::vector<std::pair<LowOp *, int64_t>> &Pushes) {
    // `_local_unwind4(cookie, frame, stop)` or `_local_unwind2(frame, stop)`.
    const size_t Arguments =
        Contract.Protocol == RegistrationLocalUnwindContract::Kind::EH4 ? 3 : 2;
    if (Pushes.size() < Arguments)
      return;
    const auto Run = llvm::ArrayRef(Pushes).take_back(Arguments);
    const auto CallStack = Known.find(locationOf(SP));
    if (CallStack == Known.end())
      return;
    for (size_t I = 0; I < Arguments; ++I)
      if (Run[I].second !=
          CallStack->second + static_cast<int64_t>(4 * (Arguments - 1 - I)))
        return;
    const auto Level = constantPushed(Block, *Run.front().first);
    if (!Level)
      return;
    // The call itself runs at the level it leaves.
    va_t After = Block.EndAddr;
    for (const LowOp &Op : Block.Ops)
      if (Op.Addr > Call.Addr) {
        After = Op.Addr;
        break;
      }
    Changes[After] = {*Level, sizeof(int32_t)};
    UnwoundTo.insert(After);
    Facts.LocalUnwinds.insert(Call.Addr);
    Facts.NoValueCalls.insert(Call.Addr);
    for (const auto &Push : Run)
      erase(*Push.first);
  }

  /// The try levels each block starts at, from entry and from each runtime
  /// entry.
  bool readLevels() {
    const auto Entry = ByStart.find(Func.Entry);
    if (Entry == ByStart.end())
      return false;
    std::vector<int> Work;
    auto Reach = [&](int Block, int32_t Level) {
      if (LevelsIn[Block].insert(Level).second)
        Work.push_back(Block);
    };
    Reach(Entry->second->Id, Chain.SeededTryLevel.value_or(-1));
    for (const RegistrationScopeRecord &Scope : Chain.Scopes)
      for (const va_t Root : {Scope.HandlerVA, Scope.FilterVA})
        if (const auto It = ByStart.find(Root); Root && It != ByStart.end())
          Reach(It->second->Id, Scope.EnclosingLevel);
    size_t Budget = limits::kMaxRegistrationEHStateWork;
    while (!Work.empty()) {
      const int Id = Work.back();
      Work.pop_back();
      const LowBlock &Block = *ById.at(Id);
      const std::set<int32_t> In = LevelsIn[Id];
      if (Budget < In.size())
        return false;
      Budget -= In.size();
      for (int32_t Level : In) {
        for (auto It = Changes.lower_bound(Block.StartAddr);
             It != Changes.end() && It->first < Block.EndAddr; ++It)
          Level = It->second.applyTo(Level);
        for (int Succ : Block.Succs)
          Reach(Succ, Level);
      }
    }
    return true;
  }

  /// The calls that run \p Body on every way on from the op at \p First of
  /// \p Block, before the function does anything that shows which of the two
  /// came first: it only sets registers and passes the call its arguments.
  /// Nothing when some way does more, or runs no such call.  Going on into the
  /// handler itself is running the body too.
  std::optional<std::set<va_t>> callsThatRun(const FinallyBody &Body,
                                             const LowBlock &Block,
                                             size_t First) const {
    std::set<va_t> Calls;
    // The next call must run on every path. A successor already proved
    // can be shared, but a back edge before the call can bypass it forever.
    std::set<int> Visiting, Proved;
    struct Visit {
      const LowBlock *At;
      size_t Begin;
      bool Leaving;
    };
    std::vector<Visit> Work{{&Block, First, false}};
    while (!Work.empty()) {
      const auto [At, Begin, Leaving] = Work.back();
      Work.pop_back();
      if (Leaving) {
        Visiting.erase(At->Id);
        Proved.insert(At->Id);
        continue;
      }
      if (Proved.count(At->Id))
        continue;
      if (!Visiting.insert(At->Id).second)
        return std::nullopt;
      Work.push_back({At, Begin, true});
      std::map<Location, int64_t> Stack{{locationOf(SP), 0}};
      bool Runs = false;
      for (size_t I = 0; I < At->Ops.size() && !Runs; ++I) {
        const LowOp &Op = At->Ops[I];
        if (I < Begin) {
          note(Op, Stack);
          continue;
        }
        if (isCall(Op)) {
          if (bodyCalledBy(Op) != &Body && !Body.Outlined.count(Op.Addr))
            return std::nullopt;
          Calls.insert(Op.Addr);
          Runs = true;
          continue;
        }
        const bool Argument =
            Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
            Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            Op.MemoryOrdering == NdMemoryOrdering::None &&
            Stack.count(locationOf(Op.Inputs[0]));
        if (Op.Opcode == NdOp::RETURN || Op.Opcode == NdOp::INDIR_BR ||
            (opcodeMayRaise(Op.Opcode) && !Argument))
          return std::nullopt;
        note(Op, Stack);
      }
      if (Runs)
        continue;
      if (At->Succs.empty())
        return std::nullopt;
      for (const int Next : At->Succs) {
        const auto To = ById.find(Next);
        if (To == ById.end())
          return std::nullopt;
        if (To->second->StartAddr != Body.Root)
          Work.push_back({To->second, 0, false});
      }
    }
    return Calls;
  }

  /// Whether \p Level is that of the scope at \p Index, or of one nested in
  /// it.
  bool isWithin(int32_t Level, size_t Index) const {
    for (size_t Step = 0; Step <= Chain.Scopes.size() && Level >= 0 &&
                          static_cast<size_t>(Level) < Chain.Scopes.size();
         ++Step) {
      if (static_cast<size_t>(Level) == Index)
        return true;
      Level = Chain.Scopes[Level].EnclosingLevel;
    }
    return false;
  }

  /// C runs a `__finally` clause wherever control leaves the `__try`.  Tells
  /// the bodies the function's own code runs as often, by a call right behind
  /// each way out, and whose those calls are.
  void readWaysOut(const std::set<int> &FilterRuns) {
    for (const FinallyBody &Body : Bodies) {
      std::set<va_t> Calls;
      bool Every = true;
      const auto Leaves = [&](int32_t From, std::optional<int32_t> To) {
        for (size_t I = 0; I < Chain.Scopes.size(); ++I)
          if (Chain.Scopes[I].IsFinally &&
              Chain.Scopes[I].HandlerVA == Body.Root && isWithin(From, I) &&
              !(To && isWithin(*To, I)))
            return true;
        return false;
      };
      for (const auto &[Id, Levels] : LevelsIn) {
        const LowBlock &Block = *ById.at(Id);
        if (!Every || FilterBlocks.count(Id))
          continue;
        for (int32_t Level : Levels) {
          for (auto It = Changes.lower_bound(Block.StartAddr);
               It != Changes.end() && It->first < Block.EndAddr; ++It) {
            const int32_t From = Level;
            Level = It->second.applyTo(From);
            if (!Leaves(From, Level) || UnwoundTo.count(It->first))
              continue;
            const auto First =
                llvm::find_if(Block.Ops, [&, At = It->first](const LowOp &Op) {
                  return Op.Addr >= At;
                });
            const auto Run =
                callsThatRun(Body, Block, First - Block.Ops.begin());
            if (Run)
              Calls.insert(Run->begin(), Run->end());
            else
              Every = false;
          }
          // A filter returns its disposition to the dispatcher. The
          // enclosing function has not left the protected scope yet.
          Every &= FilterRuns.count(Id) || !Leaves(Level, std::nullopt) ||
                   llvm::none_of(Block.Ops, [&](const LowOp &Op) {
                     return Op.Opcode == NdOp::RETURN &&
                            !Facts.FinallyReturns.count(Op.Addr);
                   });
        }
      }
      if (!Every) {
        Facts.UnwindOnlyBodies.insert(Body.Root);
        continue;
      }
      for (const va_t Call : Calls)
        if (Body.Outlined.count(Call)) {
          // An ordinary call of the very same helper can return a value.
          // Only a call that runs the clause as its scope is left is void.
          Facts.OutlinedCalls[Call] = Body.Root;
          Facts.NoValueCalls.insert(Call);
        }
    }
  }

  /// For each block no ordinary path runs, the handler or filter only whose
  /// runtime entry does. Return the blocks reached only by filters.
  std::set<int> readOwners() {
    const auto Entry = ByStart.find(Func.Entry);
    // A `__finally` the normal path runs on into, past a call that never
    // returns, is the clause all the same: C runs it there too.
    std::set<int> FinallyRoots;
    for (const RegistrationScopeRecord &Scope : Chain.Scopes)
      if (const auto It = ByStart.find(Scope.HandlerVA);
          Scope.IsFinally && It != ByStart.end())
        FinallyRoots.insert(It->second->Id);
    std::set<int> Main = reachedFrom(Entry->second->Id, FinallyRoots);
    for (int Root : FinallyRoots)
      for (int Id : reachedFrom(Root, {}, &ClauseEnds))
        if (ClauseEnds.count(Id))
          for (int Next : ById.at(Id)->Succs)
            Main.merge(reachedFrom(Next, FinallyRoots));
    std::map<int, std::set<va_t>> Runners;
    for (const RegistrationScopeRecord &Scope : Chain.Scopes)
      for (const va_t Root : {Scope.HandlerVA, Scope.FilterVA})
        if (const auto It = ByStart.find(Root); Root && It != ByStart.end())
          for (int Id : reachedFrom(It->second->Id, Main,
                                    Scope.IsFinally ? &ClauseEnds : nullptr))
            Runners[Id].insert(Root);
    std::set<va_t> Filters;
    for (const auto &Scope : Chain.Scopes)
      if (!Scope.IsFinally && Scope.FilterVA)
        Filters.insert(Scope.FilterVA);
    for (const auto &Scope : Chain.Scopes)
      Filters.erase(Scope.HandlerVA);
    std::set<int> FilterRuns;
    for (const auto &[Id, Roots] : Runners) {
      if (llvm::all_of(Roots, [&](va_t Root) { return Filters.count(Root); }))
        FilterRuns.insert(Id);
      if (Roots.size() == 1)
        Owners[Id] = *Roots.begin();
    }
    // A `__try` in a handler's code: what its own handler runs and that handler
    // both reach belongs to the one around it, as a `__finally` goes on after a
    // `__try` it holds.
    std::map<va_t, va_t> Around;
    for (const auto &[At, Change] : Changes) {
      if (Change.Level < 0 ||
          static_cast<size_t>(Change.Level) >= Chain.Scopes.size())
        continue;
      const LowBlock *Block = Func.blockFor(At);
      const auto Owner = Block ? Owners.find(Block->Id) : Owners.end();
      if (Owner == Owners.end())
        continue;
      const RegistrationScopeRecord &Scope = Chain.Scopes[Change.Level];
      for (const va_t Root : {Scope.HandlerVA, Scope.FilterVA})
        if (Root && Root != Owner->second)
          Around.emplace(Root, Owner->second);
    }
    if (Around.empty())
      return FilterRuns;
    for (const auto &[Id, Roots] : Runners) {
      if (Roots.size() < 2)
        continue;
      std::set<va_t> Outermost;
      for (const va_t Root : Roots) {
        bool Inside = false;
        size_t Depth = 0;
        for (auto It = Around.find(Root);
             !Inside && It != Around.end() && Depth < Around.size();
             It = Around.find(It->second), ++Depth)
          Inside = Roots.count(It->second) != 0;
        if (!Inside)
          Outermost.insert(Root);
      }
      if (Outermost.size() == 1)
        Owners[Id] = *Outermost.begin();
    }
    return FilterRuns;
  }

  /// Whether the stretch touches only the frame and has no call, indirect
  /// transfer or intrinsic with effects beyond its value.  With \p OrArguments
  /// it can also store at the stack pointer, where a call takes its words.
  bool isQuiet(const LowBlock &Block, va_t Begin, va_t End,
               bool OrArguments = false) const {
    std::map<Location, int64_t> Local;
    std::map<Location, int64_t> Stack{{locationOf(SP), 0}};
    va_t Instruction = InvalidVA;
    for (const LowOp &Op : Block.Ops) {
      if (Op.Addr >= End)
        continue;
      const bool IsArgument = OrArguments && Op.Opcode == NdOp::STORE &&
                              Op.NumInputs &&
                              Stack.count(locationOf(Op.Inputs[0]));
      note(Op, Stack);
      if (Op.Addr < Begin)
        continue;
      if (Op.Addr != Instruction) {
        Instruction = Op.Addr;
        Local = {{locationOf(FP), 0}};
      }
      if (isCall(Op) || Op.Opcode == NdOp::RETURN ||
          Op.Opcode == NdOp::INDIR_BR ||
          (OrArguments && Op.Opcode != NdOp::STORE && Op.Opcode != NdOp::LOAD &&
           opcodeMayRaise(Op.Opcode)) ||
          (Op.Opcode == NdOp::INTRINSIC &&
           !lowIntrinsicHasOnlyValueEffects(Op)))
        return false;
      if ((Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::LOAD) &&
          (!Op.NumInputs ||
           (!IsArgument && !Local.count(locationOf(Op.Inputs[0]))) ||
           Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
           Op.MemoryOrdering != NdMemoryOrdering::None))
        return false;
      note(Op, Local);
    }
    return true;
  }

  void writeStretches() {
    for (const LowBlock &Block : Func.Blocks) {
      const auto In = LevelsIn.find(Block.Id);
      if (In == LevelsIn.end() || In->second.empty())
        continue;
      const auto Owner = Owners.find(Block.Id);
      std::set<int32_t> Levels = In->second;
      // Past its stack reload the code of a `__finally` is the function's.
      std::optional<va_t> Left;
      if (const auto End = ClauseEnds.find(Block.Id);
          End != ClauseEnds.end() && Owner != Owners.end() &&
          llvm::any_of(Chain.Scopes, [&](const RegistrationScopeRecord &Scope) {
            return Scope.IsFinally && Scope.HandlerVA == Owner->second;
          }))
        Left = End->second;
      auto EmitOwned = [&](va_t Begin, va_t End, bool Owned) {
        if (Begin < End)
          Facts.Stretches.push_back({{Begin, End},
                                     {Levels.begin(), Levels.end()},
                                     Owned ? Owner->second : va_t(0),
                                     isQuiet(Block, Begin, End)});
      };
      auto Emit = [&](va_t Begin, va_t End) {
        const bool Owned = Owner != Owners.end();
        if (Left && *Left > Begin && *Left < End) {
          EmitOwned(Begin, *Left, Owned);
          EmitOwned(*Left, End, false);
        } else {
          EmitOwned(Begin, End, Owned && !(Left && *Left <= Begin));
        }
      };
      va_t Begin = Block.StartAddr;
      for (auto It = Changes.lower_bound(Block.StartAddr);
           It != Changes.end() && It->first < Block.EndAddr; ++It) {
        Emit(Begin, It->first);
        std::set<int32_t> Next;
        for (int32_t Level : Levels)
          Next.insert(It->second.applyTo(Level));
        Levels = std::move(Next);
        Begin = It->first;
      }
      Emit(Begin, Block.EndAddr);
    }
    llvm::sort(Facts.Stretches, [](const RegistrationDisplayFacts::Stretch &A,
                                   const RegistrationDisplayFacts::Stretch &B) {
      return A.Range.Begin < B.Range.Begin;
    });
  }
};

} // namespace

void prepareRegistrationDisplayFrame(LowFunc &Func, const BinaryImage *Image) {
  const ExceptionFunction &EH = *Func.ExceptionMetadata;
  if (EH.ParseStatus != ExceptionParseStatus::Complete || !EH.Registration ||
      EH.Cxx || !Func.RegistrationStates ||
      (EH.Personality != ExceptionPersonality::ExceptHandler3 &&
       EH.Personality != ExceptionPersonality::ExceptHandler4) ||
      EH.Registration->Scopes.size() > limits::kMaxRegistrationEHRecords)
    return;
  if (!EH.Registration->RealignedFrame) {
    DisplayFrame(Func, Image).run();
    return;
  }
  // A later filter, store, or unmatched handler can invalidate the whole
  // layout. Publish no partial rewrite, and leave native recovery alone.
  if (!Func.AnalysisOnly || !Image || Func.RegistrationStates->Display ||
      EH.Encoding != ExceptionEncoding::X86ScopeTableEH3 ||
      EH.Personality != ExceptionPersonality::ExceptHandler3)
    return;
  LowFunc Projected = Func;
  DisplayFrame(Projected, Image).run();
  const auto &Facts = Projected.RegistrationStates->Display;
  if (!Facts || !Facts->FrameFromEntry || !Facts->StackFromEntry)
    return;
  // The projection has already expressed ESI and all the funclet bases
  // in the installer's frame. Give its analyses the same coordinates.
  // The image and the native CFG still describe the realigned machine.
  auto &Chain = *Projected.ExceptionMetadata->Registration;
  const int32_t Bias =
      -registration_display::RuntimeFrameAboveRecord - Facts->RecordFromFrame;
  Chain.RegistrationOffset = Facts->RecordFromFrame;
  *Chain.TryLevelOffset -= Bias;
  Chain.RealignedFrame.reset();
  Func = std::move(Projected);
}

} // namespace neverd::x86_registration

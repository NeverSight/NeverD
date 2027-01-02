//===- MedPrologueSaves.cpp - Callee-save prologue storage ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedPrologueSaves.h"

#include "../../AffineFrameState.h"
#include "../MedMemoryGuard.h"
#include "../abi/MedABIPassDetail.h"
#include "MedArgumentReach.h"
#include "MedEntryStackOffsets.h"
#include "MedFrameBorrow.h"
#include "MedFrameBorrowReads.h"
#include "MedScalarBounds.h"

#include "neverd/ArchSupport.h"
#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/RegistrationDisplay.h"
#include "neverd/ir/SourceStackFrame.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/IntrinsicValueEffects.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/BlockRegisterConstant.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/LowScalarConstant.h"
#include "neverd/ir/low/SEHLocalUnwindProtocol.h"
#include "neverd/ir/med/IndirectCallSlot.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/ir/med/MedCallReturnReads.h"
#include "neverd/ir/med/MedDCE.h"
#include "neverd/ir/med/MedProvenStackOffsets.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/X86/X64GuestEntry.h"
#include "neverd/ir/med/X86/X87ControlWord.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

bool forwardsSourceEntryRegister(const MedOp &Call,
                                 const IntegerArgumentLayout &Layout) {
  if (Call.Opcode != NdOp::CALL || Call.SourceCallHint || !Call.NumInputs ||
      !Call.Inputs[0].isConst())
    return false;
  for (size_t P = 0; P < Layout.Registers.size() && P + 1 < Call.NumInputs;
       ++P) {
    const auto &Input = Call.Inputs[P + 1];
    if (Input.Kind == MedVar::Reg && Input.SSAVer == 0 && Input.Size &&
        Input.Size <= Layout.SlotBytes && Input.RegOff == Layout.Registers[P])
      return true;
  }
  return false;
}

bool isEntryLiveInValue(const MedFunc &Func, const MedVar &V, uint64_t RegOff) {
  if (Func.Blocks.empty())
    return false;
  // An entry seed copies the incoming register.  SSA may give the copy a new
  // version (`COPY RCX.1 = RCX` when CL is seeded too) while later reads
  // still name the incoming one; both sides are the incoming value.
  for (const MedOp &Op : Func.Blocks.front().Ops) {
    if (Op.Opcode != NdOp::COPY)
      break;
    if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == RegOff &&
        Op.NumInputs >= 1 && Op.Inputs[0].Kind == MedVar::Reg &&
        Op.Inputs[0].Id == Op.Output.Id && Op.Inputs[0].SSAVer == 0 &&
        (Op.Output == V || Op.Inputs[0] == V))
      return true;
  }
  return false;
}

namespace {

using ValueKey = std::tuple<MedVar::VarKind, int, int>;

ValueKey keyOf(const MedVar &V) { return {V.Kind, V.Id, V.SSAVer}; }

/// Hash-table keys for ValueKey.  No value has a kind past the last VarKind,
/// so two such kinds mark the empty and erased slots.
struct ValueKeyInfo {
  static ValueKey getEmptyKey() {
    return {static_cast<MedVar::VarKind>(0xFF), 0, 0};
  }
  static ValueKey getTombstoneKey() {
    return {static_cast<MedVar::VarKind>(0xFE), 0, 0};
  }
  static unsigned getHashValue(const ValueKey &Key) {
    return llvm::detail::combineHashValue(
        llvm::detail::combineHashValue(unsigned(std::get<0>(Key)),
                                       unsigned(std::get<1>(Key))),
        unsigned(std::get<2>(Key)));
  }
  static bool isEqual(const ValueKey &Left, const ValueKey &Right) {
    return Left == Right;
  }
};

/// Whether \p Op makes of a code address the same one: RISC-V adds zero to
/// its link register and clears the lowest bit before it returns there.
bool keepsCodeAddress(const MedOp &Op) {
  if (Op.NumInputs != 2 || !Op.Inputs[1].isConst() || !Op.Output.Size ||
      Op.Output.Size > sizeof(uint64_t) || Op.Output.Size != Op.Inputs[0].Size)
    return false;
  const uint64_t Ones = llvm::maskTrailingOnes<uint64_t>(Op.Output.Size * 8);
  const uint64_t Operand = Op.Inputs[1].ConstVal & Ones;
  return (Op.Opcode == NdOp::INT_ADD && !Operand) ||
         (Op.Opcode == NdOp::INT_AND && Operand == (Ones & ~uint64_t{1}));
}

/// Explicit and implicit readers, shared by both source spill proofs. A
/// clobber or PHI is not an ordinary operation that a restore can skip.
struct ValueReads {
  /// The operations that read each value, in the function's order.
  llvm::DenseMap<ValueKey, llvm::SmallVector<const MedOp *, 2>, ValueKeyInfo>
      Ops;
  llvm::DenseSet<ValueKey, ValueKeyInfo> Others;
  llvm::DenseMap<ValueKey, llvm::SmallVector<ValueKey, 2>, ValueKeyInfo>
      PhiOutputs;
  llvm::DenseSet<ValueKey, ValueKeyInfo> ImplicitReads;

  enum class CallInputs { Whole, SeparateWidthProof };
  explicit ValueReads(const MedFunc &Func,
                      CallInputs Calls = CallInputs::Whole) {
    auto Note = [&](const MedVar &V, const MedOp *By) {
      if (V.isConst() || V.Id < 0)
        return;
      if (By)
        Ops[keyOf(V)].push_back(By);
      else
        Others.insert(keyOf(V));
    };
    for (const MedBlock &Block : Func.Blocks) {
      for (const PhiNode &Phi : Block.Phis) {
        for (const auto &Incoming : Phi.Args) {
          Note(Incoming.second, nullptr);
          if (!Incoming.second.isConst() && Incoming.second.Id >= 0)
            PhiOutputs[keyOf(Incoming.second)].push_back(keyOf(Phi.Output));
        }
        if (Phi.ExceptionalEntry) {
          Note(*Phi.ExceptionalEntry, nullptr);
          ImplicitReads.insert(keyOf(*Phi.ExceptionalEntry));
        }
      }
      for (const MedOp &Op : Block.Ops)
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          Note(Op.Inputs[I], &Op);
    }
    // A restored word can be forwarded directly to a sibling call.
    // After ABI recovery the use may exist only in CallInfos, not in
    // the target-only CALL operation. It is not a dead restore.
    // The register-prefix proof accounts for these same values in
    // CallReads, at the width the current callee is proved to consume.
    if (Calls == CallInputs::Whole)
      for (const auto &Call : Func.CallInfos)
        for (const auto &Arg : Call.Args)
          if (!Arg.isConst() && Arg.Id >= 0) {
            Note(Arg, nullptr);
            ImplicitReads.insert(keyOf(Arg));
          }
    for (const MedCallClobber &Clobber : Func.CallClobbers) {
      Note(Clobber.Value, nullptr);
      Note(Clobber.PreservedInput, nullptr);
      ImplicitReads.insert(keyOf(Clobber.Value));
      ImplicitReads.insert(keyOf(Clobber.PreservedInput));
    }
  }

  bool unread(const MedVar &V) const {
    return !Ops.count(keyOf(V)) && !Others.count(keyOf(V));
  }

  /// Callee-save restores may flow through dead copies, zero extensions and
  /// joins, through the CONCAT that rebuilds a wider register from its
  /// restored halves (ARM32 VPOP of D8-D15 writes Q4-Q7 too), and through a
  /// piece taken back out of one (AArch64 `ldp d11, d10` extends into Q11,
  /// and where the body wrote Q11 whole its D view is read out of that
  /// again). Each such value must be dead itself. Scratch restores still use
  /// unread(): later ABI recovery can observe their register writes implicitly,
  /// so they need the separate overwrite proof.
  /// A routine that keeps a register round a loop saves again what it
  /// reloaded: \p SavedAgainBy, the save of the bytes the value came from,
  /// may store it there once more (markKeptRegisterSpills).
  /// With \p Returned, the value comes from the frame record of a function
  /// whose returns name the address they go to, and hand back the values of
  /// \p Returned.
  bool onlyDeadCopiesAndExtensions(
      const MedVar &V, size_t &Budget, const MedOp *SavedAgainBy = nullptr,
      const llvm::DenseSet<ValueKey, ValueKeyInfo> *Returned = nullptr) const {
    std::vector<ValueKey> Pending{keyOf(V)};
    std::set<ValueKey> Seen;
    while (!Pending.empty()) {
      if (!Budget)
        return false;
      --Budget;
      const ValueKey Key = Pending.back();
      Pending.pop_back();
      if (!Seen.insert(Key).second)
        continue;
      if (ImplicitReads.count(Key) || (Returned && Returned->count(Key)))
        return false;
      if (const auto It = Ops.find(Key); It != Ops.end())
        for (const MedOp *Read : It->second) {
          if (Read->PrologueSave || (Returned && Read->Opcode == NdOp::RETURN))
            continue;
          if (Read == SavedAgainBy && Read->Opcode == NdOp::STORE &&
              Read->NumInputs >= 2 && keyOf(Read->Inputs[1]) == Key &&
              keyOf(Read->Inputs[0]) != Key)
            continue;
          const bool Unary =
              (Read->Opcode == NdOp::COPY || Read->Opcode == NdOp::INT_ZEXT) &&
              Read->NumInputs == 1;
          const bool Join =
              Read->Opcode == NdOp::CONCAT && Read->NumInputs == 2;
          const bool Piece = Read->Opcode == NdOp::SUBBYTES &&
                             Read->NumInputs == 2 && Read->Inputs[1].isConst();
          if (!Budget ||
              !(Unary || Join || Piece ||
                (Returned && keepsCodeAddress(*Read))) ||
              Read->Output.Id < 0)
            return false;
          --Budget;
          Pending.push_back(keyOf(Read->Output));
        }
      if (const auto It = PhiOutputs.find(Key); It != PhiOutputs.end()) {
        if (It->second.size() > Budget)
          return false;
        Budget -= It->second.size();
        Pending.insert(Pending.end(), It->second.begin(), It->second.end());
      }
    }
    return true;
  }

  const MedOp *singleReader(const MedVar &V) const {
    const auto It = Ops.find(keyOf(V));
    return !Others.count(keyOf(V)) && It != Ops.end() && It->second.size() == 1
               ? It->second.front()
               : nullptr;
  }
};

/// A load or store of the bytes at Offset from the entry stack pointer.
struct FrameAccess {
  int64_t Offset = 0;
  uint16_t Size = 0;
  MedOp *Op = nullptr;

  bool overlaps(int64_t Begin, int64_t End) const {
    return Offset < End && Begin < Offset + Size;
  }
};

/// Validate the start and remaining space before computing an end offset.
/// An extreme positive offset must not wrap into the private frame or a home
/// slot. A zero-width access cannot establish private storage either.
bool isPrivateFrameAccess(const MedFunc &Func,
                          const IntegerArgumentLayout &Layout, int64_t Offset,
                          uint16_t Bytes) {
  if (!Bytes)
    return false;
  if (Func.FrameSize > 0 && Offset >= -Func.FrameSize && Offset < 0 &&
      Bytes <= -Offset)
    return true;
  const int64_t HomeBegin = Layout.EntryStackBase - Layout.CallStackBase;
  return Layout.CallStackBase && Offset >= HomeBegin &&
         Offset < Layout.EntryStackBase &&
         Bytes <= Layout.EntryStackBase - Offset;
}

bool isNeutralAtomic(const MedOp &Op, unsigned PointerSize) {
  return Op.Opcode == NdOp::ATOMIC_ADD && Op.NumInputs == 2 &&
         Op.MemoryOrdering == NdMemoryOrdering::SequentiallyConsistent &&
         Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
         Op.Inputs[0].Size == PointerSize && Op.Inputs[1].isConst() &&
         Op.Inputs[1].ConstVal == 0 && Op.Inputs[1].Size == Op.Output.Size &&
         Op.Output.Id >= 0 && llvm::isPowerOf2_32(Op.Output.Size) &&
         Op.Output.Size <= PointerSize && Op.IntrinsicOutputs.empty();
}

/// Every plain load/store and requested neutral transaction whose address
/// resolves against the selected frame origin, all by one proof.
void frameAccessesOf(MedFunc &Func, Arch Architecture, BinaryFormat Format,
                     StackEntryKind Entry, std::vector<FrameAccess> &Loads,
                     std::vector<FrameAccess> &Stores,
                     std::vector<FrameAccess> *NeutralAtomics = nullptr,
                     const MedOp *Root = nullptr,
                     llvm::ArrayRef<ProvenStackOffset> Seeds = {}) {
  const unsigned PointerSize = getTargetRegInfo(Architecture).PointerSize;
  std::vector<MedOp *> Accesses;
  for (MedBlock &Block : Func.Blocks)
    for (MedOp &Op : Block.Ops)
      if (((Op.Opcode == NdOp::LOAD ||
            (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2)) &&
           Op.NumInputs >= 1 && Op.MemoryOrdering == NdMemoryOrdering::None &&
           Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) ||
          (NeutralAtomics && isNeutralAtomic(Op, PointerSize)))
        Accesses.push_back(&Op);
  std::vector<MedVar> Addresses;
  Addresses.reserve(Accesses.size());
  for (const MedOp *Op : Accesses)
    Addresses.push_back(Op->Inputs[0]);
  const auto Offsets =
      Root ? stackOffsetsRelativeToDefinition(Func, Addresses, *Root,
                                              Architecture, Format)
           : entryStackOffsetsFromProvenDefinitions(
                 Func, Addresses, Seeds, Architecture, Format, Entry);
  for (size_t I = 0; I < Accesses.size(); ++I) {
    if (!Offsets[I])
      continue;
    MedOp &Op = *Accesses[I];
    if (Op.Opcode == NdOp::LOAD)
      Loads.push_back({*Offsets[I], Op.Output.Size, &Op});
    else if (Op.Opcode == NdOp::STORE)
      Stores.push_back({*Offsets[I], Op.Inputs[1].Size, &Op});
    else
      NeutralAtomics->push_back({*Offsets[I], Op.Output.Size, &Op});
  }
}

using FrameAddressSet = llvm::DenseSet<ValueKey, ValueKeyInfo>;
using FrameAccessMap = std::map<const MedOp *, const FrameAccess *>;

bool isFrameAddress(const MedVar &V, const TargetRegInfo &TRI,
                    const FrameAddressSet &Addresses) {
  return !V.isConst() && V.Id >= 0 &&
         ((V.Kind == MedVar::Reg && TRI.isStackPointer(V.RegOff)) ||
          Addresses.contains(keyOf(V)));
}

/// Whether \p Op computes an address from its frame-address input: a copy, an
/// offset, an alignment mask, a pointer extension or truncation, or the arm
/// a selection chooses. What an intrinsic, a lane or a product computes from
/// such an input is data.
bool formsFrameAddress(const MedOp &Op, unsigned Input) {
  switch (Op.Opcode) {
  case NdOp::COPY:
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
    return true;
  case NdOp::SUBBYTES:
    return Input == 0 && Op.NumInputs >= 2 && Op.Inputs[1].isConst() &&
           Op.Inputs[1].ConstVal == 0;
  case NdOp::SELECT:
    return Input != 0;
  default:
    return false;
  }
}

/// Values derived from this frame, including addresses that travel through
/// a PHI or a frame slot. This supplies may-alias information to both spill
/// proofs, without assigning an exact offset to a dynamic address. With
/// \p AddressesOnly, only address computations (formsFrameAddress) carry the
/// derivation, not every value computed from a frame address.
template <typename Lookup>
bool traceFrameAddresses(const MedFunc &Func, const TargetRegInfo &TRI,
                         Lookup Locate, FrameAddressSet &FrameAddresses,
                         size_t &Budget, bool AddressesOnly) {
  const auto Derived = [&](const MedVar &V) {
    return isFrameAddress(V, TRI, FrameAddresses);
  };
  std::vector<std::pair<int64_t, int64_t>> AddressSlots;
  const auto HoldsAddress = [&](const FrameAccess &Access) {
    return llvm::any_of(AddressSlots, [&](const auto &Slot) {
      return Access.overlaps(Slot.first, Slot.second);
    });
  };
  for (bool Changed = true; Changed;) {
    Changed = false;
    const auto Add = [&](const MedVar &V) {
      if (V.Id >= 0 && !V.isConst() && FrameAddresses.insert(keyOf(V)).second)
        Changed = true;
    };
    for (const MedBlock &Block : Func.Blocks) {
      for (const PhiNode &Phi : Block.Phis)
        if (llvm::any_of(Phi.Args, [&](const auto &Incoming) {
              return Derived(Incoming.second);
            }))
          Add(Phi.Output);
      for (const MedOp &Op : Block.Ops) {
        if (!Budget)
          return false;
        --Budget;
        if (Op.Dead)
          continue;
        if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
            Derived(Op.Inputs[1])) {
          if (const auto At = Locate(Op);
              At && llvm::none_of(AddressSlots, [&](const auto &Slot) {
                return Slot.first == At->Offset &&
                       Slot.second == At->Offset + At->Size;
              })) {
            AddressSlots.emplace_back(At->Offset, At->Offset + At->Size);
            Changed = true;
          }
          continue;
        }
        if (Op.Opcode == NdOp::LOAD) {
          if (const auto At = Locate(Op); At && HoldsAddress(*At))
            Add(Op.Output);
          continue;
        }
        if (Op.Output.Id < 0)
          continue;
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (Derived(Op.Inputs[I]) &&
              (!AddressesOnly || formsFrameAddress(Op, I))) {
            Add(Op.Output);
            break;
          }
      }
    }
  }

  return true;
}

bool collectFrameAddresses(const MedFunc &Func, const TargetRegInfo &TRI,
                           const FrameAccessMap &Accesses,
                           FrameAddressSet &FrameAddresses, size_t &Budget,
                           bool AddressesOnly = false) {
  return traceFrameAddresses(
      Func, TRI,
      [&](const MedOp &Op) {
        const auto At = Accesses.find(&Op);
        return At == Accesses.end() ? nullptr : At->second;
      },
      FrameAddresses, Budget, AddressesOnly);
}

/// Whether \p Address is a filter or a termination handler of \p Func's own
/// SEH scopes, which run on its frame.
bool isOwnSEHCallback(const MedFunc &Func, va_t Address) {
  return Address && Func.ExceptionMetadata && Func.ExceptionMetadata->SEH &&
         llvm::any_of(Func.ExceptionMetadata->SEH->Scopes,
                      [&](const SEHScopeRecord &Scope) {
                        return Scope.FilterOrFinallyVA == Address;
                      });
}

/// Where a frame address that leaves the direct save/restore proof points:
/// the entry offset of the frame address its copies and additions start
/// from, that offset plus the constants they add, and whether a run-time
/// index is among them.
struct FrameObserver {
  int64_t Base = 0;
  int64_t Address = 0;
  bool Indexed = false;
  /// An access or an intrinsic of this body takes the address, rather than
  /// code it is handed on to.
  bool ReadsHere = false;
  /// The bytes around the address that the direct callee it is handed to
  /// reaches through it, where that body proves them (argumentReach):
  /// the observer then reads those and no others.
  std::optional<std::pair<int64_t, int64_t>> Reach;
};

/// The bodies of the functions a unit's direct calls may enter.
using CalleeBodies = std::map<va_t, const MedFunc *>;

/// The frame addresses that uses outside the direct save/restore proof may
/// reach a callee-save slot through: one a call or intrinsic receives, one a
/// computed access reads through, or one returned or stored outside the frame.
/// Such an address reaches the object it points into and no other object of the
/// frame. An address no entry offset places, typically a pointer a loop steps
/// through a local array, is left out: only an address placed in a slot
/// exposes it. There is no answer when the work budget runs out.
/// A call of the function's own SEH callback hands it the frame base, whatever
/// object lies there, and the callback reads the parent's locals from it: such
/// an operand observes no save. With \p Bodies, a Win64 register operand of a
/// direct call observes the bytes that callee's body reaches through it. With
/// \p Reads, a barrier observes nothing: a locked operation that changes no
/// byte and whose result nothing reads, which MSVC makes of the stack's top.
std::optional<std::vector<FrameObserver>> calleeSaveObservers(
    const MedFunc &Func, Arch Architecture, BinaryFormat Format,
    StackEntryKind Entry, const TargetRegInfo &TRI,
    llvm::ArrayRef<FrameAccess> Loads, llvm::ArrayRef<FrameAccess> Stores,
    const MedOp *Root = nullptr, llvm::ArrayRef<ProvenStackOffset> Seeds = {},
    const CalleeBodies *Bodies = nullptr, const ValueReads *Reads = nullptr) {
  FrameAccessMap Accesses;
  for (const FrameAccess &Access : Loads)
    Accesses.emplace(Access.Op, &Access);
  for (const FrameAccess &Access : Stores)
    Accesses.emplace(Access.Op, &Access);
  FrameAddressSet Addresses;
  size_t Budget = limits::ir::kSourceEntrySpillWork;
  if (!collectFrameAddresses(Func, TRI, Accesses, Addresses, Budget,
                             /*AddressesOnly=*/true))
    return std::nullopt;
  const auto Derived = [&](const MedVar &V) {
    return isFrameAddress(V, TRI, Addresses);
  };
  // Each observing operand, whether this body reads through it, and what the
  // callee it is handed to reaches.
  struct Observing {
    MedVar Value;
    bool ReadsHere = false;
    std::optional<std::pair<int64_t, int64_t>> Reach = {};
  };
  std::vector<Observing> Observers;
  const IntegerArgumentLayout Arguments =
      TRI.integerArgumentLayout(BinaryFormat::COFF);
  std::map<std::tuple<va_t, size_t, std::vector<unsigned>>,
           std::optional<std::pair<int64_t, int64_t>>>
      Reaches;
  // Win64 gives each position its register, whatever the others hold.
  // Operands holds the register arguments, in their positions.
  const auto ReachOf = [&](va_t Target, size_t Position,
                           llvm::ArrayRef<MedVar> Operands)
      -> std::optional<std::pair<int64_t, int64_t>> {
    if (!Bodies || Func.CC != CallingConv::Win64 ||
        Position >= Arguments.Registers.size())
      return std::nullopt;
    const auto Body = Bodies->find(Target);
    if (Body == Bodies->end() || Body->second->CC != CallingConv::Win64 ||
        Body->second->Entry != Target)
      return std::nullopt;
    std::vector<unsigned> Addresses;
    for (const auto &[Other, Operand] : llvm::enumerate(Operands))
      if (Derived(Operand))
        Addresses.push_back(Other);
    const auto [At, New] = Reaches.try_emplace({Target, Position, Addresses});
    if (New)
      if (const auto Access =
              argumentReach(*Body->second, TRI, Position, Addresses, Budget))
        At->second = Access->Bytes;
    return At->second;
  };
  for (const MedCallInfo &Call : Func.CallInfos)
    if (Call.IsIndirect || !isOwnSEHCallback(Func, Call.TargetAddr))
      for (const auto &[Position, Arg] : llvm::enumerate(Call.Args))
        if (Derived(Arg))
          Observers.push_back(
              {Arg, false,
               Call.IsIndirect || Call.ArgumentsInCalleeRegisterOrder
                   ? std::nullopt
                   : ReachOf(Call.TargetAddr, Position, Call.Args)});
  std::map<ValueKey, const MedOp *> Definitions;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops) {
      if (Op.Output.Id >= 0 && !Op.Output.isConst())
        Definitions.emplace(keyOf(Op.Output), &Op);
      if (Op.Dead || !Op.NumInputs)
        continue;
      switch (Op.Opcode) {
      case NdOp::CALL:
        if (Op.Inputs[0].isConst() &&
            isOwnSEHCallback(Func, Op.Inputs[0].ConstVal))
          break;
        [[fallthrough]];
      case NdOp::INDIR_CALL:
      case NdOp::RETURN:
      case NdOp::INTRINSIC:
        // An alignment check inspects address bits. On n32, ADDIU also
        // checks that SP is a sign-extended word before restoring it.
        // Neither operation reads the register saved at 0(sp).
        if (Op.Opcode == NdOp::INTRINSIC && Op.Inputs[0].isConst()) {
          const auto ID = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
          if (ID == Intrinsic::RequireAligned ||
              (ID == Intrinsic::MIPSRequireWord &&
               isMemoryPreservingGuard(Op, Architecture)))
            break;
        }
        for (unsigned I = 0; I < Op.NumInputs; ++I) {
          if (!Derived(Op.Inputs[I]))
            continue;
          Observing Handed{Op.Inputs[I], Op.Opcode == NdOp::INTRINSIC};
          // The register operands a summarized callee reads follow the
          // target in their order.
          if (Op.Opcode == NdOp::CALL && Op.Inputs[0].isConst() && I &&
              int(I) <= Op.CalleeRegisterArgs)
            Handed.Reach = ReachOf(
                Op.Inputs[0].ConstVal, I - 1,
                llvm::ArrayRef(Op.Inputs.begin() + 1, Op.CalleeRegisterArgs));
          Observers.push_back(Handed);
        }
        break;
      case NdOp::ATOMIC_ADD:
        if (Reads && isNeutralAtomic(Op, TRI.PointerSize) &&
            Reads->unread(Op.Output))
          break;
        [[fallthrough]];
      case NdOp::LOAD:
      case NdOp::ATOMIC_XCHG:
      case NdOp::ATOMIC_CMPXCHG:
        if (Derived(Op.Inputs[0]) && !Accesses.count(&Op))
          Observers.push_back({Op.Inputs[0], true});
        // What an atomic operation writes is stored like any other value.
        for (unsigned I = 1; I < Op.NumInputs; ++I)
          if (Derived(Op.Inputs[I]))
            Observers.push_back({Op.Inputs[I], false});
        break;
      case NdOp::STORE:
        if (Op.NumInputs >= 2 && Derived(Op.Inputs[1]) && !Accesses.count(&Op))
          Observers.push_back({Op.Inputs[1], false});
        break;
      default:
        break;
      }
    }
  if (Observers.empty())
    return std::vector<FrameObserver>{};
  // The constant an index operand adds, through nested additions.
  std::function<int64_t(const MedVar &)> ConstantPart =
      [&](const MedVar &V) -> int64_t {
    if (V.isConst())
      return llvm::SignExtend64(
          V.ConstVal, V.Size && V.Size < sizeof(uint64_t) ? V.Size * 8 : 64);
    if (!Budget)
      return 0;
    --Budget;
    const auto Definition = Definitions.find(keyOf(V));
    if (Definition == Definitions.end() ||
        Definition->second->Opcode != NdOp::INT_ADD ||
        Definition->second->NumInputs != 2)
      return 0;
    return ConstantPart(Definition->second->Inputs[0]) +
           ConstantPart(Definition->second->Inputs[1]);
  };
  // Each observer, then the frame addresses it copies or offsets, each with
  // the constant displacement from it to the observer and whether a run-time
  // index lies between; the first that one entry offset places is the base.
  std::vector<MedVar> Chains;
  std::vector<int64_t> Displacements;
  std::vector<bool> Indexed;
  std::vector<size_t> Ends;
  for (const Observing &Observer : Observers) {
    const size_t First = Chains.size();
    Chains.push_back(Observer.Value);
    Displacements.push_back(0);
    Indexed.push_back(false);
    while (true) {
      if (!Budget)
        return std::nullopt;
      --Budget;
      const auto Definition = Definitions.find(keyOf(Chains.back()));
      if (Definition == Definitions.end())
        break;
      const MedOp &Op = *Definition->second;
      std::optional<MedVar> Next;
      int64_t NextDisplacement = Displacements.back();
      bool NextIndexed = Indexed.back();
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          Derived(Op.Inputs[0])) {
        Next = Op.Inputs[0];
      } else if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 &&
                 Derived(Op.Inputs[0]) != Derived(Op.Inputs[1])) {
        const unsigned Base = Derived(Op.Inputs[0]) ? 0 : 1;
        Next = Op.Inputs[Base];
        NextDisplacement += ConstantPart(Op.Inputs[1 - Base]);
        NextIndexed = NextIndexed || !Op.Inputs[1 - Base].isConst();
      } else if (Op.Opcode == NdOp::INT_SUB && Op.NumInputs == 2 &&
                 Derived(Op.Inputs[0]) && Op.Inputs[1].isConst()) {
        Next = Op.Inputs[0];
        NextDisplacement -= ConstantPart(Op.Inputs[1]);
      }
      // An entry self-copy (`COPY RSP RSP`) defines the value it reads.
      if (!Next || std::any_of(Chains.begin() + First, Chains.end(),
                               [&](const MedVar &Seen) {
                                 return keyOf(Seen) == keyOf(*Next);
                               }))
        break;
      Chains.push_back(*Next);
      Displacements.push_back(NextDisplacement);
      Indexed.push_back(NextIndexed);
    }
    Ends.push_back(Chains.size());
  }
  const auto Offsets =
      Root ? stackOffsetsRelativeToDefinition(Func, Chains, *Root, Architecture,
                                              Format)
           : entryStackOffsetsFromProvenDefinitions(
                 Func, Chains, Seeds, Architecture, Format, Entry);
  std::vector<FrameObserver> Placed;
  size_t Begin = 0;
  for (size_t N = 0; N < Ends.size(); ++N) {
    for (size_t I = Begin; I < Ends[N]; ++I)
      if (Offsets[I]) {
        // An index leaves the address the callee starts from unplaced.
        Placed.push_back({*Offsets[I], *Offsets[I] + Displacements[I],
                          Indexed[I], Observers[N].ReadsHere,
                          Indexed[I] ? std::nullopt : Observers[N].Reach});
        break;
      }
    Begin = Ends[N];
  }
  return Placed;
}

/// A load the body uses of a callee-save slot. It reads the incoming register
/// value the prologue save stored there.
struct CalleeSaveRead {
  MedOp *Load = nullptr;
  MedVar Saved;
};

using OpPositions = std::map<const MedOp *, std::pair<size_t, size_t>>;

/// What a call does with a register it does not name.
enum class CallRegisterUse { MayRead, Overwrites, Keeps };

/// Whether the register value \p Value, which \p Definition writes, is
/// overwritten on every path before a return, call, intrinsic or indirect
/// branch could read the register implicitly. \p UseBy, where given, answers
/// for each call on the way.
bool registerDiesInside(
    const MedFunc &Func, const OpPositions &Positions, const MedVar &Value,
    const MedOp &Definition, size_t &Budget,
    llvm::function_ref<CallRegisterUse(const MedOp &, const MedVar &)> UseBy =
        nullptr) {
  const auto At = Positions.find(&Definition);
  if (At == Positions.end())
    return false;
  std::vector<std::pair<size_t, size_t>> Pending{
      {At->second.first, At->second.second + 1}};
  std::set<size_t> Entered;
  while (!Pending.empty()) {
    const auto [B, Begin] = Pending.back();
    Pending.pop_back();
    const MedBlock &Block = Func.Blocks[B];
    bool Overwritten = false;
    for (size_t I = Begin; I < Block.Ops.size() && !Overwritten; ++I) {
      if (!Budget)
        return false;
      --Budget;
      const MedOp &Op = Block.Ops[I];
      if (UseBy && !Op.IsTailCall &&
          (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)) {
        const CallRegisterUse Use = UseBy(Op, Value);
        if (Use == CallRegisterUse::MayRead)
          return false;
        Overwritten = Use == CallRegisterUse::Overwrites || Op.DoesNotReturn;
        continue;
      }
      if (Op.Opcode == NdOp::RETURN || Op.Opcode == NdOp::CALL ||
          Op.Opcode == NdOp::INDIR_CALL || Op.Opcode == NdOp::INDIR_BR ||
          Op.Opcode == NdOp::INTRINSIC)
        return false;
      Overwritten =
          Op.Output.Kind == MedVar::Reg && Op.Output.RegOff <= Value.RegOff &&
          Value.RegOff + Value.Size <= Op.Output.RegOff + Op.Output.Size;
    }
    if (Overwritten)
      continue;
    if (Block.Succs.empty())
      return false;
    for (int Successor : Block.Succs) {
      const auto Next =
          llvm::find_if(Func.Blocks, [&](const MedBlock &Candidate) {
            return Candidate.Id == Successor;
          });
      if (Next == Func.Blocks.end())
        return false;
      const size_t Index = static_cast<size_t>(Next - Func.Blocks.begin());
      if (Entered.insert(Index).second)
        Pending.emplace_back(Index, 0);
    }
  }
  return true;
}

/// Whether the value a body read takes stays in the function's own
/// computation: no copy, extension, join or piece of it reaches a return,
/// call, intrinsic, PHI or call clobber, and no register holding one reaches
/// such an operation before it is overwritten. Later analyses read a value
/// leaving the function that way as the incoming register it copies, which
/// would take a returned save for no result at all.
bool staysInside(const MedFunc &Func, const ValueReads &Reads,
                 const OpPositions &Positions, const MedOp &Read,
                 size_t &Budget) {
  std::vector<std::pair<MedVar, const MedOp *>> Pending{{Read.Output, &Read}};
  std::set<ValueKey> Seen;
  while (!Pending.empty()) {
    if (!Budget)
      return false;
    --Budget;
    const auto [Value, Definition] = Pending.back();
    Pending.pop_back();
    const ValueKey Key = keyOf(Value);
    if (!Seen.insert(Key).second)
      continue;
    if (Reads.Others.count(Key) || Reads.ImplicitReads.count(Key) ||
        Reads.PhiOutputs.count(Key))
      return false;
    if (const auto It = Reads.Ops.find(Key); It != Reads.Ops.end())
      for (const MedOp *Reader : It->second) {
        switch (Reader->Opcode) {
        case NdOp::RETURN:
        case NdOp::CALL:
        case NdOp::INDIR_CALL:
        case NdOp::INDIR_BR:
        case NdOp::INTRINSIC:
          return false;
        case NdOp::COPY:
        case NdOp::INT_ZEXT:
        case NdOp::INT_SEXT:
        case NdOp::CONCAT:
        case NdOp::SUBBYTES:
          // These carry its bits unchanged into another value.
          if (Reader->Output.Id < 0)
            return false;
          Pending.emplace_back(Reader->Output, Reader);
          break;
        default:
          // A computation, a store or a test consumes it.
          break;
        }
      }
    if (Value.Kind == MedVar::Reg &&
        !registerDiesInside(Func, Positions, Value, *Definition, Budget))
      return false;
  }
  return true;
}

/// Each body read takes the saved incoming value itself, so the save is the
/// prologue transport its restores already make it. Operations keep their
/// definitions and positions: call records name both.
void forwardCalleeSaveReads(llvm::ArrayRef<CalleeSaveRead> BodyReads) {
  for (const CalleeSaveRead &Read : BodyReads) {
    if (Read.Load->Opcode != NdOp::LOAD)
      continue;
    Read.Load->Opcode = NdOp::COPY;
    Read.Load->NumInputs = 1;
    Read.Load->Inputs[0] = Read.Saved;
  }
}

void markKernelFailureSaves(MedFunc &Func, const BinaryImage &Image,
                            const TargetRegInfo &TRI,
                            const IntegerArgumentLayout &Layout,
                            llvm::ArrayRef<FrameAccess> Stores) {
  for (MedBlock &Block : Func.Blocks) {
    if (!Block.Succs.empty() || !Block.ExceptionalSuccs.empty() ||
        !Block.ExceptionalPreds.empty())
      continue;
    const auto Failure = llvm::find_if(Block.Ops, [&](const MedOp &Op) {
      if (!Op.DoesNotReturn)
        return false;
      if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 2 &&
          Op.Inputs[0].isConst() &&
          Op.Inputs[0].ConstVal == unsigned(Intrinsic::Brk))
        return true;
      return Op.Opcode == NdOp::CALL && Op.NumInputs == 1 &&
             Op.Inputs[0].isConst() &&
             Image.statedFunctionNameAt(Op.Inputs[0].ConstVal) ==
                 "__stack_chk_fail" &&
             !Image.functionHasBytePatch(Op.Inputs[0].ConstVal);
    });
    if (Failure == Block.Ops.end())
      continue;
    // Shrink-wrapped functions can save registers on the terminal BUG or
    // stack-check edge. Keep any earlier effects on the edge.
    for (auto It = Failure; It != Block.Ops.begin();) {
      MedOp &Op = *--It;
      if (Op.Dead || Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ADD ||
          Op.Opcode == NdOp::INT_SUB)
        continue;
      if (Op.Opcode != NdOp::STORE || Op.NumInputs != 2 ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Op.MemoryOrdering != NdMemoryOrdering::None)
        break;
      const MedVar &Value = Op.Inputs[1];
      if (Value.Kind != MedVar::Reg ||
          !TRI.isCallPreserved(Value.RegOff, Value.Size))
        break;
      const auto Slot = llvm::find_if(
          Stores, [&](const FrameAccess &Access) { return Access.Op == &Op; });
      if (Slot == Stores.end() ||
          !isPrivateFrameAccess(Func, Layout, Slot->Offset, Slot->Size))
        break;
      Op.PrologueSave = true;
    }
  }
}

std::optional<size_t> stackOpPosition(const MedBlock &Block, const MedOp *Op) {
  const std::less<const MedOp *> Before;
  if (Block.Ops.empty() || Before(Op, Block.Ops.data()) ||
      !Before(Op, Block.Ops.data() + Block.Ops.size()))
    return std::nullopt;
  return static_cast<size_t>(Op - Block.Ops.data());
}

/// Two CPUIDs can each save EBX on top of a scratch word. The first
/// restore supplies the second save. Accept them together only if neither
/// restored value has another user and every other read has its own writer.
const FrameAccess *pairedCpuSaves(const MedFunc &Func, const FrameAccess &Save,
                                  llvm::ArrayRef<FrameAccess> Loads,
                                  llvm::ArrayRef<FrameAccess> Stores,
                                  const ValueReads &Reads,
                                  const TargetRegInfo &TRI, size_t &Budget) {
  if (!Budget || Save.Size != TRI.PointerSize ||
      Save.Op->Inputs[1].RegOff != x86reg::RBX)
    return nullptr;
  const auto Block = llvm::find_if(Func.Blocks, [&](const MedBlock &B) {
    return stackOpPosition(B, Save.Op).has_value();
  });
  if (Block == Func.Blocks.end() || Block == Func.Blocks.begin())
    return nullptr;
  const auto &Ops = Block->Ops;
  const auto Restore = [&](const FrameAccess &Push) -> const MedOp * {
    const auto At = stackOpPosition(*Block, Push.Op);
    if (!At || !*At || *At + 1 >= Ops.size())
      return nullptr;
    const auto &Alloc = Ops[*At - 1];
    if (Alloc.Opcode != NdOp::INT_SUB || Alloc.NumInputs != 2 ||
        Alloc.Addr != Push.Op->Addr || Alloc.Output != Push.Op->Inputs[0] ||
        Alloc.Output.Kind != MedVar::Reg ||
        Alloc.Output.RegOff != TRI.StackPointer || !Alloc.Inputs[1].isConst() ||
        Alloc.Inputs[1].ConstVal != Save.Size)
      return nullptr;
    const auto &Query = Ops[*At + 1];
    if (Query.Opcode != NdOp::INTRINSIC || Query.NumInputs != 3 ||
        !Query.Inputs[0].isConst() || Query.Inputs[0].Size != 2 ||
        Query.Inputs[0].ConstVal != uint64_t(Intrinsic::Cpuid) ||
        Query.Inputs[1].Size != Save.Size ||
        Query.Inputs[2].Size != Save.Size || Query.Output.Size != Save.Size ||
        llvm::any_of(Query.IntrinsicOutputs,
                     [&](const MedVar &V) { return V.Size != Save.Size; }) ||
        Query.IntrinsicOutputs.size() !=
            intrinsicOutputCount(Intrinsic::Cpuid) ||
        Query.MemoryOrdering != NdMemoryOrdering::None ||
        Query.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return nullptr;
    for (size_t I = *At + 2; I < Ops.size() && Budget; ++I) {
      --Budget;
      const MedOp &Op = Ops[I];
      if (Op.Opcode == NdOp::COPY)
        continue;
      if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1 &&
          Op.Output.Kind == MedVar::Temp && Op.Output.Size == Save.Size &&
          Op.Inputs[0] == Alloc.Output &&
          Op.MemoryOrdering == NdMemoryOrdering::None &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default)
        return &Op;
      break;
    }
    return nullptr;
  };
  const MedOp *First = Restore(Save);
  if (!First)
    return nullptr;
  const auto Again = llvm::find_if(Stores, [&](const FrameAccess &S) {
    return S.Offset == Save.Offset && S.Size == Save.Size &&
           S.Op->Inputs[1] == First->Output;
  });
  if (Again == Stores.end())
    return nullptr;
  const MedOp *Second = Restore(*Again);
  if (!Second ||
      stackOpPosition(*Block, Again->Op) <= stackOpPosition(*Block, First) ||
      !Reads.onlyDeadCopiesAndExtensions(First->Output, Budget, Again->Op) ||
      !Reads.onlyDeadCopiesAndExtensions(Second->Output, Budget))
    return nullptr;
  // POP leaves the original bytes in memory. An ordinary read, even
  // in a successor, needs an independent, complete overwrite in its
  // own block. Literal stores cannot become register saves themselves.
  llvm::DenseSet<const MedOp *> OtherReads, Writes;
  for (const FrameAccess &Read : Loads)
    if (Read.Op != First && Read.Op != Second &&
        Read.overlaps(Save.Offset, Save.Offset + Save.Size))
      OtherReads.insert(Read.Op);
  for (const FrameAccess &Write : Stores)
    if (Write.Offset == Save.Offset && Write.Size == Save.Size &&
        !Write.Op->PrologueSave && !Write.Op->Dead &&
        Write.Op->Inputs[1].isConst())
      Writes.insert(Write.Op);
  for (const MedBlock &B : Func.Blocks) {
    bool Overwritten = false;
    for (const MedOp &Op : B.Ops) {
      if (!Budget)
        return nullptr;
      --Budget;
      if (&B != &Func.Blocks.front() &&
          (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL))
        return nullptr;
      if (&Op == Save.Op || &Op == Again->Op)
        Overwritten = false;
      if (Writes.contains(&Op))
        Overwritten = true;
      if (!Overwritten && OtherReads.contains(&Op))
        return nullptr;
    }
  }
  return &*Again;
}

bool isStackPush(const MedBlock &Block, const FrameAccess &Save,
                 const TargetRegInfo &TRI) {
  const auto At = stackOpPosition(Block, Save.Op);
  if (!At || !*At || Save.Size != TRI.PointerSize)
    return false;
  const MedOp &Alloc = Block.Ops[*At - 1];
  return Alloc.Opcode == NdOp::INT_SUB && Alloc.NumInputs == 2 &&
         Alloc.Addr == Save.Op->Addr && Alloc.Output == Save.Op->Inputs[0] &&
         Alloc.Output.Kind == MedVar::Reg &&
         Alloc.Output.RegOff == TRI.StackPointer &&
         Alloc.Inputs[0].Kind == MedVar::Reg &&
         Alloc.Inputs[0].RegOff == TRI.StackPointer &&
         Alloc.Inputs[1].isConst() && Alloc.Inputs[1].ConstVal == Save.Size;
}

bool isUnknownSourceInput(const MedFunc &Func, const TargetRegInfo &TRI,
                          Arch Architecture, BinaryFormat Format,
                          const MedVar &V);

/// Whether \p Save keeps an argument register in the home slot the caller
/// hands the function for it, and no parameter arrives in that register: a
/// function homes each argument it declares, also one it never reads.
bool homesUnreadArgument(const MedFunc &Func, const TargetRegInfo &TRI,
                         Arch Architecture, BinaryFormat Format,
                         const IntegerArgumentLayout &Layout,
                         const FrameAccess &Save) {
  const MedVar &Saved = Save.Op->Inputs[1];
  if (!Layout.CallStackBase || Saved.Kind != MedVar::Reg)
    return false;
  const auto Register = llvm::find(Layout.Registers, Saved.RegOff);
  return Register != Layout.Registers.end() &&
         Save.Offset ==
             Layout.EntryStackBase - Layout.CallStackBase +
                 (Register - Layout.Registers.begin()) * Layout.SlotBytes &&
         Saved.Size <= Layout.SlotBytes &&
         isUnknownSourceInput(Func, TRI, Architecture, Format, Saved);
}

/// Whether a spill of \p Saved can be a private callee save. Go code
/// keeps none but the stack and frame pointers, as its calls keep none
/// (callRegisterContractOf): an incoming RBX, R12 or X19 is a parameter or
/// scratch there, and a store of it, such as a closure's captured string
/// length, is no save. Buffer barriers also save registers round a flush.
bool privateSaveRegister(const MedFunc &Func, const TargetRegInfo &TRI,
                         Arch Architecture, BinaryFormat Convention,
                         const BinaryImage *Image, const MedVar &Saved,
                         bool MayPassStackWords = false) {
  if (TRI.isFramePointer(Saved.RegOff) || TRI.isLinkRegister(Saved.RegOff))
    return true;
  if (Image && isGoCode(*Image, Func.Entry)) {
    const GoWriteBarrier *Barrier = goWriteBarrierAt(*Image, Func.Entry);
    // A storing barrier promises to preserve *all* GPRs at the call
    // boundary, but its explicit entry saves are the only source of the
    // register image around the flush. Keep those reads in both C views.
    return Barrier && !MayPassStackWords &&
           Barrier->Kind != GoWriteBarrierKind::Store &&
           goWriteBarrierKeeps(Architecture, Barrier->Kind, Saved.RegOff);
  }
  return Func.PreservesAllRegisters ||
         TRI.isCallPreserved(Saved.RegOff, Saved.Size, Convention);
}

void markSavesInFrame(MedFunc &Func, Arch Architecture, BinaryFormat Format,
                      StackEntryKind Entry, llvm::ArrayRef<FrameAccess> Loads,
                      llvm::ArrayRef<FrameAccess> Stores,
                      const ValueReads &Reads,
                      std::vector<CalleeSaveRead> &BodyReads,
                      const BinaryImage *Image, const MedOp *Root = nullptr,
                      llvm::ArrayRef<ProvenStackOffset> Seeds = {},
                      std::set<MedOp *> *PureSaves = nullptr,
                      const CalleeBodies *Bodies = nullptr) {
  const auto &TRI = getTargetRegInfo(Architecture);
  const BinaryFormat Convention =
      Func.CC == CallingConv::Win64 ? BinaryFormat::COFF : BinaryFormat::ELF;
  // Win64 also hands the callee its register arguments' home slots, above the
  // return address: MSVC saves nonvolatile registers there.
  const IntegerArgumentLayout Layout =
      TRI.integerArgumentLayout(Convention == BinaryFormat::COFF);

  if (Architecture == Arch::AArch64 && Image && Image->AArch64LinuxKernel)
    markKernelFailureSaves(Func, *Image, TRI, Layout, Stores);

  // A save in an entry block nothing re-enters runs before every other block,
  // unless an exceptional edge brings in another frame context.
  const MedBlock *EntryBlock = nullptr;
  if (!Func.Blocks.empty() && !Func.SkippedSSA && !Func.AnalystStackFrame &&
      Func.Blocks.front().Preds.empty() &&
      Func.Blocks.front().StartAddr == Func.Entry &&
      llvm::none_of(Func.Blocks, [](const MedBlock &Block) {
        return !Block.ExceptionalPreds.empty() ||
               !Block.ExceptionalSuccs.empty();
      }))
    EntryBlock = &Func.Blocks.front();
  const auto EntryPosition = [&](const MedOp *Op) {
    return EntryBlock ? stackOpPosition(*EntryBlock, Op) : std::nullopt;
  };

  size_t ReadBudget = limits::ir::kSourceEntrySpillWork;
  size_t ForwardBudget = limits::ir::kSourceEntrySpillWork;
  OpPositions Positions;
  // A save the direct proof accepts, with the body reads it forwards.
  struct ProvenSave {
    const FrameAccess *Access = nullptr;
    MedVar Saved;
    std::vector<MedOp *> Uses;
  };
  std::vector<ProvenSave> Saves;
  std::vector<MedOp *> Uses;
  // What the function hands back in registers, once a word of its frame
  // record is asked about: __builtin_return_address reads one again.
  std::optional<llvm::DenseSet<ValueKey, ValueKeyInfo>> Returned;
  // A barrier keeps the register for its caller, but may also pass the
  // stored word to a flush. Here call arguments need not be bound yet.
  // Only use the extra preserved registers on a leaf. The loop proof
  // in markKeptRegisterSpills checks the arguments after call recovery.
  const bool MayPassStackWords =
      Image && goWriteBarrierAt(*Image, Func.Entry) &&
      llvm::any_of(Func.Blocks, [](const MedBlock &Block) {
        return llvm::any_of(Block.Ops, [](const MedOp &Op) {
          return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
        });
      });
  for (const FrameAccess &Save : Stores) {
    const MedVar &Saved = Save.Op->Inputs[1];
    if (Save.Op->PrologueSave || Saved.Kind != MedVar::Reg || !Saved.Size ||
        !isEntryLiveInValue(Func, Saved, Saved.RegOff) ||
        !(privateSaveRegister(Func, TRI, Architecture, Convention, Image, Saved,
                              MayPassStackWords) ||
          (!Root && homesUnreadArgument(Func, TRI, Architecture, Convention,
                                        Layout, Save))))
      continue;
    if (Root) {
      // FrameSize is relative to the *unaligned* entry SP. In the aligned
      // frame require the push itself to allocate this private word.
      if (!EntryBlock || Save.Offset > -int64_t(Saved.Size) ||
          !isStackPush(*EntryBlock, Save, TRI))
        continue;
    } else if (!isPrivateFrameAccess(Func, Layout, Save.Offset, Saved.Size)) {
      continue;
    }
    const int64_t End = Save.Offset + Saved.Size;
    const auto SameRegister = [&](const MedVar &V) {
      return V.Kind == MedVar::Reg && V.RegOff == Saved.RegOff &&
             V.Size == Saved.Size;
    };
    const std::optional<size_t> SaveAt = EntryPosition(Save.Op);
    // Different values normally make the bytes storage the body uses.
    // Win32 can reuse an outgoing word for a later push or push an
    // argument over a popped save. A non-reentrant entry block orders
    // those lifetimes without relying on the order of sibling blocks.
    bool Reused = false;
    const bool Conflict = llvm::any_of(Stores, [&](const FrameAccess &Other) {
      if (Other.Op == Save.Op || Other.Op->PrologueSave ||
          !Other.overlaps(Save.Offset, End))
        return false;
      if (Other.Offset != Save.Offset || Other.Size != Save.Size)
        return true;
      if (Other.Op->Inputs[1] == Saved)
        return false;
      Reused = true;
      return !EntryBlock ||
             SaveAt.has_value() == EntryPosition(Other.Op).has_value();
    });
    if (Conflict) {
      if (Architecture == Arch::X86 && Format == BinaryFormat::COFF &&
          EntryBlock && Entry == StackEntryKind::Call && !Root &&
          !Func.AnalysisOnly && !Func.RegistrationStates &&
          !Func.ExceptionMetadata && !PureSaves) {
        if (const auto *Again = pairedCpuSaves(Func, Save, Loads, Stores, Reads,
                                               TRI, ReadBudget)) {
          Saves.push_back({&Save, Saved, {}});
          // Both refer to the same bytes, so the frame observers below
          // must either accept both stores or reject both.
          Saves.push_back({Again, Saved, {}});
        }
      }
      continue;
    }
    // A Thumb continuation may push the link it just popped back to
    // the same private word. Prove the two saves together: one entry
    // store, one later store and no other writer, even a marked save.
    const FrameAccess *ResavedLink = nullptr;
    if (Reused && Architecture == Arch::ARM && Format == BinaryFormat::ELF &&
        SaveAt && !Root && TRI.isLinkRegister(Saved.RegOff) &&
        Saved.Size == TRI.PointerSize && End == 0) {
      for (const auto &Other : Stores) {
        if (Other.Op == Save.Op || !Other.overlaps(Save.Offset, End))
          continue;
        if (ResavedLink || Other.Op->PrologueSave ||
            Other.Offset != Save.Offset || Other.Size != Save.Size ||
            EntryPosition(Other.Op)) {
          ResavedLink = nullptr;
          break;
        }
        ResavedLink = &Other;
      }
    }
    bool LocalReturn = false;
    if (Reused && !ResavedLink) {
      if (Architecture != Arch::X86 || Format != BinaryFormat::COFF ||
          Entry != StackEntryKind::Call || Root || Func.AnalysisOnly ||
          Func.RegistrationStates || Func.ExceptionMetadata ||
          TRI.isFramePointer(Saved.RegOff) ||
          llvm::any_of(Func.CallInfos, [&](const MedCallInfo &Call) {
            return llvm::is_contained(Call.Args, Saved);
          }))
        continue;
      if (SaveAt) {
        // Require the register to be popped before leaving the block.
        if (!isStackPush(*EntryBlock, Save, TRI) ||
            llvm::none_of(Loads, [&](const FrameAccess &Read) {
              if (Read.Offset != Save.Offset || Read.Size != Save.Size)
                return false;
              const auto At = EntryPosition(Read.Op);
              if (!At || *At <= *SaveAt)
                return false;
              const auto *Copy = Reads.singleReader(Read.Op->Output);
              return Copy && Copy->Opcode == NdOp::COPY &&
                     Copy->Addr == Read.Op->Addr && EntryPosition(Copy) &&
                     SameRegister(Copy->Output);
            }))
          continue;
        // A separate root following a complete return has its own SP.
        LocalReturn = EntryBlock->Succs.empty() &&
                      EntryBlock->Ops.back().Opcode == NdOp::RETURN;
      } else {
        // A later push cannot be an outgoing argument. Keep every save
        // with a possible call outside the entry block.
        bool Pushed = false, MayCall = false;
        for (const auto &Block : llvm::drop_begin(Func.Blocks)) {
          Pushed |= isStackPush(Block, Save, TRI);
          MayCall |= llvm::any_of(Block.Ops, [](const MedOp &Op) {
            return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
          });
        }
        if (!Pushed || MayCall ||
            llvm::none_of(Loads, [&](const FrameAccess &Read) {
              return Read.Offset == Save.Offset && Read.Size == Save.Size &&
                     !EntryPosition(Read.Op);
            }))
          continue;
      }
    }
    // A body read takes the saved value only where that value is unknown
    // machine state: an ordinary callee-saved register no parameter arrives
    // in, unlike the frame pointer or the link register, whose incoming value
    // C can name. A use of the read then fails as the save itself would, and
    // a read on a path that never runs (a load an optimizer placed past an
    // array's end) fails nothing. A read whose value leaves the function as
    // it is keeps the save (staysInside).
    const bool Forwardable =
        !Reused && !Root && SaveAt &&
        (Func.PreservesAllRegisters ||
         TRI.isCallPreserved(Saved.RegOff, Saved.Size)) &&
        !TRI.isFramePointer(Saved.RegOff) &&
        !TRI.isLinkRegister(Saved.RegOff) &&
        llvm::none_of(Func.Params, [&](const MedVar &Param) {
          return Param.RegOff != kNoParamReg &&
                 Param.RegOff < Saved.RegOff + Saved.Size &&
                 Saved.RegOff < Param.RegOff + Param.Size;
        });
    Uses.clear();
    const bool InRecord =
        TRI.LinkRegister &&
        (TRI.isLinkRegister(Saved.RegOff) || TRI.isFramePointer(Saved.RegOff));
    if (InRecord && !Returned) {
      Returned.emplace();
      visitReturnedRegisters(
          Func, TRI, [&](const MedVar &V) { Returned->insert(keyOf(V)); });
    }
    // Each read of the bytes is a restore nothing uses: a load into that
    // register, or into a value only a copy into it takes, or a load no one
    // reads.  Those loads read nothing a source statement uses either.  Any
    // other read the save precedes takes the saved value.
    bool SuppliesLink = false;
    const bool OnlyRestored = llvm::all_of(Loads, [&](const FrameAccess &Read) {
      if (!Read.overlaps(Save.Offset, End) ||
          (LocalReturn && !EntryPosition(Read.Op)))
        return true;
      if (Read.Offset != Save.Offset || Read.Size != Saved.Size)
        return false;
      const MedVar &Out = Read.Op->Output;
      if (ResavedLink) {
        if (const auto At = EntryPosition(Read.Op); At && *At <= *SaveAt)
          return false;
        // Only a full-width reload, possibly copied into LR by the
        // restoring instruction, can supply the second store. Its other
        // consumers still have to pass the frame-record check below.
        const auto &Value = ResavedLink->Op->Inputs[1];
        if (Out == Value)
          SuppliesLink = true;
        else if (const auto *Move = Reads.singleReader(Out);
                 Move && Move->Addr == Read.Op->Addr &&
                 Move->Opcode == NdOp::COPY && Move->NumInputs == 1 &&
                 Move->Output == Value && SameRegister(Value))
          SuppliesLink = true;
        return Reads.onlyDeadCopiesAndExtensions(Out, ReadBudget,
                                                 ResavedLink->Op, &*Returned);
      }
      if (Reads.onlyDeadCopiesAndExtensions(Out, ReadBudget, nullptr,
                                            InRecord ? &*Returned : nullptr))
        return true;
      if (const MedOp *Copy = Reads.singleReader(Out);
          Copy && !SameRegister(Out) && Copy->Opcode == NdOp::COPY &&
          Copy->NumInputs == 1 && SameRegister(Copy->Output) &&
          Reads.onlyDeadCopiesAndExtensions(Copy->Output, ReadBudget))
        return true;
      if (!Forwardable)
        return false;
      if (const auto At = EntryPosition(Read.Op); At && *At <= *SaveAt)
        return false;
      if (Positions.empty())
        for (size_t B = 0; B < Func.Blocks.size(); ++B)
          for (size_t I = 0; I < Func.Blocks[B].Ops.size(); ++I)
            Positions.emplace(&Func.Blocks[B].Ops[I], std::pair{B, I});
      if (!staysInside(Func, Reads, Positions, *Read.Op, ForwardBudget))
        return false;
      Uses.push_back(Read.Op);
      return true;
    });
    if (!OnlyRestored || (ResavedLink && !SuppliesLink))
      continue;
    Saves.push_back({&Save, Saved, Uses});
    if (ResavedLink)
      Saves.push_back({ResavedLink, Saved, {}});
  }
  if (Saves.empty())
    return;
  const auto Observers =
      calleeSaveObservers(Func, Architecture, Format, Entry, TRI, Loads, Stores,
                          Root, Seeds, Bodies, &Reads);
  if (!Observers)
    return;
  const auto InSave = [&](const ProvenSave &Save, int64_t At) {
    return Save.Access->Offset <= At &&
           At < Save.Access->Offset + Save.Saved.Size;
  };
  const auto InAnySave = [&](int64_t At) {
    return llvm::any_of(
        Saves, [&](const ProvenSave &Save) { return InSave(Save, At); });
  };
  // An unwinder that is handed the frame pointer reads the return address
  // beside the caller's frame pointer. RISC-V's points behind the two. The
  // addresses that lead it to \p Save, as the first and the one past them.
  const auto RecordOf = [&](const ProvenSave &Save) {
    const bool Behind = isRISCV(Architecture);
    const bool Link = TRI.isLinkRegister(Save.Saved.RegOff);
    int64_t Begin = Save.Access->Offset, End = Begin + Save.Saved.Size;
    if (!Link && !(Behind && TRI.isFramePointer(Save.Saved.RegOff)))
      return std::pair{Begin, Begin};
    for (const FrameAccess &Other : Stores) {
      const MedVar &Word = Other.Op->Inputs[1];
      if (Word.Kind != MedVar::Reg || !(Link ? TRI.isFramePointer(Word.RegOff)
                                             : TRI.isLinkRegister(Word.RegOff)))
        continue;
      if (Other.Offset + Other.Size == Save.Access->Offset)
        Begin = Other.Offset;
      else if (Other.Offset == Save.Access->Offset + Save.Saved.Size)
        End = Other.Offset + Other.Size;
    }
    return std::pair{Begin, Behind ? End + 1 : End};
  };
  for (const ProvenSave &Save : Saves) {
    // Without a run-time index the constants place the address exactly.
    // With one, the object may start at the base or at the base plus the
    // constants, as an index biased either way reaches: the address names a
    // save only when both of those are save slots.
    // The bodies decide only the saves a callee's operand points into: the
    // proof made of this body alone has settled every other one.
    if (Bodies && llvm::none_of(*Observers, [&](const FrameObserver &Observer) {
          return Observer.Reach && InSave(Save, Observer.Address);
        }))
      continue;
    const auto [RecordBegin, RecordEnd] = RecordOf(Save);
    const auto InRecord = [Begin = RecordBegin, End = RecordEnd](int64_t At) {
      return At >= Begin && At < End;
    };
    if (llvm::any_of(*Observers, [&](const FrameObserver &Observer) {
          // A callee whose body bounds its accesses reads those bytes alone,
          // and none where it has no access.
          if (Observer.Reach)
            return Observer.Reach->first < Observer.Reach->second &&
                   Save.Access->overlaps(
                       Observer.Address + Observer.Reach->first,
                       Observer.Address + Observer.Reach->second);
          if (!Observer.Indexed)
            return InSave(Save, Observer.Address) || InRecord(Observer.Address);
          return InAnySave(Observer.Base) && InAnySave(Observer.Address) &&
                 (InSave(Save, Observer.Base) ||
                  InSave(Save, Observer.Address));
        }))
      continue;
    if (PureSaves) {
      if (Save.Uses.empty())
        PureSaves->insert(Save.Access->Op);
      continue;
    }
    Save.Access->Op->PrologueSave = true;
    for (MedOp *Use : Save.Uses)
      BodyReads.push_back({Use, Save.Saved});
  }
}

/// An x64 entry that realigns the stack more strictly than the ABI requires
/// has one fixed layout for each possible incoming SP residue.
void markRealignedX64Saves(MedFunc &Func, Arch Architecture,
                           BinaryFormat Format, StackEntryKind Entry,
                           const ValueReads &Reads,
                           std::vector<CalleeSaveRead> &BodyReads,
                           const BinaryImage *Image) {
  if (Architecture != Arch::X64 || Entry != StackEntryKind::Call ||
      Func.SkippedSSA || Func.AnalystStackFrame || Func.Blocks.empty() ||
      Func.FrameSize <= 0)
    return;
  const auto &TRI = getTargetRegInfo(Architecture);
  const auto &First = Func.Blocks.front();
  const auto Mask = llvm::find_if(First.Ops, [&](const MedOp &Op) {
    return Op.Opcode == NdOp::INT_AND && Op.Output.Kind == MedVar::Reg &&
           Op.Output.RegOff == TRI.StackPointer;
  });
  if (Mask == First.Ops.end() || Mask->Dead || Mask->NumInputs != 2)
    return;
  const auto Roots = entryStackRealignmentRoots(Func, Architecture, Format);
  if (Roots.size() != 1 || keyOf(Roots.front()) != keyOf(Mask->Output))
    return;
  const unsigned K = Mask->Inputs[0].isConst() ? 0 : 1;
  const auto Base =
      entryStackOffset(Func, Mask->Inputs[1 - K], Architecture, Format, Entry);
  const uint64_t Alignment = -Mask->Inputs[K].ConstVal;
  const uint64_t Step =
      guaranteedEntryStackAlignment(Architecture, Format, Entry);
  if (!Base || *Base > 0 || *Base < -limits::ir::kSourceStackFrameMaxFrame ||
      !Step || Alignment <= Step || Alignment > uint64_t(Func.FrameSize) + 1)
    return;
  // Reuse the ordinary access and escape checks in each layout. Only the
  // intersection is transport. Never publish a conditional offset as an
  // absolute entry slot or use it to forward a body read.
  size_t Work = 0;
  for (const auto &Block : Func.Blocks)
    Work += Block.Ops.size() + Block.Phis.size();
  if (Work > limits::ir::kSourceEntrySpillWork / (Alignment / Step))
    return;
  const uint64_t Residue =
      syntheticEntryStackResidue(Architecture, Format, Entry);
  const uint64_t FirstPad = (uint64_t(*Base) + Residue) & (Step - 1);
  std::set<MedOp *> Common;
  for (uint64_t Pad = FirstPad; Pad < Alignment; Pad += Step) {
    const ProvenStackOffset Aligned{&*Mask, *Base - static_cast<int64_t>(Pad)};
    const llvm::ArrayRef<ProvenStackOffset> Seeds(&Aligned, 1);
    std::vector<FrameAccess> LocalLoads, LocalStores;
    frameAccessesOf(Func, Architecture, Format, Entry, LocalLoads, LocalStores,
                    nullptr, nullptr, Seeds);
    std::set<MedOp *> Candidates;
    markSavesInFrame(Func, Architecture, Format, Entry, LocalLoads, LocalStores,
                     Reads, BodyReads, Image, nullptr, Seeds, &Candidates);
    if (Pad == FirstPad)
      Common = std::move(Candidates);
    else
      std::erase_if(Common, [&](MedOp *Op) { return !Candidates.count(Op); });
    if (Common.empty())
      break;
  }
  for (MedOp *Save : Common)
    Save->PrologueSave = true;
}

void markCalleeSavePrologueSaves(
    MedFunc &Func, Arch Architecture, BinaryFormat Format, StackEntryKind Entry,
    std::vector<FrameAccess> &Loads, std::vector<FrameAccess> &Stores,
    const ValueReads &Reads, std::vector<CalleeSaveRead> &BodyReads,
    std::vector<FrameAccess> *NeutralAtomics = nullptr,
    const BinaryImage *Image = nullptr) {
  frameAccessesOf(Func, Architecture, Format, Entry, Loads, Stores,
                  NeutralAtomics);
  markSavesInFrame(Func, Architecture, Format, Entry, Loads, Stores, Reads,
                   BodyReads, Image);
  markRealignedX64Saves(Func, Architecture, Format, Entry, Reads, BodyReads,
                        Image);

  // GCC i386 may align ESP before pushing the nonvolatile registers.
  // Never assign the aligned frame a fictitious entry displacement, or
  // feed its offsets into return-address and argument-slot recovery.
  if (Architecture != Arch::X86 || Format != BinaryFormat::ELF ||
      Entry != StackEntryKind::Call || Func.Blocks.empty() || Func.SkippedSSA)
    return;
  const auto &TRI = getTargetRegInfo(Architecture);
  const auto &Ops = Func.Blocks.front().Ops;
  if (llvm::none_of(Ops, [&](const MedOp &Op) {
        return Op.Opcode == NdOp::INT_AND && Op.Output.Kind == MedVar::Reg &&
               Op.Output.RegOff == TRI.StackPointer;
      }))
    return;
  const auto Roots = entryStackRealignmentRoots(Func, Architecture, Format);
  if (Roots.size() != 1)
    return;
  const auto Root = llvm::find_if(
      Ops, [&](const MedOp &Op) { return Op.Output == Roots.front(); });
  if (Root == Ops.end())
    return;
  const auto Limit =
      entryStackOffset(Func, Root->Inputs[Root->Inputs[0].isConst() ? 1 : 0],
                       Architecture, Format, Entry);
  if (!Limit || *Limit > 0)
    return;
  // A negative displacement from the aligned SP lies strictly below
  // Limit. Reject a second route to those bytes via the original SP.
  const auto Below = [&](const FrameAccess &A) { return A.Offset < *Limit; };
  if (llvm::any_of(Loads, Below) || llvm::any_of(Stores, Below))
    return;
  const auto Observers = calleeSaveObservers(Func, Architecture, Format, Entry,
                                             TRI, Loads, Stores);
  if (!Observers || llvm::any_of(*Observers, [&](const FrameObserver &O) {
        return O.Address < *Limit;
      }))
    return;
  std::vector<FrameAccess> AlignedLoads, AlignedStores;
  frameAccessesOf(Func, Architecture, Format, Entry, AlignedLoads,
                  AlignedStores, nullptr, &*Root);
  markSavesInFrame(Func, Architecture, Format, Entry, AlignedLoads,
                   AlignedStores, Reads, BodyReads, Image, &*Root);
}

bool hasStackReturnAddress(const MedFunc &Func, Arch Architecture,
                           StackEntryKind Entry) {
  const auto &TRI = getTargetRegInfo(Architecture);
  // A continuation reached by JMP may have an incoming parameter home
  // where a CALL would have pushed its return PC.
  return TRI.CallPushesReturnAddress && Entry == StackEntryKind::Call &&
         TRI.PointerSize &&
         llvm::none_of(Func.MutableStackParamHomes,
                       [](const auto &Home) { return Home.second == 0; });
}

void markReturnAddressReads(unsigned PointerSize,
                            llvm::ArrayRef<FrameAccess> Loads,
                            llvm::ArrayRef<FrameAccess> Stores) {
  // A store into the slot replaces the return address, as a function that
  // returns somewhere else does.
  if (llvm::any_of(Stores, [&](const FrameAccess &Write) {
        return Write.overlaps(0, PointerSize);
      }))
    return;
  for (const FrameAccess &Read : Loads)
    if (Read.Offset == 0 && Read.Size == PointerSize)
      Read.Op->ReturnAddressRead = true;
}

/// The compiler owns the relocated CALL return slot. Only an unchanged
/// transaction with no value observers can use that different address and
/// contents; flags derived from the old bytes count as ordinary readers too.
void markNeutralReturnSlotTransactions(MedFunc &Func, Arch Architecture,
                                       StackEntryKind Entry,
                                       llvm::ArrayRef<FrameAccess> Atomics,
                                       const ValueReads &Reads) {
  if (Atomics.empty() ||
      (Architecture != Arch::X86 && Architecture != Arch::X64) ||
      Entry != StackEntryKind::Call || Func.SkippedSSA ||
      Func.AnalystStackFrame || Func.Blocks.empty() ||
      Func.Blocks.front().StartAddr != Func.Entry ||
      !Func.Blocks.front().Preds.empty() ||
      !Func.Blocks.front().ExceptionalPreds.empty())
    return;
  // A disconnected or exceptional entry has its own stack context. The
  // ordinary entry-SP proof cannot grant that context the caller's slot.
  if (llvm::any_of(Func.Blocks, [&](const MedBlock &Block) {
        return !Block.ExceptionalPreds.empty() ||
               (Block.Id != Func.Blocks.front().Id && Block.Preds.empty());
      }))
    return;
  const unsigned PointerSize = getTargetRegInfo(Architecture).PointerSize;
  for (const FrameAccess &Access : Atomics)
    if (Access.Offset >= 0 && Access.Offset < PointerSize &&
        Access.Size <= PointerSize - Access.Offset &&
        Reads.unread(Access.Op->Output))
      Access.Op->SourceReturnSlotOffset = uint16_t(Access.Offset);
}

/// A status-word transfer has no implicit access to the lifted frame: the x86
/// lifter already makes PUSHF's store and POPF's load explicit. Keep the
/// intrinsic and its architectural effects; this is not a purity contract.
bool isExplicitFlagsTransfer(const MedOp &Op, Arch Architecture) {
  if ((Architecture != Arch::X86 && Architecture != Arch::X64) ||
      Op.NumInputs == 0 || !Op.Inputs[0].isConst() || Op.Inputs[0].Size != 2 ||
      !Op.IntrinsicOutputs.empty())
    return false;
  const auto ValidWidth = [&](uint16_t Size) {
    return Size == 2 || Size == getTargetRegInfo(Architecture).PointerSize;
  };
  const auto Scalar = [](const MedVar &V) {
    return V.isConst() || V.Kind == MedVar::Temp || V.Kind == MedVar::Reg;
  };
  switch (static_cast<Intrinsic>(Op.Inputs[0].ConstVal)) {
  case Intrinsic::Pushf:
    return Op.NumInputs == 1 && !Op.Output.isConst() && Scalar(Op.Output) &&
           Op.Output.Id >= 0 && ValidWidth(Op.Output.Size);
  case Intrinsic::Popf:
    return Op.NumInputs == 2 && Op.Output.Size == 0 && Scalar(Op.Inputs[1]) &&
           ValidWidth(Op.Inputs[1].Size);
  default:
    return false;
  }
}

/// Scalar moves, address calculations and flag updates with no implicit
/// observer or trapping operation. Both scratch proofs use this boundary.
bool isSpillScalarStep(NdOp Opcode) {
  switch (Opcode) {
  case NdOp::NOP:
  case NdOp::COPY:
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_MULT:
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
  case NdOp::INT_LEFT:
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR:
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESS:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
  case NdOp::INT_NEGATE:
  case NdOp::INT_NEG2:
  case NdOp::INT_NOT:
  case NdOp::POPCOUNT:
  case NdOp::INT_CARRY:
  case NdOp::INT_SOVF:
  case NdOp::INT_SBOR:
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::BOOL_XOR:
  case NdOp::BOOL_NOT:
  case NdOp::CONCAT:
  case NdOp::SUBBYTES:
  case NdOp::SELECT:
    return true;
  default:
    return false;
  }
}

/// An exact mapped data object is separate from the invocation's source
/// frame. Read the complete span from one current owner; an equal scalar,
/// code address, fragment or truncated mapping supplies no separation fact.
bool isCompleteSourceImageAccess(const BinaryImage &Image, va_t Address,
                                 ConstantAddressProvenance Provenance,
                                 va_t Owner, uint16_t Bytes) {
  if (!Bytes || !isExactAddressProvenance(Provenance) ||
      isCodeAddressProvenance(Provenance))
    return false;
  if (Owner == InvalidVA)
    Owner = Image.layoutAddressOwner(Address);
  const auto End = Image.mappedObjectOwnerEnd(Address);
  return End && Address < *End && Bytes <= *End - Address &&
         Owner != InvalidVA && Image.layoutAddressOwner(Address) == Owner &&
         Image.layoutAddressOwner(Address + Bytes - 1) == Owner &&
         Image.hasObjectDataProvenance(Address) &&
         Image.hasObjectDataProvenance(Address + Bytes - 1) &&
         Image.readVA(Address, Bytes);
}

/// An absolute Win32 data operand can carry a full va_t. Check its entire
/// extent in the machine address space before testing image ownership.
bool isWin32ImageAccess(const BinaryImage &Image, const MedVar &Address,
                        uint16_t Bytes) {
  return Address.isConst() && Bytes &&
         (Address.Size == sizeof(uint32_t) || Address.Size == sizeof(va_t)) &&
         Address.ConstVal <= UINT32_MAX - uint64_t(Bytes - 1) &&
         isCompleteSourceImageAccess(Image, Address.ConstVal,
                                     Address.Provenance, Address.AddressOwnerVA,
                                     Bytes);
}

/// A Win32 leaf with no incoming words may have a frame of its own. Verify
/// every access, including a load whose result is unused. Merely finding an
/// empty recovered argument list does not rule out a stack read.
bool usesOnlyOwnFrameAndImage(const MedFunc &Leaf, const BinaryImage &Image,
                              size_t &Budget) {
  if (Leaf.Blocks.size() != 1 || Leaf.SkippedSSA || Leaf.AnalystStackFrame ||
      Leaf.EntryKind != StackEntryKind::Call || Leaf.IsVariadic ||
      !Leaf.Params.empty() || !Leaf.CallInfos.empty() ||
      Leaf.ExceptionMetadata || Leaf.FrameSize < 0 ||
      Leaf.SourceParametersBound)
    return false;
  const auto &B = Leaf.Blocks.front();
  if (B.StartAddr != Leaf.Entry || !B.Preds.empty() || !B.Succs.empty() ||
      !B.ExceptionalPreds.empty() || !B.ExceptionalSuccs.empty() ||
      !B.Phis.empty() || B.Ops.empty() || B.Ops.back().Opcode != NdOp::RETURN ||
      B.Ops.size() > Budget)
    return false;
  Budget -= B.Ops.size();
  std::vector<MedVar> Addresses;
  std::vector<uint16_t> Widths;
  for (const MedOp &Op : B.Ops) {
    if (Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return false;
    for (unsigned I = 0; I < Op.NumInputs; ++I)
      if (Op.Inputs[I].Kind == MedVar::Stack ||
          Op.Inputs[I].Kind == MedVar::Param)
        return false;
    if (isSpillScalarStep(Op.Opcode) || &Op == &B.Ops.back())
      continue;
    const bool Read = Op.Opcode == NdOp::LOAD;
    if ((!Read && Op.Opcode != NdOp::STORE) || Op.NumInputs != (Read ? 1 : 2))
      return false;
    const MedVar &Address = Op.Inputs[0];
    const auto Bytes = Read ? Op.Output.Size : Op.Inputs[1].Size;
    if (Address.isConst()) {
      if (!isWin32ImageAccess(Image, Address, Bytes))
        return false;
      continue;
    }
    if (!Bytes || Address.Size != Image.getPointerSize())
      return false;
    Addresses.push_back(Address);
    Widths.push_back(Bytes);
  }
  const auto Offsets = entryStackOffsets(Leaf, Addresses, Image.Arch,
                                         Image.abiFormat(), Leaf.EntryKind);
  for (size_t I = 0; I < Addresses.size(); ++I)
    if (!Offsets[I] || *Offsets[I] < -Leaf.FrameSize ||
        *Offsets[I] > -int64_t(Widths[I]))
      return false;
  return true;
}

/// A complete call either touches only its own frame and the image, or
/// also reads a bounded prefix of the outgoing argument area.
struct Win32StackIsolation {
  std::map<const MedOp *, int64_t> ArgumentEnds;
  std::set<const MedOp *> ImageAccesses;
};

struct Win32ImageChoice {
  MedVar Result;
  MedVar Fixed;
  MedVar FromCall;
};

bool win32ReturnWord(const MedVar &V) {
  return V.Kind == MedVar::Reg &&
         V.RegOff == getTargetRegInfo(Arch::X86).IntReturnReg &&
         V.Size == sizeof(uint32_t);
}

bool win32DirectCall(const MedCallInfo &Site, const MedOp &Op, int Words) {
  return Op.Opcode == NdOp::CALL && Op.NumInputs == 1 &&
         Op.Inputs[0].isConst() && !Op.IsTailCall && !Op.DoesNotReturn &&
         !Op.SourceCallHint && !Op.Dead && Op.CalleeStackArgs <= Words &&
         Op.CalleeRegisterArgs <= 0 && Op.CalleeVectorArgs <= 0 &&
         !Site.IndirectResultArgument && !Site.StackAddressSetup &&
         Op.CalleeVariadicFrom < 0 && !Site.IsIndirect &&
         !Site.SourceCallHint && Site.TargetAddr == Op.Inputs[0].ConstVal &&
         Site.Args.size() == size_t(Words);
}

/// A single stack word can select the result of an unconditional leaf
/// call or a fixed address. Check the actual accesses and both returned
/// objects before treating a later dereference as disjoint from the push.
std::optional<Win32ImageChoice> win32ReturnedImageChoice(
    const MedVar &Result, const MedFunc &F, const BinaryImage &Image,
    const std::map<va_t, const MedFunc *> &Callees, size_t &Budget) {
  constexpr uint16_t Word = sizeof(uint32_t);
  if (F.Blocks.size() != 1 || F.SkippedSSA || F.AnalystStackFrame ||
      F.EntryKind != StackEntryKind::Call || F.IsVariadic ||
      F.Params.size() != 1 || F.CallInfos.size() != 1 || F.ExceptionMetadata ||
      F.FrameSize || F.SourceParametersBound || F.SourceTypeHint ||
      !F.MutableStackParamHomes.empty() || F.CC != CallingConv::CDECL)
    return {};
  const auto &P = F.Params.front();
  if (P.Kind != MedVar::Param || P.Id || P.RegOff != kNoParamReg ||
      P.Size != Word)
    return {};
  const auto &B = F.Blocks.front();
  const auto &Site = F.CallInfos.front();
  if (B.StartAddr != F.Entry || !B.Preds.empty() || !B.Succs.empty() ||
      !B.ExceptionalPreds.empty() || !B.ExceptionalSuccs.empty() ||
      !B.Phis.empty() || B.Ops.size() < 3 || B.Ops.size() > Budget ||
      Site.BlockId != B.Id || Site.OpIdx < 0 ||
      size_t(Site.OpIdx) >= B.Ops.size() - 2)
    return {};
  Budget -= B.Ops.size();
  const auto &Call = B.Ops[Site.OpIdx];
  const auto &Select = B.Ops[B.Ops.size() - 2];
  const auto &Return = B.Ops.back();
  if (!win32DirectCall(Site, Call, 0) || !win32ReturnWord(Call.Output) ||
      Select.Opcode != NdOp::SELECT || Select.NumInputs != 3 || Select.Dead ||
      !win32ReturnWord(Select.Output) || Select.Output == Call.Output ||
      Return.Opcode != NdOp::RETURN || Return.NumInputs != 1 || Return.Dead ||
      !win32ReturnWord(Return.Inputs[0]) || Return.Inputs[0] != Select.Output)
    return {};
  const auto &TRI = getTargetRegInfo(Image.Arch);
  for (const auto &Op : B.Ops) {
    if (Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        (&Op != &Call && &Op != &Return && !isSpillScalarStep(Op.Opcode)))
      return {};
    if (Op.Output.Kind == MedVar::Reg && TRI.isStackPointer(Op.Output.RegOff) &&
        (Op.Opcode != NdOp::COPY || Op.NumInputs != 1 ||
         Op.Inputs[0] != Op.Output || Op.Output.Size != Word ||
         Op.Inputs[0].Size != Word || Op.Inputs[0].RegOff != Op.Output.RegOff))
      return {};
    for (unsigned I = 0; I < Op.NumInputs; ++I) {
      const auto &V = Op.Inputs[I];
      if (V.Kind == MedVar::Stack ||
          (V.Kind == MedVar::Param &&
           (V != P || V.Size != Word || V.RegOff != kNoParamReg)))
        return {};
    }
  }
  const unsigned FromCall = Select.Inputs[1] == Call.Output ? 1 : 2;
  const auto &Runtime = Select.Inputs[FromCall];
  const auto &Fixed = Select.Inputs[3 - FromCall];
  if (!win32ReturnWord(Runtime) || Runtime != Call.Output ||
      Fixed.Size != Word || !isWin32ImageAccess(Image, Fixed, Word))
    return {};
  const auto Found = Callees.find(Site.TargetAddr);
  if (Found == Callees.end() || !Found->second ||
      Found->second->Entry != Found->first ||
      !usesOnlyOwnFrameAndImage(*Found->second, Image, Budget))
    return {};
  const auto &Ret = Found->second->Blocks.front().Ops.back();
  if (Ret.NumInputs != 1 || Ret.Inputs[0].Size != Word ||
      !isWin32ImageAccess(Image, Ret.Inputs[0], Word))
    return {};
  return Win32ImageChoice{Result, Fixed, Ret.Inputs[0]};
}

/// Only a scalar update of the object just loaded. In particular a
/// store of a pointer into the caller's frame still stops the proof.
bool win32ImageUpdate(const BinaryImage &Image, llvm::ArrayRef<MedOp> Ops,
                      size_t I) {
  const MedOp &Store = Ops[I];
  if (I < 2 || Store.NumInputs != 2 || Store.Output.Size ||
      !isWin32ImageAccess(Image, Store.Inputs[0], Store.Inputs[1].Size))
    return false;
  const auto &Add = Ops[I - 1];
  const auto &Read = Ops[I - 2];
  return Read.Opcode == NdOp::LOAD && Read.NumInputs == 1 &&
         Read.Inputs[0] == Store.Inputs[0] &&
         Read.Output.Kind == MedVar::Temp && Add.Opcode == NdOp::INT_ADD &&
         Add.NumInputs == 2 && Add.Inputs[0] == Read.Output &&
         Add.Inputs[1].isConst() &&
         Add.Inputs[1].Provenance == ConstantAddressProvenance::Scalar &&
         Add.Output.Kind == MedVar::Temp && Add.Output == Store.Inputs[1] &&
         Add.Output.Size == Store.Inputs[1].Size &&
         Read.Output.Size == Add.Output.Size &&
         Add.Inputs[0].Size == Add.Output.Size &&
         Add.Inputs[1].Size == Add.Output.Size;
}

/// On Win32 a full address in EAX is widened before memory operations.
/// Only follow the current call result through its exact zero extension.
bool readsWin32ImageChoice(const BinaryImage &Image, llvm::ArrayRef<MedOp> Ops,
                           size_t I, const Win32ImageChoice &Choice) {
  const auto &Read = Ops[I];
  if (!I || Read.NumInputs != 1 || Read.Inputs[0].Kind != MedVar::Temp ||
      Read.Inputs[0].Size != sizeof(va_t))
    return false;
  const auto &Extend = Ops[I - 1];
  return Extend.Opcode == NdOp::INT_ZEXT && Extend.NumInputs == 1 &&
         Extend.Output == Read.Inputs[0] &&
         Extend.Output.Size == sizeof(va_t) && !Extend.Dead &&
         win32ReturnWord(Extend.Inputs[0]) &&
         Extend.Inputs[0] == Choice.Result &&
         isWin32ImageAccess(Image, Choice.Fixed, Read.Output.Size) &&
         isWin32ImageAccess(Image, Choice.FromCall, Read.Output.Size);
}

/// A push must be above the entire argument range that the callee can read.
/// Prove this before changing any of the caller's stack accesses.
Win32StackIsolation
win32StackIsolation(const MedFunc &Func, const BinaryImage &Image,
                    const std::map<va_t, const MedFunc *> &Callees) {
  constexpr uint16_t Word = sizeof(uint32_t);
  size_t Budget = limits::ir::kSourceEntrySpillWork;
  const auto Pointers = sourceCallStackPointers(Func, Image.Arch, Budget);
  if (Pointers.empty() || Func.CallInfos.size() > Budget)
    return {};
  Budget -= Func.CallInfos.size();
  std::map<std::pair<int, int>, const MedCallInfo *> Calls;
  for (const auto &Info : Func.CallInfos)
    if (!Calls.emplace(std::pair{Info.BlockId, Info.OpIdx}, &Info).second)
      return {};
  EntryStackOffsetProof Proof(Func, Image.Arch, Image.abiFormat(),
                              Func.EntryKind);
  Win32StackIsolation Isolation;
  for (const auto &Block : Func.Blocks) {
    if (Block.Ops.size() > Budget || !Block.ExceptionalPreds.empty() ||
        !Block.ExceptionalSuccs.empty())
      return {};
    Budget -= Block.Ops.size();
    // A promoted stack variable can observe the word without a LOAD.
    for (const auto &Phi : Block.Phis)
      for (const auto &[Pred, Arg] : Phi.Args)
        if (Arg.Kind == MedVar::Stack)
          return {};
    std::optional<Win32ImageChoice> Returned;
    for (auto [Index, Op] : llvm::enumerate(Block.Ops)) {
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (Op.Inputs[I].Kind == MedVar::Stack)
          return {};
      if (Op.Opcode == NdOp::STORE && win32ImageUpdate(Image, Block.Ops, Index))
        Isolation.ImageAccesses.insert(&Op);
      if (Op.Opcode == NdOp::LOAD && Returned &&
          readsWin32ImageChoice(Image, Block.Ops, Index, *Returned))
        Isolation.ImageAccesses.insert(&Op);
      if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
        continue;
      Returned.reset();
      const auto Site = Calls.find({Block.Id, int(Index)});
      if (Site == Calls.end())
        continue;
      const auto &Info = *Site->second;
      const auto Pointer = Pointers.find(&Op);
      const auto Callee = Callees.find(Info.TargetAddr);
      if (Pointer == Pointers.end() || Callee == Callees.end() ||
          !Callee->second || Callee->second->Entry != Callee->first)
        continue;
      const auto At = Proof.offset(Pointer->second);
      if (!At)
        continue;
      if (win32DirectCall(Info, Op, 0) &&
          usesOnlyOwnFrameAndImage(*Callee->second, Image, Budget)) {
        Isolation.ArgumentEnds.emplace(&Op, *At);
        continue;
      }
      if (*At > -int64_t(Word) || !win32DirectCall(Info, Op, 1) ||
          !win32ReturnWord(Op.Output) || !Info.StackArgumentsCounted ||
          Info.IntegerRegisterArgCount || Info.FloatingRegisterArgCount ||
          !Info.Args.front().isConst() || Info.Args.front().Size != Word ||
          Info.StackArgumentSlotBytes != Word ||
          Info.StackArgumentOffsets.size() != 1 ||
          Info.StackArgumentOffsets.front() != 0)
        continue;
      Returned = win32ReturnedImageChoice(Op.Output, *Callee->second, Image,
                                          Callees, Budget);
      if (Returned)
        Isolation.ArgumentEnds.emplace(&Op, *At + Word);
    }
  }
  return Isolation;
}

/// Saving a scalar into scratch storage does not read its value
/// when every path overwrites the bytes before observing them. Keep the proof
/// in source preparation so HighC and LLVMC discard the same transport.
/// Opaque memory accesses, exceptional edges and calls stop the proof.
/// The final Win32 pass can bound a direct callee's stack reads and
/// separate image objects. Require a full overwrite even then.
void markUnobservedStackSpills(
    MedFunc &Func, Arch Architecture, BinaryFormat Format,
    llvm::ArrayRef<FrameAccess> Loads, llvm::ArrayRef<FrameAccess> Stores,
    const ValueReads &Reads, const BinaryImage *Image,
    std::set<const MedOp *> *Overwritten, bool SettledReturns,
    const Win32StackIsolation *Isolation = nullptr) {
  if (Func.Blocks.empty() || Func.SkippedSSA || Func.AnalystStackFrame)
    return;
  const auto &TRI = getTargetRegInfo(Architecture);
  const auto Layout = TRI.integerArgumentLayout(Format);
  const auto Private = [&](int64_t At, uint16_t Bytes) {
    return isPrivateFrameAccess(Func, Layout, At, Bytes);
  };
  std::map<const MedOp *, const FrameAccess *> Accesses;
  for (const FrameAccess &Access : Loads)
    Accesses.emplace(Access.Op, &Access);
  for (const FrameAccess &Access : Stores)
    Accesses.emplace(Access.Op, &Access);
  // Folding an address calculation may leave one named COPY after the
  // earlier substitution phase. Preserve its exact width and provenance;
  // numeric equality or a truncated address is not an image-object proof.
  std::map<ValueKey, const MedVar *> ConstantAddresses;
  if (Image)
    for (const auto &Block : Func.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
            Op.Output.Size == TRI.PointerSize && Op.Inputs[0].isConst() &&
            Op.Inputs[0].Size == TRI.PointerSize)
          ConstantAddresses.emplace(keyOf(Op.Output), &Op.Inputs[0]);
  std::map<int, size_t> Blocks;
  std::set<va_t> BlockEntries;
  std::set<const MedOp *> ImageReads;
  std::map<const MedOp *, std::pair<size_t, size_t>> Positions;
  for (size_t B = 0; B < Func.Blocks.size(); ++B) {
    Blocks.emplace(Func.Blocks[B].Id, B);
    BlockEntries.insert(Func.Blocks[B].StartAddr);
    for (size_t I = 0; I < Func.Blocks[B].Ops.size(); ++I) {
      const MedOp &Op = Func.Blocks[B].Ops[I];
      Positions.emplace(&Op, std::pair{B, I});
      if (!Image || Op.Opcode != NdOp::LOAD || !Op.NumInputs || !Op.Output.Size)
        continue;
      if (Isolation && Op.Inputs[0].isConst()) {
        if (Op.NumInputs == 1 &&
            isWin32ImageAccess(*Image, Op.Inputs[0], Op.Output.Size))
          ImageReads.insert(&Op);
        continue;
      }
      if (Op.Inputs[0].Size != TRI.PointerSize)
        continue;
      const MedVar *Pointer = &Op.Inputs[0];
      if (!Pointer->isConst()) {
        const auto Found = ConstantAddresses.find(keyOf(*Pointer));
        if (Found == ConstantAddresses.end())
          continue;
        Pointer = Found->second;
      }
      if (isCompleteSourceImageAccess(*Image, Pointer->ConstVal,
                                      Pointer->Provenance,
                                      Pointer->AddressOwnerVA, Op.Output.Size))
        ImageReads.insert(&Op);
    }
  }
  size_t Budget = limits::ir::kSourceEntrySpillWork;
  auto UnusedRestore = [&](const MedOp &Load) {
    const MedOp *Definition = &Load;
    while (!Reads.unread(Definition->Output)) {
      // Only temporaries have no implicit physical observers. A dead COPY
      // must not hide an earlier register definition, even when its final
      // temporary has no SSA users. Pure temporary chains share this proof's
      // budget; their final register still needs the ordinary observer walk.
      if (Definition->Output.Kind != MedVar::Temp || !Budget)
        return false;
      --Budget;
      Definition = Reads.singleReader(Definition->Output);
      if (!Definition || Definition->Opcode != NdOp::COPY ||
          Definition->NumInputs != 1)
        return false;
    }
    const MedVar &Value = Definition->Output;
    if (Value.Kind == MedVar::Temp)
      return true;
    // Return and preserved registers have implicit exit observers. A call's
    // arguments may also be completed later: lack of an SSA reader alone
    // cannot prove a physical scratch register dead before that call. Only
    // the separately checked input-observation proof can cross it.
    if (Value.Kind != MedVar::Reg || !TRI.isGeneralReg(Value.RegOff) ||
        TRI.isReturnControlReg(Value.RegOff) ||
        sourceReturnReadsRegister(Func, TRI, Format, Value.RegOff,
                                  Value.Size) ||
        (!SettledReturns &&
         llvm::is_contained(TRI.IntReturnRegs, Value.RegOff)))
      return false;
    auto Overlaps = [&](const MedVar &Other) {
      return Other.Kind == MedVar::Reg && Other.Size &&
             (Other.RegOff >= Value.RegOff
                  ? Other.RegOff - Value.RegOff < Value.Size
                  : Value.RegOff - Other.RegOff < Other.Size);
    };
    auto [B, Position] = Positions.at(Definition);
    ++Position;
    std::set<size_t> Seen;
    while (Seen.insert(B).second) {
      const MedBlock &Block = Func.Blocks[B];
      if (!Block.ExceptionalSuccs.empty() ||
          (Position == 0 && !Block.Phis.empty()))
        return false;
      for (size_t I = Position; I < Block.Ops.size(); ++I) {
        if (!Budget)
          return false;
        --Budget;
        const MedOp &Op = Block.Ops[I];
        if (Op.MemoryOrdering != NdMemoryOrdering::None ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          return false;
        for (unsigned K = 0; K < Op.NumInputs; ++K)
          if (Overlaps(Op.Inputs[K]))
            return false;
        if (Op.Opcode == NdOp::RETURN)
          return true;
        if (Op.Opcode == NdOp::CALL) {
          const auto Proof = Func.CallUnreadRegisters.find(Op.CallSiteId);
          if (Proof == Func.CallUnreadRegisters.end() ||
              Architecture != Arch::X64 || !Op.CallSiteId || !Op.NumInputs ||
              !Op.Inputs[0].isConst() || Op.SourceCallHint ||
              Op.Addr != Proof->second.Instruction ||
              Op.OriginSeq != Proof->second.OriginSeq ||
              Op.Inputs[0].ConstVal != Proof->second.Target ||
              !callPreservesRegisterBytes(Architecture, Proof->second.Families,
                                          Value.RegOff, Value.Size))
            return false;
          if (Op.DoesNotReturn ||
              callClobbersRegister(Op, Value.RegOff, Value.Size, TRI, Format))
            return true;
        } else if (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) {
          if (!Op.NumInputs || !Op.Inputs[0].isConst() ||
              !BlockEntries.count(Op.Inputs[0].ConstVal))
            return false;
        } else if (!isSpillScalarStep(Op.Opcode) && Op.Opcode != NdOp::LOAD &&
                   Op.Opcode != NdOp::STORE &&
                   !(Op.Opcode == NdOp::INTRINSIC &&
                     isExplicitFlagsTransfer(Op, Architecture))) {
          return false;
        }
        if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == Value.RegOff &&
            Op.Output.Size >= Value.Size)
          return true;
      }
      // Follow only straight continuations; a join, branch, cycle or missing
      // block keeps the restore. All work shares the stack-spill budget.
      if (Block.Succs.size() != 1)
        return false;
      const auto Next = Blocks.find(Block.Succs.front());
      if (Next == Blocks.end())
        return false;
      B = Next->second;
      Position = 0;
    }
    return false;
  };
  // A PowerPC leaf can save the old r1 at the bottom of the frame with
  // stwu/stdu and restore r1 arithmetically. Its RETURN names the masked
  // link register, not the scalar result. Check both explicit operands and
  // implicit result carriers before crossing a nonconstant return. This
  // doesn't exempt the link word from the ordinary memory/edge proof.
  const auto PrivateBackChain = [&](const FrameAccess &Save) {
    const MedVar &Value = Save.Op->Inputs[1];
    if (!isPowerPC(Architecture) || Format != BinaryFormat::ELF ||
        Func.FrameSize <= 0 || Save.Offset != -Func.FrameSize ||
        (Func.ExceptionMetadata &&
         (Func.ExceptionMetadata->Personality != ExceptionPersonality::None ||
          Func.ExceptionMetadata->ParseStatus !=
              ExceptionParseStatus::Complete)) ||
        Value.Kind != MedVar::Reg || Value.RegOff != TRI.StackPointer ||
        Value.Size != TRI.PointerSize || !Func.Blocks.front().Preds.empty() ||
        !Func.Blocks.front().ExceptionalPreds.empty() ||
        !isEntryLiveInValue(Func, Value, TRI.StackPointer))
      return false;
    const auto [B, I] = Positions.at(Save.Op);
    const auto &Entry = Func.Blocks.front().Ops;
    if (B || I + 1 >= Entry.size())
      return false;
    // The walk below starts at the save. No earlier operation may have
    // published the address at which the back chain is about to be stored.
    for (size_t K = 0; K < I; ++K)
      if (!isSpillScalarStep(Entry[K].Opcode))
        return false;
    const MedOp &Update = Entry[I + 1];
    if (Update.Opcode != NdOp::COPY || Update.NumInputs != 1 ||
        Update.Output.Kind != MedVar::Reg ||
        Update.Output.RegOff != TRI.StackPointer ||
        Update.Output.Size != TRI.PointerSize ||
        Update.Inputs[0] != Save.Op->Inputs[0])
      return false;
    FrameAddressSet Derived;
    if (!collectFrameAddresses(Func, TRI, Accesses, Derived, Budget))
      return false;
    const auto Carries = [&](const MedVar &V) {
      return V.Kind == MedVar::Reg && !TRI.isStackPointer(V.RegOff) &&
             isFrameAddress(V, TRI, Derived);
    };
    for (const MedBlock &Block : Func.Blocks) {
      for (const auto &Phi : Block.Phis)
        if (Carries(Phi.Output))
          return false;
      for (const auto &Op : Block.Ops) {
        if (Carries(Op.Output))
          return false;
        if (Op.Opcode == NdOp::RETURN)
          for (unsigned K = 0; K < Op.NumInputs; ++K)
            if (isFrameAddress(Op.Inputs[K], TRI, Derived))
              return false;
      }
    }
    return true;
  };
  for (const FrameAccess &Save : Stores) {
    const MedVar &Value = Save.Op->Inputs[1];
    if (Save.Op->Dead || Save.Op->PrologueSave || Value.isConst() ||
        Value.Size > sizeof(uint64_t) || !Private(Save.Offset, Value.Size))
      continue;
    const bool BackChain = PrivateBackChain(Save);
    const auto [FirstBlock, FirstOp] = Positions.at(Save.Op);
    if (Isolation &&
        (FirstBlock || Value.Kind != MedVar::Reg ||
         !isStackPush(Func.Blocks.front(), Save, TRI) ||
         !isEntryLiveInValue(Func, Value, Value.RegOff) ||
         !isUnknownSourceInput(Func, TRI, Architecture, Format, Value) ||
         !TRI.isGeneralReg(Value.RegOff) ||
         TRI.isCallPreserved(Value.RegOff, Value.Size, Format)))
      continue;
    const uint64_t All = (uint64_t{1} << Value.Size) - 1;
    using State = std::tuple<size_t, size_t, uint64_t>;
    std::vector<State> Work{{FirstBlock, FirstOp + 1, All}};
    std::map<std::pair<size_t, size_t>, uint64_t> Seen;
    bool Safe = true, FullyOverwritten = true;
    while (Safe && !Work.empty()) {
      auto [B, Begin, Pending] = Work.back();
      Work.pop_back();
      auto &Visited = Seen[{B, Begin}];
      Pending &= ~Visited;
      if (!Pending)
        continue;
      Visited |= Pending;
      const MedBlock &Block = Func.Blocks[B];
      if (!Block.ExceptionalSuccs.empty()) {
        Safe = false;
        break;
      }
      bool Returned = false;
      for (size_t I = Begin; Pending && I < Block.Ops.size(); ++I) {
        if (!Budget) {
          Safe = false;
          break;
        }
        --Budget;
        const MedOp &Op = Block.Ops[I];
        if (Op.Dead) {
          // Source omission does not certify that an original memory access
          // or opaque effect could not retain these bits in physical state.
          FullyOverwritten &= isSpillScalarStep(Op.Opcode);
          continue;
        }
        if (Op.MemoryOrdering != NdMemoryOrdering::None ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default) {
          Safe = false;
          break;
        }
        if (Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::LOAD) {
          // These image objects are separate from the frame. Keep all
          // reads and updates. Unknown stores can still make a pointer
          // into the caller's frame visible elsewhere.
          if (ImageReads.count(&Op) ||
              (Isolation && Isolation->ImageAccesses.count(&Op)))
            continue;
          const auto At = Accesses.find(&Op);
          if (At == Accesses.end() ||
              !Private(At->second->Offset, At->second->Size)) {
            Safe = false;
            break;
          }
          uint64_t Overlap = 0;
          for (unsigned Byte = 0; Byte < Value.Size; ++Byte)
            if (At->second->overlaps(Save.Offset + Byte,
                                     Save.Offset + Byte + 1))
              Overlap |= uint64_t{1} << Byte;
          if (Op.Opcode == NdOp::LOAD && (Pending & Overlap)) {
            // A source-dead restore may still carry the original value out
            // in a physical register. It cannot certify input destruction.
            FullyOverwritten = false;
            if (!UnusedRestore(Op)) {
              Safe = false;
              break;
            }
          }
          if (Op.Opcode == NdOp::STORE && !Op.PrologueSave)
            Pending &= ~Overlap;
        } else if (Isolation && Op.Opcode == NdOp::CALL) {
          const auto Stack = Isolation->ArgumentEnds.find(&Op);
          if (Stack == Isolation->ArgumentEnds.end() ||
              Stack->second > Save.Offset) {
            Safe = false;
            break;
          }
        } else if (Op.Opcode == NdOp::INTRINSIC &&
                   isExplicitFlagsTransfer(Op, Architecture)) {
          continue;
        } else if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
                   Op.Opcode == NdOp::INTRINSIC ||
                   Op.Opcode == NdOp::INDIR_BR ||
                   Op.Opcode == NdOp::ATOMIC_XCHG ||
                   Op.Opcode == NdOp::ATOMIC_ADD ||
                   Op.Opcode == NdOp::ATOMIC_CMPXCHG) {
          Safe = false;
          break;
        } else if (Op.Opcode == NdOp::RETURN) {
          // An unresolved result may return a frame pointer, including a PHI
          // of different offsets. Outside a proven private back chain only
          // a scalar constant or void return rules out such an escape.
          for (unsigned K = 0; K < Op.NumInputs; ++K)
            Safe &= BackChain || Op.Inputs[K].isConst();
          FullyOverwritten = false;
          Returned = true;
          break;
        } else if (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) {
          if (!Op.NumInputs || !Op.Inputs[0].isConst() ||
              !BlockEntries.count(Op.Inputs[0].ConstVal)) {
            Safe = false;
            break;
          }
        } else if (!isSpillScalarStep(Op.Opcode)) {
          Safe = false;
          break;
        }
      }
      if (!Safe || !Pending || Returned)
        continue;
      if (Block.Succs.empty()) {
        Safe = false;
        break;
      }
      for (int Successor : Block.Succs) {
        const auto Next = Blocks.find(Successor);
        if (Next == Blocks.end()) {
          Safe = false;
          break;
        }
        Work.emplace_back(Next->second, 0, Pending);
      }
    }
    if (Safe && (!Isolation || FullyOverwritten)) {
      Save.Op->PrologueSave = true;
      if (Overwritten && FullyOverwritten)
        Overwritten->insert(Save.Op);
    }
    if (!Budget)
      return;
  }
}

/// An absorbed read-modify-write may leave no MedIR LOAD. Original instruction
/// temporaries may only flow through copies and a shared scalar annihilator;
/// flags, register writes and memory uses of the old value remain observations.
bool hasUnobservedInstructionLoad(llvm::ArrayRef<LowOp> Ops, size_t Index,
                                  const std::set<const LowOp *> &Absorbed,
                                  size_t &Budget) {
  const auto &Load = Ops[Index];
  if (!Load.Output.isTemp() || !Load.Output.Size ||
      Load.Output.Offset > UINT64_MAX - Load.Output.Size)
    return false;
  std::map<uint64_t, uint16_t> Tainted{{Load.Output.Offset, Load.Output.Size}};
  for (size_t I = Index + 1; I < Ops.size() && Ops[I].Addr == Load.Addr; ++I) {
    const auto &Op = Ops[I];
    const size_t Cost = 1 + Tainted.size() * (Op.NumInputs + 1);
    if (Cost > Budget)
      return false;
    Budget -= Cost;
    if (Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        (Op.Opcode != NdOp::LOAD && Op.Opcode != NdOp::STORE &&
         !isSpillScalarStep(Op.Opcode)))
      return false;
    bool Read = false;
    for (unsigned K = 0; K < Op.NumInputs; ++K) {
      const auto &Input = Op.Inputs[K];
      if (Input.isTemp() && Input.Size)
        for (const auto &[At, Bytes] : Tainted)
          Read |= Input.Offset >= At ? Input.Offset - At < Bytes
                                     : At - Input.Offset < Input.Size;
    }
    if (Read &&
        (lowAbsorbingConstant(Op) || isLowSelfXor(Op) || Absorbed.count(&Op)))
      Read = false;
    if (Read && (Op.Opcode != NdOp::COPY || Op.NumInputs != 1 ||
                 !Op.Output.isTemp() || Op.Output.Size != Op.Inputs[0].Size))
      return false;
    if (Op.Output.isTemp() && Op.Output.Size) {
      const uint64_t Begin = Op.Output.Offset;
      if (Begin > UINT64_MAX - Op.Output.Size)
        return false;
      const uint64_t End = Begin + Op.Output.Size;
      // A partial overwrite removes just those bytes. Reads of a subrange
      // may start inside an older temporary instead of at its original key.
      for (auto At = Tainted.begin(); At != Tainted.end();) {
        const auto [First, Bytes] = *At;
        const uint64_t Last = First + Bytes;
        if (First >= End || Last <= Begin) {
          ++At;
          continue;
        }
        At = Tainted.erase(At);
        if (First < Begin)
          Tainted.emplace(First, static_cast<uint16_t>(Begin - First));
        if (Last > End)
          Tainted.emplace(End, static_cast<uint16_t>(Last - End));
      }
      if (Read)
        Tainted[Begin] = Op.Output.Size;
    }
    if (Tainted.empty())
      return true;
  }
  // Remaining values are instruction-local temporaries, never physical state.
  return true;
}

/// A standalone, unaligned x64 GS handler reads its cookie above the current
/// establisher SP; it does not read the interrupted volatile register bank.
/// With no frame register, a suspended ordinary call supplies that SP. Keep
/// the cookie beyond the callee's home area and private frame, so a descendant
/// may discard its own temporary input spill without hiding a parent observer.
/// This admits only register proofs that never discard a spill in this frame.
bool hasSeparatedGSInputObserver(const MedFunc &Func, size_t &Budget) {
  if (!Func.ExceptionMetadata)
    return false;
  const auto &EH = *Func.ExceptionMetadata;
  if (EH.ParseStatus != ExceptionParseStatus::Complete ||
      EH.Personality != ExceptionPersonality::GSHandlerCheck ||
      !EH.PersonalityVA || !EH.HandlerDataVA || !EH.GSCookie ||
      EH.Kind != RuntimeFunctionKind::Primary ||
      EH.CodeRange.Begin != Func.Entry || !EH.CodeRange.isValid() ||
      EH.PrimaryFunctionIndex || EH.ChainedPrimaryRange ||
      EH.ChainedUnwindInfoRVA || EH.FrameRegister || EH.FrameOffset ||
      EH.UnwindFlags != 3 ||
      !((EH.Encoding == ExceptionEncoding::X64UnwindV1 &&
         EH.UnwindVersion == 1) ||
        (EH.Encoding == ExceptionEncoding::X64UnwindV2 &&
         EH.UnwindVersion == 2)) ||
      EH.SEH || EH.Cxx || EH.Dwarf || EH.Itanium || EH.ARMEHABI || EH.Compact ||
      EH.Registration || EH.Delphi || EH.DelphiScopes || EH.Go || EH.Rust ||
      EH.ObjC)
    return false;
  if (EH.DecodeProvenance && (EH.DecodeProvenance->Structural.ParseStatus !=
                                  ExceptionParseStatus::Complete ||
                              EH.DecodeProvenance->Language.ParseStatus !=
                                  ExceptionParseStatus::Complete))
    return false;
  if (EH.UnwindOperations.size() > Budget) {
    Budget = 0;
    return false;
  }
  Budget -= EH.UnwindOperations.size();
  for (const auto &Op : EH.UnwindOperations)
    switch (Op.Kind) {
    case UnwindOperationKind::PushNonVolatile:
    case UnwindOperationKind::AllocateLarge:
    case UnwindOperationKind::AllocateSmall:
    case UnwindOperationKind::SaveNonVolatile:
    case UnwindOperationKind::SaveNonVolatileFar:
    case UnwindOperationKind::SaveXMM128:
    case UnwindOperationKind::SaveXMM128Far:
    case UnwindOperationKind::Epilog:
      break;
    default:
      return false;
    }
  const auto &Cookie = *EH.GSCookie;
  const auto Layout =
      getTargetRegInfo(Arch::X64).integerArgumentLayout(BinaryFormat::COFF);
  return Cookie.ParseStatus == ExceptionParseStatus::Complete &&
         !Cookie.HasExceptionHandler && !Cookie.HasUnwindHandler &&
         !Cookie.HasAlignment && !Cookie.AlignmentBaseOffset &&
         !Cookie.Alignment && Cookie.CookieOffset >= Layout.CallStackBase &&
         uint32_t(Cookie.CookieOffset) % Layout.SlotBytes == 0 &&
         Cookie.Payload.size() == sizeof(uint32_t) &&
         readLE<uint32_t>(Cookie.Payload.data()) ==
             uint32_t(Cookie.CookieOffset);
}

bool hasSourceRegisterInputBody(const MedFunc &Func,
                                bool HasSeparatedGSObserver = false) {
  return !(
      Func.CC != CallingConv::Win64 || Func.SourceTypeHint ||
      Func.SourceParametersBound || Func.IsVariadic || Func.SkippedSSA ||
      Func.AnalystStackFrame || Func.Blocks.empty() ||
      !Func.Blocks.front().Preds.empty() ||
      Func.EntryKind != StackEntryKind::Call ||
      !Func.IntegerArgumentRegisters.empty() ||
      (Func.ExceptionMetadata &&
       (Func.ExceptionMetadata->Personality != ExceptionPersonality::None ||
        Func.ExceptionMetadata->ParseStatus !=
            ExceptionParseStatus::Complete) &&
       !HasSeparatedGSObserver) ||
      llvm::any_of(Func.ModuleAnalysisRoots,
                   [&](va_t Root) { return Root != Func.Entry; }));
}

/// An exact declared call operand observes every loaded value byte. A source
/// frame has no initial contents below its entry SP. Prove absence
/// of a write, rather than mistaking absence of a known producer for that
/// proof. Unioning writes from every predecessor is deliberately conservative:
/// one path writing a byte prevents this proof from calling it unwritten.
void replaceUnwrittenCallFrameReads(MedFunc &Func, Arch Architecture,
                                    llvm::ArrayRef<FrameAccess> Loads,
                                    llvm::ArrayRef<FrameAccess> Stores) {
  if (Func.Blocks.empty() || Func.FrameSize <= 0 || Func.SkippedSSA ||
      Func.AnalystStackFrame)
    return;
  size_t Remaining = limits::ir::kUnwrittenSourceFrameReadWork;
  std::set<std::pair<ValueKey, uint16_t>> Required;
  for (const auto &Block : Func.Blocks) {
    if (Remaining < Block.Ops.size())
      return;
    Remaining -= Block.Ops.size();
    for (const auto &Op : Block.Ops) {
      if (!hasBoundIntegerCallArguments(Op))
        continue;
      if (Remaining < Op.NumInputs)
        return;
      Remaining -= Op.NumInputs;
      for (size_t I = 0; I < Op.IntegerCallSignature->Parameters.size(); ++I) {
        const auto &Parameter = Op.IntegerCallSignature->Parameters[I];
        const auto &Value = Op.Inputs[I + 1];
        if (Parameter.Kind == SourceABICarrierKind::Stack && !Value.isConst() &&
            Value.Id >= 0 && Value.Size == Parameter.Bytes)
          Required.emplace(keyOf(Value), Value.Size);
      }
    }
  }
  // General loads may have only their initialized bits observed later. Their
  // partial-byte source model is separate from a full declared argument read.
  if (Required.empty() || Remaining < Stores.size())
    return;
  Remaining -= Stores.size();
  std::map<int, const MedBlock *> Blocks;
  std::map<const MedOp *, std::pair<int, size_t>> Positions;
  std::map<const MedOp *, const FrameAccess *> Writes;
  std::set<std::pair<int, int>> IncomingEdges, OutgoingEdges;
  for (const auto &Write : Stores)
    Writes.emplace(Write.Op, &Write);
  for (const auto &Block : Func.Blocks) {
    if (Remaining <
            1 + Block.Ops.size() + Block.Preds.size() + Block.Succs.size() ||
        !Blocks.emplace(Block.Id, &Block).second)
      return;
    Remaining -= 1 + Block.Ops.size() + Block.Preds.size() + Block.Succs.size();
    for (size_t I = 0; I < Block.Ops.size(); ++I)
      Positions.emplace(&Block.Ops[I], std::pair{Block.Id, I});
    for (int Pred : Block.Preds)
      IncomingEdges.emplace(Pred, Block.Id);
    for (int Succ : Block.Succs)
      OutgoingEdges.emplace(Block.Id, Succ);
  }
  // Exceptional or incomplete graph roots cannot inherit the ordinary frame.
  if (IncomingEdges != OutgoingEdges)
    return;
  for (const auto &[From, To] : IncomingEdges)
    if (!Blocks.count(From) || !Blocks.count(To))
      return;
  for (const auto &Block : Func.Blocks)
    if (!Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty())
      return;
  for (const auto &Read : Loads) {
    if (!Required.count({keyOf(Read.Op->Output), Read.Size}) || Read.Op->Dead ||
        Read.Op->ReturnAddressRead || !Read.Size ||
        Read.Offset < -Func.FrameSize || Read.Offset > -int64_t(Read.Size))
      continue;
    if (Remaining < Read.Size)
      return;
    Remaining -= Read.Size;
    std::vector<bool> Written(Read.Size);
    const auto Position = Positions.at(Read.Op);
    std::vector<std::pair<int, size_t>> Pending{Position};
    std::set<int> Visited;
    bool Complete = true, ReachedEntry = false;
    while (Complete && !Pending.empty()) {
      const auto [Id, End] = Pending.back();
      Pending.pop_back();
      if (!Remaining)
        return;
      --Remaining;
      const auto &Block = *Blocks.at(Id);
      if (!Visited.insert(Id).second) {
        // A backedge to the query also executes its suffix before another
        // observation. Do not publish a first-iteration-only conclusion.
        if (Id == Position.first)
          Complete = false;
        continue;
      }
      ReachedEntry |= Id == Func.Blocks.front().Id;
      if (Block.Preds.empty() && Id != Func.Blocks.front().Id) {
        Complete = false;
        break;
      }
      if (Remaining < End + Block.Preds.size())
        return;
      Remaining -= End + Block.Preds.size();
      for (size_t I = 0; I < End; ++I) {
        const auto &Op = Block.Ops[I];
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
            Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::ATOMIC_XCHG ||
            Op.Opcode == NdOp::ATOMIC_ADD ||
            Op.Opcode == NdOp::ATOMIC_CMPXCHG) {
          Complete = false;
          break;
        }
        if (Op.Opcode != NdOp::STORE)
          continue;
        const auto Write = Writes.find(&Op);
        if (Write == Writes.end()) {
          Complete = false; // An unresolved address might alias this frame.
          break;
        }
        if (Remaining < Read.Size)
          return;
        Remaining -= Read.Size;
        for (size_t Byte = 0; Byte < Read.Size; ++Byte)
          Written[Byte] = Written[Byte] || Write->second->overlaps(
                                               Read.Offset + int64_t(Byte),
                                               Read.Offset + int64_t(Byte) + 1);
      }
      for (int Pred : Block.Preds)
        Pending.emplace_back(Pred, Blocks.at(Pred)->Ops.size());
    }
    if (Complete && ReachedEntry && llvm::is_contained(Written, false)) {
      // Keep the same definition and operation position: call records name
      // both. Native lifting never invokes this source-only preparation.
      Read.Op->Opcode = NdOp::COPY;
      Read.Op->NumInputs = 1;
      Read.Op->Inputs[0] = MedVar::makeUnspecified(Read.Size, Architecture);
    }
  }
}

/// The bytes of \p Store that lie in [\p Begin, \p End), one bit each. The
/// store writes at most 64 bytes.
uint64_t coveredBytes(const FrameAccess &Store, int64_t Begin, int64_t End) {
  uint64_t Mask = 0;
  for (int64_t Byte = std::max(Begin, Store.Offset);
       Byte < std::min(End, Store.Offset + int64_t(Store.Size)); ++Byte)
    Mask |= uint64_t{1} << (Byte - Store.Offset);
  return Mask;
}

/// The function's frame accesses and calls, as the walk from an undefined
/// scratch store meets them.
struct ScratchSlotFlow {
  const MedFunc &Func;
  const ValueReads Reads;
  OpPositions Positions;
  FrameAccessMap Accesses;
  std::map<int, size_t> BlockIndex;
  std::map<std::pair<int, int>, const MedCallInfo *> Calls;
  /// The entry offsets of the frame addresses calls receive.
  std::map<ValueKey, int64_t> Addresses;
  /// For Itanium ranges, where control can leave before an operation
  /// finishes. Leave unproved blocks to the block-entry rule.
  std::map<size_t, std::vector<size_t>> Raising;

  ScratchSlotFlow(const MedFunc &Func, Arch Architecture, BinaryFormat Format,
                  llvm::ArrayRef<FrameAccess> Loads,
                  llvm::ArrayRef<FrameAccess> Stores)
      : Func(Func), Reads(Func) {
    for (const FrameAccess &Load : Loads)
      Accesses.emplace(Load.Op, &Load);
    for (const FrameAccess &Store : Stores)
      Accesses.emplace(Store.Op, &Store);
    for (const MedCallInfo &Call : Func.CallInfos)
      Calls.emplace(std::pair{Call.BlockId, Call.OpIdx}, &Call);
    // The call operands that may be frame addresses, all by one proof.
    std::vector<MedVar> Values;
    const auto Layout =
        getTargetRegInfo(Architecture).integerArgumentLayout(Format);
    const auto MayRaise = [&](const MedOp &Op) {
      if (Op.Dead || !opcodeMayRaise(Op.Opcode))
        return false;
      const auto At = Accesses.find(&Op);
      return At == Accesses.end() ||
             Op.MemoryOrdering != NdMemoryOrdering::None ||
             Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
             !isPrivateFrameAccess(Func, Layout, At->second->Offset,
                                   At->second->Size);
    };
    for (size_t B = 0; B < Func.Blocks.size(); ++B) {
      const MedBlock &Block = Func.Blocks[B];
      BlockIndex.emplace(Block.Id, B);
      const bool Itanium =
          Func.ExceptionMetadata && Func.ExceptionMetadata->Itanium &&
          Func.ExceptionMetadata->Itanium->IsCallSiteAddressForm &&
          !Block.ExceptionalSuccs.empty() &&
          llvm::all_of(Block.ExceptionalSuccs, [](const ExceptionalEdge &E) {
            return E.Kind == ExceptionalEdgeKind::ItaniumCleanupPad ||
                   E.Kind == ExceptionalEdgeKind::ItaniumCatchPad ||
                   E.Kind == ExceptionalEdgeKind::ItaniumSpecPad;
          });
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        const MedOp &Op = Block.Ops[I];
        Positions.emplace(&Op, std::pair{B, I});
        if (Itanium && MayRaise(Op))
          Raising[B].push_back(I);
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
          for (unsigned K = 0; K < Op.NumInputs; ++K)
            if (!Op.Inputs[K].isConst())
              Values.push_back(Op.Inputs[K]);
      }
    }
    for (const MedCallInfo &Call : Func.CallInfos)
      for (const MedVar &Arg : Call.Args)
        if (!Arg.isConst())
          Values.push_back(Arg);
    const std::vector<std::optional<int64_t>> Found =
        entryStackOffsets(Func, Values, Architecture, Format, Func.EntryKind);
    for (size_t I = 0; I < Values.size(); ++I)
      if (Found[I])
        Addresses.emplace(keyOf(Values[I]), *Found[I]);
  }

  /// Whether the call at \p Index of \p Block receives an address of a byte
  /// \p Store writes.
  bool passesSlot(const MedBlock &Block, size_t Index,
                  const FrameAccess &Store) const {
    const auto InSlot = [&](const MedVar &V) {
      const auto It = Addresses.find(keyOf(V));
      return !V.isConst() && It != Addresses.end() &&
             Store.overlaps(It->second, It->second + 1);
    };
    const MedOp &Op = Block.Ops[Index];
    for (unsigned K = 0; K < Op.NumInputs; ++K)
      if (InSlot(Op.Inputs[K]))
        return true;
    const auto Call = Calls.find({Block.Id, static_cast<int>(Index)});
    return Call != Calls.end() && llvm::any_of(Call->second->Args, InSlot);
  }
};

/// Whether the body may read back a byte \p Store leaves in its slot. Every
/// path from the store is followed, the edges an exception takes out of a
/// block among them, until emitted stores of the body have filled the slot.
/// Where \p CallsFill, a call that receives an address in the slot ends the
/// path too: what such a routine leaves unwritten the program never defined,
/// as in a local it fills (`int x; get(&x); return x;`). A load whose value
/// nothing reads, such as the pop that frees an alignment push, reads nothing
/// back. A dispatch to unknown targets counts as a read, as does a path past
/// \p Budget. \p Discards, where given, says instead which loads read nothing.
bool readsBackStoredBytes(
    const ScratchSlotFlow &Flow, const FrameAccess &Store, bool CallsFill,
    size_t &Budget,
    llvm::function_ref<bool(const MedOp &)> Discards = nullptr) {
  using State = std::tuple<size_t, size_t, uint64_t>;
  const auto [StoreBlock, StoreIndex] = Flow.Positions.at(Store.Op);
  std::vector<State> Work{
      {StoreBlock, StoreIndex + 1,
       coveredBytes(Store, Store.Offset, Store.Offset + Store.Size)}};
  std::map<std::pair<size_t, size_t>, uint64_t> Seen;
  const auto Follow = [&](int Id, uint64_t Bytes) {
    const auto Next = Flow.BlockIndex.find(Id);
    if (Next == Flow.BlockIndex.end())
      return false;
    Work.emplace_back(Next->second, 0, Bytes);
    return true;
  };
  while (!Work.empty()) {
    auto [B, First, Pending] = Work.back();
    Work.pop_back();
    uint64_t &Visited = Seen[{B, First}];
    Pending &= ~Visited;
    if (!Pending)
      continue;
    Visited |= Pending;
    const MedBlock &Block = Flow.Func.Blocks[B];
    const auto Raise = [&](uint64_t Bytes) {
      return llvm::all_of(Block.ExceptionalSuccs,
                          [&](const ExceptionalEdge &Edge) {
                            return Follow(Edge.BlockId, Bytes);
                          });
    };
    // A fault and a call may share one LSDA row. Follow every pad at
    // the first possible exception after the store. Pending only shrinks,
    // so a later exception in this block cannot expose any further bytes.
    size_t FirstRaise = Block.Ops.size();
    if (const auto It = Flow.Raising.find(B); It != Flow.Raising.end()) {
      const auto At = llvm::lower_bound(It->second, First);
      if (At != It->second.end())
        FirstRaise = *At;
    } else if (!Raise(Pending)) {
      return true;
    }
    bool Ended = false;
    for (size_t I = First; Pending && !Ended && I < Block.Ops.size(); ++I) {
      if (!Budget)
        return true;
      --Budget;
      const MedOp &Op = Block.Ops[I];
      if (Op.Dead)
        continue;
      if (I == FirstRaise && !Raise(Pending))
        return true;
      switch (Op.Opcode) {
      case NdOp::LOAD:
      case NdOp::STORE: {
        const auto At = Flow.Accesses.find(&Op);
        if (At == Flow.Accesses.end())
          break;
        const uint64_t Bytes =
            coveredBytes(Store, At->second->Offset,
                         At->second->Offset + int64_t(At->second->Size));
        if (Op.Opcode == NdOp::STORE)
          // A store C leaves out fills nothing there.
          Pending &= Op.PrologueSave ? Pending : ~Bytes;
        else if ((Pending & Bytes) &&
                 !(Discards ? Discards(Op) : Flow.Reads.unread(Op.Output)))
          return true;
        break;
      }
      case NdOp::CALL:
      case NdOp::INDIR_CALL:
        Ended = Op.IsTailCall || Op.DoesNotReturn ||
                (CallsFill && Flow.passesSlot(Block, I, Store));
        break;
      case NdOp::RETURN:
        Ended = true;
        break;
      case NdOp::INDIR_BR:
        if (Block.Succs.empty())
          return true;
        break;
      default:
        break;
      }
    }
    if (!Pending || Ended)
      continue;
    // A block without a successor ends the function: no return follows a
    // trap or a jump that leaves it.
    for (const int Successor : Block.Succs)
      if (!Follow(Successor, Pending))
        return true;
  }
  return false;
}

/// Whether \p V is a value a source view cannot supply: unknown machine state,
/// which both C routes fail to read. A parameter, the stack pointer, the
/// return address, the platform register and the x87 control word each have
/// a source spelling; any other register or flag the function receives, an
/// unspecified value and a call's clobber do not.
bool isUnknownSourceInput(const MedFunc &Func, const TargetRegInfo &TRI,
                          Arch Architecture, BinaryFormat Format,
                          const MedVar &V) {
  if (V.Kind == MedVar::Unspecified)
    return true;
  if (V.SSAVer != 0 || V.RenameTag >= 0 || !V.Size)
    return false;
  if (V.Kind == MedVar::Flag)
    return true;
  if (V.Kind != MedVar::Reg || TRI.isStackPointer(V.RegOff) ||
      (TRI.isLinkRegister(V.RegOff) && V.Size == TRI.addressRegisterBytes()) ||
      TRI.isPlatformRegister(V.RegOff, Format) ||
      isX87ControlWord(Architecture, V))
    return false;
  return llvm::none_of(Func.Params, [&](const MedVar &Param) {
    return Param.RegOff != kNoParamReg && Param.RegOff < V.RegOff + V.Size &&
           V.RegOff < Param.RegOff + Param.Size;
  });
}

/// Require the actual full-width incoming parameter, not just an absence
/// of SP taint. A pointer reloaded from memory needs a separate proof
/// that its entire stored value still comes from such an input.
/// This source-only distinction must never certify physical input
/// destruction.
bool readsInputObject(
    const MedFunc &Func, const TargetRegInfo &TRI,
    const FrameAddressSet &Derived,
    const std::map<ValueKey, const MedOp *> &Definitions, MedVar Address,
    size_t &Budget,
    const llvm::DenseSet<ValueKey, ValueKeyInfo> *InputReloads = nullptr) {
  while (Budget && !Address.isConst() && Address.Id >= 0 &&
         !isFrameAddress(Address, TRI, Derived)) {
    --Budget;
    if (Address.Size == TRI.PointerSize && InputReloads &&
        InputReloads->contains(keyOf(Address)))
      return true;
    if (Address.Size == TRI.PointerSize && Address.SSAVer == 0 &&
        (Address.Kind == MedVar::Param || Address.Kind == MedVar::Reg)) {
      for (const auto &Param : Func.Params) {
        if (!Budget)
          return false;
        --Budget;
        if (Param.Id != Address.Id || Param.RegOff != Address.RegOff ||
            Param.Size != Address.Size)
          continue;
        if (Address.Kind == MedVar::Param && Address == Param &&
            Param.RegOff == kNoParamReg)
          return true;
        if (Address.Kind == MedVar::Reg && Param.RegOff != kNoParamReg &&
            isEntryLiveInValue(Func, Address, Param.RegOff))
          return true;
      }
    }
    const auto It = Definitions.find(keyOf(Address));
    if (It == Definitions.end())
      return false;
    const MedOp &Def = *It->second;
    if (Def.Dead || Def.Output.Size != Address.Size || !Def.NumInputs ||
        Def.Inputs[0].Size != TRI.PointerSize || Def.Inputs[0] == Address)
      return false;
    if (Def.Opcode == NdOp::INT_ZEXT && Def.NumInputs == 1 &&
        Address.Size > TRI.PointerSize) {
      Address = Def.Inputs[0];
      continue;
    }
    if (Address.Size != TRI.PointerSize ||
        !((Def.Opcode == NdOp::COPY && Def.NumInputs == 1) ||
          ((Def.Opcode == NdOp::INT_ADD || Def.Opcode == NdOp::INT_SUB) &&
           Def.NumInputs == 2 && Def.Inputs[1].isConst() &&
           Def.Inputs[1].Size == TRI.PointerSize)))
      return false;
    Address = Def.Inputs[0];
  }
  return false;
}

/// A complete proof that a store of unknown machine state into the private
/// frame is never observed. Both C routes fail at such a store although the
/// original only spills don't-care bits: an ARM32 VLD1 lane load keeps the
/// rest of a scratch D register, whose incoming value no caller defines, and
/// the compiler spills and reloads the whole register without using that
/// half. Every path from the store must overwrite or return before any
/// operation could read the bytes, and every load of them must produce a value
/// nothing observes. A frame address the code spilled and reloads resolves
/// through the stores that reach the reload. Calls, opaque accesses,
/// escaping frame addresses and exceptional edges stop the proof.
class UnobservedUnknownStores {
public:
  UnobservedUnknownStores(MedFunc &Func, Arch Architecture, BinaryFormat Format,
                          const BinaryImage *Image)
      : Func(Func), Architecture(Architecture), Format(Format), Image(Image),
        TRI(getTargetRegInfo(Architecture)),
        Offsets(Func, Architecture, Format),
        Budget(limits::ir::kSourceEntrySpillWork) {}

  void mark(StackEntryKind Entry) {
    if (Func.Blocks.empty() || Func.SkippedSSA || Func.AnalystStackFrame ||
        Func.FrameSize <= 0)
      return;
    if (!collectUnknownCarriers() ||
        llvm::none_of(Func.Blocks, [&](const MedBlock &Block) {
          return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
            return Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 && !Op.Dead &&
                   !Op.PrologueSave && carriesUnknown(Op.Inputs[1]);
          });
        }))
      return;
    std::vector<FrameAccess> Loads, Stores;
    frameAccessesOf(Func, Architecture, Format, Entry, Loads, Stores);
    const auto Layout = TRI.integerArgumentLayout(Format);
    std::vector<const FrameAccess *> Candidates;
    for (const FrameAccess &Store : Stores)
      if (!Store.Op->Dead && !Store.Op->PrologueSave &&
          carriesUnknown(Store.Op->Inputs[1]) && Store.Size &&
          Store.Size <= 64 &&
          isPrivateFrameAccess(Func, Layout, Store.Offset, Store.Size))
        Candidates.push_back(&Store);
    if (Candidates.empty())
      return;
    // An ordinary source argument denotes storage outside this invocation's
    // private locals. A faulting read still executes, so a handler that can
    // inspect the frame prevents using that separation here.
    const bool OrdinaryCall =
        Entry == StackEntryKind::Call &&
        Func.EntryKind == StackEntryKind::Call && !Func.IsVariadic &&
        !Func.RegistrationStates && !Func.RegistrationPhysicalFrame &&
        !Func.RegistrationSEH4PhysicalFrame &&
        (!Func.ExceptionMetadata ||
         (Func.ExceptionMetadata->Personality == ExceptionPersonality::None &&
          Func.ExceptionMetadata->ParseStatus ==
              ExceptionParseStatus::Complete)) &&
        llvm::none_of(Func.Blocks, [](const MedBlock &Block) {
          return !Block.ExceptionalPreds.empty() ||
                 !Block.ExceptionalSuccs.empty();
        });
    for (const FrameAccess &Access : Loads)
      Accesses.emplace(Access.Op, &Access);
    for (const FrameAccess &Access : Stores)
      Accesses.emplace(Access.Op, &Access);
    for (size_t B = 0; B < Func.Blocks.size(); ++B) {
      BlockIndex.emplace(Func.Blocks[B].Id, B);
      BlockStarts.insert(Func.Blocks[B].StartAddr);
      for (size_t I = 0; I < Func.Blocks[B].Ops.size(); ++I) {
        const MedOp &Op = Func.Blocks[B].Ops[I];
        Positions.emplace(&Op, std::pair{B, I});
        if (Op.Output.Id >= 0 && !Op.Output.isConst())
          Definitions.emplace(keyOf(Op.Output), &Op);
      }
    }
    if (!collectFrameAddresses())
      return;
    Reads.emplace(Func);
    for (const FrameAccess *Store : Candidates) {
      if (!Budget)
        return;
      if (unobserved(*Store, OrdinaryCall && Store->Offset < 0))
        Store->Op->PrologueSave = true;
    }
  }

private:
  MedFunc &Func;
  Arch Architecture;
  BinaryFormat Format;
  const BinaryImage *Image;
  const TargetRegInfo &TRI;
  MedEntryStackOffsets Offsets;
  size_t Budget;
  llvm::DenseSet<ValueKey, ValueKeyInfo> Unknown;
  llvm::DenseSet<ValueKey, ValueKeyInfo> FrameAddresses;
  /// Whether a frame address leaves the function's own memory accesses: a
  /// call, an intrinsic or a store elsewhere receives it, or a return.
  bool Escapes = false;
  bool ReturnsFrameAddress = false;
  std::map<const MedOp *, const FrameAccess *> Accesses;
  std::map<int, size_t> BlockIndex;
  std::set<va_t> BlockStarts;
  OpPositions Positions;
  std::map<ValueKey, const MedOp *> Definitions;
  std::map<ValueKey, std::optional<int64_t>> Resolved;
  std::optional<ValueReads> Reads;

  bool carriesUnknown(const MedVar &V) const {
    if (V.isConst())
      return false;
    return isUnknownSourceInput(Func, TRI, Architecture, Format, V) ||
           (V.Id >= 0 && Unknown.contains(keyOf(V)));
  }

  /// The values unknown machine state reaches through computations. A load
  /// reads memory, not the state of its address, so it stops the walk.
  bool collectUnknownCarriers() {
    for (const MedCallClobber &Clobber : Func.CallClobbers)
      if (Clobber.Value.Id >= 0)
        Unknown.insert(keyOf(Clobber.Value));
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (const MedBlock &Block : Func.Blocks) {
        for (const PhiNode &Phi : Block.Phis)
          if (Phi.Output.Id >= 0 && !Unknown.contains(keyOf(Phi.Output)) &&
              llvm::any_of(Phi.Args, [&](const auto &Incoming) {
                return carriesUnknown(Incoming.second);
              })) {
            Unknown.insert(keyOf(Phi.Output));
            Changed = true;
          }
        for (const MedOp &Op : Block.Ops) {
          if (!Budget)
            return false;
          --Budget;
          // An entry self-copy names the incoming value, as the input does.
          if (Op.Dead || Op.Opcode == NdOp::LOAD || Op.Output.Id < 0 ||
              (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
               Op.Inputs[0] == Op.Output) ||
              Unknown.contains(keyOf(Op.Output)))
            continue;
          for (unsigned I = 0; I < Op.NumInputs; ++I)
            if (carriesUnknown(Op.Inputs[I])) {
              Unknown.insert(keyOf(Op.Output));
              for (const MedVar &Out : Op.IntrinsicOutputs)
                if (Out.Id >= 0)
                  Unknown.insert(keyOf(Out));
              Changed = true;
              break;
            }
        }
      }
    }
    return true;
  }

  bool isFrameAddress(const MedVar &V) const {
    return neverd::isFrameAddress(V, TRI, FrameAddresses);
  }

  /// Every value the stack pointer reaches by computation or through a frame
  /// slot some store fills with such a value, and where those values go.
  bool collectFrameAddresses() {
    if (!neverd::collectFrameAddresses(Func, TRI, Accesses, FrameAddresses,
                                       Budget))
      return false;
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops) {
        if (Op.Dead)
          continue;
        const auto Takes = [&](unsigned From) {
          for (unsigned I = From; I < Op.NumInputs; ++I)
            if (isFrameAddress(Op.Inputs[I]))
              return true;
          return false;
        };
        switch (Op.Opcode) {
        case NdOp::CALL:
        case NdOp::INDIR_CALL:
        case NdOp::INTRINSIC:
        case NdOp::ATOMIC_XCHG:
        case NdOp::ATOMIC_ADD:
        case NdOp::ATOMIC_CMPXCHG:
          Escapes |= Takes(0);
          break;
        case NdOp::STORE:
          Escapes |= Op.NumInputs >= 2 && isFrameAddress(Op.Inputs[1]) &&
                     !Accesses.count(&Op);
          break;
        case NdOp::RETURN:
          ReturnsFrameAddress |= Takes(0);
          break;
        default:
          break;
        }
      }
    for (const MedCallClobber &Clobber : Func.CallClobbers)
      Escapes |= isFrameAddress(Clobber.PreservedInput);
    return true;
  }

  /// The entry-stack offset \p V holds: by its own definition, or reloaded
  /// from a frame slot every store reaching the reload fills with it.
  std::optional<int64_t> frameOffsetOf(const MedVar &V, unsigned Depth = 0) {
    if (V.isConst() || V.Id < 0 || Depth > 16 || !Budget)
      return std::nullopt;
    --Budget;
    if (const auto Known = Resolved.find(keyOf(V)); Known != Resolved.end())
      return Known->second;
    std::optional<int64_t> Result = Offsets.query(V);
    if (!Result)
      if (const auto Def = Definitions.find(keyOf(V));
          Def != Definitions.end()) {
        const MedOp &Op = *Def->second;
        if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1) {
          Result = frameOffsetOf(Op.Inputs[0], Depth + 1);
        } else if ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
                   Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
                   Op.Inputs[1].Size == TRI.PointerSize &&
                   Op.Output.Size == TRI.PointerSize) {
          if (const auto Base = frameOffsetOf(Op.Inputs[0], Depth + 1)) {
            const int64_t Delta = static_cast<int64_t>(
                llvm::SignExtend64(Op.Inputs[1].ConstVal, TRI.PointerSize * 8));
            Result = Op.Opcode == NdOp::INT_ADD ? *Base + Delta : *Base - Delta;
          }
        } else if (Op.Opcode == NdOp::LOAD &&
                   Op.Output.Size == TRI.PointerSize) {
          Result = reloadedFrameOffset(Op, Depth);
        }
      }
    Resolved[keyOf(V)] = Result;
    return Result;
  }

  /// The frame address every store reaching \p Reload writes into its slot.
  /// Each path back from the reload must meet an emitted store of exactly the
  /// slot before anything else could write it or the entry leaves it unset.
  std::optional<int64_t> reloadedFrameOffset(const MedOp &Reload,
                                             unsigned Depth) {
    const auto Slot = Accesses.find(&Reload);
    const auto From = Positions.find(&Reload);
    if (Slot == Accesses.end() || From == Positions.end())
      return std::nullopt;
    const int64_t Begin = Slot->second->Offset;
    const int64_t End = Begin + Slot->second->Size;
    std::optional<int64_t> Result;
    std::vector<std::pair<size_t, size_t>> Pending{From->second};
    std::set<size_t> Scanned;
    while (!Pending.empty()) {
      const auto [B, Before] = Pending.back();
      Pending.pop_back();
      const MedBlock &Block = Func.Blocks[B];
      bool Found = false;
      for (size_t I = Before; I-- > 0 && !Found;) {
        if (!Budget)
          return std::nullopt;
        --Budget;
        const MedOp &Op = Block.Ops[I];
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
            Op.Opcode == NdOp::ATOMIC_XCHG || Op.Opcode == NdOp::ATOMIC_ADD ||
            Op.Opcode == NdOp::ATOMIC_CMPXCHG ||
            (Op.Opcode == NdOp::INTRINSIC && !valueOnlyIntrinsic(Op)))
          return std::nullopt;
        if (Op.Opcode != NdOp::STORE || Op.NumInputs < 2)
          continue;
        const auto Write = Accesses.find(&Op);
        if (Write == Accesses.end()) {
          if (Escapes || isFrameAddress(Op.Inputs[0]))
            return std::nullopt;
          continue;
        }
        if (!Write->second->overlaps(Begin, End))
          continue;
        if (Op.Dead || Op.PrologueSave || Write->second->Offset != Begin ||
            Write->second->Size != End - Begin)
          return std::nullopt;
        const auto Value = frameOffsetOf(Op.Inputs[1], Depth + 1);
        if (!Value || (Result && *Result != *Value))
          return std::nullopt;
        Result = Value;
        Found = true;
      }
      if (Found)
        continue;
      if (Block.Preds.empty() || !Block.ExceptionalPreds.empty())
        return std::nullopt;
      for (const int Pred : Block.Preds) {
        const auto Index = BlockIndex.find(Pred);
        if (Index == BlockIndex.end())
          return std::nullopt;
        if (Scanned.insert(Index->second).second)
          Pending.emplace_back(Index->second,
                               Func.Blocks[Index->second].Ops.size());
      }
    }
    return Result;
  }

  bool valueOnlyIntrinsic(const MedOp &Op) const {
    if (Op.Opcode != NdOp::INTRINSIC || !Op.NumInputs ||
        !Op.Inputs[0].isConst() || Op.Inputs[0].Size != 2 ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return false;
    // A fault, as a division's, can deliver the frame to a handler.
    return intrinsicHasOnlyValueEffects(
        static_cast<Intrinsic>(Op.Inputs[0].ConstVal), Op.NumInputs,
        Op.Output.Size, Op.NumInputs > 1 ? Op.Inputs[1].Size : 0,
        Op.NumInputs > 2 ? Op.Inputs[2].Size : 0);
  }

  /// Whether nothing observes the value \p Load produces: copies, joins and
  /// pure computations may carry it, but no store, address, branch, call,
  /// return or divisor takes it, and no register holding it reaches a return
  /// or call before it is overwritten.
  bool loadUnobserved(const MedOp &Load) {
    std::vector<std::pair<MedVar, const MedOp *>> Pending{{Load.Output, &Load}};
    std::set<ValueKey> Seen;
    while (!Pending.empty()) {
      if (!Budget)
        return false;
      --Budget;
      const auto [Value, Definition] = Pending.back();
      Pending.pop_back();
      if (Value.Id < 0 || Value.isConst())
        continue;
      const ValueKey Key = keyOf(Value);
      if (!Seen.insert(Key).second)
        continue;
      // A join, a call clobber's preserved input or an exceptional entry
      // reads it where this walk does not follow.
      if (Reads->ImplicitReads.count(Key) || Reads->Others.count(Key))
        return false;
      if (const auto It = Reads->Ops.find(Key); It != Reads->Ops.end())
        for (const MedOp *Reader : It->second) {
          if (Reader->Dead)
            continue;
          switch (Reader->Opcode) {
          case NdOp::STORE:
          case NdOp::LOAD:
          case NdOp::CALL:
          case NdOp::INDIR_CALL:
          case NdOp::INTRINSIC:
          case NdOp::RETURN:
          case NdOp::BRANCH:
          case NdOp::COND_BR:
          case NdOp::INDIR_BR:
          case NdOp::ATOMIC_XCHG:
          case NdOp::ATOMIC_ADD:
          case NdOp::ATOMIC_CMPXCHG:
          case NdOp::INT_DIV:
          case NdOp::INT_SDIV:
          case NdOp::INT_REM:
          case NdOp::INT_SREM:
            return false;
          default:
            if (Reader->Output.Id >= 0)
              Pending.emplace_back(Reader->Output, Reader);
            for (const MedVar &Out : Reader->IntrinsicOutputs)
              Pending.emplace_back(Out, Reader);
            break;
          }
        }
      if (Value.Kind == MedVar::Reg &&
          !registerDiesInside(Func, Positions, Value, *Definition, Budget))
        return false;
    }
    return true;
  }

  /// The constant an address names, directly or through the one copy an
  /// earlier folding of its calculation can leave.
  std::optional<MedVar> constantAddressOf(const MedVar &V) const {
    if (V.isConst())
      return V;
    if (V.Id < 0)
      return std::nullopt;
    const auto Def = Definitions.find(keyOf(V));
    if (Def == Definitions.end() || Def->second->Opcode != NdOp::COPY ||
        Def->second->NumInputs != 1 || !Def->second->Inputs[0].isConst())
      return std::nullopt;
    return Def->second->Inputs[0];
  }

  /// The frame bytes \p Op accesses, when its address is proven: none for a
  /// read of a complete image object or of bytes the image keeps read-only,
  /// as a literal pool in code, which can neither fault nor reach the frame.
  /// Any other access might fault, and a handler of the fault might read the
  /// frame, as a division's might.
  std::optional<std::pair<int64_t, int64_t>>
  accessedBytes(const MedOp &Op, uint16_t Size, bool &Proven) {
    Proven = true;
    if (const auto At = Accesses.find(&Op); At != Accesses.end())
      return std::pair{At->second->Offset,
                       At->second->Offset + At->second->Size};
    if (const auto Constant = constantAddressOf(Op.Inputs[0])) {
      const va_t Address = Constant->ConstVal;
      Proven =
          Op.Opcode == NdOp::LOAD && Image && Size &&
          Constant->Size == TRI.PointerSize &&
          isExactAddressProvenance(Constant->Provenance) &&
          (isCompleteSourceImageAccess(*Image, Address, Constant->Provenance,
                                       Constant->AddressOwnerVA, Size) ||
           (Image->readOnlyAfterRelocations(Address, Size) &&
            Image->readVA(Address, Size)));
      return std::nullopt;
    }
    if (!isFrameAddress(Op.Inputs[0])) {
      Proven = false;
      return std::nullopt;
    }
    const auto Offset = frameOffsetOf(Op.Inputs[0]);
    if (!Offset) {
      Proven = false;
      return std::nullopt;
    }
    return std::pair{*Offset, *Offset + int64_t(Size)};
  }

  bool unobserved(const FrameAccess &Store, bool PrivateLocal) {
    if (ReturnsFrameAddress)
      return false;
    const auto Begin = Positions.find(Store.Op);
    if (Begin == Positions.end())
      return false;
    const uint64_t All =
        Store.Size == 64 ? ~uint64_t{0} : (uint64_t{1} << Store.Size) - 1;
    const auto Bytes = [&](int64_t First, int64_t Last) {
      return coveredBytes(Store, First, Last);
    };
    using State = std::tuple<size_t, size_t, uint64_t>;
    std::vector<State> Work{
        {Begin->second.first, Begin->second.second + 1, All}};
    std::map<std::pair<size_t, size_t>, uint64_t> Seen;
    while (!Work.empty()) {
      auto [B, First, Pending] = Work.back();
      Work.pop_back();
      auto &Visited = Seen[{B, First}];
      Pending &= ~Visited;
      if (!Pending)
        continue;
      Visited |= Pending;
      const MedBlock &Block = Func.Blocks[B];
      if (!Block.ExceptionalSuccs.empty())
        return false;
      bool Ended = false;
      for (size_t I = First; Pending && I < Block.Ops.size() && !Ended; ++I) {
        if (!Budget)
          return false;
        --Budget;
        const MedOp &Op = Block.Ops[I];
        if (Op.Dead)
          continue;
        if ((Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) &&
            (Op.MemoryOrdering != NdMemoryOrdering::None ||
             Op.MemoryAddressSpace != NdMemoryAddressSpace::Default))
          return false;
        switch (Op.Opcode) {
        case NdOp::LOAD: {
          bool Proven = false;
          const auto Read = accessedBytes(Op, Op.Output.Size, Proven);
          if (!Proven &&
              !(PrivateLocal && Op.NumInputs == 1 && Op.Output.Size &&
                readsInputObject(Func, TRI, FrameAddresses, Definitions,
                                 Op.Inputs[0], Budget)))
            return false;
          if (Read && (Pending & Bytes(Read->first, Read->second)) &&
              !loadUnobserved(Op))
            return false;
          break;
        }
        case NdOp::STORE: {
          if (Op.NumInputs < 2)
            return false;
          bool Proven = false;
          const auto Write = accessedBytes(Op, Op.Inputs[1].Size, Proven);
          if (!Proven || !Write)
            return false;
          // Only an emitted store of a proven slot writes the bytes in C.
          if (!Op.PrologueSave && Accesses.count(&Op))
            Pending &= ~Bytes(Write->first, Write->second);
          break;
        }
        case NdOp::CALL:
        case NdOp::INDIR_CALL:
        case NdOp::INDIR_BR:
        case NdOp::ATOMIC_XCHG:
        case NdOp::ATOMIC_ADD:
        case NdOp::ATOMIC_CMPXCHG:
        case NdOp::INT_DIV:
        case NdOp::INT_SDIV:
        case NdOp::INT_REM:
        case NdOp::INT_SREM:
          return false;
        case NdOp::INTRINSIC:
          if (!valueOnlyIntrinsic(Op))
            return false;
          break;
        case NdOp::RETURN:
          // The frame ends with the function; nothing returned addresses it.
          Ended = true;
          break;
        case NdOp::BRANCH:
        case NdOp::COND_BR:
          if (!Op.NumInputs || !Op.Inputs[0].isConst() ||
              !BlockStarts.count(Op.Inputs[0].ConstVal))
            return false;
          break;
        default:
          break;
        }
      }
      if (!Pending || Ended)
        continue;
      // A path leaves without a return only through an edge the walk
      // follows.
      if (Block.Succs.empty())
        return false;
      for (const int Successor : Block.Succs) {
        const auto Next = BlockIndex.find(Successor);
        if (Next == BlockIndex.end())
          return false;
        Work.emplace_back(Next->second, 0, Pending);
      }
    }
    return true;
  }
};

/// A partial register write can leave the high bytes of an address above
/// a narrow result. They are not a returned pointer if no reader at this
/// specific call can see those bytes.
bool readsLowResultOnly(const MedOp &Site, const ValueReads &Reads,
                        uint16_t Bytes) {
  const auto Key = keyOf(Site.Output);
  if (!Bytes || !Site.Output.Size || Site.Output.Id < 0 ||
      Reads.Others.count(Key))
    return false;
  const auto Uses = Reads.Ops.find(Key);
  return Uses == Reads.Ops.end() ||
         llvm::all_of(Uses->second, [&](const MedOp *Op) {
           return Op->Opcode == NdOp::SUBBYTES && Op->NumInputs == 2 &&
                  Op->Inputs[1].isConst() && !Op->Inputs[1].ConstVal &&
                  Op->Output.Size && Op->Output.Size <= Bytes;
         });
}

std::optional<FrameAccess> privateAccess(const MedFunc &Func,
                                         const IntegerArgumentLayout &Layout,
                                         EntryStackOffsetProof &Proof,
                                         const MedOp &Op) {
  const auto At = Proof.offset(Op.Inputs[0]);
  const uint16_t Size =
      Op.Opcode == NdOp::STORE ? Op.Inputs[1].Size : Op.Output.Size;
  if (!At || !isPrivateFrameAccess(Func, Layout, *At, Size))
    return std::nullopt;
  return FrameAccess{*At, Size};
}

/// A stack word also passed as a C argument must remain addressable when
/// another argument can reach back into it. Follow actual parameter uses,
/// including *stack* parameters. This proof only needs a lower bound, not
/// the callee's read extent or a claim that it never writes the record.
bool forwardFrameBorrows(const MedFunc &Caller, const MedOp &Site,
                         const MedFunc &Body, const BinaryImage &Image,
                         const IntegerArgumentLayout &Layout,
                         llvm::ArrayRef<unsigned> Positions, size_t &Work,
                         std::optional<ValueReads> &CallerReads) {
  if (Body.Blocks.empty() || Body.SkippedSSA || Body.AnalystStackFrame ||
      Body.SourceParametersBound || Body.CC != CallingConv::Win64 ||
      Body.StackArgumentsOnly || Body.EntryMachineFrameBytes ||
      !Body.EntryFrameWords.empty() || Body.IsVariadic ||
      Body.EntryKind != StackEntryKind::Call ||
      !Body.Blocks.front().Preds.empty() ||
      Body.Blocks.front().StartAddr != Body.Entry ||
      !Body.FPParamScalarBytes.empty() || !Body.MutableStackParamHomes.empty())
    return false;
  // A Param use list is complete only when the original incoming words
  // are no longer read independently through SP. Reject unresolved or
  // overlapping stack accesses, including addresses recovered from spills.
  const auto &TRI = getTargetRegInfo(Image.Arch);
  EntryStackOffsetProof Offsets(Body, Image.Arch, Image.abiFormat(),
                                Body.EntryKind);
  FrameAddressSet Derived;
  const auto Locate = [&](const MedOp &Op) {
    return privateAccess(Body, Layout, Offsets, Op);
  };
  if (!traceFrameAddresses(Body, TRI, Locate, Derived, Work,
                           /*AddressesOnly=*/true))
    return false;
  for (const auto &Block : Body.Blocks) {
    if (!Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty() ||
        Block.Ops.size() >= Work)
      return false;
    Work -= Block.Ops.size() + 1;
    for (const auto &Op : Block.Ops) {
      if (Op.IsTailCall || Op.Opcode == NdOp::INDIR_BR ||
          ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
           (Op.CalleeRegisterArgs < 0 || Op.CalleeStackArgs < 0)))
        return false;
      if (!Op.Dead && (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) &&
          isFrameAddress(Op.Inputs[0], TRI, Derived) && !Locate(Op))
        return false;
    }
  }
  const ValueReads Reads(Body);
  llvm::SmallVector<MedVar, 8> Pending, Indices;
  for (unsigned I : Positions) {
    if (I >= Body.Params.size())
      return false;
    const MedVar &Param = Body.Params[I];
    if (Param.Kind != MedVar::Param || Param.Id < 0 || Param.SSAVer ||
        Param.Size != Layout.SlotBytes)
      return false;
    if (I < Layout.Registers.size()) {
      if (Param.RegOff != Layout.Registers[I])
        return false;
      // Before source binding the incoming register keeps its register
      // id. The same number in the Param namespace can be a stack word.
      auto Reg = Param;
      Reg.Kind = MedVar::Reg;
      if (!isEntryLiveInValue(Body, Reg, Param.RegOff))
        return false;
      Pending.push_back(Reg);
    } else {
      if (Param.RegOff != kNoParamReg || unsigned(Param.Id) != I ||
          Reads.unread(Param))
        return false;
      Pending.push_back(Param);
    }
  }
  const auto DirectAccess = [&](const MedOp &Op, const MedVar &Address) {
    return (Op.Opcode == NdOp::LOAD ||
            (Op.Opcode == NdOp::STORE && Op.Inputs[1] != Address)) &&
           Op.Inputs[0] == Address && Op.Inputs[0].Size == Layout.SlotBytes;
  };
  llvm::DenseSet<ValueKey, ValueKeyInfo> Seen;
  while (!Pending.empty()) {
    const MedVar V = Pending.pop_back_val();
    const auto Key = keyOf(V);
    if (!Seen.insert(Key).second)
      continue;
    if (Reads.Others.count(Key))
      return false; // A join, clobber, or argument to another call.
    const auto At = Reads.Ops.find(Key);
    if (At == Reads.Ops.end())
      continue;
    for (const MedOp *Use : At->second) {
      if (!Work)
        return false;
      --Work;
      const auto &Op = *Use;
      if (DirectAccess(Op, V))
        continue;
      const unsigned Base = Op.Inputs[0] == V ? 0 : 1;
      if (Base >= Op.NumInputs || Op.Inputs[Base] != V ||
          Op.Inputs[Base].Size != Layout.SlotBytes)
        return false;
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          Op.Output.Size == V.Size && Op.Output.Id >= 0) {
        Pending.push_back(Op.Output);
        continue;
      }
      // Allow a single nonnegative index. Prove its sign after scaling
      // at machine width. A second addition could wrap and is not covered.
      if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 &&
          Op.Output.Size == Layout.SlotBytes && Op.Output.Id >= 0 &&
          Op.Inputs[1 - Base].Size == Layout.SlotBytes &&
          Op.Inputs[1 - Base] != V) {
        Indices.push_back(Op.Inputs[1 - Base]);
        const auto Readers = Reads.Ops.find(keyOf(Op.Output));
        if (Reads.Others.count(keyOf(Op.Output)) ||
            Readers == Reads.Ops.end() ||
            !llvm::all_of(Readers->second, [&](const MedOp *Access) {
              return DirectAccess(*Access, Op.Output);
            }))
          return false;
        continue;
      }
      if (Op.Opcode != NdOp::SUBBYTES || Op.NumInputs != 2 ||
          !Op.Inputs[1].isConst() || !Op.Inputs[1].ConstVal ||
          Op.Output.Id < 0 || Reads.Others.count(keyOf(Op.Output)))
        return false;
      // A partial write preserves a high slice. Do not ignore a single
      // byte of that slice in a live result, address or outgoing argument.
      const auto Joins = Reads.Ops.find(keyOf(Op.Output));
      if (Joins == Reads.Ops.end())
        continue;
      for (const MedOp *Join : Joins->second) {
        if (Join->Opcode != NdOp::CONCAT || Join->NumInputs != 2 ||
            Join->Inputs[0] != Op.Output || Join->Inputs[1] == Op.Output)
          return false;
        if (Reads.onlyDeadCopiesAndExtensions(Join->Output, Work))
          continue;
        const auto *Return = Reads.singleReader(Join->Output);
        if (!Return || Return->Opcode != NdOp::RETURN)
          return false;
        if (!CallerReads)
          CallerReads.emplace(Caller);
        if (!readsLowResultOnly(Site, *CallerReads, Join->Inputs[1].Size))
          return false;
      }
    }
  }
  if (!Indices.empty())
    for (const auto &Max : unsignedScalarUpperBounds(Body, Image, Indices))
      if (!Max || *Max > INT64_MAX)
        return false;
  return true;
}

} // namespace

bool isSourcePrivateFrameAccess(const MedFunc &Func, Arch Architecture,
                                BinaryFormat Format, int64_t Offset,
                                uint16_t Bytes) {
  return isPrivateFrameAccess(
      Func, getTargetRegInfo(Architecture).integerArgumentLayout(Format),
      Offset, Bytes);
}

void markCalleeSavePrologueSaves(MedFunc &Func, Arch Architecture,
                                 BinaryFormat Format, StackEntryKind Entry) {
  std::vector<FrameAccess> Loads, Stores;
  std::vector<CalleeSaveRead> BodyReads;
  const ValueReads Reads(Func);
  markCalleeSavePrologueSaves(Func, Architecture, Format, Entry, Loads, Stores,
                              Reads, BodyReads);
  forwardCalleeSaveReads(BodyReads);
}

void markCalleeSavesNoCalleeReads(
    MedFunc &Func, Arch Architecture, BinaryFormat Format,
    const std::map<va_t, const MedFunc *> &Callees, const BinaryImage *Image) {
  if (Architecture == Arch::X86 && Format == BinaryFormat::COFF && Image &&
      Image->Arch == Architecture && Image->abiFormat() == Format &&
      Image->getPointerSize() == sizeof(uint32_t) &&
      (Func.CC == CallingConv::CDECL ||
       (Func.CC == CallingConv::Unknown && Func.Params.empty() &&
        !Func.SourceTypeHint)) &&
      !Func.CallInfos.empty() && !Func.SourceParametersBound &&
      !Func.RegistrationPhysicalFrame && !Func.RegistrationSEH4PhysicalFrame &&
      Func.FrameSize > 0 && !Func.Blocks.empty() && !Callees.empty() &&
      Func.EntryKind == StackEntryKind::Call && !Func.ExceptionMetadata &&
      !Func.SkippedSSA && !Func.AnalystStackFrame && !Func.IsVariadic &&
      Func.Blocks.front().StartAddr == Func.Entry &&
      Func.Blocks.front().Preds.empty() &&
      Func.Blocks.front().ExceptionalPreds.empty()) {
    const auto &TRI = getTargetRegInfo(Architecture);
    if (llvm::none_of(Func.Blocks.front().Ops, [&](const MedOp &Op) {
          return Op.Opcode == NdOp::STORE && Op.NumInputs == 2 && !Op.Dead &&
                 !Op.PrologueSave && Op.Inputs[1].Kind == MedVar::Reg &&
                 isUnknownSourceInput(Func, TRI, Architecture, Format,
                                      Op.Inputs[1]);
        }))
      return;
    const auto Isolation = win32StackIsolation(Func, *Image, Callees);
    if (Isolation.ArgumentEnds.empty())
      return;
    std::vector<FrameAccess> Loads, Stores;
    frameAccessesOf(Func, Architecture, Format, Func.EntryKind, Loads, Stores);
    const ValueReads Reads(Func);
    markUnobservedStackSpills(Func, Architecture, Format, Loads, Stores, Reads,
                              Image, nullptr, /*SettledReturns=*/false,
                              &Isolation);
    return;
  }
  if (Architecture != Arch::X64 || Format != BinaryFormat::COFF ||
      Func.CC != CallingConv::Win64 || Func.SkippedSSA ||
      Func.AnalystStackFrame || Func.EntryKind != StackEntryKind::Call ||
      Func.Blocks.empty() || Callees.empty())
    return;
  const auto &TRI = getTargetRegInfo(Architecture);
  // Nearly every body has all its saves marked already: look before proving.
  const auto Unmarked = [&](const MedOp &Op) {
    return Op.Opcode == NdOp::STORE && !Op.PrologueSave && !Op.Dead &&
           Op.NumInputs == 2 && Op.Inputs[1].Kind == MedVar::Reg &&
           TRI.isCallPreserved(Op.Inputs[1].RegOff, Op.Inputs[1].Size,
                               BinaryFormat::COFF) &&
           isEntryLiveInValue(Func, Op.Inputs[1], Op.Inputs[1].RegOff);
  };
  if (llvm::none_of(Func.Blocks, [&](const MedBlock &Block) {
        return llvm::any_of(Block.Ops, Unmarked);
      }))
    return;
  std::vector<FrameAccess> Loads, Stores;
  frameAccessesOf(Func, Architecture, Format, Func.EntryKind, Loads, Stores);
  std::vector<CalleeSaveRead> BodyReads;
  const ValueReads Reads(Func);
  markSavesInFrame(Func, Architecture, Format, Func.EntryKind, Loads, Stores,
                   Reads, BodyReads, Image, nullptr, {}, nullptr, &Callees);
  forwardCalleeSaveReads(BodyReads);
}

namespace {
/// The words of the stack \p Func is entered on that its own frame must hold
/// (MedFunc::EntryFrameWords), where a processor exception or a jump entered
/// it: one a load reads, and, where an address of the frame leaves the
/// function's own accesses, each word whoever has it may reach, as a routine
/// handed the trap frame does. The word at the stack pointer stands where a
/// call leaves its return address, which with \p ReturnSlot loads of the whole
/// word name without it.
std::vector<int64_t> entryFrameWords(const MedFunc &Func, Arch Architecture,
                                     BinaryFormat Format, StackEntryKind Entry,
                                     bool ReturnSlot,
                                     llvm::ArrayRef<FrameAccess> Loads,
                                     llvm::ArrayRef<FrameAccess> Stores) {
  const auto &TRI = getTargetRegInfo(Architecture);
  const int64_t Width = TRI.PointerSize;
  // Where nothing called the function, no home slots lie above the stack
  // pointer either, but what whoever jumped to it left there.
  int64_t Held = Func.EntryMachineFrameBytes;
  const IntegerArgumentLayout Layout = TRI.integerArgumentLayout(Format);
  if (Architecture == Arch::X64 && Entry == StackEntryKind::ProcessEntry &&
      Layout.CallStackBase)
    Held = std::max(Held, Layout.EntryStackBase);
  if (!Held || Func.SkippedSSA || Func.SourceTypeHint || Func.AnalystStackFrame)
    return {};
  // Past a machine frame lies the stack of the code it interrupted, which a
  // handler may read in place too. The other words up there are parameters,
  // whose homes MutableStackParamHomes seeds.
  const int64_t End =
      Func.EntryMachineFrameBytes ? std::max(Held, Func.FrameHeadroom) : Held;
  std::set<int64_t> Words;
  for (const FrameAccess &Read : Loads) {
    if (Read.Op->Dead || !Read.Size || Read.Offset >= End ||
        Read.Offset + Read.Size <= 0)
      continue;
    const int64_t Last = std::min(End, Read.Offset + int64_t(Read.Size)) - 1;
    for (int64_t Word = std::max<int64_t>(Read.Offset, 0) / Width * Width;
         Word <= Last; Word += Width)
      if (Word || !ReturnSlot || Read.Offset || Read.Size != Width ||
          llvm::any_of(Stores, [&](const FrameAccess &Write) {
            return Write.overlaps(0, Width);
          }))
        Words.insert(Word);
  }
  const auto Observers = calleeSaveObservers(Func, Architecture, Format, Entry,
                                             TRI, Loads, Stores);
  for (int64_t Word = 0; Word < Held; Word += Width)
    if (!Observers || llvm::any_of(*Observers, [&](const FrameObserver &O) {
          return !O.Reach || (O.Address + O.Reach->first < Word + Width &&
                              Word < O.Address + O.Reach->second);
        }))
      Words.insert(Word);
  for (const auto &[Parameter, Home] : Func.MutableStackParamHomes)
    Words.erase(Home);
  return {Words.begin(), Words.end()};
}
} // namespace

void markReturnAddressReads(MedFunc &Func, Arch Architecture,
                            BinaryFormat Format, StackEntryKind Entry) {
  if (!hasStackReturnAddress(Func, Architecture, Entry))
    return;
  std::vector<FrameAccess> Loads, Stores;
  frameAccessesOf(Func, Architecture, Format, Entry, Loads, Stores);
  markReturnAddressReads(getTargetRegInfo(Architecture).PointerSize, Loads,
                         Stores);
}

void markSourceStackAccesses(MedFunc &Func, Arch Architecture,
                             BinaryFormat Format, StackEntryKind Entry,
                             const BinaryImage *Image,
                             std::set<const MedOp *> *Overwritten) {
  if (Overwritten)
    Overwritten->clear();
  // These source-only annotations are derived from the current body. An
  // edited store or load must not retain a proof from an earlier preparation.
  for (MedBlock &Block : Func.Blocks)
    for (MedOp &Op : Block.Ops) {
      Op.PrologueSave = false;
      Op.ReturnAddressRead = false;
      Op.SourceReturnSlotOffset.reset();
    }
  std::vector<FrameAccess> Loads, Stores, NeutralAtomics;
  std::vector<CalleeSaveRead> BodyReads;
  const ValueReads Reads(Func);
  markCalleeSavePrologueSaves(Func, Architecture, Format, Entry, Loads, Stores,
                              Reads, BodyReads, &NeutralAtomics, Image);
  // Annotate before source-only replacement. No access proof survives the
  // replacements at the end of this preparation.
  const bool ReturnSlot = hasStackReturnAddress(Func, Architecture, Entry);
  Func.EntryFrameWords = entryFrameWords(Func, Architecture, Format, Entry,
                                         ReturnSlot, Loads, Stores);
  if (!Func.EntryFrameWords.empty())
    Func.FrameHeadroom =
        std::max(Func.FrameHeadroom,
                 Func.EntryFrameWords.back() +
                     int64_t(getTargetRegInfo(Architecture).PointerSize));
  // An escaped stack argument can expose words the function never loads.
  // Its materialized homes are entry stores too. Cover their complete
  // extent before frame partitioning, not just the last explicit load.
  if (Architecture == Arch::X86 || Architecture == Arch::X64)
    for (const auto &[Index, Offset] : Func.MutableStackParamHomes) {
      if (Index < 0 || size_t(Index) >= Func.Params.size() || Offset < 0)
        continue;
      const auto Bytes = Func.Params[Index].Size;
      if (Bytes && Offset <= limits::kMaxFrameSize - Bytes)
        Func.FrameHeadroom = std::max(Func.FrameHeadroom, Offset + Bytes);
    }
  // A word others may write is read from the frame, not as it was at entry.
  if (ReturnSlot && !llvm::is_contained(Func.EntryFrameWords, 0))
    markReturnAddressReads(getTargetRegInfo(Architecture).PointerSize, Loads,
                           Stores);
  markNeutralReturnSlotTransactions(Func, Architecture, Entry, NeutralAtomics,
                                    Reads);
  markUnobservedStackSpills(Func, Architecture, Format, Loads, Stores, Reads,
                            Image, Overwritten, /*SettledReturns=*/false);
  replaceUnwrittenCallFrameReads(Func, Architecture, Loads, Stores);
  forwardCalleeSaveReads(BodyReads);
  // After the replacements: a forwarded read now carries its unknown value.
  UnobservedUnknownStores(Func, Architecture, Format, Image).mark(Entry);
}

void retainI386RegisterArgumentSaves(MedFunc &Func) {
  // The initial save proof predates call binding. An i386 regparm callee
  // using more than AX, DX and CX has a private register convention.
  // In particular a POP may pass its LOAD directly to the callee after
  // the copy into the physical register has been propagated away.
  llvm::DenseSet<ValueKey, ValueKeyInfo> Inputs;
  for (const auto &Call : Func.CallInfos)
    if (Call.IntegerRegisterArgCount > 3)
      for (const auto &Arg :
           llvm::ArrayRef(Call.Args).take_front(Call.IntegerRegisterArgCount))
        if (Arg.Kind == MedVar::Temp && Arg.Size == 4)
          Inputs.insert(keyOf(Arg));
  if (Inputs.empty())
    return;
  std::vector<FrameAccess> Loads, Stores;
  frameAccessesOf(Func, Arch::X86, BinaryFormat::ELF, Func.EntryKind, Loads,
                  Stores);
  llvm::SmallDenseSet<int64_t, 4> Slots;
  for (const auto &Load : Loads)
    if (Load.Size == 4 && Inputs.contains(keyOf(Load.Op->Output)))
      Slots.insert(Load.Offset);
  for (const auto &Store : Stores) {
    const auto &Saved = Store.Op->Inputs[1];
    if (Store.Op->PrologueSave && Store.Size == 4 &&
        Slots.contains(Store.Offset) && Saved.Kind == MedVar::Reg &&
        isEntryLiveInValue(Func, Saved, Saved.RegOff))
      Store.Op->PrologueSave = false;
  }
}

void markSettledSourceStackSpills(MedFunc &Func, Arch Architecture,
                                  BinaryFormat Format,
                                  const BinaryImage *Image) {
  const auto &TRI = getTargetRegInfo(Architecture);
  if (TRI.PointerSize < sizeof(uint64_t) ||
      llvm::none_of(
          Func.Blocks,
          [&](const MedBlock &Block) {
            return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
              return Op.Output.Kind == MedVar::Reg && Op.Output.Size &&
                     llvm::is_contained(TRI.IntReturnRegs, Op.Output.RegOff) &&
                     !sourceReturnReadsRegister(
                         Func, TRI, Format, Op.Output.RegOff, Op.Output.Size);
            });
          }))
    return;
  std::vector<FrameAccess> Loads, Stores;
  frameAccessesOf(Func, Architecture, Format, Func.EntryKind, Loads, Stores);
  const ValueReads Reads(Func);
  markUnobservedStackSpills(Func, Architecture, Format, Loads, Stores, Reads,
                            Image, nullptr, /*SettledReturns=*/true);
}

std::set<unsigned> sourceRegisterInputOverwrites(
    const MedFunc &Func, llvm::ArrayRef<LowBlock> OriginalBlocks,
    const SourceRegisterParameterReads &Reads,
    const SourceCalleeParameterOverwrites &Callees,
    const std::set<const MedOp *> &Overwritten, size_t &Budget) {
  std::set<unsigned> Result;
  const bool GSObserver = hasSeparatedGSInputObserver(Func, Budget);
  if (!hasSourceRegisterInputBody(Func, GSObserver) || OriginalBlocks.empty() ||
      OriginalBlocks.front().StartAddr != Func.Entry ||
      !OriginalBlocks.front().Preds.empty() ||
      OriginalBlocks.front().Ops.empty() ||
      OriginalBlocks.front().Ops.front().Addr != Func.Entry ||
      (!GSObserver &&
       llvm::none_of(Reads, [](const auto &Read) { return Read.second == 0; })))
    return Result;
  std::map<int, size_t> ById;
  std::map<va_t, size_t> ByAddress;
  for (size_t I = 0; I < OriginalBlocks.size(); ++I) {
    if (!Budget)
      return Result;
    --Budget;
    const LowBlock &Block = OriginalBlocks[I];
    if (GSObserver && !Func.ExceptionMetadata->ownsCode(Block.StartAddr))
      return Result;
    if (!ById.emplace(Block.Id, I).second ||
        !ByAddress.emplace(Block.StartAddr, I).second)
      return Result;
  }
  using Occurrence = std::pair<va_t, int>;
  std::map<Occurrence, const MedOp *> Current;
  for (const auto &Block : Func.Blocks)
    for (const auto &Op : Block.Ops) {
      if (!Budget)
        return Result;
      --Budget;
      if (Op.OriginSeq < 0 ||
          (Op.Opcode != NdOp::STORE && Op.Opcode != NdOp::LOAD &&
           Op.Opcode != NdOp::CALL))
        continue;
      const auto [At, New] =
          Current.emplace(Occurrence{Op.Addr, Op.OriginSeq}, &Op);
      if (!New)
        At->second = nullptr;
    }
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto Layout = TRI.integerArgumentLayout(BinaryFormat::COFF);
  std::set<const LowOp *> ParameterLoads;
  // Promoting a stack argument can remove the original LOAD. Its exact entry
  // coordinate is outside every private spill eligible for Overwritten, so
  // it cannot resurrect an ignored register save. Only the original prefix
  // before a call or control transfer supplies this independent address fact.
  if (Func.Params.size() > Layout.Registers.size()) {
    std::map<Occurrence, const LowOp *> EntryLoads;
    for (const auto &Op : OriginalBlocks.front().Ops) {
      if (!Budget)
        return Result;
      --Budget;
      if (Op.Opcode == NdOp::LOAD) {
        const auto [At, New] =
            EntryLoads.emplace(Occurrence{Op.Addr, Op.Seq}, &Op);
        if (!New)
          At->second = nullptr;
      }
    }
    for (const auto &Access : sourceEntryStackAccesses(
             OriginalBlocks.front().Ops, Arch::X64, Budget)) {
      if (Access.Write || !Access.Bytes ||
          Access.Offset < Layout.EntryStackBase)
        continue;
      const uint64_t Distance = Access.Offset - Layout.EntryStackBase;
      const uint64_t P = Layout.Registers.size() + Distance / Layout.SlotBytes;
      const uint64_t Byte = Distance % Layout.SlotBytes;
      if (P < Func.Params.size() && Func.Params[P].Kind == MedVar::Param &&
          Func.Params[P].Id == int(P) && Func.Params[P].RegOff == kNoParamReg &&
          Func.Params[P].Size <= Layout.SlotBytes &&
          Byte < Func.Params[P].Size &&
          Access.Bytes <= Func.Params[P].Size - Byte)
        if (const auto At =
                EntryLoads.find({Access.Instruction, Access.Sequence});
            At != EntryLoads.end() && At->second)
          ParameterLoads.insert(At->second);
    }
  }
  std::optional<std::set<const LowOp *>> Absorbed;
  auto Candidates = Reads;
  if (GSObserver)
    for (unsigned P = 0; P < Func.Params.size() && P < Layout.Registers.size();
         ++P)
      if (Func.Params[P].RegOff == Layout.Registers[P] && Func.Params[P].Size &&
          Func.Params[P].Size <= TRI.PointerSize)
        Candidates[P] = 0;
  for (const auto &[P, Bytes] : Candidates) {
    if (Bytes || P >= Layout.Registers.size())
      continue;
    const uint64_t Register = Layout.Registers[P];
    const auto Overlaps = [&](const NdVar &V) {
      return V.isReg() && V.Size &&
             (V.Offset >= Register ? V.Offset - Register < TRI.PointerSize
                                   : Register - V.Offset < V.Size);
    };
    // true closes this path, false continues over its exact outgoing edges,
    // and no value refuses a read, lost binding, or unsupported operation.
    const auto DestroysInBlock =
        [&](const LowBlock &Block) -> std::optional<bool> {
      if (Block.Ops.empty() || !Block.ExceptionalPreds.empty() ||
          !Block.ExceptionalSuccs.empty())
        return std::nullopt;
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        const LowOp &Op = Block.Ops[I];
        if (!Budget)
          return std::nullopt;
        --Budget;
        if (GSObserver && !Func.ExceptionMetadata->ownsCode(Op.Addr))
          return std::nullopt;
        const auto At = Current.find({Op.Addr, Op.Seq});
        const MedOp *Bound = At == Current.end() ? nullptr : At->second;
        if (Op.MemoryOrdering != NdMemoryOrdering::None ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          return std::nullopt;
        if (Op.Opcode == NdOp::CALL) {
          if (!Op.NumInputs || !Op.Inputs[0].isConst() || !Bound ||
              Bound->Opcode != NdOp::CALL || Bound->SourceCallHint ||
              !Bound->NumInputs || !Bound->Inputs[0].isConst() ||
              Bound->Inputs[0].ConstVal != Op.Inputs[0].Offset)
            return std::nullopt;
          if (const auto Known = Callees.find(Op.Inputs[0].Offset);
              Known != Callees.end() && Known->second.count(P))
            return true;
          const auto Unread = Func.CallUnreadRegisters.find(Bound->CallSiteId);
          if (!Bound->CallSiteId || Unread == Func.CallUnreadRegisters.end() ||
              Unread->second.Instruction != Op.Addr ||
              Unread->second.OriginSeq != Op.Seq ||
              Unread->second.Target != Op.Inputs[0].Offset ||
              !callPreservesRegisterBytes(Arch::X64, Unread->second.Families,
                                          Register, TRI.PointerSize))
            return std::nullopt;
          continue;
        }
        if (Op.Opcode == NdOp::LOAD &&
            (!Bound || Bound->Opcode != NdOp::LOAD) &&
            !ParameterLoads.count(&Op)) {
          if (!Absorbed)
            Absorbed = lowBlockAbsorbingConstants(OriginalBlocks, Budget);
          if (!hasUnobservedInstructionLoad(Block.Ops, I, *Absorbed, Budget))
            return std::nullopt;
        }
        const bool Branch =
            Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR;
        if (Op.Opcode != NdOp::LOAD && Op.Opcode != NdOp::STORE && !Branch &&
            !isSpillScalarStep(Op.Opcode))
          return std::nullopt;
        bool Read = false;
        for (unsigned K = 0; K < Op.NumInputs; ++K)
          Read |= Overlaps(Op.Inputs[K]);
        if (lowAbsorbingConstant(Op) || isLowSelfXor(Op))
          Read = false;
        if (Read) {
          // A discarded restore is insufficient: its physical destination may
          // outlive its source statement. Only complete byte overwrites
          // qualify.
          if (GSObserver || Op.Opcode != NdOp::STORE || Op.NumInputs != 2 ||
              Overlaps(Op.Inputs[0]) || !Op.Inputs[1].isReg() ||
              Op.Inputs[1].Offset != Register || !Bound ||
              Bound->Opcode != NdOp::STORE || Bound->NumInputs != 2 ||
              Bound->Inputs[1].Kind != MedVar::Reg ||
              Bound->Inputs[1].RegOff != Register ||
              Bound->Inputs[1].Size != Op.Inputs[1].Size ||
              !Overwritten.count(Bound))
            return std::nullopt;
          continue;
        }
        if (Branch) {
          if (I + 1 != Block.Ops.size() ||
              Op.NumInputs != (Op.Opcode == NdOp::COND_BR ? 2 : 1) ||
              !Op.Inputs[0].isConst())
            return std::nullopt;
          return false;
        }
        // A complete independent definition ends this input. Earlier reads
        // could not retain it in temporaries, other registers or live storage.
        // The x64 32-bit destination also clears its high half.
        if (Op.Output.isReg() && Op.Output.Offset == Register &&
            (Op.Output.Size == sizeof(uint32_t) ||
             Op.Output.Size == TRI.PointerSize))
          return true;
      }
      return false;
    };
    // Prove all successors, with an explicit postorder stack. A visited node
    // is reusable only after its whole suffix was proved; an active node is a
    // cycle that could retain the input indefinitely.
    std::vector<uint8_t> State(OriginalBlocks.size());
    std::vector<std::pair<size_t, bool>> Work{{0, false}};
    bool Safe = true;
    while (Safe && !Work.empty()) {
      const auto [Index, Finished] = Work.back();
      Work.pop_back();
      if (Finished) {
        State[Index] = 2;
        continue;
      }
      if (State[Index] == 2)
        continue;
      if (State[Index] == 1) {
        Safe = false;
        break;
      }
      State[Index] = 1;
      const LowBlock &Block = OriginalBlocks[Index];
      const auto Destroyed = DestroysInBlock(Block);
      if (!Destroyed || (Index && Block.Preds.empty())) {
        Safe = false;
        break;
      }
      if (*Destroyed) {
        State[Index] = 2;
        continue;
      }
      if (Block.Succs.size() > Budget)
        return Result;
      Budget -= Block.Succs.size();
      std::set<size_t> Expected;
      const auto Include = [&](va_t Address) {
        const auto At = ByAddress.find(Address);
        if (At == ByAddress.end())
          return false;
        Expected.insert(At->second);
        return true;
      };
      const LowOp &Last = Block.Ops.back();
      if (Last.Opcode == NdOp::BRANCH || Last.Opcode == NdOp::COND_BR)
        Safe = Include(Last.Inputs[0].Offset);
      if (Last.Opcode != NdOp::BRANCH)
        Safe &= Include(Block.EndAddr);
      std::set<size_t> Actual;
      for (int Id : Block.Succs) {
        const auto At = ById.find(Id);
        if (At == ById.end() ||
            !llvm::is_contained(OriginalBlocks[At->second].Preds, Block.Id) ||
            !Actual.insert(At->second).second) {
          Safe = false;
          break;
        }
      }
      if (!Safe || Expected.empty() || Actual != Expected) {
        Safe = false;
        break;
      }
      Work.emplace_back(Index, true);
      for (size_t Next : Actual)
        Work.emplace_back(Next, false);
    }
    if (Safe)
      Result.insert(P);
  }
  return Result;
}

std::set<unsigned>
unobservedSourceStackParameters(const MedFunc &Func,
                                llvm::ArrayRef<LowBlock> OriginalBlocks,
                                const std::set<va_t> &DeclaredCallees,
                                size_t &Budget, const BinaryImage *Image) {
  return unobservedSourceStackParametersDeclaredBy(
      Func, OriginalBlocks,
      [&](va_t Target) { return DeclaredCallees.count(Target) != 0; }, Budget,
      Image);
}

std::set<unsigned> unobservedSourceStackParametersDeclaredBy(
    const MedFunc &Func, llvm::ArrayRef<LowBlock> OriginalBlocks,
    llvm::function_ref<bool(va_t)> Declared, size_t &Budget,
    const BinaryImage *Image) {
  if (!hasSourceRegisterInputBody(Func) || OriginalBlocks.empty() ||
      OriginalBlocks.front().StartAddr != Func.Entry ||
      !OriginalBlocks.front().Preds.empty() ||
      !Func.FPParamScalarBytes.empty() || Func.DoesNotReturn ||
      Func.Params.size() > limits::ir::kMaxSourceABIParameters)
    return {};
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto Layout = TRI.integerArgumentLayout(BinaryFormat::COFF);
  if (Func.Params.size() <= Layout.Registers.size())
    return {};
  using Occurrence = std::pair<va_t, int>;
  std::map<Occurrence, const MedOp *> Calls;
  for (const auto &Block : Func.Blocks) {
    if (!Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty() ||
        (&Block != &Func.Blocks.front() && Block.Preds.empty()))
      return {};
    for (const auto &Phi : Block.Phis) {
      if (!Budget || Phi.ExceptionalEntry)
        return {};
      --Budget;
    }
    for (const auto &Op : Block.Ops) {
      if (!Budget)
        return {};
      --Budget;
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        if (Op.OriginSeq < 0 ||
            !Calls.emplace(Occurrence{Op.Addr, Op.OriginSeq}, &Op).second)
          return {};
      }
    }
  }
  // Bind every original edge to its instruction target or fallthrough. A
  // missing arm, independent entry or overlapping block cannot prove absence
  // of a stack read. Block order is not control flow.
  std::map<int, size_t> ById;
  std::map<va_t, size_t> ByAddress;
  std::set<std::pair<int, int>> Incoming, Outgoing;
  for (size_t I = 0; I < OriginalBlocks.size(); ++I) {
    const auto &Block = OriginalBlocks[I];
    const size_t Cost = 1 + Block.Preds.size() + Block.Succs.size();
    if (Cost > Budget)
      return {};
    Budget -= Cost;
    if (Block.Ops.empty() || Block.Ops.front().Addr != Block.StartAddr ||
        Block.EndAddr <= Block.StartAddr || !Block.ExceptionalPreds.empty() ||
        !Block.ExceptionalSuccs.empty() || (I && Block.Preds.empty()) ||
        !ById.emplace(Block.Id, I).second ||
        !ByAddress.emplace(Block.StartAddr, I).second)
      return {};
    for (int Pred : Block.Preds)
      if (!Incoming.emplace(Pred, Block.Id).second)
        return {};
    for (int Succ : Block.Succs)
      if (!Outgoing.emplace(Block.Id, Succ).second)
        return {};
  }
  if (Incoming != Outgoing)
    return {};
  va_t PreviousEnd = 0;
  std::vector<std::vector<size_t>> Successors(OriginalBlocks.size());
  for (const auto &[Address, Index] : ByAddress) {
    const auto &Block = OriginalBlocks[Index];
    if (Address < PreviousEnd)
      return {};
    PreviousEnd = Block.EndAddr;
    std::set<size_t> Expected, Actual;
    const auto Include = [&](va_t Target) {
      const auto At = ByAddress.find(Target);
      if (At == ByAddress.end())
        return false;
      Expected.insert(At->second);
      return true;
    };
    const auto &Last = Block.Ops.back();
    if (Last.Opcode == NdOp::BRANCH || Last.Opcode == NdOp::COND_BR) {
      if (Last.NumInputs != (Last.Opcode == NdOp::COND_BR ? 2 : 1) ||
          !Last.Inputs[0].isConst() || !Include(Last.Inputs[0].Offset))
        return {};
    }
    if (Last.Opcode != NdOp::BRANCH && Last.Opcode != NdOp::RETURN &&
        !Include(Block.EndAddr))
      return {};
    for (int Id : Block.Succs) {
      const auto At = ById.find(Id);
      if (At == ById.end())
        return {};
      Actual.insert(At->second);
    }
    if (Actual != Expected)
      return {};
    Successors[Index].assign(Actual.begin(), Actual.end());
  }
  // An opaque suffix below may end an input query early. Check connectivity
  // first so that such a cut cannot hide an independent unreachable cycle.
  std::vector<bool> Reachable(OriginalBlocks.size());
  std::vector<size_t> PendingBlocks{0};
  Reachable[0] = true;
  while (!PendingBlocks.empty()) {
    const size_t Index = PendingBlocks.back();
    PendingBlocks.pop_back();
    if (1 + Successors[Index].size() > Budget)
      return {};
    Budget -= 1 + Successors[Index].size();
    for (size_t Next : Successors[Index])
      if (!Reachable[Next]) {
        Reachable[Next] = true;
        PendingBlocks.push_back(Next);
      }
  }
  if (llvm::is_contained(Reachable, false))
    return {};
  // Track exact frame coordinates in physical GPRs as well as instruction
  // temporaries. Byte taint survives partial definitions and disagreeing joins;
  // neither a lost coordinate nor an unread source value proves nonescape.
  struct FrameValue {
    std::optional<int64_t> Offset;
    uint16_t Bytes = 0;
    bool Derived = false;
    std::optional<NdVar> ImageAddress;
  };
  struct FrameAlias {
    std::optional<int64_t> Offset;
    uint16_t TaintedBytes = 0;
  };
  struct FrameState {
    int64_t Stack = 0;
    std::set<uint64_t> Flags;
    std::map<uint64_t, FrameAlias> Registers;
    std::vector<uint8_t> LiveBytes;
  };
  std::vector<std::optional<FrameState>> Entries(OriginalBlocks.size());
  const size_t StackParameters = Func.Params.size() - Layout.Registers.size();
  const uint8_t AllBytes = (uint16_t{1} << Layout.SlotBytes) - 1;
  Entries[0] =
      FrameState{0, {}, {}, std::vector<uint8_t>(StackParameters, AllBytes)};
  std::vector<size_t> Work{0};
  std::set<unsigned> MemoryObserved;
  bool CutAtObserver = false;
  std::map<Occurrence, const LowOp *> MatchedCalls;
  bool Bounded = true;
  while (!Work.empty()) {
    const size_t Index = Work.back();
    Work.pop_back();
    const auto &Block = OriginalBlocks[Index];
    const size_t StateCost = 1 + Entries[Index]->Flags.size() +
                             Entries[Index]->Registers.size() + StackParameters;
    if (StateCost > Budget)
      return {};
    Budget -= StateCost;
    int64_t Stack = Entries[Index]->Stack;
    auto FrameFlags = Entries[Index]->Flags;
    auto Registers = Entries[Index]->Registers;
    auto LiveBytes = Entries[Index]->LiveBytes;
    std::map<uint64_t, FrameValue> Temps;
    va_t Instruction = InvalidVA;
    // Keep nonoverlapping temporary intervals. A subrange read still carries
    // frame taint; a partial write cannot retain the old exact address.
    const auto FirstOverlap = [&](const NdVar &V) {
      auto At = Temps.lower_bound(V.Offset);
      if (At != Temps.begin()) {
        auto Before = At;
        --Before;
        if (V.Offset - Before->first < Before->second.Bytes)
          At = Before;
      }
      return At;
    };
    const auto Read = [&](const NdVar &V) -> FrameValue {
      if (V.isConst() && V.Size == TRI.PointerSize &&
          isExactAddressProvenance(V.Provenance))
        return {std::nullopt, V.Size, false, V};
      if (V.isReg() && V.Offset == TRI.StackPointer)
        return {V.Size == TRI.PointerSize ? std::optional(Stack) : std::nullopt,
                V.Size, true};
      if (V.isReg() && FrameFlags.count(V.Offset))
        return {std::nullopt, V.Size, true};
      if (V.isReg())
        if (const auto Family = gprFamilyOf(Arch::X64, V.Offset)) {
          const uint64_t Base = *Family * TRI.PointerSize;
          const unsigned Byte = V.Offset - Base;
          if (!V.Size || V.Size > TRI.PointerSize - Byte) {
            Bounded = false;
            return {};
          }
          if (Base == TRI.StackPointer)
            return {std::nullopt, V.Size, true};
          if (const auto At = Registers.find(Base); At != Registers.end()) {
            const uint16_t Mask = ((uint16_t{1} << V.Size) - 1) << Byte;
            return {V.Size == TRI.PointerSize ? At->second.Offset
                                              : std::nullopt,
                    V.Size, bool(At->second.TaintedBytes & Mask)};
          }
        }
      FrameValue Value;
      if (V.isTemp())
        for (auto At = FirstOverlap(V);
             At != Temps.end() &&
             (At->first < V.Offset || At->first - V.Offset < V.Size);
             ++At) {
          if (!Budget) {
            Bounded = false;
            return {};
          }
          --Budget;
          Value.Derived |= At->second.Derived;
          if (At->first == V.Offset && At->second.Bytes == V.Size) {
            Value.Offset = At->second.Offset;
            Value.ImageAddress = At->second.ImageAddress;
          }
        }
      return Value;
    };
    // The address of a parameter slot can be read after its original bytes
    // have been destroyed. Track entry contents, not the lifetime of storage.
    // Unknown observers end this path for every still-live byte; completed
    // overwrites remain valid facts even when the suffix is opaque.
    const auto Access = [&](int64_t Begin, int64_t End, bool Write) {
      const int64_t Limit =
          Layout.EntryStackBase + StackParameters * Layout.SlotBytes;
      if (End <= Layout.EntryStackBase || Begin >= Limit)
        return true;
      const size_t First = (std::max(Begin, int64_t(Layout.EntryStackBase)) -
                            Layout.EntryStackBase) /
                           Layout.SlotBytes;
      const size_t Last = (std::min(End, Limit) - Layout.EntryStackBase +
                           Layout.SlotBytes - 1) /
                          Layout.SlotBytes;
      if (Last - First > Budget) {
        Budget = 0;
        return false;
      }
      Budget -= Last - First;
      for (size_t P = First; P < Last; ++P) {
        const int64_t Offset = Layout.EntryStackBase + P * Layout.SlotBytes;
        uint8_t Mask = 0;
        for (unsigned Byte = 0; Byte < Layout.SlotBytes; ++Byte)
          if (Begin <= Offset + Byte && Offset + Byte < End)
            Mask |= uint8_t{1} << Byte;
        if (Write)
          LiveBytes[P] &= ~Mask;
        else if (LiveBytes[P] & Mask)
          MemoryObserved.insert(Layout.Registers.size() + P);
      }
      return true;
    };
    const auto Transfer = [&]() -> bool {
      for (const auto &Op : Block.Ops) {
        if (!Budget || Op.Addr < Block.StartAddr || Op.Addr >= Block.EndAddr)
          return false;
        --Budget;
        if (Op.Addr != Instruction) {
          Temps.clear();
          Instruction = Op.Addr;
        }
        if (Op.MemoryOrdering != NdMemoryOrdering::None ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          return false;
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
          const auto At = Calls.find({Op.Addr, Op.Seq});
          if (Op.NumInputs != 1 || !Op.Inputs[0].isConst() || At == Calls.end())
            return false;
          const auto &Call = *At->second;
          if (Call.Opcode != Op.Opcode || !Call.NumInputs ||
              !Call.Inputs[0].isConst() ||
              Call.Inputs[0].ConstVal != Op.Inputs[0].Offset ||
              !Declared(Op.Inputs[0].Offset) || Call.SourceCallHint ||
              Call.IsTailCall || Call.DoesNotReturn ||
              Call.CalleeStackArgs < 0 || Call.CalleeVectorArgs != 0 ||
              Call.CalleeVectorSlots || Stack > 0)
            return false;
          const int64_t Arguments = std::max<int64_t>(
              int64_t(Call.CalleeStackArgs) - int64_t(Layout.Registers.size()),
              0);
          const auto End = detail::checkedAffineOffset(
              Stack, Layout.CallStackBase + Arguments * Layout.SlotBytes);
          if (!End)
            return false;
          // Declared callees own their outgoing argument/home area and storage
          // below call SP. A shallow frame can expose incoming slots to that
          // area.
          if (!Access(std::min<int64_t>(Stack, 0), *End, false))
            return false;
          const auto [Matched, New] =
              MatchedCalls.emplace(Occurrence{Op.Addr, Op.Seq}, &Op);
          if (!New && Matched->second != &Op)
            return false;
          // Authenticate every implicit register observer at this exact call.
          // A may-write summary or the CALL result operand cannot erase an old
          // pointer on a preserving path. Clobbers lose their coordinate but
          // retain possible taint until an original full definition.
          const auto Unread = Func.CallUnreadRegisters.find(Call.CallSiteId);
          for (auto &[Register, Alias] : Registers) {
            if (!Budget)
              return false;
            --Budget;
            if (TRI.isReturnReg(Register) || TRI.isReturnControlReg(Register) ||
                llvm::is_contained(TRI.IntReturnRegs, Register) ||
                !Call.CallSiteId || Unread == Func.CallUnreadRegisters.end() ||
                Unread->second.Instruction != Op.Addr ||
                Unread->second.OriginSeq != Op.Seq ||
                Unread->second.Target != Op.Inputs[0].Offset ||
                !callPreservesRegisterBytes(Arch::X64, Unread->second.Families,
                                            Register, TRI.PointerSize))
              return false;
            if (!callPreservesRegisterBytes(Arch::X64, Call.CallPreservedGPRs,
                                            Register, TRI.PointerSize))
              Alias.Offset.reset();
          }
          // Calls do not prove destruction of frame-derived flags either.
          continue;
        }
        if (Op.Opcode == NdOp::RETURN) {
          if (&Op != &Block.Ops.back() || Stack || !Registers.empty() ||
              Op.NumInputs != 1 ||
              Op.Inputs[0] != NdVar::reg(TRI.IntReturnReg, TRI.PointerSize))
            return false;
          continue;
        }
        FrameValue Value;
        for (unsigned K = 0; K < Op.NumInputs; ++K)
          Value.Derived |= Read(Op.Inputs[K]).Derived;
        if (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) {
          if (&Op != &Block.Ops.back() || Value.Derived)
            return false;
          continue;
        }
        if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) {
          if (Op.NumInputs != (Op.Opcode == NdOp::LOAD ? 1 : 2))
            return false;
          const auto Pointer = Read(Op.Inputs[0]);
          const auto Address = Pointer.Offset;
          const auto Bytes =
              Op.Opcode == NdOp::LOAD ? Op.Output.Size : Op.Inputs[1].Size;
          const auto End = Address
                               ? detail::checkedAffineOffset(*Address, Bytes)
                               : std::nullopt;
          const auto &ImageAddress = Pointer.ImageAddress;
          const bool ImageRead =
              Op.Opcode == NdOp::LOAD && Image && ImageAddress &&
              Op.Inputs[0].Size == TRI.PointerSize &&
              isCompleteSourceImageAccess(*Image, ImageAddress->Offset,
                                          ImageAddress->Provenance,
                                          ImageAddress->AddressOwnerVA, Bytes);
          if (!ImageRead &&
              (!Address || !Bytes || !End ||
               (Op.Opcode == NdOp::STORE && Read(Op.Inputs[1]).Derived)))
            return false;
          if (!ImageRead && !Access(*Address, *End, Op.Opcode == NdOp::STORE))
            return false;
          if (Op.Opcode == NdOp::STORE)
            continue;
          // A mapped object read remains an actual memory effect. Its loaded
          // bits do not inherit the address's provenance or a frame coordinate.
          Value.Derived = false;
        } else if (!isSpillScalarStep(Op.Opcode)) {
          return false;
        } else if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
                   Op.Output.Size == Op.Inputs[0].Size) {
          const auto Input = Read(Op.Inputs[0]);
          Value.Offset = Input.Offset;
          Value.ImageAddress = Input.ImageAddress;
        } else if ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
                   Op.NumInputs == 2 && Op.Output.Size == TRI.PointerSize &&
                   Op.Inputs[1].isConst()) {
          const auto Input = Read(Op.Inputs[0]);
          if (const auto Base = Input.Offset)
            Value.Offset = detail::checkedAffineOffset(
                *Base, static_cast<int64_t>(Op.Inputs[1].Offset),
                Op.Opcode == NdOp::INT_SUB);
          const auto &Base = Input.ImageAddress;
          if (Base && Op.Inputs[0].Size == TRI.PointerSize &&
              Op.Inputs[1].Size == TRI.PointerSize &&
              Op.Inputs[1].Provenance == ConstantAddressProvenance::Scalar)
            if (const auto Address = detail::checkedAffineOffset(
                    static_cast<int64_t>(Base->Offset),
                    static_cast<int64_t>(Op.Inputs[1].Offset),
                    Op.Opcode == NdOp::INT_SUB)) {
              Value.ImageAddress = *Base;
              Value.ImageAddress->Offset = static_cast<uint64_t>(*Address);
            }
        }
        Value.Bytes = Op.Output.Size;
        if (Op.Output.isReg()) {
          if (Op.Output.Offset == TRI.StackPointer) {
            if (Op.Output.Size != TRI.PointerSize || !Value.Offset)
              return false;
            Stack = *Value.Offset;
          } else if (TRI.isFlag(Op.Output.Offset, Op.Output.Size)) {
            if (Value.Derived)
              FrameFlags.insert(Op.Output.Offset);
            else
              FrameFlags.erase(Op.Output.Offset);
          } else if (const auto Family =
                         gprFamilyOf(Arch::X64, Op.Output.Offset)) {
            const uint64_t Base = *Family * TRI.PointerSize;
            const unsigned Byte = Op.Output.Offset - Base;
            if (Base == TRI.StackPointer || !Op.Output.Size ||
                Op.Output.Size > TRI.PointerSize - Byte ||
                (Value.Derived &&
                 (Op.Output.Size != TRI.PointerSize || !Value.Offset)))
              return false;
            const uint16_t Mask = ((uint16_t{1} << Op.Output.Size) - 1) << Byte;
            auto &Alias = Registers[Base];
            Alias.TaintedBytes &= ~Mask;
            if (Value.Derived)
              Alias.TaintedBytes |= Mask;
            Alias.Offset =
                Op.Output.Size == TRI.PointerSize ? Value.Offset : std::nullopt;
            if (!Alias.TaintedBytes)
              Registers.erase(Base);
          } else if (Value.Derived) {
            return false;
          }
        } else if (Op.Output.isTemp()) {
          for (auto At = FirstOverlap(Op.Output);
               At != Temps.end() &&
               (At->first < Op.Output.Offset ||
                At->first - Op.Output.Offset < Op.Output.Size);) {
            if (!Budget)
              return false;
            --Budget;
            if (At->second.Derived &&
                (At->first < Op.Output.Offset ||
                 At->second.Bytes >
                     Op.Output.Size - (At->first - Op.Output.Offset)))
              return false;
            At = Temps.erase(At);
          }
          Temps.emplace(Op.Output.Offset, Value);
        } else if (Value.Derived) {
          return false;
        }
      }
      return true;
    };
    if (!Transfer()) {
      if (StackParameters > Budget)
        return {};
      Budget -= StackParameters;
      CutAtObserver = true;
      for (size_t P = 0; P < StackParameters; ++P)
        if (LiveBytes[P])
          MemoryObserved.insert(Layout.Registers.size() + P);
      continue;
    }
    // SP coordinates must agree. GPR coordinates survive only identical
    // incoming facts; byte/flag taint is a union. Revisit a join when either
    // its taint grows or its exact coordinate is lost, including loop edges.
    for (size_t Next : Successors[Index]) {
      const size_t Cost =
          1 + FrameFlags.size() + Registers.size() +
          (Entries[Next] ? Entries[Next]->Registers.size() : 0) +
          StackParameters;
      if (Cost > Budget)
        return {};
      Budget -= Cost;
      auto &Entry = Entries[Next];
      if (!Entry) {
        Entry = FrameState{Stack, FrameFlags, Registers, LiveBytes};
        Work.push_back(Next);
        continue;
      }
      if (Entry->Stack != Stack)
        return {};
      bool Changed = false;
      for (size_t P = 0; P < StackParameters; ++P) {
        const uint8_t Combined = Entry->LiveBytes[P] | LiveBytes[P];
        Changed |= Combined != Entry->LiveBytes[P];
        Entry->LiveBytes[P] = Combined;
      }
      for (uint64_t Flag : FrameFlags)
        Changed |= Entry->Flags.insert(Flag).second;
      for (auto &[Register, Alias] : Entry->Registers) {
        const auto At = Registers.find(Register);
        if (Alias.Offset &&
            (At == Registers.end() || Alias.Offset != At->second.Offset)) {
          Alias.Offset.reset();
          Changed = true;
        }
      }
      for (const auto &[Register, Alias] : Registers) {
        auto &Joined = Entry->Registers[Register];
        const uint16_t Combined = Joined.TaintedBytes | Alias.TaintedBytes;
        Changed |= Combined != Joined.TaintedBytes;
        Joined.TaintedBytes = Combined;
      }
      if (Changed)
        Work.push_back(Next);
    }
  }
  if (!Bounded || (!CutAtObserver && MatchedCalls.size() != Calls.size()))
    return {};
  std::set<unsigned> Observed;
  const auto Observe = [&](const MedVar &Value) {
    if (!Budget)
      return false;
    --Budget;
    if (Value.Kind == MedVar::Param && Value.Id >= 0)
      Observed.insert(unsigned(Value.Id));
    return true;
  };
  for (const auto &Block : Func.Blocks) {
    for (const auto &Phi : Block.Phis)
      for (const auto &[Pred, Value] : Phi.Args)
        if (!Observe(Value))
          return {};
    for (const auto &Op : Block.Ops)
      for (unsigned K = 0; K < Op.NumInputs; ++K)
        if (!Observe(Op.Inputs[K]))
          return {};
  }
  for (const auto &Call : Func.CallInfos)
    for (const auto &Arg : Call.Args)
      if (!Observe(Arg))
        return {};
  for (const auto &Clobber : Func.CallClobbers)
    if (!Observe(Clobber.Value) || !Observe(Clobber.PreservedInput))
      return {};
  std::set<unsigned> Result;
  for (unsigned P = Layout.Registers.size(); P < Func.Params.size(); ++P) {
    if (Func.Params[P].Kind != MedVar::Param || Func.Params[P].Id != int(P) ||
        Func.Params[P].RegOff != kNoParamReg || Observed.count(P) ||
        MemoryObserved.count(P))
      continue;
    Result.insert(P);
  }
  return Result;
}

namespace {
/// What sourceRegisterParameterReads reads of a body before its callees'
/// facts: the work each block charges, the first block that makes the read
/// give nothing (Costs.size() for none), and the body's blocks, block
/// starts and values up to that block.  It depends on the body alone.
struct SourceRegisterBody {
  std::vector<size_t> Costs;
  size_t FirstRefused = 0;
  std::map<int, const MedBlock *> Blocks;
  std::set<va_t> Entries;
  /// Each value's first definition, by key.
  std::vector<std::pair<ValueKey, const MedVar *>> Values;

  explicit SourceRegisterBody(const MedFunc &Func)
      : FirstRefused(Func.Blocks.size()) {
    for (size_t B = 0; B < Func.Blocks.size(); ++B) {
      const MedBlock &Block = Func.Blocks[B];
      Costs.push_back(1 + Block.Ops.size() + Block.Phis.size());
      if (FirstRefused == Func.Blocks.size() && !index(Func, Block))
        FirstRefused = B;
    }
    // A definition met again keeps the first, as a map's emplace would.
    std::stable_sort(
        Values.begin(), Values.end(),
        [](const auto &A, const auto &B) { return A.first < B.first; });
    Values.erase(std::unique(Values.begin(), Values.end(),
                             [](const auto &A, const auto &B) {
                               return A.first == B.first;
                             }),
                 Values.end());
    Values.shrink_to_fit();
  }
  /// The first definition of the value \p Key names, or null.
  const MedVar *value(const ValueKey &Key) const {
    const auto At = std::lower_bound(
        Values.begin(), Values.end(), Key,
        [](const auto &Entry, const ValueKey &K) { return Entry.first < K; });
    return At != Values.end() && At->first == Key ? At->second : nullptr;
  }

private:
  /// Indexes \p Block; false where the read gives nothing at it.
  bool index(const MedFunc &Func, const MedBlock &Block) {
    if (!Block.ExceptionalSuccs.empty() || !Block.ExceptionalPreds.empty())
      return false;
    if (!Blocks.emplace(Block.Id, &Block).second ||
        (Block.Id != Func.Blocks.front().Id && Block.Preds.empty()))
      return false;
    Entries.insert(Block.StartAddr);
    for (const auto &Phi : Block.Phis) {
      if (Phi.ExceptionalEntry ||
          llvm::any_of(Phi.Args, [&](const auto &Input) {
            return Input.second.Size != Phi.Output.Size;
          }))
        return false;
      Values.emplace_back(keyOf(Phi.Output), &Phi.Output);
    }
    for (const auto &Op : Block.Ops)
      if (!Op.Output.isConst() && Op.Output.Size)
        Values.emplace_back(keyOf(Op.Output), &Op.Output);
    return true;
  }
};
} // namespace

struct MedValueReads {
  explicit MedValueReads(const MedFunc &Func)
      : Reads(Func, ValueReads::CallInputs::SeparateWidthProof), Body(Func) {}
  const ValueReads Reads;
  const SourceRegisterBody Body;
};

std::shared_ptr<const MedValueReads> valueReadsOf(const MedFunc &Func) {
  if (!hasSourceRegisterInputBody(Func))
    return nullptr;
  return std::make_shared<const MedValueReads>(Func);
}

size_t valueReadsBytes(const MedValueReads &Index) {
  // A tree node holds its colour, three links and the element.
  constexpr size_t Node = 4 * sizeof(void *);
  const ValueReads &Reads = Index.Reads;
  size_t Bytes = sizeof(MedValueReads);
  // The tables' buckets, and the readers that outgrew their inline slots.
  const auto Spilled = [](const auto &List) {
    using Element = typename std::decay_t<decltype(List)>::value_type;
    return List.capacity() > 2 ? List.capacity() * sizeof(Element) : 0;
  };
  Bytes += Reads.Ops.getMemorySize() + Reads.PhiOutputs.getMemorySize() +
           Reads.Others.getMemorySize() + Reads.ImplicitReads.getMemorySize();
  for (const auto &Entry : Reads.Ops)
    Bytes += Spilled(Entry.second);
  for (const auto &Entry : Reads.PhiOutputs)
    Bytes += Spilled(Entry.second);
  const SourceRegisterBody &Body = Index.Body;
  Bytes += Body.Costs.capacity() * sizeof(size_t) +
           Body.Blocks.size() * (Node + sizeof(int) + sizeof(void *)) +
           Body.Entries.size() * (Node + sizeof(va_t)) +
           Body.Values.capacity() * sizeof(Body.Values.front());
  return Bytes;
}

SourceRegisterParameterReads sourceRegisterParameterReads(
    const MedFunc &Func, const SourceCalleeParameterReads &Callees,
    size_t &Budget, const SourceCalleeParameterOverwrites &Overwrites,
    const MedValueReads *Index) {
  SourceRegisterParameterReads Result;
  if (!Budget || !hasSourceRegisterInputBody(Func))
    return Result;
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto Layout = TRI.integerArgumentLayout(BinaryFormat::COFF);
  // The body's indexes, read once with the index where there is one.  Each
  // block charges its work before it is read, as it is read.
  std::optional<SourceRegisterBody> OwnBody;
  const SourceRegisterBody &Body = Index ? Index->Body : OwnBody.emplace(Func);
  for (size_t B = 0; B < Body.Costs.size(); ++B) {
    if (Body.Costs[B] > Budget)
      return Result;
    Budget -= Body.Costs[B];
    if (B == Body.FirstRefused)
      return Result;
  }
  const std::map<int, const MedBlock *> &Blocks = Body.Blocks;
  const std::set<va_t> &Entries = Body.Entries;
  std::map<const MedOp *, const MedCallInfo *> Calls;
  std::map<ValueKey, uint16_t> CallReads;
  for (const auto &Call : Func.CallInfos) {
    const auto Block = Blocks.find(Call.BlockId);
    const MedOp *Op = nullptr;
    if (Block != Blocks.end() && Call.OpIdx >= 0 &&
        size_t(Call.OpIdx) < Block->second->Ops.size()) {
      const auto &Candidate = Block->second->Ops[Call.OpIdx];
      if (!Call.IsIndirect && !Call.SourceCallHint &&
          !Call.ArgumentsInCalleeRegisterOrder &&
          Candidate.Opcode == NdOp::CALL && Candidate.NumInputs &&
          Candidate.Inputs[0].isConst() && !Candidate.SourceCallHint &&
          Candidate.Inputs[0].ConstVal == Call.TargetAddr)
        Op = &Candidate;
    }
    if (Block != Blocks.end() && Call.OpIdx >= 0 &&
        size_t(Call.OpIdx) < Block->second->Ops.size())
      if (!Calls.emplace(&Block->second->Ops[Call.OpIdx], Op ? &Call : nullptr)
               .second)
        return Result;
    const auto Callee = Op ? Callees.find(Call.TargetAddr) : Callees.end();
    for (unsigned P = 0; P < Call.Args.size(); ++P) {
      const auto &Argument = Call.Args[P];
      if (Argument.isConst())
        continue;
      uint16_t Bytes = Argument.Size;
      if (Callee != Callees.end())
        if (const auto At = Callee->second.find(P); At != Callee->second.end())
          Bytes = std::min(Bytes, At->second);
      auto &Read = CallReads[keyOf(Argument)];
      Read = std::max(Read, Bytes);
    }
  }
  const auto SourceRead = [&](const MedOp &Op,
                              unsigned P) -> std::optional<uint16_t> {
    const auto Call = Calls.find(&Op);
    if (Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst() ||
        Op.SourceCallHint || (Call != Calls.end() && !Call->second))
      return std::nullopt;
    const auto Callee = Callees.find(Op.Inputs[0].ConstVal);
    if (Callee == Callees.end())
      return std::nullopt;
    const auto Read = Callee->second.find(P);
    return Read == Callee->second.end() ? std::nullopt
                                        : std::optional(Read->second);
  };
  std::optional<ValueReads> Own;
  const ValueReads &Reads =
      Index ? Index->Reads
            : Own.emplace(Func, ValueReads::CallInputs::SeparateWidthProof);
  for (unsigned P = 0; P < Func.Params.size() && P < Layout.Registers.size();
       ++P) {
    const uint64_t Register = Layout.Registers[P];
    if (Func.Params[P].RegOff != Register || !Func.Params[P].Size ||
        Func.Params[P].Size > TRI.PointerSize)
      continue;
    for (uint16_t Prefix : {0, 1, 2, 4}) {
      // The caller can pass a full register even when the callee's recovered
      // parameter is already a byte or a word. Prove that width too: the
      // physical-register walk below still checks implicit call observers.
      if (Prefix > Func.Params[P].Size)
        break;
      std::set<ValueKey> Aliases;
      std::vector<ValueKey> Pending;
      bool Seeded = false, NarrowSeed = false;
      for (const auto &Op : Func.Blocks.front().Ops) {
        if (Op.Opcode != NdOp::COPY)
          break;
        if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == Register &&
            Op.NumInputs == 1 && Op.Inputs[0].Kind == MedVar::Reg &&
            Op.Inputs[0].RegOff == Register && Op.Inputs[0].SSAVer == 0 &&
            Op.Output.Size == Op.Inputs[0].Size) {
          Seeded = true;
          if (Op.Output.Size <= Prefix) {
            NarrowSeed = true;
            continue;
          }
          Pending.push_back(keyOf(Op.Inputs[0]));
          Pending.push_back(keyOf(Op.Output));
        }
      }
      bool Safe = Seeded, Saved = false;
      const auto Follow = [&](ValueKey Key) {
        const MedVar *Defined = Body.value(Key);
        if (!Defined)
          return false;
        const MedVar &Value = *Defined;
        if (Value.Size <= Prefix)
          return true;
        // Moving an incoming value to another physical register can make it an
        // implicit argument there. Only this register and temporaries qualify.
        if (Value.Kind != MedVar::Temp &&
            (Value.Kind != MedVar::Reg || Value.RegOff != Register))
          return false;
        Pending.push_back(Key);
        return true;
      };
      while (Safe && !Pending.empty()) {
        if (!Budget)
          return Result;
        --Budget;
        const ValueKey Key = Pending.back();
        Pending.pop_back();
        if (!Aliases.insert(Key).second)
          continue;
        if (const auto At = CallReads.find(Key);
            At != CallReads.end() && At->second > Prefix) {
          Safe = false;
          break;
        }
        if (Reads.ImplicitReads.count(Key)) {
          Safe = false;
          break;
        }
        if (const auto At = Reads.Ops.find(Key); At != Reads.Ops.end())
          for (const MedOp *Use : At->second) {
            if (!Budget)
              return Result;
            --Budget;
            if (Use->Opcode == NdOp::STORE && Use->PrologueSave &&
                Use->NumInputs == 2 && keyOf(Use->Inputs[1]) == Key &&
                keyOf(Use->Inputs[0]) != Key) {
              Saved = true;
              continue;
            }
            if (Use->Opcode == NdOp::CALL) {
              const auto Call = Calls.find(Use);
              bool Bound = Call != Calls.end() && Call->second;
              // Omitted conversion bodies retain their original positional
              // call operands. Recovered source bodies use CallInfos instead.
              if (Call == Calls.end()) {
                Bound = Use->NumInputs && Use->Inputs[0].isConst() &&
                        !Use->SourceCallHint;
                for (unsigned K = 1; K < Use->NumInputs; ++K)
                  if (keyOf(Use->Inputs[K]) == Key) {
                    const auto Read = SourceRead(*Use, K - 1);
                    Bound &= Read && *Read <= Prefix;
                  }
              }
              if (Bound) {
                Saved |= SourceRead(*Use, P) == 0;
                continue;
              }
            }
            if (Use->Opcode == NdOp::SUBBYTES && Use->NumInputs == 2 &&
                Use->Inputs[1].isConst() && Use->Inputs[1].ConstVal == 0 &&
                Use->Output.Size <= Prefix &&
                Use->Output.Size <= Use->Inputs[0].Size &&
                Use->MemoryOrdering == NdMemoryOrdering::None &&
                Use->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
                !Use->SourceCallHint && Use->IntrinsicOutputs.empty()) {
              NarrowSeed = true;
              continue;
            }
            if (Use->Opcode != NdOp::COPY || Use->NumInputs != 1 ||
                Use->MemoryOrdering != NdMemoryOrdering::None ||
                Use->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
                Use->SourceCallHint || !Use->IntrinsicOutputs.empty() ||
                Use->Output.Size != Use->Inputs[0].Size ||
                !Follow(keyOf(Use->Output))) {
              Safe = false;
              break;
            }
          }
        if (const auto At = Reads.PhiOutputs.find(Key);
            Safe && At != Reads.PhiOutputs.end()) {
          if (At->second.size() > Budget)
            return Result;
          Budget -= At->second.size();
          for (const auto &Output : At->second)
            if (!Follow(Output)) {
              Safe = false;
              break;
            }
        }
      }
      if (!Safe || (!Saved && !NarrowSeed))
        continue;
      // Source operands do not describe an opaque call's implicit registers.
      // Follow physical liveness on every path, including later setups that
      // restore the entry value. A may-write or partial write cannot kill it.
      std::vector<std::pair<int, bool>> Work{{Func.Blocks.front().Id, true}};
      std::set<std::pair<int, bool>> Seen;
      while (Safe && !Work.empty()) {
        auto [Id, Live] = Work.back();
        Work.pop_back();
        if (!Seen.emplace(Id, Live).second)
          continue;
        const auto At = Blocks.find(Id);
        if (At == Blocks.end()) {
          Safe = false;
          break;
        }
        const MedBlock &Block = *At->second;
        for (const auto &Phi : Block.Phis)
          if (Phi.Output.Kind == MedVar::Reg && Phi.Output.RegOff == Register &&
              Aliases.count(keyOf(Phi.Output)))
            Live = true;
        bool Closed = false;
        for (const auto &Op : Block.Ops) {
          if (!Budget)
            return Result;
          --Budget;
          if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
            // Recovered calls can substitute away a setup COPY. An explicit
            // old operand still reintroduces that input into its physical slot.
            if (P + 1 < Op.NumInputs && Aliases.count(keyOf(Op.Inputs[P + 1])))
              Live = true;
            if (const auto Call = Calls.find(&Op);
                Call != Calls.end() && Call->second &&
                P < Call->second->Args.size() &&
                Aliases.count(keyOf(Call->second->Args[P])))
              Live = true;
            if (!Live)
              continue;
            if (const auto Read = SourceRead(Op, P); Read && *Read <= Prefix) {
              if (const auto At = Overwrites.find(Op.Inputs[0].ConstVal);
                  At != Overwrites.end() && At->second.count(P)) {
                Live = false;
              }
              continue;
            }
            const auto Proof = Func.CallUnreadRegisters.find(Op.CallSiteId);
            if (Proof == Func.CallUnreadRegisters.end() || !Op.CallSiteId ||
                !Op.NumInputs || !Op.Inputs[0].isConst() || Op.SourceCallHint ||
                Op.Addr != Proof->second.Instruction ||
                Op.OriginSeq != Proof->second.OriginSeq ||
                Op.Inputs[0].ConstVal != Proof->second.Target ||
                !callPreservesRegisterBytes(Arch::X64, Proof->second.Families,
                                            Register, TRI.PointerSize)) {
              Safe = false;
              break;
            }
          } else if (Op.Opcode == NdOp::RETURN) {
            Closed = true;
            break;
          } else if (Live && (Op.Opcode == NdOp::INDIR_BR ||
                              (Op.Opcode == NdOp::INTRINSIC &&
                               !isExplicitFlagsTransfer(Op, Arch::X64)))) {
            Safe = false;
            break;
          } else if (Op.Output.Kind == MedVar::Reg &&
                     Op.Output.RegOff == Register) {
            if (Aliases.count(keyOf(Op.Output)))
              Live = true;
            else if (Op.Output.Size >= TRI.PointerSize)
              Live = false;
          } else if (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) {
            if (!Op.NumInputs || !Op.Inputs[0].isConst() ||
                !Entries.count(Op.Inputs[0].ConstVal)) {
              Safe = false;
              break;
            }
          }
        }
        if (!Closed) {
          if (Block.Succs.empty() && Live)
            Safe = false;
          if (Block.Succs.size() > Budget)
            return Result;
          Budget -= Block.Succs.size();
          for (int Successor : Block.Succs)
            Work.emplace_back(Successor, Live);
        }
      }
      if (Safe) {
        Result.emplace(P, Prefix);
        break;
      }
    }
  }
  return Result;
}

std::set<unsigned> unobservedSourceSpillParameters(const MedFunc &Func) {
  size_t Remaining = limits::ir::kSourceEntrySpillWork;
  std::set<unsigned> Result;
  for (const auto &[Parameter, Bytes] :
       sourceRegisterParameterReads(Func, {}, Remaining))
    if (!Bytes)
      Result.insert(Parameter);
  return Result;
}

void replaceKnownSourceCallArguments(
    MedFunc &Func, const SourceCalleeParameterReads &Callees) {
  if (llvm::none_of(Func.CallInfos, [&](const MedCallInfo &Call) {
        const auto At = Callees.find(Call.TargetAddr);
        return !Call.IsIndirect && !Call.SourceCallHint &&
               !Call.ArgumentsInCalleeRegisterOrder && At != Callees.end() &&
               llvm::any_of(At->second, [&](const auto &Read) {
                 return Read.first < Call.Args.size() &&
                        Read.second < Call.Args[Read.first].Size;
               });
      }))
    return;
  std::map<ValueKey, const MedOp *> Definitions;
  std::map<int, const MedBlock *> Blocks;
  for (const auto &Block : Func.Blocks) {
    Blocks.emplace(Block.Id, &Block);
    for (const auto &Op : Block.Ops) {
      if (Op.Output.isConst() || !Op.Output.Size || Op.Output.Id < 0)
        continue;
      auto [At, Added] = Definitions.emplace(keyOf(Op.Output), &Op);
      if (!Added)
        At->second = nullptr;
    }
  }
  size_t Remaining = limits::ir::kSourceEntrySpillWork;
  const auto ConstantPrefix = [&](const MedVar &Value,
                                  uint16_t Bytes) -> std::optional<uint64_t> {
    struct Slice {
      MedVar Value;
      unsigned Offset, Bytes, Destination;
    };
    std::vector<Slice> Pending{{Value, 0, Bytes, 0}};
    std::set<std::tuple<ValueKey, unsigned, unsigned>> Seen;
    uint64_t Constant = 0;
    while (!Pending.empty()) {
      if (!Remaining)
        return std::nullopt;
      --Remaining;
      const auto [V, Offset, Count, Destination] = Pending.back();
      Pending.pop_back();
      if (!V.Size || V.Size > sizeof(uint64_t) || !Count ||
          Offset + Count > V.Size || Destination + Count > sizeof(uint64_t))
        return std::nullopt;
      if (V.isConst()) {
        if (V.Provenance != ConstantAddressProvenance::Scalar &&
            V.Provenance != ConstantAddressProvenance::Unknown)
          return std::nullopt;
        Constant |= ((V.ConstVal >> (8 * Offset)) &
                     llvm::maskTrailingOnes<uint64_t>(8 * Count))
                    << (8 * Destination);
        continue;
      }
      if (!Seen.emplace(keyOf(V), Offset, Count).second)
        return std::nullopt;
      const auto At = Definitions.find(keyOf(V));
      if (At == Definitions.end() || !At->second)
        return std::nullopt;
      const auto &Op = *At->second;
      if (Op.Output.Size != V.Size ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Op.SourceCallHint || !Op.IntrinsicOutputs.empty())
        return std::nullopt;
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          Op.Inputs[0].Size == V.Size) {
        Pending.push_back({Op.Inputs[0], Offset, Count, Destination});
      } else if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
                 Op.Inputs[1].isConst() &&
                 Op.Inputs[1].ConstVal <= Op.Inputs[0].Size &&
                 V.Size <= Op.Inputs[0].Size - Op.Inputs[1].ConstVal) {
        Pending.push_back({Op.Inputs[0],
                           Offset + unsigned(Op.Inputs[1].ConstVal), Count,
                           Destination});
      } else if (Op.Opcode == NdOp::CONCAT && Op.NumInputs == 2 &&
                 Op.Inputs[0].Size + Op.Inputs[1].Size == V.Size) {
        const unsigned Low = Op.Inputs[1].Size;
        const unsigned Taken = Offset < Low ? std::min(Count, Low - Offset) : 0;
        if (Taken)
          Pending.push_back({Op.Inputs[1], Offset, Taken, Destination});
        if (Taken != Count)
          Pending.push_back({Op.Inputs[0], Offset + Taken - Low, Count - Taken,
                             Destination + Taken});
      } else if (Op.Opcode == NdOp::INT_ZEXT && Op.NumInputs == 1 &&
                 Op.Inputs[0].Size <= V.Size) {
        if (Offset < Op.Inputs[0].Size)
          Pending.push_back(
              {Op.Inputs[0], Offset,
               std::min(Count, unsigned(Op.Inputs[0].Size) - Offset),
               Destination});
      } else {
        return std::nullopt;
      }
    }
    return Constant;
  };
  for (auto &Call : Func.CallInfos) {
    if (Call.IsIndirect || Call.SourceCallHint ||
        Call.ArgumentsInCalleeRegisterOrder)
      continue;
    const auto Callee = Callees.find(Call.TargetAddr);
    const auto Block = Blocks.find(Call.BlockId);
    if (Callee == Callees.end() || Block == Blocks.end() || Call.OpIdx < 0 ||
        size_t(Call.OpIdx) >= Block->second->Ops.size())
      continue;
    const auto &Op = Block->second->Ops[Call.OpIdx];
    if (Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst() ||
        Op.SourceCallHint || Op.Inputs[0].ConstVal != Call.TargetAddr)
      continue;
    for (const auto &[P, Bytes] : Callee->second) {
      if (P >= Call.Args.size() || Bytes >= Call.Args[P].Size)
        continue;
      if (const auto Value = Bytes ? ConstantPrefix(Call.Args[P], Bytes)
                                   : std::optional<uint64_t>(0))
        Call.Args[P] = MedVar::makeConst(*Value, Call.Args[P].Size,
                                         ConstantAddressProvenance::Scalar);
    }
  }
}

void markUnobservedBorrowedFrameStores(
    MedFunc &Func, Arch Architecture, BinaryFormat Format,
    const std::map<va_t, const MedFunc *> &Callees) {
  if (Architecture != Arch::X64 || Format != BinaryFormat::COFF ||
      Func.CC != CallingConv::Win64 || Func.SkippedSSA ||
      Func.AnalystStackFrame || Func.SourceParametersBound ||
      Func.EntryKind != StackEntryKind::Call)
    return;
  std::vector<FrameAccess> Loads, Stores;
  frameAccessesOf(Func, Architecture, Format, Func.EntryKind, Loads, Stores);
  const auto Layout =
      getTargetRegInfo(Architecture).integerArgumentLayout(Format);
  const auto Candidate = [&](const FrameAccess &Store) {
    return !Store.Op->PrologueSave && !Store.Op->Inputs[1].isConst() &&
           isPrivateFrameAccess(Func, Layout, Store.Offset, Store.Size);
  };
  if (llvm::none_of(Stores, Candidate))
    return;
  detail::FrameBorrowReads Proof(Architecture, Format, Callees);
  const auto Reads = Proof.frame(Func);
  if (!Reads)
    return;
  std::map<const MedOp *, std::pair<int64_t, uint16_t>> Writes;
  for (const FrameAccess &Store : Stores)
    Writes.emplace(Store.Op, std::pair{Store.Offset, Store.Size});
  for (const FrameAccess &Store : Stores) {
    if (!Candidate(Store))
      continue;
    const auto Read =
        std::partition_point(Reads->begin(), Reads->end(),
                             [&](const detail::FrameBorrowReads::Range &R) {
                               return R.second <= Store.Offset;
                             });
    if (Read == Reads->end() || !Store.overlaps(Read->first, Read->second) ||
        Proof.unreadAfter(Func, *Store.Op, Store.Offset, Store.Size, Writes))
      Store.Op->PrologueSave = true;
  }
}

va_t frameBorrowImport(
    const MedFunc &Func, const BinaryImage &Image, const MedOp &Site,
    llvm::function_ref<const MedOp *(const MedVar &)> Lookup) {
  if (!Site.NumInputs || Image.Imports.empty())
    return 0;
  va_t Target = 0;
  const Import *External = nullptr;
  if (Site.Opcode == NdOp::CALL && Site.Inputs[0].isConst()) {
    Target = Site.Inputs[0].ConstVal;
    External = Image.findImportStubAt(Target);
  } else if (Site.Opcode == NdOp::INDIR_CALL) {
    // A loaded target and the slot address can each reach the call
    // through copies. A partial load or a narrow copy proves neither.
    const unsigned Width = Image.getPointerSize();
    const auto Word = [&](const MedVar &V) -> const MedOp * {
      const auto *Def = Lookup(V);
      if (!Def || Def->Dead || V.Size != Width || Def->Output.Size != Width ||
          !Def->NumInputs || Def->Inputs[0].Size != Width)
        return nullptr;
      return Def;
    };
    if (Site.Inputs[0].Size != Width)
      return 0;
    Target = indirectCallSlot(Func, Site, Word).value_or(0);
    if (!Target)
      return 0;
    External = Image.findImportAt(Target);
    if (External && External->IATAddr != Target)
      return 0;
  }
  if (!External || External->Name.empty() ||
      importCalleeName(Image, Target) != External->Name)
    return 0;
  return Target;
}

std::vector<FrameBorrow>
collectFrameBorrows(const MedFunc &Func, const BinaryImage &Image,
                    const std::map<va_t, const MedFunc *> &Callees) {
  if (Image.Arch != Arch::X64 || Image.abiFormat() != BinaryFormat::COFF ||
      Func.CC != CallingConv::Win64 || Func.SkippedSSA ||
      Func.AnalystStackFrame || Func.EntryKind != StackEntryKind::Call ||
      Func.FrameSize <= 0)
    return {};
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Layout = TRI.integerArgumentLayout(Image.abiFormat());
  const auto Candidate = [](const MedCallInfo &Call) {
    return llvm::any_of(Call.Args,
                        [](const MedVar &V) { return !V.isConst(); });
  };
  if (llvm::none_of(Func.CallInfos, Candidate))
    return {};
  size_t Work = limits::ir::kSourceFrameBorrowWork;
  EntryStackOffsetProof Offsets(Func, Image.Arch, Image.abiFormat(),
                                Func.EntryKind);
  // A recovered argument can still be a reload of a pointer put in a
  // stack slot. Do not treat an unresolved displacement as a non-pointer.
  FrameAddressSet Derived;
  const auto Locate = [&](const MedOp &Op) {
    return privateAccess(Func, Layout, Offsets, Op);
  };
  const bool Complete = traceFrameAddresses(Func, TRI, Locate, Derived, Work,
                                            /*AddressesOnly=*/true);
  llvm::DenseMap<int, const MedBlock *> Blocks;
  for (const MedBlock &Block : Func.Blocks)
    Blocks.try_emplace(Block.Id, &Block);
  std::optional<ValueReads> Reads;
  MedDefinitionIndex Definitions(Func);
  const auto Lookup = [&](const MedVar &V) { return Definitions.find(V); };
  std::vector<FrameBorrow> Borrows(Func.CallInfos.size(), FrameBorrow::None);
  for (const auto &[Index, Call] : llvm::enumerate(Func.CallInfos)) {
    if (!Candidate(Call))
      continue;
    llvm::SmallVector<unsigned, 4> Positions;
    bool Fixed = Complete;
    for (const auto &[I, Arg] : llvm::enumerate(Call.Args)) {
      if (!isFrameAddress(Arg, TRI, Derived))
        continue;
      // The region pass checks where each fixed address starts. A
      // forward-only access from a moving base proves no lower bound.
      Fixed &= Arg.Size == Layout.SlotBytes && Offsets.offset(Arg).has_value();
      Positions.push_back(I);
    }
    if (Fixed && Positions.empty())
      continue;
    const MedBlock *Block = Blocks.lookup(Call.BlockId);
    if (!Fixed || !Block || size_t(Call.OpIdx) >= Block->Ops.size() ||
        Call.ArgumentsInCalleeRegisterOrder || Call.SourceCallHint) {
      Borrows[Index] = FrameBorrow::Unknown;
      continue;
    }
    const MedOp &Site = Block->Ops[Call.OpIdx];
    if (Site.Dead ||
        Site.Opcode != (Call.IsIndirect ? NdOp::INDIR_CALL : NdOp::CALL) ||
        !Site.NumInputs || !Call.TargetAddr ||
        (!Call.IsIndirect && (!Site.Inputs[0].isConst() ||
                              Site.Inputs[0].ConstVal != Call.TargetAddr))) {
      Borrows[Index] = FrameBorrow::Unknown;
      continue;
    }
    // In a whole unit a veneer can itself be listed among the bodies.
    // Its jump forwards the arguments. It isn't another reader of them.
    if (frameBorrowImport(Func, Image, Site, Lookup) == Call.TargetAddr) {
      Borrows[Index] = FrameBorrow::Import;
      continue;
    }
    const auto Body = Callees.find(Call.TargetAddr);
    if (Call.IsIndirect || Body == Callees.end() ||
        Body->second->Entry != Call.TargetAddr) {
      Borrows[Index] = FrameBorrow::Unknown;
      continue;
    }
    if (forwardFrameBorrows(Func, Site, *Body->second, Image, Layout, Positions,
                            Work, Reads)) {
      Borrows[Index] = FrameBorrow::Forward;
      continue;
    }
    // A load before the pointer rules out a forward borrow. It does not
    // in itself observe the low bits of that pointer.
    const auto OnlyMemory = [&](unsigned I) {
      if (Body->second->CC != CallingConv::Win64)
        return false;
      const auto Access = argumentReach(*Body->second, TRI, I, Positions, Work);
      return Access && !Access->ReadsNumber;
    };
    // A pointer that reaches another call normally escapes. The fixed
    // access proof also understands verified void byte transfers.
    const bool Memory =
        llvm::all_of(Positions, OnlyMemory) ||
        detail::fixedTransferBorrow(Func, Call, *Body->second, Image, Positions,
                                    Offsets, Work);
    Borrows[Index] = Memory ? FrameBorrow::Memory : FrameBorrow::Unknown;
  }
  return Borrows;
}

void markUnreadStackArgumentStores(MedFunc &Func, const BinaryImage &Image,
                                   const std::set<va_t> &UserPrototypes) {
  if (Func.CallInfos.empty() || Func.SkippedSSA || Func.AnalystStackFrame ||
      Func.FrameSize <= 0 || Func.EntryKind != StackEntryKind::Call ||
      Func.RegistrationPhysicalFrame || Func.RegistrationSEH4PhysicalFrame ||
      (Func.ExceptionMetadata &&
       (Func.ExceptionMetadata->Personality != ExceptionPersonality::None ||
        Func.ExceptionMetadata->ParseStatus != ExceptionParseStatus::Complete)))
    return;
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Layout = TRI.sourceIntegerArgumentLayout(Image.abiFormat());
  if (!Layout.Registers.empty() || Layout.CallStackBase ||
      Layout.SlotBytes != TRI.PointerSize)
    return;
  const auto Word = Layout.SlotBytes;
  llvm::DenseMap<std::pair<int, int>, const MedCallInfo *> Calls;
  Calls.reserve(Func.CallInfos.size());
  for (const auto &C : Func.CallInfos) {
    if (!C.ArgumentsFromPrototype || C.SourceCallHint ||
        C.StackArgumentSlotBytes != Word ||
        C.StackArgumentOffsets.size() != C.Args.size() ||
        UserPrototypes.count(C.TargetAddr) ||
        !Calls.try_emplace(std::pair{C.BlockId, C.OpIdx}, &C).second)
      return;
  }
  // No frame address may escape through a store. Track derived SSA values
  // through every arm; a stored address will be accepted below only if
  // nobody can read even a part of that store, including via a call.
  size_t Budget = limits::ir::kSourceEntrySpillWork;
  FrameAddressSet Derived;
  std::map<ValueKey, const MedOp *> Definitions;
  if (!collectFrameAddresses(Func, TRI, {}, Derived, Budget))
    return;
  const auto Stacks = sourceCallStackPointers(Func, Image.Arch, Budget);
  const ValueReads Users(Func);
  enum class Use { Load, Store, Borrow, Arguments };
  struct Access {
    Use Kind;
    uint64_t Size;
    MedOp *Op;
    const MedBlock *Block;
  };
  std::vector<MedVar> Addresses;
  std::vector<Access> Accesses;
  std::set<int64_t> Outgoing;
  std::map<int64_t, int64_t> Observed;
  std::vector<FrameAccess> Stores;
  const auto Private = [&](int64_t Offset, uint64_t Bytes) {
    return Offset >= -Func.FrameSize && Offset < 0 && Bytes &&
           Bytes <= static_cast<uint64_t>(-Offset);
  };
  const auto Observe = [&](int64_t At, uint64_t Bytes) {
    auto [It, Inserted] = Observed.try_emplace(At, At + int64_t(Bytes));
    if (!Inserted)
      It->second = std::max(It->second, At + int64_t(Bytes));
  };
  for (auto &Block : Func.Blocks) {
    if (!Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty())
      return;
    const auto Add = [&](const MedVar &Address, uint64_t Bytes, Use Kind,
                         MedOp *Op = nullptr) {
      Addresses.push_back(Address);
      Accesses.push_back({Kind, Bytes, Op, &Block});
    };
    for (auto [Index, Op] : llvm::enumerate(Block.Ops)) {
      if (Op.Dead)
        continue;
      if (Op.Output.Id >= 0 && Op.Output.Size && !Op.Output.isConst())
        Definitions.emplace(keyOf(Op.Output), &Op);
      if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Op.MemoryOrdering != NdMemoryOrdering::None)
        return;
      if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) {
        const bool Load = Op.Opcode == NdOp::LOAD;
        if (Op.NumInputs != (Load ? 1 : 2))
          return;
        const auto &Address = Op.Inputs[0];
        const auto Size = Load ? Op.Output.Size : Op.Inputs[1].Size;
        // A fixed import slot is not in the caller's private stack.
        if (Load && Address.isConst() && Size == Word &&
            Image.findImportAt(Address.ConstVal))
          continue;
        if (!Size)
          return;
        Add(Address, Size, Load ? Use::Load : Use::Store, &Op);
        continue;
      }
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        const auto Call = Calls.find({Block.Id, static_cast<int>(Index)});
        const auto Stack = Stacks.find(&Op);
        if (Call == Calls.end() || Stack == Stacks.end() ||
            (Op.Output.Size && !Users.unread(Op.Output)))
          return;
        const MedCallInfo &C = *Call->second;
        const unsigned Pointers =
            importBytePointerCount(Image, C.TargetAddr, C.Args.size());
        if (!Pointers || !C.Args.back().isConst() || !C.Args.back().ConstVal)
          return;
        Add(Stack->second, C.Args.size() * Word, Use::Arguments);
        for (const auto &[I, Arg] : llvm::enumerate(C.Args)) {
          if (Arg.Size != Word ||
              C.StackArgumentOffsets[I] != int64_t(I * Word))
            return;
          if (!isFrameAddress(Arg, TRI, Derived))
            continue;
          if (I >= Pointers)
            return;
          Add(Arg, C.Args.back().ConstVal, Use::Borrow);
        }
        Calls.erase(Call);
        continue;
      }
      if (!isSpillScalarStep(Op.Opcode) && Op.Opcode != NdOp::BRANCH &&
          Op.Opcode != NdOp::COND_BR && Op.Opcode != NdOp::RETURN)
        return;
    }
  }
  if (!Calls.empty())
    return;
  // All outgoing arguments must share one proven origin. A mask stronger
  // than the entry ABI (e.g. aligning a 32-bit frame for a pair of words)
  // gives a second origin, not a constant subtraction. Negative offsets
  // from it are below the unmasked input in every possible layout.
  const auto Format = Image.abiFormat();
  EntryStackOffsetProof Entry(Func, Image.Arch, Format, Func.EntryKind);
  std::vector<std::optional<int64_t>> Relative;
  int64_t Limit = 0;
  const auto Roots = entryStackRealignmentRoots(Func, Image.Arch, Format);
  if (!Roots.empty()) {
    if (Roots.size() != 1 || Func.Blocks.empty())
      return;
    const auto &Ops = Func.Blocks.front().Ops;
    const auto Root = llvm::find_if(
        Ops, [&](const MedOp &Op) { return Op.Output == Roots.front(); });
    if (Root == Ops.end())
      return;
    const auto Input =
        Entry.offset(Root->Inputs[Root->Inputs[0].isConst() ? 1 : 0]);
    if (!Input || *Input > 0)
      return;
    Limit = *Input;
    Relative = stackOffsetsRelativeToDefinition(Func, Addresses, *Root,
                                                Image.Arch, Format);
  }
  // An unoptimized caller may spill an incoming pointer, then read a
  // field through the reload. Only trust a full, unmodified private word
  // within this block. The reload itself still observes the spill.
  std::set<int64_t> InputWords;
  llvm::DenseSet<ValueKey, ValueKeyInfo> InputReloads;
  for (const auto &[I, Access] : llvm::enumerate(Accesses)) {
    if (I && Accesses[I - 1].Block != Access.Block) {
      InputWords.clear();
      InputReloads.clear();
    }
    const auto &Address = Addresses[I];
    const auto Offset = Relative.empty() ? Entry.offset(Address) : Relative[I];
    // As for an unobserved entry spill, a load through an actual input
    // pointer does not read this invocation's outgoing argument words.
    if (!Offset && Access.Kind == Use::Load && !Func.IsVariadic &&
        !Func.RegistrationStates &&
        readsInputObject(Func, TRI, Derived, Definitions, Address, Budget,
                         &InputReloads))
      continue;
    if (!Relative.empty() && !Offset &&
        (Access.Kind == Use::Load || Access.Kind == Use::Store)) {
      // Saved registers and incoming parameters above the mask do not
      // overlap the argument words. An entry-relative access below the
      // mask, or a pointer copied into that older frame, can observe them.
      const auto At = Entry.offset(Address);
      if (!At || *At < Limit ||
          (Access.Kind == Use::Store &&
           isFrameAddress(Access.Op->Inputs[1], TRI, Derived)))
        return;
      continue;
    }
    if (!Offset)
      return;
    if (Access.Kind == Use::Load && *Offset >= 0)
      continue;
    if (!Private(*Offset, Access.Size))
      return;
    if (Access.Kind != Use::Load && !InputWords.empty()) {
      // Calls may use their argument area and everything below SP.
      // Any overlapping byte of a store or borrow kills the word.
      auto First = InputWords.begin();
      if (Access.Kind != Use::Arguments) {
        First = InputWords.lower_bound(*Offset);
        if (First != InputWords.begin() &&
            *std::prev(First) + int64_t(Word) > *Offset)
          --First;
      }
      InputWords.erase(First,
                       InputWords.lower_bound(*Offset + int64_t(Access.Size)));
    }
    switch (Access.Kind) {
    case Use::Load:
      if (Access.Size == Word && InputWords.count(*Offset))
        InputReloads.insert(keyOf(Access.Op->Output));
      [[fallthrough]];
    case Use::Borrow:
      Observe(*Offset, Access.Size);
      break;
    case Use::Store:
      if (Access.Size == Word &&
          readsInputObject(Func, TRI, Derived, Definitions,
                           Access.Op->Inputs[1], Budget))
        InputWords.insert(*Offset);
      Stores.push_back(
          {*Offset, static_cast<uint16_t>(Access.Size), Access.Op});
      break;
    case Use::Arguments:
      for (uint64_t At = 0; At < Access.Size; At += Word)
        Outgoing.insert(*Offset + static_cast<int64_t>(At));
      break;
    }
  }
  // Prefix maxima answer overlap queries even for nested and partial
  // loads. Decide all candidates before marking any: one stored pointer
  // observed through memory invalidates the proof for the whole frame.
  int64_t End = -Func.FrameSize;
  for (auto &[Start, Last] : Observed)
    Last = End = std::max(End, Last);
  std::vector<MedOp *> Hidden;
  for (const auto &Store : Stores) {
    const auto Read = Observed.lower_bound(Store.Offset + Store.Size);
    if (Store.Size == Word && Outgoing.count(Store.Offset) &&
        (Read == Observed.begin() || std::prev(Read)->second <= Store.Offset))
      Hidden.push_back(Store.Op);
    else if (isFrameAddress(Store.Op->Inputs[1], TRI, Derived))
      return;
  }
  for (auto *Store : Hidden)
    Store->PrologueSave = true;
}

namespace {
/// Answers which stores into the function's frame leave bytes the body reads
/// back: through a stack variable, at an address in the slot no entry offset
/// places, or by a load its paths reach before the body fills the slot.
class FrameReadBack {
public:
  FrameReadBack(MedFunc &Func, Arch Architecture, BinaryFormat Format)
      : Func(Func), Architecture(Architecture), Format(Format) {
    frameAccessesOf(Func, Architecture, Format, Func.EntryKind, Loads, Stores);
    const auto StackRead = [&](const MedVar &V) {
      if (V.Kind == MedVar::Stack && V.Size)
        VariableReads.emplace_back(V.StackOff, V.StackOff + V.Size);
    };
    for (const MedBlock &Block : Func.Blocks) {
      for (const PhiNode &Phi : Block.Phis)
        for (const auto &Incoming : Phi.Args)
          StackRead(Incoming.second);
      for (const MedOp &Op : Block.Ops)
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          StackRead(Op.Inputs[I]);
    }
  }

  /// The stores whose bytes all lie in the function's own frame or in the
  /// words its caller keeps free for its arguments.
  std::vector<FrameAccess> ownStores() const {
    const IntegerArgumentLayout Layout =
        getTargetRegInfo(Architecture).integerArgumentLayout(Format);
    std::vector<FrameAccess> Own;
    llvm::copy_if(Stores, std::back_inserter(Own), [&](const FrameAccess &S) {
      return isPrivateFrameAccess(Func, Layout, S.Offset, S.Size);
    });
    return Own;
  }

  /// Whether the body reads a byte of \p Store back. \p CallsFill and
  /// \p Discards as for readsBackStoredBytes; with \p Escapes, code that is
  /// handed an address in the slot reads it too.
  bool reads(const FrameAccess &Store, bool CallsFill, bool Escapes,
             llvm::function_ref<bool(const MedOp &)> Discards = nullptr) {
    const int64_t End = Store.Offset + Store.Size;
    if (llvm::any_of(VariableReads, [&](const auto &Read) {
          return Store.overlaps(Read.first, Read.second);
        }))
      return true;
    const bool Loaded = llvm::any_of(Loads, [&](const FrameAccess &Load) {
      return Load.overlaps(Store.Offset, End);
    });
    if (!Loaded && !Escapes)
      return false;
    if (!Flow) {
      Flow.emplace(Func, Architecture, Format, Loads, Stores);
      Observers =
          calleeSaveObservers(Func, Architecture, Format, Func.EntryKind,
                              getTargetRegInfo(Architecture), Loads, Stores);
    }
    // An indexed access reads the slot only where both its base and the base
    // with its constants lie there, as for a save.
    if (!Observers || llvm::any_of(*Observers, [&](const FrameObserver &By) {
          return (By.ReadsHere || Escapes) &&
                 Store.overlaps(By.Address, By.Address + 1) &&
                 (!By.Indexed || Store.overlaps(By.Base, By.Base + 1));
        }))
      return true;
    return Loaded &&
           readsBackStoredBytes(*Flow, Store, CallsFill, Budget, Discards);
  }

  /// A load reached by reads() can feed only unused copies and views.
  bool hasOnlyDeadCopies(const MedOp &Load) {
    return Flow && Flow->Reads.onlyDeadCopiesAndExtensions(Load.Output, Budget);
  }

  /// Whether nothing takes the value \p Load reads: every copy, view and
  /// join of it is dead, and each register that holds one is overwritten
  /// before anything could read it unnamed. A compiler releases a word it
  /// pushed with a `pop` into a register it has no use for; a call after it
  /// reads that register only where its callee may take it as an argument,
  /// which the counts of a call through a pointer do not say (passedOn).
  bool discards(const MedOp &Load) {
    if (!hasOnlyDeadCopies(Load))
      return false;
    const TargetRegInfo &TRI = getTargetRegInfo(Architecture);
    const IntegerArgumentLayout Layout = TRI.integerArgumentLayout(Format);
    const auto UseBy = [&](const MedOp &Call, const MedVar &Value) {
      const int Argument = Layout.registerIndex(Value.RegOff);
      if (!Call.ExactArguments && !Call.IntegerCallSignature &&
          !Call.ScalarCallSignature &&
          (Call.Opcode == NdOp::INDIR_CALL || Call.CalleeRegisterArgs < 0 ||
           Call.CalleeVariadicFrom >= 0 ||
           (Argument >= 0 && Argument < Call.CalleeRegisterArgs)))
        return CallRegisterUse::MayRead;
      return TRI.isCallPreserved(Value.RegOff, Value.Size, Format) ||
                     Call.CallPreservedGPRs
                 ? CallRegisterUse::Keeps
                 : CallRegisterUse::Overwrites;
    };
    std::vector<const MedOp *> Pending{&Load};
    std::set<const MedOp *> Seen;
    while (!Pending.empty()) {
      const MedOp &Definition = *Pending.back();
      Pending.pop_back();
      if (!Budget || !Seen.insert(&Definition).second)
        continue;
      --Budget;
      const MedVar &Value = Definition.Output;
      if (Value.Kind == MedVar::Reg &&
          !registerDiesInside(Func, Flow->Positions, Value, Definition, Budget,
                              UseBy))
        return false;
      if (const auto It = Flow->Reads.Ops.find(keyOf(Value));
          It != Flow->Reads.Ops.end())
        Pending.insert(Pending.end(), It->second.begin(), It->second.end());
    }
    return Budget != 0;
  }

  /// Whether other code may read the word \p Push leaves on the stack: a
  /// call as one of its stack arguments, or what runs after the function.
  /// Every path from the push is followed while the word stands. A call made
  /// with the word below its stack pointer owns those bytes and ends the
  /// path, as a store over the word does. A call made with it at or above
  /// reads it unless the words the call reads are known: the loads made for
  /// them at the call (reads answers for those), or the count of positional
  /// arguments its callee takes. A return, a tail call or another transfer
  /// made with the word still standing leaves it to its target, which may
  /// also return through it.
  bool passedOn(const FrameAccess &Push) {
    if (!Flow)
      Flow.emplace(Func, Architecture, Format, Loads, Stores);
    if (!Stacks)
      Stacks = stacksAtTransfers();
    const IntegerArgumentLayout Layout =
        getTargetRegInfo(Architecture).integerArgumentLayout(Format);
    const auto ReadBy = [&](const MedOp &Call, int64_t Stack) {
      if (Call.ExactArguments || Call.IntegerCallSignature ||
          Call.ScalarCallSignature)
        return false;
      // The counts of a call through a pointer variable are those of the
      // routine the variable starts at. One stored there later may read more.
      if (Call.Opcode == NdOp::INDIR_CALL)
        return true;
      const int64_t Position =
          static_cast<int64_t>(Layout.Registers.size()) +
          (Push.Offset - Stack) / int64_t(Layout.SlotBytes);
      return Call.CalleeStackArgs < 0 || Call.CalleeVariadicFrom >= 0 ||
             Position < Call.CalleeStackArgs;
    };
    const auto [PushBlock, PushIndex] = Flow->Positions.at(Push.Op);
    std::vector<std::pair<size_t, size_t>> Work{{PushBlock, PushIndex + 1}};
    std::set<size_t> Entered;
    while (!Work.empty()) {
      const auto [B, First] = Work.back();
      Work.pop_back();
      if (!First && !Entered.insert(B).second)
        continue;
      const MedBlock &Block = Func.Blocks[B];
      bool Ended = false;
      for (size_t I = First; !Ended && I < Block.Ops.size(); ++I) {
        if (!Budget)
          return true;
        --Budget;
        const MedOp &Op = Block.Ops[I];
        if (Op.Dead)
          continue;
        switch (Op.Opcode) {
        case NdOp::STORE: {
          const auto At = Flow->Accesses.find(&Op);
          Ended = At != Flow->Accesses.end() && !Op.PrologueSave &&
                  At->second->Offset <= Push.Offset &&
                  At->second->Offset + int64_t(At->second->Size) >=
                      Push.Offset + int64_t(Push.Size);
          break;
        }
        case NdOp::CALL:
        case NdOp::INDIR_CALL:
        case NdOp::RETURN: {
          const auto Stack = Stacks->find(&Op);
          if (Stack == Stacks->end())
            return true;
          if (Push.Offset < Stack->second) {
            Ended = true;
            break;
          }
          if (Op.Opcode == NdOp::RETURN || Op.IsTailCall ||
              ReadBy(Op, Stack->second))
            return true;
          Ended = Op.DoesNotReturn;
          break;
        }
        case NdOp::INTRINSIC:
          Ended = Op.NumInputs && Op.Inputs[0].isConst() &&
                  isUnconditionalTrapIntrinsic(
                      static_cast<Intrinsic>(Op.Inputs[0].ConstVal),
                      Op.NumInputs > 1 && Op.Inputs[1].isConst()
                          ? std::optional<uint64_t>(Op.Inputs[1].ConstVal)
                          : std::nullopt);
          break;
        default:
          break;
        }
      }
      // A far or interrupt return, or a jump the graph does not follow.
      if (!Ended && Block.Succs.empty())
        return true;
      // An earlier call of the block may throw while the word still stands.
      std::vector<int> Next;
      if (!Ended)
        Next = Block.Succs;
      for (const ExceptionalEdge &Edge : Block.ExceptionalSuccs)
        Next.push_back(Edge.BlockId);
      for (const int Id : Next) {
        const auto At = Flow->BlockIndex.find(Id);
        if (At == Flow->BlockIndex.end())
          return true;
        Work.emplace_back(At->second, 0);
      }
    }
    return false;
  }

private:
  /// The entry offset of the stack pointer each call and return is made with,
  /// where it is known.
  std::map<const MedOp *, int64_t> stacksAtTransfers() {
    const TargetRegInfo &TRI = getTargetRegInfo(Architecture);
    std::map<int, MedVar> Entries;
    std::map<const MedOp *, MedVar> Pointers =
        sourceCallStackPointers(Func, Architecture, Budget, Entries);
    for (const MedBlock &Block : Func.Blocks) {
      const auto Entry = Entries.find(Block.Id);
      const MedVar *Pointer = Entry == Entries.end() ? nullptr : &Entry->second;
      for (const MedOp &Op : Block.Ops) {
        if (Op.Opcode == NdOp::RETURN && !Op.Dead && Pointer)
          Pointers.emplace(&Op, *Pointer);
        if (Op.Output.Size && Op.Output.Kind == MedVar::Reg &&
            Op.Output.RegOff == TRI.StackPointer)
          Pointer = &Op.Output;
      }
    }
    std::vector<MedVar> Values;
    for (const auto &[Transfer, Pointer] : Pointers)
      Values.push_back(Pointer);
    const auto Offsets =
        entryStackOffsets(Func, Values, Architecture, Format, Func.EntryKind);
    std::map<const MedOp *, int64_t> Result;
    size_t I = 0;
    for (const auto &[Transfer, Pointer] : Pointers)
      if (const auto &Offset = Offsets[I++])
        Result.emplace(Transfer, *Offset);
    return Result;
  }

  MedFunc &Func;
  const Arch Architecture;
  const BinaryFormat Format;
  std::vector<FrameAccess> Loads, Stores;
  /// The bytes a stack variable of the function reads.
  std::vector<std::pair<int64_t, int64_t>> VariableReads;
  std::optional<ScratchSlotFlow> Flow;
  std::optional<std::vector<FrameObserver>> Observers;
  std::optional<std::map<const MedOp *, int64_t>> Stacks;
  size_t Budget = limits::ir::kUndefinedScratchEscapeWork;
};
} // namespace

std::map<const MedOp *, std::vector<const MedOp *>>
frameStoreReaders(MedFunc &Func, Arch Architecture, BinaryFormat Format,
                  llvm::ArrayRef<std::pair<int64_t, int64_t>> Elsewhere) {
  std::map<const MedOp *, std::vector<const MedOp *>> Readers;
  if (Func.Blocks.empty() || Func.SkippedSSA || Func.AnalystStackFrame)
    return Readers;
  FrameReadBack ReadBack(Func, Architecture, Format);
  for (const FrameAccess &Store : ReadBack.ownStores()) {
    if (llvm::any_of(Elsewhere, [&](const auto &Read) {
          return Store.overlaps(Read.first, Read.second);
        }))
      continue;
    std::vector<const MedOp *> Loads;
    const auto Note = [&](const MedOp &Load) {
      Loads.push_back(&Load);
      return true;
    };
    if (!ReadBack.reads(Store, /*CallsFill=*/false, /*Escapes=*/true, Note))
      Readers.emplace(Store.Op, std::move(Loads));
  }
  return Readers;
}

bool judgesUnreadPushes(Arch Architecture, BinaryFormat Format) {
  return Architecture == Arch::X64 && Format != BinaryFormat::COFF;
}

void markRegistrationFilterSaves(MedFunc &Func) {
  if (!Func.RegistrationStates || !Func.RegistrationStates->Display ||
      Func.Blocks.empty() || Func.SkippedSSA || Func.AnalystStackFrame ||
      Func.FrameSize <= 0)
    return;
  // The runtime supplies no incoming value for these registers. A read
  // through an alias or a live copy still makes their spill observable.
  FrameReadBack ReadBack(Func, Arch::X86, BinaryFormat::COFF);
  for (const FrameAccess &Store : ReadBack.ownStores())
    if (Store.Op->NumInputs == 2 && !Store.Op->PrologueSave &&
        Store.Op->Inputs[1].Kind == MedVar::Unspecified &&
        !ReadBack.reads(Store, /*CallsFill=*/true, /*Escapes=*/true,
                        [&](const MedOp &Load) {
                          return ReadBack.hasOnlyDeadCopies(Load);
                        }))
      Store.Op->PrologueSave = true;
}

void markUnreadPushes(MedFunc &Func, Arch Architecture, BinaryFormat Format) {
  if (!judgesUnreadPushes(Architecture, Format) || Func.Blocks.empty() ||
      Func.SkippedSSA || Func.AnalystStackFrame || Func.FrameSize <= 0)
    return;
  const auto &TRI = getTargetRegInfo(Architecture);
  std::set<const MedOp *> Pushes;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 && !Op.PrologueSave &&
          !Op.Dead && !Op.Inputs[1].isConst() &&
          isStackPush(Block, {0, Op.Inputs[1].Size, const_cast<MedOp *>(&Op)},
                      TRI))
        Pushes.insert(&Op);
  if (Pushes.empty())
    return;
  FrameReadBack ReadBack(Func, Architecture, Format);
  for (const FrameAccess &Push : ReadBack.ownStores())
    if (Pushes.count(Push.Op) &&
        // A `pop` that only releases the word reads nothing.
        !ReadBack.reads(
            Push, /*CallsFill=*/false, /*Escapes=*/true,
            [&](const MedOp &Load) { return ReadBack.discards(Load); }) &&
        !ReadBack.passedOn(Push)) {
      Push.Op->PrologueSave = true;
      // The word holds nothing the program reads, so it reads no register:
      // a call whose result it held returns nothing for it.
      Push.Op->Inputs[1] =
          MedVar::makeConst(0, Push.Size, ConstantAddressProvenance::Scalar);
    }
}

void markUndefinedScratchStores(MedFunc &Func, Arch Architecture,
                                BinaryFormat Format,
                                const std::set<va_t> &Unread) {
  // A variadic prologue spills what its callers pass in argument registers,
  // AL's vector count among them.
  if (Func.Blocks.empty() || Func.SkippedSSA || Func.AnalystStackFrame ||
      Func.IsVariadic)
    return;
  const CallArgumentConvention *Convention =
      callArgumentConvention(Architecture, Format);
  if (!Convention || !Convention->UndefinedIncomingScratchRegisters ||
      keepsInterruptedRegisters(Func, Architecture, Format))
    return;
  if (!Unread.empty())
    for (MedOp &Op : Func.Blocks.front().Ops)
      if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
          Unread.count(Op.Addr) &&
          isEntryLiveInValue(Func, Op.Inputs[1], Op.Inputs[1].RegOff) &&
          isUnknownSourceInput(Func, getTargetRegInfo(Architecture),
                               Architecture, Format, Op.Inputs[1]))
        Op.PrologueSave = true;
  if (Func.FrameSize <= 0)
    return;
  // An exception dispatcher enters blocks with registers no predecessor
  // sets. Where one may, only the block the function begins in still holds
  // what its caller left.
  const MedBlock &EntryBlock = Func.Blocks.front();
  const bool Dispatched = Func.ExceptionMetadata ||
                          llvm::any_of(Func.Blocks, [](const MedBlock &Block) {
                            return !Block.ExceptionalPreds.empty() ||
                                   !Block.ExceptionalSuccs.empty();
                          });
  const bool EntryRunsFirst = EntryBlock.StartAddr == Func.Entry &&
                              EntryBlock.Preds.empty() &&
                              EntryBlock.ExceptionalPreds.empty();
  std::set<const MedOp *> Undefined;
  for (const MedBlock &Block : Func.Blocks) {
    if (Dispatched && (&Block != &EntryBlock || !EntryRunsFirst))
      continue;
    for (const MedOp &Op : Block.Ops)
      if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 && !Op.PrologueSave &&
          holdsUndefinedIncomingScratch(Func, Architecture, Format,
                                        Op.Inputs[1]))
        Undefined.insert(&Op);
  }
  if (Undefined.empty())
    return;
  // The register a routine returns its result in carries nothing into a
  // function that is not variadic, unlike R10, a nested function's static
  // chain: a routine that receives the slot's address fills a local there.
  // A slot read back before then holds a spill, which only a convention
  // recovery does not model (`__regcall`) gives a value: that store stays.
  const auto &TRI = getTargetRegInfo(Architecture);
  const std::optional<unsigned> ResultFamily =
      TRI.IntReturnRegs.empty()
          ? std::nullopt
          : gprFamilyOf(Architecture, TRI.IntReturnRegs.front());
  FrameReadBack ReadBack(Func, Architecture, Format);
  for (const FrameAccess &Store : ReadBack.ownStores())
    if (Undefined.count(Store.Op) &&
        !ReadBack.reads(
            Store,
            /*CallsFill=*/ResultFamily &&
                gprFamilyOf(Architecture, Store.Op->Inputs[1].RegOff) ==
                    ResultFamily,
            /*Escapes=*/false))
      Store.Op->PrologueSave = true;
}

/// A private outgoing area alone does not tell us whether source calls
/// recovered every word. Require the original stores in the call's block,
/// with the same values in the same argument positions.
static void markEH3ArgumentStores(MedFunc &Func,
                                  const RegistrationDisplayFacts &Facts) {
  if (Facts.PrivateStackCalls.empty())
    return;
  using Origin = std::pair<va_t, int>;
  struct Occurrence {
    MedOp *Op;
    const MedBlock *Block;
    size_t Index;
  };
  std::map<Origin, Occurrence> Ops;
  std::map<std::pair<int, int>, const MedCallInfo *> Calls;
  for (const auto &Call : Func.CallInfos)
    if (!Calls.emplace(std::pair{Call.BlockId, Call.OpIdx}, &Call).second)
      return;
  for (auto &Block : Func.Blocks)
    for (auto [Index, Op] : llvm::enumerate(Block.Ops))
      if (Op.OriginSeq >= 0 &&
          (Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::CALL)) {
        const Origin Key{Op.Addr, Op.OriginSeq};
        if (!Ops.emplace(Key, Occurrence{&Op, &Block, Index}).second)
          return;
      }

  constexpr uint16_t Word = sizeof(uint32_t);
  const auto &TRI = getTargetRegInfo(Arch::X86);
  MedDefSiteIndex Defs(Func);
  const auto IsSP = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.RegOff == TRI.StackPointer;
  };
  std::optional<std::map<const MedOp *, MedVar>> Reaching;
  for (const auto &[Site, Out] : Facts.PrivateStackCalls) {
    const auto It = Ops.find(Site);
    if (It == Ops.end() || Out.Stores.empty() ||
        Out.Stores.size() > limits::kMaxCallArgs)
      continue;
    const auto &[Op, Block, Index] = It->second;
    if (Op->Dead || Op->Opcode != NdOp::CALL || Op->NumInputs != 1 ||
        !Op->Inputs[0].isConst() || Op->Inputs[0].ConstVal != Out.Target ||
        Op->SourceCallHint)
      continue;
    const auto Info = Calls.find({Block->Id, int(Index)});
    if (Info == Calls.end())
      continue;
    const auto &Call = *Info->second;
    if (Call.IsIndirect || Call.SourceCallHint ||
        Call.IntegerRegisterArgCount != 0 ||
        Call.FloatingRegisterArgCount != 0 || Call.TargetAddr != Out.Target ||
        Call.Args.size() != Out.Stores.size() ||
        Call.StackArgumentSlotBytes != Word ||
        Call.StackArgumentOffsets.size() != Call.Args.size())
      continue;

    // A handler may rejoin with no known entry-relative ESP. The
    // outgoing words still have exact positions relative to this call.
    // Use the last local definition or the incoming ESP used to address
    // the reserved area when this block never adjusted it.
    const MedVar *SP = nullptr;
    const size_t Window = std::min(Index, limits::kMaxCallSetupStackProofWork);
    bool FromEntry = Window == Index;
    for (size_t J = Index; J > Index - Window;) {
      const auto &Before = Block->Ops[--J];
      if (Before.Dead)
        continue;
      if (Before.Opcode == NdOp::CALL || Before.Opcode == NdOp::INDIR_CALL) {
        FromEntry = false;
        break;
      }
      if (IsSP(Before.Output)) {
        SP = &Before.Output;
        break;
      }
      for (unsigned K = 0; K < Before.NumInputs && !SP; ++K)
        if (IsSP(Before.Inputs[K]))
          SP = &Before.Inputs[K];
    }
    // A handler can restore ESP in a predecessor. Copy propagation
    // then leaves just the saved temporary in the address expressions.
    // Require the same live restore on every path to this call.
    if (!SP && FromEntry) {
      if (!Reaching) {
        size_t Budget = limits::ir::kSourceEntrySpillWork;
        Reaching = sourceCallStackPointers(Func, Arch::X86, Budget);
      }
      const auto At = Reaching->find(Op);
      if (At == Reaching->end())
        continue;
      const auto Restore = Defs.find(At->second);
      if (Restore.Block == Block || !Restore.Op || Restore.Op->Dead ||
          Restore.Op->Opcode != NdOp::COPY || Restore.Op->NumInputs != 1 ||
          Restore.Op->Inputs[0].Kind != MedVar::Temp ||
          Restore.Op->Inputs[0].Size != Word)
        continue;
      const auto Value = Defs.find(Restore.Op->Inputs[0]);
      if (!Value.Op || Value.Op->Dead || Value.Op->Output.Size != Word)
        continue;
      SP = &At->second;
    }
    if (!SP || SP->Size != Word || SP->Id < 0)
      continue;
    std::map<SpOffsetKey, int64_t> Positions;
    buildCallSpOffsets(Func, TRI, *SP, 0, Positions, 0, &Defs);

    size_t First = Index;
    llvm::DenseSet<const MedOp *> Stores;
    for (const auto &[I, Key] : llvm::enumerate(Out.Stores)) {
      const auto Entry = Ops.find(Key);
      if (Entry == Ops.end() || Entry->second.Block != Block ||
          Entry->second.Index < Index - Window || Entry->second.Index >= Index)
        break;
      First = std::min(First, Entry->second.Index);
      auto &Store = *Entry->second.Op;
      if (Store.Opcode != NdOp::STORE || Store.Dead || Store.SourceObserved ||
          Store.NumInputs != 2 ||
          Store.MemoryOrdering != NdMemoryOrdering::None ||
          Store.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          (Store.Inputs[0].Kind != MedVar::Temp && !IsSP(Store.Inputs[0])) ||
          (Store.Inputs[0].Size != Word &&
           Store.Inputs[0].Size != sizeof(va_t)) ||
          Store.Inputs[1].Kind == MedVar::Unspecified ||
          Store.Inputs[1].Size != Word || Call.Args[I].Size != Word ||
          Store.Inputs[1] != Call.Args[I] ||
          Call.StackArgumentOffsets[I] != int64_t(I * Word) ||
          relStackOff(Func, TRI, Store.Inputs[0], Positions, 0, &Defs) !=
              Call.StackArgumentOffsets[I] ||
          !Stores.insert(&Store).second)
        break;
    }
    if (Stores.size() != Out.Stores.size())
      continue;
    // The setup had no intervening call or extra store. Neither a
    // second consumer nor a later write may reuse an old observation.
    const auto Setup = llvm::ArrayRef(Block->Ops).slice(First, Index - First);
    if (llvm::any_of(Setup, [&](const MedOp &M) {
          return !M.Dead &&
                 (M.Opcode == NdOp::CALL || M.Opcode == NdOp::INDIR_CALL ||
                  (M.Opcode == NdOp::STORE && !Stores.contains(&M)));
        }))
      continue;
    for (const auto &Key : Out.Stores)
      Ops.at(Key).Op->PrologueSave = true;
  }
}

/// The EH3 prologue pushes EBX, ESI and EDI after publishing its chain.
/// A source __try owns those saves. Keep all three when the body or any
/// callback can observe a slot, or the entry and handler frames disagree.
/// This proof is for a tentative source view only. It never changes the
/// memory occurrences used to reconstruct a native registration.
static void markEH3SourceSaves(MedFunc &Func) {
  if (Func.SkippedSSA || Func.AnalystStackFrame || Func.SourceParametersBound ||
      Func.EntryKind != StackEntryKind::Call || !Func.ExceptionMetadata ||
      !Func.RegistrationStates || !Func.RegistrationStates->Display)
    return;
  const auto &EH = *Func.ExceptionMetadata;
  if (EH.Encoding != ExceptionEncoding::X86ScopeTableEH3 ||
      EH.ParseStatus != ExceptionParseStatus::Complete || !EH.Registration ||
      EH.Registration->RealignedFrame)
    return;
  const auto &Facts = *Func.RegistrationStates->Display;
  if (!Facts.FrameFromEntry || !Facts.StackFromEntry)
    return;
  markEH3ArgumentStores(Func, Facts);
  constexpr uint64_t Registers[] = {x86reg::RDI, x86reg::RSI, x86reg::RBX};
  constexpr int64_t Word = sizeof(uint32_t);
  static_assert(std::size(Registers) == registration_display::EH3SaveWords);
  const int64_t Bottom = *Facts.StackFromEntry;
  const int64_t End = Bottom + Word * registration_display::EH3SaveWords;
  const int64_t FrameEnd = End - *Facts.FrameFromEntry;
  if (Func.FrameSize <= 0 || Bottom < -Func.FrameSize || End > 0 ||
      FrameEnd > Facts.RecordFromFrame ||
      End >
          registration_display::exceptionPointersSlot(Facts, *EH.Registration) -
              Word ||
      (!Facts.FrameReads.empty() &&
       Facts.FrameReads.begin()->first < FrameEnd) ||
      (!Facts.FrameWrites.empty() &&
       Facts.FrameWrites.begin()->first < FrameEnd) ||
      (!Facts.FrameAddressesTaken.empty() &&
       *Facts.FrameAddressesTaken.begin() < FrameEnd))
    return;

  // Require one consecutive push sequence at the proved bottom of the
  // source frame. A mere store of a preserved register is insufficient.
  const auto &TRI = getTargetRegInfo(Arch::X86);
  std::vector<FrameAccess> Loads, Stores;
  frameAccessesOf(Func, Arch::X86, BinaryFormat::COFF, Func.EntryKind, Loads,
                  Stores);
  MedOp *Group[std::size(Registers)] = {};
  const MedBlock *Owner = nullptr;
  for (const FrameAccess &Store : Stores) {
    if (!Store.overlaps(Bottom, End))
      continue;
    if (Store.Offset < Bottom || Store.Size != Word ||
        (Store.Offset - Bottom) % Word)
      return;
    const size_t I = (Store.Offset - Bottom) / Word;
    MedOp &Op = *Store.Op;
    if (Group[I] || Op.Dead || Op.PrologueSave || Op.OriginSeq < 0 ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Op.Inputs[1].Kind != MedVar::Reg ||
        Op.Inputs[1].RegOff != Registers[I] ||
        !isEntryLiveInValue(Func, Op.Inputs[1], Registers[I]))
      return;
    if (!Owner) {
      auto It = llvm::find_if(Func.Blocks, [&](const MedBlock &B) {
        return stackOpPosition(B, &Op).has_value();
      });
      if (It == Func.Blocks.end())
        return;
      Owner = &*It;
    }
    if (!isStackPush(*Owner, Store, TRI))
      return;
    Group[I] = &Op;
  }
  for (size_t I = 0; I < std::size(Group); ++I)
    if (!Group[I] ||
        (I && (Group[I - 1] - Group[I] != 2 || Group[I]->Addr == InvalidVA ||
               Group[I]->Addr + 1 != Group[I - 1]->Addr)))
      return;

  // The same proof used for ordinary saved registers checks aliases,
  // overlaps and all reads. Only pure saves qualify, never forwarded uses.
  std::set<MedOp *> Pure;
  std::vector<CalleeSaveRead> BodyReads;
  markSavesInFrame(Func, Arch::X86, BinaryFormat::COFF, Func.EntryKind, Loads,
                   Stores, ValueReads(Func), BodyReads, nullptr, nullptr, {},
                   &Pure);
  if (llvm::all_of(Group, [&](MedOp *Op) { return Pure.count(Op); }))
    for (MedOp *Op : Group)
      Op->PrologueSave = true;
}

void markKeptRegisterSpills(MedFunc &Func, Arch Architecture,
                            BinaryFormat Format, const BinaryImage *Image) {
  if (Architecture == Arch::X86 && Format == BinaryFormat::COFF &&
      Func.AnalysisOnly && Func.RegistrationStates && Func.ExceptionMetadata &&
      Func.ExceptionMetadata->Personality ==
          ExceptionPersonality::ExceptHandler3) {
    markEH3SourceSaves(Func);
    return;
  }
  // Unwind data alone enters no block of the function: a personality's
  // dispatcher does, and may read what the function saved.
  if (Func.Blocks.empty() || Func.SkippedSSA || Func.AnalystStackFrame ||
      Func.FrameSize <= 0 ||
      (Func.ExceptionMetadata &&
       (Func.ExceptionMetadata->Personality != ExceptionPersonality::None ||
        Func.ExceptionMetadata->ParseStatus !=
            ExceptionParseStatus::Complete)) ||
      llvm::any_of(Func.Blocks, [](const MedBlock &Block) {
        return !Block.ExceptionalPreds.empty() ||
               !Block.ExceptionalSuccs.empty();
      }))
    return;
  const auto &TRI = getTargetRegInfo(Architecture);
  const BinaryFormat Convention =
      Func.CC == CallingConv::Win64 ? BinaryFormat::COFF : BinaryFormat::ELF;
  // Only a join brings a reload back to its save.
  std::map<ValueKey, const PhiNode *> Joins;
  for (const MedBlock &Block : Func.Blocks)
    for (const PhiNode &Phi : Block.Phis)
      if (Phi.Output.Kind == MedVar::Reg && Phi.Output.Size &&
          !Phi.ExceptionalEntry)
        Joins.emplace(keyOf(Phi.Output), &Phi);
  const auto Candidate = [&](const MedOp &Op) {
    return Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 && !Op.PrologueSave &&
           Op.Inputs[1].Kind == MedVar::Reg && Op.Inputs[1].Size &&
           Joins.count(keyOf(Op.Inputs[1])) &&
           privateSaveRegister(Func, TRI, Architecture, Convention, Image,
                               Op.Inputs[1]);
  };
  if (Joins.empty() || llvm::none_of(Func.Blocks, [&](const MedBlock &Block) {
        return llvm::any_of(Block.Ops, Candidate);
      }))
    return;
  std::vector<FrameAccess> Loads, Stores;
  frameAccessesOf(Func, Architecture, Format, Func.EntryKind, Loads, Stores);
  const IntegerArgumentLayout Layout =
      TRI.integerArgumentLayout(Convention == BinaryFormat::COFF);
  const ValueReads Reads(Func);
  std::map<ValueKey, const MedOp *> Definitions;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Output.Size && Op.Output.Id >= 0)
        Definitions.emplace(keyOf(Op.Output), &Op);
  std::map<const MedOp *, const FrameAccess *> LoadAt;
  for (const FrameAccess &Load : Loads)
    LoadAt.emplace(Load.Op, &Load);
  size_t Budget = limits::ir::kSourceEntrySpillWork;
  // A reload reads what its save stored only where the save ran first:
  // earlier in the reload's own block, or in a block every way from the
  // entry to the reload runs.  Elsewhere it may read bytes nothing wrote.
  std::map<int, size_t> BlockIndex;
  std::map<const MedOp *, std::pair<size_t, size_t>> Places;
  for (size_t B = 0; B < Func.Blocks.size(); ++B) {
    BlockIndex.emplace(Func.Blocks[B].Id, B);
    for (size_t I = 0; I < Func.Blocks[B].Ops.size(); ++I)
      Places.emplace(&Func.Blocks[B].Ops[I], std::pair(B, I));
  }
  // A store at a call's stack pointer may pass a stack argument, which the
  // routine called may change before the reload reads it.  What a call takes
  // there is known where call recovery bound its arguments, which each save
  // is checked against below, or where the routine's pclntab record gives it
  // no argument word.  A call nothing says that of may take any save.
  std::set<const MedOp *> BoundCalls;
  for (const MedCallInfo &Call : Func.CallInfos)
    if (const auto Block = BlockIndex.find(Call.BlockId);
        Block != BlockIndex.end() && Call.OpIdx >= 0 &&
        size_t(Call.OpIdx) < Func.Blocks[Block->second].Ops.size())
      BoundCalls.insert(&Func.Blocks[Block->second].Ops[Call.OpIdx]);
  const auto TakesNoStackWord = [&](const MedOp &Op) {
    return Image && Op.Opcode == NdOp::CALL && Op.NumInputs &&
           Op.Inputs[0].isConst() &&
           goFrameArgumentBytes(*Image, Op.Inputs[0].ConstVal) == 0u;
  };
  if (llvm::any_of(Func.Blocks, [&](const MedBlock &Block) {
        return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
          return (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
                 !BoundCalls.count(&Op) && !TakesNoStackWord(Op);
        });
      }))
    return;
  // The blocks the entry reaches without running the block of that index.
  std::map<size_t, std::vector<bool>> ReachedWithout;
  const auto RunsFirst = [&](const MedOp *Save, const MedOp *Reload) {
    const auto SaveAt = Places.find(Save);
    const auto ReloadAt = Places.find(Reload);
    if (SaveAt == Places.end() || ReloadAt == Places.end())
      return false;
    const size_t Block = SaveAt->second.first;
    if (ReloadAt->second.first == Block)
      return SaveAt->second.second < ReloadAt->second.second;
    const auto [Reached, New] = ReachedWithout.try_emplace(Block);
    if (New) {
      Reached->second.assign(Func.Blocks.size(), false);
      std::vector<size_t> Pending;
      if (Block) {
        Reached->second[0] = true;
        Pending.push_back(0);
      }
      while (!Pending.empty()) {
        const MedBlock &From = Func.Blocks[Pending.back()];
        Pending.pop_back();
        const size_t Cost = 1 + From.Succs.size();
        const bool Known =
            Cost <= Budget && llvm::all_of(From.Succs, [&](int Successor) {
              return BlockIndex.count(Successor);
            });
        if (!Known) {
          // Unproven: every block may run before the save.
          Budget = 0;
          Reached->second.assign(Func.Blocks.size(), true);
          break;
        }
        Budget -= Cost;
        for (int Successor : From.Succs) {
          const size_t Next = BlockIndex.find(Successor)->second;
          if (Next != Block && !Reached->second[Next]) {
            Reached->second[Next] = true;
            Pending.push_back(Next);
          }
        }
      }
    }
    return !Reached->second[ReloadAt->second.first];
  };
  std::vector<MedOp *> Saves;
  std::vector<CalleeSaveRead> Reloads;
  const bool Kernel =
      Architecture == Arch::AArch64 && Image && Image->AArch64LinuxKernel;
  // A separate spill in the no-return failure block cannot supply any
  // reload in the loop. Only ignore an already-proved save of this exact
  // register and slot with no path back and no later read in its block.
  const auto TerminalResave = [&](const MedOp *Op) {
    const auto [Block, Index] = Places.at(Op);
    const auto &Tail = Func.Blocks[Block];
    if (!Tail.Succs.empty())
      return false;
    for (size_t I = Index + 1; I < Tail.Ops.size(); ++I) {
      if (!Budget)
        return false;
      --Budget;
      if (Tail.Ops[I].DoesNotReturn)
        return true;
      if (Tail.Ops[I].Opcode == NdOp::LOAD)
        return false;
    }
    return false;
  };
  for (const FrameAccess &Save : Stores) {
    if (!Candidate(*Save.Op))
      continue;
    const MedVar &Saved = Save.Op->Inputs[1];
    const int64_t End = Save.Offset + Saved.Size;
    // GCC can shrink-wrap the same register separately on two paths.
    // A second direct save of the entry value may dominate its own
    // restores, while the loop saves a join of that value and a reload.
    llvm::SmallVector<MedOp *, 2> Direct;
    if (!isPrivateFrameAccess(Func, Layout, Save.Offset, Saved.Size) ||
        llvm::any_of(Stores, [&](const FrameAccess &Other) {
          if (Other.Op == Save.Op || !Other.overlaps(Save.Offset, End))
            return false;
          // On x86 the call before a push (e.g. entry instrumentation)
          // can use the same word for its return PC. A full save later in
          // the same block kills that earlier write on every way out.
          // Keep the write itself. The dominance check below still rejects
          // any read of the word before this save.
          if ((Architecture == Arch::X86 || Architecture == Arch::X64) &&
              Other.Offset == Save.Offset && Other.Size == Saved.Size &&
              Other.Op->Inputs[1].isConst()) {
            const auto [Block, Index] = Places.at(Other.Op);
            const auto [SaveBlock, SaveIndex] = Places.at(Save.Op);
            if (Block == SaveBlock && Index + 1 < SaveIndex) {
              const MedOp &Next = Func.Blocks[Block].Ops[Index + 1];
              if (Next.Opcode == NdOp::CALL && Next.Addr == Other.Op->Addr)
                return false;
            }
          }
          const MedVar &Value = Other.Op->Inputs[1];
          if (!Kernel || Other.Offset != Save.Offset ||
              Other.Size != Saved.Size || Value.Kind != MedVar::Reg ||
              Value.RegOff != Saved.RegOff || Value.Size != Saved.Size)
            return true;
          if (Other.Op->PrologueSave)
            return !TerminalResave(Other.Op);
          if (Value.SSAVer && !isEntryLiveInValue(Func, Value, Saved.RegOff))
            return true;
          Direct.push_back(Other.Op);
          return false;
        }))
      continue;
    // What the save stores is the register's entry value joined, through
    // copies, with reloads of these bytes: the entry value still.
    std::set<ValueKey> Kept;
    std::vector<MedVar> Pending{Saved};
    for (const MedOp *Op : Direct)
      Pending.push_back(Op->Inputs[1]);
    bool EntryValue = true;
    while (EntryValue && !Pending.empty()) {
      const MedVar V = Pending.back();
      Pending.pop_back();
      if (!Kept.insert(keyOf(V)).second)
        continue;
      if (!Budget || V.isConst() || V.Size != Saved.Size) {
        EntryValue = false;
        break;
      }
      --Budget;
      if (V.Kind == MedVar::Reg && V.RegOff == Saved.RegOff &&
          (V.SSAVer == 0 || isEntryLiveInValue(Func, V, Saved.RegOff)))
        continue;
      if (const auto Join = Joins.find(keyOf(V)); Join != Joins.end()) {
        if (V.RegOff != Saved.RegOff) {
          EntryValue = false;
          break;
        }
        for (const auto &Arm : Join->second->Args)
          Pending.push_back(Arm.second);
        continue;
      }
      const auto Definition = Definitions.find(keyOf(V));
      if (Definition == Definitions.end()) {
        EntryValue = false;
        break;
      }
      const MedOp &Op = *Definition->second;
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1) {
        Pending.push_back(Op.Inputs[0]);
        continue;
      }
      const auto Load = LoadAt.find(&Op);
      EntryValue = Op.Opcode == NdOp::LOAD && Load != LoadAt.end() &&
                   Load->second->Offset == Save.Offset &&
                   Load->second->Size == Saved.Size;
    }
    // A call that takes one of those values, as the stack argument a store
    // at its stack pointer passes, reads the save.
    if (!EntryValue ||
        llvm::any_of(Func.CallInfos, [&](const MedCallInfo &Call) {
          return llvm::any_of(Call.Args, [&](const MedVar &Argument) {
            return !Argument.isConst() && Argument.Id >= 0 &&
                   Kept.count(keyOf(Argument));
          });
        }))
      continue;
    // Each read of the bytes is a reload whose value reaches nothing but
    // this save again.
    std::vector<MedOp *> Restores;
    if (!llvm::all_of(Loads, [&](const FrameAccess &Read) {
          if (!Read.overlaps(Save.Offset, End))
            return true;
          if (Read.Offset != Save.Offset || Read.Size != Saved.Size ||
              (!RunsFirst(Save.Op, Read.Op) &&
               llvm::none_of(
                   Direct,
                   [&](const MedOp *Op) { return RunsFirst(Op, Read.Op); })) ||
              !Reads.onlyDeadCopiesAndExtensions(Read.Op->Output, Budget,
                                                 Save.Op))
            return false;
          Restores.push_back(Read.Op);
          return true;
        }))
      continue;
    Saves.push_back(Save.Op);
    Saves.insert(Saves.end(), Direct.begin(), Direct.end());
    // A loop PHI need not dominate the other path. Its direct entry
    // input, unlike the PHI itself, dominates both sets of restores.
    const MedVar &Incoming = Direct.empty() ? Saved : Direct.front()->Inputs[1];
    for (MedOp *Restore : Restores)
      Reloads.push_back({Restore, Incoming});
  }
  for (MedOp *Save : Saves)
    Save->PrologueSave = true;
  // No read of the bytes outlives the saves: each reload takes the value
  // its save stored.
  forwardCalleeSaveReads(Reloads);
}

} // namespace neverd

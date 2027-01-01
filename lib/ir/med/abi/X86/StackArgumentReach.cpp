//===- StackArgumentReach.cpp - Stack arguments reached by address --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Finds the words an i386 caller pushed that a function reaches by address.
///
/// A function that loads its stack arguments by name says how many it takes.
/// One that walks an argument list, indexes an array it was passed by value or
/// hands on the address of a word does not: its own code ends at the first of
/// those words, and what it left out no caller would pass.
///
//===----------------------------------------------------------------------===//

#include "StackArgumentReach.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/X86/X86FPState.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <utility>

namespace neverd::med_calling_conv_detail {

namespace {

constexpr int64_t WordBytes = sizeof(uint32_t);
/// The first argument lies above the return address.
constexpr int64_t FirstArgument = WordBytes;

class ReachFinder {
public:
  ReachFinder(
      const MedFunc &Func, EntryStackOffsetProof &Places,
      llvm::function_ref<std::optional<int64_t>(const MedVar &)> ReadOffset)
      : Func(Func), Places(Places), ReadOffset(ReadOffset) {}

  StackArgumentReach find();

private:
  static bool isArgument(int64_t Offset) {
    return Offset >= FirstArgument &&
           Offset <= limits::ir::kMaxIncomingStackOffset;
  }
  static int64_t wordOf(int64_t Offset) {
    return Offset - (Offset - FirstArgument) % WordBytes;
  }
  /// The registers a compiler passes an argument of a call in.
  static bool isArgumentRegister(const MedVar &V) {
    return V.Kind == MedVar::Reg &&
           (V.RegOff == x86reg::RAX || V.RegOff == x86reg::RCX ||
            V.RegOff == x86reg::RDX);
  }

  void nameWords(int64_t At, unsigned Bytes, bool Selected);
  void access(const MedVar &Address, unsigned Bytes, std::optional<int64_t> At,
              bool Read);
  void accountForJoins();
  void release(const MedVar &Address);
  void walk(const MedVar &Address, const MedVar *JoinedRegister = nullptr);
  std::optional<int64_t> indexedFrom(const MedVar &Address, unsigned Depth);
  const MedOp *definition(const MedVar &V);
  void accountForRegisters(llvm::ArrayRef<MedVar> Held);
  bool isStoredElsewhere(const MedOp &Store);
  bool recordsReturnAddress();

  const MedFunc &Func;
  EntryStackOffsetProof &Places;
  llvm::function_ref<std::optional<int64_t>(const MedVar &)> ReadOffset;
  llvm::DenseMap<ValueKey, const MedOp *> Definitions;
  struct JoinedAddress {
    const PhiNode *Phi;
    unsigned Bytes = 0;
    unsigned ReadBytes = 0;
    bool Derived = false;
    bool Escaped = false;
    bool Covered = false;
  };
  llvm::DenseMap<ValueKey, JoinedAddress> Joins;
  llvm::SmallVector<std::pair<const MedVar *, int64_t>, 4> RegisterWalks;
  StackArgumentReach Reach;
};

const MedOp *ReachFinder::definition(const MedVar &V) {
  if (Definitions.empty())
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Output.Size)
          Definitions.try_emplace(valueKey(Op.Output), &Op);
  const auto It = Definitions.find(valueKey(V));
  return It == Definitions.end() ? nullptr : It->second;
}

/// Where the array starts that \p Address indexes: its distance from the
/// entry stack pointer without the part nobody knows.
std::optional<int64_t> ReachFinder::indexedFrom(const MedVar &Address,
                                                unsigned Depth) {
  if (Address.isConst() || !Depth--)
    return std::nullopt;
  if (const auto At = Places.offset(Address))
    return At;
  const MedOp *Def = definition(Address);
  // The runtime sets the registers a handler starts with; the operation that
  // stands for that copies nothing the function has.
  if (!Def || !Def->NumInputs ||
      Def->RegistrationRoot != MedOp::RegistrationRootKind::None)
    return std::nullopt;
  const auto Displaced = [&](unsigned Base, unsigned By,
                             int Sign) -> std::optional<int64_t> {
    const auto From = indexedFrom(Def->Inputs[Base], Depth);
    if (!From || !Def->Inputs[By].isConst())
      return From;
    return *From + Sign * llvm::SignExtend64<32>(Def->Inputs[By].ConstVal);
  };
  switch (Def->Opcode) {
  case NdOp::COPY:
  case NdOp::INT_ZEXT:
  case NdOp::SUBBYTES:
  case NdOp::INT_AND: // aligned down
    return indexedFrom(Def->Inputs[0], Depth);
  case NdOp::INT_ADD:
    if (Def->NumInputs < 2)
      return std::nullopt;
    if (const auto From = Displaced(0, 1, 1))
      return From;
    return Displaced(1, 0, 1);
  case NdOp::INT_SUB:
    return Def->NumInputs < 2 ? std::nullopt : Displaced(0, 1, -1);
  default:
    return std::nullopt;
  }
}

void ReachFinder::nameWords(int64_t At, unsigned Bytes, bool Selected) {
  if (!isArgument(At))
    return;
  for (int64_t Word = wordOf(At); Word < At + int64_t(Bytes);
       Word += WordBytes) {
    Reach.Named.insert(Word);
    if (Selected)
      Reach.Selected.insert(Word);
  }
}

void ReachFinder::access(const MedVar &Address, unsigned Bytes,
                         std::optional<int64_t> At, bool Read) {
  if (At) {
    nameWords(*At, Bytes, /*Selected=*/false);
    return;
  }
  if (auto It = Joins.find(valueKey(Address)); It != Joins.end()) {
    auto &Join = It->second;
    const auto &Output = Join.Phi->Output;
    if (Address.Size != Output.Size || Address.TheArch != Output.TheArch ||
        Address.RenameTag != Output.RenameTag) {
      Join.Derived = true;
    } else {
      Join.Bytes = std::max(Join.Bytes, Bytes);
      if (Read)
        Join.ReadBytes = std::max(Join.ReadBytes, Bytes);
    }
  }
  walk(Address);
}

/// A pointer that alternates between named arguments requires all of their
/// homes, but selecting one is not an open-ended walk. Only retire the joins
/// the read actually traversed. A separate indexed use can still walk them.
void ReachFinder::accountForJoins() {
  for (const auto &[Key, Join] : Joins) {
    if (!Join.Bytes)
      continue;
    const auto Choices = Places.fixedAlternatives(Join.Phi->Output);
    if (!Choices || Choices->Offsets.size() < 2 ||
        !llvm::all_of(Choices->Offsets, isArgument))
      continue;
    bool Escaped = false;
    for (const PhiNode *Phi : Choices->Joins)
      if (auto It = Joins.find(valueKey(Phi->Output)); It != Joins.end()) {
        if (Join.ReadBytes)
          It->second.Covered = true;
        Escaped |= It->second.Escaped;
      }
    for (int64_t At : Choices->Offsets) {
      nameWords(At, Join.Bytes, /*Selected=*/true);
      if (Join.ReadBytes) {
        const int64_t Last = wordOf(At + Join.ReadBytes - 1);
        Reach.LastSelectedRead =
            std::max(Reach.LastSelectedRead.value_or(Last), Last);
      }
      if (Escaped)
        Reach.Released.insert(wordOf(At));
    }
  }
  for (const auto &[Key, Join] : Joins)
    if (!Join.Covered || Join.Derived)
      for (const auto &[Pred, Arg] : Join.Phi->Args)
        if (!Arg.isConst())
          walk(Arg);
}

void ReachFinder::release(const MedVar &Address) {
  if (const auto At = Places.offset(Address)) {
    if (isArgument(*At))
      Reach.Released.insert(wordOf(*At));
    return;
  }
  if (auto It = Joins.find(valueKey(Address)); It != Joins.end())
    It->second.Escaped = true;
  walk(Address);
}

/// Goes on from \p Address to places nothing here gives.
void ReachFinder::walk(const MedVar &Address, const MedVar *JoinedRegister) {
  // An array of the function's own lies below the return address.  One of its
  // caller's that is counted from one starts at it.
  const auto From = indexedFrom(Address, limits::ir::kStackArgumentIndexDepth);
  if (!From || *From < 0 || *From > limits::ir::kMaxIncomingStackOffset)
    return;
  const int64_t Word = wordOf(std::max(*From, FirstArgument));
  // A realigned frame keeps the caller's stack pointer in a saved
  // register. Joining that address with scratch data is not a walk
  // unless the joined value is read. Argument registers may still
  // feed a call that has no explicit operands yet.
  if (JoinedRegister && JoinedRegister->Kind == MedVar::Reg &&
      !isArgumentRegister(*JoinedRegister)) {
    RegisterWalks.emplace_back(JoinedRegister, Word);
    return;
  }
  Reach.Walked = std::min(Reach.Walked.value_or(Word), Word);
}

/// Check the uses of saved-register joins and implicitly passed arguments
/// in one pass, only for registers that actually carry a stack address.
void ReachFinder::accountForRegisters(llvm::ArrayRef<MedVar> Held) {
  if (Held.empty() && RegisterWalks.empty())
    return;
  ValueSet Unused;
  for (const MedVar &V : Held)
    Unused.insert(valueKey(V));
  // A saved register can go through further joins before it is read.
  // Index only the carriers with a candidate walk. A PHI alone (even
  // a loop) is not a read, but crossing into an argument register is:
  // a call can consume that register before operands have been bound.
  llvm::SmallDenseSet<uint64_t, 4> Carriers;
  for (const auto &Walk : RegisterWalks)
    Carriers.insert(Walk.first->RegOff);
  const auto Tracked = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && Carriers.contains(V.RegOff);
  };
  llvm::DenseMap<ValueKey, const PhiNode *> Transfers;
  ValueSet Live;
  llvm::SmallVector<ValueKey, 4> Work;
  const auto Read = [&](const MedVar &V) {
    if (V.Kind != MedVar::Reg)
      return;
    const auto Key = valueKey(V);
    if (isArgumentRegister(V))
      Unused.erase(Key);
    else if (Tracked(V) && Live.insert(Key).second)
      Work.push_back(Key);
  };
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis) {
      const bool Transfer = Tracked(Phi.Output);
      if (Transfer)
        Transfers.try_emplace(valueKey(Phi.Output), &Phi);
      for (const auto &[Pred, Arg] : Phi.Args)
        if (!Transfer || isArgumentRegister(Arg))
          Read(Arg);
    }
    for (const MedOp &Op : Block.Ops)
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        Read(Op.Inputs[I]);
  }
  while (!Work.empty())
    if (const auto *Phi = Transfers.lookup(Work.pop_back_val()))
      for (const auto &[Pred, Arg] : Phi->Args)
        Read(Arg);
  for (const MedVar &V : Held)
    if (Unused.contains(valueKey(V)))
      release(V);
  for (const auto &[Joined, Word] : RegisterWalks)
    if (Live.contains(valueKey(*Joined)))
      Reach.Walked = std::min(Reach.Walked.value_or(Word), Word);
}

/// Whether \p Store writes outside the places of the stack the proof knows.
bool ReachFinder::isStoredElsewhere(const MedOp &Store) {
  return Store.Opcode == NdOp::STORE && !Places.offset(Store.Inputs[0]);
}

/// Whether the function records the return address it was called with outside
/// its stack, as one that fills a CONTEXT with its caller's registers does.
bool ReachFinder::recordsReturnAddress() {
  const auto IsReturnAddress = [&](const MedOp *Def) {
    for (unsigned Depth = limits::ir::kStackArgumentIndexDepth;
         Def && Def->Opcode == NdOp::COPY && Depth; --Depth)
      Def = definition(Def->Inputs[0]);
    if (!Def)
      return false;
    const auto Read = stackMemoryRead(*Def);
    return Read && Read->Bytes == WordBytes &&
           Places.offset(Def->Inputs[Read->AddressInput]) == 0;
  };
  return llvm::any_of(Func.Blocks, [&](const MedBlock &Block) {
    return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
      return isStoredElsewhere(Op) && IsReturnAddress(definition(Op.Inputs[1]));
    });
  });
}

StackArgumentReach ReachFinder::find() {
  // The address past a recorded return address is the stack pointer the
  // caller goes on with, and no argument.
  const bool RecordsCaller = recordsReturnAddress();
  llvm::SmallVector<MedVar, 4> Held;
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      if (!(Phi.Output.Kind == MedVar::Reg &&
            Phi.Output.RegOff == x86reg::RSP) &&
          !Places.offset(Phi.Output)) {
        if (Phi.Output.Kind == MedVar::Temp && Phi.Output.Size == WordBytes)
          Joins.try_emplace(valueKey(Phi.Output), JoinedAddress{&Phi});
        else
          for (const auto &[Pred, Arg] : Phi.Args)
            if (!Arg.isConst())
              walk(Arg, &Phi.Output);
      }
  }
  for (const MedBlock &Block : Func.Blocks) {
    // What a call may take in a register is no operand of it yet.
    llvm::DenseMap<uint64_t, MedVar> Registers;
    for (const MedOp &Op : Block.Ops) {
      if (Op.Dead)
        continue;
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        const MedVar &In = Op.Inputs[I];
        if (In.isConst())
          continue;
        // A memory FP operation consumes the address itself. A segmented
        // or malformed read neither proves a parameter nor hands its address
        // to a callee. Only the validated shape supplies the byte count.
        if (I == 1 && Op.Opcode == NdOp::INTRINSIC && Op.Inputs[0].isConst()) {
          const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
          if (isX86FPStateMemoryIntrinsic(Id) &&
              Id != Intrinsic::X86F16CStoreState) {
            if (const auto Read = stackMemoryRead(Op))
              access(In, Read->Bytes, ReadOffset(In), /*Read=*/true);
            continue;
          }
        }
        switch (stackAddressUse(Op, I)) {
        case StackAddressUse::Access:
          if (const auto Read = stackMemoryRead(Op))
            access(In, Read->Bytes, Places.offset(In), /*Read=*/true);
          else
            access(In, storesMXCSR(Op) ? sizeof(uint32_t) : Op.Inputs[1].Size,
                   Places.offset(In), /*Read=*/false);
          break;
        case StackAddressUse::Release:
          if (RecordsCaller && isStoredElsewhere(Op) &&
              Places.offset(In) == FirstArgument)
            break;
          release(In);
          break;
        case StackAddressUse::Derive:
          if (auto It = Joins.find(valueKey(In)); It != Joins.end())
            It->second.Derived = true;
          if (Op.Opcode == NdOp::SELECT && !Places.offset(Op.Output))
            walk(In);
          break;
        case StackAddressUse::Compare:
          break;
        }
      }
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        for (const auto &[Register, Value] : Registers)
          if (Places.offset(Value))
            release(Value);
        Registers.clear();
      }
      if (isArgumentRegister(Op.Output)) {
        Registers[Op.Output.RegOff] = Op.Output;
        if (const auto At = Places.offset(Op.Output); At && isArgument(*At))
          Held.push_back(Op.Output);
      }
    }
  }
  accountForJoins();
  accountForRegisters(Held);
  return std::move(Reach);
}

} // namespace

bool storesMXCSR(const MedOp &Op) {
  return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 2 &&
         Op.Inputs[0].isConst() && Op.Inputs[0].Size == sizeof(uint16_t) &&
         Op.Inputs[0].ConstVal == unsigned(Intrinsic::Stmxcsr) &&
         Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
         Op.MemoryOrdering == NdMemoryOrdering::None &&
         (Op.Inputs[1].Kind == MedVar::Reg ||
          Op.Inputs[1].Kind == MedVar::Temp || Op.Inputs[1].isConst()) &&
         intrinsicMemoryAddressSpaceShapeIsValid(Intrinsic::Stmxcsr,
                                                 Op.NumInputs, Op.Output.Size,
                                                 Op.Inputs[1].Size, 0, 0);
}

StackAddressUse stackAddressUse(const MedOp &Op, unsigned Input) {
  if (Input == 1 && storesMXCSR(Op))
    return StackAddressUse::Access;
  if (const auto Read = stackMemoryRead(Op);
      Read && Input == Read->AddressInput)
    return StackAddressUse::Access;
  switch (Op.Opcode) {
  case NdOp::STORE:
    return Input == 0 ? StackAddressUse::Access : StackAddressUse::Release;
  case NdOp::ATOMIC_XCHG:
  case NdOp::ATOMIC_ADD:
  case NdOp::ATOMIC_CMPXCHG:
  case NdOp::CALL:
  case NdOp::INDIR_CALL:
  case NdOp::INTRINSIC:
    return StackAddressUse::Release;
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESS:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::INT_CARRY:
  case NdOp::INT_SOVF:
  case NdOp::INT_SBOR:
  case NdOp::RETURN:
    return StackAddressUse::Compare;
  default:
    return StackAddressUse::Derive;
  }
}

std::optional<int64_t> StackArgumentReach::addressedFrom() const {
  if (Released.empty())
    return Walked;
  return std::min(Walked.value_or(*Released.begin()), *Released.begin());
}

std::optional<int64_t> StackArgumentReach::openFrom() const {
  std::optional<int64_t> First = Walked;
  for (const int64_t Word : Released)
    if (!Named.count(Word)) {
      First = std::min(First.value_or(Word), Word);
      break;
    }
  return First;
}

StackArgumentReach stackArgumentReach(
    const MedFunc &Func, EntryStackOffsetProof &Places,
    llvm::function_ref<std::optional<int64_t>(const MedVar &)> ReadOffset) {
  return ReachFinder(Func, Places, ReadOffset).find();
}

} // namespace neverd::med_calling_conv_detail

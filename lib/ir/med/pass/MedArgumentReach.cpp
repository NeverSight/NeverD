//===- MedArgumentReach.cpp - Bytes read through an argument --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Follows an address argument through the body of the function it is passed
/// to, and collects the bytes loaded and stored there.
///
//===----------------------------------------------------------------------===//

#include "MedArgumentReach.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedByteDemand.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <map>
#include <set>
#include <vector>

namespace neverd {
namespace {

using ValueSet = llvm::DenseSet<MedValueKey, MedValueKeyInfo>;

/// Whether \p Opcode compares two integers, or tells the carry or the overflow
/// of their sum or difference: its result is one bit.
bool comparesIntegers(NdOp Opcode) {
  switch (Opcode) {
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::INT_CARRY:
  case NdOp::INT_SOVF:
  case NdOp::INT_SBOR:
    return true;
  default:
    return false;
  }
}

/// What a value holds of the address. A join of two kinds is the first of
/// them, which permits nothing the other does not.
struct Held {
  enum Kind : uint8_t {
    /// The address, Distance bytes on. An index or a join leaves that open.
    Address,
    /// Some of its bytes.
    Part,
    /// Its difference from another value.
    Difference,
  } What = Address;
  std::optional<int64_t> Distance;
  /// The difference is one between two addresses, which counts what lies
  /// between them.
  bool Counts = false;

  bool operator==(const Held &) const = default;
};

class ArgumentReach {
public:
  ArgumentReach(const MedFunc &Callee, const TargetRegInfo &TRI,
                unsigned Position, llvm::ArrayRef<unsigned> Addresses,
                size_t &Budget)
      : Callee(Callee), TRI(TRI), Position(Position), Budget(Budget),
        Registers(TRI.integerArgumentLayout(BinaryFormat::COFF).Registers) {
    for (unsigned Other : Addresses)
      if (Other != Position && Other < Registers.size())
        OtherRegisters.push_back(Registers[Other]);
  }

  std::optional<ArgumentAccess> find() {
    if (Position >= Registers.size() || Callee.Blocks.empty() ||
        Callee.SkippedSSA || Callee.AnalystStackFrame ||
        Callee.SourceParametersBound ||
        Callee.EntryKind != StackEntryKind::Call ||
        !Callee.Blocks.front().Preds.empty() ||
        Callee.Blocks.front().StartAddr != Callee.Entry)
      return std::nullopt;
    if (!collectDefinitions() || !follow() || leftInRegister())
      return std::nullopt;
    return accesses();
  }

private:
  const MedFunc &Callee;
  const TargetRegInfo &TRI;
  unsigned Position;
  size_t &Budget;
  llvm::ArrayRef<uint64_t> Registers;
  std::vector<uint64_t> OtherRegisters;
  std::map<int, size_t> Blocks;
  /// The entry block's leading copies, which seed the incoming registers
  /// (`COPY RCX = RCX`).
  size_t LeadingCopies = 0;
  ValueSet Defined;
  /// The values that hold something of the address, and those that hold
  /// another address the caller passed.
  MedValueMap<Held> Holders;
  ValueSet Others;

  bool spend() {
    if (!Budget)
      return false;
    --Budget;
    return true;
  }

  uint64_t family(uint64_t Register) const {
    return Register / TRI.PointerSize;
  }

  bool isSeed(const MedBlock &Block, size_t Index) const {
    if (&Block != &Callee.Blocks.front() || Index >= LeadingCopies)
      return false;
    const MedOp &Op = Block.Ops[Index];
    return Op.NumInputs == 1 && Op.Output.Kind == MedVar::Reg &&
           Op.Inputs[0].Kind == MedVar::Reg && Op.Inputs[0].SSAVer == 0 &&
           Op.Inputs[0].Id == Op.Output.Id &&
           Op.Inputs[0].RegOff == Op.Output.RegOff &&
           Op.Inputs[0].Size == Op.Output.Size;
  }

  bool collectDefinitions() {
    for (const MedOp &Op : Callee.Blocks.front().Ops) {
      if (Op.Opcode != NdOp::COPY)
        break;
      ++LeadingCopies;
    }
    for (size_t B = 0; B < Callee.Blocks.size(); ++B) {
      const MedBlock &Block = Callee.Blocks[B];
      // The runtime may enter a handler with another frame's registers.
      if (!Blocks.emplace(Block.Id, B).second ||
          !Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty())
        return false;
      for (const PhiNode &Phi : Block.Phis)
        Defined.insert(medValueKey(Phi.Output));
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        if (!spend())
          return false;
        const MedOp &Op = Block.Ops[I];
        if (Op.Output.Size && !Op.Output.isConst() && !isSeed(Block, I))
          Defined.insert(medValueKey(Op.Output));
      }
    }
    return true;
  }

  /// Whether \p V is a register as the caller left it.
  bool isIncoming(const MedVar &V) const {
    return V.Kind == MedVar::Reg && V.SSAVer == 0 &&
           !Defined.count(medValueKey(V));
  }

  std::optional<Held> heldBy(const MedVar &V) const {
    if (const auto At = Holders.find(medValueKey(V)); At != Holders.end())
      return At->second;
    const bool Whole = V.Size == TRI.PointerSize;
    if (V.Kind == MedVar::Param && V.Id == static_cast<int>(Position))
      return Held{Whole ? Held::Address : Held::Part, 0};
    if (!isIncoming(V) || family(V.RegOff) != family(Registers[Position]))
      return std::nullopt;
    return Held{Whole && V.RegOff == Registers[Position] ? Held::Address
                                                         : Held::Part,
                0};
  }

  bool isOtherAddress(const MedVar &V) const {
    return Others.count(medValueKey(V)) ||
           (V.Size == TRI.PointerSize && isIncoming(V) &&
            llvm::is_contained(OtherRegisters, V.RegOff));
  }

  static bool isAddress(const std::optional<Held> &H) {
    return H && H->What == Held::Address;
  }

  /// What \p Op's output holds of the address, for an operation that only
  /// moves it, narrows it, or adds to or subtracts from it.
  std::optional<Held> formed(const MedOp &Op) const {
    if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1)
      return heldBy(Op.Inputs[0]);
    if (Op.NumInputs != 2)
      return std::nullopt;
    if (Op.Opcode == NdOp::SUBBYTES) {
      auto Of = heldBy(Op.Inputs[0]);
      return isAddress(Of) ? Held{Held::Part} : Of;
    }
    const bool Adds = Op.Opcode == NdOp::INT_ADD;
    if (!Adds && Op.Opcode != NdOp::INT_SUB)
      return std::nullopt;
    const unsigned First = Adds && !heldBy(Op.Inputs[0]) ? 1 : 0;
    const MedVar &By = Op.Inputs[1 - First];
    auto Of = heldBy(Op.Inputs[First]);
    const auto Second = heldBy(By);
    if (Of && By.isConst()) {
      const int64_t Added = llvm::SignExtend64(
          By.ConstVal,
          By.Size && By.Size < sizeof(uint64_t) ? By.Size * 8 : 64);
      int64_t Moved;
      if (Of->Distance &&
          !(Adds ? llvm::AddOverflow(*Of->Distance, Added, Moved)
                 : llvm::SubOverflow(*Of->Distance, Added, Moved)))
        Of->Distance = Moved;
      else
        Of->Distance.reset();
      return Of;
    }
    if (Adds)
      return isAddress(Of) && !Second ? std::optional(Held{Held::Address})
                                      : std::nullopt;
    // Taking a difference from something may give the address back.
    if ((!Of && !Second) || (Of && Of->What == Held::Difference) ||
        (Second && Second->What == Held::Difference))
      return std::nullopt;
    return Held{Held::Difference, std::nullopt,
                (isAddress(Of) || isOtherAddress(Op.Inputs[First])) &&
                    (isAddress(Second) || isOtherAddress(By))};
  }

  /// Whether \p Op divides its first input by the size of an element.
  static bool countsElements(const MedOp &Op) {
    if (Op.NumInputs != 2 || !Op.Inputs[1].isConst())
      return false;
    switch (Op.Opcode) {
    case NdOp::INT_RIGHT:
    case NdOp::INT_ASHR:
      return Op.Inputs[1].ConstVal >= 1;
    case NdOp::INT_DIV:
    case NdOp::INT_SDIV:
      return Op.Inputs[1].ConstVal >= 2;
    default:
      return false;
    }
  }

  /// Adds \p H to what \p Output holds. False where nothing follows such an
  /// output.
  bool note(const MedVar &Output, Held H, bool &Changed) {
    if (Output.Kind != MedVar::Temp && Output.Kind != MedVar::Reg)
      return false;
    if (H.What == Held::Address && Output.Size != TRI.PointerSize)
      H = Held{Held::Part};
    const auto [At, New] = Holders.try_emplace(medValueKey(Output), H);
    Held &Known = At->second;
    if (New) {
      Changed = true;
      return true;
    }
    const Held Before = Known;
    Known.What = std::min(Known.What, H.What);
    if (Known.Distance != H.Distance)
      Known.Distance.reset();
    Known.Counts = Known.Counts && H.Counts;
    Changed |= Known != Before;
    return true;
  }

  /// Finds every value that holds something of the address.
  bool follow() {
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (const MedBlock &Block : Callee.Blocks) {
        for (const PhiNode &Phi : Block.Phis) {
          const auto Take = [&](const MedVar &V) {
            auto H = heldBy(V);
            if (!H)
              return true;
            // What the other ways in bring is no distance from the address.
            H->Distance.reset();
            return note(Phi.Output, *H, Changed);
          };
          if ((Phi.ExceptionalEntry && !Take(*Phi.ExceptionalEntry)) ||
              !llvm::all_of(Phi.Args,
                            [&](const auto &Arg) { return Take(Arg.second); }))
            return false;
        }
        for (size_t I = 0; I < Block.Ops.size(); ++I) {
          if (!spend())
            return false;
          const MedOp &Op = Block.Ops[I];
          if (isSeed(Block, I))
            continue;
          if (const auto H = formed(Op)) {
            if (!note(Op.Output, *H, Changed))
              return false;
          } else if (movesOtherAddress(Op)) {
            Changed |= Others.insert(medValueKey(Op.Output)).second;
          }
        }
      }
    }
    return true;
  }

  bool movesOtherAddress(const MedOp &Op) const {
    if (!Op.NumInputs || Op.Output.Size != TRI.PointerSize ||
        !isOtherAddress(Op.Inputs[0]))
      return false;
    if (Op.Opcode == NdOp::COPY)
      return Op.NumInputs == 1;
    return (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
           Op.NumInputs == 2 && Op.Inputs[1].isConst();
  }

  /// The bytes loaded and stored at a constant distance, unless some use of
  /// the address may lead to others.
  std::optional<ArgumentAccess> accesses() {
    int64_t Begin = 0, End = 0;
    bool ReadsNumber = false;
    for (const MedBlock &Block : Callee.Blocks)
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        if (!spend())
          return std::nullopt;
        const MedOp &Op = Block.Ops[I];
        if (isSeed(Block, I))
          continue;
        for (unsigned K = 0; K < Op.NumInputs; ++K) {
          const auto H = heldBy(Op.Inputs[K]);
          if (!H)
            continue;
          if (comparesIntegers(Op.Opcode) ||
              (K == 0 && H->Counts && countsElements(Op))) {
            ReadsNumber = true;
            continue;
          }
          if (formed(Op))
            continue;
          const bool Loads = Op.Opcode == NdOp::LOAD && Op.NumInputs == 1;
          const bool Stores =
              Op.Opcode == NdOp::STORE && Op.NumInputs == 2 && K == 0;
          int64_t Last;
          if ((!Loads && !Stores) || !isAddress(H) || !H->Distance ||
              Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
              Op.MemoryOrdering != NdMemoryOrdering::None)
            return std::nullopt;
          const uint64_t Bytes = Loads ? Op.Output.Size : Op.Inputs[1].Size;
          if (!Bytes || llvm::AddOverflow(*H->Distance, int64_t(Bytes), Last))
            return std::nullopt;
          const bool Empty = Begin == End;
          Begin = Empty ? *H->Distance : std::min(Begin, *H->Distance);
          End = Empty ? Last : std::max(End, Last);
        }
      }
    for (const MedCallInfo &Call : Callee.CallInfos)
      if (llvm::any_of(Call.Args, [&](const MedVar &Arg) {
            return heldBy(Arg).has_value();
          }))
        return std::nullopt;
    return ArgumentAccess{{Begin, End}, ReadsNumber};
  }

  /// Whether something that takes over from the body, for good or as a call,
  /// may find the address in a register nothing says it reads.
  bool leftInRegister() {
    std::map<uint32_t, std::set<uint64_t>> Clobbered;
    for (const MedCallClobber &Clobber : Callee.CallClobbers) {
      if (heldBy(Clobber.PreservedInput))
        return true;
      if (Clobber.CallSiteId && Clobber.Value.Kind == MedVar::Reg)
        Clobbered[Clobber.CallSiteId].insert(family(Clobber.Value.RegOff));
    }
    const auto Preserved = [&](uint64_t Family) {
      return TRI.isCallPreserved(Family * TRI.PointerSize, TRI.PointerSize,
                                 BinaryFormat::COFF);
    };
    const auto PassesArguments = [&](uint64_t Family) {
      return llvm::any_of(Registers, [&](uint64_t Register) {
        return family(Register) == Family;
      });
    };
    std::vector<std::set<uint64_t>> AtEntry(Callee.Blocks.size());
    std::vector<bool> Reached(Callee.Blocks.size(), false);
    std::vector<size_t> Pending{0};
    AtEntry[0] = {family(Registers[Position])};
    Reached[0] = true;
    while (!Pending.empty()) {
      const size_t At = Pending.back();
      const MedBlock &Block = Callee.Blocks[At];
      Pending.pop_back();
      std::set<uint64_t> Families = AtEntry[At];
      bool Ends = false;
      for (size_t I = 0; I < Block.Ops.size() && !Ends; ++I) {
        if (!spend())
          return true;
        const MedOp &Op = Block.Ops[I];
        if (isSeed(Block, I))
          continue;
        // A call lists each argument register its summarized callee reads,
        // and what it reads is an operand.
        const bool Lists =
            Op.Opcode == NdOp::CALL && Op.CalleeRegisterArgs >= 0;
        if (Op.Opcode == NdOp::INTRINSIC) {
          if (!Families.empty())
            return true;
        } else if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
                   Op.Opcode == NdOp::INDIR_BR || Op.IsTailCall) {
          if (llvm::any_of(Families, [&](uint64_t Family) {
                return !Preserved(Family) &&
                       !(Lists && PassesArguments(Family));
              }))
            return true;
          if (const auto Site = Clobbered.find(Op.CallSiteId);
              Site != Clobbered.end())
            for (uint64_t Family : Site->second)
              Families.erase(Family);
        }
        Ends = Op.Opcode == NdOp::RETURN || Op.IsTailCall || Op.DoesNotReturn;
        if (Op.Output.Kind != MedVar::Reg || !Op.Output.Size)
          continue;
        if (heldBy(Op.Output))
          Families.insert(family(Op.Output.RegOff));
        else
          Families.erase(family(Op.Output.RegOff));
      }
      if (Ends)
        continue;
      // Any other end takes along the registers the body does not give back.
      if (Block.Succs.empty() && llvm::any_of(Families, [&](uint64_t Family) {
            return !Preserved(Family);
          }))
        return true;
      for (int Succ : Block.Succs) {
        const auto To = Blocks.find(Succ);
        if (To == Blocks.end())
          return true;
        std::set<uint64_t> &Entering = AtEntry[To->second];
        const size_t Before = Entering.size();
        Entering.insert(Families.begin(), Families.end());
        if (!Reached[To->second] || Entering.size() != Before) {
          Reached[To->second] = true;
          Pending.push_back(To->second);
        }
      }
    }
    return false;
  }
};

} // namespace

std::optional<ArgumentAccess> argumentReach(const MedFunc &Callee,
                                            const TargetRegInfo &TRI,
                                            unsigned Position,
                                            llvm::ArrayRef<unsigned> Addresses,
                                            size_t &Budget) {
  return ArgumentReach(Callee, TRI, Position, Addresses, Budget).find();
}

} // namespace neverd

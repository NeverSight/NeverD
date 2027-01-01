//===- IndirectJumpScope.cpp - Jumps that stay in their function ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// One forward pass over a function's registers finds the indirect jumps that
/// no tail call can be: the stack pointer's distance from the entry, numbers,
/// and what comes from the function's own code or a table of it.
///
//===----------------------------------------------------------------------===//

#include "IndirectJumpScope.h"

#include "neverd/ArchSupport.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/LowScalarConstant.h"
#include "neverd/lift/IntegerRegisters.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/Support/Error.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <compare>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {
namespace {

/// Whether this analysis follows the machine's frames and calls.
bool followsJumpsOf(Arch Machine) {
  return Machine == Arch::X86 || Machine == Arch::ARM || isRISCV(Machine) ||
         isMIPS(Machine) || isPowerPC(Machine);
}

/// The register a callee finds its own address in, where the calling
/// convention has one: a call or tail call through a register goes to what
/// this register holds.
std::optional<uint64_t> calleeAddressRegister(const BinaryImage &Image,
                                              va_t Function) {
  // Go code calls by its own convention on every machine.
  if (callRegisterContractOf(Image, Function, InvalidVA) !=
      CallRegisterContract::Platform)
    return std::nullopt;
  if (isPowerPC64ELFv2(Image.Arch))
    return integerreg::gpr(12);
  if (Image.MIPS && Image.MIPS->passesCalleeAddress())
    return mipsreg::T9;
  return std::nullopt;
}

/// A register or a temporary, by the bytes it takes.
struct Place {
  VnodeSpace Space = VnodeSpace::REG;
  uint64_t Offset = 0;
  uint16_t Size = 0;
  auto operator<=>(const Place &) const = default;
};

struct Value {
  enum Kind : uint8_t {
    Other,  ///< Constant and something unknown.
    Number, ///< Constant.
    Frame,  ///< The stack pointer at the entry, moved by Constant.
  };
  Kind K = Other;
  /// Constant counts from an address, not only from a number.
  bool Address = false;
  /// It may be an address of this function's own code.
  bool OwnCode = false;
  /// It was read from the slot the dynamic linker keeps its lazy binding
  /// resolver in.
  bool Resolver = false;
  uint64_t Constant = 0;

  bool operator==(const Value &) const = default;
};

/// What each place holds.  Nothing is known of a place that is absent.
using State = std::map<Place, Value>;

/// The input \p Op hands on, except for bits below the alignment of code.
const NdVar *handedOn(const LowOp &Op) {
  if (Op.NumInputs == 1 &&
      (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT ||
       Op.Opcode == NdOp::INT_SEXT))
    return &Op.Inputs[0];
  if (Op.NumInputs != 2 || !Op.Inputs[1].isConst() || !Op.Output.Size ||
      Op.Output.Size > sizeof(uint64_t))
    return nullptr;
  constexpr uint64_t LowBits = 3;
  const uint64_t Constant =
      Op.Inputs[1].Offset &
      llvm::maskTrailingOnes<uint64_t>(Op.Inputs[1].Size * 8u);
  const uint64_t Whole = llvm::maskTrailingOnes<uint64_t>(Op.Output.Size * 8u);
  switch (Op.Opcode) {
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
    return Constant == 0 ? &Op.Inputs[0] : nullptr;
  case NdOp::INT_OR:
    return Constant <= LowBits ? &Op.Inputs[0] : nullptr;
  case NdOp::INT_AND:
    return (Constant | LowBits) == Whole ? &Op.Inputs[0] : nullptr;
  case NdOp::SUBBYTES:
    // The low half of an address computed in a wider temporary.
    return Constant == 0 ? &Op.Inputs[0] : nullptr;
  default:
    return nullptr;
  }
}

class JumpScope {
  const LowFunc &Function;
  const BinaryImage &Image;
  const TargetRegInfo &TRI;
  const Place StackPointer;
  const uint64_t AddressMask;
  /// What a call keeps, in the order of the offsets.
  std::vector<TargetRegisterRange> Preserved;
  const std::set<va_t> *const Entries;
  const std::set<va_t> &Labels;
  /// The function's own code: what the image states, the blocks found so far,
  /// and the bytes up to the next known function.
  const ExceptionAddressRange Owned;
  /// Where the blocks start, in order, and where the last of them ends.
  std::vector<va_t> Found;
  va_t FoundEnd = 0;
  ExceptionAddressRange UpToNext;
  /// What i386 position-independent code counts its table entries from.
  const std::optional<va_t> GlobalOffsetTable;
  const std::optional<uint64_t> CalleeAddress;
  size_t Remaining;

  bool charge(size_t Work) {
    const bool Paid = Work <= Remaining;
    Remaining = Paid ? Remaining - Work : 0;
    return Paid;
  }

  /// Whether \p Code stands between blocks of this function.  One of its
  /// parts may stand far from it, with other functions between the two.
  bool amongBlocks(va_t Code) const {
    const auto Behind = std::upper_bound(Found.begin(), Found.end(), Code);
    if (Behind == Found.begin() || Code >= FoundEnd)
      return false;
    if (!Entries)
      return true;
    const auto Next = Entries->upper_bound(Code);
    return Next == Entries->begin() || *std::prev(Next) <= *std::prev(Behind);
  }

  va_t codeAt(uint64_t Address) const {
    return normalizeCodeAddress(Address & AddressMask, Image.Arch, Image.Mode);
  }

  /// Whether a call may go to \p Code: to the entry of a function, this one's
  /// included, or to the stub of an import.
  bool isCallee(va_t Code) const {
    return Code == Function.Entry || (Entries && Entries->count(Code)) ||
           Image.isImportStubAt(Code);
  }

  /// Whether \p Address lies inside this function.  A \p Difference of two
  /// labels names no function, so it may lead up to the next one that is known.
  bool ownCode(uint64_t Address, bool Difference = false) const {
    const va_t Code = codeAt(Address);
    return !isCallee(Code) && (amongBlocks(Code) || Owned.contains(Code) ||
                               (Difference && UpToNext.contains(Code)));
  }

  bool mayLeadInside(const Value &V) const {
    return V.OwnCode ||
           (V.K != Value::Frame && V.Address && ownCode(V.Constant));
  }

  /// Whether a jump to \p Target stays in this function.  One that says itself
  /// which address it goes to hides no other, so what stands there is a part of
  /// this function only where that is known: the walk may have come to it
  /// through a veneer, which a Thumb function's jumps to ARM code pass.
  bool leadsInside(const Value &Target) const {
    if (Target.K != Value::Number || Target.OwnCode)
      return mayLeadInside(Target);
    const va_t Code = codeAt(Target.Constant);
    return Target.Address && !isCallee(Code) &&
           (Owned.contains(Code) ||
            std::binary_search(Found.begin(), Found.end(), Code));
  }

  /// Whether a number may be the address it stands for.  In an image that a
  /// loader moves, only the program counter and relocations make addresses,
  /// and the thunk that reads the program counter gives a plain number.
  bool mayBeAddress(uint64_t Number) const {
    return GlobalOffsetTable == Number ||
           (Image.numbersAreAddresses() &&
            Number >= limits::kMinGlobalDataAddr);
  }

  /// Whether the word at \p Slot stays what the file has there.  The dynamic
  /// linker binds a linkage slot, which first names the stub that reads it.
  bool keepsItsWord(va_t Slot) const {
    const Segment *Holder = Image.getSegmentFor(Slot);
    return Holder &&
           (!Holder->isWritable() || Image.CodePtrRelocSlots.count(Slot) ||
            (Image.numbersAreAddresses() &&
             !Image.hasRelocationProvenanceAt(Slot)));
  }

  bool holdsAddress(va_t Slot, uint64_t Word) const {
    return mayBeAddress(Word) || Image.hasRelocationProvenanceAt(Slot);
  }

  std::optional<uint64_t> wordAt(va_t At, uint16_t Size) const {
    if (Size != sizeof(uint32_t) && Size != sizeof(uint64_t))
      return std::nullopt;
    const uint8_t *Bytes = Image.readVA(At, Size);
    if (!Bytes)
      return std::nullopt;
    return readPtr(Bytes, Size == sizeof(uint64_t),
                   archLittleEndian(Image.Arch));
  }

  /// Whether a table of this function's code starts at \p At, whose entries
  /// are addresses or distances from the table or the global offset table.
  bool startsOwnTable(va_t At, uint16_t Size) const {
    constexpr unsigned Looked = 2 * limits::kMinJumpTableEntries;
    unsigned Own = 0;
    for (unsigned I = 0; I < Looked; ++I) {
      const va_t Slot = At + uint64_t{I} * Size;
      const auto Word = wordAt(Slot, Size);
      if (!Word || !keepsItsWord(Slot))
        break;
      const bool Address = holdsAddress(Slot, *Word);
      // A word that names a function, or that a relocation makes a pointer, is
      // no distance.
      if (Image.CodePtrRelocSlots.count(Slot) ||
          (Address && isCallee(codeAt(*Word)))) {
        Own += ownCode(*Word);
        continue;
      }
      const auto Distance =
          static_cast<uint64_t>(llvm::SignExtend64(*Word, Size * 8u));
      Own +=
          (Address && ownCode(*Word)) || ownCode(At + Distance, true) ||
          (GlobalOffsetTable && ownCode(*GlobalOffsetTable + Distance, true));
    }
    return Own >= limits::kMinJumpTableEntries;
  }

  Value valueOf(const State &S, const NdVar &V) const {
    Value Result;
    if (V.isConst()) {
      Result.K = Value::Number;
      Result.Constant =
          V.Offset & llvm::maskTrailingOnes<uint64_t>(V.Size * 8u);
      Result.Address =
          isAddressProvenance(V.Provenance) || mayBeAddress(Result.Constant);
      return Result;
    }
    const auto It = S.find({V.Space, V.Offset, V.Size});
    return It == S.end() ? Result : It->second;
  }

  /// What a load of \p Size bytes from \p Address gives.
  Value loaded(const Value &Address, uint16_t Size) const {
    Value Result;
    const va_t At = Address.Constant & AddressMask;
    if (Address.K == Value::Frame)
      return Result;
    const auto IsResolver = [&](va_t Slot) {
      return Image.hasRuntimeCallablePointerSlotAt(
          Slot, RuntimeCallablePointerSlotKind::ELFLazyResolver);
    };
    if (Address.K == Value::Number) {
      if (!Address.Address)
        return Result;
      // The dynamic linker fills that slot, whatever the file has in it.
      Result.Resolver = IsResolver(At);
      if (Result.Resolver)
        return Result;
      const auto Word = wordAt(At, Size);
      if (Word && (keepsItsWord(At) || !ownCode(*Word))) {
        Result.K = Value::Number;
        Result.Constant = *Word;
        Result.Address = holdsAddress(At, *Word);
        // The program may keep the addresses of several labels there.
        Result.OwnCode = Result.Address && ownCode(*Word);
      }
      return Result;
    }
    Result.OwnCode = Address.Address && startsOwnTable(At, Size);
    if (GlobalOffsetTable) {
      const va_t Beside = (*GlobalOffsetTable + At) & AddressMask;
      Result.OwnCode |= startsOwnTable(Beside, Size);
      Result.Resolver = IsResolver(Beside);
    }
    return Result;
  }

  Value sum(const Value &Left, const Value &Right) const {
    Value Result;
    Result.OwnCode = Left.OwnCode || Right.OwnCode;
    const bool OfFrame = Left.K == Value::Frame || Right.K == Value::Frame;
    const bool Moves = Left.K == Value::Number || Right.K == Value::Number;
    if (OfFrame && !Moves)
      return Result;
    if (OfFrame)
      Result.K = Value::Frame;
    else if (Left.K == Value::Number && Right.K == Value::Number)
      Result.K = Value::Number;
    Result.Address = !OfFrame && (Left.Address || Right.Address);
    Result.Constant = Left.Constant + Right.Constant;
    return Result;
  }

  Value join(const Value &Left, const Value &Right) const {
    if (Left == Right)
      return Left;
    Value Result;
    Result.OwnCode = mayLeadInside(Left) || mayLeadInside(Right);
    return Result;
  }

  State join(const State &Left, const State &Right) const {
    State Result;
    const auto Add = [&](const Place &At, const Value &V) {
      if (V != Value{})
        Result.emplace(At, V);
    };
    for (const auto &[At, V] : Left) {
      const auto It = Right.find(At);
      Add(At, join(V, It == Right.end() ? Value{} : It->second));
    }
    for (const auto &[At, V] : Right)
      if (!Left.count(At))
        Add(At, join(V, Value{}));
    return Result;
  }

  static void write(State &S, const NdVar &Out, Value V) {
    if (!Out.Size || (!Out.isReg() && !Out.isTemp()))
      return;
    // No place is wider than a vector register.
    constexpr uint64_t Widest = 64;
    auto It = S.lower_bound(
        {Out.Space, Out.Offset < Widest ? 0 : Out.Offset - Widest, 0});
    while (It != S.end() && It->first.Space == Out.Space &&
           It->first.Offset < Out.Offset + Out.Size)
      It = Out.Offset < It->first.Offset + It->first.Size ? S.erase(It)
                                                          : std::next(It);
    if (Out.Size > sizeof(uint64_t))
      return;
    V.Constant &= llvm::maskTrailingOnes<uint64_t>(Out.Size * 8u);
    if (V != Value{})
      S.insert_or_assign({Out.Space, Out.Offset, Out.Size}, V);
  }

  Value resultOf(const State &S, const LowOp &Op) const {
    Value Folded;
    Folded.K = Value::Number;
    const auto Known = [&](const NdVar &V) -> std::optional<uint64_t> {
      const Value Held = valueOf(S, V);
      if (Held.K != Value::Number)
        return std::nullopt;
      Folded.Address |= Held.Address;
      return Held.Constant;
    };
    if (const auto Constant = lowScalarConstantResult(Op, Known)) {
      Folded.Constant = *Constant;
      Folded.Address |= mayBeAddress(*Constant);
      return Folded;
    }
    if (const NdVar *Input = handedOn(Op))
      return valueOf(S, *Input);
    if (Op.Opcode == NdOp::LOAD) {
      const auto Memory = lowMemoryOperands(Op);
      if (!Memory.Complete || !Memory.Address ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return {};
      return loaded(valueOf(S, *Memory.Address), Memory.AccessSize);
    }
    if (Op.NumInputs == 2 && Op.Opcode == NdOp::INT_ADD)
      return sum(valueOf(S, Op.Inputs[0]), valueOf(S, Op.Inputs[1]));
    if (Op.NumInputs == 2 && Op.Opcode == NdOp::INT_SUB) {
      Value Taken = valueOf(S, Op.Inputs[1]);
      if (Taken.K != Value::Number)
        return {};
      Taken.Constant = -Taken.Constant;
      return sum(valueOf(S, Op.Inputs[0]), Taken);
    }
    if (Op.NumInputs == 3 && Op.Opcode == NdOp::SELECT)
      return join(valueOf(S, Op.Inputs[1]), valueOf(S, Op.Inputs[2]));
    return {};
  }

  /// Temporaries live for one instruction.
  static void withoutTemporaries(State &S) {
    S.erase(S.lower_bound({VnodeSpace::TEMP, 0, 0}),
            S.upper_bound({VnodeSpace::TEMP, UINT64_MAX, UINT16_MAX}));
  }

  void forgetCalled(State &S) const {
    std::erase_if(S, [&](const auto &Item) {
      const Place &At = Item.first;
      if (At.Space != VnodeSpace::REG)
        return false;
      const auto Behind = std::upper_bound(
          Preserved.begin(), Preserved.end(), At.Offset,
          [](uint64_t Offset, const TargetRegisterRange &Kept) {
            return Offset < Kept.Offset;
          });
      if (Behind == Preserved.begin())
        return true;
      const TargetRegisterRange &Kept = *std::prev(Behind);
      return At.Offset + At.Size > Kept.Offset + Kept.Bytes;
    });
  }

  /// Whether the register a callee expects its address in holds another value
  /// than \p Jump, in \p Block, goes to.  A value is named by the operation
  /// that made it here, or by the register that brought it.
  bool passesOtherAddress(const LowBlock &Block, const LowOp &Jump) const {
    if (!CalleeAddress)
      return false;
    using Name = std::pair<const LowOp *, uint64_t>;
    std::map<std::pair<VnodeSpace, uint64_t>, Name> Names;
    const auto NameOf = [&](VnodeSpace Space, uint64_t Offset) -> Name {
      const auto It = Names.find({Space, Offset});
      return It == Names.end() ? Name{nullptr, Offset} : It->second;
    };
    for (const LowOp &Op : Block.Ops) {
      if (&Op == &Jump)
        break;
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        Names.clear();
        continue;
      }
      if (!Op.Output.Size)
        continue;
      const NdVar *Input = handedOn(Op);
      Names.insert_or_assign({Op.Output.Space, Op.Output.Offset},
                             Input && !Input->isConst()
                                 ? NameOf(Input->Space, Input->Offset)
                                 : Name{&Op, 0});
    }
    const Name Passed = NameOf(VnodeSpace::REG, *CalleeAddress);
    const Name Taken = NameOf(Jump.Inputs[0].Space, Jump.Inputs[0].Offset);
    return Passed != Taken && (Passed.first || Taken.first);
  }

  /// What \p Jump goes to.  A constant operand is the slot the target is read
  /// from.
  Value targetOf(const State &S, const LowOp &Jump) const {
    if (Jump.NumInputs != 1)
      return {};
    const Value Operand = valueOf(S, Jump.Inputs[0]);
    return Jump.Inputs[0].isConst() ? loaded(Operand, TRI.PointerSize)
                                    : Operand;
  }

  /// Whether \p Jump may go to a label.  One that names the address it goes to
  /// goes nowhere else.
  bool mayEnterLabel(const State &S, const LowOp &Jump) const {
    const Value Target = targetOf(S, Jump);
    return Target.K != Value::Number || !Target.Address || Target.OwnCode ||
           Labels.count(codeAt(Target.Constant));
  }

  bool staysInside(const State &S, const LowBlock &Block,
                   const LowInstructionBoundary &Boundary,
                   const LowOp &Jump) const {
    if (Jump.NumInputs != 1)
      return false;
    const Value Target = targetOf(S, Jump);
    if (leadsInside(Target))
      return true;
    // The first entry of a linkage table pushes a word for the resolver.
    const Value Stack =
        valueOf(S, NdVar::reg(StackPointer.Offset, StackPointer.Size));
    if (Stack.K == Value::Frame && !Target.Resolver &&
        llvm::SignExtend64(Stack.Constant, StackPointer.Size * 8u) < 0)
      return true;
    return Boundary.Mode != InstructionMode::MIPS16 &&
           passesOtherAddress(Block, Jump);
  }

  /// Run \p Block from \p S.  Collect its jumps that stay in \p Inside, and in
  /// \p AtLabels what the labels find that its jump may go to.
  bool run(const LowBlock &Block, State &S, std::set<va_t> *Inside,
           std::optional<State> *AtLabels = nullptr) {
    for (const LowInstructionBoundary &Boundary : Block.InstructionBoundaries) {
      if (!charge(1 + Boundary.OpCount))
        return false;
      const bool Guarded = hasLowInstructionControlFlag(
          Boundary.ControlFlags, LowInstructionControlFlag::InstructionGuard);
      std::optional<State> Skipped;
      if (Guarded) {
        if (!charge(2 * S.size()))
          return false;
        Skipped = S;
      }
      for (uint64_t I = 0; I < Boundary.OpCount; ++I) {
        const LowOp &Op = Block.Ops[Boundary.FirstOp + I];
        if (Op.Opcode == NdOp::INDIR_BR) {
          if (Inside && staysInside(S, Block, Boundary, Op))
            Inside->insert(Boundary.Address);
          // One whose table is known goes where its edges lead.
          if (AtLabels && (Guarded || Block.Succs.empty()) &&
              mayEnterLabel(S, Op)) {
            if (!charge(S.size()))
              return false;
            *AtLabels = S;
            withoutTemporaries(**AtLabels);
          }
          continue;
        }
        const bool Calls =
            Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
        if (Calls && !charge(2 * S.size()))
          return false;
        const Value Result = Calls ? Value{} : resultOf(S, Op);
        if (Calls)
          forgetCalled(S);
        write(S, Op.Output, Result);
      }
      withoutTemporaries(S);
      // An instruction whose condition fails has no effect, and one that
      // returns has none on what follows it.
      if (Skipped) {
        const uint64_t Last = Boundary.FirstOp + Boundary.OpCount - 1;
        S = Boundary.OpCount && Block.Ops[Last].Opcode == NdOp::RETURN
                ? std::move(*Skipped)
                : join(S, *Skipped);
      }
    }
    return true;
  }

public:
  JumpScope(const LowFunc &Function, const BinaryImage &Image,
            ExceptionAddressRange Owned, const std::set<va_t> *Entries,
            const std::set<va_t> &Labels, size_t MaxWork)
      : Function(Function), Image(Image), TRI(getTargetRegInfo(Image.Arch)),
        StackPointer{VnodeSpace::REG, TRI.StackPointer,
                     TRI.addressRegisterBytes()},
        AddressMask(llvm::maskTrailingOnes<uint64_t>(TRI.PointerSize * 8u)),
        Preserved(TRI.callPreservedRanges(Image.abiFormat())), Entries(Entries),
        Labels(Labels), Owned(Owned),
        GlobalOffsetTable(Image.linkedI386GlobalOffsetTable()),
        CalleeAddress(calleeAddressRegister(Image, Function.Entry)),
        Remaining(MaxWork) {
    std::sort(Preserved.begin(), Preserved.end(),
              [](const TargetRegisterRange &A, const TargetRegisterRange &B) {
                return A.Offset < B.Offset;
              });
    if (Entries) {
      const auto Next = Entries->upper_bound(Function.Entry);
      UpToNext = {Function.Entry, Next == Entries->end() ? InvalidVA : *Next};
      // The last function goes no further than the code it stands in.
      if (const Segment *Code = Image.getSegmentFor(Function.Entry))
        UpToNext.End = std::min(UpToNext.End, Code->VA + Code->Size);
    }
  }

  std::set<va_t> run() {
    if (auto Inside = solve())
      return *Inside;
    std::set<va_t> Every;
    for (const LowBlock &Block : Function.Blocks)
      for (const LowOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::INDIR_BR)
          Every.insert(Op.Addr);
    return Every;
  }

private:
  /// What run() gives, or nothing where the work ran out.
  std::optional<std::set<va_t>> solve() {
    using Jumps = std::set<va_t>;
    if (auto Error = validateLowInstructionBoundaries(
            Function, LowInstructionBoundaryRequirement::Required)) {
      llvm::consumeError(std::move(Error));
      return Jumps();
    }
    const size_t Count = Function.Blocks.size();
    std::vector<std::optional<State>> In(Count);
    std::vector<int> LabelBlocks;
    // Blocks stand in the order of their addresses, which leaves few of them
    // to run again.
    std::set<int> Work;
    for (size_t I = 0; I < Count; ++I) {
      const LowBlock &Block = Function.Blocks[I];
      if (!charge(1 + Block.Succs.size()))
        return std::nullopt;
      if (Block.Id != static_cast<int>(I))
        return Jumps();
      for (const int Succ : Block.Succs)
        if (Succ < 0 || static_cast<size_t>(Succ) >= Count)
          return Jumps();
      Found.push_back(Block.StartAddr);
      FoundEnd = std::max(FoundEnd, Block.EndAddr);
      const bool IsLabel = Labels.count(Block.StartAddr) != 0;
      if (IsLabel)
        LabelBlocks.push_back(Block.Id);
      if (Block.StartAddr == Function.Entry) {
        In[I].emplace();
        In[I]->insert({StackPointer, Value{Value::Frame}});
      } else if (!Block.ExceptionalPreds.empty() ||
                 (!IsLabel &&
                  Function.ModuleAnalysisRoots.count(Block.StartAddr))) {
        // Nothing is known where code enters from outside.  A label is a root
        // as well, but only the jumps of this function come to it.
        In[I].emplace();
      } else {
        continue;
      }
      Work.insert(Block.Id);
    }
    std::sort(Found.begin(), Found.end());
    // Add \p From to what \p To holds, and tell whether that changed it.
    const auto Add = [&](const State &From, std::optional<State> &To) {
      if (!To) {
        To = From;
        return true;
      }
      State Joined = join(*To, From);
      if (Joined == *To)
        return false;
      To = std::move(Joined);
      return true;
    };
    // What the labels find, whichever jump came to them.  Until one is known
    // to, a label says nothing: its code is no entry of the function.
    std::optional<State> AtLabels;
    while (!Work.empty()) {
      const int Id = *Work.begin();
      Work.erase(Work.begin());
      State Out = *In[Id];
      std::optional<State> ToLabels;
      if (!run(Function.Blocks[Id], Out, nullptr,
               LabelBlocks.empty() ? nullptr : &ToLabels))
        return std::nullopt;
      for (const int Succ : Function.Blocks[Id].Succs) {
        if (!charge(1 + Out.size()))
          return std::nullopt;
        if (Add(Out, In[Succ]))
          Work.insert(Succ);
      }
      if (!ToLabels || !Add(*ToLabels, AtLabels))
        continue;
      for (const int Label : LabelBlocks) {
        if (!charge(1 + AtLabels->size()))
          return std::nullopt;
        if (Add(*AtLabels, In[Label]))
          Work.insert(Label);
      }
    }
    // What a block nothing leads to does itself still counts.
    Jumps Inside;
    for (size_t I = 0; I < Count; ++I) {
      State Start = In[I] ? std::move(*In[I]) : State();
      if (!run(Function.Blocks[I], Start, &Inside))
        return std::nullopt;
    }
    return Inside;
  }
};

} // namespace

std::set<va_t>
indirectJumpsWithin(const LowFunc &Function, const BinaryImage &Image,
                    ExceptionAddressRange Owned, const std::set<va_t> *Entries,
                    const std::set<va_t> &Labels, size_t MaxWork) {
  if (!followsJumpsOf(Image.Arch))
    return {};
  return JumpScope(Function, Image, Owned, Entries, Labels, MaxWork).run();
}

} // namespace neverd

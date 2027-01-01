//===- RegistrationBorrowedCall.cpp - PE32 borrowed callback --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Check both straight-line bodies when a wrapper forwards its arguments
/// to the code pointer it received. A stack-pop answer for the wrapper
/// alone cannot bind an indirect call to this particular callback.
///
//===----------------------------------------------------------------------===//

#include "RegistrationBorrowedCall.h"

#include "RegistrationABIPrivate.h"

#include "neverd/Limits.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/LowMaskedMerges.h"
#include "neverd/ir/low/RegistrationABI.h"
#include "neverd/ir/low/SourceFrameAnalysis.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <map>
#include <utility>

namespace neverd::x86_registration {
namespace {

using registration_abi::chargeCalleeWork;
constexpr int64_t Word = sizeof(uint32_t);

enum Origin {
  Scalar,
  Argument, // a scalar word still in the form in which it arrived
  Callback,
  Slot,
  Original,
  Next,
  Stack,
  Aligned,
  Saved,
  ImageCell,
  External,
  Difference,
  Opaque
};

struct Value {
  Origin Base;
  int64_t Offset = 0;
  uint16_t Width = Word;

  bool scalar() const { return Base == Scalar || Base == Argument; }
  bool object() const { return Base == Original || Base == Next; }
  bool stack() const { return Base == Stack || Base == Aligned; }
  bool operator==(const Value &) const = default;
};

struct Invocation {
  const BinaryImage &Image;
  const LowOp &Call;
  va_t Target;
  // A scalar-only call has no access to the parent or external memory.
  std::optional<int32_t> Pointer;
  int32_t Initial;
  size_t &Work;
  BorrowedCallEffects Result;

  bool Replaced = false;

  Value current() const {
    return Replaced ? Value{Next, Result.Replacement}
                    : Value{Original, Initial};
  }

  bool access(Value Address, uint16_t Bytes, bool Write) {
    const int64_t At = Address.Offset;
    if (!Pointer || !Bytes || !llvm::isInt<32>(At) ||
        (Address.Base == Slot ? At != *Pointer || Bytes != Word
                              : !Address.object() || (At < *Pointer + Word &&
                                                      *Pointer < At + Bytes)))
      return false;
    // The parent records the slot itself once for the entire call.
    if (Address.Base == Slot)
      return true;
    using Kind = OutlinedFilterUse::Kind;
    Result.Uses.push_back({Write ? Kind::Write : Kind::Read,
                           static_cast<int32_t>(At), Call.Addr, Bytes});
    return true;
  }
};

/// A separate stack for each activation. Only the argument words cross
/// the call. In particular an address of a spill or a saved register
/// cannot be forwarded to the second activation.
class Activation {
  Invocation &Site;
  bool Leaf;
  llvm::ArrayRef<Value> Inputs;
  std::map<int64_t, Value> Cells;
  std::map<uint64_t, Value> Regs;
  std::map<uint64_t, Value> Temps;
  std::map<size_t, uint8_t> Partial;
  std::set<size_t> Preserved;
  int64_t SP = 0;
  // The padding below the saved registers is unknown. Number aligned
  // cells down from the pre-mask top and forbid references across it
  // from either direction. No particular entry alignment is assumed.
  struct AlignedFrame {
    int64_t Top;
    int64_t MaxPadding;
  };
  std::optional<AlignedFrame> Area;
  bool Restored = false;
  bool ReadOld = false;
  bool ReadNew = false;
  bool Called = false;

  static constexpr uint64_t Nonvolatile[] = {x86reg::RBX, x86reg::RBP,
                                             x86reg::RSI, x86reg::RDI};

  std::optional<Value> read(const NdVar &V) const {
    if (V.isConst()) {
      if (isDataAddressProvenance(V.Provenance) && V.Size == Word &&
          V.Offset <= UINT32_MAX)
        return Value{ImageCell, static_cast<int64_t>(V.Offset)};
      if (isAddressProvenance(V.Provenance))
        return std::nullopt;
      return Value{Scalar, 0, V.Size};
    }
    if ((!V.isReg() && !V.isTemp()) || !V.Size)
      return std::nullopt;
    const auto &Values = V.isReg() ? Regs : Temps;
    const auto It = Values.find(V.Offset);
    if (It == Values.end() || V.Size > It->second.Width)
      return std::nullopt;
    if (V.Size < It->second.Width) {
      if (!It->second.scalar())
        return std::nullopt;
      return Value{Scalar, 0, V.Size};
    }
    return It->second;
  }

  bool inStackArea(Value Address) const {
    if (Address.Base == Aligned)
      return Area && Address.Offset < Area->Top;
    return !Area || Address.Offset >= Area->Top;
  }

  bool write(const NdVar &Out, Value V) {
    if (Out.isTemp()) {
      Temps.insert_or_assign(Out.Offset, V);
      return true;
    }
    if (!Out.isReg())
      return false;
    if (Out.Offset == x86reg::RSP) {
      if (!V.stack() || Out.Size != Word || V.Offset > 0 || V.Offset % Word ||
          V.Offset < -limits::kMaxFrameSize)
        return false;
      if (V.Base == Aligned) {
        if (!Area || V.Offset > Area->Top ||
            V.Offset < Area->MaxPadding - limits::kMaxFrameSize)
          return false;
      } else if (Area) {
        if (V.Offset != Area->Top)
          return false;
        Area.reset();
        Restored = true;
      }
      if (SP < V.Offset)
        Cells.erase(Cells.lower_bound(SP), Cells.lower_bound(V.Offset));
      SP = V.Offset;
    } else if (Out.Offset >= x86reg::CF && Out.Offset <= x86reg::OF) {
      if (Out.Size != 1)
        return false;
    } else {
      if (Out.Offset > x86reg::RDI || Out.Offset % x86reg::GeneralRegStride ||
          Out.Size > Word || V.Base == Opaque || V.Base == Difference ||
          (V.Base == Saved && V.Offset != static_cast<int64_t>(Out.Offset)))
        return false;
      // A fault can precede the restoring pop. Include registers
      // holding the address of this activation as well as the parent's.
      if (V.object() || V.Base == Slot || V.stack())
        Site.Result.FaultRegisters.insert(Out.Offset);
    }
    Regs.insert_or_assign(Out.Offset, V);
    return true;
  }

  std::optional<Value> load(Value Address, uint16_t Bytes) {
    const auto At = Address.Offset;
    if (Address.stack()) {
      if (!inStackArea(Address) || Bytes != Word || At < SP || At % Word || !At)
        return std::nullopt;
      if (At > 0) {
        if (static_cast<uint64_t>(At / Word) > Inputs.size())
          return std::nullopt;
        return Inputs[At / Word - 1];
      }
      const auto It = Cells.find(At);
      if (It == Cells.end())
        return std::nullopt;
      return It->second;
    }
    if (!Site.Pointer)
      return std::nullopt;
    // A volatile input can fault. Its address comes from an image word,
    // never from the fresh, unescaped parent or an activation's stack.
    // Only the loaded scalar may contribute to the result.
    if (Leaf && Bytes == Word && Address.Base == ImageCell &&
        registration_abi::hasSEHCallbackImageMemory(Site.Image, At, Word, true,
                                                    Site.Work))
      return Value{External};
    if (Leaf && Bytes == Word && Address.Base == External)
      return Value{Scalar};
    if (!Site.access(Address, Bytes, false))
      return std::nullopt;
    if (Address.Base == Slot) {
      if (Site.Replaced)
        ReadNew = true;
      else
        ReadOld = true;
      return Site.current();
    }
    return Value{Scalar, 0, Bytes};
  }

  bool store(Value Address, Value V) {
    const auto At = Address.Offset;
    if (Address.stack()) {
      if (!inStackArea(Address) || V.Width != Word || At < SP || At >= 0 ||
          At % Word || V.stack() || V.Base == Opaque || V.Base == Difference)
        return false;
      Cells.insert_or_assign(At, V);
      return true;
    }
    if (!Site.access(Address, V.Width, true))
      return false;
    if (Address.Base != Slot)
      return V.scalar();
    if (!Leaf || !ReadOld || Site.Replaced ||
        V != Value{Next, Site.Result.Replacement})
      return false;
    Site.Replaced = true;
    return true;
  }

  /// The x86 lifter computes all flags. Only equality of whole object
  /// addresses can be observed after a change of layout. Leave the other
  /// flag computations opaque until their next definition.
  std::optional<Value> transfer(const LowOp &Op, size_t Index) const {
    if (!isSourceFrameScalarTransfer(Op.Opcode) || !Op.NumInputs)
      return std::nullopt;
    const auto Width = Op.Output.Size;
    const auto A = read(Op.Inputs[0]);
    if (!A)
      return std::nullopt;
    const auto Code = Op.Opcode;
    if (Code == NdOp::COPY && Op.NumInputs == 1 && Width == A->Width)
      return A;
    if ((Code == NdOp::INT_ZEXT && Op.NumInputs == 1 && A->Width == Word &&
         Width == sizeof(va_t)) &&
        (A->stack() || A->object() || A->Base == Slot || A->Base == ImageCell ||
         A->Base == External))
      return Value{A->Base, A->Offset, Width};
    // An LEA restoring the saved stack pointer takes the low word of
    // its zero-extended address. This does not allow truncating a pointer
    // to fewer than the architectural address bits.
    if (!Site.Pointer && Code == NdOp::SUBBYTES && A->stack() &&
        A->Width == sizeof(va_t) && Width == Word && Op.NumInputs == 2 &&
        Op.Inputs[1].isConst() && Op.Inputs[1].Offset == 0)
      return Value{A->Base, A->Offset};
    if ((A->stack() || A->object()) && Op.NumInputs == 2 && A->Width == Word &&
        Width == Word && (Code == NdOp::INT_ADD || Code == NdOp::INT_SUB) &&
        Op.Inputs[1].isConst() && Op.Inputs[1].Size == Word &&
        !isAddressProvenance(Op.Inputs[1].Provenance)) {
      const auto Step = llvm::SignExtend64(Op.Inputs[1].Offset, Word * 8);
      const auto At = A->Offset + (Code == NdOp::INT_ADD ? Step : -Step);
      if (!llvm::isInt<32>(At))
        return std::nullopt;
      return Value{A->Base, At};
    }
    if (Code == NdOp::INT_SUB && A->object() && Op.NumInputs == 2 &&
        Width == Word && Op.Output.isTemp()) {
      const auto B = read(Op.Inputs[1]);
      if (B && B->object() && B->Width == Word && A->Width == Word)
        return Value{Difference};
    }
    if (Code == NdOp::INT_EQUAL && A->Base == Difference && Op.NumInputs == 2 &&
        Op.Inputs[1].isConst() && !Op.Inputs[1].Offset &&
        Op.Inputs[1].Size == Word)
      return Value{Scalar, 0, Width};
    if (Preserved.count(Index))
      return Value{Scalar, 0, Width};
    bool Plain = A->scalar();
    for (unsigned I = 1; I < Op.NumInputs; ++I) {
      const auto Other = read(Op.Inputs[I]);
      if (!Other)
        return std::nullopt;
      Plain &= Other->scalar();
    }
    return Value{Plain ? Scalar : Opaque, 0, Width};
  }

  bool invoke(const LowOp &Op) {
    if (Leaf || Called || (Site.Pointer && !ReadOld) || Op.NumInputs != 1 ||
        Op.Output != NdVar::reg(x86reg::RAX, Word) ||
        read(Op.Inputs[0]) != Value{Callback} ||
        !chargeCalleeWork(Site.Work, Inputs.size()))
      return false;
    std::vector<Value> Words;
    auto At = SP;
    for (const auto &V : Inputs) {
      if (V.Base == Callback)
        continue;
      const auto It = Cells.find(At);
      if ((Area && At >= Area->Top) || It == Cells.end() || It->second != V)
        return false;
      Words.push_back(V);
      Cells.erase(It);
      At += Word;
    }
    Activation Callee(Site, true, Words);
    if (!Callee.run(Site.Target))
      return false;
    // The wrapper can write through the returned pointer as well as
    // through its snapshots of the slot before and after this call.
    const auto Result = Callee.read(Op.Output);
    Called = true;
    Temps.clear();
    Regs.erase(x86reg::RCX);
    Regs.erase(x86reg::RDX);
    Regs.erase(Regs.lower_bound(x86reg::CF), Regs.upper_bound(x86reg::OF));
    if (!Site.Pointer) {
      // This activation returns both halves. The wrapper may propagate
      // carry from the low word into the callback's high word.
      const auto DX = NdVar::reg(x86reg::RDX, Word);
      const auto High = Callee.read(DX);
      if (!High || !High->scalar() || !write(DX, *High))
        return false;
    }
    return Result && write(Op.Output, *Result);
  }

  bool step(const LowOp &Op, size_t Index) {
    if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Op.MemoryOrdering != NdMemoryOrdering::None)
      return false;
    if (Op.Opcode == NdOp::INDIR_CALL)
      return invoke(Op);
    if (!Site.Pointer && Op.Opcode == NdOp::INT_AND && Op.NumInputs == 2 &&
        Op.Output == NdVar::reg(x86reg::RSP, Word) &&
        Op.Inputs[0] == Op.Output && Op.Inputs[1].isConst() &&
        Op.Inputs[1].Size == Word &&
        !isAddressProvenance(Op.Inputs[1].Provenance)) {
      const uint32_t Alignment =
          0u - static_cast<uint32_t>(Op.Inputs[1].Offset);
      if (Area || Restored || Alignment < Word ||
          !llvm::isPowerOf2_32(Alignment))
        return false;
      Area = AlignedFrame{SP, int64_t(Alignment) - 1};
      return write(Op.Output, {Aligned, SP});
    }
    if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1) {
      const auto Address = read(Op.Inputs[0]);
      if (!Address)
        return false;
      const auto V = load(*Address, Op.Output.Size);
      return V && write(Op.Output, *V);
    }
    if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2) {
      const auto Address = read(Op.Inputs[0]);
      const auto V = read(Op.Inputs[1]);
      return Address && V && store(*Address, *V);
    }
    auto V = transfer(Op, Index);
    if (!V)
      return false;
    if (const auto It = Partial.find(Index); It != Partial.end()) {
      const auto Previous = read(Op.Output);
      if (!Previous || !Previous->scalar())
        V->Width = It->second;
    }
    return write(Op.Output, *V);
  }

  bool returns(const LowOp &Op) const {
    if (Op.Opcode != NdOp::RETURN || Op.NumInputs != 1 || SP || Area ||
        Op.Inputs[0] != NdVar::reg(x86reg::RAX, Word) ||
        registration_abi::checkedNearReturnStackPop(Site.Image, Op.Addr) != 0 ||
        (Site.Pointer && (!ReadOld || !Site.Replaced)))
      return false;
    for (const auto Reg : Nonvolatile)
      if (read(NdVar::reg(Reg, Word)) != Value{Saved, int64_t(Reg)})
        return false;
    const auto Result = read(Op.Inputs[0]);
    if (!Site.Pointer) {
      const auto High = read(NdVar::reg(x86reg::RDX, Word));
      return (Leaf || Called) && Result && Result->scalar() && High &&
             High->scalar();
    }
    if (Leaf)
      return Result == Value{Original, Site.Initial} ||
             Result == Site.current();
    return Called && ReadNew && Result && Result->scalar();
  }

public:
  Activation(Invocation &Site, bool Leaf, llvm::ArrayRef<Value> Inputs)
      : Site(Site), Leaf(Leaf), Inputs(Inputs) {
    Regs.emplace(x86reg::RSP, Value{Stack});
    for (const auto Reg : Nonvolatile)
      Regs.emplace(Reg, Value{Saved, int64_t(Reg)});
    // PUSH EAX can reserve space before the first argument load. Its
    // unknown incoming value cannot serve as a scalar or an address.
    Regs.emplace(x86reg::RAX, Value{Saved, x86reg::RAX});
  }

  bool run(va_t Entry) {
    if (!registration_abi::isPlainRegistrationCalleeEntry(Site.Image, Entry) ||
        !chargeCalleeWork(Site.Work, 1))
      return false;
    const auto F = registration_abi::readPlainCalleeGraph(Site.Image, Entry,
                                                          "borrowed-callback");
    std::vector<ExceptionAddressRange> Code;
    if (!F || F->Blocks.size() != 1 ||
        !registration_abi::collectCalleeCodeRanges(*F, Site.Image, Site.Work,
                                                   Code))
      return false;
    const auto &Body = F->Blocks.front();
    if (Body.StartAddr != Entry || !Body.Succs.empty() || Body.Ops.empty() ||
        Body.Ops.back().Addr + 1 != Body.EndAddr ||
        !chargeCalleeWork(Site.Work,
                          Body.Ops.size() + Body.InstructionBoundaries.size()))
      return false;
    Decoder Dec;
    if (!Dec.init(Site.Image))
      return false;
    for (const auto &Boundary : Body.InstructionBoundaries)
      if (!registration_abi::hasImmutableCalleeInstruction(Site.Image, Boundary,
                                                           Dec))
        return false;
    findMaskedMerges(Body, Partial, Preserved);
    va_t Instruction = InvalidVA;
    for (const auto &[Index, Op] : llvm::enumerate(Body.Ops)) {
      if (Instruction != Op.Addr) {
        Temps.clear();
        Instruction = Op.Addr;
      }
      if (&Op == &Body.Ops.back())
        return returns(Op);
      if (!step(Op, Index))
        return false;
    }
    return false;
  }
};

bool checkedCallbackSite(const BinaryImage &Image, const LowOp &Call,
                         const CallbackArgument &Passed, size_t Count,
                         size_t &Work) {
  const auto &Store = Passed.Store;
  if (Image.IsRelocatable || Call.Opcode != NdOp::CALL || Call.NumInputs != 1 ||
      Call.Output != NdVar::reg(x86reg::RAX, Word) ||
      !Call.Inputs[0].isConst() || Call.Inputs[0].Size != Word ||
      Store.Opcode != NdOp::STORE || Store.NumInputs != 2 ||
      !Store.Inputs[1].isConst() || Store.Inputs[1].Size != Word ||
      !isCodeAddressProvenance(Store.Inputs[1].Provenance) ||
      Store.Addr >= Call.Addr || Passed.Index >= Count ||
      Count > limits::kMaxCallArgs ||
      !chargeCalleeWork(Work,
                        Passed.Block.InstructionBoundaries.size() + Count))
    return false;
  const auto Entry = Store.Inputs[1].Offset;
  const auto Wrapper = Call.Inputs[0].Offset;
  Decoder Dec;
  if (Wrapper == Entry || !Dec.init(Image))
    return false;
  for (const auto Site : {Store.Addr, Call.Addr}) {
    const auto &Bounds = Passed.Block.InstructionBoundaries;
    const auto B = llvm::find_if(
        Bounds, [&](const auto &Boundary) { return Boundary.Address == Site; });
    if (B == Bounds.end() ||
        !registration_abi::hasImmutableCalleeInstruction(Image, *B, Dec))
      return false;
  }
  return true;
}

} // namespace

std::optional<BorrowedCallEffects>
checkedBorrowedCall(const BinaryImage &Image, const LowOp &Call,
                    const CallbackArgument &Passed,
                    llvm::ArrayRef<std::optional<int32_t>> Arguments,
                    int32_t Pointer, int32_t Initial, size_t &Work) {
  if (!checkedCallbackSite(Image, Call, Passed, Arguments.size(), Work) ||
      Arguments[Passed.Index])
    return std::nullopt;
  const auto Entry = Passed.Store.Inputs[1].Offset;
  const auto Wrapper = Call.Inputs[0].Offset;
  std::optional<int32_t> Replacement;
  std::vector<Value> Words;
  bool HasSlot = false;
  for (const auto &[Index, At] : llvm::enumerate(Arguments)) {
    if (Index == Passed.Index)
      Words.push_back({Callback});
    else if (!At)
      Words.push_back({Argument, static_cast<int64_t>(Index)});
    else if (*At == Pointer && !HasSlot) {
      Words.push_back({Slot, *At});
      HasSlot = true;
    } else if (*At != Pointer && !Replacement) {
      Words.push_back({Next, *At});
      Replacement = *At;
    } else
      return std::nullopt;
  }
  if (!HasSlot || !Replacement || Initial == Pointer ||
      getCheckedX86CalleeStackPop(Image, Entry, &Work) != 0)
    return std::nullopt;
  Invocation Site{Image, Call, Entry, Pointer, Initial, Work, {*Replacement}};
  if (!Activation(Site, false, Words).run(Wrapper))
    return std::nullopt;
  return std::move(Site.Result);
}

std::optional<std::set<uint64_t>>
checkedForwardedPair(const BinaryImage &Image, const LowOp &Call,
                     const CallbackArgument &Passed, size_t Count,
                     size_t &Work) {
  if (Count <= 1 || !checkedCallbackSite(Image, Call, Passed, Count, Work))
    return std::nullopt;
  const auto Entry = Passed.Store.Inputs[1].Offset;
  if (getCheckedX86CalleeStackPop(Image, Entry, &Work) != 0)
    return std::nullopt;
  std::vector<Value> Words;
  for (size_t Index = 0; Index < Count; ++Index)
    Words.push_back(Index == Passed.Index
                        ? Value{Callback}
                        : Value{Argument, static_cast<int64_t>(Index)});
  Invocation Site{Image, Call, Entry, std::nullopt, 0, Work, {}};
  if (!Activation(Site, false, Words).run(Call.Inputs[0].Offset))
    return std::nullopt;
  return std::move(Site.Result.FaultRegisters);
}

} // namespace neverd::x86_registration

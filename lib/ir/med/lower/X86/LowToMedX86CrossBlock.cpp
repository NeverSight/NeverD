//===- LowToMedX86CrossBlock.cpp - Partial writes read whole --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Carries a write of part of a register that keeps the register's other
/// bytes, as x86's AL, AH, AX and legacy XMM writes and the AVR's writes of
/// half a pair do, to the wider reads fixupPartialWritesX86 does not reach.
///
/// SSA names each view of a register by itself, so a wider read takes the
/// wider view's own variable, which such a write leaves as it was. Within a
/// block fixupPartialWritesX86 splices the partial writes into the wider
/// reads after them. It cannot do so for a read in another block or in the
/// next round of a loop, nor for one no operand shows: a return hands back
/// the second word of its result, and a call nothing describes takes its
/// arguments, in registers neither names. For those the write has to define
/// the whole register too.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace neverd {

namespace {

/// A set of a register's bytes, a bit for each.
using ByteSet = uint64_t;
/// A set of a register's partly written views, a bit for each.
using ViewSet = uint32_t;

/// Bytes of a register, by the first one's place in it.
struct RegisterBytes {
  uint64_t Offset = 0;
  uint64_t Size = 0;

  bool overlaps(const RegisterBytes &Other) const {
    return Offset < Other.Offset + Other.Size && Other.Offset < Offset + Size;
  }
  bool contains(const RegisterBytes &Other) const {
    return Offset <= Other.Offset && Other.Offset + Other.Size <= Offset + Size;
  }
  bool operator==(const RegisterBytes &) const = default;

  ByteSet set() const {
    return llvm::maskTrailingOnes<ByteSet>(static_cast<unsigned>(Size))
           << Offset;
  }
};

/// What an operation does to a partly written register.
struct RegisterAccess {
  enum class Kind : uint8_t {
    /// Reads Bytes under a name that none of Views holds whole.
    Read,
    /// May take an argument in the register, or hand back a result in it,
    /// without an operand that names it.
    Argument,
    Result,
    /// A call leaves something else in Bytes, and in all of Views.
    Clobber,
    /// Writes Bytes, which hold all of Views.
    Write,
  };
  Kind What = Kind::Read;
  ViewSet Views = 0;
  ByteSet Bytes = 0;
  /// Which of the register's partial writes a Write is.
  std::optional<size_t> Partial;
};

/// A register some operations write a part of.
struct PartlyWrittenRegister {
  struct Write {
    size_t Block, Op;
    /// Which of Views it writes.
    size_t View;
    /// Whether a wider read may take what it writes.
    bool ReadWider = false;
  };
  uint16_t Size = 0;
  /// The parts written, each once.
  std::vector<RegisterBytes> Views;
  std::vector<Write> Writes;
  /// What the function does to the register, block after block, and where
  /// each block's begin.
  std::vector<RegisterAccess> Accesses;
  std::vector<size_t> FirstAccess;

  llvm::MutableArrayRef<RegisterAccess> accessesOf(size_t Block) {
    const size_t End = Block + 1 < FirstAccess.size() ? FirstAccess[Block + 1]
                                                      : Accesses.size();
    return llvm::MutableArrayRef(Accesses).slice(FirstAccess[Block],
                                                 End - FirstAccess[Block]);
  }
};

/// Partly written registers by the offset of the whole register.
using PartlyWrittenRegisters = std::map<uint64_t, PartlyWrittenRegister>;

/// The ways between a function's blocks, each by its place in the function.
struct BlockWays {
  explicit BlockWays(const MedFunc &Func);

  using Places = llvm::SmallVector<size_t, 2>;
  std::vector<Places> Preds, Succs;
  /// The handlers an exception in the block enters, and the blocks each
  /// handler is entered from.
  std::vector<Places> Handlers, Guarded;
};

/// The registers an operation may read without naming them.
struct UnnamedReads {
  /// A call's integer arguments in order.
  llvm::ArrayRef<uint64_t> Arguments;
  /// The second word a return hands back.
  std::optional<uint64_t> SecondResult;

  /// How \p Op may read the register at \p Offset so, if it does.
  std::optional<RegisterAccess::Kind> kindOf(const MedOp &Op,
                                             uint64_t Offset) const;
};

} // namespace

BlockWays::BlockWays(const MedFunc &Func)
    : Preds(Func.Blocks.size()), Succs(Func.Blocks.size()),
      Handlers(Func.Blocks.size()), Guarded(Func.Blocks.size()) {
  std::map<int, size_t> PlaceOf;
  for (size_t Block = 0; Block < Func.Blocks.size(); ++Block)
    PlaceOf.emplace(Func.Blocks[Block].Id, Block);
  for (size_t Block = 0; Block < Func.Blocks.size(); ++Block) {
    for (const int Succ : Func.Blocks[Block].Succs)
      if (const auto It = PlaceOf.find(Succ); It != PlaceOf.end()) {
        Succs[Block].push_back(It->second);
        Preds[It->second].push_back(Block);
      }
    for (const ExceptionalEdge &Edge : Func.Blocks[Block].ExceptionalPreds)
      if (const auto It = PlaceOf.find(Edge.BlockId); It != PlaceOf.end()) {
        Handlers[It->second].push_back(Block);
        Guarded[Block].push_back(It->second);
      }
  }
}

std::optional<RegisterAccess::Kind>
UnnamedReads::kindOf(const MedOp &Op, uint64_t Offset) const {
  if (Op.Opcode == NdOp::RETURN)
    return SecondResult == Offset ? std::optional(RegisterAccess::Kind::Result)
                                  : std::nullopt;
  if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
    return std::nullopt;
  const auto Argument = llvm::find(Arguments, Offset);
  if (Argument == Arguments.end())
    return std::nullopt;
  // A described call has an operand for each argument, but for the ones
  // beyond a variadic callee's named parameters.
  const bool IsVariadic =
      Op.CalleeVariadicFrom >= 0 || Op.CalleeVariadicRegisterFrom >= 0;
  if (Op.SourceCallHint || Op.ExactArguments ||
      (!IsVariadic && (Op.CalleeRegisterArgs >= 0 || Op.IntegerCallSignature ||
                       Op.ScalarCallSignature)) ||
      std::distance(Arguments.begin(), Argument) < Op.CalleeRegisterArgs)
    return std::nullopt;
  return RegisterAccess::Kind::Argument;
}

/// Whether \p Op names bytes of the register it reads, and writes none.
static bool namesReadBytes(const MedOp &Op) {
  if (Op.Opcode != NdOp::SUBBYTES || Op.NumInputs == 0 ||
      Op.Inputs[0].Kind != MedVar::Reg)
    return false;
  const MedVar &From = Op.Inputs[0];
  return RegisterBytes{From.RegOff, From.Size}.contains(
      {Op.Output.RegOff, Op.Output.Size});
}

static PartlyWrittenRegisters partlyWrittenRegisters(const MedFunc &Func,
                                                     const TargetRegInfo &TRI) {
  PartlyWrittenRegisters Registers;
  for (size_t Block = 0; Block < Func.Blocks.size(); ++Block) {
    const std::vector<MedOp> &Ops = Func.Blocks[Block].Ops;
    for (size_t I = 0; I < Ops.size(); ++I) {
      const MedVar &Output = Ops[I].Output;
      // The alias table decides, not a size: a write of EAX clears the rest
      // of RAX, one of XMM0 keeps the upper half of YMM0.
      if (Output.Kind != MedVar::Reg || Output.Size == 0 ||
          TRI.writeZeroExtends(Output.RegOff, Output.Size))
        continue;
      const auto [Offset, Size] = TRI.findWideReg(Output.RegOff, Output.Size);
      if (Size <= Output.Size || namesReadBytes(Ops[I]) ||
          TRI.subRegByteOffset(Output.RegOff, Output.Size, Offset, Size) < 0)
        continue;
      PartlyWrittenRegister &Register = Registers[Offset];
      Register.Size = Size;
      const RegisterBytes View{Output.RegOff - Offset, Output.Size};
      const auto Found = std::ranges::find(Register.Views, View);
      Register.Writes.push_back(
          {Block, I,
           static_cast<size_t>(std::distance(Register.Views.begin(), Found))});
      if (Found == Register.Views.end())
        Register.Views.push_back(View);
    }
  }
  return Registers;
}

/// The views of \p Register for which \p Holds.
template <typename Predicate>
static ViewSet viewsThat(const PartlyWrittenRegister &Register,
                         Predicate Holds) {
  ViewSet Views = 0;
  for (size_t I = 0; I < Register.Views.size(); ++I)
    if (Holds(Register.Views[I]))
      Views |= ViewSet{1} << I;
  return Views;
}

/// Fill in what \p Func does to each of \p Registers.
static void findAccesses(const MedFunc &Func, PartlyWrittenRegisters &Registers,
                         const UnnamedReads &Unnamed, const TargetRegInfo &TRI,
                         BinaryFormat Format) {
  const auto RegisterOf = [&](const MedVar &V) {
    auto It = Registers.end();
    if (V.Kind != MedVar::Reg || V.Size == 0)
      return It;
    It = Registers.upper_bound(V.RegOff);
    if (It == Registers.begin())
      return Registers.end();
    --It;
    return RegisterBytes{It->first, It->second.Size}.contains(
               {V.RegOff, V.Size})
               ? It
               : Registers.end();
  };
  std::map<uint64_t, size_t> NextWrite;
  for (size_t Block = 0; Block < Func.Blocks.size(); ++Block) {
    for (auto &[Offset, Register] : Registers)
      Register.FirstAccess.push_back(Register.Accesses.size());
    // The views the block has given their bytes since something wrote any of
    // them last. A read of one takes that, not the register's.
    llvm::SmallVector<MedVar, 8> Defined;
    const std::vector<MedOp> &Ops = Func.Blocks[Block].Ops;
    for (size_t I = 0; I < Ops.size(); ++I) {
      const MedOp &Op = Ops[I];
      for (unsigned J = 0; J < Op.NumInputs; ++J) {
        const MedVar &Read = Op.Inputs[J];
        const auto It = RegisterOf(Read);
        if (It == Registers.end() ||
            llvm::any_of(Defined, [&](const MedVar &View) {
              return View.Id == Read.Id;
            }))
          continue;
        const RegisterBytes Named{Read.RegOff - It->first, Read.Size};
        RegisterBytes Taken = Named;
        if (Op.Opcode == NdOp::SUBBYTES && J == 0 && Op.NumInputs == 2 &&
            Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal < Read.Size) {
          Taken.Offset += Op.Inputs[1].ConstVal;
          Taken.Size = std::min<uint64_t>(Op.Output.Size,
                                          Read.Size - Op.Inputs[1].ConstVal);
        }
        It->second.Accesses.push_back(
            {RegisterAccess::Kind::Read,
             viewsThat(It->second,
                       [&](const RegisterBytes &View) {
                         return Taken.overlaps(View) && !View.contains(Named);
                       }),
             Taken.set(), std::nullopt});
      }
      const bool IsCall =
          Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
      if (IsCall)
        llvm::erase_if(Defined, [&](const MedVar &View) {
          return callClobbersRegister(Op, View.RegOff, View.Size, TRI, Format);
        });
      if (IsCall || Op.Opcode == NdOp::RETURN)
        for (auto &[Offset, Register] : Registers) {
          if (const auto Kind = Unnamed.kindOf(Op, Offset))
            Register.Accesses.push_back({*Kind, 0, 0, std::nullopt});
          if (!IsCall)
            continue;
          RegisterAccess Clobber{RegisterAccess::Kind::Clobber, 0, 0,
                                 std::nullopt};
          Clobber.Views = viewsThat(Register, [&](const RegisterBytes &View) {
            return callClobbersRegister(Op, Offset + View.Offset,
                                        static_cast<uint16_t>(View.Size), TRI,
                                        Format);
          });
          for (size_t K = 0; K < Register.Views.size(); ++K)
            if ((Clobber.Views >> K) & 1)
              Clobber.Bytes |= Register.Views[K].set();
          if (callClobbersRegister(Op, Offset, Register.Size, TRI, Format))
            Clobber.Bytes = RegisterBytes{0, Register.Size}.set();
          if (Clobber.Bytes)
            Register.Accesses.push_back(Clobber);
        }
      const auto Write = [&](const MedVar &Output) {
        const auto It = RegisterOf(Output);
        if (It == Registers.end())
          return;
        // A projection writes nothing, and names what the register holds.
        if (!namesReadBytes(Op))
          llvm::erase_if(Defined, [&](const MedVar &View) {
            return RegisterBytes{View.RegOff, View.Size}.overlaps(
                {Output.RegOff, Output.Size});
          });
        Defined.push_back(Output);
        PartlyWrittenRegister &Register = It->second;
        const RegisterBytes Written{Output.RegOff - It->first, Output.Size};
        size_t &Next = NextWrite[It->first];
        std::optional<size_t> Partial;
        if (Next < Register.Writes.size() &&
            Register.Writes[Next].Block == Block &&
            Register.Writes[Next].Op == I &&
            Register.Views[Register.Writes[Next].View] == Written)
          Partial = Next++;
        // A write that clears the rest of the register has an operation behind
        // it that does.
        if (Partial || Written.Size == Register.Size)
          Register.Accesses.push_back(
              {RegisterAccess::Kind::Write,
               viewsThat(Register,
                         [&](const RegisterBytes &View) {
                           return Written.contains(View);
                         }),
               Written.set(), Partial});
      };
      Write(Op.Output);
      for (const MedVar &Output : Op.IntrinsicOutputs)
        Write(Output);
    }
  }
}

/// Decide which of the reads of \p Register that name none of its wider
/// views read all of it even so.
///
/// An unnamed read does where the function set every byte, or was passed the
/// ones it keeps: \p IsParameter says that the register carries a parameter, as
/// a read of the low byte it was entered with does. Other bytes a call or the
/// function's caller left there are nobody's value: a compiler that sets a
/// narrow argument or result alone leaves such bytes above it.
///
/// A read of a part does, if \p IsJoined, where ways meet of which one has set
/// the whole register. SSA construction joins the whole there as well as the
/// part, and what follows the part through the join compares the two
/// (return_contract::selectsShiftedReturnAcrossJoins).
static void settleReads(const MedFunc &Func, const BlockWays &Ways,
                        PartlyWrittenRegister &Register, bool IsParameter,
                        bool IsJoined, bool KernelRegparm) {
  /// Which bytes on some way hold what the function was entered with, what a
  /// call or the exception runtime left there, what a write of the whole
  /// register did, and what ways brought that meet behind such a write.
  struct Held {
    ByteSet Entered = 0, Left = 0, Set = 0, Joined = 0;

    bool add(const Held &Other) {
      const Held Before = *this;
      Entered |= Other.Entered;
      Left |= Other.Left;
      Set |= Other.Set;
      Joined |= Other.Joined;
      return *this != Before;
    }
    void write(ByteSet Bytes) {
      Entered &= ~Bytes;
      Left &= ~Bytes;
      Joined &= ~Bytes;
    }
    bool operator==(const Held &) const = default;
  };
  const ByteSet All = RegisterBytes{0, Register.Size}.set();
  std::vector<Held> AtStart(Func.Blocks.size());
  std::vector<size_t> Pending;
  for (size_t Block = 0; Block < Func.Blocks.size(); ++Block) {
    const MedBlock &Here = Func.Blocks[Block];
    if (Here.isRuntimeEntry())
      AtStart[Block].Left = All;
    else if (Here.isFunctionEntry(Func.Entry) || Ways.Preds[Block].empty())
      AtStart[Block].Entered = All;
    else
      continue;
    Pending.push_back(Block);
  }
  const auto Walk = [&](size_t Block, auto Visit) {
    Held Now = AtStart[Block];
    for (RegisterAccess &Access : Register.accessesOf(Block))
      switch (Access.What) {
      case RegisterAccess::Kind::Read:
        IsParameter |= (Now.Entered & Access.Bytes & 1) != 0;
        // A read of AH, DH or CH can be the only use of the incoming
        // argument before its updated word reaches an unnamed call.
        if (KernelRegparm && Access.Bytes == RegisterBytes{1, 1}.set())
          IsParameter |= (Now.Entered & Access.Bytes) != 0;
        [[fallthrough]];
      case RegisterAccess::Kind::Argument:
      case RegisterAccess::Kind::Result:
        Visit(Access, Now);
        break;
      case RegisterAccess::Kind::Clobber:
        Now.write(Access.Bytes);
        Now.Left |= Access.Bytes;
        break;
      case RegisterAccess::Kind::Write:
        Now.write(Access.Bytes);
        if (!Access.Partial)
          Now.Set |= Access.Bytes;
        break;
      }
    return Now;
  };
  while (!Pending.empty()) {
    const size_t Block = Pending.back();
    Pending.pop_back();
    const Held Now = Walk(Block, [](const RegisterAccess &, const Held &) {});
    for (const size_t Succ : Ways.Succs[Block]) {
      Held AtEdge = Now;
      if (IsJoined && Ways.Preds[Succ].size() > 1)
        AtEdge.Joined |= Now.Set;
      if (AtStart[Succ].add(AtEdge))
        Pending.push_back(Succ);
    }
  }
  const ViewSet AllViews =
      viewsThat(Register, [](const RegisterBytes &) { return true; });
  for (size_t Block = 0; Block < Func.Blocks.size(); ++Block)
    Walk(Block, [&](RegisterAccess &Access, const Held &Now) {
      if (Access.What == RegisterAccess::Kind::Read) {
        if (Access.Bytes & Now.Joined)
          Access.Views |= viewsThat(Register, [&](const RegisterBytes &View) {
            return (View.set() & Access.Bytes) != 0;
          });
        return;
      }
      const bool TakesEntered =
          Access.What == RegisterAccess::Kind::Argument && IsParameter;
      if (!Now.Left && (!Now.Entered || TakesEntered))
        Access = {RegisterAccess::Kind::Read, AllViews, All, std::nullopt};
    });
}

/// Mark the partial writes of \p Register that a wider read may take bytes
/// of, on some way from there.
static void findWiderReads(const BlockWays &Ways,
                           PartlyWrittenRegister &Register) {
  // The views a wider read may take bytes of, from the start of each block
  // on, unless something writes them first.
  std::vector<ViewSet> Wanted(Ways.Succs.size());
  std::vector<size_t> Pending(Ways.Succs.size());
  for (size_t Block = 0; Block < Pending.size(); ++Block)
    Pending[Block] = Block;
  while (!Pending.empty()) {
    const size_t Block = Pending.back();
    Pending.pop_back();
    // The operation that throws may be any of the block's.
    ViewSet InHandlers = 0;
    for (const size_t Handler : Ways.Handlers[Block])
      InHandlers |= Wanted[Handler];
    ViewSet Later = InHandlers;
    for (const size_t Succ : Ways.Succs[Block])
      Later |= Wanted[Succ];
    for (const RegisterAccess &Access :
         llvm::reverse(Register.accessesOf(Block))) {
      if (Access.What == RegisterAccess::Kind::Read) {
        Later |= Access.Views;
        continue;
      }
      if (Access.What == RegisterAccess::Kind::Argument ||
          Access.What == RegisterAccess::Kind::Result)
        continue;
      // A write that defines the whole register reads the rest of it.
      if (Access.Partial) {
        PartlyWrittenRegister::Write &Write = Register.Writes[*Access.Partial];
        if ((Later >> Write.View) & 1) {
          Write.ReadWider = true;
          Later = std::numeric_limits<ViewSet>::max();
        }
      }
      Later = (Later & ~Access.Views) | InHandlers;
    }
    if ((Later & ~Wanted[Block]) == 0)
      continue;
    Wanted[Block] |= Later;
    llvm::append_range(Pending, Ways.Preds[Block]);
    llvm::append_range(Pending, Ways.Guarded[Block]);
  }
}

llvm::ArrayRef<uint64_t> LowToMedConverter::i386LinuxRegparmRegisters() const {
  if (TargetArch == Arch::X86 && LinuxCalls && SourceReturnProjectionEnabled)
    if (const auto *CC = callArgumentConvention(TargetArch, TargetFormat))
      return CC->AlternateRegisterOrder;
  return {};
}

// Phase B2x. A partial write whose bytes a wider read may take, in another
// block, in the next round of a loop or without an operand, also writes the
// whole register: the register with its bytes spliced in.
std::map<int, MedVar>
LowToMedConverter::mergePartialWritesCrossBlockX86(MedFunc &Func) {
  std::map<int, MedVar> SplicedViews;
  const TargetRegInfo &TRI = getTargetRegInfo(TargetArch);
  if (!TRI.NarrowWritesKeepWideBytes)
    return SplicedViews;
  PartlyWrittenRegisters Registers = partlyWrittenRegisters(Func, TRI);
  if (Registers.empty())
    return SplicedViews;
  UnnamedReads Unnamed;
  // An ordinary i386 call uses the stack unless its registers are
  // described. A kernel call can acquire its operands after SSA. Use
  // its regparm order, not the two-register fastcall order.
  const auto Regparm = i386LinuxRegparmRegisters();
  if (!Regparm.empty())
    Unnamed.Arguments = Regparm;
  else if (const auto *CC = callArgumentConvention(TargetArch, TargetFormat);
           !CC || !CC->RegparmOnlyForInternalCalls)
    Unnamed.Arguments = TRI.integerArgumentLayout(TargetFormat).Registers;
  if (const uint64_t Second = secondIntegerResultRegister(TRI))
    Unnamed.SecondResult = Second;
  // A caller passes each argument register up to the last one the function
  // is known to read.
  llvm::ArrayRef<uint64_t> Parameters;
  if (CallEntryReadGPRs)
    if (const auto Reads = CallEntryReadGPRs->find(Func.Entry);
        Reads != CallEntryReadGPRs->end()) {
      Parameters = Unnamed.Arguments;
      while (!Parameters.empty() && !Reads->second[Parameters.back() / 8])
        Parameters = Parameters.drop_back();
    }
  findAccesses(Func, Registers, Unnamed, TRI, TargetFormat);
  const BlockWays Ways(Func);

  struct Splice {
    size_t Op;
    /// The whole register, and where in it the operation writes.
    MedVar Whole;
    uint16_t Offset;
  };
  std::map<size_t, std::vector<Splice>> SplicesOf;
  for (auto &[Offset, Register] : Registers) {
    const auto Has = [&](auto Holds) {
      return llvm::any_of(Register.Accesses, Holds);
    };
    if (Register.Views.size() > std::numeric_limits<ViewSet>::digits) {
      // Without a bit for every view, take it that each is read wider.
      for (PartlyWrittenRegister::Write &Write : Register.Writes)
        Write.ReadWider = true;
    } else {
      settleReads(Func, Ways, Register, llvm::is_contained(Parameters, Offset),
                  TRI.isGeneralReg(Offset), !Regparm.empty());
      if (Has([](const RegisterAccess &Access) {
            return Access.What == RegisterAccess::Kind::Read && Access.Views;
          }))
        findWiderReads(Ways, Register);
    }
    const MedVar Whole = ndVarToMedVar(NdVar::reg(Offset, Register.Size));
    for (const PartlyWrittenRegister::Write &Write : Register.Writes)
      if (Write.ReadWider)
        SplicesOf[Write.Block].push_back(
            {Write.Op, Whole,
             static_cast<uint16_t>(Register.Views[Write.View].Offset)});
  }

  for (auto &[Block, Splices] : SplicesOf) {
    std::ranges::sort(Splices, {}, &Splice::Op);
    std::vector<MedOp> &Ops = Func.Blocks[Block].Ops;
    std::vector<MedOp> Spliced;
    Spliced.reserve(Ops.size() + 4 * Splices.size());
    // The whole registers the block has spliced, and the views it has written.
    std::vector<MedVar> Wholes;
    std::set<int> Written;
    auto Next = Splices.begin();
    for (size_t I = 0; I < Ops.size(); ++I) {
      MedOp &Op = Ops[I];
      // SSA takes the splice to end every view the block has not written, so
      // a later read of one takes its bytes from the whole register.
      for (unsigned J = 0; J < Op.NumInputs && !Wholes.empty(); ++J) {
        MedVar &Read = Op.Inputs[J];
        if (Read.Kind != MedVar::Reg || Written.contains(Read.Id))
          continue;
        const auto Whole = std::ranges::find_if(Wholes, [&](const MedVar &W) {
          return Read.Size < W.Size && RegisterBytes{W.RegOff, W.Size}.contains(
                                           {Read.RegOff, Read.Size});
        });
        if (Whole == Wholes.end())
          continue;
        const uint64_t First = Read.RegOff - Whole->RegOff;
        if (Op.Opcode == NdOp::SUBBYTES && J == 0 && Op.NumInputs == 2 &&
            Op.Inputs[1].isConst()) {
          Read = *Whole;
          Op.Inputs[1].ConstVal += First;
          continue;
        }
        MedOp View;
        View.Opcode = NdOp::SUBBYTES;
        View.Addr = Op.Addr;
        View.Output = Read;
        View.addInput(*Whole);
        View.addInput(MedVar::makeConst(First, 4));
        Spliced.push_back(std::move(View));
        Written.insert(Read.Id);
      }
      std::erase_if(Wholes, [&](const MedVar &Whole) {
        return callClobbersRegister(Op, Whole.RegOff, Whole.Size, TRI,
                                    TargetFormat);
      });
      const MedVar Output = Op.Output;
      const va_t Addr = Op.Addr;
      Spliced.push_back(std::move(Op));
      if (Output.Kind == MedVar::Reg)
        Written.insert(Output.Id);
      if (Next == Splices.end() || Next->Op != I)
        continue;
      MedOp Define;
      Define.Opcode = NdOp::COPY;
      Define.Addr = Addr;
      Define.Output = Next->Whole;
      Define.addInput(spliceX86Subregister(Next->Whole, Output, Next->Offset,
                                           Addr, Spliced));
      SplicedViews.emplace(Define.Inputs[0].Id, Output);
      Spliced.push_back(std::move(Define));
      if (std::ranges::none_of(Wholes, [&](const MedVar &Whole) {
            return Whole.Id == Next->Whole.Id;
          }))
        Wholes.push_back(Next->Whole);
      ++Next;
    }
    Ops = std::move(Spliced);
  }
  return SplicedViews;
}

} // namespace neverd

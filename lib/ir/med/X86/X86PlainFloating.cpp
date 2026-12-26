//===- X86PlainFloating.cpp - Scalar SSE as C's operations ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/X86/X86PlainFloating.h"

#include "neverd/ir/NdOps.h"
#include "neverd/ir/X86/X86FloatingEnvironment.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/SymbolDecoration.h"

#include "llvm/ADT/STLExtras.h"

#include <cstdint>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

namespace {

/// A value's identity: its kind, number and SSA version.
using ValueKey = std::tuple<int, int, int>;

std::optional<ValueKey> keyOf(const MedVar &V) {
  if (V.Kind != MedVar::Temp && V.Kind != MedVar::Reg)
    return std::nullopt;
  return ValueKey{int(V.Kind), V.Id, V.SSAVer};
}

std::optional<Intrinsic> intrinsicOf(const MedOp &Op) {
  if (Op.Opcode != NdOp::INTRINSIC || !Op.NumInputs || !Op.Inputs[0].isConst())
    return std::nullopt;
  return static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
}

std::optional<uint64_t> constantOf(const MedVar &V) {
  if (!V.isConst())
    return std::nullopt;
  return V.ConstVal;
}

struct Site {
  unsigned Block = 0;
  unsigned Index = 0;
  bool operator<(const Site &O) const {
    return std::tie(Block, Index) < std::tie(O.Block, O.Index);
  }
};

/// Where each value of a function is defined and read.
class ValueSites {
public:
  explicit ValueSites(const MedFunc &Func) : Func(Func) {
    for (unsigned B = 0; B < Func.Blocks.size(); ++B) {
      const MedBlock &Block = Func.Blocks[B];
      for (const PhiNode &Phi : Block.Phis)
        for (const auto &[Pred, Arg] : Phi.Args)
          if (const auto Key = keyOf(Arg))
            ReadByPhis.insert(*Key);
      for (unsigned I = 0; I < Block.Ops.size(); ++I) {
        const MedOp &Op = Block.Ops[I];
        if (const auto Key = keyOf(Op.Output))
          Definitions.emplace(*Key, Site{B, I});
        for (uint8_t K = 0; K < Op.NumInputs; ++K)
          if (const auto Key = keyOf(Op.Inputs[K]))
            Readers[*Key].push_back(Site{B, I});
      }
    }
  }

  const MedOp &at(Site S) const { return Func.Blocks[S.Block].Ops[S.Index]; }

  /// The operation defining \p V, or null.
  std::optional<Site> definition(const MedVar &V) const {
    const auto Key = keyOf(V);
    if (!Key)
      return std::nullopt;
    const auto It = Definitions.find(*Key);
    return It == Definitions.end() ? std::nullopt
                                   : std::optional<Site>(It->second);
  }

  /// The operations reading \p V, once per input that reads it; nullopt
  /// where a PHI reads it too, or it is no value.
  std::optional<std::vector<Site>> readers(const MedVar &V) const {
    const auto Key = keyOf(V);
    if (!Key || ReadByPhis.count(*Key))
      return std::nullopt;
    const auto It = Readers.find(*Key);
    return It == Readers.end() ? std::vector<Site>() : It->second;
  }

private:
  const MedFunc &Func;
  std::map<ValueKey, Site> Definitions;
  std::map<ValueKey, std::vector<Site>> Readers;
  std::set<ValueKey> ReadByPhis;
};

/// Whether \p Func reads or sets SSE's environment itself: by one of its
/// instructions (x86FloatingEnvironmentUse), or by calling a routine of the
/// environment, directly or through the slot of its import.
bool touchesSSEEnvironment(const MedFunc &Func, const ValueSites &Sites,
                           Arch Architecture, BinaryFormat Format,
                           const BinaryImage *Image) {
  struct Instruction {
    bool Numerical = false;
    bool X87Rounding = false;
  };
  std::map<va_t, Instruction> Instructions;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (const auto Id = intrinsicOf(Op)) {
        Instruction &I = Instructions[Op.Addr];
        I.Numerical |= isX86FPNumericalStateIntrinsic(*Id);
        I.X87Rounding |= x87RoundsByControlWord(*Id);
      }
  const auto RoutineAt = [&](uint64_t Address) {
    if (!Image)
      return false;
    if (const Import *Imported = Image->findImportAt(Address))
      return isFloatingEnvironmentRoutine(
          cNameOfStatedName(Imported->Name, Format, Architecture));
    if (const Symbol *Named = Image->findSymbolAt(Address))
      return isFloatingEnvironmentRoutine(
          cNameOfSymbol(Named->Name, Format, Architecture));
    return false;
  };
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops) {
      if (const auto Id = intrinsicOf(Op)) {
        const Instruction &I = Instructions[Op.Addr];
        if (x86FloatingEnvironmentUse(*Id, I.Numerical, I.X87Rounding) &
            X86SSEEnvironment)
          return true;
        continue;
      }
      if (!Op.NumInputs)
        continue;
      const MedVar &Target = Op.Inputs[0];
      if (Op.Opcode == NdOp::CALL && Target.isConst() &&
          RoutineAt(Target.ConstVal))
        return true;
      if (Op.Opcode == NdOp::INDIR_CALL)
        if (const auto Def = Sites.definition(Target)) {
          const MedOp &Load = Sites.at(*Def);
          if (Load.Opcode == NdOp::LOAD && Load.NumInputs &&
              Load.Inputs[0].isConst() && RoutineAt(Load.Inputs[0].ConstVal))
            return true;
        }
    }
  return false;
}

/// One instruction to rewrite.
struct Rewrite {
  Site Intrinsic;
  X86PlainFloating Reading;
  /// The bytes of the number below the MXCSR the intrinsic gives back.
  unsigned NumberBytes = 0;
  /// The MXCSR read, the MXCSR the intrinsic leaves, and its write.
  std::vector<Site> Erased;
  /// The reads of the number, which take the operation's value.
  std::vector<Site> Numbers;
  /// For a comparison: the reads of one flag of the number, and its bit.
  std::vector<std::pair<Site, unsigned>> Flags;
  /// For a comparison: nothing reads the number but those flags.
  bool FlagsOnly = false;
};

/// Where a read of a comparison's flags is on its way to one flag: a shift
/// right by a constant, then the low bytes, then a mask of the one bit, the
/// first two of which a read may leave out.
enum class FlagStage { Shift, Bytes, Mask };

/// Collects the reads of one flag of a comparison's flags \p V, of which
/// \p Shift bits have been taken off at \p Stage. Whether every read of \p V
/// is one of them.
bool collectFlagReads(const ValueSites &Sites, const MedVar &V, unsigned Shift,
                      FlagStage Stage,
                      std::vector<std::pair<Site, unsigned>> &Flags) {
  const auto Readers = Sites.readers(V);
  if (!Readers)
    return false;
  bool Every = true;
  for (const Site &S : *Readers) {
    const MedOp &Op = Sites.at(S);
    const std::optional<uint64_t> Constant =
        Op.NumInputs == 2 && Op.Inputs[0] == V ? constantOf(Op.Inputs[1])
                                               : std::nullopt;
    if (Constant && Op.Opcode == NdOp::INT_RIGHT && Stage == FlagStage::Shift &&
        *Constant < 8)
      Every &= collectFlagReads(Sites, Op.Output, unsigned(*Constant),
                                FlagStage::Bytes, Flags);
    else if (Constant && Op.Opcode == NdOp::SUBBYTES && *Constant == 0 &&
             Stage != FlagStage::Mask)
      Every &=
          collectFlagReads(Sites, Op.Output, Shift, FlagStage::Mask, Flags);
    else if (Constant && Op.Opcode == NdOp::INT_AND && *Constant == 1)
      Flags.emplace_back(S, Shift);
    else
      Every = false;
  }
  return Every;
}

/// How the instruction of the numerical-state intrinsic at \p S reads as
/// C's operation, where only that instruction reads its MXCSR and the MXCSR
/// it leaves, and its number is read whole.
std::optional<Rewrite> planOf(const ValueSites &Sites, Site S) {
  const MedOp &Op = Sites.at(S);
  const auto Id = intrinsicOf(Op);
  if (!Id || Op.MemoryOrdering != NdMemoryOrdering::None ||
      !Op.IntrinsicOutputs.empty())
    return std::nullopt;
  const auto Reading =
      x86PlainFloating(*Id, Op.NumInputs, Op.Output.Size, [&](unsigned I) {
        return I < Op.NumInputs ? constantOf(Op.Inputs[I]) : std::nullopt;
      });
  // A packed instruction and a fused one stay the compiler's function for
  // them.
  if (!Reading || Reading->Lanes != 1 || Reading->ZeroBytes ||
      Reading->Operation == X86PlainOperation::FusedMultiplyAdd ||
      Op.Output.Size <= 4)
    return std::nullopt;
  Rewrite Plan;
  Plan.Intrinsic = S;
  Plan.Reading = *Reading;
  Plan.NumberBytes = Op.Output.Size - 4u;
  // The operands' widths.
  const unsigned Bytes =
      Reading->Address ? Reading->MemoryBytes : Op.Inputs[Reading->Right].Size;
  if ((Bytes != 4 && Bytes != 8) ||
      (Reading->OperandBytes && Bytes != Reading->OperandBytes) ||
      (Reading->Left && Op.Inputs[Reading->Left].Size != Bytes) ||
      Plan.NumberBytes != (Reading->ResultBytes ? Reading->ResultBytes : Bytes))
    return std::nullopt;
  // The MXCSR it reads: its instruction's own read, which nothing else reads.
  const MedVar &State = Op.Inputs[Reading->State];
  const auto StateDef = Sites.definition(State);
  const auto StateReaders = Sites.readers(State);
  if (!StateDef || !StateReaders || StateReaders->size() != 1)
    return std::nullopt;
  const MedOp &Read = Sites.at(*StateDef);
  if (intrinsicOf(Read) != Intrinsic::X86ReadMXCSR || Read.NumInputs != 1 ||
      Read.Addr != Op.Addr)
    return std::nullopt;
  Plan.Erased.push_back(*StateDef);
  // Its result: the number, read whole, and the MXCSR above it, which only
  // its instruction's write reads.
  const auto Readers = Sites.readers(Op.Output);
  if (!Readers)
    return std::nullopt;
  Plan.FlagsOnly = Reading->Operation == X86PlainOperation::Compare;
  for (const Site &R : *Readers) {
    const MedOp &Use = Sites.at(R);
    const std::optional<uint64_t> Offset =
        Use.NumInputs == 2 ? constantOf(Use.Inputs[1]) : std::nullopt;
    if (Use.Opcode != NdOp::SUBBYTES || !Offset ||
        !(Use.Inputs[0] == Op.Output))
      return std::nullopt;
    if (*Offset == 0 && Use.Output.Size == Plan.NumberBytes) {
      Plan.Numbers.push_back(R);
      if (Reading->Operation == X86PlainOperation::Compare)
        Plan.FlagsOnly &= collectFlagReads(Sites, Use.Output, 0,
                                           FlagStage::Shift, Plan.Flags);
      continue;
    }
    if (*Offset != Plan.NumberBytes || Use.Output.Size != 4)
      return std::nullopt;
    const auto Writes = Sites.readers(Use.Output);
    if (!Writes)
      return std::nullopt;
    for (const Site &W : *Writes) {
      const MedOp &Write = Sites.at(W);
      if (intrinsicOf(Write) != Intrinsic::X86WriteMXCSR ||
          Write.NumInputs != 2 || !(Write.Inputs[1] == Use.Output) ||
          Write.Addr != Op.Addr)
        return std::nullopt;
      Plan.Erased.push_back(W);
    }
    Plan.Erased.push_back(R);
  }
  return Plan;
}

} // namespace

bool readX86FloatingAsC(MedFunc &Func, Arch Architecture, BinaryFormat Format,
                        const BinaryImage *Image,
                        const std::function<int()> &NewTemp) {
  if (Architecture != Arch::X86 && Architecture != Arch::X64)
    return false;
  // Most functions have no floating instruction: index nothing for them.
  if (llvm::none_of(Func.Blocks, [](const MedBlock &Block) {
        return llvm::any_of(Block.Ops, [](const MedOp &Op) {
          const auto Id = intrinsicOf(Op);
          return Id && isX86FPNumericalStateIntrinsic(*Id);
        });
      }))
    return false;
  std::vector<Rewrite> Plans;
  {
    const ValueSites Sites(Func);
    for (unsigned B = 0; B < Func.Blocks.size(); ++B)
      for (unsigned I = 0; I < Func.Blocks[B].Ops.size(); ++I)
        if (const auto Id = intrinsicOf(Func.Blocks[B].Ops[I]);
            Id && isX86FPNumericalStateIntrinsic(*Id))
          if (auto Plan = planOf(Sites, Site{B, I}))
            Plans.push_back(std::move(*Plan));
    if (Plans.empty() ||
        touchesSSEEnvironment(Func, Sites, Architecture, Format, Image))
      return false;
  }

  // The operations each intrinsic becomes, and the operations that go.
  std::map<Site, std::vector<MedOp>> Replacements;
  std::set<Site> Erased;
  for (const Rewrite &Plan : Plans) {
    const MedOp &Op =
        Func.Blocks[Plan.Intrinsic.Block].Ops[Plan.Intrinsic.Index];
    const X86PlainFloating &Reading = Plan.Reading;
    std::vector<MedOp> &New = Replacements[Plan.Intrinsic];
    const auto Temporary = [&](uint16_t Size) {
      MedVar Temp;
      Temp.Kind = MedVar::Temp;
      Temp.TheArch = Op.Output.TheArch;
      Temp.Id = NewTemp();
      Temp.SSAVer = 1;
      Temp.Size = Size;
      return Temp;
    };
    const auto Emit = [&](NdOp Opcode, unsigned Size,
                          std::initializer_list<MedVar> Inputs) {
      MedOp Made;
      Made.Opcode = Opcode;
      Made.Addr = Op.Addr;
      Made.Output = Temporary(static_cast<uint16_t>(Size));
      for (const MedVar &Input : Inputs)
        Made.addInput(Input);
      New.push_back(std::move(Made));
      return New.back().Output;
    };
    const MedVar Left =
        Reading.Left ? Op.Inputs[Reading.Left] : MedVar::makeConst(0, 1);
    MedVar Right;
    if (Reading.Address) {
      MedOp Load;
      Load.Opcode = NdOp::LOAD;
      Load.Addr = Op.Addr;
      Load.MemoryAddressSpace = Op.MemoryAddressSpace;
      Load.Output = Temporary(static_cast<uint16_t>(Reading.MemoryBytes));
      Load.addInput(Op.Inputs[Reading.Address]);
      New.push_back(std::move(Load));
      Right = New.back().Output;
    } else {
      Right = Op.Inputs[Reading.Right];
    }
    const unsigned Bytes = Right.Size;
    const unsigned Number = Plan.NumberBytes;
    MedVar Value;
    std::optional<MedVar> Carry, Parity, Zero;
    switch (Reading.Operation) {
    case X86PlainOperation::Add:
      Value = Emit(NdOp::FLOAT_ADD, Bytes, {Left, Right});
      break;
    case X86PlainOperation::Subtract:
      Value = Emit(NdOp::FLOAT_SUB, Bytes, {Left, Right});
      break;
    case X86PlainOperation::Multiply:
      Value = Emit(NdOp::FLOAT_MULT, Bytes, {Left, Right});
      break;
    case X86PlainOperation::Divide:
      Value = Emit(NdOp::FLOAT_DIV, Bytes, {Left, Right});
      break;
    case X86PlainOperation::SquareRoot:
      Value = Emit(NdOp::FLOAT_SQRT, Bytes, {Right});
      break;
    case X86PlainOperation::Minimum:
    case X86PlainOperation::Maximum: {
      // x86's choice of the left operand, else the right one.
      const bool Min = Reading.Operation == X86PlainOperation::Minimum;
      const MedVar Takes =
          Emit(NdOp::FLOAT_LESS, 1, {Min ? Left : Right, Min ? Right : Left});
      Value = Emit(NdOp::SELECT, Bytes, {Takes, Left, Right});
      break;
    }
    case X86PlainOperation::ConvertInteger:
      Value = Emit(NdOp::FLOAT_INT2FLOAT, Number, {Right});
      break;
    case X86PlainOperation::ConvertFloat:
      Value = Emit(NdOp::FLOAT_FLOAT2FLOAT, Number, {Right});
      break;
    case X86PlainOperation::Truncate:
      Value = Emit(NdOp::FLOAT_FLOAT2INT, Number, {Right});
      break;
    case X86PlainOperation::RoundEven:
      Value = Emit(NdOp::FLOAT_ROUNDEVEN, Bytes, {Right});
      break;
    case X86PlainOperation::Floor:
      Value = Emit(NdOp::FLOAT_FLOOR, Bytes, {Right});
      break;
    case X86PlainOperation::Ceil:
      Value = Emit(NdOp::FLOAT_CEIL, Bytes, {Right});
      break;
    case X86PlainOperation::FusedMultiplyAdd:
      break;
    case X86PlainOperation::CompareMask: {
      // The element's bits all set where the predicate's comparison holds.
      using Test = X86ComparePredicate::Test;
      const X86ComparePredicate Form = x86ComparePredicate(Reading.Predicate);
      const MedVar &A = Form.Swapped ? Right : Left;
      const MedVar &B = Form.Swapped ? Left : Right;
      const uint64_t Ones =
          Number >= 8 ? ~UINT64_C(0) : (UINT64_C(1) << (Number * 8)) - 1;
      if (Form.Holds == Test::False || Form.Holds == Test::True) {
        Value = MedVar::makeConst(
            (Form.Holds == Test::True) != Form.Negated ? Ones : 0,
            uint16_t(Number));
        break;
      }
      MedVar Truth;
      switch (Form.Holds) {
      case Test::Less:
        Truth = Emit(NdOp::FLOAT_LESS, 1, {A, B});
        break;
      case Test::LessEqual:
        Truth = Emit(NdOp::FLOAT_LESSEQUAL, 1, {A, B});
        break;
      case Test::Equal:
        Truth = Emit(NdOp::FLOAT_EQUAL, 1, {A, B});
        break;
      case Test::NotEqual:
        Truth = Emit(NdOp::FLOAT_NOTEQUAL, 1, {A, B});
        break;
      case Test::Unordered:
        Truth = Emit(
            NdOp::BOOL_OR, 1,
            {Emit(NdOp::FLOAT_ISNAN, 1, {A}), Emit(NdOp::FLOAT_ISNAN, 1, {B})});
        break;
      default:
        Truth = Emit(NdOp::BOOL_OR, 1,
                     {Emit(NdOp::FLOAT_LESS, 1, {A, B}),
                      Emit(NdOp::FLOAT_LESS, 1, {B, A})});
        break;
      }
      if (Form.Negated)
        Truth = Emit(NdOp::BOOL_NOT, 1, {Truth});
      Value = Emit(NdOp::SELECT, Number,
                   {Truth, MedVar::makeConst(Ones, uint16_t(Number)),
                    MedVar::makeConst(0, uint16_t(Number))});
      break;
    }
    case X86PlainOperation::Compare: {
      // CF where left is less or the two are unordered, ZF where they are
      // equal or unordered, PF where they are unordered: those read, and all
      // three where the flags are read whole.
      const auto Reads = [&](unsigned Shift) {
        return !Plan.FlagsOnly ||
               llvm::any_of(Plan.Flags, [&](const auto &Flag) {
                 return Flag.second == Shift;
               });
      };
      if (Reads(0))
        Carry = Emit(NdOp::BOOL_NOT, 1,
                     {Emit(NdOp::FLOAT_LESSEQUAL, 1, {Right, Left})});
      if (Reads(6))
        Zero = Emit(NdOp::BOOL_NOT, 1,
                    {Emit(NdOp::BOOL_OR, 1,
                          {Emit(NdOp::FLOAT_LESS, 1, {Left, Right}),
                           Emit(NdOp::FLOAT_LESS, 1, {Right, Left})})});
      if (Reads(2))
        Parity = Emit(NdOp::BOOL_OR, 1,
                      {Emit(NdOp::FLOAT_ISNAN, 1, {Left}),
                       Emit(NdOp::FLOAT_ISNAN, 1, {Right})});
      // Only those flags are read: the number itself is no one's value.
      if (Plan.FlagsOnly) {
        Value = MedVar::makeConst(2, uint16_t(Number));
        break;
      }
      // LAHF's byte: the flags, and bit 1 set.
      const auto Bit = [&](const MedVar &Truth, unsigned Shift) {
        const MedVar Wide = Emit(NdOp::INT_ZEXT, Number, {Truth});
        return Shift ? Emit(NdOp::INT_LEFT, Number,
                            {Wide, MedVar::makeConst(Shift, uint16_t(Number))})
                     : Wide;
      };
      MedVar Flags =
          Emit(NdOp::INT_OR, Number,
               {MedVar::makeConst(2, uint16_t(Number)), Bit(*Carry, 0)});
      Flags = Emit(NdOp::INT_OR, Number, {Flags, Bit(*Parity, 2)});
      Value = Emit(NdOp::INT_OR, Number, {Flags, Bit(*Zero, 6)});
      break;
    }
    }
    // The reads of the number take its value; a read of one of the
    // comparison's flags takes that flag.
    const auto Copy = [](MedOp &Into, const MedVar &From) {
      if (Into.Output.Size == From.Size || From.isConst()) {
        Into.Opcode = NdOp::COPY;
      } else {
        Into.Opcode = NdOp::INT_ZEXT;
      }
      Into.Inputs = MedOp::InputStorage(MedOp::InlineInputs);
      Into.NumInputs = 0;
      Into.addInput(From.isConst()
                        ? MedVar::makeConst(From.ConstVal, Into.Output.Size)
                        : From);
    };
    for (const Site &S : Plan.Numbers)
      Copy(Func.Blocks[S.Block].Ops[S.Index], Value);
    for (const auto &[S, Shift] : Plan.Flags) {
      MedOp &Read = Func.Blocks[S.Block].Ops[S.Index];
      switch (Shift) {
      case 0:
        Copy(Read, *Carry);
        break;
      case 2:
        Copy(Read, *Parity);
        break;
      case 6:
        Copy(Read, *Zero);
        break;
      default:
        Copy(Read, MedVar::makeConst(Shift == 1 ? 1 : 0, 1));
        break;
      }
    }
    Erased.insert(Plan.Erased.begin(), Plan.Erased.end());
  }

  for (unsigned B = 0; B < Func.Blocks.size(); ++B) {
    std::vector<MedOp> &Old = Func.Blocks[B].Ops;
    std::vector<MedOp> Ops;
    Ops.reserve(Old.size());
    for (unsigned I = 0; I < Old.size(); ++I) {
      const Site S{B, I};
      if (const auto It = Replacements.find(S); It != Replacements.end()) {
        for (MedOp &Made : It->second)
          Ops.push_back(std::move(Made));
        continue;
      }
      if (!Erased.count(S))
        Ops.push_back(std::move(Old[I]));
    }
    Old = std::move(Ops);
  }
  return true;
}

} // namespace neverd

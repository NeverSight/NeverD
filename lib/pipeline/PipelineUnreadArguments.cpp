//===- PipelineUnreadArguments.cpp - Arguments a callee never reads -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A declaration gives a call every argument its callee's type lists.  A
/// compiler that sees the callee's body leaves out the setup of one the body
/// never reads: its register holds what an earlier call left there, or what
/// the caller was entered with where no parameter of its own arrives, and its
/// stack slot whatever the frame held.  No run observes that value, so the
/// call passes zero.
///
//===----------------------------------------------------------------------===//

#include "PipelineReturnModelingDetail.h"

#include "neverd/ir/FloatingCallArguments.h"
#include "neverd/ir/IntegerCallArguments.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/med/AArch64/AArch64LinuxFormat.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/pipeline/Pipeline.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <vector>

namespace neverd {
namespace {

/// Where a declaration passes one argument.
struct DeclaredArgument {
  SourceABICarrierKind Kind = SourceABICarrierKind::None;
  uint64_t Register = 0;
  /// From the stack pointer the callee is entered with.
  int64_t StackOffset = 0;
  uint16_t Bytes = 0;
};

/// Where argument \p I of \p Call, bound to a declaration, passes.
DeclaredArgument declaredArgument(const MedOp &Call, unsigned I,
                                  const TargetRegInfo &TRI) {
  if (Call.SourceCallHint) {
    // A native source call already carries SSA operands. Replace an
    // undetermined register there, before the call ABI pass copies them
    // into the call summary. Only use an unambiguous scalar carrier.
    const auto &Location =
        Call.SourceCallHint->Signature.Parameters[I].Location;
    if (Location.Kind != SourceABICarrierKind::IntegerRegister ||
        Location.ValueBytes != TRI.PointerSize)
      return {};
    return {Location.Kind, Location.RegisterOffset, 0, Location.ValueBytes};
  }
  const auto Place = [&](const auto &Parameter) {
    // Every byte of a general register counts, whatever the argument's size.
    const bool Whole = Parameter.Kind == SourceABICarrierKind::IntegerRegister;
    return DeclaredArgument{
        Parameter.Kind, Parameter.Register, Parameter.StackOffset,
        Whole ? static_cast<uint16_t>(TRI.PointerSize) : Parameter.Bytes};
  };
  if (Call.IntegerCallSignature) {
    const auto &Parameters = Call.IntegerCallSignature->Parameters;
    return I < Parameters.size() ? Place(Parameters[I]) : DeclaredArgument{};
  }
  const FloatingCallArguments &Signature = *Call.ScalarCallSignature;
  if (I < Signature.Scalars.size())
    return Place(Signature.Scalars[I]);
  if (Signature.Scalars.empty() && I < Signature.ParameterBytes.size() &&
      I < TRI.FPParamRegs.size())
    return {SourceABICarrierKind::FloatingRegister, TRI.FPParamRegs[I], 0,
            Signature.ParameterBytes[I]};
  return {};
}

/// What no code reads of the inputs of one callee.
struct UnreadInputs {
  GPRFamilyMask Registers = 0;
  StackWordMask StackWords = 0;

  bool cover(const DeclaredArgument &Argument, const TargetRegInfo &TRI,
             const IntegerArgumentLayout &Layout) const {
    switch (Argument.Kind) {
    case SourceABICarrierKind::IntegerRegister:
    case SourceABICarrierKind::FloatingRegister: {
      const auto Family = registerFamilyOf(TRI.TheArch, Argument.Register);
      return Family && provesUnread(Registers, Family->first, Argument.Bytes);
    }
    case SourceABICarrierKind::Stack: {
      const StackWordMask Words =
          stackArgumentWords(Layout, Argument.StackOffset,
                             Argument.StackOffset + Argument.Bytes - 1);
      return Words && !(Words & ~StackWords);
    }
    default:
      return false;
    }
  }
};

using ValueKey = std::tuple<int, int, int>;

ValueKey keyOf(const MedVar &V) { return {V.Kind, V.Id, V.SSAVer}; }

/// The values of one function that nothing computed for a register, and the
/// values they reach unchanged.
class UnsetValues {
public:
  UnsetValues(const MedFunc &Func, const BinaryImage &Image,
              const PipelineResult &Result)
      : Func(Func), Image(Image), Result(Result) {
    for (const MedBlock &Block : Func.Blocks) {
      for (const PhiNode &Phi : Block.Phis)
        Phis.try_emplace(keyOf(Phi.Output), &Phi);
      for (const MedOp &Op : Block.Ops)
        if (Op.Output.Size && !Op.Output.isConst())
          Defs.try_emplace(keyOf(Op.Output), &Op);
    }
  }

  /// Whether some way to \p Value, passed as \p Argument, brings in none that
  /// the function computed or was given.
  bool reach(const MedVar &Value, const DeclaredArgument &Argument) {
    std::set<ValueKey> Unset;
    if (Argument.Kind != SourceABICarrierKind::Stack)
      for (const MedVar &V :
           unknownValuesOf(Func, Argument.Register, Argument.Bytes))
        Unset.insert(keyOf(V));
    std::set<ValueKey> Seen;
    std::vector<const MedVar *> Work{&Value};
    while (!Work.empty()) {
      const MedVar &V = *Work.back();
      Work.pop_back();
      if (V.isConst() || !Seen.insert(keyOf(V)).second)
        continue;
      if (V.Kind == MedVar::Unspecified || Unset.count(keyOf(V)))
        return true;
      if (const auto Phi = Phis.find(keyOf(V)); Phi != Phis.end()) {
        // An exceptional entry names no value of its own.
        if (!Phi->second->ExceptionalEntry)
          for (const auto &Arg : Phi->second->Args)
            Work.push_back(&Arg.second);
      } else if (const auto Def = Defs.find(keyOf(V)); Def != Defs.end()) {
        const MedOp &Op = *Def->second;
        if (voidCall(Op))
          return true;
        if ((Op.Opcode == NdOp::COPY && Op.NumInputs == 1) ||
            (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
             Op.Inputs[1].isConst() && !Op.Inputs[1].ConstVal))
          Work.push_back(&Op.Inputs[0]);
      }
    }
    return false;
  }

private:
  // Only consulted for a slot already proved unread by the destination
  // body. A void call clobbers x0 without computing an argument. Variadic
  // loggers get their source type later, during format-tail recovery.
  bool voidCall(const MedOp &Op) const {
    if (!Image.AArch64LinuxKernel || Op.Opcode != NdOp::CALL ||
        Op.DoesNotReturn || !Op.NumInputs || !Op.Inputs[0].isConst())
      return false;
    if (Op.SourceCallHint)
      return Op.SourceCallHint->Signature.ReturnType->Kind == NdTypeKind::Void;
    const auto Target = Op.Inputs[0].ConstVal;
    if (Op.IntegerCallSignature || Op.ScalarCallSignature ||
        Result.CallPrototypeArguments.count(Target) ||
        Image.functionHasBytePatch(Target))
      return false;
    const auto &ABIs = Image.AArch64LinuxKernel->RoutineABIs;
    const auto It = ABIs.find(Target);
    return It != ABIs.end() && aarch64LinuxFormatPrefix(It->second) &&
           It->second != AArch64LinuxRoutineABI::Printk &&
           It->second != AArch64LinuxRoutineABI::Panic;
  }

  const MedFunc &Func;
  const BinaryImage &Image;
  const PipelineResult &Result;
  std::map<ValueKey, const PhiNode *> Phis;
  std::map<ValueKey, const MedOp *> Defs;
};

} // namespace

void passUnreadArguments(const BinaryImage &Img, PipelineResult &Result) {
  const auto &Registers = Result.CallUnreadGPRs.get();
  const auto &StackWords = Result.CallUnreadStackWords.get();
  if (Registers.empty() && StackWords.empty())
    return;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  const IntegerArgumentLayout Layout =
      TRI.integerArgumentLayout(Img.abiFormat());
  const auto UnreadOf = [&](va_t Callee) {
    UnreadInputs Unread;
    if (const auto Proof = Registers.find(Callee); Proof != Registers.end())
      Unread.Registers = Proof->second;
    if (const auto Proof = StackWords.find(Callee); Proof != StackWords.end())
      Unread.StackWords = Proof->second;
    return Unread;
  };
  for (MedFunc &Func : Result.MedFuncs) {
    std::optional<UnsetValues> Values;
    for (MedBlock &Block : Func.Blocks)
      for (MedOp &Op : Block.Ops) {
        if (Op.Opcode != NdOp::CALL || Op.NumInputs < 2 ||
            !Op.Inputs[0].isConst())
          continue;
        if (const auto &Hint = Op.SourceCallHint) {
          if (!Img.AArch64LinuxKernel ||
              Hint->CallKind != SourceCallTypeHint::Kind::Native ||
              Hint->TargetAddress != Op.Inputs[0].ConstVal ||
              !Hint->Signature.HasExplicitABI ||
              Hint->Signature.Parameters.size() + 1 != Op.NumInputs)
            continue;
        } else if (!Op.IntegerCallSignature && !Op.ScalarCallSignature)
          continue;
        const UnreadInputs Unread = UnreadOf(Op.Inputs[0].ConstVal);
        if (!Unread.Registers && !Unread.StackWords)
          continue;
        for (unsigned I = 1; I < Op.NumInputs; ++I) {
          const DeclaredArgument Passed = declaredArgument(Op, I - 1, TRI);
          if (!Unread.cover(Passed, TRI, Layout))
            continue;
          if (!Values)
            Values.emplace(Func, Img, Result);
          if (Values->reach(Op.Inputs[I], Passed))
            Op.Inputs[I] = MedVar::makeConst(0, Op.Inputs[I].Size,
                                             ConstantAddressProvenance::Scalar);
        }
      }
  }
}

} // namespace neverd

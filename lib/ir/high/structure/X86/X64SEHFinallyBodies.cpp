//===- X64SEHFinallyBodies.cpp - __finally termination bodies ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../SEHFilterValues.h"
#include "../SEHFinallyBodiesDetail.h"
#include "../SEHFrameTouches.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighSourceFlow.h"

#include "llvm/ADT/STLExtras.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

namespace neverd {
namespace seh_finally {
namespace {

/// An incoming parameter the prologue saves in the function's frame.
struct HomedParameter {
  MedVar Var;
  uint16_t Bytes = 0;
  /// Whether the function gives the parameter another value or name, which its
  /// home does not follow.
  bool Moves = false;
  /// The statement that saves it.  A home nothing in the function reads leaves
  /// none behind in HighIR.
  const HighStmt *Save = nullptr;
};

/// The parameters \p Func saves for its callbacks by their entry-SP
/// displacement (HighFunc::SEHHomedArguments).  A store to a home that is not
/// its \ref HomedParameter::Save is for the caller to find.
std::map<int64_t, HomedParameter> homedParameters(const HighFunc &Func,
                                                  Arch TargetArch) {
  std::map<int64_t, HomedParameter> Homed;
  for (const auto &[At, Home] : Func.SEHHomedArguments) {
    if (Home.Position >= Func.Params.size() || !Home.Bytes)
      continue;
    MedVar Param;
    Param.Kind = MedVar::Param;
    Param.TheArch = TargetArch;
    Param.Id = static_cast<int>(Home.Position);
    Param.SSAVer = 0;
    Param.RenameTag = -1;
    Param.RegOff = Func.Params[Home.Position].RegOff;
    Param.Size = getTargetRegInfo(TargetArch).PointerSize;
    Homed.emplace(At, HomedParameter{Param, Home.Bytes});
  }
  const auto Reassigned = [](const MedVar &V) {
    return V.Kind == MedVar::Param && (V.SSAVer != 0 || V.RenameTag >= 0);
  };
  std::set<int> Moved;
  std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
    if (!E)
      return;
    if (E->Kind == ExprKind::Var && Reassigned(E->Var))
      Moved.insert(E->Var.Id);
    for (const MedVar &Out : E->IntrinsicOutputs)
      if (Out.Kind == MedVar::Param)
        Moved.insert(Out.Id);
    E->forEachChildExpr(Visit);
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Dst && S.Dst->Kind == ExprKind::Var &&
        S.Dst->Var.Kind == MedVar::Param)
      Moved.insert(S.Dst->Var.Id);
    forEachExprAndFilter(S, Visit);
  });
  for (auto &[At, Home] : Homed)
    Home.Moves = Moved.count(Home.Var.Id);
  // The prologue runs before the first structured region.
  std::set<const HighStmt *> Definitions;
  const std::map<VarKey, int64_t> Aliases =
      frameAliases(Func.Body, TargetArch, Definitions);
  for (const HighStmt &S : Func.Body) {
    if (S.Kind == StmtKind::SEHTry || S.Kind == StmtKind::CxxTry ||
        S.Kind == StmtKind::ItaniumTry)
      break;
    if (S.Kind != StmtKind::Store || !S.StoreAddr || !S.StoreVal ||
        !S.StoreVal->Type)
      continue;
    const auto At = entryDistance(S.StoreAddr.get(), TargetArch, Aliases);
    const auto Home = At ? Homed.find(*At) : Homed.end();
    const HighExpr *Value = seh_filter::peelViews(S.StoreVal.get());
    if (Home == Homed.end() || Home->second.Save || !Value ||
        Value->Kind != ExprKind::Var || Value->Var.Kind != MedVar::Param ||
        Value->Var.Id != Home->second.Var.Id || Reassigned(Value->Var) ||
        S.StoreVal->Type->Size != Home->second.Bytes)
      continue;
    Home->second.Save = &S;
    if (Value == S.StoreVal.get())
      Home->second.Var = Value->Var;
  }
  return Homed;
}

/// The frame Windows passes as the second argument of an x64 callback.
ExprPtr establisherFrame(const MedVar &EntrySP, uint64_t FrameBytes) {
  const TypeRef Word = NdType::makeInt(EntrySP.Size, false);
  ExprPtr Base = HighExpr::makeVar(EntrySP, Word);
  if (!FrameBytes)
    return Base;
  return HighExpr::makeBinop(
      NdOp::INT_SUB, std::move(Base),
      HighExpr::makeConst(FrameBytes, EntrySP.Size,
                          ConstantAddressProvenance::Scalar));
}

/// The funclet body projected into the parent frame: the establisher-frame
/// parameter rebased onto the parent's entry stack pointer, each home-slot load
/// turned back into the parameter it holds, and the first parameter replaced by
/// \p First (a termination handler's abnormal flag: a call to
/// `AbnormalTermination()`, or a folded constant for the dedup check; a
/// filter's exception pointers), with the funclet's names moved past
/// \p Names.  Nullopt when they cannot move.
std::optional<std::vector<HighStmt>>
projectFuncletBody(const std::vector<HighStmt> &FuncletBody, Arch TargetArch,
                   uint64_t FrameBytes, const ExprPtr &First,
                   const std::map<int64_t, HomedParameter> &Homed,
                   const MedVar &EntrySP, FuncletNames &Names) {
  const TargetRegInfo &TRI = getTargetRegInfo(TargetArch);
  std::vector<HighStmt> Body = cloneStmts(FuncletBody);
  // Rename first: the parent values substituted below keep their names.
  if (!renameFuncletLocals(Body, Names))
    return std::nullopt;

  // arg0 -> abnormal flag or exception pointers, arg1 -> entry SP - FrameBytes.
  mapExprs(Body, [&](ExprPtr E) -> ExprPtr {
    if (!E || E->Kind != ExprKind::Var)
      return E;
    if (E->Var.Kind == MedVar::Param && E->Var.Id == 0 && First) {
      ExprPtr Value = cloneExpr(First);
      if (E->Type)
        Value->Type = E->Type;
      return Value;
    }
    if (E->Var.Kind == MedVar::Param && E->Var.Id == 1) {
      ExprPtr Rebased = establisherFrame(EntrySP, FrameBytes);
      if (E->Type)
        Rebased->Type = E->Type;
      return Rebased;
    }
    return E;
  });

  // A load of a homed slot no wider than what the parent saved there is the
  // homed parameter, or its low bytes.
  if (!Homed.empty()) {
    std::set<const HighStmt *> Definitions;
    const std::map<VarKey, int64_t> Aliases =
        frameAliases(Body, TargetArch, Definitions);
    mapExprs(Body, [&](ExprPtr E) -> ExprPtr {
      if (!E || E->Kind != ExprKind::Load || E->Operands.size() != 1 ||
          !E->Type || !E->Type->Size || E->Type->Size > TRI.PointerSize ||
          E->MemoryOrdering != NdMemoryOrdering::None ||
          E->MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return E;
      const auto Offset =
          entryDistance(E->Operands[0].get(), TargetArch, Aliases);
      if (!Offset)
        return E;
      auto It = Homed.find(*Offset);
      if (It == Homed.end() || E->Type->Size > It->second.Bytes)
        return E;
      const MedVar &Param = It->second.Var;
      if (E->Type->Size == Param.Size)
        return HighExpr::makeVar(Param, E->Type);
      if (E->Type->Size > Param.Size)
        return E;
      ExprPtr Low = HighExpr::makeBinop(
          NdOp::SUBBYTES,
          HighExpr::makeVar(Param, NdType::makeInt(Param.Size, false)),
          HighExpr::makeConst(0, 4));
      Low->Type = E->Type;
      return Low;
    });
  }

  simplifyProjectedBody(Body);
  return Body;
}

/// Whether any expression of \p Stmts reads the funclet's EstablisherFrame.
bool readsEstablisherFrame(const std::vector<HighStmt> &Stmts) {
  bool Found = false;
  walkStmts(Stmts, [&](const HighStmt &S) {
    forEachExprAndFilter(S, [&](const ExprPtr &Root) {
      std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
        if (!E || Found)
          return;
        if (E->Kind == ExprKind::Var && E->Var.Kind == MedVar::Param &&
            E->Var.Id == 1)
          Found = true;
        E->forEachChildExpr(Visit);
      };
      Visit(Root);
    });
  });
  return Found;
}

/// A finally callback takes only (flag, frame) and a filter only (exception
/// pointers, frame), each in its register, and neither reads a register of the
/// parent: the dispatcher calls them with its own.  The frame
/// rebases onto the parent's entry stack pointer by the bytes its prologue
/// allocates, and a home slot it reads is the argument the parent saved there,
/// unless something may have changed it since.
class X64Projection final : public HandlerProjection {
public:
  X64Projection(HighFunc &Parent, const CallbackLookup &Callback)
      : Parent(Parent), Callback(Callback) {}

  void prepare(FuncletNames &Names) override {
    EntrySP = entryStackPointer(Parent, Arch::X64, Names);
    Own = touchesOf(Parent.Body);
    const std::map<int64_t, HomedParameter> Saved =
        homedParameters(Parent, Arch::X64);
    if (Saved.empty())
      return;
    partChanged(Saved, Names);
    for (const auto &[At, Home] : Saved)
      if (!Home.Save)
        Unfilled.emplace(At, Home);
  }

  std::optional<std::vector<HighStmt>>
  project(const HighFunc &Handler, const std::set<va_t> &UnwindTargets,
          const ExprPtr &Flag, FuncletNames &Names) override {
    return spelled(Handler, &UnwindTargets, Flag, Names);
  }

  std::optional<std::vector<HighStmt>>
  projectFilter(const HighFunc &Filter, const ExprPtr &Pointers,
                FuncletNames &Names) override {
    return spelled(Filter, nullptr, Pointers, Names);
  }

private:
  HighFunc &Parent;
  const CallbackLookup &Callback;
  /// The homes that hold their argument whenever a callback runs.  Any other
  /// is a variable the parent sets from its parameter.
  std::map<int64_t, HomedParameter> Homed;
  /// Those of all that no statement of the parent fills.
  std::map<int64_t, HomedParameter> Unfilled;
  /// What the parent's own statements touch of its frame.
  FrameTouches Own;
  MedVar EntrySP;

  /// What \p Body, spelled in the parent, touches of its frame, but for the
  /// statements \p Definitions.
  static FrameTouches touchesOf(const std::vector<HighStmt> &Body,
                                const std::set<va_t> &Callbacks = {},
                                std::set<const HighStmt *> Definitions = {}) {
    size_t Budget = limits::ir::kSEHFilterFrameScanWork;
    const std::map<VarKey, int64_t> Aliases =
        frameAliases(Body, Arch::X64, Definitions);
    return frameTouches(Body, Arch::X64, Aliases, Definitions, Budget,
                        Callbacks);
  }

  /// Whether \p Home, saved at \p At, may lie in what is reached through the
  /// frame address \p Address.  A caller passes its words as one object to
  /// whoever walks them, and the return address parts them from the frame.
  /// In the frame an object ends where \p Regions says, if anything does.
  static bool leadsTo(int64_t Address, int64_t At, const HomedParameter &Home,
                      const FrameRegions &Regions) {
    if (Address >= At + Home.Bytes)
      return false;
    if (At >= 0)
      return Address >= 0;
    if (Regions && !Regions->Indexed)
      for (const FrameRegion &Object : Regions->Regions)
        if (Object.Begin <= Address && Address < Object.End)
          return At < Object.End;
    return true;
  }

  /// Whether an address \p Touches hands on may lead to \p Home.
  static bool handsOn(const FrameTouches &Touches, int64_t At,
                      const HomedParameter &Home, const FrameRegions &Regions) {
    const auto Leads = [&](int64_t Address) {
      return leadsTo(Address, At, Home, Regions);
    };
    return Touches.Lost || llvm::any_of(Touches.Addresses, Leads) ||
           llvm::any_of(Touches.KeptAddresses,
                        [&](const auto &Kept) { return Leads(Kept.Address); });
  }

  static bool mayChange(const FrameTouches &Touches, int64_t At,
                        const HomedParameter &Home,
                        const FrameRegions &Regions) {
    return handsOn(Touches, At, Home, Regions) ||
           llvm::any_of(Touches.Writes, [&](const auto &Write) {
             return Write.first < At + Home.Bytes &&
                    At < Write.first + static_cast<int64_t>(Write.second);
           });
  }

  /// What the body \p Body of the callback at \p Entry, spelled in the parent,
  /// touches of its frame.  One that hands its whole frame on may reach
  /// anything.
  FrameTouches touchesOfCallback(const std::vector<HighStmt> &Body,
                                 va_t Entry) const {
    FrameTouches Touches = touchesOf(Body);
    const auto Frame = Parent.SEHTerminationFrameBytes.find(Entry);
    Touches.Lost |= Frame != Parent.SEHTerminationFrameBytes.end() &&
                    Touches.takes(-static_cast<int64_t>(Frame->second));
    return Touches;
  }

  /// Parts the homes \p Saved: one that a callback of the parent or a
  /// statement behind the prologue writes, or whose address either hands on, is
  /// a variable.  The prologue's own proof (collectLowSEHHomedArguments) knows
  /// the stores through the stack pointer alone, not through an address another
  /// block left in a register.  A callback this cannot spell in the parent may
  /// write any home.
  void partChanged(const std::map<int64_t, HomedParameter> &Saved,
                   FuncletNames Names) {
    std::set<va_t> Callbacks;
    for (const SEHScopeRecord &Scope : Parent.ExceptionMetadata->SEH->Scopes)
      if (Scope.Kind != SEHScopeKind::CatchAll && Scope.FilterOrFinallyVA &&
          !Parent.ExceptionMetadata->ownsCode(Scope.FilterOrFinallyVA))
        Callbacks.insert(Scope.FilterOrFinallyVA);
    std::vector<FrameTouches> Others;
    for (const va_t Entry : Callbacks) {
      const HighFunc *Handler = Callback(Entry);
      const auto Body = Handler && Handler != &Parent
                            ? projectBody(*Handler, nullptr, nullptr, Names)
                            : std::nullopt;
      if (Body)
        Others.push_back(touchesOfCallback(*Body, Entry));
      else
        Others.emplace_back().Lost = true;
    }
    std::set<const HighStmt *> Saves;
    for (const auto &[At, Home] : Saved)
      Saves.insert(Home.Save);
    const FrameTouches Parents = touchesOf(Parent.Body, Callbacks, Saves);
    for (const auto &[At, Home] : Saved) {
      const bool Changes =
          Home.Moves || mayChange(Parents, At, Home, Parent.ObjectRegions) ||
          llvm::any_of(Others,
                       [&, At = At, &Home = Home](const FrameTouches &Touches) {
                         return mayChange(Touches, At, Home, std::nullopt);
                       });
      if (!Changes)
        Homed.emplace(At, Home);
    }
  }

  /// Whether every place \p Touches reaches of the parent's frame is one the
  /// parent's own statements say something of.  What its prologue saved in
  /// any other left no statement behind.
  bool staysInKnownPlaces(const FrameTouches &Touches) const {
    const auto Holds = [&](int64_t At, uint64_t Size) {
      return llvm::any_of(Own.Bytes, [&](const auto &Known) {
        return Known.first <= At &&
               At + static_cast<int64_t>(Size) <=
                   Known.first + static_cast<int64_t>(Known.second);
      });
    };
    const auto Names = [&](int64_t At) {
      return Own.takes(At) || Holds(At, 1);
    };
    return !Touches.Lost &&
           llvm::all_of(Touches.Bytes,
                        [&](const auto &Bytes) {
                          return Holds(Bytes.first, Bytes.second);
                        }) &&
           llvm::all_of(Touches.Addresses, Names) &&
           llvm::all_of(Touches.KeptAddresses,
                        [&](const auto &Kept) { return Names(Kept.Address); });
  }

  /// The body of \p Callback as projectBody spells it, unless it may read what
  /// the parent's prologue saved without leaving a statement.
  std::optional<std::vector<HighStmt>>
  spelled(const HighFunc &Callback, const std::set<va_t> *UnwindTargets,
          const ExprPtr &First, FuncletNames &Names) {
    auto Body = projectBody(Callback, UnwindTargets, First, Names);
    if (!Body)
      return std::nullopt;
    const FrameTouches Touches = touchesOfCallback(*Body, Callback.Entry);
    if (Parent.FrameSize <= 0 && !staysInKnownPlaces(Touches))
      return std::nullopt;
    for (const auto &[At, Home] : Unfilled)
      if (Touches.reads(At, Home.Bytes) ||
          handsOn(Touches, At, Home, std::nullopt))
        return std::nullopt;
    return Body;
  }

  /// A nested filter left as a call gets the handler's own stack, which
  /// disappears if we move the handler's statements into its parent.
  bool needsOwnFrame(const HighFunc &Handler) const {
    bool Needed = false;
    walkStmts(Handler.Body, [&](const HighStmt &S) {
      for (const HighEHClause &Clause : S.EHClauses) {
        if (Clause.Kind != HighEHClauseKind::SEHExcept || Clause.FilterValue ||
            !Clause.FilterOrActionVA)
          continue;
        const HighFunc *Filter = Callback(Clause.FilterOrActionVA);
        Needed |= !Filter || Filter->Params.size() > 1;
      }
    });
    return Needed;
  }

  /// Preserve the two calls and their distinct frames. A local unwind that
  /// must jump into the parent cannot cross an ordinary C call.
  std::optional<std::vector<HighStmt>> callHandler(const HighFunc &Handler,
                                                   const ExprPtr &Flag) const {
    const auto Frame = Parent.SEHTerminationFrameBytes.find(Handler.Entry);
    if (!Flag || Handler.Params.size() != 2 || Parent.FrameSize < 0 ||
        Frame == Parent.SEHTerminationFrameBytes.end() ||
        Frame->second > static_cast<uint64_t>(Parent.FrameSize) ||
        !Parent.SEHHandlerUnwindTargets.empty())
      return std::nullopt;
    HighStmt Call;
    Call.Kind = StmtKind::Call;
    Call.CallExpr = HighExpr::makeCall(
        Handler.Name, Handler.Entry,
        {cloneExpr(Flag), establisherFrame(EntrySP, Frame->second)});
    Call.CallExpr->Type = NdType::makeVoid();
    return std::vector<HighStmt>{std::move(Call)};
  }

  /// The callback's body spelled in the parent, its first argument replaced by
  /// \p First.  A termination handler's (\p UnwindTargets given) makes its
  /// local unwinds jumps and its returns the end of the clause; a filter keeps
  /// its returns, which say what it decides.  The dispatcher passes both the
  /// same EstablisherFrame.
  std::optional<std::vector<HighStmt>>
  projectBody(const HighFunc &Handler, const std::set<va_t> *UnwindTargets,
              const ExprPtr &First, FuncletNames &Names) {
    const llvm::ArrayRef<uint64_t> Arguments =
        getTargetRegInfo(Arch::X64).integerParamRegs(BinaryFormat::COFF);
    for (size_t I = 0; I < Handler.Params.size(); ++I)
      if (I >= Arguments.size() || Handler.Params[I].RegOff != Arguments[I])
        return std::nullopt;
    if (needsOwnFrame(Handler))
      return UnwindTargets ? callHandler(Handler, First) : std::nullopt;
    std::vector<HighStmt> Body = cloneStmts(Handler.Body);
    if (UnwindTargets) {
      jumpLocalUnwinds(Body, *UnwindTargets, Arch::X64);
      if (!settleHandlerReturns(Body))
        return std::nullopt;
      dropUnreadValues(Body);
    }
    if (!localizeHandlerFrame(Body, Arch::X64))
      return std::nullopt;
    if (!funcletVariablesMovable(Body, Arch::X64, /*MaxParam=*/1,
                                 [](const MedVar &) { return false; }))
      return std::nullopt;
    uint64_t FrameBytes = 0;
    if (readsEstablisherFrame(Body)) {
      const auto Frame = Parent.SEHTerminationFrameBytes.find(Handler.Entry);
      if (Frame == Parent.SEHTerminationFrameBytes.end())
        return std::nullopt;
      FrameBytes = Frame->second;
    }
    return projectFuncletBody(Body, Arch::X64, FrameBytes, First, Homed,
                              EntrySP, Names);
  }
};

} // namespace

std::unique_ptr<HandlerProjection>
makeX64Projection(HighFunc &Parent, const CallbackLookup &Callback) {
  return std::make_unique<X64Projection>(Parent, Callback);
}

} // namespace seh_finally
} // namespace neverd

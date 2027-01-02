//===- HighCItaniumExceptions.cpp - Landing pads in the C view -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A C++ landing pad is ordinary code of its function that only the unwinder
/// enters, with the exception object and a selector the personality routine
/// chose. The C view states how it is entered: each call that may unwind into
/// a landing pad calls through neverd_eh_invoke
/// (resources/c-support/neverd_eh.h), whose frame takes the exception for that
/// pad as __gxx_personality_v0 would, and a nonzero return reaches the pad
/// with what it receives. A thunk written before the function makes the
/// original call, as the function would print it, from the operands its
/// argument record carries. LLVM C does the same on its source clone
/// (lowerItaniumExceptions).
//===----------------------------------------------------------------------===//

#include "../CExceptionSupport.h"
#include "HighCWriter.h"

#include "neverd/backend/Limits.h"
#include "neverd/backend/c/pass/HighC/HighCPasses.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/libc/LibCUnwind.h"
#include "neverd/loader/SymbolDecoration.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/SaveAndRestore.h"

#include <algorithm>
#include <functional>
#include <stdexcept>

namespace neverd {
namespace {

/// The values neverd_eh.h gives them.
constexpr int GxxPersonalityV0 = 1; // NEVERD_EH_GXX_PERSONALITY_V0
constexpr int GccPersonalityV0 = 2; // NEVERD_EH_GCC_PERSONALITY_V0
constexpr int RustPersonality = 3;  // NEVERD_EH_RUST_PERSONALITY
constexpr int CatchClause = 1;      // NEVERD_EH_CATCH
constexpr int FilterClause = 2;     // NEVERD_EH_FILTER
constexpr int TerminateClause = 3;  // NEVERD_EH_TERMINATE

/// The id of the first variable a thunk reads in place of an operand; the
/// ids below it name the others (SubstitutedVarNames).
constexpr int FirstSubstitutedVarId = -1000;

[[noreturn]] void refuse(const std::string &Why) {
  throw std::invalid_argument("C++ exception flow has no C form: " + Why);
}

/// Whether \p E reads a value of the function: a variable, an entry
/// register or the entry stack. One that does not, as a constant or a
/// string's or a global's address, means the same in the thunk.
bool readsFunctionState(const HighExpr &E) {
  if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi ||
      E.Kind == ExprKind::EntryRegister || E.Kind == ExprKind::IncomingStack)
    return true;
  bool Reads = false;
  E.forEachChildExpr([&](const ExprPtr &Child) {
    Reads = Reads || (Child && readsFunctionState(*Child));
  });
  return Reads;
}

/// The value \p S computes as a whole statement, or null: that of an
/// expression statement, of an assignment or of a return, or a call
/// statement's call.
const ExprPtr *statementValue(const HighStmt &S) {
  const ExprPtr *Value = nullptr;
  if (S.Kind == StmtKind::ExprStmt || S.Kind == StmtKind::Assign)
    Value = &S.Val;
  else if (S.Kind == StmtKind::Call)
    Value = &S.CallExpr;
  else if (S.Kind == StmtKind::Return)
    Value = &S.RetVal;
  return Value && *Value ? Value : nullptr;
}

/// \p E with the node \p Call replaced by \p Copy: the nodes on the way
/// are copied, the others shared.
ExprPtr replacing(const HighExpr &E, const HighExpr *Call, ExprPtr Copy) {
  if (&E == Call)
    return Copy;
  auto Node = std::make_shared<HighExpr>(E);
  auto Replace = [&](ExprPtr &Operand) {
    if (!Operand)
      return;
    bool Holds = false;
    std::function<void(const HighExpr &)> Find = [&](const HighExpr &X) {
      Holds |= &X == Call;
      X.forEachChildExpr([&](const ExprPtr &Child) {
        if (Child && !Holds)
          Find(*Child);
      });
    };
    Find(*Operand);
    if (Holds)
      Operand = replacing(*Operand, Call, Copy);
  };
  for (ExprPtr &Operand : Node->Operands)
    Replace(Operand);
  Replace(Node->IndirectTarget);
  return Node;
}

/// The C support interface, as resources/c-support/neverd_eh.h declares it,
/// under that header's guard, which the writer closes after the routines only
/// some targets call.
constexpr const char *SupportInterface = R"c(#ifndef NEVERD_EH_H
#define NEVERD_EH_H
#include <stdint.h>
typedef struct neverd_eh_clause {
    intptr_t kind;
    const void *type;
    intptr_t selector;
} neverd_eh_clause;
typedef struct neverd_eh_pad {
    intptr_t personality;
    const neverd_eh_clause *clauses;
    intptr_t count;
    intptr_t cleanup;
} neverd_eh_pad;
uint32_t neverd_eh_invoke(void (*thunk)(void *), void *context,
                          const neverd_eh_pad *pad, void **exception,
                          intptr_t *selector);
)c";

/// The routines a pad resumes an unwind through where the unwinder resumes
/// from the frame it entered the pad in (cExceptionResumeRoutine), as the
/// interface declares them for ARM's EHABI.
constexpr const char *SupportResumeRoutines =
    R"c(void neverd_eh_resume(void *exception) __attribute__((noreturn));
void neverd_eh_end_cleanup(void) __attribute__((noreturn));
)c";

} // namespace

const HighExpr *HighCWriter::itaniumStatementCall(const HighStmt &S) const {
  const ExprPtr *Value = statementValue(S);
  if (!Value)
    return nullptr;
  if ((*Value)->Kind == ExprKind::Call)
    return Value->get();
  // A call read through an integer view, `(uint32_t)f()`.
  const HighExpr *Viewed = peelIntegerViewOps(Value->get());
  return Viewed && Viewed->Kind == ExprKind::Call ? Viewed : nullptr;
}

bool HighCWriter::namesOwnFrame(const HighExpr &E) {
  return E.Kind == ExprKind::Call && !E.CallAddr && !E.CallSiteAddr &&
         !E.IsIndirectCall &&
         llvm::is_contained({"__builtin_frame_address", "__builtin_sponentry",
                             "__builtin_return_address"},
                            llvm::StringRef(E.CallTarget));
}

bool HighCWriter::lowersItaniumExceptions(const HighFunc &Func) const {
  return !Opts.StructuredExceptionSyntax && EmitFunctionWrapper &&
         Func.ExceptionMetadata && Func.ExceptionMetadata->Itanium &&
         Func.ExceptionMetadata->Itanium->IsCallSiteAddressForm &&
         cExceptionPersonalityProfile(Func.ExceptionMetadata->Personality,
                                      Opts.TheArch, Opts.Format) != 0;
}

std::string HighCWriter::itaniumSupportGap(const HighFunc &Func) const {
  if (Opts.StructuredExceptionSyntax || !EmitFunctionWrapper ||
      !Func.ExceptionMetadata || !Func.ExceptionMetadata->Itanium ||
      llvm::none_of(
          Func.ExceptionMetadata->Itanium->CallSites,
          [](const ItaniumCallSite &Site) { return Site.LandingPadVA != 0; }))
    return {};
  return cExceptionSupportGap(Func.ExceptionMetadata->Personality, Opts.TheArch,
                              Opts.Format);
}

void HighCWriter::collectItaniumInvokes(const HighFunc &Func) {
  ItaniumInvokes.clear();
  ItaniumRelays.clear();
  ItaniumPads.clear();
  ItaniumInvokesPrinted.clear();
  ItaniumCallSites.clear();
  ItaniumCallOutsideBridge.reset();
  ItaniumException.reset();
  ItaniumSelector.reset();
  ItaniumResumesThroughSupport = false;
  // A function with Microsoft tables states its calls by state.
  collectMsvcInvokes(Func);
  if (!lowersItaniumExceptions(Func))
    return;
  ItaniumResumesThroughSupport =
      cExceptionResumeRoutine(Opts.TheArch, Opts.Format, "_Unwind_Resume") !=
      nullptr;
  const ExceptionFunction &EH = *Func.ExceptionMetadata;
  const ItaniumEHInfo &Itanium = *EH.Itanium;
  if (Itanium.ParseStatus != ExceptionParseStatus::Complete)
    refuse("its call-site table is incomplete");
  std::map<uint64_t, const ItaniumAction *> Actions;
  for (const ItaniumAction &Action : Itanium.Actions)
    Actions.emplace(Action.TableOffset, &Action);
  std::map<uint64_t, const ItaniumTypeEntry *> Types;
  for (const ItaniumTypeEntry &Type : Itanium.TypeTable)
    Types.emplace(Type.Index, &Type);

  // The site that protects a call: the one row of the table that holds it.
  auto SiteOf = [&](va_t Address) -> const ItaniumCallSite * {
    const ItaniumCallSite *Found = nullptr;
    for (const ItaniumCallSite &Site : Itanium.CallSites)
      if (Site.GuardedRange.contains(Address)) {
        if (Found)
          refuse("two call-site rows hold the call at 0x" +
                 llvm::utohexstr(Address));
        Found = &Site;
      }
    return Found && Found->LandingPadVA ? Found : nullptr;
  };
  // The pad a site enters: its clauses, as the action chain orders them.
  auto PadOf = [&](const ItaniumCallSite &Site) -> std::string {
    ItaniumPad Pad;
    Pad.Landing = Site.LandingPadVA;
    if (!EH.ownsCode(Site.LandingPadVA))
      refuse("the landing pad at 0x" + llvm::utohexstr(Site.LandingPadVA) +
             " is not code of the function");
    Pad.Cleanup = !Site.FirstActionOffset;
    // __gcc_personality_v0 enters every pad as a cleanup and reads no action.
    const int Profile =
        cExceptionPersonalityProfile(EH.Personality, Opts.TheArch, Opts.Format);
    const bool CleanupOnly = Profile == GccPersonalityV0;
    if (CleanupOnly)
      Pad.Cleanup = true;
    // rust_eh_personality reads the first action alone: a catch takes every
    // exception, and either way the pad receives selector 0.
    const bool Rust = Profile == RustPersonality;
    if (Rust && Site.FirstActionOffset) {
      auto First = Actions.find(*Site.FirstActionOffset);
      if (First == Actions.end())
        refuse("a malformed action chain");
      Pad.Cleanup = First->second->isCleanup();
      // A filter, which rustc gives a cleanup's own calls, takes every
      // exception but a forced unwind.
      if (First->second->isCatch())
        Pad.Clauses.push_back({std::string(), 0, CatchClause});
      else if (First->second->isExceptionSpecification())
        Pad.Clauses.push_back({std::string(), 0, FilterClause});
    }
    std::set<uint64_t> Seen;
    for (std::optional<uint64_t> Offset =
             CleanupOnly || Rust ? std::nullopt : Site.FirstActionOffset;
         Offset;) {
      auto It = Actions.find(*Offset);
      if (It == Actions.end() || !Seen.insert(*Offset).second)
        refuse("a malformed action chain");
      const ItaniumAction &Action = *It->second;
      if (Action.isExceptionSpecification())
        refuse("a landing pad has an exception specification");
      if (Action.isCleanup()) {
        Pad.Cleanup = true;
      } else {
        auto Type = Types.find(static_cast<uint64_t>(Action.TypeFilter));
        if (Type == Types.end())
          refuse("a catch names no type entry");
        // A descriptor named by its type's name, `15CxxEhProbeError`, is
        // the `_ZTI` object of that type, as the image spells its symbols.
        // One of a type with internal linkage, whose name starts with `*`,
        // has no symbol another object can name.
        llvm::StringRef Name(Type->second->TypeName);
        std::string Symbol;
        if (Name.starts_with("_ZTI") || Name.starts_with("__ZTI"))
          Symbol = Name.str();
        else if (!Name.empty() && !Name.starts_with("*"))
          Symbol =
              symbolOfCName(("_ZTI" + Name).str(), Opts.Format, Opts.TheArch);
        if (!Type->second->IsCatchAll && Symbol.empty())
          refuse("a catch type has no symbol for its descriptor");
        Pad.Clauses.push_back(
            {Type->second->IsCatchAll ? std::string() : Symbol,
             Action.TypeFilter});
      }
      Offset = Action.NextActionOffset;
    }
    for (const ItaniumPad &Known : ItaniumPads)
      if (Known.Landing == Pad.Landing && Known.Cleanup == Pad.Cleanup &&
          Known.Clauses == Pad.Clauses)
        return Known.Name;
    Pad.Name = functionIdentifier(Func) + "_eh_pad_" +
               llvm::utohexstr(Pad.Landing) +
               (llvm::any_of(ItaniumPads,
                             [&](const ItaniumPad &Known) {
                               return Known.Landing == Pad.Landing;
                             })
                    ? "_" + std::to_string(ItaniumPads.size())
                    : "");
    ItaniumPads.push_back(Pad);
    return Pad.Name;
  };

  // A call no row holds, of a frame whose personality ends the program
  // there (callsOutsideTableTerminate), and whose callee may unwind: an
  // exception that reaches it ends the program, through a pad of its own.
  // A tail transfer is no call of the frame: the frame is gone, or is a part
  // another record describes (a GCC .cold part), while its target runs.
  const bool Terminates = libc::callsOutsideTableTerminate(EH);
  auto Ends = [&](const HighExpr &Call) {
    if (!Terminates || Call.Kind != ExprKind::Call ||
        Call.IntrinsicId != Intrinsic::None || Call.IsTailCall)
      return false;
    if (Call.IsIndirectCall || !Opts.Image)
      return true;
    if (Call.CallAddr)
      return libc::imageCallMayUnwind(*Opts.Image, Call.CallAddr);
    return libc::externalRoutineMayUnwind(Call.CallTarget, Opts.Format);
  };
  std::string TerminatePad;
  auto TerminatePadName = [&]() {
    if (TerminatePad.empty()) {
      ItaniumPad Pad;
      Pad.Clauses.push_back({std::string(), 0, TerminateClause});
      Pad.Name = functionIdentifier(Func) + "_eh_terminate";
      ItaniumPads.push_back(Pad);
      TerminatePad = Pad.Name;
    }
    return TerminatePad;
  };

  // Every call a landing pad may receive the exception of is the value of
  // its own statement, which writeItaniumInvoke prints. The pads read the
  // exception and the selector by these variables.
  std::function<void(const HighExpr &, const HighExpr *)> CheckNested =
      [&](const HighExpr &E, const HighExpr *Statement) {
        if (E.Kind == ExprKind::Var && E.Var.Kind == MedVar::EHException &&
            !ItaniumException)
          ItaniumException = E.Var;
        if (E.Kind == ExprKind::Var && E.Var.Kind == MedVar::EHSelector &&
            !ItaniumSelector)
          ItaniumSelector = E.Var;
        if (&E != Statement && E.Kind == ExprKind::Call && E.CallSiteAddr &&
            !E.IsTailCall && (SiteOf(E.CallSiteAddr) || Ends(E)))
          refuse("the call at 0x" + llvm::utohexstr(E.CallSiteAddr) +
                 " is part of an expression");
        E.forEachChildExpr([&](const ExprPtr &Child) {
          if (Child)
            CheckNested(*Child, Statement);
        });
      };
  // A call no instruction makes cannot be told covered or not.
  const bool Protects =
      Terminates ||
      llvm::any_of(Itanium.CallSites, [](const ItaniumCallSite &Site) {
        return Site.LandingPadVA != 0;
      });
  std::function<void(const HighExpr &)> CheckLocated = [&](const HighExpr &E) {
    if (E.Kind == ExprKind::Call && !E.CallSiteAddr &&
        E.IntrinsicId == Intrinsic::None && !namesOwnFrame(E))
      refuse("a call no instruction makes cannot be told covered by the "
             "call-site table or not");
    E.forEachChildExpr([&](const ExprPtr &Child) {
      if (Child)
        CheckLocated(*Child);
    });
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (Protects)
      forEachExpr(S, [&](const ExprPtr &E) { CheckLocated(*E); });
    const HighExpr *Call = itaniumStatementCall(S);
    if (Call && (!Call->CallSiteAddr || Call->IsTailCall))
      Call = nullptr;
    forEachExpr(S, [&](const ExprPtr &E) { CheckNested(*E, Call); });
    if (!Call)
      return;
    const ItaniumCallSite *Site = SiteOf(Call->CallSiteAddr);
    if (!Site) {
      if (!Ends(*Call))
        return;
      ItaniumInvoke Invoke;
      Invoke.Pad = TerminatePadName();
      ItaniumInvokes.emplace(&S, std::move(Invoke));
      ItaniumCallSites.insert(Call->CallSiteAddr);
      return;
    }
    if (Call->IntrinsicId != Intrinsic::None)
      refuse("the call at 0x" + llvm::utohexstr(Call->CallSiteAddr) +
             " is an intrinsic");
    ItaniumInvoke Invoke;
    Invoke.Pad = PadOf(*Site);
    Invoke.Landing = Site->LandingPadVA;
    Invoke.RunTarget = Invoke.Landing;
    ItaniumInvokes.emplace(&S, std::move(Invoke));
    ItaniumCallSites.insert(Call->CallSiteAddr);
  });
}

void HighCWriter::writeItaniumSupport(const HighFunc &Func) {
  writeMsvcSupport(Func);
  if (ItaniumInvokes.empty())
    return;
  if (MsvcInvokes.empty())
    writeItaniumPads(Func);
  writeBridgeThunks(Func);
}

void HighCWriter::writeItaniumPads(const HighFunc &Func) {
  OS << SupportInterface;
  if (cExceptionResumeRoutine(Opts.TheArch, Opts.Format, "_Unwind_Resume"))
    OS << SupportResumeRoutines;
  OS << "#endif\n";
  // Each catch type's descriptor, by an identifier of its own.
  std::map<std::string, std::string> TypeIdentifiers;
  for (const ItaniumPad &Pad : ItaniumPads)
    for (const ItaniumClause &Clause : Pad.Clauses)
      if (!Clause.Symbol.empty() && !TypeIdentifiers.count(Clause.Symbol)) {
        const llvm::StringRef CName =
            cNameOfSymbol(Clause.Symbol, Opts.Format, Opts.TheArch);
        std::string Identifier = "neverd_eh_type_";
        for (char C : CName)
          Identifier += std::isalnum(static_cast<unsigned char>(C)) ? C : '_';
        OS << "extern const unsigned char " << Identifier << "[] __asm__(\"";
        OS.write_escaped(symbolOfCName(CName, Opts.Format, Opts.TheArch));
        OS << "\");\n";
        TypeIdentifiers.emplace(Clause.Symbol, std::move(Identifier));
      }
  for (const ItaniumPad &Pad : ItaniumPads) {
    if (!Pad.Clauses.empty()) {
      OS << "static const neverd_eh_clause " << Pad.Name << "_clauses[] = {";
      for (size_t I = 0; I < Pad.Clauses.size(); ++I)
        OS << (I ? ", " : "") << "{" << Pad.Clauses[I].Kind << ", "
           << (Pad.Clauses[I].Symbol.empty()
                   ? std::string("0")
                   : TypeIdentifiers.at(Pad.Clauses[I].Symbol))
           << ", " << Pad.Clauses[I].Filter << "}";
      OS << "};\n";
    }
    OS << "static const neverd_eh_pad " << Pad.Name << " = {"
       << cExceptionPersonalityProfile(Func.ExceptionMetadata->Personality,
                                       Opts.TheArch, Opts.Format)
       << ", "
       << (Pad.Clauses.empty() ? std::string("0") : Pad.Name + "_clauses")
       << ", " << Pad.Clauses.size() << ", " << (Pad.Cleanup ? 1 : 0) << "};\n";
  }
}

void HighCWriter::writeBridgeThunks(const HighFunc &Func) {
  // One thunk for each call, in the order the body holds them.
  std::vector<std::pair<const HighStmt *, ItaniumInvoke *>> Ordered;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (auto It = ItaniumInvokes.find(&S); It != ItaniumInvokes.end())
      Ordered.push_back({&S, &It->second});
  });
  const std::string Owner = functionIdentifier(Func);
  llvm::SaveAndRestore<bool> Thunks(RenderingItaniumThunk, true);
  for (size_t Index = 0; Index < Ordered.size(); ++Index) {
    const HighStmt &S = *Ordered[Index].first;
    ItaniumInvoke &Invoke = *Ordered[Index].second;
    Invoke.Thunk = Owner + "_eh_call_" + std::to_string(Index + 1);
    // The call, reading each operand that reads the function's state from
    // the record.
    const HighExpr &Value = **statementValue(S);
    const HighExpr &Made = *itaniumStatementCall(S);
    auto Call = std::make_shared<HighExpr>(Made);
    std::string Fields;
    SubstitutedVarNames.clear();
    llvm::scope_exit ForgetNames([this] { SubstitutedVarNames.clear(); });
    // The operands, then an indirect call's target, at index
    // Operands.size().
    for (size_t I = 0; I <= Call->Operands.size(); ++I) {
      const ExprPtr &Operand =
          I < Made.Operands.size() ? Made.Operands[I] : Made.IndirectTarget;
      if (!Operand || !readsFunctionState(*Operand))
        continue;
      const TypeRef Type =
          Operand->Type ? Operand->Type
                        : NdType::makeInt(pointerBytes(Opts.TheArch), false);
      const std::string Field =
          I < Made.Operands.size() ? "a" + std::to_string(I) : "target";
      Fields += "    " + typeToC(Type) + " " + Field + ";\n";
      Invoke.Operands.push_back({I, Field, Type});
      MedVar Substitute;
      Substitute.Kind = MedVar::Temp;
      Substitute.Id = FirstSubstitutedVarId - static_cast<int>(I);
      Substitute.Size = Type->Size;
      SubstitutedVarNames[Substitute.Id] = "call->" + Field;
      (I < Call->Operands.size() ? Call->Operands[I] : Call->IndirectTarget) =
          HighExpr::makeVar(Substitute, Type);
    }
    // The value the statement assigns, as the assignment printer takes it:
    // none of a call that returns nothing or never returns, also through an
    // integer view, or whose result the analysis left out.
    const HighExpr *Viewed = peelIntegerViewOps(&Made);
    if (!Viewed || Viewed->Kind != ExprKind::Call)
      Viewed = &Made;
    const bool Valued = !isNoreturnCallExpr(Made) &&
                        !isNoreturnCallExpr(*Viewed) && !knownVoidCall(Made) &&
                        !knownVoidCall(*Viewed) && !isVoidSelfCall(Made);
    const bool Assigns = Valued && ((S.Kind == StmtKind::Assign && S.Dst &&
                                     !Analysis.OmittedCallResults.count(&S)) ||
                                    S.Kind == StmtKind::Return);
    TypeRef Result;
    if (Assigns) {
      Result = Value.Type ? Value.Type : S.Dst ? S.Dst->Type : nullptr;
      if (!Result)
        refuse("the call at 0x" + llvm::utohexstr(Made.CallSiteAddr) +
               " has no result type");
      Fields += "    " + typeToC(Result) + " result;\n";
    }
    Invoke.Result = Result;
    if (Fields.empty())
      Fields = "    char unused;\n";
    OS << "struct " << Invoke.Thunk << " {\n" << Fields << "};\n";
    OS << "static void " << Invoke.Thunk << "(void *context)\n{\n";
    OS << "    struct " << Invoke.Thunk << " *call = context;\n";
    OS << "    (void)call;\n";
    OS << "    ";
    // The result converts to its field's type as an assignment's value
    // converts to its variable's (mmap's pointer to the integer it is).
    if (Assigns)
      OS << "call->result = "
         << assignedText(Result, Value, exprStr(*replacing(Value, &Made, Call)))
         << ";\n";
    else
      OS << callStatementText(*Call) << "\n";
    OS << "}\n";
  }
}

// A break must reach the actual pad, not another instance of its
// address or the exit of a nested switch, loop or protected scope.
void HighCWriter::collectItaniumLoopExits(
    size_t Index, llvm::SmallVectorImpl<ItaniumInvoke *> &Calls) {
  const auto Targets = tryLeaveTargets(CurrentFunc->Body, Index);
  if (Targets.empty())
    return;
  auto Visit = [&](auto &&Self, const auto &Arm) -> void {
    for (const auto &T : Arm) {
      if (T.Kind == StmtKind::If || T.Kind == StmtKind::IfElse) {
        Self(Self, T.Body);
        Self(Self, T.ElseBody);
      } else if (auto I = ItaniumInvokes.find(&T);
                 I != ItaniumInvokes.end() &&
                 llvm::is_contained(Targets, I->second.Landing) &&
                 !MsvcInvokes.count(&T))
        Calls.push_back(&I->second);
    }
  };
  Visit(Visit, CurrentFunc->Body[Index].Body);
}

// These steps cannot introduce another owner of a break.
static bool isItaniumStep(const HighStmt &T) {
  return T.Kind == StmtKind::Assign || T.Kind == StmtKind::Store ||
         T.Kind == StmtKind::Call || T.Kind == StmtKind::Nop ||
         (T.Kind == StmtKind::Block && T.Body.empty());
}

// Only use braces that were actually printed. A guard can put the
// other arm in the enclosing scope, alongside later call records.
void HighCWriter::writeBracedBody(const std::vector<HighStmt> &Stmts,
                                  int Indent) {
  if (!ItaniumInvokes.empty() && MsvcInvokes.empty()) {
    ItaniumInvoke *Last = nullptr;
    auto Flat = [&](const HighStmt &T, bool Nested) {
      if (!T.IsPhiCopy)
        return isItaniumStep(T) || T.Kind == StmtKind::Return ||
               T.Kind == StmtKind::Goto || T.Kind == StmtKind::Break ||
               T.Kind == StmtKind::Continue;
      // With no interior entry or deferred continuation, an ordinary
      // copy stays after the failure guard in the same arm. For a copy
      // in a second choice also require a private terminating failure.
      if (Last->NormalExit || !Last->Landing || T.Kind != StmtKind::Assign ||
          !T.Val ||
          (T.Val->Kind != ExprKind::Var && T.Val->Kind != ExprKind::Const))
        return false;
      if (!Nested)
        return true;
      const auto Pad = ItaniumRelays.find(Last->Landing);
      return Pad != ItaniumRelays.end() && Pad->second.Calls == 1 &&
             isNoReturnCallStmt(Pad->second.Body.back());
    };
    auto Local = [&](const HighStmt &T) {
      return Flat(T, /*Nested=*/true) && !isLabelAddress(T.Addr) &&
             !ItaniumInvokes.count(&T);
    };
    bool Entry = false;
    for (const auto &S : Stmts) {
      // A label may mark an empty anchor just before the record.
      // A visible store or ordinary call already supplies its statement.
      if (isLabelAddress(S.Addr)) {
        Last = nullptr;
        Entry = true;
      }
      if (Entry) {
        if ((S.Kind == StmtKind::Store || S.Kind == StmtKind::Call) &&
            !ItaniumInvokes.count(&S) && !stmtHiddenFromC(S) &&
            !stmtSuppressedAsDead(S))
          Entry = false;
        continue;
      }
      // A guard on the remaining work can use these braces too.
      // Neither arm may introduce an entry or a call record.
      if (auto I = ItaniumInvokes.find(&S); I != ItaniumInvokes.end()) {
        // A preceding call also fits in this arm, but the next
        // record needs its own names. A label above ends the search.
        if (Last)
          Last->RecordScope = ItaniumInvoke::Scope::Named;
        Last = &I->second;
      } else if (Last && !Flat(S, /*Nested=*/false) &&
                 (S.IsPhiCopy ||
                  (S.Kind != StmtKind::If && S.Kind != StmtKind::IfElse) ||
                  !llvm::all_of(S.Body, Local) ||
                  !llvm::all_of(S.ElseBody, Local)))
        Last = nullptr;
    }
    if (Last && !MemoryIdentifiers.holds("neverd_eh_call") &&
        !MemoryIdentifiers.holds("neverd_eh_exception") &&
        !MemoryIdentifiers.holds("neverd_eh_selector"))
      Last->RecordScope = ItaniumInvoke::Scope::Last;
  }
  writeStmtsIsolated(Stmts, Indent);
}

// A call-site row can cover code in its own cleanup. Only an actual
// failure edge to the label just defined retries the whole prefix.
// Keep the label outside the loop and the success path after it.
bool HighCWriter::tryWriteItaniumRetry(size_t &Index, int Indent) {
  const auto &Body = CurrentFunc->Body;
  const va_t Entry = Body[Index].Addr;
  if (GoLowered || !LandingPadLabels.count(Entry))
    return false;
  for (size_t J = Index; J < Body.size(); ++J) {
    const auto &T = Body[J];
    if (!isItaniumStep(T) || T.AbnormalExit || T.LeavesTry ||
        (J != Index && isLabelAddress(T.Addr)) || isNoReturnCallStmt(T))
      return false;
    auto I = ItaniumInvokes.find(&T);
    if (I == ItaniumInvokes.end())
      continue;
    auto &Invoke = I->second;
    if (Invoke.Landing != Entry || Invoke.NormalExit || MsvcInvokes.count(&T) ||
        stmtHiddenFromC(T) || stmtSuppressedAsDead(T))
      return false;
    ItaniumExit Retry{Body, 0, 0, ItaniumExit::OnSuccess};
    llvm::SaveAndRestore Scope(Invoke.NormalExit, &Retry);
    emitIndent(Indent);
    OS << "while (1) {\n";
    // A hidden anchor has already contributed its label.
    const bool Skip =
        stmtSuppressedAsDead(Body[Index]) || stmtHiddenFromC(Body[Index]);
    writeStmts(Body, Indent + 1, J + 1, Skip ? Index + 1 : Index);
    if (!Retry.Printed)
      refuse("the retrying cleanup did not emit its bridge");
    emitIndent(Indent);
    OS << "}\n";
    Index = J;
    return true;
  }
  return false;
}

void HighCWriter::writeItaniumLandingValues(int Indent, llvm::StringRef Object,
                                            llvm::StringRef Selector) {
  if (ItaniumException) {
    emitIndent(Indent);
    // The exception's pointer converts to the variable's type as an
    // assignment converts it. The code may pass it on as a record's
    // `this` (an empty class's destructor at -O2 takes whatever X0
    // holds), which declares the variable that record's pointer: an
    // object pointer takes the void pointer as it is.
    const std::string Name = varName(*ItaniumException);
    const TypeRef Declared = declaredTypeNamed(Name);
    OS << Name << " = ";
    if (!Declared || Declared->Kind != NdTypeKind::Ptr)
      OS << "(intptr_t)";
    else if (Declared->Pointee && Declared->Pointee->Kind == NdTypeKind::Func)
      OS << "(" << typeToC(Declared) << ")";
    OS << Object << ";\n";
  }
  if (ItaniumSelector) {
    emitIndent(Indent);
    OS << varName(*ItaniumSelector) << " = " << Selector << ";\n";
  }
}

static bool isItaniumScalarCopy(const HighStmt &S) {
  return S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var &&
         S.Val &&
         (S.Val->Kind == ExprKind::Var || S.Val->Kind == ExprKind::Const);
}

// Distinct landing labels can denote the same cleanup. Establish that
// once, on the statement list that owns them. This does not change the
// action table, the actual pad passed to the runtime or the labels printed.
void HighCWriter::collectItaniumRunTargets() {
  if (!MsvcInvokes.empty() || ItaniumPads.empty())
    return;
  struct Entry {
    const HighStmt *First = nullptr;
    va_t To = 0;
    size_t Calls = 0;
  };
  llvm::DenseMap<va_t, Entry> Entries;
  Entries.reserve(ItaniumPads.size());
  for (const auto &Pad : ItaniumPads)
    if (Pad.Landing)
      Entries.try_emplace(Pad.Landing);
  // A single call can still have a private terminal cleanup, e.g.
  // in one arm of a choice. Leave labelled continuations and shared
  // entries to the existing normal-exit planner.
  if (Entries.empty() || (Entries.size() == 1 && (ItaniumInvokes.size() != 1 ||
                                                  !GotoTargetUses.empty())))
    return;
  const auto &Body = CurrentFunc->Body;
  // A label belongs to its first occurrence. A nested entry, even an
  // empty one, cannot be resolved by looking at the outer list.
  auto Notice = [&](va_t A, const HighStmt &S) {
    auto I = Entries.find(A);
    if (I != Entries.end() && !I->second.First)
      I->second.First = &S;
  };
  walkStmts(Body, [&](const HighStmt &S) {
    Notice(S.Addr, S);
    if (S.Kind == StmtKind::While)
      Notice(S.LoopHeaderAddr, S);
  });
  auto Ordinary = [&](const HighStmt &S) {
    return !S.AbnormalExit && !S.LeavesTry && !BitFieldStatements.count(&S) &&
           S.CxxContinuationReturnTargets.empty() && !SEHLandings.count(&S) &&
           !SEHLandingsBehind.count(&S);
  };
  // An arm can contain two landings of its own. Never use the
  // next action of the parent or of the other arm as their target.
  auto Resolve = [&](auto &&Self, llvm::ArrayRef<HighStmt> List) -> void {
    va_t To = 0;
    for (const auto &S : llvm::reverse(List)) {
      const bool Plain = Ordinary(S);
      if (Plain && (S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse)) {
        Self(Self, S.Body);
        Self(Self, S.ElseBody);
      }
      if (Plain && S.Kind == StmtKind::Goto && isLabelAddress(S.GotoTarget) &&
          !isFallthroughTryExit(S) && !stmtHiddenFromC(S) &&
          !stmtSuppressedAsDead(S))
        To = S.GotoTarget;
      else if (!Plain || (S.Kind != StmtKind::Nop &&
                          (S.Kind != StmtKind::Block || !S.Body.empty())))
        To = 0;
      auto I = Entries.find(S.Addr);
      if (I == Entries.end() || I->second.First != &S)
        continue;
      if (!To)
        To = S.Addr;
      I->second.To = To;
    }
  };
  Resolve(Resolve, Body);
  for (auto &Pair : ItaniumInvokes) {
    auto &Site = Pair.second;
    auto I = Entries.find(Site.Landing);
    if (I != Entries.end()) {
      ++I->second.Calls;
      if (I->second.To)
        Site.RunTarget = I->second.To;
    }
  }

  // Clause targets have already been reserved before LandingPadLabels.
  // Ordinary jumps are recorded separately in GotoTargetUses.
  // Require no fallthrough and no interior entry. A short terminal
  // cleanup can move only when one failure arm accounts for every
  // bridge. Never move a shared prefix or copy a cleanup.
  for (size_t I = 1; I < Body.size(); ++I) {
    const auto &Start = Body[I];
    const auto Here = Entries.find(Start.Addr);
    if (Here == Entries.end() || Here->second.First != &Start ||
        !Here->second.Calls || GotoTargetUses.count(Start.Addr) ||
        !LandingPadLabels.count(Start.Addr) ||
        CatchContinuationLabels.count(Start.Addr))
      continue;
    const auto &Prev = Body[I - 1];
    // A nonreturning call also closes the previous path. Only a
    // single bridge may take a landing after such a call. For a
    // group, keep the handlers in order at a direct transfer.
    if ((Prev.Kind != StmtKind::Return && Prev.Kind != StmtKind::Goto &&
         (Here->second.Calls != 1 || !isNoReturnCallStmt(Prev))) ||
        !Ordinary(Prev) || ItaniumInvokes.count(&Prev) ||
        stmtHiddenFromC(Prev) || stmtSuppressedAsDead(Prev) ||
        (Prev.Kind == StmtKind::Goto && isFallthroughTryExit(Prev)))
      continue;
    bool Copies = false;
    size_t Actions = 0;
    bool TerminalOnly = false;
    const HighExpr *Saved = nullptr;
    bool SavedSelector = false;
    for (size_t J = I; J < Body.size(); ++J) {
      const auto &S = Body[J];
      if (!Ordinary(S) || ItaniumInvokes.count(&S) ||
          (S.Addr != Start.Addr && isLabelAddress(S.Addr)))
        break;
      if ((S.Kind == StmtKind::Nop ||
           (S.Kind == StmtKind::Block && S.Body.empty())) &&
          stmtHiddenFromC(S))
        continue;
      if (isItaniumScalarCopy(S)) {
        // The terminal call can use a copy already folded into its
        // arguments. As in writeStmts, never emit the folded lvalue.
        if (stmtSuppressedAsDead(S) || stmtHiddenFromC(S)) {
          const auto Value = ValueForward.find(varName(S.Dst->Var));
          if (!isHiddenCopyForwardAssign(S) &&
              (Value == ValueForward.end() || Value->second != S.Val.get()))
            break;
          TerminalOnly = true;
        }
        if (Actions && !S.IsPhiCopy)
          TerminalOnly = true;
        Copies = true;
        continue;
      }
      if (stmtSuppressedAsDead(S) || stmtHiddenFromC(S))
        break;
      // A private cleanup can save its incoming exception before a
      // destructor and reload it afterwards. Keep the actual store and
      // load: the destructor can alias the slot. Matching addresses
      // limit the shape, not the value the load will see.
      if (!Actions && S.Kind == StmtKind::Store && S.StoreAddr && S.StoreVal &&
          S.MemoryOrdering == NdMemoryOrdering::None &&
          S.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
          !highCExpressionHasEffect(*S.StoreAddr)) {
        const auto *Value = unwrapIntegerView(S.StoreVal.get());
        if (!Value || Value->Kind != ExprKind::Var)
          break;
        if (!Saved && Value->Var.Kind == MedVar::EHException)
          Saved = S.StoreAddr.get();
        else if (Saved && !SavedSelector &&
                 Value->Var.Kind == MedVar::EHSelector)
          SavedSelector = true;
        else
          break;
        TerminalOnly = true;
        continue;
      }
      if (Saved && Actions && S.Kind == StmtKind::Assign && S.Dst &&
          S.Dst->Kind == ExprKind::Var && S.Val) {
        const auto *Load = unwrapIntegerView(S.Val.get());
        if (Load && Load->Kind == ExprKind::Load &&
            Load->MemoryOrdering == NdMemoryOrdering::None &&
            Load->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            Load->Operands.size() == 1 && Load->Operands[0] &&
            Saved->structuralEq(*Load->Operands[0])) {
          Saved = nullptr;
          continue;
        }
      }
      // A landing PHI can extend the selector or clear availability.
      // Unlike a forwarded value, the visible assignment still prints
      // before the relay's outgoing jump, including its known bit.
      if (S.Kind == StmtKind::Assign && S.IsPhiCopy && S.Dst &&
          S.Dst->Kind == ExprKind::Var && S.Val) {
        const auto *Value = unwrapIntegerView(S.Val.get());
        if (Value &&
            (Value->Kind == ExprKind::Var || Value->Kind == ExprKind::Undef)) {
          Copies = true;
          continue;
        }
      }
      // A call with a discarded primary result can still be
      // an assignment in HighIR. Do not move a live definition.
      if ((S.Kind == StmtKind::Call && S.CallExpr) ||
          (S.Kind == StmtKind::Assign && S.Dst &&
           S.Dst->Kind == ExprKind::Var && S.Val &&
           S.Val->Kind == ExprKind::Call)) {
        if (!isNoReturnCallStmt(S)) {
          if (Actions == limits::backend::kHighCItaniumPrivateActions ||
              (S.Kind == StmtKind::Assign &&
               !Analysis.OmittedCallResults.count(&S)))
            break;
          // Before jumping to the shared tail, allow just one
          // cleanup action followed by its outgoing PHI copies.
          // Keep mixed computation and longer prefixes detached.
          if (Actions || Copies)
            TerminalOnly = true;
          ++Actions;
          continue;
        }
      } else if (S.Kind != StmtKind::Goto || Here->second.Calls != 1 ||
                 !Copies || TerminalOnly || S.GotoTarget == Start.Addr ||
                 !isLabelAddress(S.GotoTarget) || isFallthroughTryExit(S) ||
                 (J + 1 < Body.size() && Body[J + 1].Addr == S.GotoTarget)) {
        break;
      }
      if (Saved)
        break;
      if (J + 1 == Body.size() ||
          (Body[J + 1].Addr != Start.Addr && isLabelAddress(Body[J + 1].Addr)))
        ItaniumRelays[Start.Addr] = {
            llvm::ArrayRef<HighStmt>(Body).slice(I, J - I + 1),
            Here->second.Calls};
      break;
    }
  }
}

bool HighCWriter::tryWriteItaniumRelay(va_t Target, size_t Calls, int Indent) {
  const auto Pad = ItaniumRelays.find(Target);
  if (Pad == ItaniumRelays.end() || Pad->second.Calls != Calls ||
      EmittedLabels.count(Target) || !LeaveTargets.empty() ||
      InCxxCleanupBody || InEHClauseBody)
    return false;
  auto &Relay = Pad->second;
  // A simple copy just retargets the jump in this arm. A call or
  // a selector with its own availability bit can take several lines.
  if (Indent - 1 > limits::backend::kHighCItaniumPrivateDepth &&
      llvm::any_of(Relay.Body, [](const HighStmt &T) {
        return T.Kind == StmtKind::Call ||
               (T.Kind == StmtKind::Assign && !isItaniumScalarCopy(T));
      }))
    return false;
  // Neither the successful continuation nor this one may use
  // the other's catch bindings or proved flags.
  llvm::SaveAndRestore Ptrs(ReachingCatchPtrs);
  llvm::SaveAndRestore Fields(ReachingCatchFields);
  llvm::SaveAndRestore Proved(DeferredFlagConstants);
  ReachingCatchPtrs.clear();
  ReachingCatchFields.clear();
  DeferredFlagConstants.clear();
  // The landing still belongs to the function, not to the
  // call whose failure placed its steps here.
  llvm::SaveAndRestore<va_t> Origin(EmittingAddr, 0);
  for (const auto &T : Relay.Body)
    if (T.Kind == StmtKind::Goto || T.Kind == StmtKind::Call ||
        T.Kind == StmtKind::Store ||
        (T.Kind == StmtKind::Assign && !stmtHiddenFromC(T)))
      writeStmt(T, Indent);
  Relay.Printed = true;
  return true;
}

// Calls to the same out-of-line pad need not repeat the transfer after
// every record. Each record is reached only after the previous success.
// The bridge's actual return, not an inferred property of the exception
// object, selects the common failure edge.
bool HighCWriter::tryWriteItaniumRun(const std::vector<HighStmt> &Body,
                                     size_t &Index, size_t End, int Indent) {
  const auto &First = Body[Index];
  const bool Choice = First.Kind == StmtKind::IfElse;
  const bool Optional = First.Kind == StmtKind::If && First.ElseBody.empty() &&
                        ItaniumException && ItaniumSelector && Index + 1 < End;
  const auto Start = ItaniumInvokes.find(&First);
  if (GoLowered || (!Choice && !Optional && Start == ItaniumInvokes.end()))
    return false;
  if (Start != ItaniumInvokes.end() && Start->second.NormalExit) {
    // A choice may have put this arm's PHI copies in its result
    // guard. This call, not the outer list, now owns the suffix.
    const auto &Tail = *Start->second.NormalExit;
    if (!Tail.Shared || Tail.Leave != ItaniumExit::Neither ||
        &Tail.Statements != &Body || Tail.Begin != Index + 1 ||
        Tail.Begin == End || Tail.End != End)
      return false;
    writeStmt(First, Indent);
    Index = End - 1;
    return true;
  }
  // Two calls to the same earlier pad have no fallthrough to reserve.
  // Keep both original records and the jump; share only the failure arm.
  const bool Earlier =
      !Choice && !Optional && EmittedLabels.count(Start->second.Landing);
  llvm::SmallVector<ItaniumInvoke *, 4> Run;
  size_t Last = Index;
  auto SingleEntry = [&](const HighStmt &T) {
    return !T.AbnormalExit && !T.LeavesTry && !isLabelAddress(T.Addr) &&
           T.CxxContinuationReturnTargets.empty() && !SEHLandings.count(&T) &&
           !SEHLandingsBehind.count(&T);
  };
  size_t Steps = 0, Gap = 0;
  auto Include = [&](const HighStmt &T) {
    if (!SingleEntry(T) || !isItaniumStep(T) || isNoReturnCallStmt(T))
      return false;
    auto C = ItaniumInvokes.find(&T);
    if (C == ItaniumInvokes.end()) {
      // Distance is about the work the reader sees. Hidden anchors
      // still take part in the single-entry check above.
      if (!Choice && Steps <= limits::backend::kHighCItaniumPairGap &&
          !stmtHiddenFromC(T) && !stmtSuppressedAsDead(T))
        ++Steps;
      return true;
    }
    auto &Site = C->second;
    if (!Site.Landing || Site.NormalExit || MsvcInvokes.count(&T) ||
        (Earlier ? Site.Landing != Start->second.Landing
                 : EmittedLabels.count(Site.Landing)) ||
        stmtHiddenFromC(T) || stmtSuppressedAsDead(T) ||
        (!Run.empty() && Run.front()->RunTarget != Site.RunTarget))
      return false;
    Run.push_back(&Site);
    return true;
  };
  if (Choice || Optional) {
    auto Test = [&](const HighStmt &T) {
      return T.Cond && ElseIf != &T && FinallyTest != &T && SingleEntry(T) &&
             !BitFieldStatements.count(&T);
    };
    // Each arm ends with one call. A returning call can feed the
    // join through copies, but only after the bridge reports success.
    llvm::SmallVector<std::pair<ItaniumInvoke *, ItaniumExit>, 3> Tails;
    auto EndsInCall = [&](const auto &Arm) {
      size_t Stop = Arm.size();
      while (Choice && Stop && Arm[Stop - 1].Kind == StmtKind::Assign &&
             Arm[Stop - 1].IsPhiCopy && !ItaniumInvokes.count(&Arm[Stop - 1]))
        --Stop;
      const size_t Before = Run.size();
      if (!Stop || !ItaniumInvokes.count(&Arm[Stop - 1]) ||
          !llvm::all_of(Arm, Include) || Run.size() != Before + 1)
        return false;
      if (Stop < Arm.size()) {
        if (!Run.back()->Result)
          return false;
        Tails.emplace_back(Run.back(), ItaniumExit{Arm, Stop, Arm.size(),
                                                   ItaniumExit::Neither});
      }
      return true;
    };
    if (!MsvcInvokes.empty() || !Test(First) || !EndsInCall(First.Body))
      return false;
    if (Choice) {
      // One more alternative needs no extra level or initial status.
      const auto &Other = First.ElseBody;
      if (Other.size() == 1 && Other.front().Kind == StmtKind::IfElse) {
        const auto &Inner = Other.front();
        if (!Test(Inner) || !EndsInCall(Inner.Body) ||
            !EndsInCall(Inner.ElseBody))
          return false;
      } else if (!EndsInCall(Other)) {
        return false;
      }
      writeItaniumRun(Run, Indent, Run.front()->Landing, ItaniumRun::Choice,
                      [&] {
                        for (auto &[Site, Tail] : Tails) {
                          Tail.Shared = Site->NormalExit->Shared;
                          Site->NormalExit = &Tail;
                        }
                        writeStmt(First, Indent);
                      });
      return true;
    }
    // With one optional call, keep its guard at the original depth.
    // The skipped path still reaches the unconditional call. Sharing
    // both landing values pays for the initial success status; avoid
    // nesting a second result guard to do so.
    while (Run.size() == 1)
      if (++Last == End || !Include(Body[Last]) ||
          Steps > limits::backend::kHighCItaniumPairGap)
        return false;
    if (Run.front()->Result || Run.back()->Result)
      return false;
    writeItaniumRun(Run, Indent, Run.front()->Landing, ItaniumRun::Choice, [&] {
      const auto &Status = Run.front()->NormalExit->Shared->Status;
      emitIndent(Indent);
      OS << Status << " = 0;\n";
      writeStmt(First, Indent);
      emitIndent(Indent);
      OS << "if (!" << Status << ") {\n";
      writeStmts(Body, Indent + 1, Last + 1, Index + 1);
      emitIndent(Indent);
      OS << "}\n";
    });
    Index = Last;
    return true;
  }
  auto IncludeArm = [&](const auto &Arm) {
    const size_t Before = Run.size();
    // A short ordinary arm can skip the next call. It still
    // needs a single entrance and cannot leave the group. On that
    // arm the preceding bridge has already reported success.
    return Arm.empty() || (llvm::all_of(Arm, Include) &&
                           ((Arm.size() == 1 && Run.size() > Before) ||
                            Steps <= limits::backend::kHighCItaniumPairGap));
  };
  for (size_t I = Index; I < End; ++I) {
    const auto &T = Body[I];
    const size_t Before = Run.size();
    if (Earlier && (Before == 2 || !isItaniumStep(T)))
      break;
    // A branch can't capture a break. If it skips every call, the
    // unconditional first one already reported success. Keep or
    // reject both arms together: they share exactly one failure.
    if (Before && (T.Kind == StmtKind::If || T.Kind == StmtKind::IfElse)) {
      if (!T.Cond || !SingleEntry(T) || BitFieldStatements.count(&T) ||
          (T.Kind == StmtKind::If && !T.ElseBody.empty()) ||
          !IncludeArm(T.Body) || !IncludeArm(T.ElseBody) ||
          Run.size() == Before) {
        Run.resize(Before);
        break;
      }
    } else if (!Include(T)) {
      break;
    }
    if (Run.size() > Before) {
      Last = I;
      Gap = Steps;
    }
  }
  // With one result to protect, the consumer can stay next
  // to the copy in the success arm. A conditional consumer that
  // ends its arm can fall straight into the common status test.
  // A skipped consumer leaves the first call's success intact.
  auto EndsPair = [&] {
    const auto &End = Body[Last];
    if (ItaniumInvokes.count(&End)) {
      if (Run.front()->Result)
        return !Run.back()->Result || !ItaniumSelector;
      // A plain call needs no second result guard.
      return End.Kind == StmtKind::Call ||
             Analysis.OmittedCallResults.count(&End);
    }
    // Do not nest another result guard under a conditional call
    // or run a suffix of that arm on failure.
    auto LastCall = [&](const auto &Arm) {
      return !Arm.empty() && ItaniumInvokes.count(&Arm.back());
    };
    return !Run.back()->Result &&
           (LastCall(End.Body) || LastCall(End.ElseBody));
  };
  if (Run.size() < 2)
    return false;
  if (Run.size() == 2) {
    if (!ItaniumException || Gap > limits::backend::kHighCItaniumPairGap)
      return false;
    if (Earlier || EndsPair()) {
      ItaniumExit Next{Body, Index + 1, Last + 1, ItaniumExit::Neither};
      writeItaniumRun(Run, Indent, Run.front()->Landing, ItaniumRun::Choice,
                      [&] {
                        Next.Shared = Run.front()->NormalExit->Shared;
                        Run.front()->NormalExit = &Next;
                        writeStmts(Body, Indent, Index + 1, Index);
                      });
      Index = Last;
      return true;
    }
    // A final, unconditional result copy can follow a short break
    // on failure, even for an object-only cleanup. Do not indent
    // another branch just to share one landing assignment.
    if (!ItaniumSelector && !ItaniumInvokes.count(&Body[Last]))
      return false;
  }
  // Normal control flow already reaches the common test from the
  // final statement of each arm. Keep earlier failure edges and any
  // failure edge needed to skip a result assignment.
  ItaniumExit Tail{Body, 0, 0, ItaniumExit::BeforeResult};
  auto Write = [&] {
    Tail.Shared = Run.front()->NormalExit->Shared;
    auto Finish = [&](const HighStmt &T) {
      if (auto It = ItaniumInvokes.find(&T); It != ItaniumInvokes.end())
        It->second.NormalExit = &Tail;
    };
    const auto &End = Body[Last];
    if (End.Kind == StmtKind::If || End.Kind == StmtKind::IfElse) {
      if (!End.Body.empty())
        Finish(End.Body.back());
      if (!End.ElseBody.empty())
        Finish(End.ElseBody.back());
    } else {
      Finish(End);
    }
    writeStmts(Body, Indent + 1, Last + 1, Index);
  };
  writeItaniumRun(Run, Indent, Run.front()->Landing, ItaniumRun::Sequence,
                  Write);
  Index = Last;
  return true;
}

HighCWriter::ItaniumLanding
HighCWriter::writeItaniumLandingVariables(int Indent, bool Returns) {
  const ItaniumLanding Landing{
      Returns ? "" : MemoryIdentifiers.allocate("eh_landed"),
      MemoryIdentifiers.allocate("eh_object"),
      MemoryIdentifiers.allocate("eh_kind")};
  if (!Returns) {
    emitIndent(Indent);
    OS << "uint32_t " << Landing.Status << ";\n";
  }
  emitIndent(Indent);
  OS << "void *" << Landing.Object << ";\n";
  emitIndent(Indent);
  OS << "intptr_t " << Landing.Selector << ";\n";
  return Landing;
}

void HighCWriter::writeItaniumRun(llvm::ArrayRef<ItaniumInvoke *> Run,
                                  int Indent, va_t Target, ItaniumRun Kind,
                                  llvm::function_ref<void()> Write) {
  const bool Returns = Kind == ItaniumRun::Returns;
  const bool Choice = Kind == ItaniumRun::Choice;
  ItaniumExit Exit{CurrentFunc->Body, 0, 0,
                   Choice ? ItaniumExit::Neither : ItaniumExit::OnFailure};
  const auto Landing = writeItaniumLandingVariables(Indent, Returns);
  Exit.Shared = &Landing;
  for (auto *Call : Run)
    Call->NormalExit = &Exit;
  llvm::scope_exit Clear([&] {
    for (auto *Call : Run)
      Call->NormalExit = nullptr;
  });
  if (Choice) {
    Write();
  } else {
    emitIndent(Indent);
    OS << "do {\n";
    Write();
    emitIndent(Indent);
    OS << "} while (0);\n";
  }
  if (Returns)
    return writeItaniumLandingValues(Indent, Landing.Object, Landing.Selector);
  emitIndent(Indent);
  OS << "if (" << Landing.Status << ") {\n";
  writeItaniumLandingValues(Indent + 1, Landing.Object, Landing.Selector);
  // A common continuation does not imply a common entry: different
  // landings may supply their own values before joining.
  if (Target && (!llvm::all_of(Run, [&](const ItaniumInvoke *Site) {
        return Site->Landing == Target;
      }) || !tryWriteItaniumRelay(Target, Run.size(), Indent + 1))) {
    emitIndent(Indent + 1);
    OS << "goto L_" << llvm::utohexstr(Target) << ";\n";
  }
  emitIndent(Indent);
  OS << "}\n";
}

// Keep the original statements: their identities own their observations,
// variable bindings and visibility decisions. Never move a pad into a
// call record, or step across another possible entry.
bool HighCWriter::tryWriteItaniumExit(const std::vector<HighStmt> &Body,
                                      size_t &Index, size_t End, int Indent,
                                      size_t &NextGroup) {
  const auto &S = Body[Index];
  llvm::SmallVector<ItaniumInvoke *, 2> Calls;
  auto WithExit = [&](ItaniumExit &Exit, auto Write) {
    for (auto *I : Calls)
      I->NormalExit = &Exit;
    llvm::scope_exit Clear([&] {
      for (auto *I : Calls)
        I->NormalExit = nullptr;
    });
    Write();
  };

  // Different unwind rows can name consecutive empty anchors. A jump
  // from one of them to the following code is also just an anchor, but
  // only if it skips no work and does not refer to an earlier label.
  auto ForwardPad = [&](size_t J) {
    std::vector<va_t> Targets;
    const auto &T = Body[J];
    if (T.Kind == StmtKind::Goto && LandingPadLabels.count(T.Addr) &&
        T.GotoTarget && T.GotoTarget != InvalidVA && !T.AbnormalExit &&
        !T.LeavesTry && !GoLowered) {
      Targets = tryLeaveTargets(Body, J);
      if (!llvm::is_contained(Targets, T.GotoTarget))
        Targets.clear();
    }
    return Targets;
  };
  if (S.Kind == StmtKind::Goto && End == Body.size() &&
      !ForwardPad(Index).empty()) {
    writeMappedStmt(S, [&] {
      emitIndent(Indent);
      OS << ";\n";
    });
    return true;
  }

  if (S.Kind == StmtKind::While && End == Body.size()) {
    collectItaniumLoopExits(Index, Calls);
    if (Calls.empty())
      return false;
    ItaniumExit Exit{Body, 0, 0, ItaniumExit::OnFailure};
    const llvm::SaveAndRestore Broken(ItaniumBreakLoop, &S);
    WithExit(Exit, [&] { writeStmt(S, Indent); });
    return true;
  }

  auto SingleEntry = [&](const HighStmt &T, bool StartsPad = false) {
    return (StartsPad || !isLabelAddress(T.Addr)) && !T.AbnormalExit &&
           !T.LeavesTry;
  };
  auto Straight = [&](const HighStmt &T, bool StartsPad = false) {
    return SingleEntry(T, StartsPad) &&
           (isItaniumStep(T) || T.Kind == StmtKind::Return);
  };
  // A guard may return on one outcome and stop the process on the
  // other, in either order. A labelled return is another entry.
  auto PlainGuard = [&](const HighStmt &T) {
    return T.Kind == StmtKind::If && T.Cond && SingleEntry(T) &&
           T.ElseBody.empty() && T.Body.size() == 1;
  };
  auto StopCheck = [&](const HighStmt &T) {
    if (!PlainGuard(T))
      return false;
    const auto &Exit = T.Body.front();
    return Straight(Exit) && !ItaniumInvokes.count(&Exit) &&
           (isNoReturnCallStmt(Exit) ||
            (Exit.Kind == StmtKind::Return &&
             Exit.CxxContinuationReturnTargets.empty()));
  };
  auto Ends = [&](const HighStmt &T) {
    return T.Kind == StmtKind::Return || isNoReturnCallStmt(T);
  };
  const bool Try = S.Kind == StmtKind::ItaniumTry && !S.Body.empty();
  size_t LastSite = Index;
  va_t PreviousPad = 0;
  auto IncludeSite = [&](const HighStmt &T, size_t J, bool Group) {
    auto Site = ItaniumInvokes.find(&T);
    if (Site == ItaniumInvokes.end())
      return true;
    const va_t To = Site->second.Landing;
    if (!Group || !To || Site->second.NormalExit || EmittedLabels.count(To) ||
        MsvcInvokes.count(&T) || stmtHiddenFromC(T) || stmtSuppressedAsDead(T))
      return false;
    // On failure retry at the last change of pad. A change within
    // the leading statement still leaves the entire suffix eligible.
    if (!Calls.empty() && To != Calls.back()->Landing) {
      NextGroup = std::max(LastSite, Index + 1);
      PreviousPad = LastSite > Index ? Calls.back()->Landing : 0;
    }
    LastSite = J;
    Calls.push_back(&Site->second);
    return true;
  };
  const bool CanGroup =
      !Try && !GoLowered && End == Body.size() && Index >= NextGroup;
  // An if does not own a break. Neither a loop, switch nor a second
  // entry can sit between the call and the cleanup it leaves for.
  auto EachArm = [&](const HighStmt &T, auto Visit) {
    if ((T.Kind != StmtKind::If && T.Kind != StmtKind::IfElse) || !T.Cond ||
        !SingleEntry(T) || BitFieldStatements.count(&T))
      return false;
    for (const auto *Arm : {&T.Body, &T.ElseBody})
      for (const auto &U : *Arm)
        if (!U.CxxContinuationReturnTargets.empty() ||
            (Ends(U) && &U != &Arm->back()) || !Visit(U))
          return false;
    return true;
  };
  auto IncludeArms = [&](const HighStmt &T, size_t J) {
    auto Step = [&](const HighStmt &U) {
      return Straight(U) && IncludeSite(U, J, true);
    };
    // Accept an arm that includes a guarded step. Do not wrap an
    // arbitrarily deep tree of tests in another level of control.
    return EachArm(T, [&](const HighStmt &U) {
      if (U.Kind == StmtKind::If || U.Kind == StmtKind::IfElse)
        return EachArm(U, Step);
      return Step(U);
    });
  };
  // A conditional may itself start the group. A lone bridge still
  // uses the plain guard below, without an extra break scope.
  const bool Leading = CanGroup && IncludeArms(S, Index) && Calls.size() > 1;
  if (!Leading)
    Calls.clear();
  const bool Guard = !Leading && S.Kind == StmtKind::If && S.Cond &&
                     S.ElseBody.empty() && !S.AbnormalExit && !S.LeavesTry &&
                     !GoLowered && !BitFieldStatements.count(&S);
  size_t First = 0;
  if (Guard) {
    // The selected arm must have a single entry and a single bridge.
    for (; First < S.Body.size(); ++First) {
      const auto &T = S.Body[First];
      if (StopCheck(T))
        continue;
      if (!Straight(T))
        return false;
      if (ItaniumInvokes.count(&T))
        break;
      if (Ends(T))
        return false;
    }
    if (First == S.Body.size() || stmtHiddenFromC(S.Body[First]) ||
        stmtSuppressedAsDead(S.Body[First]))
      return false;
  }
  const auto *Call = Guard ? &S.Body[First] : Try ? &S.Body.front() : &S;
  bool OnlyUnwind = false;
  if (!Leading) {
    const auto It = ItaniumInvokes.find(Call);
    if (It == ItaniumInvokes.end() || MsvcInvokes.count(Call) ||
        It->second.NormalExit)
      return false;
    OnlyUnwind = Guard && First + 1 == S.Body.size() &&
                 Call->Kind != StmtKind::Return &&
                 isNoreturnCallExpr(*itaniumStatementCall(*Call));
    if (!OnlyUnwind && Ends(*Call))
      return false;
    Calls.push_back(&It->second);
  }
  const va_t Landing = Calls.front()->Landing;
  if (!Landing)
    return false;
  if (EmittedLabels.count(Landing))
    return !Leading && !Guard && !Try &&
           tryWriteItaniumRun(Body, Index, End, Indent);
  // The normal continuation may already jump over the pad. Keep
  // that jump and any guarded exit to the very same continuation.
  // Only the failure edges can become breaks to the adjacent pad.
  auto NormalJump = [&](const HighStmt &T) {
    return T.Kind == StmtKind::Goto && SingleEntry(T) &&
           isLabelAddress(T.GotoTarget) && !EmittedLabels.count(T.GotoTarget) &&
           !LandingPadLabels.count(T.GotoTarget) && !isFallthroughTryExit(T) &&
           !stmtHiddenFromC(T) && !stmtSuppressedAsDead(T);
  };
  const bool TryScope = Try && S.Body.size() > 1;
  const bool SkipsPad =
      TryScope && !GoLowered && Index + 1 < End && NormalJump(Body[Index + 1]);
  if (TryScope) {
    // The try already owns a scope around the call and its success
    // work, even if no second call needs to leave for the same pad.
    for (const auto &T : llvm::drop_begin(S.Body)) {
      if (T.Kind == StmtKind::If || T.Kind == StmtKind::IfElse) {
        if (SkipsPad && PlainGuard(T) && !BitFieldStatements.count(&T) &&
            NormalJump(T.Body.front()) &&
            T.Body.front().GotoTarget == Body[Index + 1].GotoTarget)
          continue;
        // A protected arm can break out of the try just like a call
        // in the sequence. Do not extend the scope over unrelated
        // control flow. Check the landing labels together below.
        const size_t Before = Calls.size();
        if (!IncludeArms(T, Index) || Calls.size() == Before)
          return false;
        continue;
      }
      if (!Straight(T) || Ends(T) || !IncludeSite(T, Index, true))
        return false;
    }
  }
  // A second, exceptional entry can make a shared return look like
  // an infinite loop. If the header stops on both outcomes, only
  // the pad reaches the latch, and does so just once.
  auto LandingTail = [&](const HighStmt &Loop) -> size_t {
    if (Loop.Kind != StmtKind::While || Loop.Cond || Loop.LoopHeaderAddr ||
        !SingleEntry(Loop) || Loop.Body.empty() ||
        Loop.Body.back().Kind != StmtKind::Continue ||
        !SingleEntry(Loop.Body.back()))
      return 0;
    const auto &List = Loop.Body;
    size_t I = 0;
    while (I < List.size() && SingleEntry(List[I]) &&
           (List[I].Kind == StmtKind::Nop ||
            (List[I].Kind == StmtKind::Block && List[I].Body.empty())))
      ++I;
    if (List.size() - I < 4 || !StopCheck(List[I]) || !Straight(List[I + 1]) ||
        !Ends(List[I + 1]) ||
        !List[I + 1].CxxContinuationReturnTargets.empty() ||
        stmtHiddenFromC(List[I + 1]) || stmtSuppressedAsDead(List[I + 1]))
      return 0;
    const size_t Start = I + 2;
    if (List[Start].Addr != Landing)
      return 0;
    for (size_t J = Start; J + 1 < List.size(); ++J) {
      const auto &Step = List[J];
      if (!SingleEntry(Step, J == Start) || !isItaniumStep(Step) ||
          !Step.CxxContinuationReturnTargets.empty() || Ends(Step))
        return 0;
    }
    return Start;
  };
  if (TryScope && &Body == &CurrentFunc->Body && End == Body.size() &&
      !GoLowered && !isLabelAddress(S.Addr) && ItaniumPads.size() == 1 &&
      Calls.size() > 1 && Calls.size() == ItaniumInvokes.size() &&
      GotoTargetUses.empty() && MsvcInvokes.empty() &&
      llvm::all_of(Calls,
                   [&](auto *Site) { return Site->Landing == Landing; })) {
    size_t Join = Index + 1;
    while (Join < End && Body[Join].Kind == StmtKind::Assign &&
           Body[Join].IsPhiCopy && SingleEntry(Body[Join]))
      ++Join;
    if (Join + 1 == End) {
      const auto &Loop = Body[Join];
      if (const size_t Pad = LandingTail(Loop)) {
        // The first call is unconditional. A failure skips the
        // remaining calls and any normal-edge copies. The handler
        // has its own incoming values, before the common epilogue.
        const auto State = writeItaniumLandingVariables(Indent, false);
        ItaniumExit Exit{Body, Index + 1, Join, ItaniumExit::OnFailure};
        Exit.Shared = &State;
        WithExit(Exit, [&] { writeStmt(S, Indent); });
        if (!Exit.Printed)
          refuse("the protected scope did not emit its normal exit");
        emitIndent(Indent);
        OS << "if (" << State.Status << ") {\n";
        writeItaniumLandingValues(Indent + 1, State.Object, State.Selector);
        {
          llvm::SaveAndRestore Ptrs(ReachingCatchPtrs);
          llvm::SaveAndRestore Fields(ReachingCatchFields);
          ReachingCatchPtrs.clear();
          ReachingCatchFields.clear();
          writeStmts(Loop.Body, Indent + 1, Loop.Body.size() - 1, Pad);
        }
        emitIndent(Indent);
        OS << "}\n";
        DeferredFlagConstants.clear();
        writeStmts(Loop.Body, Indent, Pad);
        Index = Join;
        return true;
      }
    }
  }
  bool NormalPad = false;
  auto Terminal = [&](const auto &List, size_t From, size_t Limit,
                      bool Group = false) {
    for (size_t J = From; J < Limit; ++J) {
      const auto &T = List[J];
      // If ordinary flow goes on to the same pad, it needs no
      // terminal statement. Success alone runs the edge copies.
      if (Group && Calls.size() > 1 &&
          (T.Addr == Landing || LandingPadLabels.count(T.Addr))) {
        NormalPad = true;
        return J;
      }
      if (Group && T.Addr == Landing) {
        if (J > From && std::all_of(List.begin() + From, List.begin() + J,
                                    [](const HighStmt &U) {
                                      return U.Kind == StmtKind::Assign &&
                                             U.IsPhiCopy;
                                    }))
          return J;
      }
      if (StopCheck(T))
        continue;
      if (Group && (T.Kind == StmtKind::If || T.Kind == StmtKind::IfElse)) {
        if (!IncludeArms(T, J))
          return size_t{0};
        continue;
      }
      if (!Straight(T) || !IncludeSite(T, J, Group))
        break;
      if (Ends(T)) {
        if (T.CxxContinuationReturnTargets.empty() && !stmtHiddenFromC(T))
          return J + 1;
        break;
      }
    }
    return size_t{0};
  };
  const bool Group = CanGroup && !Guard;
  const size_t Pad =
      SkipsPad ? Index + 2 : Terminal(Body, Index + 1, End, Group);
  const bool Several = Group && Calls.size() > 1;
  const bool OnePad = Several && NextGroup <= Index;
  if (OnePad)
    NextGroup = LastSite;
  // The last direct call before a change of pad has the same
  // continuation as the group. Keep it available to its peers
  // when its own landing cannot be reached by falling through.
  if (Several && (OnePad || PreviousPad) && (!Pad || Pad >= End) &&
      ItaniumInvokes.count(&Body[NextGroup]))
    ++NextGroup;
  const bool CheckPads = Several || (TryScope && Calls.size() > 1);
  if (!Pad || Pad >= End || (!CheckPads && Body[Pad].Addr != Landing))
    return false;
  if (Guard) {
    // Return or resume first on a mismatch. It cannot reach the
    // protected call, so none of its assignments reach that call.
    if (!OnlyUnwind &&
        Terminal(S.Body, First + 1, S.Body.size()) != S.Body.size())
      return false;
    writeMappedStmt(S, [&] {
      emitIndent(Indent);
      OS << "if (" << invertCondStr(*S.Cond) << ") {\n";
      llvm::SaveAndRestore Ptrs(ReachingCatchPtrs);
      llvm::SaveAndRestore Fields(ReachingCatchFields);
      llvm::SaveAndRestore Proved(DeferredFlagConstants);
      writeStmts(Body, Indent + 1, Pad, Index + 1);
      emitIndent(Indent);
      OS << "}\n";
    });
    ItaniumExit Exit{S.Body, First + 1, S.Body.size(), ItaniumExit::Neither};
    WithExit(Exit, [&] {
      writeStmtsIsolated(S.Body, Indent, /*FreshEntry=*/false, First + 1);
    });
    if (!Exit.Printed)
      refuse("the guarded call did not emit its bridge");
    Index = Pad - 1;
    return true;
  }
  size_t After = Pad;
  if (CheckPads) {
    auto TargetsAt = [&](size_t At) {
      auto Targets = ForwardPad(At);
      if (Targets.empty())
        Targets = fallthroughAddresses(Body, At - 1, {});
      else
        Targets.push_back(Body[At].Addr);
      llvm::sort(Targets);
      return Targets;
    };
    auto Rest = [&](const std::vector<va_t> &Addresses) {
      return llvm::all_of(llvm::drop_begin(Calls), [&](const ItaniumInvoke *I) {
        return llvm::binary_search(Addresses, I->Landing);
      });
    };
    const auto Targets = TargetsAt(Pad);
    // A jump cannot serve as a separate terminating cleanup. Even
    // when the penultimate pad is here, a suffix ending at another
    // destination cannot use it. Let the preceding run try that call.
    if (Several && PreviousPad &&
        (!llvm::binary_search(Targets, PreviousPad) ||
         (Body[Pad].Kind == StmtKind::Goto &&
          !llvm::binary_search(Targets, Calls.back()->Landing))) &&
        ItaniumInvokes.count(&Body[NextGroup]))
      ++NextGroup;
    if (!llvm::binary_search(Targets, Landing)) {
      // No suffix with the same landing can reach it by falling
      // through. Include the last call in the out-of-line group.
      if (OnePad)
        NextGroup = LastSite + 1;
      return false;
    }
    // A separate first pad belongs to the first call alone. Put it
    // immediately after that record and let success skip it. This is
    // safe only if the pad cannot fall through into the next one.
    if (!Rest(Targets)) {
      // A try or a leading branch already groups the calls. No
      // separate cleanup can go between those records.
      // A normal fallthrough must still reach the first entry.
      if (TryScope || Leading || NormalPad)
        return false;
      bool Stops = false;
      for (; After < End; ++After) {
        const auto &T = Body[After];
        if (After != Pad && isLabelAddress(T.Addr))
          break;
        if (!Straight(T, After == Pad) || ItaniumInvokes.count(&T) ||
            !T.CxxContinuationReturnTargets.empty())
          return false;
        if (Ends(T) && !stmtHiddenFromC(T) && !stmtSuppressedAsDead(T))
          Stops = true;
      }
      if (!Stops || After == End || !Rest(TargetsAt(After)))
        return false;
    }
  }
  // After an ordinary return only the failure edges can reach the
  // pad. Otherwise normal flow must skip the failure assignments.
  // A label at the first call needs a statement, not a declaration.
  const bool Returns = Several && After == Pad &&
                       Body[Pad - 1].Kind == StmtKind::Return &&
                       !ItaniumInvokes.count(&Body[Pad - 1]);
  if ((NormalPad || Returns) && !Leading && !isLabelAddress(S.Addr) &&
      (ItaniumException || ItaniumSelector)) {
    writeItaniumRun(Calls, Indent, /*Target=*/0,
                    Returns ? ItaniumRun::Returns : ItaniumRun::Sequence, [&] {
                      writeStmt(S, Indent + 1);
                      writeStmts(Body, Indent + 1, Pad, Index + 1);
                    });
    Index = Pad - 1;
    return true;
  }
  if (Several) {
    ItaniumExit Leave{Body, 0, 0, ItaniumExit::OnFailure};
    ItaniumExit Success{Body, 0, 0, ItaniumExit::OnSuccess};
    ItaniumExit Final{Body, 0, 0, ItaniumExit::Neither};
    WithExit(Leave, [&] {
      emitIndent(Indent);
      OS << "do {\n";
      if (After != Pad)
        Calls.front()->NormalExit = &Success;
      // If the very last bridge returns the result or only unwinds,
      // it already falls straight into the common pad.
      if (ItaniumInvokes.count(&Body[Pad - 1]))
        Calls.back()->NormalExit = &Final;
      writeStmt(S, Indent + 1);
      if (After != Pad) {
        if (!Success.Printed)
          refuse("the first protected call did not emit its bridge");
        writeStmts(Body, Indent + 1, After, Pad);
        emitIndent(Indent);
        OS << "} while (0);\n";
        // A lone terminal bridge needs no second break scope.
        if (Calls.size() == 2 && Calls.back()->NormalExit == &Final) {
          writeStmts(Body, Indent, Pad, Index + 1);
          return;
        }
        emitIndent(Indent);
        OS << "do {\n";
      }
      writeStmts(Body, Indent + 1, Pad, Index + 1);
      emitIndent(Indent);
      OS << "} while (0);\n";
    });
    Index = After - 1;
    return true;
  }
  // If the copies print nothing, the pad already prints next.
  if (Group && std::all_of(Body.begin() + Index + 1, Body.begin() + Pad,
                           [&](const HighStmt &U) {
                             return U.Kind == StmtKind::Assign && U.IsPhiCopy &&
                                    (stmtHiddenFromC(U) ||
                                     stmtSuppressedAsDead(U));
                           })) {
    writeStmt(S, Indent, Landing);
    return true;
  }
  ItaniumExit Exit{Body, Index + 1, Pad,
                   TryScope ? ItaniumExit::OnFailure : ItaniumExit::Neither};
  WithExit(Exit, [&] { writeStmt(S, Indent); });
  if (Exit.Printed)
    Index = Pad - 1;
  return true;
}

bool HighCWriter::writeItaniumInvoke(const HighStmt &Stmt, int Indent,
                                     va_t Next) {
  auto It = ItaniumInvokes.find(&Stmt);
  if (It == ItaniumInvokes.end())
    return false;
  const ItaniumInvoke &Invoke = It->second;
  const HighExpr &Made = *itaniumStatementCall(Stmt);
  if (!ItaniumInvokesPrinted.insert(&Stmt).second)
    refuse("the call at 0x" + llvm::utohexstr(Made.CallSiteAddr) +
           " prints twice");
  // A shared landing outlives each argument record. Distinct names avoid
  // shadowing but don't let the compiler reuse a record's stack slot.
  const auto *Shared = Invoke.NormalExit ? Invoke.NormalExit->Shared : nullptr;
  const bool Named = Invoke.RecordScope == ItaniumInvoke::Scope::Named;
  bool RecordOpen =
      Invoke.RecordScope == ItaniumInvoke::Scope::Own || (Shared && Named);
  const auto Record = Shared || Named ? MemoryIdentifiers.allocate("eh_call")
                                      : std::string("neverd_eh_call");
  if (!RecordOpen)
    --Indent;
  else {
    emitIndent(Indent);
    OS << "{\n";
  }
  auto CloseRecord = [&] {
    if (!RecordOpen)
      return;
    emitIndent(Indent);
    OS << "}\n";
    --Indent;
    RecordOpen = false;
  };
  emitIndent(Indent + 1);
  OS << "struct " << Invoke.Thunk << " " << Record << " = {";
  // Each operand converts to its field as an argument converts to its
  // parameter: a variable the debug information declares a pointer passes
  // to an integer field through uintptr_t.
  {
    // A call without its own statement label inherits an arbitrary
    // enclosing test after structuring. Attribute missing operands to
    // the very instruction used to select this call-site record.
    llvm::SaveAndRestore<va_t> Site(EmittingAddr, Made.CallSiteAddr);
    for (size_t I = 0; I < Invoke.Operands.size(); ++I) {
      const ItaniumInvoke::Operand &Operand = Invoke.Operands[I];
      OS << (I ? ", " : "") << "." << Operand.Field << " = "
         << exprStrAsTypedArg(Operand.Index < Made.Operands.size()
                                  ? *Made.Operands[Operand.Index]
                                  : *Made.IndirectTarget,
                              Operand.Type);
    }
  }
  OS << "};\n";
  // A call that returns nothing still leaves its destination unknown, as
  // the assignment printer says.
  const HighExpr *Viewed = peelIntegerViewOps(&Made);
  if (!Viewed || Viewed->Kind != ExprKind::Call)
    Viewed = &Made;
  const bool VoidDestination =
      !Invoke.Result && Stmt.Kind == StmtKind::Assign && Stmt.Dst &&
      (knownVoidCall(Made) || knownVoidCall(*Viewed)) &&
      !isNoreturnCallExpr(*Viewed) &&
      (Stmt.Dst->Kind == ExprKind::Var || Stmt.Dst->Kind == ExprKind::Phi);
  // A destination nothing declares is not assigned: the call alone prints.
  bool Copies = Invoke.Result != nullptr && Stmt.Kind == StmtKind::Assign;
  if (Copies && Stmt.Dst &&
      (Stmt.Dst->Kind == ExprKind::Var || Stmt.Dst->Kind == ExprKind::Phi)) {
    const std::string Dest = varName(Stmt.Dst->Var);
    Copies = isEmittedParamName(Dest) || DeclaredCNames.count(Dest) ||
             DeclaredCNames.count(printedForwardedVar(Dest, 0));
  }
  std::string SharedAssignment;
  bool NormalArm = false;
  if (MsvcInvokes.count(&Stmt)) {
    writeMsvcInvokeCall(Stmt, Invoke.Thunk, Indent + 1);
  } else {
    llvm::StringRef Object = "neverd_eh_exception";
    llvm::StringRef Selector = "neverd_eh_selector";
    std::optional<ItaniumLanding> Local;
    if (Named && !Shared)
      Local = writeItaniumLandingVariables(Indent + 1, /*Returns=*/true);
    if (Shared || Local) {
      const auto &Landing = Shared ? *Shared : *Local;
      Object = Landing.Object;
      Selector = Landing.Selector;
    } else {
      emitIndent(Indent + 1);
      OS << "void *" << Object << ";\n";
      emitIndent(Indent + 1);
      OS << "intptr_t " << Selector << ";\n";
    }
    emitIndent(Indent + 1);
    // A direct return must still run only after success. The pad stays
    // outside the record's scope, available to every other incoming edge.
    auto *Exit = Invoke.NormalExit;
    const bool Leave = Exit && Exit->Leave == ItaniumExit::OnFailure;
    if (Exit && !Shared && !Leave) {
      // An empty continuation belongs to a guarded non-returning call.
      // The other arm already returned, so the pad now follows the call.
      NormalArm =
          Exit->Leave == ItaniumExit::OnSuccess || Exit->Begin != Exit->End;
      if (!NormalArm)
        Next = Invoke.Landing;
      Exit->Printed = true;
    }
    const bool NextPad =
        Invoke.Landing && Invoke.Landing == Next && !EmittedLabels.count(Next);
    if (NextPad && (Copies || VoidDestination || Stmt.Kind == StmtKind::Return))
      NormalArm = true;
    const bool Capture = ItaniumException || ItaniumSelector;
    // The bridge returns zero only if its thunk returns. With a
    // non-returning callee, reaching this point means we unwound,
    // even when the landing pad needs an explicit transfer.
    const bool Direct =
        !Invoke.Landing ||
        (!NormalArm && ((NextPad && !Capture) || isNoreturnCallExpr(Made)));
    const bool SuccessOnly = NormalArm && !Capture;
    const bool BreakOnly = Shared && Shared->Status.empty();
    if (BreakOnly)
      OS << "if (";
    else if (Shared)
      OS << Shared->Status << " = ";
    else
      OS << (Direct ? "(void)" : SuccessOnly ? "if (!" : "if (");
    OS << "neverd_eh_invoke(" << Invoke.Thunk << ", &" << Record << ", &"
       << Invoke.Pad << ", &" << Object << ", &" << Selector;
    if (BreakOnly)
      OS << ")) break;\n";
    else if (Shared) {
      OS << ");\n";
      if (VoidDestination)
        SharedAssignment = voidCallDestinationText(Stmt);
      const bool HasResult = Copies || !SharedAssignment.empty();
      if (Leave || (HasResult && Exit->Leave == ItaniumExit::BeforeResult)) {
        emitIndent(Indent + 1);
        OS << "if (" << Shared->Status << ") break;\n";
      } else if (HasResult || Exit->Begin != Exit->End) {
        // The status alone guards a void call's continuation. End its
        // record before the next call, but keep a guarded result in scope.
        if (!HasResult && Stmt.Kind != StmtKind::Return)
          CloseRecord();
        NormalArm = true;
        emitIndent(Indent + 1);
        OS << "if (!" << Shared->Status << ") {\n";
      }
    } else
      OS << (Direct ? ");\n" : ")) {\n");
    if (!Shared && Invoke.Landing && !SuccessOnly) {
      const int Failure = Indent + (Direct ? 1 : 2);
      writeItaniumLandingValues(Failure, Object, Selector);
      if (!NextPad && !NormalArm) {
        if (Leave || !tryWriteItaniumRelay(Invoke.Landing, 1, Failure)) {
          emitIndent(Failure);
          if (Leave)
            OS << "break;\n";
          else
            OS << "goto L_" << llvm::utohexstr(Invoke.Landing) << ";\n";
        }
      }
      if (!Direct) {
        emitIndent(Indent + 1);
        OS << (NormalArm ? "} else {\n" : "}\n");
      }
    }
  }
  const int Success = Indent + (NormalArm ? 2 : 1);
  if (!SharedAssignment.empty()) {
    emitIndent(Success);
    OS << SharedAssignment;
  } else if (VoidDestination && (!Shared || Shared->Status.empty())) {
    writeVoidCallDestination(Stmt, Success);
  }
  if (Stmt.Kind == StmtKind::Return) {
    // The return, of the call's value when the call has one.
    HighStmt Copy = Stmt;
    Copy.RetVal = nullptr;
    llvm::scope_exit ForgetNames([this] { SubstitutedVarNames.clear(); });
    if (Invoke.Result) {
      MedVar Returned;
      Returned.Kind = MedVar::Temp;
      Returned.Id = FirstSubstitutedVarId + 1;
      Returned.Size = Invoke.Result->Size;
      SubstitutedVarNames[Returned.Id] = Record + ".result";
      Copy.RetVal = HighExpr::makeVar(Returned, Invoke.Result);
    }
    writeStmt(Copy, Success);
  } else if (Copies) {
    // The result, assigned as the statement would assign the call's value.
    MedVar Returned;
    Returned.Kind = MedVar::Temp;
    Returned.Id = FirstSubstitutedVarId + 1;
    Returned.Size = Invoke.Result->Size;
    SubstitutedVarNames[Returned.Id] = Record + ".result";
    llvm::scope_exit ForgetNames([this] { SubstitutedVarNames.clear(); });
    HighStmt Copy = Stmt;
    Copy.Val = HighExpr::makeVar(Returned, Invoke.Result);
    writeStmt(Copy, Success);
  }
  if (NormalArm) {
    if (auto *Exit = Invoke.NormalExit) {
      if (Exit->Begin != Exit->End)
        writeStmts(Exit->Statements, Success, Exit->End, Exit->Begin);
      if (Exit->Leave == ItaniumExit::OnSuccess) {
        emitIndent(Success);
        OS << "break;\n";
      }
    }
    emitIndent(Indent + 1);
    OS << "}\n";
  }
  CloseRecord();
  return true;
}

} // namespace neverd

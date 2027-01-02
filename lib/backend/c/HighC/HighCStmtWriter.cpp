//===- HighCStmtWriter.cpp - HighIR statement rendering -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Statement rendering for the HighIR C emitter: converts HighStmt
/// structures into indented C source blocks.  Function-level orchestration
/// lives in HighCFuncWriter.cpp.
///
//===----------------------------------------------------------------------===//

#include "../CLogicalCondition.h"
#include "../COFFSEHStates.h"
#include "../COFFSEHTransfer.h"
#include "../CSwitchLabels.h"
#include "../render/X86/I386SegmentPair.h"
#include "../render/X86/X86AtomicRmw.h"
#include "../render/X86/X86ReturnTransfer.h"
#include "../render/X86/X86SystemState.h"
#include "HighCWriter.h"

#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/backend/PowerPC/PowerPCVMXSource.h"
#include "neverd/backend/c/render/AArch64/AArch64PointerC.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/SourceCallTypeHint.h"
#include "neverd/ir/high/HighExprEvaluation.h"
#include "neverd/ir/high/HighSourceFlow.h"
#include "neverd/ir/high/HighSwiftErrorProjection.h"
#include "neverd/ir/high/ItaniumHandlers.h"
#include "neverd/ir/high/MsvcTypeName.h"
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.h"
#include "neverd/ir/intrinsics/X86/X86RepState.h"
#include "neverd/ir/med/MedStackGuard.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/HybridTransfer.h"
#include "neverd/loader/ExceptionInfo.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/loader/SymbolSpelling.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/SaveAndRestore.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace neverd {

namespace {

/// A goto label, named after the address of the block it labels.  The
/// workbench reads this spelling back to take a click on a label to its
/// block (labelDefinition in tools/neverd-gui/app/CodeView.cpp).
std::string blockLabel(va_t Addr) { return "L_" + llvm::utohexstr(Addr); }

// MSVC `HandlerType` adjectives from CRT `ehdata.h`.
constexpr uint32_t kCxxCatchConst = 0x1u;
constexpr uint32_t kCxxCatchVolatile = 0x2u;
constexpr uint32_t kCxxCatchReference = 0x8u;

bool isCIdentifier(llvm::StringRef Name) {
  if (Name.empty() ||
      (!std::isalpha(static_cast<unsigned char>(Name.front())) &&
       Name.front() != '_'))
    return false;
  return llvm::all_of(Name, [](char Ch) {
    return std::isalnum(static_cast<unsigned char>(Ch)) || Ch == '_';
  });
}

bool isCxxTypeSpelling(llvm::StringRef Name) {
  if (msvc_type_name::isFundamentalSpelling(Name))
    return true;
  while (!Name.empty()) {
    const size_t Sep = Name.find("::");
    const llvm::StringRef Part =
        Sep == llvm::StringRef::npos ? Name : Name.take_front(Sep);
    if (!isCIdentifier(Part))
      return false;
    if (Sep == llvm::StringRef::npos)
      return true;
    Name = Name.drop_front(Sep + 2);
  }
  return false;
}

bool isCxxThrowExpr(const HighExpr *E) {
  return E && E->Kind == ExprKind::Call &&
         isMsvcCxxThrowCallName(E->CallTarget);
}

bool isFastFailExpr(const HighExpr *E) { return E && isX86FastFailCall(*E); }

bool isDebugTrapStmt(const HighStmt &Stmt) {
  const HighExpr *E = nullptr;
  if (Stmt.Kind == StmtKind::Call)
    E = Stmt.CallExpr.get();
  else if ((Stmt.Kind == StmtKind::Assign || Stmt.Kind == StmtKind::ExprStmt) &&
           Stmt.Val)
    E = Stmt.Val.get();
  return E && E->Kind == ExprKind::Call &&
         (E->IntrinsicId == Intrinsic::Int3 ||
          E->IntrinsicId == Intrinsic::Ud2);
}

bool isCxxThrowStmt(const HighStmt &Stmt) {
  if (Stmt.Kind == StmtKind::Call)
    return isCxxThrowExpr(Stmt.CallExpr.get());
  if ((Stmt.Kind == StmtKind::Assign || Stmt.Kind == StmtKind::ExprStmt) &&
      Stmt.Val)
    return isCxxThrowExpr(Stmt.Val.get());
  return false;
}

const HighExpr *stmtCallExpr(const HighStmt &Stmt) {
  if (Stmt.Kind == StmtKind::Call)
    return Stmt.CallExpr.get();
  if ((Stmt.Kind == StmtKind::Assign || Stmt.Kind == StmtKind::ExprStmt) &&
      Stmt.Val)
    return Stmt.Val.get();
  return nullptr;
}

using TryExitTest = llvm::function_ref<bool(const HighStmt &)>;

/// Whether \p Stmt holds a list of statements: a body, an arm, a case or a
/// handler.
bool holdsStatements(const HighStmt &Stmt) {
  return !Stmt.Body.empty() || !Stmt.ElseBody.empty() ||
         !Stmt.DefaultBody.empty() ||
         llvm::any_of(Stmt.Cases,
                      [](const auto &Case) { return !Case.Body.empty(); }) ||
         llvm::any_of(Stmt.EHClauseBodies,
                      [](const auto &Body) { return !Body.empty(); });
}

bool hasFallthroughExceptClause(const HighStmt &Stmt) {
  return Stmt.Kind == StmtKind::SEHTry && Stmt.EHIsReducible &&
         Stmt.EHClauses.size() == 1 && Stmt.EHClauseBodies.size() == 1 &&
         Stmt.EHClauses.front().Kind == HighEHClauseKind::SEHExcept;
}

/// End of the statements a try body prints.  A trailing goto that only falls
/// through to the code after the try is left out (\p LeftOut).  Goto-target
/// collection, the try writer and the exit analysis all use this, so a goto
/// that is not printed never counts as an exit and never registers a label.
size_t printedTryBodyEnd(TryExitTest Hidden, TryExitTest LeftOut,
                         const std::vector<HighStmt> &Body) {
  size_t End = Body.size();
  while (End > 0) {
    const HighStmt &Last = Body[End - 1];
    if (Hidden(Last) || LeftOut(Last)) {
      --End;
      continue;
    }
    break;
  }
  return End;
}

bool stmtsAlwaysExit(TryExitTest Hidden, TryExitTest LeftOut,
                     const std::vector<HighStmt> &Stmts, size_t End);

/// Whether a `break` in \p Stmts ends the loop that holds them: one that no
/// nested loop or switch takes for its own.
bool breaksOutOf(const std::vector<HighStmt> &Stmts) {
  for (const HighStmt &S : Stmts) {
    switch (S.Kind) {
    case StmtKind::Break:
      return true;
    case StmtKind::While:
    case StmtKind::DoWhile:
    case StmtKind::For:
    case StmtKind::Switch:
      continue;
    default:
      break;
    }
    if (breaksOutOf(S.Body) || breaksOutOf(S.ElseBody))
      return true;
    for (const auto &ClauseBody : S.EHClauseBodies)
      if (breaksOutOf(ClauseBody))
        return true;
  }
  return false;
}

/// Whether \p S is `if (AbnormalTermination()) { ... }`.
bool testsAbnormalTermination(const HighStmt &S) {
  return S.Kind == StmtKind::If && S.Cond && S.Cond->Kind == ExprKind::Call &&
         S.Cond->CallTarget == "AbnormalTermination";
}

/// Whether a `__leave` in \p Stmts runs on past the try that holds them.
bool leavesTheTry(const std::vector<HighStmt> &Stmts) {
  for (const HighStmt &S : Stmts) {
    if (S.Kind == StmtKind::Goto && S.LeavesTry)
      return true;
    // A try nested here takes the `__leave`s of its body for its own.
    if (S.Kind != StmtKind::SEHTry && leavesTheTry(S.Body))
      return true;
    if (leavesTheTry(S.ElseBody) || leavesTheTry(S.DefaultBody))
      return true;
    for (const SwitchCase &Case : S.Cases)
      if (leavesTheTry(Case.Body))
        return true;
    for (const auto &ClauseBody : S.EHClauseBodies)
      if (leavesTheTry(ClauseBody))
        return true;
  }
  return false;
}

bool stmtAlwaysExit(TryExitTest Hidden, TryExitTest LeftOut,
                    const HighStmt &Stmt) {
  if (Hidden(Stmt))
    return false;
  switch (Stmt.Kind) {
  case StmtKind::Return:
    return true;
  case StmtKind::Goto:
    // `__leave` runs on to what follows its try.
    return !Stmt.LeavesTry;
  case StmtKind::While:
  case StmtKind::DoWhile:
  case StmtKind::For:
    // A loop whose test always holds runs until a statement in it leaves;
    // with no break that ends it, nothing falls out of it.
    return (!Stmt.Cond ||
            (Stmt.Cond->Kind == ExprKind::Const && Stmt.Cond->ConstVal != 0)) &&
           !breaksOutOf(Stmt.Body) && !leavesTheTry(Stmt.Body);
  case StmtKind::IfElse:
    return stmtsAlwaysExit(Hidden, LeftOut, Stmt.Body, Stmt.Body.size()) &&
           stmtsAlwaysExit(Hidden, LeftOut, Stmt.ElseBody,
                           Stmt.ElseBody.size());
  case StmtKind::SEHTry:
  case StmtKind::CxxTry:
  case StmtKind::ItaniumTry:
    // A `__leave` in its body runs on to the next statement, however the body
    // ends.
    if (Stmt.Kind == StmtKind::SEHTry && leavesTheTry(Stmt.Body))
      return false;
    // Without its trailing goto, the printed body falls through to the next
    // statement.
    if (!stmtsAlwaysExit(Hidden, LeftOut, Stmt.Body,
                         printedTryBodyEnd(Hidden, LeftOut, Stmt.Body)))
      return false;
    if (Stmt.EHClauseBodies.empty())
      return true;
    for (size_t I = 0; I < Stmt.EHClauseBodies.size(); ++I) {
      // A cleanup runs while the exception unwinds and rethrows it, and a
      // `__finally` as the jump that leaves the try goes on: nothing after
      // the try follows either.
      if (I < Stmt.EHClauses.size() &&
          (Stmt.EHClauses[I].Kind == HighEHClauseKind::CxxCleanup ||
           Stmt.EHClauses[I].Kind == HighEHClauseKind::SEHFinally))
        continue;
      const auto &ClauseBody = Stmt.EHClauseBodies[I];
      if (!stmtsAlwaysExit(Hidden, LeftOut, ClauseBody,
                           hasFallthroughExceptClause(Stmt)
                               ? printedTryBodyEnd(Hidden, LeftOut, ClauseBody)
                               : ClauseBody.size()))
        return false;
    }
    return true;
  default:
    return isNoReturnCallStmt(Stmt);
  }
}

bool stmtsAlwaysExit(TryExitTest Hidden, TryExitTest LeftOut,
                     const std::vector<HighStmt> &Stmts, size_t End) {
  for (size_t I = End; I > 0; --I) {
    const HighStmt &Stmt = Stmts[I - 1];
    if (Hidden(Stmt))
      continue;
    return stmtAlwaysExit(Hidden, LeftOut, Stmt);
  }
  return false;
}

/// The C++ type an Itanium clause catches, from its type-table name: the
/// RTTI symbol (`_ZTISt13runtime_error`) or the type's own mangling as
/// `std::type_info::name` spells it (`15CxxEhProbeError`).  Empty when it does
/// not demangle.
std::string itaniumCatchType(llvm::StringRef Name) {
  for (const auto &[Mangled, Prefix] :
       {std::pair<std::string, llvm::StringRef>{Name.str(), "typeinfo for "},
        {"_ZTS" + Name.str(), "typeinfo name for "}}) {
    if (Mangled != Name && Name.starts_with("_Z"))
      continue;
    llvm::StringRef Readable;
    const std::string Demangled = readableSymbolName(Mangled);
    Readable = Demangled;
    if (Readable.consume_front(Prefix) && !Readable.empty())
      return Readable.str();
  }
  return {};
}

void writeCxxCatchType(llvm::raw_ostream &OS, const HighEHClause &Clause) {
  if (Clause.TypeName.empty() && Clause.TypeDescriptorVA == 0) {
    OS << "...";
    return;
  }
  // An Itanium handler receives the thrown object itself, or for a caught
  // pointer the pointer: the table does not say whether the source took it
  // by value, so the parameter is the reference every by-value copy reads.
  if (Clause.Kind == HighEHClauseKind::ItaniumCatch) {
    std::string Type = itaniumCatchType(Clause.TypeName);
    if (Type.empty()) {
      OS << "/* " << Clause.TypeName << "; type @ 0x"
         << llvm::utohexstr(Clause.TypeDescriptorVA) << " */ &";
      return;
    }
    if (llvm::StringRef(Type).ends_with("*")) {
      const size_t Stars = Type.find_last_not_of('*') + 1;
      OS << llvm::StringRef(Type).take_front(Stars).rtrim() << " "
         << Type.substr(Stars);
      return;
    }
    OS << Type << " &";
    return;
  }
  if ((Clause.Adjectives & kCxxCatchConst) != 0)
    OS << "const ";
  if ((Clause.Adjectives & kCxxCatchVolatile) != 0)
    OS << "volatile ";
  if (!Clause.TypeName.empty() && isCxxTypeSpelling(Clause.TypeName)) {
    OS << Clause.TypeName;
  } else if (!Clause.TypeName.empty()) {
    OS << "/* " << Clause.TypeName;
    if (Clause.TypeDescriptorVA)
      OS << "; type @ 0x" << llvm::utohexstr(Clause.TypeDescriptorVA);
    OS << " */";
  } else {
    OS << "/* type @ 0x" << llvm::utohexstr(Clause.TypeDescriptorVA) << " */";
  }
  if ((Clause.Adjectives & kCxxCatchReference) != 0)
    OS << " &";
}

/// Whether \p E is the integer constant zero, which C converts to the null
/// pointer of any type.
bool isZeroConstant(const HighExpr &E) {
  return E.Kind == ExprKind::Const && E.ConstVal == 0;
}

} // namespace

bool isNoReturnCallStmt(const HighStmt &Stmt) {
  if (isCxxThrowStmt(Stmt))
    return true;
  const HighExpr *E = stmtCallExpr(Stmt);
  return E && isNoreturnCallExpr(*E);
}

// A handler which resumes directly into the enclosing cleanup has no
// intervening call to restore the caller's nonvolatile registers. Limit
// the Win32 prologue to a single cleanup without a realigned stack record.
bool HighCWriter::hasWin32HandlerContinuation(const HighFunc &Func) const {
  if (Opts.TheArch != Arch::X86 || Opts.Format != BinaryFormat::COFF ||
      FrameStorageActive || !Func.ExceptionMetadata ||
      !Func.ExceptionMetadata->Registration)
    return false;
  const auto &Scopes = Func.ExceptionMetadata->Registration->Scopes;
  if (llvm::count_if(Scopes, [](const auto &S) { return S.IsFinally; }) != 1)
    return false;
  for (const HighStmt &Outer : Func.Body) {
    if (Outer.Kind != StmtKind::SEHTry || !Outer.EHIsReducible ||
        Outer.EHClauses.size() != 1 ||
        Outer.EHClauses.front().Kind != HighEHClauseKind::SEHFinally)
      continue;
    for (const HighStmt &Inner : Outer.Body) {
      if (!hasFallthroughExceptClause(Inner) ||
          !llvm::all_of(Inner.EHClauseBodies.front(), [](const HighStmt &S) {
            return S.Kind == StmtKind::Block && S.Body.empty();
          }))
        continue;
      const auto &Clause = Inner.EHClauses.front();
      const auto *Filter = unwrapIntegerView(Clause.FilterValue.get());
      if (!Clause.FilterOrActionVA ||
          (Filter && Filter->Kind == ExprKind::Const && Filter->ConstVal == 1))
        return true;
    }
  }
  return false;
}

/// Only an edge out of the handler requires a context transfer. Jumps
/// between its own labels continue to be ordinary C branches.
void HighCWriter::planFinallyTransfer(const HighStmt &Try) {
  if (!Try.EHIsReducible || Try.EHClauses.size() != 1 ||
      Try.EHClauses.front().Kind != HighEHClauseKind::SEHFinally ||
      Try.EHClauseBodies.size() != 1 || Try.EHClauseBodies.front().empty())
    return;
  const auto &Body = Try.EHClauseBodies.front();
  std::set<va_t> Targets;
  bool Returns = false;
  bool Nested = false;
  walkStmts(Body, [&](const HighStmt &Stmt) {
    Returns |= Stmt.Kind == StmtKind::Return;
    Nested |= Stmt.Kind == StmtKind::SEHTry || Stmt.Kind == StmtKind::CxxTry;
    if (Stmt.Kind == StmtKind::Goto && !Stmt.LeavesTry &&
        Stmt.GotoTarget != InvalidVA)
      Targets.insert(Stmt.GotoTarget);
  });
  // Most cleanups have no transfer. Only look for local destinations if
  // the handler actually branches, without allocating a set of all labels.
  if (Returns && Opts.TheArch == Arch::X86 && CurrentFunc &&
      CurrentFunc->ExceptionMetadata &&
      CurrentFunc->ExceptionMetadata->Registration) {
    // A return in a nested handler belongs to its own outlined function.
    // Never merge a return and a different nonlocal destination.
    if (Targets.empty() && !Nested && InferredVoid && !currentVaStart())
      FinallyTransfers.try_emplace(&Try);
    return;
  }
  if (Targets.empty())
    return;
  walkStmts(Body, [&](const HighStmt &Stmt) {
    if (Stmt.Addr)
      Targets.erase(Stmt.Addr);
  });
  if (!Targets.empty() && Targets.size() <= c_stub::SEHTransfer::MaxExits)
    FinallyTransfers[&Try].assign(Targets.begin(), Targets.end());
}

/// The position of \p Target in \p Exits from 1 on, or 0.
static size_t exitNumber(llvm::ArrayRef<va_t> Exits, va_t Target) {
  const auto *At = llvm::find(Exits, Target);
  return At == Exits.end() ? 0 : At - Exits.begin() + 1;
}

size_t HighCWriter::finallyExit(va_t Target) const {
  return exitNumber(LeftClause.Exits, Target);
}

HighCWriter::FinallyPlan
HighCWriter::planFinally(const HighStmt &Try,
                         llvm::ArrayRef<va_t> Around) const {
  FinallyPlan Plan;
  if (FinallyTransfers.empty() || Try.EHClauses.size() != 1 ||
      Try.EHClauseBodies.size() != 1 ||
      Try.EHClauses.front().Kind != HighEHClauseKind::SEHFinally)
    return Plan;
  if (const auto Own = FinallyTransfers.find(&Try);
      Own != FinallyTransfers.end()) {
    Plan.Transfer = true;
    Plan.Exits = Own->second;
  }
  bool InnerTransfer = false;
  bool InnerReturn = false;
  std::set<va_t> Destinations;
  walkStmts(Try.Body, [&](const HighStmt &Child) {
    Plan.LeavesAround |= Child.Kind == StmtKind::Goto && !Child.LeavesTry &&
                         exitNumber(Around, Child.GotoTarget);
    const auto Inner = FinallyTransfers.find(&Child);
    if (Inner == FinallyTransfers.end())
      return;
    InnerTransfer = true;
    Destinations.insert(Inner->second.begin(), Inner->second.end());
    InnerReturn |= Inner->second.empty();
  });
  // A goto to the next label after an outer finally can become a normal
  // fallthrough under Clang optimization. Record actual fallthrough (or
  // __leave) in the protected body for a projected abnormal-only action.
  const auto &Actions = Try.EHClauseBodies.front();
  if ((InnerTransfer || Plan.Transfer || Plan.LeavesAround) &&
      Actions.size() == 1 && testsAbnormalTermination(Actions.front()))
    Plan.Test = &Actions.front();
  // On Win32 the CRT can already have crossed the enclosing cleanup
  // when the inner transfer resumes. Clang also emits a normal call on
  // leaving the parent. Give each invocation a single cleanup, whichever
  // path gets there first.
  if (!InnerTransfer || Opts.TheArch != Arch::X86 || !CurrentFunc ||
      !CurrentFunc->ExceptionMetadata ||
      !CurrentFunc->ExceptionMetadata->Registration)
    return Plan;
  // A jump that stays in the protected body does not exit this scope.
  if (!InnerReturn)
    walkStmts(Try.Body, [&](const HighStmt &Child) {
      if (Child.Addr)
        Destinations.erase(Child.Addr);
    });
  Plan.Once = InnerReturn || !Destinations.empty();
  return Plan;
}

bool HighCWriter::declareNestedFinallies(const HighStmt &Try,
                                         const FinallyPlan &Plan, int Indent) {
  NestedFinallies.clear();
  if (FinallyTransfers.empty())
    return false;
  std::string Text;
  const auto Declare = [&](llvm::StringRef Variable, unsigned Number) {
    Text += "volatile unsigned char " +
            c_stub::finallyVariable(Variable, Number) + ";\n";
  };
  std::function<void(const std::vector<HighStmt> &, llvm::ArrayRef<va_t>)> In =
      [&](const std::vector<HighStmt> &Stmts, llvm::ArrayRef<va_t> Around) {
        for (const HighStmt &S : Stmts) {
          for (const auto *List : {&S.Body, &S.ElseBody, &S.DefaultBody})
            In(*List, Around);
          for (const SwitchCase &Case : S.Cases)
            In(Case.Body, Around);
          llvm::ArrayRef<va_t> Left = Around;
          if (S.Kind == StmtKind::SEHTry && !S.EHClauses.empty() &&
              S.EHClauses.front().Kind == HighEHClauseKind::SEHFinally) {
            const FinallyPlan Inner = planFinally(S, Around);
            Left = Inner.Exits;
            if (Inner.Transfer || Inner.Test || Inner.Once) {
              const unsigned Number = NestedFinallies.size() + 1;
              NestedFinallies.emplace(&S, Number);
              const c_stub::SEHTransfer Ways = Inner.transfer(Number);
              if (Inner.Transfer) {
                Text += c_stub::sehTransferState(Opts.TheArch, Ways);
                if (c_stub::sehTransferCounts(Opts.TheArch, Ways))
                  Declare("__neverd_seh_resume", Number);
              }
              if (Inner.Test)
                Declare("__neverd_seh_normal", Number);
              if (Inner.Once)
                Declare("__neverd_seh_cleaned", Number);
            }
          }
          for (const auto &Clause : S.EHClauseBodies)
            In(Clause, Left);
        }
      };
  In(Try.EHClauseBodies.front(), Plan.Exits);
  if (Text.empty())
    return false;
  writeCIndentedSnippet(OS, c_stub::ClangWinEH, Indent);
  writeCIndentedSnippet(OS, "{\n", Indent);
  writeCIndentedSnippet(OS, Text, Indent + 1);
  writeCIndentedSnippet(OS, "#endif\n", Indent);
  return true;
}

const std::string &HighCWriter::finallyLanding(size_t Number) {
  std::string &Label = (*LeftClause.Landings)[Number];
  if (Label.empty())
    Label = "__neverd_seh_out_" + std::to_string(++FinallyLandings);
  return Label;
}

std::string HighCWriter::finallyExitStatement(va_t Target) {
  const size_t Number = finallyExit(Target);
  if (!Number)
    return "goto " + blockLabel(Target) + ";";
  if (LeftClause.Landings)
    return "goto " + finallyLanding(Number) + ";";
  std::string Text =
      c_stub::sehTransferStatements(Opts.TheArch, finallyTransfer(), Number);
  std::replace(Text.begin(), Text.end(), '\n', ' ');
  return "{ " + Text + "}";
}

void HighCWriter::emitIndent(int Indent) { emitCIndent(OS, Indent); }

// GetExceptionCode() is only valid in the __except arm, so the arm stores it
// in the name its handler's code reads.
void HighCWriter::writeSEHExceptionCodeCapture(va_t HandlerVA, int Indent) {
  auto It = SEHExceptionCodeNames.find(HandlerVA);
  if (It == SEHExceptionCodeNames.end())
    return;
  emitIndent(Indent);
  OS << It->second << " = GetExceptionCode();\n";
}

void HighCWriter::emitRenderedStatement(int Indent, llvm::StringRef Text) {
  while (!Text.empty()) {
    auto [Line, Rest] = Text.split('\n');
    if (!Line.empty())
      emitIndent(Indent);
    OS << Line << '\n';
    Text = Rest;
  }
}

// A filter's disposition prints under the name <excpt.h> gives it.
std::string HighCWriter::sehFilterValueText(const HighExpr &Value) {
  // An x86 filter runs in its function's frame, and what it does before it
  // decides is its own: `first, rest` (HighEHClause::FilterValue).
  if (Value.Kind == ExprKind::BinOp && Value.Op == NdOp::NOP &&
      Value.Operands.size() == 2 && Value.Operands[0] && Value.Operands[1])
    return exprStr(*Value.Operands[0]) + ", " +
           sehFilterValueText(*Value.Operands[1]);
  if (Value.Kind == ExprKind::BinOp && Value.Op == NdOp::SELECT &&
      Value.Operands.size() == 3 && Value.Operands[1] && Value.Operands[2])
    return "(" + condStr(*Value.Operands[0]) + ") ? (" +
           sehFilterValueText(*Value.Operands[1]) + ") : (" +
           sehFilterValueText(*Value.Operands[2]) + ")";
  const HighExpr *Inner = unwrapIntegerView(&Value);
  if (Inner && Inner->Kind == ExprKind::Const) {
    const uint64_t Width = Inner->Type && Inner->Type->Size < 8
                               ? (uint64_t{1} << (Inner->Type->Size * 8)) - 1
                               : ~uint64_t{0};
    switch (Inner->ConstVal & Width) {
    case 1:
      return "EXCEPTION_EXECUTE_HANDLER";
    case 0:
      return "EXCEPTION_CONTINUE_SEARCH";
    default:
      if ((Inner->ConstVal & Width) == Width)
        return "EXCEPTION_CONTINUE_EXECUTION";
      break;
    }
  }
  return exprStr(Value);
}

void HighCWriter::writeCxxCleanupHandler(const HighStmt &Try,
                                         llvm::ArrayRef<size_t> Cleanups,
                                         int Indent) {
  // An exception leaving several objects destroys the most recently
  // constructed first: the state whose unwind chain reaches the other's.
  std::vector<size_t> Order(Cleanups.begin(), Cleanups.end());
  const CxxExceptionInfo *Cxx =
      CurrentFunc && CurrentFunc->ExceptionMetadata
          ? (CurrentFunc->ExceptionMetadata->Cxx
                 ? &*CurrentFunc->ExceptionMetadata->Cxx
                 : nullptr)
          : nullptr;
  auto Reaches = [&](int32_t From, int32_t To) {
    if (!Cxx)
      return false;
    for (size_t Step = 0; From >= 0 && Step <= Cxx->UnwindMap.size(); ++Step) {
      if (static_cast<size_t>(From) >= Cxx->UnwindMap.size())
        return false;
      From = Cxx->UnwindMap[From].ToState;
      if (From == To)
        return true;
    }
    return false;
  };
  std::stable_sort(Order.begin(), Order.end(), [&](size_t A, size_t B) {
    const int32_t SA = Try.EHClauses[A].State;
    const int32_t SB = Try.EHClauses[B].State;
    if (Reaches(SA, SB))
      return true;
    if (Reaches(SB, SA))
      return false;
    return SA > SB;
  });
  for (size_t C : Order) {
    const HighEHClause &Clause = Try.EHClauses[C];
    emitIndent(Indent);
    // An MSVC action names its unwind state; an Itanium pad has none.
    if (Clause.State >= 0)
      OS << "/* unwind cleanup(state=" << Clause.State << ") */\n";
    else
      OS << "/* unwind cleanup */\n";
    if (C < Try.EHClauseBodies.size() && !Try.EHClauseBodies[C].empty()) {
      const bool SavedHandler = InEHClauseBody;
      const bool SavedCleanup = InCxxCleanupBody;
      InEHClauseBody = true;
      InCxxCleanupBody = true;
      writeStmtsIsolated(Try.EHClauseBodies[C], Indent, true);
      InEHClauseBody = SavedHandler;
      InCxxCleanupBody = SavedCleanup;
    } else if (Clause.FilterOrActionVA) {
      emitIndent(Indent);
      OS << "/* cleanup @ 0x" << llvm::utohexstr(Clause.FilterOrActionVA)
         << " */\n";
    }
  }
  // The runtime continues the unwind once the actions return; a handler
  // catching every exception has to rethrow to do the same.  (Only where no
  // handler exists at all does the spelling differ: the runtime may then
  // terminate without running the actions, while this catch runs them.)
  emitIndent(Indent);
  OS << "throw;\n";
}

bool HighCWriter::hasItaniumHandlerBodies(const HighStmt &Stmt) {
  return Stmt.Kind == StmtKind::ItaniumTry && !Stmt.EHClauses.empty() &&
         Stmt.EHClauseBodies.size() == Stmt.EHClauses.size() &&
         llvm::all_of(Stmt.EHClauses,
                      [](const HighEHClause &Clause) {
                        return Clause.Kind == HighEHClauseKind::ItaniumCatch ||
                               Clause.Kind == HighEHClauseKind::CxxCleanup;
                      }) &&
         llvm::none_of(Stmt.EHClauseBodies,
                       [](const auto &Body) { return Body.empty(); });
}

void HighCWriter::writeCxxTry(const HighStmt &Try, int Indent,
                              llvm::function_ref<void(int)> WriteBody) {
  const auto ProvedAtTry = DeferredFlagConstants;
  std::vector<size_t> Handlers;
  std::vector<size_t> Cleanups;
  std::vector<size_t> NativeCleanups;
  for (size_t C = 0; C < Try.EHClauses.size(); ++C) {
    if (Try.EHClauses[C].Kind != HighEHClauseKind::CxxCleanup)
      Handlers.push_back(C);
    else if (isNativeRegistrationCleanup(Try, C))
      NativeCleanups.push_back(C);
    else
      Cleanups.push_back(C);
  }
  const bool Nested = !Handlers.empty() && !Cleanups.empty();
  emitIndent(Indent);
  OS << "try {\n";
  if (Nested) {
    emitIndent(Indent + 1);
    OS << "try {\n";
  }
  WriteBody(Indent + (Nested ? 2 : 1));
  // The handler is a different entry. Assignments inside the protected body
  // are not facts there, and they are not facts after the try either: the
  // handler can skip them.
  DeferredFlagConstants = ProvedAtTry;
  forgetProvedFlagsWrittenIn(Try.Body);
  if (!Cleanups.empty()) {
    const int At = Indent + (Nested ? 1 : 0);
    emitIndent(At);
    OS << "} catch (...) {\n";
    writeCxxCleanupHandler(Try, Cleanups, At + 1);
    emitIndent(At);
    OS << "}";
    if (Nested) {
      OS << "\n";
      emitIndent(Indent);
      OS << "}";
    }
  } else {
    emitIndent(Indent);
    OS << "}";
  }
  for (size_t C : Handlers) {
    const HighEHClause &Clause = Try.EHClauses[C];
    OS << " catch (";
    writeCxxCatchType(OS, Clause);
    const auto Named = CxxCatchNames.find(&Clause);
    if (Named != CxxCatchNames.end())
      OS << Named->second;
    OS << ") {\n";
    if (C < Try.EHClauseBodies.size()) {
      const bool SavedHandler = InEHClauseBody;
      InEHClauseBody = true;
      const auto SavedParameter = ItaniumCatchParameter;
      ItaniumCatchParameter.reset();
      if (Clause.Kind == HighEHClauseKind::ItaniumCatch &&
          Named != CxxCatchNames.end())
        ItaniumCatchParameter = {
            Named->second,
            llvm::StringRef(itaniumCatchType(Clause.TypeName)).ends_with("*")};
      else if (Named != CxxCatchNames.end())
        OpenCatchObjects.push_back(Named->second);
      writeStmtsIsolated(Try.EHClauseBodies[C], Indent + 1, true);
      if (Named != CxxCatchNames.end() &&
          Clause.Kind != HighEHClauseKind::ItaniumCatch)
        OpenCatchObjects.pop_back();
      ItaniumCatchParameter = SavedParameter;
      InEHClauseBody = SavedHandler;
      if (Try.EHClauseBodies[C].empty() && Clause.HandlerVA) {
        emitIndent(Indent + 1);
        OS << "/* handler @ 0x" << llvm::utohexstr(Clause.HandlerVA) << " */\n";
      }
    }
    emitIndent(Indent);
    OS << "}";
  }
  for (size_t C : NativeCleanups)
    writeRegistrationCleanup(Try, C, Indent);
  OS << "\n";
}

std::string HighCWriter::failClosedComment(llvm::StringRef Reason,
                                           va_t Addr) const {
  return "/* " + Reason.str() + " at 0x" + llvm::utohexstr(Addr) + " */";
}

void HighCWriter::writeStmt(const HighStmt &Stmt, int Indent, va_t Next) {
  writeMappedStmt(Stmt, [&] { writeStmtImpl(Stmt, Indent, Next); });
}

void HighCWriter::writeMappedStmt(const HighStmt &Stmt,
                                  llvm::function_ref<void()> Write) {
  llvm::SaveAndRestore<const HighStmt *> Observation(EmittingStmt, &Stmt);
  llvm::SaveAndRestore<va_t> Site(
      EmittingAddr, Stmt.sourceAddress() ? Stmt.sourceAddress() : EmittingAddr);
  // As in HighIR rows, a post-tested loop's instruction belongs to
  // its trailing predicate, not the do keyword or the first body line.
  if (Stmt.Kind == StmtKind::DoWhile)
    Write();
  else
    writeObserved(Stmt, Write);
}

void HighCWriter::writeObserved(const HighStmt &Stmt,
                                llvm::function_ref<void()> Write) {
  auto Event = SourceRecorder && CurrentFunc
                   ? SourceRecorder->statement(CurrentFunc->Entry, Stmt)
                   : std::nullopt;
  if (Event && SourceRecorder->recordsPositions()) {
    const uint64_t Begin = OS.tell();
    Write();
    SourceRecorder->positionStatement(*Event, Begin, OS.tell());
    return;
  }
  if (Event)
    OS << SourceRecorder->begin(*Event);
  Write();
  if (Event)
    OS << SourceRecorder->end(*Event);
}

std::string HighCWriter::voidCallDestinationText(const HighStmt &Stmt) {
  const std::string Dest = varName(Stmt.Dst->Var);
  if (const auto Flag = DeferredUnknownFlags.find(Dest);
      Flag != DeferredUnknownFlags.end()) {
    DeferredFlagConstants[Flag->second] = false;
    return Flag->second + " = 0;\n";
  }
  const std::string Printed = printedForwardedVar(Dest, 0);
  if (!UnknownOnlyNames.count(Dest) &&
      !Analysis.OmittedCallResults.count(&Stmt) &&
      (isEmittedParamName(Dest) || DeclaredCNames.count(Dest) ||
       DeclaredCNames.count(Printed))) {
    // The missing value converts to the variable's declared type, as an
    // assigned value does (a pointer `cwd` holds getcwd's result elsewhere).
    std::string Unknown = unknownValueText(*Stmt.Dst, "value");
    if (const TypeRef Declared = declaredTypeOf(*Stmt.Dst, Printed))
      Unknown = assignedText(Declared, *Stmt.Dst, std::move(Unknown));
    return Printed + " = " + Unknown + ";\n";
  }
  return {};
}

void HighCWriter::writeVoidCallDestination(const HighStmt &Stmt, int Indent) {
  if (auto Text = voidCallDestinationText(Stmt); !Text.empty()) {
    emitIndent(Indent);
    OS << Text;
  }
}

bool HighCWriter::writeDeferredUnknownCopy(const HighStmt &Stmt, int Indent,
                                           const HighExpr *SelectedAs) {
  if (!Stmt.Dst || !Stmt.Val ||
      (Stmt.Dst->Kind != ExprKind::Var && Stmt.Dst->Kind != ExprKind::Phi))
    return false;
  const std::string Name = varName(Stmt.Dst->Var);
  const auto Flag = DeferredUnknownFlags.find(Name);
  if (Flag == DeferredUnknownFlags.end())
    return false;
  // A deferred destination can also be reused by a declared void call.
  // Preserve the call's effects without manufacturing a known result or
  // trying to assign its void C expression to the payload.
  if (knownVoidCall(*Stmt.Val)) {
    emitIndent(Indent);
    OS << callStatementText(*Stmt.Val) << "\n";
    writeVoidCallDestination(Stmt, Indent);
    return true;
  }
  if (isDeferredScalarSelect(*Stmt.Val)) {
    // Each edge copies its own payload and flag. Evaluate the condition
    // once and leave effects in the chosen arm.
    const auto Before = DeferredFlagConstants;
    HighStmt Arm;
    Arm.Kind = StmtKind::Assign;
    Arm.Dst = Stmt.Dst;
    emitIndent(Indent);
    OS << "if (" << exprStr(*Stmt.Val->Operands[0]) << ") {\n";
    Arm.Val = Stmt.Val->Operands[1];
    writeDeferredUnknownCopy(Arm, Indent + 1, Stmt.Val.get());
    DeferredFlagConstants = Before;
    emitIndent(Indent);
    OS << "} else {\n";
    Arm.Val = Stmt.Val->Operands[2];
    writeDeferredUnknownCopy(Arm, Indent + 1, Stmt.Val.get());
    emitIndent(Indent);
    OS << "}\n";
    DeferredFlagConstants.erase(Flag->second);
    return true;
  }
  const DeferredAssignment Transfer = deferredAssignment(*Stmt.Val);
  const auto Width = DeferredPartialWidths.find(Name);
  const unsigned Bytes =
      Width != DeferredPartialWidths.end() ? Width->second : 0;
  if (Transfer.Availability == c_availability::FlagWrite::Unknown) {
    unsigned Known = 0;
    if (const HighExpr *Low = Bytes ? deferredLowPart(*Stmt.Val) : nullptr;
        Low && Low->Type && Low->Type->Kind == NdTypeKind::Int &&
        Low->Type->Size && Low->Type->Size < Bytes) {
      Known = Low->Type->Size;
      emitIndent(Indent);
      OS << Name << " = " << integerView(*Low, NdType::makeInt(Known, false), 0)
         << ";\n";
    }
    emitIndent(Indent);
    OS << Flag->second << " = " << Known << ";\n";
    // A low byte can still be observed through a narrower view.
    if (Known)
      DeferredFlagConstants.erase(Flag->second);
    else
      DeferredFlagConstants[Flag->second] = false;
    return true;
  }
  std::string Available = "1";
  std::string Written = Bytes ? std::to_string(Bytes) : "1";
  if (Transfer.Availability == c_availability::FlagWrite::Copy) {
    const std::string &InputFlag = DeferredUnknownFlags.at(Transfer.Source);
    const auto Proof = DeferredFlagConstants.find(InputFlag);
    if (Proof != DeferredFlagConstants.end() && !Proof->second) {
      // A cleared flag supplies no bytes. Like the original unknown,
      // carry just that fact; the actual read is still a trap.
      emitIndent(Indent);
      OS << Flag->second << " = 0;\n";
      DeferredFlagConstants[Flag->second] = false;
      return true;
    }
    if (Proof == DeferredFlagConstants.end()) {
      const auto InputWidth = DeferredPartialWidths.find(Transfer.Source);
      Available = deferredReadTest(Transfer.Source);
      Written = Bytes ? Available + " ? " + std::to_string(Bytes) + " : 0"
                      : Available;
      if (Bytes && InputWidth != DeferredPartialWidths.end() &&
          Transfer.PrefixDemand) {
        // Integer copies, low views and XOR with a literal preserve each
        // available low byte. A complete input also defines an extension.
        Available = InputFlag;
        const unsigned Need = std::min(Bytes, Transfer.PrefixDemand);
        Written = Bytes == Need && Need == InputWidth->second
                      ? InputFlag
                      : deferredReadTest(Transfer.Source, Need) + " ? " +
                            std::to_string(Bytes) + " : " + InputFlag;
      }
    }
  }
  std::string Payload;
  {
    llvm::SaveAndRestore<bool> Transport(ReadingDeferredPayload,
                                         Available != "1");
    Payload = exprStr(*Stmt.Val);
    if (SelectedAs)
      Payload = assignedText(SelectedAs->Type, *Stmt.Val, std::move(Payload));
    // Availability changes when the value may be read, not its C carrier.
    // A typed call result still needs the destination's normal conversion.
    const TypeRef Declared = declaredTypeNamed(Name);
    const HighExpr &Given = SelectedAs ? *SelectedAs : *Stmt.Val;
    // A carrier that is declared as the number it holds takes its bits.
    if (auto Bits = reinterpretedBits(Declared, Given.Type, Payload))
      Payload = std::move(*Bits);
    else
      Payload = assignedText(Declared ? Declared : Stmt.Dst->Type, Given,
                             std::move(Payload));
  }
  // The zero is only an unavailable payload. It cannot become a recovered
  // machine value: every observation checks the accompanying availability.
  emitIndent(Indent);
  OS << Name << " = ";
  if (Available != "1")
    OS << Available << " ? (" << Payload << ") : 0";
  else
    OS << Payload;
  OS << ";\n";
  emitIndent(Indent);
  OS << Flag->second << " = " << Written << ";\n";
  if (Available == "1")
    DeferredFlagConstants[Flag->second] = true;
  else
    DeferredFlagConstants.erase(Flag->second);
  return true;
}

void HighCWriter::forgetProvedFlagsWrittenIn(
    const std::vector<HighStmt> &Stmts) {
  // Nothing proved, so no fact a write could invalidate. The walk is the
  // whole region; skip it until a constant flag actually exists.
  if (DeferredFlagConstants.empty() || DeferredUnknownFlags.empty())
    return;
  walkStmts(Stmts, [&](const HighStmt &S) { forgetProvedFlagsWrittenBy(S); });
}

void HighCWriter::forgetProvedFlagsWrittenBy(const HighStmt &S) {
  if (DeferredFlagConstants.empty())
    return;
  // An edge into the region also bypasses the prefix before it.
  // Even a read-only arm can leave with a different flag value.
  if (isLabelAddress(S.Addr) ||
      (S.Kind == StmtKind::While && isLabelAddress(S.LoopHeaderAddr))) {
    DeferredFlagConstants.clear();
    return;
  }
  if (stmtSuppressedAsDead(S) || S.Kind != StmtKind::Assign || !S.Dst ||
      (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi))
    return;
  const auto Flag = DeferredUnknownFlags.find(varName(S.Dst->Var));
  if (Flag != DeferredUnknownFlags.end())
    DeferredFlagConstants.erase(Flag->second);
}

// On success the protected body can already have filled the result.
// End that path there, instead of jumping over its return on failure.
// Do not take a load, conversion, call or missing-state check into a try.
bool HighCWriter::tryWriteSEHReturn(size_t &Index, int Indent) {
  const auto &Body = CurrentFunc->Body;
  const auto &S = Body[Index];
  if (!hasFallthroughExceptClause(S) || S.Body.empty() ||
      S.EHClauses.front().FinallyKind == HighEHClause::FinallyBody::WholeBody ||
      SEHLandingsBehind.count(&S) || FallthroughExceptArms.count(&S) ||
      sehTrySplitPoint(S) || GoLowered || InEHClauseBody || InSEHFinally ||
      !ItaniumInvokes.empty() || !IndirectReturnName.empty() ||
      currentVaStart() || stmtSuppressedAsDead(S))
    return false;
  auto Private = [&](const HighStmt &T) {
    return !T.AbnormalExit && !T.LeavesTry && !isLabelAddress(T.Addr) &&
           T.CxxContinuationReturnTargets.empty() && !SEHLandings.count(&T) &&
           !SEHLandingsBehind.count(&T);
  };
  size_t J = Index + 1;
  while (J < Body.size() && Body[J].Kind == StmtKind::Block &&
         Body[J].Body.empty() && Private(Body[J]) && stmtHiddenFromC(Body[J]))
    ++J;
  if (J + 1 >= Body.size())
    return false;
  const auto &Exit = Body[J];
  if (Exit.Kind != StmtKind::Return || !Private(Exit) ||
      !Exit.sourceAddress() || stmtHiddenFromC(Exit) ||
      stmtSuppressedAsDead(Exit))
    return false;
  const auto &Arm = S.EHClauseBodies.front();
  va_t Target = S.EHClauses.front().HandlerVA;
  if (Arm.empty()) {
    if (!CurrentFunc->ExceptionMetadata ||
        !CurrentFunc->ExceptionMetadata->ownsCode(Target))
      return false;
  } else {
    const auto &Last = Arm.back();
    if (Last.Kind != StmtKind::Goto || !Private(Last) || Last.sourceAddress())
      return false;
    Target = Last.GotoTarget;
  }
  if (Target != Body[J + 1].Addr || !isLabelAddress(Target) ||
      EmittedLabels.count(Target))
    return false;
  bool Crosses = false;
  walkStmts(S.Body, [&](const HighStmt &T) {
    Crosses |= T.Kind == StmtKind::Goto || T.LeavesTry || T.Addr == Target ||
               T.LoopHeaderAddr == Target;
  });
  walkStmts(Arm, [&](const HighStmt &T) {
    Crosses |= T.Addr == Target || T.LoopHeaderAddr == Target;
  });
  if (Crosses)
    return false;
  if (InferredVoid) {
    if (Exit.RetVal)
      return false;
  } else {
    const auto &Copy = S.Body.back();
    if (!FuncReturnType || FuncReturnType->Kind != NdTypeKind::Int ||
        !Exit.RetVal || Exit.RetVal->Kind != ExprKind::Var || !Copy.IsPhiCopy ||
        Copy.Kind != StmtKind::Assign || !Copy.Dst ||
        Copy.Dst->Kind != ExprKind::Var || stmtHiddenFromC(Copy) ||
        stmtSuppressedAsDead(Copy) || Exit.RetVal->Var != Copy.Dst->Var)
      return false;
    // This is the value of an already printed local, not a forwarded
    // expression, a memory location or an unavailable register.
    const auto &V = Exit.RetVal->Var;
    const auto Name = varName(V);
    if ((V.Kind != MedVar::Reg && V.Kind != MedVar::Temp) ||
        !AssignedNames.count(Name) || !Analysis.AssignedVars.count(Name) ||
        UnknownOnlyNames.count(Name) || DeferredUnknownFlags.count(Name) ||
        CopyForward.count(Name) || FieldForward.count(Name) ||
        ValueForward.count(Name) || placeVarText(*Exit.RetVal, 0) ||
        frameSlotVarText(*Exit.RetVal))
      return false;
  }
  writeMappedStmt(S, [&] { writeSEHTry(S, Indent, &Exit); });
  Index = J;
  return true;
}

// The statement writer recurses once per level of nesting. This body's
// locals are large, and inlined there they would sit in every level's
// frame: a long chain of nested tests then runs out of stack.
LLVM_ATTRIBUTE_NOINLINE
void HighCWriter::writeSEHTry(const HighStmt &Stmt, int Indent,
                              const HighStmt *Success) {
  // `__leave` ends the innermost __try block, so only this try's protected
  // body may use it, and only while nothing else runs on that exit: every
  // clause is an __except or a __finally printing an empty body.
  const std::vector<va_t> Leave = std::move(NextTryLeaveTargets);
  NextTryLeaveTargets.clear();
  const std::vector<va_t> OuterLeave = std::move(LeaveTargets);
  LeaveTargets.clear();
  llvm::scope_exit RestoreLeave([&] { LeaveTargets = OuterLeave; });
  // C forbids a goto into a __try body, but machine code may branch into
  // the middle of a protected range.  x64 SEH protection is by address,
  // so splitting an __except try at that entry into two consecutive tries
  // is equivalent and puts the label between them.  An inline handler body
  // would be copied, so only out-of-line handlers are split.  A __finally
  // runs on normal exit too, but an out-of-line one prints an empty body
  // (its normal-exit call is already explicit code), so each piece runs
  // nothing extra.
  if (const std::optional<size_t> K = sehTrySplitPoint(Stmt)) {
    std::vector<HighStmt> Split(2, Stmt);
    Split[0].Body.assign(Stmt.Body.begin(), Stmt.Body.begin() + *K);
    Split[1].Body.assign(Stmt.Body.begin() + *K, Stmt.Body.end());
    Split[1].Addr = Stmt.Body[*K].Addr;
    writeStmts(Split, Indent);
    return;
  }
  if (!Stmt.EHIsReducible || Stmt.EHClauses.size() != 1 ||
      Stmt.EHClauseBodies.size() != 1) {
    writeUnstructuredSEHRegion(Stmt, Indent);
    return;
  }
  const HighEHClause &Clause = Stmt.EHClauses.front();
  const FinallyPlan Plan = planFinally(Stmt, LeftClause.Exits);
  const bool Nests = Clause.Kind == HighEHClauseKind::SEHFinally &&
                     !InSEHFinally &&
                     declareNestedFinallies(Stmt, Plan, Indent);
  unsigned Number = 0;
  if (InSEHFinally)
    if (const auto It = NestedFinallies.find(&Stmt);
        It != NestedFinallies.end())
      Number = It->second;
  // A variable of this statement, from before the try until its end.
  const auto Keep = [&](const std::string &Variable) {
    writeCIndentedSnippet(OS,
                          (c_stub::ClangWinEH +
                           (Number ? "" : "{ volatile unsigned char ") +
                           Variable + " = 0;\n#endif\n")
                              .str(),
                          Indent);
  };
  const std::string Normal =
      c_stub::finallyVariable("__neverd_seh_normal", Number);
  const std::string Cleaned =
      c_stub::finallyVariable("__neverd_seh_cleaned", Number);
  const auto &Actions = Stmt.EHClauseBodies.front();
  // Where no path leaves the try normally, its __finally runs only for an
  // exception or a jump out: the test always holds. Clang answers 0 in the
  // inner of two such scopes that one jump leaves.
  const std::vector<HighStmt> *Always = nullptr;
  if (Clause.Kind == HighEHClauseKind::SEHFinally && !Plan.Test &&
      Actions.size() == 1 && testsAbnormalTermination(Actions.front()) &&
      !leavesTheTry(Stmt.Body)) {
    const auto Hidden = [this](const HighStmt &S) {
      return stmtHiddenFromC(S);
    };
    const auto LeftOut = [this](const HighStmt &S) {
      return isFallthroughTryExit(S);
    };
    if (stmtsAlwaysExit(Hidden, LeftOut, Stmt.Body,
                        printedTryBodyEnd(Hidden, LeftOut, Stmt.Body)))
      Always = &Actions.front().Body;
  }
  if (Plan.Once)
    Keep(Cleaned);
  llvm::SaveAndRestore<std::string> Track(TryEndFlag, Plan.Test ? Normal : "");
  if (Plan.Test)
    Keep(Normal);
  if (Plan.Transfer) {
    llvm::SmallVector<std::string, 1> Exits;
    for (va_t Target : Plan.Exits)
      Exits.push_back(finallyExitStatement(Target));
    if (Exits.empty())
      Exits.push_back("return;");
    c_stub::beginSEHTransfer(OS, Opts.TheArch, Plan.transfer(Number), Exits,
                             Indent);
  }
  emitIndent(Indent);
  OS << "__try {\n";
  if (Clause.Kind == HighEHClauseKind::SEHExcept &&
      HeldHandlers.count(Clause.HandlerVA)) {
    PrintedHolds.insert(Clause.HandlerVA);
    emitIndent(Indent + 1);
    OS << c_stub::SEHHold;
  }
  if (Clause.Kind == HighEHClauseKind::SEHExcept ||
      (Clause.Kind == HighEHClauseKind::SEHFinally &&
       Stmt.EHClauseBodies.front().empty()))
    LeaveTargets = Leave;
  std::map<size_t, std::string> Landings;
  {
    llvm::SaveAndRestore<std::map<size_t, std::string> *> Behind(
        LeftClause.Landings, Plan.LeavesAround && !LeftClause.Landings
                                 ? &Landings
                                 : LeftClause.Landings);
    writeTryBody(Stmt.Body, Indent + 1);
    if (Success)
      writeStmt(*Success, Indent + 1);
  }
  if (Plan.Test)
    writeCIndentedSnippet(
        OS, (c_stub::ClangWinEH + Normal + " = 1;\n#endif\n").str(),
        Indent + 1);
  TryEndFlag.clear();
  LeaveTargets.clear();
  // A filter that reads the frame of a function whose storage does not
  // stand for it would be called without one: C that did so must not
  // compile.
  if (sehFilterLacksFrame(Clause))
    OS << "#error \"the exception filter's frame has no form in this "
          "function\"\n";
  emitIndent(Indent);
  if (Clause.Kind == HighEHClauseKind::SEHFinally) {
    OS << "} __finally {\n";
    // Keep the termination handler's address visible next to its body, or
    // in place of one that could not be projected: C that ran none of it
    // must not compile.  A handler known to do nothing says so with an empty
    // statement, as its source can.
    emitIndent(Indent + 1);
    OS << "/* finally handler @ 0x" << llvm::utohexstr(Clause.FilterOrActionVA)
       << " */\n";
    if (Clause.FinallyKind == HighEHClause::FinallyBody::OutOfLine) {
      if (Actions.empty())
        OS << "#error \"the termination handler has no form in this "
              "function\"\n";
    } else if (stmtsEffectivelyEmpty(Stmt.EHClauseBodies.front())) {
      emitIndent(Indent + 1);
      OS << ";\n";
    }
    if (Plan.Once)
      writeCIndentedSnippet(OS,
                            (c_stub::ClangWinEH + "if (!" + Cleaned +
                             ") {\n    " + Cleaned + " = 1;\n#endif\n")
                                .str(),
                            Indent + 1);
    {
      const bool SavedHandler = InEHClauseBody;
      llvm::SaveAndRestore<bool> Cleanup(InSEHFinally, true);
      llvm::SaveAndRestore<bool> Returning(FinallyReturns,
                                           Plan.Transfer && Plan.Exits.empty());
      llvm::SaveAndRestore<FinallyClause> Left(
          LeftClause, FinallyClause{Plan.Exits, Number});
      llvm::SaveAndRestore<const HighStmt *> Guard(FinallyTest, Plan.Test);
      llvm::SaveAndRestore<std::string> Flag(FinallyTestFlag, Normal);
      InEHClauseBody = true;
      writeStmtsIsolated(Always ? *Always : Actions, Indent + 1, true);
      InEHClauseBody = SavedHandler;
    }
    if (Plan.Once)
      c_stub::endSEHTransfer(OS, Indent + 1);
  } else {
    OS << "} __except (";
    if (Clause.FilterOrActionVA == 0) {
      OS << "EXCEPTION_EXECUTE_HANDLER";
    } else if (Clause.FilterValue) {
      OS << sehFilterValueText(*Clause.FilterValue);
    } else {
      OS << sehFilterCallText(Clause);
    }
    OS << ") {\n";
    // GetExceptionCode() is only valid in the __except arm; the handler
    // code, attached here or at its label, reads the captured value.
    writeSEHExceptionCodeCapture(Clause.HandlerVA, Indent + 1);
    {
      const bool SavedHandler = InEHClauseBody;
      InEHClauseBody = true;
      const auto &Arm = Stmt.EHClauseBodies.front();
      if (Success && !Arm.empty())
        writeStmtsIsolated(Arm, Indent + 1, /*FreshEntry=*/true,
                           Arm.size() - 1);
      else
        writeTryBody(Arm, Indent + 1, true);
      InEHClauseBody = SavedHandler;
    }
    // An arm whose handler is where the try falls through ends there, and
    // so does a copy of one: its handler has no label of its own.
    if (!Success && Stmt.EHClauseBodies.front().empty() &&
        !FallthroughExceptArms.count(&Stmt) &&
        Clause.FinallyKind != HighEHClause::FinallyBody::WholeBody) {
      if (!CurrentFunc || !CurrentFunc->ExceptionMetadata ||
          !CurrentFunc->ExceptionMetadata->ownsCode(Clause.HandlerVA)) {
        emitIndent(Indent + 1);
        OS << "/* handler @ 0x" << llvm::utohexstr(Clause.HandlerVA) << " */\n";
      } else if (GotoTargets.count(Clause.HandlerVA)) {
        emitIndent(Indent + 1);
        OS << "goto " << blockLabel(Clause.HandlerVA) << ";\n";
      }
    }
  }
  emitIndent(Indent);
  OS << "}\n";
  if (InSEHFinally && Clause.Kind == HighEHClauseKind::SEHFinally &&
      Opts.TheArch == Arch::X86) {
    // After inlining a nested cleanup Clang can leave its EH3 state
    // active until the next call. A fault in that interval would run it
    // twice. Give the state transition a boundary before any later access.
    OS << c_stub::ClangWinEH;
    emitIndent(Indent);
    OS << "__asm__ __volatile__(\"\" ::: \"memory\");\n#endif\n";
  }
  if (Plan.Transfer)
    c_stub::endSEHTransfer(OS, Indent);
  if (!Number && Plan.Once)
    c_stub::endSEHTransfer(OS, Indent);
  if (!Number && Plan.Test)
    c_stub::endSEHTransfer(OS, Indent);
  if (!Landings.empty()) {
    std::string Text = (c_stub::ClangWinEH + "if (0) {\n").str();
    for (const auto &[Way, Label] : Landings)
      Text +=
          Label + ":\n" +
          c_stub::sehTransferStatements(Opts.TheArch, finallyTransfer(), Way);
    writeCIndentedSnippet(OS, Text + "}\n#endif\n", Indent);
  }
  if (Nests)
    c_stub::endSEHTransfer(OS, Indent);
}

std::string HighCWriter::discardedIntrinsicText(const HighExpr &E,
                                                std::string Text) const {
  // A vector instruction returns its register bits through a bit cast.
  // In a statement the operands still run, but no one takes those bits.
  if (E.Kind == ExprKind::Call && E.IntrinsicId != Intrinsic::None) {
    std::string Storage;
    if (plainText(Text, Storage).starts_with("__builtin_bit_cast("))
      return "(void)(" + Text + ")";
  }
  return Text;
}

void HighCWriter::writeActingParts(const HighExpr &E, int Indent) {
  for (const HighExpr *Part : highActingParts(E)) {
    emitIndent(Indent);
    if (Part->SourceObservedLoad && !Part->Operands.empty())
      OS << "(void)"
         << observedObjectText(Part->Type, *Part->Operands[0], false) << ";\n";
    else
      OS << "(void)(" << exprStr(*Part) << ");\n";
  }
}

// A set of allowed tags has one continuation and one rejection:
// if (tag != A) { if (tag != B) return error; } use(tag);
// Inspect the original tests so that each case keeps its source location.
// A switch must not capture a break belonging to an enclosing loop.
static llvm::SmallVector<const HighStmt *, 4>
allowedTagTests(const HighStmt &First) {
  llvm::SmallVector<const HighStmt *, 4> Tests;
  const HighStmt *Test = &First;
  const HighExpr *Key = nullptr;
  std::set<uint64_t> Values;
  while (Test && Test->Kind == StmtKind::If && Test->ElseBody.empty() &&
         Test->Cond && Test->Cond->Kind == ExprKind::BinOp &&
         Test->Cond->Op == NdOp::INT_NOTEQUAL &&
         Test->Cond->Operands.size() == 2) {
    const auto &L = Test->Cond->Operands[0];
    const auto &R = Test->Cond->Operands[1];
    if (!L || L->Kind != ExprKind::Var ||
        (L->Var.Kind != MedVar::Temp && L->Var.Kind != MedVar::Reg &&
         L->Var.Kind != MedVar::Param) ||
        !L->Type || L->Type->Kind != NdTypeKind::Int || !L->Type->Size ||
        L->Type->Size > sizeof(uint64_t) || (Key && !Key->structuralEq(*L)) ||
        !R || R->Kind != ExprKind::Const || !R->Type ||
        R->Type->Size != L->Type->Size ||
        isAddressProvenance(R->ConstProvenance))
      return {};
    Key = L.get();
    const auto Bits = llvm::maskTrailingOnes<uint64_t>(8 * L->Type->Size);
    if (!Values.insert(R->ConstVal & Bits).second)
      return {};
    Tests.push_back(Test);
    const auto &Body = Test->Body;
    Test = nullptr;
    for (const auto &Part : Body) {
      if (Part.Kind == StmtKind::Nop ||
          (Part.Kind == StmtKind::Block && Part.Body.empty()))
        continue;
      if (Test)
        return {};
      Test = &Part;
    }
  }
  if (!Test || Test->Kind != StmtKind::Return || Tests.size() < 2)
    return {};
  return Tests;
}

// A plain scalar carrier needs neither a storage projection nor a second
// write for availability. It can participate in an expression at the same
// point on the same path.
static bool plainScalarCarrier(HighCWriter &W, const HighExpr &E,
                               unsigned Bytes, bool AllowPointer = false) {
  if (E.Kind != ExprKind::Var ||
      (E.Var.Kind != MedVar::Temp && E.Var.Kind != MedVar::Reg))
    return false;
  const auto Word = [&](const TypeRef &T) {
    return T && T->Size == Bytes &&
           ((T->Kind == NdTypeKind::Int && !T->IsEnum) ||
            (AllowPointer && T->Kind == NdTypeKind::Ptr));
  };
  const auto Name = W.varName(E.Var);
  return Word(E.Type) && Word(W.declaredTypeNamed(Name)) &&
         !W.AddressTakenNames.count(Name) && !W.statedVariableTypeNamed(Name) &&
         !W.UnknownOnlyNames.count(Name) &&
         !W.DeferredUnknownFlags.count(Name) && !W.CopyForward.count(Name) &&
         !W.FieldForward.count(Name) && !W.ValueForward.count(Name) &&
         !W.placeVarText(E, 0) && !W.frameSlotVarText(E);
}

// A factory result can be published through one image word, then read
// back separately to initialize each field. A link to another initialized
// field identifies their common base. Preserve the publication and each
// subsequent read: no allocator signature or non-alias fact is implied.
namespace {
using PublishedRecord = HighCWriter::PublishedRecord;

static std::optional<PublishedRecord> publishedRecord(HighCWriter &W,
                                                      const HighFunc &F) {
  const auto &Body = F.Body;
  if (Body.size() < 5 || !W.Opts.Image || W.Opts.TheArch != Arch::X64 ||
      W.Opts.Format != BinaryFormat::ELF || !W.Opts.Image->is64Bit() ||
      !W.Opts.UseUnalignedPointers || !F.Params.empty() || F.IsVariadic ||
      F.SourceTypeHint || F.AnalysisOnly ||
      Body.back().Kind != StmtKind::Return || Body.back().RetVal ||
      !Body.back().CxxContinuationReturnTargets.empty() ||
      !(F.ReturnsNoValue ||
        (F.ReturnType && F.ReturnType->Kind == NdTypeKind::Void)))
    return {};
  constexpr unsigned Word = sizeof(uint64_t);
  auto Plain = [](const HighStmt &S) {
    return !S.KeepsName && !S.AbnormalExit && !S.LeavesTry && !S.IsPhiCopy &&
           !S.ObservedStore && S.MemoryOrdering == NdMemoryOrdering::None &&
           S.MemoryAddressSpace == NdMemoryAddressSpace::Default;
  };
  auto Integer = [](const HighExpr &E, unsigned Size) {
    return E.Type && E.Type->Kind == NdTypeKind::Int && E.Type->Size == Size &&
           !E.Type->IsEnum;
  };
  auto Carrier = [&](const HighStmt &S) {
    return S.Kind == StmtKind::Assign && Plain(S) && S.Dst &&
           S.Dst->Kind == ExprKind::Var &&
           (S.Dst->Var.Kind == MedVar::Temp ||
            S.Dst->Var.Kind == MedVar::Reg) &&
           S.Val && Integer(*S.Dst, Word) && Integer(*S.Val, Word);
  };
  auto Store = [&](const HighStmt &S) {
    return S.Kind == StmtKind::Store && Plain(S) && S.StoreAddr && S.StoreVal &&
           S.StoreVal->Type;
  };
  const auto &Make = Body[0], &Publish = Body[1];
  if (!Carrier(Make) || Make.Val->Kind != ExprKind::Call ||
      Make.Val->IsIndirectCall || Make.Val->IsTailCall ||
      Make.Val->SourceCallHint || Make.Val->IntrinsicId != Intrinsic::None ||
      isNoreturnCallExpr(*Make.Val) || !Store(Publish) ||
      Publish.StoreAddr->Kind != ExprKind::Const ||
      !Make.Dst->structuralEq(*Publish.StoreVal))
    return {};
  using Provenance = ConstantAddressProvenance;
  if (Publish.StoreAddr->ConstProvenance == Provenance::CodeAddress ||
      Publish.StoreAddr->ConstProvenance == Provenance::AddressFragment)
    return {};
  const auto Address = W.constAddress(*Publish.StoreAddr);
  if (!Address || *Address % Word ||
      W.Opts.Image->hasBytePatchIn(*Address, Word))
    return {};
  auto Literal = [](const HighExpr &V) {
    return V.Kind == ExprKind::Const && V.Type &&
           V.Type->Kind == NdTypeKind::Int &&
           (V.ConstProvenance == Provenance::Unknown ||
            V.ConstProvenance == Provenance::Scalar) &&
           V.AddressOwnerVA == InvalidVA;
  };
  // Only a size or a count and size. These words bound the view,
  // never the size of the allocation or the bytes actually stored.
  const auto &Args = Make.Val->Operands;
  if (Args.empty() || Args.size() > 2)
    return {};
  uint64_t Span = 1;
  for (const auto &E : Args) {
    if (!Literal(*E) || !E->ConstVal ||
        E->ConstVal > std::numeric_limits<int32_t>::max() / Span)
      return {};
    Span *= E->ConstVal;
  }
  auto Read = [&](const HighExpr &E) {
    return E.Kind == ExprKind::Load && Integer(E, Word) &&
           !E.SourceObservedLoad &&
           E.MemoryOrdering == NdMemoryOrdering::None &&
           E.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           E.Operands.size() == 1 &&
           E.Operands.front()->structuralEq(*Publish.StoreAddr);
  };
  auto Member = [&](const HighExpr &E,
                    const HighStmt *Captured) -> std::optional<uint64_t> {
    auto Base = [&](const HighExpr &B) {
      return Captured ? B.structuralEq(*Captured->Dst) : Read(B);
    };
    if (Base(E))
      return 0;
    if (E.Kind == ExprKind::BinOp && Integer(E, Word) &&
        E.Op == NdOp::INT_ADD && E.Operands.size() == 2 &&
        Base(*E.Operands[0]) && Literal(*E.Operands[1]))
      return E.Operands[1]->ConstVal;
    return {};
  };
  PublishedRecord Plan;
  Plan.Function = &F;
  Plan.Slot = *Address;
  bool HasLink = false;
  size_t I = 2;
  while (I < Body.size() - 1) {
    const HighStmt *Capture = nullptr;
    if (Carrier(Body[I]) && Read(*Body[I].Val))
      Capture = &Body[I++];
    const auto &S = Body[I];
    if (!Store(S)) {
      if (Capture)
        return {};
      break;
    }
    auto At = Member(*S.StoreAddr, nullptr);
    const uint16_t Bytes = S.StoreVal->Type->Size;
    if (!At || *At >= Span || Bytes > Span - *At ||
        (Bytes != 1 && Bytes != 2 && Bytes != 4 && Bytes != Word) ||
        !Integer(*S.StoreVal, Bytes))
      return {};
    std::optional<uint64_t> Link;
    if (Capture || !Literal(*S.StoreVal)) {
      Link = Member(*S.StoreVal, Capture);
      if (!Link || *Link == *At || Bytes != Word)
        return {};
      HasLink = true;
    } else if (S.StoreVal->ConstVal)
      return {};
    if (!Plan.Layout
             .emplace(*At, PublishedRecord::Field{Bytes, &S, Capture, Link})
             .second)
      return {};
    Plan.Order.push_back(*At);
    ++I;
  }
  if (!HasLink || !Plan.Layout.count(0))
    return {};
  Plan.End = I;
  // A compiler register scrub can stand between the initialization
  // and RET. It is not another observer of either private value.
  for (; I < Body.size() - 1; ++I) {
    const auto &S = Body[I];
    if ((S.Kind != StmtKind::Assign && S.Kind != StmtKind::ExprStmt) ||
        !S.Val || S.Val->Kind != ExprKind::Call ||
        (S.Val->IntrinsicId != Intrinsic::X87ReadControl &&
         S.Val->IntrinsicId != Intrinsic::X87LoadConstant))
      return {};
  }
  uint64_t End = 0;
  for (const auto &[At, Field] : Plan.Layout) {
    if (At < End || (Field.Link && !Plan.Layout.count(*Field.Link)))
      return {};
    End = At + Field.Bytes;
  }
  if (End != Span)
    return {};
  return Plan;
}
} // namespace

void HighCWriter::preparePublishedRecord(const HighFunc &F) {
  auto Plan = publishedRecord(*this, F);
  if (!Plan)
    return;
  const auto It = ImageObjects.find(Plan->Slot);
  if (It == ImageObjects.end() || imageBackingAddress(Plan->Slot))
    return;
  auto &Obj = It->second;
  const auto &Img = *Opts.Image;
  const auto *Segment = Img.getSegmentFor(Plan->Slot);
  if (DataSymbolBindings->count(Plan->Slot) || !Obj.Written || !Obj.Type ||
      Obj.Type->Kind != NdTypeKind::Int || Obj.Type->Size != sizeof(uint64_t) ||
      Obj.Type->IsEnum || Obj.Declared || Obj.DebugType ||
      !Obj.Symbol.empty() || !Obj.Header.empty() || Obj.UsesOriginalAddress ||
      Obj.CallSlot || Obj.AddressTaken || Obj.AtomicBytes ||
      Obj.HoldsPointers || Obj.NeedsEnclosingStorage || Obj.IndexedBytes ||
      Obj.String || Obj.PointsTo || Obj.ArrayBytes || Obj.WalkedBytes ||
      Obj.AlignedBytes || Obj.MemoryWidths.size() != 1 ||
      !Obj.MemoryWidths.count(sizeof(uint64_t)) || !Segment ||
      !Segment->isWritable() || Segment->isExecutable() ||
      Img.CodePtrRelocSlots.count(Plan->Slot) ||
      Img.DataPtrRelocSlots.count(Plan->Slot) ||
      imageObjectInitializer(Plan->Slot, Obj))
    return;
  Obj.Type = NdType::makePtr(NdType::makeVoid());
  Published = std::move(Plan);
}

bool HighCWriter::writePublishedRecord(const HighFunc &F, size_t End,
                                       int Indent) {
  const auto &Plan = Published;
  if (!Plan || Plan->Function != &F ||
      (Plan->End != End && (End != F.Body.size() || Plan->End + 1 != End)))
    return false;
  const auto &Slot = ImageObjects.at(Plan->Slot).Name;
  if (Slot.empty() || DeclaredCNames.count(Slot))
    return false;
  const auto &Make = F.Body[0], &Publish = F.Body[1];
  if (knownVoidCall(*Make.Val) || !DeferredUnknownFlags.empty() ||
      !LeaveTargets.empty() || !SEHLandingsBehind.empty() || FinallyTest)
    return false;
  if (stmtHiddenFromC(Make) || stmtHiddenFromC(Publish) ||
      stmtSuppressedAsDead(Make) || stmtSuppressedAsDead(Publish) ||
      !plainScalarCarrier(*this, *Make.Dst, sizeof(uint64_t)) ||
      Analysis.OmittedCallResults.count(&Make))
    return false;
  for (const auto &[Offset, Field] : Plan->Layout)
    if (stmtSuppressedAsDead(*Field.Store) || stmtHiddenFromC(*Field.Store) ||
        BitFieldStatements.count(Field.Store) ||
        (Field.Read && !stmtHiddenFromC(*Field.Read)))
      return false;
  const std::string Tag = "record_" + llvm::utohexstr(Plan->Slot);
  auto Out = [&](unsigned Extra = 0) -> auto & {
    emitIndent(Indent + Extra);
    return OS;
  };
  // The image provides the storage. State its pointer type here too:
  // the record is a view local to this initializer, not a unit type.
  Out() << "extern void *" << Slot << ";\n";
  Out() << "struct __attribute__((packed, may_alias)) " << Tag << " {\n";
  uint64_t Written = 0;
  for (const auto &[At, Field] : Plan->Layout) {
    if (At > Written)
      Out(1) << "uint8_t gap_" << llvm::utohexstr(Written) << "["
             << (At - Written) << "];\n";
    if (Field.Link)
      Out(1) << "void *";
    else
      Out(1) << "uint" << (Field.Bytes * 8) << "_t ";
    OS << "field_" << llvm::utohexstr(At) << ";\n";
    Written = At + Field.Bytes;
  }
  Out() << "};\n";
  writeMappedStmt(Publish, [&] {
    Out() << Slot << " = (void *)(uintptr_t)(";
    writeMappedStmt(Make, [&] { OS << exprStr(*Make.Val); });
    OS << ");\n";
  });
  auto Member = [&](uint64_t Offset) {
    return "((struct " + Tag + " *)" + Slot + ")->field_" +
           llvm::utohexstr(Offset);
  };
  for (const auto At : Plan->Order) {
    const auto &Field = Plan->Layout.at(At);
    writeMappedStmt(*Field.Store, [&] {
      Out() << Member(At) << " = ";
      if (Field.Link) {
        auto Value = [&] { OS << "&" << Member(*Field.Link); };
        if (Field.Read)
          writeMappedStmt(*Field.Read, Value);
        else
          Value();
      } else
        OS << "0";
      OS << ";\n";
    });
  }
  if (Plan->End < End)
    writeStmt(F.Body.back(), Indent);
  return true;
}

static const HighStmt *beforeAnchors(llvm::ArrayRef<HighStmt> Body) {
  while (!Body.empty()) {
    const auto &S = Body.back();
    if (S.Kind != StmtKind::Nop &&
        (S.Kind != StmtKind::Block || !S.Body.empty()))
      return &S;
    Body = Body.drop_back();
  }
  return nullptr;
}

// A single distinguished input maps to one of two literal results. Keep
// the other inputs unchanged rather than exposing an affine encoding of
// a comparison bit. The output is private and not an input of either test.
static bool writeKeyReplacement(HighCWriter &W, const HighStmt &Choice,
                                int Indent) {
  const auto Literal = [&](const HighExpr &E) {
    return E.Kind == ExprKind::Const && E.Type &&
           E.Type->Kind == NdTypeKind::Int && !E.Type->IsEnum &&
           !W.isAddressProvenance(E.ConstProvenance) &&
           E.AddressOwnerVA == InvalidVA;
  };
  const auto &Cond = *Choice.Cond;
  if (Cond.Kind != ExprKind::BinOp || Cond.Op != NdOp::INT_NOTEQUAL ||
      Cond.Operands.size() != 2 || !Literal(*Cond.Operands[1]) || W.GoLowered ||
      W.FinallyTest || !W.GotoTargets.empty() || !W.GotoTargetUses.empty() ||
      !W.ItaniumInvokes.empty() || !W.MsvcInvokes.empty() ||
      !W.SEHLandings.empty() || !W.SEHLandingsBehind.empty())
    return false;
  const auto One = [&](llvm::ArrayRef<HighStmt> Arm) -> const HighStmt * {
    const auto *S = beforeAnchors(Arm);
    if (!S || S->Kind != StmtKind::Assign || S->KeepsName || S->AbnormalExit ||
        S->LeavesTry || !S->Dst || !S->Val || !S->Val->Type ||
        S->Val->Type->Kind != NdTypeKind::Int || S->Val->Type->IsEnum ||
        W.stmtHiddenFromC(*S) || W.stmtSuppressedAsDead(*S) ||
        W.BitFieldStatements.count(S) ||
        beforeAnchors(Arm.take_front(S - Arm.data())) ||
        !plainScalarCarrier(W, *S->Dst, S->Val->Type->Size))
      return nullptr;
    return S;
  };
  const auto *Keep = One(Choice.Body);
  const auto *Change = One(Choice.ElseBody);
  if (!Keep || !Change || !Keep->Val->structuralEq(*Cond.Operands[0]) ||
      highSourceLocalIdentity(Keep->Dst->Var) !=
          highSourceLocalIdentity(Change->Dst->Var) ||
      W.varName(Keep->Dst->Var) != W.varName(Change->Dst->Var))
    return false;
  const auto Bytes = Keep->Val->Type->Size;
  if (!Bytes || Bytes > 8 || Change->Val->Type->Size != Bytes)
    return false;
  const auto Name = W.varName(Keep->Dst->Var);
  const auto &Key = W.lowBytesSource(*Keep->Val, Bytes);
  if (!Key.Type || !plainScalarCarrier(W, Key, Key.Type->Size) ||
      Name == W.varName(Key.Var))
    return false;
  const auto &Sum = W.lowBytesSource(*Change->Val, Bytes);
  const auto Scaled = [&](const HighExpr &E, NdOp Op) {
    return E.Kind == ExprKind::BinOp && E.Op == Op && E.Operands.size() == 2 &&
           E.Type && E.Type->Kind == NdTypeKind::Int && E.Type->Size >= Bytes &&
           !E.Type->IsEnum && Literal(*E.Operands[1]) &&
           E.Operands[1]->Type->Size >= Bytes;
  };
  if (!Scaled(Sum, NdOp::INT_ADD))
    return false;
  const auto &Product = *Sum.Operands[0];
  if (!Scaled(Product, NdOp::INT_MULT))
    return false;
  const auto &Bit = *Product.Operands[0];
  if (Bit.Kind != ExprKind::UnaryOp || Bit.Op != NdOp::INT_ZEXT ||
      Bit.Operands.size() != 1 || !Bit.Type ||
      Bit.Type->Kind != NdTypeKind::Int || Bit.Type->IsEnum ||
      Bit.Type->Size < Bytes)
    return false;
  const auto &Test = *Bit.Operands.front();
  if (Test.Kind != ExprKind::BinOp || Test.Operands.size() != 2 ||
      (Test.Op != NdOp::INT_EQUAL && Test.Op != NdOp::INT_NOTEQUAL) ||
      !Literal(*Test.Operands[1]))
    return false;
  const auto &Read = *Test.Operands[0];
  if (!Read.Type || Read.Type->Kind != NdTypeKind::Int || Read.Type->IsEnum ||
      !Read.Type->Size)
    return false;
  const auto &Carrier = W.lowBytesSource(Read, Read.Type->Size);
  if (!Carrier.Type || !plainScalarCarrier(W, Carrier, Carrier.Type->Size) ||
      W.varName(Carrier.Var) == Name)
    return false;
  // Both constants must fit the result even if it is read signed.
  const auto Base = Sum.Operands[1]->ConstVal,
             Delta = Product.Operands[1]->ConstVal;
  if (!Delta || !llvm::isUIntN(Bytes * 8 - 1, Base | Delta | (Base + Delta)))
    return false;
  auto &OS = W.OS;
  const auto Type = W.declaredTypeNamed(Name);
  W.writeMappedStmt(*Keep, [&] {
    OS << Name << " = "
       << W.assignedText(Type, *Keep->Val, W.exprStr(*Keep->Val)) << ";\n";
  });
  W.emitIndent(Indent);
  OS << "if (" << W.invertCondStr(Cond) << ") {\n";
  W.writeMappedStmt(*Change, [&] {
    W.emitIndent(Indent + 1);
    OS << "if (" << W.condStr(Test) << ") {\n";
    W.emitIndent(Indent + 2);
    OS << Name << " = " << W.constStr(Base + Delta, Type) << ";\n";
    W.emitIndent(Indent + 1);
    OS << "} else {\n";
    W.emitIndent(Indent + 2);
    OS << Name << " = " << W.constStr(Base, Type) << ";\n";
    W.emitIndent(Indent + 1);
    OS << "}\n";
  });
  W.emitIndent(Indent);
  OS << "}\n";
  return true;
}

// Both arms define one scalar and neither has another action. Keep each
// source definition on its operand, or on the common truth assignment.
static bool writeLiteralChoice(HighCWriter &W, const HighStmt &Choice) {
  const auto &Test = *Choice.Cond;
  if (Test.Kind != ExprKind::BinOp || !W.GotoTargets.empty() ||
      !W.GotoTargetUses.empty() || !W.ItaniumInvokes.empty() ||
      !W.MsvcInvokes.empty())
    return false;
  const bool Logical = Test.Op == NdOp::BOOL_AND || Test.Op == NdOp::BOOL_OR;
  if (!Logical &&
      ((Test.Op != NdOp::INT_EQUAL && Test.Op != NdOp::INT_NOTEQUAL) ||
       Test.Operands[0]->Kind != ExprKind::Var ||
       Test.Operands[1]->Kind != ExprKind::Const || Test.Operands[1]->ConstVal))
    return false;
  auto SetsLiteral = [&](const HighStmt &S) {
    return S.Kind == StmtKind::Assign && S.Dst && S.Val && S.Val->Type &&
           S.Val->Kind == ExprKind::Const && !S.Val->Type->IsEnum &&
           S.Val->Type->Kind == NdTypeKind::Int && !S.KeepsName &&
           !S.LeavesTry && !S.AbnormalExit && !W.stmtHiddenFromC(S) &&
           !W.stmtSuppressedAsDead(S) &&
           plainScalarCarrier(W, *S.Dst, S.Val->Type->Size);
  };
  const auto &Yes = Choice.Body.front();
  const auto &No = Choice.ElseBody.front();
  if (!SetsLiteral(Yes) || !SetsLiteral(No) ||
      Yes.Val->ConstVal == No.Val->ConstVal ||
      highSourceLocalIdentity(Yes.Dst->Var) !=
          highSourceLocalIdentity(No.Dst->Var) ||
      W.varName(Yes.Dst->Var) != W.varName(No.Dst->Var))
    return false;
  auto &OS = W.OS;
  const auto Name = W.varName(Yes.Dst->Var);
  const bool Bits = Yes.Val->ConstVal <= 1 && No.Val->ConstVal <= 1;
  if (Logical && Bits) {
    // C logical operators already produce exactly zero or one.
    const auto Predicate = W.condStr(Test);
    W.writeObserved(Yes, [&] {
      W.writeObserved(No, [&] {
        OS << Name << " = "
           << (Yes.Val->ConstVal ? Predicate : "!(" + Predicate + ")") << ";\n";
      });
    });
    return true;
  }
  // A conditional applies the usual arithmetic conversions before
  // assignment. Do not change a negative literal through an unsigned arm.
  const auto Type = W.declaredTypeNamed(Name);
  if (Logical || Bits || !Type->Size ||
      !llvm::isUIntN(Type->Size * 8 - 1, Yes.Val->ConstVal | No.Val->ConstVal))
    return false;
  auto Literal = [&](const HighStmt &Set) {
    W.writeMappedStmt(Set, [&] {
      OS << W.assignedText(Type, *Set.Val, W.exprStr(*Set.Val));
      if (Set.IsPhiCopy)
        OS << W.selectedAddressNote(*Set.Val);
    });
  };
  OS << Name << " = (" << W.condStr(Test) << ") ? ";
  Literal(Yes);
  OS << " : ";
  Literal(No);
  OS << ";\n";
  return true;
}

// A conditional store can expose whether it ran. Keep both tests on
// their original paths and record their conjunction in the private flag.
// Only an independent store can follow the flag assignment in C.
static bool writeChangeFlag(HighCWriter &W, const HighStmt &First, int Indent) {
  auto Steps = [](llvm::ArrayRef<HighStmt> Arm) {
    // Two actions suffice; a third rejects the shape without allocating.
    llvm::SmallVector<const HighStmt *, 3> Out;
    for (const auto &S : Arm) {
      if (S.Kind == StmtKind::Nop ||
          (S.Kind == StmtKind::Block && S.Body.empty()))
        continue;
      Out.push_back(&S);
      if (Out.size() > 2)
        break;
    }
    return Out;
  };
  if (First.Body.empty() || First.ElseBody.empty() || W.GoLowered ||
      !W.GotoTargets.empty() || !W.GotoTargetUses.empty() || W.FinallyTest ||
      !W.SEHLandings.empty() || !W.SEHLandingsBehind.empty() ||
      !W.LeaveTargets.empty() || W.InCxxCleanupBody || W.InEHClauseBody ||
      !W.ItaniumInvokes.empty() || !W.MsvcInvokes.empty())
    return false;
  const auto Body = Steps(First.Body);
  if (Body.size() != 1 || Body.front()->Kind != StmtKind::IfElse)
    return false;
  const auto &Test = *Body.front();
  const auto Yes = Steps(Test.Body);
  const auto No = Steps(Test.ElseBody);
  const auto Skip = Steps(First.ElseBody);
  if (!Test.Cond || Yes.size() != 2 || No.size() != 1 || Skip.size() != 1)
    return false;
  const auto &Write = *Yes.front();
  const auto &One = *Yes.back();
  if (Write.Kind != StmtKind::Store || !Write.StoreAddr || !Write.StoreVal ||
      Write.StoreVal->Kind != ExprKind::Const || Write.ObservedStore ||
      Write.MemoryOrdering != NdMemoryOrdering::None ||
      Write.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const HighExpr *Base = Write.StoreAddr.get();
  if (Base->Kind == ExprKind::BinOp && Base->Op == NdOp::INT_ADD &&
      Base->Operands[1]->Kind == ExprKind::Const)
    Base = Base->Operands[0].get();
  if (Base->Kind != ExprKind::Var || Base->Var.Kind != MedVar::Param)
    return false;
  for (auto *S : {&Test, &Write, &One, No.front(), Skip.front()})
    if (W.stmtHiddenFromC(*S) || W.stmtSuppressedAsDead(*S) || S->KeepsName ||
        S->AbnormalExit || S->LeavesTry || W.BitFieldStatements.count(S))
      return false;
  auto Bit = [&](const HighStmt &S, unsigned N) {
    return S.Kind == StmtKind::Assign && S.Val && S.Val->Type && S.Dst &&
           S.Val->Kind == ExprKind::Const && S.Val->ConstVal == N &&
           S.Val->Type->Kind == NdTypeKind::Int &&
           plainScalarCarrier(W, *S.Dst, S.Val->Type->Size) &&
           highSourceLocalIdentity(S.Dst->Var) ==
               highSourceLocalIdentity(One.Dst->Var) &&
           W.varName(S.Dst->Var) == W.varName(One.Dst->Var);
  };
  if (!Bit(One, 1) || !Bit(*No.front(), 0) || !Bit(*Skip.front(), 0))
    return false;
  const auto Name = W.varName(One.Dst->Var);
  if (Name == W.varName(Base->Var))
    return false;
  W.writeMappedStmt(One, [&] {
    W.OS << Name << " = ";
    W.writeObserved(*Skip.front(), [&] {
      W.OS << logicalConditionOperand(W.condStr(*First.Cond), /*IsAnd=*/true);
    });
    W.OS << " && ";
    W.writeMappedStmt(Test, [&] {
      W.writeObserved(*No.front(), [&] {
        W.OS << logicalConditionOperand(W.condStr(*Test.Cond), /*IsAnd=*/true);
      });
    });
    W.OS << ";\n";
  });
  W.emitIndent(Indent);
  W.OS << "if (" << Name << ") {\n";
  W.writeStmt(Write, Indent + 1, One.Addr);
  W.emitIndent(Indent);
  W.OS << "}\n";
  return true;
}

// A status register can double as the zero result of a failed range test.
//   status = poll(); if (status) status = 0;
//   else if (x) { if (x <= limit) status = 1; } else status = 0;
// On the edge without a copy, the first test already proved status == 0.
// Initialize the private name once, keeping the call and the two tests
// on their own operands. Never move an observable write across the call.
static bool writeGuardedFlag(HighCWriter &W, const HighStmt &Capture,
                             const HighStmt &Check, int Indent) {
  if (Capture.Kind != StmtKind::Assign || Check.Kind != StmtKind::IfElse ||
      !Capture.Val || Capture.Val->Kind != ExprKind::Call ||
      Capture.IsPhiCopy || !Capture.Dst || W.GoLowered || W.FinallyTest ||
      W.InCxxCleanupBody || W.InEHClauseBody || !W.GotoTargets.empty() ||
      !W.GotoTargetUses.empty() || !W.SEHLandings.empty() ||
      !W.SEHLandingsBehind.empty() || !W.LeaveTargets.empty() ||
      !W.ItaniumInvokes.empty() || !W.MsvcInvokes.empty())
    return false;
  const auto &Call = *Capture.Val;
  if (Call.IsIndirectCall || Call.IntrinsicId != Intrinsic::None ||
      !Call.Operands.empty() || !Call.Type ||
      Call.Type->Kind != NdTypeKind::Int || W.knownVoidCall(Call) ||
      isNoreturnCallExpr(Call) ||
      !plainScalarCarrier(W, *Capture.Dst, Call.Type->Size))
    return false;
  const auto Name = W.varName(Capture.Dst->Var);
  const auto Visible = [&](const HighStmt &S) {
    return !S.KeepsName && !S.LeavesTry && !S.AbnormalExit &&
           !W.BitFieldStatements.count(&S) && !W.stmtHiddenFromC(S) &&
           !W.stmtSuppressedAsDead(S);
  };
  const auto Anchor = [](const HighStmt &S) {
    return S.Kind == StmtKind::Nop ||
           (S.Kind == StmtKind::Block && S.Body.empty());
  };
  auto Single = [&](llvm::ArrayRef<HighStmt> Arm) -> const HighStmt * {
    const HighStmt *Only = nullptr;
    for (const auto &S : Arm) {
      if (Anchor(S))
        continue;
      if (Only || !Visible(S))
        return nullptr;
      Only = &S;
    }
    return Only;
  };
  const auto Same = [&](const ExprPtr &E) {
    return E && E->Kind == ExprKind::Var &&
           highSourceLocalIdentity(E->Var) ==
               highSourceLocalIdentity(Capture.Dst->Var) &&
           W.varName(E->Var) == Name &&
           plainScalarCarrier(W, *E, Call.Type->Size);
  };
  auto Sets = [&](const HighStmt *S, unsigned N) {
    return S && S->Kind == StmtKind::Assign && Same(S->Dst) && S->Val &&
           S->Val->Kind == ExprKind::Const && S->Val->ConstVal == N &&
           S->Val->Type && S->Val->Type->Kind == NdTypeKind::Int &&
           S->Val->Type->Size == Call.Type->Size;
  };
  auto Nonzero = [](const HighStmt &S) {
    return S.Kind == StmtKind::IfElse && S.Cond &&
           S.Cond->Kind == ExprKind::BinOp &&
           S.Cond->Op == NdOp::INT_NOTEQUAL &&
           S.Cond->Operands[1]->Kind == ExprKind::Const &&
           S.Cond->Operands[1]->ConstVal == 0;
  };
  if (!Nonzero(Check) || !Same(Check.Cond->Operands[0]) || !Visible(Capture) ||
      !Visible(Check))
    return false;
  const auto *Failure = Single(Check.Body);
  const auto *Present = Single(Check.ElseBody);
  if (!Sets(Failure, 0) || !Present || !Nonzero(*Present))
    return false;
  const auto &Arg = Present->Cond->Operands[0];
  const auto *Empty = Single(Present->ElseBody);
  const auto *Within = Single(Present->Body);
  if (Arg->Kind != ExprKind::Var || Arg->Var.Kind != MedVar::Param ||
      !Sets(Empty, 0) || !Within ||
      (Within->Kind != StmtKind::If && Within->Kind != StmtKind::IfElse) ||
      !Within->Cond || Within->Cond->Kind != ExprKind::BinOp ||
      (Within->Cond->Op != NdOp::INT_LESSEQUAL &&
       Within->Cond->Op != NdOp::INT_LESS) ||
      !Arg->structuralEq(*Within->Cond->Operands[0]) ||
      Within->Cond->Operands[1]->Kind != ExprKind::Const ||
      !llvm::all_of(Within->ElseBody, Anchor) || !Sets(Single(Within->Body), 1))
    return false;

  auto &OS = W.OS;
  W.emitIndent(Indent);
  W.writeMappedStmt(*Failure, [&] {
    W.writeObserved(*Empty, [&] { OS << Name << " = 0;\n"; });
  });
  W.emitIndent(Indent);
  OS << "if (";
  W.writeMappedStmt(Check, [&] {
    W.writeMappedStmt(Capture, [&] {
      const auto Type = W.declaredTypeNamed(Name);
      OS << "(" << typeToC(Type) << ")"
         << W.castOperandText(W.assignedText(Type, Call, W.exprStr(Call)));
    });
    OS << " == 0";
  });
  for (const auto *Test : {Present, Within}) {
    OS << " && ";
    W.writeMappedStmt(*Test, [&] {
      OS << logicalConditionOperand(W.condStr(*Test->Cond), /*IsAnd=*/true);
    });
  }
  OS << ") {\n";
  W.writeBracedBody(Within->Body, Indent + 1);
  W.emitIndent(Indent);
  OS << "}\n";
  return true;
}

// A private local can hold an intermediate even when the following
// condition short-circuits. Keep the normal assignment conversions.
static void writeCapture(HighCWriter &W, const HighStmt &S) {
  W.writeMappedStmt(S, [&] {
    const auto Name = W.varName(S.Dst->Var);
    W.OS << Name << " = "
         << W.assignedText(W.declaredTypeNamed(Name), *S.Val, W.exprStr(*S.Val))
         << ", ";
  });
}

// A bound on the input followed by a bound on the updated value can
// reject both with the same status. Keep the load and the computation
// on the right of ||: neither may run after the first rejection.
static bool writeRangeChecks(HighCWriter &W, llvm::ArrayRef<HighStmt> Rest,
                             int Indent) {
  if (Rest.size() < 4 || Rest[0].Kind != StmtKind::If ||
      Rest[1].Kind != StmtKind::Assign || Rest[2].Kind != StmtKind::Assign ||
      Rest[3].Kind != StmtKind::If || W.GoLowered || W.FinallyTest ||
      W.InCxxCleanupBody || W.InEHClauseBody || !W.GotoTargets.empty() ||
      !W.GotoTargetUses.empty() || !W.SEHLandings.empty() ||
      !W.SEHLandingsBehind.empty() || !W.LeaveTargets.empty() ||
      !W.ItaniumInvokes.empty() || !W.MsvcInvokes.empty() ||
      !W.DeferredUnknownFlags.empty())
    return false;
  const auto &First = Rest[0], &Read = Rest[1], &Update = Rest[2],
             &Second = Rest[3];
  auto Rejects = [](const HighStmt &S) {
    return S.Cond && S.Cond->Kind == ExprKind::BinOp && S.Body.size() == 1 &&
           S.Body.front().Kind == StmtKind::Return && S.Body.front().RetVal &&
           S.Body.front().RetVal->Kind == ExprKind::Const;
  };
  if (!Rejects(First) || !Rejects(Second) ||
      !First.Body.front().RetVal->structuralEq(*Second.Body.front().RetVal) ||
      W.formatReturnExpr(*First.Body.front().RetVal) !=
          W.formatReturnExpr(*Second.Body.front().RetVal))
    return false;
  for (auto *S : {&First, &Read, &Update, &Second, &First.Body.front(),
                  &Second.Body.front()})
    if (S->KeepsName || S->IsPhiCopy || S->LeavesTry || S->AbnormalExit ||
        W.BitFieldStatements.count(S) || W.stmtHiddenFromC(*S) ||
        W.stmtSuppressedAsDead(*S))
      return false;
  for (auto *S : {&Read, &Update})
    if (!S->Val || !S->Val->Type || S->Val->Type->Kind != NdTypeKind::Int ||
        !S->Dst || !plainScalarCarrier(W, *S->Dst, S->Val->Type->Size))
      return false;
  auto Reads = [](const HighExpr &Expr, const HighExpr &Local) {
    return llvm::any_of(Expr.Operands, [&](const ExprPtr &Arg) {
      const HighExpr *V = Arg.get();
      if (V->Kind == ExprKind::BinOp && V->Op == NdOp::SUBBYTES)
        V = V->Operands[0].get();
      return V->Kind == ExprKind::Var && highSourceLocalIdentity(V->Var) ==
                                             highSourceLocalIdentity(Local.Var);
    });
  };
  if (Read.Val->Kind != ExprKind::Load || Read.Val->SourceObservedLoad ||
      Read.Val->MemoryOrdering != NdMemoryOrdering::None ||
      Read.Val->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Update.Val->Kind != ExprKind::BinOp ||
      (Update.Val->Op != NdOp::INT_ADD && Update.Val->Op != NdOp::INT_SUB) ||
      !Reads(*Update.Val, *Read.Dst) || !Reads(*Second.Cond, *Update.Dst))
    return false;
  auto &OS = W.OS;
  W.writeMappedStmt(First, [&] {
    W.emitIndent(Indent);
    OS << "if ("
       << logicalConditionOperand(W.condStr(*First.Cond), /*IsAnd=*/false)
       << " || (";
    for (const auto *S : {&Read, &Update})
      writeCapture(W, *S);
    W.writeMappedStmt(Second, [&] { OS << W.condStr(*Second.Cond); });
    OS << ")) {\n";
    W.writeObserved(Second.Body.front(),
                    [&] { W.writeStmt(First.Body.front(), Indent + 1); });
    W.emitIndent(Indent);
    OS << "}\n";
  });
  return true;
}

// A sentinel check guards a call and a second test. Keep the memory read
// and call sequenced *inside* the second operand, in their original order.
// In particular this is not an eager HighIR BOOL_AND.
static bool writeGuardedCallTest(HighCWriter &W, const HighStmt &Guard,
                                 int Indent) {
  if (Guard.Kind != StmtKind::If || Guard.Body.size() < 2 ||
      Guard.Cond->Kind != ExprKind::BinOp ||
      (Guard.Cond->Op != NdOp::INT_NOTEQUAL &&
       Guard.Cond->Op != NdOp::INT_EQUAL) ||
      Guard.Cond->Operands[1]->Kind != ExprKind::Const || W.GoLowered ||
      W.FinallyTest || !W.GotoTargets.empty() || !W.GotoTargetUses.empty() ||
      !W.SEHLandings.empty() || !W.SEHLandingsBehind.empty() ||
      !W.ItaniumInvokes.empty() || !W.MsvcInvokes.empty())
    return false;
  const auto &Test = Guard.Body.back();
  if (Test.Kind != StmtKind::If || !Test.Cond || Test.Body.empty() ||
      Test.Cond->Kind != ExprKind::BinOp ||
      (Test.Cond->Op != NdOp::INT_EQUAL &&
       Test.Cond->Op != NdOp::INT_NOTEQUAL) ||
      Test.Cond->Operands[1]->Kind != ExprKind::Const ||
      W.stmtHiddenFromC(Test) || W.stmtSuppressedAsDead(Test) ||
      W.BitFieldStatements.count(&Test))
    return false;
  const auto Captures = llvm::ArrayRef(Guard.Body).drop_back();
  const auto *Loop = W.ContinuedLoop;
  const bool Retry = Loop && Loop->Body.size() >= 2 &&
                     &Loop->Body[Loop->Body.size() - 2] == &Guard &&
                     Loop->Body.back().Kind == StmtKind::Break &&
                     Guard.Cond->Op == NdOp::INT_NOTEQUAL &&
                     Test.Body.back().Kind == StmtKind::Continue;
  // A failure path can ask a routine for the address of its status,
  // returning early only for certain contents. Keep the captured pointer
  // itself in the expression: a later use must read the very same result.
  const auto &Read = Test.Cond->Operands[0];
  const auto &Capture = Captures.back();
  // A guarded load can feed both the truth test and a call inside the
  // arm. Capture it once on the RHS of &&. A false guard must not touch it.
  const auto *Consumer = stmtCallExpr(Test.Body.front());
  const bool Loaded =
      !Retry && !Test.LeavesTry && !Test.AbnormalExit && Captures.size() == 1 &&
      Capture.Dst && Capture.Val && Capture.Val->Kind == ExprKind::Load &&
      Capture.Val->MemoryOrdering == NdMemoryOrdering::None &&
      Capture.Val->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
      !W.stmtHiddenFromC(Capture) && Read->structuralEq(*Capture.Dst) &&
      isZeroConstant(*Test.Cond->Operands[1]) &&
      Test.Cond->Op == NdOp::INT_NOTEQUAL && Consumer &&
      Consumer->Kind == ExprKind::Call && !Consumer->IsIndirectCall &&
      Consumer->IntrinsicId == Intrinsic::None &&
      llvm::any_of(Consumer->Operands, [&](const ExprPtr &Arg) {
        return Arg->structuralEq(*Read);
      });
  if (!Retry && !Loaded &&
      (Test.Body.back().Kind != StmtKind::Return || Captures.size() != 1 ||
       !Capture.Dst || Capture.Dst->Kind != ExprKind::Var ||
       Read->Kind != ExprKind::Load ||
       !Capture.Dst->structuralEq(*Read->Operands[0]) ||
       W.stmtHiddenFromC(Capture)))
    return false;
  llvm::SmallVector<const HighStmt *, 2> Visible;
  for (const auto &S : Captures) {
    if (S.Kind != StmtKind::Assign || !S.Val || S.IsPhiCopy || S.KeepsName ||
        S.LeavesTry || S.AbnormalExit || W.BitFieldStatements.count(&S))
      return false;
    if (!Loaded && &S == &Captures.back()) {
      const auto *Call = returnedCall(*S.Val);
      if (!Call || W.knownVoidCall(*Call) || isNoreturnCallExpr(*Call) ||
          Call->IntrinsicId != Intrinsic::None)
        return false;
    } else if (S.Val->Kind != ExprKind::Load) {
      return false;
    }
    if (W.stmtHiddenFromC(S))
      continue;
    if ((!Visible.empty() && &S != &Captures.back()) ||
        W.stmtSuppressedAsDead(S) || !S.Val->Type ||
        (S.Val->Type->Kind != NdTypeKind::Int &&
         (Retry || S.Val->Type->Kind != NdTypeKind::Ptr)) ||
        !S.Dst ||
        !plainScalarCarrier(W, *S.Dst, S.Val->Type->Size,
                            /*AllowPointer=*/!Retry))
      return false;
    Visible.push_back(&S);
  }
  auto &OS = W.OS;
  OS << "if (" << W.exprStr(*Guard.Cond) << " && ";
  if (!Visible.empty()) {
    OS << "(";
    for (const HighStmt *S : Visible)
      writeCapture(W, *S);
  }
  W.writeMappedStmt(Test, [&] {
    OS << logicalConditionOperand(W.condStr(*Test.Cond), /*IsAnd=*/true);
  });
  if (!Visible.empty())
    OS << ")";
  OS << ") {\n";
  W.writeBracedBody(Test.Body, Indent + 1);
  W.emitIndent(Indent);
  OS << "}\n";
  return true;
}

void HighCWriter::writeStmtImpl(const HighStmt &Stmt, int Indent, va_t Next) {
  // A call that may unwind into a landing pad calls through the support
  // routine, which says when the pad receives its exception.
  if (!ItaniumInvokes.empty() && writeItaniumInvoke(Stmt, Indent, Next))
    return;
  // So does a call of a Go runtime entry, through its Go routine.
  if (GoLowered && writeGoStatement(Stmt, Indent))
    return;
  if (const auto Field = BitFieldStatements.find(&Stmt);
      Field != BitFieldStatements.end()) {
    if (!Field->second.empty()) {
      emitIndent(Indent);
      OS << Field->second << ";\n";
    }
    return;
  }
  if (stmtSuppressedAsDead(Stmt))
    return;
  const auto MemoryOperand = [this](const HighExpr &Call) {
    return [this, &Call](const HighExpr &E) {
      if (Call.IntrinsicId != Intrinsic::RequireAligned ||
          Call.Operands.empty() || Call.Operands.front().get() != &E)
        return intrinsicOperandStr(E);
      // An integer view can print as the pointer the local was declared
      // with. The guard masks the address bits of that actual C operand.
      const auto &Value = intrinsicOperandExpr(E);
      std::string Text = exprStr(Value);
      if (printsPointerValue(Value, Text) || printsPointerElement(Value, Text))
        return "(uintptr_t)(" + Text + ")";
      return Text;
    };
  };
  // Discarding a call's primary result can leave an expression statement.
  // Its other outputs still have the same definitions as in an assignment.
  const auto WriteIntrinsic = [&](const HighExpr &Call,
                                  const HighExpr *Primary) {
    auto Name = [this](const MedVar &V) { return varName(V); };
    auto Live = [this](const MedVar &V) {
      return !Analysis.DeadVars.count(varName(V));
    };
    auto Rendered = renderMemoryIntrinsicStatement(
        Opts.TheArch, Call, Primary, MemoryOperand(Call), Name,
        [&](const MedVar &V) {
          const bool OmittedPrimary = Primary &&
                                      (Primary->Kind == ExprKind::Var ||
                                       Primary->Kind == ExprKind::Phi) &&
                                      Primary->Var == V &&
                                      Analysis.OmittedCallResults.count(&Stmt);
          return !OmittedPrimary && Live(V);
        },
        [this](const HighExpr &E, uint16_t Width) {
          return isSameWidthUnsigned(E, Width);
        },
        Opts.Format == BinaryFormat::COFF,
        [this](const HighExpr &A, const HighExpr &B, uint64_t Bytes) {
          return disjointMemory(A, B, Bytes);
        },
        X86DivideErrorHelper, &X86SignedDivideChecks);
    if (Rendered.empty() && !Call.IntrinsicOutputs.empty()) {
      Rendered = reconstructedStackMemoryStatement(Call);
      if (Rendered.empty()) {
        Rendered = MultiOutputRender{Opts.Format != BinaryFormat::COFF}(
            Opts.TheArch, Call.IntrinsicId, Call.IntrinsicOutputs,
            Call.Operands, [this](const HighExpr &E) { return exprStr(E); },
            Name, Live);
        if (!Rendered.empty())
          HasCIntrinsics = true;
      }
    }
    if (Rendered.empty())
      return false;
    writeCIndentedSnippet(OS, Rendered, Indent);
    return true;
  };
  // C++ spells the Itanium runtime's rethrow of the caught exception.
  const auto SwitchEnum = [&](const HighExpr &Key, std::string &Selector,
                              auto HasNumericCase) {
    TypeRef Enum = enumTypeOfExpr(Key);
    // A parameter can still carry the register's integer type in HighIR.
    if (!Enum && (Key.Kind == ExprKind::Var || Key.Kind == ExprKind::Phi)) {
      std::string Storage;
      if (auto Ty = declaredTypeNamed(plainText(Selector, Storage));
          Ty && Ty->IsEnum)
        Enum = std::move(Ty);
    }
    // Cases can also name bit patterns with no enumerator. Unary plus
    // performs the same integer promotions as switch without guessing
    // the enumeration's underlying width or signedness.
    if (Enum && HasNumericCase(Enum) && !printsPointer(Key, Selector))
      Selector = "+(" + Selector + ")";
    return Enum;
  };
  if (Opts.StructuredExceptionSyntax &&
      (Stmt.Kind == StmtKind::Call || Stmt.Kind == StmtKind::ExprStmt ||
       Stmt.Kind == StmtKind::Assign)) {
    const HighExpr *Call =
        Stmt.Kind == StmtKind::Call ? Stmt.CallExpr.get() : Stmt.Val.get();
    if (Call && Call->Operands.empty() &&
        isItaniumRuntimeCall(*Call, "__cxa_rethrow")) {
      emitIndent(Indent);
      OS << "throw;\n";
      return;
    }
  }
  if (isRegistrationMaintenance(Stmt))
    return;
  switch (Stmt.Kind) {
  case StmtKind::Assign: {
    if (!Stmt.Dst || !Stmt.Val)
      return;
    if (writeDeferredUnknownCopy(Stmt, Indent))
      return;
    if (Stmt.Dst->Kind == ExprKind::Load && Stmt.Dst->Operands.size() == 1 &&
        Stmt.Dst->Operands[0] && Stmt.Dst->Type && Stmt.Val->Type &&
        Stmt.Dst->Type->Size == Stmt.Val->Type->Size &&
        Stmt.Dst->MemoryOrdering == NdMemoryOrdering::None &&
        Stmt.Dst->MemoryAddressSpace == NdMemoryAddressSpace::Default)
      if (auto Update = bitFieldUpdate(*Stmt.Dst->Operands[0], *Stmt.Val)) {
        emitIndent(Indent);
        OS << *Update << ";\n";
        break;
      }
    if ((Stmt.Dst->Kind == ExprKind::Var || Stmt.Dst->Kind == ExprKind::Phi)) {
      const std::string DestRaw = varName(Stmt.Dst->Var);
      const std::string Printed = printedForwardedVar(DestRaw, 0);
      // FieldForward dests print as `t1->m_pNext` / `bins[i]`.  Hiding any
      // Printed!=raw name also dropped `recordName = Get*(...)` after the temp
      // was renamed (`t2` → `recordName`).  A constructor's result prints as
      // its object, `&bins[i]`, and the call is still to be made.
      if ((Printed.find("->") != std::string::npos ||
           Printed.find('[') != std::string::npos) &&
          !highCExpressionHasEffect(*Stmt.Val))
        return;
      if (Printed.find('.') != std::string::npos &&
          Printed == exprStr(*Stmt.Val))
        return;
      if (auto Field = scalarRecordFieldDest(Printed, *Stmt.Val);
          Field && *Field == exprStr(*Stmt.Val))
        return;
    }
    if (Stmt.Dst->Kind == ExprKind::Load && !Stmt.Dst->Operands.empty() &&
        Stmt.Dst->Operands[0] &&
        Stmt.Dst->MemoryOrdering == NdMemoryOrdering::None) {
      const uint16_t AccessSize =
          Stmt.Val && Stmt.Val->Type ? Stmt.Val->Type->Size : 0;
      if (auto DestM = typedMemberAccess(*Stmt.Dst->Operands[0], AccessSize,
                                         /*EnterNestedAtZero=*/true,
                                         accessClassOf(Stmt.Val.get()))) {
        const std::string ValS = exprStr(*Stmt.Val);
        if (ValS == *DestM || ValS.find(*DestM) != std::string::npos)
          return;
      }
    }
    if (isCxxThrowExpr(Stmt.Val.get())) {
      emitIndent(Indent);
      writeCxxThrowExpr(Stmt, *Stmt.Val);
      OS << ";\n";
      break;
    }
    if (Stmt.Val->Kind == ExprKind::Call &&
        WriteIntrinsic(*Stmt.Val, Stmt.Dst.get()))
      break;
    if (Stmt.Val->Kind == ExprKind::Call &&
        (Stmt.Val->IntrinsicId == Intrinsic::Svc ||
         Stmt.Val->IntrinsicId == Intrinsic::ArmSvc)) {
      // SVC is rendered as a side-effecting asm statement. The lifted X0/R0
      // result cannot be assigned from a void asm expression. A use of that
      // result needs an explicit output model, rather than an invented value.
      if (!CurrentFunc ||
          (Stmt.Dst->Kind != ExprKind::Var && Stmt.Dst->Kind != ExprKind::Phi))
        throw std::invalid_argument("HighC cannot render an SVC result");
      bool ResultUsed = false;
      const MedVar Result = Stmt.Dst->Var;
      std::function<void(const HighExpr &)> FindUse = [&](const HighExpr &E) {
        if ((E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) &&
            E.Var == Result)
          ResultUsed = true;
        E.forEachChildExpr([&](const ExprPtr &Child) {
          if (Child)
            FindUse(*Child);
        });
      };
      walkStmts(CurrentFunc->Body, [&](const HighStmt &Use) {
        if (&Use == &Stmt || Analysis.DeadStmts.count(&Use) ||
            (InferredVoid && Use.Kind == StmtKind::Return))
          return;
        forEachRhsExprAndFilter(Use, [&](const ExprPtr &E) {
          if (E)
            FindUse(*E);
        });
      });
      if (ResultUsed)
        throw std::invalid_argument("HighC cannot render a live SVC result");
      emitIndent(Indent);
      OS << callStatementText(*Stmt.Val) << "\n";
      break;
    }
    // A call read through an integer view, `(uint32_t)f()`, is the call
    // where it returns nothing or never returns: C converts no void
    // expression, and nothing after a call that never returns reads it.
    const HighExpr *VoidCall = Stmt.Val.get();
    if (const HighExpr *Viewed = peelIntegerViewOps(VoidCall);
        Viewed && Viewed != VoidCall && Viewed->Kind == ExprKind::Call &&
        (knownVoidCall(*Viewed) || isNoreturnCallExpr(*Viewed)))
      VoidCall = Viewed;
    if (VoidCall != Stmt.Val.get() && isNoreturnCallExpr(*VoidCall)) {
      emitIndent(Indent);
      OS << callStatementText(*VoidCall) << "\n";
      break;
    }
    // A callee declared to return nothing leaves no value in the result
    // register. Keep the call; unknown-only carriers are diagnosed by their
    // observers and mixed carriers transport the availability flag above.
    if (knownVoidCall(*VoidCall) &&
        (Stmt.Dst->Kind == ExprKind::Var || Stmt.Dst->Kind == ExprKind::Phi)) {
      emitIndent(Indent);
      OS << callStatementText(*VoidCall) << "\n";
      writeVoidCallDestination(Stmt, Indent);
      break;
    }
    // A call with custom statement rendering can have live auxiliary outputs
    // even when its primary result is unused. Render those effects first.
    // A self call of a function printed `void` has no value to assign.
    if (isNoreturnCallExpr(*Stmt.Val) || isVoidSelfCall(*Stmt.Val) ||
        Analysis.OmittedCallResults.count(&Stmt) ||
        (Stmt.Val->Kind == ExprKind::Call && Stmt.Dst &&
         (Stmt.Dst->Kind == ExprKind::Var || Stmt.Dst->Kind == ExprKind::Phi) &&
         !isEmittedParamName(varName(Stmt.Dst->Var)) &&
         !DeclaredCNames.count(varName(Stmt.Dst->Var)) &&
         !DeclaredCNames.count(
             printedForwardedVar(varName(Stmt.Dst->Var), 0)))) {
      emitIndent(Indent);
      // Only an omitted result can be wrapped here. Unwrap exactly
      // the views that analyzeUnusedCallResults accepted.
      const HighExpr *Call = returnedCall(*Stmt.Val);
      OS << callStatementText(*Call) << "\n";
      break;
    }
    bool DeadIntrinsicResult = Stmt.Dst->Kind == ExprKind::Var &&
                               Analysis.DeadVars.count(varName(Stmt.Dst->Var));
    // A software interrupt (`int 2Dh`, the debug service) has no C spelling:
    // an asm block loads its register inputs and moves the result out.
    if (Stmt.Dst->Kind == ExprKind::Var) {
      const std::string Rendered = renderX86InterruptStatement(
          Opts.TheArch, *Stmt.Val,
          DeadIntrinsicResult ? "" : varName(Stmt.Dst->Var),
          Stmt.Dst->Type ? Stmt.Dst->Type->Size : 8,
          [this](const HighExpr &E) { return exprStr(E); });
      if (!Rendered.empty()) {
        emitRenderedStatement(Indent, Rendered);
        break;
      }
    }
    if (Stmt.Val->Kind == ExprKind::Call &&
        Stmt.Val->IntrinsicId != Intrinsic::None && DeadIntrinsicResult &&
        (isSideeffectIntrinsic(Stmt.Val->IntrinsicId) ||
         !intrinsicCName(Stmt.Val->IntrinsicId))) {
      emitIndent(Indent);
      OS << callStatementText(*Stmt.Val) << "\n";
      break;
    }
    if (Stmt.Dst->Kind == ExprKind::Load && !Stmt.Dst->Operands.empty()) {
      if (Stmt.Dst->MemoryOrdering == NdMemoryOrdering::None &&
          Stmt.Dst->MemoryAddressSpace == NdMemoryAddressSpace::Default)
        if (auto Slot =
                namedFrameSlot(*Stmt.Dst->Operands[0], Stmt.Dst->Type)) {
          if (isCompilerEHStore(Stmt, *Stmt.Val))
            break;
          if (isParamCopy(*Stmt.Val)) {
            if (auto Src = copyForwardSource(*Stmt.Val)) {
              auto It = CopyForward.find(*Slot);
              if (It != CopyForward.end() && It->second == *Src) {
                Analysis.DeadVars.insert(*Slot);
                break;
              }
            }
          }
          CopyForward.erase(*Slot);
          Analysis.DeadVars.erase(*Slot);
          uint64_t AndMask = 0;
          if (const HighExpr *Base = asAndWithConst(*Stmt.Val, AndMask)) {
            const HighExpr *P = peelIntegerViewOps(Base);
            if (!P)
              P = Base;
            bool Same = false;
            if (P->Kind == ExprKind::Load && !P->Operands.empty() &&
                P->Operands[0])
              if (auto Src = namedFrameSlot(*P->Operands[0]))
                Same = *Src == *Slot;
            if (!Same && (P->Kind == ExprKind::Var || P->Kind == ExprKind::Phi))
              Same = printedForwardedVar(varName(P->Var), 0) == *Slot;
            if (Same) {
              emitIndent(Indent);
              OS << formatInplaceAnd(*Slot, AndMask,
                                     Stmt.Val->Type ? Stmt.Val->Type->Size : 4)
                 << ";\n";
              break;
            }
          }
          const std::string ValueText = exprStr(*Stmt.Val);
          emitIndent(Indent);
          if (auto Field = scalarRecordFieldDest(*Slot, *Stmt.Val, ValueText))
            OS << *Field << " = ";
          else
            OS << *Slot << " = ";
          TypeRef ProjectedDestType = Stmt.Dst->Type;
          if (auto Disp = frameDisplacement(*Stmt.Dst->Operands[0])) {
            auto ProjectedSlot = FrameSlots.find(*Disp);
            if (ProjectedSlot != FrameSlots.end() &&
                ProjectedSlot->second.Type &&
                !(ProjectedDestType &&
                  ProjectedDestType->Size < ProjectedSlot->second.Type->Size))
              ProjectedDestType = ProjectedSlot->second.Type;
          }
          if (ProjectedDestType && ProjectedDestType->Kind == NdTypeKind::Ptr)
            OS << "(" << typeToC(ProjectedDestType) << ")(uintptr_t)("
               << ValueText << ")";
          else if (ProjectedDestType &&
                   ProjectedDestType->Kind == NdTypeKind::Int &&
                   (printsPointer(*Stmt.Val, ValueText) ||
                    callPrintsPointer(*Stmt.Val)))
            OS << "(" << typeToC(ProjectedDestType) << ")(uintptr_t)("
               << ValueText << ")";
          else
            OS << ValueText;
          OS << ";\n";
          break;
        }
      if (Stmt.Dst->MemoryAddressSpace == NdMemoryAddressSpace::Default) {
        if (auto VA = constAddress(*Stmt.Dst->Operands[0])) {
          if (auto Name = imageObjectName(*VA)) {
            // An integer the object's type holds converts implicitly, as
            // a store through any other path does (storedValueText).
            const TypeRef Declared = assignedImageObjectType(*VA);
            emitIndent(Indent);
            OS << *Name << " = "
               << assignedText(Declared, *Stmt.Val,
                               implicitIntegerConversion(*Stmt.Val, Declared)
                                   .value_or(exprStr(*Stmt.Val)))
               << ";\n";
            break;
          }
        }
      }
      auto ValueText = [&] {
        std::string Value = storedValueText(*Stmt.Val, Stmt.Dst->Type,
                                            Stmt.Dst->MemoryOrdering);
        // A pointer stored as an integer, as a value of the machine's pointer
        // type or one C declares a pointer, such as a local a typed call's
        // result types, is its address.
        if (Stmt.Dst->Type && Stmt.Dst->Type->Kind == NdTypeKind::Int &&
            ((Stmt.Val->Type && Stmt.Val->Type->Kind == NdTypeKind::Ptr) ||
             printsPointer(*Stmt.Val, Value) || callPrintsPointer(*Stmt.Val)))
          Value = "(" + typeToC(Stmt.Dst->Type) + ")(uintptr_t)(" + Value + ")";
        return Value;
      };
      if (Stmt.Dst->MemoryOrdering == NdMemoryOrdering::None &&
          Stmt.Dst->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
          writeFrameRecordStore(*Stmt.Dst->Operands[0], Stmt.Dst->Type,
                                *Stmt.Val, Indent, ValueText))
        break;
      std::string Value = ValueText();
      const auto Target =
          storeTarget(*Stmt.Dst->Operands[0], Stmt.Dst->MemoryAddressSpace);
      writeMemoryStore(
          Stmt.Dst->Type,
          memoryAddress(*Stmt.Dst->Operands[0], Stmt.Dst->MemoryAddressSpace),
          Value, Stmt.Dst->MemoryOrdering, Stmt.Dst->MemoryAddressSpace, Target,
          Indent);
      break;
    }
    if (Stmt.Dst->Kind == ExprKind::Var &&
        isCopyForwardDestination(Stmt.Dst->Var)) {
      const std::string DstName = varName(Stmt.Dst->Var);
      if (auto Src = copyForwardSource(*Stmt.Val)) {
        auto It = CopyForward.find(DstName);
        if (It != CopyForward.end() && It->second == *Src) {
          Analysis.DeadVars.insert(DstName);
          break;
        }
      } else {
        CopyForward.erase(DstName);
        Analysis.DeadVars.erase(DstName);
      }
    }
    emitIndent(Indent);
    if (Stmt.Dst->Kind == ExprKind::Var || Stmt.Dst->Kind == ExprKind::Phi) {
      // Variable destinations are lvalues, unlike exprStr's machine-value
      // projection of typed pointer parameters.
      const std::string DestName =
          printedForwardedVar(varName(Stmt.Dst->Var), 0);
      if (DestName.find("->") != std::string::npos ||
          DestName.find('[') != std::string::npos)
        return;
      uint64_t AndMask = 0;
      if (const HighExpr *Base = asAndWithConst(*Stmt.Val, AndMask)) {
        const HighExpr *P = peelIntegerViewOps(Base);
        if (!P)
          P = Base;
        bool Same = (P->Kind == ExprKind::Var || P->Kind == ExprKind::Phi) &&
                    printedForwardedVar(varName(P->Var), 0) == DestName;
        if (!Same && P->Kind == ExprKind::Load && !P->Operands.empty() &&
            P->Operands[0])
          if (auto Slot = namedFrameSlot(*P->Operands[0]))
            Same = *Slot == DestName;
        if (Same) {
          OS << formatInplaceAnd(DestName, AndMask,
                                 Stmt.Val->Type ? Stmt.Val->Type->Size : 4)
             << ";\n";
          break;
        }
      }
      auto DeclaredType = declaredParamType(Stmt.Dst->Var);
      if (!DeclaredType)
        DeclaredType = Stmt.Dst->Type;
      // The local's declaration owns its C type: a call's pointer parameter
      // types its assignments only as emitLocalDecls declared it.  A name that
      // a stack slot shares is declared as the slot, maybe an integer.
      const auto Declared = DeclaredCTypes.find(DestName);
      const bool DeclaredPointer = Declared != DeclaredCTypes.end() &&
                                   Declared->second &&
                                   Declared->second->Kind == NdTypeKind::Ptr;
      const bool DeclaredInteger = Declared != DeclaredCTypes.end() &&
                                   Declared->second &&
                                   Declared->second->Kind == NdTypeKind::Int;
      if (DeclaredInteger && DeclaredType &&
          DeclaredType->Kind == NdTypeKind::Ptr)
        DeclaredType = Declared->second;
      bool PointerTypeFromCall = false;
      if (auto It = PointerArgDestTypes.find(varName(Stmt.Dst->Var));
          It != PointerArgDestTypes.end() && It->second && !DeclaredInteger &&
          (!DeclaredPointer ||
           typeToC(Declared->second) == typeToC(It->second)) &&
          (!DeclaredType || DeclaredType->Kind == NdTypeKind::Int ||
           DeclaredType->Kind == NdTypeKind::Unknown ||
           (DeclaredType->Kind == NdTypeKind::Ptr &&
            (!DeclaredType->Pointee ||
             DeclaredType->Pointee->Kind != NdTypeKind::Struct ||
             DeclaredType->Pointee->SourceName.empty())))) {
        // emitLocalDecls projects this machine-width carrier as the call's
        // pointer argument. Render its assignments with the same C type.
        DeclaredType = It->second;
        PointerTypeFromCall = true;
      }
      // A local a typed call's pointer result declares takes what its other
      // assignments give as that pointer.
      bool PointerFromCallResult = false;
      if (const TypeRef Pointer = callResultPointerTypeNamed(DestName);
          Pointer && !DeclaredInteger &&
          (!DeclaredType || DeclaredType->Kind != NdTypeKind::Ptr)) {
        DeclaredType = Pointer;
        PointerFromCallResult = true;
      }
      // A local declared as a pointer, such as one a typed record's pointer
      // member gives its type (FieldForwardTypes), takes every value as one.
      bool PointerFromDeclaration = false;
      if (DeclaredPointer &&
          (!DeclaredType || DeclaredType->Kind != NdTypeKind::Ptr)) {
        DeclaredType = Declared->second;
        PointerFromDeclaration = true;
      }
      TypeRef ProjectedValueType = Stmt.Val->Type;
      if (Stmt.Val->Kind == ExprKind::Load && !Stmt.Val->Operands.empty() &&
          Stmt.Val->Operands[0]) {
        if (auto Disp = frameDisplacement(*Stmt.Val->Operands[0])) {
          auto Slot = FrameSlots.find(*Disp);
          if (Slot != FrameSlots.end() && Slot->second.Type)
            ProjectedValueType = Slot->second.Type;
        }
      }
      // A value C declares as a pointer, as such a local, a typed record's
      // pointer member or a pointer object of the image, gives an integer
      // its address.
      const TypeRef PrintedPointer = printedPointerType(*Stmt.Val);
      if (PrintedPointer &&
          (!ProjectedValueType || ProjectedValueType->Kind != NdTypeKind::Ptr))
        ProjectedValueType = PrintedPointer;
      // So does an element of a typed pointer that is a pointer itself, as
      // `((void**)v)[i]` is, or whose member at its start is one, as
      // `map->buckets[i].items` is.
      if ((!ProjectedValueType ||
           ProjectedValueType->Kind != NdTypeKind::Ptr) &&
          Stmt.Val->Kind == ExprKind::Load && !Stmt.Val->Operands.empty() &&
          Stmt.Val->Operands[0] && !frameDisplacement(*Stmt.Val->Operands[0]))
        if (const auto Element =
                typedIndexAccess(*Stmt.Val->Operands[0],
                                 Stmt.Val->Type ? Stmt.Val->Type->Size : 0,
                                 accessClassOf(Stmt.Val.get()));
            Element && Element->ElemType &&
            Element->ElemType->Kind == NdTypeKind::Ptr)
          ProjectedValueType = Element->ElemType;
      const std::string AddressText =
          PointerTypeFromCall ? addrStr(*Stmt.Val) : std::string();
      const bool DirectAddress =
          !AddressText.empty() && AddressText.front() == '&';
      MemoryLoadDestination LoadDestination;
      const auto DestinationType = DeclaredCTypes.find(DestName);
      if (auto View = PrintfLoads.find(DestName);
          View != PrintfLoads.end() &&
          View->second.Destination == Stmt.Dst.get() &&
          DestinationType != DeclaredCTypes.end() &&
          DestinationType->second == View->second.View)
        LoadDestination.IntegerView = View->second.View;
      if (Stmt.Val->Kind == ExprKind::Load &&
          (Stmt.Dst->Var.Kind == MedVar::Temp ||
           Stmt.Dst->Var.Kind == MedVar::Reg) &&
          DestName == varName(Stmt.Dst->Var) &&
          DestinationType != DeclaredCTypes.end() &&
          !AddressTakenNames.count(DestName) && !isAddressTakenSlot(DestName) &&
          !scalarRecordFieldDest(DestName, *Stmt.Val) && Stmt.Val->Type &&
          typeToC(DestinationType->second) == memoryTypeName(Stmt.Val->Type))
        LoadDestination.Name = DestName;
      const auto Choice = DeclaredPointer
                              ? recordChoiceText(*Stmt.Val, Declared->second)
                              : std::nullopt;
      const std::string ValueText =
          Choice          ? *Choice
          : DirectAddress ? AddressText
                          : exprStr(*Stmt.Val, 0, &LoadDestination);
      if (LoadDestination.Written) {
        OS << ValueText << ";\n";
        break;
      }
      if (PointerInitializer == &Stmt)
        OS << declarationToC(Declared->second, DestName) << " = ";
      else if (auto Field = scalarRecordFieldDest(DestName, *Stmt.Val))
        OS << *Field << " = ";
      else
        OS << DestName << " = ";
      if (DeclaredType && DeclaredType->Kind == NdTypeKind::Ptr) {
        // Its call's result, a value of its pointer type or a null pointer
        // constant needs no conversion.
        const TypeRef Printed = !PointerFromCallResult ? nullptr
                                : Stmt.Val->Kind == ExprKind::Call
                                    ? callResultType(*Stmt.Val)
                                    : callResultPointerType(*Stmt.Val);
        if (Choice)
          OS << ValueText;
        else if (auto Pointer =
                     implicitPointerConversion(*Stmt.Val, DeclaredType))
          OS << *Pointer;
        else if (DirectAddress)
          OS << "(" << typeToC(DeclaredType) << ")(" << ValueText << ")";
        else if ((PointerFromDeclaration || PointerTypeFromCall) &&
                 ((ProjectedValueType &&
                   ProjectedValueType->Kind == NdTypeKind::Ptr &&
                   typeToC(ProjectedValueType) == typeToC(DeclaredType) &&
                   printsPointer(*Stmt.Val, ValueText)) ||
                  sameDeclaredLocal(*Stmt.Val, ValueText, DeclaredType))) {
          // A local captures the member once. The member can point to a
          // qualified object even when their machine pointer types agree.
          if (Stmt.Val->Kind == ExprKind::Load && PrintedPointer &&
              (PrintedPointer->DisplayPointeeConst ||
               PrintedPointer->DisplayPointeeVolatile))
            OS << "(" << typeToC(DeclaredType) << ")"
               << castOperandText(ValueText);
          else
            OS << ValueText;
        } else if (PointerFromCallResult &&
                   ((Printed && typeToC(Printed) == typeToC(DeclaredType)) ||
                    (Stmt.Val->Kind == ExprKind::Const &&
                     Stmt.Val->ConstVal == 0)))
          OS << ValueText;
        else
          OS << "(" << typeToC(DeclaredType) << ")(uintptr_t)(" << ValueText
             << ")";
      } else if (const TypeRef IntegerDestination =
                     DeclaredType
                         ? (DeclaredType->Kind == NdTypeKind::Int ? DeclaredType
                                                                  : nullptr)
                     : DestinationType != DeclaredCTypes.end() &&
                             DestinationType->second &&
                             DestinationType->second->Kind == NdTypeKind::Int
                         ? DestinationType->second
                         : nullptr;
                 IntegerDestination &&
                 ((ProjectedValueType &&
                   ProjectedValueType->Kind == NdTypeKind::Ptr) ||
                  printsPointer(*Stmt.Val, ValueText) ||
                  printsPointerElement(*Stmt.Val, ValueText) ||
                  callPrintsPointer(*Stmt.Val)))
        OS << "(" << typeToC(IntegerDestination) << ")(uintptr_t)(" << ValueText
           << ")";
      else if (DeclaredType && DeclaredType->Kind == NdTypeKind::Int &&
               !ValueText.empty() &&
               (ValueText.front() == '&' || isStringLiteralText(ValueText)))
        OS << "(" << typeToC(DeclaredType) << ")(uintptr_t)(" << ValueText
           << ")";
      else if (auto Constant = localArgumentConstant(DestName, *Stmt.Val))
        OS << *Constant;
      else if (LoadDestination.IntegerView)
        OS << ValueText;
      else if (std::optional<std::string> Converted =
                   DestinationType != DeclaredCTypes.end() && !DirectAddress
                       ? implicitIntegerConversion(*Stmt.Val,
                                                   DestinationType->second)
                       : std::nullopt)
        OS << *Converted;
      // A local the unit declares a pointer takes an integer, as an indirect
      // call's result the cast of its callee types, as the address it is.
      else if (DestinationType != DeclaredCTypes.end() &&
               DestinationType->second &&
               DestinationType->second->Kind == NdTypeKind::Ptr &&
               printsAsInteger(*Stmt.Val, ValueText))
        OS << "(" << typeToC(DestinationType->second) << ")(uintptr_t)("
           << ValueText << ")";
      // A local C declares floating takes the integer of its width HighIR
      // assigns as the bits it is (strtod's double, read from the vector
      // register), and an integer one a floating value likewise.
      else if (const auto Float =
                   DestinationType != DeclaredCTypes.end()
                       ? floatArgumentText(*Stmt.Val, DestinationType->second)
                       : std::nullopt)
        OS << *Float;
      else if (std::optional<std::string> Bits =
                   DestinationType != DeclaredCTypes.end()
                       ? reinterpretedBits(DestinationType->second,
                                           Stmt.Val->Type, ValueText)
                       : std::nullopt)
        OS << *Bits;
      // A function the unit defines returns the integer its definition prints
      // (recordOfIntegerResult), which a record local takes as its bytes.
      else if (const std::optional<std::string> Bits =
                   DestinationType != DeclaredCTypes.end()
                       ? recordOfIntegerResult(DestinationType->second,
                                               *Stmt.Val, ValueText)
                       : std::nullopt)
        OS << *Bits;
      else
        OS << ValueText;
    } else {
      const std::string DestS = exprStr(*Stmt.Dst);
      const std::string ValS = exprStr(*Stmt.Val);
      if (!DestS.empty() &&
          (ValS == DestS || ValS.find(DestS) != std::string::npos))
        break;
      OS << DestS << " = " << ValS;
    }
    if (Stmt.IsPhiCopy)
      OS << selectedAddressNote(*Stmt.Val);
    OS << ";\n";
    if (PointerInitializer == &Stmt)
      OS << "\n";
    break;
  }

  case StmtKind::Store: {
    if (CurrentFunc && isSwiftErrorEntrySlot(*CurrentFunc, Stmt.StoreAddr) &&
        Stmt.StoreVal && Stmt.StoreVal->Type &&
        Stmt.StoreVal->Type->Size == 8 &&
        Stmt.MemoryOrdering == NdMemoryOrdering::None &&
        Stmt.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
      emitIndent(Indent);
      OS << "*" << varName(Stmt.StoreAddr->Var) << " = (void *)(uintptr_t)("
         << exprStr(*Stmt.StoreVal) << ");\n";
      break;
    }
    if (!Stmt.StoreAddr || !Stmt.StoreVal)
      return;
    if (Stmt.ObservedStore && Stmt.StoreVal->Type &&
        Stmt.MemoryOrdering == NdMemoryOrdering::None &&
        Stmt.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
      emitIndent(Indent);
      const auto &Type = Stmt.StoreVal->Type;
      auto Value = storedValueText(*Stmt.StoreVal, Type, Stmt.MemoryOrdering);
      // The volatile lvalue retains its pointer type even when the source
      // argument is rendered in its address-sized integer view.
      if (Type->Kind == NdTypeKind::Ptr)
        Value = assignedText(Type, *Stmt.StoreVal, std::move(Value));
      OS << observedObjectText(Type, *Stmt.StoreAddr, true) << " = " << Value
         << ";\n";
      break;
    }
    if (Stmt.MemoryOrdering == NdMemoryOrdering::None &&
        Stmt.MemoryAddressSpace == NdMemoryAddressSpace::Default)
      if (auto Update = bitFieldUpdate(*Stmt.StoreAddr, *Stmt.StoreVal)) {
        emitIndent(Indent);
        OS << *Update << ";\n";
        break;
      }
    {
      const uint16_t AccessSize =
          Stmt.StoreVal->Type ? Stmt.StoreVal->Type->Size : 0;
      if (auto Member = typedMemberAccess(*Stmt.StoreAddr, AccessSize,
                                          /*EnterNestedAtZero=*/true,
                                          accessClassOf(Stmt.StoreVal.get()))) {
        // Text containing a destination can still compute a new value (for
        // example a modular increment). Only an exact, ordinary self-load
        // proves this field assignment redundant.
        const HighExpr &Value = *Stmt.StoreVal;
        if (Stmt.MemoryOrdering == NdMemoryOrdering::None &&
            Stmt.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            Value.Kind == ExprKind::Load &&
            Value.MemoryOrdering == NdMemoryOrdering::None &&
            Value.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            Value.Operands.size() == 1 && Value.Operands[0] &&
            Stmt.StoreAddr->structuralEq(*Value.Operands[0]))
          break;
      }
    }
    if (isCompilerEHStore(Stmt, *Stmt.StoreVal))
      break;
    {
      int64_t Delta = 0;
      if (isInplaceAddStore(Stmt, Delta)) {
        if (std::string Inplace =
                formatInplaceAdd(Stmt.StoreVal->Type, *Stmt.StoreAddr, Delta);
            !Inplace.empty()) {
          emitIndent(Indent);
          OS << Inplace << ";\n";
          break;
        }
      }
      uint64_t AndMask = 0;
      if (isInplaceAndStore(Stmt, AndMask)) {
        if (auto Slot = namedFrameSlot(*Stmt.StoreAddr)) {
          emitIndent(Indent);
          OS << formatInplaceAnd(*Slot, AndMask,
                                 Stmt.StoreVal->Type ? Stmt.StoreVal->Type->Size
                                                     : 4)
             << ";\n";
          break;
        }
      }
    }
    // A float stored as its bits to a union member is stored to the union's
    // floating alternative of its width: `v->d = x`, not `v->i` the bits.
    if (Stmt.MemoryOrdering == NdMemoryOrdering::None &&
        Stmt.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        Stmt.StoreVal->Kind == ExprKind::BitCast &&
        Stmt.StoreVal->Operands.size() == 1 && Stmt.StoreVal->Operands[0] &&
        Stmt.StoreVal->Operands[0]->Type && Stmt.StoreVal->Type &&
        Stmt.StoreVal->Operands[0]->Type->Size == Stmt.StoreVal->Type->Size &&
        !namedFrameSlot(*Stmt.StoreAddr))
      if (const auto Member = floatAlternative(
              *Stmt.StoreAddr, *Stmt.StoreVal->Operands[0]->Type)) {
        emitIndent(Indent);
        OS << *Member << " = " << exprStr(*Stmt.StoreVal->Operands[0]) << ";\n";
        break;
      }
    if (Stmt.StoreAddr->SourcePointerType &&
        Stmt.StoreAddr->Kind == ExprKind::BinOp &&
        Stmt.StoreAddr->Op == NdOp::INT_ADD && Stmt.StoreVal &&
        Stmt.StoreVal->Type && Stmt.StoreVal->Type->Kind == NdTypeKind::Int &&
        Stmt.MemoryOrdering == NdMemoryOrdering::None &&
        Stmt.MemoryAddressSpace == NdMemoryAddressSpace::Default)
      if (auto Index =
              typedIndexAccess(*Stmt.StoreAddr, Stmt.StoreVal->Type->Size,
                               NdAccessClass::Integer)) {
        emitIndent(Indent);
        OS << Index->text() << " = " << exprStr(*Stmt.StoreVal) << ";\n";
        break;
      }
    if (Stmt.MemoryOrdering == NdMemoryOrdering::None &&
        Stmt.MemoryAddressSpace == NdMemoryAddressSpace::Default)
      if (auto Place = assignedPlace(*Stmt.StoreAddr,
                                     Stmt.StoreVal && Stmt.StoreVal->Type
                                         ? Stmt.StoreVal->Type->Size
                                         : 0,
                                     accessClassOf(Stmt.StoreVal.get()));
          Place && !namedFrameSlot(*Stmt.StoreAddr)) {
        bool Overlayed = false;
        if (auto Overlay =
                callOverlayIntegerMemberStore(Place->Text, *Stmt.StoreVal)) {
          Place->Text = std::move(*Overlay);
          Overlayed = true;
        }
        emitIndent(Indent);
        OS << Place->Text << " = ";
        std::string Value = exprStr(*Stmt.StoreVal);
        const TypeRef StoredType = Stmt.StoreVal->Type;
        const TypeRef MemberType = Place->Type;
        // Prefer decimal for small values in ordinary word-sized members.
        // Narrow tags, masks and symbolic addresses keep their spelling.
        if (!Overlayed && MemberType && MemberType->Kind == NdTypeKind::Int &&
            !MemberType->IsEnum && StoredType &&
            StoredType->Kind == NdTypeKind::Int &&
            (StoredType->Size == 4 || StoredType->Size == 8) &&
            MemberType->Size == StoredType->Size &&
            Stmt.StoreVal->Kind == ExprKind::Const &&
            (Stmt.StoreVal->ConstProvenance ==
                 ConstantAddressProvenance::Scalar ||
             Stmt.StoreVal->ConstProvenance ==
                 ConstantAddressProvenance::Unknown) &&
            Stmt.StoreVal->ConstVal <= limits::kDecimalConstThreshold &&
            !llvm::isShiftedMask_64(Stmt.StoreVal->ConstVal) &&
            Value == "0x" + llvm::utohexstr(Stmt.StoreVal->ConstVal))
          Value = std::to_string(Stmt.StoreVal->ConstVal);
        if (!Overlayed) {
          if (const auto Number = storedNumber(*Stmt.StoreVal, MemberType))
            Value = *Number;
          else if (const auto Bits =
                       reinterpretedBits(MemberType, StoredType, Value))
            Value = *Bits;
        }
        // A constant stored to an enumeration names its enumerator.
        if (MemberType && MemberType->Kind == NdTypeKind::Struct &&
            MemberType->IsEnum)
          if (const HighExpr *Const = peelIntegerViewOps(Stmt.StoreVal.get());
              Const && Const->Kind == ExprKind::Const)
            if (auto Name = enumeratorDisplay(MemberType, Const->ConstVal))
              Value = *Name;
        // A sign/zero-extended integer call can reuse an 8-byte pointer
        // field. Make the C conversion explicit without widening the store.
        if (!Overlayed && isIntegerOverlayStore(*Stmt.StoreVal) && MemberType &&
            MemberType->Kind == NdTypeKind::Ptr && StoredType &&
            StoredType->Kind == NdTypeKind::Int &&
            StoredType->Size == MemberType->Size) {
          const bool Signed = StoredType->IsSigned ||
                              (Stmt.StoreVal->Kind == ExprKind::UnaryOp &&
                               Stmt.StoreVal->Op == NdOp::INT_SEXT);
          Value = "(" + typeToC(MemberType) + ")(" +
                  (Signed ? "intptr_t" : "uintptr_t") + ")(" + Value + ")";
        } else if (!Overlayed && MemberType && StoredType &&
                   MemberType->Kind != NdTypeKind::Float &&
                   StoredType->Kind != NdTypeKind::Float &&
                   (MemberType->Kind == NdTypeKind::Ptr ||
                    StoredType->Kind == NdTypeKind::Ptr) &&
                   !isZeroConstant(*Stmt.StoreVal) && Place->Defined) {
          // A member the unit's definitions declare takes their type,
          // which C converts the stored bytes' type to only by a cast:
          // an address to a pointer of another type, or an integer.  An
          // address the code holds as an integer is cast as the address.
          // C converts an untyped pointer to an object pointer itself.
          const auto untyped = [&](const TypeRef &Type) {
            return Type && Type->Kind == NdTypeKind::Ptr &&
                   (!Type->Pointee ||
                    Type->Pointee->Kind == NdTypeKind::Void) &&
                   Type->Size == MemberType->Size;
          };
          const bool ObjectMember =
              MemberType->Kind == NdTypeKind::Ptr &&
              !(MemberType->Pointee &&
                MemberType->Pointee->Kind == NdTypeKind::Func);
          bool Untyped = untyped(StoredType);
          if (MemberType->Kind == NdTypeKind::Ptr)
            if (const HighExpr *Address =
                    peelIntegerViewOps(Stmt.StoreVal.get())) {
              if (Address != Stmt.StoreVal.get() && Address->Type &&
                  Address->Type->Kind == NdTypeKind::Ptr &&
                  Address->Type->Size == MemberType->Size) {
                Value = exprStr(*Address);
                Untyped = untyped(Address->Type);
              }
              // A parameter the signature types as a pointer, stored
              // whole, is its address.
              else if ((Address->Kind == ExprKind::Var ||
                        Address->Kind == ExprKind::Phi) &&
                       Address->Var.Kind == MedVar::Param)
                if (const TypeRef Declared = debugParamType(Address->Var);
                    Declared && Declared->Kind == NdTypeKind::Ptr &&
                    Declared->Size == MemberType->Size) {
                  Value = copyForwardName(varName(Address->Var));
                  Untyped = untyped(Declared);
                }
            }
          if (!(ObjectMember && Untyped))
            Value = "(__typeof__(" + Place->Text + "))(" + Value + ")";
        } else if (const TypeRef Integer =
                       !Overlayed && MemberType && !MemberType->IsEnum &&
                               MemberType->Kind == NdTypeKind::Int
                           ? MemberType
                       // An array a scalar writes whole is written through
                       // an integer of its width, but for a floating or a
                       // pointer value (typedMemberAccess).
                       : !Overlayed && MemberType && StoredType &&
                               MemberType->Kind == NdTypeKind::Array &&
                               accessClassOf(Stmt.StoreVal.get()) !=
                                   NdAccessClass::Floating &&
                               accessClassOf(Stmt.StoreVal.get()) !=
                                   NdAccessClass::Pointer
                           ? NdType::makeInt(StoredType->Size, false)
                           : nullptr;
                   Integer &&
                   (printsPointerValue(*Stmt.StoreVal, Value) ||
                    printsPointerElement(*Stmt.StoreVal, Value) ||
                    pointerNeedsIntegerView(declaredTypeNamed(Value)))) {
          // An integer member takes a value printed as a pointer only by a
          // cast, as Go's `g->lockedm = g->m` stores an m's address to a
          // muintptr.
          Value = throughAddressInteger(Integer, Value);
        }
        OS << Value;
        OS << ";\n";
        break;
      }
    if (Stmt.MemoryOrdering == NdMemoryOrdering::None &&
        Stmt.MemoryAddressSpace == NdMemoryAddressSpace::Default)
      if (auto Slot = namedFrameSlot(*Stmt.StoreAddr, Stmt.StoreVal->Type)) {
        if (isParamCopy(*Stmt.StoreVal)) {
          if (auto Src = copyForwardSource(*Stmt.StoreVal)) {
            auto It = CopyForward.find(*Slot);
            if (It != CopyForward.end() && It->second == *Src) {
              Analysis.DeadVars.insert(*Slot);
              break;
            }
          }
        }
        CopyForward.erase(*Slot);
        Analysis.DeadVars.erase(*Slot);
        const std::string ValueText = exprStr(*Stmt.StoreVal);
        emitIndent(Indent);
        if (auto Field =
                scalarRecordFieldDest(*Slot, *Stmt.StoreVal, ValueText))
          OS << *Field << " = ";
        else
          OS << *Slot << " = ";
        TypeRef ProjectedDestType = Stmt.StoreVal->Type;
        if (auto Disp = frameDisplacement(*Stmt.StoreAddr)) {
          auto ProjectedSlot = FrameSlots.find(*Disp);
          if (ProjectedSlot != FrameSlots.end() && ProjectedSlot->second.Type &&
              !(ProjectedDestType &&
                ProjectedDestType->Size < ProjectedSlot->second.Type->Size))
            ProjectedDestType = ProjectedSlot->second.Type;
        }
        if (ProjectedDestType && ProjectedDestType->Kind == NdTypeKind::Ptr)
          OS << "(" << typeToC(ProjectedDestType) << ")(uintptr_t)("
             << ValueText << ")";
        else if (ProjectedDestType &&
                 ProjectedDestType->Kind == NdTypeKind::Int &&
                 (printsPointerValue(*Stmt.StoreVal, ValueText) ||
                  printsPointerElement(*Stmt.StoreVal, ValueText)))
          OS << "(" << typeToC(ProjectedDestType) << ")(uintptr_t)("
             << ValueText << ")";
        else if (const auto Number =
                     storedNumber(*Stmt.StoreVal, ProjectedDestType))
          OS << *Number;
        else if (const auto Bits = reinterpretedBits(
                     ProjectedDestType, Stmt.StoreVal->Type, ValueText))
          OS << *Bits;
        else
          OS << ValueText;
        OS << ";\n";
        break;
      }
    // An ordered store is an atomic one, which an assignment to the object
    // is not: it keeps the memory helper below.
    if (Stmt.MemoryOrdering == NdMemoryOrdering::None &&
        Stmt.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
      if (auto VA = constAddress(*Stmt.StoreAddr)) {
        if (auto Name = imageObjectName(*VA)) {
          emitIndent(Indent);
          OS << *Name << " = ";
          // An integer the object's type holds converts implicitly, as a
          // store through any other path does (storedValueText).
          const TypeRef Declared = assignedImageObjectType(*VA);
          OS << assignedText(Declared, *Stmt.StoreVal,
                             implicitIntegerConversion(*Stmt.StoreVal, Declared)
                                 .value_or(exprStr(*Stmt.StoreVal)));
          OS << ";\n";
          break;
        }
      }
    }
    if (Stmt.MemoryOrdering == NdMemoryOrdering::None &&
        Stmt.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        writeFrameRecordStore(
            *Stmt.StoreAddr, Stmt.StoreVal->Type, *Stmt.StoreVal, Indent, [&] {
              return storedValueText(*Stmt.StoreVal, Stmt.StoreVal->Type,
                                     Stmt.MemoryOrdering);
            }))
      break;
    const auto Target = storeTarget(*Stmt.StoreAddr, Stmt.MemoryAddressSpace);
    writeMemoryStore(Stmt.StoreVal->Type,
                     memoryAddress(*Stmt.StoreAddr, Stmt.MemoryAddressSpace),
                     storedValueText(*Stmt.StoreVal, Stmt.StoreVal->Type,
                                     Stmt.MemoryOrdering),
                     Stmt.MemoryOrdering, Stmt.MemoryAddressSpace, Target,
                     Indent);
    break;
  }

  case StmtKind::Call:
    if (!Stmt.CallExpr)
      return;
    // An x86 RET's jump to a word other than its return address, which C
    // reaches only in assembly; nothing runs after it.
    if (const HighExpr &Call = *Stmt.CallExpr;
        Call.IntrinsicId == Intrinsic::X86ReturnTransfer &&
        Call.Operands.size() == 2 && Call.Operands[0] && Call.Operands[1] &&
        Call.Operands[1]->Kind == ExprKind::Const) {
      writeCIndentedSnippet(
          OS,
          renderX86ReturnTransfer(
              Stmt.sourceAddress(),
              static_cast<int64_t>(Call.Operands[1]->ConstVal),
              exprStr(*Call.Operands[0])),
          Indent);
      emitIndent(Indent);
      OS << "__builtin_unreachable();\n";
      break;
    }
    if (isCxxThrowExpr(Stmt.CallExpr.get())) {
      emitIndent(Indent);
      writeCxxThrowExpr(Stmt, *Stmt.CallExpr);
      OS << ";\n";
      break;
    }
    // An instruction reading fixed registers loads them in an `__asm` block,
    // as a software interrupt does.
    if (x86UsesImplicitRegisterAsm(Stmt.CallExpr->IntrinsicId)) {
      const std::string Rendered = renderX86InterruptStatement(
          Opts.TheArch, *Stmt.CallExpr, "", 0,
          [this](const HighExpr &E) { return exprStr(E); });
      if (!Rendered.empty()) {
        emitRenderedStatement(Indent, Rendered);
        break;
      }
    }
    // The ABI or the projected frame proves this check always passes.
    if (frameStorageAlignmentHolds(*Stmt.CallExpr))
      break;
    if (WriteIntrinsic(*Stmt.CallExpr, nullptr))
      break;
    emitIndent(Indent);
    OS << callStatementText(*Stmt.CallExpr) << "\n";
    break;

  case StmtKind::Return: {
    auto MissingLocal = [&](const MedVar &V) {
      // A normal invoke result is a field of the call record, not an
      // unassigned function local. Its substitution is scoped to this use.
      if (V.Kind == MedVar::Temp && SubstitutedVarNames.count(V.Id))
        return false;
      return !Analysis.AssignedVars.count(varName(V)) &&
             (V.Kind != MedVar::Param ||
              (InEHClauseBody && !exceptionClausesUseFunctionFrame()));
    };
    // A va_start forwarder ends its va_list before it returns, after the
    // returned value, which may read the list, is taken.
    if (currentVaStart()) {
      const bool Unknown = !Stmt.RetVal ||
                           Stmt.RetVal->Kind == ExprKind::Undef ||
                           (Stmt.RetVal->Kind == ExprKind::Var &&
                            MissingLocal(Stmt.RetVal->Var));
      if (IndirectReturnName.empty() && !InferredVoid && !Unknown) {
        const std::string Value = formatReturnExpr(*Stmt.RetVal);
        if (Value.find(VaListName) != std::string::npos) {
          const std::string Result = MemoryIdentifiers.allocate("va_result");
          emitIndent(Indent);
          OS << "{\n";
          emitIndent(Indent + 1);
          OS << declaredAs(FuncReturnType, Result) << " = " << Value << ";\n";
          emitIndent(Indent + 1);
          OS << "va_end(" << VaListName << ");\n";
          emitIndent(Indent + 1);
          OS << "return " << Result << ";\n";
          emitIndent(Indent);
          OS << "}\n";
        } else {
          emitIndent(Indent);
          OS << "va_end(" << VaListName << ");\n";
          emitIndent(Indent);
          OS << "return " << Value << ";\n";
        }
        break;
      }
      if (!InferredVoid || !Stmt.RetVal || !returnedCall(*Stmt.RetVal)) {
        emitIndent(Indent);
        OS << "va_end(" << VaListName << ");\n";
      }
    }
    emitIndent(Indent);
    if (!IndirectReturnName.empty() &&
        (InferredVoid || !Stmt.RetVal || Stmt.RetVal->Kind == ExprKind::Undef ||
         (Stmt.RetVal->Kind == ExprKind::Var &&
          MissingLocal(Stmt.RetVal->Var))))
      OS << "return " << IndirectReturnName << ";\n";
    else if (InferredVoid) {
      // A function inferred `void` can return what a callee left in the
      // result register, as a thunk of a `void` routine does: the call runs
      // all the same.
      if (const HighExpr *Call =
              Stmt.RetVal ? returnedCall(*Stmt.RetVal) : nullptr) {
        OS << callStatementText(*Call) << "\n";
        emitIndent(Indent);
        if (currentVaStart()) {
          OS << "va_end(" << VaListName << ");\n";
          emitIndent(Indent);
        }
      }
      if (FinallyReturns)
        c_stub::resumeSEHParent(OS, Opts.TheArch, finallyTransfer(), 1, {},
                                Indent);
      else
        OS << "return;\n";
    } else if (!Stmt.RetVal || Stmt.RetVal->Kind == ExprKind::Undef ||
               (Stmt.RetVal->Kind == ExprKind::Var &&
                !isPlatformRegisterEntry(*Stmt.RetVal) &&
                !isCallerFrameEntry(*Stmt.RetVal) &&
                MissingLocal(Stmt.RetVal->Var)))
      OS << "__builtin_trap(); "
         << failClosedComment("no recovered result", Stmt.sourceAddress())
         << "\n";
    else
      OS << "return " << formatReturnExpr(*Stmt.RetVal) << ";\n";
    if (!IndirectReturnName.empty() && !InEHClauseBody && !InCxxCleanupBody)
      PrintedIndirectReturn = true;
    break;
  }

  case StmtKind::If:
  case StmtKind::IfElse: {
    if (!Stmt.Cond)
      return;
    const bool HasBody = !stmtsEffectivelyEmpty(Stmt.Body);
    const bool HasElse =
        Stmt.Kind == StmtKind::IfElse && !stmtsEffectivelyEmpty(Stmt.ElseBody);
    if (!HasBody && !HasElse) {
      writeActingParts(*Stmt.Cond, Indent);
      return;
    }

    // An actual label or a replacement statement still needs its own line.
    // Only join the keywords: print the child through writeStmts as usual,
    // including source positions and facts local to that path.
    auto PlainArm = [&](const std::vector<HighStmt> &Arm) {
      if (Arm.size() != 1 || GoLowered)
        return false;
      const auto *S = &Arm.front();
      return S != FinallyTest && !SEHLandings.count(S) &&
             !SEHLandingsBehind.count(S) && !BitFieldStatements.count(S);
    };
    auto CanJoin = [&](const std::vector<HighStmt> &Arm) {
      if (!PlainArm(Arm))
        return false;
      const auto &First = Arm.front();
      // One whose ways print nothing prints as what its condition does.
      return (First.Kind == StmtKind::If || First.Kind == StmtKind::IfElse) &&
             (!stmtsEffectivelyEmpty(First.Body) ||
              !stmtsEffectivelyEmpty(First.ElseBody)) &&
             !GotoTargets.count(First.Addr);
    };
    if (ElseIf != &Stmt)
      emitIndent(Indent);
    if (HasElse && ElseIf != &Stmt && writeKeyReplacement(*this, Stmt, Indent))
      break;
    if (HasElse && ElseIf != &Stmt && writeChangeFlag(*this, Stmt, Indent))
      break;
    if (HasElse && ElseIf != &Stmt && PlainArm(Stmt.Body) &&
        PlainArm(Stmt.ElseBody) && writeLiteralChoice(*this, Stmt))
      break;
    if (Stmt.Kind == StmtKind::If && ElseIf != &Stmt &&
        Stmt.Cond->Op == NdOp::INT_NOTEQUAL && !GoLowered &&
        GotoTargets.empty() && GotoTargetUses.empty() && !FinallyTest &&
        SEHLandings.empty() && ItaniumInvokes.empty() && MsvcInvokes.empty()) {
      const auto Tags = allowedTagTests(Stmt);
      if (!Tags.empty()) {
        const auto &Key = *Stmt.Cond->Operands[0];
        auto Selector = exprStr(Key);
        const auto Enum = SwitchEnum(Key, Selector, [&](const TypeRef &Ty) {
          return llvm::any_of(Tags, [&](const HighStmt *Test) {
            return !enumeratorDisplay(Ty, Test->Cond->Operands[1]->ConstVal);
          });
        });
        if (printsPointer(Key, Selector))
          Selector = "(uintptr_t)(" + Selector + ")";
        OS << "switch (" << Selector << ") {\n";
        for (auto *Test : Tags) {
          const auto Value = Test->Cond->Operands[1]->ConstVal;
          emitIndent(Indent);
          writeObserved(*Test, [&] {
            OS << "case ";
            if (auto Name = enumeratorDisplay(Enum, Value))
              OS << *Name;
            else
              OS << constStr(Value, Key.Type);
            OS << ":\n";
          });
        }
        emitIndent(Indent + 1);
        OS << "break;\n";
        emitIndent(Indent);
        OS << "default:\n";
        writeBracedBody(Tags.back()->Body, Indent + 1);
        emitIndent(Indent);
        OS << "}\n";
        break;
      }
    }
    // Two small tests with the same bypass require just one level.
    // The second operand remains short-circuited and owns its source span.
    // A named comparison is still a short test through an integer
    // view. Inspect the underlying names, but print the original casts.
    auto Simple = [&](const ExprPtr &E) {
      auto Name = [](const HighExpr *X) {
        return X && (X->Kind == ExprKind::Var || X->Kind == ExprKind::Phi);
      };
      const auto *Test = unwrapIntegerView(E.get());
      if (!Test || Name(Test))
        return Test != nullptr;
      if (Test->Kind == ExprKind::UnaryOp && Test->Op == NdOp::BOOL_NOT)
        return Test->Operands.size() == 1 &&
               Name(unwrapIntegerView(Test->Operands[0].get()));
      if (Test->Kind != ExprKind::BinOp || Test->Operands.size() != 2 ||
          !Name(unwrapIntegerView(Test->Operands[0].get())))
        return false;
      const auto *R = unwrapIntegerView(Test->Operands[1].get());
      return Name(R) || (R && R->Kind == ExprKind::Const);
    };
    // Keep a guard separate from the work it protects, e.g. checking a
    // cursor before reading its sentinel. Each edge still exits the same
    // loop. Do not split eager operators or duplicate a label.
    if (Stmt.Kind == StmtKind::If && ElseIf != &Stmt && PlainArm(Stmt.Body) &&
        Stmt.Body.front().Kind == StmtKind::Break &&
        !GotoTargets.count(Stmt.Body.front().Addr) && &Stmt != FinallyTest) {
      const HighExpr *Test = Stmt.Cond.get();
      const bool Negated = Test->Kind == ExprKind::UnaryOp &&
                           Test->Op == NdOp::BOOL_NOT &&
                           Test->Operands.size() == 1;
      if (Negated)
        Test = Test->Operands.front().get();
      auto IndirectRead = [&](const ExprPtr &E) {
        const auto *Load = peelIntegerViewOps(E.get());
        return Load && Load->Kind == ExprKind::Load &&
               Load->Operands.size() == 1 && Load->Operands[0] &&
               Load->Operands[0]->Kind != ExprKind::Const;
      };
      // A polling loop can capture the sample before testing the limit.
      // The timeout and the masked status are still separate exits.
      auto LimitAndStatus = [&](const ExprPtr &Bound, const ExprPtr &Flag) {
        const auto *Limit = unwrapIntegerView(Bound.get());
        if (Limit && Limit->Op == NdOp::BOOL_NOT && Limit->Operands.size() == 1)
          Limit = Limit->Operands.front().get();
        if (!Limit ||
            (Limit->Op != NdOp::INT_LESS && Limit->Op != NdOp::INT_LESSEQUAL) ||
            Limit->Operands.size() != 2 ||
            Limit->Operands[1]->Kind != ExprKind::Const ||
            (Flag->Op != NdOp::INT_EQUAL && Flag->Op != NdOp::INT_NOTEQUAL) ||
            Flag->Operands.size() != 2 ||
            Flag->Operands[1]->Kind != ExprKind::Const ||
            Flag->Operands[1]->ConstVal)
          return false;
        const auto *Mask = unwrapIntegerView(Flag->Operands.front().get());
        if (!Mask || Mask->Op != NdOp::INT_AND || Mask->Operands.size() != 2 ||
            Mask->Operands[1]->Kind != ExprKind::Const ||
            !Mask->Operands[1]->ConstVal)
          return false;
        const auto *Sample = unwrapIntegerView(Mask->Operands[0].get());
        return Sample && Sample->Kind == ExprKind::Var;
      };
      if (Test && Test->Op == (Negated ? NdOp::BOOL_AND : NdOp::BOOL_OR) &&
          highOperandMayBeSkipped(*Test, 1) && Test->Operands.size() == 2 &&
          Test->Operands[0] && Test->Operands[1] &&
          (IndirectRead(Test->Operands[1]) ||
           llvm::any_of(Test->Operands[1]->Operands, IndirectRead) ||
           LimitAndStatus(Test->Operands[0], Test->Operands[1]))) {
        auto ExitIf = [&](const HighExpr &C) {
          OS << "if (" << (Negated ? invertCondStr(C) : condStr(C)) << ") {\n";
          writeBracedBody(Stmt.Body, Indent + 1);
          emitIndent(Indent);
          OS << "}\n";
        };
        ExitIf(*Test->Operands[0]);
        emitIndent(Indent);
        ExitIf(*Test->Operands[1]);
        break;
      }
    }
    if (ElseIf != &Stmt && writeGuardedCallTest(*this, Stmt, Indent))
      break;
    // Choose the visible arm of each test before joining. A missing
    // true arm reverses just that test, never the evaluation order.
    const auto &Taken = HasBody ? Stmt.Body : Stmt.ElseBody;
    if (HasBody != HasElse && &Stmt != FinallyTest && CanJoin(Taken) &&
        Simple(Stmt.Cond)) {
      const HighStmt &Inner = Taken.front();
      const bool Yes = !stmtsEffectivelyEmpty(Inner.Body);
      const bool No = Inner.Kind == StmtKind::IfElse &&
                      !stmtsEffectivelyEmpty(Inner.ElseBody);
      if (Yes != No && Simple(Inner.Cond) && !stmtHiddenFromC(Inner) &&
          !stmtSuppressedAsDead(Inner)) {
        auto Operand = [&](const HighExpr &Test, bool Positive) {
          return logicalConditionOperand(
              Positive ? condStr(Test) : invertCondStr(Test), /*IsAnd=*/true);
        };
        OS << "if (" << Operand(*Stmt.Cond, HasBody) << " && ";
        writeMappedStmt(Inner, [&] { OS << Operand(*Inner.Cond, Yes); });
        OS << ") {\n";
        writeBracedBody(Yes ? Inner.Body : Inner.ElseBody, Indent + 1);
        emitIndent(Indent);
        OS << "}\n";
        break;
      }
    }

    const auto *Then = &Stmt.Body;
    const auto *Other = HasElse ? &Stmt.ElseBody : nullptr;
    std::string Condition;
    // An empty wrapper can repeat the label just printed before the
    // test. Do not reserve an arm for it. A distinct entry into the
    // arm still needs its own line, as does the condition itself.
    auto PrintedAnchor = [&](const std::vector<HighStmt> &Arm) {
      if (!PlainArm(Arm) || &Stmt == FinallyTest)
        return false;
      const auto &S = Arm.front();
      return S.Kind == StmtKind::Block && S.Addr == Stmt.Addr &&
             EmittedLabels.count(S.Addr) && stmtHiddenFromC(S);
    };
    // Keep a short exit in the test and put the nested work after it.
    // Any writes before the exit must stay on that edge. An unbraced
    // else-if cannot release the work into its parent's continuation.
    auto Guards = [&](llvm::ArrayRef<HighStmt> Exit,
                      llvm::ArrayRef<HighStmt> Work) {
      if (Exit.empty() || Work.empty())
        return false;
      auto VisibleExit = [&](const HighStmt &Last) {
        switch (Last.Kind) {
        case StmtKind::Goto:
          if (!Last.GotoTarget || Last.GotoTarget == InvalidVA ||
              isFallthroughTryExit(Last))
            return false;
          break;
        case StmtKind::Break:
        case StmtKind::Continue:
        case StmtKind::Return:
          break;
        default:
          return false;
        }
        return !Last.AbnormalExit && !Last.LeavesTry &&
               Last.CxxContinuationReturnTargets.empty() &&
               !isLabelAddress(Last.Addr) && !BitFieldStatements.count(&Last) &&
               !stmtHiddenFromC(Last) && !stmtSuppressedAsDead(Last);
      };
      const auto &Last = Exit.back();
      if (!VisibleExit(Last))
        return false;
      auto PlainCopy = [&](const HighStmt &S) {
        return S.Kind == StmtKind::Assign && !S.AbnormalExit && !S.LeavesTry &&
               S.CxxContinuationReturnTargets.empty() &&
               !isLabelAddress(S.Addr) && !BitFieldStatements.count(&S) &&
               !ItaniumInvokes.count(&S);
      };
      // Distinct jumps cannot fall through to each other. Keep the
      // shorter edge in the guard and each copy with its original
      // transfer. For a tie keep the source condition.
      const auto &Next = Work.back();
      if (Last.Kind == StmtKind::Goto && Next.Kind == StmtKind::Goto &&
          Last.GotoTarget != Next.GotoTarget && Work.size() > 1 &&
          (Exit.size() < Work.size() ||
           (Exit.size() == Work.size() && Exit.data() == Stmt.Body.data())) &&
          VisibleExit(Next) && llvm::all_of(Exit.drop_back(), PlainCopy) &&
          llvm::all_of(Work.drop_back(), PlainCopy))
        return true;
      // A short error path can do its own work before returning or
      // leaving a loop. It need not consist solely of edge copies.
      // Count nested work on that path too, and never prefer it on
      // a tie in nested work. Keep jumps, other entries and protected
      // calls separate.
      size_t ExitSize = Exit.size();
      const bool LocalExit = Last.Kind != StmtKind::Goto &&
                             !ItaniumInvokes.count(&Last) &&
                             Exit.size() < Work.size();
      for (const auto &S : Exit.drop_back()) {
        if (isLabelAddress(S.Addr) || ItaniumInvokes.count(&S))
          return false;
        if (S.Kind == StmtKind::Assign || S.Kind == StmtKind::Store)
          continue;
        if (!LocalExit || S.AbnormalExit || S.LeavesTry ||
            !S.CxxContinuationReturnTargets.empty() ||
            (S.Kind != StmtKind::Block && S.Kind != StmtKind::If &&
             S.Kind != StmtKind::IfElse && S.Kind != StmtKind::Call))
          return false;
        ExitSize += S.Body.size() + S.ElseBody.size();
      }
      // The straight path may be nothing but assignments. A bare
      // return, break or continue still guards all of them. Keep
      // named entries and invokes in their original scopes.
      if (Exit.size() == 1 && Last.Kind != StmtKind::Goto &&
          llvm::all_of(Work, PlainCopy))
        return true;
      // An arm with one nested choice can contain more work than a
      // few edge copies. Count its immediate children, not the whole tree.
      size_t Size = Work.size();
      for (const auto &S : Work) {
        if (S.Body.empty() && S.Cases.empty())
          continue;
        Size += S.Body.size() + S.ElseBody.size() + S.Cases.size();
        if (Size > ExitSize || (Size == ExitSize && ExitSize == Exit.size()))
          return true;
      }
      return false;
    };
    const bool CanGuard = HasBody && Other && ElseIf != &Stmt && !GoLowered &&
                          !FinallyTest && !InCxxCleanupBody &&
                          !InEHClauseBody && MsvcInvokes.empty() &&
                          SEHLandings.empty() && SEHLandingsBehind.empty() &&
                          LeaveTargets.empty();
    auto PreferGuard = [&](const auto &Exit, const auto &Work) {
      if (!Guards(Exit, Work))
        return false;
      // A lone nested test would print as an else-if at the same
      // depth. Split a longer exit only if the child can in turn
      // release an arm. This lookahead never descends another level.
      if (Exit.size() <= Work.size() || !CanJoin(Work))
        return true;
      const auto &Child = Work.front();
      return Guards(Child.Body, Child.ElseBody) ||
             Guards(Child.ElseBody, Child.Body);
    };
    const bool Reverse = CanGuard && PreferGuard(*Other, *Then);
    const bool Guard = Reverse || (CanGuard && PreferGuard(*Then, *Other));
    if (Guard) {
      if (Reverse) {
        Condition = invertCondStr(*Stmt.Cond);
        std::swap(Then, Other);
      }
    } else if (!HasBody || (HasElse && PrintedAnchor(*Then))) {
      Condition = invertCondStr(*Stmt.Cond);
      Then = Other;
      Other = nullptr;
    } else if (HasElse && PrintedAnchor(*Other)) {
      Other = nullptr;
    } else if (HasElse && !CanJoin(*Other)) {
      if (CanJoin(*Then)) {
        Condition = invertCondStr(*Stmt.Cond);
        std::swap(Then, Other);
      } else if (auto Greater = preferGreaterIfElseCond(*Stmt.Cond)) {
        Condition = std::move(*Greater);
        std::swap(Then, Other);
      }
    }
    if (Condition.empty())
      Condition = condStr(*Stmt.Cond);
    // Keep one short, copy-free transfer on the test line. A
    // finally transfer, va_end or a returned call may require work
    // before the return; those still need their normal scope.
    if ((!Other || Guard) && PlainArm(*Then) && &Stmt != FinallyTest) {
      const auto &Exit = Then->front();
      const bool Loop =
          Exit.Kind == StmtKind::Break || Exit.Kind == StmtKind::Continue;
      const bool Leaf = Exit.Kind == StmtKind::Return &&
                        (!Exit.RetVal || Exit.RetVal->Kind == ExprKind::Var ||
                         Exit.RetVal->Kind == ExprKind::Const) &&
                        !currentVaStart() && !FinallyReturns &&
                        !ItaniumInvokes.count(&Exit);
      if ((Loop || Leaf) && !Exit.AbnormalExit && !Exit.LeavesTry &&
          Exit.CxxContinuationReturnTargets.empty() &&
          !isLabelAddress(Exit.Addr) &&
          !SEHLandingsAtTest.count(ContinuedLoop) && !stmtHiddenFromC(Exit) &&
          !stmtSuppressedAsDead(Exit) && Simple(Stmt.Cond)) {
        if (Leaf || fitsShortGuard(Condition, Indent, ElseIf == &Stmt,
                                   SourceRecorder)) {
          if (Leaf) {
            writeGuardedReturn(OS, Condition, Indent, ElseIf == &Stmt,
                               SourceRecorder, [&](llvm::raw_ostream &Buffer) {
                                 auto *Saved = OS.redirect(&Buffer);
                                 llvm::scope_exit Restore(
                                     [&] { OS.redirect(Saved); });
                                 writeStmtsIsolated(*Then, 0);
                               });
          } else {
            OS << "if (" << Condition << ") ";
            writeStmt(Exit, 0);
          }
          if (Guard)
            writeStmtsIsolated(*Other, Indent);
          break;
        }
      }
    }
    if (FinallyTest == &Stmt) {
      OS << c_stub::ClangWinEH;
      emitIndent(Indent);
      OS << "if (!" << FinallyTestFlag << ")\n#else\n";
      emitIndent(Indent);
      OS << "if (" << Condition << ")\n#endif\n";
      emitIndent(Indent);
      OS << "{\n";
    } else {
      OS << "if (" << Condition << ") {\n";
    }
    writeBracedBody(*Then, Indent + 1);
    emitIndent(Indent);
    if (Guard) {
      OS << "}\n";
      writeStmtsIsolated(*Other, Indent);
      break;
    }
    if (Other && CanJoin(*Other) && !stmtHiddenFromC(Other->front())) {
      OS << "} else ";
      llvm::SaveAndRestore<const HighStmt *> Inline(ElseIf, &Other->front());
      writeStmtsIsolated(*Other, Indent);
      break;
    }
    if (Other) {
      OS << "} else {\n";
      writeBracedBody(*Other, Indent + 1);
      emitIndent(Indent);
    }
    OS << "}\n";
    break;
  }

  case StmtKind::While:
    // The header joins the back edge. A write later in the body makes a
    // pre-loop 1 unknown at the condition and at the body's first use.
    forgetProvedFlagsWrittenIn(Stmt.Body);
    emitIndent(Indent);
    OS << "while (" << (Stmt.Cond ? condStr(*Stmt.Cond) : "1") << ") {\n";
    writeLoopBody(Stmt, Indent + 1);
    emitIndent(Indent);
    OS << "}\n";
    break;

  case StmtKind::DoWhile:
    forgetProvedFlagsWrittenIn(Stmt.Body);
    emitIndent(Indent);
    OS << "do {\n";
    writeLoopBody(Stmt, Indent + 1);
    writeObserved(Stmt, [&] {
      emitIndent(Indent);
      OS << "} while (" << (Stmt.Cond ? condStr(*Stmt.Cond) : "1") << ");\n";
    });
    break;

  case StmtKind::For:
    forgetProvedFlagsWrittenIn(Stmt.Body);
    emitIndent(Indent);
    OS << "for (;;) {\n";
    if (Stmt.Cond) {
      emitIndent(Indent + 1);
      OS << "if (!(" << exprStr(*Stmt.Cond) << ")) break;\n";
    }
    writeLoopBody(Stmt, Indent + 1);
    emitIndent(Indent);
    OS << "}\n";
    break;

  case StmtKind::Switch: {
    if (!Stmt.SwitchExpr)
      return;
    emitIndent(Indent);
    // C switches on an integer; a pointer some numbers are told from, such as
    // a signal's handler, is switched on by its address.
    std::string Selector = exprStr(*Stmt.SwitchExpr);
    const auto Enum =
        SwitchEnum(*Stmt.SwitchExpr, Selector, [&](const TypeRef &Ty) {
          return llvm::any_of(Stmt.Cases, [&](const SwitchCase &C) {
            return !CaseTexts.count(&C) && !enumeratorDisplay(Ty, C.Value);
          });
        });
    if (printsPointer(*Stmt.SwitchExpr, Selector) ||
        callPrintsPointer(*Stmt.SwitchExpr))
      Selector = "(uintptr_t)(" + Selector + ")";
    else if (auto Bits = unsignedCarrierText(*Stmt.SwitchExpr, 0)) {
      // Dispatch compares for equality. Where every label denotes the
      // same value in both views, the modular arithmetic needs no signed
      // reinterpretation. Leave promoted small integers and named cases
      // on the original path.
      const auto Type = printedIntegerType(*Stmt.SwitchExpr);
      if (Type && Type->second && Type->first >= 4 && !Enum &&
          llvm::all_of(Stmt.Cases, [&](const SwitchCase &C) {
            return !CaseTexts.count(&C) &&
                   llvm::isUIntN(Type->first * 8 - 1, C.Value);
          }))
        Selector = std::move(*Bits);
    }
    OS << "switch (" << Selector << ") {\n";
    // A body that already leaves the case needs no `break` after it.
    auto endsInJump = [&](const std::vector<HighStmt> &Body) {
      if (Body.empty() || Analysis.DeadStmts.count(&Body.back()))
        return false;
      const StmtKind K = Body.back().Kind;
      return K == StmtKind::Return || K == StmtKind::Goto ||
             K == StmtKind::Break || K == StmtKind::Continue;
    };
    // A pure result table reads as one key/value pair per line. Only
    // compact single unlabelled literal returns. Keep the ordinary writer
    // for every return, including its expression and navigation spans.
    auto Literal = [&](const std::vector<HighStmt> &Arm) {
      if (Arm.size() != 1 || !endsInJump(Arm))
        return false;
      const auto &S = Arm.front();
      return S.Kind == StmtKind::Return && !S.Addr && S.RetVal &&
             S.RetVal->Kind == ExprKind::Const &&
             S.RetVal->ConstProvenance == ConstantAddressProvenance::Scalar;
    };
    const bool Table = !currentVaStart() && Literal(Stmt.DefaultBody) &&
                       llvm::all_of(Stmt.Cases, [&](const auto &C) {
                         return !C.FallsThrough && Literal(C.Body);
                       });
    auto WriteArm = [&](const std::vector<HighStmt> &Body) {
      OS << (Table ? ": " : ":\n");
      writeStmtsIsolated(Body, Table ? 0 : Indent + 1);
      if (!endsInJump(Body)) {
        emitIndent(Indent + 1);
        OS << "break;\n";
      }
    };
    auto Label = [&](const SwitchCase &C) -> std::string {
      if (auto It = CaseTexts.find(&C); It != CaseTexts.end())
        return It->second;
      if (auto Name = enumeratorDisplay(Enum, C.Value))
        return *Name;
      return constStr(C.Value, Stmt.SwitchExpr->Type);
    };
    CaseLabelRow Row;
    for (auto &C : Stmt.Cases) {
      const auto Value = Label(C);
      Row.start(OS, Indent, Value, SourceRecorder);
      OS << "case " << Value;
      if (C.FallsThrough) {
        OS << (&C == &Stmt.Cases.back() ? ":\n" : ":");
      } else {
        WriteArm(C.Body);
        Row = {};
      }
    }
    if (!Stmt.DefaultBody.empty()) {
      emitIndent(Indent);
      OS << "default";
      WriteArm(Stmt.DefaultBody);
    }
    emitIndent(Indent);
    OS << "}\n";
    break;
  }

  case StmtKind::Goto:
    // x64 code whose path goes on in a hybrid image's ARM64EC code, as an
    // x64 thunk does to the function it stands for, reaches code of the
    // image's other view, which C reaches only in assembly.
    if (Stmt.GotoTarget == InvalidVA && Stmt.LeftImageAt != InvalidVA &&
        Opts.Image &&
        coff_loader::entersARM64EC(*Opts.Image, Stmt.LeftImageAt)) {
      writeCIndentedSnippet(
          OS, renderX86HybridTransfer(Stmt.sourceAddress(), Stmt.LeftImageAt),
          Indent);
      emitIndent(Indent);
      OS << "__builtin_unreachable();\n";
      break;
    }
    emitIndent(Indent);
    // The fail-closed form of an indirect branch whose targets were not
    // proven. There is no label to name; the failure stays at run time.
    if (Stmt.GotoTarget == InvalidVA) {
      if (Opts.TheArch == Arch::X64 && Opts.Format == BinaryFormat::ELF &&
          CurrentFunc && CurrentFunc->LinuxBootJump &&
          CurrentFunc->LinuxBootJump->Site == Stmt.sourceAddress()) {
        const auto &Jump = *CurrentFunc->LinuxBootJump;
        OS << renderX64LinuxBootJump(Jump.Target, Jump.BootParams);
        emitIndent(Indent);
        OS << "__builtin_unreachable();\n";
        break;
      }
      if (Stmt.LeftImageAt != InvalidVA) {
        // Code of a hybrid image's other view that this code does not enter
        // is no code it runs.
        const HybridCodeRange *Other =
            Opts.Image ? Opts.Image->foreignHybridCodeAt(Stmt.LeftImageAt)
                       : nullptr;
        OS << "__builtin_trap(); /* 0x" << llvm::utohexstr(Stmt.sourceAddress())
           << " goes on at 0x" << llvm::utohexstr(Stmt.LeftImageAt);
        if (Other)
          OS << ", the hybrid image's "
             << coff_loader::hybridCodeName(Other->Kind)
             << " code, which this view does not read */\n";
        else
          OS << ", where the image maps no code */\n";
      } else if (Stmt.ResumesOutsideAt != InvalidVA)
        OS << "__builtin_trap(); /* 0x" << llvm::utohexstr(Stmt.sourceAddress())
           << " resumes at 0x" << llvm::utohexstr(Stmt.ResumesOutsideAt)
           << ", outside this function */\n";
      else
        OS << "__builtin_trap(); "
           << failClosedComment("indirect targets not proved",
                                Stmt.sourceAddress())
           << "\n";
      break;
    }
    // `__leave` ends a `__try` normally; a local unwind's goto ends it as a
    // jump, which a filled `__finally` runs its termination handler for.
    if (Stmt.LeavesTry || (llvm::is_contained(LeaveTargets, Stmt.GotoTarget) &&
                           !Stmt.AbnormalExit)) {
      if (!TryEndFlag.empty()) {
        OS << c_stub::ClangWinEH;
        emitIndent(Indent);
        OS << TryEndFlag << " = 1;\n#endif\n";
        emitIndent(Indent);
      }
      OS << "__leave;\n";
      break;
    }
    if (const size_t Number = finallyExit(Stmt.GotoTarget)) {
      const std::string Label = blockLabel(Stmt.GotoTarget);
      if (!LeftClause.Landings) {
        c_stub::resumeSEHParent(OS, Opts.TheArch, finallyTransfer(), Number,
                                Label, Indent);
        break;
      }
      // Out of the clause's own tries first, as any jump leaves them.
      OS << c_stub::ClangWinEH;
      emitIndent(Indent);
      OS << "goto " << finallyLanding(Number) << ";\n#else\n";
      emitIndent(Indent);
      OS << "goto " << Label << ";\n#endif\n";
      break;
    }
    OS << "goto " + blockLabel(Stmt.GotoTarget) + ";\n";
    break;

  case StmtKind::Break:
    emitIndent(Indent);
    OS << "break;\n";
    break;

  case StmtKind::Continue:
    emitIndent(Indent);
    if (const auto Test = SEHLandingsAtTest.find(ContinuedLoop);
        Test != SEHLandingsAtTest.end())
      OS << "goto " << sehTestLabel(Test->second) << ";\n";
    else
      OS << "continue;\n";
    break;

  case StmtKind::Block:
    if (stmtsEffectivelyEmpty(Stmt.Body))
      break;
    emitIndent(Indent);
    OS << "{\n";
    writeBracedBody(Stmt.Body, Indent + 1);
    emitIndent(Indent);
    OS << "}\n";
    break;

  case StmtKind::ExprStmt:
    if (Stmt.Val) {
      // With no observer of the old value an immediate locked add needs
      // neither a scratch register nor a synthetic result. Preserve the
      // memory transaction even at an unaligned address.
      const auto &Value = *Stmt.Val;
      if (Value.Kind == ExprKind::BinOp && Value.Op == NdOp::ATOMIC_ADD &&
          Value.Type && Value.Type->Kind == NdTypeKind::Int &&
          Value.MemoryOrdering != NdMemoryOrdering::None &&
          Value.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
          !Value.SourceReturnSlotOffset && Value.Operands.size() == 2 &&
          Value.Operands[1]->Kind == ExprKind::Const &&
          (Value.Operands[1]->ConstProvenance ==
               ConstantAddressProvenance::Scalar ||
           Value.Operands[1]->ConstProvenance ==
               ConstantAddressProvenance::Unknown)) {
        if (const auto Plan =
                x86AtomicRmwPlan(Opts.TheArch, Value.Op, Value.Type->Size,
                                 Value.MemoryAddressSpace);
            Plan &&
            fitsX86AtomicAddImmediate(*Plan, Value.Operands[1]->ConstVal)) {
          auto Text = renderX86AtomicAddImmediate(
              *Plan, memoryAddress(*Value.Operands[0]),
              Value.Operands[1]->ConstVal);
          if (SourceRecorder && CurrentFunc)
            Text = SourceRecorder->expression(CurrentFunc->Entry, Value,
                                              std::move(Text));
          emitIndent(Indent);
          OS << Text << ";\n";
          break;
        }
      }
      if (isCxxThrowExpr(Stmt.Val.get())) {
        emitIndent(Indent);
        writeCxxThrowExpr(Stmt, *Stmt.Val);
        OS << ";\n";
        break;
      }
      if (Stmt.Val->Kind == ExprKind::Call &&
          !Stmt.Val->IntrinsicOutputs.empty() &&
          WriteIntrinsic(*Stmt.Val, nullptr))
        break;
      if (Stmt.Val->Kind == ExprKind::Load && !Stmt.Val->Operands.empty() &&
          Stmt.Val->SourceObservedLoad) {
        writeActingParts(*Stmt.Val, Indent);
        break;
      }
      if (Stmt.Val->Kind == ExprKind::Load && !Stmt.Val->Operands.empty() &&
          namedFrameSlot(*Stmt.Val->Operands[0]))
        break;
      emitIndent(Indent);
      // Dropping a dead destination leaves the call as an ExprStmt. Print
      // ordinary calls as statements here too: only a read of the result
      // needs the conversion to its register width.
      if (Stmt.Val->Kind == ExprKind::Call &&
          (Stmt.Val->IntrinsicId == Intrinsic::None ||
           Stmt.Val->SourceCallHint ||
           ppc::vmxStatusAssembly(Stmt.Val->IntrinsicId) ||
           riscv::isMachineCSRRead(Stmt.Val->IntrinsicId) ||
           riscv::isMISAUpdate(Stmt.Val->IntrinsicId) ||
           riscv::isMachineCounterUpdate(Stmt.Val->IntrinsicId) ||
           Stmt.Val->IntrinsicId == Intrinsic::RISCVHPMRead ||
           isX86RepStateIntrinsic(Stmt.Val->IntrinsicId) ||
           Stmt.Val->IntrinsicId == Intrinsic::X87LoadConstant ||
           Stmt.Val->IntrinsicId == Intrinsic::A64_ShadowCallStackPop ||
           aarch64PointerCRequiresDiscard(Stmt.Val->IntrinsicId))) {
        OS << callStatementText(*Stmt.Val) << "\n";
        break;
      }
      OS << (Stmt.Val->Kind == ExprKind::Store
                 ? statementText(exprStr(*Stmt.Val))
                 : discardedIntrinsicText(*Stmt.Val, exprStr(*Stmt.Val)))
         << ";" << intrinsicInstructionComment(*Stmt.Val) << "\n";
    }
    break;

  case StmtKind::SEHTry:
    writeSEHTry(Stmt, Indent);
    break;

  case StmtKind::CxxTry: {
    if (!Opts.StructuredExceptionSyntax || !Stmt.EHIsReducible) {
      writeCExceptionRegion(Stmt, Indent);
      break;
    }
    // `__leave` names the innermost __try; none of its jumps may use it here.
    const std::vector<va_t> OuterLeave = std::move(LeaveTargets);
    LeaveTargets.clear();
    NextTryLeaveTargets.clear();
    llvm::scope_exit RestoreLeave([&] { LeaveTargets = OuterLeave; });
    writeCxxTry(Stmt, Indent,
                [&](int Inner) { writeTryBody(Stmt.Body, Inner); });
    break;
  }

  case StmtKind::ItaniumTry: {
    // `__leave` names the innermost __try; none of its jumps may use it here.
    const std::vector<va_t> OuterLeave = std::move(LeaveTargets);
    LeaveTargets.clear();
    NextTryLeaveTargets.clear();
    llvm::scope_exit RestoreLeave([&] { LeaveTargets = OuterLeave; });
    // With its landing pad's code in the clauses (attachItaniumHandlerBodies)
    // the region is a C++ try like any other.
    if (Opts.StructuredExceptionSyntax && hasItaniumHandlerBodies(Stmt)) {
      writeCxxTry(Stmt, Indent,
                  [&](int Inner) { writeTryBody(Stmt.Body, Inner); });
      break;
    }
    emitIndent(Indent);
    OS << "/* Itanium try [0x" << llvm::utohexstr(Stmt.EHRange.Begin) << ", 0x"
       << llvm::utohexstr(Stmt.EHRange.End)
       << ") recovered from the call-site table */\n";
    // A single bridged call already encloses its record in a scope.
    // Keep the try's observation and its usual handling of trailing jumps.
    const auto First = Stmt.Body.empty()
                           ? ItaniumInvokes.end()
                           : ItaniumInvokes.find(&Stmt.Body.front());
    if (Stmt.Body.size() == 1 && First != ItaniumInvokes.end()) {
      writeTryBody(Stmt.Body, Indent);
    } else {
      auto *Exit =
          First == ItaniumInvokes.end() ? nullptr : First->second.NormalExit;
      // Multiple failures can leave the existing scope without a chain
      // of nested success arms, a copied cleanup or a state variable.
      emitIndent(Indent);
      OS << (Exit ? "do {\n" : "{\n");
      if (Exit) {
        // A failure breaks before the continuation. The normal edge
        // still knows which assignments in the try supplied a value;
        // the landing outside the scope cannot rely on those facts.
        llvm::SaveAndRestore Ptrs(ReachingCatchPtrs);
        llvm::SaveAndRestore Fields(ReachingCatchFields);
        writeTryBodyUnisolated(Stmt.Body, Indent + 1);
        writeStmts(Exit->Statements, Indent + 1, Exit->End, Exit->Begin);
        DeferredFlagConstants.clear();
        Exit->Printed = true;
      } else {
        writeTryBody(Stmt.Body, Indent + 1);
      }
      emitIndent(Indent);
      OS << (Exit ? "} while (0);\n" : "}\n");
    }
    // Every clause of an Itanium region enters the same landing pad, which is
    // ordinary code in this function rather than a funclet.  Naming the pad is
    // therefore the whole of what a clause adds: the pad selects between the
    // clauses itself, from the selector the personality left it.
    for (const HighEHClause &Clause : Stmt.EHClauses) {
      emitIndent(Indent);
      if (Clause.Kind == HighEHClauseKind::ItaniumSpec) {
        OS << "/* exception specification ";
        if (Clause.SpecTypeNames.empty()) {
          OS << "throw()";
        } else {
          OS << "throw(";
          for (size_t I = 0; I < Clause.SpecTypeNames.size(); ++I)
            OS << (I ? ", " : "") << Clause.SpecTypeNames[I];
          OS << ")";
        }
      } else {
        OS << "/* catch (";
        if (!Clause.TypeName.empty())
          OS << Clause.TypeName;
        else if (Clause.TypeDescriptorVA)
          OS << "typeinfo@0x" << llvm::utohexstr(Clause.TypeDescriptorVA);
        else
          OS << "...";
        OS << ")";
      }
      OS << ", filter=" << Clause.TypeFilter << ", depth=" << Clause.ChainDepth;
      if (Clause.ParseStatus != ExceptionParseStatus::Complete)
        OS << ", parse=" << getExceptionParseStatusName(Clause.ParseStatus);
      for (va_t Pad : Clause.LandingPadVAs)
        OS << " -> L_" << llvm::utohexstr(Pad);
      OS << " */\n";
    }
    break;
  }

  case StmtKind::Nop:
    // A removed PHI copy may still own a goto label, including the last label
    // in a compound statement. C11 requires a statement after that label.
    if (GotoTargets.count(Stmt.Addr)) {
      emitIndent(Indent);
      OS << ";\n";
    }
    break;
  }
}

// A postincrement walk can leave the value of the last element in the
// result register. A nonzero constant byte span divisible by the stride
// gives the exact trip count, even across address zero.
static bool writeFixedWalk(HighCWriter &W, const HighStmt &Init,
                           const HighStmt &Loop, int Indent) {
  if (Init.Kind != StmtKind::Assign || Loop.Kind != StmtKind::While ||
      (Loop.Cond &&
       (Loop.Cond->Kind != ExprKind::Const || !Loop.Cond->ConstVal)) ||
      !Init.Dst || !Init.Val || !Init.Val->Type || W.InferredVoid ||
      W.GoLowered || W.FinallyTest || W.InCxxCleanupBody || W.InEHClauseBody ||
      !W.GotoTargets.empty() || !W.GotoTargetUses.empty() ||
      !W.SEHLandings.empty() || !W.SEHLandingsBehind.empty() ||
      !W.LeaveTargets.empty() || !W.ItaniumInvokes.empty() ||
      !W.MsvcInvokes.empty() || !W.DeferredUnknownFlags.empty())
    return false;
  llvm::SmallVector<const HighStmt *, 5> S;
  for (const auto &Op : Loop.Body) {
    if (Op.Kind == StmtKind::Nop ||
        (Op.Kind == StmtKind::Block && Op.Body.empty()))
      continue;
    S.push_back(&Op);
    if (S.size() > 5)
      return false;
  }
  if (S.size() != 5 || S[0]->Kind != StmtKind::Assign ||
      S[1]->Kind != StmtKind::Assign ||
      (S[2]->Kind != StmtKind::If && S[2]->Kind != StmtKind::IfElse) ||
      S[3]->Kind != StmtKind::If || S[4]->Kind != StmtKind::Assign)
    return false;
  const auto &Advance = *S[0], &Read = *S[1], &Action = *S[2];
  const auto &Test = *S[3], &Back = *S[4];
  if (Test.Body.size() != 1 || Test.Body.front().Kind != StmtKind::Return ||
      !Test.Body.front().RetVal)
    return false;
  const auto &Ret = Test.Body.front();
  const auto Bytes = Init.Val->Type->Size;
  const auto &Base = Init.Val, &Cursor = Init.Dst, &Next = Advance.Dst,
             &Item = Read.Dst;
  if ((Bytes != 4 && Bytes != 8) || !Next || !Item || !Read.Val ||
      !Read.Val->Type || !plainScalarCarrier(W, *Base, Bytes) ||
      !plainScalarCarrier(W, *Cursor, Bytes) ||
      !plainScalarCarrier(W, *Next, Bytes) ||
      !plainScalarCarrier(W, *Item, Read.Val->Type->Size) ||
      W.declaredTypeNamed("i"))
    return false;
  for (const auto *Stmt :
       {&Init, &Loop, &Advance, &Read, &Action, &Test, &Back, &Ret})
    if (Stmt->KeepsName || Stmt->LeavesTry || Stmt->AbnormalExit ||
        W.BitFieldStatements.count(Stmt) || W.stmtHiddenFromC(*Stmt) ||
        W.stmtSuppressedAsDead(*Stmt))
      return false;
  auto Same = [&](const ExprPtr &A, const ExprPtr &B) {
    return A && A->Kind == ExprKind::Var && A->Type &&
           A->Type->Size == B->Type->Size &&
           highSourceLocalIdentity(A->Var) == highSourceLocalIdentity(B->Var) &&
           W.varName(A->Var) == W.varName(B->Var);
  };
  auto Offset = [&](const ExprPtr &Expr, const ExprPtr &Start) -> uint64_t {
    if (!Expr || Expr->Kind != ExprKind::BinOp || Expr->Op != NdOp::INT_ADD ||
        !Expr->Type || Expr->Type->Size != Bytes ||
        !Same(Expr->Operands[0], Start))
      return 0;
    const auto &K = *Expr->Operands[1];
    if (K.Kind != ExprKind::Const ||
        (K.ConstProvenance != ConstantAddressProvenance::Unknown &&
         K.ConstProvenance != ConstantAddressProvenance::Scalar) ||
        (Bytes == 4 && K.ConstVal > UINT32_MAX))
      return 0;
    return K.ConstVal;
  };
  if (!Same(Back.Dst, Cursor) || !Same(Back.Val, Next) ||
      !Same(Ret.RetVal, Item) || Read.Val->Kind != ExprKind::Load ||
      !Same(Read.Val->Operands[0], Cursor) || !Test.Cond ||
      Test.Cond->Kind != ExprKind::BinOp || Test.Cond->Op != NdOp::INT_EQUAL ||
      !Same(Test.Cond->Operands[0], Next))
    return false;
  uint64_t Stride = Offset(Advance.Val, Cursor),
           Span = Offset(Test.Cond->Operands[1], Base);
  if (!Stride || Stride != Read.Val->Type->Size || !Span || Span % Stride ||
      Span / Stride > INT32_MAX)
    return false;
  const auto Name = W.varName(Cursor->Var), Root = W.varName(Base->Var);
  if (std::set<std::string>{Name, Root, W.varName(Next->Var),
                            W.varName(Item->Var)}
          .size() != 4)
    return false;
  // The header owns an ordinary, scoped loop index. In addition to
  // declarations, check identifiers supplied by the calls in its body.
  // Keep the original loop for an indirect or more complex action.
  auto Simple = [&](const HighStmt &Op) {
    if (Op.Kind == StmtKind::Nop ||
        (Op.Kind == StmtKind::Block && Op.Body.empty()))
      return true;
    if (Op.Kind == StmtKind::Store)
      return Op.StoreVal && Op.StoreVal->Kind == ExprKind::Const &&
             !Op.StoreVal->ConstVal &&
             (Same(Op.StoreAddr, Cursor) ||
              (Op.StoreAddr && Op.StoreAddr->Kind == ExprKind::BinOp &&
               Op.StoreAddr->Op == NdOp::INT_SUB &&
               Same(Op.StoreAddr->Operands[0], Next) &&
               Op.StoreAddr->Operands[1]->Kind == ExprKind::Const &&
               Op.StoreAddr->Operands[1]->ConstVal == Stride));
    if (Op.Kind != StmtKind::Assign || !Same(Op.Dst, Item) || !Op.Val)
      return false;
    const auto &V = *Op.Val;
    if (V.Kind == ExprKind::Call)
      return !V.IsIndirectCall && V.IntrinsicId == Intrinsic::None &&
             W.callIdentifier(V) != "i" && V.Operands.size() == 1 &&
             Same(V.Operands.front(), Item);
    return V.Kind == ExprKind::BinOp && Same(V.Operands[0], Item) &&
           V.Operands[1]->Kind == ExprKind::Const;
  };
  if (!Action.Cond || Action.Cond->Kind != ExprKind::BinOp ||
      (Action.Cond->Op != NdOp::INT_EQUAL &&
       Action.Cond->Op != NdOp::INT_NOTEQUAL) ||
      !Same(Action.Cond->Operands[0], Item) ||
      Action.Cond->Operands[1]->Kind != ExprKind::Const ||
      !llvm::all_of(Action.Body, Simple) ||
      !llvm::all_of(Action.ElseBody, Simple))
    return false;
  // Compute every address in the original word width. The counter
  // itself runs only to the proven, representable positive bound.
  auto &OS = W.OS;
  W.writeMappedStmt(Loop, [&] {
    W.emitIndent(Indent);
    W.writeMappedStmt(Test, [&] {
      OS << "for (int32_t i = 0; i < " << (Span / Stride) << "; ++i) {\n";
    });
    W.writeMappedStmt(Init, [&] {
      W.writeObserved(Back, [&] {
        W.emitIndent(Indent + 1);
        const auto *T = Bytes == 4 ? "uint32_t" : "uint64_t";
        OS << Name << " = (" << T << ")" << Root << " + (" << T << ")i * "
           << Stride << ";\n";
      });
    });
    W.writeStmt(Advance, Indent + 1);
    W.writeStmt(Read, Indent + 1);
    W.writeStmt(Action, Indent + 1);
    W.emitIndent(Indent);
    OS << "}\n";
  });
  W.writeStmt(Ret, Indent);
  return true;
}

bool HighCWriter::tryWriteCursorForLoop(const std::vector<HighStmt> &Stmts,
                                        size_t I, size_t End, int Indent,
                                        size_t &Last) {
  const HighStmt &Init = Stmts[I];
  if (Init.Kind != StmtKind::Assign || !Init.Dst || !Init.Val)
    return false;
  if (Init.Dst->Kind != ExprKind::Var && Init.Dst->Kind != ExprKind::Phi)
    return false;
  const std::string Cursor = printedForwardedVar(varName(Init.Dst->Var), 0);
  if (!isCIdentifier(Cursor))
    return false;

  auto PrintsForwardedPath = [&](const HighStmt &S) {
    if (S.Kind != StmtKind::Assign || !S.Dst)
      return false;
    if (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
      return false;
    const std::string Printed = printedForwardedVar(varName(S.Dst->Var), 0);
    return Printed.find("->") != std::string::npos ||
           Printed.find('[') != std::string::npos;
  };
  auto IsHidden = [&](const HighStmt &S) {
    return stmtHiddenFromC(S) || PrintsForwardedPath(S) ||
           S.Kind == StmtKind::Nop || Analysis.DeadStmts.count(&S);
  };
  auto NextLive = [&](size_t From) {
    size_t K = From;
    while (K < End && IsHidden(Stmts[K]))
      ++K;
    return K;
  };
  const size_t WhileIdx = NextLive(I + 1);
  if (WhileIdx >= End)
    return false;
  const HighStmt &Loop = Stmts[WhileIdx];
  if (Loop.Kind != StmtKind::While)
    return false;
  const HighExpr *WhileCond = peelIntegerViewOps(Loop.Cond.get());
  if (Loop.Cond && !(WhileCond && WhileCond->Kind == ExprKind::Const &&
                     WhileCond->ConstVal != 0))
    return false;

  auto ExprNamesCursor = [&](const HighExpr &E) {
    const HighExpr *P = peelIntegerViewOps(&E);
    if (!P)
      P = &E;
    if (P->Kind != ExprKind::Var && P->Kind != ExprKind::Phi)
      return false;
    const std::string Raw = varName(P->Var);
    if (Raw == Cursor || copyForwardName(Raw) == Cursor)
      return true;
    return printedForwardedVar(Raw, 0) == Cursor;
  };
  auto IsZero = [&](const HighExpr &E) {
    const HighExpr *P = peelIntegerViewOps(&E);
    return P && P->Kind == ExprKind::Const && P->ConstVal == 0;
  };
  auto IsNullCheck = [&](const HighExpr &C) {
    const HighExpr *P = peelIntegerViewOps(&C);
    if (!P)
      P = &C;
    if (P->Kind == ExprKind::UnaryOp && P->Op == NdOp::BOOL_NOT &&
        !P->Operands.empty() && P->Operands[0])
      return ExprNamesCursor(*P->Operands[0]);
    if (P->Kind != ExprKind::BinOp || P->Op != NdOp::INT_EQUAL ||
        P->Operands.size() < 2 || !P->Operands[0] || !P->Operands[1])
      return false;
    return (ExprNamesCursor(*P->Operands[0]) && IsZero(*P->Operands[1])) ||
           (ExprNamesCursor(*P->Operands[1]) && IsZero(*P->Operands[0]));
  };
  auto LiveOf = [&](const std::vector<HighStmt> &Body,
                    StmtKind Kind) -> const HighStmt * {
    const HighStmt *Hit = nullptr;
    for (const HighStmt &S : Body) {
      if (IsHidden(S))
        continue;
      if (Hit)
        return nullptr;
      if (S.Kind != Kind)
        return nullptr;
      Hit = &S;
    }
    return Hit;
  };
  auto AssignsCursor = [&](const HighStmt &S) {
    if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val)
      return false;
    if (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
      return false;
    const std::string Printed = printedForwardedVar(varName(S.Dst->Var), 0);
    return Printed == Cursor || varName(S.Dst->Var) == Cursor;
  };

  const HighStmt *MissIf = nullptr;
  const HighStmt *HitIf = nullptr;
  const HighStmt *Step = nullptr;
  for (const HighStmt &S : Loop.Body) {
    if (IsHidden(S))
      continue;
    if (!MissIf) {
      if ((S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse) && S.Cond &&
          IsNullCheck(*S.Cond) && stmtsEffectivelyEmpty(S.ElseBody)) {
        if (const HighStmt *Ret = LiveOf(S.Body, StmtKind::Return);
            Ret && Ret->RetVal) {
          MissIf = &S;
          continue;
        }
      }
      return false;
    }
    if (!HitIf) {
      if ((S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse) && S.Cond &&
          stmtsEffectivelyEmpty(S.ElseBody) &&
          LiveOf(S.Body, StmtKind::Break)) {
        HitIf = &S;
        continue;
      }
      return false;
    }
    if (!Step) {
      if (AssignsCursor(S)) {
        Step = &S;
        continue;
      }
      return false;
    }
    return false;
  }
  if (!MissIf || !HitIf || !Step)
    return false;

  const HighStmt *MissRet = nullptr;
  for (const HighStmt &S : MissIf->Body) {
    if (IsHidden(S))
      continue;
    if (S.Kind == StmtKind::Return)
      MissRet = &S;
  }
  // A function printed `void` returns no value the fold could print.
  if (!MissRet || !MissRet->RetVal || InferredVoid)
    return false;

  auto Targeted = [&](const HighStmt &S) {
    return S.Addr && S.Addr != InvalidVA && GotoTargets.count(S.Addr);
  };
  const size_t AfterIdx = NextLive(WhileIdx + 1);
  const HighStmt *AfterRet = nullptr;
  if (AfterIdx < End && Stmts[AfterIdx].Kind == StmtKind::Return &&
      Stmts[AfterIdx].RetVal)
    AfterRet = &Stmts[AfterIdx];
  const bool Fold = AfterRet && !Targeted(*AfterRet) && !Targeted(*MissIf) &&
                    !Targeted(*MissRet);

  auto WriteLabel = [&](const HighStmt &S) {
    if (Targeted(S)) {
      OS << blockLabel(S.Addr) + ":\n";
      DeferredFlagConstants.clear();
    }
  };
  auto WriteAssignRhs = [&](const HighStmt &S) {
    auto DeclaredType = declaredParamType(S.Dst->Var);
    if (!DeclaredType)
      DeclaredType = S.Dst->Type;
    if (DeclaredType && DeclaredType->Kind == NdTypeKind::Ptr)
      OS << "(" << typeToC(DeclaredType) << ")(uintptr_t)(" << exprStr(*S.Val)
         << ")";
    else
      OS << exprStr(*S.Val);
  };

  const bool HeaderTargeted = Targeted(Loop);
  if (HeaderTargeted) {
    writeStmt(Init, Indent);
    WriteLabel(Loop);
  }
  // The step assigns the cursor on the back edge, and the body can assign a
  // deferred flag. Neither fact from before the loop survives the header.
  const auto AtLoop = DeferredFlagConstants;
  forgetProvedFlagsWrittenIn(Loop.Body);
  if (const auto Flag = DeferredUnknownFlags.find(varName(Init.Dst->Var));
      Flag != DeferredUnknownFlags.end())
    DeferredFlagConstants.erase(Flag->second);
  emitIndent(Indent);
  OS << "for (" << Cursor;
  if (HeaderTargeted)
    OS << "; ";
  else {
    OS << " = ";
    WriteAssignRhs(Init);
    OS << "; ";
  }
  if (Fold)
    OS << Cursor << "; ";
  else
    OS << "; ";
  OS << Cursor << " = " << exprStr(*Step->Val) << ") {\n";
  if (Fold) {
    WriteLabel(*HitIf);
    emitIndent(Indent + 1);
    OS << "if (" << condStr(*HitIf->Cond) << ") {\n";
    emitIndent(Indent + 2);
    OS << "return " << formatReturnExpr(*AfterRet->RetVal) << ";\n";
    emitIndent(Indent + 1);
    OS << "}\n";
  } else {
    WriteLabel(*MissIf);
    writeStmt(*MissIf, Indent + 1);
    WriteLabel(*HitIf);
    writeStmt(*HitIf, Indent + 1);
  }
  emitIndent(Indent);
  OS << "}\n";
  DeferredFlagConstants = AtLoop;
  forgetProvedFlagsWrittenIn(Loop.Body);
  if (const auto Flag = DeferredUnknownFlags.find(varName(Init.Dst->Var));
      Flag != DeferredUnknownFlags.end())
    DeferredFlagConstants.erase(Flag->second);
  if (Fold) {
    emitIndent(Indent);
    OS << "return " << formatReturnExpr(*MissRet->RetVal) << ";\n";
  }
  Last = Fold ? AfterIdx : WhileIdx;
  return true;
}

// A loop's header can name a label in the body. A jump there skips
// at least the first condition test, unlike falling through to the loop.
static bool loopHeaderInBody(const HighStmt &Loop) {
  bool Found = false;
  walkStmts(Loop.Body, [&](const HighStmt &Inner) {
    Found |= Inner.Addr == Loop.LoopHeaderAddr;
  });
  return Found;
}

static bool isStackFailure(HighCWriter &W, const HighStmt &Test,
                           const HighStmt &Fail) {
  const auto *Call = stmtCallExpr(Fail);
  if (!Call || !isNoreturnCallExpr(*Call) || Call->IsIndirectCall ||
      Call->CallTarget != "__stack_chk_fail" || Call->SourceCallHint ||
      !Call->Operands.empty() || W.isLabelAddress(Fail.Addr) ||
      W.stmtHiddenFromC(Fail) ||
      (Fail.Kind == StmtKind::Assign &&
       (!Fail.Dst || Fail.Dst->Kind != ExprKind::Var)))
    return false;
  const auto ReadsGuard = [&](const ExprPtr &E) {
    if (!E || E->Kind != ExprKind::Load || !E->Type ||
        E->Operands.size() != 1 || !E->Operands[0])
      return false;
    const auto Offset = W.constAddress(*E->Operands[0]);
    return Offset &&
           isThreadStackGuardWord(W.Opts.TheArch, E->MemoryAddressSpace,
                                  *Offset, E->Type->Size);
  };
  return llvm::any_of(Test.Cond->Operands, ReadsGuard);
}

// In a nonrecursive, acyclic body with a single final check, make the
// thread access explicit without moving either read.
// Keep the helpers for retries and alternative epilogues.
static bool directThreadWord(HighCWriter &W, const HighStmt &Check) {
  if (Check.Kind != StmtKind::If || !Check.Cond ||
      Check.Cond->Kind != ExprKind::BinOp ||
      Check.Cond->Op != NdOp::INT_NOTEQUAL ||
      Check.Cond->Operands.size() != 2 || Check.Body.size() != 1 ||
      !Check.ElseBody.empty() || !isStackFailure(W, Check, Check.Body.front()))
    return false;
  const auto &Body = W.CurrentFunc->Body;
  bool Single = true;
  walkStmts(Body, [&](const HighStmt &S) {
    if (const auto *C = stmtCallExpr(S);
        C && C->Kind == ExprKind::Call && C->IntrinsicId == Intrinsic::None &&
        (C->CallAddr == W.CurrentFunc->Entry ||
         (!C->CallTarget.empty() && C->CallTarget == W.CurrentFunc->Name)))
      Single = false;
    if ((S.Kind == StmtKind::Return && &S != &Body.back()) ||
        S.Kind == StmtKind::While || S.Kind == StmtKind::DoWhile ||
        S.Kind == StmtKind::For || S.Kind == StmtKind::Goto)
      Single = false;
  });
  return Single;
}

static void writeStackComparison(HighCWriter &W, const HighStmt &Test,
                                 const HighStmt &Fail, int Indent) {
  const bool SuccessFirst = Test.Cond->Op == NdOp::INT_EQUAL;
  // Keep the reload in the predicate, in place and evaluated once. The
  // failure call and the comparison retain separate source positions.
  W.writeMappedStmt(Test, [&] {
    W.emitIndent(Indent);
    W.writeMappedStmt(Fail, [&] { W.OS << W.StackCheckHelper; });
    W.OS << "("
         << (SuccessFirst ? W.condStr(*Test.Cond) : W.invertCondStr(*Test.Cond))
         << ");\n";
  });
}

bool HighCWriter::tryWriteStackCheck(llvm::ArrayRef<HighStmt> Stmts, size_t &I,
                                     int Indent) {
  const auto &Test = Stmts[I];
  if (Test.Kind != StmtKind::If || !Test.Cond || Test.Body.size() != 1 ||
      Test.Cond->Kind != ExprKind::BinOp || Test.Cond->Operands.size() != 2 ||
      GoLowered || !ItaniumInvokes.empty() || InCxxCleanupBody)
    return false;
  // Either the taken edge fails, or the taken edge returns and the
  // fallthrough fails. Do not move work from either edge across the check.
  const bool SuccessFirst = Test.Cond->Op == NdOp::INT_EQUAL;
  const auto &Taken = Test.Body.front();
  if (SuccessFirst) {
    if (I + 1 == Stmts.size() || Taken.Kind != StmtKind::Return ||
        !Taken.CxxContinuationReturnTargets.empty() ||
        isLabelAddress(Taken.Addr) || stmtHiddenFromC(Taken))
      return false;
  } else if (Test.Cond->Op != NdOp::INT_NOTEQUAL)
    return false;
  const auto &Fail = SuccessFirst ? Stmts[I + 1] : Taken;
  if (!isStackFailure(*this, Test, Fail))
    return false;

  writeStackComparison(*this, Test, Fail, Indent);
  if (SuccessFirst) {
    writeStmt(Taken, Indent);
    ++I;
  }
  return true;
}

// One-time registration can select a descriptor and its first callback
// together. Some arms have already folded the callback load. Only put
// back the common access if the immutable descriptor proves both words.
static bool writeCallbackSelection(HighCWriter &W, const HighStmt &Guard,
                                   const HighStmt &Exit, int Indent) {
  const auto *Img = W.Opts.Image;
  if (!Img || Img->Arch != Arch::ARM || !Img->LoadsAtLinkAddress ||
      Guard.Body.size() < 7 || Exit.Kind != StmtKind::Return ||
      !W.InferredVoid || Guard.Kind != StmtKind::If || !Guard.Cond ||
      W.FinallyTest || Guard.KeepsName || Guard.LeavesTry ||
      Guard.AbnormalExit || W.stmtHiddenFromC(Exit) ||
      !W.SEHLandingsBehind.empty() || !W.LeaveTargets.empty() ||
      !W.DeferredUnknownFlags.empty())
    return false;
  // The first case falls through to publication, invocation and the
  // ready flag. Other arms can hold clones of all three plus the exit.
  auto Body = [&](const HighStmt &Test) {
    llvm::SmallVector<const HighStmt *, 8> Out;
    if (!Test.ElseBody.empty())
      return Out;
    for (const auto &S : Test.Body) {
      if (S.KeepsName || S.LeavesTry || S.AbnormalExit ||
          W.BitFieldStatements.count(&S))
        return decltype(Out){};
      if (S.Kind == StmtKind::Nop ||
          (S.Kind == StmtKind::Block && S.Body.empty()))
        continue;
      if (Out.size() == 7 || W.stmtHiddenFromC(S) || W.stmtSuppressedAsDead(S))
        return decltype(Out){};
      Out.push_back(&S);
    }
    return Out;
  };
  const auto First = Body(Guard);
  if (First.size() != 7 || First[0]->Kind != StmtKind::Assign ||
      !First[0]->Dst || !First[0]->Val ||
      First[0]->Val->Kind != ExprKind::Call ||
      First[0]->Val->IntrinsicId != Intrinsic::None ||
      First[0]->Val->DoesNotReturn || First[1]->Kind != StmtKind::If)
    return false;
  const auto Second = Body(*First[1]);
  if (Second.size() != 7 || Second[0]->Kind != StmtKind::If)
    return false;
  const auto Other = Body(*Second[0]);
  if (Other.size() != 5 || Other.front()->Kind != StmtKind::Assign ||
      !Other.front()->Dst || !Other.front()->Val || !First[3]->Dst)
    return false;
  const auto &Table = First[3]->Dst, &Target = Other.front()->Dst,
             &Index = First[0]->Dst;
  if (!plainScalarCarrier(W, *Table, 4) || !plainScalarCarrier(W, *Index, 4) ||
      !plainScalarCarrier(W, *Target, 4) ||
      std::set<std::string>{W.varName(Table->Var), W.varName(Index->Var),
                            W.varName(Target->Var)}
              .size() != 3)
    return false;
  auto Same = [](const ExprPtr &L, const ExprPtr &R) {
    return L && R && L->structuralEq(*R);
  };
  // A phi copy and the surviving load may have different IR kinds.
  // Only a coalesced local with the same full-width view is shared.
  auto Carrier = [&](const ExprPtr &L, const ExprPtr &R) {
    return L && plainScalarCarrier(W, *L, 4) &&
           highSourceLocalIdentity(L->Var) == highSourceLocalIdentity(R->Var) &&
           W.varName(L->Var) == W.varName(R->Var);
  };
  auto Constant = [&](const ExprPtr &E, NdOp Op,
                      const ExprPtr &V) -> std::optional<uint32_t> {
    if (!E || E->Kind != ExprKind::BinOp || E->Op != Op ||
        !Same(E->Operands[0], V) || E->Operands[1]->Kind != ExprKind::Const ||
        E->Operands[1]->ConstVal > UINT32_MAX)
      return std::nullopt;
    return static_cast<uint32_t>(E->Operands[1]->ConstVal);
  };
  const auto FirstKey = Constant(First[1]->Cond, NdOp::INT_NOTEQUAL, Index);
  const auto SecondKey = Constant(Second[0]->Cond, NdOp::INT_NOTEQUAL, Index);
  const auto &Load = *Other.front()->Val;
  if (!FirstKey || !SecondKey || FirstKey == SecondKey ||
      Constant(Guard.Cond, NdOp::INT_EQUAL, Table) != 0 ||
      Load.Kind != ExprKind::Load || Load.SourceObservedLoad ||
      Load.MemoryOrdering != NdMemoryOrdering::None ||
      Load.MemoryAddressSpace != NdMemoryAddressSpace::Default || !Load.Type ||
      Load.Type->Kind != NdTypeKind::Int || Load.Type->Size != 4 ||
      Constant(Load.Operands.front(), NdOp::INT_ADD, Table) != 4)
    return false;
  // Each pair is a tag and a callback address in readable, fixed,
  // immutable storage. The unresolved case retains its original base
  // and may fault at its original load. Do not speculate that load.
  auto Descriptor = [&](const HighStmt &Fn, const HighStmt &Base,
                        unsigned Key) {
    if (Fn.Kind != StmtKind::Assign || Base.Kind != StmtKind::Assign ||
        !Carrier(Fn.Dst, Target) || !Same(Base.Dst, Table) || !Fn.Val ||
        !Base.Val || Fn.Val->Kind != ExprKind::Const ||
        Base.Val->Kind != ExprKind::Const || !Base.Val->ConstVal ||
        (Base.Val->ConstVal & 3) || Base.Val->ConstVal > UINT32_MAX - 7 ||
        !Fn.Val->ConstVal || Fn.Val->ConstVal > UINT32_MAX || !Fn.Val->Type ||
        Fn.Val->Type->Size != 4 || !Base.Val->Type ||
        Base.Val->Type->Size != 4 || Img->hasBytePatchIn(Base.Val->ConstVal, 8))
      return false;
    auto Bytes = readImmutableCodeBytes(*Img, Base.Val->ConstVal, 8);
    return Bytes && readLE<uint32_t>(Bytes->data()) == Key &&
           readLE<uint32_t>(Bytes->data() + 4) == Fn.Val->ConstVal;
  };
  if (!Descriptor(*First[2], *First[3], *FirstKey) ||
      !Descriptor(*Second[1], *Second[2], *SecondKey))
    return false;
  auto Store = [&](const HighStmt &S, const HighStmt &Original) {
    return S.Kind == StmtKind::Store && !S.ObservedStore &&
           S.MemoryOrdering == NdMemoryOrdering::None &&
           S.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           Same(S.StoreAddr, Original.StoreAddr) &&
           Same(S.StoreVal, Original.StoreVal);
  };
  auto Returns = [](const HighStmt &S) {
    return S.Kind == StmtKind::Return && !S.RetVal && !S.KeepsName &&
           !S.LeavesTry && !S.AbnormalExit &&
           S.CxxContinuationReturnTargets.empty();
  };
  auto Invoked = [](const HighStmt &S) -> ExprPtr {
    if (S.Kind == StmtKind::Call)
      return S.CallExpr;
    if (S.Kind == StmtKind::ExprStmt)
      return S.Val;
    return {};
  };
  const auto Call = Invoked(*First[5]);
  if (!Call || Call->Kind != ExprKind::Call || !Call->IsIndirectCall ||
      Call->IsTailCall || Call->DoesNotReturn ||
      !Carrier(Call->IndirectTarget, Target) ||
      !Same(First[4]->StoreVal, Table) || !Returns(Exit) ||
      !Returns(*Second.back()) || !Returns(*Other.back()))
    return false;
  auto Tail = [&](llvm::ArrayRef<const HighStmt *> Arm) {
    const auto Site = Invoked(*Arm[1]);
    return Store(*Arm[0], *First[4]) && Same(Site, Call) && !Site->IsTailCall &&
           Site->CallSiteAddr == Call->CallSiteAddr &&
           Store(*Arm[2], *First[6]);
  };
  if (!Tail(llvm::ArrayRef(First).take_back(3)) ||
      !Tail(llvm::ArrayRef(Second).take_back(4)) ||
      !Tail(llvm::ArrayRef(Other).take_back(4)))
    return false;
  W.writeMappedStmt(Guard, [&] {
    W.emitIndent(Indent);
    W.OS << "if (" << W.invertCondStr(*Guard.Cond) << ") {\n";
    W.writeStmt(Exit, Indent + 1);
    W.emitIndent(Indent);
    W.OS << "}\n";
  });
  W.writeStmt(*First[0], Indent);
  auto SelectBase = [&](const HighStmt &Test, const HighStmt &Base) {
    W.writeMappedStmt(Test, [&] {
      W.writeObserved(Base, [&] {
        W.emitIndent(Indent);
        const auto Name = W.varName(Table->Var);
        W.OS << Name << " = " << W.invertCondStr(*Test.Cond) << " ? "
             << W.exprStr(*Base.Val) << " : " << Name << ";\n";
      });
    });
  };
  SelectBase(*First[1], *First[3]);
  SelectBase(*Second[0], *Second[2]);
  W.writeObserved(*First[2], [&] {
    W.writeObserved(*Second[1], [&] { W.writeStmt(*Other.front(), Indent); });
  });
  // Keep all three mappings at each shared effect.
  for (unsigned I = 0; I < 3; ++I)
    W.writeObserved(*Second[3 + I], [&] {
      W.writeObserved(*Other[1 + I],
                      [&] { W.writeStmt(*First[4 + I], Indent); });
    });
  W.writeObserved(*Second.back(), [&] {
    W.writeObserved(*Other.back(), [&] { W.writeStmt(Exit, Indent); });
  });
  return true;
}

// A filling loop leaves by reaching its bound or by a read returning
// zero. Only the latter must reload the count: even an unsuccessful
// call may have changed it. Share a cloned completion without speculating
// that load, by selecting the existing local or the published count.
static bool writeJoinedCount(HighCWriter &W, llvm::ArrayRef<HighStmt> Tail,
                             int Indent) {
  const auto &Loop = Tail.front();
  if (Tail.size() < 4 || Loop.Body.size() < 3 ||
      (Loop.Cond &&
       (Loop.Cond->Kind != ExprKind::Const || !Loop.Cond->ConstVal)) ||
      W.FinallyTest || !W.StackCheckHelper.empty() ||
      !W.SEHLandingsBehind.empty() || !W.LeaveTargets.empty() ||
      !W.DeferredUnknownFlags.empty())
    return false;
  auto Plain = [&](const HighStmt &S) {
    return !S.KeepsName && !S.LeavesTry && !S.AbnormalExit &&
           S.CxxContinuationReturnTargets.empty() &&
           !W.BitFieldStatements.count(&S);
  };
  auto Marker = [&](const HighStmt &S) {
    return Plain(S) && (S.Kind == StmtKind::Nop ||
                        (S.Kind == StmtKind::Block && S.Body.empty()));
  };
  auto Branch = [&](const HighStmt &S) {
    return S.Kind == StmtKind::If && S.Cond && S.ElseBody.empty() && Plain(S);
  };
  auto Sequence = [&](const HighStmt &S) {
    return Marker(S) ||
           ((S.Kind == StmtKind::Assign || S.Kind == StmtKind::Store ||
             S.Kind == StmtKind::Call || S.Kind == StmtKind::ExprStmt) &&
            Plain(S) && !isNoReturnCallStmt(S));
  };
  auto Word = [&](const ExprPtr &E, unsigned Size) {
    return E && E->Type && E->Type->Kind == NdTypeKind::Int &&
           !E->Type->IsEnum && E->Type->Size == Size;
  };
  auto Visible = [&](const HighStmt &S) {
    return Plain(S) && !W.stmtHiddenFromC(S) && !W.stmtSuppressedAsDead(S);
  };
  // On the other arm only a non-returning call follows the update.
  const auto &Outer = Loop.Body[Loop.Body.size() - 2];
  auto Setup = llvm::ArrayRef(Loop.Body).drop_back(2);
  if (!Plain(Loop) || Loop.Body.back().Kind != StmtKind::Break ||
      !Plain(Loop.Body.back()) || !llvm::all_of(Setup, Sequence) ||
      !Branch(Outer) || highEvaluationActs(*Outer.Cond) ||
      Outer.Body.size() < 2 || !Visible(Outer.Body.back()) ||
      !isNoReturnCallStmt(Outer.Body.back()) ||
      !llvm::all_of(llvm::ArrayRef(Outer.Body).drop_back(2), Marker))
    return false;
  const auto &Update = Outer.Body[Outer.Body.size() - 2], &Reload = Tail[1],
             &Check = Tail[2];
  if (!Branch(Update) || !Branch(Check) || Check.Body.size() < 2 ||
      Update.Body.size() < 4 + Check.Body.size() ||
      Reload.Kind != StmtKind::Assign || !Visible(Reload) || !Reload.Dst ||
      !plainScalarCarrier(W, *Reload.Dst, 8))
    return false;
  const auto Prefix = llvm::ArrayRef(Update.Body).drop_back(Check.Body.size());
  const auto &More = Prefix.back(), &Save = Prefix[Prefix.size() - 2],
             &Store = Prefix[Prefix.size() - 3],
             &Live = Prefix[Prefix.size() - 4];
  if (!Branch(More) || More.Body.empty() ||
      More.Body.back().Kind != StmtKind::Continue || !Plain(More.Body.back()) ||
      !llvm::all_of(llvm::ArrayRef(More.Body).drop_back(), Marker) ||
      !llvm::all_of(Prefix.drop_back(), Sequence) ||
      Live.Kind != StmtKind::Assign || !Live.Dst ||
      !plainScalarCarrier(W, *Live.Dst, 8) || Save.Kind != StmtKind::Assign ||
      !Save.Dst || !plainScalarCarrier(W, *Save.Dst, 4) || !Visible(Save) ||
      !Visible(Store) || !Visible(Live) ||
      W.declaredTypeNamed(W.varName(Save.Dst->Var))->IsSigned ||
      Store.Kind != StmtKind::Store || !Store.StoreAddr ||
      Store.ObservedStore ||
      Store.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Store.MemoryOrdering != NdMemoryOrdering::None)
    return false;
  auto Wide = [&](const ExprPtr &E) {
    return Word(E, 8) && E->Kind == ExprKind::UnaryOp &&
           E->Op == NdOp::INT_ZEXT && Word(E->Operands.front(), 4);
  };
  auto Low = [&](const ExprPtr &E, const ExprPtr &Wide) {
    return Word(E, 4) && E->Kind == ExprKind::BinOp &&
           E->Op == NdOp::SUBBYTES && E->Operands[1]->Kind == ExprKind::Const &&
           !E->Operands[1]->ConstVal && E->Operands[0]->structuralEq(*Wide);
  };
  // The carried value is exactly the zero-extended stored word. Falling
  // through the unsigned upper-bound test proves it cannot be zero.
  if (!Wide(Reload.Val) || !Wide(Live.Val) || !Low(Store.StoreVal, Live.Dst) ||
      !Low(Save.Val, Live.Dst) || More.Cond->Kind != ExprKind::BinOp ||
      More.Cond->Op != NdOp::INT_LESSEQUAL ||
      !Low(More.Cond->Operands[0], Live.Dst) ||
      More.Cond->Operands[1]->Kind != ExprKind::Const ||
      Check.Cond->Kind != ExprKind::BinOp ||
      Check.Cond->Op != NdOp::INT_NOTEQUAL ||
      !Low(Check.Cond->Operands[0], Reload.Dst) ||
      Check.Cond->Operands[1]->Kind != ExprKind::Const ||
      Check.Cond->Operands[1]->ConstVal)
    return false;
  const auto &Load = *Reload.Val->Operands.front();
  const auto &Address = *Store.StoreAddr;
  if (Load.Kind != ExprKind::Load || Load.SourceObservedLoad ||
      Load.MemoryOrdering != NdMemoryOrdering::None ||
      Load.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      !Address.structuralEq(*Load.Operands.front()) ||
      (Address.Kind != ExprKind::Const &&
       !(Address.Kind == ExprKind::Var && Address.Var.Kind == MedVar::Param &&
         !W.AddressTakenNames.count(W.varName(Address.Var)))))
    return false;
  auto Full = llvm::ArrayRef(Update.Body).take_back(Check.Body.size());
  auto Copy = [&](const HighStmt &S, const ExprPtr &V) {
    return S.Kind == StmtKind::Assign && S.Dst && S.Val && Visible(S) &&
           plainScalarCarrier(W, *S.Dst, 8) && S.Val->structuralEq(*V);
  };
  const auto &Join = Check.Body.front();
  if (!Copy(Full.front(), Live.Dst) || !Copy(Join, Reload.Dst) ||
      !Full.front().Dst->structuralEq(*Join.Dst) ||
      Check.Body.back().Kind != StmtKind::Return)
    return false;
  const auto Name = W.varName(Reload.Dst->Var);
  // The shared sequence must not read the new definition of the
  // reloaded count on the path where it had no definition before.
  auto Same = [&](const ExprPtr &A, const ExprPtr &B) {
    return A && B && A->structuralEq(*B) &&
           equalSourceTypes(A->Type, B->Type) && !highEvaluationActs(*A) &&
           !highEvaluationActs(*B) && !W.readsThroughForwards(*A, Name) &&
           !W.readsThroughForwards(*B, Name);
  };
  for (size_t I = 1; I < Full.size(); ++I) {
    const auto &A = Full[I], &B = Check.Body[I];
    if (A.Kind != B.Kind || !Visible(A) || !Visible(B))
      return false;
    switch (A.Kind) {
    case StmtKind::Store:
      if (A.ObservedStore || B.ObservedStore ||
          A.MemoryOrdering != B.MemoryOrdering ||
          A.MemoryAddressSpace != B.MemoryAddressSpace ||
          !Same(A.StoreAddr, B.StoreAddr) || !Same(A.StoreVal, B.StoreVal))
        return false;
      break;
    case StmtKind::Assign:
      if (!Same(A.Dst, B.Dst) || !Same(A.Val, B.Val))
        return false;
      break;
    case StmtKind::Return:
      if (I + 1 != Full.size() || !Same(A.RetVal, B.RetVal))
        return false;
      break;
    default:
      return false;
    }
  }
  const auto *Failure =
      llvm::find_if(Tail.drop_front(3),
                    [](const HighStmt &S) { return isNoReturnCallStmt(S); });
  if (Failure == Tail.end() || !Visible(*Failure) ||
      W.declaredTypeNamed("count_source") || W.namesFileScope("count_source") ||
      W.isEmittedParamName("count_source"))
    return false;
  auto Line = [&](int Depth, llvm::StringRef Text) {
    W.emitIndent(Depth);
    W.OS << Text << "\n";
  };
  auto Open = [&](const HighStmt &S, int Depth) {
    W.writeMappedStmt(S, [&] {
      W.emitIndent(Depth);
      W.OS << "if (" << W.condStr(*S.Cond) << ") {\n";
    });
  };
  Line(Indent, "const uint32_t *count_source;");
  W.writeMappedStmt(Loop, [&] {
    llvm::SaveAndRestore<const HighStmt *> Continued(W.ContinuedLoop, &Loop);
    Line(Indent, "while (1) {");
    W.writeStmts(Loop.Body, Indent + 1, Setup.size());
    W.emitIndent(Indent + 1);
    W.OS << "count_source = (const uint32_t *)(uintptr_t)("
         << W.memoryAddress(Address) << ");\n";
    Open(Outer, Indent + 1);
    Open(Update, Indent + 2);
    W.writeStmts(Update.Body, Indent + 3, Prefix.size() - 1);
    W.emitIndent(Indent + 3);
    W.OS << "count_source = &" << W.varName(Save.Dst->Var) << ";\n";
    W.writeStmt(More, Indent + 3);
    Line(Indent + 3, "break;");
    Line(Indent + 2, "}");
    W.writeStmts(Outer.Body, Indent + 2, Outer.Body.size(),
                 Outer.Body.size() - 1);
    Line(Indent + 1, "}");
    W.writeStmt(Loop.Body.back(), Indent + 1);
    Line(Indent, "}");
  });
  W.writeMappedStmt(Reload, [&] {
    W.emitIndent(Indent);
    W.OS << Name << " = *count_source;\n";
  });
  W.writeMappedStmt(Check, [&] {
    W.emitIndent(Indent);
    W.OS << "if (" << W.invertCondStr(*Check.Cond) << ") {\n";
  });
  const size_t Start = W.CurrentFunc->Body.size() - Tail.size();
  W.writeStmts(W.CurrentFunc->Body, Indent + 1,
               Start + (Failure - Tail.begin()) + 1, Start + 3);
  Line(Indent, "}");
  for (size_t I = 0; I < Full.size(); ++I)
    W.writeObserved(Full[I], [&] { W.writeStmt(Check.Body[I], Indent); });
  return true;
}

// Select a call result or a memory word into one scalar. Keep the call
// assignment in its operand: the temporary may still have other readers.
// In particular there is no unconditional read of the fallback address.
static bool writeCallOrWord(HighCWriter &W, const HighStmt &Choice,
                            int Indent) {
  auto Plain = [&](const HighStmt &S) {
    return !S.AbnormalExit && !S.LeavesTry && !S.KeepsName &&
           !W.stmtHiddenFromC(S) && !W.stmtSuppressedAsDead(S) &&
           !W.BitFieldStatements.count(&S);
  };
  if (!Choice.Cond || Choice.Body.size() < 2 || Choice.ElseBody.empty() ||
      !Plain(Choice) || !W.DeferredUnknownFlags.empty() ||
      !W.GotoTargets.empty() || !W.GotoTargetUses.empty() || W.FinallyTest ||
      W.InCxxCleanupBody || W.InEHClauseBody || !W.ItaniumInvokes.empty() ||
      !W.MsvcInvokes.empty() || W.GoLowered || !W.SEHLandings.empty() ||
      !W.SEHLandingsBehind.empty() || !W.LeaveTargets.empty())
    return false;
  auto Empty = [](const HighStmt &S) {
    return S.Kind == StmtKind::Nop && !S.KeepsName;
  };
  if (!llvm::all_of(llvm::ArrayRef(Choice.Body).drop_front(2), Empty) ||
      !llvm::all_of(llvm::ArrayRef(Choice.ElseBody).drop_front(), Empty))
    return false;
  const auto &Capture = Choice.Body[0], &Copy = Choice.Body[1],
             &Read = Choice.ElseBody.front();
  if (Read.Kind != StmtKind::Assign || !Read.Val ||
      Read.Val->Kind != ExprKind::Load || !Read.Val->Type ||
      Read.Val->SourceObservedLoad ||
      Read.Val->MemoryOrdering != NdMemoryOrdering::None ||
      Read.Val->MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const auto Width = Read.Val->Type->Size;
  auto Word = [&](const HighStmt &S) {
    return S.Kind == StmtKind::Assign && S.Dst && S.Val && S.Val->Type &&
           S.Val->Type->Kind == NdTypeKind::Int && !S.Val->Type->IsEnum &&
           S.Val->Type->Size == Width && Plain(S) &&
           plainScalarCarrier(W, *S.Dst, Width);
  };
  if ((Width != 4 && Width != 8) || !Word(Capture) || !Word(Copy) ||
      !Word(Read) ||
      highSourceLocalIdentity(Copy.Dst->Var) !=
          highSourceLocalIdentity(Read.Dst->Var) ||
      W.varName(Copy.Dst->Var) != W.varName(Read.Dst->Var) ||
      !W.lowBytesSource(*Copy.Val, Width).structuralEq(*Capture.Dst))
    return false;
  const auto *Call = Capture.Val.get();
  if (Call->Kind == ExprKind::BinOp && Call->Op == NdOp::SUBBYTES &&
      Call->Operands[1]->Kind == ExprKind::Const &&
      !Call->Operands[1]->ConstVal)
    Call = Call->Operands[0].get();
  if (Call->Kind != ExprKind::Call || Call->IntrinsicId != Intrinsic::None ||
      Call->IsIndirectCall || Call->IsTailCall || W.knownVoidCall(*Call) ||
      W.isVoidSelfCall(*Call) || isNoreturnCallExpr(*Call))
    return false;
  const auto Result = W.varName(Copy.Dst->Var),
             Temp = W.varName(Capture.Dst->Var);
  if (Result == Temp)
    return false;
  auto Value = [&](const HighStmt &S, const std::string &Name) {
    return W.assignedText(W.declaredTypeNamed(Name), *S.Val, W.exprStr(*S.Val));
  };
  W.writeMappedStmt(Choice, [&] {
    W.emitIndent(Indent);
    W.OS << Result << " = (" << W.condStr(*Choice.Cond) << ") ? ";
    W.writeObserved(Copy, [&] {
      W.writeMappedStmt(Capture, [&] {
        W.OS << "(" << Temp << " = " << Value(Capture, Temp) << ")";
      });
    });
    W.OS << " : ";
    W.writeMappedStmt(Read, [&] { W.OS << Value(Read, Result); });
    W.OS << ";\n";
  });
  return true;
}

// A guarded retry can recurse along either arm. Make the empty path
// an early return, then close each arm after its last action. A check
// must still run once for each activation, after any recursive call.
static bool writeCheckedRetry(HighCWriter &W, llvm::ArrayRef<HighStmt> Rest,
                              int Indent) {
  const auto &Guard = Rest.front();
  if (Rest.size() < 3 || !W.InferredVoid || !Guard.Cond ||
      !Guard.ElseBody.empty() || W.StackCheckHelper.empty() || W.FinallyTest ||
      !W.DeferredUnknownFlags.empty() || !W.SEHLandingsBehind.empty() ||
      !W.LeaveTargets.empty() || beforeAnchors(Rest.drop_front(2).drop_back()))
    return false;
  const auto &Check = Rest[1], &Ret = Rest.back();
  auto Plain = [&](const HighStmt &S) {
    return !S.KeepsName && !S.AbnormalExit && !S.LeavesTry &&
           !W.stmtHiddenFromC(S) && !W.stmtSuppressedAsDead(S);
  };
  if (!Plain(Guard) || !Plain(Check) || !Plain(Ret) ||
      Ret.Kind != StmtKind::Return || Ret.RetVal ||
      !Ret.CxxContinuationReturnTargets.empty() || Check.Kind != StmtKind::If ||
      !Check.Cond || Check.Cond->Kind != ExprKind::BinOp ||
      Check.Cond->Op != NdOp::INT_NOTEQUAL || Check.Body.size() != 1 ||
      !Check.ElseBody.empty() || !isStackFailure(W, Check, Check.Body.front()))
    return false;
  const auto *Fork = beforeAnchors(Guard.Body);
  if (!Fork || Fork->Kind != StmtKind::IfElse || !Fork->Cond || !Plain(*Fork))
    return false;
  auto Retry = [&](const std::vector<HighStmt> &Body) {
    bool Found = false;
    walkStmts(Body, [&](const HighStmt &S) {
      if (const auto *Call = stmtCallExpr(S);
          Call && W.isVoidSelfCall(*Call) && !Call->IsIndirectCall &&
          !Call->IsTailCall && !isNoreturnCallExpr(*Call))
        Found = true;
    });
    return Found;
  };
  if (!Retry(Fork->Body) || !Retry(Fork->ElseBody))
    return false;
  auto Finish = [&](int Level) {
    writeStackComparison(W, Check, Check.Body.front(), Level);
    W.writeStmt(Ret, Level);
  };
  W.writeMappedStmt(Guard, [&] {
    W.emitIndent(Indent);
    W.OS << "if (" << W.invertCondStr(*Guard.Cond) << ") {\n";
  });
  Finish(Indent + 1);
  W.emitIndent(Indent);
  W.OS << "}\n";
  W.writeStmts(Guard.Body, Indent, Fork - Guard.Body.data());
  W.writeMappedStmt(*Fork, [&] {
    W.emitIndent(Indent);
    W.OS << "if (" << W.condStr(*Fork->Cond) << ") {\n";
  });
  W.writeStmtsIsolated(Fork->Body, Indent + 1);
  Finish(Indent + 1);
  W.emitIndent(Indent);
  W.OS << "}\n";
  W.writeStmtsIsolated(Fork->ElseBody, Indent);
  Finish(Indent);
  return true;
}

// In a scan with a signed direction, a compiler can save one comparison
// bit and materialize the stride as twice that bit minus one. The decisions
// below may be brought together only for an independent, unaliased input.
static bool scanDirection(HighCWriter &W, const HighStmt &Bit,
                          const HighStmt &Step,
                          llvm::ArrayRef<const HighStmt *> Before) {
  auto Integer = [](const TypeRef &T) {
    return T && T->Kind == NdTypeKind::Int && !T->IsEnum && T->Size &&
           T->Size <= sizeof(uint64_t);
  };
  auto Local = [&](const HighStmt &S) {
    return S.Kind == StmtKind::Assign && S.Dst && S.Val &&
           Integer(S.Val->Type) && !S.IsPhiCopy && !W.stmtHiddenFromC(S) &&
           !W.stmtSuppressedAsDead(S) &&
           plainScalarCarrier(W, *S.Dst, S.Val->Type->Size);
  };
  if (!Local(Bit) || !Local(Step))
    return false;
  const auto &Delta = W.lowBytesSource(*Step.Val, Step.Val->Type->Size);
  if (Delta.Kind != ExprKind::BinOp || Delta.Op != NdOp::INT_SUB ||
      Delta.Operands.size() != 2 ||
      Delta.Operands[1]->Kind != ExprKind::Const ||
      Delta.Operands[1]->ConstVal != 1 ||
      W.isAddressProvenance(Delta.Operands[1]->ConstProvenance))
    return false;
  const auto &Twice = *Delta.Operands[0];
  if (!Integer(Twice.Type) || Twice.Type->Size < Step.Val->Type->Size ||
      Twice.Kind != ExprKind::BinOp || Twice.Op != NdOp::INT_ADD ||
      Twice.Operands.size() != 2 ||
      !Twice.Operands[0]->structuralEq(*Bit.Dst) ||
      !Twice.Operands[1]->structuralEq(*Bit.Dst))
    return false;
  const HighExpr *Test = Bit.Val.get();
  for (unsigned I = 0; I < limits::kMaxIntegerViewUnwrapDepth &&
                       Test->Kind == ExprKind::UnaryOp &&
                       Test->Op == NdOp::INT_ZEXT && Test->Operands.size() == 1;
       ++I)
    Test = Test->Operands.front().get();
  if (Test->Kind != ExprKind::BinOp || Test->Op != NdOp::INT_SLESS ||
      Test->Operands.size() != 2 || !isZeroConstant(*Test->Operands[0]) ||
      W.isAddressProvenance(Test->Operands[0]->ConstProvenance))
    return false;
  const auto &Arg = *Test->Operands[1];
  if (Arg.Kind != ExprKind::Var || Arg.Var.Kind != MedVar::Param ||
      !Integer(Arg.Type) || W.placeVarText(Arg, 0) || W.frameSlotVarText(Arg))
    return false;
  const auto Param = W.varName(Arg.Var), B = W.varName(Bit.Dst->Var),
             D = W.varName(Step.Dst->Var);
  if (Param == B || Param == D || B == D || W.AddressTakenNames.count(Param) ||
      W.ValueForward.count(Param) || W.FieldForward.count(Param) ||
      W.CopyForward.count(Param) || W.UnknownOnlyNames.count(Param))
    return false;
  // A hidden assignment before the first guard can supply a value
  // forwarded into its predicate. Check those definitions as well.
  bool Redefined = false;
  walkStmts(W.CurrentFunc->Body, [&](const HighStmt &S) {
    if (&S == &Bit || &S == &Step || !S.Dst || S.Dst->Kind != ExprKind::Var)
      return;
    const auto Name = W.varName(S.Dst->Var);
    Redefined |= Name == Param || Name == B || Name == D;
  });
  if (Redefined)
    return false;
  // Neither of the destinations may be read or set on an earlier
  // guard path. In particular, a failure returns the *old* result.
  llvm::SmallVector<const HighExpr *, 16> Work;
  for (auto *S : Before)
    forEachExpr(*S, [&](const ExprPtr &E) { Work.push_back(E.get()); });
  // Also see through a forwarded guard call before the outer branch.
  for (const auto &S : W.CurrentFunc->Body) {
    if (&S == Before.front())
      break;
    if (W.stmtHiddenFromC(S))
      forEachExpr(S, [&](const ExprPtr &E) { Work.push_back(E.get()); });
  }
  while (!Work.empty()) {
    const auto *E = Work.pop_back_val();
    if (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi) {
      const auto Name = W.copyForwardName(W.varName(E->Var));
      if (Name == B || Name == D)
        return false;
    }
    E->forEachChildExpr([&](const ExprPtr &V) { Work.push_back(V.get()); });
  }
  return true;
}

struct ScanGate {
  const HighStmt *Test, *Reject, *Capture;
  bool RejectTrue, Join;
};

static void emitCheckedScan(HighCWriter &W, llvm::ArrayRef<ScanGate> Gates,
                            const HighStmt &Bit, const HighStmt &Step,
                            const HighStmt &Loop, const HighStmt &Check,
                            const HighStmt &Ret, int Indent) {
  auto &OS = W.OS;
  auto Finish = [&](int Level) {
    writeStackComparison(W, Check, Check.Body.front(), Level);
    W.writeStmt(Ret, Level);
  };
  W.writeStmt(Bit, Indent);
  W.writeMappedStmt(Step, [&] {
    W.emitIndent(Indent);
    OS << W.varName(Step.Dst->Var) << " = " << W.varName(Bit.Dst->Var)
       << " ? 1 : -1;\n";
  });
  for (size_t I = 0; I < Gates.size();) {
    const auto &G = Gates[I++];
    // A short-circuit pair shares one assignment. Keep the source
    // occurrences of both failures on that assignment.
    const auto *Next =
        I < Gates.size() && Gates[I].Join ? &Gates[I++] : nullptr;
    if (G.Capture)
      W.writeStmt(*G.Capture, Indent);
    const auto Condition = [&](const ScanGate &T) {
      return T.RejectTrue ? W.condStr(*T.Test->Cond)
                          : W.invertCondStr(*T.Test->Cond);
    };
    W.writeMappedStmt(*G.Test, [&] {
      W.emitIndent(Indent);
      OS << "if (" << logicalConditionOperand(Condition(G), false);
      if (Next)
        W.writeMappedStmt(*Next->Test, [&] {
          OS << " || (";
          writeCapture(W, *Next->Capture);
          OS << Condition(*Next) << ")";
        });
      OS << ") {\n";
    });
    auto Reject = [&] { W.writeStmt(*G.Reject, Indent + 1); };
    if (Next)
      W.writeObserved(*Next->Reject, Reject);
    else
      Reject();
    Finish(Indent + 1);
    W.emitIndent(Indent);
    OS << "}\n";
  }
  W.writeMappedStmt(Loop, [&] {
    W.emitIndent(Indent);
    OS << "while (1) {\n";
  });
  for (const auto &S : llvm::ArrayRef(Loop.Body).drop_back()) {
    if (W.stmtHiddenFromC(S))
      continue;
    if (S.Kind != StmtKind::If || S.Body.front().Kind != StmtKind::Break) {
      W.writeStmt(S, Indent + 1);
      continue;
    }
    W.writeMappedStmt(S, [&] {
      W.emitIndent(Indent + 1);
      OS << "if (" << W.condStr(*S.Cond) << ") {\n";
    });
    W.writeObserved(S.Body.front(), [&] { Finish(Indent + 2); });
    W.emitIndent(Indent + 1);
    OS << "}\n";
  }
  W.writeObserved(Loop.Body.back(), [&] { Finish(Indent + 1); });
  W.emitIndent(Indent);
  OS << "}\n";
}

// Several checks can reject a search with the same result. Keep a
// captured value with the check that consumes it, not with an earlier
// rejection. Once the search starts, each break runs the common epilogue.
static bool writeCheckedScan(HighCWriter &W, llvm::ArrayRef<HighStmt> Rest,
                             int Indent) {
  if (Rest.size() != 3 || W.InferredVoid || W.StackCheckHelper.empty() ||
      W.FinallyTest || !W.DeferredUnknownFlags.empty() ||
      !W.SEHLandingsBehind.empty() || !W.LeaveTargets.empty())
    return false;
  const auto &Check = Rest[1], &Ret = Rest.back();
  const auto Plain = [&](const HighStmt &S) {
    return !S.KeepsName && !S.LeavesTry && !S.AbnormalExit &&
           S.CxxContinuationReturnTargets.empty() &&
           !W.BitFieldStatements.count(&S) && !W.stmtSuppressedAsDead(S);
  };
  if (!Plain(Ret) || Ret.Kind != StmtKind::Return || !Ret.RetVal ||
      W.stmtHiddenFromC(Ret) || !Plain(Check) || Check.Kind != StmtKind::If ||
      !Check.Cond || Check.Cond->Kind != ExprKind::BinOp ||
      Check.Cond->Op != NdOp::INT_NOTEQUAL ||
      Check.Cond->Operands.size() != 2 || Check.Body.size() != 1 ||
      !Check.ElseBody.empty() || W.stmtHiddenFromC(Check) ||
      !isStackFailure(W, Check, Check.Body.front()))
    return false;
  llvm::SmallVector<ScanGate, 4> Gates;
  llvm::SmallVector<const HighStmt *, 16> Before{&Rest.front(), &Check, &Ret};
  auto Rejection = [&](const HighStmt &S) {
    if (!Plain(S) || W.stmtHiddenFromC(S) || S.Kind != StmtKind::Assign ||
        !S.Val || !S.Val->Type || S.Val->Kind != ExprKind::Const || !S.Dst ||
        W.isAddressProvenance(S.Val->ConstProvenance) ||
        !plainScalarCarrier(W, *S.Dst, S.Val->Type->Size))
      return false;
    if (Gates.empty())
      return W.lowBytesSource(*Ret.RetVal, S.Val->Type->Size)
          .structuralEq(*S.Dst);
    const auto &First = *Gates.front().Reject;
    return S.Val->Type->Size == First.Val->Type->Size &&
           S.Val->structuralEq(*First.Val) &&
           W.varName(S.Dst->Var) == W.varName(First.Dst->Var) &&
           highSourceLocalIdentity(S.Dst->Var) ==
               highSourceLocalIdentity(First.Dst->Var);
  };
  const HighStmt *Test = &Rest.front(), *Capture = nullptr;
  bool Join = false;
  llvm::ArrayRef<HighStmt> Arm;
  while (Test->Kind == StmtKind::IfElse) {
    if (!Plain(*Test) || !Test->Cond || W.stmtHiddenFromC(*Test))
      return false;
    bool Yes = Test->Body.size() == 1 && Rejection(Test->Body.front());
    if (!Yes &&
        !(Test->ElseBody.size() == 1 && Rejection(Test->ElseBody.front())))
      return false;
    auto &Failure = Yes ? Test->Body.front() : Test->ElseBody.front();
    Gates.push_back({Test, &Failure, Capture, Yes, Join});
    if (Test != &Rest.front())
      Before.push_back(Test);
    Before.push_back(&Failure);
    Arm = Yes ? Test->ElseBody : Test->Body;
    if (Arm.empty())
      return false;
    Test = &Arm.back();
    if (Test->Kind != StmtKind::IfElse)
      break;
    Capture = nullptr;
    Join = false;
    // A captured word read by the next test belongs to its operand.
    // A word kept for cleanup gets a separate statement before that test.
    for (const auto &S : Arm.drop_back()) {
      if (!Plain(S) || S.Kind != StmtKind::Assign || !S.Dst || !S.Val ||
          S.IsPhiCopy)
        return false;
      Before.push_back(&S);
      if (W.stmtHiddenFromC(S))
        continue;
      if (Capture || !S.Val->Type || S.Val->Kind != ExprKind::Load ||
          S.Val->SourceObservedLoad ||
          S.Val->MemoryOrdering != NdMemoryOrdering::None ||
          S.Val->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          !plainScalarCarrier(W, *S.Dst, S.Val->Type->Size))
        return false;
      Capture = &S;
    }
    if (Capture && Test->Cond) {
      llvm::SmallVector<const HighExpr *, 4> Uses{Test->Cond.get()};
      for (const auto &S : Arm.drop_back())
        if (&S != Capture)
          Uses.push_back(S.Val.get());
      while (!Uses.empty() && !Join) {
        const auto *E = Uses.pop_back_val();
        Join = E->structuralEq(*Capture->Dst);
        E->forEachChildExpr([&](const ExprPtr &V) { Uses.push_back(V.get()); });
      }
    }
  }
  const auto &Loop = *Test;
  if (Gates.size() < 2 || Arm.size() != 3 || Loop.Kind != StmtKind::While ||
      !Plain(Loop) || W.stmtHiddenFromC(Loop) || Loop.Body.empty() ||
      (Loop.Cond &&
       (Loop.Cond->Kind != ExprKind::Const || !Loop.Cond->ConstVal)) ||
      Loop.Body.back().Kind != StmtKind::Break || Loop.Body.size() < 3 ||
      !Rejection(Loop.Body[Loop.Body.size() - 2]))
    return false;
  const auto &Bit = Arm.front(), &Step = Arm[1];
  if (!Plain(Bit) || !Plain(Step) || !scanDirection(W, Bit, Step, Before))
    return false;
  bool Hit = false, Retry = false;
  for (const auto &S : llvm::ArrayRef(Loop.Body).drop_back()) {
    if (!Plain(S))
      return false;
    if (S.Kind == StmtKind::If) {
      if (!S.Cond || !S.ElseBody.empty() || S.Body.size() != 1 ||
          !Plain(S.Body.front()) || W.stmtHiddenFromC(S) ||
          W.stmtHiddenFromC(S.Body.front()))
        return false;
      if (S.Body.front().Kind == StmtKind::Break)
        Hit = true;
      else if (S.Body.front().Kind == StmtKind::Continue)
        Retry = true;
      else
        return false;
    } else if (S.Kind != StmtKind::Assign && S.Kind != StmtKind::Call &&
               S.Kind != StmtKind::ExprStmt)
      return false;
  }
  if (!Hit || !Retry || !Plain(Loop.Body.back()) ||
      W.stmtHiddenFromC(Loop.Body.back()))
    return false;
  emitCheckedScan(W, Gates, Bit, Step, Loop, Check, Ret, Indent);
  return true;
}

// Poll until either the sample matches the current slot, or the producer
// returns its sentinel. The comparison can only leave the unmatched edge
// with that sentinel. Keep the snapshots together in the loop condition:
// a producer may change the address, and cleanup still needs the last one.
static bool writeCheckedPoll(HighCWriter &W, llvm::ArrayRef<HighStmt> Rest,
                             int Indent) {
  if (Rest.size() != 3 || W.InferredVoid || W.StackCheckHelper.empty() ||
      W.FinallyTest || !W.DeferredUnknownFlags.empty() ||
      !W.GotoTargets.empty() || !W.SEHLandingsBehind.empty() ||
      !W.LeaveTargets.empty())
    return false;
  const auto &Outer = Rest[0], &Check = Rest[1], &Ret = Rest[2];
  auto Plain = [&](const HighStmt &S) {
    return !W.isLabelAddress(S.Addr) && !S.AbnormalExit && !S.LeavesTry &&
           !S.KeepsName && !W.BitFieldStatements.count(&S) &&
           S.CxxContinuationReturnTargets.empty();
  };
  auto Fork = [&](const HighStmt &S) {
    return S.Kind == StmtKind::IfElse && S.Cond && Plain(S) &&
           !W.stmtHiddenFromC(S);
  };
  if (!Fork(Outer) || Outer.Body.size() != 2 || !Fork(Outer.Body.back()) ||
      Ret.Kind != StmtKind::Return || !Ret.RetVal || !Plain(Ret) ||
      W.stmtHiddenFromC(Ret) || !Plain(Check) || Check.Kind != StmtKind::If ||
      !Check.Cond || Check.Cond->Kind != ExprKind::BinOp ||
      Check.Cond->Op != NdOp::INT_NOTEQUAL || Check.Body.size() != 1 ||
      !Check.ElseBody.empty() || W.stmtHiddenFromC(Check) ||
      !isStackFailure(W, Check, Check.Body.front()))
    return false;
  const auto &Inner = Outer.Body.back(), &Offset = Outer.Body.front();
  const auto *Loop = beforeAnchors(Inner.Body);
  if (!Loop || Loop->Kind != StmtKind::While || !Plain(*Loop) ||
      W.stmtHiddenFromC(*Loop) ||
      (Loop->Cond &&
       (Loop->Cond->Kind != ExprKind::Const || !Loop->Cond->ConstVal)))
    return false;
  // The dispatch, both cleanup sequences, and the two rejection arms
  // are flat. Ignore only non-executable instruction anchors.
  auto Steps = [&](llvm::ArrayRef<HighStmt> Body) {
    llvm::SmallVector<const HighStmt *, 5> Result;
    for (const auto &S : Body) {
      if (!Plain(S))
        return decltype(Result){};
      if (S.Kind == StmtKind::Nop ||
          (S.Kind == StmtKind::Block && S.Body.empty()))
        continue;
      if (Result.size() == 5 || W.stmtHiddenFromC(S) ||
          W.stmtSuppressedAsDead(S))
        return decltype(Result){};
      Result.push_back(&S);
    }
    return Result;
  };
  const auto Body = Steps(Loop->Body);
  if (Body.size() != 5 || !Fork(*Body[3]) || Body[4]->Kind != StmtKind::Break)
    return false;
  const auto &Sample = *Body[0], &Slot = *Body[1], &Copy = *Body[2],
             &Test = *Body[3];
  const auto Miss = Steps(Test.Body), Match = Steps(Test.ElseBody);
  if (Miss.size() != 3 || Match.size() != 3 || Miss[0]->Kind != StmtKind::If ||
      !Miss[0]->ElseBody.empty() || !Fork(*Match[2]))
    return false;
  const auto Further = Steps(Miss[0]->Body);
  if (Further.size() != 1 || Further[0]->Kind != StmtKind::Continue)
    return false;
  auto Local = [&](const HighStmt &S) {
    return S.Kind == StmtKind::Assign && S.Val && S.Val->Type && S.Dst &&
           S.Val->Type->Kind == NdTypeKind::Int && !S.Val->Type->IsEnum &&
           plainScalarCarrier(W, *S.Dst, S.Val->Type->Size);
  };
  if (!Plain(Offset) || W.stmtHiddenFromC(Offset) ||
      W.stmtSuppressedAsDead(Offset) || !Local(Offset) || !Local(Sample) ||
      !Local(Slot) || !Local(Copy) || Slot.Val->Kind != ExprKind::Load ||
      Slot.Val->SourceObservedLoad ||
      Slot.Val->MemoryOrdering != NdMemoryOrdering::None ||
      Slot.Val->MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const auto Width = Sample.Val->Type->Size;
  if (!Width || Width > sizeof(uint64_t) || Copy.Val->Type->Size != Width)
    return false;
  // Each assignment must leave the preceding captures available.
  for (auto *A : {&Slot, &Copy, &Sample, &Offset})
    for (auto *B : {&Slot, &Copy, &Sample, &Offset})
      if (A != B && W.varName(A->Dst->Var) == W.varName(B->Dst->Var))
        return false;
  auto Reads = [&](const ExprPtr &E, const ExprPtr &V) {
    return E && E->Type && E->Type->Size == Width &&
           W.lowBytesSource(*E, Width).structuralEq(*V);
  };
  const auto &Result = *Match[2];
  const auto &Again = *Miss[0];
  auto Limit = [&](const HighStmt &S, const ExprPtr &V) -> const HighExpr * {
    if (!S.Cond || S.Cond->Kind != ExprKind::BinOp ||
        S.Cond->Op != NdOp::INT_NOTEQUAL || !Reads(S.Cond->Operands[0], V) ||
        S.Cond->Operands[1]->Kind != ExprKind::Const)
      return nullptr;
    return S.Cond->Operands[1].get();
  };
  const auto *Sentinel = Limit(Again, Sample.Dst),
             *Final = Limit(Result, Copy.Dst);
  if (!Reads(Copy.Val, Sample.Dst) || !Sentinel || !Final || !Final->Type ||
      Final->Type->Kind != NdTypeKind::Int || !Sentinel->structuralEq(*Final) ||
      Test.Cond->Kind != ExprKind::BinOp ||
      Test.Cond->Op != NdOp::INT_NOTEQUAL ||
      !Reads(Test.Cond->Operands[1], Sample.Dst) ||
      Test.Cond->Operands[0]->Kind != ExprKind::Load ||
      !Test.Cond->Operands[0]->Type ||
      Test.Cond->Operands[0]->Type->Size != Width ||
      highEvaluationActs(*Test.Cond->Operands[0]->Operands[0]))
    return false;
  if (!Sentinel->Type || Sentinel->Type->Size != Width ||
      Sentinel->Type->Kind != NdTypeKind::Int ||
      W.isAddressProvenance(Sentinel->ConstProvenance) ||
      Sentinel->AddressOwnerVA != InvalidVA)
    return false;
  // A negative immediate may be sign-filled above its actual word.
  const auto Bits = llvm::maskTrailingOnes<uint64_t>(8 * Width);
  auto Failed = [&](const std::vector<HighStmt> &Seq) -> const HighStmt * {
    auto Items = Steps(Seq);
    if (Items.size() != 1 || !Local(*Items[0]) ||
        Items[0]->Val->Kind != ExprKind::Const ||
        Items[0]->Val->Type->Size != Width ||
        W.isAddressProvenance(Items[0]->Val->ConstProvenance) ||
        Items[0]->Val->AddressOwnerVA != InvalidVA ||
        ((Items[0]->Val->ConstVal ^ Sentinel->ConstVal) & Bits) ||
        W.varName(Items[0]->Dst->Var) != W.varName(Copy.Dst->Var) ||
        highSourceLocalIdentity(Items[0]->Dst->Var) !=
            highSourceLocalIdentity(Copy.Dst->Var))
      return nullptr;
    return Items[0];
  };
  const auto *First = Failed(Outer.ElseBody), *Second = Failed(Inner.ElseBody);
  if (!First || !Second || !Failed(Result.ElseBody) || Result.Body.empty())
    return false;
  // The two edges perform the same call and clear. Their call locations
  // can differ, but no used return value or distinct action can disappear.
  auto Cleanup = [&](const HighStmt &S) -> const HighExpr * {
    const auto *Call = stmtCallExpr(S);
    if (!Call || Call->Kind != ExprKind::Call || Call->IsIndirectCall ||
        Call->IsTailCall || Call->IntrinsicId != Intrinsic::None ||
        isNoreturnCallExpr(*Call) || Call->SourceCallHint ||
        Call->IndirectResultArgument || !Call->IntrinsicOutputs.empty() ||
        (S.Kind == StmtKind::Assign &&
         !W.Analysis.OmittedCallResults.count(&S) && !W.knownVoidCall(*Call)))
      return nullptr;
    return Call;
  };
  const auto *L = Cleanup(*Miss[1]), *R = Cleanup(*Match[0]);
  auto Clear = [&](const HighStmt &S) {
    return S.Kind == StmtKind::Store && !S.ObservedStore &&
           S.MemoryOrdering == NdMemoryOrdering::None &&
           S.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           S.StoreAddr && S.StoreVal && S.StoreVal->Kind == ExprKind::Const &&
           S.StoreVal->Type && S.StoreVal->Type->Size == Width &&
           S.StoreVal->Type->Kind == NdTypeKind::Int && !S.StoreVal->ConstVal &&
           !W.isAddressProvenance(S.StoreVal->ConstProvenance) &&
           S.StoreVal->AddressOwnerVA == InvalidVA &&
           S.StoreAddr->structuralEq(*Test.Cond->Operands[0]->Operands[0]);
  };
  auto SameCall = [&] {
    if (!L || !R)
      return false;
    if (L->CallSiteAddr == R->CallSiteAddr)
      return L->structuralEq(*R);
    // One site can disprove a vector count while another has no
    // evidence. The distinction is immaterial only for a fixed signature.
    if (!L->CallAddr || L->CallAddr == InvalidVA ||
        L->CallAddr != R->CallAddr || L->CallTarget.empty() ||
        L->CallTarget != R->CallTarget || L->VariadicVectorCount >= 0 ||
        R->VariadicVectorCount >= 0 || L->SourceCalleeType ||
        L->FloatingCallSignature || W.calledDefinition(*L) ||
        W.callIdentifier(*L) != W.callIdentifier(*R))
      return false;
    if (const auto Decl = W.debugCallee(*L)) {
      if (Decl->IsVariadic || !Decl->PlatformConvention ||
          Decl->Params.size() != L->Operands.size())
        return false;
    } else {
      const auto Arity =
          W.knownArity(W.resolvedCallTarget(*L), W.callIdentifier(*L));
      if (!Arity || Arity->FpArgs || Arity->IntArgs < 0 ||
          static_cast<size_t>(Arity->IntArgs) != L->Operands.size())
        return false;
    }
    // Do not change the ABI evidence on either IR node.
    auto Other = *R;
    Other.VariadicVectorCount = L->VariadicVectorCount;
    return L->structuralEq(Other);
  };
  if (!SameCall() || !Clear(*Miss[2]) || !Clear(*Match[1]) ||
      !Miss[2]->StoreVal->structuralEq(*Match[1]->StoreVal))
    return false;
  auto Finish = [&](int Level) {
    writeStackComparison(W, Check, Check.Body.front(), Level);
    W.writeStmt(Ret, Level);
  };
  W.writeMappedStmt(Outer, [&] {
    W.emitIndent(Indent);
    W.OS << "if (" << W.invertCondStr(*Outer.Cond) << " || (";
    writeCapture(W, Offset);
    W.writeMappedStmt(Inner, [&] { W.OS << W.invertCondStr(*Inner.Cond); });
    W.OS << ")) {\n";
  });
  W.writeObserved(*Second, [&] { W.writeStmt(*First, Indent + 1); });
  Finish(Indent + 1);
  W.emitIndent(Indent);
  W.OS << "}\n";
  W.writeStmts(Inner.Body, Indent, Loop - Inner.Body.data());
  W.writeMappedStmt(*Loop, [&] {
    W.emitIndent(Indent);
    W.OS << "while ((";
    for (auto *Capture : {&Sample, &Slot, &Copy})
      writeCapture(W, *Capture);
    W.writeMappedStmt(Test, [&] { W.OS << W.condStr(*Test.Cond); });
    W.OS << ") && ";
    W.writeObserved(*Further[0], [&] {
      W.writeMappedStmt(Again, [&] { W.OS << W.condStr(*Again.Cond); });
    });
    W.writeObserved(*Body.back(), [&] { W.OS << ") {\n"; });
    W.emitIndent(Indent);
    W.OS << "}\n";
  });
  for (unsigned I = 0; I != 2; ++I)
    W.writeObserved(*Miss[I + 1], [&] { W.writeStmt(*Match[I], Indent); });
  W.writeStmt(Result, Indent);
  Finish(Indent);
  return true;
}

static bool plainFlagStore(const HighStmt &S) {
  if (!S.StoreAddr || !S.StoreVal || S.ObservedStore ||
      S.MemoryOrdering != NdMemoryOrdering::None ||
      S.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const auto &Addr = *S.StoreAddr;
  if (Addr.Kind != ExprKind::Var &&
      !(Addr.Kind == ExprKind::BinOp && Addr.Op == NdOp::INT_ADD &&
        Addr.Operands.size() == 2 && Addr.Operands[0] && Addr.Operands[1] &&
        Addr.Operands[0]->Kind == ExprKind::Var &&
        Addr.Operands[1]->Kind == ExprKind::Const))
    return false;
  return true;
}

static bool complementaryFlagUpdates(const HighExpr *First,
                                     const HighExpr *Second, unsigned Bytes) {
  auto Arm = [&](const HighExpr *E) -> const HighExpr * {
    auto Word = [&](const HighExpr *V) {
      return V && V->Type && V->Type->Kind == NdTypeKind::Int &&
             V->Type->Size == Bytes;
    };
    if (Word(E) && E->Kind == ExprKind::Cast && E->Operands.size() == 1)
      E = E->Operands[0].get();
    if (!Word(E) || E->Kind != ExprKind::BinOp || E->Operands.size() != 2 ||
        !Word(E->Operands[0].get()) || E->Operands[0]->Kind != ExprKind::Var ||
        !Word(E->Operands[1].get()))
      return nullptr;
    return E;
  };
  const auto *Set = Arm(First);
  const auto *Clear = Arm(Second);
  if (Set && Set->Op == NdOp::INT_AND)
    std::swap(Set, Clear);
  if (!Set || !Clear || Set->Op != NdOp::INT_OR || Clear->Op != NdOp::INT_AND ||
      !Set->Operands[0]->structuralEq(*Clear->Operands[0]) ||
      Set->Operands[1]->Kind != ExprKind::Const)
    return false;
  const auto Bit = Set->Operands[1]->ConstVal;
  const auto Bits = llvm::maskTrailingOnes<uint64_t>(8 * Bytes);
  if (!llvm::isPowerOf2_64(Bit) || !(Bit & Bits))
    return false;
  const auto &Mask = *Clear->Operands[1];
  if (Mask.Kind == ExprKind::Const)
    return (Bits & ~Mask.ConstVal) == Bit;
  return Mask.Kind == ExprKind::UnaryOp &&
         (Mask.Op == NdOp::INT_NOT || Mask.Op == NdOp::INT_NEGATE) &&
         Mask.Operands.size() == 1 && Mask.Operands[0] &&
         Mask.Operands[0]->Kind == ExprKind::Const &&
         Mask.Operands[0]->ConstVal == Bit;
}

// A predicated set/clear feeding one store is also a choice with an
// empty join. Require complementary masks on the same integer. Do not
// move an observable access or an address computation across the test.
static bool isFlagUpdateChoice(const HighStmt &S) {
  if (!plainFlagStore(S))
    return false;
  const auto &Choice = *S.StoreVal;
  if (Choice.Kind != ExprKind::BinOp || Choice.Op != NdOp::SELECT ||
      Choice.Operands.size() != 3 || !Choice.Operands[0] || !Choice.Type ||
      Choice.Type->Kind != NdTypeKind::Int || !Choice.Type->Size ||
      Choice.Type->Size > sizeof(uint64_t) || highEvaluationActs(Choice))
    return false;
  return complementaryFlagUpdates(Choice.Operands[1].get(),
                                  Choice.Operands[2].get(), Choice.Type->Size);
}

// With complementary flag stores and a common status value, keep the
// two effects in their arms and map both exits to the single return.
static bool writeJoinedFlags(HighCWriter &W, llvm::ArrayRef<HighStmt> Rest,
                             int Indent) {
  if (Rest.size() < 2 || Rest.size() > 4 || Rest.front().Kind != StmtKind::If ||
      Rest.back().Kind != StmtKind::Return || W.InferredVoid ||
      W.FinallyReturns || !W.IndirectReturnName.empty())
    return false;
  // A final success arm can contain the whole update. Show its
  // constant error exit as a guard rather than nesting the choice.
  const HighStmt *Guard = nullptr, *Failure = nullptr, *ErrorAnchor = nullptr;
  auto Anchor = [](const HighStmt &S) {
    return (S.Kind == StmtKind::Nop ||
            (S.Kind == StmtKind::Block && S.Body.empty())) &&
           !S.KeepsName && !S.LeavesTry && !S.AbnormalExit;
  };
  if ((Rest.size() == 2 || (Rest.size() == 3 && Anchor(Rest[1]))) &&
      Rest.front().Cond && Rest.front().Body.size() >= 3 &&
      Rest.back().RetVal && Rest.back().RetVal->Kind == ExprKind::Const) {
    Guard = &Rest.front();
    Failure = &Rest.back();
    if (Rest.size() == 3)
      ErrorAnchor = &Rest[1];
    Rest = Guard->Body;
    while (!Rest.empty() && Rest.front().Kind == StmtKind::Assign)
      Rest = Rest.drop_front();
  }
  if ((Rest.size() != 3 && Rest.size() != 4) || Rest[0].Kind != StmtKind::If ||
      !Rest[0].Cond || Rest[0].Body.size() != 2 ||
      (Rest.size() == 4 && !Anchor(Rest[1])) || W.GoLowered || W.FinallyTest ||
      W.InCxxCleanupBody || W.InEHClauseBody || !W.GotoTargets.empty() ||
      !W.GotoTargetUses.empty() || !W.SEHLandings.empty() ||
      !W.SEHLandingsBehind.empty() || !W.LeaveTargets.empty() ||
      !W.ItaniumInvokes.empty() || !W.MsvcInvokes.empty() ||
      !W.DeferredUnknownFlags.empty())
    return false;
  const auto &Test = Rest.front(), &ThenStore = Test.Body.front(),
             &ThenExit = Test.Body.back();
  const auto &ElseStore = Rest[Rest.size() - 2], &ElseExit = Rest.back();
  if (ThenStore.Kind != StmtKind::Store || ElseStore.Kind != StmtKind::Store ||
      ThenExit.Kind != StmtKind::Return || ElseExit.Kind != StmtKind::Return ||
      !ThenExit.RetVal || !ElseExit.RetVal || !ThenExit.RetVal->Type ||
      !ThenExit.CxxContinuationReturnTargets.empty() ||
      !ElseExit.CxxContinuationReturnTargets.empty() ||
      !ThenExit.RetVal->structuralEq(*ElseExit.RetVal) ||
      !plainScalarCarrier(W, *ThenExit.RetVal, ThenExit.RetVal->Type->Size) ||
      !plainFlagStore(ThenStore) || !plainFlagStore(ElseStore) ||
      !ThenStore.StoreAddr->structuralEq(*ElseStore.StoreAddr) ||
      !ThenStore.StoreVal->Type || !ThenStore.StoreVal->Type->Size ||
      ThenStore.StoreVal->Type->Size > sizeof(uint64_t) ||
      !complementaryFlagUpdates(ThenStore.StoreVal.get(),
                                ElseStore.StoreVal.get(),
                                ThenStore.StoreVal->Type->Size) ||
      W.formatReturnExpr(*ThenExit.RetVal) !=
          W.formatReturnExpr(*ElseExit.RetVal))
    return false;
  auto Ordinary = [&](const HighStmt &S) {
    return !S.KeepsName && !S.IsPhiCopy && !S.LeavesTry && !S.AbnormalExit &&
           !W.BitFieldStatements.count(&S) && !W.stmtHiddenFromC(S) &&
           !W.stmtSuppressedAsDead(S);
  };
  if (!Ordinary(Test) || !Ordinary(ThenStore) || !Ordinary(ThenExit) ||
      !Ordinary(ElseStore) || !Ordinary(ElseExit))
    return false;
  if (Guard) {
    if (!Failure->CxxContinuationReturnTargets.empty() || !Ordinary(*Guard) ||
        !Ordinary(*Failure))
      return false;
    W.writeMappedStmt(*Guard, [&] {
      W.emitIndent(Indent);
      W.OS << "if (" << W.invertCondStr(*Guard->Cond) << ") {\n";
      auto WriteFailure = [&] { W.writeStmt(*Failure, Indent + 1); };
      if (ErrorAnchor)
        W.writeObserved(*ErrorAnchor, WriteFailure);
      else
        WriteFailure();
      W.emitIndent(Indent);
      W.OS << "}\n";
    });
    if (Guard->Body.size() > Rest.size())
      W.writeStmts(Guard->Body, Indent, Guard->Body.size() - Rest.size());
  }
  W.writeMappedStmt(Test, [&] {
    W.emitIndent(Indent);
    W.OS << "if (";
    // Spell out the test of the old word alongside the request;
    // it is a nonzero check, not a test of the bit being changed.
    const auto &C = *Test.Cond;
    if (C.Kind == ExprKind::BinOp && C.Op == NdOp::BOOL_AND &&
        C.Operands[1]->Kind == ExprKind::BinOp &&
        C.Operands[1]->Op == NdOp::INT_NOTEQUAL &&
        C.Operands[1]->Operands[1]->Kind == ExprKind::Const &&
        !C.Operands[1]->Operands[1]->ConstVal &&
        ThenStore.StoreVal->Kind == ExprKind::BinOp &&
        C.Operands[1]->Operands[0]->structuralEq(
            *ThenStore.StoreVal->Operands[0]))
      W.OS << logicalConditionOperand(W.condStr(*C.Operands[0]), /*IsAnd=*/true)
           << " && "
           << logicalConditionOperand(W.exprStr(*C.Operands[1]),
                                      /*IsAnd=*/true);
    else
      W.OS << W.condStr(C);
    W.OS << ") {\n";
    W.writeStmt(ThenStore, Indent + 1);
    W.emitIndent(Indent);
    auto WriteElse = [&] { W.OS << "} else {\n"; };
    if (Rest.size() == 4)
      W.writeObserved(Rest[1], WriteElse);
    else
      WriteElse();
    W.writeStmt(ElseStore, Indent + 1);
    W.emitIndent(Indent);
    W.OS << "}\n";
  });
  W.writeObserved(ElseExit, [&] { W.writeStmt(ThenExit, Indent); });
  return true;
}

const HighStmt *
HighCWriter::finalJoinControl(llvm::ArrayRef<HighStmt> Body) const {
  if (Body.empty() || Body.back().Kind != StmtKind::Return ||
      !Body.back().CxxContinuationReturnTargets.empty())
    return nullptr;
  // A register scrub already represented by the function attribute
  // need not separate the result from the choice that computes it.
  auto Prefix = Body.drop_back();
  while (!Prefix.empty() && stmtSuppressedAsDead(Prefix.back())) {
    const auto &Call = Prefix.back().Val;
    if (!Call || Call->Kind != ExprKind::Call ||
        (Call->IntrinsicId != Intrinsic::X87ReadControl &&
         Call->IntrinsicId != Intrinsic::X87LoadConstant))
      break;
    Prefix = Prefix.drop_back();
  }
  const auto *S = beforeAnchors(Prefix);
  if (S && S->Kind == StmtKind::Store && !Body.back().RetVal &&
      isFlagUpdateChoice(*S))
    return S;
  if (!S || (S->Kind != StmtKind::If && S->Kind != StmtKind::IfElse &&
             S->Kind != StmtKind::While && S->Kind != StmtKind::DoWhile &&
             S->Kind != StmtKind::Switch))
    return nullptr;
  return S;
}

// Reusing the result slot is safe only when no later expression can
// observe the previous value through an implicit or explicit read.
static bool independentOfResult(HighCWriter &W, llvm::StringRef Result,
                                llvm::SmallVector<const HighExpr *, 8> Work) {
  while (!Work.empty()) {
    const auto *E = Work.pop_back_val();
    if (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi) {
      const auto Name = W.varName(E->Var);
      if (Name == Result || W.CopyForward.count(Name) ||
          W.ValueForward.count(Name) || W.FieldForward.count(Name))
        return false;
    }
    E->forEachChildExpr([&](const ExprPtr &P) { Work.push_back(P.get()); });
  }
  return true;
}

// Negating a zero-extended membership bit yields either zero or an
// all-ones mask in the width of the negation, not the return width.
struct MembershipMask {
  const HighStmt *Set;
  const HighExpr *Left;
  const HighExpr *Right;
  unsigned Bytes;
};

static std::optional<MembershipMask> membershipMask(HighCWriter &W,
                                                    const HighStmt &Set) {
  const auto &Expr = *Set.Val;
  const auto *Neg = &Expr;
  if (Neg->Kind == ExprKind::UnaryOp && Neg->Op == NdOp::INT_ZEXT &&
      Neg->Operands.size() == 1)
    Neg = Neg->Operands[0].get();
  if (Neg->Kind != ExprKind::UnaryOp || Neg->Op != NdOp::INT_NEG2 ||
      Neg->Operands.size() != 1 || !Neg->Type ||
      Neg->Type->Kind != NdTypeKind::Int ||
      (Neg->Type->Size != 1 && Neg->Type->Size != 2 && Neg->Type->Size != 4 &&
       Neg->Type->Size != 8) ||
      Neg->Type->Size > Expr.Type->Size)
    return std::nullopt;
  const auto &Extend = *Neg->Operands[0];
  if (Extend.Kind != ExprKind::UnaryOp || Extend.Op != NdOp::INT_ZEXT ||
      Extend.Operands.size() != 1 || !Extend.Type ||
      Extend.Type->Kind != NdTypeKind::Int ||
      Extend.Type->Size != Neg->Type->Size || !Extend.Operands[0]->Type ||
      Extend.Operands[0]->Type->Size != 1)
    return std::nullopt;
  const auto &Any = W.lowBytesSource(*Extend.Operands[0], 1);
  if (Any.Kind != ExprKind::BinOp || Any.Op != NdOp::INT_OR ||
      Any.Operands.size() != 2)
    return std::nullopt;
  // A byte write can retain the upper bits of a different register.
  // Discard them only when the merge retains no low bit and reading
  // the old word has no action of its own.
  auto Equal = [&](const ExprPtr &Operand) -> const HighExpr * {
    const auto *E = &W.lowBytesSource(*Operand, 1);
    if (E->Kind == ExprKind::BinOp && E->Op == NdOp::INT_OR &&
        E->Operands.size() == 2) {
      const auto &Keep = *E->Operands[0];
      if (Keep.Kind != ExprKind::BinOp || Keep.Op != NdOp::INT_AND ||
          Keep.Operands.size() != 2 ||
          Keep.Operands[1]->Kind != ExprKind::Const ||
          (Keep.Operands[1]->ConstVal & 255) || !Keep.Operands[0]->Type ||
          !plainScalarCarrier(W, *Keep.Operands[0],
                              Keep.Operands[0]->Type->Size))
        return nullptr;
      E = &W.lowBytesSource(*E->Operands[1], 1);
    }
    if (E->Kind != ExprKind::BinOp || E->Op != NdOp::INT_EQUAL ||
        E->Operands.size() != 2 || E->Operands[1]->Kind != ExprKind::Const)
      return nullptr;
    const auto &Word = *E->Operands[0];
    if (!Word.Type || !Word.Type->Size)
      return nullptr;
    const auto &Carrier = W.lowBytesSource(Word, Word.Type->Size);
    if (!Carrier.Type || !plainScalarCarrier(W, Carrier, Carrier.Type->Size))
      return nullptr;
    return E;
  };
  const auto *A = Equal(Any.Operands[0]);
  const auto *B = Equal(Any.Operands[1]);
  if (!A || !B || !A->Operands[0]->structuralEq(*B->Operands[0]))
    return std::nullopt;
  return MembershipMask{&Set, A, B, Neg->Type->Size};
}

// A nonzero value wins directly; otherwise compute its replacement. The
// initial copy can precede the test only for an unaliased result, and only
// when none of the fallback computations can observe the old result.
static bool initialResultCopy(HighCWriter &W, const HighStmt &S,
                              const HighExpr &Read) {
  const auto &Test = *S.Cond;
  if (Test.Kind != ExprKind::BinOp || Test.Op != NdOp::INT_NOTEQUAL ||
      !isZeroConstant(*Test.Operands[1]) || S.Body.size() != 1 ||
      S.Body.front().Kind != StmtKind::Assign)
    return false;
  const auto *Value = S.Body.front().Val.get();
  if (Value->Kind == ExprKind::UnaryOp && Value->Op == NdOp::INT_ZEXT)
    Value = Value->Operands[0].get();
  if (!Value->structuralEq(*Test.Operands[0]))
    return false;
  if (Value->Kind == ExprKind::BinOp && Value->Op == NdOp::SUBBYTES &&
      isZeroConstant(*Value->Operands[1]))
    Value = Value->Operands[0].get();
  if (Value->Kind != ExprKind::Var || !Value->Type ||
      !plainScalarCarrier(W, *Value, Value->Type->Size) ||
      W.varName(Value->Var) == W.varName(Read.Var))
    return false;

  const auto Result = W.varName(Read.Var);
  llvm::SmallVector<const HighExpr *, 8> Work;
  for (const auto &Action : S.ElseBody) {
    if (Action.Kind != StmtKind::Assign || !Action.Val || !Action.Dst ||
        Action.Dst->Kind != ExprKind::Var || W.stmtHiddenFromC(Action) ||
        W.stmtSuppressedAsDead(Action) || W.BitFieldStatements.count(&Action))
      return false;
    Work.push_back(Action.Val.get());
  }
  return independentOfResult(W, Result, std::move(Work));
}

// A producer can fail either by status or by returning an empty slot.
// The latter failure supplies its own code. Share the reporting call
// only if the status is private: it must retain its value across the
// slot read and the call, even when the slot itself is addressable.
static bool writeSharedFailure(HighCWriter &W, const HighStmt &Choice,
                               const HighStmt &Guard, const HighStmt &Ret,
                               int Indent) {
  if (W.Opts.TheArch != Arch::X64 || W.Opts.Format != BinaryFormat::ELF ||
      W.GoLowered || W.FinallyTest || W.InEHClauseBody || W.InCxxCleanupBody ||
      !W.GotoTargets.empty() || !W.GotoTargetUses.empty() ||
      !W.SEHLandings.empty() || !W.ItaniumInvokes.empty() ||
      !W.MsvcInvokes.empty() || Choice.Kind != StmtKind::IfElse ||
      Choice.Body.size() != 2 || !Choice.Cond ||
      Choice.Cond->Operands.size() != 2 ||
      Choice.Cond->Kind != ExprKind::BinOp ||
      Choice.Cond->Op != NdOp::INT_SLESSEQUAL ||
      !isZeroConstant(*Choice.Cond->Operands[0]))
    return false;
  const auto &Status = *Choice.Cond->Operands[1];
  const auto &Capture = Choice.Body.front();
  const auto &Test = Choice.Body.back();
  const auto *Value = Ret.RetVal.get();
  if (Value->Kind == ExprKind::UnaryOp && Value->Operands.size() == 1 &&
      (Value->Op == NdOp::INT_ZEXT || Value->Op == NdOp::INT_SEXT))
    Value = Value->Operands[0].get();
  auto Visible = [&](const HighStmt &S) {
    return !W.isLabelAddress(S.Addr) &&
           S.CxxContinuationReturnTargets.empty() && !S.AbnormalExit &&
           !S.LeavesTry && !S.KeepsName && !W.stmtHiddenFromC(S) &&
           !W.stmtSuppressedAsDead(S) && !W.BitFieldStatements.count(&S);
  };
  if (!Visible(Choice) || !Visible(Guard) || !Visible(Ret) || !Status.Type ||
      !plainScalarCarrier(W, Status, Status.Type->Size) ||
      !Status.structuralEq(*Value) || Capture.Kind != StmtKind::Assign ||
      !Visible(Capture) || !Capture.Val ||
      Capture.Val->Kind != ExprKind::Load || !Capture.Val->Type ||
      Capture.Val->SourceObservedLoad ||
      Capture.Val->MemoryOrdering != NdMemoryOrdering::None ||
      Capture.Val->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      !Capture.Dst || Capture.IsPhiCopy ||
      !plainScalarCarrier(W, *Capture.Dst, Capture.Val->Type->Size) ||
      W.varName(Capture.Dst->Var) == W.varName(Status.Var) ||
      Test.Kind != StmtKind::IfElse || !Visible(Test) || !Test.Cond ||
      Test.Cond->Kind != ExprKind::BinOp ||
      Test.Cond->Op != NdOp::INT_NOTEQUAL || Test.Cond->Operands.size() != 2 ||
      !Capture.Dst->structuralEq(*Test.Cond->Operands[0]) ||
      !isZeroConstant(*Test.Cond->Operands[1]) || Test.Body.empty() ||
      Test.ElseBody.size() < 2 || Choice.ElseBody.empty())
    return false;
  // Empty source labels can appear before or after a copy.
  auto Until = [](const std::vector<HighStmt> &Body, const HighStmt *Last) {
    return Last ? beforeAnchors(
                      llvm::ArrayRef(Body).take_front(Last - Body.data()))
                : nullptr;
  };
  const auto *First = beforeAnchors(Choice.ElseBody);
  const auto *Set = beforeAnchors(Test.ElseBody);
  const auto *Other = Until(Test.ElseBody, Set);
  if (!First || !Other || Until(Choice.ElseBody, First) ||
      Until(Test.ElseBody, Other) || !Visible(*Set) ||
      Set->Kind != StmtKind::Assign || !Set->Dst || !Set->Val ||
      Set->Val->Kind != ExprKind::Const ||
      !plainScalarCarrier(W, *Set->Dst, Status.Type->Size) ||
      W.varName(Set->Dst->Var) != W.varName(Status.Var) ||
      highSourceLocalIdentity(Set->Dst->Var) !=
          highSourceLocalIdentity(Status.Var))
    return false;
  auto Report = [&](const HighStmt &S) -> const HighExpr * {
    const auto *Call = stmtCallExpr(S);
    if (!Call || Call->Kind != ExprKind::Call || !Visible(S) ||
        Call->IntrinsicId != Intrinsic::None || Call->IsIndirectCall ||
        Call->SourceCallHint || W.statedCallSite(*Call) ||
        isNoreturnCallExpr(*Call) ||
        (S.Kind == StmtKind::Assign &&
         !W.Analysis.OmittedCallResults.count(&S)))
      return nullptr;
    return Call;
  };
  const auto *A = Report(*First);
  const auto *B = Report(*Other);
  if (!A || !B || !A->structuralEq(*B) ||
      W.readsThroughForwards(*A, W.varName(Status.Var)) ||
      W.readsThroughForwards(*B, W.varName(Status.Var)))
    return false;

  // Both reporting sites are laid out after the guarded return.
  // Retain the fall-through path when folding them into a single call.
  if (!Choice.Addr || Choice.Addr >= Capture.Addr || Capture.Addr > Test.Addr ||
      Test.Addr >= Guard.Addr || Guard.Addr >= Ret.Addr ||
      Ret.Addr >= Other->Addr || Ret.Addr >= First->Addr ||
      First->Addr == Other->Addr)
    return false;
  for (const auto &S : Test.Body)
    if ((S.Kind != StmtKind::Assign && S.Kind != StmtKind::Call &&
         S.Kind != StmtKind::ExprStmt) ||
        S.Addr <= Test.Addr || S.Addr >= Guard.Addr || S.LeavesTry ||
        S.AbnormalExit || W.isLabelAddress(S.Addr))
      return false;
  auto Exit = [&](int Level) {
    writeStackComparison(W, Guard, Guard.Body.front(), Level);
    W.writeStmt(Ret, Level);
  };
  auto &OS = W.OS;
  const auto OK = W.condStr(*Choice.Cond);
  // Evaluate the capture only after a successful status. Report before
  // replacing a nonnegative status, just as on the original empty path.
  // The two exits each check the stack exactly once.
  W.writeMappedStmt(Choice, [&] {
    W.emitIndent(Indent);
    OS << "if (__builtin_expect(" << logicalConditionOperand(OK, true)
       << " && (";
    writeCapture(W, Capture);
    W.writeMappedStmt(Test, [&] { OS << W.condStr(*Test.Cond); });
    OS << "), 1)) {\n";
    W.writeBracedBody(Test.Body, Indent + 1);
    Exit(Indent + 1);
    W.emitIndent(Indent);
    OS << "}\n";
    W.writeObserved(*Other, [&] { W.writeStmt(*First, Indent); });
    W.emitIndent(Indent);
    OS << "if (" << OK << ") {\n";
    W.writeStmt(*Set, Indent + 1);
    W.emitIndent(Indent);
    OS << "}\n";
    Exit(Indent);
  });
  return true;
}

// When one arm contains the next decision after more work, the other
// arm is a complete exit. Leave plain else-if chains alone.
namespace {
struct ExitStep {
  const HighStmt *Test;
  bool ContinueTrue;
};

bool voidLadder(const HighStmt &Choice,
                llvm::SmallVectorImpl<ExitStep> &Steps) {
  bool WorkBeforeTest = false;
  const auto *S = &Choice;
  while (S->Kind == StmtKind::IfElse && S->Cond && !S->Body.empty() &&
         !S->ElseBody.empty()) {
    const auto A = S->Body.back().Kind;
    const auto B = S->ElseBody.back().Kind;
    if ((A == StmtKind::IfElse) != (B == StmtKind::IfElse)) {
      const bool Left = A == StmtKind::IfElse;
      Steps.push_back({S, Left});
      const auto &Work = Left ? S->Body : S->ElseBody;
      WorkBeforeTest |= Work.size() > 1;
      S = &Work.back();
      continue;
    }
    if (WorkBeforeTest && ((A == StmtKind::If) != (B == StmtKind::If))) {
      Steps.push_back({S, A == StmtKind::If});
      return true;
    }
    break;
  }
  return false;
}

std::optional<uint64_t> exitThreadWord(const HighCWriter &W,
                                       const HighStmt &Check) {
  if (Check.Kind != StmtKind::If || !Check.Cond ||
      Check.Cond->Kind != ExprKind::BinOp ||
      Check.Cond->Op != NdOp::INT_NOTEQUAL || Check.Cond->Operands.size() != 2)
    return std::nullopt;
  const auto &Slot = Check.Cond->Operands[0], &Thread = Check.Cond->Operands[1];
  const auto IsWord = [](const ExprPtr &E, NdMemoryAddressSpace AS) {
    return E && E->Kind == ExprKind::Load && E->Type &&
           E->Type->Kind == NdTypeKind::Int &&
           E->Type->Size == sizeof(int64_t) &&
           E->MemoryOrdering == NdMemoryOrdering::None &&
           E->MemoryAddressSpace == AS && E->Operands.size() == 1 &&
           E->Operands[0];
  };
  if (!IsWord(Slot, NdMemoryAddressSpace::Default) ||
      !IsWord(Thread, NdMemoryAddressSpace::X86FS))
    return std::nullopt;
  const auto Offset = W.constAddress(*Thread->Operands.front());
  if (!Offset ||
      !isThreadStackGuardWord(W.Opts.TheArch, Thread->MemoryAddressSpace,
                              *Offset, Thread->Type->Size))
    return std::nullopt;
  return Offset;
}
} // namespace

void HighCWriter::writeStackExitHelper(llvm::ArrayRef<HighFunc> Funcs) {
  StackExitHelper.clear();
  if (StackCheckHelper.empty() || Opts.TheArch != Arch::X64 ||
      !SegmentedMemoryTypes.count({"int64_t", NdMemoryAddressSpace::X86FS}))
    return;
  for (const auto &F : Funcs) {
    const auto &Body = F.Body;
    if (Body.size() < 3 || Body.back().Kind != StmtKind::Return ||
        Body.back().RetVal)
      continue;
    const auto Offset = exitThreadWord(*this, Body[Body.size() - 2]);
    llvm::SmallVector<ExitStep, 4> Steps;
    if (!Offset || !voidLadder(Body[Body.size() - 3], Steps))
      continue;
    // All such checks compare against the same ABI-defined thread word.
    // Use the storage address, not a snapshot: a call in either arm can
    // change the frame. A member need not have signed or aligned storage.
    StackExitHelper =
        GlobalIdentifierAllocator.allocate("neverd_verify_saved_guard");
    llvm::SaveAndRestore UseNative(InlineGuardWord, canInlineGuardWord());
    OS << "static inline void " << StackExitHelper << "(const void **slot) {\n"
       << "    int64_t saved;\n"
       << "    __builtin_memcpy(&saved, *slot, sizeof saved);\n"
       << "    " << StackCheckHelper << "(saved == "
       << memoryLoadExpr(NdType::makeInt(sizeof(int64_t), true),
                         "0x" + llvm::utohexstr(*Offset),
                         NdMemoryOrdering::None, NdMemoryAddressSpace::X86FS,
                         {}, nullptr, Offset)
       << ");\n"
       << "}\n\n";
    return;
  }
}

// Keep the single shared check on scope exit, after the chosen arm and
// before returning. No non-local transfers, alternative checks or loops.
static bool writeProtectedVoidExits(HighCWriter &W, const HighStmt &Choice,
                                    const HighStmt &Check, const HighStmt &Ret,
                                    int Indent) {
  if (W.StackExitHelper.empty() || !W.InferredVoid || Ret.RetVal ||
      !W.FrameStorageActive || !W.DeferredUnknownFlags.empty() ||
      !W.SEHLandingsBehind.empty() || !W.LeaveTargets.empty() ||
      W.stmtHiddenFromC(Ret) || W.stmtHiddenFromC(Check) ||
      !exitThreadWord(W, Check) || !directThreadWord(W, Check))
    return false;
  llvm::SmallVector<ExitStep, 4> Steps;
  if (!voidLadder(Choice, Steps))
    return false;
  for (const auto &Step : Steps) {
    const auto &Test = *Step.Test;
    if (W.stmtHiddenFromC(Test) || W.stmtSuppressedAsDead(Test) ||
        W.isLabelAddress(Test.Addr) || Test.LeavesTry || Test.AbnormalExit)
      return false;
  }
  const auto &Slot = Check.Cond->Operands[0];
  const auto Field = W.frameRecordMember(*Slot->Operands.front(), Slot->Type);
  if (!Field)
    return false;
  W.writeMappedStmt(Check, [&] {
    // Keep a visible prototype with the attribute even in a detached
    // function definition. An implicit declaration cannot name a cleanup.
    W.emitIndent(Indent);
    W.OS << "extern void " << W.StackExitHelper << "(const void **);\n";
    W.emitIndent(Indent);
    W.OS << "const void *" << W.MemoryIdentifiers.allocate("saved_guard")
         << " __attribute__((cleanup(";
    W.writeMappedStmt(Check.Body.front(), [&] { W.OS << W.StackExitHelper; });
    W.OS << "))) = &" << *Field << ";\n";
  });
  for (const auto &Step : Steps) {
    const auto &Test = *Step.Test;
    const auto &Work = Step.ContinueTrue ? Test.Body : Test.ElseBody;
    const auto &Stop = Step.ContinueTrue ? Test.ElseBody : Test.Body;
    W.writeMappedStmt(Test, [&] {
      W.emitIndent(Indent);
      W.OS << "if ("
           << (Step.ContinueTrue ? W.invertCondStr(*Test.Cond)
                                 : W.condStr(*Test.Cond))
           << ") {\n";
      W.writeStmts(Stop, Indent + 1);
      W.writeStmt(Ret, Indent + 1);
      W.emitIndent(Indent);
      W.OS << "}\n";
    });
    // Except on the last step, the following test owns Work.back().
    W.writeStmts(Work, Indent,
                 &Step == &Steps.back() ? Work.size() : Work.size() - 1);
  }
  return true;
}

bool HighCWriter::tryWriteFinalChoice(const HighStmt &Choice,
                                      const HighStmt &Ret, int Indent,
                                      const HighStmt *Check) {
  if (InferredVoid || !FuncReturnType ||
      FuncReturnType->Kind != NdTypeKind::Int || !Ret.RetVal ||
      stmtHiddenFromC(Ret))
    return false;

  // A protected result must be fully evaluated before the guard reload,
  // then returned without moving the access across the check.
  if (Check && (StackCheckHelper.empty() || !DeferredUnknownFlags.empty() ||
                !SEHLandingsBehind.empty() || !LeaveTargets.empty() ||
                !Check->Cond || Check->Cond->Kind != ExprKind::BinOp ||
                Check->Cond->Op != NdOp::INT_NOTEQUAL ||
                Check->Cond->Operands.size() != 2 || Check->Body.size() != 1 ||
                !Check->ElseBody.empty() || stmtHiddenFromC(*Check) ||
                !isStackFailure(*this, *Check, Check->Body.front())))
    return false;
  if (Check && writeSharedFailure(*this, Choice, *Check, Ret, Indent))
    return true;
  if (Ret.RetVal->Kind != ExprKind::Var)
    return false;

  // A real object, a partial value or an intervening conversion must
  // retain its assignment. A full integer local is just a result carrier.
  const auto &Read = *Ret.RetVal;
  if (!plainScalarCarrier(*this, Read, FuncReturnType->Size))
    return false;
  const auto Word = [&](const TypeRef &T) {
    return T && T->Kind == NdTypeKind::Int && !T->IsEnum &&
           T->Size == FuncReturnType->Size;
  };

  const HighStmt *Fallback = nullptr;
  std::optional<MembershipMask> Mask;
  // Check the entire tree before printing. An arm that inherits the
  // result from an earlier definition still needs the join.
  auto Defines = [&](auto &Self, const HighStmt *Last) -> bool {
    if (!Last || stmtHiddenFromC(*Last) || Last->AbnormalExit ||
        Last->LeavesTry || BitFieldStatements.count(Last))
      return false;
    if (Last->Kind == StmtKind::IfElse) {
      if (!Last->Cond || !Self(Self, beforeAnchors(Last->Body)) ||
          !Self(Self, beforeAnchors(Last->ElseBody)))
        return false;
      if (Check && !Fallback && initialResultCopy(*this, *Last, Read))
        Fallback = Last;
      return true;
    }
    const auto &Set = *Last;
    if (Check && (stmtSuppressedAsDead(Set) || !Set.Dst ||
                  !plainScalarCarrier(*this, *Set.Dst, Read.Type->Size) ||
                  varName(Set.Dst->Var) != varName(Read.Var)))
      return false;
    if (Set.Kind != StmtKind::Assign || Set.KeepsName || !Set.Dst ||
        Set.Dst->Kind != ExprKind::Var || !Word(Set.Dst->Type) ||
        highSourceLocalIdentity(Set.Dst->Var) !=
            highSourceLocalIdentity(Read.Var) ||
        !Set.Val || !Word(Set.Val->Type) || Set.Val->Kind == ExprKind::Undef)
      return false;
    if (const auto *Call = returnedCall(*Set.Val);
        Call && (knownVoidCall(*Call) || isNoreturnCallExpr(*Call) ||
                 Call->IntrinsicId != Intrinsic::None))
      return false;
    if (Check && !Mask) {
      auto M = membershipMask(*this, Set);
      if (M &&
          independentOfResult(*this, varName(Read.Var), {Check->Cond.get()}))
        Mask = M;
    }
    return true;
  };
  // A retry loop with a single synthetic break can have the same
  // terminal choice: on every path either retry, or compute the word
  // and proceed directly to the function's last return.
  const bool Loop = Choice.Kind == StmtKind::While;
  const HighStmt *Root = &Choice;
  if (Loop) {
    if ((Choice.Cond && (Choice.Cond->Kind != ExprKind::Const ||
                         Choice.Cond->ConstVal != 1)) ||
        Choice.Body.size() < 2 || !DeferredUnknownFlags.empty() ||
        !SEHLandingsBehind.empty() || !SEHLandingsAtTest.empty() ||
        !LeaveTargets.empty())
      return false;
    const auto &Exit = Choice.Body.back();
    if (Exit.Kind != StmtKind::Break || Exit.sourceAddress())
      return false;
    Root = beforeAnchors(llvm::ArrayRef(Choice.Body).drop_back());
    if (!Root || Root->Kind != StmtKind::IfElse)
      return false;
    bool OtherExit = false, Retry = false;
    walkStmts(Choice.Body, [&](const HighStmt &S) {
      OtherExit |= (S.Kind == StmtKind::Break && &S != &Exit) || S.LeavesTry ||
                   S.AbnormalExit;
      Retry |= S.Kind == StmtKind::Continue;
    });
    if (OtherExit || !Retry)
      return false;
  }
  if (!Defines(Defines, Root) || (Check && !Fallback && !Mask))
    return false;

  // A pair of tests whose only outputs are {1,0} and {0} is a
  // short-circuit conjunction. Calls already forwarded into the tests
  // stay at their evaluation sites; any visible prefix keeps the branch.
  auto Solo = [&](const std::vector<HighStmt> &Body) -> const HighStmt * {
    const auto *Last = beforeAnchors(Body);
    for (const auto &S : Body) {
      if (&S == Last)
        continue;
      if (S.Kind == StmtKind::Nop ||
          (S.Kind == StmtKind::Block && S.Body.empty()))
        continue;
      if (S.Kind != StmtKind::Assign || !stmtHiddenFromC(S) ||
          BitFieldStatements.count(&S))
        return nullptr;
    }
    return Last;
  };
  auto Truth = [&](const HighStmt &S, int Level) {
    const auto *Next = Solo(S.Body);
    if (!Next || Next->Kind != StmtKind::IfElse)
      return false;
    auto Literal = [](const HighStmt *Set, unsigned Value) {
      return Set && Set->Kind == StmtKind::Assign &&
             Set->Val->Kind == ExprKind::Const && Set->Val->ConstVal == Value;
    };
    const auto *FirstZero = Solo(S.ElseBody);
    const auto *SecondZero = Solo(Next->ElseBody);
    const auto *One = Solo(Next->Body);
    if (!Literal(FirstZero, 0) || !Literal(SecondZero, 0) || !Literal(One, 1))
      return false;
    auto Operand = [&](const HighStmt &Test, const HighStmt &Zero) {
      writeMappedStmt(Test, [&] {
        writeObserved(Zero, [&] {
          OS << logicalConditionOperand(condStr(*Test.Cond), /*IsAnd=*/true);
        });
      });
    };
    writeMappedStmt(Ret, [&] {
      emitIndent(Level);
      OS << "return ";
      writeObserved(*One, [&] {
        Operand(S, *FirstZero);
        OS << " && ";
        Operand(*Next, *SecondZero);
      });
      OS << ";\n";
    });
    return true;
  };

  auto CheckedReturn = [&](int Level) {
    writeStackComparison(*this, *Check, Check->Body.front(), Level);
    writeStmt(Ret, Level);
  };

  // Emit the prefix on its own path and evaluate the RHS exactly where
  // the original edge assigned it. Keep both instruction mappings.
  auto Emit = [&](auto &Self, const HighStmt &S, int Level) -> void {
    if (Mask && Mask->Set == &S) {
      // The comparison reads only a private scalar; keep its defining
      // load ahead of the guard and test its value at the return.
      writeStackComparison(*this, *Check, Check->Body.front(), Level);
      auto Exit = [&](int At, uint64_t N) {
        auto Literal = HighExpr::makeConst(N, S.Val->Type->Size,
                                           ConstantAddressProvenance::Scalar);
        Literal->Type = S.Val->Type;
        writeMappedStmt(Ret, [&] {
          emitIndent(At);
          OS << "return " << formatReturnExpr(*Literal) << ";\n";
        });
      };
      writeMappedStmt(S, [&] {
        emitIndent(Level);
        OS << "if (" << logicalConditionOperand(condStr(*Mask->Left), false)
           << " || " << logicalConditionOperand(condStr(*Mask->Right), false)
           << ") {\n";
      });
      Exit(Level + 1, llvm::maskTrailingOnes<uint64_t>(Mask->Bytes * 8));
      emitIndent(Level);
      OS << "}\n";
      Exit(Level, 0);
      return;
    }
    if (S.Kind == StmtKind::Assign) {
      if (Check) {
        writeStmt(S, Level);
        CheckedReturn(Level);
        return;
      }
      writeMappedStmt(Ret, [&] {
        emitIndent(Level);
        OS << "return ";
        writeMappedStmt(S, [&] { OS << formatReturnExpr(*S.Val); });
        OS << ";\n";
      });
      return;
    }
    if (&S == Fallback) {
      writeStmt(S.Body.front(), Level);
      writeMappedStmt(S, [&] {
        emitIndent(Level);
        OS << "if (" << invertCondStr(*S.Cond) << ") {\n";
        writeBracedBody(S.ElseBody, Level + 1);
        emitIndent(Level);
        OS << "}\n";
      });
      CheckedReturn(Level);
      return;
    }
    if (!Check && Truth(S, Level))
      return;
    auto Arm = [&](const std::vector<HighStmt> &Body) {
      const auto *Last = beforeAnchors(Body);
      writeStmtsIsolated(Body, Level + 1, false, Last - Body.data());
      Self(Self, *Last, Level + 1);
      emitIndent(Level);
    };
    writeMappedStmt(S, [&] {
      emitIndent(Level);
      OS << "if (" << condStr(*S.Cond) << ") {\n";
      Arm(S.Body);
      OS << "} else {\n";
      Arm(S.ElseBody);
      OS << "}\n";
    });
  };
  if (!Loop && Mask && !Fallback && Choice.Kind == StmtKind::IfElse) {
    const bool FailureFirst = beforeAnchors(Choice.Body) == Mask->Set;
    const auto &Error = FailureFirst ? Choice.Body : Choice.ElseBody;
    const auto &Success = FailureFirst ? Choice.ElseBody : Choice.Body;
    const auto *Result = beforeAnchors(Success);
    if (beforeAnchors(Error) == Mask->Set && Result &&
        Result->Kind == StmtKind::Assign) {
      writeMappedStmt(Choice, [&] {
        emitIndent(Indent);
        OS << "if ("
           << (FailureFirst ? invertCondStr(*Choice.Cond)
                            : condStr(*Choice.Cond))
           << ") {\n";
        writeStmtsIsolated(Success, Indent + 1, false, Result - Success.data());
        Emit(Emit, *Result, Indent + 1);
        emitIndent(Indent);
        OS << "}\n";
      });
      writeStmtsIsolated(Error, Indent, false, Mask->Set - Error.data());
      Emit(Emit, *Mask->Set, Indent);
      return true;
    }
  }
  if (Loop) {
    writeMappedStmt(Choice, [&] {
      llvm::SaveAndRestore<const HighStmt *> Continued(ContinuedLoop, &Choice);
      forgetProvedFlagsWrittenIn(Choice.Body);
      emitIndent(Indent);
      OS << "while (1) {\n";
      writeStmts(Choice.Body, Indent + 1, Root - Choice.Body.data());
      Emit(Emit, *Root, Indent + 1);
      emitIndent(Indent);
      OS << "}\n";
    });
  } else {
    Emit(Emit, Choice, Indent);
  }
  return true;
}

// A linker or compiler may have coalesced success and failure edges
// after the last check. Only claim that the code compares the returned
// word: the branch to the join is unconditional.
static bool comparedThumbResult(const BinaryImage &Image, va_t Site,
                                va_t Target, va_t Join) {
  constexpr unsigned Bytes = 10; // BL; MOV; CMP; B.n
  if (Image.Arch != Arch::ARM || Image.IsRelocatable ||
      Image.instructionModeAt(Site) != InstructionMode::Thumb ||
      !Image.hasExecutableCodeOwnerRange(Site, Bytes) ||
      Image.hasBytePatchIn(Site, Bytes))
    return false;
  auto *Code = Image.readVA(Site, Bytes);
  if (!Code)
    return false;
  Decoder Decode;
  if (!Decode.init(Image) || !Decode.selectMode(Image, Site))
    return false;
  auto Read = [&](unsigned Offset, unsigned Size,
                  unsigned Op) -> const cs_arm * {
    DecodedInsn Insn{};
    if (Decode.decodeOne(Code + Offset, Size, Site + Offset, Insn) !=
            static_cast<int>(Size) ||
        Insn.Id != Op || !Insn.Raw || !Insn.Raw->detail)
      return nullptr;
    const auto &A = Insn.Raw->detail->arm;
    return A.cc >= ARMCC_AL ? &A : nullptr;
  };
  auto Reaches = [](const cs_arm *A, va_t Address) {
    return A && A->op_count == 1 && A->operands[0].type == ARM_OP_IMM &&
           static_cast<uint32_t>(A->operands[0].imm) == Address;
  };
  if (!Reaches(Read(0, 4, ARM_INS_BL), Target))
    return false;
  // Copy the register number before decoding the comparison: the
  // decoder lends the same detail storage for each instruction.
  const auto *Move = Read(4, 2, ARM_INS_MOV);
  if (!Move || Move->op_count != 2 || Move->operands[0].type != ARM_OP_REG ||
      Move->operands[1].type != ARM_OP_REG ||
      Move->operands[1].reg != ARM_REG_R0)
    return false;
  const auto Copy = Move->operands[0].reg;
  const auto *Cmp = Read(6, 2, ARM_INS_CMP);
  if (!Cmp || Cmp->op_count != 2 || Cmp->operands[0].type != ARM_OP_REG ||
      Cmp->operands[0].reg != Copy || Cmp->operands[1].type != ARM_OP_IMM ||
      Cmp->operands[1].imm != 0)
    return false;
  return Reaches(Read(8, 2, ARM_INS_B), Join);
}

// A sequence of checks returns the first nonzero status. Show the
// final comparison as well, without evaluating the call again. On
// its fallthrough the result is known to be zero.
static bool writeThumbStatusExit(HighCWriter &W, llvm::ArrayRef<HighStmt> Body,
                                 size_t I, int Indent) {
  const auto &Ret = Body[I], &End = Body.back();
  if (W.Opts.TheArch != Arch::ARM || !W.Opts.Image || W.InferredVoid ||
      !W.FuncReturnType || W.FuncReturnType->Kind != NdTypeKind::Int ||
      W.FuncReturnType->IsEnum || W.FuncReturnType->Size != 4 ||
      !W.StackCheckHelper.empty() || W.FinallyTest ||
      !W.SEHLandingsBehind.empty() || !W.LeaveTargets.empty() || I < 5 ||
      I + 2 >= Body.size() || !Ret.RetVal ||
      !plainScalarCarrier(W, *Ret.RetVal, 4))
    return false;
  const auto &Status = *Ret.RetVal;
  auto ReturnsStatus = [&](const HighStmt &S) {
    return S.Kind == StmtKind::Return && S.RetVal &&
           S.RetVal->structuralEq(Status) &&
           S.CxxContinuationReturnTargets.empty();
  };
  auto SetsStatus = [&](const HighStmt &S) {
    return S.Kind == StmtKind::Assign && S.Dst && S.Dst->structuralEq(Status) &&
           S.Val && S.Val->Kind == ExprKind::Call && !S.Val->IsIndirectCall &&
           S.Val->CallAddr && S.Val->CallAddr != InvalidVA && !S.AbnormalExit &&
           !S.LeavesTry && !W.stmtHiddenFromC(S) && !W.stmtSuppressedAsDead(S);
  };
  const auto &Set = Body[I - 1];
  if (!SetsStatus(Set) || Ret.Addr != Set.Addr + 8 || !ReturnsStatus(Ret) ||
      !ReturnsStatus(End))
    return false;
  auto Tail = Body.drop_front(I);
  if (beforeAnchors(Tail.drop_front().drop_back()) ||
      llvm::any_of(Tail, [&](const HighStmt &S) {
        return S.KeepsName || S.AbnormalExit || S.LeavesTry ||
               W.isLabelAddress(S.Addr) ||
               (S.Kind == StmtKind::Return && W.stmtHiddenFromC(S)) ||
               W.stmtSuppressedAsDead(S);
      }))
    return false;
  // Two preceding checks establish the repeated convention. A single
  // error path is not evidence of a series.
  unsigned Tested = 0;
  for (size_t J = 1; J < I - 1; ++J) {
    const auto &Guard = Body[J], &Call = Body[J - 1];
    if (Guard.Kind != StmtKind::If || !Guard.Cond || !Guard.ElseBody.empty() ||
        Guard.Body.size() != 1 || !ReturnsStatus(Guard.Body.front()) ||
        !SetsStatus(Call) || Call.Val->CallAddr != Set.Val->CallAddr ||
        Guard.Addr != Call.Addr + 8 || W.stmtHiddenFromC(Guard))
      continue;
    auto *Cond = Guard.Cond.get();
    const bool Negated =
        Cond->Kind == ExprKind::UnaryOp && Cond->Op == NdOp::BOOL_NOT;
    if (Negated)
      Cond = Cond->Operands.front().get();
    if (Cond->Kind == ExprKind::BinOp &&
        Cond->Op == (Negated ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL) &&
        Cond->Operands[0]->structuralEq(Status) &&
        isZeroConstant(*Cond->Operands[1]))
      ++Tested;
  }
  if (Tested < 2 ||
      !comparedThumbResult(*W.Opts.Image, Set.Addr, Set.Val->CallAddr,
                           Tail[Tail.size() - 2].Addr))
    return false;
  W.writeMappedStmt(Ret, [&] {
    const auto Name = W.exprStr(Status);
    W.emitIndent(Indent);
    W.OS << "if (" << Name << ") {\n";
    W.emitIndent(Indent + 1);
    W.OS << "return " << Name << ";\n";
    W.emitIndent(Indent);
    W.OS << "}\n";
  });
  W.writeMappedStmt(End, [&] {
    W.emitIndent(Indent);
    W.OS << "return 0;\n";
  });
  return true;
}

// The result of a final call is an alternative to a proved stop, not
// a continuation of it. Keep the capture and conversion on the normal path.
static bool endsWithAlternativeCalls(HighCWriter &W, const HighStmt &Check,
                                     const HighStmt &Capture,
                                     const HighStmt &Ret) {
  return Check.Cond && Check.ElseBody.empty() && !Check.Body.empty() &&
         !W.stmtHiddenFromC(Check.Body.back()) &&
         isNoReturnCallStmt(Check.Body.back()) &&
         Capture.Kind == StmtKind::Assign && Capture.Dst &&
         Capture.Dst->Kind == ExprKind::Var && Capture.Val &&
         Capture.Val->Kind == ExprKind::Call &&
         !isNoreturnCallExpr(*Capture.Val) && !W.knownVoidCall(*Capture.Val) &&
         Ret.Kind == StmtKind::Return &&
         Ret.CxxContinuationReturnTargets.empty() && Ret.RetVal &&
         Capture.Dst->structuralEq(*Ret.RetVal);
}

// Two short-circuit tests guard the last loop of a void function. Keep
// their order, and map the immediate exit to the test that still skips
// the loop. A later statement or an exit doing any work would require
// the actual return.
static bool writeGuardedFinalLoop(HighCWriter &W, const HighStmt &Outer,
                                  const HighStmt &End, int Indent) {
  if (Outer.Kind != StmtKind::If || !Outer.Cond || !Outer.ElseBody.empty() ||
      Outer.Body.size() < 2 || Outer.Body.back().Kind != StmtKind::While ||
      !W.DeferredUnknownFlags.empty() || W.FinallyTest ||
      !W.SEHLandingsBehind.empty() || !W.LeaveTargets.empty())
    return false;
  auto Plain = [&](const HighStmt &S) {
    return !S.AbnormalExit && !S.LeavesTry && !S.KeepsName &&
           !W.isLabelAddress(S.Addr) &&
           S.CxxContinuationReturnTargets.empty() && !W.stmtHiddenFromC(S);
  };
  const auto &Guard = Outer.Body.front();
  if (Guard.Kind != StmtKind::If || !Guard.Cond || Guard.Body.size() != 1 ||
      !Guard.ElseBody.empty() || !Plain(Outer) || !Plain(Guard))
    return false;
  const auto &Early = Guard.Body.front();
  for (const auto *S : {&End, &Early})
    if (S->Kind != StmtKind::Return || S->RetVal || !Plain(*S))
      return false;
  W.writeMappedStmt(Outer, [&] {
    W.emitIndent(Indent);
    W.OS << "if ((" << W.exprStr(*Outer.Cond) << ") && (";
    W.writeMappedStmt(Guard, [&] {
      W.writeMappedStmt(Early, [&] {
        // Show both comparisons on data words, not two apparent flags.
        if (Guard.Cond->Kind == ExprKind::BinOp &&
            Guard.Cond->Op == NdOp::INT_EQUAL) {
          HighExpr Passed = *Guard.Cond;
          Passed.Op = NdOp::INT_NOTEQUAL;
          W.OS << W.exprStr(Passed);
        } else
          W.OS << W.invertCondStr(*Guard.Cond);
      });
    });
    W.OS << ")) {\n";
    W.writeStmts(Outer.Body, Indent + 1, Outer.Body.size(), 1);
    W.emitIndent(Indent);
    W.OS << "}\n";
  });
  return true;
}

const HighStmt *HighCWriter::writeStmts(const std::vector<HighStmt> &Stmts,
                                        int Indent, size_t End, size_t First) {
  llvm::SaveAndRestore<const HighStmt *> Observation(EmittingStmt, nullptr);
  // A top-level continuation can print inside a call's success arm
  // or a try scope. Its unlocated steps still have no enclosing
  // instruction. Only a real child inherits the parent's address.
  const bool FunctionBody = CurrentFunc && &Stmts == &CurrentFunc->Body;
  llvm::SaveAndRestore<va_t> Site(EmittingAddr,
                                  FunctionBody ? 0 : EmittingAddr);
  if (End > Stmts.size())
    End = Stmts.size();
  const bool TopLevel =
      FunctionBody && !First && EmitFunctionWrapper && GotoTargetUses.empty() &&
      GotoTargets.empty() && !currentVaStart() && IndirectReturnName.empty() &&
      !FinallyReturns && !InCxxCleanupBody && !InEHClauseBody && !GoLowered &&
      ItaniumInvokes.empty() && MsvcInvokes.empty() && SEHLandings.empty();
  if (Published && TopLevel && InferredVoid &&
      writePublishedRecord(*CurrentFunc, End, Indent))
    return nullptr;
  const bool CanCloseFunction = TopLevel && End == Stmts.size();
  const auto *FinalJoin = CanCloseFunction ? finalJoinControl(Stmts) : nullptr;
  std::optional<llvm::SaveAndRestore<bool>> Direct;
  if (FinalJoin && canInlineGuardWord() && directThreadWord(*this, *FinalJoin))
    Direct.emplace(InlineGuardWord, true);
  const HighStmt *CheckedStore = nullptr;
  std::string CheckedFlag;
  va_t LastLabel = InvalidVA;
  size_t NextItaniumGroup = 0;
  bool AfterNoReturn = false;
  auto SoleLiveGoto = [&](const std::vector<HighStmt> &Body) -> va_t {
    va_t Target = 0;
    for (const HighStmt &N : Body) {
      if (N.IsPhiCopy || N.Kind == StmtKind::Nop || stmtHiddenFromC(N))
        continue;
      if (N.Kind != StmtKind::Goto || !N.GotoTarget ||
          N.GotoTarget == InvalidVA)
        return 0;
      if (Target)
        return 0;
      Target = N.GotoTarget;
    }
    return Target;
  };
  auto TrailingLiveGoto = [&](const std::vector<HighStmt> &Body) -> va_t {
    for (auto It = Body.rbegin(); It != Body.rend(); ++It) {
      if (It->IsPhiCopy || It->Kind == StmtKind::Nop || stmtHiddenFromC(*It))
        continue;
      if (It->Kind == StmtKind::Goto && It->GotoTarget &&
          It->GotoTarget != InvalidVA)
        return It->GotoTarget;
      return 0;
    }
    return 0;
  };
  auto FindAddr = [](const std::vector<HighStmt> &Body, va_t Addr) -> size_t {
    if (!Addr || Addr == InvalidVA)
      return SIZE_MAX;
    for (size_t K = 0; K < Body.size(); ++K)
      if (Body[K].Addr == Addr)
        return K;
    return SIZE_MAX;
  };
  // A goto can still reach a statement placed after a noreturn call (the
  // `ret` that follows `int 29h`), so a labeled one is live code.
  std::function<bool(const HighStmt &)> CarriesLabel = [&](const HighStmt &S) {
    if (S.Addr != 0 && S.Addr != InvalidVA && GotoTargets.count(S.Addr))
      return true;
    for (const HighStmt &Child : S.Body)
      if (CarriesLabel(Child))
        return true;
    return false;
  };
  size_t Start = First;
  if (!First && (Opts.TheArch == Arch::X86 || Opts.TheArch == Arch::X64) &&
      Opts.Format == BinaryFormat::ELF && FunctionBody && End >= 2) {
    llvm::SmallVector<X86EntryWord, X86EntryWord::Registers> Words;
    for (const auto &S : llvm::ArrayRef(Stmts).take_front(End)) {
      if (S.Kind != StmtKind::Assign || !S.KeepsName || !S.Dst || !S.Val ||
          S.Val->Kind != ExprKind::EntryRegister ||
          S.Val->EntryVA != CurrentFunc->Entry ||
          S.Val->EntryFunctionVA != CurrentFunc->Entry ||
          S.Val->Var.Kind != MedVar::Reg || S.Val->Var.SSAVer ||
          !S.Val->Operands.empty() || !S.Val->Type ||
          S.Val->Type->Size != S.Val->Var.Size ||
          S.Dst->Kind != ExprKind::Var || !S.Dst->Type ||
          S.Dst->Type->Size != S.Val->Var.Size ||
          S.Dst->Var.Size != S.Val->Var.Size || CarriesLabel(S) ||
          stmtHiddenFromC(S))
        break;
      // A loop preheader can rename the destination into a fresh local.
      // The source occurrence owns the physical register, not its C name.
      Words.push_back(
          {S.Val->Var.RegOff, S.Val->Var.Size, varName(S.Dst->Var)});
      if (Words.size() > X86EntryWord::Registers)
        break;
    }
    if (auto Capture = renderX86EntryWords(Opts.TheArch, Words)) {
      writeCIndentedSnippet(OS, *Capture, Indent);
      Start = Words.size();
    }
  }
  // A detached, jump-only pad can name a later cleanup in this
  // list. Do not cross another entry in a nested scope, a protected
  // call or an exit which may absorb a following return.
  struct Cleanup {
    // Null for the cleanup itself. Otherwise share its last jump in
    // this stretch, even if another landing uses the space in between.
    const HighStmt *Jump = nullptr;
    llvm::SmallVector<const HighStmt *, 1> Labels;
  };
  std::map<va_t, Cleanup> CleanupNames;
  size_t StraightEnd = 0;
  auto CollectNames = [&](size_t I, auto PadJump) {
    if (I < StraightEnd)
      return;
    // Collect a stretch only when its first relay needs it.
    auto Step = [&](const HighStmt &T) {
      return !ItaniumInvokes.count(&T) &&
             (T.Kind == StmtKind::Nop || T.Kind == StmtKind::Goto ||
              T.Kind == StmtKind::Call || T.Kind == StmtKind::Store ||
              T.Kind == StmtKind::Assign ||
              (T.Kind == StmtKind::Block && T.Body.empty()));
    };
    CleanupNames.clear();
    for (StraightEnd = I + 1; StraightEnd < End; ++StraightEnd) {
      const HighStmt &T = Stmts[StraightEnd];
      if (Step(T) || (T.Kind == StmtKind::Return && !ItaniumInvokes.count(&T)))
        continue;
      // Neither arm can own a label before this list prints the
      // destination. Exclude choices which may absorb a following
      // return or skip a prefix of copies at the join.
      auto Local = [&](const HighStmt &Child) {
        return Step(Child) && !isLabelAddress(Child.Addr);
      };
      const bool Choice = T.Kind == StmtKind::IfElse &&
                          (StraightEnd + 1 == End ||
                           Stmts[StraightEnd + 1].Kind != StmtKind::Return) &&
                          !stmtsEffectivelyEmpty(T.Body) &&
                          !stmtsEffectivelyEmpty(T.ElseBody);
      if ((!Choice && (T.Kind != StmtKind::If || !T.ElseBody.empty())) ||
          ItaniumInvokes.count(&T) || !llvm::all_of(T.Body, Local) ||
          !llvm::all_of(T.ElseBody, Local))
        break;
    }
    // A jump can have an empty marker at the same address. Do not
    // make either of them the destination of another relocation.
    for (size_t Next = StraightEnd; Next > I + 1;) {
      const HighStmt &T = Stmts[--Next];
      if (!T.Addr || !LandingPadLabels.count(T.Addr))
        continue;
      if (T.Kind == StmtKind::Goto) {
        CleanupNames.erase(T.Addr);
        // Walk back to the beginning of this group, never through
        // an earlier jump at the same address.
        size_t FirstAt = Next;
        while (FirstAt > I + 1 && Stmts[FirstAt - 1].Addr == T.Addr &&
               Stmts[FirstAt - 1].Kind != StmtKind::Goto)
          --FirstAt;
        if ((FirstAt > I + 1 && Stmts[FirstAt - 1].Addr == T.Addr) ||
            PadJump(FirstAt) != &T || T.Addr == T.GotoTarget ||
            isFallthroughTryExit(T) || stmtSuppressedAsDead(T))
          continue;
        auto [Place, New] = CleanupNames.try_emplace(T.GotoTarget);
        if (New)
          Place->second.Jump = &T;
      } else if (Next + 1 == StraightEnd || T.Addr != Stmts[Next + 1].Addr) {
        CleanupNames[T.Addr].Jump = nullptr;
      }
    }
  };
  if (FunctionBody && First == 0 && End == Stmts.size() &&
      !ItaniumInvokes.empty() && !GoLowered)
    collectItaniumRunTargets();
  bool Closed = false;
  for (size_t I = Start; I < End; ++I) {
    const HighStmt &S = Stmts[I];
    const bool Detached = std::exchange(Closed, false);
    if (FunctionBody && !ItaniumRelays.empty()) {
      auto Edge = ItaniumRelays.find(S.Addr);
      if (Edge != ItaniumRelays.end() && Edge->second.Printed &&
          Edge->second.Body.data() == &S) {
        I += Edge->second.Body.size() - 1;
        Closed = Detached;
        continue;
      }
    }
    if (Opts.StructuredExceptionSyntax && S.Kind == StmtKind::If && S.Cond &&
        I + 1 < End && Stmts[I + 1].Kind == StmtKind::CxxTry) {
      const va_t NameAt = SoleLiveGoto(S.Body);
      const HighStmt &Try = Stmts[I + 1];
      const size_t NameIdx = FindAddr(Try.Body, NameAt);
      auto WriteCleanupTry = [&](auto &&WriteBody) {
        writeCxxTry(Try, Indent, WriteBody);
      };
      if (NameAt && NameIdx == SIZE_MAX) {
        std::function<bool(const std::vector<HighStmt> &)> HasAddr =
            [&](const std::vector<HighStmt> &Body) -> bool {
          for (const HighStmt &N : Body) {
            if (N.Addr == NameAt)
              return true;
            if (HasAddr(N.Body) || HasAddr(N.ElseBody) ||
                HasAddr(N.DefaultBody))
              return true;
            for (const auto &Case : N.Cases)
              if (HasAddr(Case.Body))
                return true;
            for (const auto &Clause : N.EHClauseBodies)
              if (HasAddr(Clause))
                return true;
          }
          return false;
        };
        size_t Owner = SIZE_MAX;
        for (size_t K = 0; K < Try.Body.size(); ++K) {
          if (Try.Body[K].Kind == StmtKind::IfElse &&
              HasAddr(Try.Body[K].ElseBody)) {
            Owner = K;
            break;
          }
        }
        if (Owner != SIZE_MAX) {
          GotoTargets.erase(NameAt);
          const HighStmt &Joined = Try.Body[Owner];
          WriteCleanupTry([&](int Inner) {
            auto WriteVisible = [&](const HighStmt &N, int Ind) {
              if (stmtHiddenFromC(N))
                return;
              writeStmt(N, Ind);
            };
            emitIndent(Inner);
            OS << "if (" << invertCondStr(*S.Cond) << ") {\n";
            for (size_t K = 0; K < Owner; ++K)
              WriteVisible(Try.Body[K], Inner + 1);
            writeStmt(Joined, Inner + 1);
            emitIndent(Inner);
            OS << "} else {\n";
            for (const HighStmt &B : Joined.ElseBody)
              WriteVisible(B, Inner + 1);
            emitIndent(Inner);
            OS << "}\n";
            for (size_t K = Owner + 1; K < Try.Body.size(); ++K)
              WriteVisible(Try.Body[K], Inner);
          });
          I = I + 1;
          continue;
        }
      }
      size_t LenIdx = NameIdx;
      while (NameIdx != SIZE_MAX && LenIdx > 0 &&
             (Try.Body[LenIdx - 1].Kind == StmtKind::Nop ||
              (Try.Body[LenIdx - 1].Kind == StmtKind::Block &&
               Try.Body[LenIdx - 1].Body.empty())))
        --LenIdx;
      if (NameIdx != SIZE_MAX && LenIdx > 0)
        --LenIdx;
      const bool LenReady = NameAt && NameIdx != SIZE_MAX && LenIdx < NameIdx &&
                            Try.Body[LenIdx].Kind == StmtKind::If &&
                            Try.Body[LenIdx].Cond;
      const size_t JoinIdx = NameIdx == SIZE_MAX ? 0 : NameIdx + 1;
      const va_t JoinAt =
          LenReady && JoinIdx < Try.Body.size() ? Try.Body[JoinIdx].Addr : 0;
      if (LenReady && JoinAt &&
          TrailingLiveGoto(Try.Body[LenIdx].Body) == JoinAt) {
        const HighStmt &LenIf = Try.Body[LenIdx];
        auto WriteVisible = [&](const HighStmt &N, int Ind) {
          if (stmtHiddenFromC(N))
            return;
          writeStmt(N, Ind);
        };
        writeCxxTry(Try, Indent, [&](int Inner) {
          const auto BeforeIf = DeferredFlagConstants;
          emitIndent(Inner);
          OS << "if (" << invertCondStr(*S.Cond) << ") {\n";
          for (size_t K = 0; K < LenIdx; ++K)
            WriteVisible(Try.Body[K], Inner + 1);
          const auto BeforeInner = DeferredFlagConstants;
          emitIndent(Inner + 1);
          OS << "if (" << condStr(*LenIf.Cond) << ") {\n";
          for (const HighStmt &B : LenIf.Body) {
            if (B.Kind == StmtKind::Goto && B.GotoTarget == JoinAt)
              continue;
            WriteVisible(B, Inner + 2);
          }
          DeferredFlagConstants = BeforeInner;
          emitIndent(Inner + 1);
          OS << "} else {\n";
          if (Try.Body[NameIdx].Kind == StmtKind::Block) {
            for (const HighStmt &B : Try.Body[NameIdx].Body)
              WriteVisible(B, Inner + 2);
          } else {
            WriteVisible(Try.Body[NameIdx], Inner + 2);
          }
          DeferredFlagConstants = BeforeInner;
          emitIndent(Inner + 1);
          OS << "}\n";
          emitIndent(Inner);
          OS << "} else {\n";
          DeferredFlagConstants = BeforeIf;
          if (Try.Body[NameIdx].Kind == StmtKind::Block) {
            for (const HighStmt &B : Try.Body[NameIdx].Body)
              WriteVisible(B, Inner + 1);
          } else {
            WriteVisible(Try.Body[NameIdx], Inner + 1);
          }
          DeferredFlagConstants = BeforeIf;
          forgetProvedFlagsWrittenIn(Try.Body);
          emitIndent(Inner);
          OS << "}\n";
          for (size_t K = NameIdx + 1; K < Try.Body.size(); ++K) {
            const HighStmt &N = Try.Body[K];
            if (N.Addr && N.Addr != InvalidVA && N.Addr != NameAt &&
                N.Addr != JoinAt && GotoTargets.count(N.Addr)) {
              OS << blockLabel(N.Addr) + ":\n";
              DeferredFlagConstants.clear();
            }
            WriteVisible(N, Inner);
          }
        });
        I = I + 1;
        continue;
      }
    }
    auto IsGotoTarget = [&](va_t Addr) {
      return Addr && Addr != InvalidVA && GotoTargets.count(Addr);
    };
    if (AfterNoReturn) {
      // Dead junk after `throw` / RaiseException, including leftover assigns.
      // A later addressed join, including one nested in a structured branch,
      // is live again because another edge jumps into that branch.
      bool NestedJoin = false;
      auto CheckNested = [&](const std::vector<HighStmt> &Body) {
        walkStmts(Body, [&](const HighStmt &N) {
          NestedJoin |=
              IsGotoTarget(N.Addr) ||
              (N.Kind == StmtKind::While && IsGotoTarget(N.LoopHeaderAddr));
        });
      };
      CheckNested(S.Body);
      CheckNested(S.ElseBody);
      for (const auto &Case : S.Cases)
        CheckNested(Case.Body);
      CheckNested(S.DefaultBody);
      for (const auto &ClauseBody : S.EHClauseBodies)
        CheckNested(ClauseBody);
      const bool JoinLabel =
          NestedJoin || (IsGotoTarget(S.Addr) && S.Addr != LastLabel) ||
          (S.Kind == StmtKind::While && IsGotoTarget(S.LoopHeaderAddr) &&
           S.LoopHeaderAddr != LastLabel) ||
          llvm::any_of(S.Body, CarriesLabel);
      if (!JoinLabel)
        continue;
      AfterNoReturn = false;
    }
    noteCatchReaching(S);
    if (S.Kind == StmtKind::IfElse && S.Cond && I + 1 < End &&
        stmtsEffectivelyEmpty(S.Body) && !S.ElseBody.empty() &&
        S.ElseBody.back().Kind == StmtKind::Goto &&
        S.ElseBody.back().GotoTarget &&
        S.ElseBody.back().GotoTarget != InvalidVA) {
      const va_t Target = S.ElseBody.back().GotoTarget;
      size_t PrefixEnd = I + 1;
      size_t PhiCount = 0;
      while (PrefixEnd < End) {
        const HighStmt &P = Stmts[PrefixEnd];
        if (stmtHiddenFromC(P) || P.Kind == StmtKind::Nop ||
            P.Kind == StmtKind::Block) {
          ++PrefixEnd;
          continue;
        }
        if (P.IsPhiCopy) {
          ++PhiCount;
          ++PrefixEnd;
          continue;
        }
        break;
      }
      bool TargetOk = false;
      for (size_t K = I + 1; K <= PrefixEnd && K < End; ++K)
        if (Stmts[K].Addr == Target)
          TargetOk = true;
      // The fold prints the copies but not the removed statements and
      // anchors between them, nor their labels.  Only the folded jump may
      // reach such a label.
      std::function<bool(const HighStmt &)> DropsLabel =
          [&](const HighStmt &P) {
            if (P.Addr && P.Addr != InvalidVA && GotoTargets.count(P.Addr)) {
              auto Uses = GotoTargetUses.find(P.Addr);
              if (P.Addr != Target ||
                  (Uses != GotoTargetUses.end() && Uses->second > 1))
                return true;
            }
            return llvm::any_of(P.Body, DropsLabel);
          };
      bool KeepsLabels = true;
      for (size_t K = I + 1; K < PrefixEnd && KeepsLabels; ++K) {
        const HighStmt &P = Stmts[K];
        if (stmtHiddenFromC(P) || P.Kind == StmtKind::Nop ||
            P.Kind == StmtKind::Block)
          KeepsLabels = !DropsLabel(P);
      }
      if (PhiCount > 0 && TargetOk && KeepsLabels && !CarriesLabel(S) &&
          !IsGotoTarget(S.ElseBody.back().Addr)) {
        emitIndent(Indent);
        OS << "if (" << invertCondStr(*S.Cond) << ") {\n";
        writeStmtsIsolated(S.ElseBody, Indent + 1, /*FreshEntry=*/false,
                           S.ElseBody.size() - 1);
        emitIndent(Indent);
        OS << "} else {\n";
        const auto ProvedAtBranch = DeferredFlagConstants;
        for (size_t K = I + 1; K < PrefixEnd; ++K)
          if (!stmtHiddenFromC(Stmts[K]) && Stmts[K].Kind != StmtKind::Nop &&
              Stmts[K].Kind != StmtKind::Block)
            writeStmts(Stmts, Indent + 1, K + 1, K);
        DeferredFlagConstants = ProvedAtBranch;
        for (size_t K = I + 1; K < PrefixEnd; ++K)
          forgetProvedFlagsWrittenBy(Stmts[K]);
        emitIndent(Indent);
        OS << "}\n";
        I = PrefixEnd - 1;
        continue;
      }
    }
    // `if (c) j = x; else j = f(); return j;` returns the call's value on
    // one path, which a function printed `void` has none of.
    if (S.Kind == StmtKind::IfElse && S.Cond && I + 1 < End && !InferredVoid) {
      const HighStmt &Ret = Stmts[I + 1];
      if (Ret.Kind == StmtKind::Return && Ret.RetVal &&
          Ret.RetVal->Kind == ExprKind::Var) {
        const std::string Join = varName(Ret.RetVal->Var);
        const std::string JoinFwd = copyForwardName(Join);
        auto JoinAssign =
            [&](const std::vector<HighStmt> &Body) -> const HighStmt * {
          const HighStmt *Hit = nullptr;
          for (const HighStmt &E : Body) {
            if (E.Kind != StmtKind::Assign || !E.Dst || !E.Val ||
                E.Dst->Kind != ExprKind::Var)
              continue;
            const std::string Dst = varName(E.Dst->Var);
            if (Dst == Join || Dst == JoinFwd)
              Hit = &E;
          }
          return Hit;
        };
        const HighStmt *ThenJoin = JoinAssign(S.Body);
        const HighStmt *ElseJoin = JoinAssign(S.ElseBody);
        const HighStmt *AssignCall = nullptr;
        const HighStmt *ThenLiveAssign = nullptr;
        size_t ElseLive = 0;
        size_t ThenLive = 0;
        // The join assignments are what this rewrite sinks into `return`, so
        // they do not count as other live work whether or not a copy
        // forward already hides them.
        size_t ThenOther = 0;
        for (const HighStmt &E : S.Body) {
          if (stmtHiddenFromC(E))
            continue;
          ++ThenLive;
          if (&E != ThenJoin)
            ++ThenOther;
          if (E.Kind == StmtKind::Assign && E.Dst && E.Val &&
              E.Dst->Kind == ExprKind::Var)
            ThenLiveAssign = &E;
        }
        for (const HighStmt &E : S.ElseBody) {
          if (stmtHiddenFromC(E))
            continue;
          if (E.Kind == StmtKind::Assign && E.Dst && E.Val &&
              E.Dst->Kind == ExprKind::Var && E.Val->Kind == ExprKind::Call)
            AssignCall = &E;
          if (&E == ElseJoin && E.Val && E.Val->Kind == ExprKind::Var)
            continue;
          ++ElseLive;
        }
        bool MatchesCall = false;
        if (AssignCall) {
          const std::string CallDst = varName(AssignCall->Dst->Var);
          if (CallDst == Join || CallDst == JoinFwd)
            MatchesCall = true;
          if (ElseJoin && ElseJoin->Val &&
              ElseJoin->Val->Kind == ExprKind::Var &&
              varName(ElseJoin->Val->Var) == CallDst)
            MatchesCall = true;
        }
        const HighExpr *ThenVal = nullptr;
        if (ThenJoin && ThenJoin->Val && ThenJoin->Val->Kind != ExprKind::Undef)
          ThenVal = ThenJoin->Val.get();
        else if (ThenLive == 1 && ThenLiveAssign && ThenLiveAssign->Val &&
                 ThenLiveAssign->Val->Kind != ExprKind::Call &&
                 ThenLiveAssign->Val->Kind != ExprKind::Undef)
          ThenVal = ThenLiveAssign->Val.get();
        const bool ThenSinks =
            ThenJoin ? ThenOther == 0
                     : (ThenLive == 0 || (ThenLive == 1 && ThenVal));
        // An empty branch retains the value assigned before the if. Keep
        // the join and its shared return unless this branch supplies a
        // return value of its own (or the function really returns void).
        // A call that may unwind into a landing pad prints as its own
        // statement (writeItaniumInvoke), never inside a return.
        const bool Bridged =
            ItaniumInvokes.count(AssignCall) ||
            (ThenJoin && ItaniumInvokes.count(ThenJoin)) ||
            (ThenLiveAssign && ItaniumInvokes.count(ThenLiveAssign)) ||
            (GoLowered && (GoLowered->Calls.count(AssignCall) ||
                           GoLowered->Wrapped.count(AssignCall)));
        // The compact return bypasses normal label emission for both
        // arms, the decision itself and the shared return. A second path
        // can enter the decision with a different set of PHI copies.
        if (ThenSinks && (ThenVal || InferredVoid) && ElseLive == 1 &&
            AssignCall && MatchesCall && !knownVoidCall(*AssignCall->Val) &&
            !Bridged && !IsGotoTarget(Ret.Addr) && !CarriesLabel(S) &&
            !llvm::any_of(S.ElseBody, CarriesLabel)) {
          emitIndent(Indent);
          OS << "if (" << invertCondStr(*S.Cond) << ")\n";
          emitIndent(Indent + 1);
          OS << "return " << exprStr(*AssignCall->Val) << ";\n";
          emitIndent(Indent);
          if (ThenVal)
            OS << "return " << formatReturnExpr(*ThenVal) << ";\n";
          else
            OS << "return;\n";
          AfterNoReturn = isCxxThrowExpr(AssignCall->Val.get()) ||
                          isNoreturnCallExpr(*AssignCall->Val);
          ++I;
          continue;
        }
      }
    }
    // The first label wins.  A try statement shares its address with its
    // first statement; labelling the try itself keeps a goto from outside
    // (or a loop back-edge) legal, since C forbids jumping into __try and
    // x64 SEH protection is by address, not by entry.
    bool Anchored = false;
    bool EmittedLabel = false;
    auto EmitLabel = [&](va_t Addr) {
      // C allows one definition per label, even when a tail is printed twice.
      if (!IsGotoTarget(Addr) || Addr == LastLabel ||
          !EmittedLabels.insert(Addr).second)
        return;
      OS << blockLabel(Addr) + ":";
      if (LandingPadLabels.count(Addr))
        if (ItaniumInvokes.empty())
          OS << " /* landing pad: the unwinder enters here */";
      if (CatchContinuationLabels.count(Addr))
        OS << " /* catch continuation: the runtime resumes here */";
      // Keep a hidden entry's empty statement on its label. In
      // particular it is not the first action of the cleanup below.
      if (Addr == S.Addr && !ItaniumInvokes.empty() && MsvcInvokes.empty() &&
          !GoLowered && S.Kind != StmtKind::While && !SEHLandings.count(&S) &&
          (stmtSuppressedAsDead(S) || stmtHiddenFromC(S))) {
        OS << ";";
        Anchored = true;
      }
      OS << "\n";
      LastLabel = Addr;
      EmittedLabel = true;
      // A printed label is a join. Facts from the straight-line prefix do
      // not hold for an edge that jumps here.
      DeferredFlagConstants.clear();
    };
    if (I < StraightEnd && !CleanupNames.empty()) {
      auto Attach = [&](va_t At, const HighStmt *Jump) {
        auto K = CleanupNames.find(At);
        if (K == CleanupNames.end() || K->second.Jump != Jump)
          return;
        for (auto *Name : K->second.Labels)
          writeMappedStmt(*Name, [&] { EmitLabel(Name->Addr); });
        CleanupNames.erase(K);
      };
      Attach(S.Addr, nullptr);
      if (S.Kind == StmtKind::Goto)
        Attach(S.GotoTarget, &S);
    }
    // Keep the jump as the source of a pad's label, even when
    // hidden copies at the same address mark the entry. Adjacent pads can share
    // a transfer in place. A detached one can also name a later cleanup or a
    // jump to that cleanup in this same list. A complete arm or loop body can
    // have its own detached pads. Never look through its closing brace, a loop
    // header or into an arm.
    auto Marker = [](const HighStmt &T) {
      return T.Kind == StmtKind::Nop || T.Kind == StmtKind::Assign;
    };
    if ((S.Kind == StmtKind::Goto || Marker(S)) &&
        (FunctionBody || First == 0) && End == Stmts.size() && I + 1 < End &&
        !ItaniumInvokes.empty() && !GoLowered &&
        LandingPadLabels.count(S.Addr)) {
      auto PadJump = [&](size_t K) -> const HighStmt * {
        if (EmittedLabels.count(Stmts[K].Addr) ||
            !IsGotoTarget(Stmts[K].Addr) ||
            CatchContinuationLabels.count(Stmts[K].Addr))
          return nullptr;
        while (Marker(Stmts[K])) {
          const auto &Entry = Stmts[K];
          if (++K == End || Entry.Addr != Stmts[K].Addr || Entry.AbnormalExit ||
              Entry.LeavesTry || SEHLandings.count(&Entry) ||
              SEHLandingsBehind.count(&Entry) ||
              BitFieldStatements.count(&Entry) ||
              !Entry.CxxContinuationReturnTargets.empty() ||
              ItaniumInvokes.count(&Entry) || !stmtHiddenFromC(Entry))
            return nullptr;
          // As after EmitLabel below, a forwarded assignment can be
          // hidden without being dead. Do not cross an effectful value.
          if (Entry.Kind == StmtKind::Assign &&
              (!Entry.Val || !Entry.Dst ||
               (Entry.Dst->Kind != ExprKind::Var &&
                Entry.Dst->Kind != ExprKind::Phi) ||
               highCExpressionHasEffect(*Entry.Val)))
            return nullptr;
        }
        const auto &Jump = Stmts[K];
        if (Jump.Kind != StmtKind::Goto || !Jump.GotoTarget ||
            Jump.GotoTarget == InvalidVA ||
            !LandingPadLabels.count(Jump.Addr) || Jump.AbnormalExit ||
            Jump.LeavesTry || SEHLandings.count(&Jump) || stmtHiddenFromC(Jump))
          return nullptr;
        return &Jump;
      };
      if (const auto *Here = PadJump(I)) {
        if (Here != &S) {
          // Consume the whole prefix once. The jump owns the label.
          I = static_cast<size_t>(Here - Stmts.data()) - 1;
          Closed = Detached;
          continue;
        }
        if (Detached && First == 0 && S.GotoTarget != S.Addr &&
            Stmts[I + 1].Addr != S.Addr && IsGotoTarget(Stmts[I + 1].Addr) &&
            !EmittedLabels.count(S.GotoTarget)) {
          CollectNames(I, PadJump);
          if (auto K = CleanupNames.find(S.GotoTarget);
              K != CleanupNames.end()) {
            K->second.Labels.push_back(&S);
            Closed = true;
            continue;
          }
        }
        if (const auto *Next = PadJump(I + 1);
            Next && Next->Addr != S.Addr && Next->GotoTarget == S.GotoTarget) {
          writeMappedStmt(S, [&] { EmitLabel(S.Addr); });
          continue;
        }
      }
    }
    EmitLabel(S.Addr);
    if (EmittedLabel && !ItaniumInvokes.empty() && FunctionBody &&
        End == Stmts.size() && tryWriteItaniumRetry(I, Indent))
      continue;
    if (Anchored)
      continue;
    if (S.Kind == StmtKind::While && S.LoopHeaderAddr != S.Addr &&
        IsGotoTarget(S.LoopHeaderAddr) && !loopHeaderInBody(S))
      EmitLabel(S.LoopHeaderAddr);
    if (SEHLandings.count(&S))
      c_stub::writeSEHStateReset(OS, Indent);
    if (EmittedLabel && (stmtSuppressedAsDead(S) || stmtHiddenFromC(S))) {
      emitIndent(Indent);
      OS << ";\n";
      continue;
    }
    if (stmtHiddenFromC(S))
      continue;
    if (!StackCheckHelper.empty() &&
        tryWriteStackCheck(llvm::ArrayRef(Stmts).take_front(End), I, Indent)) {
      AfterNoReturn = Closed = &Stmts[I] != &S;
      continue;
    }
    if (!EmittedLabel &&
        writeRangeChecks(*this, llvm::ArrayRef(Stmts).slice(I, End - I),
                         Indent)) {
      I += 3;
      AfterNoReturn = Closed = false;
      continue;
    }
    if (!EmittedLabel &&
        writeJoinedFlags(*this, llvm::ArrayRef(Stmts).slice(I, End - I),
                         Indent)) {
      I = End - 1;
      AfterNoReturn = Closed = true;
      continue;
    }
    if (CanCloseFunction && !EmittedLabel && I + 2 == End &&
        writeCallbackSelection(*this, S, Stmts.back(), Indent))
      return nullptr;
    if (CanCloseFunction && !EmittedLabel && S.Kind == StmtKind::While &&
        writeJoinedCount(*this, llvm::ArrayRef(Stmts).slice(I, End - I),
                         Indent))
      return nullptr;
    if (!EmittedLabel && S.Kind == StmtKind::IfElse &&
        writeCallOrWord(*this, S, Indent)) {
      AfterNoReturn = Closed = false;
      continue;
    }
    if (CanCloseFunction && !EmittedLabel && S.Kind == StmtKind::If &&
        writeCheckedRetry(*this, llvm::ArrayRef(Stmts).slice(I, End - I),
                          Indent))
      return nullptr;
    if (!EmittedLabel && I + 3 == End && FinalJoin == &Stmts[I + 1] &&
        S.Kind == StmtKind::IfElse &&
        writeCheckedScan(*this, llvm::ArrayRef(Stmts).slice(I, End - I),
                         Indent))
      return nullptr;
    if (CanCloseFunction && !EmittedLabel && S.Kind == StmtKind::IfElse &&
        writeCheckedPoll(*this, llvm::ArrayRef(Stmts).slice(I, End - I),
                         Indent))
      return nullptr;
    if (!EmittedLabel && I + 1 < End &&
        writeGuardedFlag(*this, S, Stmts[I + 1], Indent)) {
      ++I;
      AfterNoReturn = Closed = false;
      continue;
    }
    if (CanCloseFunction && !EmittedLabel && S.Kind == StmtKind::Return &&
        writeThumbStatusExit(*this, Stmts, I, Indent))
      return nullptr;
    if (FinalJoin && !EmittedLabel && I + 3 == End &&
        FinalJoin == &Stmts[I + 1] && S.Kind == StmtKind::IfElse &&
        FinalJoin->Kind == StmtKind::If) {
      if (writeProtectedVoidExits(*this, S, *FinalJoin, Stmts.back(), Indent))
        return &Stmts.back();
      if (tryWriteFinalChoice(S, Stmts.back(), Indent, FinalJoin))
        return nullptr;
    }
    if (CanCloseFunction && !EmittedLabel && S.Kind == StmtKind::If &&
        I + 3 == End && !InferredVoid &&
        endsWithAlternativeCalls(*this, S, Stmts[I + 1], Stmts.back())) {
      writeMappedStmt(S, [&] {
        emitIndent(Indent);
        OS << "if (" << condStr(*S.Cond) << ") {\n";
        writeBracedBody(S.Body, Indent + 1);
        emitIndent(Indent);
        OS << "} else {\n";
        auto Normal = [&] { writeStmts(Stmts, Indent + 1, End, I + 1); };
        if (stmtHiddenFromC(Stmts[I + 1]))
          writeObserved(Stmts[I + 1], Normal);
        else
          Normal();
        emitIndent(Indent);
        OS << "}\n";
      });
      return nullptr;
    }
    if (FinalJoin && !EmittedLabel) {
      if (&S == FinalJoin && InferredVoid &&
          writeGuardedFinalLoop(*this, S, Stmts.back(), Indent))
        continue;
      if (&S == FinalJoin && S.Kind == StmtKind::Store && InferredVoid &&
          !BitFieldStatements.count(&S) && !stmtSuppressedAsDead(S)) {
        const auto &Ops = S.StoreVal->Operands;
        writeMappedStmt(S, [&] {
          emitIndent(Indent);
          OS << "if (" << condStr(*Ops[0]) << ") {\n";
          HighStmt Arm = S;
          Arm.StoreVal = Ops[1];
          writeStmtImpl(Arm, Indent + 1, Stmts.back().Addr);
          emitIndent(Indent);
          OS << "} else {\n";
          Arm.StoreVal = Ops[2];
          writeStmtImpl(Arm, Indent + 1, Stmts.back().Addr);
          emitIndent(Indent);
          OS << "}\n";
        });
        continue;
      }
      if (&S == FinalJoin &&
          (S.Kind == StmtKind::IfElse || S.Kind == StmtKind::While) &&
          tryWriteFinalChoice(S, Stmts.back(), Indent))
        return nullptr;
      // Falling through the closing brace returns from a void function.
      // An early return, a call in result position or a cleanup cannot.
      if (InferredVoid && &S == &Stmts.back() && !S.RetVal)
        return &S;
    }
    if (InCxxCleanupBody && S.Kind == StmtKind::Return)
      continue;
    if (InCxxCleanupBody && S.Kind == StmtKind::Assign && S.Dst && S.Val &&
        (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi)) {
      const HighStmt *Next = nullptr;
      for (size_t K = I + 1; K < End; ++K) {
        if (stmtHiddenFromC(Stmts[K]) || Stmts[K].Kind == StmtKind::Nop)
          continue;
        Next = &Stmts[K];
        break;
      }
      const HighExpr *Call = nullptr;
      if (Next && Next->Kind == StmtKind::Call && Next->CallExpr)
        Call = Next->CallExpr.get();
      else if (Next && Next->Val && Next->Val->Kind == ExprKind::Call)
        Call = Next->Val.get();
      if (Call && !Call->Operands.empty() && Call->Operands[0] &&
          (Call->Operands[0]->Kind == ExprKind::Var ||
           Call->Operands[0]->Kind == ExprKind::Phi) &&
          varName(Call->Operands[0]->Var) == varName(S.Dst->Var)) {
        if (auto Src = copyForwardSource(*S.Val)) {
          CopyForward[varName(S.Dst->Var)] = *Src;
          Analysis.DeadVars.insert(varName(S.Dst->Var));
          continue;
        }
      }
    }
    if (InCxxCleanupBody && S.Kind == StmtKind::Assign && S.Dst && S.Val &&
        S.Dst->Kind == ExprKind::Var && S.Val->Kind == ExprKind::Call) {
      const HighStmt *Ret = nullptr;
      for (size_t K = I + 1; K < End; ++K) {
        if (stmtHiddenFromC(Stmts[K]) || Stmts[K].Kind == StmtKind::Nop)
          continue;
        if (Stmts[K].Kind == StmtKind::Return)
          Ret = &Stmts[K];
        break;
      }
      if (Ret) {
        emitIndent(Indent);
        OS << exprStr(*S.Val) << ";\n";
        AfterNoReturn = isNoreturnCallExpr(*S.Val);
        continue;
      }
    }
    if (InEHClauseBody && !InferredVoid) {
      if (const HighExpr *Stored = parentFrameStoredValue(S)) {
        size_t J = I + 1;
        while (J < End &&
               (stmtHiddenFromC(Stmts[J]) || Stmts[J].Kind == StmtKind::Nop))
          ++J;
        if (J < End && Stmts[J].Kind == StmtKind::Return &&
            Stmts[J].CxxContinuationReturnTargets.empty()) {
          if (auto Slot = namedFrameSlot(S.Kind == StmtKind::Store
                                             ? *S.StoreAddr
                                             : *S.Dst->Operands[0]))
            Analysis.DeadVars.insert(*Slot);
          emitIndent(Indent);
          OS << "return " << formatReturnExpr(*Stored) << ";\n";
          I = J;
          AfterNoReturn = false;
          continue;
        }
      }
    }
    if (!EmittedLabel && I + 2 == End &&
        writeFixedWalk(*this, S, Stmts[I + 1], Indent)) {
      ++I;
      AfterNoReturn = Closed = true;
      continue;
    }
    size_t ForLast = I;
    if (tryWriteCursorForLoop(Stmts, I, End, Indent, ForLast)) {
      AfterNoReturn = Stmts[ForLast].Kind == StmtKind::Return;
      if (std::any_of(Stmts.begin() + I, Stmts.begin() + ForLast + 1,
                      [&](const HighStmt &Part) {
                        return SEHLandingsBehind.count(&Part) != 0;
                      }))
        c_stub::writeSEHStateReset(OS, Indent);
      I = ForLast;
      continue;
    }
    if (InEHClauseBody && !exceptionClausesUseFunctionFrame() &&
        S.Kind == StmtKind::Return && S.CxxContinuationReturnTargets.empty() &&
        S.RetVal && S.RetVal->Kind == ExprKind::Var) {
      const std::string Name = varName(S.RetVal->Var);
      // The except arm captures this value before its explicit statements.
      bool AssignedHere = S.RetVal->Var.Kind == MedVar::SEHExceptionCode &&
                          SEHExceptionCodeNames.count(S.RetVal->Var.ConstVal);
      for (size_t K = 0; K < I; ++K) {
        const HighStmt &Prev = Stmts[K];
        if (Prev.Kind != StmtKind::Assign || !Prev.Dst)
          continue;
        if (Prev.Dst->Kind != ExprKind::Var && Prev.Dst->Kind != ExprKind::Phi)
          continue;
        if (varName(Prev.Dst->Var) == Name)
          AssignedHere = true;
      }
      if (!AssignedHere) {
        emitIndent(Indent);
        OS << "return;\n";
        continue;
      }
    }
    NextTryLeaveTargets.clear();
    if (Opts.TheArch == Arch::X86 && Opts.Format == BinaryFormat::ELF &&
        S.Kind == StmtKind::Assign && S.Val && S.Val->Kind == ExprKind::Load &&
        S.Val->MemoryAddressSpace != NdMemoryAddressSpace::Default &&
        I + 2 < End && isI386SegmentPair(S, Stmts[I + 1], Stmts[I + 2])) {
      const HighStmt &Compare = Stmts[I + 1];
      const HighStmt &Store = Stmts[I + 2];
      writeMappedStmt(S, [&] {
        const auto Desired = MemoryIdentifiers.allocate("desired_pair");
        emitIndent(Indent);
        OS << varName(S.Dst->Var) << " = __extension__ ({ uint64_t " << Desired
           << " = (uint64_t)(" << exprStr(*Store.StoreVal->Operands[1]) << "); "
           << renderI386SegmentPair({S.Val->MemoryAddressSpace},
                                    addrStr(*S.Val->Operands[0], 0,
                                            /*ProjectImageBacking=*/false),
                                    Desired, Desired + " >> 32",
                                    exprStr(*Compare.Val->Operands[1]),
                                    MemoryIdentifiers.allocate("old_pair"))
           << "; });\n";
      });
      writeStmt(Compare, Indent);
      I += 2;
      AfterNoReturn = false;
      continue;
    }
    if (S.Kind == StmtKind::SEHTry)
      NextTryLeaveTargets = tryLeaveTargets(Stmts, I);
    // A single read-modify-write can be two statements. Only a load
    // through the entire guarded address can justify its immediately
    // following store, and only along the unbroken path between them.
    const bool Reuse = CheckedStore == &S && !EmittedLabel &&
                       !DeferredFlagConstants.count(CheckedFlag);
    if (Reuse)
      DeferredFlagConstants[CheckedFlag] = true;
    const bool Observe =
        !DeferredUnknownFlags.empty() && !SourceRecorder &&
        !ReadingDeferredPayload && Opts.TheArch == Arch::X86 &&
        Opts.Format == BinaryFormat::COFF && I + 1 < End &&
        S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var &&
        S.Dst->Var.Kind == MedVar::Temp && S.Val &&
        S.Val->Kind == ExprKind::Load && S.Val->Operands.size() == 1 &&
        S.sourceAddress() &&
        S.Val->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        S.Val->MemoryOrdering == NdMemoryOrdering::None &&
        !Analysis.DeadVars.count(varName(S.Dst->Var)) &&
        !SubstitutedVarNames.count(S.Dst->Var.Id) &&
        S.sourceAddress() == Stmts[I + 1].sourceAddress() &&
        Stmts[I + 1].Kind == StmtKind::Store &&
        !IsGotoTarget(Stmts[I + 1].Addr);
    const auto Before = Observe ? OS.tell() : 0;
    bool Printed = false;
    if (!ItaniumInvokes.empty()) {
      // A scoped try inside a loop or branch can have its own
      // returning continuation and landing in that same list. Its
      // failure breaks leave only the scope around the call records.
      if (FunctionBody || (End == Stmts.size() &&
                           S.Kind == StmtKind::ItaniumTry && S.Body.size() > 1))
        Printed = tryWriteItaniumExit(Stmts, I, End, Indent, NextItaniumGroup);
      // Keep a later fallthrough opportunity. A choice with a call
      // at the end of each arm uses only the current statement.
      if (!Printed) {
        const auto Limit = !FunctionBody || S.Kind == StmtKind::IfElse
                               ? End
                               : std::min(End, NextItaniumGroup);
        if (I < Limit)
          Printed = tryWriteItaniumRun(Stmts, I, Limit, Indent);
      }
    }
    if (!Printed && FunctionBody && S.Kind == StmtKind::SEHTry &&
        End == Stmts.size())
      Printed = tryWriteSEHReturn(I, Indent);
    // If both paths end here, guard the short exit and leave the
    // working path at the current depth. At a loop latch a final
    // continue can fall through, but a return must stay on its arm.
    if (!Printed && (I + 2 == End || I + 3 == End) && End == Stmts.size() &&
        S.Kind == StmtKind::If && S.Cond && S.ElseBody.empty() &&
        !S.Body.empty() && !GoLowered && !FinallyTest && !InCxxCleanupBody &&
        !InEHClauseBody && MsvcInvokes.empty() && SEHLandings.empty() &&
        SEHLandingsBehind.empty() && SEHLandingsAtTest.empty() &&
        LeaveTargets.empty()) {
      const auto &Taken = S.Body.back();
      const auto &Other = Stmts.back();
      const HighStmt *Copy = I + 3 == End ? &Stmts[I + 1] : nullptr;
      const bool Latch =
          !Copy && ContinuedLoop && ContinuedLoop != ItaniumBreakLoop &&
          &ContinuedLoop->Body == &Stmts && Taken.Kind == StmtKind::Continue &&
          Other.Kind == StmtKind::Break;
      // One plain result copy can accompany its return. A load, call
      // or independently entered statement stays at its own position.
      const bool ResultCopy =
          !Copy || (Copy->Kind == StmtKind::Assign && Copy->Dst &&
                    Copy->Dst->Kind == ExprKind::Var && Copy->Val &&
                    (Copy->Val->Kind == ExprKind::Const ||
                     Copy->Val->Kind == ExprKind::Var) &&
                    Other.RetVal && Other.RetVal->Kind == ExprKind::Var &&
                    Copy->Dst->Var == Other.RetVal->Var);
      const bool Returns =
          ResultCopy && Taken.Kind == StmtKind::Return &&
          Other.Kind == StmtKind::Return && !FinallyReturns &&
          !currentVaStart() && llvm::any_of(S.Body, [](const HighStmt &T) {
            return !T.Body.empty() || !T.ElseBody.empty() || !T.Cases.empty();
          });
      auto Plain = [&](const HighStmt &T) {
        return !T.AbnormalExit && !T.LeavesTry &&
               T.CxxContinuationReturnTargets.empty() &&
               !isLabelAddress(T.Addr) && !BitFieldStatements.count(&T) &&
               !ItaniumInvokes.count(&T) && !stmtHiddenFromC(T) &&
               !stmtSuppressedAsDead(T);
      };
      if ((Latch || Returns) && Plain(S) && Plain(Taken) && Plain(Other) &&
          (!Copy || Plain(*Copy))) {
        const auto ParentSite = EmittingAddr;
        writeMappedStmt(S, [&] {
          auto Test = [&] {
            emitIndent(Indent);
            OS << "if (" << invertCondStr(*S.Cond) << ") {\n";
          };
          if (Latch)
            writeObserved(Taken, Test);
          else
            Test();
          // The new guard contains siblings of the original test.
          // Neither their origin nor their bindings come from its body.
          llvm::SaveAndRestore Parent(EmittingAddr, ParentSite);
          if (Copy) {
            llvm::SaveAndRestore Ptrs(ReachingCatchPtrs);
            llvm::SaveAndRestore Fields(ReachingCatchFields);
            llvm::SaveAndRestore Proved(DeferredFlagConstants);
            writeStmts(Stmts, Indent + 1, End, I + 1);
          } else {
            writeStmt(Other, Indent + 1);
          }
          emitIndent(Indent);
          OS << "}\n";
        });
        const llvm::SaveAndRestore Origin(
            EmittingAddr, S.sourceAddress() ? S.sourceAddress() : ParentSite);
        writeStmtsIsolated(S.Body, Indent, /*FreshEntry=*/false,
                           S.Body.size() - (Latch ? 1 : 0));
        I = End - 1;
        Printed = true;
      }
    }
    if (!Printed)
      writeStmt(S, Indent, I + 1 < End ? Stmts[I + 1].Addr : 0);
    if (SEHLandingsBehind.count(&S))
      c_stub::writeSEHStateReset(OS, Indent);
    if (Reuse)
      DeferredFlagConstants.erase(CheckedFlag);
    CheckedStore = nullptr;
    if (Observe && OS.tell() != Before) {
      const auto Address = [](const ExprPtr &E) -> const HighExpr * {
        if (!E || E->Kind != ExprKind::BitCast || E->Operands.size() != 1 ||
            !E->Operands[0] || E->Operands[0]->Kind != ExprKind::Var)
          return nullptr;
        return E->Operands[0].get();
      };
      const auto *Read = Address(S.Val->Operands[0]);
      const auto *Write = Address(Stmts[I + 1].StoreAddr);
      if (Read && Write && Read->Var == Write->Var && Read->Var != S.Dst->Var &&
          (Read->Var.Kind != MedVar::Temp ||
           !SubstitutedVarNames.count(Read->Var.Id)) &&
          Read->Var.Size == pointerBytes(Opts.TheArch) &&
          !DeferredUnknownFlags.count(varName(S.Dst->Var))) {
        const auto Name = varName(Read->Var);
        if (auto Flag = DeferredUnknownFlags.find(Name);
            Flag != DeferredUnknownFlags.end() &&
            !DeferredPartialWidths.count(Name) &&
            printedForwardedVar(Name, 0) == Name) {
          CheckedFlag = Flag->second;
          CheckedStore = &Stmts[I + 1];
        }
      }
    }
    const HighExpr *Call = stmtCallExpr(S);
    // callStatementText handles indirect calls inside the statement.
    // A direct call can have stronger evidence than its source declaration
    // (e.g. a kernel's fatal vs. permissive CFI handler). State the proved
    // effect at this site only; other calls may still return.
    if (Call && !Call->IsIndirectCall && Call->DoesNotReturn &&
        Call->IntrinsicId == Intrinsic::None && Call->SourceCallHint &&
        Call->SourceCallHint->CallKind == SourceCallTypeHint::Kind::Native &&
        !Call->SourceCallHint->DoesNotReturn) {
      emitIndent(Indent);
      OS << "__builtin_unreachable();\n";
    }
    // The source call can name this unit's _Noreturn definition through
    // a PLT stub. Its C declaration precludes a fallthrough result even
    // though the machine call retains its interposable target.
    const HighFunc *Definition =
        Call && Opts.TheArch == Arch::ARM && Opts.Format == BinaryFormat::ELF
            ? calledDefinition(*Call)
            : nullptr;
    // An empty anchor at the end of a list prints nothing but its label: a
    // jump, or the unwinder at a landing pad, enters there and runs on.
    AfterNoReturn =
        (Definition && Definition->DoesNotReturn) || isNoReturnCallStmt(S) ||
        stmtAlwaysExit(
            [this](const HighStmt &Stmt) {
              return stmtHiddenFromC(Stmt) && !isLabelAddress(Stmt.Addr);
            },
            [this](const HighStmt &Exit) { return isFallthroughTryExit(Exit); },
            S);
    // An exit in the IR may have become a fallthrough. In particular,
    // an empty pad followed by the pad it jumps to prints just a label.
    // Even for a noreturn callee, the bridge can return on failure
    // and fall through into the landing immediately following it.
    Closed = !Printed && AfterNoReturn && !ItaniumInvokes.count(&S) &&
             (S.Kind == StmtKind::Return || S.Kind == StmtKind::Goto ||
              isNoReturnCallStmt(S));
  }
  return nullptr;
}

void HighCWriter::writeStmtsIsolated(const std::vector<HighStmt> &Stmts,
                                     int Indent, bool FreshEntry, size_t End) {
  const auto SavedPtrs = ReachingCatchPtrs;
  const auto SavedFields = ReachingCatchFields;
  const auto SavedProved = DeferredFlagConstants;
  if (FreshEntry)
    DeferredFlagConstants.clear();
  writeStmts(Stmts, Indent, End);
  ReachingCatchPtrs = SavedPtrs;
  ReachingCatchFields = SavedFields;
  DeferredFlagConstants = SavedProved;
  forgetProvedFlagsWrittenIn(Stmts);
}

void HighCWriter::writeLoopBody(const HighStmt &Loop, int Indent) {
  const llvm::SaveAndRestore<const HighStmt *> Continued(ContinuedLoop, &Loop);
  writeBracedBody(Loop.Body, Indent);
  if (const auto Test = SEHLandingsAtTest.find(&Loop);
      Test != SEHLandingsAtTest.end()) {
    OS << sehTestLabel(Test->second) << ":\n";
    c_stub::writeSEHStateReset(OS, Indent);
    emitIndent(Indent);
    OS << ";\n";
  }
}

void HighCWriter::writeStmtsUnproved(const std::vector<HighStmt> &Stmts,
                                     int Indent) {
  const auto SavedProved = DeferredFlagConstants;
  DeferredFlagConstants.clear();
  writeStmts(Stmts, Indent);
  DeferredFlagConstants = SavedProved;
  forgetProvedFlagsWrittenIn(Stmts);
}

void HighCWriter::writeTryBody(const std::vector<HighStmt> &Stmts, int Indent,
                               bool FreshEntry) {
  const auto SavedPtrs = ReachingCatchPtrs;
  const auto SavedFields = ReachingCatchFields;
  const auto SavedProved = DeferredFlagConstants;
  if (FreshEntry)
    DeferredFlagConstants.clear();
  writeTryBodyUnisolated(Stmts, Indent);
  ReachingCatchPtrs = SavedPtrs;
  ReachingCatchFields = SavedFields;
  DeferredFlagConstants = SavedProved;
  forgetProvedFlagsWrittenIn(Stmts);
}

void HighCWriter::writeTryBodyUnisolated(const std::vector<HighStmt> &Stmts,
                                         int Indent) {
  // Jumping out of __try is legal, so only a goto that lands where the try
  // falls through anyway is left out.
  const size_t End = printedTryBodyEnd(
      [this](const HighStmt &Stmt) { return stmtHiddenFromC(Stmt); },
      [this](const HighStmt &Exit) { return isFallthroughTryExit(Exit); },
      Stmts);
  writeStmts(Stmts, Indent, End);
  // What is left out still carries the labels printed gotos land on, such as
  // an empty anchor where a switch's cases leave: control there runs off the
  // end of the body.
  std::function<void(const HighStmt &)> Label = [&](const HighStmt &S) {
    if (S.Addr && S.Addr != InvalidVA && GotoTargets.count(S.Addr) &&
        EmittedLabels.insert(S.Addr).second) {
      OS << blockLabel(S.Addr) << ":";
      if (LandingPadLabels.count(S.Addr))
        if (ItaniumInvokes.empty())
          OS << " /* landing pad: the unwinder enters here */";
      if (CatchContinuationLabels.count(S.Addr))
        OS << " /* catch continuation: the runtime resumes here */";
      OS << "\n";
      DeferredFlagConstants.clear();
      if (SEHLandings.count(&S))
        c_stub::writeSEHStateReset(OS, Indent);
      emitIndent(Indent);
      OS << ";\n";
    }
    for (const auto *List : {&S.Body, &S.ElseBody, &S.DefaultBody})
      for (const HighStmt &Child : *List)
        Label(Child);
    for (const auto &Case : S.Cases)
      for (const HighStmt &Child : Case.Body)
        Label(Child);
    for (const auto &ClauseBody : S.EHClauseBodies)
      for (const HighStmt &Child : ClauseBody)
        Label(Child);
  };
  for (size_t I = End; I < Stmts.size(); ++I)
    Label(Stmts[I]);
}

bool HighCWriter::isLabelAddress(va_t Addr) const {
  return Addr != 0 && Addr != InvalidVA &&
         (GotoTargetUses.count(Addr) || GotoTargets.count(Addr));
}

bool HighCWriter::isFallthroughTryExit(const HighStmt &Stmt) const {
  return Stmt.Kind == StmtKind::Goto && !isLabelAddress(Stmt.Addr) &&
         FallthroughTryExits.count({Stmt.Addr, Stmt.GotoTarget});
}

std::vector<va_t>
HighCWriter::fallthroughAddresses(const std::vector<HighStmt> &Stmts,
                                  size_t Index,
                                  const std::vector<va_t> &Continuation) const {
  // Empty anchors print nothing, so each of their addresses is the same point
  // as the first statement that runs.
  std::vector<va_t> Addresses;
  for (size_t J = Index + 1; J < Stmts.size(); ++J) {
    const HighStmt &Next = Stmts[J];
    if (Next.Addr != 0 && Next.Addr != InvalidVA)
      Addresses.push_back(Next.Addr);
    if (Next.Kind == StmtKind::While && Next.LoopHeaderAddr &&
        Next.LoopHeaderAddr != InvalidVA && Next.LoopHeaderAddr != Next.Addr &&
        !loopHeaderInBody(Next))
      Addresses.push_back(Next.LoopHeaderAddr);
    if (stmtHiddenFromC(Next))
      continue;
    return Addresses;
  }
  Addresses.insert(Addresses.end(), Continuation.begin(), Continuation.end());
  return Addresses;
}

/// Adds the addresses \p S and what it holds may print a label for.  A label
/// prints at the first statement printed with its address.
static void addLabelAddresses(const HighStmt &S, std::set<va_t> &Addresses) {
  Addresses.insert(S.Addr);
  if (S.Kind == StmtKind::While)
    Addresses.insert(S.LoopHeaderAddr);
  for (const auto *List : {&S.Body, &S.ElseBody, &S.DefaultBody})
    for (const HighStmt &Child : *List)
      addLabelAddresses(Child, Addresses);
  for (const auto &Case : S.Cases)
    for (const HighStmt &Child : Case.Body)
      addLabelAddresses(Child, Addresses);
  for (const auto &ClauseBody : S.EHClauseBodies)
    for (const HighStmt &Child : ClauseBody)
      addLabelAddresses(Child, Addresses);
}

std::vector<va_t>
HighCWriter::tryLeaveTargets(const std::vector<HighStmt> &Stmts,
                             size_t Index) const {
  // A label printed already, or inside the try or its clauses, is not after
  // the try.
  std::set<va_t> Earlier;
  addLabelAddresses(Stmts[Index], Earlier);
  std::vector<va_t> Targets = fallthroughAddresses(Stmts, Index, {});
  llvm::erase_if(Targets, [&](va_t Addr) {
    return Earlier.count(Addr) || EmittedLabels.count(Addr);
  });
  return Targets;
}

std::optional<size_t>
HighCWriter::sehTrySplitPoint(const HighStmt &Stmt) const {
  if (!Stmt.EHIsReducible || Stmt.Body.size() < 2 || Stmt.EHClauses.empty() ||
      !std::all_of(Stmt.EHClauses.begin(), Stmt.EHClauses.end(),
                   [](const HighEHClause &Clause) {
                     return Clause.Kind == HighEHClauseKind::SEHExcept ||
                            Clause.Kind == HighEHClauseKind::SEHFinally;
                   }) ||
      Stmt.EHClauseBodies.size() != Stmt.EHClauses.size())
    return std::nullopt;
  // Each piece of a try prints its clause, and falls out of it normally.  A
  // clause that holds the whole finally would then run it for each piece; one
  // that holds what runs while unwinding runs for the piece the unwind leaves.
  // A jump inside a clause would print its label twice.
  for (size_t I = 0; I < Stmt.EHClauses.size(); ++I) {
    if (Stmt.EHClauseBodies[I].empty())
      continue;
    if (Stmt.EHClauses[I].FinallyKind !=
        HighEHClause::FinallyBody::AbnormalWork)
      return std::nullopt;
    bool Jumps = false;
    walkStmts(Stmt.EHClauseBodies[I], [&](const HighStmt &S) {
      Jumps |= S.Kind == StmtKind::Goto && !S.AbnormalExit;
    });
    if (Jumps)
      return std::nullopt;
  }
  std::map<va_t, unsigned> Inner;
  walkStmts(Stmt.Body, [&](const HighStmt &Child) {
    if (Child.Kind == StmtKind::Goto && !Child.LeavesTry)
      ++Inner[Child.GotoTarget];
  });
  // What enters the try at its own address, or where an earlier statement of
  // its body has printed the label, does not enter it here.
  std::set<va_t> Earlier{Stmt.Addr};
  for (size_t K = 1; K < Stmt.Body.size(); ++K) {
    addLabelAddresses(Stmt.Body[K - 1], Earlier);
    const va_t Addr = Stmt.Body[K].Addr;
    auto Uses = GotoTargetUses.find(Addr);
    if (Addr == 0 || Addr == InvalidVA || Earlier.count(Addr) ||
        Uses == GotoTargetUses.end() || Uses->second <= Inner[Addr])
      continue;
    return K;
  }
  return std::nullopt;
}

void HighCWriter::decideExceptArms(const HighFunc &Func) {
  FallthroughExceptArms.clear();
  if (!Func.ExceptionMetadata)
    return;
  const ExceptionFunction &EH = *Func.ExceptionMetadata;
  // As decideTryExits walks: what each statement falls through to, past the
  // end of its list to what follows that list.
  std::function<void(const std::vector<HighStmt> &, const std::vector<va_t> &)>
      Walk = [&](const std::vector<HighStmt> &Stmts,
                 const std::vector<va_t> &Continuation) {
        for (size_t I = 0; I < Stmts.size(); ++I) {
          const HighStmt &S = Stmts[I];
          const bool EmptyArm = hasFallthroughExceptClause(S) &&
                                S.EHClauseBodies.front().empty() &&
                                S.EHClauses.front().FinallyKind !=
                                    HighEHClause::FinallyBody::WholeBody &&
                                EH.ownsCode(S.EHClauses.front().HandlerVA);
          // A run of statements C hides can be long; what one of them falls
          // through to matters only to an arm or a list of its own.
          if (!EmptyArm && !holdsStatements(S))
            continue;
          const std::vector<va_t> Next =
              fallthroughAddresses(Stmts, I, Continuation);
          if (EmptyArm) {
            // A try printed in pieces falls into its next piece first.
            const va_t Handler = S.EHClauses.front().HandlerVA;
            if (!sehTrySplitPoint(S) && llvm::is_contained(Next, Handler))
              FallthroughExceptArms.insert(&S);
            else
              GotoTargets.insert(Handler);
          }
          std::vector<va_t> BodyEnd = Next;
          if (S.Kind == StmtKind::DoWhile || S.Kind == StmtKind::For)
            BodyEnd.clear();
          else if (S.Kind == StmtKind::While)
            BodyEnd.assign(S.LoopHeaderAddr ? 1 : 0, S.LoopHeaderAddr);
          Walk(S.Body, BodyEnd);
          Walk(S.ElseBody, Next);
          for (const auto &Case : S.Cases)
            Walk(Case.Body, Next);
          Walk(S.DefaultBody, Next);
          for (const auto &ClauseBody : S.EHClauseBodies)
            Walk(ClauseBody, Next);
        }
      };
  Walk(Func.Body, {});
}

void HighCWriter::decideTryExits(const std::vector<HighStmt> &Stmts,
                                 const std::vector<va_t> &Continuation,
                                 std::set<std::pair<va_t, va_t>> &Kept) {
  for (size_t I = 0; I < Stmts.size(); ++I) {
    const HighStmt &S = Stmts[I];
    const bool IsTry = S.Kind == StmtKind::SEHTry ||
                       S.Kind == StmtKind::CxxTry ||
                       S.Kind == StmtKind::ItaniumTry;
    if (!IsTry && !hasFallthroughExceptClause(S) && !holdsStatements(S))
      continue;
    const std::vector<va_t> Next = fallthroughAddresses(Stmts, I, Continuation);
    auto RecordExits = [&](const std::vector<HighStmt> &Body) {
      // The first goto of the trailing run is the one that runs.  It can be
      // left out only when it lands where the try falls through anyway; a
      // copy of it anywhere else that cannot stays printed with its label.
      std::vector<const HighStmt *> Run;
      for (size_t K = Body.size(); K > 0; --K) {
        const HighStmt &Last = Body[K - 1];
        if (stmtHiddenFromC(Last))
          continue;
        // A local unwind's goto stays a jump (HighStmt::AbnormalExit).
        if (Last.Kind != StmtKind::Goto || isLabelAddress(Last.Addr) ||
            Last.AbnormalExit)
          break;
        Run.push_back(&Last);
      }
      const bool FallsThrough =
          !Run.empty() && llvm::is_contained(Next, Run.back()->GotoTarget);
      for (const HighStmt *Exit : Run)
        (FallsThrough ? FallthroughTryExits : Kept)
            .insert({Exit->Addr, Exit->GotoTarget});
    };
    if (IsTry)
      RecordExits(S.Body);
    // An except clause resumes after its try. A finally clause can also run
    // during unwinding, so its explicit transfers cannot borrow that exit.
    if (hasFallthroughExceptClause(S))
      RecordExits(S.EHClauseBodies.front());
    // A loop body ends by returning to its header; other arms end where
    // their statement does.
    std::vector<va_t> BodyEnd = Next;
    if (S.Kind == StmtKind::DoWhile || S.Kind == StmtKind::For)
      BodyEnd.clear();
    else if (S.Kind == StmtKind::While)
      BodyEnd.assign(S.LoopHeaderAddr ? 1 : 0, S.LoopHeaderAddr);
    decideTryExits(S.Body, BodyEnd, Kept);
    decideTryExits(S.ElseBody, Next, Kept);
    for (const auto &Case : S.Cases)
      decideTryExits(Case.Body, Next, Kept);
    decideTryExits(S.DefaultBody, Next, Kept);
    for (const auto &ClauseBody : S.EHClauseBodies)
      decideTryExits(ClauseBody, Next, Kept);
  }
}

bool HighCWriter::isCompilerEHStore(const HighStmt &Stmt,
                                    const HighExpr &Val) const {
  if (Val.Kind != ExprKind::Const || !CurrentFunc ||
      !CurrentFunc->ExceptionMetadata)
    return false;
  const ExceptionFunction &EH = *CurrentFunc->ExceptionMetadata;
  const uint64_t C = Val.ConstVal;
  if (!EH.Registration)
    return false;
  const RegistrationChainInfo &Reg = *EH.Registration;
  // A user variable can hold the same -1 or -2 as the inactive level.
  // After installation, only the matching state instruction owns that value.
  if (Stmt.Addr >= CurrentFunc->Entry && Stmt.Addr < Reg.ChainInstallVA)
    return (Reg.HandlerVA && C == Reg.HandlerVA) ||
           (Reg.ScopeTableVA && C == Reg.ScopeTableVA) ||
           (Reg.SeededTryLevel &&
            static_cast<int32_t>(C) == *Reg.SeededTryLevel);
  return llvm::any_of(Reg.TryLevelStores, [&](const auto &Store) {
    return Store.StoreVA == Stmt.Addr && Store.Level < 0 && Val.Type &&
           Store.Width == Val.Type->Size &&
           static_cast<int32_t>(C) == Store.Level;
  });
}

void HighCWriter::collectCopyForward(const HighFunc &Func) {
  // Forwarding a copy renames every use of its destination.  That is only
  // the same value when the destination is assigned once and its source is
  // never reassigned; a loop-carried variable (`v = arg0; ... v = next;`)
  // has several definitions and must keep its own name.
  std::map<std::string, unsigned> Definitions;
  std::map<std::string, unsigned> SlotStores;
  std::function<void(const std::vector<HighStmt> &)> CountDefinitions =
      [&](const std::vector<HighStmt> &Stmts) {
        for (const HighStmt &Stmt : Stmts) {
          if (Stmt.Kind == StmtKind::Assign && Stmt.Dst &&
              (Stmt.Dst->Kind == ExprKind::Var ||
               Stmt.Dst->Kind == ExprKind::Phi))
            ++Definitions[varName(Stmt.Dst->Var)];
          // A named frame slot stored on two paths (outgoing arguments of
          // two calls) is not one copy either.
          const HighExpr *SlotAddr = nullptr;
          if (Stmt.Kind == StmtKind::Assign && Stmt.Dst &&
              Stmt.Dst->Kind == ExprKind::Load && !Stmt.Dst->Operands.empty())
            SlotAddr = Stmt.Dst->Operands[0].get();
          else if (Stmt.Kind == StmtKind::Store)
            SlotAddr = Stmt.StoreAddr.get();
          if (SlotAddr)
            if (auto Slot = namedFrameSlot(*SlotAddr))
              ++SlotStores[*Slot];
          CountDefinitions(Stmt.Body);
          CountDefinitions(Stmt.ElseBody);
          for (const auto &C : Stmt.Cases)
            CountDefinitions(C.Body);
          CountDefinitions(Stmt.DefaultBody);
          for (const auto &ClauseBody : Stmt.EHClauseBodies)
            CountDefinitions(ClauseBody);
        }
      };
  CountDefinitions(Func.Body);
  auto DefinitionCount = [&](const std::string &Name) {
    auto It = Definitions.find(Name);
    return It == Definitions.end() ? 0u : It->second;
  };

  std::set<std::string> SeenLoad;
  std::map<std::string, std::vector<TypeRef>> SlotLoadTypes;
  std::map<std::string, std::vector<TypeRef>> SlotStoreTypes;
  std::function<void(const std::vector<HighStmt> &, bool, bool)> Walk;
  Walk = [&](const std::vector<HighStmt> &Stmts, bool InHandler, bool Nested) {
    const bool Saved = InEHClauseBody;
    InEHClauseBody = InHandler;
    for (const HighStmt &Stmt : Stmts) {
      auto NoteLoads = [&](const ExprPtr &E) {
        if (!E)
          return;
        std::function<void(const HighExpr &)> Rec = [&](const HighExpr &N) {
          if (N.Kind == ExprKind::Load && !N.Operands.empty() &&
              N.Operands[0]) {
            if (auto Slot = namedFrameSlot(*N.Operands[0])) {
              SeenLoad.insert(*Slot);
              SlotLoadTypes[*Slot].push_back(N.Type);
            }
          }
          for (const ExprPtr &Op : N.Operands)
            if (Op)
              Rec(*Op);
        };
        Rec(*E);
      };
      forEachRhsExprAndFilter(Stmt, NoteLoads);

      auto ApplyNamedSlot = [&](const std::optional<std::string> &Slot,
                                const HighExpr &Val) {
        if (!Slot)
          return;
        SlotStoreTypes[*Slot].push_back(Val.Type);
        // Pointer/float homes are C objects.  Copy-forwarding them through an
        // integer load would drop a bitcast (`return arg0` for float→int).
        if (Nested || SharedFrameStorage.count(*Slot) ||
            SeenLoad.count(*Slot) || SlotStores[*Slot] != 1 ||
            slotChangesUnseen(*Slot) || !isParamCopy(Val) || !Val.Type ||
            Val.Type->Kind != NdTypeKind::Int) {
          CopyForward.erase(*Slot);
          Analysis.DeadVars.erase(*Slot);
          return;
        }
        if (auto Src = copyForwardSource(Val)) {
          CopyForward[*Slot] = *Src;
          Analysis.DeadVars.insert(*Slot);
        } else {
          CopyForward.erase(*Slot);
          Analysis.DeadVars.erase(*Slot);
        }
      };

      if (Stmt.Kind == StmtKind::Assign && Stmt.Dst && Stmt.Val) {
        if (Stmt.Dst->Kind == ExprKind::Load && !Stmt.Dst->Operands.empty() &&
            Stmt.Dst->MemoryOrdering == NdMemoryOrdering::None &&
            Stmt.Dst->MemoryAddressSpace == NdMemoryAddressSpace::Default) {
          ApplyNamedSlot(namedFrameSlot(*Stmt.Dst->Operands[0]), *Stmt.Val);
        } else if (!Analysis.DeadStmts.count(&Stmt) && !Stmt.IsPhiCopy &&
                   (Stmt.Dst->Kind == ExprKind::Var ||
                    Stmt.Dst->Kind == ExprKind::Phi) &&
                   isCopyForwardDestination(Stmt.Dst->Var)) {
          const std::string DstName = varName(Stmt.Dst->Var);
          // Same-type loads of a named slot (`t = arg0` via the incoming
          // home) are copies.  A pointer slot loaded as an integer still
          // keeps the destination so the carrier cast stays visible.
          std::optional<std::string> Src;
          if (Stmt.Val->Kind == ExprKind::Load) {
            if (Stmt.Dst->Type && Stmt.Val->Type &&
                Stmt.Dst->Type->Kind == Stmt.Val->Type->Kind &&
                Stmt.Dst->Type->Size == Stmt.Val->Type->Size) {
              if (auto Cand = copyForwardSource(*Stmt.Val);
                  Cand && isEmittedParamName(*Cand))
                Src = Cand;
            }
          } else {
            Src = copyForwardSource(*Stmt.Val);
            if (Src && Stmt.Dst->Type && Stmt.Val->Type &&
                (Stmt.Dst->Type->Kind != Stmt.Val->Type->Kind ||
                 Stmt.Dst->Type->Size != Stmt.Val->Type->Size))
              Src.reset();
          }
          if (Src &&
              (DefinitionCount(DstName) != 1 || DefinitionCount(*Src) > 1))
            Src.reset();
          if (Src) {
            CopyForward[DstName] = *Src;
            Analysis.DeadVars.insert(DstName);
          } else {
            CopyForward.erase(DstName);
            Analysis.DeadVars.erase(DstName);
          }
        }
      } else if (Stmt.Kind == StmtKind::Store && Stmt.StoreAddr &&
                 Stmt.StoreVal &&
                 Stmt.MemoryOrdering == NdMemoryOrdering::None &&
                 Stmt.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
        ApplyNamedSlot(namedFrameSlot(*Stmt.StoreAddr), *Stmt.StoreVal);
      }

      const bool ChildNested =
          Nested || Stmt.Kind == StmtKind::If ||
          Stmt.Kind == StmtKind::IfElse || Stmt.Kind == StmtKind::While ||
          Stmt.Kind == StmtKind::DoWhile || Stmt.Kind == StmtKind::For ||
          Stmt.Kind == StmtKind::Switch || Stmt.Kind == StmtKind::SEHTry ||
          Stmt.Kind == StmtKind::CxxTry || Stmt.Kind == StmtKind::ItaniumTry;
      Walk(Stmt.Body, InHandler, ChildNested);
      Walk(Stmt.ElseBody, InHandler, ChildNested);
      for (const auto &C : Stmt.Cases)
        Walk(C.Body, InHandler, ChildNested);
      Walk(Stmt.DefaultBody, InHandler, ChildNested);
      for (const auto &ClauseBody : Stmt.EHClauseBodies)
        Walk(ClauseBody, true, true);
    }
    InEHClauseBody = Saved;
  };
  Walk(Func.Body, false, false);
  auto SlotCompatibleInteger = [](const std::vector<TypeRef> &Types,
                                  uint16_t &Size) {
    for (const TypeRef &Ty : Types) {
      if (!Ty || Ty->Kind != NdTypeKind::Int)
        return false;
      if (Size == 0)
        Size = Ty->Size;
      else if (Ty->Size != Size)
        return false;
    }
    return true;
  };
  for (const auto &[Slot, Types] : SlotLoadTypes) {
    if (!CopyForward.count(Slot))
      continue;
    uint16_t Size = 0;
    bool Compatible = SlotCompatibleInteger(Types, Size);
    if (Compatible) {
      if (auto It = SlotStoreTypes.find(Slot); It != SlotStoreTypes.end())
        Compatible = SlotCompatibleInteger(It->second, Size);
    }
    if (!Compatible) {
      CopyForward.erase(Slot);
      Analysis.DeadVars.erase(Slot);
    }
  }

  // A projected frame slot can only disappear when every remaining use reads
  // its value.  Taking the slot's address needs the actual C object and its
  // initializing store; substituting loads alone would otherwise leave an
  // uninitialized (or, before declaration recovery, undeclared) var_mXX.
  auto InvalidateName = [&](const std::string &Name) {
    CopyForward.erase(Name);
    Analysis.DeadVars.erase(Name);
  };
  std::function<void(const HighExpr &, bool)> FindEscapes;
  FindEscapes = [&](const HighExpr &Expr, bool IsMemoryAddress) {
    if (Expr.Kind == ExprKind::Addr && !Expr.Operands.empty() &&
        Expr.Operands[0]) {
      const HighExpr &Operand = *Expr.Operands[0];
      if (Operand.Kind == ExprKind::Load && !Operand.Operands.empty() &&
          Operand.Operands[0]) {
        if (auto Slot = namedFrameSlot(*Operand.Operands[0]))
          InvalidateName(*Slot);
      } else if (Operand.Kind == ExprKind::Var ||
                 Operand.Kind == ExprKind::Phi) {
        InvalidateName(varName(Operand.Var));
      }
      return;
    }
    if (auto Slot = namedFrameSlot(Expr)) {
      if (!IsMemoryAddress)
        InvalidateName(*Slot);
      return;
    }
    if (Expr.Kind == ExprKind::Load && !Expr.Operands.empty()) {
      if (Expr.Operands[0])
        FindEscapes(*Expr.Operands[0], true);
      for (size_t I = 1; I < Expr.Operands.size(); ++I)
        if (Expr.Operands[I])
          FindEscapes(*Expr.Operands[I], false);
      return;
    }
    if (Expr.Kind == ExprKind::Store && !Expr.Operands.empty()) {
      if (Expr.Operands[0])
        FindEscapes(*Expr.Operands[0], true);
      for (size_t I = 1; I < Expr.Operands.size(); ++I)
        if (Expr.Operands[I])
          FindEscapes(*Expr.Operands[I], false);
      return;
    }
    for (const ExprPtr &Operand : Expr.Operands)
      if (Operand)
        FindEscapes(*Operand, false);
  };
  walkStmts(Func.Body, [&](const HighStmt &Stmt) {
    if (Analysis.DeadStmts.count(&Stmt))
      return;
    if (Stmt.Kind == StmtKind::Assign && Stmt.Dst &&
        Stmt.Dst->Kind == ExprKind::Load && !Stmt.Dst->Operands.empty() &&
        Stmt.Dst->Operands[0])
      FindEscapes(*Stmt.Dst->Operands[0], true);
    if (Stmt.Val)
      FindEscapes(*Stmt.Val, false);
    if (Stmt.Cond)
      FindEscapes(*Stmt.Cond, false);
    if (Stmt.RetVal)
      FindEscapes(*Stmt.RetVal, false);
    if (Stmt.StoreAddr)
      FindEscapes(*Stmt.StoreAddr, true);
    if (Stmt.StoreVal)
      FindEscapes(*Stmt.StoreVal, false);
    if (Stmt.CallExpr)
      FindEscapes(*Stmt.CallExpr, false);
    if (Stmt.SwitchExpr)
      FindEscapes(*Stmt.SwitchExpr, false);
    for (const HighEHClause &Clause : Stmt.EHClauses)
      if (Clause.FilterValue)
        FindEscapes(*Clause.FilterValue, false);
  });
  // `if (p) v = member; else v = 0` is a join, not a copy. Other
  // multi-assigns (GS return PHI, unknown-only zeros) still forward.
  std::map<std::string, unsigned> Assigns;
  std::set<std::string> HasZero;
  std::set<std::string> FieldLike;
  std::vector<std::pair<std::string, std::string>> Copies;
  walkStmts(Func.Body, [&](const HighStmt &Stmt) {
    if (Stmt.Kind != StmtKind::Assign || !Stmt.Dst || !Stmt.Val)
      return;
    if (Stmt.Dst->Kind != ExprKind::Var && Stmt.Dst->Kind != ExprKind::Phi)
      return;
    const std::string Name = varName(Stmt.Dst->Var);
    if (Name.empty())
      return;
    ++Assigns[Name];
    const HighExpr *Val = peelIntegerViewOps(Stmt.Val.get());
    if (!Val)
      return;
    if (Val->Kind == ExprKind::Const && Val->ConstVal == 0)
      HasZero.insert(Name);
    if (Val->Kind == ExprKind::Load && !Val->Operands.empty() &&
        Val->Operands[0] && typedMemberAccess(*Val->Operands[0]))
      FieldLike.insert(Name);
    if (Val->Kind == ExprKind::Var || Val->Kind == ExprKind::Phi) {
      const std::string Src = varName(Val->Var);
      if (!Src.empty())
        Copies.emplace_back(Name, Src);
    }
  });
  bool Grew = true;
  while (Grew) {
    Grew = false;
    for (const auto &[Dest, Src] : Copies) {
      if (FieldLike.count(Src) && FieldLike.insert(Dest).second)
        Grew = true;
    }
  }
  JoinPhiNames.clear();
  for (const auto &[Name, Count] : Assigns)
    if (Count > 1 && HasZero.count(Name) && FieldLike.count(Name))
      JoinPhiNames.insert(Name);
  for (auto It = CopyForward.begin(); It != CopyForward.end();) {
    if (JoinPhiNames.count(It->first)) {
      Analysis.DeadVars.erase(It->first);
      It = CopyForward.erase(It);
    } else {
      ++It;
    }
  }
}

bool HighCWriter::samePeeledAddr(const HighExpr &A, const HighExpr &B) const {
  const HighExpr *PA = peelIntegerViewOps(&A);
  const HighExpr *PB = peelIntegerViewOps(&B);
  if (!PA)
    PA = &A;
  if (!PB)
    PB = &B;
  return PA->structuralEq(*PB);
}

const HighExpr *HighCWriter::asIncrementBase(const HighExpr &Val,
                                             int64_t &Delta) const {
  const HighExpr *E = peelIntegerViewOps(&Val);
  if (!E || E->Kind != ExprKind::BinOp || E->Operands.size() != 2 ||
      (E->Op != NdOp::INT_ADD && E->Op != NdOp::INT_SUB))
    return nullptr;
  const HighExpr *Lhs = peelIntegerViewOps(E->Operands[0].get());
  const HighExpr *Rhs = peelIntegerViewOps(E->Operands[1].get());
  if (!Lhs)
    Lhs = E->Operands[0].get();
  if (!Rhs)
    Rhs = E->Operands[1].get();
  if (!Lhs || !Rhs)
    return nullptr;
  const bool Minus = E->Op == NdOp::INT_SUB;
  const HighExpr *Base = nullptr;
  const HighExpr *Off = nullptr;
  if (Rhs->Kind == ExprKind::Const) {
    Base = Lhs;
    Off = Rhs;
  } else if (!Minus && Lhs->Kind == ExprKind::Const) {
    Base = Rhs;
    Off = Lhs;
  }
  if (!Base || !Off)
    return nullptr;
  uint16_t Size = Off->Type ? Off->Type->Size : (Val.Type ? Val.Type->Size : 4);
  if (Size == 0 || Size > 8)
    Size = 4;
  const unsigned Bits = static_cast<unsigned>(Size) * 8;
  const uint64_t Mask = Bits == 64 ? ~uint64_t{0} : ((uint64_t{1} << Bits) - 1);
  uint64_t Imm = Off->ConstVal & Mask;
  if (Bits < 64 && (Imm & (uint64_t{1} << (Bits - 1))))
    Delta = static_cast<int64_t>(Imm | ~Mask);
  else
    Delta = static_cast<int64_t>(Imm);
  if (Delta == 0 || Delta == std::numeric_limits<int64_t>::min())
    return nullptr;
  if (Minus)
    Delta = -Delta;
  const uint64_t Abs =
      Delta > 0 ? static_cast<uint64_t>(Delta) : static_cast<uint64_t>(-Delta);
  if (Abs > 0xFFFFu)
    return nullptr;
  return Base;
}

bool HighCWriter::incrementBaseMatchesAddr(const HighExpr &Base,
                                           const HighExpr &Addr) const {
  const HighExpr *B = peelIntegerViewOps(&Base);
  if (!B)
    B = &Base;
  if (B->Kind == ExprKind::Load && !B->Operands.empty() && B->Operands[0])
    return B->Operands[0]->structuralEq(Addr);
  if (B->Kind != ExprKind::Var && B->Kind != ExprKind::Phi)
    return false;
  auto MatchesLoad = [&](const HighExpr *E) {
    return E && E->Kind == ExprKind::Load && E->Type && B->Type &&
           E->Type->Size == B->Type->Size && !E->Operands.empty() &&
           E->Operands[0] && E->Operands[0]->structuralEq(Addr);
  };
  const std::string Name = varName(B->Var);
  auto It = ValueForward.find(Name);
  if (It != ValueForward.end() && It->second && MatchesLoad(It->second))
    return true;
  if (!CurrentFunc)
    return false;
  // Every increment store asks this; index the function's assignments once.
  if (!AssignedValuesIndexed) {
    AssignedValuesIndexed = true;
    walkStmts(CurrentFunc->Body, [&](const HighStmt &S) {
      if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val)
        return;
      if (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
        return;
      AssignedValuesByName[varName(S.Dst->Var)].push_back(S.Val.get());
    });
  }
  auto Assigned = AssignedValuesByName.find(Name);
  if (Assigned == AssignedValuesByName.end())
    return false;
  // A later reload (or a different arm of a join) can reuse the same
  // printed name. That does not establish a read of the destination
  // before this store. Keep the actual base when definitions disagree.
  return Assigned->second.size() == 1 && MatchesLoad(Assigned->second.front());
}

const HighExpr *HighCWriter::asAndWithConst(const HighExpr &Val,
                                            uint64_t &Mask) const {
  const HighExpr *E = peelIntegerViewOps(&Val);
  if (!E || E->Kind != ExprKind::BinOp || E->Op != NdOp::INT_AND ||
      E->Operands.size() != 2)
    return nullptr;
  const HighExpr *L = peelIntegerViewOps(E->Operands[0].get());
  const HighExpr *R = peelIntegerViewOps(E->Operands[1].get());
  if (!L)
    L = E->Operands[0].get();
  if (!R)
    R = E->Operands[1].get();
  if (R && R->Kind == ExprKind::Const) {
    Mask = R->ConstVal;
    return L;
  }
  if (L && L->Kind == ExprKind::Const) {
    Mask = L->ConstVal;
    return R;
  }
  return nullptr;
}

std::string HighCWriter::formatBitAndMask(uint64_t Mask, unsigned Size) const {
  // The stored mask carries at most 64 bits. A negative spelling would fill
  // the upper bits when C applies it to a wider destination.
  if (Size > sizeof(Mask))
    return "0x" + llvm::utohexstr(Mask);
  unsigned Bits = Size ? static_cast<unsigned>(Size) * 8 : 32;
  if (Bits > 64)
    Bits = 64;
  const uint64_t Width =
      Bits == 64 ? ~uint64_t(0) : ((uint64_t(1) << Bits) - 1);
  Mask &= Width;
  const uint64_t Cleared = (~Mask) & Width;
  if (Cleared && (Cleared & (Cleared - 1)) == 0 && Mask == (Width ^ Cleared))
    return "~0x" + llvm::utohexstr(Cleared);
  int64_t Signed = static_cast<int64_t>(Mask);
  if (Bits < 64 && (Mask & (uint64_t(1) << (Bits - 1))))
    Signed = static_cast<int64_t>(Mask | ~Width);
  return std::to_string(Signed);
}

std::string HighCWriter::formatInplaceAnd(const std::string &Dest,
                                          uint64_t Mask, unsigned Size) const {
  return Dest + " &= " + formatBitAndMask(Mask, Size);
}

bool HighCWriter::isInplaceAndStore(const HighStmt &S, uint64_t &Mask) const {
  if (S.Kind != StmtKind::Store || !S.StoreAddr || !S.StoreVal)
    return false;
  if (S.MemoryOrdering != NdMemoryOrdering::None ||
      S.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const HighExpr *Base = asAndWithConst(*S.StoreVal, Mask);
  if (!Base)
    return false;
  const HighExpr *P = peelIntegerViewOps(Base);
  if (!P)
    P = Base;
  if (P->Kind == ExprKind::Load && !P->Operands.empty() && P->Operands[0])
    return samePeeledAddr(*P->Operands[0], *S.StoreAddr);
  if (P->Kind == ExprKind::Var || P->Kind == ExprKind::Phi)
    if (auto Slot = namedFrameSlot(*S.StoreAddr))
      return copyForwardName(varName(P->Var)) == *Slot;
  return false;
}

bool HighCWriter::isInplaceAddStore(const HighStmt &S, int64_t &Delta) const {
  if (S.Kind != StmtKind::Store || !S.StoreAddr || !S.StoreVal)
    return false;
  if (S.MemoryOrdering != NdMemoryOrdering::None ||
      S.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const TypeRef &Ty = S.StoreVal->Type;
  // A signed compound assignment can overflow. It is safe to abbreviate a
  // signed IR update only when the actual displayed lvalue is an unsigned
  // field or named slot of the same width.
  if (!Ty || Ty->Kind != NdTypeKind::Int || Ty->IsEnum)
    return false;
  if (Ty->Size != 1 && Ty->Size != 2 && Ty->Size != 4 && Ty->Size != 8)
    return false;
  // A displayed field/slot may have a different signedness from its IR view.
  // Both load hiding and statement rendering must make the same decision.
  TypeRef DisplayType =
      typedMemberType(*S.StoreAddr, Ty->Size, Ty->accessClass());
  const auto Element =
      DisplayType ? std::nullopt
                  : declaredElement(*S.StoreAddr, Ty->Size, Ty->accessClass());
  if (Element)
    DisplayType = Element->Type;
  if (auto Disp = frameDisplacement(*S.StoreAddr)) {
    auto Slot = FrameSlots.find(*Disp);
    if (Slot != FrameSlots.end())
      DisplayType = Slot->second.Type;
  }
  if (DisplayType &&
      (DisplayType->Kind != NdTypeKind::Int || DisplayType->IsSigned ||
       DisplayType->IsEnum || DisplayType->Size != Ty->Size))
    return false;
  if (Ty->IsSigned &&
      (!DisplayType ||
       (!Element && !namedFrameSlot(*S.StoreAddr) &&
        !typedMemberAccess(*S.StoreAddr, Ty->Size,
                           /*EnterNestedAtZero=*/true, Ty->accessClass()))))
    return false;
  // Peeling a narrowing/widening view or a narrow signed immediate changes
  // the update's value. Only abbreviate an exact same-width arithmetic step.
  const auto *Arithmetic = peelIntegerViewOps(S.StoreVal.get());
  if (Arithmetic != S.StoreVal.get() || !Arithmetic->Type ||
      Arithmetic->Type->Size != Ty->Size || Arithmetic->Operands.size() != 2)
    return false;
  for (const auto &Operand : Arithmetic->Operands)
    if (!Operand || !Operand->Type || Operand->Type->Kind != NdTypeKind::Int ||
        Operand->Type->Size != Ty->Size ||
        peelIntegerViewOps(Operand.get()) != Operand.get())
      return false;
  const HighExpr *Base = asIncrementBase(*S.StoreVal, Delta);
  return Base && incrementBaseMatchesAddr(*Base, *S.StoreAddr);
}

bool HighCWriter::writeFrameRecordStore(
    const HighExpr &Addr, const TypeRef &Ty, const HighExpr &Value, int Indent,
    llvm::function_ref<std::string()> ValueText) {
  if (auto Member = frameRecordMember(Addr, Ty)) {
    emitIndent(Indent);
    OS << *Member << " = " << frameRecordStored(Ty, ValueText()) << ";\n";
    return true;
  }
  // A 16-byte integer at bytes a member holds, which no scalar of that width
  // may name at their alignment: one copy of its bytes from a fresh carrier
  // of its exact width, as writeMemoryStore makes.
  if (!Ty || Ty->Kind != NdTypeKind::Int || Ty->Size != 16)
    return false;
  const auto Bytes = frameRecordBytes(Addr, Ty->Size);
  if (!Bytes)
    return false;
  emitIndent(Indent);
  if (Value.Kind == ExprKind::Const && Value.ConstVal == 0)
    OS << "__builtin_memset(" << *Bytes << ", 0, 16);\n";
  else
    OS << "__builtin_memcpy(" << *Bytes << ", &(" << memoryTypeName(Ty) << "){"
       << ValueText() << "}, 16);\n";
  return true;
}

std::string HighCWriter::formatInplaceAdd(const TypeRef &Ty,
                                          const HighExpr &Addr, int64_t Delta) {
  if (Delta == 0 || Delta == std::numeric_limits<int64_t>::min())
    return {};
  const char *Op = Delta > 0 ? " += " : " -= ";
  const uint64_t Abs =
      Delta > 0 ? static_cast<uint64_t>(Delta) : static_cast<uint64_t>(-Delta);
  const std::string Imm = std::to_string(Abs);
  if (auto Member =
          typedMemberAccess(Addr, Ty ? Ty->Size : 0, /*EnterNestedAtZero=*/true,
                            Ty ? Ty->accessClass() : NdAccessClass::Unknown,
                            /*RenderChoice=*/nullptr, /*Store=*/true);
      Member && !namedFrameSlot(Addr))
    return *Member + Op + Imm;
  if (const auto Element =
          declaredIndexAccess(Addr, Ty ? Ty->Size : 0,
                              Ty ? Ty->accessClass() : NdAccessClass::Unknown))
    return Element->text() + Op + Imm;
  if (auto Slot = namedFrameSlot(Addr))
    return *Slot + Op + Imm;
  if (auto Member = frameRecordMember(Addr, Ty))
    return *Member + Op + Imm;
  if (!Ty)
    return {};
  return "*(" + accessTypeName(Ty) + " *)(" + memoryAddress(Addr) + ")" + Op +
         Imm;
}

void HighCWriter::hideIncrementOnlyLoads(const HighFunc &Func) {
  // Only a load whose variable is the base of some in-place add can be
  // hidden.  Find those names once rather than rescanning the body for every
  // load assignment.
  std::set<std::string> IncrementBaseNames;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (Analysis.DeadStmts.count(&S))
      return;
    int64_t Delta = 0;
    if (!isInplaceAddStore(S, Delta))
      return;
    const HighExpr *Base = asIncrementBase(*S.StoreVal, Delta);
    if (Base && (Base->Kind == ExprKind::Var || Base->Kind == ExprKind::Phi))
      IncrementBaseNames.insert(varName(Base->Var));
  });
  if (IncrementBaseNames.empty())
    return;
  // The uses and the in-place adds do not change as loads are hidden.  Read
  // them once; a load hidden below is not a later use because it is dead.
  std::map<std::string, std::vector<const HighStmt *>> UsesOf, AddsOf;
  // rawVarName is the string varName returns.  ReserveNames already recorded
  // every variable, so this walk does not write the source map again.
  struct VarNames {
    const HighCWriter *Writer;
    std::set<std::string> *Names;
    void visit(const HighExpr *N) const {
      if (!N)
        return;
      if (N->Kind == ExprKind::Var || N->Kind == ExprKind::Phi)
        if (std::string Name = Writer->rawVarName(N->Var); !Name.empty())
          Names->insert(std::move(Name));
      N->forEachChildExpr([&](const ExprPtr &C) { visit(C.get()); });
    }
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    std::set<std::string> Names;
    VarNames Collect{this, &Names};
    forEachRhsExprAndFilter(S,
                            [&](const ExprPtr &E) { Collect.visit(E.get()); });
    if (S.Kind == StmtKind::Assign && S.Dst)
      Collect.visit(S.Dst.get());
    for (const std::string &Name : Names)
      UsesOf[Name].push_back(&S);
    int64_t Delta = 0;
    if (!isInplaceAddStore(S, Delta))
      return;
    const HighExpr *Base = asIncrementBase(*S.StoreVal, Delta);
    if (!Base || (Base->Kind != ExprKind::Var && Base->Kind != ExprKind::Phi))
      return;
    const std::string Name = rawVarName(Base->Var);
    if (!Name.empty())
      AddsOf[Name].push_back(&S);
  });
  walkStmts(Func.Body, [&](const HighStmt &Assign) {
    if (Analysis.DeadStmts.count(&Assign))
      return;
    if (Assign.Kind != StmtKind::Assign || !Assign.Dst || !Assign.Val)
      return;
    if (Assign.Dst->Kind != ExprKind::Var && Assign.Dst->Kind != ExprKind::Phi)
      return;
    if (Assign.Val->Kind != ExprKind::Load || Assign.Val->Operands.empty() ||
        !Assign.Val->Operands[0])
      return;
    if (Assign.Val->MemoryOrdering != NdMemoryOrdering::None)
      return;
    const std::string Name = varName(Assign.Dst->Var);
    if (Name.empty() || isEmittedParamName(Name) ||
        !IncrementBaseNames.count(Name))
      return;
    unsigned IncrementStores = 0;
    std::vector<const HighStmt *> MatchingAdds;
    if (const auto Adds = AddsOf.find(Name); Adds != AddsOf.end())
      for (const HighStmt *S : Adds->second) {
        if (S == &Assign || Analysis.DeadStmts.count(S) || !S->StoreAddr)
          continue;
        if (!samePeeledAddr(*Assign.Val->Operands[0], *S->StoreAddr))
          continue;
        ++IncrementStores;
        MatchingAdds.push_back(S);
      }
    bool OtherUse = false;
    if (const auto Uses = UsesOf.find(Name); Uses != UsesOf.end())
      for (const HighStmt *S : Uses->second) {
        if (S == &Assign || Analysis.DeadStmts.count(S))
          continue;
        if (std::find(MatchingAdds.begin(), MatchingAdds.end(), S) !=
            MatchingAdds.end())
          continue;
        OtherUse = true;
        break;
      }
    if (!OtherUse && IncrementStores > 0) {
      Analysis.DeadStmts.insert(&Assign);
      Analysis.DeadVars.insert(Name);
    }
  });
}

void HighCWriter::hideBitClearSlotCopies(const HighFunc &Func) {
  auto SlotOfCopy = [&](const HighExpr &E) -> std::optional<std::string> {
    const HighExpr *P = peelIntegerViewOps(&E);
    if (!P)
      return std::nullopt;
    if (P->Kind == ExprKind::Load && !P->Operands.empty() && P->Operands[0] &&
        P->MemoryOrdering == NdMemoryOrdering::None)
      return namedFrameSlot(*P->Operands[0]);
    if (P->Kind != ExprKind::Var && P->Kind != ExprKind::Phi)
      return std::nullopt;
    const std::string N = varName(P->Var);
    for (const auto &[Disp, Slot] : FrameSlots)
      if (Slot.Name == N)
        return N;
    if (auto It = FrameAliases.find(N); It != FrameAliases.end())
      if (auto Slot = FrameSlots.find(It->second); Slot != FrameSlots.end())
        return Slot->second.Name;
    return std::nullopt;
  };
  auto AndBase = [&](const HighExpr &Val) -> const HighExpr * {
    const HighExpr *E = peelIntegerViewOps(&Val);
    if (!E || E->Kind != ExprKind::BinOp || E->Op != NdOp::INT_AND ||
        E->Operands.size() != 2)
      return nullptr;
    const HighExpr *L = peelIntegerViewOps(E->Operands[0].get());
    const HighExpr *R = peelIntegerViewOps(E->Operands[1].get());
    if (!L)
      L = E->Operands[0].get();
    if (!R)
      R = E->Operands[1].get();
    if (R && R->Kind == ExprKind::Const)
      return L;
    if (L && L->Kind == ExprKind::Const)
      return R;
    return nullptr;
  };
  // Whether a statement is hidden does not change until a copy is hidden
  // or this walk enters a handler.  Remember it: each assignment otherwise
  // asks again for every statement in its block.
  std::unordered_map<const HighStmt *, bool> Hidden;
  int HiddenFlags = -1;
  auto HiddenNow = [&](const HighStmt &S) {
    const int Flags = (InEHClauseBody ? 1 : 0) | (InCxxCleanupBody ? 2 : 0);
    if (Flags != HiddenFlags) {
      Hidden.clear();
      HiddenFlags = Flags;
    }
    if (Analysis.DeadStmts.count(&S))
      return true;
    if (const auto It = Hidden.find(&S); It != Hidden.end())
      return It->second;
    const bool Result = stmtHiddenFromC(S);
    Hidden.emplace(&S, Result);
    return Result;
  };
  auto ForgetHidden = [&] {
    Hidden.clear();
    HiddenFlags = -1;
  };
  std::function<void(const std::vector<HighStmt> &, bool)> Walk;
  Walk = [&](const std::vector<HighStmt> &Stmts, bool Handler) {
    const bool SavedHandler = InEHClauseBody;
    const bool SavedCleanup = InCxxCleanupBody;
    InEHClauseBody = Handler;
    if (Handler)
      InCxxCleanupBody = true;
    // The uses of a name, and which stores clear a slot with that name, do
    // not change as copies are hidden.  Hiding only changes which of those
    // statements still count.  Reading them once keeps a large block from
    // renaming every variable once per assignment.
    struct VarNames {
      const HighCWriter *Writer;
      std::set<std::string> *Names;
      void visit(const HighExpr *N) const {
        if (!N)
          return;
        if (N->Kind == ExprKind::Var || N->Kind == ExprKind::Phi)
          if (std::string Name = Writer->rawVarName(N->Var); !Name.empty())
            Names->insert(std::move(Name));
        N->forEachChildExpr([&](const ExprPtr &C) { visit(C.get()); });
      }
    };
    struct ClearSite {
      const HighStmt *Stmt = nullptr;
      std::string BaseVar;
      std::optional<std::string> BaseSlot;
    };
    std::unordered_map<std::string, std::vector<const HighStmt *>> UsesOf;
    std::unordered_map<std::string, std::vector<ClearSite>> ClearsByDest;
    for (const HighStmt &S : Stmts) {
      std::set<std::string> Names;
      VarNames Collect{this, &Names};
      forEachRhsExprAndFilter(
          S, [&](const ExprPtr &E) { Collect.visit(E.get()); });
      if (S.Kind == StmtKind::Assign && S.Dst)
        Collect.visit(S.Dst.get());
      for (const std::string &Name : Names)
        UsesOf[Name].push_back(&S);
      const HighExpr *Val = nullptr;
      std::optional<std::string> Dest;
      if (S.Kind == StmtKind::Store && S.StoreAddr && S.StoreVal) {
        Dest = namedFrameSlot(*S.StoreAddr);
        Val = S.StoreVal.get();
      } else if (S.Kind == StmtKind::Assign && S.Dst && S.Val) {
        if (S.Dst->Kind == ExprKind::Load && !S.Dst->Operands.empty() &&
            S.Dst->Operands[0])
          Dest = namedFrameSlot(*S.Dst->Operands[0]);
        else if (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi)
          Dest = varName(S.Dst->Var);
        Val = S.Val.get();
      }
      if (!Val || !Dest)
        continue;
      const HighExpr *Base = AndBase(*Val);
      if (!Base)
        continue;
      ClearSite Site;
      Site.Stmt = &S;
      if (Base->Kind == ExprKind::Var || Base->Kind == ExprKind::Phi)
        Site.BaseVar = varName(Base->Var);
      Site.BaseSlot = SlotOfCopy(*Base);
      if (Site.BaseVar.empty() && !Site.BaseSlot)
        continue;
      ClearsByDest[*Dest].push_back(std::move(Site));
    }
    for (const HighStmt &Assign : Stmts) {
      if (!Analysis.DeadStmts.count(&Assign) &&
          Assign.Kind == StmtKind::Assign && Assign.Dst && Assign.Val &&
          (Assign.Dst->Kind == ExprKind::Var ||
           Assign.Dst->Kind == ExprKind::Phi)) {
        const auto Slot = SlotOfCopy(*Assign.Val);
        const std::string Name = varName(Assign.Dst->Var);
        if (Slot && !Name.empty() && Name != *Slot &&
            !isEmittedParamName(Name)) {
          unsigned Clears = 0;
          std::unordered_set<const HighStmt *> ClearStmts;
          if (const auto It = ClearsByDest.find(*Slot);
              It != ClearsByDest.end())
            for (const ClearSite &Site : It->second) {
              if (Site.Stmt == &Assign || HiddenNow(*Site.Stmt))
                continue;
              if (Site.BaseVar == Name ||
                  (Site.BaseSlot && *Site.BaseSlot == *Slot)) {
                ++Clears;
                ClearStmts.insert(Site.Stmt);
              }
            }
          bool OtherUse = false;
          if (const auto It = UsesOf.find(Name); It != UsesOf.end())
            for (const HighStmt *S : It->second) {
              if (S == &Assign || HiddenNow(*S) || ClearStmts.count(S))
                continue;
              OtherUse = true;
              break;
            }
          if (!OtherUse && Clears > 0) {
            Analysis.DeadStmts.insert(&Assign);
            Analysis.DeadVars.insert(Name);
            CopyForward[Name] = *Slot;
            // Hiding a copy changes which later statements are hidden.
            ForgetHidden();
          }
        }
      }
      Walk(Assign.Body, Handler);
      Walk(Assign.ElseBody, Handler);
      Walk(Assign.DefaultBody, Handler);
      for (const auto &Case : Assign.Cases)
        Walk(Case.Body, Handler);
      for (const auto &Clause : Assign.EHClauseBodies)
        Walk(Clause, true);
    }
    InEHClauseBody = SavedHandler;
    InCxxCleanupBody = SavedCleanup;
  };
  Walk(Func.Body, false);
}

std::optional<std::string>
HighCWriter::incomingHomeParamName(int64_t Disp) const {
  if (Opts.TheArch != Arch::X64 || !CurrentFunc)
    return std::nullopt;
  if (Disp != 8 && Disp != 16 && Disp != 24 && Disp != 32)
    return std::nullopt;
  const bool MemberThis =
      !CurrentFunc->Params.empty() && CurrentFunc->Params[0].Name == "this";
  if (!IndirectReturnName.empty()) {
    if (Disp == 16 && MemberThis)
      return IndirectReturnName;
    if (Disp == 8)
      return MemberThis ? std::string("this") : IndirectReturnName;
  }
  if (Dbg) {
    if (const auto &FS = resolvedFunction(*CurrentFunc);
        FS && isMsvcIndirectReturn(FS->ReturnType, Opts.TheArch, Opts.Format)) {
      if (isWin64MemberIndirectReturn(*FS)) {
        if (Disp == 8)
          return std::string("this");
        if (Disp == 16)
          return std::string("result");
      } else if (Disp == 8)
        return std::string("result");
    }
  }
  return std::nullopt;
}

std::optional<std::string>
HighCWriter::namedSlotLoadDisplay(const HighExpr &E, bool *ReadLowBytes) const {
  const HighExpr *P = peelIntegerViewOps(&E);
  if (!P)
    return std::nullopt;
  if (P->Kind != ExprKind::Load || P->Operands.empty() || !P->Operands[0] ||
      P->MemoryOrdering != NdMemoryOrdering::None)
    return std::nullopt;
  const auto Disp = frameDisplacement(*P->Operands[0]);
  if (!Disp)
    return std::nullopt;
  const auto It = FrameSlots.find(*Disp);
  if (It == FrameSlots.end())
    return std::nullopt;
  const NamedFrameSlot &Slot = It->second;
  const std::string &Name = Slot.Interior.empty() ? Slot.Name : Slot.Interior;
  const bool Synthetic = llvm::StringRef(Name).starts_with("var_");
  if (auto Home = incomingHomeParamName(*Disp))
    if (Synthetic || Name == *Home)
      return *Home;
  const uint16_t Access = P->Type ? P->Type->Size : 0;
  const TypeRef &Ty = Slot.Type;
  // Synthetic `var_10` / `var_mN` homes are pointer-sized leftovers, not
  // CStringT objects. Only a source/PDB slot name may project offset-0.
  if (Access && !Synthetic && Ty && Ty->Kind == NdTypeKind::Struct &&
      !Ty->IsEnum && Ty->Size >= Access)
    if (auto Field = Ty->displayFieldNameAt(0, Access))
      return Name + "." + *Field;
  // A byte test of a word spill observes the addressed byte, not the truth
  // value of the whole local. Use the same subobject view as a narrow store.
  if (Access && Ty && Access < Ty->Size && P->Type->Kind == NdTypeKind::Int) {
    // A standalone integer local filled only by full-word stores (e.g.
    // a processor-pushed CS or SS) already holds the requested low bytes.
    // Only a value reader can apply the conversion. Never forward this
    // as a whole-slot copy, or widen a memory access to a shared slot.
    if (ReadLowBytes && Synthetic && Ty->Kind == NdTypeKind::Int &&
        !Ty->IsEnum && Ty->Size <= 8 &&
        (Access == 1 || Access == 2 || Access == 4) && !P->Type->IsEnum &&
        Slot.MinStoreSize == Ty->Size && !Slot.AddressTaken &&
        Slot.Interior.empty() && !Slot.RegionBytes &&
        archLittleEndian(Opts.TheArch)) {
      *ReadLowBytes = true;
      return Name;
    }
    return namedFrameSlot(*P->Operands[0], P->Type);
  }
  return copyForwardName(Name);
}

void HighCWriter::hideCleanupSlotCopyIntoCall(const HighFunc &Func) {
  auto UsesName = [&](const HighExpr *E, const std::string &Name) -> bool {
    std::function<bool(const HighExpr *)> Walk = [&](const HighExpr *N) {
      if (!N)
        return false;
      if ((N->Kind == ExprKind::Var || N->Kind == ExprKind::Phi) &&
          varName(N->Var) == Name)
        return true;
      bool Hit = false;
      N->forEachChildExpr([&](const ExprPtr &C) {
        if (Walk(C.get()))
          Hit = true;
      });
      return Hit;
    };
    return Walk(E);
  };
  auto CallThis = [&](const HighStmt &S) -> const HighExpr * {
    const HighExpr *Call = nullptr;
    if (S.Kind == StmtKind::Call && S.CallExpr)
      Call = S.CallExpr.get();
    else if (S.Val && S.Val->Kind == ExprKind::Call)
      Call = S.Val.get();
    if (!Call || Call->Operands.empty())
      return nullptr;
    return Call->Operands[0].get();
  };

  std::function<void(const std::vector<HighStmt> &, bool)> Walk;
  Walk = [&](const std::vector<HighStmt> &Stmts, bool Handler) {
    const bool SavedHandler = InEHClauseBody;
    const bool SavedCleanup = InCxxCleanupBody;
    InEHClauseBody = Handler;
    if (Handler)
      InCxxCleanupBody = true;
    for (const HighStmt &Assign : Stmts) {
      if (Handler && !Analysis.DeadStmts.count(&Assign) &&
          Assign.Kind == StmtKind::Assign && Assign.Dst && Assign.Val &&
          (Assign.Dst->Kind == ExprKind::Var ||
           Assign.Dst->Kind == ExprKind::Phi)) {
        const std::string Name = varName(Assign.Dst->Var);
        if (auto Src = namedSlotLoadDisplay(*Assign.Val);
            Src && !Name.empty() && Name != *Src && !isEmittedParamName(Name)) {
          unsigned CallUses = 0;
          bool OtherUse = false;
          for (const HighStmt &S : Stmts) {
            if (&S == &Assign || Analysis.DeadStmts.count(&S) ||
                stmtHiddenFromC(S))
              continue;
            if (const HighExpr *This = CallThis(S);
                This &&
                (This->Kind == ExprKind::Var || This->Kind == ExprKind::Phi) &&
                varName(This->Var) == Name) {
              ++CallUses;
              continue;
            }
            bool Hit = false;
            forEachRhsExprAndFilter(S, [&](const ExprPtr &E) {
              if (UsesName(E.get(), Name))
                Hit = true;
            });
            if (S.Kind == StmtKind::Assign && S.Dst &&
                UsesName(S.Dst.get(), Name))
              Hit = true;
            if (Hit)
              OtherUse = true;
          }
          if (!OtherUse && CallUses > 0) {
            Analysis.DeadStmts.insert(&Assign);
            Analysis.DeadVars.insert(Name);
            CopyForward[Name] = *Src;
          }
        }
      }
      Walk(Assign.Body, Handler);
      Walk(Assign.ElseBody, Handler);
      Walk(Assign.DefaultBody, Handler);
      for (const auto &Case : Assign.Cases)
        Walk(Case.Body, Handler);
      for (const auto &Clause : Assign.EHClauseBodies)
        Walk(Clause, true);
    }
    InEHClauseBody = SavedHandler;
    InCxxCleanupBody = SavedCleanup;
  };
  Walk(Func.Body, false);
}

void HighCWriter::visitUnreadFrameWrites(
    const HighFunc &Func,
    llvm::function_ref<bool(const std::string &)> Observed,
    llvm::function_ref<void(const UnreadFrameWrite &)> Visit) {
  if (FrameSlots.empty())
    return;
  const llvm::SaveAndRestore<bool> InBody(InEHClauseBody, false);
  auto Check = [&](const HighStmt &S) {
    const HighExpr *Addr = nullptr;
    const HighExpr *Val = nullptr;
    if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Load &&
        !S.Dst->Operands.empty()) {
      Addr = S.Dst->Operands[0].get();
      Val = S.Val.get();
    } else if (S.Kind == StmtKind::Store) {
      Addr = S.StoreAddr.get();
      Val = S.StoreVal.get();
    }
    if (!Addr || !Val || S.MemoryOrdering != NdMemoryOrdering::None ||
        S.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Analysis.DeadStmts.count(&S))
      return;
    const auto Name = namedFrameSlot(*Addr);
    if (!Name || Observed(*Name))
      return;
    // On an assignment the load-shaped destination carries the write's
    // order and address space. Its address can itself have effects.
    const HighExpr &Destination = S.Kind == StmtKind::Assign ? *S.Dst : *Addr;
    if (highCExpressionHasEffect(Destination) || highCExpressionHasEffect(*Val))
      return;
    const auto Begin = frameDisplacement(*Addr);
    if (!Begin)
      return;
    uint16_t Size = Val->Type ? Val->Type->Size : 0;
    if (auto It = FrameSlots.find(*Begin);
        It != FrameSlots.end() && It->second.Type)
      Size = std::max(Size, It->second.Type->Size);
    int64_t End;
    if (llvm::AddOverflow(*Begin, static_cast<int64_t>(Size ? Size : 1), End))
      return;
    for (const auto &[Offset, Slot] : FrameSlots) {
      if (Offset >= End || !Observed(Slot.Name))
        continue;
      const uint16_t Width = Slot.Type ? Slot.Type->Size : 0;
      int64_t OtherEnd;
      if (llvm::AddOverflow(Offset, static_cast<int64_t>(Width ? Width : 1),
                            OtherEnd) ||
          *Begin < OtherEnd)
        return;
    }
    Visit({S, *Addr, *Val, *Name, *Begin});
  };
  // A catch or cleanup funclet can store the parent result through its
  // establisher frame. Observe its reads but never elide those writes.
  auto Walk = [&](auto &&Self, const std::vector<HighStmt> &Stmts) -> void {
    for (const HighStmt &S : Stmts) {
      Check(S);
      Self(Self, S.Body);
      Self(Self, S.ElseBody);
      for (const auto &C : S.Cases)
        Self(Self, C.Body);
      Self(Self, S.DefaultBody);
    }
  };
  Walk(Walk, Func.Body);
}

void HighCWriter::hideUnusedFrameSlotWrites(const HighFunc &Func) {
  if (FrameSlots.empty())
    return;

  // A shared address can also escape as a value, and a handler may
  // interpret the same register relative to its parent's frame.
  struct Uses {
    HighExprSet Values;
    HighExprSet Addresses;
  };
  Uses Body, Handler;
  std::set<std::string> Observed;
  llvm::SmallVector<std::pair<const HighExpr *, bool>> Pending;
  auto NoteUse = [&](const HighExpr &E) {
    Uses &Seen = InEHClauseBody ? Handler : Body;
    Pending.emplace_back(&E, false);
    while (!Pending.empty()) {
      const auto [Node, AsAddress] = Pending.pop_back_val();
      if (!(AsAddress ? Seen.Addresses : Seen.Values).insert(Node).second)
        continue;
      const HighExpr &N = *Node;
      if (N.Kind == ExprKind::Load && !N.Operands.empty() && N.Operands[0]) {
        if (auto Slot = namedFrameSlot(*N.Operands[0]))
          Observed.insert(*Slot);
        Pending.emplace_back(N.Operands[0].get(), true);
        continue;
      }
      if (N.Kind == ExprKind::Addr && !N.Operands.empty() && N.Operands[0]) {
        Pending.emplace_back(N.Operands[0].get(), false);
        continue;
      }
      if (!AsAddress) {
        if (auto Slot = namedFrameSlot(N))
          Observed.insert(*Slot);
      }
      for (const ExprPtr &Op : N.Operands)
        if (Op)
          Pending.emplace_back(Op.get(), AsAddress);
      // An indirect call reads its target as a value.
      if (N.IndirectTarget)
        Pending.emplace_back(N.IndirectTarget.get(), false);
    }
  };

  std::function<void(const std::vector<HighStmt> &, bool)> Observe;
  Observe = [&](const std::vector<HighStmt> &Stmts, bool InHandler) {
    const bool Saved = InEHClauseBody;
    InEHClauseBody = InHandler;
    for (const HighStmt &S : Stmts) {
      if (Analysis.DeadStmts.count(&S) && S.Kind == StmtKind::Store &&
          S.StoreVal) {
        // A forwarded store is omitted, but its value may still mention a
        // later unsubstituted slot load. Keep that producer visible.
        NoteUse(*S.StoreVal);
      } else if (!Analysis.DeadStmts.count(&S) && !stmtHiddenFromC(S)) {
        if (S.Kind == StmtKind::Assign && S.Dst &&
            S.Dst->Kind == ExprKind::Load && !S.Dst->Operands.empty() &&
            S.Dst->Operands[0]) {
          if (!namedFrameSlot(*S.Dst->Operands[0]))
            NoteUse(*S.Dst->Operands[0]);
          if (S.Val)
            NoteUse(*S.Val);
        } else if (S.Kind == StmtKind::Store) {
          if (S.StoreAddr && !namedFrameSlot(*S.StoreAddr))
            NoteUse(*S.StoreAddr);
          if (S.StoreVal)
            NoteUse(*S.StoreVal);
        } else {
          if (S.Dst)
            NoteUse(*S.Dst);
          // A filter folded into its `__except` reads the slots it names.
          forEachRhsExprAndFilter(S, [&](const ExprPtr &E) {
            if (E)
              NoteUse(*E);
          });
        }
      }
      Observe(S.Body, InHandler);
      Observe(S.ElseBody, InHandler);
      for (const auto &C : S.Cases)
        Observe(C.Body, InHandler);
      Observe(S.DefaultBody, InHandler);
      for (const auto &ClauseBody : S.EHClauseBodies)
        Observe(ClauseBody, true);
    }
    InEHClauseBody = Saved;
  };
  Observe(Func.Body, false);

  visitUnreadFrameWrites(
      Func, [&](const std::string &Name) { return Observed.count(Name); },
      [&](const UnreadFrameWrite &Write) {
        // Taking the address of the first record may expose its next
        // same-size sibling as well. Keep the sibling's value assignment.
        const HighExpr *Inner = unwrapIntegerView(&Write.Value);
        if (!Inner)
          Inner = &Write.Value;
        if (Inner->Kind == ExprKind::Var || Inner->Kind == ExprKind::Phi ||
            Inner->Kind == ExprKind::Load) {
          for (const auto &[Offset, Slot] : FrameSlots) {
            if (!Slot.AddressTaken || !Observed.count(Slot.Name) ||
                !Slot.Type || Slot.Type->Size < 8)
              continue;
            int64_t Next;
            if (llvm::AddOverflow(Offset, static_cast<int64_t>(Slot.Type->Size),
                                  Next) ||
                Next == Write.Offset)
              return;
          }
        }
        Analysis.DeadStmts.insert(&Write.Stmt);
      });
}

void HighCWriter::collectGotoTargets(const std::vector<HighStmt> &Stmts,
                                     bool TryBody) {
  // A try body's trailing goto that is not printed needs no label.
  const size_t End =
      TryBody
          ? printedTryBodyEnd(
                [this](const HighStmt &Stmt) { return stmtHiddenFromC(Stmt); },
                [this](const HighStmt &Exit) {
                  return isFallthroughTryExit(Exit);
                },
                Stmts)
          : Stmts.size();
  for (size_t I = 0; I < Stmts.size(); ++I) {
    const HighStmt &S = Stmts[I];
    if (S.Kind == StmtKind::Goto && !S.LeavesTry && I < End &&
        S.GotoTarget != 0 && S.GotoTarget != InvalidVA)
      GotoTargets.insert(S.GotoTarget);
    const bool IsTry = S.Kind == StmtKind::SEHTry ||
                       S.Kind == StmtKind::CxxTry ||
                       S.Kind == StmtKind::ItaniumTry;
    collectGotoTargets(S.Body, IsTry);
    collectGotoTargets(S.ElseBody, false);
    for (auto &C : S.Cases)
      collectGotoTargets(C.Body, false);
    collectGotoTargets(S.DefaultBody, false);
    for (const auto &ClauseBody : S.EHClauseBodies)
      collectGotoTargets(ClauseBody, hasFallthroughExceptClause(S));
  }
}

} // namespace neverd

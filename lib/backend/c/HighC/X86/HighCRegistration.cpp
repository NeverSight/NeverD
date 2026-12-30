//===- HighCRegistration.cpp - PE32 runtime entry inputs -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../COFFSEHTransfer.h"
#include "../HighCWriter.h"
#include "HighCWindowsStartup.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighExprEvaluation.h"
#include "neverd/ir/high/X86/X86RegistrationFrame.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/ErrorHandling.h"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

void HighCWriter::writeRegistrationAnnotation(const HighFunc &Func,
                                              int Indent) {
  if (!Func.ExceptionMetadata || !Func.ExceptionMetadata->Registration)
    return;
  const auto &Chain = *Func.ExceptionMetadata->Registration;
  emitIndent(Indent);
  OS << " * registration.handler=0x" << llvm::utohexstr(Chain.HandlerVA)
     << ", scope_table=0x" << llvm::utohexstr(Chain.ScopeTableVA);
  if (Chain.RegistrationOffset)
    OS << ", frame_offset=" << *Chain.RegistrationOffset;
  if (Chain.TryLevelOffset)
    OS << ", try_level_offset=" << *Chain.TryLevelOffset;
  if (Chain.SeededTryLevel)
    OS << ", entry_level=" << *Chain.SeededTryLevel;
  OS << ", install=0x" << llvm::utohexstr(Chain.ChainInstallVA) << ", remove=0x"
     << llvm::utohexstr(Chain.ChainRemoveVA) << "\n";
  for (size_t I = 0; I < Chain.Scopes.size(); ++I) {
    const auto &Scope = Chain.Scopes[I];
    emitIndent(Indent);
    OS << " * registration.scope[" << I
       << "]: " << (Scope.IsFinally ? "finally" : "except")
       << ", enclosing=" << Scope.EnclosingLevel << ", filter=0x"
       << llvm::utohexstr(Scope.FilterVA) << ", handler=0x"
       << llvm::utohexstr(Scope.HandlerVA) << "\n";
  }
  for (size_t I = 0; I < Chain.TryLevelStores.size(); ++I) {
    const auto &Store = Chain.TryLevelStores[I];
    emitIndent(Indent);
    OS << " * registration.state_store[" << I << "]: store=0x"
       << llvm::utohexstr(Store.StoreVA) << ", end=0x"
       << llvm::utohexstr(Store.EndVA) << ", level=" << Store.Level
       << ", width=" << unsigned(Store.Width) << "\n";
  }
  if (Chain.HasSecurityCookies) {
    emitIndent(Indent);
    OS << " * registration.cookies: magic=0x"
       << llvm::utohexstr(Chain.ScopeTableMagic)
       << ", gs=" << Chain.GSCookieOffset
       << ", gs_xor=" << Chain.GSCookieXOROffset
       << ", eh=" << Chain.EHCookieOffset
       << ", eh_xor=" << Chain.EHCookieXOROffset << "\n";
  }
}

bool HighCWriter::isNativeRegistrationCleanup(const HighStmt &Stmt,
                                              size_t I) const {
  if (Opts.TheArch != Arch::X86 || !CurrentFunc ||
      !CurrentFunc->ExceptionMetadata ||
      !CurrentFunc->ExceptionMetadata->Registration ||
      !CurrentFunc->ExceptionMetadata->Cxx || I >= Stmt.EHClauses.size() ||
      I >= Stmt.EHClauseBodies.size() || !Stmt.EHClauseBodies[I].empty())
    return false;
  const auto &Clause = Stmt.EHClauses[I];
  const auto &Actions = CurrentFunc->ExceptionMetadata->Cxx->UnwindMap;
  return Clause.Kind == HighEHClauseKind::CxxCleanup && Clause.State >= 0 &&
         size_t(Clause.State) < Actions.size() && Clause.FilterOrActionVA &&
         Actions[Clause.State].ActionVA == Clause.FilterOrActionVA;
}

bool HighCWriter::writeRegistrationCleanup(const HighStmt &Stmt, size_t I,
                                           int Indent) {
  if (!isNativeRegistrationCleanup(Stmt, I))
    return false;
  const auto &Clause = Stmt.EHClauses[I];
  const auto &Actions = CurrentFunc->ExceptionMetadata->Cxx->UnwindMap;
  // This out-of-line relay retains its native frame ABI. An empty cleanup
  // handler would hide the executable action and invent source syntax.
  OS << '\n';
  emitIndent(Indent);
  OS << "/* Native x86 cleanup @ 0x" << llvm::utohexstr(Clause.FilterOrActionVA)
     << "; state=" << Clause.State
     << ", to-state=" << Actions[Clause.State].ToState
     << ", object-offset=" << Clause.UnwindObjectOffset << " */\n";
  return true;
}

bool HighCWriter::preservesRegistrationMemory(const HighFunc &Func) {
  // Named affine stack slots can hide a complete FS:[0] link/unlink chain.
  // An aligned frame still uses explicit byte addresses: keep its FS reads
  // and writes too, or a visible node store can name a hidden definition.
  return Func.ExceptionMetadata && Func.ExceptionMetadata->Registration &&
         Func.ExceptionMetadata->Registration->RealignedFrame.has_value();
}

bool HighCWriter::hidesRegistrationMemory(const HighFunc &Func) {
  return Func.ExceptionMetadata &&
         !exceptionEncodingIsOutsideWindows(Func.ExceptionMetadata->Encoding) &&
         !preservesRegistrationMemory(Func);
}

bool HighCWriter::isRegistrationMaintenance(const HighStmt &Stmt) const {
  return Opts.TheArch == Arch::X86 && CurrentFunc &&
         hidesRegistrationMemory(*CurrentFunc) &&
         RegistrationStatements.count(&Stmt);
}

void HighCWriter::collectRegistrationStatements(const HighFunc &Func) {
  RegistrationStatements.clear();
  if (Opts.TheArch != Arch::X86 || !hidesRegistrationMemory(Func))
    return;

  // The compiler can spill the link from fs:[0] to the registration
  // record and reload it on every exit. Only the copies used exclusively
  // by this chain disappear. A filter can read a copy too.
  const auto Name = [](const HighExpr *E) -> std::optional<VarKey> {
    if (!E || (E->Kind != ExprKind::Var && E->Kind != ExprKind::Phi) ||
        E->Var.Id < 0)
      return std::nullopt;
    return varKey(E->Var);
  };
  const unsigned Width = getTargetRegInfo(Arch::X86).PointerSize;
  const auto Slot = [&](const HighExpr *Addr) -> std::optional<int64_t> {
    if (!Addr || FrameAddressEscapes)
      return std::nullopt;
    const auto At = frameDisplacement(*Addr);
    if (!At)
      return std::nullopt;
    const auto It = FrameSlots.find(*At);
    if (It == FrameSlots.end())
      return std::nullopt;
    const NamedFrameSlot &S = It->second;
    if (!S.Type || S.Type->Size != Width || S.AddressTaken || S.Chosen ||
        S.FilterWrites || S.RegionBytes || !S.Outer.empty() ||
        !S.Interior.empty())
      return std::nullopt;
    return At;
  };
  const auto Loaded = [&](const HighExpr &E) -> std::optional<int64_t> {
    if (E.Kind != ExprKind::Load || E.Operands.size() != 1 ||
        E.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return std::nullopt;
    return Slot(E.Operands[0].get());
  };

  VarKeyMap<unsigned> Uses, Definitions;
  VarKeyMap<const HighStmt *> Links;
  std::map<int64_t, unsigned> Reads;
  bool CapturesRegistration = false;
  const auto Observe = [&](auto &&Self, const HighExpr &E) -> void {
    // _setjmp3 saves the head of the registration list. In a C++ frame,
    // __CxxLongjmpUnwind subsequently reads the saved node and its live
    // state. No source __try constructs a replacement node for this call.
    if (!CapturesRegistration && E.Kind == ExprKind::Call &&
        !E.IsIndirectCall && Func.ExceptionMetadata->Cxx &&
        Func.ExceptionMetadata->Registration && Opts.Image &&
        c_stub::isRegistrationImportThunk(*Opts.Image, E.CallAddr, "_setjmp3"))
      CapturesRegistration = true;
    if (auto Key = Name(&E))
      ++Uses[*Key];
    if (auto At = Loaded(E))
      ++Reads[*At];
    E.forEachChildExpr([&](const ExprPtr &Child) { Self(Self, *Child); });
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    const bool Restore = writesX86RegistrationList(S);
    if (Restore)
      RegistrationStatements.insert(&S);
    if (S.Kind == StmtKind::Assign)
      if (const auto Key = Name(S.Dst.get())) {
        ++Definitions[*Key];
        if (S.Val && readsX86RegistrationList(*S.Val))
          Links[*Key] = &S;
      }
    forEachExprAndFilter(S, [&](const ExprPtr &E) {
      if (!E || (&E == &S.Dst && Name(E.get())))
        return;
      // Only the actual restored word can be omitted. An operation
      // computing that word still reads every value it takes.
      if (Restore && (&E == &S.StoreVal || &E == &S.Val) && Name(E.get()))
        return;
      Observe(Observe, *E);
    });
  });

  if (CapturesRegistration) {
    RegistrationStatements.clear();
    return;
  }

  // A matched restore may itself go through a temporary. A second use
  // of that temporary keeps the slot and the read that initialized it.
  std::map<int64_t, std::vector<const HighStmt *>> Restores;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    const HighExpr *Read =
        S.Kind == StmtKind::Store ? S.StoreVal.get() : S.Val.get();
    if (!Read || !Read->Type || Read->Type->Size != Width ||
        Read->MemoryOrdering != NdMemoryOrdering::None)
      return;
    const auto At = Loaded(*Read);
    if (!At)
      return;
    const auto Dst = Name(S.Dst.get());
    if (writesX86RegistrationList(S) || (S.Kind == StmtKind::Assign && Dst &&
                                         Definitions[*Dst] == 1 && !Uses[*Dst]))
      Restores[*At].push_back(&S);
  });
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.MemoryOrdering != NdMemoryOrdering::None || S.ObservedStore ||
        S.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return;
    const HighExpr *Addr = nullptr;
    const HighExpr *Value = nullptr;
    if (S.Kind == StmtKind::Store) {
      Addr = S.StoreAddr.get();
      Value = S.StoreVal.get();
    } else if (S.Kind == StmtKind::Assign && S.Dst &&
               S.Dst->Kind == ExprKind::Load && S.Dst->Operands.size() == 1 &&
               S.Dst->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
               S.Dst->MemoryOrdering == NdMemoryOrdering::None) {
      Addr = S.Dst->Operands[0].get();
      Value = S.Val.get();
    }
    if (!Value || !Value->Type || Value->Type->Size != Width)
      return;
    const auto At = Slot(Addr);
    if (!At || !Reads[*At] || Restores[*At].size() != Reads[*At])
      return;
    if (const auto Key = Name(Value)) {
      if (!Links.count(*Key) || Definitions[*Key] != 1 || !Uses[*Key])
        return;
      --Uses[*Key];
    } else if (!readsX86RegistrationList(*Value))
      return;
    RegistrationStatements.insert(&S);
    RegistrationStatements.insert(Restores[*At].begin(), Restores[*At].end());
  });
  for (const auto &[Key, Read] : Links)
    if (Definitions[Key] == 1 && !Uses[Key])
      RegistrationStatements.insert(Read);
}

bool HighCWriter::isEmbeddedRegistrationCallback(const HighStmt &Stmt,
                                                 size_t I) const {
  if (Opts.TheArch != Arch::X86 || !CurrentFunc ||
      !CurrentFunc->ExceptionMetadata ||
      !CurrentFunc->ExceptionMetadata->Registration ||
      CurrentFunc->ExceptionMetadata->Encoding !=
          ExceptionEncoding::X86CxxFuncInfo ||
      I >= Stmt.EHClauses.size() || I >= Stmt.EHClauseBodies.size() ||
      Stmt.EHClauses[I].Kind != HighEHClauseKind::CxxCatch ||
      Stmt.EHClauseBodies[I].empty())
    return false;
  const auto *Entry = &Stmt.EHClauseBodies[I].front();
  // The callback's first instruction may itself enter a protected region.
  // Only descend through unconditional try bodies, never a branch or a
  // nested handler whose runtime entry belongs to another invocation.
  while (Entry->Kind == StmtKind::CxxTry && !Entry->Body.empty())
    Entry = &Entry->Body.front();
  return Entry->Kind == StmtKind::Assign && Entry->Val &&
         Entry->Val->Kind == ExprKind::EntryRegister &&
         Entry->Val->EntryFunctionVA == CurrentFunc->Entry &&
         Entry->Val->EntryVA == Stmt.EHClauses[I].HandlerVA &&
         Entry->Addr == Entry->Val->EntryVA;
}

va_t HighCWriter::x86UnwindActionParent(va_t Entry) const {
  const auto It = X86UnwindActionParents.find(Entry);
  return It == X86UnwindActionParents.end() ? InvalidVA : It->second;
}

bool HighCWriter::isX86UnwindActionFrameEntry(const HighExpr &E) const {
  return UnwindActionParent != InvalidVA && Opts.TheArch == Arch::X86 &&
         E.Kind == ExprKind::Var && E.Var.Kind == MedVar::Reg &&
         E.Var.SSAVer == 0 && E.Var.RenameTag < 0 && E.Var.Size == 4 &&
         E.Var.RegOff == getTargetRegInfo(Arch::X86).FramePointer;
}

std::string HighCWriter::registrationEntryExpression(const HighExpr &E) const {
  // An unwind action's entry EBP: its parent frame's.
  if (isX86UnwindActionFrameEntry(E) && CurrentFunc)
    return "__neverd_x86_callback_ebp(0x" +
           llvm::utohexstr(UnwindActionParent, true) + "u, 0x" +
           llvm::utohexstr(CurrentFunc->Entry, true) + "u)";
  if (Opts.TheArch != Arch::X86 || E.Kind != ExprKind::EntryRegister ||
      E.Var.Kind != MedVar::Reg || E.Var.TheArch != Arch::X86 ||
      E.Var.RegOff != getTargetRegInfo(Arch::X86).StackPointer ||
      E.Var.Size != 4 || !E.Type || E.Type->Size != 4 || !E.Operands.empty() ||
      E.EntryFunctionVA > UINT32_MAX || E.EntryVA > UINT32_MAX)
    llvm::report_fatal_error("HighC cannot render an unbound runtime register");
  return "__neverd_x86_callback_esp(0x" +
         llvm::utohexstr(E.EntryFunctionVA, true) + "u, 0x" +
         llvm::utohexstr(E.EntryVA, true) + "u)";
}

void HighCWriter::writeRegistrationEntryDeclarations(
    const std::vector<HighFunc> &Funcs) {
  // The runtime calls an MSVC x86 C++ frame's unwind action through
  // _CallSettingFrame with EBP the frame's: its node lies at [ebp-0xC] in a
  // direct frame, so the action reads that frame's slots.
  X86UnwindActionParents.clear();
  // Native inputs on ELF have no registration-frame callbacks.
  if ((Opts.TheArch == Arch::X64 || Opts.TheArch == Arch::X86) &&
      Opts.Format == BinaryFormat::ELF)
    return;
  if (Opts.TheArch == Arch::X86 && Opts.Format == BinaryFormat::COFF &&
      Opts.Image)
    for (const ExceptionFunction &EH :
         Opts.Image->ExceptionMetadata.Functions) {
      if (EH.ParseStatus != ExceptionParseStatus::Complete || !EH.Cxx ||
          !EH.Registration || EH.Encoding != ExceptionEncoding::X86CxxFuncInfo)
        continue;
      const auto &Chain = *EH.Registration;
      const bool Direct =
          !Chain.RealignedFrame && Chain.RegistrationOffset == -12 &&
          Chain.TryLevelOffset == -4 && Chain.cxxRuntimeFrameOffset() == 0;
      for (const auto &Unwind : EH.Cxx->UnwindMap) {
        if (!Unwind.ActionVA)
          continue;
        const va_t Parent = Direct ? EH.CodeRange.Begin : InvalidVA;
        if (const auto [It, New] =
                X86UnwindActionParents.emplace(Unwind.ActionVA, Parent);
            !New && It->second != Parent)
          It->second = InvalidVA;
      }
    }
  bool FrameUsed = false;
  for (const auto &Func : Funcs) {
    if (x86UnwindActionParent(Func.Entry) == InvalidVA || FrameUsed)
      continue;
    walkStmts(Func.Body, [&](const HighStmt &Stmt) {
      forEachExprAndFilter(Stmt, [&](const ExprPtr &E) {
        std::vector<const HighExpr *> Work{E.get()};
        while (!Work.empty() && !FrameUsed) {
          const HighExpr *Current = Work.back();
          Work.pop_back();
          if (!Current)
            continue;
          FrameUsed |=
              Current->Kind == ExprKind::Var &&
              Current->Var.Kind == MedVar::Reg && Current->Var.SSAVer == 0 &&
              Current->Var.Size == 4 &&
              Current->Var.RegOff == getTargetRegInfo(Arch::X86).FramePointer;
          Current->forEachChildExpr(
              [&](const ExprPtr &Child) { Work.push_back(Child.get()); });
        }
      });
    });
  }
  if (FrameUsed)
    OS << "/* EH view intrinsic: EBP supplied by the runtime to this unwind "
          "action:\n"
          " * the frame pointer of the parent invocation whose state it "
          "unwinds. */\n"
          "#if defined(__i386__) && (defined(__clang__) || defined(__GNUC__))\n"
          "#define __neverd_x86_callback_ebp(parent, action) "
          "((uint32_t)(uintptr_t)__builtin_frame_address(1))\n"
          "#else\n"
          "extern uint32_t __neverd_x86_callback_ebp(uint32_t parent, "
          "uint32_t action);\n"
          "#endif\n\n";
  bool Used = false;
  for (const auto &Func : Funcs) {
    // Resuming an outer catch reuses its original invocation's ESP. Bind
    // every such expression to the retained callback entry definition;
    // a continuation must not manufacture a new runtime invocation.
    std::set<va_t> Entries;
    walkStmts(Func.Body, [&](const HighStmt &Stmt) {
      if (Stmt.Kind != StmtKind::Assign || !Stmt.Val ||
          Stmt.Val->Kind != ExprKind::EntryRegister ||
          Stmt.Addr != Stmt.Val->EntryVA)
        return;
      const auto &Entry = *Stmt.Val;
      if (Opts.Format == BinaryFormat::COFF &&
          c_stub::isStartupCapture(Opts.TheArch, Func, Entry))
        return;
      if (Entry.EntryFunctionVA != Func.Entry || !Func.ExceptionMetadata ||
          !Func.ExceptionMetadata->Registration ||
          !Func.ExceptionMetadata->Cxx || !Entries.insert(Entry.EntryVA).second)
        llvm::report_fatal_error(
            "runtime register has no unique callback entry");
      unsigned Owners = 0;
      for (const auto &Try : Func.ExceptionMetadata->Cxx->TryBlocks)
        for (const auto &Catch : Try.Handlers)
          Owners += Catch.HandlerVA == Entry.EntryVA;
      if (Owners != 1)
        llvm::report_fatal_error("runtime register has no unique catch owner");
    });
    walkStmts(Func.Body, [&](const HighStmt &Stmt) {
      HighExprSet Seen;
      std::vector<ExprPtr> Work;
      forEachExprAndFilter(Stmt, [&](const ExprPtr &E) { Work.push_back(E); });
      while (!Work.empty()) {
        const auto E = Work.back();
        Work.pop_back();
        if (!E || !Seen.insert(E.get()).second)
          continue;
        if (E->Kind == ExprKind::EntryRegister) {
          if (Opts.Format == BinaryFormat::COFF &&
              c_stub::isStartupCapture(Opts.TheArch, Func, *E))
            continue;
          if (E->EntryFunctionVA != Func.Entry || !Entries.count(E->EntryVA))
            llvm::report_fatal_error(
                "runtime register lost its callback entry");
          registrationEntryExpression(*E);
          Used = true;
        }
        E->forEachChildExpr(
            [&](const ExprPtr &Child) { Work.push_back(Child); });
      }
    });
  }
  if (Used)
    OS << "/* EH view intrinsic: ESP supplied by the runtime at this callback "
          "entry.\n"
          " * Each invocation has its own stack; this is not the parent's ESP. "
          "*/\n"
          "extern uint32_t __neverd_x86_callback_esp(uint32_t parent, "
          "uint32_t callback);\n\n";
}

} // namespace neverd

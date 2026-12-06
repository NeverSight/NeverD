//===- RegistrationProcessFrames.cpp - PE32 callback stack coordinates ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Follow physical ESP updates and protect control words across call
/// boundaries.
//===----------------------------------------------------------------------===//

#include "RegistrationProcessFrames.h"

#include "RegistrationABIPrivate.h"

#include "neverd/Limits.h"
#include "neverd/loader/COFF/RuntimeProviders.h"
#include "neverd/loader/RegistrationScopeGraph.h"

namespace neverd::registration_state {
namespace {
bool reg(const cs_x86_op &Op, x86_reg R) {
  return Op.type == X86_OP_REG && Op.size == 4 && Op.reg == R;
}
bool base(const cs_x86_op &Op, x86_reg R, int32_t Offset) {
  return Op.type == X86_OP_MEM && !Op.mem.segment && !Op.mem.index &&
         Op.mem.base == R && Op.mem.disp == Offset;
}
bool fsHead(const cs_x86_op &Op) {
  return Op.type == X86_OP_MEM && Op.size == 4 &&
         Op.mem.segment == X86_REG_FS && !Op.mem.base && !Op.mem.index &&
         !Op.mem.disp;
}
bool movReg(const PE32ProcessInstruction &N, x86_reg Dst, x86_reg Src) {
  return N.Id == X86_INS_MOV && N.Operands.size() == 2 &&
         reg(N.Operands.front(), Dst) && reg(N.Operands.back(), Src);
}
bool pushes(const PE32ProcessInstruction &N) {
  return N.Id == X86_INS_PUSH && N.Operands.size() == 1 &&
         N.Operands.front().size == 4;
}
bool sets(const PE32ProcessInstruction &N, x86_reg R) {
  return llvm::is_contained(N.WrittenRegisters, R) ||
         llvm::is_contained(N.WrittenRegisters,
                            R == X86_REG_ESP ? X86_REG_SP : X86_REG_BP);
}
class ProcessFrames {
  const BinaryImage &Image;
  const PE32ProcessGraph &Graph;
  size_t &Work;
  PE32ProcessFrames Result;
  std::map<va_t, unsigned> Returns;
  std::map<va_t, std::optional<unsigned>> Imports;
  std::vector<std::pair<va_t, ProcessStackPoint>> Pending;

  bool charge(size_t N) { return registration_abi::chargeCalleeWork(Work, N); }
  const PE32ProcessInstruction *previous(va_t PC) const {
    const auto &N = Graph.Code.at(PC);
    const auto Entries = Graph.Callbacks.find(N.Owner);
    if (PC == N.Owner || N.Predecessors.size() != 1 ||
        (Entries != Graph.Callbacks.end() && Entries->second.contains(PC)))
      return nullptr;
    const auto Prev = N.Predecessors.front();
    const auto &P = Graph.Code.at(Prev);
    return Prev + P.Size == PC && P.Successors.size() == 1 ? &P : nullptr;
  }
  std::optional<unsigned> importPop(va_t Slot) {
    if (const auto It = Imports.find(Slot); It != Imports.end())
      return It->second;
    auto Pop = registration_abi::checkedRegistrationImportStackPop(Image, Slot);
    const auto *I = Image.findImportAt(Slot);
    if (!Pop && I && !I->IsDelayImport) {
      if (llvm::StringRef(I->Module).equals_insensitive("vcruntime140.dll") &&
          (I->Name == "_local_unwind2" || I->Name == "_setjmp3" ||
           I->Name == "_longjmpex" || I->Name == "_CxxThrowException" ||
           I->Name == "__current_exception" ||
           I->Name == "__current_exception_context"))
        Pop = 0;
      else if (coff_loader::isUCRTRuntimeProvider(I->Module) &&
               I->Name == "terminate")
        Pop = 0;
    }
    Imports.emplace(Slot, Pop);
    return Pop;
  }
  std::optional<unsigned> popAt(const PE32ProcessInstruction &N) {
    if (N.ImportSlot != InvalidVA)
      return importPop(N.ImportSlot);
    if (N.Callee == InvalidVA)
      return std::nullopt;
    const auto &To = Graph.Code.at(N.Callee);
    if (To.ImportSlot != InvalidVA && To.Id == X86_INS_JMP)
      return importPop(To.ImportSlot);
    if (To.Owner != N.Callee) {
      const auto It = Graph.Callbacks.find(To.Owner);
      if (It != Graph.Callbacks.end() && It->second.contains(N.Callee) &&
          To.Owner == N.Owner)
        return 0;
      return std::nullopt;
    }
    const auto It = Returns.find(N.Callee);
    return It == Returns.end() ? std::nullopt
                               : std::optional<unsigned>{It->second};
  }
  bool inspectLayout(va_t Owner, ProcessFrameLayout &Layout) {
    const auto &Entry = Graph.Code.at(Owner);
    if (Entry.Id == X86_INS_JMP && Entry.ImportSlot != InvalidVA)
      return true;
    const auto Next = Graph.Code.find(Owner + Entry.Size);
    if (!pushes(Entry) || !reg(Entry.Operands[0], X86_REG_EBP) ||
        Next == Graph.Code.end() ||
        !movReg(Next->second, X86_REG_EBP, X86_REG_ESP) ||
        Next->second.Predecessors != llvm::SmallVector<va_t, 2>{Owner})
      return false;
    Layout.Framed = true;
    const auto *EH = Image.ExceptionMetadata.findFunction(Owner);
    if (EH && EH->CodeRange.Begin == Owner) {
      if (!EH->Registration || EH->Registration->RealignedFrame ||
          EH->Registration->RegistrationOffset != (EH->Cxx ? -12 : -16) ||
          EH->Registration->TryLevelOffset != -4)
        return false;
      Layout.PrivateEnd = *EH->Registration->RegistrationOffset;
      if (!EH->Cxx)
        Layout.PrivateEnd -= 8; // EXCEPTION_POINTERS and SavedESP.
    }
    return true;
  }
  bool segmentWrite(va_t PC, const PE32ProcessInstruction &N,
                    const ProcessStackPoint &At) const {
    const auto *EH = Image.ExceptionMetadata.findFunction(N.Owner);
    if (!EH || !EH->Registration || EH->CodeRange.Begin != N.Owner ||
        At.Callback || N.Id != X86_INS_MOV || N.Operands.size() != 2 ||
        !fsHead(N.Operands[0]))
      return false;
    const auto &R = *EH->Registration;
    if (PC == R.ChainInstallVA) {
      // Recover every pushed field, including the previous chain head.
      if (At.Installed || !reg(N.Operands[1], X86_REG_ESP) ||
          At.SP != R.RegistrationOffset)
        return false;
      auto *P = previous(PC);
      if (!P || !pushes(*P) || P->Operands[0].type != X86_OP_REG)
        return false;
      const auto Saved = P->Operands[0].reg;
      PC -= P->Size;
      P = previous(PC);
      if (!P || P->Id != X86_INS_MOV || P->Operands.size() != 2 ||
          !reg(P->Operands[0], Saved) || !fsHead(P->Operands[1]))
        return false;
      const auto pushWord = [&](va_t Word, bool Relocated) {
        PC -= P->Size;
        P = previous(PC);
        return P && pushes(*P) && P->Operands[0].type == X86_OP_IMM &&
               uint32_t(P->Operands[0].imm) == Word &&
               P->RelocatedImmediate == Relocated;
      };
      return pushWord(R.HandlerVA, true) &&
             (EH->Cxx || pushWord(R.ScopeTableVA, true)) &&
             pushWord(UINT32_MAX, false);
    }
    const auto *P = previous(PC);
    return At.Installed && (R.ChainRemoveVA == 0 || PC == R.ChainRemoveVA) &&
           P && P->Id == X86_INS_MOV && P->Operands.size() == 2 &&
           N.Operands[1].type == X86_OP_REG &&
           reg(P->Operands[0], N.Operands[1].reg) && P->Operands[1].size == 4 &&
           base(P->Operands[1], X86_REG_EBP, *R.RegistrationOffset);
  }
  bool step(va_t PC, const PE32ProcessInstruction &N, ProcessStackPoint &At,
            bool Discover) {
    const auto &Ops = N.Operands;
    auto &L = Result.Layouts.at(N.Owner);
    const auto Next = PC + N.Size;
    const bool Push = pushes(N);
    const bool Pop = N.Id == X86_INS_POP;
    const auto *EH = Image.ExceptionMetadata.findFunction(N.Owner);
    const auto *Chain = EH && EH->CodeRange.Begin == N.Owner && EH->Registration
                            ? &*EH->Registration
                            : nullptr;
    if (sets(N, X86_REG_EBP)) {
      if (Pop) {
        if (At.Callback || At.SP != 0 || Ops.size() != 1 ||
            !reg(Ops[0], X86_REG_EBP) || !Graph.Code.contains(Next) ||
            Graph.Code.at(Next).Id != X86_INS_RET)
          return false;
      } else if (PC != N.Owner + Graph.Code.at(N.Owner).Size || At.Callback ||
                 At.SP != 0 || !movReg(N, X86_REG_EBP, X86_REG_ESP))
        return false;
    }
    for (const auto &Op : Ops) {
      if (Op.type != X86_OP_MEM || !(Op.access & CS_AC_WRITE))
        continue;
      if (!Op.size || (Op.mem.segment && !segmentWrite(PC, N, At)))
        return false;
      if (Op.mem.segment) {
        At.Installed = !At.Installed;
        continue;
      }
      if (Op.mem.base != X86_REG_EBP && Op.mem.base != X86_REG_ESP)
        continue;
      if (!L.Framed || Op.mem.index)
        return false;
      if (Op.mem.base == X86_REG_ESP) {
        if (Op.mem.disp < 0 || int64_t(At.SP) + Op.mem.disp + Op.size >
                                   (At.Callback ? 0 : L.PrivateEnd))
          return false;
        // Require an immediately preceding reservation for this outgoing word.
        const auto *P = previous(PC);
        if (!P || P->Id != X86_INS_MOVSD) {
          if (!P || P->Id != X86_INS_SUB)
            return false;
        } else {
          const auto Prior = PC - P->Size;
          P = previous(Prior);
        }
        if (!P || P->Id != X86_INS_SUB || P->Operands.size() != 2 ||
            !reg(P->Operands[0], X86_REG_ESP) ||
            P->Operands[1].type != X86_OP_IMM ||
            Op.mem.disp + Op.size > P->Operands[1].imm)
          return false;
        continue;
      }
      const auto Begin = Op.mem.disp, End = Begin + Op.size;
      if (Begin < (At.Callback ? L.LocalBottom : At.SP) || End > 0)
        return false;
      if (End <= L.PrivateEnd)
        continue;
      if (Chain && Begin == Chain->TryLevelOffset && N.Id == X86_INS_MOV &&
          Ops.size() == 2 && Ops[1].type == X86_OP_IMM &&
          !N.RelocatedImmediate &&
          (Op.size == 4 || (EH->Cxx && Op.size == 1 && At.ActiveScope))) {
        const int32_t Level = int32_t(Ops[1].imm);
        // This form of FH3 has at most a byte of nonnegative state. A byte
        // write cannot fix the 0xffffff high bytes of the inactive sentinel.
        if (EH->Cxx ? (EH->Cxx->MaxState > UINT8_MAX || Level < -1 ||
                       (Level >= 0 && uint32_t(Level) >= EH->Cxx->MaxState) ||
                       (Op.size == 1 && Level < 0))
                    : !isValidRegistrationScopeLevel(
                          Level, Chain->Scopes.size(), false))
          return false;
        At.ActiveScope = Level >= 0;
        if (At.ActiveScope && L.RestoresSP && !At.Saved)
          return false;
        continue;
      }
      if (!Chain || EH->Cxx || Begin != L.PrivateEnd || Op.size != 4 ||
          At.Callback || N.Id != X86_INS_MOV || Ops.size() != 2 ||
          !reg(Ops[1], X86_REG_ESP) || (L.SavedSP && L.SavedSP != At.SP))
        return false;
      At.Saved = true;
      L.SavedSP = At.SP;
    }
    if (Chain && At.Installed && !At.Callback &&
        (Push || N.Id == X86_INS_CALL)) {
      if (At.SP > *Chain->RegistrationOffset ||
          (At.Saved && At.SP > L.PrivateEnd))
        return false;
    }
    if (N.Id == X86_INS_JMP && N.Callee != InvalidVA) {
      const auto Pop = Returns.find(N.Callee);
      if (At.SP != (At.Callback ? 0 : 4) || (!At.Callback && At.Installed) ||
          Pop == Returns.end() || (At.Callback && Pop->second != 0))
        return false;
    }
    if (Push) {
      if (PC != N.Owner && !At.Callback && At.SP > 0)
        return false;
      At.SP -= 4;
    } else if (Pop) {
      if (Ops.size() != 1 || Ops[0].type != X86_OP_REG || Ops[0].size != 4 ||
          Ops[0].reg == X86_REG_ESP || (At.Callback && At.SP >= 0) ||
          (!At.Callback && At.SP == 0 && !reg(Ops[0], X86_REG_EBP)))
        return false;
      At.SP += 4;
    } else if (N.Id == X86_INS_CALL) {
      auto PopBytes = popAt(N);
      if (!PopBytes || (!At.Callback && At.SP > 0))
        return false;
      At.SP += int32_t(*PopBytes);
    } else if (N.Id == X86_INS_RET) {
      return (At.Callback || !At.Installed) && At.SP == (At.Callback ? 0 : 4) &&
             (!At.Callback || Ops.empty() ||
              (Ops.size() == 1 && Ops[0].type == X86_OP_IMM && !Ops[0].imm));
    } else if (sets(N, X86_REG_ESP)) {
      if (Ops.size() != 2 || !reg(Ops[0], X86_REG_ESP))
        return false;
      if ((N.Id == X86_INS_ADD || N.Id == X86_INS_SUB) &&
          Ops[1].type == X86_OP_IMM && !N.RelocatedImmediate) {
        const int64_t Delta = int32_t(Ops[1].imm);
        const auto Value =
            int64_t(At.SP) + (N.Id == X86_INS_ADD ? Delta : -Delta);
        if (Value < -limits::kMaxFrameSize || Value > 0 || Value % 4)
          return false;
        At.SP = int32_t(Value);
      } else if (!At.Callback && movReg(N, X86_REG_ESP, X86_REG_EBP)) {
        At.SP = 0;
      } else if (At.Callback && Chain && !EH->Cxx && N.Id == X86_INS_MOV &&
                 At.Saved && L.SavedSP && Ops[1].size == 4 &&
                 base(Ops[1], X86_REG_EBP, L.PrivateEnd) && At.Installed) {
        // A finally can also abandon its callback stack and jump to its
        // parent's epilogue. Propagate that physical coordinate to the actual
        // successor.
        At = {*L.SavedSP, false, true, true, At.ActiveScope};
      } else
        return false;
    }
    if (At.SP < -limits::kMaxFrameSize || At.SP > (At.Callback ? 0 : 4))
      return false;
    if (Chain && At.Installed && !At.Callback &&
        At.SP > *Chain->RegistrationOffset)
      return false;
    if (!At.Callback && At.Installed && At.ActiveScope)
      L.CallbackBottom = std::max(L.CallbackBottom.value_or(At.SP), At.SP);
    if (Discover && !At.Callback)
      L.LocalBottom = std::min(L.LocalBottom, At.SP);
    return true;
  }
  bool propagate(bool Discover) {
    while (!Pending.empty()) {
      const auto [PC, Entry] = Pending.back();
      Pending.pop_back();
      const auto &N = Graph.Code.at(PC);
      if (!charge(1 + N.Operands.size()))
        return false;
      if (!Result.Points[PC].insert(Entry).second)
        continue;
      auto After = Entry;
      if (!step(PC, N, After, Discover))
        return false;
      for (auto Next : N.Successors)
        Pending.emplace_back(Next, After);
    }
    return true;
  }

public:
  ProcessFrames(const BinaryImage &I, const PE32ProcessGraph &G, size_t &W)
      : Image(I), Graph(G), Work(W) {}
  std::optional<PE32ProcessFrames> run() {
    for (const auto &[PC, N] : Graph.Code) {
      if (!charge(1))
        return std::nullopt;
      if (PC == N.Owner && !inspectLayout(PC, Result.Layouts[PC]))
        return std::nullopt;
      if (N.Id == X86_INS_MOV && N.Operands.size() == 2 &&
          reg(N.Operands[0], X86_REG_ESP) && N.Operands[1].type == X86_OP_MEM)
        Result.Layouts[N.Owner].RestoresSP = true;
      if (N.Id != X86_INS_RET)
        continue;
      const auto Pop = registration_abi::checkedNearReturnStackPop(Image, PC);
      if (!Pop)
        return std::nullopt;
      const auto [I, New] = Returns.emplace(N.Owner, *Pop);
      if (!New && I->second != *Pop)
        return std::nullopt;
    }
    for (const auto &[Owner, L] : Result.Layouts)
      Pending.emplace_back(Owner, ProcessStackPoint{4, false});
    if (!propagate(true))
      return std::nullopt;
    for (const auto &[Owner, Roots] : Graph.Callbacks)
      for (auto R : Roots)
        Pending.emplace_back(R, ProcessStackPoint{0, true, true, true, true});
    if (!propagate(false) || Result.Points.size() != Graph.Code.size())
      return std::nullopt;
    // A separately entered funclet uses the establisher's live allocation.
    // The deepest transient argument push does not extend that allocation.
    for (const auto &[PC, N] : Graph.Code) {
      if (!charge(1))
        return std::nullopt;
      const auto &L = Result.Layouts.at(N.Owner);
      if (!llvm::any_of(Result.Points.at(PC),
                        [](const auto &P) { return P.Callback; }))
        continue;
      for (const auto &Op : N.Operands)
        if (Op.type == X86_OP_MEM && (Op.access & CS_AC_WRITE) &&
            Op.mem.base == X86_REG_EBP &&
            (!L.CallbackBottom || Op.mem.disp < *L.CallbackBottom))
          return std::nullopt;
    }
    return std::move(Result);
  }
};
} // namespace
bool PE32ProcessFrames::privateObject(va_t Owner, int64_t Offset,
                                      unsigned Width) const {
  const auto It = Layouts.find(Owner);
  return Width && It != Layouts.end() && It->second.Framed &&
         Offset >= It->second.LocalBottom &&
         Offset + Width <= It->second.PrivateEnd;
}
std::optional<PE32ProcessFrames>
checkPE32ProcessFrames(const BinaryImage &Image, const PE32ProcessGraph &Graph,
                       size_t &Work) {
  return ProcessFrames(Image, Graph, Work).run();
}
} // namespace neverd::registration_state

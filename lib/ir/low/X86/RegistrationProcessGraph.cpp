//===- RegistrationProcessGraph.cpp - PE32 callback control flow ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bind direct edges, import veneers, guarded jump tables and exception entries
/// before reasoning about writes in the reachable application code.
//===----------------------------------------------------------------------===//

#include "RegistrationProcessGraph.h"

#include "../../../loader/ReadOnlyBytesIndex.h"
#include "RegistrationABIPrivate.h"
#include "RegistrationProcessCode.h"

#include "neverd/Limits.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/loader/COFF/COFFRegistrationEH.h"
#include "neverd/loader/COFF/RuntimeProviders.h"
#include "neverd/loader/ExceptionEntryPoints.h"
#include "neverd/loader/ReadOnlyBytes.h"

#include <deque>

namespace neverd::registration_state {
namespace {
class ProcessGraphBuilder {
  const BinaryImage &Image;
  size_t &Work;
  RegistrationProcessCode Reader;
  PE32ProcessGraph Graph;
  std::set<va_t> Entries;
  std::deque<va_t> Pending;

  bool charge(size_t Amount) {
    return registration_abi::chargeCalleeWork(Work, Amount);
  }

  bool callbacks(va_t Entry) {
    const auto *EH = Image.ExceptionMetadata.findFunction(Entry);
    if (!EH || EH->CodeRange.Begin != Entry)
      return true;
    if (!EH->Registration || !hasCompleteExceptionEntryInventory(*EH))
      return false;
    auto &Roots = Graph.Callbacks[Entry];
    if (EH->Cxx) {
      if (!coff_loader::getCheckedX86CxxHandlerABI(Image, *EH))
        return false;
      const auto Sources =
          coff_loader::getCheckedX86CxxCallbackPointerSources(Image, *EH);
      if (!Sources || !charge(Sources->size() + 1))
        return false;
      // FH3 cleanup funclets may lie outside the parent code range.
      for (const auto &[Field, Target] : *Sources) {
        if (readImmutablePE32CodePointerStorage(
                Image, Field, Work, limits::kMaxRegistrationEHStateWork) !=
            Target)
          return false;
        Roots.insert(Target);
      }
    } else if (!coff_loader::getCheckedX86SEHRuntimeCode(Image, *EH, Work) ||
               !coff_loader::hasCheckedX86SEHScopeTableStorage(Image, *EH,
                                                               Work))
      return false;
    visitExceptionEntryPoints(
        *EH, [&](va_t Address, ExceptionEntryKind) { Roots.insert(Address); });
    if (!charge(Roots.size() + 1))
      return false;
    for (va_t Target : Roots)
      Pending.push_back(Target);
    return true;
  }

  bool jumpTable(va_t PC, PE32ProcessInstruction &Node) {
    const auto *Owner = Image.ExceptionMetadata.findFunction(PC);
    if (!Owner || !charge(1))
      return false;
    // Use the same index-domain and storage evidence as the ordinary CFG.
    // A guessed display table cannot close an indirect branch.
    const auto Body = CFGBuilder().buildIntegerFrameProof(
        Image, Reader.decoder(), Owner->CodeRange.Begin, "");
    if (!registration_abi::chargeDecodedCallee(Work, Body))
      return false;
    const auto It = llvm::find_if(
        Body.JumpTables, [&](const auto &T) { return T.InsnAddr == PC; });
    if (It == Body.JumpTables.end() || It->AnalysisOnly ||
        !It->IndexDomainAuthenticated || It->Targets.empty() ||
        It->EntrySize != 4 || It->EntryStride != 4 || !Node.RelocatedMemory ||
        Node.Operands.size() != 1)
      return false;
    const auto &M = Node.Operands.front().mem;
    if (M.base || !M.index || M.scale != 4 || M.segment ||
        uint32_t(M.disp) != It->BaseAddr ||
        It->Targets.size() > (uint64_t(UINT32_MAX) + 1 - It->BaseAddr) / 4)
      return false;
    for (size_t I = 0; I < It->Targets.size(); ++I) {
      const auto Target =
          readImmutablePE32JumpTableTarget(Image, It->BaseAddr + I * 4, Work,
                                           limits::kMaxRegistrationEHStateWork);
      if (Target != It->Targets[I])
        return false;
      Node.Successors.push_back(*Target);
    }
    return true;
  }

  bool nonreturningVeneer(va_t Target) {
    const auto *Imp = Image.findImportStubAt(Target);
    if (!Imp || Imp->IsDelayImport ||
        !((coff_loader::isUCRTRuntimeProvider(Imp->Module) &&
           Imp->Name == "terminate") ||
          (llvm::StringRef(Imp->Module)
               .equals_insensitive("vcruntime140.dll") &&
           Imp->Name == "_longjmpex")))
      return false;
    // A successful longjmp transfers to the saved capture, whose two
    // continuations are already reached at the capture site. Users of memory
    // effects must additionally establish the source and integrity of its
    // buffer.
    DecodedInsn Insn;
    const auto Fixups = Reader.read(Target, Insn);
    return Fixups && Insn.Id == X86_INS_JMP && Insn.Size == 6 &&
           Insn.Raw->bytes[0] == 0xff && Insn.Raw->bytes[1] == 0x25 &&
           Fixups->Addresses.size() == 1 &&
           Fixups->Addresses.front().FieldVA == Target + 2 &&
           Fixups->Addresses.front().TargetVA == Imp->IATAddr &&
           isFileBackedPEImportSlot(Image, Imp->IATAddr);
  }

  bool instruction(va_t PC, PE32ProcessInstruction &Node) {
    DecodedInsn Insn;
    const auto Fixups = Reader.read(PC, Insn);
    if (!Fixups)
      return false;
    const auto &Detail = Insn.Raw->detail->x86;
    Node.Size = Insn.Size;
    Node.Id = Insn.Id;
    Node.Operands.append(Detail.operands, Detail.operands + Detail.op_count);
    for (const auto &F : Fixups->Addresses) {
      Node.RelocatedImmediate |= Detail.encoding.imm_size == 4 &&
                                 F.FieldVA == PC + Detail.encoding.imm_offset;
      Node.RelocatedMemory |= Detail.encoding.disp_size == 4 &&
                              F.FieldVA == PC + Detail.encoding.disp_offset;
    }
    cs_regs Reads, Writes;
    uint8_t ReadCount = 0, WriteCount = 0;
    if (cs_regs_access(Reader.decoder().getHandle(), Insn.Raw, Reads,
                       &ReadCount, Writes, &WriteCount) != CS_ERR_OK)
      return false;
    Node.WrittenRegisters.append(Writes, Writes + WriteCount);
    const bool Jump =
        cs_insn_group(Reader.decoder().getHandle(), Insn.Raw, CS_GRP_JUMP);
    const bool Call = Insn.Id == X86_INS_CALL;
    if (Insn.Id == X86_INS_RET)
      return registration_abi::checkedNearReturnStackPop(Image, PC).has_value();
    if (Call || Jump) {
      if (Node.Operands.size() != 1 || Node.Operands[0].size != 4)
        return false;
      const auto &Target = Node.Operands.front();
      if (Target.type == X86_OP_IMM) {
        const va_t To = uint32_t(Target.imm);
        if (Call) {
          if (Insn.Size != 5 || Insn.Raw->bytes[0] != 0xe8)
            return false;
          Entries.insert(To);
          Pending.push_back(To);
          Node.Callee = To;
          if (nonreturningVeneer(To))
            return true;
        } else
          Node.Successors.push_back(To);
      } else if (Target.type == X86_OP_MEM && !Target.mem.base &&
                 !Target.mem.index && !Target.mem.segment &&
                 Node.RelocatedMemory && Insn.Size == 6 &&
                 Insn.Raw->bytes[0] == 0xff &&
                 Insn.Raw->bytes[1] == (Call ? 0x15 : 0x25)) {
        Node.ImportSlot = uint32_t(Target.mem.disp);
        if (!isFileBackedPEImportSlot(Image, Node.ImportSlot))
          return false;
      } else if (Call || Insn.Id != X86_INS_JMP || Target.type != X86_OP_MEM ||
                 !jumpTable(PC, Node))
        return false;
      if (Node.Id == X86_INS_JMP)
        return true;
    } else {
      // Only instructions with ordinary fallthrough and explicit memory
      // operands. MOVSD here is the two-operand SSE2 move, never a string op.
      switch (Insn.Id) {
      case X86_INS_MOV:
      case X86_INS_MOVZX:
      case X86_INS_LEA:
      case X86_INS_ADD:
      case X86_INS_SUB:
      case X86_INS_AND:
      case X86_INS_XOR:
      case X86_INS_CMP:
      case X86_INS_TEST:
      case X86_INS_PUSH:
      case X86_INS_POP:
      case X86_INS_WAIT:
      case X86_INS_FSTP:
      case X86_INS_MULSD:
      case X86_INS_XADD:
      case X86_INS_NOP:
        break;
      case X86_INS_MOVSD:
        if (Node.Operands.size() != 2 ||
            !llvm::any_of(Node.Operands, [](const auto &Op) {
              return Op.type == X86_OP_REG && Op.reg >= X86_REG_XMM0 &&
                     Op.reg <= X86_REG_XMM7;
            }))
          return false;
        break;
      default:
        return false;
      }
    }
    Node.Successors.push_back(PC + Node.Size);
    return true;
  }

  bool assignOwners() {
    // The compiler also calls finally funclets directly. Both the ordinary
    // and dispatcher invocations use the same owning EBP and code range.
    std::map<va_t, va_t> CallbackOwners;
    for (const auto &[Parent, Roots] : Graph.Callbacks)
      for (va_t Root : Roots) {
        if (!charge(1) || Root == Parent ||
            !CallbackOwners.emplace(Root, Parent).second)
          return false;
        Entries.erase(Root);
      }
    for (va_t Entry : Entries) {
      Pending.push_back(Entry);
      if (const auto It = Graph.Callbacks.find(Entry);
          It != Graph.Callbacks.end())
        Pending.insert(Pending.end(), It->second.begin(), It->second.end());
      while (!Pending.empty()) {
        const auto PC = Pending.back();
        Pending.pop_back();
        if (!charge(1))
          return false;
        auto &N = Graph.Code.at(PC);
        if (N.Owner == Entry)
          continue;
        if (N.Owner != InvalidVA)
          return false;
        N.Owner = Entry;
        if (N.Id == X86_INS_JMP && N.Successors.size() == 1 &&
            Entries.contains(N.Successors.front()) &&
            N.Successors.front() != Entry) {
          N.Callee = N.Successors.front();
          N.Successors.clear();
        }
        if (N.Callee != InvalidVA)
          Graph.Callers[N.Callee].insert(PC);
        for (va_t Next : N.Successors) {
          Graph.Code.at(Next).Predecessors.push_back(PC);
          Pending.push_back(Next);
        }
      }
    }
    return llvm::all_of(Graph.Code, [](const auto &Pair) {
      return Pair.second.Owner != InvalidVA;
    });
  }

public:
  ProcessGraphBuilder(const BinaryImage &Image, size_t &Work)
      : Image(Image), Work(Work), Reader(Image, Work) {}
  std::optional<PE32ProcessGraph> run(llvm::ArrayRef<va_t> Roots) {
    if (Roots.empty() || !charge(Roots.size()) || !Reader.init())
      return std::nullopt;
    Graph.ExternalEntries.insert(Roots.begin(), Roots.end());
    Entries.insert(Roots.begin(), Roots.end());
    Pending.insert(Pending.end(), Roots.begin(), Roots.end());
    while (!Pending.empty()) {
      const auto PC = Pending.back();
      Pending.pop_back();
      if (!charge(1))
        return std::nullopt;
      const auto [It, New] = Graph.Code.try_emplace(PC);
      if (!New)
        continue;
      if (!callbacks(PC) || !instruction(PC, It->second))
        return std::nullopt;
      Pending.insert(Pending.end(), It->second.Successors.begin(),
                     It->second.Successors.end());
    }
    // A branch into the middle of another decoded instruction prevents one
    // set of reaching definitions from describing both decodes.
    va_t End = 0;
    for (const auto &[PC, N] : Graph.Code) {
      if (!charge(1) || PC < End)
        return std::nullopt;
      End = PC + N.Size;
    }
    if (!assignOwners())
      return std::nullopt;
    return std::move(Graph);
  }
};
} // namespace

std::optional<PE32ProcessGraph>
buildPE32ProcessGraph(const BinaryImage &Image, llvm::ArrayRef<va_t> Roots,
                      size_t &Work) {
  ReadOnlyBytesScope Bytes(Image);
  return ProcessGraphBuilder(Image, Work).run(Roots);
}
} // namespace neverd::registration_state

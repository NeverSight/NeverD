//===- RegistrationProcessStorage.cpp - PE32 source store origins --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Resolve only fully defined pointer words over every physical caller.
//===----------------------------------------------------------------------===//

#include "RegistrationProcessStorage.h"

#include "RegistrationABIPrivate.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/loader/COFF/RuntimeProviders.h"

#include "llvm/ADT/ScopeExit.h"

namespace neverd::registration_state {
namespace {
enum QueryKind : unsigned {
  Register,
  Argument,
  Local,
  IncomingArgument,
  IncomingECX
};

bool ebpWord(const cs_x86_op &Op) {
  return Op.type == X86_OP_MEM && Op.mem.base == X86_REG_EBP && !Op.mem.index &&
         !Op.mem.segment && Op.mem.disp >= INT32_MIN &&
         Op.mem.disp <= INT32_MAX;
}

bool writesRegister(const PE32ProcessInstruction &N, x86_reg Reg) {
  // A byte or word write also kills the reaching definition of the DWORD.
  const auto Same = [&](uint16_t R) {
    switch (Reg) {
    case X86_REG_EAX:
      return R == Reg || R == X86_REG_AX || R == X86_REG_AH || R == X86_REG_AL;
    case X86_REG_EBX:
      return R == Reg || R == X86_REG_BX || R == X86_REG_BH || R == X86_REG_BL;
    case X86_REG_ECX:
      return R == Reg || R == X86_REG_CX || R == X86_REG_CH || R == X86_REG_CL;
    case X86_REG_EDX:
      return R == Reg || R == X86_REG_DX || R == X86_REG_DH || R == X86_REG_DL;
    case X86_REG_ESI:
      return R == Reg || R == X86_REG_SI;
    case X86_REG_EDI:
      return R == Reg || R == X86_REG_DI;
    case X86_REG_ESP:
      return R == Reg || R == X86_REG_SP;
    case X86_REG_EBP:
      return R == Reg || R == X86_REG_BP;
    default:
      return true;
    }
  };
  return llvm::any_of(N.WrittenRegisters, Same);
}
} // namespace

ProcessPointerOrigins::ProcessPointerOrigins(const BinaryImage &Image,
                                             const PE32ProcessGraph &Graph,
                                             size_t &Work)
    : Image(Image), Graph(Graph), Work(Work) {
  for (const auto &[PC, N] : Graph.Code) {
    if (!charge(1 + N.Operands.size()))
      return;
    for (const auto &Op : N.Operands)
      if (ebpWord(Op) && (Op.access & CS_AC_WRITE))
        Stores[{N.Owner, int32_t(Op.mem.disp)}].push_back(PC);
  }
  Indexed = true;
}

bool ProcessPointerOrigins::charge(size_t Amount) const {
  return registration_abi::chargeCalleeWork(Work, Amount);
}

bool ProcessPointerOrigins::add(
    ProcessPointers &To, const std::optional<ProcessPointers> &From) const {
  if (!From || From->empty() || !charge(From->size() + 1))
    return false;
  To.insert(From->begin(), From->end());
  return true;
}

std::optional<ProcessPointers>
ProcessPointerOrigins::operand(va_t PC, unsigned Index, bool Address) {
  const auto &N = Graph.Code.at(PC);
  if (Index >= N.Operands.size())
    return std::nullopt;
  const auto &Op = N.Operands[Index];
  if (Op.size != 4)
    return std::nullopt;
  if (Op.type == X86_OP_REG && !Address)
    return reg(PC, Op.reg);
  if (Op.type == X86_OP_IMM && !Address)
    return ProcessPointers{
        {N.RelocatedImmediate ? ProcessPointer::Image : ProcessPointer::Scalar,
         0, uint32_t(Op.imm)}};
  if (!ebpWord(Op))
    return std::nullopt;
  const int32_t Offset = int32_t(Op.mem.disp);
  if (Address)
    return ProcessPointers{{ProcessPointer::Frame, N.Owner, Offset}};
  PointerCells.emplace(N.Owner, Offset);
  if (Offset >= 8)
    return resolve({N.Owner, Offset - 8, IncomingArgument});
  return Offset < 0 ? resolve({PC, Offset, Local}) : std::nullopt;
}

std::optional<ProcessPointers> ProcessPointerOrigins::reg(va_t PC, x86_reg R) {
  return resolve({PC, int32_t(R), Register});
}

std::optional<ProcessPointers>
ProcessPointerOrigins::address(va_t PC, const cs_x86_op &Op) {
  if (!Indexed || !charge(1) || Op.type != X86_OP_MEM || Op.mem.index ||
      Op.mem.segment || Op.mem.base == X86_REG_ESP || !Graph.Code.contains(PC))
    return std::nullopt;
  const auto &N = Graph.Code.at(PC);
  if (!Op.mem.base)
    return ProcessPointers{
        {N.RelocatedMemory ? ProcessPointer::Image : ProcessPointer::Scalar, 0,
         uint32_t(Op.mem.disp)}};
  if (Op.mem.base == X86_REG_EBP)
    return ProcessPointers{{ProcessPointer::Frame, N.Owner, Op.mem.disp}};
  const auto Values = reg(PC, Op.mem.base);
  if (!Values || !charge(Values->size() + 1))
    return std::nullopt;
  ProcessPointers Result;
  for (auto P : *Values) {
    P.Offset += Op.mem.disp;
    if ((P.Storage == ProcessPointer::Frame &&
         (P.Offset < INT32_MIN || P.Offset > INT32_MAX)) ||
        (P.Storage != ProcessPointer::Frame &&
         (P.Offset < 0 || P.Offset > UINT32_MAX)))
      return std::nullopt;
    Result.insert(P);
  }
  return Result;
}

std::optional<ProcessPointers>
ProcessPointerOrigins::argumentAt(va_t Call, int32_t Offset) {
  return Offset < 0 || Offset % 4 ? std::nullopt
                                  : resolve({Call, Offset, Argument});
}

std::optional<ProcessPointers>
ProcessPointerOrigins::incoming(va_t Owner, int32_t Offset, bool ECX) {
  if (Graph.ExternalEntries.contains(Owner))
    return std::nullopt;
  const auto Sites = Graph.Callers.find(Owner);
  if (Sites == Graph.Callers.end() || Sites->second.empty())
    return std::nullopt;
  ProcessPointers Out;
  for (va_t PC : Sites->second)
    if (!add(Out, ECX ? reg(PC, X86_REG_ECX) : argumentAt(PC, Offset)))
      return std::nullopt;
  return Out;
}

// For a callback entry without an ordinary predecessor, the stable definition
// must precede the first active try level on the unconditional entry path.
bool ProcessPointerOrigins::initializedBeforeScopes(va_t Owner,
                                                    int32_t Offset) const {
  const auto *EH = Image.ExceptionMetadata.findFunction(Owner);
  if (!EH || EH->CodeRange.Begin != Owner || !EH->Registration ||
      !EH->Registration->TryLevelOffset)
    return false;
  for (va_t PC = Owner; Graph.Code.contains(PC);) {
    const auto &N = Graph.Code.at(PC);
    if (N.Owner != Owner || !charge(1 + N.Operands.size()))
      return false;
    for (const auto &Op : N.Operands)
      if (ebpWord(Op) && (Op.access & CS_AC_WRITE)) {
        if (Op.mem.disp == Offset && Op.size == 4)
          return true;
        if (Op.mem.disp == *EH->Registration->TryLevelOffset)
          return false;
      }
    if (N.Successors.size() != 1 || N.Successors.front() != PC + N.Size ||
        (N.Callee != InvalidVA && Graph.Callbacks.at(Owner).contains(N.Callee)))
      return false;
    PC += N.Size;
  }
  return false;
}

std::optional<ProcessPointers> ProcessPointerOrigins::local(va_t PC,
                                                            int32_t Offset) {
  const auto &N = Graph.Code.at(PC);
  const auto It = Stores.find({N.Owner, Offset});
  if (It == Stores.end() || !charge(It->second.size() + 1))
    return std::nullopt;
  // Reject all partial or overlapping direct stores, including a write
  // whose first byte belongs to the preceding word.
  for (auto S = Stores.lower_bound({N.Owner, INT32_MIN});
       S != Stores.end() && S->first.first == N.Owner; ++S) {
    if (int64_t(S->first.second) >= int64_t(Offset) + 4)
      break;
    for (va_t At : S->second) {
      if (!charge(1))
        return std::nullopt;
      for (const auto &Op : Graph.Code.at(At).Operands)
        if (ebpWord(Op) && (Op.access & CS_AC_WRITE) &&
            Op.mem.disp < int64_t(Offset) + 4 &&
            int64_t(Offset) < Op.mem.disp + Op.size &&
            (Op.mem.disp != Offset || Op.size != 4))
          return std::nullopt;
    }
  }
  ProcessPointers Out;
  for (va_t At : It->second) {
    const auto &Def = Graph.Code.at(At);
    if (Def.Id != X86_INS_MOV || Def.Operands.size() != 2 ||
        !add(Out, operand(At, 1, false)))
      return std::nullopt;
  }
  // A unique value in the set of writes does not imply definite assignment.
  std::set<va_t> Seen;
  std::vector<va_t> Pending{PC};
  const auto Roots = Graph.Callbacks.find(N.Owner);
  while (!Pending.empty()) {
    const auto At = Pending.back();
    Pending.pop_back();
    if (!charge(1))
      return std::nullopt;
    if (!Seen.insert(At).second)
      continue;
    const auto &Here = Graph.Code.at(At);
    const bool Callback =
        Roots != Graph.Callbacks.end() && Roots->second.contains(At);
    if ((Callback && !initializedBeforeScopes(N.Owner, Offset)) ||
        (!Callback && (Here.Predecessors.empty() || At == N.Owner)))
      return std::nullopt;
    for (va_t Prev : Here.Predecessors)
      if (!llvm::is_contained(It->second, Prev))
        Pending.push_back(Prev);
  }
  return Out;
}

std::optional<ProcessPointers> ProcessPointerOrigins::definition(va_t PC,
                                                                 x86_reg R) {
  const auto &N = Graph.Code.at(PC);
  if (N.Id == X86_INS_CALL) {
    if (R != X86_REG_EAX || N.Callee == InvalidVA)
      return std::nullopt;
    const auto &Veneer = Graph.Code.at(N.Callee);
    const auto *Imp = Image.findImportAt(Veneer.ImportSlot);
    if (Veneer.Id != X86_INS_JMP || !Imp || Imp->IsDelayImport ||
        !llvm::StringRef(Imp->Module).equals_insensitive("vcruntime140.dll") ||
        (Imp->Name != "__current_exception" &&
         Imp->Name != "__current_exception_context"))
      return std::nullopt;
    return ProcessPointers{{ProcessPointer::CRTThreadWord, Imp->IATAddr, 0}};
  }
  if (N.Operands.size() != 2 || N.Operands.front().type != X86_OP_REG ||
      N.Operands.front().reg != R || N.Operands.front().size != 4)
    return std::nullopt;
  if (N.Id == X86_INS_XOR && N.Operands[1].type == X86_OP_REG &&
      N.Operands[1].reg == R)
    return ProcessPointers{{ProcessPointer::Scalar, 0, 0}};
  if (N.Id != X86_INS_MOV && N.Id != X86_INS_LEA)
    return std::nullopt;
  return operand(PC, 1, N.Id == X86_INS_LEA);
}

std::optional<ProcessPointers> ProcessPointerOrigins::resolve(Key Query) {
  const auto [PC, Offset, Kind] = Query;
  if (!Indexed || !charge(1) || !Graph.Code.contains(PC))
    return std::nullopt;
  if (const auto It = Known.find(Query); It != Known.end())
    return charge(It->second ? It->second->size() : 1) ? It->second
                                                       : std::nullopt;
  if (Active.size() >= limits::kMaxScalarBranchFiniteDepth ||
      !Active.insert(Query).second)
    return std::nullopt;
  auto Done = llvm::scope_exit([&] { Active.erase(Query); });
  const auto Compute = [&]() -> std::optional<ProcessPointers> {
    const auto &N = Graph.Code.at(PC);
    if (Kind == IncomingArgument || Kind == IncomingECX)
      return incoming(PC, Offset, Kind == IncomingECX);
    if (Kind == Local)
      return local(PC, Offset);
    const auto Roots = Graph.Callbacks.find(N.Owner);
    if (Roots != Graph.Callbacks.end() && Roots->second.contains(PC))
      return std::nullopt;
    if (PC == N.Owner || N.Predecessors.empty())
      return Kind == Register && Offset == X86_REG_ECX
                 ? resolve({N.Owner, 0, IncomingECX})
                 : std::nullopt;
    ProcessPointers Out;
    for (va_t Prev : N.Predecessors) {
      const auto &Def = Graph.Code.at(Prev);
      std::optional<ProcessPointers> Values;
      if (Kind == Register) {
        const auto R = x86_reg(Offset);
        const bool Clobber = Def.Id == X86_INS_CALL;
        Values = Clobber || writesRegister(Def, R) ? definition(Prev, R)
                                                   : reg(Prev, R);
      } else if (Def.Id == X86_INS_PUSH && !Def.Operands.empty() &&
                 Def.Operands.front().size == 4)
        Values =
            Offset ? argumentAt(Prev, Offset - 4) : operand(Prev, 0, false);
      else if (Def.Id != X86_INS_CALL && !writesRegister(Def, X86_REG_ESP))
        Values = argumentAt(Prev, Offset);
      if (!add(Out, Values))
        return std::nullopt;
    }
    return Out;
  };
  auto Result = Compute();
  if (charge(Result ? Result->size() + 1 : 1))
    Known.emplace(Query, Result);
  return Result;
}
} // namespace neverd::registration_state

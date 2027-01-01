//===- COFFRegistrationEHBodyRange.cpp - Closed PE32 body extents --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exclude trailing callees from a registration body's inferred code range.

#include "../../ReadOnlyBytesIndex.h"
#include "COFFRegistrationEHDetail.h"

#include "neverd/loader/COFF/COFFRegistrationEH.h"
#include "neverd/loader/Limits.h"

#include "llvm/ADT/ScopeExit.h"

#include <algorithm>
#include <capstone/capstone.h>
#include <map>
#include <set>
#include <vector>

namespace neverd::coff_loader::registration_detail {
namespace {

std::optional<va_t>
checkBodyRange(const BinaryImage &Img, const ExceptionAddressRange &Range,
               const std::vector<va_t> &Roots, size_t &Work,
               std::optional<va_t> RequiredInstruction,
               IndexedPE32CodeBytes *CodeBytes = nullptr,
               bool JumpsMayLeave = false,
               std::map<va_t, va_t> *CodeTargets = nullptr) {
  if (Img.Arch != Arch::X86 || Img.Bits != Bitness::Bits32 ||
      Img.Format != BinaryFormat::COFF || !Range.isValid() ||
      Range.End > uint64_t(UINT32_MAX) + 1 || Roots.empty() ||
      Roots.size() > limits::kMaxRegistrationEHStateWork -
                         std::min(Work, limits::kMaxRegistrationEHStateWork))
    return std::nullopt;
  Work += Roots.size();
  csh Handle = 0;
  if (cs_open(CS_ARCH_X86, CS_MODE_32, &Handle) != CS_ERR_OK)
    return std::nullopt;
  const auto Close = llvm::scope_exit([&] { cs_close(&Handle); });
  if (cs_option(Handle, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK)
    return std::nullopt;
  auto *Instruction = cs_malloc(Handle);
  if (!Instruction)
    return std::nullopt;
  const auto Free = llvm::scope_exit([&] { cs_free(Instruction, 1); });
  std::vector<va_t> Pending = Roots;
  std::map<va_t, va_t> Decoded;
  std::map<va_t, std::vector<va_t>> AbsoluteOperands;
  va_t End = Range.Begin;
  while (!Pending.empty()) {
    va_t Address = Pending.back();
    Pending.pop_back();
    while (!Decoded.count(Address)) {
      if (Work >= limits::kMaxRegistrationEHStateWork ||
          !Range.contains(Address))
        return std::nullopt;
      ++Work;
      const va_t Begin = Address;
      size_t Remaining = std::min<uint64_t>(15, Range.End - Address);
      const uint8_t *Cursor = Img.readVA(Address, Remaining);
      if (!Cursor ||
          !cs_disasm_iter(Handle, &Cursor, &Remaining, &Address, Instruction) ||
          !Instruction->detail ||
          !Img.hasExecutableCodeOwnerRange(Begin, Instruction->size))
        return std::nullopt;
      const auto Next = Decoded.lower_bound(Begin);
      if ((Next != Decoded.end() && Next->first < Address) ||
          (Next != Decoded.begin() && std::prev(Next)->second > Begin))
        return std::nullopt;
      Decoded.emplace(Begin, Address);
      if (RequiredInstruction) {
        const bool Call = cs_insn_group(Handle, Instruction, CS_GRP_CALL);
        const bool Jump = cs_insn_group(Handle, Instruction, CS_GRP_JUMP);
        const auto &X86 = Instruction->detail->x86;
        const bool Direct =
            X86.op_count == 1 && X86.operands[0].type == X86_OP_IMM;
        auto &Operands = AbsoluteOperands[Begin];
        if (!Call && !Jump && X86.encoding.imm_size == 4) {
          const auto Field = Begin + X86.encoding.imm_offset;
          Operands.push_back(Field);
          // Only an immediate in an instruction we reached can name a
          // separate body. The immutable reads below verify its fixup
          // and the target against the encoded bytes.
          if (CodeTargets && (Instruction->id == X86_INS_PUSH ||
                              Instruction->id == X86_INS_MOV)) {
            const auto It = Img.CodeAddressRelocOperands.find(Field);
            if (It != Img.CodeAddressRelocOperands.end() &&
                It->second.EncodedValue == It->second.TargetVA)
              CodeTargets->try_emplace(It->second.TargetVA,
                                       It->second.TargetOwnerVA);
          }
        }
        if (X86.encoding.disp_size == 4 && (!(Call || Jump) || !Direct))
          Operands.push_back(Begin + X86.encoding.disp_offset);
      }
      End = std::max(End, Address);
      if (cs_insn_group(Handle, Instruction, CS_GRP_RET)) {
        if (Instruction->id != X86_INS_RET)
          return std::nullopt;
        break;
      }
      if (cs_insn_group(Handle, Instruction, CS_GRP_IRET))
        return std::nullopt;
      if (cs_insn_group(Handle, Instruction, CS_GRP_JUMP)) {
        const auto &X86 = Instruction->detail->x86;
        if (X86.op_count != 1 || X86.operands[0].type != X86_OP_IMM)
          return std::nullopt;
        const va_t Target = uint32_t(X86.operands[0].imm);
        if (Range.contains(Target))
          Pending.push_back(Target);
        else if (!JumpsMayLeave)
          return std::nullopt;
        if (Instruction->id == X86_INS_JMP)
          break;
      }
      // A compiler's `int3` after a call that does not return runs nothing on,
      // which is all a body closing before a frame's own entry has to say.
      if (JumpsMayLeave && Instruction->id == X86_INS_INT3)
        break;
      // Calls retain their ordinary continuation without absorbing the
      // callee. Traps conservatively retain fallthrough too: this boundary
      // proof must not invent a no-return contract or discard resumed code.
    }
  }
  if (RequiredInstruction) {
    if (!CodeBytes || !Decoded.count(*RequiredInstruction))
      return std::nullopt;
    for (auto It = Decoded.begin(); It != Decoded.end();) {
      const va_t Begin = It->first;
      va_t Limit = Begin;
      std::vector<va_t> Operands;
      do {
        Limit = It->second;
        const auto &Current = AbsoluteOperands.at(It->first);
        Operands.insert(Operands.end(), Current.begin(), Current.end());
        ++It;
      } while (It != Decoded.end() && It->first == Limit &&
               It->second - Begin <=
                   ::neverd::limits::loader::kMaxImageReadBytes);
      if (!CodeBytes->read(Begin, uint32_t(Limit - Begin), Operands))
        return std::nullopt;
    }
  }
  return End;
}
} // namespace

std::optional<va_t>
checkedRegistrationRangeEnd(const BinaryImage &Img,
                            const ExceptionAddressRange &Range,
                            const std::vector<va_t> &Roots, size_t &Work) {
  return checkBodyRange(Img, Range, Roots, Work, std::nullopt);
}

std::optional<ExceptionAddressRange>
checkedRegistrationFilterGap(const BinaryImage &Img,
                             const ExceptionAddressRange &Range,
                             const std::vector<va_t> &Roots,
                             const RegistrationChainInfo &Chain, size_t &Work) {
  // A guessed handler extent can reach the filter even when the
  // compiler put an ordinary address-taken routine between them.
  if (!Range.contains(Chain.ChainInstallVA))
    return std::nullopt;
  va_t Filter = Range.End;
  for (const auto &Scope : Chain.Scopes)
    if (Scope.FilterVA && Range.contains(Scope.FilterVA))
      Filter = std::min(Filter, Scope.FilterVA);
  if (Filter == Range.End || Filter <= Chain.ChainInstallVA)
    return std::nullopt;
  std::vector<va_t> Parent, Outlined;
  va_t Last = Chain.ChainInstallVA;
  for (auto Root : Roots) {
    if (Root < Filter) {
      Parent.push_back(Root);
      Last = std::max(Last, Root);
    } else {
      Outlined.push_back(Root);
    }
  }
  // Most frames only reference the CRT handler. Do not build a fixup
  // index without a possible target between the two parts.
  auto It = Img.CodeAddressRelocOperands.lower_bound(Range.Begin);
  const auto EndFields = Img.CodeAddressRelocOperands.lower_bound(Filter);
  for (; It != EndFields; ++It) {
    if (Work >= limits::kMaxRegistrationEHStateWork)
      return std::nullopt;
    ++Work;
    if (Last < It->second.TargetVA && It->second.TargetVA < Filter)
      break;
  }
  if (It == EndFields)
    return std::nullopt;

  // A gap requires independent closed code on both sides. In particular
  // an edge back from the filter into the gap invalidates the split.
  IndexedPE32CodeBytes Code(Img, Work, limits::kMaxRegistrationEHStateWork);
  std::map<va_t, va_t> Targets;
  auto End = checkBodyRange(Img, {Range.Begin, Filter}, Parent, Work,
                            Chain.ChainInstallVA, &Code, false, &Targets);
  if (!End || *End >= Filter)
    return std::nullopt;
  const auto At = Targets.lower_bound(*End);
  if (At == Targets.end() || At->first >= Filter ||
      !Img.hasExecutableCodeOwnerAt(At->second) ||
      !Img.relocatedTargetBelongsToOwner(At->first, At->second) ||
      !checkBodyRange(Img, {At->first, Filter}, {At->first}, Work, At->first,
                      &Code) ||
      !checkBodyRange(Img, {Filter, Range.End}, Outlined, Work, Filter, &Code))
    return std::nullopt;
  return ExceptionAddressRange{*End, Filter};
}

std::optional<std::vector<RegistrationFrameWord>>
checkedRegistrationStraightPrologue(const BinaryImage &Img, va_t Begin,
                                    va_t End, size_t &Work) {
  if (Img.Arch != Arch::X86 || Img.Bits != Bitness::Bits32 || Begin >= End)
    return std::nullopt;
  csh Handle = 0;
  if (cs_open(CS_ARCH_X86, CS_MODE_32, &Handle) != CS_ERR_OK)
    return std::nullopt;
  const auto Close = llvm::scope_exit([&] { cs_close(&Handle); });
  if (cs_option(Handle, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK)
    return std::nullopt;
  auto *Instruction = cs_malloc(Handle);
  if (!Instruction)
    return std::nullopt;
  const auto Free = llvm::scope_exit([&] { cs_free(Instruction, 1); });
  std::vector<RegistrationFrameWord> Words;
  for (va_t Address = Begin; Address < End;) {
    if (Work >= limits::kMaxRegistrationEHStateWork)
      return std::nullopt;
    ++Work;
    const va_t At = Address;
    size_t Remaining = std::min<uint64_t>(15, End - Address);
    const uint8_t *Cursor = Img.readVA(Address, Remaining);
    if (!Cursor ||
        !cs_disasm_iter(Handle, &Cursor, &Remaining, &Address, Instruction) ||
        !Instruction->detail ||
        !Img.hasExecutableCodeOwnerRange(At, Instruction->size) ||
        cs_insn_group(Handle, Instruction, CS_GRP_JUMP) ||
        cs_insn_group(Handle, Instruction, CS_GRP_CALL) ||
        cs_insn_group(Handle, Instruction, CS_GRP_RET) ||
        cs_insn_group(Handle, Instruction, CS_GRP_IRET) ||
        cs_insn_group(Handle, Instruction, CS_GRP_INT))
      return std::nullopt;
    const auto &X86 = Instruction->detail->x86;
    if (Instruction->id == X86_INS_MOV && X86.op_count == 2 &&
        X86.operands[0].type == X86_OP_MEM &&
        X86.operands[1].type == X86_OP_IMM && X86.operands[0].size == 4 &&
        X86.operands[0].mem.base == X86_REG_EBP &&
        X86.operands[0].mem.index == X86_REG_INVALID &&
        X86.operands[0].mem.segment == X86_REG_INVALID)
      Words.push_back(
          {int32_t(X86.operands[0].mem.disp), uint32_t(X86.operands[1].imm)});
  }
  return Words;
}

} // namespace neverd::coff_loader::registration_detail

namespace neverd::coff_loader {

std::set<va_t>
getX86RegistrationBodyInstructions(const BinaryImage &Image,
                                   const ExceptionFunction &Function) {
  std::set<va_t> Reached;
  if (Image.Arch != Arch::X86 || Image.Bits != Bitness::Bits32 ||
      !Function.Registration)
    return Reached;
  csh Handle = 0;
  if (cs_open(CS_ARCH_X86, CS_MODE_32, &Handle) != CS_ERR_OK)
    return Reached;
  const auto Close = llvm::scope_exit([&] { cs_close(&Handle); });
  if (cs_option(Handle, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK)
    return Reached;
  auto *Instruction = cs_malloc(Handle);
  if (!Instruction)
    return Reached;
  const auto Free = llvm::scope_exit([&] { cs_free(Instruction, 1); });
  std::vector<va_t> Pending{Function.CodeRange.Begin};
  std::vector<va_t> Finally;
  for (const RegistrationScopeRecord &Scope : Function.Registration->Scopes) {
    if (Scope.HandlerVA)
      Pending.push_back(Scope.HandlerVA);
    if (Scope.FilterVA)
      Pending.push_back(Scope.FilterVA);
    if (Scope.IsFinally && Scope.HandlerVA)
      Finally.push_back(Scope.HandlerVA);
  }
  size_t Work = 0;
  while (!Pending.empty()) {
    va_t Address = Pending.back();
    Pending.pop_back();
    while (Function.ownsCode(Address) && !Reached.count(Address) &&
           Work < limits::kMaxRegistrationEHStateWork) {
      ++Work;
      const va_t Begin = Address;
      size_t Remaining = 15;
      const uint8_t *Cursor = Image.readVA(Address, Remaining);
      if (!Cursor ||
          !cs_disasm_iter(Handle, &Cursor, &Remaining, &Address, Instruction) ||
          !Instruction->detail)
        break;
      Reached.insert(Begin);
      if (cs_insn_group(Handle, Instruction, CS_GRP_RET) ||
          cs_insn_group(Handle, Instruction, CS_GRP_IRET))
        break;
      const auto &X86 = Instruction->detail->x86;
      const bool Direct =
          X86.op_count == 1 && X86.operands[0].type == X86_OP_IMM;
      if (cs_insn_group(Handle, Instruction, CS_GRP_JUMP)) {
        if (Direct)
          Pending.push_back(uint32_t(X86.operands[0].imm));
        if (Instruction->id == X86_INS_JMP)
          break;
      } else if (cs_insn_group(Handle, Instruction, CS_GRP_CALL) && Direct) {
        // The normal path's call of a `__finally` body, past what the runtime's
        // way in reloads first.
        const va_t Target = uint32_t(X86.operands[0].imm);
        if (llvm::any_of(Finally, [&](va_t Root) {
              return Target >= Root &&
                     Target - Root <=
                         ::neverd::limits::loader::kMaxRegistrationBodyReload;
            }))
          Pending.push_back(Target);
      }
    }
  }
  return Reached;
}

std::set<va_t> getX86FinallyInteriors(const BinaryImage &Image,
                                      const ExceptionFunction &Function) {
  std::set<va_t> Interiors;
  if (Image.Arch != Arch::X86 || Image.Bits != Bitness::Bits32 ||
      !Function.Registration ||
      llvm::none_of(Function.Registration->Scopes,
                    [](const RegistrationScopeRecord &Scope) {
                      return Scope.IsFinally && Scope.HandlerVA;
                    }))
    return Interiors;
  csh Handle = 0;
  if (cs_open(CS_ARCH_X86, CS_MODE_32, &Handle) != CS_ERR_OK)
    return Interiors;
  const auto Close = llvm::scope_exit([&] { cs_close(&Handle); });
  if (cs_option(Handle, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK)
    return Interiors;
  auto *Instruction = cs_malloc(Handle);
  if (!Instruction)
    return Interiors;
  const auto Free = llvm::scope_exit([&] { cs_free(Instruction, 1); });
  // Whether the instruction does nothing but set registers and flags.  The
  // stack pointer and the frame pointer are the runtime's.
  const auto OnlySetsRegisters = [&] {
    for (const auto Group : {CS_GRP_JUMP, CS_GRP_CALL, CS_GRP_RET, CS_GRP_IRET,
                             CS_GRP_INT, CS_GRP_PRIVILEGE})
      if (cs_insn_group(Handle, Instruction, Group))
        return false;
    const auto &X86 = Instruction->detail->x86;
    for (uint8_t I = 0; I < X86.op_count; ++I)
      if (X86.operands[I].type == X86_OP_MEM &&
          (X86.operands[I].access & CS_AC_WRITE))
        return false;
    cs_regs Read, Written;
    uint8_t ReadCount = 0, WrittenCount = 0;
    if (cs_regs_access(Handle, Instruction, Read, &ReadCount, Written,
                       &WrittenCount) != CS_ERR_OK)
      return false;
    return WrittenCount &&
           std::all_of(Written, Written + WrittenCount, [](uint16_t Reg) {
             return Reg != X86_REG_ESP && Reg != X86_REG_EBP;
           });
  };
  size_t Work = 0;
  for (const RegistrationScopeRecord &Scope : Function.Registration->Scopes) {
    if (!Scope.IsFinally || !Scope.HandlerVA)
      continue;
    for (va_t Address = Scope.HandlerVA;
         Function.ownsCode(Address) &&
         Work < limits::kMaxRegistrationEHStateWork;
         ++Work) {
      size_t Remaining = 15;
      const uint8_t *Cursor = Image.readVA(Address, Remaining);
      if (!Cursor ||
          !cs_disasm_iter(Handle, &Cursor, &Remaining, &Address, Instruction) ||
          !Instruction->detail || !OnlySetsRegisters())
        break;
      Interiors.insert(Address);
    }
  }
  return Interiors;
}

} // namespace neverd::coff_loader

namespace neverd::coff_loader::registration_detail {

bool checkedRegistrationBodyClosesBefore(const BinaryImage &Img, va_t Begin,
                                         va_t Boundary, size_t &Work) {
  return checkBodyRange(Img, {Begin, Boundary}, {Begin}, Work, std::nullopt,
                        nullptr, /*JumpsMayLeave=*/true)
      .has_value();
}

bool checkedRegistrationBodyOwnsInstruction(const BinaryImage &Img,
                                            const ExceptionAddressRange &Range,
                                            va_t Entry, va_t Instruction,
                                            size_t &Work,
                                            IndexedPE32CodeBytes &CodeBytes) {
  if (!Range.contains(Instruction))
    return false;
  return bool(
      checkBodyRange(Img, Range, {Entry}, Work, Instruction, &CodeBytes));
}

} // namespace neverd::coff_loader::registration_detail

//===- X86LinuxCall.cpp - Linked Linux assembly helpers ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bind register-only machine calls before SSA. These routines are called
/// from inline assembly; neither their results nor their preserved registers
/// can be derived from the platform C convention.
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/X86/X86LinuxCall.h"

#include "neverd/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedCallTarget.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/loader/LinuxKernelTypes.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Support/Endian.h"

#include <initializer_list>

namespace neverd {
namespace {
using namespace x86reg;

llvm::StringRef helperName(const BinaryImage &Image, va_t Target) {
  const auto *S = Image.findSymbolAt(Target);
  if (!S || S->Origin != NameOrigin::Stated || S->IsBoundaryGuess ||
      S->IsSection || !Image.isCodeAddress(Target) ||
      Image.functionHasBytePatch(Target))
    return {};
  // putuser.S exports this inner label as STT_NOTYPE, not STT_FUNC.
  if (!S->IsFunc &&
      !llvm::StringRef(S->Name).starts_with("__put_user_nocheck_"))
    return {};
  return S->Name;
}

bool userWord(llvm::StringRef Name, llvm::StringRef Prefix) {
  if (!Name.consume_front(Prefix))
    return false;
  Name.consume_front("nocheck_");
  return Name == "1" || Name == "2" || Name == "4";
}

// A static-call site can be patched or point at a different implementation.
// Require the linked jump and the complete matching save/call/restore thunk.
bool isPreemptThunk(const BinaryImage &Image, va_t Address,
                    llvm::StringRef Name) {
  if (!Name.consume_front("__SCT__") ||
      (Name != "preempt_schedule" && Name != "preempt_schedule_notrace"))
    return false;
  const auto *Jump = Image.readVA(Address, 5);
  if (!Jump || !Image.isCodeRange(Address, 5))
    return false;
  const auto Branch = decodeDirectBranch(Arch::X86, Image.Mode, Jump, 5,
                                         Address, {.Jumps = true});
  if (!Branch || !Branch->target())
    return false;
  const va_t Start = *Branch->target();
  const auto *Code = Image.readVA(Start, 12);
  if (!Code || !Image.isCodeRange(Start, 12) ||
      Image.hasBytePatchIn(Start, 12) || Code[0] != 0x50 || Code[1] != 0x51 ||
      Code[2] != 0x52 || Code[8] != 0x5a || Code[9] != 0x59 ||
      Code[10] != 0x58 || Code[11] != 0xc3)
    return false;
  const auto Call = decodeDirectBranch(Arch::X86, Image.Mode, Code + 3, 5,
                                       Start + 3, {.Calls = true});
  return Call && Call->target() && helperName(Image, *Call->target()) == Name;
}

constexpr uint32_t family(uint64_t Reg) { return 1u << (Reg / 8); }
constexpr uint32_t Volatile = family(RAX) | family(RCX) | family(RDX);

X86LinuxCall registers(std::initializer_list<uint64_t> Inputs,
                       std::optional<uint64_t> Output, uint32_t Writes) {
  X86LinuxCall Call;
  for (auto Reg : Inputs)
    Call.Arguments.Parameters.push_back(
        {SourceABICarrierKind::IntegerRegister, Reg, 0, 4});
  Call.Result = Output;
  Call.Preserved = Volatile & ~Writes;
  return Call;
}

std::optional<X86LinuxCall> i386LinuxAssemblyCall(const BinaryImage &Image,
                                                  const Symbol &S) {
  const auto Target = S.Addr;
  const llvm::StringRef Name(S.Name);
  // arch/x86/lib/{get,put}user.S: get returns data:status in EDX:EAX.
  // put takes the pointer in ECX, which becomes its status, not EAX.
  if (userWord(Name, "__get_user_"))
    return registers({RAX}, RAX, family(RAX) | family(RDX));
  if (userWord(Name, "__put_user_"))
    return registers({RAX, RCX}, RCX, family(RCX));
  if (Name == "__put_user_8" || Name == "__put_user_nocheck_8")
    return registers({RAX, RDX, RCX}, RCX, family(RCX));
  // atomic64_32.h uses S, b, c as inputs and the early-clobber A pair.
  if (Name == "atomic64_xchg_cx8" || Name == "atomic64_xchg_386")
    return registers({RSI, RBX, RCX}, RAX, family(RAX) | family(RDX));
  // inc/dec use ESI alone. ECX is scratch and the old EDX:EAX pair
  // does not feed either operation.
  if (Name == "atomic64_inc_return_cx8" || Name == "atomic64_dec_return_cx8")
    return registers({RSI}, RAX, Volatile);
  // These PnP queries have prototypes (void). A partial AL definition
  // (the boolean result or a byte-wide port write in the body) does not
  // consume an EAX argument.
  if (S.Size &&
      (Name == "x86_pnpbios_disabled" || Name == "isapnp_isolate_rdp_select")) {
    auto Call = registers({}, RAX, Volatile);
    if (Name == "x86_pnpbios_disabled")
      Call.ResultBytes = 1;
    return Call;
  }
  if (isPreemptThunk(Image, Target, Name))
    return registers({}, std::nullopt, 0);
  if (Name == "__sw_hweight32") {
    const auto Size = S.Size;
    const auto *Code = Size >= 3 ? Image.readVA(Target, Size) : nullptr;
    if (Code && Code[0] == 0x52 && Code[Size - 2] == 0x5a &&
        Code[Size - 1] == 0xc3)
      return registers({RAX}, RAX, family(RAX));
  }
  return std::nullopt;
}

bool i386LinuxPairResult(llvm::StringRef Name, bool WidePhysical) {
  if (Name == "memblock_phys_alloc_range" || Name == "__find_max_addr")
    return WidePhysical;
  // Const-propagating a fixed MSR number changes the inputs, not the
  // unsigned long long result. Do not match arbitrary dot suffixes.
  if (Name == "native_read_msr")
    return true;
  if (Name.consume_front("native_read_msr.constprop."))
    return !Name.empty() &&
           Name.find_first_not_of("0123456789") == llvm::StringRef::npos;
  return userWord(Name, "__get_user_") ||
         llvm::StringSwitch<bool>(Name)
             .Cases({"atomic64_xchg_cx8", "atomic64_xchg_386"}, true)
             .Cases({"atomic64_inc_return_cx8", "atomic64_dec_return_cx8"},
                    true)
             .Cases({"memparse", "simple_strtoull", "div64_u64"}, true)
             .Cases({"prb_next_seq", "pvclock_clocksource_read"}, true)
             .Default(false);
}
// A paravirt slot is mutable. Its initial contents alone do not prove a
// calling convention. Link the patch record, actual indirect instruction,
// exact slot of pv_ops and its initial native helper together.
void indexIRQSites(const BinaryImage &Image, X86LinuxCalls &Calls) {
  const auto *Section = Image.getSectionByName(".parainstructions");
  constexpr unsigned Record = 16;
  if (!Section || !Section->Size || Section->Size % Record ||
      Section->Size != Section->FileSz ||
      Image.hasBytePatchIn(Section->VA, Section->Size))
    return;
  const auto *Bytes = Image.readVA(Section->VA, Section->Size);
  if (!Bytes)
    return;
  const Symbol *Table = nullptr;
  llvm::DenseMap<va_t, bool> Helpers;
  for (const auto &S : Image.Symbols) {
    if (S.IsSection || S.IsBoundaryGuess || S.Origin != NameOrigin::Stated)
      continue;
    if (!S.IsFunc && S.Name == "pv_ops") {
      if (Table)
        return;
      Table = &S;
    } else if (S.IsFunc &&
               (S.Name == "native_save_fl" ||
                S.Name == "pv_native_irq_enable" ||
                S.Name == "pv_native_irq_disable") &&
               Image.isCodeAddress(S.Addr) &&
               !Image.functionHasBytePatch(S.Addr)) {
      const auto *Body = Image.readVA(S.Addr, 2);
      if (Body &&
          ((S.Name == "native_save_fl" && Body[0] == 0x9c && Body[1] == 0x58) ||
           (S.Name == "pv_native_irq_enable" && Body[0] == 0xfb) ||
           (S.Name == "pv_native_irq_disable" && Body[0] == 0xfa)))
        Helpers.try_emplace(S.Addr, S.Name == "native_save_fl");
    }
  }
  if (!Table || Table->Size < 8 || Helpers.empty())
    return;
  using namespace llvm::support;
  for (uint64_t I = 0; I < Section->Size; I += Record) {
    const auto *Site = Bytes + I;
    const va_t PC = endian::read64le(Site);
    const uint64_t Offset = Site[8] * 8u;
    if (Site[9] != 6 || PC > UINT64_MAX - 6 || Offset > Table->Size - 8 ||
        Table->Addr > UINT64_MAX - Offset)
      continue;
    const va_t Slot = Table->Addr + Offset;
    const auto *Value = Image.readVA(Slot, 8);
    if (!Value || Image.hasBytePatchIn(Slot, 8))
      continue;
    const auto It = Helpers.find(endian::read64le(Value));
    if (It == Helpers.end())
      continue;
    const auto *Code = Image.readVA(PC, 6);
    if (!Code || Code[0] != 0xff || Code[1] != 0x15 ||
        PC + 6 + static_cast<int32_t>(endian::read32le(Code + 2)) != Slot ||
        !Image.isCodeRange(PC, 6) || Image.hasBytePatchIn(PC, 6))
      continue;
    Calls.IRQSites.try_emplace(
        PC, X86LinuxCalls::Paravirt{Slot, It->first, It->second});
  }
}
} // namespace

std::shared_ptr<const X86LinuxCalls> x86LinuxCalls(const BinaryImage &Image) {
  if ((Image.Arch != Arch::X86 && Image.Arch != Arch::X64) || !Image.isELF() ||
      !isLinuxKernelTypeImage(Image))
    return {};
  auto Calls = std::make_shared<X86LinuxCalls>();
  if (Image.Arch == Arch::X64) {
    indexIRQSites(Image, *Calls);
    return Calls;
  }
  // linux/initrd.h declares phys_initrd_start as phys_addr_t. Its
  // linked storage distinguishes 64-bit physical addresses on i386.
  const bool WidePhysical = llvm::any_of(Image.Symbols, [](const Symbol &S) {
    return !S.IsFunc && !S.IsSection && S.Origin == NameOrigin::Stated &&
           S.Name == "phys_initrd_start" && S.Size == 8;
  });
  llvm::DenseMap<va_t, const Symbol *> Selected;
  for (const auto &S : Image.Symbols) {
    if (S.IsSection || S.IsBoundaryGuess || S.Origin != NameOrigin::Stated)
      continue;
    if (!S.IsFunc &&
        !llvm::StringRef(S.Name).starts_with("__put_user_nocheck_")) {
      // asm/mshyperv.h: control, input and output addresses are pairs.
      // clocksource.read is the first field and takes the source itself.
      if (S.Size == 4 && S.Name == "hv_hypercall_pg" &&
          !Image.hasBytePatchIn(S.Addr, 4))
        Calls->WideSlots.try_emplace(
            S.Addr,
            registers({RAX, RDX, RCX, RBX, RSI, RDI}, RAX, Volatile).Arguments);
      else if (S.Name == "clocksource_acpi_pm" && S.Size > 4 &&
               !Image.hasBytePatchIn(S.Addr, 4)) {
        if (const auto *Field = Image.readVA(S.Addr, 4)) {
          const auto Name =
              helperName(Image, llvm::support::endian::read32le(Field));
          if (Name == "acpi_pm_read" || Name == "acpi_pm_read_slow")
            Calls->WideSlots.try_emplace(
                S.Addr, registers({RAX}, RAX, Volatile).Arguments);
        }
      }
      continue;
    }
    auto ABI = i386LinuxAssemblyCall(Image, S);
    const bool Pair = i386LinuxPairResult(S.Name, WidePhysical);
    if ((!ABI && !Pair) || !Image.isCodeAddress(S.Addr) ||
        Image.functionHasBytePatch(S.Addr) ||
        !Selected.try_emplace(S.Addr, &S).second)
      continue;
    if (ABI)
      Calls->Direct.try_emplace(S.Addr, std::move(*ABI));
    if (Pair)
      Calls->Pairs.insert(S.Addr);
  }
  // Match findSymbolAt's first non-section identity without rescanning a
  // vmlinux symbol table once for every candidate.
  for (const auto &S : Image.Symbols) {
    if (Selected.empty())
      break;
    if (S.IsSection)
      continue;
    const auto It = Selected.find(S.Addr);
    if (It == Selected.end())
      continue;
    if (It->second != &S) {
      Calls->Direct.erase(S.Addr);
      Calls->Pairs.erase(S.Addr);
    }
    Selected.erase(It);
  }
  return Calls;
}

const FixedIntegerCallArguments *
X86LinuxCalls::wideSlotCall(const BinaryImage &Image, const LowFunc &Func,
                            const LowBlock &Block, size_t Index,
                            std::optional<va_t> Slot, size_t &Work) const {
  if (WideSlots.empty())
    return nullptr;
  if (!Slot && Block.Preds.size() == 1 && Block.ExceptionalPreds.empty() &&
      Block.StartAddr != Func.Entry &&
      !Func.ModuleAnalysisRoots.count(Block.StartAddr) &&
      Index < limits::kMaxCallSetupStackProofWork &&
      Work >= Func.Blocks.size()) {
    // The page pointer can be null-checked in the immediate dominator
    // before a reload from a local. Reuse the ordinary slot and alias proof
    // on that single incoming edge. Do not fold the mutable pointer itself.
    Work -= Func.Blocks.size();
    const auto P = llvm::find_if(Func.Blocks, [&](const LowBlock &B) {
      return B.Id == Block.Preds.front();
    });
    if (P != Func.Blocks.end() && P->Id != Block.Id &&
        P->Ops.size() < limits::kMaxCallSetupStackProofWork - Index &&
        llvm::is_contained(P->Succs, Block.Id) &&
        llvm::any_of(P->Ops, [&](const LowOp &Op) {
          return Op.NumInputs && Op.Inputs[0].isConst() &&
                 WideSlots.contains(Op.Inputs[0].Offset);
        })) {
      LowBlock Path;
      Path.Ops.assign(P->Ops.begin(), P->Ops.end());
      Path.Ops.insert(Path.Ops.end(), Block.Ops.begin(),
                      Block.Ops.begin() + Index + 1);
      const auto Targets =
          resolveLowBlockCallTargets(Path, Arch::X86, &Work, &Image);
      if (auto T = Targets.find(Path.Ops.size() - 1);
          T != Targets.end() && T->second.ThroughSlot)
        Slot = T->second.Address;
    }
  }
  if (!Slot)
    return nullptr;
  auto It = WideSlots.find(*Slot);
  return It == WideSlots.end() ? nullptr : &It->second;
}

namespace {
bool immediate(const MedVar &V, uint64_t Value) {
  return V.isConst() && V.ConstVal == Value &&
         !isAddressProvenance(V.Provenance);
}

// arch/x86/pci/pcbios.c uses a six-byte far pointer in a padded structure.
// ECX is the result, not the input of a read. Preserve EDX (the saved IRQ
// flags) across a read, and both SI/DI in all four contracts.
uint8_t pciInputs(const BinaryImage &Image, llvm::StringRef Caller,
                  const MedOp &Op) {
  if (!Op.Inputs[1].isConst())
    return 0;
  const va_t Address = Op.Inputs[1].ConstVal;
  const auto *Slot = Image.findSymbolAt(Address);
  if (!Slot || Slot->IsFunc || Slot->IsBoundaryGuess ||
      Slot->Origin != NameOrigin::Stated || Slot->Size < 6 ||
      Image.hasBytePatchIn(Address, 6))
    return 0;
  const auto &AX = Op.Inputs[2], &BX = Op.Inputs[3];
  if (Slot->Name == "bios32_indirect" && immediate(AX, 0x49435024) &&
      immediate(BX, 0)) // BIOS32 lookup of "$PCI"
    return 0x33;
  if (Slot->Name != "pci_indirect")
    return 0;
  if (immediate(AX, 0xb101))
    return 0x31; // PCI BIOS present
  if (immediate(AX, 0xb10e) && immediate(BX, 0))
    return 0x33; // routing options
  if (Caller == "pci_bios_read" && Op.Inputs[6].isConst() &&
      Op.Inputs[6].ConstVal == Address)
    return 0x3b;
  return 0;
}

// kvm_para.h: the number is in AX, at most four inputs in BX/CX/DX/SI,
// the result in AX. In particular R10 can carry a live loop index across
// the call. Forward the original SSA values, not unrelated asm outputs.
bool forwardHighPair(MedBlock &B, size_t Index) {
  auto &Call = B.Ops[Index];
  if (!Index)
    return false;
  const auto &Pair = B.Ops[Index - 1];
  if (Pair.Opcode != NdOp::CONCAT || Pair.NumInputs != 2 ||
      Pair.Addr != Call.Addr || !(Pair.Output == Call.Inputs[7]) ||
      Pair.Inputs[0].Size != 8 || Pair.Inputs[1].Size != 8)
    return false;
  for (size_t I = Index + 1; I < B.Ops.size() && B.Ops[I].Addr == Call.Addr;
       ++I) {
    auto &Op = B.Ops[I];
    if (Op.Opcode != NdOp::SUBBYTES || Op.NumInputs != 2 ||
        !(Op.Inputs[0] == Call.Output) || Op.Output.Size != 8 ||
        !Op.Inputs[1].isConst())
      continue;
    const auto Offset = Op.Inputs[1].ConstVal;
    if (Offset == 48 || Offset == 56) {
      Op.Opcode = NdOp::COPY;
      Op.NumInputs = 1;
      Op.Inputs[0] = Pair.Inputs[Offset == 48 ? 1 : 0];
    }
  }
  return true;
}
} // namespace

void bindX86LinuxExchanges(const BinaryImage &Image, MedFunc &Func) {
  for (auto &B : Func.Blocks)
    for (size_t I = 0; I < B.Ops.size(); ++I) {
      auto &Op = B.Ops[I];
      if (Op.Dead || Op.Opcode != NdOp::INTRINSIC ||
          !hasValidMedIntrinsicId(Op))
        continue;
      const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
      if (!x86RegisterExchange(Id) ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        continue;
      const auto Shape = x86SystemStateMedShape(Op, Image.Arch);
      if (Shape.ExchangeMask || !x86SystemStateShapeIsValid(Id, Shape))
        continue;
      const auto Caller = helperName(Image, Func.Entry);
      if (Caller.empty())
        continue;
      const bool Far = Id == Intrinsic::X86FarCall32;
      uint8_t Mask = 0;
      if (Far)
        Mask = pciInputs(Image, Caller, Op);
      else if (immediate(Op.Inputs[1], 0x564d5868) &&
               immediate(Op.Inputs[2], UINT32_MAX) &&
               immediate(Op.Inputs[3], 10) && immediate(Op.Inputs[4], 0))
        Mask = 0x0f; // VMware GETVERSION
      else if (Image.Arch == Arch::X86 &&
               Caller == "kvm_smp_send_call_func_ipi" &&
               immediate(Op.Inputs[1], 11))
        Mask = 0x03; // KVM_HC_SCHED_YIELD
      else if (Image.Arch == Arch::X64 &&
               ((Caller == "__send_ipi_mask" && immediate(Op.Inputs[1], 10)) ||
                (Caller == "kvm_init_platform" &&
                 Id == Intrinsic::X86GuestVmmcall)) &&
               forwardHighPair(B, I))
        Mask = 0x3f;
      if (!Mask)
        continue;
      const unsigned Start = Far ? 2 : 1;
      unsigned Next = Start;
      for (unsigned R = 0; R < 6; ++R)
        if (Mask & (1u << R))
          Op.Inputs[Next++] = Op.Inputs[Start + R];
      Op.Inputs[Next++] = MedVar::makeConst(Mask, 1);
      Op.NumInputs = Next;
    }
}

void foldI386UnreadMerges(MedFunc &Func) {
  if (Func.SkippedSSA || Func.FPReturnViaX87 || Func.ExplicitX87ReturnValue ||
      Func.ReturnsVectorRegister || !Func.MultiReturn.empty())
    return;
  llvm::SmallVector<MedOp *, 8> Merges;
  size_t Count = 0;
  for (auto &B : Func.Blocks) {
    if (!B.ExceptionalPreds.empty() || !B.ExceptionalSuccs.empty())
      return;
    Count += B.Ops.size() + B.Phis.size();
    for (size_t I = 0; I < B.Ops.size(); ++I) {
      auto &Op = B.Ops[I];
      if (Op.Dead || Op.NumInputs != 2 || Op.Output.Kind != MedVar::Temp ||
          Op.Output.Size != 4 || medReadsInputsWhole(Op))
        continue;
      // The high slice of a CONCAT can be defined well before the first
      // full-width read. Its position, not adjacency, proves which bytes
      // it contributes. Do not move or drop its defining operation.
      if (Op.Opcode == NdOp::CONCAT &&
          (Op.Inputs[1].Size == 1 || Op.Inputs[1].Size == 2) &&
          Op.Inputs[0].Size + Op.Inputs[1].Size == Op.Output.Size) {
        Merges.push_back(&Op);
        continue;
      }
      // SETcc is lifted as (edx & ~255) | zext(condition).
      if (!I || Op.Opcode != NdOp::INT_OR || Op.Inputs[1].Size != 4)
        continue;
      const auto &Hi = B.Ops[I - 1];
      if (Hi.Opcode == NdOp::INT_AND && Hi.NumInputs == 2 &&
          Hi.Output.Kind == MedVar::Temp && Hi.Output.Size == 4 &&
          Hi.Output == Op.Inputs[0] && immediate(Hi.Inputs[1], 0xffffff00))
        Merges.push_back(&Op);
    }
  }
  if (Merges.empty())
    return;
  MedByteDemand Demand(getTargetRegInfo(Arch::X86), false);
  Demand.reserve(Count);
  for (const auto &Call : Func.CallInfos)
    for (const auto &Arg : Call.Args)
      Demand.need(Arg, medBytesOf(Arg));
  for (const auto &B : Func.Blocks) {
    for (const auto &Phi : B.Phis)
      Demand.define(Phi);
    for (const auto &Op : B.Ops)
      Demand.define(Op);
  }
  Demand.settle();
  for (MedOp *Op : Merges) {
    const auto LowBytes = Op->Opcode == NdOp::CONCAT ? Op->Inputs[1].Size : 1;
    if (Demand.bytesRead(Op->Output) >> LowBytes)
      continue;
    Op->Opcode = Op->Opcode == NdOp::CONCAT ? NdOp::INT_ZEXT : NdOp::COPY;
    Op->Inputs[0] = Op->Inputs[1];
    Op->NumInputs = 1;
  }
}

} // namespace neverd

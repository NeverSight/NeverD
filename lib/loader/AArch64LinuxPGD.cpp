//===- AArch64LinuxPGD.cpp - nVHE page-table handoff ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64LinuxEntry.h"
#include "AArch64LinuxVectors.h"

#include "neverd/loader/Limits.h"
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/ISAEncoding.h"

#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallVector.h"

#include <array>
#include <capstone/capstone.h>

namespace neverd {
namespace linux_arm64 {
namespace {

using ABI = AArch64LinuxRoutineABI;
using Transfer = AArch64LinuxKernelMetadata::PGDTransfer;
constexpr uint64_t HandlerBytes = 16 * 4;

// Only link the three separately callable objects when the host service
// passes its first five saved arguments to the caller, the latter calls
// the checked idmap entry with a physical address, and the supplied
// continuation exits through the host restore. Nothing here makes any
// other BLR, or an arbitrary RET Xn, non-returning.
struct Text {
  va_t Begin, End;
  const uint8_t *Bytes;
  bool contains(va_t PC) const { return PC >= Begin && PC < End && !(PC & 3); }
  uint32_t word(va_t PC) const {
    return readLE<uint32_t>(Bytes + (PC - Begin));
  }

  // The saved context pointer and return temporary are not ABI constants.
  // Recover their registers from MOV and SXTW, and check the matching
  // spill/reload, all five loads, and the write back to host X1.
  std::optional<va_t> service() const {
    std::optional<va_t> Handler;
    for (va_t PC = Begin; End - PC >= HandlerBytes; PC += 4) {
      if (word(PC + 20) != 0xf9400400) // LDR X0,[X0,#8]
        continue;
      const unsigned Host = word(PC + 16) & 31;
      const unsigned Result = word(PC + 40) & 31;
      if (Host < 19 || Host > 28 || Result == Host || Result == 31 ||
          word(PC) != 0xd503233f || word(PC + 4) != 0xa9be7bfd ||
          word(PC + 8) != (0xf9000be0 | Host) || word(PC + 12) != 0x910003fd ||
          word(PC + 16) != (0xaa0003e0 | Host) ||
          word(PC + 24) != (0xa9410801 | (Host << 5)) ||
          word(PC + 28) != (0xf9401003 | (Host << 5)) ||
          word(PC + 32) != (0xb9402804 | (Host << 5)) ||
          !branch::A64BranchLink.matches(word(PC + 36)) ||
          word(PC + 40) != (0x93407c00 | Result) ||
          word(PC + 44) != (0xf9000400 | (Host << 5) | Result) ||
          word(PC + 48) != (0xf9400be0 | Host) || word(PC + 52) != 0xa8c27bfd ||
          word(PC + 56) != 0xd50323bf || word(PC + 60) != 0xd65f03c0)
        continue;
      if (Handler)
        return std::nullopt;
      Handler = PC;
    }
    return Handler;
  }
};

// On a stripped Image there is no offset symbol. Require an independent
// load in the verified host panic handoff, not just an address in rodata.
std::optional<va_t> offsetSlot(const BinaryImage &Image,
                               const AArch64LinuxKernelMetadata &K,
                               const Text &Code, va_t Panic) {
  if (K.HypPhysvirtOffset)
    return K.HypPhysvirtOffset;
  const auto [Start, End] = K.UnnamedHypROData;
  if (Start >= End || !Code.contains(Panic))
    return std::nullopt;
  for (const auto &Sym : Image.Symbols) {
    if (Sym.Addr != Panic || !Sym.IsFunc || Sym.Size > Code.End - Panic)
      continue;
    for (va_t PC = Panic; PC + 12 <= Panic + Sym.Size; PC += 4) {
      const auto Page = aarch64::decodePCRelativeAddress(Code.word(PC), PC);
      const auto Load = Code.word(PC + 4);
      if (!Page || (Code.word(PC) & 31) != 6 ||
          (Load & 0xffc003ff) != 0xf94000c6 ||
          Code.word(PC + 8) != 0x8b0603de) // ADD LR,LR,X6
        continue;
      const auto Slot =
          relativeAddress(*Page, branch::A64AddImm12.extract(Load) * 8);
      if (Slot && *Slot >= Start && *Slot < End && End - *Slot >= 8 &&
          fileBytes(Image, *Slot, 8))
        return Slot;
    }
  }
  return std::nullopt;
}

struct Pointer {
  enum Kind { Unknown, Linked, Delta, Physical } Form = Unknown;
  va_t Address = 0;
  bool operator==(const Pointer &) const = default;
};
using Registers = std::array<Pointer, 31>;

struct Handoff {
  const BinaryImage &Image;
  const AArch64LinuxKernelMetadata &K;
  Text Code;
  llvm::ArrayRef<AArch64LinuxPhysicalPatch> Patches;
  std::optional<va_t> Slot;
  csh Handle;
  cs_insn *Insn;
  Transfer Call;
  unsigned Continuation;
  size_t Remaining = limits::loader::kMaxImageReadBytes;

  // This is a must analysis. A page address can live across an earlier
  // C call in a saved register. Invalidate every other write (including
  // W views, load pairs and writeback) before considering a new fact.
  bool step(Registers &State, va_t PC, uint32_t W) const {
    const unsigned D = W & 31, N = (W >> 5) & 31, M = (W >> 16) & 31;
    Pointer Result;
    if (const auto Address = aarch64::decodePCRelativeAddress(W, PC)) {
      Result = {Pointer::Linked, *Address};
    } else if ((W & 0xffc00000) == 0x91000000 && N < 31 &&
               State[N].Form == Pointer::Linked) {
      if (auto A =
              relativeAddress(State[N].Address, branch::A64AddImm12.extract(W)))
        Result = {Pointer::Linked, *A};
    } else if ((W & 0xffc00000) == 0xf9400000 && N < 31 && Slot &&
               State[N].Form == Pointer::Linked &&
               relativeAddress(State[N].Address,
                               branch::A64AddImm12.extract(W) * 8) == Slot) {
      Result.Form = Pointer::Delta;
    } else if ((W & 0xffffffe0) == 0xd2800000 &&
               K.isPhysvirtOffsetSite(Image, PC)) {
      Result.Form = Pointer::Delta;
    } else if ((W & 0xffe0fc00) == 0x8b000000 && N < 31 && M < 31) {
      if (State[N].Form == Pointer::Linked && State[M].Form == Pointer::Delta)
        Result = {Pointer::Physical, State[N].Address};
      if (State[M].Form == Pointer::Linked && State[N].Form == Pointer::Delta)
        Result = {Pointer::Physical, State[M].Address};
    }
    if (!clobber(State, PC, Code.Bytes + (PC - Code.Begin)))
      return false;
    if (D < 31 && Result.Form != Pointer::Unknown)
      State[D] = Result;
    return true;
  }

  bool clobber(Registers &State, va_t PC, const uint8_t *Cursor) const {
    size_t Bytes = 4;
    uint64_t Address = PC;
    if (!cs_disasm_iter(Handle, &Cursor, &Bytes, &Address, Insn) || Bytes)
      return false;
    cs_regs Reads, Writes;
    uint8_t NR, NW;
    if (cs_regs_access(Handle, Insn, Reads, &NR, Writes, &NW) != CS_ERR_OK)
      return false;
    for (unsigned I = 0; I < NW; ++I) {
      const auto R = Writes[I];
      if (R >= AARCH64_REG_W0 && R <= AARCH64_REG_W30)
        State[R - AARCH64_REG_W0] = {};
      else if (R >= AARCH64_REG_X0 && R <= AARCH64_REG_X28)
        State[R - AARCH64_REG_X0] = {};
      else if (R == AARCH64_REG_FP)
        State[29] = {};
      else if (R == AARCH64_REG_LR)
        State[30] = {};
    }
    return true;
  }

  // CFI failure retains its independent BRK. A return from the switch
  // has no relationship to this guard or to a neighbouring BUG/WARN.
  bool typeGuard(va_t PC) const {
    if (PC - Code.Begin < 20 || Code.End - PC < 8 || Call.Switch < 4)
      return false;
    const unsigned R = (Code.word(PC + 4) >> 5) & 31;
    const auto Lo = Code.word(PC - 16), Hi = Code.word(PC - 12);
    const auto *Hash = fileBytes(Image, Call.Switch - 4, 4, true);
    return Hash && Code.word(PC + 4) == (0xd63f0000 | R << 5) &&
           Code.word(PC) == (0xd4304400 | R << 5) &&
           Code.word(PC - 4) == 0x54000040 && // B.EQ +8
           Code.word(PC - 8) == 0x6b11021f && // CMP W16,W17
           (Lo & 0xffe0001f) == 0x72800011 && (Hi & 0xffe0001f) == 0x72a00011 &&
           Code.word(PC - 20) == (0xb85fc010 | R << 5) &&
           readLE<uint32_t>(Hash) ==
               (((Lo >> 5) & 65535) | (((Hi >> 5) & 65535) << 16)) &&
           !K.mayPatchInstructions(Image, Call.Switch - 4, Call.Switch);
  }

  // Check both versions of ordinary patches. Only a straight-line
  // replacement can rejoin here. Its possible register writes remove
  // facts on that path; the original still contributes its own CFG.
  bool replacement(const AArch64LinuxPhysicalPatch &P, Registers &State) const {
    const auto *Raw = fileBytes(Image, P.Replacement, P.Size);
    if (!Raw)
      return false;
    for (unsigned I = 0; I < P.Size; I += 4) {
      const auto W = readLE<uint32_t>(Raw + I);
      if (hasControlTransfer(W) || (W & 0xff000000) == 0xd4000000 ||
          !clobber(State, P.Site + I, Raw + I))
        return false;
    }
    return true;
  }

  // Work on branch destinations, not one register file per instruction.
  // A conflicting arrival only removes facts. Inspect both arms of static
  // keys, including a real edge arriving just beyond the switch call.
  std::optional<va_t> extent(bool Caller) {
    const va_t Entry = Caller ? Call.Caller : Call.Finalise;
    if (!Code.contains(Entry) || Code.word(Entry) != 0xd503233f)
      return std::nullopt;
    llvm::DenseMap<va_t, Registers> Incoming;
    llvm::SmallVector<va_t> Pending;
    auto enqueue = [&](va_t Dest, const Registers &Regs) {
      if (Dest < Entry || !Code.contains(Dest) || Remaining < sizeof(Regs))
        return false;
      auto [It, New] = Incoming.try_emplace(Dest, Regs);
      if (New) {
        Remaining -= sizeof(Regs);
        Pending.push_back(Dest);
      } else if (Caller) {
        bool Changed = false;
        for (unsigned I = 0; I != Regs.size(); ++I) {
          auto &V = It->second[I];
          if (V.Form != Pointer::Unknown && V != Regs[I]) {
            V = {};
            Changed = true;
          }
        }
        if (Changed)
          Pending.push_back(Dest);
      }
      return true;
    };
    if (!enqueue(Entry, {}))
      return std::nullopt;
    llvm::BitVector Seen((Code.End - Entry) / 4);
    va_t End = Entry;
    bool Exit = false;
    while (!Pending.empty()) {
      va_t PC = Pending.pop_back_val();
      Registers State = Incoming.find(PC)->second;
      auto Key = llvm::lower_bound(
          K.JumpLabels, PC, [](const auto &L, va_t A) { return L.Site < A; });
      auto Patch = llvm::lower_bound(
          Patches, PC, [](const auto &P, va_t A) { return P.Site < A; });
      // A callback's five words implement one expression only when
      // execution enters at its start. This also covers static-key edges.
      if (Patch != Patches.begin()) {
        const auto &Prev = *std::prev(Patch);
        if (Prev.Callback && PC - Prev.Site < Prev.Size)
          return std::nullopt;
      }
      for (;; PC += 4) {
        if (!Code.contains(PC) || Remaining < 4 ||
            Image.DataInCode.contains(PC))
          return std::nullopt;
        Remaining -= 4;
        Seen.set((PC - Entry) / 4);
        End = std::max(End, PC + 4);
        const auto W = Code.word(PC);
        if (Patch != Patches.end() && Patch->Site == PC) {
          if (Patch->Callback) {
            if (!K.isPhysvirtOffsetSite(Image, PC) &&
                !K.hypVAUpdateCapability(Image, PC))
              return std::nullopt;
          } else {
            Registers Installed = State;
            if (!replacement(*Patch, Installed) ||
                !enqueue(PC + Patch->Size, Installed))
              return std::nullopt;
          }
          ++Patch;
        }
        if (Key != K.JumpLabels.end() && Key->Site == PC) {
          if (!enqueue(Key->Target, State))
            return std::nullopt;
          ++Key;
          continue;
        }
        if (branch::A64BranchLink.matches(W)) {
          const auto Dest = branch::a64BranchTarget(W, PC);
          if (!Dest || !Code.contains(*Dest))
            return std::nullopt;
          if (*Dest == Call.HostEnter) {
            if (Caller)
              return std::nullopt;
            Exit = true;
            break;
          }
          if (Caller) {
            std::fill_n(State.begin(), 19, Pointer{});
            State[30] = {};
          }
        } else if (const auto D = branchDisplacement(W)) {
          const auto Dest = relativeAddress(PC, *D);
          if (!Dest || !enqueue(*Dest, State))
            return std::nullopt;
          if (branch::A64Branch.matches(W))
            break;
        } else if (Caller && (W & 0xfffffc1f) == 0xd63f0000) {
          const unsigned R = (W >> 5) & 31;
          const auto Fn = State[Continuation];
          if (R >= 31 || State[R] != Pointer{Pointer::Physical, Call.Switch} ||
              Fn.Form != Pointer::Linked ||
              (Call.Site != InvalidVA &&
               (Call.Site != PC || Call.Finalise != Fn.Address)))
            return std::nullopt;
          Call.Site = PC;
          Call.Finalise = Fn.Address;
          break;
        } else if (Caller && W == 0xd65f03c0) {
          Exit = true;
          break;
        } else if (Caller && W == BugInstruction && K.isFatalBugAt(PC, Image)) {
          break;
        } else if (Caller && (W & 0xfffffc1f) == 0xd4304400 && typeGuard(PC)) {
          break;
        } else if (Caller && W == BugInstruction && K.isWarningAt(PC, Image)) {
          continue;
        } else if (hasControlTransfer(W) || (W & 0xff000000) == 0xd4000000 ||
                   isAArch64UnallocatedWord(W) ||
                   (Caller && !step(State, PC, W))) {
          return std::nullopt;
        }
      }
    }
    if (!Exit || (Caller && Call.Site == InvalidVA) ||
        Seen.count() != (End - Entry) / 4 ||
        !K.exceptionSitesIn(Entry, End).empty() ||
        hasPatch(K.ReplacementRanges, Entry, End))
      return std::nullopt;
    return End;
  }
};

} // namespace

void publishPGDTransfer(BinaryImage &Image, AArch64LinuxKernelMetadata &K) {
  va_t Switch = InvalidVA, Host = InvalidVA, Panic = InvalidVA;
  unsigned Continuation = 0;
  for (const auto &[PC, Role] : K.RoutineABIs) {
    if (Role == ABI::KVMSwitchParams || Role == ABI::KVMSwitchPGD) {
      if (Switch != InvalidVA)
        return;
      Switch = PC;
      Continuation = Role == ABI::KVMSwitchParams ? 1 : 2;
    } else if (Role == ABI::KVMHostEnter) {
      if (Host != InvalidVA)
        return;
      Host = PC;
    } else if (Role == ABI::KVMHostPanic) {
      Panic = PC;
    }
  }
  if (Switch == InvalidVA || Host == InvalidVA)
    return;
  va_t Begin = InvalidVA, End = 0;
  for (const auto &[PC, Link] : K.LinkerAddresses) {
    if (Link.Name == "__hyp_text_start")
      Begin = PC;
    if (Link.Name == "__hyp_text_end")
      End = PC;
  }
  if (Begin >= End || ((Begin | End) & 3) ||
      End - Begin > limits::loader::kMaxImageReadBytes)
    return;
  Text Code{Begin, End, fileBytes(Image, Begin, End - Begin, true)};
  if (!Code.Bytes || !Code.contains(Host) || Code.contains(Switch))
    return;
  const auto Handler = Code.service();
  if (!Handler ||
      K.mayPatchInstructions(Image, *Handler, *Handler + HandlerBytes) ||
      hasForeignSite(K, *Handler, *Handler + HandlerBytes))
    return;
  const auto Caller =
      branch::a64BranchTarget(Code.word(*Handler + 36), *Handler + 36);
  if (!Caller || !Code.contains(*Caller))
    return;
  auto Patches = physicalPatches(Image, &K, Begin, End);
  if (!Patches)
    return;
  llvm::erase_if(*Patches, [](const auto &P) { return P.Size == 0; });
  llvm::sort(*Patches,
             [](const auto &A, const auto &B) { return A.Site < B.Site; });
  csh Handle;
  if (cs_open(CS_ARCH_AARCH64, CS_MODE_LITTLE_ENDIAN, &Handle) != CS_ERR_OK)
    return;
  llvm::scope_exit Close([&] { cs_close(&Handle); });
  if (cs_option(Handle, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK)
    return;
  auto *Insn = cs_malloc(Handle);
  if (!Insn)
    return;
  llvm::scope_exit Free([&] { cs_free(Insn, 1); });
  Handoff Proof{Image,
                K,
                Code,
                *Patches,
                offsetSlot(Image, K, Code, Panic),
                Handle,
                Insn,
                {*Caller, InvalidVA, Switch, InvalidVA, Host},
                Continuation};
  const auto CallerEnd = Proof.extent(true);
  if (!CallerEnd)
    return;
  const auto FinalEnd = Proof.extent(false);
  if (!FinalEnd)
    return;

  // An ELF definition wins. A conflicting stated extent, or a separate
  // function inside one of these ranges, invalidates the match. Old flat
  // Images can lack all three names; publish only the proven bytes.
  struct Body {
    va_t Begin, End;
    ABI Role;
    bool Published = false;
  };
  Body Bodies[] = {{*Handler, *Handler + HandlerBytes, ABI::KVMVCPUHandler},
                   {*Caller, *CallerEnd, ABI::KVMInit},
                   {Proof.Call.Finalise, *FinalEnd, ABI::NoReturnVoidFunction}};
  llvm::sort(Bodies,
             [](const Body &L, const Body &R) { return L.Begin < R.Begin; });
  if (Bodies[0].End > Bodies[1].Begin || Bodies[1].End > Bodies[2].Begin)
    return;
  for (const auto &Sym : Image.Symbols) {
    if (!Sym.IsFunc || Sym.Addr < Bodies[0].Begin || Sym.Addr >= Bodies[2].End)
      continue;
    for (auto &B : Bodies) {
      if (Sym.Addr < B.Begin || Sym.Addr >= B.End)
        continue;
      if (Sym.Addr != B.Begin || (Sym.Size && Sym.Size != B.End - B.Begin))
        return;
      B.Published = true;
    }
  }
  for (const auto &B : Bodies)
    if (const auto I = K.RoutineABIs.find(B.Begin);
        I != K.RoutineABIs.end() && I->second != B.Role)
      return;
  for (const auto &B : Bodies) {
    if (!B.Published)
      Image.Symbols.push_back(Symbol::makeFunc(B.Begin, B.End - B.Begin));
    K.RoutineABIs.emplace(B.Begin, B.Role);
  }
  K.InitTransfer = Proof.Call;
}

} // namespace linux_arm64

bool AArch64LinuxKernelMetadata::transfersToHost(const BinaryImage &Image,
                                                 va_t Caller, va_t Site) const {
  if (!InitTransfer || Caller != InitTransfer->Caller ||
      Site != InitTransfer->Site || !Image.BytePatchRanges.empty())
    return false;
  for (va_t Entry :
       {InitTransfer->Switch, InitTransfer->Finalise, InitTransfer->HostEnter})
    if (Image.userNoReturnAt(Entry) == false)
      return false;
  return true;
}

} // namespace neverd

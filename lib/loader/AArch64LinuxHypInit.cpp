//===- AArch64LinuxHypInit.cpp - Identity-mapped KVM boot entries --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64LinuxEntry.h"

#include "neverd/support/ISAEncoding.h"

#include "llvm/ADT/SmallVector.h"

namespace neverd::linux_arm64 {
namespace {

constexpr auto Stride = AArch64LinuxKernelMetadata::VectorStride;
constexpr auto Page = AArch64LinuxKernelMetadata::VectorAlignment;
constexpr uint32_t Ret = 0xd65f03c0, Eret = 0xd69f03e0;

// arch/arm64/kvm/hyp/nvhe/hyp-init.S. Offsets are relative to the
// validated idmap section. Do not infer a routine from a gap in kallsyms:
// old Images have no nVHE names and newer ones include interior labels.
struct Idmap {
  const uint8_t *Code;
  uint64_t Size;

  uint32_t word(uint64_t Offset) const {
    return readLE<uint32_t>(Code + Offset);
  }

  bool calls(uint64_t PC, uint64_t Target) const {
    return branch::A64BranchLink.matches(word(PC)) &&
           branch::a64BranchTarget(word(PC), PC) == Target;
  }

  // A separate state initializer, if present, is called by both entry
  // paths. Every other direct branch must stay in its own helper, and
  // neither an early return nor another indirect exit is a valid split.
  bool helper(uint64_t Begin, uint64_t End, uint64_t State) const {
    bool Found = false;
    for (auto PC = Begin; PC < End; PC += 4) {
      const auto W = word(PC);
      if (branch::A64BranchLink.matches(W)) {
        if (Found || !calls(PC, State))
          return false;
        Found = true;
      } else if (const auto D = branchDisplacement(W)) {
        const auto Target = relativeAddress(PC, *D);
        if (!Target || *Target < Begin || *Target >= End + 4)
          return false;
      } else if (hasControlTransfer(W) || isAArch64UnallocatedWord(W))
        return false;
    }
    return Found == (State != InvalidVA);
  }

  // All sixteen slots execute. Older slots share B . immediately after
  // the last slot; newer unused slots loop individually. The synchronous
  // EL1 slot jumps to the dispatch *inside* that last 128-byte slot.
  uint64_t dispatch() const {
    constexpr unsigned Last = Page - Stride;
    const bool Shared = word(0) != branch::A64Branch.Match;
    const unsigned Sync = Last + (Shared ? 8 : 4);
    if (Shared && word(Last + 4) != branch::A64Branch.Match)
      return 0;
    for (unsigned I = 0; I <= Last; I += 4) {
      const auto W = word(I);
      if (I % Stride) {
        if (W && W != aarch64::kNop)
          return 0;
        continue;
      }
      const auto Target = I == Page / 2 ? Sync : Shared ? Last + 4 : I;
      if (!branch::A64Branch.matches(W) ||
          branch::a64BranchTarget(W, I) != Target)
        return 0;
    }
    return Sync;
  }

  // The two HVC arms share "reset". The second B.NE names the error
  // return after the first ERET, not a new function. The protected-mode
  // patch and ADR vs ADRP+ADD change the distance between these exits.
  uint64_t stubEnd(uint64_t Stub, va_t Base, const PatchRanges &Patches) const {
    constexpr uint32_t JumpBTI = 0xd503249f;
    const auto Start = Stub + (word(Stub) == JumpBTI ? 4 : 0);
    if (Size - Start < 68 || word(Start) != 0xf100041f ||
        word(Start + 4) != 0x54000101 || // B.NE to second CMP
        word(Start + 8) != 0xd51c4021 || word(Start + 16) != 0xd51c4000 ||
        word(Start + 32) != 0x14000004 || // B reset
        word(Start + 36) != 0xf100081f ||
        (word(Start + 40) & 0xff00001f) != 0x54000001 ||
        word(Start + 44) != 0xaa1f03e0 || word(Start + 60) != 0xd51c1005 ||
        word(Start + 64) != 0xd5033fdf)
      return 0;
    const auto Delta =
        branch::a64ConditionalBranchDisplacement(word(Start + 40));
    if (!Delta || *Delta <= 40 || uint64_t(*Delta) > Size - Start - 52)
      return 0;
    const auto Error = Start + 40 + *Delta;
    if (word(Error - 8) != 0xd51cc005 || word(Error - 4) != Eret ||
        word(Error) != 0xd2a175a0 || word(Error + 4) != 0xf2994220 ||
        word(Error + 8) != Eret)
      return 0;
    // LLD can relax ADRP+ADD to NOP+ADR. The leading NOP belongs to
    // that pair, not to the adjacent variable-length alternative.
    const bool ADR = (word(Error - 12) & 0x9f00001f) == 0x10000005;
    if (!ADR && ((word(Error - 16) & 0x9f00001f) != 0x90000005 ||
                 (word(Error - 12) & 0xffc003ff) != 0x910000a5))
      return 0;
    const auto Patch = Start + 68;
    const auto Address = ADR ? Error - 12 : Error - 16;
    const auto Alternative =
        llvm::lower_bound(Patches, std::pair{Base + Patch, va_t(0)});
    if (Address <= Patch || Alternative == Patches.end() ||
        Alternative->first != Base + Patch ||
        (Alternative->second != Base + Address &&
         !(ADR && Alternative->second == Base + Address - 4)) ||
        hasPatch(Patches, Base + Stub, Base + Patch) ||
        hasPatch(Patches, Alternative->second, Base + Error + 12))
      return 0;
    for (auto PC = Patch; PC < Address; PC += 4)
      if (word(PC) != aarch64::kNop)
        return 0;
    return Error + 12;
  }
};

struct Routine {
  uint64_t Start, End;
  llvm::StringRef Name;
  Symbol *Definition = nullptr;
};

} // namespace

void publishHypInit(BinaryImage &Image, AArch64LinuxKernelMetadata &Metadata,
                    const KernelSymbols *Flat, const PatchRanges &Patches,
                    va_t Begin, va_t End) {
  if (Begin >= End || Begin % Page || End % 4 || End - Begin < Page)
    return;
  const Idmap Map{fileBytes(Image, Begin, End - Begin, true), End - Begin};
  if (!Map.Code)
    return;
  const auto Sync = Map.dispatch();
  const auto word = [&](uint64_t PC) { return Map.word(PC); };
  if (!Sync || word(Sync) != 0xf100101f ||
      (word(Sync + 4) & 0xff00001f) != 0x54000003) // B.LO stub
    return;
  const auto Delta = branch::a64ConditionalBranchDisplacement(word(Sync + 4));
  if (!Delta || *Delta <= 0 || uint64_t(*Delta) >= Map.Size - Sync - 4)
    return;
  const auto Stub = Sync + 4 + *Delta;
  const auto First = Sync + (word(Sync + 8) == 0x926ff800 ? 56 : 52);
  const auto Call = First - 16;
  const auto Init = branch::a64BranchTarget(word(Call), Call);
  if (word(First - 40) != 0xeb03001f || word(First - 36) != 0x54000060 ||
      word(First - 28) != Eret || word(First - 24) != 0xaa0103e0 ||
      word(First - 20) != 0xaa1e03e3 ||
      !branch::A64BranchLink.matches(word(Call)) || !Init || *Init < First ||
      *Init >= Stub || Stub - *Init < 80 || word(First - 12) != 0xaa0303fe ||
      word(First - 4) != Eret || hasPatch(Patches, Begin, Begin + First))
    return;
  const auto Limit = Map.stubEnd(Stub, Begin, Patches);
  if (!Limit || kernelTextSize(Metadata, Begin, Limit) != Limit)
    return;

  // The CPU-on and resume veneers only differ in the value of X1. Both
  // must jump to the same prologue and call the vector's MMU initializer
  // before the indirect handoff to kvm_host_psci_cpu_entry.
  auto Enter = *Init + 4;
  while (Enter < Stub && word(Enter - 4) != Ret)
    Enter += 4;
  if (Stub - Enter < 72 || word(Enter) != 0xd2800021 ||
      word(Enter + 4) != 0x14000003 || word(Enter + 8) != 0xd2800001 ||
      word(Enter + 12) != 0x14000001)
    return;
  const auto Common = Enter + 16;
  if (word(Common) != 0xaa0003fc || word(Common + 4) != 0xaa0103fd ||
      word(Common + 8) != 0xd5384240 || word(Common + 12) != 0xf100201f ||
      word(Common + 16) != 0x54000080 || word(Common + 20) != 0xd503205f ||
      word(Common + 24) != 0xd503207f || word(Common + 28) != 0x17fffffe ||
      word(Stub - 20) != 0xaa1c03e0 || !Map.calls(Stub - 16, *Init) ||
      word(Stub - 12) != 0xaa1d03e0 ||
      (word(Stub - 8) & 0xff00001f) != 0x58000001 ||
      word(Stub - 4) != 0xd61f0020 ||
      hasPatch(Patches, Begin + Enter - 4, Begin + Common + 32) ||
      hasPatch(Patches, Begin + Stub - 20, Begin + Stub))
    return;
  const auto State = First == *Init ? InvalidVA : First;
  if ((State != InvalidVA &&
       (word(*Init - 4) != Ret || !Map.helper(State, *Init - 4, InvalidVA))) ||
      !Map.helper(*Init, Enter - 4, State) ||
      !Map.helper(Common, Stub - 20, State))
    return;

  llvm::SmallVector<Routine, 7> Bodies;
  Bodies.push_back({0, First, "__kvm_hyp_init"});
  if (State != InvalidVA)
    Bodies.push_back({State, *Init, "__kvm_init_el2_state"});
  Bodies.push_back({*Init, Enter, "___kvm_hyp_init"});
  Bodies.push_back({Enter, Enter + 8, "kvm_hyp_cpu_entry"});
  Bodies.push_back({Enter + 8, Common, "kvm_hyp_cpu_resume"});
  Bodies.push_back({Common, Stub, "__kvm_hyp_init_cpu"});
  Bodies.push_back({Stub, Limit, "__kvm_handle_stub_hvc"});

  // Stated ELF extents must agree. In stripped Images do not give names
  // to the inferred entries or turn the private "reset" label into one.
  if (!Flat) {
    for (Symbol &S : Image.Symbols) {
      if (S.Addr - Begin >= Limit || S.IsSection ||
          S.Origin != NameOrigin::Stated)
        continue;
      auto Name = llvm::StringRef(S.Name);
      if (!Name.consume_front("__kvm_nvhe_")) {
        if (S.IsFunc)
          return;
        continue;
      }
      const auto It = llvm::find_if(
          Bodies, [&](const Routine &R) { return R.Name == Name; });
      if (It == Bodies.end()) {
        if (S.IsFunc)
          return;
        continue;
      }
      if (It->Definition || It->Start != S.Addr - Begin ||
          It->End - It->Start != S.Size)
        return;
      It->Definition = &S;
    }
    if (llvm::any_of(Bodies, [](const Routine &R) { return !R.Definition; }))
      return;
  }
  for (auto &R : Bodies) {
    const va_t Entry = Begin + R.Start;
    if (R.Definition)
      R.Definition->IsFunc = true;
    else {
      auto Sym = Symbol::makeFunc(Entry, R.End - R.Start);
      if (const auto Label = Flat->textSymbolAtOrBefore(Entry);
          Label && Label->Addr == Entry) {
        auto Name = llvm::StringRef(Label->Name);
        if (Name.consume_front("__kvm_nvhe_") && Name == R.Name)
          Sym = Symbol{Label->Name, Entry, R.End - R.Start, true};
      }
      Image.Symbols.push_back(std::move(Sym));
    }
    Metadata.RoutineABIs.emplace(
        Entry, R.Start ? AArch64LinuxRoutineABI::MachineContinuation
                       : AArch64LinuxRoutineABI::ExceptionVectors);
  }
  Metadata.VectorEnds.emplace(Begin, Begin + First);
}

} // namespace neverd::linux_arm64

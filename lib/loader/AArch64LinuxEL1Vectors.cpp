//===- AArch64LinuxEL1Vectors.cpp - EL1 exception slot arrays -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64LinuxEL1Vectors.h"

#include "AArch64LinuxVectors.h"

#include "neverd/support/AArch64Literal.h"

#include "llvm/ADT/StringSwitch.h"

namespace neverd::linux_arm64 {

// Four origins in architectural slot order. The C handlers with the
// additional _handler suffix are normal calls, not exception entries.
std::optional<unsigned> el1HandlerSlot(llvm::StringRef Name) {
  if (Name.size() < 11 || Name.size() > 13 || !Name.starts_with("el"))
    return std::nullopt;
  const unsigned Group = llvm::StringSwitch<unsigned>(Name.take_front(8))
                             .Case("el1t_64_", 0)
                             .Case("el1h_64_", 4)
                             .Case("el0t_64_", 8)
                             .Case("el0t_32_", 12)
                             .Default(16);
  if (Group == 16)
    return std::nullopt;
  return llvm::StringSwitch<std::optional<unsigned>>(Name.drop_front(8))
      .Case("sync", Group)
      .Case("irq", Group + 1)
      .Case("fiq", Group + 2)
      .Case("error", Group + 3)
      .Default(std::nullopt);
}

void EL1VectorTables::record(llvm::StringRef Name, va_t Address) {
  if (Name == "vectors")
    Vectors = Address;
  else if (Name == "__entry_tramp_data_start")
    TrampData = Address;
  else if (Name == "__bad_stack")
    BadStack = Address;
  else if (Name == "ret_to_kernel")
    ReturnKernel = Address;
  else if (Name == "ret_to_user")
    ReturnUser = Address;
  else if (Name.starts_with("el") && Name.consume_back("_handler"))
    if (const auto I = el1HandlerSlot(Name)) {
      auto &Target = Handlers[*I];
      Target = Target && *Target != Address ? InvalidVA : Address;
    }
}

namespace {

constexpr unsigned Stride = AArch64LinuxKernelMetadata::VectorStride;
constexpr unsigned Page = AArch64LinuxKernelMetadata::VectorAlignment;
constexpr uint32_t Nop = aarch64::kNop, ISB = 0xd5033fdf, DSB_NSH = 0xd503379f;

// entry.S terminates every ventry with .org start + 128. Padding after
// the final transfer belongs to this slot, not to the next handler.
struct Slot {
  const uint8_t *Code;
  va_t PC;

  uint32_t word(unsigned I) const { return readLE<uint32_t>(Code + 4 * I); }

  bool zeroFrom(unsigned I) const {
    for (; I < Stride / 4; ++I)
      if (word(I))
        return false;
    return true;
  }

  std::optional<va_t> branchTarget(unsigned I) const {
    return branch::A64Branch.matches(word(I))
               ? branch::a64BranchTarget(word(I), PC + I * 4)
               : std::nullopt;
  }

  // Linker relaxation may replace the ADRP/ADD pair with NOP/ADR.
  std::optional<va_t> addressX30(unsigned I, va_t Slide) const {
    if (word(I) == Nop && (word(I + 1) & 0x9f00001f) == 0x1000001e)
      return aarch64::decodePCRelativeAddress(word(I + 1),
                                              PC - Slide + 4 * (I + 1));
    if ((word(I) & 0x9f00001f) != 0x9000001e ||
        (word(I + 1) & 0xffc003ff) != 0x910003de)
      return std::nullopt;
    const auto Target =
        aarch64::decodePCRelativeAddress(word(I), PC - Slide + 4 * I);
    return *Target + ((word(I + 1) >> 10) & 4095);
  }
};

// The first instruction of an EL0 entry skips the trampoline cleanup.
// Trampolines deliberately resume at the *second* instruction.
unsigned cleanupWords(const Slot &S, unsigned Index) {
  if (Index < 12) {
    if (S.word(1) != 0xd53bd07e) // MRS X30, TPIDRRO_EL0
      return 0;
    if (S.word(0) == 0x14000003 && S.word(2) == 0xd51bd07f)
      return 3;
  } else if (S.word(1) != 0xaa1f03fe) // MOV X30, XZR
    return 0;
  return S.word(0) == 0x14000002 ? 2 : 0;
}

std::optional<va_t> kernelHandler(const Slot &S, unsigned Index,
                                  va_t BadStack) {
  unsigned I = 0;
  if (Index >= 8) {
    I = cleanupWords(S, Index);
    if (!I)
      return std::nullopt;
  } else if (Index < 4 && S.word(0) == 0xd50040bf)
    ++I; // EL1t can select the overflow stack via MSR SPSel, #0.
  const auto Sub = S.word(I++);
  if ((Sub & 0xffc03fff) != 0xd10003ff || Sub == 0xd10003ff)
    return std::nullopt; // SUB SP, SP, #PT_REGS_SIZE
  if (S.zeroFrom(I + 1))
    return S.branchTarget(I);

  // VMAP_STACK recovers x0 and SP before the normal branch. Older
  // kernels put the overflow check inline; newer EL1h slots branch
  // directly to __bad_stack. Neither arm may enter the next slot.
  if (S.word(I) != 0x8b2063ff || S.word(I + 1) != 0xcb2063e0 ||
      (S.word(I + 2) & 0xff00001f) != 0x37000000 ||
      S.word(I + 3) != 0xcb2063e0 || S.word(I + 4) != 0xcb2063ff)
    return std::nullopt;
  const auto Normal = S.branchTarget(I + 5);
  const auto conditional = [&](unsigned At) {
    return relativeAddress(
        S.PC + 4 * At, *branch::a64ConditionalBranchDisplacement(S.word(At)));
  };
  if (S.zeroFrom(I + 6))
    return (Index >= 4 && Index < 8 && BadStack != InvalidVA &&
            conditional(I + 2) == BadStack)
               ? Normal
               : std::nullopt;
  if (conditional(I + 2) != S.PC + (I + 6) * 4 || S.word(I + 6) != 0xd51bd040 ||
      S.word(I + 7) != 0xcb2063e0 || S.word(I + 8) != 0xd51bd060 ||
      (S.word(I + 9) & 0x9f00001f) != 0x90000000 ||
      (S.word(I + 10) & 0xffc003ff) != 0x9100001f ||
      S.word(I + 11) != 0xd538d080 || S.word(I + 12) != 0x8b2063ff ||
      S.word(I + 13) != 0xd53bd040 || S.word(I + 14) != 0xcb2063e0 ||
      (S.word(I + 15) & 0xffc003ff) != 0xf240001f ||
      (S.word(I + 16) & 0xff00001f) != 0x54000001 || BadStack == InvalidVA ||
      conditional(I + 16) != BadStack || S.word(I + 17) != 0xcb2063ff ||
      S.word(I + 18) != 0xd53bd060 || S.branchTarget(I + 19) != Normal ||
      !S.zeroFrom(I + 20))
    return std::nullopt;
  return Normal;
}

// arm64_bp_harden_el1_vectors orders the loop, firmware and ClearBHB
// variants. With KPTI a final unmitigated table can also stand alone.
enum class Mitigation { Loop, Firmware, Clear, None };

bool trampoline(const BinaryImage &Image, const EL1VectorTables &Tables,
                const Slot &S, unsigned Index, Mitigation Kind, va_t Alias) {
  const unsigned Offset = Index * Stride;
  unsigned I = 0;
  if (Index < 12 && S.word(I++) != 0xd51bd07e)
    return false; // MSR TPIDRRO_EL0, X30
  if (Kind == Mitigation::Loop) {
    if (S.word(I) != 0xd280041e || S.word(I + 1) != 0x14000001 ||
        S.word(I + 2) != 0xf10007de || S.word(I + 3) != 0x54ffffc1 ||
        S.word(I + 4) != DSB_NSH || S.word(I + 5) != ISB)
      return false;
    I += 6;
  } else if (Kind == Mitigation::Clear) {
    if (S.word(I) != 0xd50322df || S.word(I + 1) != ISB)
      return false;
    I += 2;
  }
  if (Alias != InvalidVA) {
    // BL pushes a dummy return address, skipping the parked B . before
    // the TTBR1 switch. This is not a call to an independent function.
    if (S.word(I) != 0x94000002 || S.word(I + 1) != 0x14000000 ||
        S.word(I + 2) != 0xd538203e || S.word(I + 3) != 0x91400bde ||
        S.word(I + 4) != 0x924ffbde || S.word(I + 5) != 0xd518203e ||
        S.word(I + 12) != ISB)
      return false;
    for (unsigned J = I + 6; J < I + 12; ++J)
      if (S.word(J) != Nop)
        return false;
    I += 13;
  }

  const auto isVectors = [&](va_t Address) {
    const auto *Data = fileBytes(Image, Address, 8);
    return Data && readLE<uint64_t>(Data) == Tables.Vectors - Tables.Slide;
  };
  if ((S.word(I) & 0xff00001f) == 0x5800001e) {
    const auto Load = aarch64::decodeLiteralLoad(S.word(I), S.PC + I * 4);
    if (!Load || !isVectors(Load->Address))
      return false;
    ++I;
  } else if (Alias == InvalidVA) {
    if (S.addressX30(I, Tables.Slide) != Tables.Vectors - Tables.Slide)
      return false;
    I += 2;
  } else {
    // The old tramp_data_page alias maps the *data* page immediately
    // below the trampoline at runtime, not below its on-disk address.
    if (S.addressX30(I, Tables.Slide) != Alias - Tables.Slide ||
        S.word(I + 2) != 0xd14007de || S.word(I + 3) != 0x910003de ||
        S.word(I + 4) != 0xf94003de || Tables.TrampData == InvalidVA ||
        !isVectors(Tables.TrampData))
      return false;
    I += 5;
  }
  if (Alias != InvalidVA) {
    if (S.word(I) != (0xf98003c9 | Offset << 7) ||
        S.word(I + 1) != 0xd518c01e || S.word(I + 2) != ISB)
      return false;
    I += 3;
  }
  if (Kind == Mitigation::Firmware) {
    if (S.word(I) != 0xa9bf07e0 || S.word(I + 1) != 0xa9bf0fe2 ||
        S.word(I + 2) != 0x32013be0 || S.word(I + 3) != Nop ||
        S.word(I + 4) != 0xa8c10fe2 || S.word(I + 5) != 0xa8c107e0)
      return false;
    I += 6;
  }
  return S.word(I) == (0x910003de | (Offset + 4) << 10) &&
         S.word(I + 1) == 0xd65f03c0 && S.zeroFrom(I + 2);
}

// Only the documented patch windows within a slot may vary. In
// particular a callback on the final ADD/RET is not a BHB selector.
bool validPatches(const BinaryImage &Image,
                  const AArch64LinuxKernelMetadata &Metadata, va_t Entry,
                  uint64_t Size, const uint8_t *Code) {
  // PatchRanges alone cannot screen the BHB callbacks. Read the linked
  // records once for the array, never once per hardware vector.
  const auto Patches = physicalPatches(Image, &Metadata, Entry, Entry + Size);
  if (!Patches)
    return false;
  for (const auto &P : *Patches) {
    if (!P.Size)
      continue;
    const auto Offset = P.Site - Entry;
    if (Offset % Stride + P.Size > Stride)
      return false;
    const auto Op = readLE<uint32_t>(Code + Offset);
    if (P.Callback) {
      if (P.Size != 4 || (Op != 0xd280041e &&
                          !(Op == Nop && Offset >= 4 &&
                            readLE<uint32_t>(Code + Offset - 4) == 0x32013be0)))
        return false;
      continue;
    }
    const auto *Replacement = fileBytes(Image, P.Replacement, P.Size);
    const auto New = readLE<uint32_t>(Replacement);
    if (P.Size == 4) {
      // Alternative system register or disabled ISB/prefetch.
      if (Op == 0xd538d080
              ? New != 0xd53cd040
              : (Op != ISB && (Op & 0xffc003ff) != 0xf98003c9) || New != Nop)
        return false;
    } else if (P.Size == 8) {
      if (Op != DSB_NSH || readLE<uint32_t>(Code + Offset + 4) != ISB ||
          New != 0xd50330ff || readLE<uint32_t>(Replacement + 4) != Nop)
        return false; // SB replaces DSB NSH; ISB.
    } else if (P.Size == 24) {
      // The optional TTBR1 walk-cache maintenance replaces six NOPs.
      for (unsigned At = 0; At < P.Size; At += 4)
        if (readLE<uint32_t>(Code + Offset + At) != Nop ||
            hasControlTransfer(readLE<uint32_t>(Replacement + At)))
          return false;
    } else
      return false;
  }
  return true;
}

} // namespace

// A canonical VMAP_STACK slot may itself patch TPIDR_EL1 to TPIDR_EL2.
// Validate its alternatives once for the whole array. Both the array and
// the per-slot entry frames depend on the same dispatch proof, independent
// of symbol order.
void EL1VectorTables::indexDispatch(
    const BinaryImage &Image, const AArch64LinuxKernelMetadata &Metadata) {
  if ((Vectors - Slide) % Page || Vectors > InvalidVA - Page ||
      hasForeignSite(Metadata, Vectors, Vectors + Page))
    return;
  const auto *Code = fileBytes(Image, Vectors, Page, true);
  if (!Code || !validPatches(Image, Metadata, Vectors, Page, Code))
    return;
  std::array<va_t, Page / Stride> Targets;
  for (unsigned I = 0; I < Targets.size(); ++I) {
    const unsigned Offset = I * Stride;
    const auto Target =
        kernelHandler({Code + Offset, Vectors + Offset}, I, BadStack);
    if (!Target || *Target - Vectors < Page ||
        !fileBytes(Image, *Target, 4, true) ||
        Metadata.isReplacementStorage(*Target))
      return;
    Targets[I] = *Target;
  }
  Dispatch = Targets;
}

uint64_t EL1VectorTables::extent(const BinaryImage &Image,
                                 const AArch64LinuxKernelMetadata &Metadata,
                                 const PatchRanges &PatchWords,
                                 llvm::StringRef Name, va_t Entry,
                                 uint64_t Limit) const {
  const bool Exit = Name == "tramp_exit";
  const bool KPTI = Name == "tramp_vectors";
  if (Name == "vectors")
    return Dispatch && Entry == Vectors && Limit >= Page ? Page : 0;
  if (!Exit && !KPTI && Name != "__bp_harden_el1_vectors")
    return 0;
  if ((Entry - Slide) % Page || Limit < (Exit ? 32 : Page))
    return 0;
  const unsigned Groups = KPTI ? (Limit < Page * 4 ? 1 : 4) : 3;
  const unsigned Size = Exit ? 32 : Groups * Page;
  if (Size > Limit || Entry > InvalidVA - Size ||
      hasForeignSite(Metadata, Entry, Entry + Size))
    return 0;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code || (Exit && hasPatch(PatchWords, Entry, Entry + 24)) ||
      !validPatches(Image, Metadata, Entry, Size, Code))
    return 0;
  if (Exit) {
    // KPTI unmaps the kernel, restores X29 from FAR_EL1, then ERET; SB.
    constexpr uint32_t Unmap[] = {0xd538203d, 0xd1400bbd, 0xb25003bd,
                                  0xd518203d, 0xd538601d, 0xd69f03e0,
                                  DSB_NSH,    ISB};
    for (unsigned I = 0; I < std::size(Unmap); ++I)
      if (readLE<uint32_t>(Code + 4 * I) != Unmap[I])
        return 0;
    return Size;
  }
  if ((Vectors - Slide) % Page || Vectors > InvalidVA - Page)
    return 0;
  const auto *Canonical = fileBytes(Image, Vectors, Page, true);
  if (!Canonical)
    return 0;
  for (unsigned I = 0; I < Size; I += Stride) {
    const Slot S{Code + I, Entry + I};
    const unsigned Index = (I % Page) / Stride;
    const Slot Original{Canonical + I % Page, Vectors + I % Page};
    if (Index < 8) {
      if (KPTI) {
        if (!S.zeroFrom(0))
          return 0;
        continue;
      }
      const auto Target = kernelHandler(S, Index, BadStack);
      if (!Target || *Target - Entry < Size ||
          !fileBytes(Image, *Target, 4, true) ||
          Metadata.isReplacementStorage(*Target) ||
          kernelHandler(Original, Index, BadStack) != Target)
        return 0;
    } else {
      const auto Kind = Groups == 1 ? Mitigation::None : Mitigation(I / Page);
      if (!cleanupWords(Original, Index) ||
          !trampoline(Image, *this, S, Index, Kind, KPTI ? Entry : InvalidVA))
        return 0;
    }
  }
  return Size;
}

} // namespace neverd::linux_arm64

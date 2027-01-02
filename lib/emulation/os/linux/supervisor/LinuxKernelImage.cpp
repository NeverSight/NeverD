//===- LinuxKernelImage.cpp - Linked kernel supervisor mappings -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Preserve link addresses, sparse holes and the loader's resolved bytes.
/// Adjacent PT_LOADs may touch one page. Such pages grant write permission
/// only when every contributor permits it. Instruction checks also enforce
/// executable file extents within a shared page.

#include "LinuxKernelImage.h"

#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/ImageProfile.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/LinuxBoot.h"
#include "neverd/loader/LinuxKernelExports.h"
#include "neverd/support/BranchEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>

namespace neverd::emulation::linux_supervisor {
namespace {
// An older EFI stub or flat loader can describe the whole file with one
// text segment. Use the boot branch and kernel linker bounds to divide it.
// https://github.com/torvalds/linux/blob/v4.9/arch/arm64/kernel/vmlinux.lds.S
struct LegacySections {
  const Segment *Storage;
  va_t Text, Rodata, Init, EndInit, Data;
};

std::optional<LegacySections> legacySections(const BinaryImage &Image,
                                             const Segment &S) {
  const auto &K = Image.AArch64LinuxKernel;
  const auto Header = linuxArm64ImageHeader(Image);
  if (!Header || !K || !K->LinkedTextBase || !*K->LinkedTextBase ||
      !S.isReadable() || S.VA % PageSize || S.FileOff > Image.Raw.size() ||
      S.FileSz > Image.Raw.size() - S.FileOff)
    return std::nullopt;
  const bool EFI = Image.Format == BinaryFormat::COFF;
  const auto Legacy = K->legacyBoot();
  if (EFI) {
    if (S.Name != ".text" || S.VA <= Image.Base || S.Size % PageSize ||
        S.VA + S.Size - Image.Base != Header->ImageSize ||
        S.FileOff != S.VA - Image.Base || Image.Raw[0] != 'M' ||
        Image.Raw[1] != 'Z')
      return std::nullopt;
  } else if (Image.Format != BinaryFormat::Raw || !Legacy ||
             S.VA != Image.Base || S.isWritable() || S.FileOff ||
             S.Size != Image.Raw.size() || S.Size != S.FileSz ||
             S.Size > Header->ImageSize)
    return std::nullopt;
  const unsigned PC = EFI ? 4 : 0;
  const auto Branch = llvm::support::endian::read32le(Image.Raw.data() + PC);
  if (!branch::A64Branch.matches(Branch))
    return std::nullopt;
  const auto Entry = branch::a64BranchTarget(Branch, Image.Base + PC);
  auto Find = [&](llvm::StringRef Name) -> va_t {
    va_t Result = 0;
    for (const auto &[At, Label] : K->LinkerAddresses)
      if (Label.Name == Name) {
        if (Result || !At || Label.Addend)
          return 0;
        Result = At;
      }
    return Result;
  };
  const auto [RO, EndRO] = K->ReadOnlyData;
  const auto Init = Find("_sinittext");
  const auto EndInit = Find("_einittext");
  auto Data = Find("init_thread_union");
  auto Text = S.VA;
  if (Legacy) {
    // Some 4.x kernels enter stext at _sinittext. The regular _stext
    // boundary can alias __exception_text_start instead of a function.
    Text = Find("_stext");
    auto First = llvm::lower_bound(K->EmbeddedTextStarts, Text);
    if (Entry != Init || !Legacy->InitialStack ||
        (Data && Data != *Legacy->InitialStack) || Text % PageSize ||
        (EFI ? Text != S.VA : Text <= S.VA) ||
        First == K->EmbeddedTextStarts.end() || *First >= RO ||
        *First - Text >= PageSize)
      return std::nullopt;
    Data = *Legacy->InitialStack;
  } else if (Entry != S.VA || !K->hasEmbeddedTextStart(S.VA))
    return std::nullopt;
  const auto FileEnd = S.VA + S.FileSz;
  // _sinittext is a section boundary. It can alias a local label that
  // does not establish its own function entry. Check the first init page.
  const auto FirstInit = llvm::lower_bound(K->EmbeddedTextStarts, Init);
  if (Text >= RO || RO >= EndRO || EndRO > Init || Init >= EndInit ||
      EndInit > Data || Data >= FileEnd || RO % PageSize || Init % PageSize ||
      EndInit % 4 || Data % PageSize ||
      FirstInit == K->EmbeddedTextStarts.end() || *FirstInit >= EndInit ||
      *FirstInit - Init >= PageSize || K->EmbeddedTextStarts.back() >= Data)
    return std::nullopt;
  const auto Stack = K->embeddedDataAt(Data);
  if (!Stack || Stack->first != Data || Stack->second < PageSize ||
      Stack->second > FileEnd - Data)
    return std::nullopt;
  return LegacySections{&S, Text, RO, Init, EndInit, Data};
}

// A Linux linker script can place .init.text in a data PT_LOAD and mix
// writable storage and code in a single RWE segment. Validate allocated
// sections against the loader's exact file and memory layout. Only complete
// file-backed, non-writable instructions are eligible for execution.
llvm::Error mapSections(const BinaryImage &Image,
                        llvm::ArrayRef<const Segment *> Segments,
                        KernelLayout &Layout,
                        llvm::MutableArrayRef<unsigned> Pages, uint64_t Base,
                        bool SeparatePerCPU) {
  std::vector<const Section *> Sections;
  for (const auto &S : Image.Sections)
    if (S.Size && S.isReadable() &&
        !(SeparatePerCPU && !S.VA && S.Name == ".data..percpu"))
      Sections.push_back(&S);
  llvm::sort(Sections,
             [](const auto *A, const auto *B) { return A->VA < B->VA; });
  uint64_t End = Base;
  for (const auto *S : Sections) {
    while (!Segments.empty() &&
           Segments.front()->VA + Segments.front()->Size <= S->VA)
      Segments = Segments.drop_front();
    if (S->VA < End || Segments.empty() || S->VA < Segments.front()->VA)
      return failure("overlapping or unmapped kernel section: " + S->Name);
    const auto &Load = *Segments.front();
    const auto Offset = S->VA - Load.VA;
    if (S->Size > Load.Size - Offset ||
        (S->FileSz && (S->FileSz != S->Size || Offset > Load.FileSz ||
                       S->FileSz > Load.FileSz - Offset ||
                       S->FileOff != Load.FileOff + Offset)))
      return failure("kernel section disagrees with its load segment: " +
                     S->Name);
    End = S->VA + S->Size;
    const bool Code = S->isExecutable() && !S->isWritable() && S->FileSz;
    Layout.Ranges.push_back({S->VA, S->VA, S->Size, Code ? S->FileSz : 0});
    if (S->isWritable())
      continue;
    const auto Limit = llvm::divideCeil(End - Base, PageSize);
    for (auto I = (S->VA - Base) / PageSize; I < Limit; ++I) {
      Pages[I] &= ~Write;
      if (Code)
        Pages[I] |= Execute;
    }
  }
  if (llvm::none_of(Layout.Ranges, [](const auto &R) { return R.CodeSize; }))
    return failure("no file-backed kernel code sections");
  return llvm::Error::success();
}

// Only the two adjacent unsigned-long CRC arrays validated by the export
// reader contain non-pointer version values in this early RELA layout.
std::optional<va_t> legacyCRCs(const AArch64LinuxKernelMetadata &Kernel,
                               llvm::ArrayRef<LinuxKernelExport> Entries) {
  const auto &B = Kernel.ExportBoundaries;
  const auto Start = B.find("__start___kcrctab");
  const auto Mid = B.find("__stop___kcrctab");
  const auto GPL = B.find("__start___kcrctab_gpl");
  const auto Stop = B.find("__stop___kcrctab_gpl");
  if (Entries.empty() || Start == B.end() || Mid == B.end() || GPL == B.end() ||
      Stop == B.end() || Start->second % 8 || Mid->second != GPL->second ||
      Start->second > Mid->second || Mid->second > Stop->second ||
      Stop->second - Start->second != Entries.size() * 8)
    return std::nullopt;
  return Start->second;
}

// Apply the same RELATIVE subset as the arm64 early boot relocator. The
// guest uses the link address without a randomized slide, so RELR entries
// (in-place addends) already have their final values. RELA has an explicit
// addend and the on-disk destination can still contain zero.
llvm::Error applyBootRelocations(const BinaryImage &Image,
                                 ModuleMappingPlan &Plan, KernelLayout &Layout,
                                 llvm::ArrayRef<LinuxKernelExport> Exports) {
  using namespace llvm::support::endian;
  const auto &Kernel = *Image.AArch64LinuxKernel;
  const auto [Table, Size] = Kernel.BootRelocations;
  const auto Legacy = Kernel.legacyBoot();
  if (!Size && Legacy)
    return failure("missing legacy arm64 boot relocations");
  if (!Size)
    return llvm::Error::success();
  constexpr uint64_t RecordSize = 24;
  const auto Base = Plan.Image.Base;
  const auto Original = Layout.AnalysisBase.value_or(Base);
  if (!Kernel.LinkedTextBase || !*Kernel.LinkedTextBase || Table % 8 ||
      Table < Original || Table - Original >= Plan.Size ||
      Size > Plan.Size - (Table - Original) || Size % RecordSize ||
      Size / RecordSize > limits::emulation::kLinuxKernelMaxRelocations)
    return failure("invalid arm64 boot relocation table or link address");
  const auto *Records = Image.readVA(Table, Size);
  if (!Records)
    return failure("missing arm64 boot relocation bytes");
  const auto Begin = Base + (Table - Original);
  const auto Header = Legacy ? linuxArm64ImageHeader(Image) : std::nullopt;
  const auto CRCs = Legacy ? legacyCRCs(Kernel, Exports) : std::nullopt;
  bool FoundBase = false;
  auto &Pointers = Layout.BootPointers;
  for (uint64_t I = 0; I < Size; I += RecordSize) {
    const auto Info = read64le(Records + I + 8);
    if (uint32_t(Info) != llvm::ELF::R_AARCH64_RELATIVE)
      continue;
    const auto Field = read64le(Records + I);
    const auto Value = read64le(Records + I + 16);
    const auto *Range = Layout.range(Field);
    if ((Info >> 32) || !Range || Range->Size - (Field - Range->Guest) < 8 ||
        (Field >= Begin ? Field - Begin < Size : Begin - Field < 8))
      return failure("invalid arm64 relative relocation");
    const auto Address = Range->Original + (Field - Range->Guest);
    if (Legacy && Address == Legacy->ImageBaseSlot) {
      // The kimage_vaddr literal holds KIMAGE_VADDR, just below _text.
      if (FoundBase || Field % 8 || !Header || Header->TextOffset > Base ||
          Header->TextOffset % PageSize || Value != Base - Header->TextOffset)
        return failure("invalid arm64 image base relocation");
      FoundBase = true;
    } else if (CRCs && Address >= *CRCs &&
               (Address - *CRCs) / 8 < Exports.size()) {
      const auto Version = Exports[(Address - *CRCs) / 8].Version;
      if (Field % 8 || !Version || Value != *Version)
        return failure("invalid arm64 export version relocation");
    } else if (Value && (Value < Base || Value - Base > Plan.Size))
      return failure("invalid arm64 relative relocation");
    auto Region = llvm::upper_bound(
        Plan.Image.Regions, Field,
        [](uint64_t VA, const auto &R) { return VA < R.Address; });
    // A packed object can contain a pointer at a byte offset. Require the
    // complete field within one recorded object and one writable mapping.
    if (Region == Plan.Image.Regions.begin())
      return failure("unmapped arm64 relative relocation");
    --Region;
    const auto Offset = Field - Region->Address;
    if (Offset > Region->Bytes.size() || Region->Bytes.size() - Offset < 8)
      return failure("arm64 relocation crosses mapping boundary");
    if (Field % 8) {
      const auto Data = Kernel.embeddedDataAt(Address);
      if (!Legacy || Range->CodeSize || Region->Permissions != (Read | Write) ||
          !Data || Data->second - (Address - Data->first) < 8 ||
          !Image.readVA(Address, 8))
        return failure("invalid packed arm64 relative relocation");
    }
    auto *Slot = Region->Bytes.data() + Offset;
    const auto Prior = read64le(Slot);
    if (Prior && Prior != Value)
      return failure("conflicting arm64 relative relocation bytes");
    write64le(Slot, Value);
    Pointers.push_back(Field);
  }
  if (Legacy && !FoundBase)
    return failure("missing arm64 image base relocation");
  llvm::sort(Pointers);
  if (std::adjacent_find(Pointers.begin(), Pointers.end(), [](auto A, auto B) {
        return B - A < 8;
      }) != Pointers.end())
    return failure("overlapping arm64 relative relocation");
  Layout.Relocations = Pointers.size();
  return llvm::Error::success();
}
} // namespace

const ImageRange *KernelLayout::range(uint64_t Address) const {
  auto I =
      std::upper_bound(Ranges.begin(), Ranges.end(), Address,
                       [](uint64_t A, const auto &R) { return A < R.Guest; });
  if (I == Ranges.begin())
    return nullptr;
  --I;
  return Address - I->Guest < I->Size ? &*I : nullptr;
}

bool KernelLayout::executable(uint64_t Address, uint64_t Size) const {
  auto *R = range(Address);
  if (!R)
    return false;
  const auto Offset = Address - R->Guest;
  if (Offset >= R->CodeSize || Size > R->CodeSize - Offset)
    return false;
  if (BootPointers.empty())
    return true;
  auto Slot = llvm::lower_bound(BootPointers, Address < 7 ? 0 : Address - 7);
  return Slot == BootPointers.end() || *Slot >= Address + Size;
}

void KernelLayout::recordExports(Arch ISA,
                                 llvm::ArrayRef<LinuxKernelExport> Entries,
                                 ModuleMappingPlan &Plan) {
  const unsigned Width = ISA == Arch::AArch64 ? 4 : 1;
  for (const auto &E : Entries) {
    // Guest lookups return the address of CPU 0's private copy.
    const auto Address = PerCPU && E.Address < PerCPU->Size
                             ? PerCPU->Guest + E.Address
                             : E.Address;
    if (!range(Address))
      continue;
    const bool Code = Address % Width == 0 && executable(Address, Width);
    Exports.try_emplace(E.Name, ExportTarget{Address, E.Version, Code});
    Plan.Exports.push_back(
        {E.Name.str(), std::nullopt, Address,
         Code ? modules::SymbolKind::Function : modules::SymbolKind::Data});
  }
}

llvm::Error KernelProviders::checkDeclarations(
    const std::map<std::string, KernelImport> &Used) const {
  if (Used.size() != Declarations.size())
    for (const auto &D : Declarations)
      if (!Used.contains(D.getKey().str()))
        return failure("unused import declaration: " + D.getKey());
  return llvm::Error::success();
}

llvm::Error KernelProviders::append(Arch ISA, const ModuleMappingPlan &Plan) {
  const auto &Layout = static_cast<const KernelLayout &>(*Plan.RuntimeData);
  if (Layout.Exports.empty())
    return failure("kernel provider has no validated export table");
  if (Layout.Exports.size() >
      limits::loader::kMaxLinuxKernelSymbols - Exports.size())
    return failure("kernel provider export limit exhausted");
  if (ShareImports) {
    // A function's first reference created a gate in that module. Later
    // direct calls and stored pointers must resolve to the very same gate.
    for (const auto &[Name, Entry] : Layout.DeclaredImports)
      if (Entry.Kind == ImportKind::Function)
        Declarations.find(Name)->second.Address = Entry.Address;
  }
  for (const auto &E : Layout.Exports) {
    if (ShareImports && Declarations.contains(E.getKey()))
      return failure("declared import conflicts with provider: " + E.getKey());
    auto Target = E.getValue();
    // The x86 relocation must keep the section offset. GS supplies the
    // per-CPU base when the instruction executes.
    if (Layout.PerCPU && Target.Address >= Layout.PerCPU->Guest &&
        Target.Address - Layout.PerCPU->Guest < Layout.PerCPU->Size)
      Target.Address -= Layout.PerCPU->Guest;
    if (!Exports.try_emplace(E.getKey(), Target).second)
      return failure("ambiguous kernel export: " + E.getKey());
  }
  if (Layout.Relocatable || ISA == Arch::AArch64) {
    const auto End = Plan.Image.Base + Plan.Size;
    if (End > UINT64_MAX - PageSize)
      return failure("no address space after kernel provider");
    NextModule = End + PageSize;
  }
  return llvm::Error::success();
}

llvm::Expected<std::optional<uint64_t>> KernelLayout::resolveSymbol(
    llvm::StringRef Name,
    const std::optional<modules::ModuleSymbol> &Symbol) const {
  if (!Symbol) {
    // A stripped Image can retain __ksymtab without an ELF symbol table.
    // These addresses were validated against the final guest layout.
    const auto It = Exports.find(Name);
    if (It != Exports.end())
      return std::optional(It->second.Address);
    return std::optional<uint64_t>();
  }
  const auto Size = std::max(uint64_t(1), Symbol->Size);
  for (const auto &R : Ranges) {
    if (Symbol->Address < R.Original)
      continue;
    const uint64_t Offset = Symbol->Address - R.Original;
    if (Offset < R.Size && Size <= R.Size - Offset)
      return std::optional<uint64_t>(R.Guest + Offset);
  }
  return failure("symbol is outside allocated kernel storage: " + Name);
}

llvm::Expected<ModuleMappingPlan>
mapKernelImage(const BinaryImage &Image, uint64_t Available,
               const KernelProviders *Provider) {
  const bool I386 = Image.Arch == Arch::X86;
  if (!I386 && Image.Arch != Arch::X64 && Image.Arch != Arch::AArch64)
    return failure("execution requires x86, x86-64 or arm64");
  const auto Target = identifyImageProfile(Image);
  if (Target.Domain != ImageDomain::Kernel ||
      (Target.System != ImageSystem::Linux &&
       Target.System != ImageSystem::Android))
    return failure("missing or conflicting Linux kernel image metadata");
  if (Image.isELF() &&
      (Image.Raw.size() < llvm::ELF::EI_NIDENT ||
       Image.Raw[llvm::ELF::EI_CLASS] !=
           (I386 ? llvm::ELF::ELFCLASS32 : llvm::ELF::ELFCLASS64) ||
       Image.Raw[llvm::ELF::EI_DATA] != llvm::ELF::ELFDATA2LSB))
    return failure("expected a matching little-endian kernel ELF class");
  if (Image.IsRelocatable)
    return linkKernelModule(Image, Available, Provider);
  if (Provider)
    return failure("a kernel provider requires a relocatable module");
  if (!Image.Imports.empty() || !Image.DynInfo.NeededLibs.empty())
    return failure("linked kernels cannot depend on a dynamic loader");
  if (!Image.isELF() && Image.Arch != Arch::AArch64)
    return failure("x86 execution requires a decoded ELF kernel");

  std::vector<const Segment *> Segments;
  std::optional<LegacySections> Mixed;
  const auto PerCPU = linuxX86PerCPU(Image);
  for (const auto &S : Image.Segments)
    if (S.Size) {
      if (S.FileSz > S.Size || S.Data.size() < S.FileSz ||
          S.Size > UINT64_MAX - S.VA ||
          S.VA + S.Size > UINT64_MAX - (PageSize - 1))
        return failure("invalid linked segment extent");
      if (PerCPU && PerCPU->Storage == &S)
        continue;
      if (!Image.isELF() && S.isWritable() && S.isExecutable()) {
        if (Mixed || !(Mixed = legacySections(Image, S)))
          return failure("writable executable kernel segment");
      } else if (Image.Format == BinaryFormat::Raw && S.isExecutable() &&
                 S.VA == Image.Base && S.FileSz == Image.Raw.size() &&
                 Image.AArch64LinuxKernel &&
                 Image.AArch64LinuxKernel->legacyBoot()) {
        if (Mixed || !(Mixed = legacySections(Image, S)))
          return failure("incomplete arm64 boot segment boundaries");
      }
      Segments.push_back(&S);
    }
  if (Segments.empty())
    return failure("empty linked image");
  llvm::sort(Segments,
             [](const auto *A, const auto *B) { return A->VA < B->VA; });
  const auto Base = llvm::alignDown(Segments.front()->VA, PageSize);
  const auto *Last = Segments.back();
  const auto SegmentEnd = Last->VA + Last->Size;
  auto End = llvm::alignTo(SegmentEnd, PageSize);
  // Old raw Images may end at _edata or __bss_stop, before the boot
  // allocation's page directories. Their link-time addresses can occur in
  // RELA addends. Honor a checked, page-aligned image_size only for this
  // layout, and count the zero-filled pages against the ordinary RAM limit.
  // https://github.com/torvalds/linux/blob/v4.9/arch/arm64/kernel/vmlinux.lds.S
  bool Extend = false;
  if (Image.Format == BinaryFormat::Raw && Image.AArch64LinuxKernel &&
      Image.AArch64LinuxKernel->legacyBoot()) {
    const auto H = linuxArm64ImageHeader(Image);
    if (!H || Base != Image.Base || H->ImageSize % PageSize ||
        H->ImageSize > UINT64_MAX - Base || H->ImageSize < End - Base ||
        SegmentEnd - Base < Image.Raw.size())
      return failure("invalid arm64 boot allocation");
    const auto BootEnd = Base + H->ImageSize;
    if (Image.AArch64LinuxKernel->BootEnd &&
        Image.AArch64LinuxKernel->BootEnd != BootEnd)
      return failure("conflicting arm64 boot allocation");
    if (SegmentEnd < BootEnd) {
      if ((!Mixed || Mixed->Storage != Last) &&
          (!Last->isWritable() || Last->isExecutable()))
        return failure("arm64 boot allocation lacks a data boundary");
      End = BootEnd;
      Extend = true;
    }
  }
  if (I386 && End > (uint64_t{1} << 32))
    return failure("i386 kernel segment exceeds 32-bit storage");
  if (End - Base > Available)
    return failure("linked image exceeds the guest RAM limit");

  // A flat arm64 Image uses analysis offsets starting at zero. The checked
  // CPU owns low vector and entry pages. Preserve the linked text address
  // when known. Otherwise give position-independent code the same aligned
  // guest placement as a standalone arm64 module.
  auto GuestBase = Base;
  if (!Image.isELF()) {
    auto Text = Image.AArch64LinuxKernel
                    ? Image.AArch64LinuxKernel->LinkedTextBase.value_or(0)
                    : 0;
    if (!Text)
      Text = Image.Base ? Image.Base : Arm64GuestBase;
    if (Base < Image.Base || Text % PageSize ||
        End - Image.Base > UINT64_MAX - Text)
      return failure("invalid arm64 kernel text base");
    GuestBase = Text + (Base - Image.Base);
  }

  auto Layout = std::make_shared<KernelLayout>();
  if (auto H = linuxArm64ImageHeader(Image)) {
    if (H->bigEndian())
      return failure("execution requires a little-endian arm64 Image");
    Layout->KernelPageSize = H->PageSize;
  }
  if (GuestBase != Base)
    Layout->AnalysisBase = Base;
  std::vector<unsigned> Pages((End - Base) / PageSize);
  uint64_t PriorEnd = Base;
  for (const auto *S : Segments) {
    if (S->VA < PriorEnd || S->Size > End - S->VA)
      return failure("overlapping kernel segments");
    PriorEnd = S->VA + S->Size;
    const auto First = (S->VA - Base) / PageSize;
    const auto Limit = llvm::divideCeil(PriorEnd - Base, PageSize);
    const bool Code = !Image.isELF() && S->isExecutable();
    const bool Split = Mixed && Mixed->Storage == S;
    const unsigned Permissions =
        Split ? Read
              : Read | (Code ? Execute : 0u) | (S->isWritable() ? Write : 0u);
    for (auto I = First; I < Limit; ++I) {
      auto &P = Pages[I];
      if (!P)
        P = Permissions;
      else
        P = Read | ((P | Permissions) & Execute) | (P & Permissions & Write);
    }
    if (Image.isELF())
      continue;
    // EFI commonly combines kernel code, constant data and init code in
    // one executable PE section. Honor the kernel's own rodata boundaries.
    auto AddRange = [&](uint64_t Start, uint64_t Stop, bool IsCode) {
      if (Start >= Stop)
        return;
      const auto FileEnd = std::min(Stop, S->VA + S->FileSz);
      const auto Bytes = IsCode && Start < FileEnd ? FileEnd - Start : 0;
      Layout->Ranges.push_back(
          {Start, GuestBase + (Start - Base), Stop - Start, Bytes});
    };
    if (Split) {
      // A partial final init page remains RX. Only actual text bytes
      // can be selected as a call target. Leave all unclassified gaps R.
      auto Mark = [&](va_t Start, va_t Stop, unsigned Flags) {
        std::fill(Pages.begin() + (Start - Base) / PageSize,
                  Pages.begin() + llvm::divideCeil(Stop - Base, PageSize),
                  Flags);
      };
      Mark(Mixed->Text, Mixed->Rodata, Read | Execute);
      Mark(Mixed->Init, Mixed->EndInit, Read | Execute);
      Mark(Mixed->Data, PriorEnd, Read | Write);
      AddRange(S->VA, Mixed->Text, false);
      AddRange(Mixed->Text, Mixed->Rodata, true);
      AddRange(Mixed->Rodata, Mixed->Init, false);
      AddRange(Mixed->Init, Mixed->EndInit, true);
      AddRange(Mixed->EndInit, Mixed->Data, false);
      AddRange(Mixed->Data, PriorEnd, false);
      continue;
    }
    if (Image.AArch64LinuxKernel) {
      const auto [ROStart, ROEnd] = Image.AArch64LinuxKernel->ReadOnlyData;
      const auto Start = std::max(S->VA, ROStart);
      const auto Stop = std::min(PriorEnd, ROEnd);
      if (Start < Stop) {
        AddRange(S->VA, Start, Code);
        AddRange(Start, Stop, false);
        AddRange(Stop, PriorEnd, Code);
        for (auto P = llvm::divideCeil(Start - Base, PageSize);
             P < (Stop - Base) / PageSize; ++P)
          Pages[P] = Read;
        continue;
      }
    }
    AddRange(S->VA, PriorEnd, Code);
  }
  if (Extend) {
    const auto First = (SegmentEnd - Base) / PageSize;
    if (SegmentEnd % PageSize && Pages[First] != (Read | Write))
      return failure("arm64 boot allocation shares a non-data page");
    std::fill(Pages.begin() + First, Pages.end(), Read | Write);
    Layout->Ranges.push_back(
        {SegmentEnd, GuestBase + (SegmentEnd - Base), End - SegmentEnd, 0});
  }
  if (Image.isELF())
    if (auto E = mapSections(Image, Segments, *Layout, Pages, Base,
                             PerCPU.has_value()))
      return std::move(E);

  ModuleMappingPlan Plan{};
  Plan.Image.Base = GuestBase;
  Plan.Size = End - Base;
  if (PerCPU) {
    // Copy the initial bytes to the gap left in the linked image. Never
    // create a mapping at address zero or overwrite another segment's page.
    const auto Address = PerCPU->LoadAddress;
    const auto &S = *PerCPU->Storage;
    const auto Size = llvm::alignTo(S.Size, PageSize);
    if (Address % PageSize || Address < Base || Address >= End ||
        Size > End - Address ||
        llvm::any_of(llvm::ArrayRef(Pages).slice((Address - Base) / PageSize,
                                                 Size / PageSize),
                     [](unsigned P) { return P != 0; }))
      return failure("invalid per-CPU load range");
    ImageMapping Region{Address, Read | Write, std::vector<uint8_t>(Size)};
    std::copy_n(S.Data.begin(), S.FileSz, Region.Bytes.begin());
    Plan.Image.Regions.push_back(std::move(Region));
    Plan.Image.MappedBytes += Size;
    Layout->PerCPU = ImageRange{0, Address, S.Size, 0};
    Layout->Ranges.push_back(*Layout->PerCPU);
    llvm::sort(Layout->Ranges,
               [](const auto &A, const auto &B) { return A.Guest < B.Guest; });
  }
  // The boot entry is not a callable kernel function. Only an explicitly
  // requested function can be selected by the execution environment.
  size_t SegmentIndex = 0;
  for (size_t I = 0; I < Pages.size();) {
    const auto First = I;
    const auto Permissions = Pages[I++];
    while (I < Pages.size() && Pages[I] == Permissions)
      ++I;
    if (!Permissions)
      continue;
    const auto Begin = Base + First * PageSize;
    const auto Limit = Base + I * PageSize;
    ImageMapping Region{GuestBase + (Begin - Base), Permissions,
                        std::vector<uint8_t>(Limit - Begin)};
    while (SegmentIndex < Segments.size()) {
      const auto &S = *Segments[SegmentIndex];
      if (S.VA >= Limit)
        break;
      const auto Start = std::max(S.VA, Begin);
      const auto Stop = std::min(S.VA + S.FileSz, Limit);
      if (Start < Stop)
        std::copy_n(S.Data.begin() + (Start - S.VA), Stop - Start,
                    Region.Bytes.begin() + (Start - Begin));
      if (S.VA + S.Size > Limit)
        break;
      ++SegmentIndex;
    }
    Plan.Image.MappedBytes += Region.Bytes.size();
    Plan.Image.Regions.push_back(std::move(Region));
  }
  if (PerCPU)
    llvm::sort(Plan.Image.Regions, [](const auto &A, const auto &B) {
      return A.Address < B.Address;
    });
  auto Entries = linuxKernelExports(Image);
  if (!Image.isELF() && Image.AArch64LinuxKernel)
    if (auto E = applyBootRelocations(Image, Plan, *Layout, Entries))
      return std::move(E);
  if (GuestBase != Base)
    for (auto &E : Entries)
      E.Address = E.Address >= Base && E.Address < End
                      ? GuestBase + (E.Address - Base)
                      : InvalidVA;
  Layout->recordExports(Image.Arch, Entries, Plan);
  Plan.RuntimeData = std::move(Layout);
  return Plan;
}
} // namespace neverd::emulation::linux_supervisor

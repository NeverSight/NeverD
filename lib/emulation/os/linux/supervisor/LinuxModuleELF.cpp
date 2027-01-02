//===- LinuxModuleELF.cpp - Page-separated kernel module linker -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Relink immutable ET_REL section contents in a private guest plan. Every
/// allocated writer must be known and have a disjoint, in-bounds field.
/// Direct calls and explicitly identified callbacks can share a gate. The
/// execution owner decides which of those calls it can service.

#include "LinuxKernelImage.h"

#include "neverd/loader/LinuxModuleImports.h"

#include "llvm/ADT/StringSet.h"
#include "llvm/Object/ELF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MathExtras.h"

namespace neverd::emulation::linux_supervisor {
std::optional<uint8_t> x86IndirectThunkRegister(llvm::StringRef Name,
                                                bool I386) {
  if (!Name.consume_front("__x86_indirect_thunk_"))
    return std::nullopt;
  // arch/x86/include/asm/GEN-for-each-reg.h uses machine encoding order.
  // There is no ordinary compiler function pointer in the stack register.
  static constexpr llvm::StringLiteral Names[] = {
      "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
      "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15"};
  static constexpr llvm::StringLiteral Names32[] = {"eax", "ecx", "edx", "ebx",
                                                    "esp", "ebp", "esi", "edi"};
  const auto Registers = I386 ? llvm::ArrayRef(Names32) : llvm::ArrayRef(Names);
  for (size_t I = 0; I != Registers.size(); ++I)
    if (Registers[I] == Name && I != 4)
      return uint8_t(I);
  return std::nullopt;
}

namespace {
using namespace llvm::ELF;
using namespace limits::emulation;
template <typename Format> struct Linker {
  using File = llvm::object::ELFFile<Format>;
  using Headers = llvm::ArrayRef<typename Format::Shdr>;
  using Relocation = std::conditional_t<Format::Is64Bits, typename Format::Rela,
                                        typename Format::Rel>;
  const BinaryImage &Image;
  const File &Object;
  Headers Sections;
  const KernelProviders *Provider;
  uint64_t Base, Limit, Next;
  ModuleMappingPlan Plan{};
  std::shared_ptr<KernelLayout> Layout = std::make_shared<KernelLayout>();
  struct SectionLocation {
    uint64_t Address = 0;
    std::optional<size_t> Region;
    const Section *Original = nullptr;
  };
  std::vector<SectionLocation> Locations;
  LinuxI386ModuleReferences I386{Image};
  std::map<std::string, uint64_t> Gates;
  llvm::StringSet<> Resolved;
  std::map<uint64_t, uint64_t> Fields;

  Linker(const BinaryImage &Image, const File &Object, Headers Sections,
         uint64_t Address, uint64_t Available, const KernelProviders *Provider)
      : Image(Image), Object(Object), Sections(Sections), Provider(Provider),
        Base(Address), Limit(Base + Available), Next(Base),
        Locations(Sections.size()) {
    Plan.Image.Base = Base;
    Layout->Relocatable = true;
  }

  llvm::Error layout() {
    size_t Source = 0;
    for (size_t I = 0; I < Sections.size(); ++I) {
      const auto &S = Sections[I];
      if (S.sh_type == SHT_NULL)
        continue;
      // ELFLoader retains one section record per non-null header. Its VAs
      // are the coordinate system of existing symbol/debug observations.
      if (Source == Image.Sections.size())
        return failure("missing module section observation");
      const auto &Original = Image.Sections[Source++];
      if (!(S.sh_flags & SHF_ALLOC))
        continue;
      if ((S.sh_flags & (SHF_TLS | SHF_COMPRESSED)) ||
          (S.sh_type != SHT_PROGBITS && S.sh_type != SHT_NOBITS &&
           S.sh_type != SHT_NOTE && S.sh_type != SHT_INIT_ARRAY &&
           S.sh_type != SHT_FINI_ARRAY))
        return failure("unsupported allocated module section: " +
                       Original.Name);
      const bool Code = S.sh_flags & SHF_EXECINSTR;
      if (Code && ((S.sh_flags & SHF_WRITE) || S.sh_type != SHT_PROGBITS))
        return failure("module code must be immutable and file-backed");
      // The loader has validated sh_addralign as a power of two.
      const auto Alignment = std::max<uint64_t>(PageSize, Original.Alignment);
      if (Alignment > Limit - Base || Next > UINT64_MAX - (Alignment - 1))
        return failure("invalid module alignment");
      Next = llvm::alignTo(Next, Alignment);
      if (Next > Limit || S.sh_size > Limit - Next ||
          llvm::alignTo(uint64_t(S.sh_size), PageSize) > Limit - Next)
        return failure("module section exceeds the guest RAM limit");
      // A zero-sized .bss can still have a referenced STT_SECTION symbol.
      // Record its aligned boundary without allocating or fabricating bytes.
      Locations[I].Address = Next;
      Locations[I].Original = &Original;
      if (!S.sh_size)
        continue;
      const auto Size = llvm::alignTo(uint64_t(S.sh_size), PageSize);
      const unsigned Permissions =
          Read | (Code ? Execute : 0u) | (S.sh_flags & SHF_WRITE ? Write : 0u);
      ImageMapping Region{Next, Permissions, std::vector<uint8_t>(Size)};
      if (S.sh_type != SHT_NOBITS) {
        auto Bytes = Object.getSectionContents(S);
        if (!Bytes)
          return Bytes.takeError();
        std::copy(Bytes->begin(), Bytes->end(), Region.Bytes.begin());
      }
      Locations[I].Region = Plan.Image.Regions.size();
      Layout->Ranges.push_back(
          {Original.VA, Next, S.sh_size, Code ? uint64_t(S.sh_size) : 0});
      Plan.Image.Regions.push_back(std::move(Region));
      Plan.Image.MappedBytes += Size;
      Next += Size;
    }
    if (Plan.Image.Regions.empty())
      return failure("module has no allocated sections");
    return llvm::Error::success();
  }

  llvm::Expected<uint64_t> symbol(const typename Format::Sym &Sym,
                                  llvm::StringRef Names, uint32_t Type,
                                  int64_t Addend,
                                  const typename Format::Shdr &Relocated,
                                  LinuxModuleReferenceSite Site) {
    const uint32_t Section = Sym.st_shndx;
    if (Sym.getType() == STT_TLS || Sym.getType() == STT_GNU_IFUNC)
      return failure("unsupported module symbol kind");
    if (Section == SHN_ABS)
      return Sym.st_value;
    if (Section != SHN_UNDEF) {
      if (Section >= Locations.size() || !Locations[Section].Address)
        return failure("module relocation has no allocated symbol owner");
      const auto Size = uint64_t(Sections[Section].sh_size);
      if (Sym.st_value > Size || Sym.st_size > Size - Sym.st_value)
        return failure("module symbol exceeds its section");
      return Locations[Section].Address + Sym.st_value;
    }
    auto Name = Sym.getName(Names);
    if (!Name)
      return Name.takeError();
    if (Name->empty() || Name->size() > 512 || !llvm::json::isUTF8(*Name) ||
        (Sym.getBinding() != STB_GLOBAL && Sym.getBinding() != STB_WEAK))
      return failure("invalid undefined module symbol");
    const bool Code = Relocated.sh_flags & SHF_EXECINSTR;
    Site.Symbol = *Name;
    auto Form = linuxModuleReference(Image.Arch, Type, Addend, Code, Site);
    llvm::ArrayRef<uint8_t> I386Bytes;
    if constexpr (!Format::Is64Bits) {
      auto Bytes = Object.getSectionContents(Relocated);
      if (!Bytes)
        return Bytes.takeError();
      I386Bytes = *Bytes;
      auto Reference = I386.classify(Type, Code, Site.Offset, I386Bytes);
      if (!Reference)
        return Reference.takeError();
      Form = *Reference;
    }
    const bool Call = Form == LinuxModuleReference::Branch;
    std::optional<ImportKind> DeclaredFunction;
    if (Provider) {
      auto Export = Provider->Exports.find(*Name);
      auto Decl = Provider->Declarations.find(*Name);
      if (Decl != Provider->Declarations.end()) {
        auto Entry = Decl->second;
        // Keep the provider entry for version and type checks. Only this
        // module's selected references use private code or storage.
        if (Entry.Kind == ImportKind::BusFunction) {
          if (!Call)
            return failure("linked bus import requires direct calls: " + *Name);
          if (Export == Provider->Exports.end() || !Export->second.Code)
            return failure("linked bus import requires a function export: " +
                           *Name);
        } else if (Entry.Kind == ImportKind::HeapFunction) {
          if (!Call)
            return failure("linked heap import requires direct calls: " +
                           *Name);
        } else if (Entry.Kind != ImportKind::HeapCaches &&
                   Export != Provider->Exports.end())
          return failure("declared import conflicts with provider: " + *Name);
        if (Entry.Kind == ImportKind::HeapCaches ||
            Entry.Kind == ImportKind::Data ||
            Entry.Kind == ImportKind::PerCPU) {
          if (((Entry.Kind == ImportKind::PerCPU ||
                Entry.Kind == ImportKind::HeapCaches ||
                Image.Arch == Arch::X86) &&
               Call) ||
              (Sym.getType() != STT_OBJECT && Sym.getType() != STT_NOTYPE) ||
              (Image.Arch == Arch::X64 ? Type == R_X86_64_PLT32
               : Image.Arch == Arch::X86
                   ? Type == R_386_PLT32
                   : Type == R_AARCH64_CALL26 || Type == R_AARCH64_JUMP26))
            return failure("import_data cannot name a function: " + *Name);
          // RIP-relative instructions measure from the following instruction.
          // A 4-byte displacement can also precede up to four immediate bytes.
          int64_t Bias =
              Image.Arch == Arch::X64 && Code && Type == R_X86_64_PC32 ? 8 : 0;
          // MOV r64, imm64 can materialize S-1 for IS_ERR_OR_NULL(S), or
          // S-sizeof(element) for one-based indexing. Allow a base within
          // the preceding unmapped guard page. Neither an absolute memory
          // operand (moffs) nor a data pointer has this form.
          if (Image.Arch == Arch::X64 && Code && Type == R_X86_64_64 &&
              Addend < 0 && Site.Offset >= 2) {
            auto Bytes = Object.getSectionContents(Relocated);
            if (!Bytes)
              return Bytes.takeError();
            if (((*Bytes)[Site.Offset - 2] & 0xf8) == 0x48 &&
                ((*Bytes)[Site.Offset - 1] & 0xf8) == 0xb8)
              Bias = PageSize;
          }
          // i386 __pa_symbol(S) materializes S - PAGE_OFFSET modulo 2^32.
          // Preserve the REL addend. A load/store displacement or a data
          // pointer still has to fall inside the mapped virtual object.
          const bool Physical = Entry.I386PageOffset && Code &&
                                Type == R_386_32 &&
                                uint32_t(Addend) == 0u - Entry.I386PageOffset &&
                                I386.isAddress(I386Bytes, Site.Offset);
          if (!Physical && (Addend < -Bias || Addend >= int64_t(Entry.Size)))
            return failure("import_data relocation exceeds object: " + *Name);
          Resolved.insert(*Name);
          if (Resolved.size() + Gates.size() > kLinuxKernelMaxImports)
            return failure("module import budget exhausted");
          Layout->DeclaredImports.try_emplace(Name->str(), Entry);
          return Entry.Address;
        }
        if (Form == LinuxModuleReference::Other)
          return failure("declared import needs an exact symbol address: " +
                         *Name);
        if (Entry.Kind == ImportKind::Opaque) {
          if (Call ||
              (Sym.getType() != STT_OBJECT && Sym.getType() != STT_NOTYPE))
            return failure("opaque import cannot name a function: " + *Name);
          Resolved.insert(*Name);
          if (Resolved.size() + Gates.size() > kLinuxKernelMaxImports)
            return failure("module import budget exhausted");
          if (!Provider->ShareImports)
            Entry.Address =
                OpaqueBase + Layout->DeclaredImports.size() * PageSize;
          return Layout->DeclaredImports.try_emplace(Name->str(), Entry)
              .first->second.Address;
        }
        if (Provider->ShareImports && Entry.Address) {
          if (Sym.getType() != STT_NOTYPE && Sym.getType() != STT_FUNC)
            return failure("declared function import has incompatible type: " +
                           *Name);
          Resolved.insert(*Name);
          if (Resolved.size() + Gates.size() > kLinuxKernelMaxImports)
            return failure("module import budget exhausted");
          Layout->DeclaredImports.try_emplace(Name->str(), Entry);
          return Entry.Address;
        }
        DeclaredFunction = Entry.Kind;
      }
      if (!DeclaredFunction && Export != Provider->Exports.end()) {
        const auto &Target = Export->second;
        if (((Call || Sym.getType() == STT_FUNC) && !Target.Code) ||
            (Sym.getType() == STT_OBJECT && Target.Code))
          return failure("kernel export kind mismatch: " + *Name);
        Resolved.insert(*Name);
        if (Resolved.size() + Gates.size() > kLinuxKernelMaxImports)
          return failure("module import budget exhausted");
        return Target.Address;
      }
    }
    if ((!Call && !DeclaredFunction) ||
        (Sym.getType() != STT_NOTYPE && Sym.getType() != STT_FUNC))
      return failure("unresolved module data reference: " + *Name);
    if (auto Found = Gates.find(Name->str()); Found != Gates.end())
      return Found->second;
    if (Gates.size() + Resolved.size() == kLinuxKernelMaxImports ||
        (Gates.size() + 1) * GateStride > Limit - Next)
      return failure("module import gate budget exhausted");
    const auto Address = Next + Gates.size() * GateStride;
    Gates.emplace(Name->str(), Address);
    if (DeclaredFunction)
      Layout->DeclaredImports.emplace(Name->str(),
                                      KernelImport{*DeclaredFunction, Address});
    return Address;
  }

  llvm::Error fixups() {
    uint64_t Count = 0;
    for (const auto &S : Sections) {
      if (S.sh_type == SHT_RELR || S.sh_type == SHT_ANDROID_REL ||
          S.sh_type == SHT_ANDROID_RELA || S.sh_type == SHT_ANDROID_RELR ||
          S.sh_type == SHT_AARCH64_AUTH_RELR)
        return failure("unsupported packed module relocations");
      if (S.sh_type != SHT_REL && S.sh_type != SHT_RELA)
        continue;
      if (!S.sh_info || S.sh_info >= Sections.size())
        return failure("invalid module relocation target");
      if (!(Sections[S.sh_info].sh_flags & SHF_ALLOC) || !S.sh_size)
        continue;
      if (S.sh_type != (Format::Is64Bits ? SHT_RELA : SHT_REL) ||
          S.sh_entsize != sizeof(Relocation) ||
          S.sh_size % sizeof(Relocation) || !Locations[S.sh_info].Region ||
          S.sh_link >= Sections.size() ||
          Sections[S.sh_link].sh_type != SHT_SYMTAB)
        return failure("invalid allocated module relocation table");
      const auto &Table = Sections[S.sh_link];
      if (Table.sh_entsize != sizeof(typename Format::Sym))
        return failure("invalid module symbol table");
      auto Symbols = Object.symbols(&Table);
      if (!Symbols)
        return Symbols.takeError();
      auto Names = Object.getStringTableForSymtab(Table);
      if (!Names)
        return Names.takeError();
      auto Records = [&] {
        if constexpr (Format::Is64Bits)
          return Object.relas(S);
        else
          return Object.rels(S);
      }();
      if (!Records)
        return Records.takeError();
      if (Records->size() > kLinuxKernelMaxRelocations - Count)
        return failure("module relocation budget exhausted");
      Count += Records->size();
      auto &Region = Plan.Image.Regions[*Locations[S.sh_info].Region];
      const auto &Target = Sections[S.sh_info];
      const auto Size = uint64_t(Target.sh_size);
      const llvm::StringRef SectionName =
          Target.sh_type == SHT_PROGBITS
              ? llvm::StringRef(Locations[S.sh_info].Original->Name)
              : llvm::StringRef();
      for (const auto &R : *Records) {
        const auto Type = R.getType(false);
        auto Width = relocationWidth(Image.Arch, Type);
        if (!Width)
          return Width.takeError();
        if (!*Width)
          continue;
        const auto Index = R.getSymbol(false);
        const uint64_t Offset = R.r_offset;
        if (Index >= Symbols->size() || Offset > Size || *Width > Size - Offset)
          return failure("out-of-bounds module relocation");
        const auto Place = Region.Address + Offset;
        auto I = Fields.lower_bound(Place);
        if ((I != Fields.end() && I->first < Place + *Width) ||
            (I != Fields.begin() && std::prev(I)->second > Place))
          return failure("overlapping module relocations");
        Fields.emplace_hint(I, Place, Place + *Width);
        auto Field = llvm::MutableArrayRef(Region.Bytes).slice(Offset, *Width);
        int64_t Addend;
        if constexpr (Format::Is64Bits)
          Addend = R.r_addend;
        else
          Addend = llvm::SignExtend64<32>(
              llvm::support::endian::read32le(Field.data()));
        auto Value = symbol((*Symbols)[Index], *Names, Type, Addend, Target,
                            {SectionName, {}, Offset, Size});
        if (!Value)
          return Value.takeError();
        if (auto E = relocate(Image.Arch, Type, Field, Place, *Value, Addend))
          return E;
        ++Layout->Relocations;
      }
    }
    return llvm::Error::success();
  }

  llvm::Expected<ModuleMappingPlan> build() {
    if (Provider) {
      auto Checked = checkModuleVersions(Image, *Provider);
      if (!Checked)
        return Checked.takeError();
      Layout->CheckedVersions = *Checked;
    }
    if (auto E = layout())
      return std::move(E);
    if (auto E = fixups())
      return std::move(E);
    if (Provider && !Provider->ShareImports)
      if (auto E = Provider->checkDeclarations(Layout->DeclaredImports))
        return std::move(E);
    auto Exports =
        linuxModuleExports(Image, [&](const Section &Sec) -> LinuxExportRegion {
          const auto L = llvm::find_if(Locations, [&](const auto &Entry) {
            return Entry.Original == &Sec;
          });
          if (L == Locations.end() || !L->Region)
            return {};
          const auto &R = Plan.Image.Regions[*L->Region];
          return {R.Address, llvm::ArrayRef(R.Bytes).take_front(Sec.Size)};
        });
    Layout->recordExports(Image.Arch, Exports, Plan);
    if (!Gates.empty()) {
      const auto Bytes = llvm::alignTo(Gates.size() * GateStride, PageSize);
      if (Bytes > Limit - Next)
        return failure("module gate pages exceed the guest RAM limit");
      ImageMapping Region{Next, Read | Execute, std::vector<uint8_t>(Bytes)};
      for (const auto &[Name, Address] : Gates) {
        auto *P = Region.Bytes.data() + (Address - Next);
        // Relocations and function pointers always name the first byte.
        // Read or change the guest IRQ mask before the service boundary.
        if (isDevicePacketFreeAny(Name) ||
            (Provider &&
             (isRWSpin(Name) ? Provider->QRWLocks : Provider->QSpinlocks)))
          if (auto Code = emitIRQGate(Image.Arch, Name, P)) {
            Layout->Imports.emplace(Address, KernelGate{Name, *Code});
            continue;
          }
        auto *Begin = P;
        if (Image.Arch == Arch::X64 || Image.Arch == Arch::X86) {
          if (auto Register =
                  x86IndirectThunkRegister(Name, Image.Arch == Arch::X86)) {
            // jmp *%reg preserves flags and the incoming return address
            // for both ordinary calls and tail branches to the thunk.
            if (*Register >= 8)
              *P++ = 0x41; // REX.B
            *P++ = 0xff;
            *P = uint8_t(0xe0 | (*Register & 7));
          } else {
            *P = 0xc3; // ret, admitted only after service handling
          }
          ++P;
        } else {
          llvm::support::endian::write32le(P, 0xd65f03c0); // ret x30
          P += sizeof(uint32_t);
        }
        Layout->Imports.emplace(Address,
                                KernelGate{Name, {unsigned(P - Begin)}});
      }
      Plan.Image.Regions.push_back(std::move(Region));
      Plan.Image.MappedBytes += Bytes;
      Next += Bytes;
    }
    Plan.Size = Next - Base;
    Layout->BoundSymbols = Resolved.size();
    Plan.RuntimeData = std::move(Layout);
    return std::move(Plan);
  }
};
template <typename Format>
llvm::Expected<ModuleMappingPlan> linkModule(const BinaryImage &Image,
                                             uint64_t Available,
                                             const KernelProviders *Provider) {
  auto Object = llvm::object::ELFFile<Format>::create(llvm::StringRef(
      reinterpret_cast<const char *>(Image.Raw.data()), Image.Raw.size()));
  if (!Object)
    return Object.takeError();
  auto Sections = Object->sections();
  if (!Sections)
    return Sections.takeError();
  // x86-64 kernel code uses sign-extended 32-bit absolute addresses. Place an
  // arm64 module just beyond its optional provider to keep branch references
  // local. Individual relocations still have to pass their own range checks.
  uint64_t Base =
      Image.Arch == Arch::X64 ? 0xffffffffc0000000ULL : LowModuleBase;
  if (Provider && Provider->NextModule)
    Base = Provider->NextModule;
  const uint64_t Limit = Format::Is64Bits ? UINT64_MAX : UINT32_MAX;
  if (Base > Limit || Available > Limit - Base)
    return failure("module address range overflow");
  return Linker<Format>(Image, *Object, *Sections, Base, Available, Provider)
      .build();
}
} // namespace

llvm::Expected<ModuleMappingPlan>
linkKernelModule(const BinaryImage &Image, uint64_t Available,
                 const KernelProviders *Provider) {
  if (Image.Arch == Arch::X86)
    return linkModule<llvm::object::ELF32LE>(Image, Available, Provider);
  return linkModule<llvm::object::ELF64LE>(Image, Available, Provider);
}
} // namespace neverd::emulation::linux_supervisor

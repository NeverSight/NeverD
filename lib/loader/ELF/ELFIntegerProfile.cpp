//===- ELFIntegerProfile.cpp - RISC-V and PowerPC ELF profile admission -===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Validate the class, encoding, ABI and extension evidence at the ELF
/// boundary.
///
//===----------------------------------------------------------------------===//

#include "ELFIntegerProfile.h"

#include "ELFLoaderDetail.h"

#include "neverd/ArchSupport.h"
#include "neverd/decode/SPU/Instruction.h"
#include "neverd/loader/ELF/PowerPCABI.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/TypeSwitch.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/RISCVAttributeParser.h"
#include "llvm/TargetParser/RISCVISAInfo.h"

#include <cstring>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace neverd::elf_loader {
namespace {
template <typename ELFT>
llvm::Error readPPC64Profile(const llvm::object::ELFFile<ELFT> &File,
                             llvm::ArrayRef<typename ELFT::Shdr> Sections,
                             Arch &A, PPC64LinkageTables *Linkage) {
  using namespace llvm::ELF;
  const auto &Header = File.getHeader();
  llvm::StringRef SectionNames;
  if (Header.e_shstrndx != SHN_UNDEF) {
    auto Names = File.getSectionStringTable(Sections);
    if (!Names)
      return Names.takeError();
    SectionNames = *Names;
  }
  const bool Cell = Header.e_ident[EI_OSABI] == ppc_elf::CellOSABI;
  PPC64LinkageTables Tables;
  for (const auto &S : Sections) {
    if (SectionNames.empty() || !S.sh_name)
      continue;
    auto Name = File.getSectionName(S, SectionNames);
    if (!Name)
      return Name.takeError();
    if (*Name != ppc_elf::DescriptorSection)
      continue;
    const bool ValidStride = Cell
                                 ? S.sh_entsize == ppc_elf::CellDescriptorSize
                                 : S.sh_entsize == ppc_elf::EnvironmentOffset ||
                                       S.sh_entsize == ppc_elf::DescriptorSize;
    if (Tables.Size || S.sh_type != SHT_PROGBITS ||
        (S.sh_flags & (SHF_ALLOC | SHF_EXECINSTR)) != SHF_ALLOC || !S.sh_size ||
        (S.sh_entsize && (!ValidStride || S.sh_size % S.sh_entsize)))
      return llvm::createStringError("elf: invalid PPC64 .opd section");
    Tables = {S.sh_addr, S.sh_size, static_cast<unsigned>(S.sh_entsize)};
  }
  std::optional<va_t> Address, Size;
  std::optional<va_t> JumpRel, JumpSize, JumpType, Glink, Options;
  auto Segments = File.program_headers();
  if (!Segments)
    return Segments.takeError();
  for (const auto &P : *Segments) {
    if (P.p_type != PT_DYNAMIC)
      continue;
    if (Cell)
      return llvm::createStringError(
          "elf: dynamic CellOS PPU images are unsupported");
    auto Bytes = File.getSegmentContents(P);
    if (!Bytes)
      return Bytes.takeError();
    if (Bytes->size() % sizeof(typename ELFT::Dyn))
      return llvm::createStringError("elf: truncated PPC64 dynamic table");
    bool Terminated = false;
    for (size_t I = 0; I + sizeof(typename ELFT::Dyn) <= Bytes->size();
         I += sizeof(typename ELFT::Dyn)) {
      typename ELFT::Dyn D;
      std::memcpy(&D, Bytes->data() + I, sizeof(D));
      if (D.d_tag == DT_NULL) {
        Terminated = true;
        break;
      }
      std::optional<va_t> *Field = nullptr;
      switch (D.d_tag) {
      case ppc_elf::DynamicOPD:
        Field = &Address;
        break;
      case ppc_elf::DynamicOPDSize:
        Field = &Size;
        break;
      case DT_JMPREL:
        Field = &JumpRel;
        break;
      case DT_PLTRELSZ:
        Field = &JumpSize;
        break;
      case DT_PLTREL:
        Field = &JumpType;
        break;
      case ppc_elf::DynamicGlink:
        Field = &Glink;
        break;
      case ppc_elf::DynamicOptions:
        Field = &Options;
        break;
      default:
        continue;
      }
      if (*Field)
        return llvm::createStringError("elf: duplicate PPC64 dynamic tag");
      *Field = D.d_un.d_val;
    }
    if (!Terminated)
      return llvm::createStringError("elf: unterminated PPC64 dynamic table");
  }
  if (Address || Size) {
    if (!Address || !Size || !*Size ||
        (Tables.Size && (Tables.Address != *Address || Tables.Size != *Size)))
      return llvm::createStringError(
          "elf: conflicting PPC64 descriptor tables");
    Tables = {*Address, *Size, Tables.EntrySize, true};
  }
  if (Cell) {
    // No .opd extent means the header identifies just one descriptor.
    // Do not interpret adjacent data as more function pointers.
    if (!Tables.Size)
      Tables = {Header.e_entry, ppc_elf::CellDescriptorSize};
    Tables.EntrySize = ppc_elf::CellDescriptorSize;
    if (Tables.Address % ppc_elf::CellDescriptorFieldSize ||
        Tables.Address > UINT32_MAX ||
        Tables.Size - 1 > UINT32_MAX - Tables.Address ||
        Tables.Size % Tables.EntrySize || Header.e_entry < Tables.Address ||
        Header.e_entry - Tables.Address >= Tables.Size ||
        (Header.e_entry - Tables.Address) % Tables.EntrySize)
      return llvm::createStringError(
          "elf: invalid CellOS PPU descriptor bounds");
    A = Arch::PPC64ELFv1;
    if (Linkage)
      *Linkage = Tables;
    return llvm::Error::success();
  }
  if (Tables.Size && Header.e_flags == ppc_elf::ELFv2)
    return llvm::createStringError("elf: PPC64 ELFv2 conflicts with .opd");
  if (Tables.Size) {
    if (Tables.Address % ppc_elf::WordSize || Tables.Size % ppc_elf::WordSize ||
        Tables.Size < ppc_elf::EnvironmentOffset ||
        Tables.Size > InvalidVA - Tables.Address)
      return llvm::createStringError(
          "elf: invalid PPC64 descriptor table bounds");
    A = ELFT::Endianness == llvm::endianness::little ? Arch::PPC64LEELFv1
                                                     : Arch::PPC64ELFv1;
  } else if (Header.e_flags != ppc_elf::ELFv2)
    return llvm::createStringError("elf: missing PPC64 ABI or .opd evidence");
  if (JumpRel || JumpSize || JumpType) {
    if (!JumpRel || !JumpSize || JumpType != DT_RELA ||
        *JumpSize % sizeof(typename ELFT::Rela) ||
        *JumpSize > InvalidVA - *JumpRel)
      return llvm::createStringError("elf: invalid PPC64 PLT relocation table");
    Tables.JumpRelocations = *JumpRel;
    Tables.JumpRelocationSize = *JumpSize;
  }
  Tables.Glink = Glink;
  Tables.PLTLocalEntry = Options.value_or(0) & ppc_elf::LocalEntryOption;
  if (Linkage)
    *Linkage = Tables;
  return llvm::Error::success();
}

// Section headers are optional on an executable. Use the actual load map
// to rule out dynamic linkage, overlapping memory and a reset into zero fill.
static llvm::Error checkM68KSegments(const llvm::object::ELF32BEFile &File) {
  using namespace llvm::ELF;
  const auto &Header = File.getHeader();
  if (Header.e_type == ET_DYN || (Header.e_entry & 1))
    return llvm::createStringError("elf: unsupported M68K entry or image type");
  auto Segments = File.program_headers();
  if (!Segments)
    return Segments.takeError();
  if (Header.e_type == ET_REL) {
    if (Header.e_entry || !Segments->empty())
      return llvm::createStringError(
          "elf: unexpected M68K object entry or segments");
    return llvm::Error::success();
  }
  std::map<uint64_t, uint64_t> Loaded;
  bool EntryWord = false;
  for (const auto &P : *Segments) {
    if (P.p_type == PT_DYNAMIC || P.p_type == PT_INTERP)
      return llvm::createStringError(
          "elf: dynamic M68K linkage is unsupported");
    if (P.p_type != PT_LOAD || !P.p_memsz)
      continue;
    const uint64_t Start = P.p_vaddr, End = Start + P.p_memsz;
    const auto Next = Loaded.lower_bound(Start);
    if (End - 1 > UINT32_MAX || (Next != Loaded.end() && Next->first < End) ||
        (Next != Loaded.begin() && std::prev(Next)->second > Start))
      return llvm::createStringError(
          "elf: invalid or overlapping M68K load segments");
    Loaded.emplace_hint(Next, Start, End);
    if ((P.p_flags & PF_X) && Header.e_entry >= Start &&
        rangeInBounds(Header.e_entry - Start, sizeof(uint16_t), P.p_filesz))
      EntryWord = true;
  }
  if (!EntryWord)
    return llvm::createStringError(
        "elf: M68K entry has no executable instruction word");
  return llvm::Error::success();
}

// An m68k PC16 data reference and a call have the same relocation number.
// Admit only proved direct transfers in executable sections.
// The branch-reference table can then assign an undefined callee its own
// extern identity without treating a data symbol as a function.
static llvm::Error
checkM68KObject(const llvm::object::ELF32BEFile &File,
                llvm::ArrayRef<llvm::object::ELF32BE::Shdr> Sections) {
  using namespace llvm::ELF;
  std::map<uint32_t, std::set<uint32_t>> Written;
  std::set<uint32_t> GOTBases, GOTLoads;
  for (const auto &S : Sections) {
    if (S.sh_type == SHT_DYNAMIC ||
        ((S.sh_flags & SHF_ALLOC) &&
         (S.sh_type == SHT_REL || S.sh_type == SHT_RELA ||
          S.sh_type == SHT_RELR)))
      return llvm::createStringError(
          "elf: dynamic M68K relocations are unsupported");
    if (File.getHeader().e_type != ET_REL || !S.sh_size ||
        (S.sh_type != SHT_REL && S.sh_type != SHT_RELA))
      continue;
    if (S.sh_info >= Sections.size() || S.sh_link >= Sections.size())
      return llvm::createStringError("elf: invalid M68K relocation section");
    const auto &Target = Sections[S.sh_info];
    if (!(Target.sh_flags & SHF_ALLOC))
      continue;
    const auto &Table = Sections[S.sh_link];
    if (S.sh_type != SHT_RELA || Table.sh_type != SHT_SYMTAB ||
        Target.sh_type == SHT_NOBITS)
      return llvm::createStringError("elf: unsupported M68K relocation table");
    auto Relocs = File.relas(S);
    if (!Relocs)
      return Relocs.takeError();
    auto Bytes = File.getSectionContents(Target);
    if (!Bytes)
      return Bytes.takeError();
    auto Symbols = File.symbols(&Table);
    if (!Symbols)
      return Symbols.takeError();
    auto Strings = File.getStringTableForSymtab(Table);
    if (!Strings)
      return Strings.takeError();
    auto &Locations = Written[S.sh_info];
    for (const auto &R : *Relocs) {
      const uint32_t Kind = R.getType(false);
      if (Kind == R_68K_NONE)
        continue;
      const uint32_t At = R.r_offset, Index = R.getSymbol(false);
      if (!Index || Index >= Symbols->size())
        return llvm::createStringError("elf: invalid M68K relocation symbol");
      const auto &Symbol = (*Symbols)[Index];
      const bool Base = Kind == R_68K_GOTPCREL16;
      const bool Cell = Kind == R_68K_GOTOFF16;
      if ((Base &&
           (Symbol.st_shndx != SHN_UNDEF || Symbol.getType() != STT_NOTYPE)) ||
          (Cell && R.r_addend))
        return llvm::createStringError("elf: unsupported M68K GOT reference");
      if (Symbol.st_shndx == SHN_UNDEF) {
        auto Name = Symbol.getName(*Strings);
        if (!Name)
          return Name.takeError();
        if (Name->empty() || R.r_addend != 0 ||
            Symbol.getBinding() == STB_WEAK ||
            Base != (*Name == detail::kGlobalOffsetTable))
          return llvm::createStringError(
              "elf: unsupported M68K external reference");
      } else if (Symbol.st_shndx >= Sections.size() ||
                 !(Sections[Symbol.st_shndx].sh_flags & SHF_ALLOC))
        return llvm::createStringError(
            "elf: M68K relocation symbol has no loaded section");
      const bool Code = Target.sh_flags & SHF_EXECINSTR;
      if (Code ? !Base && !Cell && !detail::isBranchReference(Arch::M68K, Kind)
               : (Kind != R_68K_32 && Kind != R_68K_PC32))
        return llvm::createStringError(
            "elf: unsupported M68K relocation %u in allocated section", Kind);
      const unsigned Width =
          Base || Cell || Kind == R_68K_PC16 || Kind == R_68K_PLT16
              ? sizeof(uint16_t)
              : sizeof(uint32_t);
      if (At > Bytes->size() || Width > Bytes->size() - At)
        return llvm::createStringError("elf: truncated M68K relocation field");
      if (Code) {
        if (At < sizeof(uint16_t) || (At & 1))
          return llvm::createStringError(
              "elf: misplaced M68K instruction relocation");
        const auto Op = llvm::support::endian::read16be(Bytes->data() + At -
                                                        sizeof(uint16_t));
        if (Base) {
          // LEA (d16,PC),A5 materializes the GOT address.
          if (Op != 0x4bfa)
            return llvm::createStringError(
                "elf: unsupported M68K GOT base instruction");
          GOTBases.insert(S.sh_info);
        } else if (Cell) {
          // MOVE.L (d16,A5),Dn or MOVEA.L (d16,A5),An.
          if ((Op & 0xf1bf) != 0x202d)
            return llvm::createStringError(
                "elf: unsupported M68K GOT load instruction");
          GOTLoads.insert(S.sh_info);
        } else {
          if (Symbol.getType() == STT_OBJECT ||
              (Symbol.st_shndx != SHN_UNDEF &&
               !(Sections[Symbol.st_shndx].sh_flags & SHF_EXECINSTR)))
            return llvm::createStringError(
                "elf: M68K branch names a data symbol");
          const bool Transfer =
              Kind == R_68K_32
                  ? Op == 0x4eb9 || Op == 0x4ef9
                  : Op == 0x4eba || Op == 0x4efa || (Op & 0xf0ff) == 0x6000;
          if (!Transfer)
            return llvm::createStringError(
                "elf: M68K relocation does not match a direct transfer");
        }
      }
      // Another field must not overwrite the opcode that justified this one.
      const uint32_t Begin = Code ? At - sizeof(uint16_t) : At;
      for (uint32_t I = Begin; I < At + Width; ++I)
        if (!Locations.insert(I).second)
          return llvm::createStringError("elf: overlapping M68K relocations");
    }
  }
  if (GOTBases != GOTLoads)
    return llvm::createStringError("elf: incomplete M68K GOT references");
  return llvm::Error::success();
}

// Identify and load must agree even when ELF machine, class and flags conflict.
/// Admit a static, locally resident SPU image. A second overlay at an
/// address would require execution state the image cannot describe.
/// The SPU ABI, sections 3.2 and 3.4, rounds loads to quadwords.
/// Only instruction sections can establish an entry point.
llvm::Error checkSPUProfile(const llvm::object::ELF32BEFile &File) {
  using namespace llvm::ELF;
  const auto &Header = File.getHeader();
  if (Header.e_machine != EM_SPU || Header.e_type != ET_EXEC ||
      Header.e_ident[EI_OSABI] != ELFOSABI_NONE ||
      Header.e_ident[EI_ABIVERSION] || Header.e_flags ||
      !spu::validPC(Header.e_entry))
    return llvm::createStringError("elf: unsupported SPU executable profile");

  auto Programs = File.program_headers();
  if (!Programs)
    return Programs.takeError();
  constexpr unsigned Alignment = spu::kQuadwordBytes;
  const auto Aligned = [](uint64_t Value, uint64_t Bytes) {
    return !Bytes || (llvm::isPowerOf2_64(Bytes) && Value % Bytes == 0);
  };
  using Load = llvm::object::ELF32BE::Phdr;
  std::map<uint64_t, const Load *> Loads;
  for (const auto &P : *Programs) {
    if (P.p_type == PT_NULL || P.p_type == PT_NOTE || P.p_type == PT_PHDR ||
        P.p_type == PT_GNU_STACK)
      continue;
    const uint64_t Start = P.p_vaddr, Size = P.p_memsz;
    if (P.p_type != PT_LOAD || P.p_paddr != Start || !(P.p_flags & PF_R) ||
        (P.p_flags & ~(PF_R | PF_W | PF_X)) || !Aligned(Start, Alignment) ||
        !Aligned(P.p_offset, Alignment) || !Aligned(Size, Alignment) ||
        !Aligned(P.p_filesz, Alignment) ||
        (P.p_align && (!llvm::isPowerOf2_64(P.p_align) ||
                       Start % P.p_align != P.p_offset % P.p_align)) ||
        P.p_filesz > Size ||
        !rangeInBounds(P.p_offset, P.p_filesz, File.getBufSize()) ||
        !rangeInBounds(Start, Size, spu::kLocalStoreBytes))
      return llvm::createStringError("elf: invalid SPU load segment");
    if (!Size)
      continue;
    auto Next = Loads.lower_bound(Start);
    if ((Next != Loads.end() && Next->first < Start + Size) ||
        (Next != Loads.begin() &&
         std::prev(Next)->second->p_memsz > Start - std::prev(Next)->first))
      return llvm::createStringError("elf: overlapping SPU load segments");
    Loads.emplace_hint(Next, Start, &P);
  }

  auto Sections = File.sections();
  if (!Sections)
    return Sections.takeError();
  auto Names = File.getSectionStringTable(*Sections);
  if (!Names)
    return Names.takeError();
  bool EntryInCode = false;
  using Section = llvm::object::ELF32BE::Shdr;
  std::map<uint64_t, const Section *> Placed;
  std::set<const Load *> CodeLoads;
  for (const auto &S : *Sections) {
    if (S.sh_type == SHT_DYNAMIC || S.sh_type == SHT_DYNSYM ||
        S.sh_type == SHT_RELA || S.sh_type == SHT_REL || S.sh_type == SHT_RELR)
      return llvm::createStringError("elf: unresolved SPU linkage");
    if (!S.sh_size || !(S.sh_flags & SHF_ALLOC))
      continue;
    const uint64_t Start = S.sh_addr, Size = S.sh_size;
    const bool Execute = S.sh_flags & SHF_EXECINSTR;
    const bool ZeroFill = S.sh_type == SHT_NOBITS;
    const auto After = Loads.upper_bound(Start);
    if (After == Loads.begin() || !Aligned(Start, S.sh_addralign) ||
        (!ZeroFill && S.sh_type != SHT_PROGBITS && S.sh_type != SHT_NOTE) ||
        (S.sh_flags & (SHF_TLS | SHF_COMPRESSED)))
      return llvm::createStringError("elf: invalid SPU local-store section");
    const auto &P = *std::prev(After)->second;
    const uint64_t Offset = Start - P.p_vaddr;
    if (!rangeInBounds(Offset, Size, P.p_memsz) ||
        ((S.sh_flags & SHF_WRITE) && !(P.p_flags & PF_W)) ||
        (ZeroFill && Offset < P.p_filesz) ||
        (!ZeroFill && (P.p_offset + Offset != S.sh_offset ||
                       !rangeInBounds(Offset, Size, P.p_filesz))))
      return llvm::createStringError(
          "elf: SPU section disagrees with its segment");

    if (!Placed.emplace(Start, &S).second)
      return llvm::createStringError("elf: overlapping SPU sections");
    if (!Execute)
      continue;
    auto Name = File.getSectionName(S, *Names);
    if (!Name)
      return Name.takeError();
    if (*Name == kSPUIdentifierSection) {
      if (S.sh_type != SHT_PROGBITS || Size != spu::kQuadwordBytes ||
          (S.sh_flags & SHF_WRITE))
        return llvm::createStringError("elf: invalid SPU identifier");
      continue;
    }
    if (S.sh_type != SHT_PROGBITS || (S.sh_flags & SHF_WRITE) ||
        !spu::validPC(Start) || !Aligned(Size, spu::kInstructionBytes) ||
        !(P.p_flags & PF_X) ||
        (*Name != ".text" && *Name != ".init" && *Name != ".fini"))
      return llvm::createStringError("elf: unsupported SPU code section");
    CodeLoads.insert(&P);
    EntryInCode |= Header.e_entry >= Start && Header.e_entry - Start < Size;
  }
  // A linker can put .fini immediately after .text, or .dtors after
  // .ctors, within one quadword. Only unoccupied tail bytes are padding.
  uint64_t End = 0;
  for (auto It = Placed.begin(); It != Placed.end(); ++It) {
    const auto &[Start, S] = *It;
    if (Start < End || (Start != End && !Aligned(Start, Alignment)))
      return llvm::createStringError(
          "elf: overlapping or unaligned SPU sections");
    End = Start + S->sh_size;
    if (S->sh_type == SHT_NOBITS)
      continue;
    const auto Next = std::next(It);
    if (Next != Placed.end() && Next->first == End)
      continue;
    // The containing file span ends on a quadword boundary.
    for (uint64_t I = End; I < llvm::alignTo(End, Alignment); ++I)
      if (File.base()[S->sh_offset + (I - Start)])
        return llvm::createStringError("elf: nonzero SPU section padding");
  }
  for (const auto &[Address, P] : Loads)
    if ((P->p_flags & PF_X) && !CodeLoads.count(P))
      return llvm::createStringError(
          "elf: SPU executable load has no code section");
  if (!EntryInCode)
    return llvm::createStringError(
        "elf: SPU entry has no file-backed instruction");
  return llvm::Error::success();
}

template <typename ELFT>
llvm::Error readProfile(const llvm::object::ELFObjectFile<ELFT> &Obj, Arch &A,
                        RISCVProfile &RV, PPC64LinkageTables *Linkage) {
  using namespace llvm::ELF;
  const auto &File = Obj.getELFFile();
  const auto &Header = File.getHeader();
  if (A == Arch::SPU) {
    if constexpr (!ELFT::Is64Bits && ELFT::Endianness == llvm::endianness::big)
      return checkSPUProfile(File);
    return llvm::createStringError("elf: SPU requires big-endian ELF32");
  }
  if ((isRISCV64(A) || isPowerPC64(A) || A == Arch::SPARC64) != ELFT::Is64Bits)
    return llvm::createStringError("elf: machine and ELF class disagree");
  if (Header.e_type != ET_EXEC && Header.e_type != ET_DYN &&
      Header.e_type != ET_REL)
    return llvm::createStringError("elf: unsupported integer ELF image type");
  if (Header.e_ident[EI_OSABI] == ppc_elf::CellOSABI) {
    if (A != Arch::PPC64 || Header.e_type != ET_EXEC ||
        Header.e_ident[EI_ABIVERSION] || Header.e_flags || !Header.e_entry)
      return llvm::createStringError("elf: unsupported CellOS PPU profile");
  } else if (Header.e_ident[EI_OSABI] != ELFOSABI_NONE &&
             Header.e_ident[EI_OSABI] != ELFOSABI_LINUX)
    return llvm::createStringError("elf: unsupported integer ELF platform ABI");

  if (A == Arch::M68K) {
    if constexpr (ELFT::Endianness != llvm::endianness::big)
      return llvm::createStringError("elf: the 68000 requires big-endian ELF");
    // GNU as -m68000 declares this variant explicitly. LLVM's MC encoder
    // leaves the variant unspecified. Neither authorizes CPU32 or ColdFire.
    constexpr uint32_t EF_M68K_M68000 = 0x01000000;
    if (Header.e_flags && Header.e_flags != EF_M68K_M68000)
      return llvm::createStringError("elf: unsupported M68K ISA flags");
  } else if (isRISCV(A)) {
    if constexpr (ELFT::Endianness != llvm::endianness::little)
      return llvm::createStringError("elf: unsupported big-endian RISC-V");
    const uint32_t ABI = Header.e_flags & EF_RISCV_FLOAT_ABI;
    if ((Header.e_flags & ~uint32_t(EF_RISCV_RVC | EF_RISCV_FLOAT_ABI)) ||
        (ABI != EF_RISCV_FLOAT_ABI_SOFT && ABI != EF_RISCV_FLOAT_ABI_DOUBLE))
      return llvm::createStringError("elf: unsupported RISC-V ABI flags");
    if (ABI == EF_RISCV_FLOAT_ABI_DOUBLE)
      A = ELFT::Is64Bits ? Arch::RISCV64D : Arch::RISCV32D;
  } else if (isXtensa(A)) {
    if constexpr (ELFT::Endianness != llvm::endianness::little)
      return llvm::createStringError("elf: unsupported big-endian Xtensa");
    // The machine's configuration, and whether the sections hold Xtensa
    // instructions and literals of their own.
    constexpr uint32_t Known =
        EF_XTENSA_MACH | EF_XTENSA_XT_INSN | EF_XTENSA_XT_LIT;
    if (Header.e_flags & ~Known)
      return llvm::createStringError("elf: unsupported Xtensa ABI flags");
    auto Sections = File.sections();
    if (!Sections)
      return Sections.takeError();
    std::optional<llvm::StringRef> Info;
    std::vector<uint8_t> FirstBytes;
    for (const auto &S : *Sections) {
      auto Name = File.getSectionName(S);
      if (Name && *Name == ".xtensa.info") {
        auto Bytes = File.getSectionContents(S);
        if (!Bytes)
          return Bytes.takeError();
        Info = llvm::toStringRef(*Bytes);
      } else if (!Name) {
        llvm::consumeError(Name.takeError());
      }
      if (S.sh_type != SHT_SYMTAB && S.sh_type != SHT_DYNSYM)
        continue;
      auto Symbols = File.symbols(&S);
      if (!Symbols)
        return Symbols.takeError();
      for (const auto &Sym : *Symbols) {
        if (Sym.getType() != STT_FUNC || Sym.st_shndx == SHN_UNDEF ||
            Sym.st_shndx >= Sections->size())
          continue;
        const auto &Owner = (*Sections)[Sym.st_shndx];
        if (!(Owner.sh_flags & SHF_EXECINSTR) || Owner.sh_type != SHT_PROGBITS)
          continue;
        const uint64_t Offset = Header.e_type == ET_REL
                                    ? Sym.st_value
                                    : Sym.st_value - Owner.sh_addr;
        auto Bytes = File.getSectionContents(Owner);
        if (!Bytes)
          return Bytes.takeError();
        if (Offset < Bytes->size())
          FirstBytes.push_back((*Bytes)[Offset]);
      }
    }
    auto Chosen = xtensaABI(Info, FirstBytes);
    if (!Chosen)
      return Chosen.takeError();
    A = *Chosen;
  } else if (isSPARC(A)) {
    if constexpr (ELFT::Endianness != llvm::endianness::big)
      return llvm::createStringError("elf: unsupported little-endian SPARC");
    // The memory model and the processor extensions the code needs; data of
    // the other byte order is no image this reads.
    constexpr uint32_t Known = EF_SPARCV9_MM | EF_SPARC_32PLUS |
                               EF_SPARC_SUN_US1 | EF_SPARC_HAL_R1 |
                               EF_SPARC_SUN_US3;
    if (Header.e_flags & ~Known)
      return llvm::createStringError("elf: unsupported SPARC ABI flags");
  } else {
    if (isPowerPC64(A) ? Header.e_flags > ppc_elf::ELFv2 : Header.e_flags != 0)
      return llvm::createStringError("elf: unsupported PowerPC ABI flags");
    auto Segments = File.program_headers();
    if (!Segments)
      return Segments.takeError();
    for (const auto &P : *Segments)
      if (P.p_type == PT_LOAD && (P.p_flags & PF_X) &&
          (P.p_flags & ppc_elf::VLE))
        return llvm::createStringError(
            "elf: PowerPC VLE segments are unsupported");
  }

  auto Sections = File.sections();
  if (!Sections)
    return Sections.takeError();
  if constexpr (!ELFT::Is64Bits && ELFT::Endianness == llvm::endianness::big)
    if (A == Arch::M68K) {
      if (auto Error = checkM68KSegments(File))
        return Error;
      return checkM68KObject(File, *Sections);
    }
  bool SeenAttributes = false;
  for (const auto &S : *Sections) {
    if (isRISCV(A) && S.sh_type == SHT_RISCV_ATTRIBUTES) {
      if (SeenAttributes)
        return llvm::createStringError(
            "elf: duplicate RISC-V attributes sections");
      SeenAttributes = true;
      auto Bytes = File.getSectionContents(S);
      if (!Bytes)
        return Bytes.takeError();
      if (Bytes->empty())
        return llvm::createStringError("elf: empty RISC-V attributes");
      llvm::RISCVAttributeParser Attrs;
      if (auto E = Attrs.parse(*Bytes, ELFT::Endianness))
        return E;
      if (auto Align = Attrs.getAttributeValue(llvm::RISCVAttrs::STACK_ALIGN);
          Align &&
          *Align != guaranteedEntryStackAlignment(A, BinaryFormat::ELF))
        return llvm::createStringError(
            "elf: unsupported RISC-V stack alignment for the integer ABI");
      if (auto ArchString = Attrs.getAttributeString(llvm::RISCVAttrs::ARCH)) {
        auto Parsed =
            llvm::RISCVISAInfo::parseNormalizedArchString(*ArchString);
        if (!Parsed)
          return Parsed.takeError();
        const auto &ISA = **Parsed;
        if (ISA.getXLen() != Obj.getBytesInAddress() * 8)
          return llvm::createStringError("elf: RISC-V architecture attribute "
                                         "conflicts with integer ELF class");
        const auto &Extensions = ISA.getExtensions();
        const bool SupportedRegisterFile = !Extensions.count("q") &&
                                           !Extensions.count("zfinx") &&
                                           !Extensions.count("zdinx");
        if (hasRISCVDoubleABI(A) &&
            (!Extensions.count("d") || !SupportedRegisterFile))
          return llvm::createStringError(
              "elf: double-float RISC-V ABI conflicts with ISA attributes");
        struct Extension {
          const char *Name;
          unsigned Major;
          unsigned MaxMinor;
          bool RISCVProfile::*Member;
        };
        static constexpr Extension Supported[] = {
#define NEVERD_RISCV_BASE(Name, Major, MaxMinor)                               \
  {Name, Major, MaxMinor, nullptr},
#define NEVERD_RISCV_EXTENSION(Member, Name, Major, MaxMinor, ...)             \
  {Name, Major, MaxMinor, &RISCVProfile::Member},
#include "neverd/lift/RISCV/RISCVExtensions.def"
        };
        for (const auto &Spec : Supported) {
          const auto It = Extensions.find(Spec.Name);
          if (It == Extensions.end()) {
            if (!Spec.Member)
              return llvm::createStringError(
                  "elf: missing RISC-V integer base");
            continue;
          }
          if (It->second.Major != Spec.Major ||
              It->second.Minor > Spec.MaxMinor)
            return llvm::createStringError("elf: unsupported RISC-V %s version",
                                           Spec.Name);
          if (Spec.Member)
            RV.*Spec.Member = true;
        }
        if (RV.Zcb && !RV.hasCompressed())
          return llvm::createStringError("elf: Zcb requires Zca or C");
        if (!SupportedRegisterFile)
          RV.SingleFloat = RV.DoubleFloat = RV.Zcf = RV.Zcd = false;
      }
    }
    if (isPowerPC(A) && (S.sh_flags & SHF_EXECINSTR) &&
        (S.sh_flags & ppc_elf::VLE))
      return llvm::createStringError(
          "elf: PowerPC VLE sections are unsupported");
    if ((S.sh_type == SHT_REL || S.sh_type == SHT_RELA) && S.sh_size &&
        Header.e_type == ET_REL) {
      if (S.sh_info >= Sections->size())
        return llvm::createStringError(
            "elf: invalid relocation target section");
      if ((*Sections)[S.sh_info].sh_flags & SHF_ALLOC)
        return llvm::createStringError(
            "elf: link %s allocated relocations before native analysis",
            getArchName(A));
    }
  }
  if (isPowerPC64(A))
    return readPPC64Profile(File, *Sections, A, Linkage);
  if (hasRISCVDoubleABI(A))
    RV.SingleFloat = RV.DoubleFloat = true;
  if (isRISCV(A) && (Header.e_flags & EF_RISCV_RVC) && !RV.Zca)
    RV.Compressed = true;
  return llvm::Error::success();
}

} // namespace

llvm::Error readIntegerProfile(const llvm::object::ObjectFile &Object, Arch &A,
                               RISCVProfile &Profile,
                               PPC64LinkageTables *Linkage) {
  using namespace llvm::object;
  return llvm::TypeSwitch<const ObjectFile *, llvm::Error>(&Object)
      .Case<ELF32LEObjectFile, ELF32BEObjectFile, ELF64LEObjectFile,
            ELF64BEObjectFile>([&](const auto *ELF) {
        return readProfile(*ELF, A, Profile, Linkage);
      })
      .Default([](const ObjectFile *) {
        return llvm::createStringError("elf: unsupported class");
      });
}
} // namespace neverd::elf_loader

//===- LinuxModuleImports.cpp - Kernel module references ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Match retained ELF relocation records to their destination sections by
/// table offset. Debug-only references and unreferenced declarations are
/// not part of a module's runtime dependencies.

#include "neverd/loader/LinuxModuleImports.h"

#include "ELFLoaderDetail.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/LinuxBoot.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/Object/ELF.h"
#include "llvm/Support/JSON.h"

#include <algorithm>
#include <capstone/capstone.h>
#include <iterator>
#include <map>
#include <tuple>

namespace neverd {
using namespace llvm::ELF;

LinuxModuleReference linuxModuleReference(Arch ISA, uint32_t Type,
                                          int64_t Addend, bool Code) {
  using Kind = LinuxModuleReference;
  if (ISA == Arch::X64 && Type == R_X86_64_PLT32 && Addend == -4)
    return Kind::Branch;
  if (Addend)
    return Kind::Other;
  // A relative offset in a data table can represent the symbol itself.
  // The same relocation in code can access the object's contents.
  if (ISA == Arch::X64 &&
      (Type == R_X86_64_64 || Type == R_X86_64_32 || Type == R_X86_64_32S ||
       (!Code && Type == R_X86_64_PC32)))
    return Kind::Address;
  if (ISA == Arch::AArch64) {
    if (Type == R_AARCH64_CALL26 || Type == R_AARCH64_JUMP26)
      return Kind::Branch;
    if (Type == R_AARCH64_ABS64 || Type == R_AARCH64_ABS32 ||
        (!Code && (Type == R_AARCH64_PREL32 || Type == R_AARCH64_PREL64)) ||
        Type == R_AARCH64_ADR_PREL_LO21 || Type == R_AARCH64_ADR_PREL_PG_HI21 ||
        Type == R_AARCH64_ADR_PREL_PG_HI21_NC ||
        Type == R_AARCH64_ADD_ABS_LO12_NC)
      return Kind::Address;
  }
  return Kind::Other;
}

LinuxModuleReference linuxModuleReference(Arch ISA, uint32_t Type,
                                          int64_t Addend, bool Code,
                                          LinuxModuleReferenceSite Site) {
  // objtool can emit the trampoline in place of an unexported key.
  // STATIC_CALL_SITE_TAIL is bit zero of the second s32 in each
  // struct static_call_site. The first s32 describes the instruction.
  if (ISA == Arch::X64 && Type == R_X86_64_PC32 && Addend == 1 && !Code &&
      Site.Section == ".static_call_sites" && Site.Size % 8 == 0 &&
      Site.Offset < Site.Size && Site.Offset % 8 == 4 &&
      Site.Symbol.consume_front("__SCT__") && !Site.Symbol.empty())
    return LinuxModuleReference::Address;
  return linuxModuleReference(ISA, Type, Addend, Code);
}

namespace {
struct Table {
  uint64_t Count, Size;
  bool Code;
  llvm::ArrayRef<uint8_t> I386Fields;
  llvm::StringRef Section;
  uint64_t Seen = 0;
};

llvm::Error invalid(const llvm::Twine &Detail) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "Linux module imports: " + Detail);
}

std::optional<int32_t> i386Word(llvm::ArrayRef<uint8_t> Bytes,
                                uint64_t Offset) {
  if (!rangeInBounds(Offset, 4, Bytes.size()))
    return std::nullopt;
  return readLE<int32_t>(Bytes.data() + Offset);
}
} // namespace

std::optional<int32_t> LinuxModuleRelocationSections::implicitAddend(
    uint64_t TableOffset, uint32_t Type, uint64_t Offset) const {
  if (Type != R_386_32 &&
      !elf_loader::detail::isBranchReference(Arch::X86, Type))
    return std::nullopt;
  return i386Word(I386Fields.lookup(TableOffset), Offset);
}

// Only entire instructions that materialize or compare a constant pointer
// qualify. For example 8b b8 <disp32> is a load from [eax + disp], even though
// b8 immediately before the field could also start a mov-immediate.
namespace {
bool addressInstruction(llvm::ArrayRef<uint8_t> Insn) {
  if (Insn.size() == 5)
    return (Insn.front() & 0xf8) == 0xb8 || Insn.front() == 0x68 ||
           Insn.front() == 0x3d; // CMP EAX, imm32
  if (Insn.size() == 6 && Insn[0] == 0x8d && (Insn[1] & 0xc7) == 5)
    return true;
  // A driver may store a callback into a struct (MOV, C7 /0) or compare
  // a field against it (CMP, 81 /7). Only the final imm32 is a value.
  // A relocation on either instruction's disp32 still needs storage.
  if (Insn.size() < 6 || Insn.size() > 11)
    return false;
  const auto Group = (Insn[1] >> 3) & 7;
  return (Insn[0] == 0xc7 && Group == 0) || (Insn[0] == 0x81 && Group == 7);
}
} // namespace

void LinuxI386ModuleReferences::indexFunctions() {
  Indexed = true;
  using File = llvm::object::ELFFile<llvm::object::ELF32LE>;
  auto Object = File::create(llvm::StringRef(
      reinterpret_cast<const char *>(Image.Raw.data()), Image.Raw.size()));
  if (!Object) {
    llvm::consumeError(Object.takeError());
    return;
  }
  auto Sections = Object->sections();
  if (!Sections) {
    llvm::consumeError(Sections.takeError());
    return;
  }
  size_t Remaining = limits::loader::kMaxLinuxKernelSymbols;
  for (const auto &S : *Sections) {
    if (S.sh_type != SHT_SYMTAB)
      continue;
    auto Symbols = Object->symbols(&S);
    if (!Symbols) {
      llvm::consumeError(Symbols.takeError());
      Functions.clear();
      return;
    }
    if (Symbols->size() > Remaining) {
      Functions.clear();
      return;
    }
    Remaining -= Symbols->size();
    for (const auto &Sym : *Symbols) {
      if (Sym.getType() != STT_FUNC || !Sym.st_size || !Sym.st_shndx ||
          Sym.st_shndx >= SHN_LORESERVE || Sym.st_shndx >= Sections->size())
        continue;
      const auto &Code = (*Sections)[Sym.st_shndx];
      if (Code.sh_type != SHT_PROGBITS || !(Code.sh_flags & SHF_EXECINSTR) ||
          !(Code.sh_flags & SHF_ALLOC) ||
          !rangeInBounds(Code.sh_offset, Code.sh_size, Image.Raw.size()) ||
          !rangeInBounds(Sym.st_value, Sym.st_size, Code.sh_size))
        continue;
      Functions[Image.Raw.data() + Code.sh_offset].push_back(
          {Sym.st_value, Sym.st_value + Sym.st_size});
    }
  }
  for (auto &Section : Functions) {
    auto &Ranges = Section.second;
    llvm::sort(Ranges, [](const Function &A, const Function &B) {
      return std::tie(A.Begin, A.End) < std::tie(B.Begin, B.End);
    });
    size_t N = 0;
    for (const auto R : Ranges) {
      if (!N || R.Begin >= Ranges[N - 1].End) {
        Ranges[N++] = R;
        continue;
      }
      auto &Previous = Ranges[N - 1];
      if (Previous.Begin != R.Begin || Previous.End != R.End) {
        Previous.Ambiguous = true;
        Previous.End = std::max(Previous.End, R.End);
      }
    }
    Ranges.resize(N);
  }
}

bool LinuxI386ModuleReferences::isAddress(llvm::ArrayRef<uint8_t> Bytes,
                                          uint64_t Offset) {
  if (!rangeInBounds(Offset, 4, Bytes.size()))
    return false;
  // In the longest supported form an opcode, ModRM, SIB and disp32
  // precede the value. Use this as a cheap filter only. The decoder
  // below must independently reach the same field from a known boundary.
  const size_t Limit = std::min<uint64_t>(Offset, 7);
  size_t Prefix = 1;
  while (Prefix <= Limit &&
         !addressInstruction(Bytes.slice(Offset - Prefix, Prefix + 4)))
    ++Prefix;
  if (Prefix > Limit)
    return false;
  if (!Indexed)
    indexFunctions();
  auto I = Functions.find(Bytes.data());
  if (I == Functions.end())
    return false;
  auto &Ranges = I->second;
  auto It =
      llvm::upper_bound(Ranges, Offset, [](uint64_t At, const Function &F) {
        return At < F.Begin;
      });
  if (It == Ranges.begin())
    return false;
  auto &Range = *std::prev(It);
  if (Range.Ambiguous || Range.End > Bytes.size() || Offset + 4 > Range.End)
    return false;
  if (!Range.Decoded) {
    Range.Decoded = true;
    csh Handle = 0;
    if (cs_open(CS_ARCH_X86, CS_MODE_32, &Handle) != CS_ERR_OK)
      return false;
    const auto Close = llvm::scope_exit([&] { cs_close(&Handle); });
    auto *Instruction = cs_malloc(Handle);
    if (!Instruction)
      return false;
    const auto Free = llvm::scope_exit([&] { cs_free(Instruction, 1); });
    size_t Size = Range.End - Range.Begin;
    uint64_t VA = Range.Begin;
    auto *Cursor = Bytes.data() + Range.Begin;
    while (Size) {
      const auto *Start = Cursor;
      if (!cs_disasm_iter(Handle, &Cursor, &Size, &VA, Instruction) ||
          Cursor <= Start)
        break;
      if (addressInstruction({Start, size_t(Cursor - Start)}))
        AddressFields.insert(Cursor - 4);
    }
  }
  return AddressFields.contains(Bytes.data() + Offset);
}

// i386 REL stores the addend at the original relocation site. Reading
// the mapped segment here would instead see the loader's linked value.
llvm::Expected<LinuxModuleReference>
LinuxI386ModuleReferences::classify(uint32_t Type, bool Code, uint64_t Offset,
                                    llvm::ArrayRef<uint8_t> Bytes) {
  using Kind = LinuxModuleReference;
  const bool Relative = elf_loader::detail::isBranchReference(Arch::X86, Type);
  if (Type != R_386_32 && !Relative)
    return Kind::Other;
  auto Addend = i386Word(Bytes, Offset);
  if (!Addend)
    return invalid("truncated i386 relocation field");
  if (!Code) {
    if (!*Addend && (Type == R_386_32 || Type == R_386_PC32))
      return Kind::Address;
    return Kind::Other;
  }
  if (Type == R_386_32 && !*Addend && isAddress(Bytes, Offset))
    return Kind::Address;
  // A rel32 branch needs the matching instruction bytes and next-PC adjustment.
  if (!Relative || *Addend != -4 || !Offset)
    return Kind::Other;
  const uint8_t Op = Bytes[Offset - 1];
  if (Op == 0xe8 || Op == 0xe9 ||
      (Offset >= 2 && Bytes[Offset - 2] == 0x0f && (Op & 0xf0) == 0x80))
    return Kind::Branch;
  return Kind::Other;
}

namespace {
template <typename ELFT>
llvm::Expected<std::vector<LinuxModuleImport>>
collect(const BinaryImage &Image) {
  const llvm::StringRef Raw(reinterpret_cast<const char *>(Image.Raw.data()),
                            Image.Raw.size());
  auto Object = llvm::object::ELFFile<ELFT>::create(Raw);
  if (!Object)
    return Object.takeError();
  auto Headers = Object->sections();
  if (!Headers)
    return Headers.takeError();
  llvm::DenseMap<uint64_t, Table> Tables;
  for (const auto &S : *Headers) {
    if (!S.sh_size)
      continue;
    if (S.sh_type == SHT_RELR || S.sh_type == SHT_ANDROID_REL ||
        S.sh_type == SHT_ANDROID_RELA || S.sh_type == SHT_ANDROID_RELR ||
        S.sh_type == SHT_AARCH64_AUTH_RELR)
      return invalid("unsupported packed relocations");
    if (S.sh_type != SHT_RELA && S.sh_type != SHT_REL)
      continue;
    if (!S.sh_info || S.sh_info >= Headers->size())
      return invalid("invalid relocation target");
    const auto &Target = (*Headers)[S.sh_info];
    if (!(Target.sh_flags & SHF_ALLOC))
      continue;
    const auto Width = S.sh_type == SHT_RELA ? sizeof(typename ELFT::Rela)
                                             : sizeof(typename ELFT::Rel);
    if (S.sh_entsize != Width || S.sh_size % Width ||
        S.sh_link >= Headers->size() ||
        (*Headers)[S.sh_link].sh_type != SHT_SYMTAB)
      return invalid("malformed allocated relocation table");
    Table T{S.sh_size / Width,
            Target.sh_size,
            bool(Target.sh_flags & SHF_EXECINSTR),
            {},
            {}};
    if (Image.Arch == Arch::X64 && !T.Code && Target.sh_type == SHT_PROGBITS &&
        Target.sh_name) {
      auto Name = Object->getSectionName(Target);
      if (!Name)
        return Name.takeError();
      T.Section = *Name;
    }
    if (Image.Arch == Arch::X86 && S.sh_type == SHT_REL &&
        Target.sh_type == SHT_PROGBITS) {
      auto Contents = Object->getSectionContents(Target);
      if (!Contents)
        return Contents.takeError();
      T.I386Fields = *Contents;
    }
    if (!Tables.try_emplace(S.sh_offset, T).second)
      return invalid("ambiguous relocation table offset");
  }
  LinuxI386ModuleReferences I386(Image);
  std::map<llvm::StringRef, LinuxModuleImport> Imports;
  uint64_t NameBytes = 0;
  for (const auto &R : Image.Relocations) {
    if (!R.ELF || R.ELF->Source != ELFRelocationSource::SectionTable)
      continue;
    auto It = Tables.find(R.ELF->TableFileOffset);
    if (It == Tables.end())
      continue;
    auto &T = It->second;
    if (R.ELF->Ordinal != T.Seen++)
      return invalid("inconsistent relocation order");
    if (!R.Type)
      continue;
    if (R.ELF->RawOffset >= T.Size)
      return invalid("relocation outside the target section");
    if (!R.SymbolIndex)
      continue;
    if (!R.ELF->Symbol)
      return invalid("missing relocation symbol");
    const auto &Sym = *R.ELF->Symbol;
    if (Sym.SectionIndex != SHN_UNDEF)
      continue;
    if (!Sym.Name || Sym.Name->empty() || !llvm::json::isUTF8(*Sym.Name) ||
        (Sym.Binding != STB_GLOBAL && Sym.Binding != STB_WEAK))
      return invalid("invalid external symbol");
    const llvm::StringRef Name = *Sym.Name;
    auto [Pos, Added] = Imports.try_emplace(
        Name, LinuxModuleImport{Name, Sym.Binding, Sym.Type});
    auto &Row = Pos->second;
    if (Added) {
      NameBytes += Name.size();
      if (Imports.size() > limits::loader::kMaxLinuxModuleInfoRecords ||
          NameBytes > limits::loader::kMaxLinuxModuleInfoBytes)
        return invalid("module metadata query limit exceeded");
    } else if (Row.Binding != Sym.Binding || Row.Type != Sym.Type) {
      return invalid("conflicting ELF declarations for " + Name);
    }
    auto Form = LinuxModuleReference::Other;
    if (R.HasExplicitAddend) {
      Form = linuxModuleReference(Image.Arch, R.Type, R.Addend, T.Code,
                                  {T.Section, Name, R.ELF->RawOffset, T.Size});
    } else if (!T.I386Fields.empty()) {
      auto Kind = I386.classify(R.Type, T.Code, R.ELF->RawOffset, T.I386Fields);
      if (!Kind)
        return Kind.takeError();
      Form = *Kind;
    }
    switch (Form) {
    case LinuxModuleReference::Branch:
      ++Row.Branches;
      break;
    case LinuxModuleReference::Address:
      ++Row.Addresses;
      break;
    case LinuxModuleReference::Other:
      ++Row.Other;
      break;
    }
  }
  for (const auto &[Offset, T] : Tables)
    if (T.Seen != T.Count)
      return invalid("incomplete allocated relocation table");
  std::vector<LinuxModuleImport> Rows;
  Rows.reserve(Imports.size());
  for (const auto &[Name, Row] : Imports)
    Rows.push_back(Row);
  return Rows;
}
template <typename ELFT>
llvm::Expected<LinuxModuleRelocationSections>
relocationSections(const BinaryImage &Image) {
  auto Object = llvm::object::ELFFile<ELFT>::create(llvm::StringRef(
      reinterpret_cast<const char *>(Image.Raw.data()), Image.Raw.size()));
  if (!Object)
    return Object.takeError();
  auto Sections = Object->sections();
  if (!Sections)
    return Sections.takeError();
  LinuxModuleRelocationSections Result;
  Result.Names.reserve(Sections->size());
  Result.ImageIndices.reserve(Sections->size());
  uint32_t Index = 0;
  for (const auto &S : *Sections) {
    Result.ImageIndices.push_back(S.sh_type == SHT_NULL ? UINT32_MAX : Index++);
    auto Name = Object->getSectionName(S);
    if (!Name)
      return Name.takeError();
    Result.Names.push_back(*Name);
    if (!S.sh_size || (S.sh_type != SHT_REL && S.sh_type != SHT_RELA))
      continue;
    // A .rel[a] prefix is conventional. Only sh_info designates the
    // destination, including for local data and debug relocations.
    if (!S.sh_info || S.sh_info >= Sections->size())
      return invalid("invalid relocation target");
    if (!Result.Targets.try_emplace(S.sh_offset, S.sh_info).second)
      return invalid("ambiguous relocation table offset");
    const auto &Target = (*Sections)[S.sh_info];
    if (Image.Arch == Arch::X86 && S.sh_type == SHT_REL &&
        (Target.sh_flags & SHF_ALLOC) && Target.sh_type == SHT_PROGBITS) {
      auto Bytes = Object->getSectionContents(Target);
      if (!Bytes)
        return Bytes.takeError();
      Result.I386Fields.try_emplace(S.sh_offset, *Bytes);
    }
  }
  return Result;
}

llvm::Error checkModule(const BinaryImage &Image) {
  if (!linuxModuleInfo(Image))
    return invalid("no valid Linux module metadata in the loaded image");
  if (Image.Raw.size() < EI_NIDENT || Image.Raw[EI_DATA] != ELFDATA2LSB ||
      Image.Raw[EI_CLASS] !=
          (Image.Arch == Arch::X86 ? ELFCLASS32 : ELFCLASS64))
    return invalid("unsupported module ELF class or byte order");
  if (Image.Arch != Arch::X64 && Image.Arch != Arch::AArch64 &&
      Image.Arch != Arch::X86)
    return invalid("unsupported module architecture");
  return llvm::Error::success();
}
} // namespace

llvm::Expected<LinuxModuleRelocationSections>
linuxModuleRelocationSections(const BinaryImage &Image) {
  if (auto E = checkModule(Image))
    return std::move(E);
  if (Image.Arch == Arch::X86)
    return relocationSections<llvm::object::ELF32LE>(Image);
  return relocationSections<llvm::object::ELF64LE>(Image);
}

llvm::Expected<std::vector<LinuxModuleImport>>
linuxModuleImports(const BinaryImage &Image) {
  if (auto E = checkModule(Image))
    return std::move(E);
  if (Image.Arch == Arch::X86)
    return collect<llvm::object::ELF32LE>(Image);
  return collect<llvm::object::ELF64LE>(Image);
}
} // namespace neverd

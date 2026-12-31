//===- ELFLoader.cpp - ELF binary format loader -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Implements ELF loading via LLVM's Object/ELF API (ELFFile and
/// ELFObjectFile).  Supports ELF32/ELF64 relocatable and executable
/// objects on little-endian hosts.
///
/// This file drives the load in order; the individual phases -- address-space
/// layout, section and symbol tables, and relocations -- live beside it in
/// ELFLoaderSegments.cpp, ELFLoaderSections.cpp, and
/// ELFLoaderRelocations.cpp.
///
//===----------------------------------------------------------------------===//

#include "neverd/loader/ELF/ELFLoader.h"

#include "ELFARMProfile.h"
#include "ELFIntegerProfile.h"
#include "ELFLoaderDetail.h"
#include "ELFMIPSInstructionRelocations.h"
#include "ELFMIPSProfile.h"

#include "neverd/Limits.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/DWARF/ItaniumEH.h"
#include "neverd/loader/DataSymbolBinding.h"
#include "neverd/loader/ELF/ARMEHABI.h"
#include "neverd/loader/ELF/ELFLoaderUtils.h"
#include "neverd/loader/ELF/ELFObjectSections.h"
#include "neverd/loader/ELF/EhFrameHdr.h"
#include "neverd/loader/ELF/SBFELFLoader.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/loader/Go/GoRuntimeEH.h"
#include "neverd/loader/LanguageRuntime.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/ObjC/ObjCEH.h"
#include "neverd/loader/Rust/RustEH.h"
#include "neverd/loader/X86LinuxPatchSites.h"
#include "neverd/support/FilePath.h"
#include "neverd/support/Limits.h"
#include "neverd/support/Parallel.h"
#include "neverd/support/SHA256.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELF.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Triple.h"

#include <future>
#include <optional>
#include <set>
#include <vector>

#define DEBUG_TYPE "neverd-elf-loader"

namespace neverd {

namespace {

Arch tripleToArch(llvm::Triple::ArchType TA) {
  switch (TA) {
  case llvm::Triple::x86_64:
    return Arch::X64;
  case llvm::Triple::aarch64:
    return Arch::AArch64;
  case llvm::Triple::x86:
    return Arch::X86;
  case llvm::Triple::arm:
  case llvm::Triple::thumb:
    return Arch::ARM;
#define NEVERD_ELF_INTEGER_TARGET(Name, LLVMArch, Spelling)                    \
  case llvm::Triple::LLVMArch:                                                 \
    return Arch::Name;
#define NEVERD_ELF_INTEGER_ABI_TARGET(Name, LLVMArch, Spelling, Suffix)
#define NEVERD_ELF_INTEGER_BUILTIN_TARGET(Name, Spelling)
#include "neverd/ELFIntegerTargets.def"
  case llvm::Triple::mips:
    return Arch::MIPS32;
  case llvm::Triple::mipsel:
    return Arch::MIPS32EL;
  case llvm::Triple::mips64:
    return Arch::MIPS64;
  case llvm::Triple::mips64el:
    return Arch::MIPS64EL;
  default:
    return Arch::Unknown;
  }
}

Arch objectArch(const llvm::object::ObjectFile &Object) {
  // LLVM has no SPU triple. Unknown triples from other machines must
  // continue to be rejected by both inspection and loading.
  if (const auto *ELF =
          llvm::dyn_cast<llvm::object::ELFObjectFileBase>(&Object);
      ELF && ELF->getEMachine() == llvm::ELF::EM_SPU)
    return Arch::SPU;
  return tripleToArch(Object.getArch());
}

template <typename ELFT>
llvm::Error loadELF(llvm::object::ELFObjectFile<ELFT> &Obj, BinaryImage &Img,
                    const LoadProgress &Progress) {
  using namespace llvm::ELF;
  using Elf_Ehdr = typename ELFT::Ehdr;
  using Elf_Shdr = typename ELFT::Shdr;

  const auto &ELF = Obj.getELFFile();
  const uint8_t *Data = reinterpret_cast<const uint8_t *>(Obj.getData().data());
  size_t Size = Obj.getData().size();

  const Elf_Ehdr &EH = ELF.getHeader();
  bool IsRelocatable = (EH.e_type == ET_REL);
  Img.IsRelocatable = IsRelocatable;
  Img.LoadsAtLinkAddress = EH.e_type == ET_EXEC;

  Img.Arch = objectArch(Obj);
  if (Img.Arch == Arch::Unknown)
    return llvm::make_error<llvm::StringError>("elf: unsupported architecture",
                                               llvm::inconvertibleErrorCode());

  elf_loader::PPC64LinkageTables Linkage;
  if (isMIPS(Img.Arch)) {
    auto Profile = elf_loader::readMIPSProfile(Obj);
    if (!Profile)
      return Profile.takeError();
    Img.Arch =
        Profile->architecture(ELFT::Endianness == llvm::endianness::little);
    Img.MIPS = *Profile;
    if (Profile->HasMicroMIPS || Profile->HasMIPS16)
      Img.Mode = InstructionMode::MixedMIPS;
  } else if (isAVR(Img.Arch)) {
    auto Profile = elf_loader::readAVRProfile(Obj);
    if (!Profile)
      return Profile.takeError();
    Img.AVR = *Profile;
  } else if (isELFIntegerTarget(Img.Arch)) {
    if (auto E =
            elf_loader::readIntegerProfile(Obj, Img.Arch, Img.RISCV, &Linkage))
      return E;
  } else if constexpr (ELFT::Endianness == llvm::endianness::big) {
    return llvm::make_error<llvm::StringError>(
        "elf: unsupported big-endian architecture",
        llvm::inconvertibleErrorCode());
  }

  Img.Bits = ELFT::Is64Bits ? Bitness::Bits64 : Bitness::Bits32;
  Img.Entry = EH.e_entry;
  if (isMIPS(Img.Arch))
    Img.Entry = normalizeCodeAddress(Img.Entry, Img.Arch, Img.Mode);
  if (Img.Arch == Arch::ARM) {
    Img.Entry = clearThumbBit(Img.Entry);
    Img.ARMModeRequiresLocalEvidence = true;
  }

  auto SectionsOr = ELF.sections();
  if (!SectionsOr)
    return SectionsOr.takeError();

  auto ShStrTabOr = ELF.getSectionStringTable(*SectionsOr);
  if (!ShStrTabOr)
    return ShStrTabOr.takeError();
  llvm::StringRef ShStrTab = *ShStrTabOr;

  std::vector<va_t> SecBase(SectionsOr->size(), 0);
  if (IsRelocatable) {
    Progress.check();
    auto Placed =
        elfObjectSectionAddresses<ELFT>(*SectionsOr, EH.e_machine, ShStrTab);
    if (!Placed)
      return Placed.takeError();
    SecBase = std::move(*Placed);
  }

  // The undefined and common symbols of a relocatable object take addresses
  // past every section, beside the GOT entries its GOT references reach.
  elf_loader::detail::ObjectExterns Externs;
  if (IsRelocatable) {
    va_t ImageEnd = 0;
    for (uint32_t I = 0; I < SectionsOr->size(); ++I) {
      Progress.check();
      const Elf_Shdr &SH = (*SectionsOr)[I];
      if ((SH.sh_flags & SHF_ALLOC) && SH.sh_size != 0)
        ImageEnd = std::max<va_t>(ImageEnd,
                                  SecBase[I] + static_cast<va_t>(SH.sh_size));
    }
    auto PlanOr = elf_loader::detail::planObjectExterns<ELFT>(
        ELF, *SectionsOr, Data, Size, Img.Arch, ImageEnd);
    if (!PlanOr)
      return PlanOr.takeError();
    Externs = std::move(*PlanOr);
  }

  Progress.check();
  if (llvm::Error E = elf_loader::detail::buildSegments<ELFT>(
          ELF, *SectionsOr, ShStrTab, Data, Size, SecBase, IsRelocatable, Img))
    return E;

  Progress.check();
  if (llvm::Error E = elf_loader::detail::buildSections<ELFT>(
          *SectionsOr, ShStrTab, Data, Size, SecBase, IsRelocatable, Img))
    return E;
  // A processor with no ARM state runs every instruction as Thumb, mapping
  // symbol or not.  Applied after the symbols' own modes were checked, so a
  // symbol contradicting the processor refuses only the code it marks.
  if (Img.Arch == Arch::ARM)
    if (const auto Required = elf_loader::readARMRequiredMode(Obj)) {
      // The build attributes require one state only of an M-profile part.
      Img.ARMRequiredMode = *Required;
      Img.ARMMicrocontrollerProfile = true;
      Img.Mode = *Required;
    }
  if (IsRelocatable)
    elf_loader::detail::addObjectExterns<ELFT>(ELF, *SectionsOr, SecBase,
                                               Externs, Img);

  // An image whose section header table was stripped still has the tables
  // its dynamic linker and unwinder read through the program headers; the
  // parsers below read those.  The image publishes none of them as a
  // section, since a segment holding sections takes its code from them.
  elf_loader::detail::DynamicSections<ELFT> Reconstructed;
  llvm::ArrayRef<Elf_Shdr> Tables = *SectionsOr;
  llvm::StringRef TableNames = ShStrTab;
  const bool PPC32 = Img.Arch == Arch::PPC32 || Img.Arch == Arch::PPC32LE;
  elf_loader::PPC32PLTTable PPC32PLT;
  if (PPC32 && !IsRelocatable) {
    auto Table = elf_loader::readPPC32PLTTable(Img);
    if (!Table)
      return Table.takeError();
    PPC32PLT = *Table;
  }
  elf_loader::SPARCPLTTable SPARCPLT;
  if (isSPARC(Img.Arch) && !IsRelocatable) {
    auto Table = elf_loader::readSPARCPLTTable(Img);
    if (!Table)
      return Table.takeError();
    SPARCPLT = *Table;
  }
  const bool RISCVRuntime =
      isRISCV(Img.Arch) &&
      llvm::any_of(Img.ELFMetadata->ProgramHeaders,
                   [](const auto &P) { return P.Type == PT_DYNAMIC; });
  const bool RuntimeTables = RISCVRuntime || isMIPS(Img.Arch) ||
                             PPC32PLT.Count || SPARCPLT.Count ||
                             Linkage.JumpRelocationSize;
  if (!IsRelocatable && (SectionsOr->empty() || RuntimeTables)) {
    const size_t DiagnosticsBefore = Img.LoadDiagnostics.size();
    Reconstructed =
        elf_loader::detail::reconstructDynamicSections<ELFT>(ELF, Img);
    if (RuntimeTables) {
      for (size_t I = DiagnosticsBefore; I < Img.LoadDiagnostics.size(); ++I)
        if (Img.LoadDiagnostics[I].Code == "elf.dynamic_table_invalid")
          return llvm::createStringError(
              llvm::inconvertibleErrorCode(),
              "elf: invalid %s runtime table: %s",
              RISCVRuntime       ? "RISC-V"
              : isMIPS(Img.Arch) ? "MIPS"
              : PPC32            ? "PPC32"
              : SPARCPLT.Count   ? "SPARC"
                                 : "PPC64",
              Img.LoadDiagnostics[I].Message.c_str());
      if (!SectionsOr->empty()) {
        // PT_DYNAMIC is authoritative even when the file retains an
        // incomplete section table. Keep static sections and their indexes,
        // replacing runtime table descriptions with the checked program view.
        std::vector<Elf_Shdr> Merged(SectionsOr->begin(), SectionsOr->end());
        for (auto &Header : Merged)
          if (Header.sh_type == SHT_DYNSYM || Header.sh_type == SHT_DYNAMIC ||
              ((Header.sh_flags & SHF_ALLOC) &&
               (Header.sh_type == SHT_REL || Header.sh_type == SHT_RELA ||
                Header.sh_type == SHT_RELR ||
                Header.sh_type == SHT_ANDROID_REL ||
                Header.sh_type == SHT_ANDROID_RELA)))
            Header = {};
        const auto Base = Merged.size();
        for (auto Header : Reconstructed.Headers) {
          Header.sh_name = Header.sh_name + ShStrTab.size();
          if (Header.sh_link)
            Header.sh_link = Header.sh_link + Base;
          Merged.push_back(Header);
        }
        Reconstructed.Headers = std::move(Merged);
        Reconstructed.Names = ShStrTab.str() + Reconstructed.Names;
      }
    }
    Tables = Reconstructed.Headers;
    TableNames = Reconstructed.Names;
  }

  Progress.check();
  elf_loader::detail::collectRelocations<ELFT>(ELF, Tables, TableNames, Data,
                                               Size, IsRelocatable,
                                               SectionsOr->size(), Img);

  Progress.check();
  // --- Apply relocations for relocatable objects (.o files) ---
  // PC-relative references in .text to .rodata need fixup so the lifter
  // sees correct displacements for constant pool loads.
  llvm::SmallVector<va_t> RelrSlots;
  if (IsRelocatable) {
    if (llvm::Error E = elf_loader::detail::applyRelocations<ELFT>(
            ELF, *SectionsOr, Data, Size, SecBase, IsRelocatable, Externs, Img))
      return E;
  } else
    elf_loader::detail::applyDynamicRelativeRelocations<ELFT>(
        ELF, Tables, Data, Size, Img, RISCVRuntime ? &RelrSlots : nullptr);

  Progress.check();
  if (llvm::Error E = elf_loader::detail::collectSymbols<ELFT>(
          ELF, Tables, *SectionsOr, Size, SecBase, IsRelocatable,
          Externs.CommonSlots, Img))
    return E;

  Progress.check();
  if (isPowerPC64ELFv1(Img.Arch))
    if (auto E = elf_loader::readPPC64Descriptors(Img, Linkage))
      return E;

  // --- .dynamic ---
  for (const Elf_Shdr &SH : Tables) {
    Progress.check();
    if (SH.sh_type == SHT_DYNAMIC) {
      elf_loader::parseDynamic(ELF, Tables, SH, Data, Size, Img);
      break;
    }
  }

  Progress.check();
  // --- .rela.plt / .rel.plt imports ---
  if (!IsRelocatable && isRISCV(Img.Arch)) {
    if (RISCVRuntime)
      if (auto E = elf_loader::readRISCVLinkage(Img, RelrSlots))
        return E;
  } else {
    elf_loader::parsePLTImports(ELF, Tables, TableNames, Data, Size, Img);
    // The functions bound into GOT slots outside the PLT's are imports too.
    if (!IsRelocatable)
      elf_loader::recordBoundFunctionImports(Img);
  }
  // The slots bound to the image's own objects, which a call through an
  // exported function pointer loads the pointer's address from.
  if (!IsRelocatable)
    recordBoundObjectCells(Img);
  if (PPC32PLT.Count)
    if (auto E = elf_loader::readPPC32Linkage(Img, PPC32PLT))
      return E;
  if (SPARCPLT.Count)
    if (auto E = elf_loader::readSPARCLinkage(Img, SPARCPLT))
      return E;
  if (isPowerPC64(Img.Arch))
    if (auto E = elf_loader::readPPC64Linkage(Img, Linkage))
      return E;
  if (isMIPS(Img.Arch)) {
    if (auto Error =
            elf_loader::detail::collectMIPSDynamicGOT(ELF, Tables, Img))
      return Error;
    if (auto Error = elf_loader::detail::collectMIPSProcedures(ELF, *SectionsOr,
                                                               ShStrTab, Img))
      return Error;
  }
  elf_loader::collectMIPSInstructionRelocations(Img);

  Progress.check();
  // --- Loader-invoked lifecycle arrays and legacy constructor sections ---
  elf_loader::parseRuntimeSections(Img);

  // Every PLT family is dynamic-linker machinery even when a malformed or
  // stripped indirect-symbol table prevents exact stub-to-import recovery.
  for (const Section &Sec : Img.Sections) {
    Progress.check();
    llvm::StringRef Name = Sec.Name;
    if (Name == section_names::elf::Plt || Name == section_names::elf::Iplt ||
        Name.starts_with(section_names::elf::PltPrefix))
      Img.recordImportStubRange(Sec.VA, Sec.Size);
  }
  // A range says a veneer is one; it does not say which import it forwards to.
  // On ARM that question has an answer in the veneer's own instructions, and
  // it has to be asked: a personality routine is named by veneer address in
  // every `.ARM.extab` entry that has one.
  elf_loader::recordARMPLTVeneers(Img);

  Progress.check();
  // --- .got / .got.plt ---
  elf_loader::parseGOTEntries(ELF, *SectionsOr, Data, Size, Img);
  // Every symbol has stated its mode by now; the pointers the image stores
  // state the modes of the routines no symbol names.
  recordARMStoredCodePointerModes(Img);

  Progress.check();
  // --- PT_NOTE (build-id, ABI tag) ---
  elf_loader::parseNotes(ELF, Data, Size, Img);

  if (isLinuxKernelTypeImage(Img)) {
    // An x86 kernel can declare a physical entry, including one in .init.text
    // inside a writable PT_LOAD. Resolve it only through a unique file-backed
    // mapping and an executable section. Keep ordinary virtual entries intact.
    if ((Img.Arch == Arch::X64 || Img.Arch == Arch::X86) && Img.Entry &&
        !Img.containsVA(Img.Entry)) {
      auto Headers = ELF.program_headers();
      if (!Headers)
        return Headers.takeError();
      std::optional<va_t> Entry;
      for (const auto &H : *Headers) {
        if (H.p_type != llvm::ELF::PT_LOAD || Img.Entry < H.p_paddr ||
            Img.Entry - H.p_paddr >= H.p_filesz)
          continue;
        const va_t Address = H.p_vaddr + (Img.Entry - H.p_paddr);
        const auto *Section = Img.getSectionFor(Address);
        if (Entry || !Section || !Section->isExecutable() ||
            Address - Section->VA >= Section->FileSz) {
          Entry.reset();
          break;
        }
        Entry = Address;
      }
      if (Entry)
        Img.Entry = *Entry;
    }
    if (!Img.ReadsStaticSymbols || llvm::none_of(Tables, [](const auto &SH) {
          return SH.sh_type == llvm::ELF::SHT_SYMTAB;
        })) {
      elf_loader::detail::readLinuxKernelExports(Img);
      if (Img.Arch == Arch::X64 || Img.Arch == Arch::X86)
        elf_loader::detail::readX86KernelSymbols(Img, Progress);
    }
  }

  Progress.check();
  // --- .eh_frame_hdr ---
  for (const Elf_Shdr &SH : Tables) {
    Progress.check();
    if (elf_loader::detail::getSectionName<ELFT>(TableNames, SH) !=
        section_names::elf::EhFrameHdr)
      continue;
    elf_loader::addFunctionsFromEhFrameHdr(Data, Size, SH, Img);
    break;
  }

  if (!IsRelocatable && EH.e_entry != 0)
    Img.recordRuntimeFunction(Img.Entry);

  return llvm::Error::success();
}

/// How the load dialog names an e_machine value.
std::string elfMachineName(uint16_t Machine) {
  switch (Machine) {
#define NEVERD_ELF_MACHINE(Value, Name)                                        \
  case Value:                                                                  \
    return Name;
#include "neverd/loader/ELF/ELFNames.def"
  }
  if (const llvm::StringRef Name =
          llvm::ELF::convertEMachineToArchName(Machine);
      !Name.empty() && Name != "None")
    return Name.str();
  return llvm::formatv("machine {0}", Machine).str();
}

/// How the load dialog names an e_type value.
std::string elfTypeName(uint16_t Type) {
  switch (Type) {
#define NEVERD_ELF_TYPE(Value, Name)                                           \
  case Value:                                                                  \
    return Name;
#include "neverd/loader/ELF/ELFNames.def"
  }
  return llvm::formatv("type {0}", Type).str();
}

} // anonymous namespace

llvm::Expected<BinaryImage> ELFLoader::load(const std::filesystem::path &Path) {
  auto BufOrErr = readFileBuffer(Path, BinaryFormat::ELF, Progress);
  if (!BufOrErr)
    return BufOrErr.takeError();
  return loadBuffer((*BufOrErr)->getMemBufferRef());
}

llvm::Expected<BinaryImage>
ELFLoader::loadBuffer(llvm::MemoryBufferRef Buffer) {
  return readBuffer(Buffer, /*ForAnalysis=*/true);
}

llvm::Error ELFLoader::validateBuffer(llvm::MemoryBufferRef Buffer) {
  return readBuffer(Buffer, /*ForAnalysis=*/false).takeError();
}

llvm::Expected<BinaryImage> ELFLoader::readBuffer(llvm::MemoryBufferRef Buffer,
                                                  bool ForAnalysis) {
  BinaryImage Img;
  const auto Bytes = llvm::arrayRefFromStringRef(Buffer.getBuffer());
  std::future<decltype(sha256(Bytes))> PendingDigest;
  // The image read, with the digest of its bytes when a worker computed it.
  const auto Read = [&]() -> BinaryImage {
    if (PendingDigest.valid()) {
      Img.InputFileSHA256 = PendingDigest.get();
      Progress.report("hash", Bytes.size(), Bytes.size());
    }
    return std::move(Img);
  };
  if (ForAnalysis && DigestsInput && !Progress.Stop &&
      Bytes.size() > limits::support::kLoadByteCheckpointBytes &&
      workerThreadCount() > 1) {
    Img.Format = BinaryFormat::ELF;
    Progress.report("hash", 0, Bytes.size());
    // The parser and digest read the same immutable buffer. Keep progress on
    // the caller and join before the borrowed bytes can expire, including on
    // any parser error. Cancellable loads keep hash checkpoints.
    PendingDigest = std::async([Bytes] { return sha256(Bytes); });
    copyImageBytes(Bytes, Img.Raw, Progress);
  } else if (ForAnalysis || Progress) {
    initializeImage(Buffer, Img, BinaryFormat::ELF, true, Progress);
  } else {
    // validateBuffer discards the image. Its format checks use the raw bytes.
    Img.Format = BinaryFormat::ELF;
    copyImageBytes(llvm::arrayRefFromStringRef(Buffer.getBuffer()), Img.Raw);
  }
  Img.ReadsStaticSymbols = ReadsStaticSymbols;

  if (Img.Raw.size() < llvm::ELF::EI_NIDENT)
    return llvm::make_error<llvm::StringError>("elf: file too small",
                                               llvm::inconvertibleErrorCode());

  const uint8_t *Data = Img.Raw.data();
  if (!std::equal(Data, Data + 4,
                  reinterpret_cast<const uint8_t *>(llvm::ELF::ElfMagic)))
    return llvm::make_error<llvm::StringError>("elf: bad magic",
                                               llvm::inconvertibleErrorCode());

  if (Data[llvm::ELF::EI_DATA] != llvm::ELF::ELFDATA2LSB &&
      Data[llvm::ELF::EI_DATA] != llvm::ELF::ELFDATA2MSB)
    return llvm::make_error<llvm::StringError>("elf: invalid byte order",
                                               llvm::inconvertibleErrorCode());

  Progress.report("parse", 0, 1, "ELF tables");
  auto IsSBF = loadSBFELF(Img);
  if (!IsSBF)
    return IsSBF.takeError();
  if (*IsSBF)
    return Read();

  auto ObjOrErr = llvm::object::ObjectFile::createObjectFile(Buffer);
  if (!ObjOrErr)
    return ObjOrErr.takeError();

  auto *Obj = ObjOrErr->get();
  // Produced rather than assigned: `Error::operator=` refuses to overwrite a
  // value that has not been checked, so seeding a variable with
  // `Error::success()` and assigning the real result over it aborts before the
  // result is ever looked at.
  auto Loaded = [&]() -> llvm::Error {
    if (auto *ELF64 = llvm::dyn_cast<llvm::object::ELF64LEObjectFile>(Obj))
      return loadELF(*ELF64, Img, Progress);
    if (auto *ELF32 = llvm::dyn_cast<llvm::object::ELF32LEObjectFile>(Obj))
      return loadELF(*ELF32, Img, Progress);
    if (auto *ELF64 = llvm::dyn_cast<llvm::object::ELF64BEObjectFile>(Obj))
      return loadELF(*ELF64, Img, Progress);
    if (auto *ELF32 = llvm::dyn_cast<llvm::object::ELF32BEObjectFile>(Obj))
      return loadELF(*ELF32, Img, Progress);
    return llvm::make_error<llvm::StringError>("elf: unsupported ELF class",
                                               llvm::inconvertibleErrorCode());
  }();
  if (Loaded)
    return std::move(Loaded);

  // An ET_EXEC synthesized from an unlinked object can still contain
  // unresolved branch relocations. Only follow the encoded targets after a
  // program-header-backed link has fixed their executable addresses.
  const bool HasProgramHeaders = [&] {
    if (auto *ELF32 = llvm::dyn_cast<llvm::object::ELF32LEObjectFile>(Obj))
      return ELF32->getELFFile().getHeader().e_phnum != 0;
    if (auto *ELF64 = llvm::dyn_cast<llvm::object::ELF64LEObjectFile>(Obj))
      return ELF64->getELFFile().getHeader().e_phnum != 0;
    return false;
  }();
  if (llvm::Error E = applyARMFunctionModeHints(Img, ARMFunctionModes))
    return std::move(E);
  // Firmware reaches most of its routines through tables and literals no
  // relocation marks: the image is linked where it runs.
  if (HasProgramHeaders && ForAnalysis)
    addCortexMStoredCodePointers(Img);
  ARMModeDiscovery ARMModes(Img);
  if (Img.Arch == Arch::ARM && !Img.IsRelocatable && HasProgramHeaders)
    if (llvm::Error E =
            ARMModes.discover(arm_ehabi::indexedFunctionStarts(Img)))
      return std::move(E);
  if (llvm::Error E = verifyARMFunctionModeHints(Img, ARMFunctionModes))
    return std::move(E);

  // All MIPS format and ABI checks are complete. The remaining scans recover
  // functions and language metadata for consumers of the analysis image.
  if (!ForAnalysis && isMIPS(Img.Arch))
    return Read();

  // Frame extents are function boundaries the discovery heuristics must not
  // guess inside, as PE .pdata ranges already are when they run.
  Progress.check();
  dwarf_eh::recordFrameExtents(Img);
  readAArch64LinuxKernelMetadata(Img);
  if (HasProgramHeaders)
    readX86LinuxPatchSites(Img,
                           llvm::cast<llvm::object::ELFObjectFileBase>(Obj));
  runPostLoadDiscovery(
      Img,
      "elf: loaded " +
          pathToUTF8(std::filesystem::u8path(Buffer.getBufferIdentifier().str())
                         .filename()),
      Progress);
  elf_loader::recordConstantCodeSlots(Img);
  // Classified before any table is read: a decoder that finds an Itanium LSDA
  // cannot tell from the table alone whether its cleanup pads are C++
  // destructors or Rust drop glue, and the evidence that settles it is the
  // image's symbols and sections rather than anything in the table.
  Img.ExceptionMetadata.Runtime = detectLanguageRuntime(Img);
  // Personality routines are usually reached through a dynamically bound slot,
  // so language-table decoding waits until imports and veneers are known.
  Progress.check();
  dwarf_eh::parseItaniumExceptions(Img);
  // ARM32 keeps its unwinding in an index of its own rather than in DWARF, and
  // a C++ frame's language data inside that index's table rather than in a
  // section.  Runs after the DWARF reader because an image built with
  // `-fasynchronous-unwind-tables` has both, and the two agree about the
  // frames they share.
  Progress.check();
  arm_ehabi::parseARMEHABIExceptions(Img);
  if (llvm::Error E = ARMModes.followLandingPads())
    return std::move(E);
  // Go emits no DWARF frame information for its own functions, so a Go image
  // reaches this point with nothing recovered.  Its metadata lives in the
  // runtime's own table, which is present in every container format.
  Progress.check();
  go_loader::parseGoExceptions(Img);
  // Rust and Objective-C share the Itanium tables above rather than emitting
  // their own, so their readings of them run last, over records that are
  // already normalized.
  Progress.check();
  rust_eh::parseRustExceptions(Img);
  Progress.check();
  objc_eh::parseObjCExceptions(Img);
  Progress.report("parse", 1, 1);
  return Read();
}

void ELFLoader::identify(llvm::MemoryBufferRef Buffer,
                         std::vector<LoadCandidate> &Rows) {
  using namespace llvm::ELF;
  const auto Bytes = llvm::arrayRefFromStringRef(Buffer.getBuffer());
  if (Bytes.size() < EI_NIDENT + 4 ||
      !std::equal(Bytes.begin(), Bytes.begin() + 4,
                  reinterpret_cast<const uint8_t *>(ElfMagic)))
    return;
  LoadCandidate Row;
  Row.Row = LoadRow::ELF;
  Row.Format = BinaryFormat::ELF;
  const bool Is64 = Bytes[EI_CLASS] == ELFCLASS64;
  Row.Bits = Is64 ? 64 : 32;
  Row.BigEndian = Bytes[EI_DATA] == ELFDATA2MSB;
  // e_type and e_machine follow e_ident in either class.
  const auto read16 = [&](size_t Offset) {
    return Row.BigEndian
               ? llvm::support::endian::read16be(Bytes.data() + Offset)
               : llvm::support::endian::read16le(Bytes.data() + Offset);
  };
  const uint16_t Type = read16(EI_NIDENT), Machine = read16(EI_NIDENT + 2);
  const std::string MachineName = elfMachineName(Machine);
  Row.Description =
      llvm::formatv(getLoadRowText(LoadRow::ELF).data(), Is64 ? "64" : "",
                    MachineName, elfTypeName(Type))
          .str();
  // The checks load() makes, in its order.
  bool SupportedSBF = false;
  if (Bytes[EI_DATA] != ELFDATA2LSB && Bytes[EI_DATA] != ELFDATA2MSB) {
    Row.Reason = "elf: invalid byte order";
  } else if (isSBFELF(Bytes, SupportedSBF)) {
    Row.TheArch = Arch::SBF;
    Row.Loadable = SupportedSBF;
    if (!SupportedSBF)
      Row.Reason = getLoadReasonText(LoadReason::SBFVersion).str();
  } else if (Bytes[EI_CLASS] != ELFCLASS32 && !Is64) {
    Row.Reason = getLoadReasonText(LoadReason::Class).str();
  } else if (auto Obj = llvm::object::ObjectFile::createObjectFile(Buffer);
             !Obj) {
    Row.Reason = llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                               llvm::toString(Obj.takeError()))
                     .str();
  } else {
    Row.TheArch = objectArch(**Obj);
    Row.Loadable = Row.TheArch != Arch::Unknown;
    if (isMIPS(Row.TheArch)) {
      if (auto Profile = elf_loader::readMIPSProfile(**Obj); !Profile) {
        Row.Loadable = false;
        Row.Reason = llvm::toString(Profile.takeError());
      } else {
        Row.TheArch = Profile->architecture(!Row.BigEndian);
      }
    } else if (isAVR(Row.TheArch)) {
      if (auto Profile = elf_loader::readAVRProfile(**Obj); !Profile) {
        Row.Loadable = false;
        Row.Reason = llvm::toString(Profile.takeError());
      }
    } else if (isELFIntegerTarget(Row.TheArch)) {
      RISCVProfile Profile;
      auto E = elf_loader::readIntegerProfile(**Obj, Row.TheArch, Profile);
      if (E) {
        Row.Loadable = false;
        Row.Reason = llvm::toString(std::move(E));
      }
    } else if (Row.BigEndian) {
      Row.Loadable = false;
      Row.Reason = getLoadReasonText(LoadReason::BigEndian).str();
    } else if (!Row.Loadable)
      Row.Reason =
          llvm::formatv(getLoadReasonText(LoadReason::Processor).data(),
                        MachineName)
              .str();
  }
  Rows.push_back(std::move(Row));
}

} // namespace neverd

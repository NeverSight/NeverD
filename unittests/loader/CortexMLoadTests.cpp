//===- CortexMLoadTests.cpp - Images for Cortex-M parts ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/loader/Loader.h"
#include "neverd/loader/Raw/CortexM.h"
#include "neverd/loader/Raw/ISAIdentify.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <string>
#include <vector>

namespace neverd {
namespace {

constexpr uint16_t ThumbReturn = 0x4770; // bx lr

void put16(std::vector<uint8_t> &Bytes, size_t At, uint16_t Value) {
  llvm::support::endian::write16le(Bytes.data() + At, Value);
}

void put32(std::vector<uint8_t> &Bytes, size_t At, uint32_t Value) {
  llvm::support::endian::write32le(Bytes.data() + At, Value);
}

/// A file holding \p Bytes, removed when the object goes.
struct InputFile {
  llvm::SmallString<128> Path;
  InputFile(llvm::ArrayRef<uint8_t> Bytes, llvm::StringRef Extension) {
    int FD = -1;
    if (llvm::sys::fs::createTemporaryFile("neverd-cortex-m", Extension, FD,
                                           Path))
      return;
    llvm::raw_fd_ostream File(FD, /*shouldClose=*/true);
    File.write(reinterpret_cast<const char *>(Bytes.data()), Bytes.size());
  }
  ~InputFile() { llvm::sys::fs::remove(Path); }
};

/// A stripped AArch32 executable: Thumb returns in .text at 0x8000, or
/// \p Text where given, and a build attribute table naming the processor's
/// profile.  \p EntryBit is bit 0 of the entry address its header states.
std::vector<uint8_t> armExecutable(char Profile, uint32_t EntryBit = 1,
                                   llvm::ArrayRef<uint8_t> Text = {}) {
  using namespace llvm::ELF;
  using ELFT = llvm::object::ELF32LE;
  constexpr uint32_t TextOff = 0x100, AttrOff = 0x200, NamesOff = 0x240,
                     SectionsOff = 0x280, TextVA = 0x8000;
  std::vector<uint8_t> Bytes(SectionsOff + 4 * sizeof(ELFT::Shdr), 0);
  auto Put = [&](size_t At, const auto &Record) {
    std::memcpy(Bytes.data() + At, &Record, sizeof(Record));
  };
  ELFT::Ehdr Header{};
  std::memcpy(Header.e_ident, ElfMagic, 4);
  Header.e_ident[EI_CLASS] = ELFCLASS32;
  Header.e_ident[EI_DATA] = ELFDATA2LSB;
  Header.e_ident[EI_VERSION] = EV_CURRENT;
  Header.e_type = ET_EXEC;
  Header.e_machine = EM_ARM;
  Header.e_version = EV_CURRENT;
  Header.e_entry = TextVA | EntryBit;
  Header.e_flags = EF_ARM_EABI_VER5;
  Header.e_phoff = sizeof(ELFT::Ehdr);
  Header.e_shoff = SectionsOff;
  Header.e_ehsize = sizeof(ELFT::Ehdr);
  Header.e_phentsize = sizeof(ELFT::Phdr);
  Header.e_phnum = 1;
  Header.e_shentsize = sizeof(ELFT::Shdr);
  Header.e_shnum = 4;
  Header.e_shstrndx = 3;
  Put(0, Header);
  ELFT::Phdr Load{};
  Load.p_type = PT_LOAD;
  Load.p_flags = PF_R | PF_X;
  Load.p_offset = TextOff;
  Load.p_vaddr = TextVA;
  Load.p_paddr = TextVA;
  const uint32_t TextSize = Text.empty() ? 0x10 : Text.size();
  assert(TextSize <= AttrOff - TextOff && "the code fits before the table");
  Load.p_filesz = TextSize;
  Load.p_memsz = TextSize;
  Load.p_align = 4;
  Put(sizeof(ELFT::Ehdr), Load);
  if (Text.empty())
    for (uint32_t At = 0; At < 0x10; At += 2)
      put16(Bytes, TextOff + At, ThumbReturn);
  else
    std::copy(Text.begin(), Text.end(), Bytes.begin() + TextOff);
  // Format version 'A', then one "aeabi" subsection with a file tag:
  // Tag_CPU_arch v7, Tag_CPU_arch_profile.
  const uint8_t Attributes[] = {
      'A', 19, 0, 0, 0, 'a', 'e', 'a', 'b', 'i',
      0,   1,  9, 0, 0, 0,   6,   10,  7,   static_cast<uint8_t>(Profile)};
  std::copy(std::begin(Attributes), std::end(Attributes),
            Bytes.begin() + AttrOff);
  const char Names[] = "\0.text\0.ARM.attributes\0.shstrtab";
  std::memcpy(Bytes.data() + NamesOff, Names, sizeof(Names));
  ELFT::Shdr Sections[4]{};
  Sections[1].sh_name = 1;
  Sections[1].sh_type = SHT_PROGBITS;
  Sections[1].sh_flags = SHF_ALLOC | SHF_EXECINSTR;
  Sections[1].sh_addr = TextVA;
  Sections[1].sh_offset = TextOff;
  Sections[1].sh_size = TextSize;
  Sections[1].sh_addralign = 2;
  Sections[2].sh_name = 7;
  Sections[2].sh_type = SHT_ARM_ATTRIBUTES;
  Sections[2].sh_offset = AttrOff;
  Sections[2].sh_size = sizeof(Attributes);
  Sections[2].sh_addralign = 1;
  Sections[3].sh_name = 23;
  Sections[3].sh_type = SHT_STRTAB;
  Sections[3].sh_offset = NamesOff;
  Sections[3].sh_size = sizeof(Names);
  Sections[3].sh_addralign = 1;
  Put(SectionsOff, Sections);
  return Bytes;
}

TEST(CortexMLoad, AnMProfileELFImageHoldsOnlyThumbCode) {
  // No symbol marks the code's state; the processor the attributes name has
  // no ARM state, so every instruction is Thumb.
  InputFile Input(armExecutable('M'), "elf");
  auto Image = ELFLoader().load(std::string(Input.Path));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->ARMRequiredMode, InstructionMode::Thumb);
  EXPECT_TRUE(Image->ARMMicrocontrollerProfile);
  EXPECT_EQ(Image->instructionModeAt(0x8004), InstructionMode::Thumb);
}

TEST(CortexMLoad, AnAProfileELFImageNamesNoStateForUnmarkedCode) {
  // A processor with both states leaves an unmarked function's state to
  // other evidence.
  InputFile Input(armExecutable('A'), "elf");
  auto Image = ELFLoader().load(std::string(Input.Path));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->ARMRequiredMode, InstructionMode::Default);
  EXPECT_FALSE(Image->ARMMicrocontrollerProfile);
  EXPECT_FALSE(Image->instructionModeAt(0x8004));
}

TEST(CortexMLoad, AnMProfileEntryWithItsStateBitClearIsThumb) {
  // Firmware whose reset routine is not marked as a Thumb function gets an
  // entry address with bit 0 clear.  The processor has no ARM state to enter,
  // so the image loads and its entry decodes as Thumb.
  InputFile Input(armExecutable('M', /*EntryBit=*/0), "elf");
  auto Image = ELFLoader().load(std::string(Input.Path));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Entry, 0x8000u);
  EXPECT_EQ(Image->ARMRequiredMode, InstructionMode::Thumb);
  EXPECT_EQ(Image->instructionModeAt(0x8000), InstructionMode::Thumb);
  EXPECT_EQ(Image->instructionModeAt(0x8004), InstructionMode::Thumb);
}

TEST(CortexMLoad, AnAProfileEntryWithItsStateBitClearIsARM) {
  // A processor with both states enters the image in the state its entry
  // address names.
  InputFile Input(armExecutable('A', /*EntryBit=*/0), "elf");
  auto Image = ELFLoader().load(std::string(Input.Path));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->ARMRequiredMode, InstructionMode::Default);
  EXPECT_EQ(Image->instructionModeAt(0x8000), InstructionMode::ARM);
}

// Firmware is linked where it runs, so no relocation marks the routines it
// reaches through tables and literals.  An M-profile image's words that hold
// a Thumb address of its code name function starts for discovery to decode,
// where a table of them or a literal an instruction loads holds the word; a
// lone word, and the table of an indexed load of the PC, name none.
TEST(CortexMLoad, AnMProfileELFImageNamesTheCodeItsWordsPointAt) {
  // 0x00 _start: bx lr; nop
  // 0x04 a table of two handlers, ended by a word that is no address
  // 0x10 a lone word that holds an address, then zero
  // 0x18 ldr r0, [pc, #0]; bx lr; the literal: an address
  // 0x20, 0x24, 0x28, 0x2c: four routines (movs r0, #n; bx lr)
  // 0x30 ldr.w pc, [r1, r2, lsl #2]; its table of two; the two cases
  std::vector<uint8_t> Text(0x44, 0);
  const auto Routine = [&](size_t At, uint8_t Value) {
    put16(Text, At, 0x2000 | Value);
    put16(Text, At + 2, ThumbReturn);
  };
  put16(Text, 0x00, ThumbReturn);
  put16(Text, 0x02, 0xbf00);
  put32(Text, 0x04, 0x8021);
  put32(Text, 0x08, 0x8025);
  put32(Text, 0x0c, 0x12345678);
  put32(Text, 0x10, 0x8029);
  put16(Text, 0x18, 0x4800);
  put16(Text, 0x1a, ThumbReturn);
  put32(Text, 0x1c, 0x802d);
  Routine(0x20, 2);
  Routine(0x24, 3);
  Routine(0x28, 5);
  Routine(0x2c, 4);
  put16(Text, 0x30, 0xf851);
  put16(Text, 0x32, 0xf022);
  put32(Text, 0x34, 0x803d);
  put32(Text, 0x38, 0x8041);
  Routine(0x3c, 6);
  Routine(0x40, 7);
  const auto Guessed = [](const BinaryImage &Image) {
    std::vector<va_t> Starts;
    for (const Symbol &Sym : Image.Symbols)
      if (Sym.IsFunc && Sym.IsBoundaryGuess)
        Starts.push_back(Sym.Addr);
    llvm::sort(Starts);
    return Starts;
  };
  InputFile Input(armExecutable('M', /*EntryBit=*/1, Text), "elf");
  auto Image = ELFLoader().load(std::string(Input.Path));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  ASSERT_TRUE(Image->ARMMicrocontrollerProfile);
  EXPECT_EQ(Guessed(*Image), (std::vector<va_t>{0x8020, 0x8024, 0x802c}));

  // A processor with both states says nothing of the kind: an address with
  // bit 0 set is Thumb code only if the word is an address at all.
  InputFile Other(armExecutable('A', /*EntryBit=*/1, Text), "elf");
  auto Both = ELFLoader().load(std::string(Other.Path));
  ASSERT_TRUE(static_cast<bool>(Both)) << llvm::toString(Both.takeError());
  EXPECT_TRUE(Guessed(*Both).empty());
}

/// A flash image for a part at \p Base: a vector table, Thumb returns for
/// its handlers, and two callbacks only a table of addresses names.
std::vector<uint8_t> flashImage(uint32_t Base, size_t Size) {
  std::vector<uint8_t> Bytes(Size, 0xff);
  const uint32_t Words[] = {
      0x20001000,
      Base + 0x101,
      Base + 0x111,
      Base + 0x121,
      0,
      0,
      0,
      0,
      0,
      0,
      0,
      0,
      0,
      0,
      0,
      Base + 0x131,
      Base + 0x141,
      Base + 0x141,
  };
  for (size_t I = 0; I < std::size(Words); ++I)
    put32(Bytes, I * 4, Words[I]);
  // The table ends at a word that is no handler.
  put32(Bytes, std::size(Words) * 4, 0x12345678);
  std::fill(Bytes.begin() + 0x100, Bytes.begin() + 0x170, 0);
  for (const uint32_t Code :
       {0x100u, 0x110u, 0x120u, 0x130u, 0x140u, 0x150u, 0x160u})
    put16(Bytes, Code, ThumbReturn);
  put32(Bytes, 0x200, Base + 0x151);
  put32(Bytes, 0x204, Base + 0x161);
  return Bytes;
}

TEST(CortexMLoad, AVectorTableLoadsAndNamesTheImagesHandlers) {
  // The file has no header; its vector table names Thumb, the Reset
  // handler and, as the lowest boundary of the image's size, the base.
  InputFile Input(flashImage(0x08000000, 0x1000), "bin");
  auto TheLoader = Loader::create(std::string(Input.Path));
  ASSERT_TRUE(TheLoader);
  auto Image = TheLoader->load(std::string(Input.Path));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Base, 0x08000000u);
  EXPECT_EQ(Image->Entry, 0x08000100u);
  EXPECT_EQ(Image->ARMRequiredMode, InstructionMode::Thumb);
  const auto Named = [&](va_t Address) -> std::string {
    for (const Symbol &Sym : Image->Symbols)
      if (Sym.IsFunc && Sym.Addr == Address)
        return Sym.IsBoundaryGuess ? "guess" : Sym.Name;
    return "";
  };
  EXPECT_EQ(Named(0x08000100), "Reset_Handler");
  EXPECT_EQ(Named(0x08000110), "NMI_Handler");
  EXPECT_EQ(Named(0x08000120), "HardFault_Handler");
  EXPECT_EQ(Named(0x08000130), "SysTick_Handler");
  // Two interrupts share the first one's name.
  EXPECT_EQ(Named(0x08000140), "IRQ0_Handler");
  // The callbacks a table of addresses names are provisional: discovery
  // decides whether a function starts there.
  EXPECT_EQ(Named(0x08000150), "guess");
  EXPECT_EQ(Named(0x08000160), "guess");
  // Nothing but the table settles the base, and the image says so.
  EXPECT_TRUE(std::any_of(Image->LoadDiagnostics.begin(),
                          Image->LoadDiagnostics.end(),
                          [](const LoadDiagnostic &D) {
                            return D.Code == "binary.cortex_m_base_unconfirmed";
                          }));
}

TEST(CortexMLoad, TheImagesAddressesPlaceItAfterABootloader) {
  // An application linked after a 16 KiB bootloader: its size's boundary
  // would put it at 0x08000000, but the addresses of its strings land on
  // them only at 0x08004000.
  constexpr uint32_t Base = 0x08004000;
  std::vector<uint8_t> Bytes = flashImage(Base, 0x10000);
  const char *Strings[] = {"reset done", "fault: %d", "uart ready",
                           "timer tick", "bad input", "flash ok"};
  for (size_t I = 0; I < std::size(Strings); ++I) {
    const size_t At = 0x3000 + I * 16;
    std::fill(Bytes.begin() + At, Bytes.begin() + At + 16, 0);
    std::memcpy(Bytes.data() + At, Strings[I], std::strlen(Strings[I]));
    put32(Bytes, 0x400 + I * 4, Base + At);
  }
  const auto Placement = placeCortexMImage(Bytes);
  ASSERT_TRUE(Placement);
  EXPECT_TRUE(Placement->Confirmed);
  EXPECT_EQ(Placement->Base, Base);
  EXPECT_EQ(Placement->Entry, Base + 0x100);
  EXPECT_GE(Placement->Votes, std::size(Strings));
  // What identifies the file says the same.
  const auto Found = readRawFingerprint(Bytes);
  ASSERT_TRUE(Found);
  EXPECT_EQ(Found->Base, Base);
  // Mapped there, the handlers are the table's.
  const auto Vectors = readCortexMVectors(Bytes, Base);
  ASSERT_EQ(Vectors.size(), 6u);
  EXPECT_EQ(Vectors.front().Exception, 1u);
  EXPECT_EQ(Vectors.back().Exception, 17u);
  EXPECT_EQ(cortexMHandlerName(Vectors.back().Exception), "IRQ1_Handler");
}

// A firmware may keep its table in other memory than its code, behind other
// data of the segment. It ends with the last word that names code.
TEST(CortexMLoad, ALoadedImagesTableEndsWithItsLastHandler) {
  constexpr va_t Code = 0x08008000, Ram = 0x20000000;
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.ARMMicrocontrollerProfile = true;
  Segment Text, Data;
  Text.VA = Code;
  Text.Size = 0x100;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xbf);
  Data.VA = Ram;
  Data.Size = 0x200;
  Data.Flags = SegmentFlags::Readable;
  Data.Data.assign(Data.Size, 0);
  // The stack pointer, Reset, NMI and HardFault, then interrupts 0 and 2,
  // a word of data and another address of code.
  put32(Data.Data, 0x80, Ram + 0x1000);
  for (const size_t Word : {1, 2, 3, 16, 18, 20})
    put32(Data.Data, 0x80 + Word * 4, Code + 0x20 * (Word % 5) + 1);
  put32(Data.Data, 0x80 + 19 * 4, 5);
  Image.Segments = {Text, Data};
  EXPECT_TRUE(cortexMVectorTables(Image).empty());
  Section Vectors;
  Vectors.Name = ".isr_vector";
  Vectors.VA = Ram + 0x80;
  Vectors.Size = 21 * 4;
  Vectors.Flags = SegmentFlags::Readable;
  Image.Sections = {Vectors};
  EXPECT_EQ(
      cortexMVectorTables(Image),
      (std::vector<std::pair<va_t, va_t>>{{Ram + 0x80, Ram + 0x80 + 19 * 4}}));
  Image.ARMMicrocontrollerProfile = false;
  EXPECT_TRUE(cortexMVectorTables(Image).empty());
}

} // namespace
} // namespace neverd

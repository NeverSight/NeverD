//===- PEDispatchTableTests.cpp - Tables unoptimized x86 code jumps through
//===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/loader/COFF/COFFLoader.h"

#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace neverd {
namespace {

using namespace llvm::COFF;

constexpr uint32_t ImageBase = 0x400000;
constexpr uint32_t TableRVA = 0x2000;
constexpr uint32_t DefaultRVA = 0x1018;
constexpr uint32_t CaseRVAs[] = {0x1020, 0x1030, 0x1040, 0x1050};

enum class Read {
  // mov eax, [eax*4 + table]; jmp eax
  Indexed,
  // shl eax, 2; add eax, table; mov eax, [eax]; jmp eax
  Added,
};

/// An i386 image whose entry dispatches through a table of four cases in
/// .rdata, the way unoptimized code reads a switch's table: into a register
/// that the next instruction jumps through.
std::vector<uint8_t> dispatchImage(Read How) {
  std::vector<uint8_t> Bytes(0x800, 0);
  auto put16 = [&](size_t At, uint16_t Value) {
    llvm::support::endian::write16le(Bytes.data() + At, Value);
  };
  auto put32 = [&](size_t At, uint32_t Value) {
    llvm::support::endian::write32le(Bytes.data() + At, Value);
  };
  auto putBytes = [&](size_t At, std::initializer_list<uint8_t> Code) {
    std::copy(Code.begin(), Code.end(), Bytes.begin() + At);
  };
  Bytes[0] = 'M';
  Bytes[1] = 'Z';
  put32(0x3c, 0x80);
  putBytes(0x80, {'P', 'E', 0, 0});
  put16(0x84, IMAGE_FILE_MACHINE_I386);
  put16(0x86, 3);
  put16(0x94, 224);
  put16(0x96, IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_32BIT_MACHINE);
  constexpr size_t Optional = 0x98;
  put16(Optional, 0x10b);
  put32(Optional + 16, 0x1000); // entry
  put32(Optional + 28, ImageBase);
  put32(Optional + 32, 0x1000);
  put32(Optional + 36, 0x200);
  put32(Optional + 56, 0x4000);
  put32(Optional + 60, 0x200);
  put16(Optional + 68, IMAGE_SUBSYSTEM_WINDOWS_CUI);
  put32(Optional + 92, 16);
  constexpr size_t Directories = Optional + 96;
  const struct {
    const char *Name;
    uint32_t RVA, Offset, Flags;
  } Sections[] = {
      {".text", 0x1000, 0x200,
       IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ},
      {".rdata", TableRVA, 0x400,
       IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ},
      {".reloc", 0x3000, 0x600,
       IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_DISCARDABLE |
           IMAGE_SCN_MEM_READ},
  };
  for (size_t I = 0; I < std::size(Sections); ++I) {
    const size_t Header = Optional + 224 + I * 40;
    std::copy_n(Sections[I].Name, std::strlen(Sections[I].Name),
                Bytes.begin() + Header);
    put32(Header + 8, 0x200);
    put32(Header + 12, Sections[I].RVA);
    put32(Header + 16, 0x200);
    put32(Header + 20, Sections[I].Offset);
    put32(Header + 36, Sections[I].Flags);
  }

  // The dispatcher: the argument, its bound, the table read and the jump.
  constexpr size_t Text = 0x200;
  putBytes(Text, {0x8b, 0x44, 0x24, 0x04,               // mov eax, [esp+4]
                  0x83, 0xf8, 0x03,                     // cmp eax, 3
                  0x77, uint8_t(DefaultRVA - 0x1009)}); // ja default
  std::fill(Bytes.begin() + Text + 9, Bytes.begin() + Text + 0x18, 0x90);
  uint32_t TableOperand = 0;
  if (How == Read::Indexed) {
    putBytes(Text + 9, {0x8b, 0x04, 0x85}); // mov eax, [eax*4 + table]
    TableOperand = 0x100c;
    put32(Text + 0xc, ImageBase + TableRVA);
    putBytes(Text + 0x10, {0xff, 0xe0}); // jmp eax
  } else {
    putBytes(Text + 9, {0xc1, 0xe0, 0x02, 0x05}); // shl eax, 2; add eax,
    TableOperand = 0x100d;
    put32(Text + 0xd, ImageBase + TableRVA);
    putBytes(Text + 0x11, {0x8b, 0x00, 0xff, 0xe0}); // mov eax,[eax]; jmp eax
  }
  putBytes(Text + (DefaultRVA - 0x1000), {0x31, 0xc0, 0xc3}); // xor; ret
  for (size_t I = 0; I < std::size(CaseRVAs); ++I) {
    putBytes(Text + (CaseRVAs[I] - 0x1000),
             {0xb8, uint8_t(10 * (I + 1)), 0, 0, 0, 0xc3}); // mov eax; ret
    put32(0x400 + I * 4, ImageBase + CaseRVAs[I]);
  }

  // Base relocations: the table's address in the code, and every slot.
  constexpr size_t Reloc = 0x600;
  put32(Reloc, 0x1000);
  put32(Reloc + 4, 12);
  put16(Reloc + 8,
        uint16_t(IMAGE_REL_BASED_HIGHLOW << 12 | (TableOperand - 0x1000)));
  put16(Reloc + 10, IMAGE_REL_BASED_ABSOLUTE);
  put32(Reloc + 12, TableRVA);
  put32(Reloc + 16, 16);
  for (size_t I = 0; I < std::size(CaseRVAs); ++I)
    put16(Reloc + 20 + I * 2, uint16_t(IMAGE_REL_BASED_HIGHLOW << 12 | I * 4));
  put32(Directories + BASE_RELOCATION_TABLE * 8, 0x3000);
  put32(Directories + BASE_RELOCATION_TABLE * 8 + 4, 28);
  return Bytes;
}

struct InputFile {
  llvm::SmallString<128> Path;
  explicit InputFile(llvm::ArrayRef<uint8_t> Bytes) {
    int FD = -1;
    if (llvm::sys::fs::createTemporaryFile("neverd-dispatch", "exe", FD, Path))
      return;
    llvm::raw_fd_ostream File(FD, /*shouldClose=*/true);
    File.write(reinterpret_cast<const char *>(Bytes.data()), Bytes.size());
  }
  ~InputFile() { llvm::sys::fs::remove(Path); }
};

class PEDispatchTable : public ::testing::TestWithParam<Read> {};

TEST_P(PEDispatchTable, CasesTheTableNamesAreNoFunctions) {
  // The jump reads the table through a register, not through a memory
  // operand, yet the slots it reads are a dispatch's cases: none of them is
  // a function of its own, which would cut the dispatcher off at its jump.
  InputFile Input(dispatchImage(GetParam()));
  auto Image = COFFLoader().load(std::string(Input.Path));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  for (size_t I = 0; I < std::size(CaseRVAs); ++I) {
    const va_t Slot = ImageBase + TableRVA + I * 4;
    EXPECT_TRUE(Image->JumpDispatchTableSources.count(Slot)) << I;
    for (const Symbol &Sym : Image->Symbols)
      EXPECT_FALSE(Sym.IsFunc && !Sym.IsBoundaryGuess &&
                   Sym.Addr == ImageBase + CaseRVAs[I])
          << Sym.Name;
  }
}

INSTANTIATE_TEST_SUITE_P(Reads, PEDispatchTable,
                         ::testing::Values(Read::Indexed, Read::Added),
                         [](const ::testing::TestParamInfo<Read> &Info) {
                           return Info.param == Read::Indexed ? "Indexed"
                                                              : "Added";
                         });

} // namespace
} // namespace neverd

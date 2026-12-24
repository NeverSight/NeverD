//===- MachOFilesetTests.cpp - Images of a Mach-O file set ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A Mach-O file set as a base kernel collection is: two images, the kernel
/// and a driver, each with its own header, segments and symbols at file
/// offsets that count from the start of the file, and the collection's own
/// LC_DYLD_CHAINED_FIXUPS, of pointer format DYLD_CHAINED_PTR_64_KERNEL_CACHE,
/// for both. Each image loads on its own, by its id or its position, its
/// pointers set from the collection's fixups even where a chain runs on
/// from another image's.
//===----------------------------------------------------------------------===//

#include "Img4Fixture.h"
#include "gtest/gtest.h"

#include "neverd/loader/Apple/Img4.h"
#include "neverd/loader/LoadCandidate.h"
#include "neverd/loader/MachO/MachOLoader.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/BinaryFormat/MachO.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBufferRef.h"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace neverd;

namespace {

constexpr uint64_t Page = 0x4000;
constexpr uint64_t Base = 0xFFFFFE0007000000; // the lowest segment address
constexpr uint64_t KernelText = 0x4000, DriverText = 0x8000;
constexpr uint64_t Data = 0xC000, Linkedit = 0x10000, CodeAt = 0x800;
constexpr uint64_t KernelFn = Base + KernelText + CodeAt;
constexpr uint64_t DriverFn = Base + DriverText + CodeAt;

class Writer {
public:
  std::vector<uint8_t> Bytes;
  void put(uint64_t At, const void *P, size_t N) {
    if (Bytes.size() < At + N)
      Bytes.resize(At + N);
    std::memcpy(Bytes.data() + At, P, N);
  }
  template <typename T> void put(uint64_t At, T Value) {
    put(At, &Value, sizeof(T));
  }
};

/// Load commands, in order.
struct Commands {
  std::vector<uint8_t> Bytes;
  uint32_t Count = 0;
  template <typename T> void add(const T &C) {
    const auto *P = reinterpret_cast<const uint8_t *>(&C);
    Bytes.insert(Bytes.end(), P, P + sizeof(T));
    ++Count;
  }
  void addRaw(const std::vector<uint8_t> &C) {
    Bytes.insert(Bytes.end(), C.begin(), C.end());
    ++Count;
  }
};

llvm::MachO::section_64 section(const char *Name, const char *Seg,
                                uint64_t Addr, uint64_t Size, uint32_t Off,
                                uint32_t Flags, uint32_t Align) {
  llvm::MachO::section_64 S{};
  std::strncpy(S.sectname, Name, sizeof(S.sectname));
  std::strncpy(S.segname, Seg, sizeof(S.segname));
  S.addr = Addr;
  S.size = Size;
  S.offset = Off;
  S.align = Align;
  S.flags = Flags;
  return S;
}

std::vector<uint8_t>
segment(const char *Name, uint64_t VM, uint64_t VMSize, uint64_t Off,
        uint64_t FileSize, uint32_t Prot,
        const std::vector<llvm::MachO::section_64> &Sections = {}) {
  llvm::MachO::segment_command_64 S{};
  S.cmd = llvm::MachO::LC_SEGMENT_64;
  S.cmdsize =
      static_cast<uint32_t>(sizeof(S) + Sections.size() * sizeof(Sections[0]));
  std::strncpy(S.segname, Name, sizeof(S.segname));
  S.vmaddr = VM;
  S.vmsize = VMSize;
  S.fileoff = Off;
  S.filesize = FileSize;
  S.maxprot = S.initprot = Prot;
  S.nsects = static_cast<uint32_t>(Sections.size());
  std::vector<uint8_t> Out(sizeof(S));
  std::memcpy(Out.data(), &S, sizeof(S));
  for (const auto &Sec : Sections) {
    const auto *P = reinterpret_cast<const uint8_t *>(&Sec);
    Out.insert(Out.end(), P, P + sizeof(Sec));
  }
  return Out;
}

std::vector<uint8_t> filesetEntry(uint64_t VM, uint64_t Off,
                                  const std::string &Id) {
  llvm::MachO::fileset_entry_command C{};
  C.cmd = llvm::MachO::LC_FILESET_ENTRY;
  C.cmdsize = static_cast<uint32_t>((sizeof(C) + Id.size() + 1 + 7) & ~7u);
  C.vmaddr = VM;
  C.fileoff = Off;
  C.entry_id.offset = sizeof(C);
  std::vector<uint8_t> Out(C.cmdsize, 0);
  std::memcpy(Out.data(), &C, sizeof(C));
  std::memcpy(Out.data() + sizeof(C), Id.data(), Id.size());
  return Out;
}

void header(Writer &W, uint64_t At, uint32_t FileType, const Commands &C,
            uint32_t Flags, bool X86) {
  llvm::MachO::mach_header_64 H{};
  H.magic = llvm::MachO::MH_MAGIC_64;
  H.cputype = X86 ? llvm::MachO::CPU_TYPE_X86_64 : llvm::MachO::CPU_TYPE_ARM64;
  H.cpusubtype = X86 ? llvm::MachO::CPU_SUBTYPE_X86_64_ALL : 0;
  H.filetype = FileType;
  H.ncmds = C.Count;
  H.sizeofcmds = static_cast<uint32_t>(C.Bytes.size());
  H.flags = Flags;
  W.put(At, H);
  W.put(At + sizeof(H), C.Bytes.data(), C.Bytes.size());
}

/// A kernel cache rebase of the collection's own level.
uint64_t rebase(uint64_t Target, unsigned Next, unsigned Level = 0) {
  return (Target - Base) | (uint64_t(Level) << 30) | (uint64_t(Next) << 51);
}

/// The collection, of arm64 code or of x86-64 code where \p X86; \p
/// DriverLevel is the level the driver's pointer names.
std::vector<uint8_t> collection(unsigned DriverLevel = 0, bool X86 = false) {
  Writer W;
  if (X86) {
    // kernel_answer: mov eax, 42; ret.
    const uint8_t Answer[] = {0xB8, 0x2A, 0, 0, 0, 0xC3};
    W.put(KernelText + CodeAt, Answer, sizeof(Answer));
    // driver_entry: jmp [rip + slot].
    const auto Disp = static_cast<int32_t>(Base + Data + 8 - (DriverFn + 6));
    const uint8_t Jump[] = {0xFF, 0x25};
    W.put(DriverText + CodeAt, Jump, sizeof(Jump));
    W.put<int32_t>(DriverText + CodeAt + 2, Disp);
  } else {
    // kernel_answer: mov w0, #42; ret.
    W.put<uint32_t>(KernelText + CodeAt, 0x52800540);
    W.put<uint32_t>(KernelText + CodeAt + 4, 0xD65F03C0);
    // driver_entry: adrp x16, data@page; ldr x16, [x16, #8]; br x16.
    const uint64_t Pages = ((Base + Data) >> 12) - (DriverFn >> 12);
    W.put<uint32_t>(DriverText + CodeAt,
                    0x90000010 | uint32_t((Pages & 3) << 29) |
                        uint32_t(((Pages >> 2) & 0x7FFFF) << 5));
    W.put<uint32_t>(DriverText + CodeAt + 4, 0xF9400610);
    W.put<uint32_t>(DriverText + CodeAt + 8, 0xD61F0200);
  }
  // The kernel's pointer to its function, then the driver's to the
  // kernel's: one chain, of stride 4 on arm64 and 1 on x86-64.
  W.put<uint64_t>(Data, rebase(KernelFn, X86 ? 8 : 2));
  W.put<uint64_t>(Data + 8, rebase(KernelFn, 0, DriverLevel));

  // The collection's chained fixups: one segment, __DATA_CONST.
  const uint32_t SegCount = 3;
  const uint32_t StartsAt = sizeof(llvm::MachO::dyld_chained_fixups_header);
  const uint32_t SegInfo = 4 + 4 * SegCount;
  const uint32_t SegStartsSize = 24;
  llvm::MachO::dyld_chained_fixups_header FH{};
  FH.starts_offset = StartsAt;
  FH.imports_offset = FH.symbols_offset = StartsAt + SegInfo + SegStartsSize;
  FH.imports_format = 1;
  W.put(Linkedit, FH);
  W.put<uint32_t>(Linkedit + StartsAt, SegCount);
  W.put<uint32_t>(Linkedit + StartsAt + 4, 0);
  W.put<uint32_t>(Linkedit + StartsAt + 8, SegInfo);
  W.put<uint32_t>(Linkedit + StartsAt + 12, 0);
  const uint64_t S = Linkedit + StartsAt + SegInfo;
  W.put<uint32_t>(S, SegStartsSize);
  W.put<uint16_t>(S + 4, Page);
  W.put<uint16_t>(S + 6, X86 ? llvm::MachO::DYLD_CHAINED_PTR_X86_64_KERNEL_CACHE
                             : llvm::MachO::DYLD_CHAINED_PTR_64_KERNEL_CACHE);
  W.put<uint64_t>(S + 8, Data);
  W.put<uint32_t>(S + 16, 0);
  W.put<uint16_t>(S + 20, 1);
  W.put<uint16_t>(S + 22, 0);
  const uint32_t FixupsSize = FH.imports_offset;

  // Each image's symbol, in the shared __LINKEDIT.
  const auto symbols = [&](uint64_t At, const char *Name, uint64_t Value,
                           uint64_t StrAt) {
    llvm::MachO::nlist_64 N{};
    N.n_strx = 1;
    N.n_type = static_cast<uint8_t>(llvm::MachO::N_SECT) |
               static_cast<uint8_t>(llvm::MachO::N_EXT);
    N.n_sect = 1;
    N.n_value = Value;
    W.put(At, N);
    W.put<uint8_t>(StrAt, 0);
    W.put(StrAt + 1, Name, std::strlen(Name) + 1);
  };
  symbols(Linkedit + 0x100, "_kernel_answer", KernelFn, Linkedit + 0x140);
  symbols(Linkedit + 0x180, "_driver_entry", DriverFn, Linkedit + 0x1C0);
  const uint64_t LinkeditSize = 0x200;

  const auto image = [&](uint32_t FileType, uint64_t Text, uint64_t Fn,
                         uint64_t Slot, uint32_t SymOff, uint32_t StrOff,
                         uint32_t StrSize) {
    Commands C;
    C.addRaw(segment("__TEXT", Base + Text, Page, Text, Page, 5,
                     {section("__text", "__TEXT", Fn, 0x10,
                              static_cast<uint32_t>(Text + CodeAt),
                              llvm::MachO::S_ATTR_PURE_INSTRUCTIONS |
                                  llvm::MachO::S_ATTR_SOME_INSTRUCTIONS,
                              2)}));
    C.addRaw(segment("__DATA_CONST", Base + Slot, 8, Slot, 8, 1,
                     {section("__const", "__DATA_CONST", Base + Slot, 8,
                              static_cast<uint32_t>(Slot), 0, 3)}));
    C.addRaw(segment("__LINKEDIT", Base + Linkedit, Page, Linkedit,
                     LinkeditSize, 1));
    llvm::MachO::symtab_command Symtab{};
    Symtab.cmd = llvm::MachO::LC_SYMTAB;
    Symtab.cmdsize = sizeof(Symtab);
    Symtab.symoff = SymOff;
    Symtab.nsyms = 1;
    Symtab.stroff = StrOff;
    Symtab.strsize = StrSize;
    C.add(Symtab);
    header(W, Text, FileType, C, 0, X86);
  };
  image(llvm::MachO::MH_EXECUTE, KernelText, KernelFn, Data, Linkedit + 0x100,
        Linkedit + 0x140, 0x40);
  image(llvm::MachO::MH_KEXT_BUNDLE, DriverText, DriverFn, Data + 8,
        Linkedit + 0x180, Linkedit + 0x1C0, 0x40);

  Commands Top;
  Top.addRaw(segment("__TEXT", Base, Data, 0, Data, 5));
  Top.addRaw(segment("__DATA_CONST", Base + Data, Page, Data, Page, 1));
  Top.addRaw(
      segment("__LINKEDIT", Base + Linkedit, Page, Linkedit, LinkeditSize, 1));
  llvm::MachO::linkedit_data_command Fixups{};
  Fixups.cmd = llvm::MachO::LC_DYLD_CHAINED_FIXUPS;
  Fixups.cmdsize = sizeof(Fixups);
  Fixups.dataoff = Linkedit;
  Fixups.datasize = FixupsSize;
  Top.add(Fixups);
  Top.addRaw(filesetEntry(Base + KernelText, KernelText, "com.apple.kernel"));
  Top.addRaw(filesetEntry(Base + DriverText, DriverText, "com.example.driver"));
  header(W, 0, llvm::MachO::MH_FILESET, Top, 0x80000000, X86);
  W.Bytes.resize(Linkedit + LinkeditSize);
  return W.Bytes;
}

llvm::Expected<BinaryImage> load(const std::vector<uint8_t> &Bytes,
                                 archive::MemberChoice Member) {
  MachOLoader Loader;
  Loader.setMember(std::move(Member));
  return Loader.loadBuffer(llvm::MemoryBufferRef(
      llvm::StringRef(reinterpret_cast<const char *>(Bytes.data()),
                      Bytes.size()),
      "collection.kc"));
}

uint64_t word(const BinaryImage &Image, uint64_t At) {
  const uint8_t *P = Image.readVA(At, 8);
  uint64_t V = 0;
  if (P)
    std::memcpy(&V, P, 8);
  return V;
}

// The load dialog lists each image of the collection, named by its id.
TEST(MachOFileset, IdentifyListsEachImage) {
  const auto Bytes = collection();
  std::vector<LoadCandidate> Rows;
  MachOLoader::identify(
      llvm::MemoryBufferRef(
          llvm::StringRef(reinterpret_cast<const char *>(Bytes.data()),
                          Bytes.size()),
          "collection.kc"),
      Rows);
  ASSERT_EQ(Rows.size(), 2u);
  EXPECT_EQ(Rows[0].ArchiveMember, "com.apple.kernel");
  EXPECT_EQ(Rows[1].ArchiveMember, "com.example.driver");
  for (const LoadCandidate &Row : Rows) {
    EXPECT_EQ(Row.Row, LoadRow::FilesetEntry);
    EXPECT_TRUE(Row.Loadable) << Row.Reason;
    EXPECT_EQ(Row.TheArch, Arch::AArch64);
  }
}

// An image loads on its own: its segments, at the addresses the collection
// gives them, its symbols, and the pointer the collection's fixups set, on
// a chain that runs on from the kernel's pointer to the driver's.
TEST(MachOFileset, AnImageLoadsWithTheCollectionsFixups) {
  const auto Bytes = collection();
  auto Driver = load(Bytes, {"com.example.driver", std::nullopt});
  ASSERT_TRUE(static_cast<bool>(Driver)) << llvm::toString(Driver.takeError());
  EXPECT_EQ(Driver->Arch, Arch::AArch64);
  EXPECT_EQ(Driver->ArchiveMember, "com.example.driver");
  EXPECT_TRUE(Driver->getSegmentFor(DriverFn));
  EXPECT_FALSE(Driver->getSegmentFor(KernelFn));
  bool Named = false;
  for (const Symbol &S : Driver->Symbols)
    Named |= S.Addr == DriverFn && S.Name == "_driver_entry";
  EXPECT_TRUE(Named);
  EXPECT_EQ(word(*Driver, Base + Data + 8), KernelFn);
  EXPECT_TRUE(Driver->MachOResolvedChainedPointerSlots.count(Base + Data + 8));
  EXPECT_TRUE(Driver->MachOHasChainedFixups);

  auto Kernel = load(Bytes, {"", 0});
  ASSERT_TRUE(static_cast<bool>(Kernel)) << llvm::toString(Kernel.takeError());
  EXPECT_EQ(Kernel->ArchiveMember, "com.apple.kernel");
  EXPECT_EQ(word(*Kernel, Base + Data), KernelFn);
  EXPECT_FALSE(Kernel->getSegmentFor(DriverFn));
}

// A file set has no image to read unless the load names one, and a name
// it does not have is refused; both say which images it has.
TEST(MachOFileset, ALoadNamesItsImage) {
  const auto Bytes = collection();
  for (const archive::MemberChoice &Member :
       {archive::MemberChoice{}, archive::MemberChoice{"com.example.x", {}}}) {
    auto Image = load(Bytes, Member);
    ASSERT_FALSE(static_cast<bool>(Image));
    const std::string Why = llvm::toString(Image.takeError());
    EXPECT_NE(Why.find("com.apple.kernel"), std::string::npos) << Why;
    EXPECT_NE(Why.find("com.example.driver"), std::string::npos) << Why;
  }
  auto Past = load(Bytes, {"", 2});
  ASSERT_FALSE(static_cast<bool>(Past));
  llvm::consumeError(Past.takeError());
}

// An x86-64 collection's pointers are of format
// DYLD_CHAINED_PTR_X86_64_KERNEL_CACHE, whose chains count single bytes.
TEST(MachOFileset, AnX86CollectionsChainsCountBytes) {
  auto Driver =
      load(collection(0, /*X86=*/true), {"com.example.driver", std::nullopt});
  ASSERT_TRUE(static_cast<bool>(Driver)) << llvm::toString(Driver.takeError());
  EXPECT_EQ(Driver->Arch, Arch::X64);
  EXPECT_EQ(word(*Driver, Base + Data + 8), KernelFn);
}

// A pointer into another kernel collection, a pageable or auxiliary one
// above this one, leads to code NeverD does not read: the load says so.
TEST(MachOFileset, APointerIntoAnotherCollectionIsRefused) {
  auto Image =
      load(collection(/*DriverLevel=*/1), {"com.example.driver", std::nullopt});
  ASSERT_FALSE(static_cast<bool>(Image));
  const std::string Why = llvm::toString(Image.takeError());
  EXPECT_NE(Why.find("another kernel collection"), std::string::npos) << Why;
}

llvm::Expected<BinaryImage> loadImg4(const std::vector<uint8_t> &Bytes,
                                     archive::MemberChoice Member) {
  img4::Img4Loader Loader;
  Loader.setMember(std::move(Member));
  return Loader.loadBuffer(llvm::MemoryBufferRef(
      llvm::StringRef(reinterpret_cast<const char *>(Bytes.data()),
                      Bytes.size()),
      "kernelcache.im4p"));
}

// A kernel cache an Image4 payload holds, plain, in LZSS, in LZFSE or in an
// IMG4 with its manifest, loads each image as the collection itself does.
TEST(MachOFileset, AnImage4KernelCacheLoadsItsImages) {
  using namespace test::img4fx;
  const auto KC = collection();
  for (const Bytes &File : {im4p("krnl", KC), im4p("krnl", complzss(KC)),
                            im4p("krnl", lzfseRaw(KC),
                                 {sequence({integer(1), integer(KC.size())})}),
                            img4File(im4p("krnl", complzss(KC)), "krnl")}) {
    auto Driver = loadImg4(File, {"com.example.driver", std::nullopt});
    ASSERT_TRUE(static_cast<bool>(Driver))
        << llvm::toString(Driver.takeError());
    EXPECT_EQ(Driver->ArchiveMember, "com.example.driver");
    bool Named = false;
    for (const Symbol &S : Driver->Symbols)
      Named |= S.Addr == DriverFn && S.Name == "_driver_entry";
    EXPECT_TRUE(Named);
    EXPECT_EQ(word(*Driver, Base + Data + 8), KernelFn);
  }
}

// A payload that is encrypted, whose LZSS or LZFSE decodes to other than it
// says, or that is no Mach-O image, does not load and says why.
TEST(MachOFileset, AnImage4PayloadThatDoesNotDecodeIsRefused) {
  using namespace test::img4fx;
  const auto KC = collection();
  auto Damaged = complzss(KC);
  Damaged[8] ^= 1;
  for (const auto &[File, Why] :
       {std::pair<Bytes, std::string>{
            im4p("krnl", KC,
                 {octets(sequence({sequence({integer(1), octets(Bytes(16, 1)),
                                             octets(Bytes(32, 2))})}))}),
            "encrypted"},
        {im4p("krnl", Damaged), "Adler-32"},
        {im4p("krnl", lzfseRaw(KC),
              {sequence({integer(1), integer(KC.size() + 1)})}),
         "compression information"},
        {im4p("ibot", Bytes(64, 0x41)), "no Mach-O image"}}) {
    auto Image = loadImg4(File, {"", 0});
    ASSERT_FALSE(static_cast<bool>(Image)) << Why;
    const std::string Reason = llvm::toString(Image.takeError());
    EXPECT_NE(Reason.find(Why), std::string::npos) << Reason;
  }
}

// The load dialog lists each image of the payload's file set.
TEST(MachOFileset, IdentifyListsTheImagesOfAnImage4Payload) {
  using namespace test::img4fx;
  const auto File = img4File(im4p("krnl", complzss(collection())), "krnl");
  llvm::SmallString<128> Path;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("kernelcache", "img4", Path));
  {
    std::ofstream Out(Path.str().str(), std::ios::binary);
    Out.write(reinterpret_cast<const char *>(File.data()), File.size());
  }
  // Besides the rows of a binary file that any file has.
  std::vector<LoadCandidate> Rows;
  for (LoadCandidate &Row : identifyFile(Path.str().str()))
    if (Row.Row == LoadRow::Img4)
      Rows.push_back(std::move(Row));
  llvm::sys::fs::remove(Path);
  ASSERT_EQ(Rows.size(), 2u);
  EXPECT_EQ(Rows[0].ArchiveMember, "com.apple.kernel");
  EXPECT_EQ(Rows[1].ArchiveMember, "com.example.driver");
  for (const LoadCandidate &Row : Rows) {
    EXPECT_EQ(Row.Row, LoadRow::Img4);
    EXPECT_TRUE(Row.Loadable) << Row.Reason;
    EXPECT_EQ(Row.TheArch, Arch::AArch64);
    EXPECT_NE(Row.Description.find("Image4 krnl payload"), std::string::npos)
        << Row.Description;
  }
}
} // namespace

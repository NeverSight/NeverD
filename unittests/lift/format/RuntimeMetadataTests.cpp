//===- RuntimeMetadataTests.cpp - Cross-format runtime metadata tests -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Native import identity and lifecycle metadata invariants.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/libc/LibCNames.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/COFFLoaderUtils.h"
#include "neverd/loader/ELF/ELFLoaderUtils.h"
#include "neverd/loader/FunctionNames.h"
#include "neverd/loader/MachO/MachOLoaderUtils.h"
#include "neverd/loader/PointerRelocation.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/BinaryFormat/ELF.h"
#include "llvm/BinaryFormat/MachO.h"
#include "llvm/Object/COFF.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBufferRef.h"

#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace neverd;

Segment makeSegment(va_t VA, uint64_t Size, bool Executable) {
  Segment Seg;
  Seg.VA = VA;
  Seg.Size = Size;
  Seg.Flags = SegmentFlags::Readable;
  if (Executable)
    Seg.Flags = Seg.Flags | SegmentFlags::Executable;
  Seg.Data.resize(static_cast<size_t>(Size));
  return Seg;
}

struct DelayImportImage {
  BinaryImage Img;
  llvm::object::delay_import_directory_table_entry Desc{};
};

DelayImportImage makeDelayImportImage(bool Is64, bool LegacyVA,
                                      bool ByOrdinal) {
  constexpr va_t ImageBase = 0x400000;
  constexpr uint32_t SegmentRVA = 0x1000;
  constexpr uint32_t IATRVA = 0x1100;
  constexpr uint32_t INTRVA = 0x1200;
  constexpr uint32_t HintNameRVA = 0x1300;

  DelayImportImage Fixture;
  Fixture.Img.Base = ImageBase;
  Fixture.Img.Bits = Is64 ? Bitness::Bits64 : Bitness::Bits32;
  Fixture.Img.Segments.push_back(
      makeSegment(ImageBase + SegmentRVA, 0x400, false));
  Segment &Seg = Fixture.Img.Segments.back();

  const char Module[] = "example.dll";
  std::memcpy(Seg.Data.data(), Module, sizeof(Module));
  const char Name[] = "delayed_function";
  std::memcpy(Seg.Data.data() + (HintNameRVA - SegmentRVA) + sizeof(uint16_t),
              Name, sizeof(Name));

  const uint32_t PtrSize = Fixture.Img.getPointerSize();
  uint64_t Lookup = 0;
  if (ByOrdinal)
    Lookup = (Is64 ? uint64_t(1) << 63 : uint64_t(1) << 31) | 37;
  else
    Lookup = LegacyVA ? ImageBase + HintNameRVA : HintNameRVA;
  writePtr(Seg.Data.data() + (INTRVA - SegmentRVA), Lookup, Is64);
  writePtr(Seg.Data.data() + (IATRVA - SegmentRVA), 0xfeedface, Is64);
  writePtr(Seg.Data.data() + (INTRVA - SegmentRVA) + PtrSize, 0, Is64);
  writePtr(Seg.Data.data() + (IATRVA - SegmentRVA) + PtrSize, 0, Is64);

  auto Encode = [&](uint32_t RVA) -> uint32_t {
    return LegacyVA ? static_cast<uint32_t>(ImageBase + RVA) : RVA;
  };
  Fixture.Desc.Attributes = 0;
  Fixture.Desc.Name = Encode(SegmentRVA);
  Fixture.Desc.DelayImportAddressTable = Encode(IATRVA);
  Fixture.Desc.DelayImportNameTable = Encode(INTRVA);
  return Fixture;
}

template <typename T> std::vector<uint8_t> objectBytes(const T &Object) {
  std::vector<uint8_t> Bytes(sizeof(Object));
  std::memcpy(Bytes.data(), &Object, sizeof(Object));
  return Bytes;
}

std::vector<uint8_t> makeThreadCommand(uint32_t Type, va_t Entry) {
  using namespace llvm::MachO;
  x86_thread_state64_t State{};
  State.rip = Entry;

  thread_command Command{};
  Command.cmd = Type;
  Command.cmdsize = static_cast<uint32_t>(sizeof(Command) +
                                          2 * sizeof(uint32_t) + sizeof(State));
  std::vector<uint8_t> Bytes = objectBytes(Command);
  size_t Offset = Bytes.size();
  Bytes.resize(Offset + 2 * sizeof(uint32_t) + sizeof(State));
  writeLE<uint32_t>(Bytes.data() + Offset, x86_THREAD_STATE64);
  writeLE<uint32_t>(Bytes.data() + Offset + sizeof(uint32_t),
                    x86_THREAD_STATE64_COUNT);
  std::memcpy(Bytes.data() + Offset + 2 * sizeof(uint32_t), &State,
              sizeof(State));
  return Bytes;
}

std::vector<uint8_t>
makeMachOImage(const std::vector<std::vector<uint8_t>> &Commands,
               uint32_t Flags = 0) {
  using namespace llvm::MachO;
  mach_header_64 Header{};
  Header.magic = MH_MAGIC_64;
  Header.cputype = CPU_TYPE_X86_64;
  Header.cpusubtype = CPU_SUBTYPE_X86_64_ALL;
  Header.filetype = MH_EXECUTE;
  Header.flags = Flags;
  Header.ncmds = static_cast<uint32_t>(Commands.size());
  for (const auto &Command : Commands)
    Header.sizeofcmds += static_cast<uint32_t>(Command.size());

  std::vector<uint8_t> Bytes = objectBytes(Header);
  for (const auto &Command : Commands)
    Bytes.insert(Bytes.end(), Command.begin(), Command.end());
  return Bytes;
}

std::unique_ptr<llvm::object::MachOObjectFile>
createMachOObject(const std::vector<uint8_t> &Bytes) {
  llvm::StringRef Data(reinterpret_cast<const char *>(Bytes.data()),
                       Bytes.size());
  auto ObjOrErr = llvm::object::ObjectFile::createMachOObjectFile(
      llvm::MemoryBufferRef(Data, "RuntimeMetadata Mach-O fixture"));
  if (!ObjOrErr) {
    ADD_FAILURE() << llvm::toString(ObjOrErr.takeError());
    return nullptr;
  }
  return std::move(*ObjOrErr);
}

std::vector<uint8_t> makeDylibReferenceCommand(uint32_t Kind,
                                               llvm::StringRef Name) {
  llvm::MachO::dylib_command Command{};
  Command.cmd = Kind;
  Command.cmdsize = static_cast<uint32_t>(
      (sizeof(Command) + Name.size() + 1 + 7) & ~size_t(7));
  Command.dylib.name = sizeof(Command);
  std::vector<uint8_t> Bytes(Command.cmdsize, 0);
  std::memcpy(Bytes.data(), &Command, sizeof(Command));
  std::memcpy(Bytes.data() + sizeof(Command), Name.data(), Name.size());
  return Bytes;
}

void bindRuntimeDylibOrdinal(BinaryImage &Img, uint8_t Ordinal) {
  using namespace llvm::MachO;
  std::vector<uint8_t> Bytes(0x10, 0);
  const std::vector<uint8_t> Stream = {
      static_cast<uint8_t>(BIND_OPCODE_SET_DYLIB_ORDINAL_IMM | Ordinal),
      BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM,
      '_',
      's',
      0,
      BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB,
      0x20,
      BIND_OPCODE_DO_BIND,
      BIND_OPCODE_DONE};
  Bytes.insert(Bytes.end(), Stream.begin(), Stream.end());
  macho_loader::DyldInfoOffsets Info;
  Info.BindOff = 0x10;
  Info.BindSize = static_cast<uint32_t>(Stream.size());
  macho_loader::parseBindStreams(Bytes.data(), Bytes.size(), Info, Img);
}

TEST(RuntimeMetadata, DyldBindingsValidateStorageBeforeMutation) {
  BinaryImage Img;
  Img.Bits = Bitness::Bits64;
  Img.Segments.push_back(makeSegment(0x1000, 0x100, true));
  Img.Segments.push_back(makeSegment(0x3000, 0x100, false));
  Img.Segments.push_back(makeSegment(0x5000, 0x100, false));
  Img.Segments.back().Data.resize(4);
  for (va_t Slot : {0x1010, 0x3021, 0x4000, 0x5000}) {
    SCOPED_TRACE(Slot);
    EXPECT_FALSE(Img.recordDyldBindSlot(Slot, "_s", 0, "module", false));
  }
  EXPECT_FALSE(Img.recordDyldBindSlot(0x3020, "", 0, "module", false));
  EXPECT_TRUE(Img.DyldBindSlots.empty());
  EXPECT_TRUE(Img.ImportStorageSlots.empty());
  EXPECT_TRUE(Img.ConflictingImportStorageSlots.empty());
  ASSERT_TRUE(Img.recordDyldBindSlot(0x3020, "_s", -3, "module", false));
  EXPECT_TRUE(Img.recordDyldBindSlot(0x3020, "_s", -3, "module", false));
  ASSERT_EQ(Img.DyldBindSlots.size(), 1U);
  EXPECT_EQ(Img.DyldBindSlots.at(0x3020).Module, "module");
  EXPECT_EQ(Img.ImportStorageSlots.at(0x3020).Addend, -3);

  BinaryImage Aliased;
  Aliased.Bits = Bitness::Bits64;
  Aliased.Segments.push_back(makeSegment(0x3000, 0x100, false));
  const std::string LongName = "_" + std::string(128, 's');
  ASSERT_TRUE(Aliased.recordImportStorageSlot(
      0x3020, LongName, 0, ImportStorageEvidence::PointerTable));
  const llvm::StringRef Borrowed = Aliased.ImportStorageSlots.at(0x3020).Name;
  // Refinement replaces canonical storage. The API must own its borrowed name
  // before that replacement rather than reread a potentially freed buffer.
  ASSERT_TRUE(
      Aliased.recordDyldBindSlot(0x3020, Borrowed, -3, "module", false));
  ASSERT_EQ(Aliased.DyldBindSlots.size(), 1U);
  EXPECT_EQ(Aliased.DyldBindSlots.at(0x3020).Name, LongName);
  EXPECT_EQ(Aliased.DyldBindSlots.at(0x3020).Addend, -3);
  EXPECT_EQ(Aliased.DyldBindSlots.at(0x3020).Module, "module");
  EXPECT_FALSE(Aliased.DyldBindSlots.at(0x3020).WeakImport);
  EXPECT_EQ(Aliased.ImportStorageSlots.at(0x3020).Name, LongName);
  EXPECT_EQ(Aliased.ImportStorageSlots.at(0x3020).Addend, -3);
  EXPECT_EQ(Aliased.ImportStorageSlots.at(0x3020).Evidence,
            ImportStorageEvidence::LoaderBind);
}

TEST(RuntimeMetadata, DyldBackwardULEBDeltasKeepFollowingBindingsAndBounds) {
  using namespace llvm::MachO;
  for (bool BindAndAdvance : {false, true}) {
    for (uint64_t Destination :
         {uint64_t(0x10), uint64_t(0x18), uint64_t(0x100), UINT64_MAX}) {
      SCOPED_TRACE(BindAndAdvance);
      SCOPED_TRACE(Destination);
      BinaryImage Image;
      Image.Bits = Bitness::Bits64;
      Image.Segments.push_back(makeSegment(0x3000, 0x100, false));
      std::vector<uint8_t> Bytes(16, 0);
      auto Append = [&](uint64_t Value) {
        do {
          const uint8_t Part = Value & 0x7f;
          Value >>= 7;
          Bytes.push_back(Part | (Value ? 0x80 : 0));
        } while (Value);
      };
      const uint8_t Header[] = {
          BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM, '_', 's', 0,
          BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB,   0x30};
      Bytes.insert(Bytes.end(), std::begin(Header), std::end(Header));
      if (!BindAndAdvance)
        Bytes.push_back(BIND_OPCODE_DO_BIND);
      Bytes.push_back(BindAndAdvance ? BIND_OPCODE_DO_BIND_ADD_ADDR_ULEB
                                     : BIND_OPCODE_ADD_ADDR_ULEB);
      Append(Destination - uint64_t(0x38));
      Bytes.push_back(BIND_OPCODE_DO_BIND);
      Bytes.push_back(BIND_OPCODE_DONE);
      macho_loader::DyldInfoOffsets Info;
      Info.BindOff = 16;
      Info.BindSize = Bytes.size() - 16;
      macho_loader::parseBindStreams(Bytes.data(), Bytes.size(), Info, Image);
      const bool InBounds = Destination < 0x100;
      EXPECT_EQ(Image.DyldBindSlots.size(), InBounds ? 2U : 1U);
      EXPECT_EQ(Image.ImportStorageSlots.size(), InBounds ? 2U : 1U);
      EXPECT_EQ(Image.DyldBindSlots.count(0x3030), 1U);
      if (InBounds)
        EXPECT_EQ(Image.DyldBindSlots.at(0x3000 + Destination).Name, "_s");
    }
  }
}

TEST(RuntimeMetadata, DyldBindingIdentityConflictsAreSticky) {
  const ImportBindSlot First{"_s", 0, "first-module", false};
  const std::vector<ImportBindSlot> Conflicts = {
      {"_different", 0, "first-module", false},
      {"_s", 1, "first-module", false},
      {"_s", 0, "other-module", false},
      {"_s", 0, "first-module", true}};
  for (const auto &Other : Conflicts)
    for (bool Reverse : {false, true}) {
      SCOPED_TRACE(Other.Name);
      SCOPED_TRACE(Other.Addend);
      SCOPED_TRACE(Other.Module);
      SCOPED_TRACE(Other.WeakImport);
      SCOPED_TRACE(Reverse);
      BinaryImage Img;
      Img.Bits = Bitness::Bits64;
      Img.Segments.push_back(makeSegment(0x3000, 0x100, false));
      auto Record = [&](const ImportBindSlot &Binding) {
        return Img.recordDyldBindSlot(0x3020, Binding.Name, Binding.Addend,
                                      Binding.Module, Binding.WeakImport);
      };
      ASSERT_TRUE(Record(Reverse ? Other : First));
      EXPECT_FALSE(Record(Reverse ? First : Other));
      EXPECT_FALSE(Record(First));
      EXPECT_FALSE(Record(Other));
      EXPECT_TRUE(Img.DyldBindSlots.empty());
      EXPECT_TRUE(Img.ImportStorageSlots.empty());
      EXPECT_EQ(Img.ConflictingImportStorageSlots.count(0x3020), 1U);
      EXPECT_TRUE(Img.collectImportStorageSlots().Slots.empty());
    }
}

TEST(RuntimeMetadata, CanonicalConflictCannotReviveDyldProvider) {
  for (bool CanonicalFirst : {false, true})
    for (bool DifferentAddend : {false, true}) {
      SCOPED_TRACE(CanonicalFirst);
      SCOPED_TRACE(DifferentAddend);
      BinaryImage Img;
      Img.Bits = Bitness::Bits64;
      Img.Segments.push_back(makeSegment(0x3000, 0x100, false));
      if (!CanonicalFirst)
        ASSERT_TRUE(Img.recordDyldBindSlot(0x3020, "_s", 0, "module", false));
      EXPECT_EQ(Img.recordImportStorageSlot(
                    0x3020, DifferentAddend ? "_s" : "_other",
                    DifferentAddend ? 1 : 0, ImportStorageEvidence::LoaderBind),
                CanonicalFirst);
      // Standalone canonical conflicts must invalidate direct native readers
      // before another dyld binding attempts to use or republish this slot.
      EXPECT_TRUE(Img.DyldBindSlots.empty());
      EXPECT_FALSE(Img.recordDyldBindSlot(0x3020, "_s", 0, "module", false));
      EXPECT_FALSE(Img.recordDyldBindSlot(0x3020, "_s", 0, "module", false));
      EXPECT_TRUE(Img.DyldBindSlots.empty());
      EXPECT_TRUE(Img.ImportStorageSlots.empty());
      EXPECT_EQ(Img.ConflictingImportStorageSlots.count(0x3020), 1U);
    }
}

TEST(RuntimeMetadata, NativeDylibBytesSurviveDisplayNormalization) {
  BinaryImage Img;
  Img.Bits = Bitness::Bits64;
  Img.Segments.push_back(makeSegment(0x3000, 0x100, false));
  const std::string Module("raw\xff", 4);
  Img.MachODylibReferences = {{Module, true}};
  ASSERT_TRUE(Img.recordDyldBindSlot(0x3020, "_s", 0, Module, true));
  normalizeBinaryMetadata(Img);
  normalizeBinaryMetadata(Img);
  ASSERT_EQ(Img.MachODylibReferences.size(), 1U);
  EXPECT_EQ(Img.MachODylibReferences.front().Name, Module);
  EXPECT_EQ(Img.DyldBindSlots.at(0x3020).Module, Module);
  EXPECT_TRUE(Img.DyldBindSlots.at(0x3020).WeakImport);
  EXPECT_EQ(Img.ImportStorageSlots.at(0x3020).Name, "_s");
}

TEST(RuntimeMetadata, NativeDylibOrdinalsExcludeLazyAndKeepDuplicates) {
  using namespace llvm::MachO;
  const std::vector<std::vector<uint8_t>> Ordinary = {
      makeDylibReferenceCommand(LC_LOAD_DYLIB, "first"),
      makeDylibReferenceCommand(LC_LOAD_WEAK_DYLIB, "first"),
      makeDylibReferenceCommand(LC_REEXPORT_DYLIB, "reexport"),
      makeDylibReferenceCommand(LC_LOAD_UPWARD_DYLIB, "upward")};
  for (size_t LazyPosition : {0U, 2U, 4U}) {
    SCOPED_TRACE(LazyPosition);
    auto Commands = Ordinary;
    Commands.insert(Commands.begin() + LazyPosition,
                    makeDylibReferenceCommand(LC_LAZY_LOAD_DYLIB, "lazy"));
    auto Bytes = makeMachOImage(Commands, MH_TWOLEVEL);
    auto Obj = createMachOObject(Bytes);
    ASSERT_NE(Obj, nullptr);
    for (uint8_t Ordinal : {1, 2, 3, 4, 5}) {
      SCOPED_TRACE(unsigned(Ordinal));
      BinaryImage Img;
      Img.Bits = Bitness::Bits64;
      Img.Segments.push_back(makeSegment(0x3000, 0x100, false));
      macho_loader::parseNeededLibraries(*Obj, Img);
      ASSERT_EQ(Img.MachODylibReferences.size(), 4U);
      EXPECT_EQ(Img.MachODylibReferences[0].Name, "first");
      EXPECT_EQ(Img.MachODylibReferences[1].Name, "first");
      EXPECT_FALSE(Img.MachODylibReferences[0].Weak);
      EXPECT_TRUE(Img.MachODylibReferences[1].Weak);
      EXPECT_EQ(Img.MachODylibReferences[2].Name, "reexport");
      EXPECT_EQ(Img.MachODylibReferences[3].Name, "upward");
      EXPECT_TRUE(Img.MachOTwoLevelNamespace);
      const std::vector<std::string> Expected = {"first", "first", "reexport",
                                                 "upward", ""};
      bindRuntimeDylibOrdinal(Img, Ordinal);
      ASSERT_EQ(Img.DyldBindSlots.size(), 1U);
      EXPECT_EQ(Img.DyldBindSlots.at(0x3020).Module, Expected[Ordinal - 1]);
      // The slot keeps its symbol's own strength; a weak load command stays
      // on the dylib reference (MachODylibReferences[1].Weak above).
      EXPECT_FALSE(Img.DyldBindSlots.at(0x3020).WeakImport);
      // Recollecting does not append a second native ordinal table.
      macho_loader::parseNeededLibraries(*Obj, Img);
      EXPECT_EQ(Img.MachODylibReferences.size(), 4U);
    }
  }
}

TEST(RuntimeMetadata, NativeDylibOrdinalsPreserveInvalidNamePlaceholders) {
  using namespace llvm::MachO;
  for (unsigned Damage : {0U, 1U, 2U, 3U}) {
    SCOPED_TRACE(Damage);
    auto First = makeDylibReferenceCommand(LC_LOAD_WEAK_DYLIB, "first");
    auto Bytes = makeMachOImage(
        {First, makeDylibReferenceCommand(LC_LOAD_DYLIB, "second")});
    auto Obj = createMachOObject(Bytes);
    ASSERT_NE(Obj, nullptr);
    // LLVM rejects malformed names at construction. Mutate its retained owned
    // backing bytes only after successful construction to test this reader's
    // own bounded fallback; this is not a public malformed-file acceptance.
    auto *CommandBytes = Bytes.data() + sizeof(mach_header_64);
    dylib_command Command{};
    std::memcpy(&Command, CommandBytes, sizeof(Command));
    if (Damage == 0)
      Command.dylib.name = 4;
    else if (Damage == 1)
      Command.dylib.name = Command.cmdsize;
    else if (Damage == 2)
      std::memset(CommandBytes + sizeof(Command), 'x',
                  Command.cmdsize - sizeof(Command));
    else
      CommandBytes[sizeof(Command)] = 0; // Valid empty name is also unknown.
    std::memcpy(CommandBytes, &Command, sizeof(Command));
    const llvm::StringRef DamagedBytes(
        reinterpret_cast<const char *>(Bytes.data()), Bytes.size());
    auto Reparsed = llvm::object::ObjectFile::createMachOObjectFile(
        llvm::MemoryBufferRef(DamagedBytes, "damaged dylib command"));
    if (Damage < 3) {
      EXPECT_FALSE(Reparsed);
      if (!Reparsed)
        llvm::consumeError(Reparsed.takeError());
    } else {
      ASSERT_TRUE(static_cast<bool>(Reparsed))
          << llvm::toString(Reparsed.takeError());
    }
    BinaryImage Img;
    Img.Bits = Bitness::Bits64;
    Img.Segments.push_back(makeSegment(0x3000, 0x100, false));
    macho_loader::parseNeededLibraries(*Obj, Img);
    ASSERT_EQ(Img.MachODylibReferences.size(), 2U);
    EXPECT_TRUE(Img.MachODylibReferences[0].Name.empty());
    EXPECT_TRUE(Img.MachODylibReferences[0].Weak);
    EXPECT_EQ(Img.MachODylibReferences[1].Name, "second");
    BinaryImage Unknown = Img;
    bindRuntimeDylibOrdinal(Unknown, 1);
    ASSERT_EQ(Unknown.DyldBindSlots.size(), 1U);
    EXPECT_TRUE(Unknown.DyldBindSlots.at(0x3020).Module.empty());
    // A strong symbol of the weakly loaded dylib stays strong.
    EXPECT_FALSE(Unknown.DyldBindSlots.at(0x3020).WeakImport);
    bindRuntimeDylibOrdinal(Img, 2);
    ASSERT_EQ(Img.DyldBindSlots.size(), 1U);
    EXPECT_EQ(Img.DyldBindSlots.at(0x3020).Module, "second");
    EXPECT_FALSE(Img.DyldBindSlots.at(0x3020).WeakImport);
  }
}

TEST(RuntimeMetadata, MachOTwoLevelNamespaceUsesActualHeaderFlags) {
  using namespace llvm::MachO;
  for (bool Is64 : {false, true})
    for (uint32_t Flags : {0U, uint32_t(MH_TWOLEVEL), uint32_t(MH_FORCE_FLAT),
                           uint32_t(MH_TWOLEVEL | MH_FORCE_FLAT)}) {
      SCOPED_TRACE(Is64);
      SCOPED_TRACE(Flags);
      auto Bytes = makeMachOImage({}, Flags);
      if (!Is64) {
        mach_header Header{};
        Header.magic = MH_MAGIC;
        Header.cputype = CPU_TYPE_I386;
        Header.cpusubtype = CPU_SUBTYPE_I386_ALL;
        Header.filetype = MH_EXECUTE;
        Header.flags = Flags;
        Bytes = objectBytes(Header);
      }
      auto Obj = createMachOObject(Bytes);
      ASSERT_NE(Obj, nullptr);
      BinaryImage Img;
      Img.MachOTwoLevelNamespace = true;
      Img.MachODylibReferences = {{"stale", true}};
      Img.DynInfo.NeededLibs = {"display-only"};
      macho_loader::parseNeededLibraries(*Obj, Img);
      EXPECT_EQ(Img.MachOTwoLevelNamespace, Flags == MH_TWOLEVEL);
      EXPECT_TRUE(Img.MachODylibReferences.empty());
      EXPECT_EQ(Img.DynInfo.NeededLibs,
                (std::vector<std::string>{"display-only"}));
    }
}

TEST(RuntimeMetadata, AnImportWithoutASlotIsNotAtAddressZero) {
  // The first function of an object file stands at address zero.
  BinaryImage Img;
  Img.Segments.push_back(makeSegment(0, 0x100, true));
  Import Imp;
  Imp.Name = "abort";
  Img.Imports.push_back(Imp);
  ASSERT_TRUE(Img.recordImportStub(0x40, 0));

  EXPECT_EQ(Img.findImportAt(0), nullptr);
  EXPECT_EQ(Img.findImportAt(0x40), &Img.Imports[0]);
  const libc::NoReturnTargetIndex Index(Img);
  for (const libc::NoReturnTargetIndex *Asked :
       {static_cast<const libc::NoReturnTargetIndex *>(nullptr), &Index}) {
    EXPECT_FALSE(libc::isNoReturnTarget(Img, 0, Asked));
    EXPECT_TRUE(libc::isNoReturnTarget(Img, 0x40, Asked));
  }
  // There the address of an import can be one of code.
  Img.Format = BinaryFormat::MachO;
  EXPECT_FALSE(Img.isImportStubAt(0));
}

TEST(RuntimeMetadata, KeepsNativeIATAddressWhenRecordingStub) {
  BinaryImage Img;
  Img.Segments.push_back(makeSegment(0x1000, 0x100, true));
  Img.Segments.push_back(makeSegment(0x3000, 0x100, false));

  Import Imp;
  Imp.Module = "example.dll";
  Imp.Name = "imported";
  Imp.IATAddr = 0x3020;
  Img.Imports.push_back(Imp);

  ASSERT_TRUE(Img.recordImportStub(0x1010, 0));
  EXPECT_EQ(Img.Imports[0].IATAddr, 0x3020u);
  EXPECT_EQ(Img.findImportAt(0x3020), &Img.Imports[0]);
  EXPECT_EQ(Img.findImportAt(0x1010), &Img.Imports[0]);
  EXPECT_TRUE(Img.isImportStubAt(0x1010));
  EXPECT_FALSE(Img.isImportStubAt(0x3020));

  auto Names = Img.getImportAddressNames();
  EXPECT_EQ(Names[0x3020], "imported");
  EXPECT_EQ(Names[0x1010], "imported");
}

TEST(RuntimeMetadata, RecordsOnlyExactMappedImportStorageSlots) {
  BinaryImage Img;
  Img.Bits = Bitness::Bits64;
  Img.Segments.push_back(makeSegment(0x1000, 0x100, true));
  Img.Segments.push_back(makeSegment(0x3000, 0x100, false));
  Img.Segments.push_back(makeSegment(0x5000, 0x100, false));
  Img.Segments.back().Data.resize(4);

  EXPECT_TRUE(Img.recordImportStorageSlot(
      0x3020, "imported", 0, ImportStorageEvidence::ImportDirectory));
  ASSERT_EQ(Img.ImportStorageSlots.size(), 1u);
  EXPECT_EQ(Img.ImportStorageSlots.at(0x3020).Name, "imported");
  EXPECT_EQ(Img.ImportStorageSlots.at(0x3020).Addend, 0);
  EXPECT_TRUE(Img.hasRelocationProvenanceAt(0x3020));
  EXPECT_FALSE(recordAbsolutePointerRelocation(Img, 0x3020, 0x1010));
  EXPECT_TRUE(Img.CodePtrRelocSlots.empty());

  EXPECT_FALSE(Img.recordImportStorageSlot(
      0x3021, "unaligned", 0, ImportStorageEvidence::ImportDirectory));
  EXPECT_FALSE(Img.recordImportStorageSlot(
      0x1010, "executable", 0, ImportStorageEvidence::ImportDirectory));
  EXPECT_FALSE(Img.recordImportStorageSlot(
      0x4000, "unmapped", 0, ImportStorageEvidence::ImportDirectory));
  EXPECT_FALSE(Img.recordImportStorageSlot(
      0x5000, "truncated", 0, ImportStorageEvidence::ImportDirectory));
  EXPECT_FALSE(Img.recordImportStorageSlot(
      0x3028, "", 0, ImportStorageEvidence::ImportDirectory));
  EXPECT_EQ(Img.ImportStorageSlots.size(), 1u);

  Import Imp;
  Imp.Name = "imported";
  Imp.IATAddr = 0x3020;
  Img.Imports.push_back(std::move(Imp));
  ASSERT_TRUE(Img.recordImportStub(0x1010, 0));
  EXPECT_TRUE(Img.isImportStubAt(0x1010));
  EXPECT_EQ(Img.ImportStorageSlots.count(0x1010), 0u)
      << "an executable import veneer must not become pointer storage";

  // Legacy format-native maps are normalized through the same validator; a
  // direct-map fixture cannot turn an executable stub into storage either.
  Img.ImportPtrSlots[0x1010] = "legacy_veneer";
  const ImportStorageSlotCollection Collected = Img.collectImportStorageSlots();
  EXPECT_EQ(Collected.Slots.count(0x1010), 0u);
  EXPECT_FALSE(Img.hasRelocationProvenanceAt(0x1010));
}

TEST(RuntimeMetadata, ARangeHasRelocationProvenanceWhereOneOfItsBytesHas) {
  // The range query reads every source the per-byte one does, and accepts
  // an import slot only where that one does: at a valid storage slot.
  BinaryImage Img;
  Img.Bits = Bitness::Bits64;
  Img.Segments.push_back(makeSegment(0x1000, 0x100, true));
  Img.Segments.push_back(makeSegment(0x3000, 0x100, false));
  Img.CodePtrRelocSlots.insert(0x3008);
  Img.DataPtrRelocSlots.insert(0x3018);
  Img.RelDataPtrRelocSlots.insert(0x3028);
  Img.RelCodeRelocSlots.insert(0x3038);
  ASSERT_TRUE(Img.recordImportStorageSlot(
      0x3048, "stored", 0, ImportStorageEvidence::ImportDirectory));
  Img.ImportPtrSlots[0x3058] = "pointer";
  Img.ImportPtrSlots[0x3061] = "unaligned";
  Img.ImportPtrSlots[0x1020] = "executable";
  Img.ImportPtrSlots[0x3070] = "";
  Img.DyldBindSlots[0x3080] = ImportBindSlot{"bound"};
  Img.DyldBindSlots[0x3089] = ImportBindSlot{"unaligned"};
  Img.BaseRelocations.push_back(BaseRelocation{0x3093, 3});
  RelocationEntry Reloc;
  Reloc.Address = 0x30a5;
  Img.Relocations.push_back(Reloc);
  for (const va_t Base : {va_t{0x1000}, va_t{0x3000}})
    for (va_t First = Base - 8; First < Base + 0xb0; ++First)
      for (va_t End = First; End <= First + 20; ++End) {
        bool Any = false;
        for (va_t Byte = First; Byte < End; ++Byte)
          Any |= Img.hasRelocationProvenanceAt(Byte);
        EXPECT_EQ(hasRelocationProvenanceIn(Img, First, End), Any)
            << std::hex << First << ".." << End;
      }
}

TEST(RuntimeMetadata, ELFSlotBindingsOfUndefinedSymbolsAreImportStorage) {
  using namespace llvm::ELF;
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Segments.push_back(makeSegment(0x3000, 0x100, false));

  // The dynamic linker writes an undefined symbol's address into its GOT
  // slot, so the slot is the import's storage: a call through it calls the
  // import, as `_start` calls __libc_start_main.
  EXPECT_TRUE(elf_loader::recordImportSlotBinding(R_X86_64_GLOB_DAT, 0x3008,
                                                  "__libc_start_main",
                                                  /*Undefined=*/true, 0, Img));
  EXPECT_TRUE(elf_loader::recordImportSlotBinding(
      R_X86_64_JUMP_SLOT, 0x3010, "puts", /*Undefined=*/true, 0, Img));
  // A defined symbol's slot holds this image's own address, and other
  // relocations write no symbol's address into a slot of its own.
  EXPECT_FALSE(elf_loader::recordImportSlotBinding(
      R_X86_64_GLOB_DAT, 0x3018, "defined_here", /*Undefined=*/false, 0, Img));
  EXPECT_FALSE(elf_loader::recordImportSlotBinding(
      R_X86_64_64, 0x3020, "data_pointer", /*Undefined=*/true, 0, Img));
  EXPECT_FALSE(elf_loader::recordImportSlotBinding(
      R_X86_64_GLOB_DAT, 0x3028, "", /*Undefined=*/true, 0, Img));

  const ImportStorageSlotCollection Collected = Img.collectImportStorageSlots();
  ASSERT_EQ(Collected.Slots.size(), 2u);
  EXPECT_EQ(Collected.Slots.at(0x3008).Name, "__libc_start_main");
  EXPECT_EQ(Collected.Slots.at(0x3008).Evidence,
            ImportStorageEvidence::LoaderBind);
  EXPECT_EQ(Collected.Slots.at(0x3010).Name, "puts");

  EXPECT_TRUE(elf_loader::isELFSlotBinding(Arch::AArch64, R_AARCH64_GLOB_DAT));
  EXPECT_TRUE(elf_loader::isELFSlotBinding(Arch::ARM, R_ARM_JUMP_SLOT));
  EXPECT_TRUE(elf_loader::isELFSlotBinding(Arch::X86, R_386_GLOB_DAT));
  EXPECT_FALSE(elf_loader::isELFSlotBinding(Arch::X64, R_AARCH64_GLOB_DAT))
      << "relocation numbers belong to their architecture";
}

TEST(RuntimeMetadata, ConflictingImportStorageIdentityFailsClosed) {
  BinaryImage Img;
  Img.Bits = Bitness::Bits64;
  Img.Segments.push_back(makeSegment(0x3000, 0x100, false));

  ASSERT_TRUE(Img.recordImportStorageSlot(
      0x3020, "first", 0, ImportStorageEvidence::ImportDirectory));
  EXPECT_TRUE(Img.recordImportStorageSlot(
      0x3020, "first", 0, ImportStorageEvidence::ImportDirectory));
  EXPECT_FALSE(Img.recordImportStorageSlot(
      0x3020, "second", 0, ImportStorageEvidence::ImportDirectory));
  EXPECT_EQ(Img.ImportStorageSlots.count(0x3020), 0u);
  EXPECT_TRUE(Img.ConflictingImportStorageSlots.count(0x3020));
  EXPECT_TRUE(Img.hasPointerStorageProvenanceAt(0x3020));
}

TEST(RuntimeMetadata, NormalizesNativeImportStorageWithoutFirstWins) {
  BinaryImage Img;
  Img.Bits = Bitness::Bits64;
  Img.Segments.push_back(makeSegment(0x3000, 0x100, false));

  Img.ImportPtrSlots[0x3020] = "same";
  Img.DyldBindSlots[0x3020] = {"same", 0};
  ImportStorageSlotCollection Collected = Img.collectImportStorageSlots();
  ASSERT_EQ(Collected.Slots.count(0x3020), 1u);
  EXPECT_EQ(Collected.Slots.at(0x3020).Name, "same");
  EXPECT_EQ(Collected.Slots.at(0x3020).Addend, 0);
  EXPECT_EQ(Collected.Slots.at(0x3020).Evidence,
            ImportStorageEvidence::LoaderBind);
  EXPECT_TRUE(Collected.Conflicts.empty());

  Img.DyldBindSlots[0x3020] = {"same", 12};
  Collected = Img.collectImportStorageSlots();
  ASSERT_EQ(Collected.Slots.count(0x3020), 1u);
  EXPECT_EQ(Collected.Slots.at(0x3020).Addend, 12);

  Img.DyldBindSlots[0x3020] = {"different", 12};
  Collected = Img.collectImportStorageSlots();
  EXPECT_EQ(Collected.Slots.count(0x3020), 0u);
  EXPECT_TRUE(Collected.Conflicts.count(0x3020));
}

TEST(RuntimeMetadata, ScopedImportStorageMatchesCompleteMergeAfterMutations) {
  BinaryImage Img;
  Img.Bits = Bitness::Bits64;
  Img.Segments.push_back(makeSegment(0x1000, 0x100, true));
  Img.Segments.push_back(makeSegment(0x3000, 0x100, false));
  auto Check = [&] {
    const auto Full = Img.collectImportStorageSlots();
    for (va_t Address :
         {0x1010ULL, 0x3020ULL, 0x3030ULL, 0x3040ULL, 0x3050ULL, 0x3060ULL}) {
      const auto Scoped = Img.collectImportStorageSlot(Address);
      ASSERT_EQ(Scoped.Slots.size(), Full.Slots.count(Address));
      ASSERT_EQ(Scoped.Conflicts.size(), Full.Conflicts.count(Address));
      if (auto It = Full.Slots.find(Address); It != Full.Slots.end()) {
        const auto &Slot = Scoped.Slots.at(Address);
        EXPECT_EQ(Slot.Name, It->second.Name);
        EXPECT_EQ(Slot.Addend, It->second.Addend);
        EXPECT_EQ(Slot.Evidence, It->second.Evidence);
      }
    }
  };
  Check();
  Img.ImportStorageSlots[0x3020] = {"same", 4,
                                    ImportStorageEvidence::ImportDirectory};
  Img.ImportPtrSlots[0x3020] = "same";
  Img.DyldBindSlots[0x3020] = {"same", 12};
  Img.ImportPtrSlots[0x3030] = "pointer_only";
  Img.ImportPtrSlots[0x3040] = "first";
  Img.DyldBindSlots[0x3040] = {"second", 0};
  Img.ConflictingImportStorageSlots.insert(0x3050);
  Img.ImportPtrSlots[0x1010] = "executable";
  Check();
  Img.DyldBindSlots[0x3020] = {"other", 12};
  Img.ImportStorageSlots[0x3060] = {"direct", -3,
                                    ImportStorageEvidence::ImportDirectory};
  Check();
}

TEST(RuntimeMetadata, TextNormalizationKeepsImportStorageViewsConsistent) {
  BinaryImage Img;
  Img.Bits = Bitness::Bits64;
  Img.Segments.push_back(makeSegment(0x3000, 0x100, false));
  const std::string InvalidName(1, static_cast<char>(0xff));
  ASSERT_TRUE(Img.recordImportStorageSlot(0x3020, InvalidName, 0,
                                          ImportStorageEvidence::PointerTable));
  Img.ImportPtrSlots[0x3020] = InvalidName;

  normalizeBinaryMetadata(Img);
  ASSERT_EQ(Img.ImportStorageSlots.count(0x3020), 1u);
  EXPECT_EQ(Img.ImportStorageSlots.at(0x3020).Name,
            Img.ImportPtrSlots.at(0x3020));
  const ImportStorageSlotCollection Collected = Img.collectImportStorageSlots();
  EXPECT_EQ(Collected.Slots.count(0x3020), 1u);
  EXPECT_TRUE(Collected.Conflicts.empty());
}

TEST(RuntimeMetadata, LegacyMachOIATStubFallbackRespectsSectionCodeAuthority) {
  constexpr va_t LegacyIATAddr = 0x1010;

  BinaryImage Img;
  Img.Format = BinaryFormat::MachO;

  Segment Text = makeSegment(0x1000, 0x100, true);
  Text.Name = "__TEXT";
  Img.Segments.push_back(std::move(Text));

  Section Const;
  Const.Name = "__const";
  Const.SegmentName = "__TEXT";
  Const.VA = 0x1000;
  Const.Size = 0x40;
  Const.FileSz = Const.Size;
  Const.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Const.Type = llvm::MachO::S_REGULAR;
  Img.Sections.push_back(std::move(Const));

  Import Imp;
  Imp.Name = "legacy_macho_import";
  Imp.IATAddr = LegacyIATAddr;
  Img.Imports.push_back(std::move(Imp));

  EXPECT_FALSE(Img.isImportStubAt(LegacyIATAddr));

  BinaryImage Sectionless = Img;
  Sectionless.Sections.clear();
  EXPECT_TRUE(Sectionless.isImportStubAt(LegacyIATAddr));

  BinaryImage RangeBacked = Img;
  ASSERT_TRUE(RangeBacked.recordImportStubRange(LegacyIATAddr, 8));
  EXPECT_TRUE(RangeBacked.isImportStubAt(LegacyIATAddr));

  ASSERT_TRUE(Img.recordImportStub(LegacyIATAddr, 0));
  EXPECT_TRUE(Img.isImportStubAt(LegacyIATAddr));

  for (BinaryFormat Format : {BinaryFormat::ELF, BinaryFormat::COFF}) {
    SCOPED_TRACE(Format == BinaryFormat::ELF ? "ELF" : "COFF");

    BinaryImage Native;
    Native.Format = Format;
    Native.Segments.push_back(makeSegment(0x1000, 0x100, true));

    Import NativeImport;
    NativeImport.Name = "native_import";
    NativeImport.IATAddr = LegacyIATAddr;
    Native.Imports.push_back(std::move(NativeImport));

    EXPECT_FALSE(Native.isImportStubAt(LegacyIATAddr));
    ASSERT_TRUE(Native.recordImportStub(LegacyIATAddr, 0));
    EXPECT_TRUE(Native.isImportStubAt(LegacyIATAddr));
  }
}

TEST(BinaryLoading, NormalizesEveryExternalMetadataField) {
  auto Malformed = [](llvm::StringRef Prefix) {
    std::string Value = Prefix.str();
    Value.push_back(static_cast<char>(0xff));
    return Value;
  };
  auto Escaped = [](llvm::StringRef Prefix) {
    return (Prefix + "\\xFF").str();
  };

  BinaryImage Img;
  Img.Segments.push_back(Segment{});
  Img.Segments.back().Name = Malformed("segment");
  Img.Sections.push_back(Section{});
  Img.Sections.back().Name = Malformed("section");
  Img.Sections.back().SegmentName = Malformed("section-segment");
  Img.Imports.push_back(Import{});
  Img.Imports.back().Module = Malformed("module");
  Img.Imports.back().Name = Malformed("import");
  Img.Exports.push_back(Export{});
  Img.Exports.back().Name = Malformed("export");
  Img.Symbols.push_back(Symbol{});
  Img.Symbols.back().Name = Malformed("symbol");
  Img.Relocations.push_back(RelocationEntry{});
  Img.Relocations.back().SymbolName = Malformed("reloc-symbol");
  Img.Relocations.back().SectionName = Malformed("reloc-section");
  Img.ImportPtrSlots[0x1000] = Malformed("pointer-slot");
  Img.DynInfo.SOName = Malformed("soname");
  Img.DynInfo.NeededLibs.push_back(Malformed("needed"));
  Img.DynInfo.RPaths.push_back(Malformed("rpath"));
  Img.DynInfo.PDBPath = Malformed("debug-path");
  Img.DynInfo.UUID = Malformed("uuid");
  Img.DynInfo.MinOSVersion = Malformed("minimum-os");
  Img.ExceptionMetadata.Diagnostics.push_back(Malformed("image-diagnostic"));
  Img.ExceptionMetadata.Functions.push_back(ExceptionFunction{});
  Img.ExceptionMetadata.Functions.back().PersonalityName =
      Malformed("personality");
  Img.ExceptionMetadata.Functions.back().Diagnostics.push_back(
      Malformed("function-diagnostic"));

  normalizeBinaryMetadata(Img);

  EXPECT_EQ(Img.Segments[0].Name, Escaped("segment"));
  EXPECT_EQ(Img.Sections[0].Name, Escaped("section"));
  EXPECT_EQ(Img.Sections[0].SegmentName, Escaped("section-segment"));
  EXPECT_EQ(Img.Imports[0].Module, Escaped("module"));
  EXPECT_EQ(Img.Imports[0].Name, Escaped("import"));
  EXPECT_EQ(Img.Exports[0].Name, Escaped("export"));
  EXPECT_EQ(Img.Symbols[0].Name, Escaped("symbol"));
  EXPECT_EQ(Img.Relocations[0].SymbolName, Escaped("reloc-symbol"));
  EXPECT_EQ(Img.Relocations[0].SectionName, Escaped("reloc-section"));
  EXPECT_EQ(Img.ImportPtrSlots.at(0x1000), Escaped("pointer-slot"));
  EXPECT_EQ(Img.DynInfo.SOName, Escaped("soname"));
  EXPECT_EQ(Img.DynInfo.NeededLibs[0], Escaped("needed"));
  EXPECT_EQ(Img.DynInfo.RPaths[0], Escaped("rpath"));
  EXPECT_EQ(Img.DynInfo.PDBPath, Escaped("debug-path"));
  EXPECT_EQ(Img.DynInfo.UUID, Escaped("uuid"));
  EXPECT_EQ(Img.DynInfo.MinOSVersion, Escaped("minimum-os"));
  EXPECT_EQ(Img.ExceptionMetadata.Diagnostics[0], Escaped("image-diagnostic"));
  EXPECT_EQ(Img.ExceptionMetadata.Functions[0].PersonalityName,
            Escaped("personality"));
  EXPECT_EQ(Img.ExceptionMetadata.Functions[0].Diagnostics[0],
            Escaped("function-diagnostic"));
}

TEST(RuntimeMetadata, RejectsInvalidStubIndexWithoutChangingImports) {
  BinaryImage Img;
  Import Imp;
  Imp.Name = "imported";
  Imp.IATAddr = 0x4000;
  Img.Imports.push_back(Imp);

  EXPECT_FALSE(Img.recordImportStub(0x1000, 1));
  EXPECT_TRUE(Img.ImportStubIndices.empty());
  EXPECT_EQ(Img.Imports[0].IATAddr, 0x4000u);
}

TEST(RuntimeMetadata, KeepsStubIndicesStableAsImportStorageGrows) {
  BinaryImage Img;
  Img.Segments.push_back(makeSegment(0x1000, 0x100, true));

  Import First;
  First.Name = "duplicate_name";
  First.IATAddr = 0x3000;
  Img.Imports.push_back(First);
  Import Second = First;
  Second.IATAddr = 0x3008;
  Img.Imports.push_back(Second);
  ASSERT_TRUE(Img.recordImportStub(0x1010, 0));
  ASSERT_TRUE(Img.recordImportStub(0x1020, 1));
  EXPECT_FALSE(Img.recordImportStub(0x1010, 1));

  for (size_t I = 0; I < 128; ++I)
    Img.Imports.push_back(Import{});

  EXPECT_EQ(Img.findImportAt(0x1010), &Img.Imports[0]);
  EXPECT_EQ(Img.findImportAt(0x1020), &Img.Imports[1]);
  EXPECT_EQ(Img.Imports[0].IATAddr, 0x3000u);
  EXPECT_EQ(Img.Imports[1].IATAddr, 0x3008u);
}

TEST(RuntimeMetadata, RecognizesCheckedStubRanges) {
  BinaryImage Img;
  Img.Segments.push_back(makeSegment(0x2000, 0x40, true));
  ASSERT_TRUE(Img.recordImportStubRange(0x2000, 0x20));
  EXPECT_TRUE(Img.isImportStubAt(0x2000));
  EXPECT_TRUE(Img.isImportStubAt(0x201f));
  EXPECT_FALSE(Img.isImportStubAt(0x2020));
  EXPECT_FALSE(Img.recordImportStubRange(InvalidVA - 1, 2));
  EXPECT_FALSE(Img.recordImportStubRange(0x2030, 0x20));
}

TEST(RuntimeMetadata, RecordsOnlyMappedRuntimeFunctions) {
  BinaryImage Img;
  Img.Segments.push_back(makeSegment(0, 0x40, true));
  Img.Segments.push_back(makeSegment(0x1000, 0x40, false));

  EXPECT_TRUE(Img.recordRuntimeFunction(0));
  EXPECT_TRUE(Img.isRuntimeFunctionAt(0));
  EXPECT_FALSE(Img.recordRuntimeFunction(0x1000));
  EXPECT_FALSE(Img.recordRuntimeFunction(0x2000));
}

TEST(RuntimeMetadata, RuntimeFunctionsRespectExactSectionCodeOwnership) {
  for (BinaryFormat Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
    SCOPED_TRACE(static_cast<unsigned>(Format));

    BinaryImage Img;
    Img.Format = Format;
    Img.Segments.push_back(makeSegment(0x1000, 0x100, true));

    Section Code;
    Code.Name = "code";
    Code.VA = 0x1010;
    Code.Size = 0x10;
    Code.FileSz = Code.Size;
    Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    if (Format == BinaryFormat::MachO)
      Code.Type = static_cast<uint32_t>(llvm::MachO::S_REGULAR) |
                  static_cast<uint32_t>(llvm::MachO::S_ATTR_PURE_INSTRUCTIONS);
    Img.Sections.push_back(std::move(Code));

    Section Data;
    Data.Name = "data";
    Data.VA = 0x1040;
    Data.Size = 0x10;
    Data.FileSz = Data.Size;
    Data.Flags = SegmentFlags::Readable;
    if (Format == BinaryFormat::MachO) {
      Data.Flags = Data.Flags | SegmentFlags::Executable;
      Data.Type = llvm::MachO::S_REGULAR;
    }
    Img.Sections.push_back(std::move(Data));

    EXPECT_TRUE(Img.recordRuntimeFunction(0x1010));
    EXPECT_TRUE(Img.isRuntimeFunctionAt(0x1010));
    EXPECT_FALSE(Img.recordRuntimeFunction(0x1040));
    EXPECT_FALSE(Img.isRuntimeFunctionAt(0x1040));
    EXPECT_FALSE(Img.recordRuntimeFunction(0x1080));
    EXPECT_FALSE(Img.isRuntimeFunctionAt(0x1080));

    BinaryImage Sectionless = Img;
    Sectionless.Sections.clear();
    EXPECT_TRUE(Sectionless.recordRuntimeFunction(0x1080));
    EXPECT_TRUE(Sectionless.isRuntimeFunctionAt(0x1080));
  }
}

TEST(RuntimeMetadata, ChoosesExportSymbolThenAutomaticFunctionName) {
  BinaryImage Img;
  Symbol Sym = Symbol::makeFunc(0x1000);
  Sym.Name = "symbol_name";
  Img.Symbols.push_back(Sym);

  Export Exp;
  Exp.Name = "export_name";
  Exp.Addr = 0x1000;
  Img.Exports.push_back(Exp);

  EXPECT_EQ(Img.getFunctionNameAt(0x1000), "export_name");
  EXPECT_EQ(Img.getFunctionNameAt(0x2000), "sub_2000");
}

TEST(RuntimeMetadata, NamesAFunctionByItsFunctionSymbol) {
  // A MinGW import thunk starts its import library object's `.text`: the
  // section's own symbol comes first at the address, the thunk's is calloc.
  BinaryImage Img;
  Symbol Section;
  Section.Name = ".text";
  Section.Addr = 0x1000;
  Img.Symbols.push_back(Section);
  Symbol Function;
  Function.Name = "calloc";
  Function.Addr = 0x1000;
  Function.IsFunc = true;
  Img.Symbols.push_back(Function);
  // A start analysis made names no function a stated label names.
  Img.Symbols.push_back(Symbol::makeFunc(0x2000));
  Symbol Label;
  Label.Name = "handler";
  Label.Addr = 0x2000;
  Img.Symbols.push_back(Label);
  EXPECT_EQ(Img.getFunctionNameAt(0x1000), "calloc");
  EXPECT_EQ(Img.getFunctionNameAt(0x2000), "handler");
}

TEST(RuntimeMetadata, NumbersANameLowerFunctionsTakeAsIDANumbersIt) {
  // Three files of a program each define a static helper, and a fourth
  // function's own name is helper_0: the second helper takes the next
  // number free.  An exported function lists its export, so the name stays
  // its symbol's alone.
  BinaryImage Img;
  for (const auto &[Name, Addr] :
       {std::pair{"helper", 0x1000}, std::pair{"helper", 0x2000},
        std::pair{"helper", 0x3000}, std::pair{"helper_0", 0x4000},
        std::pair{"run", 0x500}, std::pair{"run", 0x5000}}) {
    Symbol Function;
    Function.Name = Name;
    Function.Addr = Addr;
    Function.IsFunc = true;
    Img.Symbols.push_back(Function);
  }
  Export Exp;
  Exp.Name = "start";
  Exp.Addr = 0x500;
  Img.Exports.push_back(Exp);
  Img.numberSharedFunctionNames();
  EXPECT_EQ(Img.getFunctionNameAt(0x1000), "helper");
  EXPECT_EQ(Img.getFunctionNameAt(0x2000), "helper_1");
  EXPECT_EQ(Img.getFunctionNameAt(0x3000), "helper_2");
  EXPECT_EQ(Img.getFunctionNameAt(0x4000), "helper_0");
  EXPECT_EQ(Img.getFunctionNameAt(0x500), "start");
  EXPECT_EQ(Img.getFunctionNameAt(0x5000), "run");
  EXPECT_EQ(Img.functionListName(0x2000, "helper"), "helper_1");
  EXPECT_EQ(functionNameBeforeNumbering(Img, 0x2000, "helper_1"), "helper");
  EXPECT_EQ(functionNameBeforeNumbering(Img, 0x3000, "helper_2"), "helper");
  EXPECT_EQ(functionNameBeforeNumbering(Img, 0x4000, "helper_0"), "helper_0");
  EXPECT_EQ(functionNameBeforeNumbering(Img, 0x2000, "recognized"),
            "recognized");
}

TEST(RuntimeMetadata, NumbersANameTheProgramGivesAfterNoAnalysis) {
  // An analysis shows the function at the lowest address as `clear`, as a
  // PDB does the code several functions share. The program names two others
  // so itself, and theirs is the name without a number.
  BinaryImage Img;
  for (const auto &[Addr, Origin] : {std::pair{0x1000, NameOrigin::Analysis},
                                     std::pair{0x2000, NameOrigin::Stated},
                                     std::pair{0x3000, NameOrigin::Analysis},
                                     std::pair{0x4000, NameOrigin::Stated}}) {
    Symbol Function;
    Function.Name = "clear";
    Function.Addr = Addr;
    Function.IsFunc = true;
    Function.Origin = Origin;
    Img.Symbols.push_back(Function);
  }
  Img.numberSharedFunctionNames();
  EXPECT_EQ(Img.getFunctionNameAt(0x2000), "clear");
  EXPECT_EQ(Img.getFunctionNameAt(0x4000), "clear_0");
  EXPECT_EQ(Img.getFunctionNameAt(0x1000), "clear_1");
  EXPECT_EQ(Img.getFunctionNameAt(0x3000), "clear_2");
}

TEST(RuntimeMetadata, ManyAddressesTakeTheNamesEachTakesAlone) {
  // functionNamesAt answers in one pass what getFunctionNameAt answers per
  // address: the first export when it has a name, else the best symbol by
  // rank (the first of equal rank, never a section's own), numbered as the
  // function is listed, else a synthesized name.
  BinaryImage Img;
  const auto AddSymbol = [&](const char *Name, va_t Addr, bool IsFunc,
                             NameOrigin Origin = NameOrigin::Stated,
                             bool IsSection = false) {
    Symbol Sym;
    Sym.Name = Name;
    Sym.Addr = Addr;
    Sym.IsFunc = IsFunc;
    Sym.Origin = Origin;
    Sym.IsSection = IsSection;
    Img.Symbols.push_back(Sym);
  };
  const auto AddExport = [&](const char *Name, va_t Addr) {
    Export Exp;
    Exp.Name = Name;
    Exp.Addr = Addr;
    Img.Exports.push_back(Exp);
  };
  AddExport("exported", 0x1000);
  AddSymbol("symbol", 0x1000, true);
  AddExport("", 0x2000);
  AddExport("second_export", 0x2000);
  AddSymbol("label", 0x2000, false);
  AddSymbol("function", 0x2000, true);
  AddSymbol(".text", 0x3000, false, NameOrigin::Stated, /*IsSection=*/true);
  AddSymbol("thunk", 0x3000, false);
  AddSymbol("first_label", 0x4000, false);
  AddSymbol("second_label", 0x4000, false);
  AddSymbol("sub_5000", 0x5000, true, NameOrigin::Synthesized);
  AddSymbol("stated", 0x5000, false);
  AddSymbol("helper", 0x6000, true);
  AddSymbol("helper", 0x7000, true);
  AddSymbol("", 0x8000, true);
  AddExport("", 0x500);
  AddExport("later", 0x500);
  AddSymbol(".data", 0x400, false, NameOrigin::Stated, /*IsSection=*/true);
  AddSymbol("second_function", 0x2000, true);
  Img.numberSharedFunctionNames();
  const std::set<va_t> Addrs = {0x400,  0x500,  0x1000, 0x2000, 0x3000, 0x4000,
                                0x5000, 0x6000, 0x7000, 0x8000, 0x9000};
  std::map<va_t, std::string> Alone;
  for (va_t Addr : Addrs)
    Alone.emplace(Addr, Img.getFunctionNameAt(Addr));
  EXPECT_EQ(functionNamesAt(Img, Addrs), Alone);
  EXPECT_EQ(Alone.at(0x2000), "function");
  EXPECT_EQ(Alone.at(0x7000), "helper_0");
  EXPECT_EQ(Alone.at(0x9000), "sub_9000");

  // An empty first export and a section symbol still put their addresses
  // in the image index. Only the explicitly requested gap is absent.
  Alone.erase(0x9000);
  EXPECT_EQ(imageFunctionNames(Img), Alone);
  EXPECT_EQ(Alone.at(0x500), "sub_500");
  EXPECT_EQ(Alone.at(0x400), "sub_400");
  EXPECT_TRUE(imageFunctionNames(BinaryImage{}).empty());
  EXPECT_TRUE(functionNamesAt(Img, {}).empty());
}

TEST(RuntimeMetadata, WholeImageNamesPreserveAliasesAcrossOrderedRuns) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  EXPECT_TRUE(imageFunctionNames(Img).empty());
  const auto Add = [&](va_t Addr, const char *Name, bool Function = true,
                       bool Section = false) {
    Symbol S;
    S.Addr = Addr;
    S.Name = Name;
    S.IsFunc = Function;
    S.IsSection = Section;
    Img.Symbols.push_back(std::move(S));
  };
  Add(0x4000, "first");
  Add(0x9000, "");
  Add(0x1000, "shared");
  Add(0x2000, ".text", false, true);
  Add(0x3000, "label", false);
  Add(0x4000, "second");
  Add(0x5000, "shared");
  Add(0x6000, "last");
  Add(0x4000, "third");
  Add(0x3000, "function");
  Img.numberSharedFunctionNames();
  std::map<va_t, std::string> Alone;
  for (const auto &S : Img.Symbols)
    Alone.emplace(S.Addr, Img.getFunctionNameAt(S.Addr));
  EXPECT_EQ(imageFunctionNames(Img), Alone);
  EXPECT_EQ(Alone.at(0x4000), "first");
  EXPECT_EQ(Alone.at(0x3000), "function");
  EXPECT_EQ(Alone.at(0x2000), "sub_2000");
  EXPECT_EQ(Alone.at(0x9000), "sub_9000");
  EXPECT_NE(Alone.at(0x1000), Alone.at(0x5000));
  Img.Exports.emplace_back().Addr = 0x3000;
  Img.Exports.back().Name = "named_export";
  Alone.at(0x3000) = Img.getFunctionNameAt(0x3000);
  EXPECT_EQ(Alone.at(0x3000), "named_export");
  EXPECT_EQ(imageFunctionNames(Img), Alone);
}

TEST(RuntimeMetadata, RecoveredNamesKeepTheirProducersOrigin) {
  BinaryImage Img;
  Symbol Stated;
  Stated.Name = "sub_1000";
  Stated.Addr = 0x1000;
  Stated.IsFunc = true;
  Stated.Origin = NameOrigin::Stated;
  Img.Symbols.push_back(Stated);
  Symbol Generated = Stated;
  Generated.Name = "sub_2000";
  Generated.Addr = 0x2000;
  Generated.Origin = NameOrigin::Synthesized;
  Img.Symbols.push_back(Generated);
  Symbol Recognized = Stated;
  Recognized.Name = "recognized";
  Recognized.Addr = 0x3000;
  Recognized.Origin = NameOrigin::Analysis;
  Img.Symbols.push_back(Recognized);
  Export Exported;
  Exported.Name = "sub_4000";
  Exported.Addr = 0x4000;
  Img.Exports.push_back(Exported);
  const std::map<va_t, llvm::StringRef> Recovered{
      {0x1000, "sub_1000"}, {0x2000, "sub_2000"}, {0x3000, "recognized"},
      {0x4000, "sub_4000"}, {0x5000, "sub_5000"}, {0x6000, "recovered"},
      {0x7000, ""}};
  const auto Origins = recoveredFunctionNameOrigins(Img, Recovered);
  EXPECT_EQ(Origins.at(0x1000), NameOrigin::Stated);
  EXPECT_EQ(Origins.at(0x2000), NameOrigin::Synthesized);
  EXPECT_EQ(Origins.at(0x3000), NameOrigin::Analysis);
  EXPECT_EQ(Origins.at(0x4000), NameOrigin::Stated);
  EXPECT_EQ(Origins.at(0x5000), NameOrigin::Synthesized);
  EXPECT_EQ(Origins.at(0x6000), NameOrigin::Analysis);
  EXPECT_EQ(Origins.at(0x7000), NameOrigin::Synthesized);
}

TEST(RuntimeMetadata, StatedNamesOfEveryAddressAreThoseOfEachAlone) {
  // statedFunctionNamesByAddress answers in one pass what
  // statedFunctionNamesAt answers per address: the shown name from the first
  // export when it has a name, else from the best symbol by rank where a
  // producer stated it; then each export's name and each stated function
  // symbol's, once, in order.  An address whose shown name analysis gave
  // has none.
  BinaryImage Img;
  const auto AddSymbol = [&](const char *Name, va_t Addr, bool IsFunc,
                             NameOrigin Origin = NameOrigin::Stated,
                             bool IsSection = false) {
    Symbol Sym;
    Sym.Name = Name;
    Sym.Addr = Addr;
    Sym.IsFunc = IsFunc;
    Sym.Origin = Origin;
    Sym.IsSection = IsSection;
    Img.Symbols.push_back(Sym);
  };
  const auto AddExport = [&](const char *Name, va_t Addr) {
    Export Exp;
    Exp.Name = Name;
    Exp.Addr = Addr;
    Img.Exports.push_back(Exp);
  };
  // Identical functions a linker folded: each name exported and stated.
  AddExport("folded_a", 0x1000);
  AddExport("folded_b", 0x1000);
  AddSymbol("folded_c", 0x1000, true);
  AddSymbol("folded_a", 0x1000, true);
  AddSymbol("folded_label", 0x1000, false);
  // A first export without a name leaves the symbol to show it.
  AddExport("", 0x2000);
  AddExport("second_export", 0x2000);
  AddSymbol("label", 0x2000, false);
  AddSymbol("function", 0x2000, true);
  AddSymbol(".text", 0x3000, false, NameOrigin::Stated, /*IsSection=*/true);
  AddSymbol("thunk", 0x3000, false);
  AddSymbol("sub_4000", 0x4000, true, NameOrigin::Synthesized);
  AddSymbol("stated_after", 0x4000, true);
  AddSymbol("sub_5000", 0x5000, true, NameOrigin::Synthesized);
  AddSymbol("", 0x6000, true);
  AddExport("", 0x7000);
  Img.numberSharedFunctionNames();
  const auto Every = statedFunctionNamesByAddress(Img);
  std::set<va_t> Addrs = {0x9000};
  for (const Export &Exp : Img.Exports)
    Addrs.insert(Exp.Addr);
  for (const Symbol &Sym : Img.Symbols)
    Addrs.insert(Sym.Addr);
  for (va_t Addr : Addrs) {
    std::vector<std::string> Alone;
    for (const llvm::StringRef Name : Img.statedFunctionNamesAt(Addr))
      Alone.push_back(Name.str());
    const auto It = Every.find(Addr);
    EXPECT_EQ(It == Every.end() ? std::vector<std::string>() : It->second,
              Alone)
        << "at 0x" << llvm::utohexstr(Addr);
    EXPECT_EQ(It != Every.end(), !Alone.empty()) << llvm::utohexstr(Addr);
  }
  EXPECT_EQ(Every.at(0x1000),
            (std::vector<std::string>{"folded_a", "folded_b", "folded_c"}));
  EXPECT_EQ(Every.at(0x2000),
            (std::vector<std::string>{"function", "second_export"}));
  EXPECT_FALSE(Every.count(0x5000));
}

TEST(RuntimeMetadata, ParsesRVADelayImportWithExactIATSlot) {
  DelayImportImage Fixture =
      makeDelayImportImage(/*Is64=*/false, /*LegacyVA=*/false,
                           /*ByOrdinal=*/false);

  EXPECT_EQ(coff_loader::parseDelayImportDescriptor(Fixture.Desc, Fixture.Img),
            1u);
  ASSERT_EQ(Fixture.Img.Imports.size(), 1u);
  EXPECT_EQ(Fixture.Img.Imports[0].Module, "example.dll [delay]");
  EXPECT_TRUE(Fixture.Img.Imports[0].IsDelayImport);
  EXPECT_EQ(Fixture.Img.Imports[0].Name, "delayed_function");
  EXPECT_EQ(Fixture.Img.Imports[0].IATAddr, 0x401100u);
  ASSERT_EQ(Fixture.Img.ImportStorageSlots.count(0x401100u), 1u);
  EXPECT_EQ(Fixture.Img.ImportStorageSlots.at(0x401100u).Name,
            "delayed_function");
}

TEST(RuntimeMetadata, ParsesLegacyVADelayImportAnd64BitOrdinal) {
  DelayImportImage Fixture =
      makeDelayImportImage(/*Is64=*/true, /*LegacyVA=*/true,
                           /*ByOrdinal=*/true);

  EXPECT_EQ(coff_loader::parseDelayImportDescriptor(Fixture.Desc, Fixture.Img),
            1u);
  ASSERT_EQ(Fixture.Img.Imports.size(), 1u);
  EXPECT_EQ(Fixture.Img.Imports[0].Name, "ord_37");
  EXPECT_EQ(Fixture.Img.Imports[0].Ordinal, 37u);
  EXPECT_EQ(Fixture.Img.Imports[0].IATAddr, 0x401100u);
  ASSERT_EQ(Fixture.Img.ImportStorageSlots.count(0x401100u), 1u);
  EXPECT_EQ(Fixture.Img.ImportStorageSlots.at(0x401100u).Name, "ord_37");
}

TEST(RuntimeMetadata, Uses64BitStrideForEachDelayIATSlot) {
  DelayImportImage Fixture =
      makeDelayImportImage(/*Is64=*/true, /*LegacyVA=*/false,
                           /*ByOrdinal=*/true);
  Segment &Seg = Fixture.Img.Segments.back();
  constexpr size_t IATOffset = 0x100;
  constexpr size_t INTOffset = 0x200;
  writePtr(Seg.Data.data() + INTOffset + 8, (uint64_t(1) << 63) | 38, true);
  writePtr(Seg.Data.data() + IATOffset + 8, 0xfeedbeef, true);
  writePtr(Seg.Data.data() + INTOffset + 16, 0, true);
  writePtr(Seg.Data.data() + IATOffset + 16, 0, true);

  EXPECT_EQ(coff_loader::parseDelayImportDescriptor(Fixture.Desc, Fixture.Img),
            2u);
  ASSERT_EQ(Fixture.Img.Imports.size(), 2u);
  EXPECT_EQ(Fixture.Img.Imports[0].IATAddr, 0x401100u);
  EXPECT_EQ(Fixture.Img.Imports[1].IATAddr, 0x401108u);
  EXPECT_EQ(Fixture.Img.Imports[1].Ordinal, 38u);
  EXPECT_EQ(Fixture.Img.ImportStorageSlots.size(), 2u);
  EXPECT_EQ(Fixture.Img.ImportStorageSlots.at(0x401100u).Name, "ord_37");
  EXPECT_EQ(Fixture.Img.ImportStorageSlots.at(0x401108u).Name, "ord_38");
}

TEST(RuntimeMetadata, RejectsMalformedDelayImportDescriptor) {
  DelayImportImage Fixture =
      makeDelayImportImage(/*Is64=*/false, /*LegacyVA=*/false,
                           /*ByOrdinal=*/false);
  Fixture.Desc.DelayImportNameTable = 0xfffffff0u;

  EXPECT_EQ(coff_loader::parseDelayImportDescriptor(Fixture.Desc, Fixture.Img),
            0u);
  EXPECT_TRUE(Fixture.Img.Imports.empty());
  EXPECT_TRUE(Fixture.Img.ImportStorageSlots.empty());
}

TEST(RuntimeMetadata, CollectsELFLifecycleSectionsWithoutDuplicates) {
  BinaryImage Img;
  Img.Format = BinaryFormat::ELF;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Segments.push_back(makeSegment(0x1000, 0x100, true));
  Img.Segments.push_back(makeSegment(0x3000, 0x100, false));

  Segment &Arrays = Img.Segments.back();
  writePtr(Arrays.Data.data(), 0x1010, true);
  writePtr(Arrays.Data.data() + 8, 0x1010, true);
  writePtr(Arrays.Data.data() + 0x20, 0x1020, true);
  writePtr(Arrays.Data.data() + 0x40, 0x1030, true);
  writePtr(Arrays.Data.data() + 0x60, InvalidVA, true);

  Section Preinit;
  Preinit.Name = section_names::elf::PreinitArray;
  Preinit.VA = 0x3000;
  Preinit.Size = 16;
  Preinit.Type = llvm::ELF::SHT_PREINIT_ARRAY;
  Img.Sections.push_back(Preinit);

  Section Ctors;
  Ctors.Name = section_names::elf::Ctors;
  Ctors.VA = 0x3020;
  Ctors.Size = 8;
  Img.Sections.push_back(Ctors);

  Section Fini;
  Fini.Name = section_names::elf::FiniArray;
  Fini.VA = 0x3040;
  Fini.Size = 8;
  Fini.Type = llvm::ELF::SHT_FINI_ARRAY;
  Img.Sections.push_back(Fini);

  Section Dtors;
  Dtors.Name = section_names::elf::Dtors;
  Dtors.VA = 0x3060;
  Dtors.Size = 8;
  Img.Sections.push_back(Dtors);

  elf_loader::parseRuntimeSections(Img);

  EXPECT_EQ(Img.DynInfo.PreinitArray, (std::vector<va_t>{0x1010}));
  EXPECT_EQ(Img.DynInfo.InitArray, (std::vector<va_t>{0x1020}));
  EXPECT_EQ(Img.DynInfo.FiniArray, (std::vector<va_t>{0x1030}));
  EXPECT_TRUE(Img.isRuntimeFunctionAt(0x1010));
  EXPECT_TRUE(Img.isRuntimeFunctionAt(0x1020));
  EXPECT_TRUE(Img.isRuntimeFunctionAt(0x1030));
}

TEST(RuntimeMetadata, RecordsGNUELFIRelativeResolversForEverySupportedArch) {
  struct Case {
    Arch TargetArch;
    Bitness Bits;
    uint32_t Type;
    va_t EncodedResolver;
  };
  const Case Cases[] = {
      {Arch::X86, Bitness::Bits32, llvm::ELF::R_386_IRELATIVE, 0x1010},
      {Arch::X64, Bitness::Bits64, llvm::ELF::R_X86_64_IRELATIVE, 0x1010},
      {Arch::ARM, Bitness::Bits32, llvm::ELF::R_ARM_IRELATIVE, 0x1011},
      {Arch::AArch64, Bitness::Bits64, llvm::ELF::R_AARCH64_IRELATIVE, 0x1010},
  };

  for (const Case &C : Cases) {
    BinaryImage Img;
    Img.Arch = C.TargetArch;
    Img.Bits = C.Bits;
    Img.Segments.push_back(makeSegment(0x1000, 0x100, true));

    EXPECT_TRUE(elf_loader::recordIRelativeResolver(
        C.Type, 0, static_cast<int64_t>(C.EncodedResolver), Img));
    EXPECT_TRUE(Img.isRuntimeFunctionAt(0x1010));
  }

  BinaryImage Invalid;
  Invalid.Arch = Arch::X64;
  Invalid.Bits = Bitness::Bits64;
  Invalid.Segments.push_back(makeSegment(0x1000, 0x100, true));
  EXPECT_FALSE(elf_loader::recordIRelativeResolver(
      llvm::ELF::R_X86_64_IRELATIVE, 0, int64_t(-1), Invalid));
  EXPECT_FALSE(elf_loader::recordIRelativeResolver(
      llvm::ELF::R_X86_64_IRELATIVE, 0, int64_t(0x2000), Invalid));
  EXPECT_FALSE(elf_loader::recordIRelativeResolver(
      llvm::ELF::R_386_IRELATIVE, 0, int64_t(0x1010), Invalid));
}

TEST(RuntimeMetadata, ReadsImplicitELFIRelativeResolverFromRelocationSlot) {
  BinaryImage Img;
  Img.Arch = Arch::X86;
  Img.Bits = Bitness::Bits32;
  Img.Segments.push_back(makeSegment(0x1000, 0x100, true));
  Img.Segments.push_back(makeSegment(0x3000, 0x20, false));
  writePtr(Img.Segments.back().Data.data(), 0x1020, false);

  EXPECT_TRUE(elf_loader::recordIRelativeResolver(llvm::ELF::R_386_IRELATIVE,
                                                  0x3000, std::nullopt, Img));
  EXPECT_TRUE(Img.isRuntimeFunctionAt(0x1020));
}

TEST(RuntimeMetadata, CollectsEveryMachORuntimeFunctionSectionKind) {
  BinaryImage Img;
  Img.Format = BinaryFormat::MachO;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Segments.push_back(makeSegment(0x1000, 0x100, true));
  Img.Segments.push_back(makeSegment(0x3000, 0x100, false));

  Segment &Arrays = Img.Segments.back();
  Arrays.FileSz = Arrays.Size;
  writePtr(Arrays.Data.data(), 0x1010, true);
  writePtr(Arrays.Data.data() + 0x20, 0x1020, true);
  writePtr(Arrays.Data.data() + 0x40, 0x1030, true);
  writeLE<uint32_t>(Arrays.Data.data() + 0x60, 0x40);
  writeLE<uint32_t>(Arrays.Data.data() + 0x64, 0xfffffff0u);

  std::vector<macho_loader::SectionInfo> Sections;
  Sections.push_back(
      {"", "", 0x3000, 8, 0, llvm::MachO::S_MOD_INIT_FUNC_POINTERS, 0});
  Sections.push_back(
      {"", "", 0x3020, 8, 0, llvm::MachO::S_MOD_TERM_FUNC_POINTERS, 0});
  Sections.push_back({"", "", 0x3040, 8, 0,
                      llvm::MachO::S_THREAD_LOCAL_INIT_FUNCTION_POINTERS, 0});
  Sections.push_back(
      {"", "", 0x3060, 8, 0, llvm::MachO::S_INIT_FUNC_OFFSETS, 0});

  macho_loader::parseRuntimeFunctionSections(Sections, 0x1000, Img);

  EXPECT_EQ(Img.DynInfo.InitArray, (std::vector<va_t>{0x1010, 0x1030, 0x1040}));
  EXPECT_EQ(Img.DynInfo.FiniArray, (std::vector<va_t>{0x1020}));
  EXPECT_TRUE(Img.isRuntimeFunctionAt(0x1010));
  EXPECT_TRUE(Img.isRuntimeFunctionAt(0x1020));
  EXPECT_TRUE(Img.isRuntimeFunctionAt(0x1030));
  EXPECT_TRUE(Img.isRuntimeFunctionAt(0x1040));
}

TEST(RuntimeMetadata, KeepsMachOLCMainPatchableAheadOfThreadState) {
  llvm::MachO::entry_point_command Main{};
  Main.cmd = llvm::MachO::LC_MAIN;
  Main.cmdsize = static_cast<uint32_t>(sizeof(Main));
  Main.entryoff = 0x30;
  std::vector<uint8_t> Bytes =
      makeMachOImage({makeThreadCommand(llvm::MachO::LC_UNIXTHREAD, 0x1010),
                      objectBytes(Main)});
  auto Obj = createMachOObject(Bytes);
  ASSERT_NE(Obj, nullptr);

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Segments.push_back(makeSegment(0x1000, 0x100, true));
  macho_loader::parseEntryPoint(*Obj, Img, 0x1000);

  EXPECT_EQ(Img.Entry, 0x1030u);
  EXPECT_FALSE(Img.isRuntimeFunctionAt(0x1030));
  EXPECT_FALSE(Img.isRuntimeFunctionAt(0x1010));
}

TEST(RuntimeMetadata, PrefersMachOUnixThreadAndMarksThreadEntryRuntime) {
  std::vector<uint8_t> Bytes =
      makeMachOImage({makeThreadCommand(llvm::MachO::LC_THREAD, 0x1020),
                      makeThreadCommand(llvm::MachO::LC_UNIXTHREAD, 0x1010)});
  auto Obj = createMachOObject(Bytes);
  ASSERT_NE(Obj, nullptr);

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Segments.push_back(makeSegment(0x1000, 0x100, true));
  macho_loader::parseEntryPoint(*Obj, Img, 0x1000);

  EXPECT_EQ(Img.Entry, 0x1010u);
  EXPECT_TRUE(Img.isRuntimeFunctionAt(0x1010));
  EXPECT_FALSE(Img.isRuntimeFunctionAt(0x1020));
}

TEST(RuntimeMetadata, FallsBackToMachOLCThreadEntry) {
  std::vector<uint8_t> Bytes =
      makeMachOImage({makeThreadCommand(llvm::MachO::LC_THREAD, 0x1020)});
  auto Obj = createMachOObject(Bytes);
  ASSERT_NE(Obj, nullptr);

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Segments.push_back(makeSegment(0x1000, 0x100, true));
  macho_loader::parseEntryPoint(*Obj, Img, 0x1000);

  EXPECT_EQ(Img.Entry, 0x1020u);
  EXPECT_TRUE(Img.isRuntimeFunctionAt(0x1020));
}

TEST(RuntimeMetadata, RecordsMachORoutines32And64Commands) {
  llvm::MachO::routines_command Routines32{};
  Routines32.cmd = llvm::MachO::LC_ROUTINES;
  Routines32.cmdsize = static_cast<uint32_t>(sizeof(Routines32));
  Routines32.init_address = 0x1010;
  llvm::MachO::routines_command_64 Routines64{};
  Routines64.cmd = llvm::MachO::LC_ROUTINES_64;
  Routines64.cmdsize = static_cast<uint32_t>(sizeof(Routines64));
  Routines64.init_address = 0x1020;

  // Mach-O permits at most one routines command.  Exercise the 32- and 64-bit
  // variants in separate legal objects rather than constructing a malformed
  // image that LLVM's object reader correctly rejects.
  std::vector<uint8_t> Bytes32 = makeMachOImage({objectBytes(Routines32)});
  auto Obj32 = createMachOObject(Bytes32);
  ASSERT_NE(Obj32, nullptr);
  BinaryImage Img32;
  Img32.Arch = Arch::X64;
  Img32.Bits = Bitness::Bits64;
  Img32.Segments.push_back(makeSegment(0x1000, 0x100, true));
  macho_loader::parseRuntimeLoadCommands(*Obj32, Img32);

  EXPECT_EQ(Img32.DynInfo.InitAddr, 0x1010u);
  EXPECT_TRUE(Img32.isRuntimeFunctionAt(0x1010));

  std::vector<uint8_t> Bytes64 = makeMachOImage({objectBytes(Routines64)});
  auto Obj64 = createMachOObject(Bytes64);
  ASSERT_NE(Obj64, nullptr);
  BinaryImage Img64;
  Img64.Arch = Arch::X64;
  Img64.Bits = Bitness::Bits64;
  Img64.Segments.push_back(makeSegment(0x1000, 0x100, true));
  macho_loader::parseRuntimeLoadCommands(*Obj64, Img64);

  EXPECT_EQ(Img64.DynInfo.InitAddr, 0x1020u);
  EXPECT_TRUE(Img64.isRuntimeFunctionAt(0x1020));
}

} // namespace

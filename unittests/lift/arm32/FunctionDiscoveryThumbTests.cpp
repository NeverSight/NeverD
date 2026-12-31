//===- FunctionDiscoveryThumbTests.cpp - Thumb function discovery tests --===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/loader/COFF/COFFLoaderUtils.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/object/SectionNames.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/ISAEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Object/COFF.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBufferRef.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <vector>

namespace {

using namespace neverd;
namespace fs = std::filesystem;

std::vector<uint8_t> readFixture(llvm::StringRef Name) {
  std::ifstream In(fs::path(TEST_OBJ_DIR) / Name.str(), std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(In), {});
}

std::unique_ptr<llvm::object::COFFObjectFile>
createCOFFObject(const std::vector<uint8_t> &Bytes) {
  llvm::StringRef Data(reinterpret_cast<const char *>(Bytes.data()),
                       Bytes.size());
  auto ObjOrErr = llvm::object::COFFObjectFile::create(
      llvm::MemoryBufferRef(Data, "FunctionDiscoveryThumb fixture"));
  if (!ObjOrErr) {
    ADD_FAILURE() << llvm::toString(ObjOrErr.takeError());
    return nullptr;
  }
  return std::move(*ObjOrErr);
}

BinaryImage makeThumbImage() {
  BinaryImage Img;
  Img.Arch = Arch::ARM;
  Img.Mode = InstructionMode::Thumb;
  Img.Bits = Bitness::Bits32;
  Img.Base = 0x1000;
  return Img;
}

Segment makeExecutableSegment(va_t VA, llvm::ArrayRef<uint8_t> Bytes) {
  Segment Seg;
  Seg.VA = VA;
  Seg.Size = Bytes.size();
  Seg.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Seg.Data.assign(Bytes.begin(), Bytes.end());
  return Seg;
}

void encodeThumbMovImm16(uint8_t *P, uint16_t Imm) {
  uint16_t Op1 = readLE<uint16_t>(P);
  uint16_t Op2 = readLE<uint16_t>(P + 2);
  Op1 = uint16_t((Op1 & arm::kThumbMovImmOp1Mask) | ((Imm & 0x0800u) >> 1) |
                 ((Imm >> 12) & 0x000fu));
  Op2 = uint16_t((Op2 & arm::kThumbMovIPOp2Mask) | ((Imm & 0x0700u) << 4) |
                 (Imm & 0x00ffu));
  writeLE<uint16_t>(P, Op1);
  writeLE<uint16_t>(P + 2, Op2);
}

std::array<uint8_t, arm::kThumbImportThunkLen>
makeImportThunk(uint32_t IATAddr) {
  std::array<uint8_t, arm::kThumbImportThunkLen> Bytes = {
      0x40, 0xf2, 0x00, 0x0c, // movw ip, low16
      0xc0, 0xf2, 0x00, 0x0c, // movt ip, high16
      0xdc, 0xf8, 0x00, 0xf0, // ldr.w pc, [ip]
  };
  encodeThumbMovImm16(Bytes.data(), uint16_t(IATAddr));
  encodeThumbMovImm16(Bytes.data() + arm::kThumbMovImmInsnSize,
                      uint16_t(IATAddr >> 16));
  return Bytes;
}

// A caller passes the address of a leaf callback. The callback tail-calls
// the function currently stored in a global word. Neither has an import
// binding, and a leaf like this needs no entry in the PE unwind directory.
TEST(FunctionDiscoveryThumb, RelocatedCallbackForwardsThroughAWritableWord) {
  enum Variant {
    Exact,
    NoReference,
    NoSlotReference,
    EvenReference,
    OtherBase,
    OtherBranch,
    Interior,
    NoData
  };
  for (Variant V : {Exact, NoReference, NoSlotReference, EvenReference,
                    OtherBase, OtherBranch, Interior, NoData}) {
    SCOPED_TRACE(V);
    BinaryImage Img = makeThumbImage();
    Img.Format = BinaryFormat::COFF;
    Img.ARMRequiredMode = InstructionMode::Thumb;
    constexpr va_t Caller = 0x1000, Callback = 0x1020, Slot = 0x2000;
    Img.Entry = Caller;
    auto Reference = makeImportThunk(Callback | (V == EvenReference ? 0 : 1));
    writeLE<uint16_t>(Reference.data() + 8, 0x4770); // bx lr
    auto Body = makeImportThunk(Slot);
    Body[3] = Body[7] = 3; // movw r3, #0x2000; movt r3, #0
    writeLE<uint16_t>(Body.data() + 8,
                      V == OtherBase ? 0x6813 : 0x681b); // ldr r3, [r3]
    writeLE<uint16_t>(Body.data() + 10,
                      V == OtherBranch ? 0x4710 : 0x4718); // bx r3
    std::vector<uint8_t> Code(Callback - Caller + Body.size());
    std::copy(Reference.begin(), Reference.end(), Code.begin());
    std::copy(Body.begin(), Body.end(), Code.begin() + (Callback - Caller));
    Img.Segments.push_back(makeExecutableSegment(Caller, Code));
    if (V == Interior)
      Img.Symbols.push_back(Symbol::makeFunc(Caller, Code.size()));
    Segment Data;
    Data.VA = Slot;
    Data.Size = Data.FileSz = 4;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Data.resize(Data.Size);
    if (V != NoData)
      Img.Segments.push_back(std::move(Data));
    for (const Segment &Seg : Img.Segments) {
      Section &Sec = Img.Sections.emplace_back();
      Sec.VA = Seg.VA;
      Sec.Size = Sec.FileSz = Seg.Size;
      Sec.Flags = Seg.Flags;
    }
    if (V != NoReference)
      Img.InstructionPageAddressFragments[Caller + 4] = {
          Callback | (V == EvenReference ? 0u : 1u), Caller};
    if (V != NoSlotReference)
      Img.InstructionPageAddressFragments[Callback + 4] = {Slot, Slot};

    Decoder Dec;
    ASSERT_TRUE(Dec.init(Img));
    const auto Functions = FuncDetector().detect(Img, Dec);
    EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                            [](const auto &F) { return F.first == Callback; }),
              V == Exact ? 1 : 0);
    EXPECT_EQ(RelocatedFunctionEntryVerifier(Img).accepts(Callback),
              V == Exact);
  }
}

TEST(FunctionDiscoveryThumb, NormalizesCodePointersBeforeDiscovery) {
  BinaryImage Img = makeThumbImage();
  constexpr va_t CodeVA = 0x1000;
  const std::array<uint8_t, 4> Prologue = {
      0x10,
      0xb5, // push {r4, lr}
      0x70,
      0x47, // bx lr
  };
  Img.Segments.push_back(makeExecutableSegment(CodeVA, Prologue));

  Segment Rodata;
  Rodata.VA = 0x2000;
  Rodata.Size = sizeof(uint32_t);
  Rodata.Flags = SegmentFlags::Readable;
  Rodata.Data.resize(sizeof(uint32_t));
  writeLE<uint32_t>(Rodata.Data.data(), uint32_t(CodeVA | 1));
  Img.Segments.push_back(std::move(Rodata));

  scanDataFuncPointers(Img);

  auto It = std::find_if(Img.Symbols.begin(), Img.Symbols.end(),
                         [](const Symbol &S) { return S.IsFunc; });
  ASSERT_NE(It, Img.Symbols.end());
  EXPECT_EQ(It->Addr, CodeVA);
  EXPECT_EQ(It->Addr & 1u, 0u);
}

TEST(FunctionDiscoveryThumb, IgnoresCodePointersInsideSizedFunctions) {
  BinaryImage Img = makeThumbImage();
  constexpr va_t CodeVA = 0x1000;
  constexpr va_t CaseVA = CodeVA + 4;
  const std::array<uint8_t, 8> Code = {
      0x70, 0x47, 0x00, 0xbf, // bx lr; nop
      0x10, 0xb5, 0x70, 0x47, // push {r4, lr}; bx lr
  };
  Img.Segments.push_back(makeExecutableSegment(CodeVA, Code));

  Symbol Covering = Symbol::makeFunc(CodeVA, Code.size());
  Covering.Name = "covering";
  Img.Symbols.push_back(std::move(Covering));

  Segment Rodata;
  Rodata.VA = 0x2000;
  Rodata.Size = sizeof(uint32_t);
  Rodata.Flags = SegmentFlags::Readable;
  Rodata.Data.resize(sizeof(uint32_t));
  writeLE<uint32_t>(Rodata.Data.data(), uint32_t(CaseVA | 1));
  Img.Segments.push_back(std::move(Rodata));

  scanDataFuncPointers(Img);

  EXPECT_EQ(std::count_if(Img.Symbols.begin(), Img.Symbols.end(),
                          [](const Symbol &S) { return S.Addr == CaseVA; }),
            0u);
}

TEST(FunctionDiscoveryThumb, IgnoresPaddingCandidatesInsideSizedFunctions) {
  BinaryImage Img = makeThumbImage();
  constexpr va_t CodeVA = 0x1000;
  constexpr va_t CaseVA = CodeVA + 4;
  const std::array<uint8_t, 8> Code = {
      0x70, 0x47, 0x00, 0x00, // bx lr; instruction bytes resembling padding
      0x10, 0xb5, 0x70, 0x47, // switch case resembling a function prologue
  };
  Img.Segments.push_back(makeExecutableSegment(CodeVA, Code));

  Symbol Covering = Symbol::makeFunc(CodeVA, Code.size());
  Covering.Name = "covering";
  Img.Symbols.push_back(std::move(Covering));

  scanPaddingBoundaries(Img);

  EXPECT_EQ(std::count_if(Img.Symbols.begin(), Img.Symbols.end(),
                          [](const Symbol &S) { return S.Addr == CaseVA; }),
            0u);
}

TEST(FunctionDiscoveryARM,
     ConditionalNoReturnCallDoesNotTerminateCandidateVerification) {
  constexpr va_t EntryVA = 0x1000;
  constexpr va_t CandidateVA = 0x1100;
  constexpr va_t AbortVA = 0x1300;

  BinaryImage Img;
  Img.Arch = Arch::ARM;
  Img.Mode = InstructionMode::Default;
  Img.Format = BinaryFormat::ELF;
  Img.Bits = Bitness::Bits32;
  Img.Base = EntryVA;
  Img.Entry = EntryVA;

  std::vector<uint8_t> Code(AbortVA - EntryVA + sizeof(uint32_t));
  for (size_t Off = 0; Off < Code.size(); Off += sizeof(uint32_t))
    writeLE<uint32_t>(Code.data() + Off, 0xE1A00000u); // nop
  writeLE<uint32_t>(Code.data(), 0xEB00003Eu);         // bl CandidateVA
  writeLE<uint32_t>(Code.data() + 4, 0xE12FFF1Eu);     // bx lr
  writeLE<uint32_t>(Code.data() + (CandidateVA - EntryVA),
                    0x0B00007Eu); // bleq AbortVA
  writeLE<uint32_t>(Code.data() + (AbortVA - EntryVA),
                    0xE12FFF1Eu); // bx lr
  Img.Segments.push_back(makeExecutableSegment(EntryVA, Code));

  Symbol Main = Symbol::makeFunc(EntryVA, 8);
  Main.Name = "main";
  Img.Symbols.push_back(std::move(Main));
  Symbol Abort = Symbol::makeFunc(AbortVA, sizeof(uint32_t));
  Abort.Name = "abort";
  Img.Symbols.push_back(std::move(Abort));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::ARM, InstructionMode::Default));
  FuncDetector Detector;
  auto Functions = Detector.detect(Img, Dec);

  EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                          [](const auto &F) { return F.first == CandidateVA; }),
            0u);
}

TEST(FunctionDiscoveryARM, PreservesVerifiedMachODirectCallInsideBroadRange) {
  constexpr va_t ImageVA = 0x1000;
  constexpr va_t HelperVA = ImageVA + 0x10;
  constexpr va_t InvalidVA = ImageVA + 0x18;

  BinaryImage Img;
  Img.Arch = Arch::ARM;
  Img.Mode = InstructionMode::Default;
  Img.Format = BinaryFormat::MachO;
  Img.Bits = Bitness::Bits32;
  Img.Base = ImageVA;
  Img.Entry = ImageVA;

  std::vector<uint8_t> Code(0x1a, 0);
  writeLE<uint32_t>(Code.data(), 0xEB000002u);      // bl HelperVA
  writeLE<uint32_t>(Code.data() + 4, 0xEB000003u);  // bl InvalidVA
  writeLE<uint32_t>(Code.data() + 8, 0xE12FFF1Eu);  // bx lr
  writeLE<uint32_t>(Code.data() + 12, 0xE1A00000u); // nop
  writeLE<uint32_t>(Code.data() + 16, 0xE3A0002Au); // mov r0, #42
  writeLE<uint32_t>(Code.data() + 20, 0xE12FFF1Eu); // bx lr
  Code[24] = 0xff;                                  // truncated ARM instruction
  Code[25] = 0xff;
  Img.Segments.push_back(makeExecutableSegment(ImageVA, Code));

  Symbol Covering = Symbol::makeFunc(ImageVA, Code.size());
  Covering.Name = "_main";
  Img.Symbols.push_back(std::move(Covering));
  Img.Exports.push_back({"_main", 0, ImageVA});
  Img.KnownCodeRanges.emplace_back(ImageVA, ImageVA + Code.size());
  Img.ARMCodeModeEntries.emplace(ImageVA, InstructionMode::ARM);
  if (llvm::Error Err = discoverARMReachableModes(Img))
    FAIL() << llvm::toString(std::move(Err));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::ARM, InstructionMode::Default));
  FuncDetector Detector;
  auto Functions = Detector.detect(Img, Dec);

  EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                          [](const auto &F) { return F.first == ImageVA; }),
            1u);
  EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                          [](const auto &F) { return F.first == HelperVA; }),
            1u);
  EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                          [](const auto &F) { return F.first == InvalidVA; }),
            0u);
}

// A code pointer's bit 0 is the instruction set `blx` enters.  One the
// runtime calls states either set; a stored one only Thumb, since an even
// address may be data.  A pointer that contradicts other evidence states
// nothing, and the runtime's own pointers say so in a load diagnostic.
TEST(FunctionDiscoveryThumb, CodePointersStateTheModeOfWhatTheyAddress) {
  BinaryImage Img;
  Img.Arch = Arch::ARM;
  Img.Bits = Bitness::Bits32;
  Img.Base = 0x1000;
  const std::array<uint8_t, 12> Code = {
      0x01, 0x20, 0x70, 0x47, // 0x1000: movs r0, #1; bx lr
      0x1e, 0xff, 0x2f, 0xe1, // 0x1004: bx lr
      0x1e, 0xff, 0x2f, 0xe1, // 0x1008: bx lr
  };
  Img.Segments.push_back(makeExecutableSegment(0x1000, Code));
  Section Text;
  Text.Name = ".text";
  Text.VA = 0x1000;
  Text.Size = Code.size();
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Code.begin(), Code.end());
  Img.Sections.push_back(Text);
  const auto ModeAt = [&](va_t Address) -> std::optional<InstructionMode> {
    const auto It = Img.ARMCodeModeEntries.find(Address);
    if (It == Img.ARMCodeModeEntries.end())
      return std::nullopt;
    return It->second;
  };

  recordARMCodePointerMode(Img, 0x1001, ARMCodePointerUse::Stored);
  EXPECT_EQ(ModeAt(0x1000), InstructionMode::Thumb);
  recordARMCodePointerMode(Img, 0x1004, ARMCodePointerUse::Stored);
  EXPECT_EQ(ModeAt(0x1004), std::nullopt);
  recordARMCodePointerMode(Img, 0x1004, ARMCodePointerUse::Called);
  EXPECT_EQ(ModeAt(0x1004), InstructionMode::ARM);
  // Outside the code, a pointer is no code pointer.
  recordARMCodePointerMode(Img, 0x2001, ARMCodePointerUse::Called);
  EXPECT_EQ(ModeAt(0x2000), std::nullopt);
  EXPECT_TRUE(Img.LoadDiagnostics.empty());

  // Contradictions keep the entry as it was.
  recordARMCodePointerMode(Img, 0x1005, ARMCodePointerUse::Stored);
  EXPECT_TRUE(Img.LoadDiagnostics.empty());
  recordARMCodePointerMode(Img, 0x1005, ARMCodePointerUse::Called);
  EXPECT_EQ(ModeAt(0x1004), InstructionMode::ARM);
  ASSERT_EQ(Img.LoadDiagnostics.size(), 1u);
  EXPECT_EQ(Img.LoadDiagnostics.back().Code, "elf.arm_code_pointer_mode");
  // `blx` to an ARM address with bit 1 set is unpredictable.
  recordARMCodePointerMode(Img, 0x1002, ARMCodePointerUse::Called);
  EXPECT_EQ(ModeAt(0x1002), std::nullopt);
  EXPECT_EQ(Img.LoadDiagnostics.size(), 2u);
  // Mapping symbols already decide what they cover.
  Img.ARMCodeRegions.push_back({0x1008, 0x100c, ARMCodeRegionKind::ARM});
  recordARMCodePointerMode(Img, 0x1008, ARMCodePointerUse::Called);
  EXPECT_EQ(ModeAt(0x1008), std::nullopt);
  recordARMCodePointerMode(Img, 0x1009, ARMCodePointerUse::Called);
  EXPECT_EQ(ModeAt(0x1008), std::nullopt);
  EXPECT_EQ(Img.LoadDiagnostics.size(), 3u);

  // Without a section table read-only data can share the executable
  // segment, so a stored odd address there may be a string's.
  Img.Sections.clear();
  Img.ARMCodeModeEntries.clear();
  recordARMCodePointerMode(Img, 0x1001, ARMCodePointerUse::Stored);
  EXPECT_EQ(ModeAt(0x1000), std::nullopt);
  recordARMCodePointerMode(Img, 0x1001, ARMCodePointerUse::Called);
  EXPECT_EQ(ModeAt(0x1000), InstructionMode::Thumb);
}

// A32's PC reads two words ahead. The unconditional branch takes the
// default path and the checked index selects an address or a branch.
using IndexedARMCode = std::array<uint32_t, 14>;

IndexedARMCode indexedARMCode(bool Branches) {
  return {0xe3510002, // cmp r1, #2
          Branches ? 0x908ff101u
                   : 0x979ff101u,           // addls or ldrls pc, pc + r1 * 4
          0xea000006,                       // b default
          Branches ? 0xea000001u : 0x1018u, // case 0
          Branches ? 0xea000003u : 0x1024u, // case 1
          Branches ? 0xea000002u : 0x1024u, // case 2
          0xe92d4010,                       // push {r4, lr}
          0xeb000003,                       // bl 0x1030
          0xe8bd8010,                       // pop {r4, pc}
          0xe12fff1e,                       // bx lr
          0xe3a00003,
          0xe12fff1e, // default: mov r0, #3; bx lr
          0xe3a0002a,
          0xe12fff1e}; // callee: mov r0, #42; bx lr
}

BinaryImage indexedARMImage(llvm::ArrayRef<uint32_t> Code) {
  BinaryImage Img;
  Img.Arch = Arch::ARM;
  Img.Bits = Bitness::Bits32;
  Img.Format = BinaryFormat::ELF;
  Img.LoadsAtLinkAddress = true;
  Img.Entry = Img.Base = 0x1000;
  std::vector<uint8_t> Bytes(Code.size() * sizeof(uint32_t));
  for (size_t I = 0; I < Code.size(); ++I)
    writeLE<uint32_t>(&Bytes[I * sizeof(uint32_t)], Code[I]);
  Img.Segments.push_back(makeExecutableSegment(Img.Base, Bytes));
  Img.Segments.back().FileSz = Bytes.size();
  Img.ARMCodeModeEntries.emplace(Img.Base, InstructionMode::ARM);
  return Img;
}

TEST(FunctionDiscoveryARM, IndexedARMTransfersReachTheCallsWithinCases) {
  for (bool Branches : {false, true}) {
    SCOPED_TRACE(Branches);
    for (bool WithSection : {false, true}) {
      SCOPED_TRACE(WithSection);
      auto Img = indexedARMImage(indexedARMCode(Branches));
      if (WithSection) {
        auto &Text = Img.Sections.emplace_back();
        const auto &Seg = Img.Segments.front();
        Text.Name = ".text";
        Text.VA = Seg.VA;
        Text.Flags = Seg.Flags;
        Text.Size = Text.FileSz = Seg.Size;
        Text.Data = Seg.Data;
      }
      ARMModeDiscovery Discovery(Img);
      if (llvm::Error Err = Discovery.discover())
        FAIL() << llvm::toString(std::move(Err));
      for (va_t At : {0x1018, 0x1024, 0x1028, 0x1030})
        EXPECT_EQ(Img.instructionModeAt(At), InstructionMode::ARM) << At;
      for (va_t At : {0x100c, 0x1010, 0x1014})
        EXPECT_EQ(Img.instructionModeAt(At).has_value(), Branches) << At;
      Decoder Dec;
      ASSERT_TRUE(Dec.init(Img));
      const auto Functions = FuncDetector().detect(Img, Dec);
      EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                              [](const auto &F) { return F.first == 0x1030; }),
                1);
    }
  }
}

TEST(FunctionDiscoveryARM, IndexedARMTransfersNeedTheGuardAndEverySlot) {
  for (bool Branches : {false, true}) {
    SCOPED_TRACE(Branches);
    auto Check = [](const char *Name, BinaryImage Img) {
      SCOPED_TRACE(Name);
      ARMModeDiscovery Discovery(Img);
      if (llvm::Error Err = Discovery.discover())
        FAIL() << llvm::toString(std::move(Err));
      EXPECT_FALSE(Img.instructionModeAt(0x1018));
      EXPECT_FALSE(Img.instructionModeAt(0x1030));
    };
    auto Change = [&](unsigned Word, uint32_t Value) {
      SCOPED_TRACE(Value);
      auto Code = indexedARMCode(Branches);
      Code[Word] = Value;
      Check("changed instruction or slot", indexedARMImage(Code));
    };
    Change(0, 0xe3520002);                         // cmp r2, #2
    Change(0, 0x13510002);                         // cmpne r1, #2
    Change(1, Branches ? 0x908ff081 : 0x979ff081); // lsl #1
    Change(1, Branches ? 0x808ff101 : 0x879ff101); // hi instead of ls
    Change(1, Branches ? 0x908ff211 : 0x971ff101); // register shift or subtract
    if (Branches) {
      // A conditional default also reaches the first slot by fallthrough.
      // Only an inferred table could reach the call in the second slot.
      auto Conditional = indexedARMCode(true);
      Conditional[2] = 0x1a000006; // bne default
      Conditional[3] = 0xea000004; // b 0x1024
      Conditional[4] = 0xea000000; // b 0x1018
      Check("conditional default", indexedARMImage(Conditional));
    } else {
      // Word 0x4770 is also a Thumb bx lr. This exact entry must survive
      // even when the word names a mapped ARM instruction.
      auto Both = indexedARMCode(false);
      Both[5] = 0x4770;
      auto Entry = indexedARMImage(Both);
      auto &Seg = Entry.Segments.front();
      Seg.Size = 0x4774 - Seg.VA;
      Seg.Data.resize(Seg.Size);
      writeLE<uint32_t>(&Seg.Data[0x4770 - Seg.VA], 0xe12fff1e);
      Entry.ARMCodeModeEntries.emplace(0x1014, InstructionMode::Thumb);
      Check("code entry in literal pool", std::move(Entry));
    }
    Change(2, 0xe12fff1e);                     // bx lr, no default branch
    Change(5, Branches ? 0xe1a00000 : 0x1022); // nop or misaligned
    Change(5, Branches ? 0xeb000001 : 0x1021); // call or Thumb tag
    Change(5, Branches ? 0xeafffffc : 0x100c); // back into the table
    auto Writable = indexedARMImage(indexedARMCode(Branches));
    Writable.Segments.front().Flags = SegmentFlags::Readable |
                                      SegmentFlags::Writable |
                                      SegmentFlags::Executable;
    Check("Writable", std::move(Writable));
    auto Moved = indexedARMImage(indexedARMCode(Branches));
    Moved.CodePtrRelocSlots.insert(0x1014);
    Check("Moved", std::move(Moved));
    auto Runtime = indexedARMImage(indexedARMCode(Branches));
    Runtime.RuntimeCallablePointerSlots.push_back(
        {0x1014, RuntimeCallablePointerSlotKind::ELFLazyResolver});
    Check("Runtime", std::move(Runtime));
    auto Unlinked = indexedARMImage(indexedARMCode(Branches));
    Unlinked.IsRelocatable = true;
    Check("Unlinked", std::move(Unlinked));
    auto Short = indexedARMImage(indexedARMCode(Branches));
    Short.Segments.front().Data.resize(0x16);
    Check("Short", std::move(Short));
    auto OtherMode = indexedARMCode(Branches);
    OtherMode[9] = 0xbf004770; // Thumb bx lr, nop
    auto Thumb = indexedARMImage(OtherMode);
    Thumb.ARMCodeModeEntries.emplace(0x1024, InstructionMode::Thumb);
    Check("Thumb", std::move(Thumb));
  }
}

TEST(FunctionDiscoveryARM, IndexedCasesUseOnlyTheTakenPath) {
  for (bool Branches : {false, true}) {
    SCOPED_TRACE(Branches);
    auto Img = indexedARMImage(indexedARMCode(Branches));
    ARMModeDiscovery Discovery(Img);
    if (llvm::Error Err = Discovery.discover())
      FAIL() << llvm::toString(std::move(Err));
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Img));
    const auto F = CFGBuilder().build(Img, Dec, Img.Entry);
    ASSERT_TRUE(F.DecodeFailureAddresses.empty());
    ASSERT_EQ(F.JumpTables.size(), 1u);
    const auto &Table = F.JumpTables.front();
    EXPECT_EQ(Table.InsnAddr, 0x1004u);
    EXPECT_FALSE(Table.ValueDispatch);
    EXPECT_EQ(Table.Targets, Branches
                                 ? std::vector<va_t>({0x100c, 0x1010, 0x1014})
                                 : std::vector<va_t>({0x1018, 0x1024, 0x1024}));
    EXPECT_EQ(Table.CaseLabels, std::vector<int64_t>({0, 1, 2}));
    ASSERT_EQ(Table.SelectorUseRefs.size(), 1u);
    EXPECT_EQ(Table.SelectorUseRefs.front().ExpectedOpcode, NdOp::INT_LEFT);
    EXPECT_EQ(Table.SelectorUseRefs.front().InputNo, 0);
    EXPECT_TRUE(Table.IndexDomainAuthenticated);
    EXPECT_TRUE(Table.StorageRanges.empty());
    EXPECT_TRUE(
        std::any_of(F.Blocks.begin(), F.Blocks.end(),
                    [](const auto &B) { return B.StartAddr == 0x1008; }));
    EXPECT_TRUE(
        std::any_of(F.Blocks.begin(), F.Blocks.end(),
                    [](const auto &B) { return B.StartAddr == 0x1028; }));
  }
}

TEST(FunctionDiscoveryARM, AddressSlotsKeepEveryIndexEvenWithOneDestination) {
  auto Code = indexedARMCode(false);
  Code[3] = Code[4];
  auto Img = indexedARMImage(Code);
  Img.Mode = InstructionMode::ARM;
  Img.Symbols.push_back(Symbol::makeFunc(Img.Entry, 0x30));
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Img));
  const auto F = CFGBuilder().build(Img, Dec, Img.Entry);
  ASSERT_TRUE(F.DecodeFailureAddresses.empty());
  ASSERT_EQ(F.JumpTables.size(), 1u);
  const auto &Table = F.JumpTables.front();
  EXPECT_EQ(Table.Targets, std::vector<va_t>({0x1024, 0x1024, 0x1024}));
  EXPECT_EQ(Table.CaseLabels, std::vector<int64_t>({0, 1, 2}));
  EXPECT_EQ(Table.SelectorUseRefs.size(), 1u);
  EXPECT_TRUE(Table.IndexDomainAuthenticated);
}

TEST(FunctionDiscoveryARM, AddressSlotsRespectIndependentFunctionEntries) {
  for (bool Guess : {false, true}) {
    SCOPED_TRACE(Guess);
    auto Img = indexedARMImage(indexedARMCode(false));
    Img.Mode = InstructionMode::ARM;
    auto &Symbol = Img.Symbols.emplace_back();
    Symbol.Addr = 0x1018;
    Symbol.IsFunc = true;
    Symbol.IsBoundaryGuess = Guess;
    Symbol.Name = Guess ? "sub_1018" : "another_function";
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Img));
    const auto F = CFGBuilder().build(Img, Dec, Img.Entry);
    EXPECT_EQ(F.JumpTables.size(), Guess ? 1u : 0u);
    EXPECT_TRUE(F.ValueDispatches.empty());
  }
}

TEST(FunctionDiscoveryARM, ABypassWithdrawsTheIndexedTargets) {
  for (bool Branches : {false, true}) {
    SCOPED_TRACE(Branches);
    for (bool FromCase : {false, true}) {
      SCOPED_TRACE(FromCase);
      auto Code = indexedARMCode(Branches);
      if (FromCase)
        Code[9] = 0xeafffff6; // b 0x1004 from a newly discovered case
      auto Img = indexedARMImage(Code);
      Img.Mode = InstructionMode::ARM;
      if (!FromCase) {
        auto &Seg = Img.Segments.front();
        Seg.VA -= sizeof(uint32_t);
        Seg.Size += sizeof(uint32_t);
        Seg.Data.insert(Seg.Data.begin(), sizeof(uint32_t), 0);
        writeLE<uint32_t>(Seg.Data.data(), 0x1a000000); // bne 0x1004
        Img.Entry = Img.Base = Seg.VA;
        Img.ARMCodeModeEntries.emplace(Img.Entry, InstructionMode::ARM);
      }
      Decoder Dec;
      ASSERT_TRUE(Dec.init(Img));
      const auto F = CFGBuilder().build(Img, Dec, Img.Entry);
      EXPECT_TRUE(F.JumpTables.empty());
      EXPECT_TRUE(F.ValueDispatches.empty());
    }
  }
}

TEST(FunctionDiscoveryARM, IndexedARMTransfersRejectOverlappingRelocations) {
  for (bool Branches : {false, true}) {
    for (va_t At : {0xffd, 0x1004, 0x1008, 0x1014}) {
      SCOPED_TRACE(At);
      auto Img = indexedARMImage(indexedARMCode(Branches));
      Img.Mode = InstructionMode::ARM;
      Img.Relocations.emplace_back().Address = At;
      Decoder Dec;
      ASSERT_TRUE(Dec.init(Img));
      auto F = CFGBuilder().build(Img, Dec, Img.Entry);
      EXPECT_TRUE(F.JumpTables.empty());
      EXPECT_TRUE(F.ValueDispatches.empty());
    }
  }
}

// A byte at the index counts A32 instructions from the PC of the ADD.
// The table base can be formed on either side of the range check.
using ByteARMCode = std::array<uint32_t, 17>;

ByteARMCode byteARMCode(bool Before, bool Literal) {
  ByteARMCode Code = {0xe1a01000, // mov r1, r0
                      0xe3510002, // cmp r1, #2
                      0x8a000008, // bhi default
                      Literal ? 0xe59f202cu
                              : 0xe28f2004u, // ldr r2, pointer or adr r2, table
                      0xe7d21001,            // ldrb r1, [r2, r1]
                      0xe08ff101,            // add pc, pc, r1, lsl #2
                      0x00030300,            // 0, 3, 3, padding
                      0xe92d4010,            // push {r4, lr}
                      0xeb000004,            // bl 0x1038
                      0xe8bd8010,            // pop {r4, pc}
                      0xe2800014,            // add r0, r0, #20
                      0xe12fff1e,            // bx lr
                      0xe3a00003,            // default
                      0xe12fff1e,
                      0xe3a0002a, // hidden
                      0xe12fff1e,
                      0x1018}; // pointer
  if (Before) {
    Code[1] = Literal ? 0xe59f2034 : 0xe28f200c;
    Code[2] = 0xe3510002;
    Code[3] = 0x8a000007;
  }
  return Code;
}

TEST(FunctionDiscoveryARM, WordScaledByteTablesExposeTheCaseOnlyCall) {
  for (bool Before : {false, true}) {
    SCOPED_TRACE(Before);
    for (bool Literal : {false, true}) {
      SCOPED_TRACE(Literal);
      auto Img = indexedARMImage(byteARMCode(Before, Literal));
      ARMModeDiscovery Discovery(Img);
      if (llvm::Error Err = Discovery.discover())
        FAIL() << llvm::toString(std::move(Err));
      EXPECT_FALSE(Img.instructionModeAt(0x1018));
      for (va_t At : {0x101c, 0x1028, 0x1030, 0x1038})
        EXPECT_EQ(Img.instructionModeAt(At), InstructionMode::ARM) << At;
      Decoder Dec;
      ASSERT_TRUE(Dec.init(Img));
      const auto Functions = FuncDetector().detect(Img, Dec);
      EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                              [](const auto &F) { return F.first == 0x1038; }),
                1);
    }
  }
}

TEST(FunctionDiscoveryARM, PaddingCannotSplitTheFirstCaseFromItsTable) {
  auto Check = [](BinaryImage Img, va_t Case, bool Entry) {
    ARMModeDiscovery Discovery(Img);
    if (llvm::Error Err = Discovery.discover())
      FAIL() << llvm::toString(std::move(Err));
    scanPaddingBoundaries(Img);
    if (llvm::Error Err = Discovery.followLandingPads())
      FAIL() << llvm::toString(std::move(Err));
    EXPECT_EQ(
        std::any_of(Img.Symbols.begin(), Img.Symbols.end(),
                    [&](const auto &S) { return S.IsFunc && S.Addr == Case; }),
        Entry);
  };
  auto Code = indexedARMCode(false);
  Check(indexedARMImage(Code), 0x1018, false);
  Check(indexedARMImage(byteARMCode(false, true)), 0x101c, false);

  // A sized symbol or a separate call is independent evidence even
  // when the same prologue is an entry in the jump table.
  auto Named = indexedARMImage(Code);
  Named.Symbols.push_back(Symbol::makeFunc(0x1018, 12));
  Check(std::move(Named), 0x1018, true);
  Code[10] = 0xebfffffa; // bl 0x1018 from the default arm
  Check(indexedARMImage(Code), 0x1018, true);
  // A real prologue after a table, but not selected by any slot.
  Code = indexedARMCode(false);
  Code[3] = 0x1024;
  Check(indexedARMImage(Code), 0x1018, true);
}

TEST(FunctionDiscoveryARM, SlidingImagesKeepOnlyRelativeInlineTables) {
  auto Check = [](BinaryImage Img, va_t Case, bool Relative) {
    Img.LoadsAtLinkAddress = false;
    ARMModeDiscovery Discovery(Img);
    if (llvm::Error Err = Discovery.discover())
      FAIL() << llvm::toString(std::move(Err));
    EXPECT_EQ(Img.instructionModeAt(Case).has_value(), Relative);
  };
  for (bool Relative : {false, true}) {
    SCOPED_TRACE(Relative);
    Check(indexedARMImage(indexedARMCode(Relative)), 0x1018, Relative);
    for (bool Before : {false, true})
      Check(indexedARMImage(byteARMCode(Before, !Relative)), 0x101c, Relative);
  }
}

TEST(FunctionDiscoveryARM, WordScaledByteTablesRequireUnchangedOperands) {
  auto Check = [](BinaryImage Img) {
    ARMModeDiscovery Discovery(Img);
    if (llvm::Error Err = Discovery.discover())
      FAIL() << llvm::toString(std::move(Err));
    EXPECT_FALSE(Img.instructionModeAt(0x101c));
    EXPECT_FALSE(Img.instructionModeAt(0x1038));
  };
  auto Change = [&](unsigned Index, uint32_t Word) {
    SCOPED_TRACE(Word);
    auto Code = byteARMCode(false, false);
    Code[Index] = Word;
    Check(indexedARMImage(Code));
  };
  Change(1, 0xe3500002); // compare a different register
  Change(2, 0x1a000008); // bne does not bound the index
  Change(3, 0xe28f1004); // overwrite the index
  Change(3, 0xe28e2004); // LR is not a known address
  Change(4, 0xe7d21000); // unchecked index
  Change(4, 0xe7d31001); // unknown base
  Change(4, 0xe7d21081); // scaled load
  Change(4, 0x17d21001); // conditional load
  Change(5, 0xe08ff081); // wrong scale
  Change(5, 0xe08ff102); // add the base instead of the byte
  Change(6, 0x00ff0300); // last slot is outside the image
  for (va_t At : {0x1004, 0x1010, 0x1018, 0x101a, 0x103f, 0x1040}) {
    SCOPED_TRACE(At);
    auto Img = indexedARMImage(byteARMCode(false, true));
    Img.Relocations.emplace_back().Address = At;
    Check(std::move(Img));
  }
  auto Short = indexedARMImage(byteARMCode(false, true));
  Short.Segments.front().FileSz -= 1;
  Check(std::move(Short));
  auto Header = indexedARMImage(byteARMCode(false, false));
  auto &ELF = Header.ELFMetadata.emplace();
  ELF.ProgramHeaderFileOffset = 0x1a;
  ELF.ProgramHeaderEntrySize = 32;
  ELF.ProgramHeaders.emplace_back();
  Check(std::move(Header));
  auto Overlap = indexedARMImage(byteARMCode(false, false));
  const uint8_t Other[] = {7};
  Overlap.Segments.push_back(makeExecutableSegment(0x101a, Other));
  Check(std::move(Overlap));
  auto Aliased = byteARMCode(false, false);
  Aliased[6] = 0xea030300; // the word at the byte table also spells a B
  auto Entry = indexedARMImage(Aliased);
  Entry.ARMCodeModeEntries.emplace(0x1018, InstructionMode::ARM);
  Check(std::move(Entry));
  auto Writable = indexedARMImage(byteARMCode(false, false));
  Writable.Segments.front().Flags = SegmentFlags::Readable |
                                    SegmentFlags::Writable |
                                    SegmentFlags::Executable;
  Check(std::move(Writable));
  auto Moved = indexedARMImage(byteARMCode(false, true));
  Moved.CodePtrRelocSlots.insert(0x1040);
  Check(std::move(Moved));
  auto Runtime = indexedARMImage(byteARMCode(true, false));
  Runtime.RuntimeCallablePointerSlots.push_back(
      {0x1018, RuntimeCallablePointerSlotKind::ELFLazyResolver});
  Check(std::move(Runtime));
  auto Unlinked = indexedARMImage(byteARMCode(false, false));
  Unlinked.IsRelocatable = true;
  Check(std::move(Unlinked));
  auto Thumb = indexedARMImage(byteARMCode(true, true));
  Thumb.ARMCodeModeEntries.emplace(0x1028, InstructionMode::Thumb);
  Check(std::move(Thumb));
}

TEST(FunctionDiscoveryThumb, UndefinedAliasesStopReachableModeDiscovery) {
  for (uint8_t Code : {0x00, 0xf9, 0xfe, 0xff}) {
    SCOPED_TRACE(unsigned(Code));
    BinaryImage Img = makeThumbImage();
    Img.Mode = InstructionMode::Default;
    Img.Format = BinaryFormat::ELF;
    const std::array<uint8_t, 6> Bytes = {
        Code, 0xde, // udf #imm8, including __brkdiv0 and trap
        42,   0x20, 0x70, 0x47};
    Img.Segments.push_back(makeExecutableSegment(0x1000, Bytes));
    Img.ARMCodeModeEntries.emplace(0x1000, InstructionMode::Thumb);
    ARMModeDiscovery Discovery(Img);
    if (llvm::Error Err = Discovery.discover())
      FAIL() << llvm::toString(std::move(Err));
    EXPECT_EQ(Discovery.disassembledInstructions(), 1u);
    EXPECT_EQ(Img.instructionModeAt(0x1000), InstructionMode::Thumb);
    EXPECT_EQ(Img.instructionModeAt(0x1002), std::nullopt);
    ASSERT_EQ(Img.ARMReachableCodeRegions.size(), 1u);
    EXPECT_EQ(Img.ARMReachableCodeRegions.front().End, 0x1002u);
  }
}

TEST(FunctionDiscoveryThumb, ATruncatedITDoesNotPredicateAnotherEntry) {
  BinaryImage Img = makeThumbImage();
  Img.Mode = InstructionMode::Default;
  Img.Format = BinaryFormat::ELF;
  const std::array<uint8_t, 4> First = {
      0x1c,
      0xbf, // itt ne
      0x01,
      0x20, // movne r0, #1, no second instruction in the segment
  };
  const std::array<uint8_t, 4> Second = {
      0x70,
      0x47, // bx lr
      0x00,
      0xde, // udf #0, unreachable
  };
  Img.Segments.push_back(makeExecutableSegment(0x1000, First));
  Img.Segments.push_back(makeExecutableSegment(0x2000, Second));
  Img.ARMCodeModeEntries.emplace(0x1000, InstructionMode::Thumb);
  Img.ARMCodeModeEntries.emplace(0x2000, InstructionMode::Thumb);

  ARMModeDiscovery Discovery(Img);
  if (llvm::Error Err = Discovery.discover())
    FAIL() << llvm::toString(std::move(Err));
  EXPECT_EQ(Discovery.disassembledInstructions(), 3u);
  EXPECT_EQ(Img.instructionModeAt(0x2000), InstructionMode::Thumb);
  EXPECT_EQ(Img.instructionModeAt(0x2002), std::nullopt);
}

TEST(FunctionDiscoveryThumb, AnITReturnStillHasAFallthrough) {
  BinaryImage Img = makeThumbImage();
  Img.Mode = InstructionMode::Default;
  Img.Format = BinaryFormat::ELF;
  const std::array<uint8_t, 10> Code = {
      0x1c, 0xbf, // itt ne
      0x01, 0x20, // movne r0, #1
      0x70, 0x47, // bxne lr
      0x70, 0x47, // bx lr
      0x00, 0xde, // udf #0, unreachable
  };
  Img.Segments.push_back(makeExecutableSegment(0x1000, Code));
  Img.ARMCodeModeEntries.emplace(0x1000, InstructionMode::Thumb);

  ARMModeDiscovery Discovery(Img);
  if (llvm::Error Err = Discovery.discover())
    FAIL() << llvm::toString(std::move(Err));
  EXPECT_EQ(Discovery.disassembledInstructions(), 4u);
  EXPECT_EQ(Img.instructionModeAt(0x1006), InstructionMode::Thumb);
  EXPECT_EQ(Img.instructionModeAt(0x1008), std::nullopt);
}

// The passes that decode an image's reachable code repeat when they learn a
// literal or a routine that never returns, and the landing pads of the
// exception tables extend what they decoded.  Neither decodes an instruction
// twice: what an instruction does depends only on its bytes and its mode.
TEST(FunctionDiscoveryThumb, LandingPadsExtendTheDecodeWithoutRepeatingIt) {
  BinaryImage Img;
  Img.Arch = Arch::ARM;
  Img.Bits = Bitness::Bits32;
  Img.Format = BinaryFormat::ELF;
  Img.Base = 0x1000;
  const std::array<uint8_t, 40> Code = {
      0x80, 0xb5,             // 0x1000: push {r7, lr}
      0x00, 0xf0, 0x0d, 0xf8, // 0x1002: bl 0x1020, guarded
      0x00, 0x20,             // 0x1006: movs r0, #0
      0x80, 0xbd,             // 0x1008: pop {r7, pc}
      0x00, 0xbf,             // 0x100a: nop, unreached
      0x01, 0x20,             // 0x100c: movs r0, #1, the landing pad
      0x80, 0xbd,             // 0x100e: pop {r7, pc}
      0x01, 0x48,             // 0x1010: ldr r0, [pc, #4]
      0x00, 0xf0, 0x07, 0xf8, // 0x1012: bl 0x1024
      0x00, 0xbf,             // 0x1016: nop, after a call that never returns
      0x78, 0x56, 0x34, 0x12, // 0x1018: the literal
      0x00, 0xbf, 0x00, 0xbf, // 0x101c: padding
      0x70, 0x47,             // 0x1020: bx lr
      0x00, 0xbf,             // 0x1022: padding
      0x00, 0xde,             // 0x1024: udf #0
      0x00, 0xbf,             // 0x1026: padding
  };
  Img.Segments.push_back(makeExecutableSegment(0x1000, Code));
  Section Text;
  Text.Name = ".text";
  Text.VA = 0x1000;
  Text.Size = Code.size();
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Code.begin(), Code.end());
  Img.Sections.push_back(Text);
  Img.ARMCodeModeEntries.emplace(0x1000, InstructionMode::Thumb);
  Img.ARMCodeModeEntries.emplace(0x1010, InstructionMode::Thumb);

  ARMModeDiscovery Discovery(Img);
  if (llvm::Error Err = Discovery.discover())
    FAIL() << llvm::toString(std::move(Err));
  // The first pass followed the call to 0x1024 and stopped at the literal.
  // Once it proved 0x1024 never returns, the next pass stopped at the call.
  EXPECT_EQ(Img.instructionModeAt(0x1012), InstructionMode::Thumb);
  EXPECT_EQ(Img.instructionModeAt(0x1016), std::nullopt);
  EXPECT_EQ(Img.instructionModeAt(0x100c), std::nullopt);
  EXPECT_EQ(Discovery.disassembledInstructions(), 9u);

  ExceptionFunction Function;
  Function.Itanium.emplace();
  ItaniumCallSite Site;
  Site.GuardedRange = {0x1002, 0x1006};
  Site.LandingPadVA = 0x100c;
  Function.Itanium->CallSites.push_back(Site);
  Img.ExceptionMetadata.Functions.push_back(std::move(Function));
  if (llvm::Error Err = Discovery.followLandingPads())
    FAIL() << llvm::toString(std::move(Err));
  EXPECT_EQ(Img.instructionModeAt(0x100c), InstructionMode::Thumb);
  EXPECT_EQ(Img.instructionModeAt(0x100e), InstructionMode::Thumb);
  EXPECT_EQ(Img.instructionModeAt(0x100a), std::nullopt);
  EXPECT_EQ(Img.instructionModeAt(0x1016), std::nullopt);
  EXPECT_EQ(Discovery.disassembledInstructions(), 11u);
  const std::vector<ARMCodeRegion> Expected = {
      {0x1000, 0x100a, ARMCodeRegionKind::Thumb},
      {0x100c, 0x1016, ARMCodeRegionKind::Thumb},
      {0x1020, 0x1022, ARMCodeRegionKind::Thumb},
      {0x1024, 0x1026, ARMCodeRegionKind::Thumb},
  };
  ASSERT_EQ(Img.ARMReachableCodeRegions.size(), Expected.size());
  for (size_t Index = 0; Index < Expected.size(); ++Index) {
    SCOPED_TRACE(Index);
    EXPECT_EQ(Img.ARMReachableCodeRegions[Index].Start, Expected[Index].Start);
    EXPECT_EQ(Img.ARMReachableCodeRegions[Index].End, Expected[Index].End);
    EXPECT_EQ(Img.ARMReachableCodeRegions[Index].Kind, Expected[Index].Kind);
  }
}

TEST(FunctionDiscoveryThumb, NormalizesOnlyFunctionSymbols) {
  std::vector<uint8_t> Bytes = readFixture("test_patch_coff_arm.obj");
  if (Bytes.empty())
    GTEST_SKIP() << "ARM32 COFF fixture not built";
  auto Obj = createCOFFObject(Bytes);
  ASSERT_NE(Obj, nullptr);

  std::optional<va_t> ExpectedFunctionAddr;
  std::optional<va_t> ExpectedDataAddr;
  const char *FileBegin = Obj->getData().data();
  for (const llvm::object::SymbolRef &SymRef : Obj->symbols()) {
    llvm::object::COFFSymbolRef Sym = Obj->getCOFFSymbol(SymRef);
    auto NameOrErr = Obj->getSymbolName(Sym);
    ASSERT_TRUE(static_cast<bool>(NameOrErr))
        << llvm::toString(NameOrErr.takeError());
    if (*NameOrErr != "pe_stacky" && *NameOrErr != "g_result")
      continue;

    const char *Raw = static_cast<const char *>(Sym.getRawPtr());
    ASSERT_GE(Raw, FileBegin);
    size_t SymOff = static_cast<size_t>(Raw - FileBegin);
    size_t ValueOff =
        SymOff + offsetof(llvm::object::coff_symbol_generic, Value);
    ASSERT_TRUE(rangeInBounds(ValueOff, sizeof(uint32_t), Bytes.size()));
    uint32_t OddValue = Sym.getValue() | 1u;
    writeLE<uint32_t>(Bytes.data() + ValueOff, OddValue);

    va_t Addr = OddValue;
    if (Sym.getSectionNumber() > 0) {
      auto SecOrErr = Obj->getSection(Sym.getSectionNumber());
      ASSERT_TRUE(static_cast<bool>(SecOrErr))
          << llvm::toString(SecOrErr.takeError());
      Addr += (*SecOrErr)->VirtualAddress;
    }
    if (*NameOrErr == "pe_stacky")
      ExpectedFunctionAddr = clearThumbBit(Addr);
    else
      ExpectedDataAddr = Addr;
  }
  ASSERT_TRUE(ExpectedFunctionAddr.has_value());
  ASSERT_TRUE(ExpectedDataAddr.has_value());
  ASSERT_EQ(*ExpectedFunctionAddr & 1u, 0u);
  ASSERT_EQ(*ExpectedDataAddr & 1u, 1u);

  Obj = createCOFFObject(Bytes);
  ASSERT_NE(Obj, nullptr);
  BinaryImage Img = makeThumbImage();
  coff_loader::parseSymbolTable(*Obj, Img, 0);

  auto Find = [&](llvm::StringRef Name) {
    return std::find_if(Img.Symbols.begin(), Img.Symbols.end(),
                        [&](const Symbol &S) { return S.Name == Name; });
  };
  auto Function = Find("pe_stacky");
  ASSERT_NE(Function, Img.Symbols.end());
  EXPECT_TRUE(Function->IsFunc);
  EXPECT_EQ(Function->Addr, *ExpectedFunctionAddr);

  auto Data = Find("g_result");
  ASSERT_NE(Data, Img.Symbols.end());
  EXPECT_FALSE(Data->IsFunc);
  EXPECT_EQ(Data->Addr, *ExpectedDataAddr);
}

TEST(FunctionDiscoveryThumb, NormalizesTLSCallbackCodePointers) {
  std::vector<uint8_t> Bytes = readFixture("test_patch_coff_arm.exe");
  if (Bytes.empty())
    GTEST_SKIP() << "ARM32 PE fixture not built";
  auto Obj = createCOFFObject(Bytes);
  ASSERT_NE(Obj, nullptr);

  const llvm::object::data_directory *TLSDir =
      Obj->getDataDirectory(llvm::COFF::TLS_TABLE);
  ASSERT_NE(TLSDir, nullptr);
  const char *FileBegin = Obj->getData().data();
  const char *TLSDirPtr = reinterpret_cast<const char *>(TLSDir);
  ASSERT_GE(TLSDirPtr, FileBegin);
  size_t TLSDirOff = static_cast<size_t>(TLSDirPtr - FileBegin);
  ASSERT_TRUE(rangeInBounds(TLSDirOff, sizeof(*TLSDir), Bytes.size()));

  std::optional<size_t> RawTLSOff;
  uint32_t TLSRVA = 0;
  for (const llvm::object::SectionRef &SecRef : Obj->sections()) {
    auto NameOrErr = SecRef.getName();
    ASSERT_TRUE(static_cast<bool>(NameOrErr))
        << llvm::toString(NameOrErr.takeError());
    if (*NameOrErr != section_names::coff::Rdata)
      continue;
    const llvm::object::coff_section *Sec = Obj->getCOFFSection(SecRef);
    ASSERT_NE(Sec, nullptr);
    ASSERT_GE(uint32_t(Sec->VirtualSize),
              sizeof(llvm::object::coff_tls_directory32));
    uint32_t Offset =
        uint32_t(Sec->VirtualSize) - sizeof(llvm::object::coff_tls_directory32);
    ASSERT_LE(uint64_t(Offset) + sizeof(llvm::object::coff_tls_directory32),
              uint64_t(Sec->SizeOfRawData));
    TLSRVA = uint32_t(Sec->VirtualAddress) + Offset;
    RawTLSOff = uint64_t(Sec->PointerToRawData) + Offset;
    break;
  }
  ASSERT_TRUE(RawTLSOff.has_value());
  ASSERT_TRUE(rangeInBounds(
      *RawTLSOff, sizeof(llvm::object::coff_tls_directory32), Bytes.size()));

  constexpr va_t CallbackTableVA = 0x2800;
  std::fill_n(Bytes.data() + *RawTLSOff,
              sizeof(llvm::object::coff_tls_directory32), uint8_t(0));
  writeLE<uint32_t>(
      Bytes.data() + *RawTLSOff +
          offsetof(llvm::object::coff_tls_directory32, AddressOfCallBacks),
      uint32_t(CallbackTableVA));
  writeLE<uint32_t>(
      Bytes.data() + TLSDirOff +
          offsetof(llvm::object::data_directory, RelativeVirtualAddress),
      TLSRVA);
  writeLE<uint32_t>(Bytes.data() + TLSDirOff +
                        offsetof(llvm::object::data_directory, Size),
                    sizeof(llvm::object::coff_tls_directory32));

  Obj = createCOFFObject(Bytes);
  ASSERT_NE(Obj, nullptr);
  BinaryImage Img = makeThumbImage();
  const std::array<uint8_t, 4> CallbackCode = {0x10, 0xb5, 0x70, 0x47};
  Img.Segments.push_back(makeExecutableSegment(0x1000, CallbackCode));
  Segment CallbackTable;
  CallbackTable.VA = CallbackTableVA;
  CallbackTable.Size = 2 * sizeof(uint32_t);
  CallbackTable.Flags = SegmentFlags::Readable;
  CallbackTable.Data.resize(2 * sizeof(uint32_t));
  writeLE<uint32_t>(CallbackTable.Data.data(), 0x1001u);
  writeLE<uint32_t>(CallbackTable.Data.data() + sizeof(uint32_t), 0u);
  Img.Segments.push_back(std::move(CallbackTable));

  coff_loader::parseTLSDirectory(*Obj, Img, 0);

  ASSERT_EQ(Img.Symbols.size(), 1u);
  EXPECT_TRUE(Img.Symbols.front().IsFunc);
  EXPECT_EQ(Img.Symbols.front().Addr, 0x1000u);
  EXPECT_TRUE(Img.isRuntimeFunctionAt(0x1000));
}

TEST(FunctionDiscoveryThumb, RecognizesLldImportThunk) {
  BinaryImage Img = makeThumbImage();
  constexpr va_t ThunkVA = 0x1800;
  constexpr va_t IATAddr = 0x12345678;
  const auto Bytes = makeImportThunk(uint32_t(IATAddr));
  Img.Segments.push_back(makeExecutableSegment(ThunkVA, Bytes));

  Import Imp;
  Imp.Name = "imported";
  Imp.IATAddr = IATAddr;
  Img.Imports.push_back(std::move(Imp));

  scanImportThunks(Img);
  scanImportThunks(Img);

  ASSERT_EQ(Img.Symbols.size(), 1u);
  EXPECT_TRUE(Img.Symbols.front().IsFunc);
  EXPECT_EQ(Img.Symbols.front().Addr, ThunkVA);
  EXPECT_EQ(Img.Symbols.front().Addr & 1u, 0u);
  EXPECT_EQ(Img.Symbols.front().Size, arm::kThumbImportThunkLen);
  ASSERT_EQ(Img.ImportStubIndices.size(), 1u);
  EXPECT_EQ(Img.ImportStubIndices.at(ThunkVA), 0u);
  EXPECT_EQ(Img.findImportAt(ThunkVA), &Img.Imports[0]);
  EXPECT_EQ(Img.Imports[0].IATAddr, IATAddr);
}

TEST(FunctionDiscoveryThumb, RejectsThunkWithDifferentTerminalOpcode) {
  BinaryImage Img = makeThumbImage();
  constexpr va_t IATAddr = 0x12345678;
  auto Bytes = makeImportThunk(uint32_t(IATAddr));
  Bytes[8] ^= 1;
  Img.Segments.push_back(makeExecutableSegment(0x1800, Bytes));

  Import Imp;
  Imp.Name = "imported";
  Imp.IATAddr = IATAddr;
  Img.Imports.push_back(std::move(Imp));

  scanImportThunks(Img);

  EXPECT_TRUE(Img.Symbols.empty());
}

} // namespace

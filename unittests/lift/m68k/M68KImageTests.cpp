//===- M68KImageTests.cpp - 68000 object and cartridge recovery -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Self-contained 68000 images exercise placement, relocation, register
/// preservation, stack parameters and source emission without a cross linker.
//===----------------------------------------------------------------------===//

#include "../../../lib/ir/med/lower/M68K/ELFCalls.h"
#include "../core/SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/ArchSupport.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/IntegerCallArguments.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/M68K/IntegerTrap.h"
#include "neverd/lift/M68K/M68KRegisters.h"
#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/loader/Raw/ISAIdentify.h"
#include "neverd/loader/Raw/RawLoader.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/ObjectYAML/yaml2obj.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

using namespace neverd;
namespace {

llvm::Expected<BinaryImage> loadObject(llvm::StringRef YAML) {
  llvm::SmallVector<char, 0> Storage;
  std::string Diagnostic;
  auto Obj = llvm::yaml::yaml2ObjectFile(
      Storage, YAML, [&](const llvm::Twine &T) { Diagnostic = T.str(); });
  if (!Obj)
    return llvm::createStringError("fixture: %s", Diagnostic.c_str());
  return ELFLoader().loadBuffer(Obj->getMemoryBufferRef());
}

struct Object {
  llvm::StringRef Code = "4eba00004e75"; // JSR (0,PC) ; RTS
  llvm::StringRef Encoding = "ELFDATA2MSB";
  llvm::StringRef Relocation = "R_68K_PC16";
  unsigned Offset = 2;
  int Addend = 0;
  llvm::StringRef Extra;
  bool Data = false;
  llvm::StringRef SymbolType = "STT_NOTYPE";
  llvm::StringRef Symbol = "next";
  llvm::StringRef ExtraSymbols;

  llvm::Expected<BinaryImage> load() const {
    auto YAML =
        llvm::formatv(R"(--- !ELF
FileHeader:
  Class: ELFCLASS32
  Data: {0}
  Type: ET_REL
  Machine: EM_68K
Sections:
  - Name: .text
    Type: SHT_PROGBITS
    Flags: [ SHF_ALLOC, {7} ]
    AddressAlign: 2
    Content: "{1}"
  - Name: .rela.text
    Type: SHT_RELA
    Flags: [ SHF_INFO_LINK ]
    Link: .symtab
    Info: .text
    Relocations:
      - Offset: {2}
        Symbol: {10}
        Type: {3}
        Addend: {4}
{5}
Symbols:
  - Name: loop
    Type: {8}
    Binding: STB_GLOBAL
    Section: .text
    Size: {6}
  - Name: {10}
    Type: {9}
    Binding: STB_GLOBAL
{11}
)",
                      Encoding, Code, Offset, Relocation, Addend, Extra,
                      Code.size() / 2, Data ? "SHF_WRITE" : "SHF_EXECINSTR",
                      Data ? "STT_OBJECT" : "STT_FUNC", SymbolType, Symbol,
                      ExtraSymbols)
            .str();
    return loadObject(YAML);
  }
};

void render(PipelineResult &R, BinaryImage &Img, bool LLVM, std::string &Text) {
  CEmitterOptions Emit;
  Emit.Image = &Img;
  Emit.TheArch = Img.Arch;
  Emit.Format = Img.abiFormat();
  llvm::raw_string_ostream Out(Text);
  if (LLVM) {
    ASSERT_TRUE(R.LlvmModule);
    ASSERT_FALSE(llvm::verifyModule(*R.LlvmModule, &llvm::errs()));
    ASSERT_TRUE(LLVMCEmitter().emit(*R.LlvmModule, Out, Emit));
  } else {
    ASSERT_TRUE(HighCEmitter().emit(R.HighFuncs, Out, Emit));
  }
}

enum class GuardCheck { None, StackOnly, Pointer, Arithmetic };
void verifySource(BinaryImage &Img, va_t Address, unsigned Params,
                  llvm::StringRef Expect, bool RequireImmutable = false,
                  GuardCheck Check = GuardCheck::None,
                  llvm::StringRef Driver = {}) {
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.OnlyFunctionEntries = {Address};
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Ctx;
    auto R = Pipeline().run(Img, Ctx, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.FunctionAudits.size(), 1u);
    ASSERT_TRUE(R.FunctionAudits.front().UnsupportedInstructions.empty());
    ASSERT_EQ(R.MedFuncs.size(), 1u);
    EXPECT_EQ(R.MedFuncs.front().Params.size(), Params);
    if (RequireImmutable)
      EXPECT_TRUE(R.MedFuncs.front().MutableStackParamHomes.empty());
    EXPECT_FALSE(R.MedFuncs.front().ReturnsNoValue);
    std::string Text;
    ASSERT_NO_FATAL_FAILURE(render(R, Img, LLVM, Text));
    EXPECT_NE(Text.find(Expect.str()), std::string::npos) << Text;
    EXPECT_EQ(Text.find("neverd.not-decompiled"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("no recovered semantics"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("neverd_m68k_load_field_byte"), std::string::npos)
        << Text;
    EXPECT_EQ(Text.find("neverd_m68k_store_field_byte"), std::string::npos)
        << Text;
    EXPECT_EQ(Text.find("__builtin_trap") != std::string::npos,
              Check == GuardCheck::Pointer || Check == GuardCheck::Arithmetic)
        << Text;
    if (Check != GuardCheck::None) {
      EXPECT_EQ(Text.find("stack_storage"), std::string::npos) << Text;
      EXPECT_EQ(Text.find("frame_base"), std::string::npos) << Text;
    }
    // The callees in these examples return one word. A 64-bit shift
    // elsewhere can be part of a memory bit-field operation.
    for (const auto &Block : R.MedFuncs.front().Blocks)
      for (const auto &Op : Block.Ops)
        if (!Op.Dead &&
            (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL))
          EXPECT_EQ(Op.Output.Size,
                    getTargetRegInfo(Img.Arch).integerReturnWordBytes())
              << Text;
    EXPECT_EQ(Text.find("(uint32_t)((uint64_t)(uintptr_t)"), std::string::npos)
        << Text;
    if (!Driver.empty()) {
      const auto Program = Text + "\n#define SUBJECT " +
                           R.MedFuncs.front().Name + "\n" + Driver.str();
      source_call_execution_test::compileAndRun(Program, {"-O2"});
    }
  }
}

TEST(M68KObject, DirectTransfersUseTheExtensionPC) {
  for (auto Kind : {"R_68K_PC16", "R_68K_PLT16"}) {
    SCOPED_TRACE(Kind);
    Object File;
    File.Relocation = Kind;
    auto Img = File.load();
    ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
    EXPECT_EQ(Img->Arch, Arch::M68K);
    EXPECT_FALSE(archLittleEndian(Img->Arch));
    const auto *Text = Img->getSegmentFor(0);
    ASSERT_NE(Text, nullptr);
    ASSERT_GE(Text->Data.size(), 4u);
    const auto Offset = llvm::support::endian::read16be(Text->Data.data() + 2);
    EXPECT_NE(Img->findImportAt(2 + Offset), nullptr);
    ASSERT_NE(Img->findImport("next"), nullptr);
  }
}

Object picObject() {
  Object File;
  // Save A5, load the GOT, push the two arguments, load a cell into A0,
  // JSR (A0), release arguments, restore A5, return.
  File.Code = "2f0d4bfa00002f2f000c2f2f000c206d00004e90508f2a5f4e75";
  File.Offset = 16;
  File.Symbol = "__mulsi3";
  File.Relocation = "R_68K_GOTOFF16";
  File.Extra = "      - { Offset: 4, Symbol: _GLOBAL_OFFSET_TABLE_, Type: "
               "R_68K_GOTPCREL16 }";
  File.ExtraSymbols =
      "  - { Name: _GLOBAL_OFFSET_TABLE_, Binding: STB_GLOBAL }";
  return File;
}

TEST(M68KObject, ImmutableGOTCallKeepsTheImportNameAndStackArguments) {
  auto Img = picObject().load();
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  const auto *Text = Img->readVA(0, 18);
  ASSERT_NE(Text, nullptr);
  const auto Base = 4u + llvm::support::endian::read16be(Text + 4);
  const auto Slot = Base + llvm::support::endian::read16be(Text + 16);
  const auto *Cell = Img->readVA(Slot, 4);
  ASSERT_NE(Cell, nullptr);
  const auto Function = llvm::support::endian::read32be(Cell);
  ASSERT_TRUE(Img->ObjectExternFunctionEntries.count(Function));
  EXPECT_EQ(Img->findImport("_GLOBAL_OFFSET_TABLE_"), nullptr);
  verifySource(*Img, 0, 2, "__mulsi3(arg0, arg1)");
  MedCallTarget Target{Slot, true, 0, ConstantAddressProvenance::DataAddress};
  ASSERT_TRUE(m68k::immutableImportSlot(*Img, Target));
  Target.Provenance = ConstantAddressProvenance::Unknown;
  EXPECT_FALSE(m68k::immutableImportSlot(*Img, Target));
  Target.Provenance = ConstantAddressProvenance::DataAddress;
  auto &Binding = Img->ImportStorageSlots.at(Slot);
  Binding.Addend = 2;
  EXPECT_FALSE(m68k::immutableImportSlot(*Img, Target));
  Binding.Addend = 0;
  Img->ConflictingImportStorageSlots.insert(Slot);
  EXPECT_FALSE(m68k::immutableImportSlot(*Img, Target));
  Img->ConflictingImportStorageSlots.erase(Slot);
  for (auto &S : Img->Segments)
    if (S.VA == Base) {
      S.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
      ASSERT_TRUE(S.ReadOnlyAfterRelocations);
      EXPECT_TRUE(m68k::immutableImportSlot(*Img, Target));
      S.ReadOnlyAfterRelocations = false;
    }
  EXPECT_FALSE(m68k::immutableImportSlot(*Img, Target));
}

TEST(M68KObject, DataGOTCellIsNotAFunctionEvenWithARuntimeSpelling) {
  auto File = picObject();
  File.SymbolType = "STT_OBJECT";
  auto Img = File.load();
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(Img->findImport("__mulsi3"), nullptr);
  ASSERT_EQ(Img->ObjectExternDataCells.size(), 1u);
  EXPECT_EQ(Img->ObjectExternDataCells.begin()->second, "__mulsi3");
}

TEST(M68KObject, RejectsAmbiguousOrUnsupportedFixupsBeforeLoading) {
  const auto Reject = [](const Object &File) {
    auto Img = File.load();
    ASSERT_FALSE(bool(Img));
    const auto Error = llvm::toString(Img.takeError());
    EXPECT_EQ(Error.find("fixture:"), std::string::npos) << Error;
    EXPECT_FALSE(Error.empty());
  };
  Object File;
  File.Encoding = "ELFDATA2LSB";
  Reject(File);
  File = Object{};
  File.Code = "303a00004e75"; // PC-relative data read is not a call.
  Reject(File);
  File = Object{};
  File.Offset = 6;
  Reject(File);
  File.Offset = 1;
  Reject(File);
  File = Object{};
  File.Addend = 2;
  Reject(File);
  File = Object{};
  File.Relocation = "R_68K_16";
  Reject(File);
  File = Object{};
  File.Extra = "      - { Offset: 2, Symbol: next, Type: R_68K_PC16 }";
  Reject(File);
  File = Object{};
  File.SymbolType = "STT_OBJECT";
  Reject(File);
  File = Object{};
  File.Relocation = "R_68K_32";
  Reject(File); // absolute field on a PC-relative JSR
  File.Code = "4eb90000";
  Reject(File); // truncated absolute field
  File.Code = "4eb900004eba0000";
  File.Extra = "      - { Offset: 6, Symbol: next, Type: R_68K_PC16 }";
  Reject(File); // the first relocation would overwrite the second opcode
  File = picObject();
  File.Extra = {};
  Reject(File);
  File = picObject();
  File.Addend = 4;
  Reject(File);
  File = picObject();
  File.Code = "2f0d4eba00002f2f000c2f2f000c206d00004e90508f2a5f4e75";
  Reject(File); // a call cannot materialize the GOT base
  File = picObject();
  File.Offset = 12;
  Reject(File); // a stack operand is not a GOT cell
}

TEST(M68KObject, AbsoluteFieldsDistinguishTransfersFromDataPointers) {
  for (bool Data : {false, true}) {
    Object File;
    // The same word can occur in ordinary data. Only an executable
    // section with an absolute transfer can supply the call evidence.
    File.Code = "4eb9000000004e75";
    File.Relocation = "R_68K_32";
    File.Data = Data;
    auto Img = File.load();
    ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
    const auto *Section = Img->getSegmentFor(0);
    ASSERT_NE(Section, nullptr);
    ASSERT_GE(Section->Data.size(), 6u);
    const auto Address =
        llvm::support::endian::read32be(Section->Data.data() + 2);
    EXPECT_NE(Address, 0u);
    EXPECT_EQ(Img->ObjectExternDataSymbols.count(Address), unsigned(Data));
    EXPECT_EQ(Img->findImportAt(Address) != nullptr, !Data);
  }
}

TEST(M68KObject, StackArgumentsAndCalleeSavesSurviveTheCallLoop) {
  // A 12-byte frame with two outgoing slots and a MOVEM save of D2.
  // D0 carries the result around the backedge. D1 is overwritten before
  // the comparison on every iteration, so its merge is not a second result.
  Object File;
  File.Code =
      "9ffc0000000c48ef000400087001242f0010220292bc000000026d12"
      "2e802f420004d4bcffffffff4eba000060e44cef00040008dffc0000000c4e75";
  File.Relocation = "R_68K_PLT16";
  File.Offset = 0x2a;
  auto Img = File.load();
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  const auto &Regs = getTargetRegInfo(Img->Arch);
  EXPECT_TRUE(Regs.IntParamRegs.empty());
  EXPECT_EQ(Regs.integerArgumentLayout(Img->Format).EntryStackBase, 4);
  EXPECT_EQ(Regs.IntReturnReg, m68k::data(0));
  EXPECT_EQ(Regs.IntReturnReg2, m68k::data(1));
  EXPECT_EQ(Regs.integerReturnWordOffset(0), 4u);
  EXPECT_TRUE(Regs.isCallPreserved(m68k::data(2), 4));
  const auto Driver = R"c(
typedef __typeof__(SUBJECT(0)) word;
word next(word accumulator, uint32_t remaining) {
    return accumulator * remaining;
}
int main(void) {
    uint32_t expected = 1;
    for (unsigned n = 0; n <= 12; ++n) {
        if (n) expected *= n;
        if ((uint32_t)SUBJECT(n) != expected) return 1;
    }
    return 0;
}
)c";
  verifySource(*Img, 0, 1, "next(", false, GuardCheck::None, Driver);
}

TEST(M68KObject, LoopCallsRequireEveryTargetRegisterToSurviveTheBody) {
  // The preheader loads A3 = turn and A2 = flip. Each iteration passes
  // the result of turn to flip, then repeats with the new word in D0.
  // Replacing ROL.L #7,D0 with MOVEA.L D0,A2 changes even the first
  // target of JSR (A2), despite A2 normally being callee-saved.
  // MOVEA.L D0,A3 instead changes the target on the backedge. Without
  // the selected leaves neither address has a preservation proof.
  const auto Check = [](llvm::StringRef Word, bool Raw,
                        bool CallerOnly = false) {
    const bool Unproven = CallerOnly || Word != "ef98";
    SCOPED_TRACE(Word.str());
    SCOPED_TRACE(CallerOnly);
    SCOPED_TRACE(Raw);
    const auto YAML = llvm::formatv(R"(--- !ELF
FileHeader: {{ Class: ELFCLASS32, Data: ELFDATA2MSB, Type: ET_EXEC, Machine: EM_68K, Entry: 0x1014 }
ProgramHeaders:
  - {{ Type: PT_LOAD, Flags: [ PF_R, PF_X ], VAddr: 0x1000, FirstSec: .text, LastSec: .text }
Sections:
  - Name: .text
    Type: SHT_PROGBITS
    Flags: [ SHF_ALLOC, SHF_EXECINSTR ]
    Address: 0x1000
    AddressAlign: 2
    Content: "202f00040a80812345674e75202f0004{0}4e7548e73030202f0014760fc6af0018671e740047f90000100c45f9000010002f004e932f004e925282508fb68266f04cdf0c0c4e75"
Symbols:
  - {{ Name: flip, Type: STT_FUNC, Binding: STB_GLOBAL, Section: .text, Value: 0x1000, Size: 12 }
  - {{ Name: turn, Type: STT_FUNC, Binding: STB_GLOBAL, Section: .text, Value: 0x100c, Size: 8 }
  - {{ Name: start, Type: STT_FUNC, Binding: STB_GLOBAL, Section: .text, Value: 0x1014, Size: 52 }
)",
                                    Word)
                          .str();
    auto Img = loadObject(YAML);
    ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
    if (Raw) {
      // Use exactly the linked bytes, with the same entry points and ABI
      // but no ELF container, symbols or relocation records.
      constexpr size_t Bytes = 12 + 8 + 52;
      const auto *Code = Img->readVA(0x1000, Bytes);
      ASSERT_NE(Code, nullptr);
      RawLoadOptions RawOptions;
      RawOptions.TheArch = Arch::M68K;
      RawOptions.Platform = BinaryFormat::ELF;
      RawOptions.Base = 0x1000;
      RawOptions.Entry = 0x1014;
      RawOptions.AdditionalEntries = {0x1000, 0x100c};
      Img =
          RawLoader(RawOptions)
              .loadBuffer(llvm::MemoryBufferRef(
                  llvm::toStringRef(llvm::ArrayRef(Code, Bytes)), "loop.bin"));
      ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
    }
    for (bool LLVM : {false, true}) {
      if (LLVM && Unproven)
        continue;
      SCOPED_TRACE(LLVM);
      PipelineOptions Options;
      if (CallerOnly)
        Options.OnlyFunctionEntries = {0x1014};
      Options.LiftMode = LLVM;
      Options.SourceProjection = true;
      Options.EmitDumpOutput = false;
      llvm::LLVMContext Ctx;
      auto R = Pipeline().run(*Img, Ctx, Options);
      ASSERT_TRUE(R.Success) << R.Error;
      unsigned Direct = 0, Indirect = 0;
      for (const auto &F : R.MedFuncs)
        if (F.Entry == 0x1014)
          for (const auto &B : F.Blocks)
            for (const auto &Op : B.Ops)
              if (!Op.Dead) {
                Direct += Op.Opcode == NdOp::CALL;
                Indirect += Op.Opcode == NdOp::INDIR_CALL;
              }
      ASSERT_EQ(Direct + Indirect, 2u);
      if (Unproven) {
        EXPECT_EQ(Direct, 0u);
        continue;
      }
      ASSERT_EQ(Direct, 2u);
      std::string Text;
      ASSERT_NO_FATAL_FAILURE(render(R, *Img, LLVM, Text));
      source_call_execution_test::compileAndRun(Text + R"c(
int main(void) {
    uint32_t x = UINT32_C(0x9ABCDEF0), y = x;
    for (unsigned i = 0; i < 32; ++i) {
        if ((uint32_t)start(x, i) != y)
            return 1;
        y = (i & 15) == 15 ? x : ((y << 7) | (y >> 25)) ^ UINT32_C(0x81234567);
    }
    return 0;
}
)c",
                                                {"-O2"});
    }
  };
  for (bool Raw : {false, true}) {
    Check("ef98", Raw);
    Check("2440", Raw);
    Check("2640", Raw);
    Check("ef98", Raw, /*CallerOnly=*/true);
  }
}

TEST(M68KObject, CallerRecoversThreeStackWordsAroundDirectTransfer) {
  Object File;
  File.Code = "9ffc0000000c202f00142f400004202f00182e804eba0000"
              "d0af0010dffc0000000c4e75";
  File.Offset = 0x16;
  auto Img = File.load();
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  verifySource(*Img, 0, 3, "arg2");
}

std::vector<uint8_t> cartridge(llvm::StringRef System) {
  std::vector<uint8_t> Bytes(0x206);
  llvm::support::endian::write32be(Bytes.data(), 0x00ffff00);
  llvm::support::endian::write32be(Bytes.data() + 4, 0x200);
  std::copy(System.begin(), System.end(), Bytes.begin() + 0x100);
  llvm::support::endian::write32be(Bytes.data() + 0x1a4, Bytes.size() - 1);
  // MOVEQ #41,D0 ; ADDQ.L #1,D0 ; RTS.
  const uint8_t Code[] = {0x70, 0x29, 0x52, 0x80, 0x4e, 0x75};
  std::copy(std::begin(Code), std::end(Code), Bytes.begin() + 0x200);
  return Bytes;
}

llvm::MemoryBufferRef buffer(llvm::ArrayRef<uint8_t> Bytes) {
  return llvm::MemoryBufferRef(llvm::toStringRef(Bytes), "cartridge.bin");
}

TEST(M68KObject, PredecrementSaveBeforeTheLoopKeepsBothArguments) {
  // MOVEM.L D2-D4,-(SP) is a signed adjustment by -12. The loop body
  // reads its two arguments at +16 and +20 before the backedge.
  const uint8_t Code[] = {0x48, 0xe7, 0x38, 0x00, 0x24, 0x2f, 0x00, 0x10, 0x20,
                          0x2f, 0x00, 0x14, 0x72, 0x0f, 0xc2, 0x82, 0x67, 0x14,
                          0x26, 0x02, 0xb3, 0x83, 0xd0, 0x83, 0x28, 0x01, 0xd8,
                          0x84, 0x26, 0x02, 0x96, 0x84, 0xb7, 0x80, 0x53, 0x81,
                          0x66, 0xec, 0x4c, 0xdf, 0x00, 0x1c, 0x4e, 0x75};
  RawLoadOptions Options;
  Options.TheArch = Arch::M68K;
  Options.Platform = BinaryFormat::ELF;
  Options.Base = 0x1000;
  auto Img = RawLoader(Options).loadBuffer(buffer(Code));
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  verifySource(*Img, Options.Base, 2, "arg1", true);
}

llvm::Expected<BinaryImage> returnChain(bool Circular) {
  // words returns (first, second + 1) in D0:D1. both consumes the pair
  // through tail -> via -> relay -> words. one overwrites the D1 it gets
  // from justone. In the circular case relay calls tail instead of words.
  std::string YAML = R"(--- !ELF
FileHeader: { Class: ELFCLASS32, Data: ELFDATA2MSB, Type: ET_REL, Machine: EM_68K }
Sections:
  - Name: .text
    Type: SHT_PROGBITS
    Flags: [ SHF_ALLOC, SHF_EXECINSTR ]
    AddressAlign: 2
    Content: ")"
                     "202f0004222f000852814e75"                     // words
                     "2f2f00082f2f00084eb900000000508f4e75"         // relay
                     "54af00084ef900000000"                         // tail
                     "2f2f00082f2f00084eb900000000508f4e75"         // justone
                     "2f2f00082f2f00084eb900000000508f4e714e75"     // via
                     "2f2f00082f2f00084eb900000000508fb3804e75"     // both
                     "2f2f00082f2f00084eb900000000508f720054804e75" // one
                     R"("
  - Name: .rela.text
    Type: SHT_RELA
    Flags: [ SHF_INFO_LINK ]
    Link: .symtab
    Info: .text
    Relocations:
      - { Offset: 0x16, Symbol: )";
  YAML += Circular ? "tail" : "words";
  YAML += R"(, Type: R_68K_32 }
      - { Offset: 0x24, Symbol: via, Type: R_68K_32 }
      - { Offset: 0x32, Symbol: words, Type: R_68K_32 }
      - { Offset: 0x44, Symbol: relay, Type: R_68K_32 }
      - { Offset: 0x58, Symbol: tail, Type: R_68K_32 }
      - { Offset: 0x6c, Symbol: justone, Type: R_68K_32 }
Symbols:
  - { Name: words, Type: STT_FUNC, Binding: STB_GLOBAL, Section: .text, Value: 0, Size: 12 }
  - { Name: relay, Type: STT_FUNC, Binding: STB_GLOBAL, Section: .text, Value: 0xc, Size: 18 }
  - { Name: tail, Type: STT_FUNC, Binding: STB_GLOBAL, Section: .text, Value: 0x1e, Size: 10 }
  - { Name: justone, Type: STT_FUNC, Binding: STB_GLOBAL, Section: .text, Value: 0x28, Size: 18 }
  - { Name: via, Type: STT_FUNC, Binding: STB_GLOBAL, Section: .text, Value: 0x3a, Size: 20 }
  - { Name: both, Type: STT_FUNC, Binding: STB_GLOBAL, Section: .text, Value: 0x4e, Size: 20 }
  - { Name: one, Type: STT_FUNC, Binding: STB_GLOBAL, Section: .text, Value: 0x62, Size: 22 }
)";
  return loadObject(YAML);
}

TEST(M68KObject, DeclaredPointerUsesA0AtBothEndsOfACall) {
  constexpr va_t Entry = 0x1000;
  constexpr va_t Caller = Entry + 10;
  BinaryImage Img;
  Img.Arch = Arch::M68K;
  Img.Bits = Bitness::Bits32;
  Img.Format = BinaryFormat::ELF;
  Img.Entry = Entry;
  // MOVEQ #7,D0 ; MOVEA.L #$1200,A0 ; RTS
  // BSR.S entry ; MOVE.L A0,D0 ; RTS
  Img.addSegment(".text", Entry, 16,
                 SegmentFlags::Readable | SegmentFlags::Executable)
      .Data = {0x70, 0x07, 0x20, 0x7c, 0x00, 0x00, 0x12, 0x00,
               0x4e, 0x75, 0x61, 0xf4, 0x20, 0x08, 0x4e, 0x75};
  Decoder D;
  ASSERT_TRUE(D.init(Img));
  auto Body = CFGBuilder().build(Img, D, Entry, "choose");
  auto Use = CFGBuilder().build(Img, D, Caller, "consume");
  ASSERT_TRUE(Body.hasCompleteLiftCoverage());
  ASSERT_TRUE(Use.hasCompleteLiftCoverage());
  auto Pointer = NdType::makePtr();
  Pointer->Size = 4;
  for (bool Address : {false, true}) {
    SCOPED_TRACE(Address);
    const auto Signature = fixedIntegerCallArguments(
        Img.Arch, Img.Format, Address ? Pointer : NdType::makeInt(4), {});
    ASSERT_TRUE(Signature);
    const std::map<va_t, FixedIntegerCallArguments> Declarations{
        {Entry, *Signature}};
    LowToMedConverter Lower;
    Lower.setBinaryImage(&Img);
    Lower.setCallEntryIntegerArguments(&Declarations);
    auto Definition = Lower.convert(Body, Img.Arch, Img.Format);
    unsigned Returns = 0;
    for (const auto &Block : Definition.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::RETURN && !Op.Dead) {
          ++Returns;
          ASSERT_EQ(Op.NumInputs, 1u);
          ASSERT_TRUE(Op.Inputs[0].isConst());
          EXPECT_EQ(Op.Inputs[0].ConstVal, Address ? 0x1200u : 7u);
        }
    EXPECT_EQ(Returns, 1u);
    auto Consumer = Lower.convert(Use, Img.Arch, Img.Format);
    unsigned Calls = 0;
    for (const auto &Block : Consumer.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL && !Op.Dead) {
          ++Calls;
          ASSERT_TRUE(Op.IntegerCallSignature);
          EXPECT_EQ(Op.Output.Kind, MedVar::Reg);
          EXPECT_EQ(Op.Output.RegOff,
                    Address ? m68k::address(0) : m68k::data(0));
          EXPECT_EQ(Op.Output.Size, 4u);
        }
    EXPECT_EQ(Calls, 1u);
  }
}

TEST(M68KObject, CircularForwardingCannotProveAResultPair) {
  auto Img = returnChain(true);
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  PipelineOptions Options;
  Options.SourceProjection = true;
  Options.EmitDumpOutput = false;
  llvm::LLVMContext Ctx;
  auto R = Pipeline().run(*Img, Ctx, Options);
  ASSERT_TRUE(R.Success) << R.Error;
  ASSERT_EQ(R.MedFuncs.size(), 7u);
  for (const auto &Func : R.MedFuncs)
    EXPECT_FALSE(Func.ReturnType && Func.ReturnType->Size == 8) << Func.Name;
}

TEST(M68KObject, BothResultWordsSurviveACallOrTailJumpOnlyWhenObserved) {
  auto Img = returnChain(false);
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Ctx;
    auto R = Pipeline().run(*Img, Ctx, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 7u);
    std::string Text;
    ASSERT_NO_FATAL_FAILURE(render(R, *Img, LLVM, Text));
    ASSERT_EQ(Text.find("__builtin_trap"), std::string::npos) << Text;
    EXPECT_NE(Text.find("32_t justone("), std::string::npos) << Text;
    source_call_execution_test::compileAndRun(Text + R"c(
int main(void) {
    const uint32_t v[] = {0, 1, 2, UINT32_MAX, UINT32_C(1) << 31};
    for (unsigned i = 0; i < sizeof(v) / sizeof(*v); ++i)
        for (unsigned j = 0; j < sizeof(v) / sizeof(*v); ++j) {
            uint32_t a = v[i], b = v[j];
            if ((uint32_t)both(a, b) != (a ^ (b + 3)) ||
                (uint32_t)one(a, b) != a + 2)
                return 1;
        }
    return 0;
}
)c",
                                              {"-O2"});
  }
}

TEST(M68KObject, ExtendedSubtractionKeepsBothBorrowsAndTheStickyZero) {
  // SUB.L low; SUBX.L high; Bcc true. The two subtractions in SUBX
  // have the same address, but only their combined flags select a result.
  for (uint8_t Branch : {0x64, 0x67, 0x69}) {
    SCOPED_TRACE(unsigned(Branch));
    const uint8_t Code[] = {0x2f, 0x02, 0x20, 0x2f, 0,      0x08, 0x22, 0x2f,
                            0,    0x10, 0x24, 0x2f, 0,      0x0c, 0x94, 0xaf,
                            0,    0x14, 0x91, 0x81, Branch, 4,    0x70, 0,
                            0x60, 2,    0x70, 1,    0x24,   0x1f, 0x4e, 0x75};
    RawLoadOptions Options;
    Options.TheArch = Arch::M68K;
    Options.Platform = BinaryFormat::ELF;
    Options.Base = 0x1000;
    auto Img = RawLoader(Options).loadBuffer(buffer(Code));
    ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
    auto Driver = "#define BRANCH " + std::to_string(Branch) + R"c(
int main(void) {
    const uint64_t values[] = {0, 1, UINT32_MAX, UINT64_C(1) << 32,
                               INT64_MAX, UINT64_C(1) << 63, UINT64_MAX};
    for (unsigned i = 0; i < sizeof(values) / sizeof(*values); ++i)
        for (unsigned j = 0; j < sizeof(values) / sizeof(*values); ++j) {
            uint64_t a = values[i], b = values[j];
            int overflow = ((a ^ b) & (a ^ (a - b))) >> 63;
            int want = BRANCH == 0x64 ? a >= b : BRANCH == 0x67 ? a == b : overflow;
            if (SUBJECT(a >> 32, (uint32_t)a, b >> 32, (uint32_t)b) != want)
                return 1;
        }
    return 0;
}
)c";
    verifySource(*Img, Options.Base, 4, "arg3", true, GuardCheck::StackOnly,
                 Driver);
  }
}

TEST(M68KObject, DivisionGuardsAndPackedResultsReachBothCOutputs) {
  for (bool Signed : {false, true}) {
    SCOPED_TRACE(Signed);
    // MOVE.L 4(SP),D0 ; MOVE.L 8(SP),D1 ; DIVx.W D1,D0 ; RTS
    const uint8_t Code[] = {
        0x20, 0x2f, 0,   4, 0x22, 0x2f, 0, 8, uint8_t(Signed ? 0x81 : 0x80),
        0xc1, 0x4e, 0x75};
    RawLoadOptions Options;
    Options.TheArch = Arch::M68K;
    Options.Platform = BinaryFormat::ELF;
    Options.Base = 0x1000;
    auto Img = RawLoader(Options).loadBuffer(buffer(Code));
    ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
    auto Driver = "#define SIGNED_DIV " + std::to_string(Signed) + R"c(
int main(void) {
    const uint32_t a[] = {0, 1, 17, -17u, 32767, 32768, 65535, 65536,
                          INT32_MAX, UINT32_C(1) << 31, UINT32_MAX};
    const uint32_t b[] = {1, 2, 3, 5, 0x7fff, 0x8000, 0xabcdfffd, 0xffff};
    for (unsigned i = 0; i < sizeof(a) / sizeof(*a); ++i)
        for (unsigned j = 0; j < sizeof(b) / sizeof(*b); ++j) {
            int64_t x = a[i], y = b[j] & 0xffff;
            if (SIGNED_DIV) {
                if (x > INT32_MAX) x -= INT64_C(1) << 32;
                if (y > INT16_MAX) y -= INT64_C(1) << 16;
            }
            int64_t q = x / y, r = x - q * y;
            int fits = SIGNED_DIV ? q >= INT16_MIN && q <= INT16_MAX
                                  : q >= 0 && q <= UINT16_MAX;
            uint32_t packed = ((uint32_t)r << 16) | (uint16_t)q;
            if ((uint32_t)SUBJECT(a[i], b[j]) != (fits ? packed : a[i]))
                return 1;
        }
    return 0;
}
)c";
    verifySource(*Img, Options.Base, 2, "arg1", true, GuardCheck::Arithmetic,
                 Driver);
  }
}

TEST(M68KObject, DecimalCarrySurvivesBothSourceRoutes) {
  // MOVE.L 4(SP),D0 / MOVE.L 8(SP),D1 / MOVE #0,CCR
  // ABCD D1,D0 / ABCD D1,D0 / RTS
  const uint8_t Code[] = {0x20, 0x2f, 0, 4,    0x22, 0x2f, 0, 8,    0x44,
                          0xfc, 0,    0, 0xc1, 1,    0xc1, 1, 0x4e, 0x75};
  RawLoadOptions Options;
  Options.TheArch = Arch::M68K;
  Options.Platform = BinaryFormat::ELF;
  Options.Base = 0x1000;
  auto Img = RawLoader(Options).loadBuffer(buffer(Code));
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  const auto Driver = R"c(
static unsigned packed(unsigned n) { return n / 10 * 16 + n % 10; }

int main(void) {
    for (unsigned x = 0; x < 100; ++x)
        for (unsigned y = 0; y < 100; ++y) {
            unsigned total = (x + y) % 100 + y + (x + y >= 100);
            uint32_t arg = 0x12345600u | packed(x);
            uint32_t expected = 0x12345600u | packed(total % 100);
            if ((uint32_t)SUBJECT(arg, packed(y)) != expected)
                return 1;
        }
    return 0;
}
)c";
  verifySource(*Img, Options.Base, 2, "arg1", true, GuardCheck::Arithmetic,
               Driver);
}

TEST(M68KObject, TrapPredicateAcceptsOnlyAnArchitecturalFlag) {
  MedOp Guard;
  Guard.Opcode = NdOp::INTRINSIC;
  Guard.addInput(MedVar::makeConst(uint64_t(Intrinsic::M68KTrapOverflow),
                                   sizeof(Intrinsic)));
  MedVar Flag;
  Flag.Kind = MedVar::Flag;
  Flag.TheArch = Arch::M68K;
  Flag.RegOff = m68k::V;
  Flag.Size = 1;
  Guard.addInput(Flag);
  EXPECT_TRUE(m68k::validTrap(Guard, Arch::M68K));
  EXPECT_FALSE(m68k::validTrap(Guard, Arch::X86));

  Guard.Inputs[1].RegOff = m68k::data(0);
  EXPECT_FALSE(m68k::validTrap(Guard, Arch::M68K));
  Guard.Inputs[1] = Flag;
  Guard.Inputs[1].TheArch = Arch::X86;
  EXPECT_FALSE(m68k::validTrap(Guard, Arch::M68K));
  Guard.Inputs[1] = Flag;
  Guard.Inputs[1].Size = 2;
  EXPECT_FALSE(m68k::validTrap(Guard, Arch::M68K));
}

TEST(M68KObject, BoundsAndOverflowGuardsReachBothCOutputs) {
  // CHK.W D1,D0 and TRAPV after ADD.W D1,D0. Both functions return D0.
  for (bool Bounds : {false, true}) {
    SCOPED_TRACE(Bounds);
    const uint8_t Code[] = {0x20,
                            0x2f,
                            0,
                            4,
                            0x22,
                            0x2f,
                            0,
                            8,
                            uint8_t(Bounds ? 0x41 : 0xd0),
                            uint8_t(Bounds ? 0x81 : 0x41),
                            0x4e,
                            uint8_t(Bounds ? 0x71 : 0x76),
                            0x4e,
                            0x75};
    RawLoadOptions Options;
    Options.TheArch = Arch::M68K;
    Options.Platform = BinaryFormat::ELF;
    Options.Base = 0x1000;
    auto Img = RawLoader(Options).loadBuffer(buffer(Code));
    ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
    auto Driver = "#define BOUNDS " + std::to_string(Bounds) + R"c(
int main(void) {
    for (unsigned x = 0; x <= 32; ++x)
        for (unsigned y = x; y <= 32; ++y)
            if ((uint32_t)SUBJECT(x, y) != (BOUNDS ? x : x + y))
                return 1;
    return 0;
}
)c";
    verifySource(*Img, Options.Base, 2, "arg1", true, GuardCheck::Arithmetic,
                 Driver);
  }
}

TEST(M68KObject, ExceptionalArmsDoNotFallThroughToTheNormalReturn) {
  for (unsigned Word : {0x4afc, 0x4e4b, 0xa035, 0xf280}) {
    SCOPED_TRACE(Word);
    // MOVE.L 4(SP),D0 / BNE.S return / exception / RTS
    const uint8_t Code[] = {
        0x20,          0x2f, 0,   4, 0x66, 2, uint8_t(Word >> 8),
        uint8_t(Word), 0x4e, 0x75};
    RawLoadOptions Options;
    Options.TheArch = Arch::M68K;
    Options.Platform = BinaryFormat::ELF;
    Options.Base = 0x1000;
    auto Img = RawLoader(Options).loadBuffer(buffer(Code));
    ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
    const auto Driver = R"(
int main(void) {
    const uint32_t a[] = {1, 17, -17u, UINT32_C(1) << 31, UINT32_MAX};
    for (unsigned i = 0; i < sizeof(a) / sizeof(*a); ++i)
        if ((uint32_t)SUBJECT(a[i]) != a[i]) return 1;
    return 0;
}
)";
    verifySource(*Img, Options.Base, 1, "arg0", true, GuardCheck::Arithmetic,
                 Driver);
  }
}

TEST(M68KObject, AlignmentChecksDoNotExposeStackArgumentAddresses) {
  // MOVE.W disp(SP),D0; EXT.L D0; RTS. An immutable big-endian slot
  // contributes its high word at +4 and its low word at +6. Preserving
  // an escaped home here would read the host's byte order instead.
  for (uint8_t Offset : {4, 6}) {
    SCOPED_TRACE(unsigned(Offset));
    const uint8_t Code[] = {0x30, 0x2f, 0, Offset, 0x48, 0xc0, 0x4e, 0x75};
    RawLoadOptions Options;
    Options.TheArch = Arch::M68K;
    Options.Platform = BinaryFormat::ELF;
    Options.Base = 0x1000;
    auto Img = RawLoader(Options).loadBuffer(buffer(Code));
    ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
    verifySource(*Img, Options.Base, 1, "arg0", true, GuardCheck::StackOnly);
  }
}

TEST(M68KObject, VariableMemoryFieldsReachBothSourceRoutes) {
  // MOVEA.L 4(SP),A0 / MOVE.L 8(SP),D1 / BFCHG (A0){0:D1}
  // BFEXTU (A0){0:D1},D0 / RTS
  const uint8_t Code[] = {0x20, 0x6f, 0,    4,    0x22, 0x2f, 0,    8,    0xea,
                          0xd0, 0,    0x21, 0xe9, 0xd0, 0,    0x21, 0x4e, 0x75};
  RawLoadOptions Options;
  Options.TheArch = Arch::M68K;
  Options.Mode = InstructionMode::M68020;
  Options.Platform = BinaryFormat::ELF;
  Options.Base = 0x1000;
  auto Img = RawLoader(Options).loadBuffer(buffer(Code));
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  // A field confined to its first byte needs no target-width address
  // arithmetic, so this also runs with a 64-bit host pointer.
  const auto Driver = R"c(
int main(void) {
    for (unsigned width = 1; width <= 8; ++width) {
        unsigned shift = 8 - width;
        for (unsigned value = 0; value <= UINT8_MAX; ++value) {
            uint8_t bytes[] = {0x52, value, 0x71};
            uint8_t changed = value ^ (UINT8_MAX << shift);
            uint32_t field = SUBJECT(bytes + 1, width);
            if (field != (uint32_t)(changed >> shift) ||
                bytes[0] != 0x52 || bytes[1] != changed || bytes[2] != 0x71)
                return 1;
        }
    }
    return 0;
}
)c";
  verifySource(*Img, Options.Base, 2, "arg1", true, GuardCheck::StackOnly,
               Driver);
}

TEST(M68KObject, CompareSwapKeepsAnAtomicUpdateAndTheObservedByte) {
  // MOVEA.L 4(SP),A0 / MOVEQ #0,D0 / MOVEQ #1,D1 / CAS.B D0,D1,(A0) / RTS
  const uint8_t Code[] = {0x20, 0x6f, 0,    4, 0x70, 0,    0x72,
                          1,    0x0a, 0xd0, 0, 0x40, 0x4e, 0x75};
  RawLoadOptions Options;
  Options.TheArch = Arch::M68K;
  Options.Mode = InstructionMode::M68020;
  Options.Platform = BinaryFormat::ELF;
  Options.Base = 0x1000;
  auto Img = RawLoader(Options).loadBuffer(buffer(Code));
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  verifySource(*Img, Options.Base, 1, "__atomic_compare_exchange", true,
               GuardCheck::StackOnly);
}

TEST(M68KObject, WordAndLongCompareSwapDoNotPromiseNaturalAlignment) {
  for (uint8_t First : {0x0c, 0x0e}) {
    // An argument supplies the address. Nothing proves its alignment.
    const uint8_t Code[] = {0x20, 0x6f,  0,    4, 0x70, 0,    0x72,
                            1,    First, 0xd0, 0, 0x40, 0x4e, 0x75};
    RawLoadOptions Options;
    Options.TheArch = Arch::M68K;
    Options.Mode = InstructionMode::M68020;
    Options.Platform = BinaryFormat::ELF;
    Options.Base = 0x1000;
    auto Img = RawLoader(Options).loadBuffer(buffer(Code));
    ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
    verifySource(*Img, Options.Base, 1, "neverd_atomic_value", true,
                 GuardCheck::StackOnly);
  }
}

TEST(M68KObject, TestAndSetReturnsTheOldZeroFlagAcrossSourceRoutes) {
  // MOVEA.L 4(SP),A0 / MOVEQ #0,D0 / TAS (A0) / SEQ D0 / RTS
  const uint8_t Code[] = {0x20, 0x6f, 0,    4,    0x70, 0,
                          0x4a, 0xd0, 0x57, 0xc0, 0x4e, 0x75};
  RawLoadOptions Options;
  Options.TheArch = Arch::M68K;
  Options.Platform = BinaryFormat::ELF;
  Options.Base = 0x1000;
  auto Img = RawLoader(Options).loadBuffer(buffer(Code));
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  verifySource(*Img, Options.Base, 1, "__atomic_fetch_or", true,
               GuardCheck::StackOnly);
}

TEST(M68KObject, AStackArgumentDoesNotGuaranteeAnAlignedPointee) {
  // MOVEA.L 4(SP),A0 followed by MOVE.L (A0),D0 and RTS.
  const uint8_t Code[] = {0x20, 0x6f, 0, 4, 0x20, 0x10, 0x4e, 0x75};
  RawLoadOptions Options;
  Options.TheArch = Arch::M68K;
  Options.Platform = BinaryFormat::ELF;
  Options.Base = 0x1000;
  auto Img = RawLoader(Options).loadBuffer(buffer(Code));
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  verifySource(*Img, Options.Base, 1, "arg0", true, GuardCheck::Pointer);
}

TEST(M68KRaw, ExplicitCoreSelectsItsSystemExceptionSlots) {
  constexpr va_t Base = 0x400000;
  std::vector<uint8_t> Bytes(0x110);
  const auto Put = [&](unsigned Slot, uint32_t Value) {
    llvm::support::endian::write32be(Bytes.data() + Slot * 4, Value);
  };
  Put(0, 0xfffe00);
  Put(1, Base + 0x100);
  Put(12, Base + 0x102);
  Put(13, Base + 0x104);
  Put(14, Base + 0x106);
  Put(15, Base + 0x108);
  Put(24, Base + 0x106);
  for (size_t At = 0x100; At < Bytes.size(); At += 2)
    llvm::support::endian::write16be(Bytes.data() + At, 0x4e75);
  for (llvm::StringRef Name : {"m68k", "m68010", "m68020"}) {
    const auto Processor = parseRawProcessor(Name);
    ASSERT_TRUE(Processor) << Name.str();
    EXPECT_EQ(Processor->first, Arch::M68K);
    EXPECT_TRUE(kRawProcessorHelp.contains(Name));
    RawLoadOptions Options;
    Options.TheArch = Processor->first;
    Options.Mode = Processor->second;
    Options.Base = Base;
    Options.Vectors = true;
    auto Image = RawLoader(Options).loadBuffer(buffer(Bytes));
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    EXPECT_EQ(getRawProcessorName(Image->Arch, Image->Mode), Name);
    EXPECT_EQ(Image->Entry, Base + 0x100);
    EXPECT_FALSE(Image->findSymbolAt(Base + 0x102));
    EXPECT_EQ(bool(Image->findSymbolAt(Base + 0x104)), Name == "m68020");
    const auto *Handler = Image->findSymbolAt(Base + 0x106);
    ASSERT_NE(Handler, nullptr);
    EXPECT_EQ(Handler->Name,
              Name == "m68k" ? "Vector_24_Handler" : "Vector_14_Handler");
    EXPECT_TRUE(Image->findSymbolAt(Base + 0x108));
    EXPECT_EQ(Image->ConventionFormat, BinaryFormat::Unknown);
  }
}

TEST(M68KRaw, LaterProcessorSelectionDoesNotClaimACartridge) {
  const auto Bytes = cartridge("SEGA GENESIS");
  RawLoadOptions Options;
  Options.TheArch = Arch::M68K;
  Options.Mode = InstructionMode::M68020;
  auto Raw = RawLoader(Options).loadBuffer(buffer(Bytes));
  ASSERT_TRUE(bool(Raw)) << llvm::toString(Raw.takeError());
  EXPECT_EQ(Raw->Mode, InstructionMode::M68020);
  EXPECT_EQ(Raw->Entry, 0u);
  EXPECT_TRUE(Raw->isCodeAddress(0));
  auto Auto = RawLoader::detect(Bytes);
  ASSERT_TRUE(Auto);
  auto Cart = Auto->loadBuffer(buffer(Bytes));
  ASSERT_TRUE(bool(Cart)) << llvm::toString(Cart.takeError());
  EXPECT_EQ(Cart->Mode, InstructionMode::Default);
  EXPECT_EQ(Cart->Entry, 0x200u);
}

TEST(M68KRaw, ExplicitVectorsUseGuestAddressesAndOnlyAssignedSlots) {
  constexpr va_t Base = 0x400000;
  constexpr size_t Prefix = 5;
  std::vector<uint8_t> Bytes(Prefix + 0x110);
  const auto Put = [&](unsigned Slot, uint32_t Value) {
    llvm::support::endian::write32be(Bytes.data() + Prefix + 4 * Slot, Value);
  };
  Put(0, 0xfffe00);
  Put(1, Base + 0x100);
  Put(2, Base + 0x104);
  Put(3, Base + 0x104);
  Put(4, Base + 0x101);
  Put(5, Base - 2);
  Put(6, Base + 0x80);
  Put(7, Base + 0x10c);
  Put(12, Base + 0x108);
  Put(47, Base + 0x102);
  Put(48, Base + 0x10a);
  for (size_t At = Prefix + 0x100; At < Bytes.size(); At += 2)
    llvm::support::endian::write16be(Bytes.data() + At, 0x4e75);
  RawLoadOptions Options;
  Options.TheArch = Arch::M68K;
  Options.Base = Base;
  Options.Offset = Prefix;
  Options.Size = 0x10c;
  auto Flat = RawLoader(Options).loadBuffer(buffer(Bytes));
  ASSERT_TRUE(bool(Flat)) << llvm::toString(Flat.takeError());
  EXPECT_EQ(Flat->Entry, Base);
  ASSERT_EQ(Flat->Segments.size(), 1u);
  Options.Vectors = true;
  auto Image = RawLoader(Options).loadBuffer(buffer(Bytes));
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Entry, Base + 0x100);
  EXPECT_EQ(Image->ConventionFormat, BinaryFormat::Unknown);
  ASSERT_EQ(Image->Segments.size(), 2u);
  EXPECT_FALSE(Image->Segments[0].isExecutable());
  EXPECT_EQ(Image->Segments[0].FileOff, Prefix);
  EXPECT_EQ(Image->Segments[0].Size, 0x100u);
  EXPECT_TRUE(Image->Segments[1].isExecutable());
  EXPECT_EQ(Image->Segments[1].FileOff, Prefix + 0x100);
  EXPECT_EQ(Image->Segments[1].Size, 0xcu);
  EXPECT_EQ(Image->Segments[1].VA, Base + 0x100);
  ASSERT_TRUE(Image->findSymbolAt(Base + 0x104));
  EXPECT_EQ(Image->findSymbolAt(Base + 0x104)->Name, "Vector_2_Handler");
  EXPECT_TRUE(Image->findSymbolAt(Base + 0x102));
  for (auto Offset : {0x80, 0x101, 0x108, 0x10a, 0x10c})
    EXPECT_FALSE(Image->findSymbolAt(Base + Offset));
  Options.Entry = Base + 0x106;
  Options.AdditionalEntries = {Base + 0x108, Base + 0x104, Base + 0x108};
  auto Extra = RawLoader(Options).loadBuffer(buffer(Bytes));
  ASSERT_TRUE(bool(Extra)) << llvm::toString(Extra.takeError());
  EXPECT_EQ(Extra->Entry, *Options.Entry);
  ASSERT_TRUE(Extra->findSymbolAt(Base + 0x100));
  EXPECT_EQ(Extra->findSymbolAt(Base + 0x100)->Name, "Reset_Handler");
  for (auto Offset : {0x100, 0x102, 0x104, 0x106, 0x108}) {
    EXPECT_EQ(
        std::count_if(Extra->Symbols.begin(), Extra->Symbols.end(),
                      [&](const Symbol &S) { return S.Addr == Base + Offset; }),
        1);
  }
}

TEST(M68KRaw, ExplicitEntryOutlivesTheTrialDecode) {
  // A short main followed by a separate straight-line function whose RTS
  // lies beyond the trial decode used for speculative function starts.
  std::vector<uint8_t> Code = {0x70, 0x01, 0x4e, 0x75};
  constexpr unsigned Adds = 512;
  for (unsigned I = 0; I < Adds; ++I)
    Code.insert(Code.end(), {0x52, 0x80}); // ADDQ.L #1,D0
  Code.insert(Code.end(), {0x4e, 0x75});

  RawLoadOptions Options;
  Options.TheArch = Arch::M68K;
  Options.Base = 0x1000;
  const va_t Other = Options.Base + 4;
  Options.AdditionalEntries = {Other};
  auto Img = RawLoader(Options).loadBuffer(buffer(Code));
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());

  PipelineOptions Opts;
  Opts.DeferMedIR = true;
  Opts.EmitDumpOutput = false;
  auto Entry =
      std::find_if(Img->Symbols.begin(), Img->Symbols.end(),
                   [&](const auto &S) { return S.IsFunc && S.Addr == Other; });
  ASSERT_NE(Entry, Img->Symbols.end());
  ASSERT_FALSE(Entry->IsBoundaryGuess);
  for (bool Guess : {false, true}) {
    SCOPED_TRACE(Guess);
    if (Guess)
      Entry->IsBoundaryGuess = true;
    llvm::LLVMContext Ctx;
    auto Result = Pipeline().run(*Img, Ctx, Opts);
    ASSERT_TRUE(Result.Success) << Result.Error;
    auto Found =
        std::find_if(Result.FunctionAudits.begin(), Result.FunctionAudits.end(),
                     [&](const auto &A) { return A.Entry == Other; });
    if (Guess) {
      EXPECT_EQ(Found, Result.FunctionAudits.end());
      continue;
    }
    ASSERT_NE(Found, Result.FunctionAudits.end());
    EXPECT_EQ(Found->Disposition, PipelineFunctionDisposition::Accepted);
    EXPECT_EQ(Found->LiftedInstructions, Adds + 1);
    EXPECT_TRUE(Found->HasLowIR);
  }
}

TEST(M68KRaw, StatedEntryStillNeedsACompleteInstruction) {
  // MOVE.L #imm,D0 with neither word of the immediate mapped.
  const uint8_t Code[] = {0x70, 0x01, 0x4e, 0x75, 0x20, 0x3c};
  RawLoadOptions Options;
  Options.TheArch = Arch::M68K;
  Options.Base = 0x1000;
  const va_t Other = Options.Base + 4;
  Options.AdditionalEntries = {Other};
  auto Img = RawLoader(Options).loadBuffer(buffer(Code));
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  PipelineOptions Opts;
  Opts.DeferMedIR = true;
  Opts.EmitDumpOutput = false;
  llvm::LLVMContext Ctx;
  auto Result = Pipeline().run(*Img, Ctx, Opts);
  auto Found =
      std::find_if(Result.FunctionAudits.begin(), Result.FunctionAudits.end(),
                   [&](const auto &A) { return A.Entry == Other; });
  ASSERT_NE(Found, Result.FunctionAudits.end());
  EXPECT_EQ(Found->Disposition,
            PipelineFunctionDisposition::RejectedIncomplete);
  EXPECT_EQ(Found->DecodeFailures, std::vector<va_t>{Other});
  EXPECT_FALSE(Found->HasLowIR);
}

TEST(M68KRaw, InvalidVectorsAndExplicitEntriesNeverFallBackToCode) {
  std::vector<uint8_t> Bytes(0x105);
  llvm::support::endian::write32be(Bytes.data(), 0xfffe00);
  llvm::support::endian::write32be(Bytes.data() + 4, 0x100);
  llvm::support::endian::write16be(Bytes.data() + 0x100, 0x4e75);
  RawLoadOptions Good;
  Good.TheArch = Arch::M68K;
  Good.Vectors = true;
  const auto Reject = [&](RawLoadOptions Options) {
    auto Image = RawLoader(Options).loadBuffer(buffer(Bytes));
    ASSERT_FALSE(bool(Image));
    EXPECT_FALSE(llvm::toString(Image.takeError()).empty());
  };
  auto Broken = Good;
  Broken.TheArch = Arch::X86;
  Reject(Broken);
  Broken = Good;
  Broken.Size = 0x101;
  Reject(Broken);
  for (const va_t Address : {0xfe, 0x101, 0x104, 0x106}) {
    Broken = Good;
    Broken.Entry = Address;
    Reject(Broken);
    Broken = Good;
    Broken.AdditionalEntries = {0x102, Address};
    Reject(Broken);
    Broken = Good;
    Broken.Entry = 0x102;
    llvm::support::endian::write32be(Bytes.data() + 4, Address);
    Reject(Broken);
    llvm::support::endian::write32be(Bytes.data() + 4, 0x100);
  }
  llvm::support::endian::write32be(Bytes.data(), 0xfffe01);
  Reject(Good);
  Bytes = cartridge("SEGA GENESIS");
  Broken = Good;
  Broken.AdditionalEntries = {0x100};
  Reject(Broken);
  Bytes.resize(0x203);
  Reject(Good);
}

TEST(M68KCartridge, MapsOnlyTheProgramAsExecutable) {
  for (auto System :
       {"SEGA MEGA DRIVE ", "SEGA GENESIS    ", "SEGA MEGADRIVE  "}) {
    SCOPED_TRACE(System);
    const auto Bytes = cartridge(System);
    const auto ID = readRawFingerprint(Bytes);
    ASSERT_TRUE(ID);
    EXPECT_EQ(ID->Processor, "m68k");
    EXPECT_EQ(ID->Entry, 0x200u);
    auto Loader = RawLoader::detect(Bytes);
    ASSERT_TRUE(Loader);
    auto Img = Loader->loadBuffer(buffer(Bytes));
    ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
    EXPECT_EQ(Img->Arch, Arch::M68K);
    EXPECT_EQ(Img->Format, BinaryFormat::Raw);
    EXPECT_EQ(Img->Entry, ID->Entry);
    ASSERT_EQ(Img->Segments.size(), 2u);
    EXPECT_FALSE(Img->Segments[0].isExecutable());
    EXPECT_FALSE(Img->Segments[0].isWritable());
    EXPECT_TRUE(Img->Segments[1].isExecutable());
    EXPECT_FALSE(Img->Segments[1].isWritable());
    EXPECT_EQ(Img->Segments[1].VA, 0x200u);
    verifySource(*Img, Img->Entry, 0, "Reset_Handler");
  }
}

TEST(M68KCartridge, OnlyAssignedVectorsNameUniqueProgramEntries) {
  auto Bytes = cartridge("SEGA GENESIS");
  Bytes.resize(0x300);
  llvm::support::endian::write32be(Bytes.data() + 0x1a4, Bytes.size() - 1);
  // Give every slot a distinct, aligned pointer. An address alone must not
  // turn a reserved 68000 vector into a function.
  for (unsigned V = 2; V < 64; ++V) {
    const unsigned Address = 0x210 + 2 * V;
    llvm::support::endian::write32be(Bytes.data() + 4 * V, Address);
    llvm::support::endian::write16be(Bytes.data() + Address, 0x4e75);
  }
  const auto Set = [&](unsigned V, unsigned Address) {
    llvm::support::endian::write32be(Bytes.data() + 4 * V, Address);
  };
  Set(3, 0x214); // shares the bus error handler
  Set(4, 0x200); // shares reset
  Set(5, 0x221); // odd
  Set(6, 0x180); // header
  Set(7, 0x300); // past the program
  auto Loader = RawLoader::detect(Bytes);
  ASSERT_TRUE(Loader);
  auto Img = Loader->loadBuffer(buffer(Bytes));
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  const auto *Reset = Img->findSymbolAt(0x200);
  ASSERT_TRUE(Reset);
  EXPECT_EQ(Reset->Name, "Reset_Handler");
  for (unsigned V = 2; V < 64; ++V) {
    const auto *Symbol = Img->findSymbolAt(0x210 + V * 2);
    if (V == 2 || (V >= 8 && V <= 11) || V == 15 || (V >= 24 && V <= 47)) {
      ASSERT_TRUE(Symbol) << V;
      EXPECT_EQ(Symbol->Name, "Vector_" + std::to_string(V) + "_Handler");
    } else {
      EXPECT_FALSE(Symbol) << V;
    }
  }
  for (const auto Address : {0x214u, 0x200u})
    EXPECT_EQ(std::count_if(Img->Symbols.begin(), Img->Symbols.end(),
                            [&](const auto &S) { return S.Addr == Address; }),
              1);
  for (const auto Address : {0x180u, 0x221u, 0x300u})
    EXPECT_FALSE(Img->findSymbolAt(Address));
}

TEST(M68KCartridge, ExplicitEntryDoesNotDiscardReset) {
  auto Bytes = cartridge("SEGA MEGADRIVE");
  RawLoadOptions Options;
  Options.TheArch = Arch::M68K;
  Options.Entry = 0x204;
  auto Img = RawLoader(Options).loadBuffer(buffer(Bytes));
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(Img->Entry, 0x204u);
  EXPECT_TRUE(Img->findSymbolAt(0x204));
  const auto *Reset = Img->findSymbolAt(0x200);
  ASSERT_TRUE(Reset);
  EXPECT_EQ(Reset->Name, "Reset_Handler");
}

TEST(M68KCartridge, RecognizedInvalidMappingsAreNotBootable) {
  const auto Reject = [](llvm::ArrayRef<uint8_t> Bytes) {
    EXPECT_FALSE(readRawFingerprint(Bytes));
    auto Loader = RawLoader::detect(Bytes);
    ASSERT_TRUE(Loader);
    auto Img = Loader->loadBuffer(buffer(Bytes));
    ASSERT_FALSE(bool(Img));
    EXPECT_NE(llvm::toString(Img.takeError()).find("Mega Drive"),
              std::string::npos);
  };
  const auto Good = cartridge("SEGA GENESIS");
  for (const unsigned N : {0x110, 0x1ff, 0x200, 0x201, 0x202, 0x205})
    Reject(llvm::ArrayRef(Good).take_front(N));
  for (const unsigned PC : {0x100u, 0x201u, 0x206u, 0xfffffffeu}) {
    auto Bytes = Good;
    llvm::support::endian::write32be(Bytes.data() + 4, PC);
    Reject(Bytes);
  }
  for (const unsigned Field : {0u, 0x1a0u, 0x1a4u}) {
    auto Bytes = Good;
    llvm::support::endian::write32be(Bytes.data() + Field, 0xffffffffu);
    Reject(Bytes);
  }
  EXPECT_FALSE(readRawFingerprint(cartridge("SEGA")));
}

TEST(M68KCartridge, ExplicitRawPlacementRequiresAnInstructionWord) {
  auto Processor = parseRawProcessor("m68k");
  ASSERT_TRUE(Processor);
  RawLoadOptions Options;
  Options.TheArch = Processor->first;
  Options.Mode = Processor->second;
  EXPECT_EQ(Options.TheArch, Arch::M68K);
  Options.Base = 0xfffffffe;
  EXPECT_TRUE(bool(resolveRawMapping(Options, 2)));
  EXPECT_EQ(getRawProcessorName(Options.TheArch, Options.Mode), "m68k");
  EXPECT_TRUE(kRawProcessorHelp.contains("m68k"));
  for (auto Platform : {BinaryFormat::COFF, BinaryFormat::MachO}) {
    auto Other = Options;
    Other.Platform = Platform;
    auto Mapping = resolveRawMapping(Other, 2);
    EXPECT_FALSE(bool(Mapping));
    llvm::consumeError(Mapping.takeError());
  }
  auto Other = Options;
  Other.Mode = InstructionMode::Thumb;
  auto InvalidMode = resolveRawMapping(Other, 2);
  EXPECT_FALSE(bool(InvalidMode));
  llvm::consumeError(InvalidMode.takeError());
  for (const auto Size : {1u, 3u}) {
    auto Mapping = resolveRawMapping(Options, Size);
    EXPECT_FALSE(bool(Mapping));
    llvm::consumeError(Mapping.takeError());
  }
  Options.Base = 0x1001;
  auto Odd = resolveRawMapping(Options, 2);
  EXPECT_FALSE(bool(Odd));
  llvm::consumeError(Odd.takeError());
}

} // namespace

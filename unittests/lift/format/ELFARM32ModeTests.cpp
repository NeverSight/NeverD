//===- ELFARM32ModeTests.cpp - ELF ARM instruction-mode evidence ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../HostCompiler.h"
#include "CSourceText.h"
#include "NeverDLiftFixture.h"

#include "neverd/backend/codegen/BinaryRewriter.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/ir/med/MedNoReturn.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/loader/DataSymbolBinding.h"
#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Support/Error.h"

#include <cstring>
#include <string_view>
#include <tuple>

namespace {

using namespace neverd;

#include "../fixtures/ARMUnmarkedModeFixtures.inc"

class ELFARM32ModeTest : public NeverDLiftTest {
protected:
  llvm::Expected<BinaryImage> loadAssembly(const std::string &Source,
                                           uint32_t StrippedEntry = 0) {
    const auto Assembly = tmpFile("mode.s");
    std::ofstream(Assembly) << Source;
    const auto Object = tmpFile("mode.o");
    const auto Compiled =
        exec(NEVERD_TEST_CLANG, {"-target", "armv7-linux-gnueabi", "-c",
                                 Assembly.string(), "-o", Object.string()});
    if (!Compiled.ok())
      return llvm::make_error<llvm::StringError>(
          Compiled.err, llvm::inconvertibleErrorCode());
    if (StrippedEntry != 0) {
      // Model a linked, stripped image: retain the actual instruction bytes,
      // assign the allocated code its linked VA, and remove symbol evidence.
      using namespace llvm::ELF;
      using ELFT = llvm::object::ELF32LE;
      std::ifstream Input(Object, std::ios::binary);
      std::vector<uint8_t> Bytes(std::istreambuf_iterator<char>(Input), {});
      Input.close();
      ELFT::Ehdr Header;
      std::memcpy(&Header, Bytes.data(), sizeof(Header));
      Header.e_type = ET_EXEC;
      Header.e_entry = StrippedEntry;
      std::memcpy(Bytes.data(), &Header, sizeof(Header));
      for (unsigned Index = 0; Index != Header.e_shnum; ++Index) {
        const auto Offset = Header.e_shoff + Index * Header.e_shentsize;
        ELFT::Shdr Section;
        std::memcpy(&Section, Bytes.data() + Offset, sizeof(Section));
        if (Section.sh_flags & SHF_ALLOC)
          Section.sh_addr = StrippedEntry & ~1u;
        if (Section.sh_type == SHT_SYMTAB || Section.sh_type == SHT_DYNSYM)
          Section.sh_type = SHT_NULL;
        std::memcpy(Bytes.data() + Offset, &Section, sizeof(Section));
      }
      std::ofstream Output(Object, std::ios::binary | std::ios::trunc);
      Output.write(reinterpret_cast<const char *>(Bytes.data()), Bytes.size());
    }
    return ELFLoader().load(Object);
  }

  /// Links \p Source for ARM32 and removes its section table, the way a
  /// stripped image reaches the loader: only the entry and the code remain.
  llvm::Expected<BinaryImage>
  loadStrippedLinkedAssembly(const std::string &Name,
                             const std::string &Source) {
    const auto Assembly = tmpFile(Name + ".s");
    std::ofstream(Assembly) << Source;
    const auto Object = tmpFile(Name + ".o");
    const auto Linked = tmpFile(Name + "-linked.elf");
    const auto Stripped = tmpFile(Name + "-stripped.elf");
    const auto Compiled =
        exec(NEVERD_TEST_CLANG, {"-target", "armv7-linux-gnueabi", "-c",
                                 Assembly.string(), "-o", Object.string()});
    if (!Compiled.ok())
      return llvm::make_error<llvm::StringError>(
          Compiled.err, llvm::inconvertibleErrorCode());
    const auto LinkedOk =
        exec("ld.lld", {"-m", "armelf_linux_eabi", "-e", "_start",
                        Object.string(), "-o", Linked.string()});
    if (!LinkedOk.ok())
      return llvm::make_error<llvm::StringError>(
          LinkedOk.err, llvm::inconvertibleErrorCode());
    std::ifstream Input(Linked, std::ios::binary);
    std::vector<uint8_t> Bytes(std::istreambuf_iterator<char>(Input), {});
    llvm::object::ELF32LE::Ehdr Header;
    std::memcpy(&Header, Bytes.data(), sizeof(Header));
    Header.e_shoff = 0;
    Header.e_shnum = 0;
    Header.e_shentsize = 0;
    Header.e_shstrndx = llvm::ELF::SHN_UNDEF;
    std::memcpy(Bytes.data(), &Header, sizeof(Header));
    std::ofstream Output(Stripped, std::ios::binary);
    Output.write(reinterpret_cast<const char *>(Bytes.data()), Bytes.size());
    Output.close();
    return ELFLoader().load(Stripped);
  }

  /// Links \p Source as an ARM32 shared library and strips its symbol table,
  /// as an Android JNI library ships: only the dynamic symbols, the PLT, and
  /// the imports remain.
  llvm::Expected<BinaryImage>
  loadStrippedSharedAssembly(const std::string &Name, const std::string &Source,
                             bool StripSections = false,
                             bool WithStart = false) {
    const auto Assembly = tmpFile(Name + ".s");
    std::ofstream(Assembly) << Source;
    const auto Object = tmpFile(Name + ".o");
    const auto Library = tmpFile(Name + ".so");
    const auto Compiled =
        exec(NEVERD_TEST_CLANG, {"-target", "armv7-linux-gnueabi", "-c",
                                 Assembly.string(), "-o", Object.string()});
    if (!Compiled.ok())
      return llvm::make_error<llvm::StringError>(
          Compiled.err, llvm::inconvertibleErrorCode());
    std::vector<std::string> Args{
        "-m", "armelf_linux_eabi", "-shared", "--strip-all", Object.string(),
        "-o", Library.string()};
    if (WithStart)
      Args.insert(Args.end(), {"-e", "_start"});
    const auto LinkedOk = exec("ld.lld", Args);
    if (!LinkedOk.ok())
      return llvm::make_error<llvm::StringError>(
          LinkedOk.err, llvm::inconvertibleErrorCode());
    if (StripSections) {
      std::ifstream Input(Library, std::ios::binary);
      std::vector<uint8_t> Bytes(std::istreambuf_iterator<char>(Input), {});
      Input.close();
      llvm::object::ELF32LE::Ehdr Header;
      std::memcpy(&Header, Bytes.data(), sizeof(Header));
      Header.e_shoff = 0;
      Header.e_shnum = 0;
      Header.e_shstrndx = 0;
      std::memcpy(Bytes.data(), &Header, sizeof(Header));
      std::ofstream Output(Library, std::ios::binary | std::ios::trunc);
      Output.write(reinterpret_cast<const char *>(Bytes.data()), Bytes.size());
    }
    return ELFLoader().load(Library);
  }
};

TEST_F(ELFARM32ModeTest, SectionlessDynamicSymbolsRetainEachInstructionMode) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM mode fixture requires cross-target clang";
  const std::string Source = R"(
.syntax unified
.text
.arm
.p2align 2
.globl arm_add
.type arm_add,%function
arm_add:
  add r0,r0,#7
  bx lr
.size arm_add, .-arm_add
.thumb
.p2align 1
.globl thumb_add
.type thumb_add,%function
.thumb_func
thumb_add:
  adds r0,#9
  bx lr
.size thumb_add, .-thumb_add
)";
  auto Full = loadStrippedSharedAssembly("dynamic-full", Source);
  ASSERT_TRUE(bool(Full)) << llvm::toString(Full.takeError());
  auto Stripped =
      loadStrippedSharedAssembly("dynamic-sectionless", Source, true);
  ASSERT_TRUE(bool(Stripped)) << llvm::toString(Stripped.takeError());
  EXPECT_TRUE(Stripped->Sections.empty());
  EXPECT_EQ(Stripped->Mode, InstructionMode::MixedARMThumb);
  for (const auto &[Name, Mode] :
       {std::pair{"arm_add", InstructionMode::ARM},
        std::pair{"thumb_add", InstructionMode::Thumb}}) {
    SCOPED_TRACE(Name);
    const auto *Symbol = Stripped->findSymbol(Name);
    const auto *Original = Full->findSymbol(Name);
    ASSERT_NE(Symbol, nullptr);
    ASSERT_NE(Original, nullptr);
    EXPECT_EQ(Symbol->Addr, Original->Addr);
    EXPECT_EQ(Stripped->instructionModeAt(Symbol->Addr), Mode);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Symbol->Addr};
    const auto Result = Pipeline().run(*Stripped, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.HighFuncs.size(), 1u);
  }
}

TEST_F(ELFARM32ModeTest, PreservesThumbModeBeforeNormalizingFunctionAddresses) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM mode fixture requires cross-target clang";
  auto Image = loadAssembly(R"(
.syntax unified
.text
.thumb
.globl add32
.type add32,%function
.thumb_func
add32:
  adds r0, r0, r1
  bx lr
.size add32, .-add32
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Mode, InstructionMode::Thumb);
  const auto Symbols = Image->getFunctionSymbols();
  ASSERT_EQ(Symbols.size(), 1u);
  EXPECT_EQ(Symbols.front()->Addr, 0u);
  EXPECT_EQ(Symbols.front()->Size, 4u);
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Image->Arch, Image->Mode));
  const auto *Segment = Image->getSegmentFor(Symbols.front()->Addr);
  ASSERT_NE(Segment, nullptr);
  DecodedInsn Insn{};
  ASSERT_EQ(Dec.decodeOne(Segment->Data.data(), Segment->Data.size(), 0, Insn),
            2);
  EXPECT_STREQ(Insn.Raw->mnemonic, "adds");
}

TEST_F(ELFARM32ModeTest, ARMCodeDoesNotInheritModeFromOddDataOrArbitraryNames) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM mode fixture requires cross-target clang";
  auto Image = loadAssembly(R"(
.syntax unified
.text
.arm
.globl add32
.type add32,%function
add32:
  add r0, r0, r1
  bx lr
.size add32, .-add32
.local $thing
$thing:
  nop
.data
.byte 0
.type odd_data,%object
odd_data:
  .byte 1
.local $t.data
$t.data:
  .byte 2
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Mode, InstructionMode::ARM);
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Image->Arch, Image->Mode));
  const auto *Segment = Image->getSegmentFor(0);
  ASSERT_NE(Segment, nullptr);
  DecodedInsn Insn{};
  ASSERT_EQ(Dec.decodeOne(Segment->Data.data(), Segment->Data.size(), 0, Insn),
            4);
  EXPECT_STREQ(Insn.Raw->mnemonic, "add");
}

TEST_F(ELFARM32ModeTest, MappingSymbolRetainsThumbModeWithoutAFunctionSymbol) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM mode fixture requires cross-target clang";
  auto Image = loadAssembly(R"(
.syntax unified
.text
.thumb
  adds r0, r0, r1
  bx lr
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Mode, InstructionMode::Thumb);
  EXPECT_TRUE(Image->getFunctionSymbols().empty());
}

TEST_F(ELFARM32ModeTest, EmbeddedDataHasNoInstructionMode) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM mode fixture requires cross-target clang";
  auto Image = loadAssembly(R"(
.syntax unified
.text
.arm
.globl arm_before
.type arm_before,%function
arm_before:
  add r0, r0, r1
  bx lr
.size arm_before, .-arm_before
.word 0xe0800001
.thumb
.globl thumb_after
.type thumb_after,%function
.thumb_func
thumb_after:
  adds r0, r0, r1
  bx lr
.size thumb_after, .-thumb_after
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->instructionModeAt(0), InstructionMode::ARM);
  EXPECT_FALSE(Image->instructionModeAt(8));
  EXPECT_EQ(Image->instructionModeAt(12), InstructionMode::Thumb);
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  EXPECT_FALSE(Dec.selectMode(*Image, 8, InstructionMode::ARM));
  EXPECT_TRUE(Dec.selectMode(*Image, 12));
  EXPECT_EQ(Dec.currentMode(), InstructionMode::Thumb);
}

TEST_F(ELFARM32ModeTest, LinkedEntryRetainsModeWithoutSymbolEvidence) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM mode fixture requires cross-target clang";
  for (bool Thumb : {false, true}) {
    SCOPED_TRACE(Thumb);
    auto Image = loadAssembly(std::string(".syntax unified\n.text\n") +
                                  (Thumb ? ".thumb\nadds r0, r0, r1\nbx lr\n"
                                         : ".arm\nadd r0, r0, r1\nbx lr\n"),
                              Thumb ? 0x1001 : 0x1000);
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    EXPECT_EQ(Image->Mode,
              Thumb ? InstructionMode::Thumb : InstructionMode::ARM);
    EXPECT_EQ(Image->Entry, 0x1000u);
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image->Arch, Image->Mode));
    const auto *Segment = Image->getSegmentFor(Image->Entry);
    ASSERT_NE(Segment, nullptr);
    DecodedInsn Insn{};
    ASSERT_EQ(Dec.decodeOne(Segment->Data.data(), Segment->Data.size(),
                            Image->Entry, Insn),
              Thumb ? 2 : 4);
    EXPECT_STREQ(Insn.Raw->mnemonic, Thumb ? "adds" : "add");
  }
}

TEST_F(ELFARM32ModeTest, DirectEntryModeDoesNotCoverUnmarkedCode) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM interworking fixture requires cross-target clang";
  auto Image = loadAssembly(R"(
.syntax unified
.text
.arm
  blx thumb_target
  bx lr
.thumb
.thumb_func
thumb_target:
  adds r0, r0, r1
  bx lr
)",
                            0x1000);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  ASSERT_EQ(Image->Mode, InstructionMode::ARM);
  EXPECT_EQ(Image->instructionModeAt(0x1000), InstructionMode::ARM);
  EXPECT_FALSE(Image->instructionModeAt(0x1000, InstructionMode::Thumb));
  EXPECT_FALSE(Image->instructionModeAt(0x1008));
  EXPECT_EQ(Image->instructionModeAt(0x1008, InstructionMode::Thumb),
            InstructionMode::Thumb);
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  ASSERT_TRUE(Dec.selectMode(*Image, 0x1008, InstructionMode::Thumb));
  EXPECT_EQ(Dec.currentMode(), InstructionMode::Thumb);
}

TEST_F(ELFARM32ModeTest, UnmarkedObjectRequiresAnExactFunctionMode) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM mode fixture requires cross-target clang";

  for (const UnmarkedModeCase &Case : UnmarkedModeCases) {
    SCOPED_TRACE(Case.Name);
    const auto Assembly = tmpFile("unmarked-mode.s");
    std::ofstream(Assembly) << Case.Assembly;
    const auto Object = tmpFile("unmarked-mode.o");
    const auto Compiled =
        exec(NEVERD_TEST_CLANG, {"-target", "armv7-linux-gnueabi", "-c",
                                 Assembly.string(), "-o", Object.string()});
    ASSERT_TRUE(Compiled.ok()) << Compiled.err;

    // Remove the symbol table, including the assembler's ARM/Thumb mapping
    // symbols. The code and its executable section remain intact.
    std::ifstream Input(Object, std::ios::binary);
    std::vector<uint8_t> Bytes(std::istreambuf_iterator<char>(Input), {});
    using ELFT = llvm::object::ELF32LE;
    ELFT::Ehdr Header;
    ASSERT_GE(Bytes.size(), sizeof(Header));
    std::memcpy(&Header, Bytes.data(), sizeof(Header));
    bool Removed = false;
    for (unsigned Index = 0; Index != Header.e_shnum; ++Index) {
      const auto Offset = Header.e_shoff + Index * Header.e_shentsize;
      ASSERT_LE(Offset + Header.e_shentsize, Bytes.size());
      ASSERT_GE(Header.e_shentsize, sizeof(ELFT::Shdr));
      ELFT::Shdr Section;
      std::memcpy(&Section, Bytes.data() + Offset, sizeof(Section));
      if (Section.sh_type != llvm::ELF::SHT_SYMTAB)
        continue;
      std::memset(Bytes.data() + Offset, 0, Header.e_shentsize);
      Removed = true;
    }
    ASSERT_TRUE(Removed);
    std::ofstream Output(Object, std::ios::binary | std::ios::trunc);
    Output.write(reinterpret_cast<const char *>(Bytes.data()), Bytes.size());
    Output.close();

    auto Image = ELFLoader().load(Object);
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    EXPECT_FALSE(Image->instructionModeAt(0));
    BinaryLoadOptions Options;
    Options.ARMFunctionModes[0] = Case.Mode;
    auto Asserted = loadBinary(Object, Options);
    ASSERT_TRUE(static_cast<bool>(Asserted))
        << llvm::toString(Asserted.takeError());
    EXPECT_EQ(Asserted->instructionModeAt(0), Options.ARMFunctionModes[0]);

    for (bool Symbolic : {false, true})
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(Symbolic ? "enhanced" : "ordinary");
        SCOPED_TRACE(LLVM ? "LLVMC" : "HighC");
        const auto CFile = tmpFile("unmarked-mode.c");
        std::vector<std::string> Args{"decompile", "--func=0"};
        if (LLVM)
          Args.push_back("--llvm");
        if (Symbolic)
          Args.push_back("--symbolic-simplify");
        Args.insert(Args.end(), {"-o", CFile.string(), Object.string()});
        const auto Unknown = exec(ndBin(), Args);
        EXPECT_FALSE(Unknown.ok());
        EXPECT_NE(Unknown.err.find("--arm-function-mode"), std::string::npos)
            << Unknown.err;

        Args.insert(Args.begin() + 2, Case.Hint);
        const auto Decompiled = exec(ndBin(), Args);
        ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
        std::ifstream SourceInput(CFile);
        const std::string Source(std::istreambuf_iterator<char>(SourceInput),
                                 {});
        ASSERT_NE(Source.find("sub_0("), std::string::npos) << Source;
        // The fixture adds as 2 * (x | y) - (x ^ y): only symbolic
        // simplification reads that as the sum.
        EXPECT_EQ(Source.find(" ^ ") == std::string::npos, Symbolic) << Source;
        EXPECT_EQ(Source.find(" | ") == std::string::npos, Symbolic) << Source;
        const auto Harness = tmpFile("unmarked-mode-execute.c");
        std::ofstream(Harness) << Source << UnmarkedModeExecutionHarness;
        for (const char *Optimization : {"-O0", "-O2"}) {
          SCOPED_TRACE(Optimization);
          const auto Executable = tmpExecutable("unmarked-mode-execute");
          const auto Recompiled =
              exec(NEVERD_TEST_CLANG,
                   {"-std=c11", Optimization, "-Werror=return-type",
                    "-Werror=implicit-function-declaration",
                    "-fsanitize=undefined", "-fsanitize-trap=undefined",
                    Harness.string(), "-o", Executable.string()});
          ASSERT_TRUE(Recompiled.ok()) << Recompiled.err << "\n" << Source;
          const auto Ran = exec(Executable.string(), {});
          EXPECT_TRUE(Ran.ok()) << Ran.err << "\n" << Source;
        }
      }
  }
}

TEST_F(ELFARM32ModeTest, RejectsConditionalCallRelocation) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM relocation fixture requires cross-target clang";
  auto Image = loadAssembly(R"(
.syntax unified
.section .text.entry,"ax",%progbits
.arm
.globl cond_entry
.type cond_entry,%function
cond_entry:
  cmp r0, #0
call_site:
  .inst 0x1b000000
  bx lr
.reloc call_site, R_ARM_CALL, arm_leaf
.size cond_entry, .-cond_entry
.section .text.leaf,"ax",%progbits
.arm
.globl arm_leaf
.type arm_leaf,%function
arm_leaf:
  add r0, r0, #1
  bx lr
.size arm_leaf, .-arm_leaf
)");
  ASSERT_FALSE(static_cast<bool>(Image));
  EXPECT_NE(
      llvm::toString(Image.takeError()).find("malformed ARM call relocation"),
      std::string::npos);
}

TEST_F(ELFARM32ModeTest, PreservesConditionalBranchRelocation) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM relocation fixture requires cross-target clang";
  auto Image = loadAssembly(R"(
.syntax unified
.section .text.entry,"ax",%progbits
.arm
.globl cond_entry
.type cond_entry,%function
cond_entry:
  cmp r0, #0
  blne arm_leaf
  bx lr
.size cond_entry, .-cond_entry
.section .text.leaf,"ax",%progbits
.arm
.globl arm_leaf
.type arm_leaf,%function
arm_leaf:
  add r0, r0, #1
  bx lr
.size arm_leaf, .-arm_leaf
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const auto *Call = Image->readVA(4, sizeof(uint32_t));
  ASSERT_NE(Call, nullptr);
  uint32_t Encoding = 0;
  std::memcpy(&Encoding, Call, sizeof(Encoding));
  EXPECT_EQ(Encoding & 0xff000000u, 0x1b000000u);
}

TEST_F(ELFARM32ModeTest, FindsDirectInterworkingCallsWithoutSectionMetadata) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM interworking fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  const auto Assembly = tmpFile("stripped-interworking.s");
  std::ofstream(Assembly) << R"(
.syntax unified
.text
.arm
.globl arm_wrapper
.type arm_wrapper,%function
arm_wrapper:
  push {lr}
  blx thumb_leaf
  pop {pc}
.size arm_wrapper, .-arm_wrapper
.word 0xe0800001
.thumb
.globl thumb_leaf
.type thumb_leaf,%function
.thumb_func
thumb_leaf:
  push {lr}
  cbz r0, thumb_call
  adds r0, r0, #0
thumb_call:
  blx arm_leaf
  pop {pc}
.size thumb_leaf, .-thumb_leaf
.arm
.p2align 2
.globl arm_leaf
.type arm_leaf,%function
arm_leaf:
  orr r2, r0, r1
  eor r3, r0, r1
  rsb r0, r3, r2, lsl #1
  bx lr
.size arm_leaf, .-arm_leaf
)";
  const auto Object = tmpFile("stripped-interworking.o");
  const auto Linked = tmpFile("linked-interworking.elf");
  const auto Stripped = tmpFile("stripped-interworking.elf");
  ASSERT_TRUE(
      exec(NEVERD_TEST_CLANG, {"-target", "armv7-linux-gnueabi", "-c",
                               Assembly.string(), "-o", Object.string()})
          .ok());
  ASSERT_TRUE(exec("ld.lld", {"-m", "armelf_linux_eabi", "-e", "arm_wrapper",
                              Object.string(), "-o", Linked.string()})
                  .ok());

  auto LinkedImage = ELFLoader().load(Linked);
  ASSERT_TRUE(static_cast<bool>(LinkedImage))
      << llvm::toString(LinkedImage.takeError());
  const auto Functions = LinkedImage->getFunctionSymbols();
  const auto Leaf = std::find_if(
      Functions.begin(), Functions.end(),
      [](const Symbol *Function) { return Function->Name == "thumb_leaf"; });
  ASSERT_NE(Leaf, Functions.end());
  const va_t LeafVA = (*Leaf)->Addr;
  const auto ARMLeaf = std::find_if(
      Functions.begin(), Functions.end(),
      [](const Symbol *Function) { return Function->Name == "arm_leaf"; });
  ASSERT_NE(ARMLeaf, Functions.end());
  const va_t ARMLeafVA = (*ARMLeaf)->Addr;
  const auto Wrapper = std::find_if(
      Functions.begin(), Functions.end(),
      [](const Symbol *Function) { return Function->Name == "arm_wrapper"; });
  ASSERT_NE(Wrapper, Functions.end());

  std::ifstream Input(Linked, std::ios::binary);
  std::vector<uint8_t> Bytes(std::istreambuf_iterator<char>(Input), {});
  llvm::object::ELF32LE::Ehdr Header;
  ASSERT_GE(Bytes.size(), sizeof(Header));
  std::memcpy(&Header, Bytes.data(), sizeof(Header));
  Header.e_shoff = 0;
  Header.e_shnum = 0;
  Header.e_shentsize = 0;
  Header.e_shstrndx = llvm::ELF::SHN_UNDEF;
  std::memcpy(Bytes.data(), &Header, sizeof(Header));
  std::ofstream Output(Stripped, std::ios::binary);
  Output.write(reinterpret_cast<const char *>(Bytes.data()), Bytes.size());
  Output.close();

  auto Image = ELFLoader().load(Stripped);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  ASSERT_TRUE(Image->Sections.empty());
  EXPECT_EQ(Image->Mode, InstructionMode::MixedARMThumb);
  EXPECT_EQ(Image->instructionModeAt(LeafVA), InstructionMode::Thumb);
  EXPECT_EQ(Image->instructionModeAt(LeafVA + 4), InstructionMode::Thumb);
  EXPECT_EQ(Image->instructionModeAt(ARMLeafVA), InstructionMode::ARM);
  EXPECT_FALSE(Image->instructionModeAt((*Wrapper)->Addr + 12));
  const auto Lifted = exec(ndBin(), {"lift", "--dump-low", Stripped.string()});
  ASSERT_TRUE(Lifted.ok()) << Lifted.err;
  EXPECT_NE(Lifted.out.find(" @ 0x" + llvm::utohexstr(LeafVA)),
            std::string::npos)
      << Lifted.out;
  EXPECT_NE(Lifted.out.find(" @ 0x" + llvm::utohexstr(ARMLeafVA)),
            std::string::npos)
      << Lifted.out;
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVMC" : "HighC");
    const auto CFile = tmpFile(LLVM ? "stripped-llvm.c" : "stripped-high.c");
    std::vector<std::string> Arguments{"decompile"};
    if (LLVM)
      Arguments.push_back("--llvm");
    Arguments.insert(Arguments.end(),
                     {"-o", CFile.string(), Stripped.string()});
    const auto Decompiled = exec(ndBin(), Arguments);
    ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
    std::ifstream Input(CFile);
    const std::string Source(std::istreambuf_iterator<char>(Input), {});
    for (va_t FunctionVA : {(*Wrapper)->Addr, LeafVA, ARMLeafVA})
      EXPECT_NE(Source.find("sub_" + llvm::utohexstr(FunctionVA) + "("),
                std::string::npos)
          << Source;
    EXPECT_EQ(Source.find("/* unknown"), std::string::npos) << Source;
    const auto LeafDecl =
        Source.rfind("sub_" + llvm::utohexstr(ARMLeafVA) + "(");
    ASSERT_NE(LeafDecl, std::string::npos) << Source;
    const auto LeafOpen = Source.find('{', LeafDecl);
    ASSERT_NE(LeafOpen, std::string::npos) << Source;
    const auto LeafClose = Source.find('}', LeafOpen);
    ASSERT_NE(LeafClose, std::string::npos) << Source;
    const auto LeafBody = Source.substr(LeafOpen, LeafClose - LeafOpen);
    EXPECT_NE(LeafBody.find('-'), std::string::npos) << LeafBody;
    EXPECT_NE(LeafBody.find('^'), std::string::npos) << LeafBody;
    EXPECT_NE(LeafBody.find('|'), std::string::npos) << LeafBody;
    {
      std::ofstream Append(CFile, std::ios::app);
      Append << "\nint main(void) { return sub_"
             << llvm::utohexstr((*Wrapper)->Addr) << "(7, 5) == 12 && sub_"
             << llvm::utohexstr((*Wrapper)->Addr)
             << "(0xffffffffu, 2) == 1 ? 0 : 1; }\n";
    }
    const auto Executable =
        tmpExecutable(LLVM ? "stripped-llvm" : "stripped-high");
    const auto Compiled = exec(
        NEVERD_TEST_CLANG, {"-std=c11", "-Werror=implicit-function-declaration",
                            "-O0", CFile.string(), "-o", Executable.string()});
    ASSERT_TRUE(Compiled.ok()) << Compiled.err << "\n" << Source;
    EXPECT_TRUE(exec(Executable.string(), {}).ok());

    // Explicit enhancement must retain the same ARM/Thumb mode recovery.
    Arguments.insert(
        Arguments.begin() + 1,
        {"--func=0x" + llvm::utohexstr(ARMLeafVA), "--symbolic-simplify"});
    const auto Enhanced = exec(ndBin(), Arguments);
    ASSERT_TRUE(Enhanced.ok()) << Enhanced.err;
    std::ifstream EnhancedInput(CFile);
    const std::string EnhancedSource(
        std::istreambuf_iterator<char>(EnhancedInput), {});
    EXPECT_EQ(EnhancedSource.find('^'), std::string::npos) << EnhancedSource;
    EXPECT_EQ(EnhancedSource.find('&'), std::string::npos) << EnhancedSource;
    {
      std::ofstream Append(CFile, std::ios::app);
      Append << "\nint main(void) { return sub_" << llvm::utohexstr(ARMLeafVA)
             << "(7, 5) == 12 && sub_" << llvm::utohexstr(ARMLeafVA)
             << "(0xffffffffu, 2) == 1 ? 0 : 1; }\n";
    }
    const auto EnhancedCompiled = exec(
        NEVERD_TEST_CLANG, {"-std=c11", "-Werror=implicit-function-declaration",
                            "-O0", CFile.string(), "-o", Executable.string()});
    ASSERT_TRUE(EnhancedCompiled.ok()) << EnhancedCompiled.err;
    EXPECT_TRUE(exec(Executable.string(), {}).ok());
  }

  const auto Patched = tmpFile("stripped-patched.elf");
  const auto Patch = exec(ndBin(), {"patch", "--mode=section", "-o",
                                    Patched.string(), Stripped.string()});
  ASSERT_TRUE(Patch.ok()) << Patch.err;
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "patched LLVMC" : "patched HighC");
    const auto CFile =
        tmpFile(LLVM ? "patched-stripped-llvm.c" : "patched-stripped-high.c");
    std::vector<std::string> Arguments{"decompile"};
    if (LLVM)
      Arguments.push_back("--llvm");
    Arguments.insert(Arguments.end(), {"-o", CFile.string(), Patched.string()});
    const auto Decompiled = exec(ndBin(), Arguments);
    ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
    std::ifstream Input(CFile);
    const std::string Source(std::istreambuf_iterator<char>(Input), {});
    EXPECT_EQ(Source.find("/* unknown"), std::string::npos) << Source;
    {
      std::ofstream Append(CFile, std::ios::app);
      Append << "\nint main(void) { return sub_"
             << llvm::utohexstr((*Wrapper)->Addr) << "(7, 5) == 12 && sub_"
             << llvm::utohexstr((*Wrapper)->Addr)
             << "(0xffffffffu, 2) == 1 ? 0 : 1; }\n";
    }
    const auto Executable =
        tmpExecutable(LLVM ? "patched-stripped-llvm" : "patched-stripped-high");
    const auto Compiled = exec(
        NEVERD_TEST_CLANG, {"-std=c11", "-Werror=implicit-function-declaration",
                            "-O0", CFile.string(), "-o", Executable.string()});
    ASSERT_TRUE(Compiled.ok()) << Compiled.err << "\n" << Source;
    EXPECT_TRUE(exec(Executable.string(), {}).ok());
  }

  // A mapped original can still gain generated executable bytes beyond every
  // section. Re-load those bytes and compile both C views of the full image.
  const auto MappedPatched = tmpFile("mapped-patched.elf");
  const auto MappedPatch =
      exec(ndBin(), {"patch", "--mode=section", "-o", MappedPatched.string(),
                     Linked.string()});
  ASSERT_TRUE(MappedPatch.ok()) << MappedPatch.err;
  auto MappedImage = ELFLoader().load(MappedPatched);
  ASSERT_TRUE(static_cast<bool>(MappedImage))
      << llvm::toString(MappedImage.takeError());
  EXPECT_EQ(MappedImage->Mode, InstructionMode::MixedARMThumb);
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "mapped LLVMC" : "mapped HighC");
    const auto CFile =
        tmpFile(LLVM ? "mapped-patched-llvm.c" : "mapped-patched-high.c");
    std::vector<std::string> Arguments{"decompile"};
    if (LLVM)
      Arguments.push_back("--llvm");
    Arguments.insert(Arguments.end(),
                     {"-o", CFile.string(), MappedPatched.string()});
    const auto Decompiled = exec(ndBin(), Arguments);
    ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
    std::ifstream Input(CFile);
    const std::string Source(std::istreambuf_iterator<char>(Input), {});
    EXPECT_EQ(Source.find("/* unknown"), std::string::npos) << Source;
    {
      std::ofstream Append(CFile, std::ios::app);
      Append << "\nint main(void) { return arm_wrapper(7, 5) == 12 && "
                "thumb_leaf(7, 5) == 12 && arm_leaf(7, 5) == 12 && "
                "arm_wrapper(0xffffffffu, 2) == 1 "
                "? 0 : 1; }\n";
    }
    for (const char *Optimization : {"-O0", "-O2"}) {
      SCOPED_TRACE(Optimization);
      const auto Executable = tmpExecutable(
          std::string(LLVM ? "mapped-llvm" : "mapped-high") + Optimization);
      const auto Compiled =
          exec(NEVERD_TEST_CLANG,
               {"-std=c11", "-Werror=implicit-function-declaration",
                Optimization, CFile.string(), "-o", Executable.string()});
      ASSERT_TRUE(Compiled.ok()) << Compiled.err << "\n" << Source;
      EXPECT_TRUE(exec(Executable.string(), {}).ok());
    }
  }
}

TEST_F(ELFARM32ModeTest, AlignedThumbFrameEscapesToARMCall) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM interworking fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  const auto Assembly = tmpFile("aligned-frame.s");
  std::ofstream(Assembly) << R"(
.syntax unified
.text
.arm
.p2align 2
.globl arm_load
.type arm_load,%function
arm_load:
  ldr r0, [r0]
  bx lr
.size arm_load, .-arm_load
.thumb
.p2align 1
.globl align_wrapper
.type align_wrapper,%function
.thumb_func
align_wrapper:
  push {r4,lr}
  sub sp, sp, #32
  mov r4, sp
  bfc r4, #0, #4
  str r0, [r4, #12]
  add r0, r4, #12
  blx arm_load
  add sp, sp, #32
  pop {r4,pc}
.size align_wrapper, .-align_wrapper
)";
  const auto Object = tmpFile("aligned-frame.o");
  const auto Linked = tmpFile("aligned-frame.elf");
  ASSERT_TRUE(
      exec(NEVERD_TEST_CLANG, {"-target", "armv7-linux-gnueabi", "-c",
                               Assembly.string(), "-o", Object.string()})
          .ok());
  ASSERT_TRUE(exec("ld.lld", {"-m", "armelf_linux_eabi", "-e", "align_wrapper",
                              Object.string(), "-o", Linked.string()})
                  .ok());

  const auto Patched = tmpFile("aligned-frame-patched.elf");
  const auto Patch = exec(ndBin(), {"patch", "--mode=section", "-o",
                                    Patched.string(), Linked.string()});
  ASSERT_TRUE(Patch.ok()) << Patch.err;
  for (const auto &Image : {Linked, Patched}) {
    SCOPED_TRACE(Image.string());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM ? "LLVMC" : "HighC");
      const auto CFile =
          tmpFile(LLVM ? "aligned-frame-llvm.c" : "aligned-frame-high.c");
      std::vector<std::string> Arguments{"decompile"};
      if (LLVM)
        Arguments.push_back("--llvm");
      Arguments.insert(Arguments.end(), {"-o", CFile.string(), Image.string()});
      const auto Decompiled = exec(ndBin(), Arguments);
      ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
      std::ifstream Input(CFile);
      const std::string Source(std::istreambuf_iterator<char>(Input), {});
      EXPECT_EQ(Source.find("/* unknown"), std::string::npos) << Source;
      {
        std::ofstream Append(CFile, std::ios::app);
        Append << "\nint main(void) { return align_wrapper(17) == 17 && "
                  "align_wrapper(0x12345678) == 0x12345678 ? 0 : 1; }\n";
      }
      for (const char *Optimization : {"-O0", "-O2"}) {
        SCOPED_TRACE(Optimization);
        const auto Executable = tmpExecutable(
            std::string(LLVM ? "aligned-llvm" : "aligned-high") + Optimization);
        const auto Compiled =
            exec(NEVERD_TEST_CLANG,
                 {"-std=c11", "-Werror=implicit-function-declaration",
                  Optimization, CFile.string(), "-o", Executable.string()});
        ASSERT_TRUE(Compiled.ok()) << Compiled.err << "\n" << Source;
        EXPECT_TRUE(exec(Executable.string(), {}).ok());
      }
    }
  }
}

TEST_F(ELFARM32ModeTest, PointerRoleFollowsOnlyExactEntryForwarding) {
  const uint64_t R0 =
      getTargetRegInfo(Arch::ARM).integerArgumentLayout(false).Registers[0];
  MedVar Entry;
  Entry.Kind = MedVar::Param;
  Entry.Id = -1;
  Entry.RegOff = R0;
  Entry.Size = 4;
  auto MakeFunction = [&](va_t Address) {
    MedFunc Func;
    Func.Entry = Address;
    Func.Params.push_back(Entry);
    return Func;
  };
  auto AddForward = [&](MedFunc &Func, va_t Target, MedVar Arg) {
    MedCallInfo Call;
    Call.TargetAddr = Target;
    Call.Args.push_back(Arg);
    Func.CallInfos.push_back(std::move(Call));
  };

  MedFunc Outer = MakeFunction(0x1000);
  AddForward(Outer, 0x2000, Entry);
  MedFunc Middle = MakeFunction(0x2000);
  AddForward(Middle, 0x3000, Entry);
  MedFunc Leaf = MakeFunction(0x3000);
  MedBlock Body;
  MedOp Load;
  Load.Opcode = NdOp::LOAD;
  Load.NumInputs = 1;
  Load.Inputs[0] = Entry;
  Body.Ops.push_back(Load);
  Leaf.Blocks.push_back(std::move(Body));
  MedFunc Redefined = MakeFunction(0x4000);
  MedVar Later = Entry;
  Later.Kind = MedVar::Reg;
  Later.SSAVer = 1;
  AddForward(Redefined, 0x3000, Later);

  std::vector<MedFunc> Functions{Outer, Middle, Leaf, Redefined};
  propagateForwardedPointerParams(Functions, Arch::ARM);
  for (size_t I : {0u, 1u, 2u}) {
    ASSERT_EQ(Functions[I].TypedParams.size(), 1u);
    ASSERT_TRUE(Functions[I].TypedParams[0].Type);
    EXPECT_EQ(Functions[I].TypedParams[0].Type->Kind, NdTypeKind::Ptr);
  }
  ASSERT_EQ(Functions[3].TypedParams.size(), 1u);
  ASSERT_TRUE(Functions[3].TypedParams[0].Type);
  EXPECT_EQ(Functions[3].TypedParams[0].Type->Kind, NdTypeKind::Int);
}

TEST_F(ELFARM32ModeTest, DoesNotAssignModeToUnreachedBytesInStrippedELF) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  const auto Assembly = tmpFile("unreached.s");
  std::ofstream(Assembly) << R"(
.syntax unified
.text
.arm
.globl arm_entry
.type arm_entry,%function
arm_entry:
  add r0, r0, r1
  bx lr
.size arm_entry, .-arm_entry
.word 0xe0800001
)";
  const auto Object = tmpFile("unreached.o");
  const auto Linked = tmpFile("unreached-linked.elf");
  const auto Stripped = tmpFile("unreached-stripped.elf");
  ASSERT_TRUE(
      exec(NEVERD_TEST_CLANG, {"-target", "armv7-linux-gnueabi", "-c",
                               Assembly.string(), "-o", Object.string()})
          .ok());
  ASSERT_TRUE(exec("ld.lld", {"-m", "armelf_linux_eabi", "-e", "arm_entry",
                              Object.string(), "-o", Linked.string()})
                  .ok());
  std::ifstream Input(Linked, std::ios::binary);
  std::vector<uint8_t> Bytes(std::istreambuf_iterator<char>(Input), {});
  llvm::object::ELF32LE::Ehdr Header;
  ASSERT_GE(Bytes.size(), sizeof(Header));
  std::memcpy(&Header, Bytes.data(), sizeof(Header));
  Header.e_shoff = 0;
  Header.e_shnum = 0;
  Header.e_shentsize = 0;
  Header.e_shstrndx = llvm::ELF::SHN_UNDEF;
  std::memcpy(Bytes.data(), &Header, sizeof(Header));
  std::ofstream Output(Stripped, std::ios::binary);
  Output.write(reinterpret_cast<const char *>(Bytes.data()), Bytes.size());
  Output.close();

  auto Image = ELFLoader().load(Stripped);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Mode, InstructionMode::ARM);
  EXPECT_EQ(Image->instructionModeAt(Image->Entry), InstructionMode::ARM);
  EXPECT_FALSE(Image->instructionModeAt(Image->Entry + 8));
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  EXPECT_FALSE(Dec.selectMode(*Image, Image->Entry + 8));
}

// After a call that does not return comes the caller's literal pool, which
// its own PC-relative load proves is data. Decoded as Thumb, this pool word
// opens a 32-bit instruction across the next function's first one.
TEST_F(ELFARM32ModeTest, StopsAtTheLiteralPoolAfterACallThatDoesNotReturn) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  auto Image = loadStrippedLinkedAssembly("pool", R"(
.syntax unified
.text
.thumb
.globl _start
.type _start,%function
.thumb_func
_start:
  push {r4, lr}
  bl next
  ldr r0, pool
  bl stop
  nop
.p2align 2
pool:
  .word 0xfffb0000
.thumb_func
next:
  adds r0, r0, #1
  bx lr
.thumb_func
stop:
  b stop
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const va_t Entry = Image->Entry & ~va_t(1);
  // push, bl next, ldr, bl stop, nop: the pool starts 14 bytes in, aligned.
  const va_t Pool = Entry + 16;
  EXPECT_FALSE(Image->instructionModeAt(Pool));
  EXPECT_EQ(Image->instructionModeAt(Pool + 4), InstructionMode::Thumb);
}

TEST_F(ELFARM32ModeTest, StillRejectsACallIntoTheMiddleOfAnInstruction) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  auto Image = loadStrippedLinkedAssembly("middle", R"(
.syntax unified
.text
.thumb
.globl _start
.type _start,%function
.thumb_func
_start:
  push {r4, lr}
  bl inner
  bl whole
  pop {r4, pc}
.thumb_func
whole:
  ldr.w r0, [r1, #4]
  bx lr
.set inner, whole + 2
)");
  ASSERT_FALSE(static_cast<bool>(Image));
  const std::string Message = llvm::toString(Image.takeError());
  EXPECT_NE(Message.find("overlaps the instruction at"), std::string::npos)
      << Message;
}

// A routine that ends in exit_group never returns, so what follows a call
// to it is not the caller's: here, a Thumb routine the caller also calls.
TEST_F(ELFARM32ModeTest, StopsAfterACallToARoutineThatExits) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  auto Image = loadStrippedLinkedAssembly("exits", R"(
.syntax unified
.text
.arm
.globl _start
.type _start,%function
_start:
  blx helper
  bl die
.thumb
.thumb_func
helper:
  adds r0, r0, #1
  bx lr
.arm
die:
  ldr r7, =248
  svc #0
  mov r0, r0
.ltorg
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const va_t Entry = Image->Entry & ~va_t(1);
  const va_t Helper = Entry + 8, Die = Entry + 12;
  // `helper` returns, so the caller goes on to call `die`.
  EXPECT_EQ(Image->instructionModeAt(Entry + 4), InstructionMode::ARM);
  EXPECT_EQ(Image->instructionModeAt(Helper), InstructionMode::Thumb);
  EXPECT_EQ(Image->instructionModeAt(Helper + 2), InstructionMode::Thumb);
  EXPECT_EQ(Image->instructionModeAt(Die), InstructionMode::ARM);
  EXPECT_EQ(Image->instructionModeAt(Die + 4), InstructionMode::ARM);
  // The instruction after the exiting system call is never reached.
  EXPECT_FALSE(Image->instructionModeAt(Die + 8));
}

// Nor does a system call the path cannot prove is exit end it: a routine
// that may take either branch returns.
TEST_F(ELFARM32ModeTest, FollowsACallToARoutineThatMayReturn) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  auto Image = loadStrippedLinkedAssembly("returns", R"(
.syntax unified
.text
.arm
.globl _start
.type _start,%function
_start:
  bl maybe
  mov r0, #1
  bl other
  b _start
maybe:
  cmp r0, #0
  bxeq lr
  mov r7, #248
  svc #0
other:
  mov r7, #20
  svc #0
  bx lr
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const va_t Entry = Image->Entry & ~va_t(1);
  EXPECT_EQ(Image->instructionModeAt(Entry + 4), InstructionMode::ARM);
  EXPECT_EQ(Image->instructionModeAt(Entry + 12), InstructionMode::ARM);
  // getpid returns, and so does the routine that makes it.
  EXPECT_EQ(Image->instructionModeAt(Entry + 40), InstructionMode::ARM);
}

// A trap does not go on either, and a call that runs only under a condition
// always may.
TEST_F(ELFARM32ModeTest, StopsAtATrapButNotAfterAConditionalCall) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  auto Image = loadStrippedLinkedAssembly("trap", R"(
.syntax unified
.text
.thumb
.globl _start
.type _start,%function
.thumb_func
_start:
  cmp r0, #0
  it eq
  bleq die
  blx arm_part
  udf #254
.arm
.p2align 2
arm_part:
  add r0, r0, #1
  bx lr
die:
  mov r7, #1
  svc #0
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const va_t Entry = Image->Entry & ~va_t(1);
  // cmp, it, bleq (4), blx (4), udf: the call to `die` falls through, the
  // trap does not, and the padding after it is nobody's.
  EXPECT_EQ(Image->instructionModeAt(Entry + 8), InstructionMode::Thumb);
  EXPECT_EQ(Image->instructionModeAt(Entry + 12), InstructionMode::Thumb);
  EXPECT_FALSE(Image->instructionModeAt(Entry + 14));
  EXPECT_EQ(Image->instructionModeAt(Entry + 16), InstructionMode::ARM);
}

// An Android library calls abort through a PLT veneer in ARM code, and its
// Thumb caller is followed by an ARM routine.  The image has both modes, so
// its PLT is not paired with the imports; the veneer's own instructions
// still say which import it forwards to.
TEST_F(ELFARM32ModeTest, StopsAfterAVeneerToAnImportThatDoesNotReturn) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  auto Image = loadStrippedSharedAssembly("import", R"(
.syntax unified
.text
.thumb
.globl caller
.type caller,%function
.thumb_func
caller:
  push {r4, lr}
  blx callee
  bl abort
.arm
.p2align 2
.globl callee
.type callee,%function
callee:
  add r0, r0, #1
  bx lr
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Mode, InstructionMode::MixedARMThumb);
}

// Runtime helpers use base PCS words even in a hard-float caller. Make
// all four core registers available so every unused lane is observable.
TEST_F(ELFARM32ModeTest, RuntimeHelperCallsRespectCoreWordCounts) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  auto Image = loadStrippedSharedAssembly("runtime_words", R"(
.syntax unified
.arch armv7-a
.eabi_attribute 28, 1  @ Tag_ABI_VFP_args
.text
.macro probe name, target
.globl \name
.type \name,%function
\name:
  push {r4, lr}
  movs r0, #1
  movs r1, #2
  movs r2, #3
  movs r3, #4
  bl \target
  pop {r4, pc}
.size \name, .-\name
.endm
.thumb
probe from_long, __aeabi_l2d
probe to_long, __aeabi_d2lz
probe from_int, __aeabi_i2d
probe from_single, __aeabi_f2d
probe compare_single, __aeabi_fcmplt
.arm
probe shift_pair, __aeabi_llsl
probe add_pair, __aeabi_dadd
probe other, __aeabi_l2d_extra
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVMC" : "HighC");
    std::vector<std::string> Args{"decompile",
                                  tmpFile("runtime_words.so").string()};
    if (LLVM)
      Args.push_back("--llvm");
    const auto C = exec(ndBin(), Args);
    ASSERT_TRUE(C.ok()) << C.err;
    for (const char *Call :
         {"__aeabi_l2d(1, 2)", "__aeabi_d2lz(1, 2)", "__aeabi_i2d(1)",
          "__aeabi_f2d(1)", "__aeabi_fcmplt(1, 2)", "__aeabi_llsl(1, 2, 3)",
          "__aeabi_dadd(1, 2, 3, 4)", "__aeabi_l2d_extra(1, 2, 3, 4)"})
      EXPECT_NE(C.out.find(Call), std::string::npos) << Call << "\n" << C.out;
  }
}

// No instruction reads the high word between the two imports. Both
// words still feed the addition, whose high word alone reaches the caller.
// A local body that writes only r0 cannot promise a second word by name.
TEST_F(ELFARM32ModeTest, RuntimePairReachesTheNextCallThroughThePLT) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  auto Image = loadStrippedSharedAssembly("runtime_pair", R"(
.syntax unified
.arch armv7-a
.eabi_attribute 28, 1  @ Tag_ABI_VFP_args
.text
.thumb
.macro chain name, source
.globl \name
.type \name,%function
.thumb_func
\name:
  push {r4, lr}
  movs r0, #7
  bl \source
  movs r2, #0
  movs r3, #0
  bl __aeabi_dadd
  mov r0, r1
  pop {r4, pc}
.size \name, .-\name
.endm
chain chain_ok, __aeabi_i2d
chain chain_other, __aeabi_i2d_extra
chain chain_single, __aeabi_i2f
.globl __aeabi_ui2d
.type __aeabi_ui2d,%function
.thumb_func
__aeabi_ui2d:
  movs r0,#9
  bx lr
.size __aeabi_ui2d, .-__aeabi_ui2d
chain chain_local, __aeabi_ui2d
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  ASSERT_TRUE(Image->ELFMetadata);
  ASSERT_TRUE(Image->ELFMetadata->Flags & llvm::ELF::EF_ARM_ABI_FLOAT_HARD);
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVMC" : "HighC");
    std::vector<std::string> Args{"decompile",
                                  tmpFile("runtime_pair.so").string()};
    if (LLVM)
      Args.push_back("--llvm");
    const auto C = exec(ndBin(), Args);
    ASSERT_TRUE(C.ok()) << C.err;
    for (std::string_view Name :
         {"chain_ok", "chain_other", "chain_single", "chain_local"}) {
      SCOPED_TRACE(Name);
      const auto Start = neverd::test::cDefinitionAt(C.out, Name);
      ASSERT_NE(Start, std::string::npos) << C.out;
      const auto End = C.out.find("\n}", Start);
      ASSERT_NE(End, std::string::npos) << C.out;
      const auto Body = C.out.substr(Start, End - Start);
      EXPECT_NE(Body.find("__aeabi_dadd("), std::string::npos) << Body;
      EXPECT_EQ(Body.find("__builtin_trap") == std::string::npos,
                Name == "chain_ok")
          << Body;
      if (Name == "chain_ok") {
        EXPECT_NE(Body.find("__aeabi_i2d(7)"), std::string::npos) << Body;
        // The conversion hands on both words. Of the sum only the high one is
        // returned: a member of the pair, or a shift where nothing reads the
        // low word.
        const auto Reads = [&](std::string_view High) {
          size_t Count = 0;
          for (size_t At = Body.find(High); At != std::string::npos;
               At = Body.find(High, At + High.size()))
            ++Count;
          return Count;
        };
        EXPECT_EQ(LLVM ? Reads(".field_1") + Reads(">> 0x20") : Reads(">> 32"),
                  2u)
            << Body;
      }
    }
  }
}

// A successful check leaves its flag in r0 and returns the converted
// double in d0. Only consume passes it straight through to cos. Another
// caller overwrites d0, and the disputed and the contested function have an
// integer reader that returns what it makes of r0, which no return names.
TEST_F(ELFARM32ModeTest, ARMDoubleThroughCheckedPLTCalls) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  auto Image = loadStrippedSharedAssembly("pass_double", R"(
.syntax unified
.arch armv7-a
.fpu vfpv3-d16
.eabi_attribute 28, 1
.text
.thumb
.macro begin name
.globl \name
.type \name,%function
.thumb_func
\name:
.endm
begin store_result
  vstr d0, [r0]
  bx lr
.size store_result, .-store_result
begin store_if_nonnull
  push {r4, lr}
  mov r4, r0
  bl ceil
  cbz r4, 1f
  mov r0, r4
  bl store_result
1:
  movs r0, #1
  pop {r4, pc}
.size store_if_nonnull, .-store_if_nonnull
begin convert
  vmov s0, r0
  vcvt.f64.s32 d0, s0
  bx lr
.size convert, .-convert
.macro wrap name
begin \name
  push {r4, lr}
  mov r4, r0
  ldr r0, [r4, #4]
  bl convert
  ldr r0, [r4]
  cbz r0, 1f
  pop {r4, pc}
1:
  vmov r0, r1, d0
  bl abort
.size \name, .-\name
.endm
wrap through
wrap overwritten
wrap disputed
wrap contested
.macro use name, callee, replace=0
begin \name
  push {r4, lr}
  mov r4, r1
  bl \callee
.if \replace
  vmov.f64 d0, #1.0
.endif
  bl cos
  vstr d0, [r4]
  movs r0, #1
  pop {r4, pc}
.size \name, .-\name
.endm
use consume, through
use independent, overwritten, 1
use ambiguous, disputed
use unsettled, contested
begin conflict
  push {r4, lr}
  bl disputed
  adds r0, #1
  pop {r4, pc}
.size conflict, .-conflict
begin increment
  push {r4, lr}
  bl contested
  add.w r0, r0, #1
  pop {r4, pc}
.size increment, .-increment
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  ASSERT_TRUE(Image->ELFMetadata);
  ASSERT_TRUE(Image->ELFMetadata->Flags & llvm::ELF::EF_ARM_ABI_FLOAT_HARD);
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVMC" : "HighC");
    std::vector<std::string> Args{"decompile",
                                  tmpFile("pass_double.so").string()};
    if (LLVM)
      Args.push_back("--llvm");
    const auto C = exec(ndBin(), Args);
    ASSERT_TRUE(C.ok()) << C.err;
    EXPECT_NE(C.out.find("double through("), std::string::npos) << C.out;
    EXPECT_EQ(C.out.find("double overwritten("), std::string::npos) << C.out;
    EXPECT_EQ(C.out.find("double disputed("), std::string::npos) << C.out;
    EXPECT_EQ(C.out.find("double contested("), std::string::npos) << C.out;
    const auto Caller = neverd::test::cDefinitionAt(C.out, "store_if_nonnull");
    ASSERT_NE(Caller, std::string::npos) << C.out;
    const auto StoreBody =
        C.out.substr(Caller, C.out.find("\n}", Caller) - Caller);
    EXPECT_NE(StoreBody.find("ceil("), std::string::npos) << StoreBody;
    EXPECT_NE(StoreBody.find("store_result("), std::string::npos) << StoreBody;
    EXPECT_EQ(StoreBody.find("__builtin_trap"), std::string::npos) << StoreBody;
    for (std::string_view Name :
         {"through", "consume", "independent", "ambiguous"}) {
      SCOPED_TRACE(Name);
      const auto Start = neverd::test::cDefinitionAt(C.out, Name);
      ASSERT_NE(Start, std::string::npos) << C.out;
      const auto End = C.out.find("\n}", Start);
      ASSERT_NE(End, std::string::npos) << C.out;
      const auto Body = C.out.substr(Start, End - Start);
      // LLVM can fold cos(1.0) to a constant after the overwrite.
      if (Name == "independent")
        EXPECT_NE(Body.find("overwritten("), std::string::npos) << Body;
      else
        EXPECT_NE(Body.find(Name == "through" ? "convert(" : "cos("),
                  std::string::npos)
            << Body;
      EXPECT_EQ(Body.find("__builtin_trap") != std::string::npos,
                Name == "ambiguous")
          << Body;
      if (Name == "consume")
        EXPECT_NE(Body.find("through("), std::string::npos) << Body;
    }
  }
}

TEST_F(ELFARM32ModeTest, ARMGuardedStackForwardingAndRepeatedLoadGuards) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  // The store of r3 in dispatch passes the fifth argument. In fetch
  // every access to r2 is guarded, while fetch_live stores even on the
  // path skipping both loads. Neither IT sequence needs a SELECT.
  // fetch_saved uses r6 as scratch behind the same condition as the
  // post-indexed load; a skipped move supplies no address.
  auto Image = loadStrippedSharedAssembly("guarded_args", R"(
.syntax unified
.arch armv7-a
.text
.thumb
.globl dispatch
.type dispatch,%function
.thumb_func
dispatch:
  push {r7, lr}
  sub sp, #8
  cmp r0, #0
  beq 1f
  str r3, [sp]
  movs r3, #17
  bl five
  add sp,#8
  pop {r7,pc}
1:movs r0,#1
  add sp,#8
  pop {r7,pc}
.size dispatch,.-dispatch
.globl five
.protected five
.type five,%function
.thumb_func
five:
  ldr r12,[sp]
  add r0,r1
  add r0,r2
  add r0,r3
  add r0,r12
  bx lr
.size five,.-five
.globl fetch
.type fetch,%function
.thumb_func
fetch:
  cmp r1,#0
  ittt ne
  ldrne r2,[r0,#16]
  ldrne r2,[r2,#4]
  strne r2,[r1]
  ldr r0,[r0,#16]
  ldr r0,[r0]
  bx lr
.size fetch,.-fetch

.globl fetch_live
.type fetch_live,%function
.thumb_func
fetch_live:
  cmp r1, #0
  itt ne
  ldrne r2, [r0, #16]
  ldrne r2, [r2, #4]
  str r2, [r0]
  bx lr
.size fetch_live, .-fetch_live
.globl fetch_saved
.type fetch_saved,%function
.thumb_func
fetch_saved:
  push {r6, lr}
  cmp r2, #0
  ittt eq
  moveq r6, r1
  ldreq r0, [r6], #4
  cmpeq r0, #1
  bne 1f
  ldr r0, [r6]
1:pop {r6, pc}
.size fetch_saved, .-fetch_saved
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const auto Output = tmpFile("guarded-output.c");
    std::vector<std::string> Args{"decompile", "-o", Output.string(),
                                  tmpFile("guarded_args.so").string()};
    if (LLVM)
      Args.push_back("--llvm");
    const auto C = exec(ndBin(), Args);
    ASSERT_TRUE(C.ok()) << C.err;
    std::ifstream Input(Output);
    const std::string Code(std::istreambuf_iterator<char>(Input), {});
    EXPECT_EQ(Code.find("__builtin_trap"), std::string::npos) << Code;
    EXPECT_EQ(Code.find("neverd.not-decompiled"), std::string::npos) << Code;
    EXPECT_NE(Code.find("five(arg0, arg1, arg2, 0x11, arg3)"),
              std::string::npos)
        << Code;
    EXPECT_NE(Code.find("fetch(void* arg0, void* arg1) {"), std::string::npos)
        << Code;
    EXPECT_NE(Code.find("fetch_saved("), std::string::npos) << Code;
    EXPECT_NE(
        Code.find(LLVM
                      ? "fetch_live(void* arg0, uint32_t arg1, uint32_t arg2) {"
                      : "fetch_live(void* arg0, int32_t arg1, int32_t arg2) {"),
        std::string::npos)
        << Code;
  }
}

// A shared object reaches its own variadic definition through the PLT.
// The register-only tail call must not forward an invented stack tail.
// The other call supplies two actual words beyond the register save area.
TEST_F(ELFARM32ModeTest, OwnPLTVariadicCallsShareOnlyObservedOverflow) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  auto Image = loadStrippedSharedAssembly("variadic_plt", R"(
.syntax unified
.arch armv7-a
.fpu vfpv3
.eabi_attribute 28, 1
.text
.thumb
.globl report
.type report,%function
.thumb_func
report:
  sub sp, #8
  push {r7, lr}
  sub sp, #8
  strd r2, r3, [sp, #16]
  add r2, sp, #16
  str r2, [sp, #4]
  bl sink
  add sp, #8
  pop.w {r7, lr}
  add sp, #8
  bx lr
.size report, .-report
.globl short_call
.type short_call,%function
.thumb_func
short_call:
  movs r1, #2
  movs r2, #17
  movs r3, #23
  vmov d0, r2, r3
  b.w report
.size short_call, .-short_call
.globl long_call
.type long_call,%function
.thumb_func
long_call:
  push {r7, lr}
  sub sp, #8
  movs r1, #56
  movs r2, #32
  strd r2, r1, [sp]
  movs r1, #4
  movs r2, #17
  movs r3, #23
  bl report
  add sp, #8
  pop {r7, pc}
.size long_call, .-long_call
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const auto Output = tmpFile("variadic-output.c");
    std::vector<std::string> Args{"decompile", "-o", Output.string(),
                                  tmpFile("variadic_plt.so").string()};
    if (LLVM)
      Args.push_back("--llvm");
    const auto C = exec(ndBin(), Args);
    ASSERT_TRUE(C.ok()) << C.err;
    std::ifstream Input(Output);
    const std::string Code(std::istreambuf_iterator<char>(Input), {});
    EXPECT_EQ(Code.find("__builtin_trap"), std::string::npos) << Code;
    EXPECT_EQ(Code.find("neverd.not-decompiled"), std::string::npos) << Code;
    EXPECT_NE(Code.find(LLVM ? "short_call(uint32_t arg0) {"
                             : "short_call(int32_t arg0) {"),
              std::string::npos)
        << Code;
    EXPECT_NE(Code.find("report(arg0, 2, 0x11, 0x17, 0, 0)"), std::string::npos)
        << Code;
    EXPECT_NE(Code.find("report(arg0, 4, 0x11, 0x17, 0x20, 0x38)"),
              std::string::npos)
        << Code;
    EXPECT_NE(Code.find("var_0 = arg4;"), std::string::npos) << Code;
    EXPECT_NE(Code.find("var_4 = arg5;"), std::string::npos) << Code;
  }
}

// Use both result words, including mantissa bits that an integer conversion
// would lose. The base PCS passes ldexp's exponent after a pair of words.
// AAPCS-VFP gives the exponent r0 and takes the double from d0.
TEST_F(ELFARM32ModeTest, ExternalDoubleWordsFollowTheImagePCS) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  for (bool VFP : {false, true}) {
    SCOPED_TRACE(VFP ? "VFP" : "base");
    const std::string Name = VFP ? "vfp_double" : "base_double";
    const std::string Source = R"(
.syntax unified
.arch armv7-a
.fpu vfpv3
.eabi_attribute 28, )" + std::to_string(VFP) +
                               R"(
.text
.thumb
.macro probe name
.globl check_\name
.type check_\name,%function
.thumb_func
check_\name:
  push {r4, lr}
  bl \name
)" + (VFP ? "  vmov r0, r1, d0\n" : "") +
                               R"(
  eors r0, r1
  pop {r4, pc}
.size check_\name, .-check_\name
.endm
probe ldexp
probe copysign
probe atof
.globl scale_floor
.type scale_floor,%function
.thumb_func
scale_floor:
  push {r4, lr}
  bl floor
)" + (VFP ? "  movs r0, #3\n" : "  movs r2, #3\n") +
                               R"(
  bl ldexp
)" + (VFP ? "  vmov r0, r1, d0\n" : "") +
                               R"(
  eors r0, r1
  pop {r4, pc}
.size scale_floor, .-scale_floor
)";
    auto Image = loadStrippedSharedAssembly(Name, Source);
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
      const auto Output = tmpFile("double-output.c");
      std::vector<std::string> Args{"decompile", "-o", Output.string(),
                                    tmpFile(Name + ".so").string()};
      if (LLVM)
        Args.push_back("--llvm");
      const auto C = exec(ndBin(), Args);
      ASSERT_TRUE(C.ok()) << C.err;
      std::ifstream Input(Output);
      const std::string Code(std::istreambuf_iterator<char>(Input), {});
      ASSERT_EQ(Code.find("__builtin_trap"), std::string::npos) << Code;
      const auto Harness = tmpFile("double-words.c");
      // Avoid passing a host pointer through a 32-bit guest register.
      // The UCRT declares atof in math.h too, before the fixture macro.
      std::ofstream(Harness) << R"(
#define _GNU_SOURCE 1
#include <math.h>
#include <stdlib.h>
#undef atof
#define atof(s) (0x1.2345681234567p0)
)" << Code << "\n#define VFP "
                             << VFP << R"(
int main(void) {
#if VFP
  uint32_t chained = scale_floor(0x1.2345681234567p0);
  uint32_t scaled = check_ldexp(3, 0x1.2345681234567p0);
  uint32_t signed_bits = check_copysign(0x1.2345681234567p0, -0.0);
#else
  uint32_t chained = scale_floor(0x81234567u, 0x3ff23456u);
  uint32_t scaled = check_ldexp(0x81234567u, 0x3ff23456u, 3);
  uint32_t signed_bits = check_copysign(0x81234567u, 0x3ff23456u, 0, 0x80000000u);
#endif
  return (uint32_t)check_atof(0) != (0x81234567u ^ 0x3ff23456u) ||
         chained != 0x40200000u || scaled != (0x81234567u ^ 0x40223456u) ||
         signed_bits != (0x81234567u ^ 0xbff23456u);
}
)";
      const auto Program = tmpExecutable("double-words");
      std::vector<std::string> Link{"-std=gnu11", "-O2", Harness.string(), "-o",
                                    Program.string()};
      neverd::test::appendHostCLinkFlags(Link, /*LinkMath=*/true);
      const auto Build = exec(NEVERD_TEST_CLANG, Link);
      ASSERT_TRUE(Build.ok()) << Build.err << "\n" << Code;
      const auto Run = exec(Program.string(), {});
      EXPECT_TRUE(Run.ok()) << Run.err << "\n" << Code;
    }
  }
}

// The third double follows two register pairs. A missing stack word
// cannot be supplied by the alignment-gap rule for integer calls.
TEST_F(ELFARM32ModeTest, BasePCSDoubleNeedsBothStackWords) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  auto Image = loadStrippedSharedAssembly("stack_double", R"(
.syntax unified
.arch armv7-a
.text
.thumb
.macro probe name, complete
.globl \name
.type \name,%function
.thumb_func
\name:
  push {r4, lr}
  sub sp, #8
  str r2, [sp]
  .if \complete
    str r3, [sp, #4]
  .endif
  bl fma
  eors r0, r1
  add sp, #8
  pop {r4, pc}
.size \name, .-\name
.endm
probe both_words, 1
probe low_only, 0
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  for (bool LLVM : {false, true}) {
    std::vector<std::string> Args{"decompile",
                                  tmpFile("stack_double.so").string()};
    if (LLVM)
      Args.push_back("--llvm");
    const auto C = exec(ndBin(), Args);
    ASSERT_TRUE(C.ok()) << C.err;
    for (std::string_view Name : {"both_words", "low_only"}) {
      const auto Start = neverd::test::cDefinitionAt(C.out, Name);
      ASSERT_NE(Start, std::string::npos) << C.out;
      const auto End = C.out.find("\n}", Start);
      ASSERT_NE(End, std::string::npos) << C.out;
      const auto Body = C.out.substr(Start, End - Start);
      EXPECT_NE(Body.find("fma("), std::string::npos) << Body;
      EXPECT_EQ(Body.find("__builtin_trap") == std::string::npos,
                Name == "both_words")
          << Body;
    }
  }
}

// The C header returns one signed off64_t. An LLVM caller can use both
// register words or extract only the low word from the same declaration.
TEST_F(ELFARM32ModeTest, LargeFileOffsetReachesBothLLVMWords) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  auto Image = loadStrippedSharedAssembly("offset_pair", R"(
.syntax unified
.arch armv7-a
.text
.thumb
.globl file_offset
.type file_offset,%function
.thumb_func
file_offset:
  push {r4, lr}
  bl ftello64
  eors r0, r1
  pop {r4, pc}
.size file_offset, .-file_offset
.globl low_offset
.type low_offset,%function
.thumb_func
low_offset:
  push {r4, lr}
  bl ftello64
  pop {r4, pc}
.size low_offset, .-low_offset
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const auto Output = tmpFile("offset-output.c");
  const auto C = exec(ndBin(), {"decompile", "--llvm", "-o", Output.string(),
                                tmpFile("offset_pair.so").string()});
  ASSERT_TRUE(C.ok()) << C.err;
  std::ifstream Input(Output);
  const std::string Source(std::istreambuf_iterator<char>(Input), {});
  ASSERT_NE(Source.find("ftello64("), std::string::npos) << Source;
  // Supply a scalar result on hosts whose stdio.h has no GNU large-file API.
  const auto Harness = tmpFile("offset-pair.c");
  std::ofstream(Harness) << R"(
#define _GNU_SOURCE 1
#include <stdint.h>
#include <stdio.h>
static int64_t offset;
static int64_t read_offset(FILE *stream) { return offset; }
#undef ftello64
#define ftello64 read_offset
)" << Source << R"(
int main(void) {
  offset = INT64_C(0x123456789abcdef0);
  if (file_offset(0) != 0x88888888u || low_offset(0) != 0x9abcdef0u)
    return 1;
  offset = -1;
  return file_offset(0) != 0 || low_offset(0) != UINT32_MAX;
}
)";
  const auto Executable = tmpExecutable("offset-pair");
  const auto Compiled =
      exec(NEVERD_TEST_CLANG,
           {"-std=c11", "-O2", Harness.string(), "-o", Executable.string()});
  ASSERT_TRUE(Compiled.ok()) << Compiled.err << "\n" << Source;
  const auto Ran = exec(Executable.string(), {});
  EXPECT_TRUE(Ran.ok()) << Ran.err << "\n" << Source;
}

// An unknown r4 is passed in r0 ahead of two actual arguments. A callee
// can ignore it only if no byte is observed and its return cannot carry
// the incoming r0 back to the caller.
TEST_F(ELFARM32ModeTest, UnreadFirstWordNeedsADefiniteResultOverwrite) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  auto Image = loadStrippedSharedAssembly("first_word", R"(
.syntax unified
.arch armv7-a
.text
.thumb
.macro probe caller, callee
.globl \caller
.type \caller,%function
.thumb_func
\caller:
  push {r4, lr}
  movs r1, #3
  movs r2, #5
  mov r0, r4
  bl .L\callee
  pop {r4, pc}
.size \caller, .-\caller
.globl \callee
.type \callee,%function
.thumb_func
\callee:
.L\callee:
.endm
.macro spill caller, callee, store, read
probe \caller, \callee
  push {r7, lr}
  sub sp, #8
  add r7, sp, #0
  \store r0, [r7, #4]
.if \read == 2  @ reuse the register
  uxtb r3, r0
.endif
  adds r0, r1, r2
.if \read == 1  @ read the saved byte
  ldrb r3, [r7, #4]
.endif
.if \read
  adds r0, r3
.endif
  adds r7, #8
  mov sp, r7
  pop {r7, pc}
.endm
spill discard, sink_drop, strb, 0
spill half, sink_half, strh, 0
spill observed, sink_read, strb, 1
spill reused, sink_reuse, strb, 2
probe clean, sink_clean
  adds r0, r1, r2
  bx lr
probe passback, sink_return
  cmp r1, r2
  beq 1f
  movs r0, #7
1:
  bx lr
probe narrow, sink_narrow
  movt r0, #7
  adds r0, r0, r1
  adds r0, r0, r2
  bx lr
probe forward, sink_forward
  push {r4, lr}
  adds r4, r1, r2
  bl .Lsink_narrow
  adds r0, r4
  pop {r4, pc}
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVMC" : "HighC");
    std::vector<std::string> Args{"decompile",
                                  tmpFile("first_word.so").string()};
    if (LLVM)
      Args.push_back("--llvm");
    const auto C = exec(ndBin(), Args);
    ASSERT_TRUE(C.ok()) << C.err;
    for (std::string Name : {"discard", "half", "clean", "observed", "reused",
                             "passback", "narrow", "forward"}) {
      SCOPED_TRACE(Name);
      const auto Start = neverd::test::cDefinitionAt(C.out, Name);
      ASSERT_NE(Start, std::string::npos) << C.out;
      const auto End = C.out.find("\n}", Start);
      ASSERT_NE(End, std::string::npos) << C.out;
      const auto Body = C.out.substr(Start, End - Start);
      const bool Unread =
          Name == "discard" || Name == "half" || Name == "clean";
      EXPECT_EQ(Body.find("__builtin_trap") == std::string::npos, Unread)
          << Body;
      if (Unread)
        EXPECT_NE(Body.find("(0, 3, 5)"), std::string::npos) << Body;
    }
  }
}

TEST_F(ELFARM32ModeTest, OwnPLTBindingProvesOnlyUnreadArgumentGaps) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross-assembler and ELF linker required";
  auto Image = loadStrippedSharedAssembly("pair_gap", R"(
.syntax unified
.arch armv7-a
.text
.thumb
.globl word_sink
.type word_sink,%function
.thumb_func
word_sink:
  ldr r1, [r0]
  strd r2, r3, [r1]
  bx lr
.size word_sink, .-word_sink

.globl word_reader
.type word_reader,%function
.thumb_func
word_reader:
  str r1, [r0, #4]
  ldr r1, [r0]
  strd r2, r3, [r1]
  bx lr
.size word_reader, .-word_reader

.macro caller name, target
.globl \name
.type \name,%function
.thumb_func
\name:
  push {r4,lr}
  mov r4, r0
  bl external_step
  mov r0, r4
  movs r2, #23
  movs r3, #7
  bl \target
  movs r0, #1
  pop {r4,pc}
.size \name, .-\name
.endm
caller pass_pair, word_sink
caller pass_words, word_reader
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVMC" : "HighC");
    std::vector<std::string> Args{"decompile", tmpFile("pair_gap.so").string()};
    if (LLVM)
      Args.push_back("--llvm");
    const auto C = exec(ndBin(), Args);
    ASSERT_TRUE(C.ok()) << C.err;
    for (bool Read : {false, true}) {
      const auto Start =
          neverd::test::cDefinitionAt(C.out, Read ? "pass_words" : "pass_pair");
      ASSERT_NE(Start, std::string::npos) << C.out;
      const auto End = C.out.find("\n}", Start);
      ASSERT_NE(End, std::string::npos) << C.out;
      const auto Body = C.out.substr(Start, End - Start);
      EXPECT_NE(Body.find(Read ? "word_reader(" : "word_sink("),
                std::string::npos)
          << Body;
      EXPECT_EQ(Body.find("__builtin_trap") != std::string::npos, Read) << Body;
      if (!Read)
        EXPECT_NE(Body.find(", 0, 0x17, 7)"), std::string::npos) << Body;
    }
  }
}

TEST_F(ELFARM32ModeTest, OwnPLTPairNeedsAReaderAndAProvider) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross-assembler and ELF linker required";
  auto Image = loadStrippedSharedAssembly("observed_pair", R"(
.syntax unified
.arch armv7-a
.text
.thumb
.globl pair_value
.type pair_value,%function
.thumb_func
pair_value:
  adds r0, #1
  lsrs r1, r0, #28
  bx lr
.size pair_value, .-pair_value
.globl scalar_result
.type scalar_result,%function
.thumb_func
scalar_result:
  adds r0, #2
  bx lr
.size scalar_result, .-scalar_result
.macro read name, target
.globl \name
.type \name,%function
.thumb_func
\name:
  push {r4,lr}
  bl \target
  eors r0, r1
  pop {r4,pc}
.size \name, .-\name
.endm
read use_pair, pair_value
read use_scalar, scalar_result

.macro checked_pair name, high_first
.globl \name
.type \name,%function
.thumb_func
\name:
  push {r4, lr}
  .if \high_first
    lsrs r1, r0, #28
  .else
    adds r0, #1
  .endif
  cmp r0, #7
  beq 1f
  .if \high_first
    adds r0, #1
  .else
    lsrs r1, r0, #28
  .endif
  pop {r4, pc}
1:
  bl abort
.size \name, .-\name
.endm
checked_pair high_first, 1
checked_pair low_first, 0
read use_high_first, high_first
read use_low_first, low_first

.globl use_branch
.type use_branch,%function
.thumb_func
use_branch:
  push {r4,lr}
  bl pair_value
  cmp r1, #6
  bls .Lminus
  adds r0, r1
  pop {r4,pc}
.Lminus:
  subs r0, r1
  pop {r4,pc}
.size use_branch, .-use_branch

.macro guarded_read name, target
.globl \name
.type \name,%function
.thumb_func
\name:
  push {r4,lr}
  mov r4, r1
  bl \target
  cbz r4, 2f
  cmp r1, #6
  bls 1f
  adds r0, r1
  pop {r4,pc}
1:
  subs r0, r1
  pop {r4,pc}
2:
  movs r0, #13
  pop {r4,pc}
.size \name, .-\name
.endm
guarded_read use_checked, pair_value
guarded_read use_missing, scalar_result

.globl use_split
.type use_split,%function
.thumb_func
use_split:
  push {r4, r5, r6, lr}
  mov r4, r1
  bl pair_value
  mov r5, r0
  mov r0, r4
  cmp r0, #1
  bne .Lskip
  mov r0, r5
  mov r6, r1
  eors r0, r6
.Lskip:
  pop {r4, r5, r6, pc}
.size use_split, .-use_split

.macro wrapper name, replace
.globl \name
.type \name,%function
.thumb_func
\name:
  push {r4, lr}
  mov r4, r1
  bl pair_value
  cmp r4, #7
  beq 2f
  cmp r4, #13
  bne 1f
2:
  bl abort
1:
  .if \replace
    movs r0, #17
  .endif
  pop {r4, pc}
.size \name, .-\name
.globl save_\name
.type save_\name,%function
.thumb_func
save_\name:
  push {r4, lr}
  sub sp, #8
  bl \name
  strd r0, r1, [sp]
  eors r0, r1
  add sp, #8
  pop {r4, pc}
.size save_\name, .-save_\name
.endm
wrapper forward_pair, 0
wrapper change_low, 1

.globl restored_pair
.type restored_pair,%function
.thumb_func
restored_pair:
  push {r4, r5, r6, lr}
  mov r4, r1
  bl pair_value
  cmp r4, #7
  beq .Lsave
.Lresult:
  pop {r4, r5, r6, pc}
.Lsave:
  mov r5, r0
  mov r6, r1
  movs r0, #11
  movs r1, #12
  bl scalar_result
  mov r0, r5
  mov r1, r6
  b .Lresult
.size restored_pair, .-restored_pair
read use_restored, restored_pair

.globl select_pair
.type select_pair,%function
.thumb_func
select_pair:
  push {r4, lr}
  cmp r1, #0
  beq .Lplain
  bl restored_pair
  b .Lread
.Lplain:
  bl pair_value
.Lread:
  eors r0, r1
  pop {r4, pc}
.size select_pair, .-select_pair

.globl unused_word
.type unused_word,%function
.thumb_func
unused_word:
  adds r0, #3
  movs r1, #5
  bx lr
.size unused_word, .-unused_word

.globl discard_loop
.type discard_loop,%function
.thumb_func
discard_loop:
  push {r4, lr}
  mov r4, r0
  movs r1, #1
  b .Lcheck
.Lcall:
  mov r0, r4
  bl unused_word
.Lcheck:
  subs r4, #1
  bhi .Lcall
  movs r1, #0
  pop {r4, pc}
.size discard_loop, .-discard_loop

.macro pass name, provider
.globl \name
.type \name,%function
.thumb_func
\name:
  push {r4, lr}
  mov r4, r1
  bl \provider
  mov r2, r4
  bl combine
  pop {r4, pc}
.size \name, .-\name
.endm
pass pass_checked, pair_value
pass pass_scratch, unused_word
.globl combine
.protected combine
.type combine,%function
.thumb_func
combine:
  eor r0, r1
  adds r0, r2
  bx lr
.size combine, .-combine
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVMC" : "HighC");
    const auto Output = tmpFile("observed-pair.c");
    std::vector<std::string> Args{"decompile", "-o", Output.string(),
                                  tmpFile("observed_pair.so").string()};
    if (LLVM)
      Args.push_back("--llvm");
    const auto C = exec(ndBin(), Args);
    ASSERT_TRUE(C.ok()) << C.err;
    std::ifstream Input(Output);
    const std::string Source(std::istreambuf_iterator<char>(Input), {});
    const std::string Prefix = LLVM ? "uint" : "int";
    EXPECT_NE(Source.find(Prefix + "64_t pair_value("), std::string::npos)
        << Source;
    // An explicit reader of an unwritten R1 and a loop that discards a
    // defined R1 both fail to justify a pair.
    EXPECT_NE(Source.find(Prefix + "32_t scalar_result("), std::string::npos)
        << Source;
    EXPECT_NE(Source.find(Prefix + "32_t unused_word("), std::string::npos)
        << Source;
    // A saved pair at the caller cannot prove that a wrapper preserved
    // both words. The call and every path to a return must agree.
    EXPECT_NE(Source.find(Prefix + "64_t forward_pair("), std::string::npos)
        << Source;
    EXPECT_NE(Source.find(Prefix + "32_t change_low("), std::string::npos)
        << Source;
    for (const auto *Name : {"use_pair", "use_branch", "use_split"}) {
      const auto Start = neverd::test::cDefinitionAt(Source, Name);
      ASSERT_NE(Start, std::string::npos) << Source;
      const auto End = Source.find("\n}", Start);
      ASSERT_NE(End, std::string::npos) << Source;
      const auto Body = Source.substr(Start, End - Start);
      EXPECT_NE(Body.find("= pair_value("), std::string::npos) << Body;
      EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Body;
    }

    // A status check can precede both reads, and combine can consume
    // the pair without any intervening move. A separate caller proves
    // the pair for pair_value. The scalar result has no high word and
    // the scratch write in unused_word has no independent pair reader.
    for (std::string_view Name :
         {"use_checked", "use_missing", "pass_checked", "pass_scratch"}) {
      const auto Start = neverd::test::cDefinitionAt(Source, Name);
      ASSERT_NE(Start, std::string::npos) << Source;
      const auto End = Source.find("\n}", Start);
      ASSERT_NE(End, std::string::npos) << Source;
      const auto Body = Source.substr(Start, End - Start);
      EXPECT_EQ(Body.find("__builtin_trap") == std::string::npos,
                Name == "use_checked" || Name == "pass_checked")
          << Body;
    }

    // The high word of a pair forwarded through a conditional epilogue
    // must reach both the wrapper's caller and the caller's XOR.
    const auto Harness = tmpFile("observed-pair-run.c");
    std::ofstream(Harness) << Source << R"(
int main(void) {
  if (forward_pair(0x71234567, 1) != INT64_C(0x771234568))
    return 1;
  if (save_forward_pair(0x71234567, 1) != (0x71234568 ^ 7))
    return 2;
  if (use_split(0x71234567, 1) != (0x71234568 ^ 7) ||
      use_split(0x71234567, 2) != 2)
    return 3;
  // The increment changes the top nibble between the two definitions.
  if (use_high_first(0x6fffffff) != (0x70000000 ^ 6))
    return 4;
  if (use_low_first(0x6fffffff) != (0x70000000 ^ 7))
    return 5;
  if (use_restored(0x71234567, 7) != (0x71234568 ^ 7))
    return 6;
  if (use_checked(0x71234567, 1) != 0x71234568 + 7 ||
      use_checked(0x51234567, 1) != 0x51234568 - 5 ||
      use_checked(0x71234567, 0) != 13)
    return 7;
  if (pass_checked(0x71234567, 5) != (0x71234568 ^ 7) + 5)
    return 8;
  return select_pair(0x71234567, 0) != (0x71234568 ^ 7) ||
         select_pair(0x71234567, 7) != (0x71234568 ^ 7);
}
)";
    const auto Executable = tmpExecutable("observed-pair");
    const auto Compiled =
        exec(NEVERD_TEST_CLANG, {"-std=gnu11", "-O2", Harness.string(), "-o",
                                 Executable.string()});
    ASSERT_TRUE(Compiled.ok()) << Compiled.err << "\n" << Source;
    const auto Ran = exec(Executable.string(), {});
    EXPECT_TRUE(Ran.ok()) << Ran.err << "\n" << Source;
  }
}

TEST_F(ELFARM32ModeTest, SameThumbPredicateGuardsTheMoveAndComparison) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross-assembler and ELF linker required";
  auto Image = loadStrippedSharedAssembly("guarded_compare", R"(
.syntax unified
.arch armv7-a
.text
.thumb
.globl gated_cmp
.type gated_cmp,%function
.thumb_func
gated_cmp:
  push {r4, lr}
  mov r4, r0
  bl get_token
  ldr r0, [r4]
  cmp r0, #44
  itt ne
  movwne r1, #267
  cmpne r0, r1
  bne .Lno
  movs r0, #1
  pop {r4,pc}
.Lno:
  movs r0, #0
  pop {r4,pc}
.size gated_cmp, .-gated_cmp
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVMC" : "HighC");
    std::vector<std::string> Args{"decompile",
                                  tmpFile("guarded_compare.so").string()};
    if (LLVM)
      Args.push_back("--llvm");
    const auto C = exec(ndBin(), Args);
    ASSERT_TRUE(C.ok()) << C.err;
    EXPECT_NE(neverd::test::cDefinitionAt(C.out, "gated_cmp"),
              std::string::npos);
    EXPECT_NE(C.out.find("0x2C"), std::string::npos) << C.out;
    EXPECT_NE(C.out.find("0x10B"), std::string::npos) << C.out;
    EXPECT_EQ(C.out.find("__builtin_trap"), std::string::npos) << C.out;
  }
}

TEST_F(ELFARM32ModeTest, OnlyAFrameGuardComparisonLeavesNoIntegerResult) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross-assembler and ELF linker required";
  auto Image = loadStrippedSharedAssembly("guarded", R"(
.syntax unified
.arch armv7-a
.fpu vfpv3
.text
.thumb
.macro guarded name, symbol, failure, result, offset
.p2align 2
.globl \name
.type \name,%function
.thumb_func
\name:
  push {r7, lr}
  sub sp, #8
  ldr r1, .Lsave_offset\@
.Lsave_pc\@:
  add r1, pc
  ldr r1, [r1]
  ldr r1, [r1]
  str r1, [sp, #4]
  ldr r1, [r0]
  adds r1, #1
  str r1, [r0]
  str r1, [sp]
  ldr r0, [sp, #\offset]
  ldr r1, .Lcheck_offset\@
.Lcheck_pc\@:
  add r1, pc
  ldr r1, [r1]
  ldr r1, [r1]
.if \result == 2
  vmov.f64 d0, #1.0
.endif
  cmp r1, r0
.if \result == 1
  bne .Lfailed\@
  movs r0, #17
  add sp, #8
  pop {r7, pc}
.else
  itt eq
  addeq sp, #8
  popeq {r7, pc}
.endif
.Lfailed\@:
  bl \failure
.p2align 2
.Lsave_offset\@:
  .long \symbol(GOT_PREL)-(.Lsave_pc\@+4-.)
.Lcheck_offset\@:
  .long \symbol(GOT_PREL)-(.Lcheck_pc\@+4-.)
.size \name, .-\name
.endm

guarded bump_count, __stack_chk_guard, __stack_chk_fail, 0, 4
guarded bump_value, __stack_chk_guard, __stack_chk_fail, 1, 4
guarded other_global, other_guard, __stack_chk_fail, 0, 4
guarded other_exit, __stack_chk_guard, abort, 0, 4
guarded other_slot, __stack_chk_guard, __stack_chk_fail, 0, 0
guarded fp_result, __stack_chk_guard, __stack_chk_fail, 2, 4
guarded observed_guard, __stack_chk_guard, __stack_chk_fail, 0, 4

.globl read_guard
.type read_guard,%function
.thumb_func
read_guard:
  push {r7, lr}
  bl observed_guard
  adds r0, #1
  pop {r7, pc}
.size read_guard, .-read_guard
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVMC" : "HighC");
    std::vector<std::string> Args{"decompile", tmpFile("guarded.so").string()};
    if (LLVM)
      Args.push_back("--llvm");
    const auto C = exec(ndBin(), Args);
    ASSERT_TRUE(C.ok()) << C.err;
    EXPECT_EQ(C.out.find("__builtin_trap"), std::string::npos) << C.out;
    EXPECT_EQ(C.out.find("void fp_result("), std::string::npos) << C.out;
    EXPECT_NE(C.out.find("void bump_count("), std::string::npos) << C.out;
    EXPECT_NE(C.out.find("__stack_chk_fail()"), std::string::npos) << C.out;
    for (const char *Name : {"bump_value", "other_global", "other_exit",
                             "other_slot", "observed_guard"}) {
      const std::string Type = LLVM ? "uint32_t " : "int32_t ";
      EXPECT_NE(C.out.find(Type + Name + "("), std::string::npos)
          << Name << C.out;
    }
  }
}

// A mixed ARM/Thumb image pairs its ARM PLT with the imports as a
// single-mode one does: a Thumb caller's `blx` reaches the same stub, and
// without the pairing each of its import calls read as an unnamed routine.
TEST_F(ELFARM32ModeTest, MixedImagePairsItsPLTWithTheImports) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  auto Image = loadStrippedSharedAssembly("mixed_plt", R"(
.syntax unified
.text
.thumb
.globl caller
.type caller,%function
.thumb_func
caller:
  push {r4, lr}
  bl puts
  pop {r4, pc}
.arm
.p2align 2
.globl arm_side
.type arm_side,%function
arm_side:
  bx lr
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Mode, InstructionMode::MixedARMThumb);
  std::vector<va_t> Stubs;
  for (const auto &[Stub, Import] : Image->ImportStubIndices)
    if (Image->Imports[Import].Name == "puts")
      Stubs.push_back(Stub);
  ASSERT_EQ(Stubs.size(), 1u);
  const Section *Plt = Image->getSectionFor(Stubs.front());
  ASSERT_NE(Plt, nullptr);
  EXPECT_EQ(Plt->Name, ".plt");
}

// A Thumb tail call to an import enters the ARM PLT through the thunk lld
// writes for it (`__ThumbV7PILongThunk_puts`, a symbol the stripped library
// no longer has), which stands for the import as the PLT entry does.
// A stripped library keeps no symbol for its own routines, but the code
// pointers it stores still carry bit 0: the dynamic linker calls the init
// array's entries as `blx` does, and a relocated slot with bit 0 set holds
// a Thumb code address.  What they address is decoded in that mode.  No
// exception index lists this library's routines, so an untagged slot of its
// data that names what reads as the start of an ARM routine names one.
TEST_F(ELFARM32ModeTest, StoredCodePointersStateTheModeOfStrippedRoutines) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  auto Image = loadStrippedSharedAssembly("code_pointers", R"(
.syntax unified
.text
.thumb
.type through_slot,%function
.thumb_func
through_slot:
  adds r0, r0, #1
  adds r0, r0, #2
  bx lr
.thumb
.type thumb_constructor,%function
.thumb_func
thumb_constructor:
  movs r0, #1
  bx lr
.arm
.p2align 2
.type arm_constructor,%function
arm_constructor:
  mov r0, #0
  add r0, r0, #1
  bx lr
.arm
.p2align 2
.type untagged,%function
untagged:
  mov r0, #2
  bx lr
.section .init_array,"aw",%init_array
.p2align 2
  .word arm_constructor
  .word thumb_constructor
.data
.p2align 2
  .word through_slot
  .word untagged
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_TRUE(Image->LoadDiagnostics.empty());
  ASSERT_EQ(Image->DynInfo.InitArray.size(), 2u);
  const va_t ARMConstructor = Image->DynInfo.InitArray[0];
  const va_t ThumbConstructor = Image->DynInfo.InitArray[1];
  const Section *Data = nullptr;
  for (const Section &Sec : Image->Sections)
    if (Sec.Name == ".data")
      Data = &Sec;
  ASSERT_NE(Data, nullptr);
  const uint8_t *Slots = Image->readVA(Data->VA, 8);
  ASSERT_NE(Slots, nullptr);
  const uint32_t TaggedSlot = readLE<uint32_t>(Slots);
  const uint32_t UntaggedSlot = readLE<uint32_t>(Slots + 4);
  ASSERT_EQ(TaggedSlot & 1u, 1u);
  ASSERT_EQ(UntaggedSlot & 1u, 0u);
  const va_t ThroughSlot = TaggedSlot & ~1u;

  EXPECT_EQ(Image->instructionModeAt(ThroughSlot), InstructionMode::Thumb);
  EXPECT_EQ(Image->instructionModeAt(ThroughSlot + 2), InstructionMode::Thumb);
  EXPECT_EQ(Image->instructionModeAt(ThumbConstructor), InstructionMode::Thumb);
  EXPECT_EQ(Image->instructionModeAt(ARMConstructor), InstructionMode::ARM);
  EXPECT_EQ(Image->instructionModeAt(ARMConstructor + 4), InstructionMode::ARM);
  EXPECT_EQ(Image->instructionModeAt(UntaggedSlot), InstructionMode::ARM);
}

TEST_F(ELFARM32ModeTest, AnUntaggedLiteralNeedsACallThroughItsRegister) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  auto Image = loadStrippedSharedAssembly("blx_pc", R"(
.syntax unified
.text
.arm
.globl caller
.type caller,%function
caller:
  push {r4, r5, r6, lr}
  ldr r5, .Lcall
.Ladd:
  add r5, pc, r5
  ldr r4, .Luncalled
.Lother:
  add r4, r4, pc
  bl .Lhelper
  blx r5
  pop {r4, r5, r6, pc}
.Lhelper:
  bx lr
.Lcall:
  .word .Lbody - (.Ladd + 8)
.Luncalled:
  .word .Lotherbody - (.Lother + 8)
.Lbody:
  mov r0, #3
  bx lr
.Lotherbody:
  mov r0, #4
  bx lr
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  va_t Caller = InvalidVA;
  for (const auto &Exp : Image->Exports)
    if (Exp.Name == "caller")
      Caller = Exp.Addr;
  ASSERT_NE(Caller, InvalidVA);
  const va_t Body = Caller + 11 * sizeof(uint32_t);
  EXPECT_EQ(Image->instructionModeAt(Body), InstructionMode::ARM);
  EXPECT_TRUE(Image->ARMVeneerTargets.count(Body));
  EXPECT_FALSE(Image->ARMVeneerTargets.count(Body + 8));
}

TEST_F(ELFARM32ModeTest, ThumbUnwindLeafNeedsMatchingSaveAndRestore) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";

  const auto Check = [&](std::string Name, std::string Save, std::string Body,
                         bool Match, std::string Load = "ldr r2, [r2, #-12]") {
    SCOPED_TRACE(Name);
    auto Image = loadStrippedSharedAssembly(Name, R"(
.syntax unified
.text
.thumb
.p2align 2
.globl anchor
.type anchor,%function
.thumb_func
anchor:
  movs r0, #1
  bx lr
.type hidden,%function
.thumb_func
hidden:
  .fnstart
)" + Save + R"(
  ldr r2, [r1]
  push {r4}
  str r2, [r0]
)" + Load + "\n" + Body + R"(
  str r2, [r0]
  bx lr
  nop
  .fnend
)");
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    va_t Entry = InvalidVA;
    for (const auto &Exp : Image->Exports)
      if (Exp.Name == "anchor")
        Entry = Exp.Addr + sizeof(uint32_t);
    ASSERT_NE(Entry, InvalidVA);
    const auto *Fn = Image->ExceptionMetadata.findFunction(Entry);
    ASSERT_NE(Fn, nullptr);
    ASSERT_EQ(Fn->CodeRange.Begin, Entry);
    if (Match) {
      EXPECT_EQ(Image->instructionModeAt(Entry), InstructionMode::Thumb);
      EXPECT_EQ(Image->instructionModeAt(Fn->CodeRange.End - 4),
                InstructionMode::Thumb);
    } else {
      EXPECT_FALSE(Image->instructionModeAt(Entry));
    }
    EXPECT_FALSE(Image->instructionModeAt(Fn->CodeRange.End - 2));
  };
  Check("saved_leaf", ".save {r4}", "ldr.w r4, [sp], #4", true);
  // The ARM interpretation also decodes through the whole range.
  Check("both_modes", ".save {r4}", "pop {r4}\n movs r0, #0\n movs r2, #1",
        false, "movs r2, #0");
  Check("extra_tail", ".save {r4}", "ldr.w r4, [sp], #4\n mov r0, r2", false);
  Check("wrong_save", ".save {r5}", "ldr.w r4, [sp], #4", false);
  Check("wrong_restore", ".save {r4}", "ldr.w r5, [sp], #4", false);
  Check("early_exit", ".save {r4}", "bx lr\n pop {r4}", false);
  Check("clobbered", ".save {r4}", "pop {r4}\n movs r4, #1", false);
  Check("no_unwind", ".cantunwind", "ldr.w r4, [sp], #4", false);
}

TEST_F(ELFARM32ModeTest, ThumbUnwindFrameNeedsMatchingStackAndReturn) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";

  const auto Check = [&](std::string Name, std::string Body, bool Match) {
    SCOPED_TRACE(Name);
    auto Image = loadStrippedSharedAssembly(Name, R"(
.syntax unified
.text
.thumb
.p2align 2
.globl anchor
.type anchor,%function
.thumb_func
anchor:
.Lcall:
  movs r0, #1
  bx lr
.type hidden,%function
.thumb_func
hidden:
  .fnstart
  .save {r7, lr}
  push {r7, lr}
  .pad #8
  sub sp, #8
  .setfp r7, sp
  add r7, sp, #0
  mov r3, r0
  str r2, [r0]
  ldr r2, [r2, #-12]
)" + Body + R"(
  mov sp, r7
  pop {r7, pc}
  .fnend
)");
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    va_t Entry = InvalidVA;
    for (const auto &Exp : Image->Exports)
      if (Exp.Name == "anchor")
        Entry = Exp.Addr + sizeof(uint32_t);
    ASSERT_NE(Entry, InvalidVA);
    const auto *Fn = Image->ExceptionMetadata.findFunction(Entry);
    ASSERT_NE(Fn, nullptr);
    ASSERT_EQ(Fn->CodeRange.Begin, Entry);
    if (Match) {
      EXPECT_EQ(Image->instructionModeAt(Entry), InstructionMode::Thumb);
      EXPECT_EQ(Image->instructionModeAt(Fn->CodeRange.End - 2),
                InstructionMode::Thumb);
    } else {
      EXPECT_FALSE(Image->instructionModeAt(Entry));
    }
  };
  Check("frame", "bl .Lcall\n adds r7, #8", true);
  Check("wrong_slot", "str r4, [sp, #-4]!\n adds r7, #8", false);
  Check("wrong_size", "bl .Lcall\n adds r7, #4", false);
  Check("lost_frame", "mov r7, r1\n adds r7, #8", false);
  Check("it_restore", "cmp r0, #0\n it eq\n addeq r7, #8", false);
  Check("indirect", "blx r1\n adds r7, #8", false);
}

TEST_F(ELFARM32ModeTest, GuardedARMCallsRequireTheSameSpilledIndex) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  for (bool SameSlot : {true, false}) {
    const std::string Load = SameSlot ? "  ldr r1, [sp]" : "  ldr r1, [sp, #4]";
    auto Image = loadStrippedSharedAssembly(
        SameSlot ? "same_slot" : "different_slot", R"(
.syntax unified
.text
.arm
.globl dispatch
.type dispatch,%function
dispatch:
  push {r4, lr}
  sub sp, sp, #8
  str r0, [sp]
  cmp r0, #1
  bhi .Ldone
)" + Load + R"(
  add r0, pc, #4
  ldr r1, [r0, r1, lsl #2]
  add pc, r0, r1
.Ltable:
  .word .La - .Ltable, .Lb - .Ltable
.La:
  bl .Lcallee
  b .Ldone
.Lb:
  mov r0, #1
.Ldone:
  add sp, sp, #8
  pop {r4, pc}
.Lcallee:
  mov r0, #7
  bx lr
)");
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    va_t Entry = InvalidVA;
    for (const auto &Exp : Image->Exports)
      if (Exp.Name == "dispatch")
        Entry = Exp.Addr;
    ASSERT_NE(Entry, InvalidVA);
    const va_t Callee = Entry + 16 * sizeof(uint32_t);
    EXPECT_FALSE(Image->instructionModeAt(Entry + 9 * sizeof(uint32_t)));
    if (SameSlot)
      EXPECT_EQ(Image->instructionModeAt(Callee), InstructionMode::ARM);
    else
      EXPECT_FALSE(Image->instructionModeAt(Callee));
  }
}

TEST_F(ELFARM32ModeTest, GuardedThumbCasesReachCallsBeyondTheInlineTable) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  const auto Load = [&](const std::string &Name, std::string Compare,
                        std::string Tag) {
    return loadStrippedSharedAssembly(Name, R"(
.syntax unified
.text
.thumb
.p2align 2
.globl dispatch
.type dispatch,%function
.thumb_func
dispatch:
  push {r4, lr}
)" + Compare + R"(
  bhi .Ldefault
  adr r2, .Ltable
  ldr.w r3, [r2, r3, lsl #2]
  add r2, r3
  bx r2
.p2align 2
.Ltable:
  .word .La + 1 - .Ltable
  .word .Lb + )" + Tag + R"( - .Ltable
.La:
  bl .Lcallee
  b .Ldefault
.Lb:
  movs r0, #1
.Ldefault:
  pop {r4, pc}
.p2align 2
.globl anchor
.type anchor,%function
.thumb_func
anchor:
  bx lr
.Lcallee:
  movs r0, #7
  bx lr
)");
  };
  for (const auto &Name : {"valid", "other_index", "mixed"}) {
    SCOPED_TRACE(Name);
    auto Image = Load(Name,
                      std::string_view(Name) == "other_index" ? "  cmp r1, #1"
                                                              : "  cmp r3, #1",
                      std::string_view(Name) == "mixed" ? "0" : "1");
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    va_t Callee = InvalidVA, Table = InvalidVA;
    for (const auto &Exp : Image->Exports) {
      if (Exp.Name == "anchor")
        Callee = clearThumbBit(Exp.Addr) + 2;
      if (Exp.Name == "dispatch")
        Table = clearThumbBit(Exp.Addr) + 16;
    }
    ASSERT_NE(Callee, InvalidVA);
    ASSERT_NE(Table, InvalidVA);
    EXPECT_FALSE(Image->instructionModeAt(Table));
    if (std::string_view(Name) == "valid") {
      EXPECT_EQ(Image->instructionModeAt(Callee), InstructionMode::Thumb);
      EXPECT_EQ(Image->instructionModeAt(Callee + 2), InstructionMode::Thumb);
    } else {
      EXPECT_FALSE(Image->instructionModeAt(Callee));
    }
  }
}

TEST_F(ELFARM32ModeTest, StartupCallIdentifiesOnlyTheGOTWordPassedAsMain) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  const auto Load = [&](std::string Name, std::string Call) {
    return loadStrippedSharedAssembly(Name, R"(
.syntax unified
.text
.thumb
.globl _start
.type _start,%function
.thumb_func
_start:
  ldr.w r10, .Lbase
  adr r3, .Lbase
  add r10, r3
  mov.w r3, #0
  ldr r0, .Lindex
  ldr.w r0, [r10, r0]
)" + Call + R"(
  udf #0
.p2align 2
.Lbase:
  .word .Lslots - .Lbase
.Lindex:
  .word 4
.arm
.globl anchor
.type anchor,%function
anchor:
  .fnstart
  bx lr
  .cantunwind
  .fnend
.Lmain:
  push {r4, lr}
  bl .Lcallee
  pop {r4, pc}
.Lcallee:
  bx lr
.Lother:
  bx lr
.section .got,"aw",%progbits
.p2align 2
.Lslots:
  .word .Lother, .Lmain
)",
                                      false, true);
  };
  for (const auto &[Name, Call] :
       {std::pair{"startup", "  blx __libc_start_main"},
        std::pair{"unrelated", "  blx other"},
        std::pair{"clobber", "  movs r0, #0\n  blx __libc_start_main"}}) {
    SCOPED_TRACE(Name);
    auto Image = Load(Name, Call);
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    va_t Anchor = InvalidVA;
    for (const auto &Exp : Image->Exports)
      if (Exp.Name == "anchor")
        Anchor = Exp.Addr;
    ASSERT_NE(Anchor, InvalidVA);
    if (std::string_view(Name) == "startup") {
      EXPECT_EQ(Image->instructionModeAt(Anchor + 4), InstructionMode::ARM);
      EXPECT_EQ(Image->instructionModeAt(Anchor + 16), InstructionMode::ARM);
    } else {
      EXPECT_FALSE(Image->instructionModeAt(Anchor + 4));
      EXPECT_FALSE(Image->instructionModeAt(Anchor + 16));
    }
    EXPECT_FALSE(Image->instructionModeAt(Anchor + 20));
  }
}

// An ARM entry finds the GOT from the PC and passes main in the register its
// start routine takes it in: r2 for bionic's __libc_init, r0 for glibc's
// __libc_start_main. Only that argument, loaded from the GOT, is main.
TEST_F(ELFARM32ModeTest, ARMStartupPassesMainInTheRoutinesOwnRegister) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  const auto Load = [&](const std::string &Name, const std::string &Pass) {
    return loadStrippedSharedAssembly(Name, R"(
.syntax unified
.text
.arm
.globl _start
.type _start,%function
_start:
  ldr r12, .Lbase
.Lpc:
  add r12, pc, r12
  ldr r3, .Lindex
  mov r0, sp
  mov r1, #0
)" + Pass + R"(
  udf #0
.p2align 2
.Lbase:
  .word .Lslots - (.Lpc + 8)
.Lindex:
  .word 4
.globl anchor
.type anchor,%function
anchor:
  .fnstart
  bx lr
  .cantunwind
  .fnend
.Lmain:
  push {r4, lr}
  bl .Lcallee
  pop {r4, pc}
.Lcallee:
  bx lr
.Lother:
  bx lr
.section .got,"aw",%progbits
.p2align 2
.Lslots:
  .word .Lother, .Lmain
)",
                                      false, true);
  };
  for (const auto &[Name, Pass, Found] :
       {std::tuple{"bionic", "  ldr r2, [r12, r3]\n  bl __libc_init", true},
        std::tuple{"glibc", "  ldr r0, [r12, r3]\n  bl __libc_start_main",
                   true},
        std::tuple{"wrong-register", "  ldr r0, [r12, r3]\n  bl __libc_init",
                   false},
        std::tuple{"clobber",
                   "  ldr r2, [r12, r3]\n  mov r2, #0\n  bl __libc_init",
                   false},
        std::tuple{"unrelated", "  ldr r2, [r12, r3]\n  bl other", false}}) {
    SCOPED_TRACE(Name);
    auto Image = Load(std::string("arm-start-") + Name, Pass);
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    va_t Anchor = InvalidVA;
    for (const auto &Exp : Image->Exports)
      if (Exp.Name == "anchor")
        Anchor = Exp.Addr;
    ASSERT_NE(Anchor, InvalidVA);
    if (Found) {
      EXPECT_EQ(Image->instructionModeAt(Anchor + 4), InstructionMode::ARM);
      EXPECT_EQ(Image->instructionModeAt(Anchor + 16), InstructionMode::ARM);
    } else {
      EXPECT_FALSE(Image->instructionModeAt(Anchor + 4));
      EXPECT_FALSE(Image->instructionModeAt(Anchor + 16));
    }
    EXPECT_FALSE(Image->instructionModeAt(Anchor + 20));
  }
}

TEST_F(ELFARM32ModeTest, ASecondPICCallbackStartsAfterTheIndexedReturn) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  const auto Load = [&](const std::string &Name, const std::string &Exit) {
    return loadStrippedSharedAssembly(Name, R"(
.syntax unified
.text
.arm
.globl caller
.type caller,%function
caller:
  ldr r0, .Lone
.Lfirst:
  add r0, pc, r0
  str r0, [r1, #4]
  ldr r0, .Ltwo
.Lsecond:
  add r0, pc, r0
  str r0, [r1]
  bx lr
.Lone:
  .word .Lcallback - (.Lfirst + 8)
.Ltwo:
  .word .Lnext - (.Lsecond + 8)
.Lcallback:
  .fnstart
  push {r11, lr}
  mov r11, sp
)" + Exit + R"(
  .cantunwind
  .fnend
.Lnext:
  push {r11, lr}
  mov r11, sp
  pop {r11, pc}
)");
  };
  for (bool Adjacent : {true, false}) {
    auto Image = Load(Adjacent ? "after_return" : "after_literal",
                      Adjacent ? "  mov r0, #3\n  pop {r11, pc}"
                               : "  pop {r11, pc}\n  .word 0xe8bd8800");
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    va_t Caller = InvalidVA;
    for (const auto &Exp : Image->Exports)
      if (Exp.Name == "caller")
        Caller = Exp.Addr;
    ASSERT_NE(Caller, InvalidVA);
    const va_t First = Caller + 9 * sizeof(uint32_t);
    const va_t Next = First + 4 * sizeof(uint32_t);
    ASSERT_EQ(Image->instructionModeAt(First), InstructionMode::ARM);
    if (Adjacent) {
      EXPECT_EQ(Image->instructionModeAt(Next), InstructionMode::ARM);
      EXPECT_TRUE(Image->ARMVeneerTargets.count(Next));
    } else {
      EXPECT_FALSE(Image->instructionModeAt(Next));
      EXPECT_FALSE(Image->ARMVeneerTargets.count(Next));
    }
  }
}

TEST_F(ELFARM32ModeTest, OnlyAnIndexedARMAddressTakenByPICStatesItsMode) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  auto Image = loadStrippedSharedAssembly("indexed_pic", R"(
.syntax unified
.text
.arm
.globl caller
.type caller,%function
caller:
  ldr r0, .Lcallback
.Lfirst:
  add r0, pc, r0
  ldr r1, .Lother
.Lsecond:
  add r1, r1, pc
  bx lr
.Lcallback:
  .word .Lbody - (.Lfirst + 8)
.Lother:
  .word .Lunindexed - (.Lsecond + 8)
.Lbody:
  .fnstart
  mov r0, #3
  bx lr
  .cantunwind
  .fnend
.Lunindexed:
  mov r0, #4
  bx lr
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  va_t Caller = InvalidVA;
  for (const auto &Exp : Image->Exports)
    if (Exp.Name == "caller")
      Caller = Exp.Addr;
  ASSERT_NE(Caller, InvalidVA);
  const va_t Body = Caller + 7 * sizeof(uint32_t);
  EXPECT_EQ(Image->instructionModeAt(Body), InstructionMode::ARM);
  EXPECT_EQ(Image->instructionModeAt(Body + 4), InstructionMode::ARM);
  EXPECT_FALSE(Image->ARMVeneerTargets.count(Body));
  EXPECT_FALSE(Image->instructionModeAt(Body + 8));
}

TEST_F(ELFARM32ModeTest, RelocatedClassVTableEntriesCanShareAnUnwindRecipe) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  auto Image = loadStrippedSharedAssembly("class_slots", R"(
.syntax unified
.text
.arm
.globl anchor
.type anchor,%function
anchor:
  .fnstart
  bx lr
  .cantunwind
  .fnend
.Lfirst:
  mov r0, #1
  bx lr
.Lsecond:
  mov r0, #2
  bx lr
.Lother:
  mov r0, #3
  bx lr
.Lanother:
  mov r0, #4
  bx lr
.section .data.rel.ro,"aw",%progbits
.p2align 2
.Lclass:
  .word _ZTVN10__cxxabiv117__class_type_infoE + 8, .Lname
.Lpointer:
  .word _ZTVN10__cxxabiv119__pointer_type_infoE + 8, .Lname
  .word 0, .Lclass, .Lfirst, .Lsecond
  .word 0, .Lpointer, .Lother, .Lanother
.section .rodata
.Lname:
  .asciz "1A"
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  va_t Anchor = InvalidVA;
  for (const auto &Exp : Image->Exports)
    if (Exp.Name == "anchor")
      Anchor = Exp.Addr;
  ASSERT_NE(Anchor, InvalidVA);
  EXPECT_EQ(Image->instructionModeAt(Anchor + 4), InstructionMode::ARM);
  EXPECT_EQ(Image->instructionModeAt(Anchor + 12), InstructionMode::ARM);
  EXPECT_FALSE(Image->instructionModeAt(Anchor + 20));
  EXPECT_FALSE(Image->instructionModeAt(Anchor + 28));
}

TEST_F(ELFARM32ModeTest, ASpilledARMSelectorCarriesModeDuringTableDiscovery) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  auto Image = loadStrippedSharedAssembly("arm_spill", R"(
.syntax unified
.text
.arm
.Lfallback:
  add sp, sp, #8
  bx lr
.globl dispatch
.type dispatch,%function
dispatch:
  sub sp, sp, #8
  mov r0, #5
  str r0, [sp, #4]
  ldr r0, [sp, #4]
  sub r0, r0, #1
  str r0, [sp]
  cmp r0, #4
  bhi .Lfallback
  ldr r1, [sp]
  add r0, pc, #4
  ldr r1, [r0, r1, lsl #2]
  add pc, r0, r1
.Ltable:
  .word .La - .Ltable, .La - .Ltable, .Lb - .Ltable
  .word .Lc - .Ltable, .Ld - .Ltable
.La:
  mov r0, #1
  b .Ldone
.Lb:
  mov r0, #2
  b .Ldone
.Lc:
  mov r0, #3
  b .Ldone
.Ld:
  mov r0, #4
.Ldone:
  add sp, sp, #8
  bx lr
.size dispatch, .-dispatch
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  va_t Entry = InvalidVA;
  for (const auto &Exp : Image->Exports)
    if (Exp.Name == "dispatch")
      Entry = Exp.Addr;
  ASSERT_NE(Entry, InvalidVA);
  ASSERT_FALSE(Image->instructionModeAt(Entry + 23 * sizeof(uint32_t)));
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  CFGBuilder Builder;
  const auto F = Builder.build(*Image, Dec, Entry);
  EXPECT_TRUE(F.DecodeFailureAddresses.empty());
  EXPECT_GT(Builder.maxCandidateFixedPointExplorationTargetCountForTesting(),
            0u);
}

TEST_F(ELFARM32ModeTest, BoundedARMDisplacementsCarryTheirModeInStrippedCode) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  auto Image = loadStrippedSharedAssembly("arm_dispatch", R"(
.syntax unified
.text
.arm
.p2align 2
.globl dispatch
.type dispatch,%function
dispatch:
  cmp r0, #3
  bhi .Ldefault
  add r2, pc, #4
  ldr r1, [r2, r0, lsl #2]
  add pc, r2, r1
.Ltable:
  .word .La - .Ltable, .Lb - .Ltable, .Lc - .Ltable, .Ld - .Ltable
.La:
  mov r0, #1
  bx lr
.Lb:
  mov r0, #2
  bx lr
.Lc:
  mov r0, #3
  bx lr
.Ld:
  mov r0, #4
.Ldefault:
  bx lr
.size dispatch, .-dispatch
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  va_t Entry = InvalidVA;
  for (const auto &Exp : Image->Exports)
    if (Exp.Name == "dispatch")
      Entry = Exp.Addr;
  ASSERT_NE(Entry, InvalidVA);
  const va_t Table = Entry + 5 * sizeof(uint32_t);
  const va_t First = Table + 4 * sizeof(uint32_t);
  ASSERT_FALSE(Image->instructionModeAt(First));
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  const auto F = CFGBuilder().build(*Image, Dec, Entry);
  ASSERT_EQ(F.JumpTables.size(), 1u);
  EXPECT_EQ(F.JumpTables.front().Targets.size(), 4u);
  EXPECT_TRUE(F.DecodeFailureAddresses.empty());

  Image->ARMCodeModeEntries[First] = InstructionMode::Thumb;
  EXPECT_TRUE(CFGBuilder().build(*Image, Dec, Entry).JumpTables.empty());
  Image->ARMCodeModeEntries.erase(First);
  for (uint8_t LowBits : {1, 2}) {
    const uint8_t Offset = static_cast<uint8_t>(First - Table) | LowBits;
    ASSERT_TRUE(Image->writeVA(Table, &Offset, sizeof(Offset)));
    EXPECT_TRUE(CFGBuilder().build(*Image, Dec, Entry).JumpTables.empty());
  }
}

TEST_F(ELFARM32ModeTest, BoundedThumbWordsAndUnguardedInlineDisplacements) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  const auto Assembly = tmpFile("dispatch.s");
  std::ofstream(Assembly) << R"(
.syntax unified
.text
.thumb
.globl guarded
.type guarded,%function
.thumb_func
guarded:
  cmp r0, #3
  bhi .Ldefault
  adr r2, .Lthumb
  ldr.w r3, [r2, r0, lsl #2]
  add r2, r3
  bx r2
.p2align 2
.Lthumb:
  .word .La + 1 - .Lthumb
  .word .Lb + 1 - .Lthumb
  .word .Lc + 1 - .Lthumb
  .word .Ld + 1 - .Lthumb
.La:
  movs r0, #1
  bx lr
.Lb:
  movs r0, #2
  bx lr
.Lc:
  movs r0, #3
  bx lr
.Ld:
  movs r0, #4
  bx lr
.Ldefault:
  bx lr
.size guarded, .-guarded
.p2align 2
.globl halfwords
.type halfwords,%function
.thumb_func
halfwords:
  tbh [pc, r0, lsl #1]
.Lhalf:
  .hword (.Lsmall - .Lhalf) / 2
  .hword (.Llarge - .Lhalf) / 2
  .hword (.Lsmall - .Lhalf) / 2
.Lsmall:
  movw r0, #1234
  bx lr
.Llarge:
  movs r0, #42
  bx lr
.size halfwords, .-halfwords
.p2align 2
  nop
.globl bytes
.type bytes,%function
.thumb_func
bytes:
  tbb [pc, r0]
.Lbytes:
  .byte (.Lone - .Lbytes) / 2
  .byte (.Ltwo - .Lbytes) / 2
.Lone:
  movs r0, #1
  bx lr
  .rept 130
    nop
  .endr
.Ltwo:
  movs r0, #2
  bx lr
.size bytes, .-bytes
.p2align 2
.arm
.globl unguarded
.type unguarded,%function
unguarded:
  add r2, pc, #4
  ldr r1, [r2, r0, lsl #2]
  add pc, r2, r1
.Larm:
  .word .Lfirst - .Larm
  .word .Lsecond - .Larm
  .word .Lfirst - .Larm
.Lfirst:
  mov r0, #1
  bx lr
.Lsecond:
  mov r0, #2
  bx lr
.size unguarded, .-unguarded
)";
  auto Object = tmpFile("dispatch.o");
  auto Library = tmpFile("dispatch.so");
  ASSERT_TRUE(
      exec(NEVERD_TEST_CLANG, {"-target", "armv7-linux-gnueabi", "-c",
                               Assembly.string(), "-o", Object.string()})
          .ok());
  ASSERT_TRUE(exec("ld.lld", {"-m", "armelf_linux_eabi", "-shared",
                              Object.string(), "-o", Library.string()})
                  .ok());
  auto Image = ELFLoader().load(Library);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  va_t Thumb = InvalidVA, Arm = InvalidVA;
  va_t Halfwords = InvalidVA, Bytes = InvalidVA;
  for (const auto &Exp : Image->Exports) {
    if (Exp.Name == "halfwords")
      Halfwords = clearThumbBit(Exp.Addr);
    if (Exp.Name == "bytes")
      Bytes = clearThumbBit(Exp.Addr);
    if (Exp.Name == "guarded")
      Thumb = clearThumbBit(Exp.Addr);
    if (Exp.Name == "unguarded")
      Arm = Exp.Addr;
  }
  ASSERT_NE(Thumb, InvalidVA);
  ASSERT_NE(Arm, InvalidVA);
  const auto Guarded = CFGBuilder().build(*Image, Dec, Thumb);
  ASSERT_EQ(Guarded.JumpTables.size(), 1u);
  ASSERT_EQ(Guarded.JumpTables.front().Targets.size(), 4u);
  for (va_t Target : Guarded.JumpTables.front().Targets) {
    EXPECT_EQ(Target & 1u, 0u);
    EXPECT_EQ(Image->instructionModeAt(Target), InstructionMode::Thumb);
  }
  const auto Unguarded = CFGBuilder().build(*Image, Dec, Arm);
  EXPECT_TRUE(Unguarded.JumpTables.empty());
  ASSERT_EQ(Unguarded.ValueDispatches.size(), 1u);
  const auto &Dispatch = Unguarded.ValueDispatches.front();
  EXPECT_EQ(Dispatch.SlotTableInCode, Arm + 12);
  EXPECT_EQ(Dispatch.Targets.size(), 2u);
  EXPECT_TRUE(Dispatch.MutatedUnsafe);
  EXPECT_TRUE(Unguarded.UnsafeIndirectBranchAddresses.count(Arm + 8));

  ASSERT_NE(Halfwords, InvalidVA);
  ASSERT_NE(Bytes, InvalidVA);
  auto CheckThumb = [&](va_t Entry, uint16_t Width,
                        const std::vector<int64_t> &Cases) {
    const auto F = CFGBuilder().build(*Image, Dec, Entry);
    EXPECT_TRUE(F.JumpTables.empty());
    ASSERT_EQ(F.ValueDispatches.size(), 1u);
    const auto &D = F.ValueDispatches.front();
    EXPECT_EQ(D.SlotTableInCode, Entry + 4);
    EXPECT_EQ(D.CaseLabels, Cases);
    ASSERT_EQ(D.Targets.size(), Cases.size());
    for (size_t I = 0; I < Cases.size(); ++I)
      EXPECT_EQ(D.Targets[I], Entry + 4 + 2 * Cases[I]);
    ASSERT_EQ(D.SelectorUseRefs.size(), 1u);
    EXPECT_EQ(D.SelectorUseRefs.front().ExpectedSize, Width);
    EXPECT_EQ(D.SelectorUseRefs.front().ExpectedOpcode, NdOp::LOAD);
    EXPECT_TRUE(D.MutatedUnsafe);
    EXPECT_TRUE(F.UnsafeIndirectBranchAddresses.count(Entry));
  };
  CheckThumb(Halfwords, 2, {3, 6});
  // The instruction starts on a halfword, and the second byte has bit 7 set.
  ASSERT_EQ(Bytes % 4, 2u);
  CheckThumb(Bytes, 1, {1, 133});

  Image->RelDataPtrRelocSlots.insert(Halfwords + 5);
  EXPECT_TRUE(
      CFGBuilder().build(*Image, Dec, Halfwords).ValueDispatches.empty());
  Image->RelDataPtrRelocSlots.erase(Halfwords + 5);

  // The last slot names the second half of MOVW. Reject the whole table,
  // including the two well-formed slots before it.
  const uint8_t Interior = 4;
  ASSERT_TRUE(Image->writeVA(Halfwords + 8, &Interior, sizeof(Interior)));
  const auto Broken = CFGBuilder().build(*Image, Dec, Halfwords);
  EXPECT_TRUE(Broken.JumpTables.empty());
  EXPECT_TRUE(Broken.ValueDispatches.empty());
}

// `goto *table[i]` names its labels by their addresses alone: in Thumb code
// `mov pc` keeps the state, and `bx` gets the bit from an instruction.
TEST_F(ELFARM32ModeTest, TheCasesOfAnInterpreterRunInItsState) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  const std::string Source = R"(
.syntax unified
.text
.macro routine name
.p2align 2
.globl \name
.type \name,%function
\name:
  ldr r3, .L\name\()_table
.L\name\()_pc:
  add r3, pc, r3
.endm
.macro next jump
  ldrb r2, [r0], #1
  ldr r2, [r3, r2, lsl #2]
  \jump
.endm
.macro cases name, bias, jump
  next "\jump"
.L\name\()_add:
  adds r1, r1, #1
  next "\jump"
.L\name\()_double:
  lsls r1, r1, #1
  next "\jump"
.L\name\()_stop:
  mov r0, r1
  bx lr
.p2align 2
.L\name\()_table:
  .word \name\()_labels-(.L\name\()_pc+\bias)
.size \name, .-\name
.pushsection .data.rel.ro,"aw",%progbits
\name\()_labels:
  .word .L\name\()_add
  .word .L\name\()_double
  .word .L\name\()_stop
.popsection
.endm
.thumb
routine keeps
cases keeps, 4, "mov pc, r2"
routine exchanges
cases exchanges, 4, "orr r2, r2, #1; bx r2"
.arm
routine arms
cases arms, 8, "bx r2"
)";
  struct Routine {
    std::string Name;
    InstructionMode Mode;
    /// What the jump adds to the address of a label.
    va_t Bit;
  };
  const Routine Routines[] = {{"keeps", InstructionMode::Thumb, 0},
                              {"exchanges", InstructionMode::Thumb, 1},
                              {"arms", InstructionMode::ARM, 0}};
  for (const bool StripSections : {false, true}) {
    SCOPED_TRACE(StripSections ? "without sections" : "with sections");
    auto Image =
        loadStrippedSharedAssembly("interpreter", Source, StripSections);
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    const std::vector<va_t> Slots(Image->CodePtrRelocSlots.begin(),
                                  Image->CodePtrRelocSlots.end());
    ASSERT_EQ(Slots.size(), 9u);
    std::vector<std::string> Texts;
    for (const bool LLVM : {false, true}) {
      std::vector<std::string> Arguments = {"decompile", "--language=c"};
      if (LLVM)
        Arguments.push_back("--llvm");
      const auto Output = tmpFile(LLVM ? "llvm.c" : "high.c");
      Arguments.insert(Arguments.end(), {tmpFile("interpreter.so").string(),
                                         "-o", Output.string()});
      const auto Result = exec(ndBin(), Arguments);
      ASSERT_TRUE(Result.ok()) << Result.err;
      std::ifstream Input(Output);
      Texts.emplace_back(std::istreambuf_iterator<char>(Input),
                         std::istreambuf_iterator<char>());
      // One for each jump, and none is taken for a call.
      EXPECT_EQ(llvm::StringRef(Texts.back()).count("switch ("), 9u)
          << Texts.back();
    }
    Decoder Dec;
    ASSERT_TRUE(Dec.init(*Image));
    for (size_t R = 0; R != std::size(Routines); ++R) {
      const Routine &Tested = Routines[R];
      SCOPED_TRACE(Tested.Name);
      const Symbol *Named = Image->findSymbol(Tested.Name);
      ASSERT_NE(Named, nullptr);
      const LowFunc Low =
          CFGBuilder().build(*Image, Dec, clearThumbBit(Named->Addr));
      std::vector<va_t> Labels;
      std::vector<int64_t> Values;
      for (size_t Slot = 3 * R; Slot != 3 * R + 3; ++Slot) {
        const uint8_t *Word = Image->readVA(Slots[Slot], sizeof(uint32_t));
        ASSERT_NE(Word, nullptr);
        Labels.push_back(readLE<uint32_t>(Word));
        Values.push_back(static_cast<int64_t>(Labels.back() | Tested.Bit));
        EXPECT_EQ(Labels.back() % 2, 0u);
        EXPECT_EQ(llvm::StringRef(Texts[0]).count(
                      "case 0x" + llvm::utohexstr(Values.back()) + ":"),
                  3u);
        EXPECT_EQ(llvm::StringRef(Texts[1]).count(
                      "case " + llvm::utostr(Values.back()) + "ULL:"),
                  3u);
      }
      EXPECT_EQ(Low.ValueDispatches.size(), 3u);
      for (const JumpTable &Dispatch : Low.ValueDispatches) {
        EXPECT_EQ(Dispatch.Targets, Labels);
        EXPECT_EQ(Dispatch.CaseLabels, Values);
      }
      for (const LowBlock &Block : Low.Blocks) {
        for (const LowInstructionBoundary &Boundary :
             Block.InstructionBoundaries)
          EXPECT_EQ(Boundary.Mode, Tested.Mode);
        for (const LowOp &Op : Block.Ops)
          EXPECT_NE(Op.Opcode, NdOp::INDIR_CALL);
      }
    }
  }
}

// The table of a routine's callees may name ARM code right behind Thumb code.
// Read as Thumb code it would be the routine's own.
TEST_F(ELFARM32ModeTest, AnEvenPointerBehindThumbCodeMayNameARMCode) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  auto Image = loadStrippedSharedAssembly("callees", R"(
.syntax unified
.text
.thumb
.p2align 2
.globl asks
.type asks,%function
.thumb_func
asks:
  ldr r3, .Ltable
.Lpc:
  add r3, pc
  ldr.w r3, [r3, r0, lsl #2]
  bx r3
.p2align 2
.Ltable:
  .word callees-(.Lpc+4)
.arm
first:
  mov r0, #1
  bx lr
second:
  mov r0, #2
  bx lr
.section .data.rel.ro,"aw",%progbits
.p2align 2
callees:
  .word first
  .word second
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  const Symbol *Asks = Image->findSymbol("asks");
  ASSERT_NE(Asks, nullptr);
  const va_t Entry = clearThumbBit(Asks->Addr);
  ASSERT_EQ(Image->CodePtrRelocSlots.size(), 2u);
  // Nobody lists the two as functions here.
  const LowFunc Low = CFGBuilder().build(*Image, Dec, Entry);
  EXPECT_TRUE(Low.ValueDispatches.empty());
  for (const LowBlock &Block : Low.Blocks)
    EXPECT_LT(Block.StartAddr, Entry + 16);
}

TEST_F(ELFARM32ModeTest, ASharedUnwindRecipeCanCoverADirectThumbCallee) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";

  auto Image =
      loadStrippedSharedAssembly("called_recipe", R"(
.syntax unified
.text
.thumb
.globl _start
.type _start,%function
.thumb_func
_start:
  .fnstart
  push {r4, lr}
  bl leaf
  pop {r4, pc}
  .word 0
.type leaf,%function
.thumb_func
leaf:
  movs r0, #2
  bx lr
  .cantunwind
  .fnend
)",
                                 /*StripSections=*/false, /*WithStart=*/true);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const va_t First = clearThumbBit(Image->Entry);
  const va_t Leaf = First + 12;
  const auto *Recipe = Image->ExceptionMetadata.findFunction(Leaf);
  ASSERT_NE(Recipe, nullptr);
  ASSERT_EQ(Recipe->CodeRange.Begin, First);
  ASSERT_EQ(Image->instructionModeAt(Leaf), InstructionMode::Thumb);
  auto DetectsLeaf = [&]() {
    Decoder Dec;
    if (!Dec.init(*Image))
      return false;
    return llvm::any_of(FuncDetector().detect(*Image, Dec),
                        [&](const auto &F) { return F.first == Leaf; });
  };
  EXPECT_TRUE(DetectsLeaf());
  Image->addSymbol("whole", First, Recipe->CodeRange.size(), true);
  EXPECT_FALSE(DetectsLeaf());
}

// A processor with one instruction state reads all its code one way, so
// every direct call in it is read. A linker merges the index rows of
// consecutive routines that unwind alike: the routine a call names inside
// such a row is still a function. With two states, code nothing reaches has
// no known state, and a call in it names nothing.
TEST_F(ELFARM32ModeTest, AMergedUnwindRowKeepsADirectCalleeOfOneStateCode) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";

  const std::string Code = R"(
.text
.thumb
.globl _start
.type _start,%function
.thumb_func
_start:
  .fnstart
  movs r0, #1
  bx lr
.type task,%function
.thumb_func
task:
  push {r4, lr}
  bl leaf
  pop {r4, pc}
  .word 0
.type leaf,%function
.thumb_func
leaf:
  movs r0, #2
  bx lr
  .cantunwind
  .fnend
)";
  // Tag_CPU_arch v7E-M with Tag_CPU_arch_profile 'M'.
  const std::string OneState = R"(
.syntax unified
.eabi_attribute 6, 13
.eabi_attribute 7, 77
)" + Code;
  const std::string TwoStates = ".syntax unified\n" + Code;
  auto Detects = [&](BinaryImage &Image, va_t Address) {
    Decoder Dec;
    if (!Dec.init(Image))
      return false;
    return llvm::any_of(FuncDetector().detect(Image, Dec),
                        [&](const auto &F) { return F.first == Address; });
  };

  auto Image = loadStrippedSharedAssembly("one_state_row", OneState,
                                          /*StripSections=*/false,
                                          /*WithStart=*/true);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  ASSERT_EQ(Image->ARMRequiredMode, InstructionMode::Thumb);
  const va_t First = clearThumbBit(Image->Entry);
  const va_t Task = First + 4;
  const va_t Leaf = First + 16;
  const auto *Row = Image->ExceptionMetadata.findFunction(Leaf);
  ASSERT_NE(Row, nullptr);
  ASSERT_EQ(Row->CodeRange.Begin, First);
  EXPECT_TRUE(Detects(*Image, Leaf));
  // Nothing calls the routine between them, and nothing else names it.
  EXPECT_FALSE(Detects(*Image, Task));
  // A sized function still owns what a call names inside it.
  Image->addSymbol("whole", First, Row->CodeRange.size(), true);
  EXPECT_FALSE(Detects(*Image, Leaf));

  auto Both = loadStrippedSharedAssembly("two_state_row", TwoStates,
                                         /*StripSections=*/false,
                                         /*WithStart=*/true);
  ASSERT_TRUE(static_cast<bool>(Both)) << llvm::toString(Both.takeError());
  ASSERT_EQ(Both->ARMRequiredMode, InstructionMode::Default);
  const va_t Start = clearThumbBit(Both->Entry);
  ASSERT_NE(Both->ExceptionMetadata.findFunction(Start + 16), nullptr);
  EXPECT_FALSE(Detects(*Both, Start + 16));
}

// A call that is the last thing a routine does is compiled into a jump. In
// code of one instruction state, a jump that leaves the routine it is in,
// past the start of the next routine known, names a routine as a call
// does; a routine's own branch names none, and neither does code nothing
// reaches. A routine whose last call does not come back keeps the words
// its instructions read right after that call: they are no code of it,
// whether or not the routine called is known never to return.
TEST_F(ELFARM32ModeTest, AJumpThatLeavesItsRoutineNamesARoutineOfOneStateCode) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";

  const std::string Code = R"(
.text
.thumb
.globl _start
.type _start,%function
.thumb_func
_start:
  push {r4, lr}
  bl first
  bl mid
  bl stops
  pop {r4, pc}
.balign 16
.thumb_func
first:
  cbz r0, 1f
  b.w far
1:
  movs r0, #0
  bx lr
.balign 16
.thumb_func
mid:
  movs r0, #3
  b 2f
2:
  bx lr
.balign 16
.thumb_func
far:
  ldr r0, =0x12345678
  bx lr
  .ltorg
.balign 16
.thumb_func
never:
  movs r0, #9
  bx lr
.balign 16
.thumb_func
stops:
  ldr r0, =0x1234b8b8
  cbz r1, 3f
  bx lr
3:
  bl mid
  .ltorg
)";
  // Tag_CPU_arch v7E-M with Tag_CPU_arch_profile 'M'.
  const std::string OneState = R"(
.syntax unified
.eabi_attribute 6, 13
.eabi_attribute 7, 77
)" + Code;
  const std::string TwoStates = ".syntax unified\n" + Code;
  auto Detects = [&](BinaryImage &Image, va_t Address) {
    Decoder Dec;
    if (!Dec.init(Image))
      return false;
    return llvm::any_of(FuncDetector().detect(Image, Dec),
                        [&](const auto &F) { return F.first == Address; });
  };

  auto Image = loadStrippedSharedAssembly("one_state_jump", OneState,
                                          /*StripSections=*/false,
                                          /*WithStart=*/true);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  ASSERT_EQ(Image->ARMRequiredMode, InstructionMode::Thumb);
  const va_t Start = clearThumbBit(Image->Entry);
  const va_t First = Start + 0x10, Mid = Start + 0x20, Far = Start + 0x30,
             Never = Start + 0x40, Stops = Start + 0x50;
  EXPECT_TRUE(Detects(*Image, First));
  EXPECT_TRUE(Detects(*Image, Mid));
  // Only the jump out of `first` names it.
  EXPECT_TRUE(Detects(*Image, Far));
  // The branch of `mid` stays inside it.
  EXPECT_FALSE(Detects(*Image, Mid + 4));
  EXPECT_FALSE(Detects(*Image, Never));
  // The word after its last call is read by the routine's first
  // instruction, and no instruction is read from it.
  EXPECT_TRUE(Detects(*Image, Stops));

  // With two states the code nothing calls has no known state.
  auto Both = loadStrippedSharedAssembly("two_state_jump", TwoStates,
                                         /*StripSections=*/false,
                                         /*WithStart=*/true);
  ASSERT_TRUE(static_cast<bool>(Both)) << llvm::toString(Both.takeError());
  ASSERT_EQ(Both->ARMRequiredMode, InstructionMode::Default);
  EXPECT_FALSE(Detects(*Both, clearThumbBit(Both->Entry) + 0x30));
}

// An M-profile image has system instructions of its own.  Its decoders read
// them, and a critical section that saves PRIMASK, masks interrupts and
// restores it is read by both routes as the instructions it holds.
TEST_F(ELFARM32ModeTest, AnMProfileImageReadsItsSystemInstructions) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";

  // Tag_CPU_arch v7E-M with Tag_CPU_arch_profile 'M'; the words are
  // `mrs r3, primask` and `msr primask, r3`.
  auto Image = loadStrippedSharedAssembly("m_system", R"(
.syntax unified
.eabi_attribute 6, 13
.eabi_attribute 7, 77
.text
.thumb
.globl _start
.type _start,%function
.thumb_func
_start:
  .inst.w 0xf3ef8310
  cpsid i
  ldr r2, [r0]
  adds r2, #1
  str r2, [r0]
  .inst.w 0xf3838810
  bx lr
)",
                                          /*StripSections=*/false,
                                          /*WithStart=*/true);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  ASSERT_TRUE(Image->ARMMicrocontrollerProfile);
  // The processor attributes have a section type of their own. Losing the
  // section-name directory must not turn a Thumb-only part into an ARM CPU.
  auto Damaged = Image->Raw;
  llvm::object::ELF32LE::Ehdr Header;
  std::memcpy(&Header, Damaged.data(), sizeof(Header));
  Header.e_shstrndx = Header.e_shnum;
  std::memcpy(Damaged.data(), &Header, sizeof(Header));
  auto Recovered = loadBinaryBuffer(
      llvm::MemoryBufferRef(llvm::toStringRef(Damaged), "arm"));
  ASSERT_TRUE(bool(Recovered)) << llvm::toString(Recovered.takeError());
  EXPECT_TRUE(Recovered->Sections.empty());
  EXPECT_TRUE(Recovered->ARMMicrocontrollerProfile);
  EXPECT_EQ(Recovered->ARMRequiredMode, InstructionMode::Thumb);
  ASSERT_EQ(Recovered->LoadDiagnostics.size(), 1u);
  EXPECT_EQ(Recovered->LoadDiagnostics.front().Code,
            "elf.section_table_invalid");
  const va_t Start = clearThumbBit(Image->Entry);
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  const uint8_t *Bytes = Image->readVA(Start, 4);
  ASSERT_NE(Bytes, nullptr);
  DecodedInsn First;
  ASSERT_EQ(Dec.decodeOneForLift(Bytes, 4, Start, First), 4);
  std::vector<LowOp> Ops;
  Dec.liftToLow(First, Ops);
  EXPECT_TRUE(llvm::any_of(Ops, [](const LowOp &Op) {
    return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs >= 1 &&
           static_cast<Intrinsic>(Op.Inputs[0].Offset) == Intrinsic::ArmMrs;
  }));

  const std::string Library = tmpFile("m_system.so").string();
  const auto Fast = exec(ndBin(), {"fast-decompile", Library});
  ASSERT_TRUE(Fast.ok()) << Fast.err;
  EXPECT_NE(Fast.out.find("__asm__(\"mrs %0, primask\")"), std::string::npos)
      << Fast.out;
  EXPECT_NE(Fast.out.find("__asm__(\"cpsid i\")"), std::string::npos)
      << Fast.out;
  EXPECT_NE(Fast.out.find("__asm__(\"msr primask, %0\", "), std::string::npos)
      << Fast.out;
  EXPECT_EQ(Fast.out.find("left out:"), std::string::npos) << Fast.out;

  const auto Unit = exec(ndBin(), {"decompile", Library});
  ASSERT_TRUE(Unit.ok()) << Unit.err;
  EXPECT_NE(Unit.out.find("mrs %0, primask"), std::string::npos) << Unit.out;
  EXPECT_NE(Unit.out.find("msr primask, %0"), std::string::npos) << Unit.out;
}

TEST_F(ELFARM32ModeTest, ASharedUnwindRecipeCanCoverTwoThumbCallbacks) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  auto Image = loadStrippedSharedAssembly("shared_recipe", R"(
.syntax unified
.text
.thumb
.type first,%function
.thumb_func
first:
  .fnstart
  movs r0, #1
  bx lr
.type second,%function
.thumb_func
second:
  movs r0, #2
  bx lr
  .cantunwind
  .fnend
.data
.p2align 2
  .word first
  .word second
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const Section *Data = Image->getSectionByName(".data");
  ASSERT_NE(Data, nullptr);
  const auto *Slots = Image->readVA(Data->VA, 8);
  ASSERT_NE(Slots, nullptr);
  const va_t First = readLE<uint32_t>(Slots) & ~1u;
  const va_t Second = readLE<uint32_t>(Slots + 4) & ~1u;
  ASSERT_LT(First, Second);
  const auto *Recipe = Image->ExceptionMetadata.findFunction(Second);
  ASSERT_NE(Recipe, nullptr);
  ASSERT_EQ(Recipe->CodeRange.Begin, First);
  Image->Entry = First;
  auto detectsSecond = [&]() {
    Decoder Dec;
    if (!Dec.init(*Image))
      return false;
    return llvm::any_of(FuncDetector().detect(*Image, Dec),
                        [&](const auto &F) { return F.first == Second; });
  };
  EXPECT_TRUE(detectsSecond());
  // An actual sized function still owns its interior.
  Image->addSymbol("whole", First, Recipe->CodeRange.size(), true);
  EXPECT_FALSE(detectsSecond());
}

// The exception index names where each function starts, and a function's
// address has bit 0 set exactly when it is Thumb code: a stored value with
// bit 0 clear at an indexed start addresses ARM code.  One that names code
// inside an index range but no start of it still states nothing, as one
// does where no index exists.
TEST_F(ELFARM32ModeTest, StoredPointersAtIndexedStartsStateARMCode) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  auto Image = loadStrippedSharedAssembly("indexed_starts", R"(
.syntax unified
.text
.arm
.p2align 2
.type indexed,%function
indexed:
  .fnstart
  mov r0, #3
  add r0, r0, #4
  bx lr
  .cantunwind
  .fnend
.p2align 2
.type unindexed,%function
unindexed:
  mov r0, #5
  add r0, r0, #6
  bx lr
.data
.p2align 2
  .word indexed
  .word unindexed
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_TRUE(Image->LoadDiagnostics.empty());
  const Section *Data = nullptr;
  for (const Section &Sec : Image->Sections)
    if (Sec.Name == ".data")
      Data = &Sec;
  ASSERT_NE(Data, nullptr);
  const uint8_t *Slots = Image->readVA(Data->VA, 8);
  ASSERT_NE(Slots, nullptr);
  const va_t Indexed = readLE<uint32_t>(Slots);
  const va_t Unindexed = readLE<uint32_t>(Slots + 4);
  ASSERT_EQ(Indexed & 1u, 0u);
  ASSERT_EQ(Unindexed & 1u, 0u);
  const auto StartsAt = [&](va_t Address) {
    return llvm::any_of(Image->ExceptionMetadata.Functions,
                        [&](const ExceptionFunction &Function) {
                          return Function.Kind ==
                                     RuntimeFunctionKind::Primary &&
                                 Function.CodeRange.Begin == Address;
                        });
  };
  ASSERT_TRUE(StartsAt(Indexed));
  ASSERT_FALSE(StartsAt(Unindexed));

  EXPECT_EQ(Image->instructionModeAt(Indexed), InstructionMode::ARM);
  EXPECT_EQ(Image->instructionModeAt(Indexed + 4), InstructionMode::ARM);
  EXPECT_FALSE(Image->instructionModeAt(Unindexed));
}

// Nothing lists the routines of an image that has no exception index.  A
// word a relocation rebases, kept in a section that holds no code, names a
// routine the program reaches through it: bit 0 clear is ARM code.  A word
// kept in a section that holds code may be an entry of a jump table, and
// one that names constant data placed among the code reads as no routine's
// start.
TEST_F(ELFARM32ModeTest, ARebasedDataWordNamesAnARMRoutineWhereNoIndexDoes) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  auto Image =
      loadStrippedSharedAssembly("pointed_routines", R"(
.syntax unified
.text
.arm
.p2align 2
.globl _start
.type _start,%function
_start:
  mov r0, #1
  bx lr
.type pointed,%function
pointed:
  push {r4, lr}
  bl called
  pop {r4, pc}
.type called,%function
called:
  mov r0, #5
  bx lr
.type unnamed,%function
unnamed:
  mov r0, #7
  bx lr
.type literal,%function
literal:
  mov r0, #9
  bx lr
constants:
  .word 1
  .word 2
  bx lr
.section .patched,"awx",%progbits
.p2align 2
  .word literal
  bx lr
.data
.p2align 2
slots:
  .word pointed
  .word constants
)",
                                 /*StripSections=*/false, /*WithStart=*/true);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  ASSERT_TRUE(Image->ExceptionMetadata.Functions.empty());
  ASSERT_EQ(Image->Entry & 1u, 0u);
  const va_t Start = Image->Entry;
  const va_t Pointed = Start + 8, Called = Start + 20, Unnamed = Start + 28;
  const va_t Literal = Start + 36, Constants = Start + 44;
  const Section *Data = Image->getSectionByName(".data");
  ASSERT_NE(Data, nullptr);
  const uint8_t *Slots = Image->readVA(Data->VA, 8);
  ASSERT_NE(Slots, nullptr);
  ASSERT_EQ(readLE<uint32_t>(Slots), Pointed);
  ASSERT_EQ(readLE<uint32_t>(Slots + 4), Constants);
  const Section *Patched = Image->getSectionByName(".patched");
  ASSERT_NE(Patched, nullptr);
  ASSERT_TRUE(Patched->isExecutable());
  const uint8_t *Pool = Image->readVA(Patched->VA, 4);
  ASSERT_NE(Pool, nullptr);
  ASSERT_EQ(readLE<uint32_t>(Pool), Literal);

  EXPECT_EQ(Image->instructionModeAt(Pointed), InstructionMode::ARM);
  // What the routine calls is ARM code as well.
  EXPECT_EQ(Image->instructionModeAt(Called), InstructionMode::ARM);
  // Nothing names the next routine.
  EXPECT_FALSE(Image->instructionModeAt(Unnamed));
  // A word in a section of code names this one, as a jump table's entry
  // would.
  EXPECT_FALSE(Image->instructionModeAt(Literal));
  // `.word 1` reads as a conditional instruction, which starts no routine.
  EXPECT_FALSE(Image->instructionModeAt(Constants));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  const auto Found = FuncDetector().detect(*Image, Dec);
  const auto Detects = [&](va_t Address) {
    return llvm::any_of(Found,
                        [&](const auto &F) { return F.first == Address; });
  };
  EXPECT_TRUE(Detects(Pointed));
  EXPECT_TRUE(Detects(Called));
  EXPECT_FALSE(Detects(Unnamed));
  EXPECT_FALSE(Detects(Literal));
  EXPECT_FALSE(Detects(Constants));
}

// A function no evidence gives a mode stays out of a whole unit, named once
// at its head with why; asking for that function alone still fails.
TEST_F(ELFARM32ModeTest, AWholeUnitNamesAFunctionWithoutAMode) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  auto Image = loadStrippedSharedAssembly("unknown_mode_unit", R"(
.syntax unified
.text
.thumb
.globl exported
.type exported,%function
.thumb_func
exported:
  movs r0, #1
  bx lr
.arm
.p2align 2
.type lone,%function
lone:
  .fnstart
  mov r0, #2
  bx lr
  .cantunwind
  .fnend
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  // lld closes the index with an empty entry at the end of the code.
  std::optional<va_t> Lone;
  for (const ExceptionFunction &Function : Image->ExceptionMetadata.Functions)
    if (!Lone && Function.Kind == RuntimeFunctionKind::Primary &&
        Function.ParseStatus != ExceptionParseStatus::Malformed &&
        !Image->instructionModeAt(Function.CodeRange.Begin))
      Lone = Function.CodeRange.Begin;
  ASSERT_TRUE(Lone.has_value());
  const std::string Library = tmpFile("unknown_mode_unit.so").string();
  const std::string Named = " at 0x" + llvm::utohexstr(*Lone) +
                            ": ARM/Thumb mode cannot be established";

  const auto Unit = exec(ndBin(), {"decompile", Library});
  ASSERT_TRUE(Unit.ok()) << Unit.err;
  const size_t Note = Unit.out.find(Named);
  ASSERT_NE(Note, std::string::npos) << Unit.out;
  EXPECT_EQ(Unit.out.find(" at 0x" + llvm::utohexstr(*Lone) + ":", Note + 1),
            std::string::npos)
      << Unit.out;
  EXPECT_NE(Unit.out.find("exported("), std::string::npos) << Unit.out;

  const auto Alone = exec(
      ndBin(), {"decompile", Library, "--func=0x" + llvm::utohexstr(*Lone)});
  EXPECT_FALSE(Alone.ok());
  EXPECT_NE(Alone.err.find("ARM/Thumb mode cannot be established"),
            std::string::npos)
      << Alone.err;
}

// Position-independent Thumb code takes a routine's address as
// `ldr rN, [pc, #k]; add rN, pc`, the literal being the routine's address
// with bit 0 set less the PC: what it gets is a Thumb code address, as a
// stored one is.
TEST_F(ELFARM32ModeTest, AddressTheCodeTakesStatesTheModeOfItsRoutine) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  auto Image = loadStrippedSharedAssembly("taken_address", R"(
.syntax unified
.text
.thumb
.globl taker
.type taker,%function
.thumb_func
taker:
  ldr.n r0, .Lliteral
.Lpc:
  add r0, pc
  bx lr
.p2align 2
.Lliteral:
  .word callback + 1 - (.Lpc + 4)
callback:
  movs r0, #7
  adds r0, r0, #1
  bx lr
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  va_t Taker = 0;
  for (const Export &Exp : Image->Exports)
    if (Exp.Name == "taker")
      Taker = clearThumbBit(Exp.Addr);
  ASSERT_NE(Taker, 0u);
  const uint8_t *Literal = Image->readVA(Taker + 8, 4);
  ASSERT_NE(Literal, nullptr);
  const uint32_t Address =
      readLE<uint32_t>(Literal) + static_cast<uint32_t>(Taker + 2 + 4);
  ASSERT_EQ(Address & 1u, 1u);
  const va_t Callback = Address & ~1u;

  EXPECT_EQ(Image->instructionModeAt(Callback), InstructionMode::Thumb);
  EXPECT_EQ(Image->instructionModeAt(Callback + 2), InstructionMode::Thumb);
  // The literal is data, whatever the code around it.
  EXPECT_FALSE(Image->instructionModeAt(Taker + 8));
}

// The unwinder resumes a frame in the instruction set of its PC
// (`_Unwind_SetIP` keeps its Thumb bit), so a landing pad no branch reaches
// is decoded in the mode of the call site that throws into it.
TEST_F(ELFARM32ModeTest, LandingPadsTakeTheModeOfTheirCallSites) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  const auto Source = tmpFile("landing_pads.cpp");
  std::ofstream(Source) << R"(
struct Failure {};
void may_throw(int);
extern "C" int catcher(int Value) {
  try {
    may_throw(Value);
  } catch (const Failure &) {
    return -1;
  } catch (...) {
    return -2;
  }
  return 0;
}
)";
  const auto Object = tmpFile("landing_pads.o");
  const auto Library = tmpFile("landing_pads.so");
  ASSERT_TRUE(exec(NEVERD_TEST_CLANG,
                   {"-target", "armv7-linux-gnueabihf", "-mthumb", "-O2",
                    "-fPIC", "-c", Source.string(), "-o", Object.string()})
                  .ok());
  ASSERT_TRUE(
      exec("ld.lld", {"-m", "armelf_linux_eabi", "-shared", "--strip-all",
                      Object.string(), "-o", Library.string()})
          .ok());
  auto Image = ELFLoader().load(Library);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());

  std::vector<va_t> Pads;
  for (const ExceptionFunction &Function : Image->ExceptionMetadata.Functions)
    if (Function.Itanium)
      for (const ItaniumCallSite &Site : Function.Itanium->CallSites)
        if (Site.LandingPadVA)
          Pads.push_back(Site.LandingPadVA);
  ASSERT_FALSE(Pads.empty());
  for (const va_t Pad : Pads) {
    SCOPED_TRACE(Pad);
    EXPECT_EQ(Image->instructionModeAt(Pad), InstructionMode::Thumb);
  }
  const auto C =
      exec(ndBin(), {"decompile", Library.string(), "--func=catcher"});
  EXPECT_TRUE(C.ok()) << C.err;
}

TEST_F(ELFARM32ModeTest, LinkerThunkToAnImportStandsForTheImport) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  auto Image = loadStrippedSharedAssembly("plt_thunk", R"(
.syntax unified
.text
.thumb
.globl tail_caller
.type tail_caller,%function
.thumb_func
tail_caller:
  ldr r0, .Lmessage
.Lpc:
  add r0, pc
  b.w puts
.p2align 2
.Lmessage:
  .word message - (.Lpc + 4)
.section .rodata
message:
  .asciz "through the thunk"
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  std::vector<va_t> Stubs;
  for (const auto &[Stub, Import] : Image->ImportStubIndices)
    if (Image->Imports[Import].Name == "puts")
      Stubs.push_back(Stub);
  ASSERT_EQ(Stubs.size(), 2u) << "the PLT entry and lld's thunk";
  std::vector<std::string> Owners;
  for (va_t Stub : Stubs)
    if (const Section *Owner = Image->getSectionFor(Stub))
      Owners.push_back(Owner->Name);
  EXPECT_EQ(Owners, (std::vector<std::string>{".text", ".plt"}));

  // The caller tail-calls the import with its argument.
  const auto C = exec(ndBin(), {"decompile", tmpFile("plt_thunk.so").string(),
                                "--func=tail_caller"});
  ASSERT_TRUE(C.ok()) << C.err;
  EXPECT_NE(C.out.find("puts(\"through the thunk\")"), std::string::npos)
      << C.out;
}

// A library's veneer for a routine the library defines goes to that
// definition, whose code says it never returns: a C++ runtime's throw
// helpers end in __cxa_throw without being on any list.
TEST_F(ELFARM32ModeTest, StopsAfterAVeneerToTheLibrarysOwnThrowHelper) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  auto Image = loadStrippedSharedAssembly("helper", R"(
.syntax unified
.text
.thumb
.globl caller
.type caller,%function
.thumb_func
caller:
  push {r4, lr}
  blx callee
  bl throw_helper
.arm
.p2align 2
.globl callee
.type callee,%function
callee:
  add r0, r0, #1
  bx lr
.thumb
.globl throw_helper
.type throw_helper,%function
.thumb_func
throw_helper:
  push {r4, lr}
  bl __cxa_throw
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Mode, InstructionMode::MixedARMThumb);
  std::set<va_t> Stubs;
  for (const auto &[Stub, Index] : Image->ImportStubIndices)
    if (Image->Imports[Index].Name == "throw_helper")
      Stubs.insert(Stub);
  ASSERT_FALSE(Stubs.empty());
  const va_t Stub = *Stubs.begin();
  const auto *Imp = Image->findImportStubAt(Stub);
  ASSERT_NE(Imp, nullptr);
  const auto Local = ownRoutineOfImport(*Image, *Imp);
  ASSERT_TRUE(Local);
  std::vector<MedFunc> Funcs(2);
  Funcs[0].Entry = *Local + 0x100;
  Funcs[1].Entry = *Local;
  Funcs[0].CompleteLiftCoverage = Funcs[1].CompleteLiftCoverage = true;
  auto &Caller = Funcs[0].Blocks.emplace_back();
  Caller.Id = 0;
  auto &Call = Caller.Ops.emplace_back();
  Call.Opcode = NdOp::CALL;
  Call.addInput(MedVar::makeConst(Stub, 4));
  Caller.Ops.emplace_back().Opcode = NdOp::RETURN;
  auto &Stop = Funcs[1].Blocks.emplace_back().Ops.emplace_back();
  Funcs[1].Blocks.front().Id = 0;
  Stop.Opcode = NdOp::INTRINSIC;
  Stop.addInput(MedVar::makeConst(static_cast<uint64_t>(Intrinsic::Brk), 2));
  propagateInternalNoReturn(Funcs, Arch::ARM, {}, Stubs, &*Image);
  EXPECT_TRUE(Funcs[0].DoesNotReturn);
  EXPECT_TRUE(Caller.Ops.front().DoesNotReturn);
  EXPECT_EQ(Caller.Ops.front().Inputs[0].ConstVal, Stub);
  propagateInternalNoReturn(Funcs, Arch::ARM, {{*Local, false}}, Stubs,
                            &*Image);
  EXPECT_FALSE(Funcs[0].DoesNotReturn);
  EXPECT_FALSE(Caller.Ops.front().DoesNotReturn);
  Image->UserNoReturn[Stub] = false;
  propagateInternalNoReturn(Funcs, Arch::ARM, {}, Stubs, &*Image);
  EXPECT_FALSE(Funcs[0].DoesNotReturn);
}

TEST_F(ELFARM32ModeTest, UsesAddressSpecificModesInMixedImages) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM mode fixture requires cross-target clang";
  const std::string ARM = R"(
.arm
.p2align 2
.globl arm32_add
.type arm32_add,%function
arm32_add:
  add r0, r0, r1
  bx lr
.size arm32_add, .-arm32_add
)";
  const std::string Thumb = R"(
.thumb
.p2align 1
.globl thumb32_add
.type thumb32_add,%function
.thumb_func
thumb32_add:
  adds r0, r0, r1
  bx lr
.size thumb32_add, .-thumb32_add
)";
  for (bool ThumbFirst : {false, true}) {
    SCOPED_TRACE(ThumbFirst);
    auto Image = loadAssembly(".syntax unified\n.text\n" +
                              (ThumbFirst ? Thumb + ARM : ARM + Thumb));
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    EXPECT_EQ(Image->Mode, InstructionMode::MixedARMThumb);
    EXPECT_EQ(Image->getFunctionSymbols().size(), 2u);
    const auto Functions = Image->getFunctionSymbols();
    ASSERT_EQ(Functions.size(), 2u);
    for (const Symbol *Function : Functions)
      EXPECT_EQ(Image->instructionModeAt(Function->Addr),
                Function->Name == "thumb32_add" ? InstructionMode::Thumb
                                                : InstructionMode::ARM);
    Decoder Dec;
    ASSERT_TRUE(Dec.init(*Image));
    for (const Symbol *Function : Functions) {
      ASSERT_TRUE(Dec.selectMode(*Image, Function->Addr));
      EXPECT_EQ(Dec.currentMode(), Image->instructionModeAt(Function->Addr));
    }
    const auto Object = tmpFile("mode.o").string();
    const auto Headers = exec(ndBin(), {"headers", "--json", Object});
    ASSERT_TRUE(Headers.ok()) << Headers.err;
    EXPECT_NE(Headers.out.find("mixed_arm_thumb"), std::string::npos)
        << Headers.out;
    const auto Symbols = exec(ndBin(), {"symbols", "--json", Object});
    ASSERT_TRUE(Symbols.ok()) << Symbols.err;
    EXPECT_NE(Symbols.out.find("arm32_add"), std::string::npos);
    EXPECT_NE(Symbols.out.find("thumb32_add"), std::string::npos);
    const auto Lifted = exec(ndBin(), {"lift", "--dump-low", Object});
    EXPECT_TRUE(Lifted.ok()) << Lifted.err;
    EXPECT_NE(Lifted.out.find("arm32_add"), std::string::npos);
    EXPECT_NE(Lifted.out.find("thumb32_add"), std::string::npos);
  }
}

TEST_F(ELFARM32ModeTest, FunctionModeHintsRespectMappingEvidence) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM mode fixture requires cross-target clang";
  auto Image = loadAssembly(R"(
.syntax unified
.text
.thumb
.globl mapped_thumb
.type mapped_thumb,%function
.thumb_func
mapped_thumb:
  adds r0, r0, r1
  bx lr
.size mapped_thumb, .-mapped_thumb
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const auto Functions = Image->getFunctionSymbols();
  ASSERT_EQ(Functions.size(), 1u);
  const va_t Entry = Functions.front()->Addr;
  BinaryLoadOptions Options;
  Options.ARMFunctionModes.emplace(Entry, InstructionMode::Thumb);
  const auto Object = tmpFile("mode.o");
  auto Allowed = loadBinary(Object, Options);
  ASSERT_TRUE(static_cast<bool>(Allowed))
      << llvm::toString(Allowed.takeError());
  EXPECT_EQ(Allowed->instructionModeAt(Entry), InstructionMode::Thumb);

  Options.ARMFunctionModes[Entry] = InstructionMode::ARM;
  auto Rejected = loadBinary(Object, Options);
  ASSERT_FALSE(static_cast<bool>(Rejected));
  EXPECT_NE(llvm::toString(Rejected.takeError()).find("conflicts"),
            std::string::npos);
}

TEST_F(ELFARM32ModeTest, RejectsAThumbFunctionAliasOverARMMappingEvidence) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM mode fixture requires cross-target clang";
  auto Image = loadAssembly(R"(
.syntax unified
.text
.arm
.globl arm32_add
.type arm32_add,%function
arm32_add:
  add r0, r0, r1
  bx lr
.size arm32_add, .-arm32_add
.globl conflicting_alias
.type conflicting_alias,%function
.set conflicting_alias, arm32_add + 1
)");
  ASSERT_FALSE(static_cast<bool>(Image));
  EXPECT_NE(llvm::toString(Image.takeError())
                .find("conflicting ARM/Thumb instruction modes"),
            std::string::npos);
}

TEST_F(ELFARM32ModeTest, AFunctionSymbolOnDataLeavesTheFileReadable) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM mode fixture requires cross-target clang";
  // A stub that was written as words: the assembler calls them data. The
  // Thumb bit of the second is no evidence against that either.
  auto Image = loadAssembly(R"(
.syntax unified
.text
.thumb
.globl first
.type first,%function
.thumb_func
first:
  adds r0, r0, #1
  bx lr
.size first, .-first
.p2align 2
.globl stub
.type stub,%function
stub:
  .word 0xe3e00000, 0xe12fff1e
.size stub, .-stub
.globl thumb_stub
.type thumb_stub,%function
.thumb_func
thumb_stub:
  .word 0x47702000
.size thumb_stub, .-thumb_stub
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->instructionModeAt(0), InstructionMode::Thumb);
  EXPECT_EQ(Image->ARMCodeModeEntries.size(), 1u);
  EXPECT_FALSE(Image->instructionModeAt(4));
  EXPECT_FALSE(Image->instructionModeAt(12));
  ASSERT_EQ(Image->LoadDiagnostics.size(), 1u);
  EXPECT_EQ(Image->LoadDiagnostics.front().Code, "elf.arm_function_on_data");
  EXPECT_NE(Image->LoadDiagnostics.front().Message.find("data: 2, the first"),
            std::string::npos)
      << Image->LoadDiagnostics.front().Message;
}

TEST_F(ELFARM32ModeTest, AnUnwindIndexNamesTheFunctionsOfAFileWithoutSections) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM unwind fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";
  // Nothing calls the second function or holds its address, and the words
  // behind it are none.
  auto Image = loadStrippedLinkedAssembly("indexed", R"(
.syntax unified
.text
.arm
.globl _start
.type _start,%function
_start:
  .fnstart
  mov r0, #1
  bx lr
  .cantunwind
  .fnend
.size _start, .-_start
.type alone,%function
alone:
  .fnstart
  .save {r4, lr}
  push {r4, lr}
  mov r4, r0
  pop {r4, pc}
  .fnend
.size alone, .-alone
.word 0xffffffff
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_TRUE(Image->Sections.empty());
  const auto Functions = Image->getFunctionSymbols();
  ASSERT_EQ(Functions.size(), 2u);
  EXPECT_EQ(Functions[0]->Addr, Image->Entry);
  EXPECT_EQ(Functions[1]->Addr, Image->Entry + 8);
}

TEST_F(ELFARM32ModeTest, IndexedPCTransfersRetainTheDefaultAndSharedCases) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM mode fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  // The first case is the only path to the nested call. Two indices
  // reach the same addition, which still consumes the original index.
  for (bool Branches : {false, true}) {
    const std::string Name = Branches ? "branches" : "addresses";
    SCOPED_TRACE(Name);
    const std::string Source =
        std::string(".set branches, ") + (Branches ? "1" : "0") + R"(
.syntax unified
.text
.arm
.globl _start
.type _start,%function
_start:
  cmp r0, #2
.if branches
  addls pc, pc, r0, lsl #2
.else
  ldrls pc, [pc, r0, lsl #2]
.endif
  b .Ldefault
.if branches
  b .Lfirst
  b .Lother
  b .Lother
.else
  .word .Lfirst, .Lother, .Lother
.endif
.Lfirst:
  push {r4, lr}
  bl .Lhidden
  pop {r4, pc}
.Lother:
  add r0, r0, #20
  bx lr
.Ldefault:
  mov r0, #3
  bx lr
.size _start,.-_start
.type .Lhidden,%function
.Lhidden:
  mov r0, #42
  bx lr
.size .Lhidden,.-.Lhidden
)";
    auto Image = loadStrippedLinkedAssembly(Name, Source);
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    ASSERT_TRUE(Image->Sections.empty());
    const auto Entry = "sub_" + llvm::utohexstr(Image->Entry);
    const auto Binary = tmpFile(Name + "-stripped.elf");
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM ? "LLVMC" : "HighC");
      std::vector<std::string> Args{"decompile", Binary.string()};
      if (LLVM)
        Args.push_back("--llvm");
      const auto C = exec(ndBin(), Args);
      ASSERT_TRUE(C.ok()) << C.err;
      ASSERT_EQ(C.out.find("__builtin_trap"), std::string::npos) << C.out;
      const auto Output = tmpFile(Name + (LLVM ? "-llvm.c" : "-high.c"));
      {
        std::ofstream File(Output);
        File << C.out << "\nint main(void) {\n  return " << Entry
             << "(0) != 42 || " << Entry << "(1) != 21 || " << Entry
             << "(2) != 22 || " << Entry << "(3) != 3 || " << Entry
             << "(-1) != 3;\n}\n";
      }
      const auto Executable = tmpExecutable(Name + (LLVM ? "-llvm" : "-high"));
      const auto Compiled =
          exec(NEVERD_TEST_CLANG,
               {"-std=c11", "-Werror=implicit-function-declaration", "-O0",
                Output.string(), "-o", Executable.string()});
      ASSERT_TRUE(Compiled.ok()) << Compiled.err << "\n" << C.out;
      const auto Ran = exec(Executable.string(), {});
      EXPECT_TRUE(Ran.ok()) << Ran.err << "\n" << C.out;
    }
  }
}

TEST_F(ELFARM32ModeTest, CompactPCAnchorMayLieInsideTheByteTable) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM byte table requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM ELF linker is unavailable";

  // The ADD reads PC at the second word of data. Slot zero must add
  // at least one instruction to reach code. A literal can provide the
  // same base as ADR, including when there are no section headers.
  for (bool Literal : {false, true}) {
    for (bool IntoData : {false, true}) {
      const std::string Name = std::string(Literal ? "pool" : "adr") +
                               (IntoData ? "_invalid" : "_valid");
      SCOPED_TRACE(Name);
      const auto Source = std::string(".set literal, ") +
                          (Literal ? "1" : "0") + "\n.set first, " +
                          (IntoData ? "0" : "1") + R"(
.syntax unified
.text
.arm
.globl _start
.type _start,%function
_start:
.if literal
  ldr r2, .Lptr
.endif
  cmp r0, #5
  bhi .Ldefault
.if !literal
  adr r2, .Ltable
.endif
  ldrb r1, [r2, r0]
  add pc, pc, r1, lsl #2
.Ltable:
  .byte first, 4, 4, 4, 1, 4
  .balign 4, 0
.Lfirst:
  push {r4, lr}
  bl .Lhidden
  pop {r4, pc}
.Lother:
  add r0, r0, #20
  bx lr
.Ldefault:
  mov r0, #3
  bx lr
.size _start,.-_start
.Lhidden:
  mov r0, #42
  bx lr
.if literal
.Lptr:
  .word .Ltable
.endif
)";
      auto Stripped = loadStrippedLinkedAssembly(Name, Source);
      ASSERT_TRUE(static_cast<bool>(Stripped))
          << llvm::toString(Stripped.takeError());
      auto Linked = ELFLoader().load(tmpFile(Name + "-linked.elf"));
      ASSERT_TRUE(static_cast<bool>(Linked))
          << llvm::toString(Linked.takeError());
      for (const auto *Image : {&*Linked, &*Stripped}) {
        SCOPED_TRACE(Image->Sections.empty() ? "segments" : "sections");
        Decoder Dec;
        ASSERT_TRUE(Dec.init(*Image));
        auto F = CFGBuilder().build(*Image, Dec, Image->Entry);
        if (IntoData) {
          EXPECT_TRUE(F.JumpTables.empty());
          EXPECT_TRUE(F.ValueDispatches.empty());
          continue;
        }
        EXPECT_EQ(F.JumpTables.size(), 1u);
        if (F.JumpTables.empty())
          continue;
        const auto &Table = F.JumpTables.front();
        EXPECT_TRUE(Table.IndexDomainAuthenticated);
        EXPECT_EQ(Table.EntrySize, 1u);
        ASSERT_EQ(Table.Targets.size(), 6u);
        EXPECT_EQ(Table.Targets.front(), Image->Entry + 28);
        EXPECT_EQ(Table.Targets.back(), Image->Entry + 40);
      }
      if (IntoData)
        continue;
      const auto Entry = "sub_" + llvm::utohexstr(Stripped->Entry);
      const auto Fast =
          exec(ndBin(),
               {"fast-decompile", tmpFile(Name + "-stripped.elf").string()});
      ASSERT_TRUE(Fast.ok()) << Fast.err;
      EXPECT_EQ(Fast.out.find("is left out"), std::string::npos) << Fast.out;
      EXPECT_NE(Fast.out.find(Entry + "("), std::string::npos) << Fast.out;
      EXPECT_NE(Fast.out.find("switch ("), std::string::npos) << Fast.out;
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM ? "LLVMC" : "HighC");
        std::vector<std::string> Args{"decompile",
                                      tmpFile(Name + "-stripped.elf").string()};
        if (LLVM)
          Args.push_back("--llvm");
        const auto C = exec(ndBin(), Args);
        ASSERT_TRUE(C.ok()) << C.err;
        EXPECT_EQ(C.out.find("__builtin_trap"), std::string::npos) << C.out;
        const auto File = tmpFile(Name + (LLVM ? "-llvm.c" : "-high.c"));
        {
          std::ofstream Output(File);
          Output << C.out << "\nint main(void) { return " << Entry
                 << "(0) != 42 || " << Entry << "(4) != 42 || " << Entry
                 << "(1) != 21 || " << Entry << "(5) != 25 || " << Entry
                 << "(6) != 3 || " << Entry << "(-1) != 3; }\n";
        }
        const auto Binary = tmpExecutable(Name + (LLVM ? "-llvm" : "-high"));
        const auto Built = exec(NEVERD_TEST_CLANG,
                                {"-std=c11", "-Werror=int-conversion",
                                 "-Werror=implicit-function-declaration", "-O0",
                                 File.string(), "-o", Binary.string()});
        EXPECT_TRUE(Built.ok()) << Built.err << C.out;
        if (Built.ok() && C.out.find("__builtin_trap") == std::string::npos)
          EXPECT_TRUE(exec(Binary.string(), {}).ok()) << C.out;
      }
    }
  }
}

TEST_F(ELFARM32ModeTest, DecompilesCallsAcrossARMAndThumbRegions) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM interworking fixture requires cross-target clang";
  auto Image = loadAssembly(R"(
.syntax unified
.text
.arm
.p2align 2
.globl arm_leaf
.type arm_leaf,%function
arm_leaf:
  add r0, r0, r1
  bx lr
.size arm_leaf, .-arm_leaf
.globl arm_call_thumb
.type arm_call_thumb,%function
arm_call_thumb:
  push {lr}
  blx thumb_leaf
  pop {pc}
.size arm_call_thumb, .-arm_call_thumb
.thumb
.p2align 1
.globl thumb_leaf
.type thumb_leaf,%function
.thumb_func
thumb_leaf:
  adds r0, r0, r1
  bx lr
.size thumb_leaf, .-thumb_leaf
.globl thumb_call_arm
.type thumb_call_arm,%function
.thumb_func
thumb_call_arm:
  push {lr}
  blx arm_leaf
  pop {pc}
.size thumb_call_arm, .-thumb_call_arm
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  ASSERT_EQ(Image->Mode, InstructionMode::MixedARMThumb);
  ASSERT_EQ(Image->getFunctionSymbols().size(), 4u);
  const uint8_t *ARMCall = Image->readVA(12, 4);
  const uint8_t *ThumbCall = Image->readVA(26, 4);
  ASSERT_NE(ARMCall, nullptr);
  ASSERT_NE(ThumbCall, nullptr);
  uint32_t ARMEncoding;
  uint16_t ThumbEncoding[2];
  std::memcpy(&ARMEncoding, ARMCall, sizeof(ARMEncoding));
  std::memcpy(ThumbEncoding, ThumbCall, sizeof(ThumbEncoding));
  EXPECT_EQ(ARMEncoding, 0xfa000000u);
  EXPECT_EQ(ThumbEncoding[0], 0xf7ffu);
  EXPECT_EQ(ThumbEncoding[1], 0xeff2u);
  const auto Object = tmpFile("mode.o").string();
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVMC" : "HighC");
    const auto Output = tmpFile(LLVM ? "mixed-llvm.c" : "mixed-high.c");
    std::vector<std::string> Arguments{"decompile"};
    if (LLVM)
      Arguments.push_back("--llvm");
    Arguments.insert(Arguments.end(), {"-o", Output.string(), Object});
    const auto Decompiled = exec(ndBin(), Arguments);
    ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
    std::ifstream Input(Output);
    const std::string Source(std::istreambuf_iterator<char>(Input), {});
    EXPECT_NE(Source.find("arm_call_thumb"), std::string::npos) << Source;
    EXPECT_NE(Source.find("thumb_call_arm"), std::string::npos) << Source;
    EXPECT_EQ(Source.find("return (int32_t)thumb_call_arm()"),
              std::string::npos)
        << Source;
    if (!LLVM) {
      EXPECT_NE(Source.find("arm_call_thumb(int32_t arg0, int32_t arg1)"),
                std::string::npos)
          << Source;
      EXPECT_NE(Source.find("thumb_call_arm(int32_t arg0, int32_t arg1)"),
                std::string::npos)
          << Source;
      EXPECT_NE(Source.find("thumb_leaf(arg0, arg1)"), std::string::npos)
          << Source;
      EXPECT_NE(Source.find("arm_leaf(arg0, arg1)"), std::string::npos)
          << Source;
    }
    EXPECT_EQ(Source.find("/* unknown"), std::string::npos) << Source;
    {
      std::ofstream CFile(Output, std::ios::app);
      CFile << "\nint main(void) {\n"
               "  return arm_call_thumb(7, 5) == 12 && "
               "thumb_call_arm(7, 5) == 12 && "
               "arm_call_thumb(0xffffffffu, 2) == 1 && "
               "thumb_call_arm(0xffffffffu, 2) == 1 ? 0 : 1;\n"
               "}\n";
    }
    const auto Executable = tmpExecutable(LLVM ? "mixed-llvm" : "mixed-high");
    const auto Compiled = exec(
        NEVERD_TEST_CLANG, {"-std=c11", "-Werror=implicit-function-declaration",
                            "-O0", Output.string(), "-o", Executable.string()});
    ASSERT_TRUE(Compiled.ok()) << Compiled.err << "\n" << Source;
    const auto Ran = exec(Executable.string(), {});
    EXPECT_TRUE(Ran.ok()) << Ran.err;
  }
}

TEST_F(ELFARM32ModeTest, AnAddressMovedInTwoHalvesNamesWhatStandsThere) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM address halves require cross-target clang";
  auto Image = loadAssembly(R"(
.syntax unified
.text
.macro routine name
.p2align 2
.globl \name
.type \name,%function
\name:
.endm
.macro routines state
routine \state\()_greet
  push {r4, lr}
  movw r0, #:lower16:.Lgreeting
  movt r0, #:upper16:.Lgreeting
  bl say
  adds r0, r0, #1
  pop {r4, pc}
routine \state\()_count
  movw r2, #:lower16:calls
  movw r1, #:lower16:total
  movt r2, #:upper16:calls
  movt r1, #:upper16:total
  ldr r3, [r2]
  adds r3, r3, #1
  str r3, [r2]
  ldr r1, [r1]
  adds r0, r0, r1
  bx lr
routine \state\()_each
  push {r4, lr}
  mov r1, r0
  movw r0, #:lower16:thumb_count
  movt r0, #:upper16:thumb_count
  bl apply
  adds r0, r0, #1
  pop {r4, pc}
routine \state\()_number
  movw r0, #0x5678
  movt r0, #0x1234
  bx lr
.endm
.arm
routines arm
.thumb
routines thumb
.section .rodata.str1.1,"aMS",%progbits,1
.Lgreeting:
  .asciz "hello there"
.bss
.p2align 2
.globl calls
calls:
  .skip 4
.globl total
total:
  .skip 4
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const auto Object = tmpFile("mode.o").string();
  const auto textOf = [&](std::vector<std::string> Arguments,
                          const std::string &Name) {
    const auto Output = tmpFile(Name);
    Arguments.insert(Arguments.end(), {Object, "-o", Output.string()});
    const auto Result = exec(ndBin(), Arguments);
    EXPECT_TRUE(Result.ok()) << Result.err;
    std::ifstream Input(Output);
    return std::string(std::istreambuf_iterator<char>(Input), {});
  };
  struct Route {
    std::string Name;
    std::vector<std::string> Arguments;
    llvm::StringRef Greets;
    llvm::StringRef Applies;
  };
  for (const Route &R :
       std::vector<Route>{{"high.c",
                           {"decompile", "--language=c"},
                           "say(\"hello there\")",
                           "apply(thumb_count, "},
                          {"llvm.c",
                           {"decompile", "--language=c", "--llvm"},
                           "say((uint32_t)(void*)Lgreeting)",
                           "apply((uint32_t)(void*)thumb_count, "},
                          {"fast.txt",
                           {"fast-decompile"},
                           "say(\"hello there\")",
                           "apply(&thumb_count, "}}) {
    SCOPED_TRACE(R.Name);
    const std::string Written = textOf(R.Arguments, R.Name);
    const llvm::StringRef Text = Written;
    // Once in ARM and once in Thumb code.
    EXPECT_EQ(Text.count(R.Greets), 2u) << Written;
    EXPECT_EQ(Text.count(R.Applies), 2u) << Written;
    EXPECT_EQ(Text.count("return 0x12345678;"), 2u) << Written;
  }
}

// The words an object file's code keeps for itself: a relocation makes one the
// address of a string, a variable or a function, and one is a number.
TEST_F(ELFARM32ModeTest, ARelocatedLiteralNamesWhatStandsThere) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM literal words require cross-target clang";
  auto Image = loadAssembly(R"(
.syntax unified
.text
.macro routine name
.p2align 2
.globl \name
.type \name,%function
\name:
.endm
.macro routines state
routine \state\()_greet
  push {r4, lr}
  ldr r0, 1f
  bl say
  adds r0, r0, #1
  pop {r4, pc}
.p2align 2
1: .word .Lgreeting
routine \state\()_count
  ldr r2, 1f
  ldr r1, 1f+4
  ldr r3, [r2]
  adds r3, r3, #1
  str r3, [r2]
  ldr r1, [r1]
  adds r0, r0, r1
  bx lr
.p2align 2
1: .word calls
  .word total
routine \state\()_each
  push {r4, lr}
  mov r1, r0
  ldr r0, 1f
  bl apply
  adds r0, r0, #1
  pop {r4, pc}
.p2align 2
1: .word thumb_count
routine \state\()_number
  ldr r0, 1f
  bx lr
.p2align 2
1: .word 0x12345678
.endm
.arm
routines arm
.thumb
routines thumb
.section .rodata.str1.1,"aMS",%progbits,1
.Lgreeting:
  .asciz "hello there"
.bss
.p2align 2
.globl calls
calls:
  .skip 4
.globl total
total:
  .skip 4
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const auto Object = tmpFile("mode.o").string();
  struct Route {
    std::string Name;
    std::vector<std::string> Arguments;
    llvm::StringRef Greets;
    llvm::StringRef Applies;
  };
  for (const Route &R :
       std::vector<Route>{{"high.c",
                           {"decompile", "--language=c"},
                           "say(\"hello there\")",
                           "apply(thumb_count, "},
                          {"llvm.c",
                           {"decompile", "--language=c", "--llvm"},
                           "say((uint32_t)(void*)unk_",
                           "apply((uint32_t)(void*)thumb_count, "},
                          {"fast.txt",
                           {"fast-decompile"},
                           "say(\"hello there\")",
                           "apply(&thumb_count, "}}) {
    SCOPED_TRACE(R.Name);
    const auto Output = tmpFile(R.Name);
    std::vector<std::string> Arguments = R.Arguments;
    Arguments.insert(Arguments.end(), {Object, "-o", Output.string()});
    const auto Result = exec(ndBin(), Arguments);
    ASSERT_TRUE(Result.ok()) << Result.err;
    std::ifstream Input(Output);
    const std::string Written(std::istreambuf_iterator<char>(Input), {});
    const llvm::StringRef Text = Written;
    // Once in ARM and once in Thumb code.
    EXPECT_EQ(Text.count(R.Greets), 2u) << Written;
    EXPECT_EQ(Text.count(R.Applies), 2u) << Written;
    EXPECT_EQ(Text.count("return 0x12345678;"), 2u) << Written;
  }
}

// A linked file without symbols says nowhere which bytes among its code are
// data. What the code loads from there is what the file holds, as nothing
// relocates it: a number, or the distance to a string. A number may be as
// small as the addresses of an image linked at zero, and is none.
TEST_F(ELFARM32ModeTest, AStrippedFileKeepsItsLiteralsAmongTheCode) {
  if (!hasCrossTargetClang() || !exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ARM cross assembler or linker unavailable";
  auto Image = loadStrippedSharedAssembly("literals", R"(
.syntax unified
.text
.macro routine name
.p2align 2
.globl \name
.type \name,%function
\name:
.endm
.macro routines state, ahead
routine \state\()_greet
  push {r4, lr}
  ldr r0, 1f
2: add r0, pc, r0
  bl say
  adds r0, r0, #1
  pop {r4, pc}
.p2align 2
1: .word .Lgreeting-(2b+\ahead)
routine \state\()_number
  ldr r0, 1f
  bx lr
.p2align 2
1: .word 0x12345678
routine \state\()_field
  ldr r2, 1f
  ldr r0, [r0, r2]
  bx lr
.p2align 2
1: .word 0x124
.endm
.arm
routines arm, 8
.thumb
routines thumb, 4
.section .rodata.str1.1,"aMS",%progbits,1
.Lgreeting:
  .asciz "hello there"
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  ASSERT_TRUE(Image->isPotentiallyRelocatableAddress(0x124));
  const auto Library = tmpFile("literals.so").string();
  struct Route {
    std::string Name;
    std::vector<std::string> Arguments;
    llvm::StringRef Reads;
  };
  for (const Route &R :
       std::vector<Route>{{"high.c",
                           {"decompile", "--language=c"},
                           "return *(int32_t *)(arg0 + 0x124);"},
                          {"fast.txt",
                           {"fast-decompile"},
                           "return *(uint32_t *)(r0 + 0x124);"}}) {
    SCOPED_TRACE(R.Name);
    const auto Output = tmpFile(R.Name);
    std::vector<std::string> All = R.Arguments;
    All.insert(All.end(), {Library, "-o", Output.string()});
    const auto Result = exec(ndBin(), All);
    ASSERT_TRUE(Result.ok()) << Result.err;
    std::ifstream Input(Output);
    const std::string Written(std::istreambuf_iterator<char>(Input), {});
    const llvm::StringRef Text = Written;
    EXPECT_EQ(Text.count("say(\"hello there\")"), 2u) << Written;
    EXPECT_EQ(Text.count("return 0x12345678;"), 2u) << Written;
    EXPECT_EQ(Text.count(R.Reads), 2u) << Written;
  }
}

TEST_F(ELFARM32ModeTest, RecoversForwardedArgumentsAcrossModeChains) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM interworking fixture requires cross-target clang";
  auto Image = loadAssembly(R"(
.syntax unified
.text
.arm
.p2align 2
.globl arm_outer
.type arm_outer,%function
arm_outer:
  push {lr}
  blx thumb_middle
  pop {pc}
.size arm_outer, .-arm_outer
.thumb
.p2align 1
.globl thumb_middle
.type thumb_middle,%function
.thumb_func
thumb_middle:
  push {lr}
  blx arm_leaf
  pop {pc}
.size thumb_middle, .-thumb_middle
.arm
.p2align 2
.globl arm_leaf
.type arm_leaf,%function
arm_leaf:
  add r0, r0, r1
  bx lr
.size arm_leaf, .-arm_leaf
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const auto Output = tmpFile("chain.c");
  const auto Decompiled = exec(ndBin(), {"decompile", "-o", Output.string(),
                                         tmpFile("mode.o").string()});
  ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
  std::ifstream Input(Output);
  const std::string Source(std::istreambuf_iterator<char>(Input), {});
  EXPECT_NE(Source.find("arm_outer(int32_t arg0, int32_t arg1)"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("thumb_middle(int32_t arg0, int32_t arg1)"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("thumb_middle(arg0, arg1)"), std::string::npos)
      << Source;
  {
    std::ofstream CFile(Output, std::ios::app);
    CFile << "\nint main(void) { return arm_outer(7, 5) == 12 && "
             "arm_outer(0xffffffffu, 2) == 1 ? 0 : 1; }\n";
  }
  const auto Executable = tmpExecutable("chain");
  const auto Compiled = exec(
      NEVERD_TEST_CLANG, {"-std=c11", "-Werror=implicit-function-declaration",
                          "-O0", Output.string(), "-o", Executable.string()});
  ASSERT_TRUE(Compiled.ok()) << Compiled.err << "\n" << Source;
  EXPECT_TRUE(exec(Executable.string(), {}).ok());
}

TEST_F(ELFARM32ModeTest, AppliesThumbWideBranchRelocations) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM branch fixture requires cross-target clang";
  auto Image = loadAssembly(R"(
.syntax unified
.text
.thumb
.p2align 1
.globl thumb_branch
.type thumb_branch,%function
.thumb_func
thumb_branch:
  cmp r0, #0
  beq.w thumb_target
  b.w thumb_target
  bx lr
.size thumb_branch, .-thumb_branch
.globl thumb_target
.type thumb_target,%function
.thumb_func
thumb_target:
  adds r0, r0, #1
  bx lr
.size thumb_target, .-thumb_target
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const uint8_t *Conditional = Image->readVA(2, 4);
  const uint8_t *Unconditional = Image->readVA(6, 4);
  ASSERT_NE(Conditional, nullptr);
  ASSERT_NE(Unconditional, nullptr);
  uint16_t ConditionalHalfwords[2], UnconditionalHalfwords[2];
  std::memcpy(ConditionalHalfwords, Conditional, 4);
  std::memcpy(UnconditionalHalfwords, Unconditional, 4);
  EXPECT_EQ(ConditionalHalfwords[0], 0xf000u);
  EXPECT_EQ(ConditionalHalfwords[1], 0x8003u);
  EXPECT_EQ(UnconditionalHalfwords[0], 0xf000u);
  EXPECT_EQ(UnconditionalHalfwords[1], 0xb801u);
}

TEST_F(ELFARM32ModeTest, AppliesARMCallRelocationToHalfwordThumbEntry) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM branch fixture requires cross-target clang";
  auto Image = loadAssembly(R"(
.syntax unified
.text
.arm
.globl arm_to_thumb_half
.type arm_to_thumb_half,%function
arm_to_thumb_half:
  blx thumb_half
  bx lr
.size arm_to_thumb_half, .-arm_to_thumb_half
.thumb
  nop
.globl thumb_half
.type thumb_half,%function
.thumb_func
thumb_half:
  adds r0, r0, r1
  bx lr
.size thumb_half, .-thumb_half
)");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->instructionModeAt(10), InstructionMode::Thumb);
  const uint8_t *Call = Image->readVA(0, 4);
  ASSERT_NE(Call, nullptr);
  uint32_t Encoding = 0;
  std::memcpy(&Encoding, Call, sizeof(Encoding));
  EXPECT_EQ(Encoding, 0xfb000000u);
}

TEST_F(ELFARM32ModeTest, RetainsHalfwordBitInGeneratedARMToThumbCall) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM interworking fixture requires cross-target clang";
  auto Source = loadAssembly(R"(
.syntax unified
.text
.arm
.globl arm_caller
.type arm_caller,%function
arm_caller:
  bx lr
.size arm_caller, .-arm_caller
.thumb
.globl thumb_callee
.type thumb_callee,%function
.thumb_func
thumb_callee:
  bx lr
.size thumb_callee, .-thumb_callee
)");
  ASSERT_TRUE(static_cast<bool>(Source)) << llvm::toString(Source.takeError());
  ASSERT_EQ(Source->Mode, InstructionMode::MixedARMThumb);

  CompiledImage Compiled;
  Compiled.Bytes.resize(14);
  const uint32_t PackedBL = 0xeb000000u;
  std::memcpy(Compiled.Bytes.data(), &PackedBL, sizeof(PackedBL));
  CompiledSection Code;
  Code.Name = ".text";
  Code.VA = 0x2000;
  Code.Size = Compiled.Bytes.size();
  Code.Kind = llvm::mc_rewrite::RewriteSectionKind::Code;
  CompiledFixupReference Call;
  Call.Offset = 0;
  Call.Symbol = "thumb_callee";
  Call.IsPCRel = true;
  Call.IsResolved = true;
  Call.BitWidth = 24;
  Call.ResolvedValue = 10; // Exact target 0x200a; BL packed it to 0x2008.
  Code.FixupReferences.push_back(Call);
  Compiled.Sections.push_back(Code);
  Compiled.SourceFunctionOwners.push_back({"arm_caller", "arm_caller", 0x2000});
  Compiled.SourceFunctionOwners.push_back(
      {"thumb_callee", "thumb_callee", 0x200a});
  Compiled.SourceFunctionOriginalVAs["arm_caller"] = 0;
  Compiled.SourceFunctionOriginalVAs["thumb_callee"] = 4;

  std::string Detail;
  ASSERT_TRUE(repairMixedARMInterworkingCalls(Compiled, *Source, Detail))
      << Detail;
  uint32_t BLX = 0;
  std::memcpy(&BLX, Compiled.Bytes.data(), sizeof(BLX));
  EXPECT_EQ(BLX, 0xfb000000u);

  const uint32_t PackedBranch = 0xea000000u;
  std::memcpy(Compiled.Bytes.data(), &PackedBranch, sizeof(PackedBranch));
  Detail.clear();
  EXPECT_FALSE(repairMixedARMInterworkingCalls(Compiled, *Source, Detail));
  EXPECT_NE(Detail.find("interworking veneer"), std::string::npos);
  uint32_t Unchanged = 0;
  std::memcpy(&Unchanged, Compiled.Bytes.data(), sizeof(Unchanged));
  EXPECT_EQ(Unchanged, PackedBranch);
}

TEST_F(ELFARM32ModeTest, RepairsHalfwordAlignedGeneratedThumbToARMCall) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "ARM interworking fixture requires cross-target clang";
  auto Source = loadAssembly(R"(
.syntax unified
.text
.thumb
.globl thumb_caller
.type thumb_caller,%function
.thumb_func
thumb_caller:
  bx lr
  nop
.size thumb_caller, .-thumb_caller
.arm
.globl arm_callee
.type arm_callee,%function
arm_callee:
  bx lr
.size arm_callee, .-arm_callee
)");
  ASSERT_TRUE(static_cast<bool>(Source)) << llvm::toString(Source.takeError());
  ASSERT_EQ(Source->Mode, InstructionMode::MixedARMThumb);

  CompiledImage Compiled;
  Compiled.Bytes.resize(10);
  const uint32_t PackedBL = 0xf801f000u;
  std::memcpy(Compiled.Bytes.data(), &PackedBL, sizeof(PackedBL));
  CompiledSection Code;
  Code.Name = ".text";
  Code.VA = 0x2002;
  Code.Size = Compiled.Bytes.size();
  Code.Kind = llvm::mc_rewrite::RewriteSectionKind::Code;
  CompiledFixupReference Call;
  Call.Offset = 0;
  Call.Symbol = "arm_callee";
  Call.IsPCRel = true;
  Call.IsResolved = true;
  Call.BitWidth = 32;
  Call.ResolvedValue = 6; // BL reaches 0x2008 without changing mode.
  Code.FixupReferences.push_back(Call);
  Compiled.Sections.push_back(Code);
  Compiled.SourceFunctionOwners.push_back(
      {"thumb_caller", "thumb_caller", 0x2002});
  Compiled.SourceFunctionOwners.push_back({"arm_callee", "arm_callee", 0x2008});
  Compiled.SourceFunctionOriginalVAs["thumb_caller"] = 0;
  Compiled.SourceFunctionOriginalVAs["arm_callee"] = 4;

  std::string Detail;
  ASSERT_TRUE(repairMixedARMInterworkingCalls(Compiled, *Source, Detail))
      << Detail;
  uint32_t BLX = 0;
  std::memcpy(&BLX, Compiled.Bytes.data(), sizeof(BLX));
  EXPECT_EQ(BLX, 0xe802f000u);

  const uint32_t PackedBranch = 0xb801f000u;
  std::memcpy(Compiled.Bytes.data(), &PackedBranch, sizeof(PackedBranch));
  Detail.clear();
  EXPECT_FALSE(repairMixedARMInterworkingCalls(Compiled, *Source, Detail));
  EXPECT_NE(Detail.find("interworking veneer"), std::string::npos);
  uint32_t Unchanged = 0;
  std::memcpy(&Unchanged, Compiled.Bytes.data(), sizeof(Unchanged));
  EXPECT_EQ(Unchanged, PackedBranch);
}

} // namespace

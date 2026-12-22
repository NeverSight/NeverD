//===- XtensaTests.cpp - Xtensa loading, lifting and pipeline tests -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Linked Xtensa ELF inputs under the windowed and the CALL0 ABI through
/// identification, both output routes and LLVM verification, and the choice
/// between the ABIs.
///
//===----------------------------------------------------------------------===//

#include "../../lib/loader/ELF/ELFIntegerProfile.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/lift/IntegerRegisters.h"
#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/MemoryBufferRef.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

using namespace neverd;
namespace {

/// A linked, stripped little-endian Xtensa executable of one PT_LOAD
/// holding \p Code at its entry, with a `.xtensa.info` section where
/// \p Info is given.
struct LinkedImage {
  static constexpr uint32_t Entry = 0x40080000;
  std::vector<uint8_t> Bytes;
  void put(size_t Offset, uint64_t V, unsigned N) {
    for (unsigned I = 0; I < N; ++I)
      Bytes[Offset + I] = static_cast<uint8_t>(V >> (8 * I));
  }
  LinkedImage(llvm::ArrayRef<uint8_t> Code,
              std::optional<std::string> Info = std::nullopt)
      : Bytes(0x100) {
    using namespace llvm::ELF;
    std::copy_n(ElfMagic, 4, Bytes.begin());
    Bytes[EI_CLASS] = ELFCLASS32;
    Bytes[EI_DATA] = ELFDATA2LSB;
    Bytes[EI_VERSION] = EV_CURRENT;
    put(16, ET_EXEC, 2);
    put(18, EM_XTENSA, 2);
    put(20, EV_CURRENT, 4);
    put(24, Entry, 4);
    put(28, 52, 4);
    put(40, 52, 2);
    put(42, 32, 2);
    put(44, 1, 2);
    put(46, 40, 2);
    put(52, PT_LOAD, 4);
    put(52 + 4, 0x100, 4);
    put(52 + 8, Entry, 4);
    put(52 + 12, Entry, 4);
    put(52 + 16, Code.size(), 4);
    put(52 + 20, Code.size(), 4);
    put(52 + 24, PF_R | PF_X, 4);
    put(52 + 28, 4, 4);
    Bytes.insert(Bytes.end(), Code.begin(), Code.end());
    if (Info)
      addInfo(*Info);
  }
  /// A section table of the string table and `.xtensa.info`.
  void addInfo(const std::string &Text) {
    std::string Names("\0.shstrtab\0.xtensa.info\0", 24);
    const size_t Strings = Bytes.size();
    Bytes.insert(Bytes.end(), Names.begin(), Names.end());
    const size_t Content = Bytes.size();
    Bytes.insert(Bytes.end(), Text.begin(), Text.end());
    const size_t Table = (Bytes.size() + 3) & ~size_t(3);
    Bytes.resize(Table + 3 * 40);
    put(32, Table, 4);
    put(48, 3, 2);
    put(50, 1, 2);
    const auto Section = [&](unsigned Index, unsigned Name, unsigned Type,
                             size_t Offset, size_t Size) {
      const size_t S = Table + 40 * Index;
      put(S, Name, 4);
      put(S + 4, Type, 4);
      put(S + 16, Offset, 4);
      put(S + 20, Size, 4);
      put(S + 32, 1, 4);
    };
    Section(1, 1, llvm::ELF::SHT_STRTAB, Strings, Names.size());
    Section(2, 11, llvm::ELF::SHT_NOTE, Content, Text.size());
  }
  llvm::MemoryBufferRef buffer() const {
    return {llvm::StringRef(reinterpret_cast<const char *>(Bytes.data()),
                            Bytes.size()),
            "xtensa.elf"};
  }
};

void checkPipeline(const LinkedImage &File, Arch Expected,
                   unsigned FirstArgument) {
  std::vector<LoadCandidate> Rows;
  ELFLoader::identify(File.buffer(), Rows);
  ASSERT_EQ(Rows.size(), 1u);
  ASSERT_TRUE(Rows[0].Loadable) << Rows[0].Reason;
  EXPECT_EQ(Rows[0].TheArch, Expected);
  auto Img = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  ASSERT_EQ(Img->Arch, Expected);
  for (bool LLVM : {false, true}) {
    PipelineOptions Options;
    Options.OnlyFunctionEntries = {Img->Entry};
    Options.LiftMode = LLVM;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Ctx;
    auto Result = Pipeline().run(*Img, Ctx, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.FunctionAudits.size(), 1u);
    EXPECT_TRUE(Result.FunctionAudits.front().UnsupportedInstructions.empty());
    EXPECT_TRUE(Result.FunctionAudits.front().TruncatedPaths.empty());
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    // The window's rotation reads every argument register, as SPARC's save
    // does, so MedIR lists them all; the C output names those the code
    // reads.
    const auto &Med = Result.MedFuncs.front();
    ASSERT_GE(Med.Params.size(), 2u);
    EXPECT_EQ(Med.Params[0].RegOff, integerreg::gpr(FirstArgument));
    EXPECT_EQ(Med.Params[1].RegOff, integerreg::gpr(FirstArgument + 1));
    if (LLVM) {
      ASSERT_NE(Result.LlvmModule, nullptr);
      EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
      EXPECT_TRUE(Result.LlvmModule->getDataLayout().isLittleEndian());
    } else {
      ASSERT_EQ(Result.HighFuncs.size(), 1u);
      CEmitterOptions Emit;
      Emit.TheArch = Expected;
      Emit.Format = BinaryFormat::ELF;
      Emit.Image = &*Img;
      std::string Text;
      llvm::raw_string_ostream Out(Text);
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, Emit));
      EXPECT_NE(Text.find("(int32_t arg0, int32_t arg1)"), std::string::npos)
          << Text;
      EXPECT_NE(Text.find("return "), std::string::npos) << Text;
      EXPECT_NE(Text.find(" + "), std::string::npos) << Text;
    }
  }
}

// entry a1, 32; add.n a2, a2, a3; retw.n: the window's rotation brings the
// arguments from the caller's a10 and a11.
TEST(XtensaTarget, WindowedFunctionToCAndVerifiedLLVM) {
  constexpr uint8_t Code[] = {0x36, 0x41, 0x00, 0x3a, 0x22, 0x1d, 0xf0};
  checkPipeline(LinkedImage(Code, "USE_ABSOLUTE_LITERALS=0\nABI=0\n"),
                Arch::XTENSA, 10);
}

// add.n a2, a2, a3; ret.n: CALL0 passes the arguments in a2 and a3.
TEST(XtensaTarget, Call0FunctionToCAndVerifiedLLVM) {
  constexpr uint8_t Code[] = {0x3a, 0x22, 0x0d, 0xf0};
  checkPipeline(LinkedImage(Code, "USE_ABSOLUTE_LITERALS=0\nABI=1\n"),
                Arch::XTENSACALL0, 2);
}

// The assembler's record names the ABI; without it the functions' first
// instructions show it, and an image with none of either is windowed.
TEST(XtensaProfile, TheRecordOrTheCodeNamesTheABI) {
  using elf_loader::xtensaABI;
  const auto ABI = [](std::optional<llvm::StringRef> Info,
                      std::vector<uint8_t> First) {
    auto Chosen = xtensaABI(Info, First);
    EXPECT_TRUE(bool(Chosen)) << llvm::toString(Chosen.takeError());
    return Chosen ? *Chosen : Arch::Unknown;
  };
  EXPECT_EQ(ABI(llvm::StringRef("ABI=0\n"), {}), Arch::XTENSA);
  EXPECT_EQ(ABI(llvm::StringRef("USE_ABSOLUTE_LITERALS=0\nABI=1\n"), {0x36}),
            Arch::XTENSACALL0);
  EXPECT_EQ(ABI(std::nullopt, {0x3a, 0x36}), Arch::XTENSA);
  EXPECT_EQ(ABI(std::nullopt, {0x3a, 0x0d}), Arch::XTENSACALL0);
  EXPECT_EQ(ABI(std::nullopt, {}), Arch::XTENSA);
  // The assembler writes the record as a note named Xtensa_Info.
  const char Note[] = "\x0c\0\0\0\x20\0\0\0\x01\0\0\0Xtensa_Info\0"
                      "USE_ABSOLUTE_LITERALS=0\nABI=1\n\0";
  EXPECT_EQ(ABI(llvm::StringRef(Note, sizeof(Note) - 1), {0x36}),
            Arch::XTENSACALL0);
  auto Unknown = xtensaABI(llvm::StringRef("ABI=2\n"), {});
  ASSERT_FALSE(bool(Unknown));
  EXPECT_NE(llvm::toString(Unknown.takeError()).find("Xtensa ABI"),
            std::string::npos);
  // Absolute literals are read through LITBASE, which nothing gives.
  auto Absolute =
      xtensaABI(llvm::StringRef("USE_ABSOLUTE_LITERALS=1\nABI=0\n"), {});
  ASSERT_FALSE(bool(Absolute));
  EXPECT_NE(llvm::toString(Absolute.takeError()).find("absolute literals"),
            std::string::npos);
}

// The processor's own registers become native operations C writes as
// inline assembly by number, S32C1I a compare-and-swap that orders memory
// both ways, and the floating registers floats:
//
//   cycles: entry a1, 32; rsr a2, ccount; retw.n
//   swap:   entry a1, 32; wsr a3, scompare1; s32c1i a4, a2, 0;
//           mov.n a2, a4; retw.n
//   fadd:   entry a1, 32; wfr f0, a2; wfr f1, a3; add.s f0, f0, f1;
//           rfr a2, f0; retw.n
TEST(XtensaTarget, RegistersAtomicsAndFloatsToC) {
  constexpr uint8_t Code[] = {
      0x36, 0x41, 0x00, 0x20, 0xea, 0x03, 0x1d, 0xf0, 0xf0, 0x20,
      0x00, 0xf0, 0x20, 0x00, 0x3d, 0xf0, 0x36, 0x41, 0x00, 0x30,
      0x0c, 0x13, 0x42, 0xe2, 0x00, 0x2d, 0x04, 0x1d, 0xf0, 0xf0,
      0x20, 0x00, 0x36, 0x41, 0x00, 0x50, 0x02, 0xfa, 0x50, 0x13,
      0xfa, 0x10, 0x00, 0x0a, 0x40, 0x20, 0xfa, 0x1d, 0xf0};
  LinkedImage File(Code, "ABI=0\n");
  auto Img = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  constexpr va_t Cycles = LinkedImage::Entry, Swap = Cycles + 0x10,
                 Add = Cycles + 0x20;
  PipelineOptions Options;
  Options.OnlyFunctionEntries = {Cycles, Swap, Add};
  Options.EmitDumpOutput = false;
  llvm::LLVMContext Ctx;
  auto Result = Pipeline().run(*Img, Ctx, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  for (const auto &Audit : Result.FunctionAudits)
    EXPECT_TRUE(Audit.UnsupportedInstructions.empty());
  CEmitterOptions Emit;
  Emit.TheArch = Arch::XTENSA;
  Emit.Format = BinaryFormat::ELF;
  Emit.Image = &*Img;
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, Emit));
  EXPECT_NE(Text.find("__asm__ volatile (\"rsr %0, 234\""), std::string::npos)
      << Text;
  EXPECT_NE(Text.find("__atomic_compare_exchange_n("), std::string::npos)
      << Text;
  EXPECT_NE(Text.find("__ATOMIC_ACQ_REL"), std::string::npos) << Text;
  EXPECT_NE(Text.find("__builtin_bit_cast(float, "), std::string::npos) << Text;
}

// A call of the other ABI is refused by name, not read as this one's.
TEST(XtensaTarget, ACallOfTheOtherABIIsRefused) {
  // entry a1, 32; call0 .+4 ; retw.n
  constexpr uint8_t Code[] = {0x36, 0x41, 0x00, 0x05, 0x00, 0x00, 0x1d, 0xf0};
  LinkedImage File(Code, "ABI=0\n");
  auto Img = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  PipelineOptions Options;
  Options.OnlyFunctionEntries = {Img->Entry};
  Options.EmitDumpOutput = false;
  llvm::LLVMContext Ctx;
  auto Result = Pipeline().run(*Img, Ctx, Options);
  ASSERT_EQ(Result.FunctionAudits.size(), 1u);
  EXPECT_FALSE(Result.FunctionAudits.front().UnsupportedInstructions.empty());
}

} // namespace

//===- ReadOnlyProtectionSourceTests.cpp - Writable image values ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Conventional constant-section names cannot freeze a writable global.
//===----------------------------------------------------------------------===//

#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/Analysis/ValueTracking.h"
#include "llvm/BinaryFormat/MachO.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <iterator>
#include <memory>
#include <string>
#include <utility>

namespace {
using namespace neverd;

BinaryImage writableImage(Arch Architecture, BinaryFormat Format,
                          const char *Name) {
  BinaryImage Image;
  Image.Arch = Architecture;
  Image.Bits = Bitness::Bits64;
  Image.Format = Format;
  Image.Base = Image.Entry = 0x1000;
  Segment Text;
  Text.VA = Image.Entry;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  if (Architecture == Arch::X64) {
    Text.Data = {0x8b, 0x05, 0xfa, 0x0f, 0, 0, 0xc3};
    Text.Data.resize(0x10, 0xcc);
    const uint8_t Source = Format == BinaryFormat::COFF ? 0x0d : 0x3d;
    Text.Data.insert(Text.Data.end(),
                     {0x89, Source, 0xea, 0x0f, 0, 0, 0x31, 0xc0, 0xc3});
  } else {
    Text.Data = {0x01, 0x00, 0x00, 0xb0,  // adrp x1,0x2000
                 0x20, 0x00, 0x40, 0xb9,  // ldr w0,[x1]
                 0xc0, 0x03, 0x5f, 0xd6}; // ret
    Text.Data.resize(0x10, 0);
    Text.Data.insert(Text.Data.end(), {0x01, 0x00, 0x00, 0xb0, // adrp x1,0x2000
                                       0x20, 0x00, 0x00, 0xb9, // str w0,[x1]
                                       0x00, 0x00, 0x80, 0x52, // mov w0,0
                                       0xc0, 0x03, 0x5f, 0xd6});
  }
  Text.Size = Text.FileSz = Text.Data.size();
  Image.Segments.push_back(Text);
  Section Code;
  Code.VA = Text.VA;
  Code.Size = Code.FileSz = Text.Size;
  Code.Flags = Text.Flags;
  Code.Type = llvm::MachO::S_ATTR_PURE_INSTRUCTIONS;
  Image.Sections.push_back(Code);

  Segment Data;
  Data.Name = Name;
  Data.VA = 0x2000;
  Data.Size = Data.FileSz = 4;
  Data.FileOff = Text.FileSz;
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Data.Data = {17, 0, 0, 0};
  Image.Segments.push_back(Data);
  Section Value;
  Value.Name = Value.SegmentName = Name;
  Value.VA = Data.VA;
  Value.Size = Value.FileSz = Data.Size;
  Value.FileOff = Data.FileOff;
  Value.Flags = Data.Flags;
  Image.Sections.push_back(Value);
  auto Reader = Symbol::makeFunc(0x1000, Architecture == Arch::X64 ? 7 : 12);
  Reader.Name = "read_value";
  Image.Symbols.push_back(Reader);
  auto Writer = Symbol::makeFunc(0x1010, Architecture == Arch::X64 ? 9 : 16);
  Writer.Name = "write_value";
  Image.Symbols.push_back(Writer);
  Symbol Global;
  Global.Name = "shared_value";
  Global.Addr = Data.VA;
  Global.Size = Data.Size;
  Image.Symbols.push_back(Global);
  return Image;
}

TEST(ReadOnlyProtectionSource, KernelFormatReadsOnlyItsTerminatedLiteral) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = Image.Entry = 0x1000;
  Segment Text;
  Text.VA = Image.Entry;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data = {
      0xfd, 0x7b, 0xbf, 0xa9, // stp x29, x30, [sp, #-16]!
      0x00, 0x02, 0x00, 0x10, // adr x0, 0x1044
      0xe1, 0x00, 0x80, 0x52, // mov w1, #7
      0x05, 0x00, 0x00, 0x94, // bl 0x1020
      0x00, 0x00, 0x80, 0x52, // mov w0, #0 (no address escapes)
      0xfd, 0x7b, 0xc1, 0xa8, // ldp x29, x30, [sp], #16
      0xc0, 0x03, 0x5f, 0xd6  // ret
  };
  Text.Data.resize(32);
  Text.Data.insert(Text.Data.end(), {0xc0, 0x03, 0x5f, 0xd6});
  Text.Data.resize(64);
  constexpr char Pool[] = "one\0ready \"%d\"\n\0next";
  Text.Data.insert(Text.Data.end(), std::begin(Pool), std::end(Pool));
  Text.Size = Text.FileSz = Text.Data.size();
  Section Code;
  Code.Name = Text.Name = ".text";
  Code.VA = Text.VA;
  Code.Size = Code.FileSz = Text.Size;
  Code.Flags = Text.Flags;
  Image.Segments.push_back(std::move(Text));
  Image.Sections.push_back(std::move(Code));
  Image.addSymbol("report", 0x1000, 28, true);
  Image.addSymbol("__warn_printk", 0x1020, 4, true);
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->RoutineABIs.emplace(0x1020, AArch64LinuxRoutineABI::WarnPrintk);
  Kernel->EmbeddedData.emplace_back(0x1040, sizeof(Pool));
  Image.AArch64LinuxKernel = Kernel;

  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.EmitDumpOutput = false;
  Options.OnlyFunctionEntries = {Image.Entry};
  auto Result = Pipeline().run(Image, Context, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  const auto Emit = [&](const auto &Functions) {
    std::string Source;
    llvm::raw_string_ostream Output(Source);
    CEmitterOptions COptions;
    COptions.TheArch = Image.Arch;
    COptions.Format = Image.Format;
    COptions.Image = &Image;
    EXPECT_TRUE(HighCEmitter().emit(Functions, Output, COptions));
    Output.flush();
    return Source;
  };
  const auto Source = Emit(Result.HighFuncs);
  EXPECT_NE(Source.find("void __warn_printk("), std::string::npos) << Source;
  EXPECT_NE(Source.find(R"("ready \"%d\"\n")"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("g_1040_bytes"), std::string::npos) << Source;
  Kernel->ReadOnlyAfterInit = {0x1044, 0x1045};
  const auto Changed = Emit(Result.HighFuncs);
  EXPECT_EQ(Changed.find(R"("ready \"%d\"\n")"), std::string::npos) << Changed;
  EXPECT_NE(Changed.find("g_1040_bytes"), std::string::npos) << Changed;

  // The format argument also points into a pool that can escape by
  // another use. Replacing the argument must not remove the pool.
  Kernel->ReadOnlyAfterInit = {};
  auto &Bytes = Image.Segments.front().Data;
  Bytes[16] = 0xa0; // adr x0, 0x1044
  Bytes[17] = 0x01;
  Bytes[18] = 0x00;
  Bytes[19] = 0x10;
  auto Escaped = Pipeline().run(Image, Context, Options);
  ASSERT_TRUE(Escaped.Success) << Escaped.Error;
  const auto Both = Emit(Escaped.HighFuncs);
  EXPECT_NE(Both.find(R"("ready \"%d\"\n")"), std::string::npos) << Both;
  EXPECT_NE(Both.find("const unsigned char g_1040_bytes[21] = "),
            std::string::npos)
      << Both;
  EXPECT_NE(Both.find("return (uintptr_t)&g_1040_bytes[4];"), std::string::npos)
      << Both;
}

TEST(ReadOnlyProtectionSource, WritableValuesSurviveBothSourceRoutes) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (const char *Name : {".data.rel.ro", "__DATA_CONST"})
        for (bool LLVM : {false, true})
          for (bool NoOpt : {false, true}) {
            SCOPED_TRACE(::testing::Message()
                         << unsigned(Architecture) << ':' << unsigned(Format)
                         << ':' << Name << ':' << LLVM << ':' << NoOpt);
            auto Image = writableImage(Architecture, Format, Name);
            llvm::LLVMContext Context;
            PipelineOptions Options;
            Options.EmitDumpOutput = false;
            Options.LiftMode = LLVM;
            Options.NoOpt = NoOpt;
            Options.OnlyFunctionEntries = {0x1000, 0x1010};
            auto Result = Pipeline().run(Image, Context, Options);
            ASSERT_TRUE(Result.Success) << Result.Error;
            std::string Source = "#include <stdint.h>\n#include <string.h>\n";
            llvm::raw_string_ostream Output(Source);
            CEmitterOptions COptions;
            COptions.EmitIncludes = false;
            COptions.TheArch = Architecture;
            COptions.Format = Format;
            COptions.Image = &Image;
            if (LLVM) {
              ASSERT_TRUE(Result.LlvmModule);
              ASSERT_FALSE(
                  llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
              auto *Reader = Result.LlvmModule->getFunction("read_value");
              ASSERT_NE(Reader, nullptr);
              bool ReadsMutableGlobal = false;
              for (const auto &Block : *Reader)
                for (const auto &Instruction : Block)
                  if (const auto *Load =
                          llvm::dyn_cast<llvm::LoadInst>(&Instruction))
                    if (const auto *Global =
                            llvm::dyn_cast<llvm::GlobalVariable>(
                                llvm::getUnderlyingObject(
                                    Load->getPointerOperand()))) {
                      EXPECT_FALSE(Global->isConstant());
                      ReadsMutableGlobal = true;
                    }
              EXPECT_TRUE(ReadsMutableGlobal);
              ASSERT_TRUE(
                  LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions));
            } else
              ASSERT_TRUE(
                  HighCEmitter().emit(Result.HighFuncs, Output, COptions));
            EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos)
                << Source;
            Source += R"c(
int main(void) {
  uint32_t values[] = {0, 17, 43, 0xffffffffu};
  for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
    write_value(values[i]);
    if ((uint32_t)read_value() != values[i]) return 1;
  }
  return 0;
}
)c";
            for (const auto *Optimization : {"-O0", "-O2"})
              source_call_execution_test::compileAndRun(
                  Source, {Optimization, "-fsanitize=undefined",
                           "-fno-sanitize-recover=all"});
          }
}
} // namespace

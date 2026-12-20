//===- NativePointerRelocationBoundaryTests.cpp --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../loader/PEHeaderFixture.h"
#include "NeverDLiftFixture.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/COFF/COFFLoader.h"
#include "neverd/loader/CodePointerSources.h"
#include "neverd/loader/PointerRelocation.h"
#include "neverd/object/ELFLayout.h"
#include "neverd/object/SectionNames.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BinaryLoading.h"
#include "neverd/types/TypeParse.h"
#include "neverd/types/TypeRender.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/BinaryFormat/MachO.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Object/ELFTypes.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace neverd;

class NativePointerRelocationBoundary : public NeverDLiftTest {
protected:
  static fs::path fixture(const char *Name) {
    return fs::path(TEST_OBJ_DIR) / Name;
  }

  // A relocated MinGW GCC can have an empty configured sysroot. Its startup
  // object still identifies the target installation used to link the PE.
  ::testing::AssertionResult
  mingwSysroot(std::string &Argument,
               const char *Compiler = "x86_64-w64-mingw32-gcc") const {
    const auto CRT = exec(Compiler, {"-print-file-name=crt2.o"});
    if (!CRT.ok())
      return ::testing::AssertionFailure() << CRT.err;
    const fs::path Object(llvm::StringRef(CRT.out).trim().str());
    if (!Object.is_absolute() || !fs::is_regular_file(Object))
      return ::testing::AssertionFailure()
             << "MinGW startup object: " << Object;
    Argument = "--sysroot=" +
               Object.lexically_normal().parent_path().parent_path().string();
    return ::testing::AssertionSuccess();
  }

  static bool hasBaseRelocation(const BinaryImage &Img, va_t Address) {
    return std::any_of(
        Img.BaseRelocations.begin(), Img.BaseRelocations.end(),
        [&](const BaseRelocation &R) { return R.Address == Address; });
  }

  static std::string_view functionBody(std::string_view IR,
                                       std::string_view Name) {
    const std::string Marker = "@" + std::string(Name) + "(";
    size_t SearchFrom = 0;
    while (true) {
      const size_t NamePos = IR.find(Marker, SearchFrom);
      if (NamePos == std::string_view::npos)
        return {};
      const size_t Start = IR.rfind("define ", NamePos);
      const size_t FirstLineEnd = Start == std::string_view::npos
                                      ? std::string_view::npos
                                      : IR.find('\n', Start);
      if (Start != std::string_view::npos && FirstLineEnd > NamePos) {
        const size_t End = IR.find("\n}", NamePos);
        if (End != std::string_view::npos)
          return IR.substr(Start, End + 2 - Start);
      }
      SearchFrom = NamePos + Marker.size();
    }
  }
};

TEST_F(NativePointerRelocationBoundary,
       MarkedCodeCoordinatesRequireSupportedPointerWidths) {
  for (const auto Bits :
       {Bitness::Bits32, Bitness::Bits64, Bitness::Bits256, Bitness::Unknown}) {
    SCOPED_TRACE(unsigned(Bits));
    BinaryImage Image;
    Image.Arch = Bits == Bitness::Bits64 ? Arch::X64 : Arch::X86;
    Image.Bits = Bits;
    Segment Table;
    Table.Name = ".code_coordinates";
    Table.VA = 0x2000;
    Table.Size = Table.FileSz = 32;
    Table.Data.resize(32);
    Table.Flags = SegmentFlags::Readable;
    const uint64_t Target = 0x1234567876543210;
    for (unsigned I = 0; I < sizeof(Target); ++I)
      Table.Data[I] = uint8_t(Target >> (I * 8));
    Image.Segments.push_back(std::move(Table));
    EXPECT_FALSE(normalizedRelocatedCodeTarget(Image, 0x2000));
    Image.CodePtrRelocSlots.insert(0x2000);
    const auto Coordinate = normalizedRelocatedCodeTarget(Image, 0x2000);
    if (Bits == Bitness::Bits32)
      EXPECT_EQ(Coordinate, uint32_t(Target));
    else if (Bits == Bitness::Bits64)
      EXPECT_EQ(Coordinate, Target);
    else
      EXPECT_FALSE(Coordinate);
    Image.Segments[0].Size = Image.Segments[0].FileSz = 3;
    Image.Segments[0].Data.resize(3);
    EXPECT_FALSE(normalizedRelocatedCodeTarget(Image, 0x2000));
  }
}

TEST_F(NativePointerRelocationBoundary,
       PEHeaderAddressesReachTheLinkerImageBase) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "header address code generation requires Clang";
  for (const auto [Is64, Machine] :
       {std::pair{false, uint16_t(llvm::COFF::IMAGE_FILE_MACHINE_I386)},
        {true, uint16_t(llvm::COFF::IMAGE_FILE_MACHINE_AMD64)},
        {false, uint16_t(llvm::COFF::IMAGE_FILE_MACHINE_ARMNT)},
        {true, uint16_t(llvm::COFF::IMAGE_FILE_MACHINE_ARM64)}}) {
    SCOPED_TRACE(Machine);
    auto Bytes = test::peHeaderImage(Is64, Machine);
    const auto PE = locatePEHeaders(reinterpret_cast<uint8_t *>(Bytes.data()),
                                    Bytes.size());
    reinterpret_cast<llvm::object::coff_section *>(PE.SectionTable)
        ->VirtualSize = 16;
    const unsigned Width = Is64 ? 8 : 4;
    const uint64_t Base = getPEImageBase(PE);
    const size_t Size = getPESizeOfHeaders(PE);
    const size_t BaseOffset =
        PE.OptionalHeader - reinterpret_cast<uint8_t *>(Bytes.data()) +
        (Is64 ? offsetof(llvm::object::pe32plus_header, ImageBase)
              : offsetof(llvm::object::pe32_header, ImageBase));
    auto Loaded = COFFLoader().loadBuffer(
        llvm::MemoryBufferRef(Bytes, "header-image-base.exe"));
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    // The headers are mapped and their ImageBase field stays a relocated
    // slot, which no module mirrors.
    ASSERT_NE(Loaded->readVA(Base, 2), nullptr);
    ASSERT_TRUE(Loaded->DataPtrRelocSlots.count(Base + BaseOffset));
    std::vector<MedFunc> Functions;
    for (bool LoadBase : {false, true}) {
      MedFunc F;
      F.Entry = Base + 0x1000 + 4 * LoadBase;
      F.Name = LoadBase ? "header_base" : "header_address";
      F.ReturnType = NdType::makeInt(Width);
      MedBlock B;
      B.Id = 0;
      B.StartAddr = F.Entry;
      B.EndAddr = F.Entry + 4;
      auto Value = MedVar::makeConst(Base, Width,
                                     ConstantAddressProvenance::DataAddress);
      if (LoadBase) {
        Value = {};
        Value.Size = Width;
        Value.Kind = MedVar::Temp;
        Value.TheArch = Loaded->Arch;
        Value.Id = 1;
        Value.SSAVer = 1;
        MedOp Load;
        Load.Opcode = NdOp::LOAD;
        Load.Addr = F.Entry;
        Load.Output = Value;
        Load.addInput(MedVar::makeConst(
            Base + BaseOffset, Width, ConstantAddressProvenance::DataAddress));
        B.Ops.push_back(Load);
      }
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.Addr = F.Entry;
      Return.addInput(Value);
      B.Ops.push_back(Return);
      F.Blocks.push_back(std::move(B));
      Functions.push_back(std::move(F));
    }
    llvm::LLVMContext Context;
    auto Module =
        MedLLVMEmitter().emit(Functions, Context, "pe-header-image-base",
                              Loaded->Arch, {}, &*Loaded, BinaryFormat::COFF);
    ASSERT_NE(Module, nullptr);
    ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    // Both functions reach the headers through the linker's symbol, which the
    // module declares; no global copies a header byte.
    const auto *ImageBase = Module->getNamedGlobal("__ImageBase");
    ASSERT_NE(ImageBase, nullptr);
    EXPECT_TRUE(ImageBase->isDeclaration());
    for (const auto &Global : Module->globals())
      if (Global.hasInitializer())
        if (const auto *Data = llvm::dyn_cast<llvm::ConstantDataSequential>(
                Global.getInitializer()))
          EXPECT_FALSE(Data->getRawDataValues().starts_with("MZ"))
              << Global.getName().str();
    const fs::path IR = tmpFile("pe-header-image-base.ll");
    const fs::path Object = tmpFile("pe-header-image-base.obj");
    std::error_code EC;
    llvm::raw_fd_ostream OS(IR.string(), EC);
    ASSERT_FALSE(EC);
    Module->print(OS, nullptr);
    OS.close();
    const auto Compiled =
        exec(NEVERD_TEST_CLANG, {"--target=" + Module->getTargetTriple().str(),
                                 "-c", IR.string(), "-o", Object.string()});
    ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;
#if defined(__linux__) && defined(__x86_64__)
    if (Loaded->Arch != Arch::X64)
      continue;
    // This executes authored data-access functions only. The no-argument
    // integer returns agree between the target and host ABIs. The harness
    // provides the running image's headers and, as a rebasing loader does,
    // stores their own address in the ImageBase field.
    const fs::path Harness = tmpFile("pe-header-image-base.c");
    const fs::path Program = tmpFile("pe-header-image-base");
    std::ofstream C(Harness);
    C << "extern unsigned long long header_address(void), header_base(void);\n"
         "unsigned char __ImageBase["
      << Size << "] = {";
    for (size_t I = 0; I != Size; ++I)
      C << unsigned(static_cast<uint8_t>(Bytes[I])) << ',';
    C << "};\nint main(void) {\n"
         "unsigned long long self = (unsigned long long)__ImageBase;\n"
         "__builtin_memcpy(__ImageBase + "
      << BaseOffset
      << ", &self, sizeof(self));\n"
         "if (header_address() != self) return 1;\n"
         "if (header_base() != self) return 2;\n"
         "return 0; }\n";
    C.close();
    for (const char *Optimization : {"-O0", "-O2"}) {
      const auto Linked =
          exec(NEVERD_TEST_CLANG,
               {"--target=x86_64-unknown-linux-gnu", Optimization, IR.string(),
                Harness.string(), "-o", Program.string()});
      ASSERT_EQ(Linked.exitCode, 0) << Linked.err;
      const auto Ran = exec(Program.string(), {});
      EXPECT_EQ(Ran.exitCode, 0) << Ran.err << Optimization;
    }
#endif
  }
}

TEST_F(NativePointerRelocationBoundary,
       TargetAggregateLayoutCompilesAcrossArchitecturesAndFormats) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target C layout validation requires Clang";
  for (Arch Target : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      llvm::LLVMContext Context;
      auto Module = MedLLVMEmitter().emit({}, Context, "target-layout", Target,
                                          {}, nullptr, Format);
      ASSERT_NE(Module, nullptr);
      const std::string Triple = Module->getTargetTriple().str();
      SCOPED_TRACE(Triple);
      EXPECT_EQ(Module->getDataLayout().getPointerSize(),
                Target == Arch::X86 || Target == Arch::ARM ? 4u : 8u);
      auto *Wide = llvm::Type::getInt64Ty(Context);
      auto *Byte = llvm::Type::getInt8Ty(Context);
      auto *Record = llvm::StructType::get(Context, {Wide, Byte});
      new llvm::GlobalVariable(
          *Module, Record, true, llvm::GlobalValue::ExternalLinkage,
          llvm::ConstantStruct::get(Record, {llvm::ConstantInt::get(Wide, 11),
                                             llvm::ConstantInt::get(Byte, 3)}),
          "layout_record");
      const fs::path Source = tmpFile("layout-" + Triple + ".c");
      std::error_code EC;
      llvm::raw_fd_ostream OS(Source.string(), EC);
      ASSERT_FALSE(EC);
      CEmitterOptions Options;
      Options.TheArch = Target;
      Options.Format = Format;
      ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
      OS.close();
      // Clang's independent C target layout must satisfy the size/offset
      // assertions generated from the LLVM module, without host headers.
      auto Compiled =
          exec(NEVERD_TEST_CLANG, {"--target=" + Triple, "-ffreestanding",
                                   "-fsyntax-only", Source.string()});
      EXPECT_EQ(Compiled.exitCode, 0) << Compiled.err;
    }
}

TEST_F(NativePointerRelocationBoundary,
       OptimizedSwitchTablesPreservePhysicalAndTwoLevelSelectors) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "native selector execution requires Linux x86-64";
#else
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "native selector execution requires Clang";
  for (bool TwoLevel : {false, true}) {
    SCOPED_TRACE(TwoLevel);
    const fs::path Object =
        fixture(TwoLevel ? "test_twolevel_switch.o"
                         : "test_jumptable_mask_equal_bound.o");
    ASSERT_TRUE(fs::exists(Object));
    const fs::path Harness = tmpFile("selector.c");
    {
      std::ofstream C(Harness);
      C << "__asm__(\".text\\n.globl neverd_test_start\\n"
           "neverd_test_start:\\ncall selector_test\\nmov %eax,%edi\\n"
           "mov $60,%eax\\nsyscall\\n\");\n";
      if (TwoLevel)
        C << "extern int twolevel_abs(unsigned);\n"
             "int selector_test(void) {\n"
             "static const unsigned char m[21] = "
             "{0,1,2,0,1,3,2,0,1,4,0,1,2,3,4,0,1,2,3,4,0};\n"
             "for (unsigned i=0; i<1024; ++i)\n"
             "if (twolevel_abs(i) != (i<21 ? 100*(1+m[i]) : -1)) return 1;\n"
             "return twolevel_abs(~0u) != -1; }\n";
      else
        C << "extern int jt_identity_mask_equal_bound_coordinate(unsigned);\n"
             "int selector_test(void) {\n"
             "for (unsigned i=0; i<1024; ++i)\n"
             "if (jt_identity_mask_equal_bound_coordinate(i) != "
             "3300+(i&30)) return 1; return 0; }\n";
    }
    auto Check = [&](const fs::path &Input) {
      for (const char *Optimization : {"-O0", "-O2"}) {
        SCOPED_TRACE(Optimization);
        const fs::path Program = tmpFile("selector-test");
        const auto Compiled =
            exec(NEVERD_TEST_CLANG,
                 {Optimization, "-fno-stack-protector", "-no-pie", "-nostdlib",
                  "-Wl,-e,neverd_test_start", Input.string(), Harness.string(),
                  "-o", Program.string()});
        ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;
        const auto Executed = exec(Program.string(), {});
        EXPECT_EQ(Executed.exitCode, 0) << Executed.err;
      }
    };
    Check(Object);
    for (bool NoOpt : {true, false}) {
      SCOPED_TRACE(NoOpt);
      const auto Lifted = liftToLLVMIR(Object, "", NoOpt);
      ASSERT_EQ(Lifted.exitCode, 0) << Lifted.err;
      const size_t Begin = Lifted.out.find("; ModuleID");
      ASSERT_NE(Begin, std::string::npos);
      const fs::path LLVM = tmpFile("selector.ll");
      {
        std::ofstream OS(LLVM);
        OS << std::string_view(Lifted.out).substr(Begin);
      }
      Check(LLVM);
    }
  }
#endif
}

TEST_F(NativePointerRelocationBoundary,
       NonlocalImportCallsPreserveLiveValuesAcrossBothReturns) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "native nonlocal-jump execution requires Linux x86-64";
#else
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "native LLVM execution requires Clang";
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Segment IAT;
  IAT.Name = ".got";
  IAT.VA = 0x4000;
  IAT.Size = IAT.FileSz = 16;
  IAT.Data.resize(16);
  IAT.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  IAT.ReadOnlyAfterRelocations = true;
  Image.Segments.push_back(IAT);
  ASSERT_TRUE(Image.recordImportStorageSlot(0x4000, "_setjmp3", 0,
                                            ImportStorageEvidence::LoaderBind));
  ASSERT_TRUE(Image.recordImportStorageSlot(0x4008, "_longjmpex", 0,
                                            ImportStorageEvidence::LoaderBind));
  auto value = [](int Id, unsigned Size = 8) {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.TheArch = Arch::X64;
    V.Id = Id;
    V.SSAVer = 1;
    V.Size = Size;
    return V;
  };
  auto number = [](uint64_t N) {
    return MedVar::makeConst(N, 8, ConstantAddressProvenance::Scalar);
  };
  std::vector<MedFunc> Functions;
  for (bool RegisterCall : {false, true}) {
    MedFunc F;
    F.Name = RegisterCall ? "jump_via_register" : "jump_via_slot";
    F.Entry = RegisterCall ? 0x2000 : 0x1000;
    F.ReturnType = NdType::makeInt(8, false);
    for (unsigned I = 0; I != 2; ++I) {
      auto P = value(I);
      P.Kind = MedVar::Param;
      P.RegOff = kNoParamReg;
      F.Params.push_back(P);
    }
    F.Blocks.resize(3);
    for (unsigned I = 0; I != 3; ++I) {
      auto &B = F.Blocks[I];
      B.Id = I;
      B.StartAddr = F.Entry + I * 0x40;
      B.EndAddr = B.StartAddr + 0x40;
      if (I)
        B.Preds = {0};
    }
    F.Blocks[0].Succs = {1, 2};
    auto append = [&](unsigned B, NdOp Opcode, MedVar Output,
                      std::initializer_list<MedVar> Inputs) {
      MedOp Op;
      Op.Opcode = Opcode;
      Op.Output = Output;
      Op.Addr = F.Blocks[B].StartAddr + F.Blocks[B].Ops.size();
      for (auto Input : Inputs)
        Op.addInput(Input);
      F.Blocks[B].Ops.push_back(Op);
    };
    const auto Slot = MedVar::makeConst(0x4000, 8);
    if (RegisterCall)
      append(0, NdOp::LOAD, value(4), {Slot});
    MedCallInfo Save;
    Save.BlockId = 0;
    Save.OpIdx = F.Blocks[0].Ops.size();
    Save.IsIndirect = true;
    Save.Args = {F.Params[0], number(0)};
    F.CallInfos.push_back(Save);
    append(0, NdOp::INDIR_CALL, value(2), {RegisterCall ? value(4) : Slot});
    append(0, NdOp::INT_NOTEQUAL, value(3, 1), {value(2), number(0)});
    append(0, NdOp::COND_BR, {},
           {MedVar::makeConst(F.Blocks[2].StartAddr, 8), value(3, 1)});
    MedCallInfo Jump;
    Jump.BlockId = 1;
    Jump.OpIdx = 0;
    Jump.IsIndirect = true;
    Jump.Args = {F.Params[0], number(7)};
    F.CallInfos.push_back(Jump);
    append(1, NdOp::INDIR_CALL, {}, {MedVar::makeConst(0x4008, 8)});
    F.Blocks[1].Ops.back().DoesNotReturn = true;
    append(2, NdOp::INT_MULT, value(5), {F.Params[1], number(13)});
    append(2, NdOp::INT_ADD, value(6), {value(5), value(2)});
    append(2, NdOp::RETURN, {}, {value(6)});
    Functions.push_back(std::move(F));
  }
  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit(Functions, Context, "nonlocal-imports",
                                      Arch::X64, {}, &Image, BinaryFormat::ELF);
  ASSERT_NE(Module, nullptr);
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  unsigned ReturnsTwice = 0;
  for (const auto &F : *Module)
    for (const auto &B : F)
      for (const auto &I : B)
        if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&I))
          ReturnsTwice += Call->hasFnAttr(llvm::Attribute::ReturnsTwice);
  if (ReturnsTwice != 2)
    Module->print(llvm::errs(), nullptr);
  ASSERT_EQ(ReturnsTwice, 2u);
  const auto IR = tmpFile("nonlocal-imports.ll");
  const auto Harness = tmpFile("nonlocal-imports.c");
  const auto Binary = tmpFile("nonlocal-imports");
  std::error_code Error;
  llvm::raw_fd_ostream IRStream(IR.string(), Error);
  ASSERT_FALSE(Error);
  Module->print(IRStream, nullptr);
  IRStream.close();
  std::ofstream C(Harness);
  // Tail veneers preserve the lifted caller's actual return address and stack
  // when adapting these CRT spellings to the host's independent jump runtime.
  C << R"(
#include <stdint.h>
#include <setjmp.h>
__asm__(".text\n.globl _setjmp3\n_setjmp3:\njmp _setjmp@PLT\n"
        ".globl _longjmpex\n_longjmpex:\njmp longjmp@PLT\n");
extern uint64_t jump_via_slot(void *, uint64_t);
extern uint64_t jump_via_register(void *, uint64_t);
int main(void) {
  jmp_buf env;
  for (uint64_t i = 0; i != 512; ++i) {
    uint64_t x = (i * UINT64_C(0x9e3779b97f4a7c15)) ^ UINT64_C(0xcafef00d);
    if (jump_via_slot(env, x) != x * 13 + 7) return 1;
    if (jump_via_register(env, x) != x * 13 + 7) return 2;
  }
  return 0;
}
)";
  C.close();
  for (const char *Optimization : {"-O0", "-O2"}) {
    auto Compiled =
        exec(NEVERD_TEST_CLANG, {Optimization, IR.string(), Harness.string(),
                                 "-o", Binary.string()});
    ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;
    const auto Ran = exec(Binary.string(), {});
    EXPECT_EQ(Ran.exitCode, 0) << Ran.err << Optimization;
  }
#endif
}

namespace runtime_pointer {
MedVar var(int Id, uint16_t Size = 8) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.TheArch = Arch::X64;
  V.Id = Id;
  V.SSAVer = 1;
  V.Size = Size;
  return V;
}

MedVar num(uint64_t N, uint16_t Size = 8) {
  return MedVar::makeConst(N, Size, ConstantAddressProvenance::Scalar);
}

MedFunc make(const char *Name, va_t Entry, unsigned Params, unsigned Blocks) {
  MedFunc F;
  F.Name = Name;
  F.Entry = Entry;
  F.ReturnType = NdType::makeInt(8);
  for (unsigned I = 0; I != Params; ++I) {
    MedVar P = var(I);
    P.Kind = MedVar::Param;
    P.RegOff = kNoParamReg;
    F.Params.push_back(P);
  }
  F.Blocks.resize(Blocks);
  for (unsigned I = 0; I != Blocks; ++I) {
    F.Blocks[I].Id = I;
    F.Blocks[I].StartAddr = Entry + I * 0x40;
    F.Blocks[I].EndAddr = Entry + (I + 1) * 0x40;
  }
  return F;
}

void append(MedFunc &F, unsigned B, NdOp Code, MedVar Out,
            std::initializer_list<MedVar> Inputs) {
  MedOp Op;
  Op.Opcode = Code;
  Op.Output = Out;
  Op.Addr = F.Blocks[B].StartAddr + F.Blocks[B].Ops.size();
  for (const MedVar &V : Inputs)
    Op.addInput(V);
  F.Blocks[B].Ops.push_back(Op);
}

MedVar stackPointer() {
  MedVar SP = var(20);
  SP.Kind = MedVar::Reg;
  SP.RegOff = getTargetRegInfo(Arch::X64).StackPointer;
  SP.SSAVer = 0;
  return SP;
}

// Some branches carry a callback and its zero flag through separate
// PHIs. The flag and target agree by predecessor, even when the inputs
// are recorded in a different order. The other path skips the load.
MedFunc nullableSlot(bool Spill) {
  MedFunc SlotCall = make(Spill ? "spilled_slot" : "nullable_slot",
                          Spill ? 0x1000 : 0xe80, 1, 6);
  auto &Blocks = SlotCall.Blocks;
  append(SlotCall, 0, NdOp::INT_EQUAL, var(10, 1),
         {SlotCall.Params[0], num(0)});
  append(SlotCall, 0, NdOp::COND_BR, {},
         {num(Blocks[2].StartAddr), var(10, 1)});
  Blocks[0].Succs = {1, 2};
  append(SlotCall, 1, NdOp::CALL, var(11), {num(0x880)});
  MedCallInfo GetSlot;
  GetSlot.BlockId = 1;
  GetSlot.OpIdx = 0;
  GetSlot.TargetAddr = 0x880;
  GetSlot.TargetName = "get_runtime_slot";
  SlotCall.CallInfos.push_back(GetSlot);
  append(SlotCall, 1, NdOp::LOAD, var(12), {var(11)});
  append(SlotCall, 1, NdOp::COPY, var(13), {var(12)});
  append(SlotCall, 1, NdOp::INT_AND, var(14), {var(12), var(12)});
  append(SlotCall, 1, NdOp::INT_EQUAL, var(15, 1), {var(14), num(0)});
  for (int B : {1, 2}) {
    Blocks[B].Preds = {0};
    Blocks[B].Succs = {3};
    append(SlotCall, B, NdOp::BRANCH, {}, {num(Blocks[3].StartAddr)});
  }
  Blocks[3].Preds = {1, 2};
  Blocks[3].Phis = {
      {var(16), {{1, var(13)}, {2, num(0)}}, std::nullopt},
      {var(17, 1), {{2, num(1, 1)}, {1, var(15, 1)}}, std::nullopt}};
  Blocks[3].Succs = {4, 5};
  MedVar Called = var(16);
  if (Spill) {
    SlotCall.FrameSize = 32;
    append(SlotCall, 3, NdOp::INT_ADD, var(21),
           {stackPointer(), num(uint64_t(-16))});
    append(SlotCall, 3, NdOp::STORE, {}, {var(21), Called});
    append(SlotCall, 4, NdOp::INT_ADD, var(22),
           {stackPointer(), num(uint64_t(-16))});
    Called = var(23);
    append(SlotCall, 4, NdOp::LOAD, Called, {var(22)});
  }
  append(SlotCall, 3, NdOp::COND_BR, {},
         {num(Blocks[5].StartAddr), var(17, 1)});
  Blocks[4].Preds = Blocks[5].Preds = {3};
  MedCallInfo Invalidate;
  Invalidate.TargetAddr = 0x850;
  Invalidate.TargetName = "invalidate_runtime_callback";
  Invalidate.BlockId = 4;
  Invalidate.OpIdx = Blocks[4].Ops.size();
  SlotCall.CallInfos.push_back(Invalidate);
  append(SlotCall, 4, NdOp::CALL, var(18), {num(0x850)});
  append(SlotCall, 4, NdOp::INDIR_CALL, var(19), {Called});
  append(SlotCall, 4, NdOp::RETURN, {}, {var(19)});
  append(SlotCall, 5, NdOp::RETURN, {}, {num(0)});
  return SlotCall;
}

// An ordinary return can expose either an incoming word or a rebuilt
// function address. Spilling the selected word must preserve that choice.
MedFunc storedFallback() {
  MedFunc Saved = make("stored_fallback", 0x1200, 1, 1);
  Saved.FrameSize = 32;
  append(Saved, 0, NdOp::INT_NOTEQUAL, var(10, 1), {Saved.Params[0], num(0)});
  append(Saved, 0, NdOp::SELECT, var(11),
         {var(10, 1), Saved.Params[0],
          MedVar::makeConst(0xa40, 8, ConstantAddressProvenance::CodeAddress)});
  append(Saved, 0, NdOp::INT_ADD, var(12),
         {stackPointer(), num(uint64_t(-16))});
  append(Saved, 0, NdOp::STORE, {}, {var(12), var(11)});
  append(Saved, 0, NdOp::LOAD, var(13), {var(12)});
  append(Saved, 0, NdOp::RETURN, {}, {var(13)});
  return Saved;
}

} // namespace runtime_pointer

TEST_F(NativePointerRelocationBoundary, ASpilledReturnChoiceIsNotACallTarget) {
  using namespace runtime_pointer;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  Image.CodeRefTargets.insert(0xa40);
  MedFunc Target = make("fallback", 0xa40, 0, 1);
  append(Target, 0, NdOp::RETURN, {}, {num(1)});
  for (bool Call : {false, true}) {
    SCOPED_TRACE(Call);
    MedFunc F = storedFallback();
    if (Call) {
      F.Blocks[0].Ops.pop_back();
      append(F, 0, NdOp::INDIR_CALL, var(14), {var(13)});
      append(F, 0, NdOp::RETURN, {}, {var(14)});
    }
    llvm::LLVMContext Context;
    testing::internal::CaptureStderr();
    auto Module =
        MedLLVMEmitter().emit({F, Target}, Context, "stored-choice", Arch::X64,
                              {}, &Image, BinaryFormat::ELF);
    const auto Diagnostic = testing::internal::GetCapturedStderr();
    if (Call) {
      EXPECT_EQ(Module, nullptr);
      EXPECT_NE(Diagnostic.find("no unique lifted function entry"),
                std::string::npos)
          << Diagnostic;
    } else {
      ASSERT_NE(Module, nullptr) << Diagnostic;
      EXPECT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    }
  }
}

TEST_F(NativePointerRelocationBoundary, GuardsMustDescribeEachCallbackArm) {
  using namespace runtime_pointer;
  enum class Change {
    None,
    AdmitNull,
    WrongOperand,
    MaskPart,
    Reversed,
    DifferentRead,
    OtherEntry,
    ExceptionalEntry,
    OffsetSlot,
    NonzeroFallback,
  };
  for (bool Spill : {false, true}) {
    SCOPED_TRACE(Spill);
    for (auto C : {Change::None, Change::AdmitNull, Change::WrongOperand,
                   Change::MaskPart, Change::Reversed, Change::DifferentRead,
                   Change::OtherEntry, Change::ExceptionalEntry,
                   Change::OffsetSlot, Change::NonzeroFallback}) {
      SCOPED_TRACE(static_cast<int>(C));
      BinaryImage Image;
      Image.Arch = Arch::X64;
      Image.Format = BinaryFormat::ELF;
      Image.Bits = Bitness::Bits64;
      MedFunc F = nullableSlot(Spill);
      auto &Read = F.Blocks[1].Ops;
      auto &Join = F.Blocks[3];
      switch (C) {
      case Change::None:
        break;
      case Change::AdmitNull:
        Join.Phis[1].Args[0].second = num(0, 1);
        break;
      case Change::WrongOperand:
        Read[3].Inputs[0] = Read[3].Inputs[1] = var(11);
        break;
      case Change::MaskPart:
        Read[3].Inputs[1] = num(0xff);
        break;
      case Change::Reversed:
        Join.Ops.back().Inputs[0] = num(F.Blocks[4].StartAddr);
        break;
      case Change::DifferentRead:
        Read[2].Opcode = NdOp::LOAD;
        Read[2].Inputs[0] = var(11);
        break;
      case Change::OtherEntry:
        F.ModuleAnalysisRoots.insert(F.Blocks[4].StartAddr);
        break;
      case Change::ExceptionalEntry:
        Join.Phis[1].ExceptionalEntry = num(0, 1);
        break;
      case Change::OffsetSlot: {
        MedOp Adjust;
        Adjust.Opcode = NdOp::INT_ADD;
        Adjust.Addr = Read[1].Addr;
        Adjust.Output = var(24);
        Adjust.addInput(var(11));
        Adjust.addInput(num(8));
        Read[1].Inputs[0] = Adjust.Output;
        Read.insert(Read.begin() + 1, Adjust);
        break;
      }
      case Change::NonzeroFallback:
        Join.Phis[0].Args[1].second = num(1);
        break;
      }
      llvm::LLVMContext Context;
      testing::internal::CaptureStderr();
      auto Module =
          MedLLVMEmitter().emit({F}, Context, "nullable-slot", Arch::X64, {},
                                &Image, BinaryFormat::ELF);
      const auto Diagnostic = testing::internal::GetCapturedStderr();
      if (C == Change::None) {
        ASSERT_NE(Module, nullptr) << Diagnostic;
        EXPECT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
      } else {
        EXPECT_EQ(Module, nullptr);
        EXPECT_NE(Diagnostic.find("no unique lifted function entry"),
                  std::string::npos)
            << Diagnostic;
      }
    }
  }
}

TEST_F(NativePointerRelocationBoundary,
       BoundedRuntimeOffsetsAndNullableCallbacksExecute) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "native execution requires Linux x86-64";
#else
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "native LLVM execution requires Clang";
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  Segment Data;
  Data.Name = ".rodata";
  Data.VA = 0x4000;
  Data.Flags = SegmentFlags::Readable;
  Data.Data.resize(64);
  Data.Size = Data.FileSz = Data.Data.size();
  const uint64_t Target = 0x4020;
  std::memcpy(Data.Data.data(), &Target, sizeof(Target));
  for (unsigned I = 0; I != 32; ++I)
    Data.Data[32 + I] = static_cast<uint8_t>(0x40 + I);
  Image.Segments.push_back(Data);
  Image.DataPtrRelocSlots.insert(0x4000);
  Image.DataPtrRelocTargetOwners[0x4000] = 0x4000;
  Image.RelocDataAddrs = {0x4000, 0x4020};
  using namespace runtime_pointer;
  auto branch = [&](MedFunc &F, MedVar Cond) {
    F.Blocks[0].Succs = {1, 2};
    F.Blocks[1].Preds = F.Blocks[2].Preds = {0};
    append(F, 0, NdOp::COND_BR, {}, {num(F.Blocks[2].StartAddr), Cond});
    append(F, 2, NdOp::RETURN, {}, {num(0)});
  };
  const MedVar Base =
      MedVar::makeConst(0x4020, 8, ConstantAddressProvenance::DataAddress);
  MedFunc Mask = make("masked_word", 0x100, 1, 1);
  append(Mask, 0, NdOp::LOAD, var(10), {Mask.Params[0]});
  append(Mask, 0, NdOp::INT_AND, var(11), {var(10), num(15)});
  append(Mask, 0, NdOp::INT_ADD, var(12), {Base, var(11)});
  append(Mask, 0, NdOp::LOAD, var(13, 1), {var(12)});
  append(Mask, 0, NdOp::RETURN, {}, {var(13, 1)});

  MedFunc Guard = make("guarded_word", 0x200, 1, 3);
  append(Guard, 0, NdOp::LOAD, var(10), {Guard.Params[0]});
  append(Guard, 0, NdOp::INT_SUB, var(11), {var(10), num(1)});
  append(Guard, 0, NdOp::INT_LESS, var(12, 1), {num(5), var(11)});
  branch(Guard, var(12, 1));
  append(Guard, 1, NdOp::INT_MULT, var(13), {var(11), num(4)});
  append(Guard, 1, NdOp::INT_ADD, var(14), {Base, var(13)});
  append(Guard, 1, NdOp::LOAD, var(15, 1), {var(14)});
  append(Guard, 1, NdOp::RETURN, {}, {var(15, 1)});

  MedFunc Select = make("selected_pointer", 0x300, 2, 1);
  append(Select, 0, NdOp::SELECT, var(10),
         {Select.Params[1], Select.Params[0],
          MedVar::makeConst(0x4020, 8, ConstantAddressProvenance::Address)});
  append(Select, 0, NdOp::LOAD, var(11, 1), {var(10)});
  append(Select, 0, NdOp::RETURN, {}, {var(11, 1)});

  MedFunc Callback = make("nullable_callback", 0x500, 1, 6);
  append(Callback, 0, NdOp::CALL, var(10), {num(0x800)});
  MedCallInfo Factory;
  Factory.BlockId = Factory.OpIdx = 0;
  Factory.TargetAddr = 0x800;
  Factory.TargetName = "get_runtime_callback";
  Callback.CallInfos.push_back(Factory);
  append(Callback, 0, NdOp::SELECT, var(11),
         {Callback.Params[0], var(10), num(0)});
  append(Callback, 0, NdOp::INT_EQUAL, var(12, 1), {var(11), num(0)});
  branch(Callback, var(12, 1));
  // The factory's original returned value survives another call that changes
  // its backing storage, and both sides of a further condition. Calling a
  // freshly loaded replacement would change the behavior of this fixture.
  append(Callback, 1, NdOp::CALL, var(14), {num(0x850)});
  MedCallInfo Invalidate;
  Invalidate.BlockId = 1;
  Invalidate.OpIdx = 0;
  Invalidate.TargetAddr = 0x850;
  Invalidate.TargetName = "invalidate_runtime_callback";
  Callback.CallInfos.push_back(Invalidate);
  append(Callback, 1, NdOp::INT_AND, var(15), {Callback.Params[0], num(2)});
  append(Callback, 1, NdOp::COND_BR, {},
         {num(Callback.Blocks[4].StartAddr), var(15)});
  Callback.Blocks[1].Succs = {3, 4};
  for (int B : {3, 4}) {
    Callback.Blocks[B].Preds = {1};
    Callback.Blocks[B].Succs = {5};
    append(Callback, B, NdOp::BRANCH, {}, {num(Callback.Blocks[5].StartAddr)});
  }
  Callback.Blocks[5].Preds = {3, 4};
  append(Callback, 5, NdOp::INDIR_CALL, var(13), {var(11)});
  append(Callback, 5, NdOp::RETURN, {}, {var(13)});
  // Execute a descending callable table with non-code sentinels on both
  // sides. The accumulated digits distinguish order as well as call count.
  Segment Code;
  Code.Name = ".text";
  Code.VA = 0x100;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Data.resize(0x1300);
  Code.Size = Code.FileSz = Code.Data.size();
  Image.Segments.push_back(Code);
  Segment Table;
  Table.Name = ".ctors";
  Table.VA = 0x5000;
  Table.Flags = SegmentFlags::Readable;
  Table.Data.resize(5 * 8, 0xff);
  Table.Size = Table.FileSz = Table.Data.size();
  std::vector<MedFunc> Functions{Mask, Guard, Select, Callback};
  Functions.push_back(nullableSlot(false));
  Functions.push_back(nullableSlot(true));
  Functions.push_back(storedFallback());
  for (unsigned I = 1; I <= 3; ++I) {
    const uint64_t VA = 0xa00 + I * 0x40;
    std::memcpy(Table.Data.data() + I * 8, &VA, sizeof(VA));
    Image.CodePtrRelocSlots.insert(Table.VA + I * 8);
    Image.CodeRefTargets.insert(VA);
    MedFunc F = make(("digit_" + std::to_string(I)).c_str(), VA, 0, 1);
    append(F, 0, NdOp::RETURN, {}, {num(I)});
    Functions.push_back(std::move(F));
  }
  Image.Segments.push_back(Table);
  Image.RelocDataAddrs.insert(Table.VA);
  Section TableSection;
  TableSection.Name = Table.Name;
  TableSection.VA = Table.VA;
  TableSection.Size = TableSection.FileSz = Table.Size;
  TableSection.Flags = Table.Flags;
  Image.Sections.push_back(TableSection);
  MedFunc Countdown = make("countdown_callbacks", 0x900, 0, 3);
  Countdown.Blocks[0].Succs = {1};
  Countdown.Blocks[1].Preds = {0, 1};
  Countdown.Blocks[1].Succs = {2, 1};
  Countdown.Blocks[2].Preds = {1};
  Countdown.Blocks[1].Phis.push_back({var(0), {{0, num(3)}, {1, var(1)}}});
  Countdown.Blocks[1].Phis.push_back({var(2), {{0, num(0)}, {1, var(3)}}});
  append(Countdown, 0, NdOp::BRANCH, {}, {num(0x940)});
  append(Countdown, 1, NdOp::INT_MULT, var(4), {var(0), num(8)});
  append(
      Countdown, 1, NdOp::INT_ADD, var(5),
      {MedVar::makeConst(Table.VA, 8, ConstantAddressProvenance::DataAddress),
       var(4)});
  append(Countdown, 1, NdOp::LOAD, var(6), {var(5)});
  append(Countdown, 1, NdOp::INDIR_CALL, var(7), {var(6)});
  append(Countdown, 1, NdOp::INT_MULT, var(8), {var(2), num(10)});
  append(Countdown, 1, NdOp::INT_ADD, var(3), {var(8), var(7)});
  append(Countdown, 1, NdOp::INT_SUB, var(1), {var(0), num(1)});
  append(Countdown, 1, NdOp::INT_NOTEQUAL, var(9, 1), {var(0), num(1)});
  append(Countdown, 1, NdOp::COND_BR, {}, {num(0x940), var(9, 1)});
  append(Countdown, 2, NdOp::RETURN, {}, {var(3)});
  Functions.push_back(std::move(Countdown));

  MedFunc Fallback = make("runtime_or_lifted_callback", 0xc00, 1, 1);
  append(Fallback, 0, NdOp::CALL, var(10), {num(0x800)});
  Fallback.CallInfos.push_back(Factory);
  append(Fallback, 0, NdOp::SELECT, var(11),
         {Fallback.Params[0], var(10),
          MedVar::makeConst(0xa40, 8, ConstantAddressProvenance::CodeAddress)});
  append(Fallback, 0, NdOp::INDIR_CALL, var(12), {var(11)});
  append(Fallback, 0, NdOp::RETURN, {}, {var(12)});
  Functions.push_back(std::move(Fallback));
  MedFunc Sum = make("exact_signature_sum", 0xd00, 2, 1);
  Sum.Params[1].Size = 4;
  append(Sum, 0, NdOp::INT_ZEXT, var(10), {Sum.Params[1]});
  append(Sum, 0, NdOp::INT_ADD, var(11), {Sum.Params[0], var(10)});
  append(Sum, 0, NdOp::RETURN, {}, {var(11)});
  Functions.push_back(std::move(Sum));
  Segment ExactTable;
  ExactTable.Name = ".rodata";
  ExactTable.VA = 0x6000;
  ExactTable.Flags = SegmentFlags::Readable;
  ExactTable.Size = ExactTable.FileSz = 8;
  ExactTable.Data.resize(8);
  const uint64_t SumVA = 0xd00;
  std::memcpy(ExactTable.Data.data(), &SumVA, 8);
  Image.Segments.push_back(ExactTable);
  Image.CodePtrRelocSlots.insert(ExactTable.VA);
  Image.CodeRefTargets.insert(SumVA);
  MedFunc Exact = make("exact_signature_callback", 0xd40, 1, 1);
  append(Exact, 0, NdOp::LOAD, var(10),
         {MedVar::makeConst(ExactTable.VA, 8,
                            ConstantAddressProvenance::DataAddress)});
  append(Exact, 0, NdOp::INDIR_CALL, var(11), {var(10)});
  append(Exact, 0, NdOp::RETURN, {}, {var(11)});
  MedCallInfo ExactCall;
  ExactCall.BlockId = 0;
  ExactCall.OpIdx = 1;
  ExactCall.IsIndirect = true;
  // The original caller prepares surplus registers and the full register
  // containing a narrow parameter. The recovered callee owns their meaning.
  ExactCall.Args = {Exact.Params[0], num(0x123400000017ULL), num(99), num(100)};
  Exact.CallInfos.push_back(ExactCall);
  Functions.push_back(std::move(Exact));
  Segment Imports;
  Imports.Name = ".got";
  Imports.VA = 0x7000;
  Imports.Flags = SegmentFlags::Readable;
  Imports.Size = Imports.FileSz = 16;
  Imports.Data.resize(Imports.Size);
  Image.Segments.push_back(Imports);
  for (unsigned I = 0; I != 2; ++I) {
    const va_t Slot = Imports.VA + I * 8;
    ASSERT_TRUE(Image.recordImportStorageSlot(
        Slot, I ? "labs" : "getpid", 0, ImportStorageEvidence::LoaderBind));
    MedFunc F = make(I ? "import_argument" : "import_zero_args",
                     0xe00 + I * 0x40, 1, 1);
    append(F, 0, NdOp::INDIR_CALL, var(10),
           {MedVar::makeConst(Slot, 8, ConstantAddressProvenance::Address)});
    append(F, 0, NdOp::RETURN, {}, {var(10)});
    MedCallInfo Call;
    Call.BlockId = Call.OpIdx = 0;
    Call.IsIndirect = true;
    Call.Args = {F.Params[0], num(99)};
    F.CallInfos.push_back(Call);
    Functions.push_back(std::move(F));
  }
  llvm::LLVMContext Context;
  auto Module =
      MedLLVMEmitter().emit(Functions, Context, "runtime-pointer-values",
                            Arch::X64, {}, &Image, BinaryFormat::ELF);
  ASSERT_NE(Module, nullptr);
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  const fs::path IR = tmpFile("runtime-pointers.ll");
  const fs::path Harness = tmpFile("runtime-pointers.c");
  const fs::path Binary = tmpFile("runtime-pointers");
  std::error_code EC;
  llvm::raw_fd_ostream OS(IR.string(), EC);
  ASSERT_FALSE(EC);
  Module->print(OS, nullptr);
  OS.close();
  std::ofstream C(Harness);
  C << R"(
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>
extern uint64_t masked_word(const uint64_t *);
extern uint64_t guarded_word(const uint64_t *);
extern uint64_t selected_pointer(const unsigned char *, uint64_t);
extern uint64_t nullable_callback(uint64_t);
extern uint64_t nullable_slot(uint64_t);
extern uint64_t spilled_slot(uint64_t);
extern uintptr_t stored_fallback(uint64_t);
extern uint64_t countdown_callbacks(void);
extern uint64_t runtime_or_lifted_callback(uint64_t);
extern uint64_t exact_signature_callback(uint64_t);
extern uint64_t import_argument(uint64_t);
extern uint64_t import_zero_args(uint64_t);
static unsigned calls, checks;
static uintptr_t current_callback;
static uint64_t callback(void) { ++calls; return 73; }
static unsigned slot_reads;
uint64_t get_runtime_slot(void) {
  current_callback = (++slot_reads & 1) ? (uintptr_t)&callback : 0;
  return (uintptr_t)&current_callback;
}
uint64_t get_runtime_callback(void) {
  current_callback = (uintptr_t)&callback;
  return current_callback;
}
uint64_t invalidate_runtime_callback(void) {
  ++checks;
  current_callback = 0;
  return 0;
}
int main(void) {
  unsigned char byte = 0xe7;
  unsigned expected_calls = 0;
  for (uint64_t i = 0; i != 1024; ++i) {
    const uint64_t word = i < 16 ? i : UINT64_MAX - i;
    if (masked_word(&word) != 0x40 + (word & 15)) return 1;
    const uint64_t expected = word >= 1 && word <= 6 ? 0x40 + 4 * (word - 1) : 0;
    if (guarded_word(&word) != expected) return 2;
    if (selected_pointer(&byte, i & 1) != ((i & 1) ? byte : 0x40)) return 3;
    if (nullable_callback(i % 4) != ((i % 4) ? 73 : 0)) return 4;
    expected_calls += (i % 4) != 0;
    if (calls != expected_calls || checks != expected_calls) return 5;
    if ((i % 4) && current_callback != 0) return 12;
    if (exact_signature_callback(i) != i + 23) return 9;
    const long signed_value = (i & 1) ? -(long)(i << 33) : (long)(i << 33);
    if (import_argument((uint64_t)signed_value) != (uint64_t)labs(signed_value)) return 10;
    if (import_zero_args(i) != (uint64_t)getpid()) return 11;
  }
  if (countdown_callbacks() != 321) return 6;
  if (runtime_or_lifted_callback(0) != 1 || calls != 768) return 7;
  if (runtime_or_lifted_callback(1) != 73 || calls != 769) return 8;
  uint64_t (*paths[])(uint64_t) = {nullable_slot, spilled_slot};
  for (unsigned p = 0; p != 2; ++p) {
    slot_reads = 0;
    for (unsigned i = 0; i != 256; ++i) {
      if (paths[p](0) != 0 || slot_reads != i) return 13;
      if (paths[p](1) != ((i & 1) ? 0 : 73)) return 14;
      if (current_callback || slot_reads != i + 1) return 15;
    }
  }
  if (calls != 769 + 256) return 16;
  if (stored_fallback(123456) != 123456) return 17;
  if (((uint64_t (*)(void))stored_fallback(0))() != 1) return 18;
  return 0;
}
)";
  C.close();
  std::vector<fs::path> Inputs{IR};
  for (bool Preserve : {false, true}) {
    const fs::path Source = tmpFile(Preserve ? "runtime-pointers-exact.c"
                                             : "runtime-pointers-lifted.c");
    llvm::raw_fd_ostream SourceOS(Source.string(), EC);
    ASSERT_FALSE(EC);
    CEmitterOptions COptions;
    COptions.TheArch = Arch::X64;
    COptions.Format = BinaryFormat::ELF;
    COptions.PreserveLLVMFunctionTypes = Preserve;
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, SourceOS, COptions));
    SourceOS.close();
    Inputs.push_back(Source);
  }
  for (const auto &Input : Inputs)
    for (const char *Optimization : {"-O0", "-O2"}) {
      auto Compiled =
          exec(NEVERD_TEST_CLANG, {Optimization, Input.string(),
                                   Harness.string(), "-o", Binary.string()});
      ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;
      auto Ran = exec(Binary.string(), {});
      EXPECT_EQ(Ran.exitCode, 0) << Ran.err << Optimization;
    }
#endif
}

TEST_F(NativePointerRelocationBoundary,
       OriginalImageOffsetsObserveCapturedFrameWrites) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "native execution requires Linux x86-64";
#else
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "native LLVM execution requires Clang";
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  Segment Data;
  Data.Name = ".data";
  Data.VA = 0x8000;
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Data.Size = Data.FileSz = 256;
  Data.Data.resize(Data.Size);
  Image.Segments.push_back(Data);
  Image.RuntimeCallablePointerSlots.push_back({0x80f0});
  Image.RelocDataAddrs = {0x8000, 0x8010};
  MedFunc F;
  F.Name = "captured_frame_offset";
  F.Entry = 0x1000;
  F.FrameSize = 32;
  F.ReturnType = NdType::makeInt(8);
  auto var = [](int Id, uint16_t Size = 8) {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.Id = Id;
    V.SSAVer = 1;
    V.Size = Size;
    V.TheArch = Arch::X64;
    return V;
  };
  auto number = [](uint64_t N) {
    return MedVar::makeConst(N, 8, ConstantAddressProvenance::Scalar);
  };
  auto address = [](uint64_t N) {
    return MedVar::makeConst(N, 8, ConstantAddressProvenance::DataAddress);
  };
  for (int I = 0; I != 2; ++I) {
    MedVar P = var(I);
    P.Kind = MedVar::Param;
    P.RegOff = kNoParamReg;
    F.Params.push_back(P);
  }
  MedBlock B;
  B.Id = 0;
  B.StartAddr = F.Entry;
  B.EndAddr = F.Entry + 0x100;
  auto append = [&](NdOp Opcode, MedVar Out,
                    std::initializer_list<MedVar> Inputs) {
    MedOp Op;
    Op.Opcode = Opcode;
    Op.Output = Out;
    Op.Addr = F.Entry + B.Ops.size();
    for (const auto &V : Inputs)
      Op.addInput(V);
    B.Ops.push_back(Op);
  };
  auto call = [&](va_t Target, const char *Name, const MedVar &Argument) {
    MedCallInfo Call;
    Call.BlockId = 0;
    Call.OpIdx = B.Ops.size();
    Call.TargetAddr = Target;
    Call.TargetName = Name;
    Call.Args = {Argument};
    F.CallInfos.push_back(Call);
    append(NdOp::CALL, {}, {number(Target)});
  };
  MedVar SP = var(2);
  SP.Kind = MedVar::Reg;
  SP.RegOff = getTargetRegInfo(Arch::X64).StackPointer;
  SP.SSAVer = 0;
  append(NdOp::INT_ADD, var(3), {SP, number(uint64_t(-16))});
  append(NdOp::STORE, {}, {var(3), number(7)});
  call(0x2000, "retain_offset_slot", var(3));
  append(NdOp::STORE, {}, {var(3), number(0)});
  call(0x2100, "change_retained_offset", F.Params[0]);
  append(NdOp::LOAD, var(4), {var(3)});
  append(NdOp::INT_ADD, var(5), {address(0x8000), var(4)});
  append(NdOp::SELECT, var(6), {F.Params[1], var(5), address(0x8010)});
  append(NdOp::LOAD, var(7, 1), {var(6)});
  append(NdOp::RETURN, {}, {var(7, 1)});
  F.Blocks.push_back(std::move(B));
  MedFunc Loop = F;
  Loop.Name = "captured_frame_loop";
  Loop.Entry = 0x1100;
  Loop.Blocks.resize(3);
  Loop.Blocks[0].Ops.resize(5);
  Loop.Blocks[0].Succs = {1};
  Loop.Blocks[1].Preds = {0, 1};
  Loop.Blocks[1].Succs = {1, 2};
  Loop.Blocks[2].Preds = {1};
  Loop.Blocks[2].Ops.assign(F.Blocks[0].Ops.begin() + 5, F.Blocks[0].Ops.end());
  for (unsigned I = 0; I != Loop.Blocks.size(); ++I) {
    auto &Block = Loop.Blocks[I];
    Block.Id = I;
    Block.StartAddr = Loop.Entry + I * 0x40;
    Block.EndAddr = Block.StartAddr + 0x40;
    for (size_t J = 0; J != Block.Ops.size(); ++J)
      Block.Ops[J].Addr = Block.StartAddr + J;
  }
  auto loopOp = [&](unsigned Block, NdOp Opcode, MedVar Out,
                    std::initializer_list<MedVar> Inputs) {
    MedOp Op;
    Op.Opcode = Opcode;
    Op.Output = Out;
    Op.Addr = Loop.Blocks[Block].StartAddr + Loop.Blocks[Block].Ops.size();
    for (const auto &V : Inputs)
      Op.addInput(V);
    Loop.Blocks[Block].Ops.push_back(Op);
  };
  loopOp(0, NdOp::BRANCH, {}, {number(Loop.Blocks[1].StartAddr)});
  PhiNode Counter;
  Counter.Output = var(20);
  Counter.Args = {{0, number(0)}, {1, var(21)}};
  Loop.Blocks[1].Phis.push_back(Counter);
  loopOp(1, NdOp::LOAD, var(22), {var(3)});
  loopOp(1, NdOp::INT_ADD, var(23), {var(22), number(1)});
  loopOp(1, NdOp::STORE, {}, {var(3), var(23)});
  loopOp(1, NdOp::INT_ADD, var(21), {var(20), number(1)});
  loopOp(1, NdOp::INT_LESS, var(24, 1), {var(21), number(2)});
  loopOp(1, NdOp::COND_BR, {}, {number(Loop.Blocks[1].StartAddr), var(24, 1)});
  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit(
      {F, Loop}, Context, "captured-frame-runtime-offset", Arch::X64,
      {{0x2000, "retain_offset_slot"}, {0x2100, "change_retained_offset"}},
      &Image, BinaryFormat::ELF);
  ASSERT_NE(Module, nullptr);
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  const auto *Storage = Module->getNamedGlobal("__nd_codeptr_8000");
  ASSERT_NE(Storage, nullptr);
  ASSERT_TRUE(Storage->isDeclaration());
  const fs::path IR = tmpFile("captured-frame-offset.ll");
  const fs::path Harness = tmpFile("captured-frame-offset.c");
  const fs::path Binary = tmpFile("captured-frame-offset");
  std::error_code EC;
  llvm::raw_fd_ostream OS(IR.string(), EC);
  ASSERT_FALSE(EC);
  Module->print(OS, nullptr);
  OS.close();
  std::ofstream C(Harness);
  C << R"(
#include <stdint.h>
unsigned char __nd_codeptr_8000[256] __attribute__((aligned(16)));
static uintptr_t *retained;
static unsigned calls;
void retain_offset_slot(uintptr_t p) { retained = (uintptr_t *)p; ++calls; }
void change_retained_offset(uintptr_t n) { *retained = n; ++calls; }
extern uintptr_t captured_frame_offset(uintptr_t, uintptr_t);
extern uintptr_t captured_frame_loop(uintptr_t, uintptr_t);
int main(void) {
  for (unsigned i = 0; i != 256; ++i) __nd_codeptr_8000[i] = i ^ 0xa5;
  for (uintptr_t i = 0; i != 128; ++i)
    for (uintptr_t choice = 0; choice != 2; ++choice) {
      uintptr_t expected = __nd_codeptr_8000[choice ? i : 16];
      if (captured_frame_offset(i, choice) != expected) return 1;
      expected = __nd_codeptr_8000[choice ? i + 2 : 16];
      if (captured_frame_loop(i, choice) != expected) return 2;
    }
  return calls == 1024 ? 0 : 3;
}
)";
  C.close();
  for (const char *Optimization : {"-O0", "-O2"}) {
    auto Compiled =
        exec(NEVERD_TEST_CLANG, {Optimization, IR.string(), Harness.string(),
                                 "-o", Binary.string()});
    ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;
    auto Ran = exec(Binary.string(), {});
    EXPECT_EQ(Ran.exitCode, 0) << Ran.err << Optimization;
  }
#endif
}

TEST_F(NativePointerRelocationBoundary,
       SharedClassifierSeparatesDataSlotsFromCodeImmediates) {
  BinaryImage Img;
  Img.Format = BinaryFormat::ELF;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;

  auto AddSegment = [&](const char *Name, va_t VA, size_t Size,
                        SegmentFlags Flags, bool FileBacked = true) {
    Segment S;
    S.Name = Name;
    S.VA = VA;
    S.Size = Size;
    S.FileSz = FileBacked ? Size : 0;
    S.Flags = Flags;
    if (FileBacked)
      S.Data.resize(Size);
    Img.Segments.push_back(std::move(S));
  };
  AddSegment(".text", 0x1000, 0x40,
             SegmentFlags::Readable | SegmentFlags::Executable);
  AddSegment(".rodata", 0x2000, 0x80, SegmentFlags::Readable);
  AddSegment(".data", 0x3000, 0x40,
             SegmentFlags::Readable | SegmentFlags::Writable);
  AddSegment(".bss", 0x4000, 0x40,
             SegmentFlags::Readable | SegmentFlags::Writable,
             /*FileBacked=*/false);

  EXPECT_TRUE(recordAbsolutePointerRelocation(Img, 0x2000, 0x2020));
  EXPECT_TRUE(recordAbsolutePointerRelocation(Img, 0x2008, 0x3000));
  EXPECT_TRUE(recordAbsolutePointerRelocation(Img, 0x2010, 0x4000));
  EXPECT_TRUE(recordAbsolutePointerRelocation(Img, 0x2018, 0x1000));
  EXPECT_TRUE(recordAbsolutePointerRelocation(Img, 0x1008, 0x2028));
  EXPECT_TRUE(recordAbsolutePointerRelocation(Img, 0x1010, 0x1000));

  EXPECT_EQ(Img.DataPtrRelocSlots, (std::set<va_t>{0x2000, 0x2008, 0x2010}));
  EXPECT_EQ(Img.CodePtrRelocSlots, (std::set<va_t>{0x2018}));
  EXPECT_EQ(Img.RelocDataAddrs, (std::set<va_t>{0x2020, 0x2028}));
  EXPECT_EQ(Img.WritableRelocDataAddrs, (std::set<va_t>{0x3000, 0x4000}));
  EXPECT_EQ(Img.CodeRefTargets, (std::set<va_t>{0x1000}));
  EXPECT_FALSE(Img.hasObjectDataProvenance(0));
  EXPECT_FALSE(Img.hasObjectDataProvenance(0x1000));
  EXPECT_TRUE(Img.hasObjectDataProvenance(0x2000));
  EXPECT_TRUE(Img.hasObjectDataProvenance(0x3000));
  EXPECT_FALSE(Img.hasObjectDataProvenance(0x4000));
  EXPECT_TRUE(Img.isPotentiallyRelocatableAddress(0x2000));
  EXPECT_TRUE(Img.isPotentiallyRelocatableAddress(0x2080));
  EXPECT_TRUE(Img.isPotentiallyRelocatableAddress(0x4000));
  EXPECT_TRUE(Img.isPotentiallyRelocatableAddress(0x4040));
  EXPECT_FALSE(Img.isPotentiallyRelocatableAddress(0));
  EXPECT_FALSE(Img.isPotentiallyRelocatableAddress(0x1040));
  for (va_t Slot : {0x2000, 0x2008, 0x2010, 0x2018})
    EXPECT_TRUE(Img.hasRelocationProvenanceAt(Slot));
  EXPECT_FALSE(Img.hasRelocationProvenanceAt(0x2020));

  Img.Relocations.push_back(RelocationEntry{.Address = 0x1020});
  Img.BaseRelocations.push_back(BaseRelocation{.Address = 0x1028});
  Img.RelDataPtrRelocSlots.insert(0x2030);
  Img.RelCodeRelocSlots.insert(0x2038);
  Img.ImportPtrSlots[0x2040] = "_import";
  Img.DyldBindSlots[0x2048] = {"_bind", 0};
  for (va_t Slot : {0x1020, 0x1028, 0x2030, 0x2038, 0x2040, 0x2048})
    EXPECT_TRUE(Img.hasRelocationProvenanceAt(Slot));
}

TEST_F(NativePointerRelocationBoundary,
       MachOAbsoluteRelocationUsesSectionAwareCodeIdentity) {
  BinaryImage Img;
  Img.Format = BinaryFormat::MachO;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;

  Segment Text;
  Text.Name = "__TEXT";
  Text.VA = 0x1000;
  Text.Size = 0x400;
  Text.FileSz = Text.Size;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(Text.Size);
  Img.Segments.push_back(std::move(Text));

  Segment Data;
  Data.Name = "__DATA_CONST";
  Data.VA = 0x2000;
  Data.Size = 0x40;
  Data.FileSz = Data.Size;
  Data.Flags = SegmentFlags::Readable;
  Data.Data.resize(Data.Size);
  Img.Segments.push_back(std::move(Data));

  Section Code;
  Code.Name = "__text";
  Code.SegmentName = "__TEXT";
  Code.VA = 0x1100;
  Code.Size = 0x100;
  Code.FileSz = Code.Size;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Type = static_cast<uint32_t>(llvm::MachO::S_REGULAR) |
              static_cast<uint32_t>(llvm::MachO::S_ATTR_PURE_INSTRUCTIONS) |
              static_cast<uint32_t>(llvm::MachO::S_ATTR_SOME_INSTRUCTIONS);
  Img.Sections.push_back(std::move(Code));

  EXPECT_FALSE(Img.isCodeAddress(0x1000));
  EXPECT_TRUE(Img.isCodeAddress(0x1100));

  BinaryImage Sectionless = Img;
  Sectionless.Sections.clear();
  EXPECT_TRUE(Sectionless.isCodeAddress(0x1000));
  EXPECT_TRUE(recordAbsolutePointerRelocation(Sectionless, 0x2010, 0x1000));
  EXPECT_EQ(Sectionless.CodePtrRelocSlots, (std::set<va_t>{0x2010}));
  EXPECT_TRUE(Sectionless.DataPtrRelocSlots.empty());
  EXPECT_TRUE(Sectionless.RelocDataAddrs.empty());

  EXPECT_TRUE(recordAbsolutePointerRelocation(Img, 0x2000, 0x1000));
  EXPECT_EQ(Img.DataPtrRelocSlots, (std::set<va_t>{0x2000}));
  EXPECT_EQ(Img.RelocDataAddrs, (std::set<va_t>{0x1000}));
  EXPECT_TRUE(Img.CodePtrRelocSlots.empty());
  EXPECT_TRUE(Img.CodeRefTargets.empty());

  EXPECT_TRUE(recordAbsolutePointerRelocation(Img, 0x2008, 0x1100));
  EXPECT_EQ(Img.CodePtrRelocSlots, (std::set<va_t>{0x2008}));
  EXPECT_EQ(Img.CodeRefTargets, (std::set<va_t>{}));
}

TEST_F(NativePointerRelocationBoundary,
       ELFAndCOFFAbsoluteRelocationsUseExactSectionPermissions) {
  struct Case {
    BinaryFormat Format;
    const char *LoadName;
    const char *DataName;
    const char *Trace;
  };

  for (const Case &C : {Case{BinaryFormat::ELF, "PT_LOAD_RX", ".rodata", "ELF"},
                        Case{BinaryFormat::COFF, ".mixed", ".rdata", "COFF"}}) {
    SCOPED_TRACE(C.Trace);

    BinaryImage Img;
    Img.Format = C.Format;
    Img.Arch = Arch::X64;
    Img.Bits = Bitness::Bits64;

    Segment Load;
    Load.Name = C.LoadName;
    Load.VA = 0x1000;
    Load.Size = 0x200;
    Load.FileSz = Load.Size;
    Load.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Load.Data.resize(Load.Size);
    Img.Segments.push_back(std::move(Load));

    Segment Slots;
    Slots.Name = ".reloc-slots";
    Slots.VA = 0x2000;
    Slots.Size = 0x20;
    Slots.FileSz = Slots.Size;
    Slots.Flags = SegmentFlags::Readable;
    Slots.Data.resize(Slots.Size);
    Img.Segments.push_back(std::move(Slots));

    Section Data;
    Data.Name = C.DataName;
    Data.SegmentName = C.LoadName;
    Data.VA = 0x1000;
    Data.Size = 0x40;
    Data.FileSz = Data.Size;
    Data.Flags = SegmentFlags::Readable;
    Img.Sections.push_back(std::move(Data));

    Section Code;
    Code.Name = ".text";
    Code.SegmentName = C.LoadName;
    Code.VA = 0x1100;
    Code.Size = 0x40;
    Code.FileSz = Code.Size;
    Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Img.Sections.push_back(std::move(Code));

    Section SlotSection;
    SlotSection.Name = ".reloc-slots";
    SlotSection.SegmentName = ".reloc-slots";
    SlotSection.VA = 0x2000;
    SlotSection.Size = 0x20;
    SlotSection.FileSz = SlotSection.Size;
    SlotSection.Flags = SegmentFlags::Readable;
    Img.Sections.push_back(std::move(SlotSection));

    EXPECT_FALSE(Img.isCodeAddress(0x1010));
    EXPECT_FALSE(Img.isCodeAddress(0x1080));
    EXPECT_TRUE(Img.isCodeAddress(0x1110));

    BinaryImage Sectionless = Img;
    Sectionless.Sections.clear();
    EXPECT_TRUE(Sectionless.isCodeAddress(0x1010));

    BinaryImage PartiallyDescribed = Img;
    std::erase_if(PartiallyDescribed.Sections,
                  [](const Section &Sec) { return Sec.VA < 0x1200; });
    ASSERT_FALSE(PartiallyDescribed.Sections.empty());
    Section UnmappedMetadata;
    UnmappedMetadata.Name = ".symtab";
    UnmappedMetadata.VA = 0x1000;
    UnmappedMetadata.Size = 0x200;
    UnmappedMetadata.FileSz = UnmappedMetadata.Size;
    PartiallyDescribed.Sections.push_back(std::move(UnmappedMetadata));
    EXPECT_TRUE(PartiallyDescribed.isCodeAddress(0x1010));

    EXPECT_TRUE(recordAbsolutePointerRelocation(Img, 0x2000, 0x1010));
    EXPECT_TRUE(recordAbsolutePointerRelocation(Img, 0x2008, 0x1110));
    EXPECT_TRUE(recordAbsolutePointerRelocation(Img, 0x2010, 0x1080));
    EXPECT_EQ(Img.DataPtrRelocSlots, (std::set<va_t>{0x2000, 0x2010}));
    EXPECT_EQ(Img.RelocDataAddrs, (std::set<va_t>{0x1010, 0x1080}));
    EXPECT_EQ(Img.CodePtrRelocSlots, (std::set<va_t>{0x2008}));
    EXPECT_TRUE(Img.CodeRefTargets.empty());
  }
}

TEST_F(NativePointerRelocationBoundary,
       RuntimeIndexedMirrorSelectionsSurviveRelinking) {
#if !defined(__x86_64__) || defined(__APPLE__) || defined(_WIN32)
  GTEST_SKIP() << "native execution requires an x86-64 ELF host";
#else
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "native fixture requires Clang's GNU-style driver";
  const fs::path Source = tmpFile("runtime-mirror-selections.s");
  const fs::path Object = tmpFile("runtime-mirror-selections.o");
  const fs::path Harness = tmpFile("runtime-mirror-selections-main.c");
  const fs::path Original = tmpFile("runtime-mirror-selections-original");
  const fs::path IR = tmpFile("runtime-mirror-selections.ll");
  const fs::path Rebuilt = tmpFile("runtime-mirror-selections-rebuilt");
  {
    std::ofstream OS(Source);
    ASSERT_TRUE(OS);
    OS << R"(
.text
.globl selected_phi
.type selected_phi,@function
selected_phi:
  mov (%rdi), %rax
  test %rsi, %rsi
  jz 1f
  lea table_a(%rip), %rcx
  lea (%rcx,%rax,8), %rax
  jmp 2f
1:
  lea table_b(%rip), %rcx
  lea (%rcx,%rax,8), %rax
2:
  mov (%rax), %rax
  ret
.size selected_phi,.-selected_phi
.globl selected_cmov
.type selected_cmov,@function
selected_cmov:
  mov (%rdi), %rdx
  lea table_a(%rip), %rax
  lea (%rax,%rdx,8), %rax
  lea table_b(%rip), %rcx
  lea (%rcx,%rdx,8), %rcx
  test %rsi, %rsi
  cmovz %rcx, %rax
  mov (%rax), %rax
  ret
.size selected_cmov,.-selected_cmov
.globl selected_sources
.type selected_sources,@function
selected_sources:
  sub $24, %rsp
  mov (%rdi), %rax
  mov (%rax), %rax
  mov %rax, (%rsp)
  test %rsi, %rsi
  jz 1f
  mov (%rsp), %rdx
  jmp 2f
1:
  mov 8(%rdi), %rdx
  mov (%rdx), %rdx
2:
  lea table_a(%rip), %rax
  lea (%rax,%rdx,8), %rax
  lea table_b(%rip), %rcx
  lea (%rcx,%rdx,8), %rcx
  test %rsi, %rsi
  cmovz %rcx, %rax
  mov (%rax), %rax
  add $24, %rsp
  ret
.size selected_sources,.-selected_sources
.section .data.rel.ro,"aw",@progbits
.p2align 3
table_a:
  .quad 11,23,47,89
table_b:
  .quad 101,211,433,877
mirror_owner:
  .quad selected_phi
.section .note.GNU-stack,"",@progbits
)";
  }
  {
    std::ofstream OS(Harness);
    ASSERT_TRUE(OS);
    OS << R"(
#include <stdint.h>
extern uint64_t selected_phi(const uint64_t *, uint64_t);
extern uint64_t selected_cmov(const uint64_t *, uint64_t);
extern uint64_t selected_sources(const uint64_t *const *, uint64_t);
int main(void) {
  const uint64_t a[] = {11,23,47,89}, b[] = {101,211,433,877};
  const uint64_t choices[] = {0,1,UINT64_MAX,UINT64_C(1)<<63};
  for (unsigned repeat = 0; repeat != 16; ++repeat)
    for (uint64_t index = 0; index != 4; ++index)
      for (unsigned c = 0; c != 4; ++c) {
        uint64_t expected = choices[c] ? a[index] : b[index];
        if (selected_phi(&index, choices[c]) != expected) return 1;
        if (selected_cmov(&index, choices[c]) != expected) return 2;
        uint64_t reverse = 3 - index;
        const uint64_t *pair[] = {&index, &reverse};
        expected = choices[c] ? a[index] : b[reverse];
        if (selected_sources(pair, choices[c]) != expected) return 3;
      }
  return 0;
}
)";
  }
  auto Compile =
      exec(NEVERD_TEST_CLANG, {"-c", Source.string(), "-o", Object.string()});
  ASSERT_EQ(Compile.exitCode, 0) << Compile.err;
  Compile =
      exec(NEVERD_TEST_CLANG, {"-fPIE", "-pie", Object.string(),
                               Harness.string(), "-o", Original.string()});
  ASSERT_EQ(Compile.exitCode, 0) << Compile.err;
  auto Native = exec(Original.string(), {});
  ASSERT_EQ(Native.exitCode, 0) << Native.err;
  auto Med = liftToMedIR(Object);
  ASSERT_EQ(Med.exitCode, 0) << Med.err;
  EXPECT_NE(Med.out.find("PHI RAX"), std::string::npos) << Med.out;
  EXPECT_NE(Med.out.find("PHI RDX"), std::string::npos) << Med.out;
  EXPECT_NE(Med.out.find("SELECT RAX"), std::string::npos) << Med.out;
  auto Lifted = liftToLLVMIRUnopt(Object);
  ASSERT_EQ(Lifted.exitCode, 0) << Lifted.err;
  EXPECT_NE(Lifted.out.find("@__nd_codeptr_"), std::string::npos);
  const size_t Start = Lifted.out.find("; ModuleID");
  ASSERT_NE(Start, std::string::npos);
  {
    std::ofstream OS(IR);
    ASSERT_TRUE(OS);
    OS << std::string_view(Lifted.out).substr(Start);
  }
  for (const char *Optimization : {"-O0", "-O2"}) {
    SCOPED_TRACE(Optimization);
    Compile =
        exec(NEVERD_TEST_CLANG, {Optimization, "-fPIE", "-pie", IR.string(),
                                 Harness.string(), "-o", Rebuilt.string()});
    ASSERT_EQ(Compile.exitCode, 0) << Compile.err;
    for (unsigned Attempt = 0; Attempt != 5; ++Attempt) {
      auto Run = exec(Rebuilt.string(), {});
      EXPECT_EQ(Run.exitCode, 0) << Run.err;
    }
  }
#endif
}

TEST_F(NativePointerRelocationBoundary,
       RuntimeIndexedMutableMirrorsKeepDirectAndSelectedStoresAliased) {
#if !defined(__x86_64__) || defined(__APPLE__) || defined(_WIN32)
  GTEST_SKIP() << "native execution requires an x86-64 ELF host";
#else
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "native fixture requires Clang's GNU-style driver";
  const fs::path Source = tmpFile("mutable-runtime-mirror.s");
  const fs::path Object = tmpFile("mutable-runtime-mirror.o");
  const fs::path Harness = tmpFile("mutable-runtime-mirror-main.c");
  const fs::path Original = tmpFile("mutable-runtime-mirror-original");
  const fs::path IR = tmpFile("mutable-runtime-mirror.ll");
  const fs::path Rebuilt = tmpFile("mutable-runtime-mirror-rebuilt");
  {
    std::ofstream OS(Source);
    ASSERT_TRUE(OS);
    OS << R"(
.text
.globl selected_read
.type selected_read,@function
selected_read:
  mov (%rdi), %rax
  test %rsi, %rsi
  jz 1f
  lea table_a(%rip), %rcx
  lea (%rcx,%rax,8), %rax
  jmp 2f
1:
  lea table_b(%rip), %rcx
  lea (%rcx,%rax,8), %rax
2:
  mov (%rax), %rax
  ret
.size selected_read,.-selected_read
.globl selected_write
.type selected_write,@function
selected_write:
  mov (%rdi), %rax
  lea table_a(%rip), %rcx
  lea (%rcx,%rax,8), %rcx
  lea table_b(%rip), %r8
  lea (%r8,%rax,8), %r8
  test %rsi, %rsi
  cmovz %r8, %rcx
  mov %rdx, (%rcx)
  mov %rdx, %rax
  ret
.size selected_write,.-selected_write
.globl direct_read
.type direct_read,@function
direct_read:
  mov table_a+16(%rip), %rax
  add table_b+16(%rip), %rax
  ret
.size direct_read,.-direct_read
.globl direct_write
.type direct_write,@function
direct_write:
  mov %rdi, table_a+16(%rip)
  mov %rsi, table_b+16(%rip)
  mov %rdi, %rax
  ret
.size direct_write,.-direct_write
.data
.p2align 3
table_a: .quad 11,23,47,89
table_b: .quad 101,211,433,877
mirror_owner: .quad table_a
.section .note.GNU-stack,"",@progbits
)";
  }
  {
    std::ofstream OS(Harness);
    ASSERT_TRUE(OS);
    OS << R"(
#include <stdint.h>
extern uint64_t selected_read(const uint64_t *, uint64_t);
extern uint64_t selected_write(const uint64_t *, uint64_t, uint64_t);
extern uint64_t direct_read(void);
extern uint64_t direct_write(uint64_t,uint64_t);
int main(void) {
 uint64_t a[]={11,23,47,89}, b[]={101,211,433,877};
 const uint64_t choices[]={0,1,UINT64_MAX,UINT64_C(1)<<63};
 for(unsigned round=0;round!=16;++round) {
  for(uint64_t i=0;i!=4;++i) for(unsigned c=0;c!=4;++c) {
   if(selected_read(&i,choices[c])!=(choices[c]?a[i]:b[i])) return 1;
   uint64_t n=(UINT64_C(0x1234567812345678) ^ (i+31*round+5*c));
   if(selected_write(&i,choices[c],n)!=n) return 2;
   (choices[c]?a:b)[i]=n;
   if(selected_read(&i,choices[c])!=n) return 3;
   if(direct_read()!=a[2]+b[2]) return 4;
  }
  a[2]=round+3;b[2]=round+517;
  if(direct_write(a[2],b[2])!=a[2]) return 5;
  uint64_t i=2;
  if(selected_read(&i,1)!=a[2] || selected_read(&i,0)!=b[2]) return 6;
 }
 return 0;
}
)";
  }
  auto Compile =
      exec(NEVERD_TEST_CLANG, {"-c", Source.string(), "-o", Object.string()});
  ASSERT_EQ(Compile.exitCode, 0) << Compile.err;
  Compile =
      exec(NEVERD_TEST_CLANG, {"-fPIE", "-pie", Object.string(),
                               Harness.string(), "-o", Original.string()});
  ASSERT_EQ(Compile.exitCode, 0) << Compile.err;
  auto Native = exec(Original.string(), {});
  ASSERT_EQ(Native.exitCode, 0) << Native.err;
  auto Lifted = liftToLLVMIRUnopt(Object);
  ASSERT_EQ(Lifted.exitCode, 0) << Lifted.err;
  EXPECT_NE(Lifted.out.find("@__nd_codeptr_"), std::string::npos);
  const size_t Start = Lifted.out.find("; ModuleID");
  ASSERT_NE(Start, std::string::npos);
  {
    std::ofstream OS(IR);
    ASSERT_TRUE(OS);
    OS << std::string_view(Lifted.out).substr(Start);
  }
  for (const char *Optimization : {"-O0", "-O2"}) {
    SCOPED_TRACE(Optimization);
    Compile =
        exec(NEVERD_TEST_CLANG, {Optimization, "-fPIE", "-pie", IR.string(),
                                 Harness.string(), "-o", Rebuilt.string()});
    ASSERT_EQ(Compile.exitCode, 0) << Compile.err;
    for (unsigned Attempt = 0; Attempt != 5; ++Attempt) {
      auto Run = exec(Rebuilt.string(), {});
      EXPECT_EQ(Run.exitCode, 0) << Run.err;
    }
  }
#endif
}

TEST_F(NativePointerRelocationBoundary,
       RuntimeGlobalPointersFeedUnboundedScalarIndices) {
#if !defined(__x86_64__) || defined(__APPLE__) || defined(_WIN32)
  GTEST_SKIP() << "native execution requires an x86-64 ELF host";
#else
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "native fixture requires Clang's GNU-style driver";
  const fs::path Source = tmpFile("runtime-global-source.s");
  const fs::path Object = tmpFile("runtime-global-source.o");
  const fs::path Harness = tmpFile("runtime-global-source-main.c");
  const fs::path Original = tmpFile("runtime-global-source-original");
  const fs::path IR = tmpFile("runtime-global-source.ll");
  const fs::path Rebuilt = tmpFile("runtime-global-source-rebuilt");
  {
    std::ofstream OS(Source);
    ASSERT_TRUE(OS);
    OS << R"(
.text
.globl bind_root
.type bind_root,@function
bind_root:
  mov %rdi, runtime_root(%rip)
  mov %rdi, %rax
  ret
.size bind_root,.-bind_root
.globl selected_global
.type selected_global,@function
selected_global:
  mov runtime_root(%rip), %rcx
  mov (%rcx), %rax
  test %rdi, %rdi
  jz 1f
  lea table_a(%rip), %rcx
  lea (%rcx,%rax,8), %rax
  jmp 2f
1:
  lea table_b(%rip), %rcx
  lea (%rcx,%rax,8), %rax
2:
  mov (%rax), %rax
  ret
.size selected_global,.-selected_global
.data
.p2align 3
runtime_root: .quad 0
.section .data.rel.ro,"aw",@progbits
.p2align 3
table_a: .quad 11,23,47,89
table_b: .quad 101,211,433,877
mirror_owner: .quad selected_global
.section .note.GNU-stack,"",@progbits
)";
  }
  {
    std::ofstream OS(Harness);
    ASSERT_TRUE(OS);
    OS << R"(
#include <stdint.h>
extern const uint64_t *bind_root(const uint64_t *);
extern uint64_t selected_global(uint64_t);
int main(void) {
 const uint64_t a[]={11,23,47,89},b[]={101,211,433,877};
 const uint64_t choices[]={0,1,UINT64_MAX,UINT64_C(1)<<63};
 for(unsigned repeat=0;repeat!=16;++repeat)
  for(uint64_t index=0;index!=4;++index)
   for(unsigned c=0;c!=4;++c) {
    uint64_t reverse=3-index;
    const uint64_t *source=c&1?&index:&reverse;
    if(bind_root(source)!=source) return 1;
    uint64_t expected=choices[c]?a[*source]:b[*source];
    if(selected_global(choices[c])!=expected) return 2;
   }
 return 0;
}
)";
  }
  auto Compile =
      exec(NEVERD_TEST_CLANG, {"-c", Source.string(), "-o", Object.string()});
  ASSERT_EQ(Compile.exitCode, 0) << Compile.err;
  Compile =
      exec(NEVERD_TEST_CLANG, {"-fPIE", "-pie", Object.string(),
                               Harness.string(), "-o", Original.string()});
  ASSERT_EQ(Compile.exitCode, 0) << Compile.err;
  auto Native = exec(Original.string(), {});
  ASSERT_EQ(Native.exitCode, 0) << Native.err;
  auto Lifted = liftToLLVMIRUnopt(Object);
  ASSERT_EQ(Lifted.exitCode, 0) << Lifted.err;
  EXPECT_NE(Lifted.out.find("@__nd_codeptr_"), std::string::npos);
  const size_t Start = Lifted.out.find("; ModuleID");
  ASSERT_NE(Start, std::string::npos);
  {
    std::ofstream OS(IR);
    ASSERT_TRUE(OS);
    OS << std::string_view(Lifted.out).substr(Start);
  }
  for (const char *Optimization : {"-O0", "-O2"}) {
    SCOPED_TRACE(Optimization);
    Compile =
        exec(NEVERD_TEST_CLANG, {Optimization, "-fPIE", "-pie", IR.string(),
                                 Harness.string(), "-o", Rebuilt.string()});
    ASSERT_EQ(Compile.exitCode, 0) << Compile.err;
    for (unsigned Attempt = 0; Attempt != 5; ++Attempt) {
      auto Run = exec(Rebuilt.string(), {});
      EXPECT_EQ(Run.exitCode, 0) << Run.err;
    }
  }
#endif
}

TEST_F(NativePointerRelocationBoundary,
       MachOObjectAbsoluteCodePointerRelocationSurvivesLift) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target Mach-O fixtures require Clang's GNU-style "
                    "driver";

  const fs::path Source = tmpFile("macho_absolute_code_pointer.s");
  const fs::path Object = tmpFile("macho_absolute_code_pointer.o");
  {
    std::ofstream OS(Source);
    ASSERT_TRUE(OS) << Source;
    OS << R"(
.section __TEXT,__text,regular,pure_instructions
.p2align 2
.globl _target
_target:
  mov w0, #7
  ret

.globl _get_target
_get_target:
  adrp x8, _table@PAGE
  add x8, x8, _table@PAGEOFF
  ldr x0, [x8]
  ret

.section __TEXT,__const
.p2align 3
_table:
  .quad _target
)";
  }

  RunResult Compile =
      exec(NEVERD_TEST_CLANG, {"-target", "arm64-apple-macos14.0", "-c",
                               Source.string(), "-o", Object.string()});
  if (Compile.exitCode != 0)
    GTEST_SKIP() << "clang cannot emit the Mach-O AArch64 fixture: "
                 << Compile.err;

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  ASSERT_EQ(Img.Format, BinaryFormat::MachO);
  ASSERT_EQ(Img.Arch, Arch::AArch64);
  ASSERT_TRUE(Img.IsRelocatable);

  const Section *Table = Img.getSectionByName("__const");
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, sizeof(uint64_t));
  const va_t Slot = Table->VA;
  ASSERT_NE(Img.readVA(Slot, sizeof(uint64_t)), nullptr);
  const va_t Target = readLE<uint64_t>(Img.readVA(Slot, sizeof(uint64_t)));
  EXPECT_EQ(Img.CodePtrRelocSlots.count(Slot), 1u);
  EXPECT_TRUE(Img.hasRelocationProvenanceAt(Slot));
  EXPECT_TRUE(Img.hasExecutableCodeOwnerAt(Target));

  RunResult LLVM = liftToLLVMIRUnopt(Object);
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  EXPECT_EQ(LLVM.err.find("refusing stale-address fallback"), std::string::npos)
      << LLVM.err;
  EXPECT_TRUE(std::regex_search(
      LLVM.out,
      std::regex(
          R"(@__nd_codeptr_[0-9A-Fa-f]+ = [^\n]*ptrtoint \(ptr @[^ ]+ to i64\))")))
      << LLVM.out;
}

TEST_F(NativePointerRelocationBoundary,
       ELFRelocatableMovabsCodeRelocationStaysInstructionProvenance) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target ELF fixtures require Clang's GNU-style "
                    "driver";

  const fs::path Source = tmpFile("elf_movabs_code_reference.s");
  const fs::path Object = tmpFile("elf_movabs_code_reference.o");
  {
    std::ofstream OS(Source);
    ASSERT_TRUE(OS) << Source;
    OS << R"(
.section .text,"ax",@progbits
.p2align 4
.globl return_target_immediate
.type return_target_immediate,@function
return_target_immediate:
  movabsq $target, %rax
  ret
.size return_target_immediate, .-return_target_immediate

.p2align 4
.globl target
.type target,@function
target:
  mov $7, %eax
  ret
.size target, .-target
)";
  }

  RunResult Compile =
      exec(NEVERD_TEST_CLANG, {"-target", "x86_64-unknown-linux-gnu", "-c",
                               Source.string(), "-o", Object.string()});
  if (Compile.exitCode != 0)
    GTEST_SKIP() << "clang cannot emit the ELF x86-64 fixture: " << Compile.err;

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  ASSERT_EQ(Img.Format, BinaryFormat::ELF);
  ASSERT_EQ(Img.Arch, Arch::X64);
  ASSERT_TRUE(Img.IsRelocatable);

  const Section *Text = Img.getSectionByName(".text");
  ASSERT_NE(Text, nullptr);
  ASSERT_EQ(Text->VA, 0u);
  const auto Reloc = std::find_if(
      Img.Relocations.begin(), Img.Relocations.end(),
      [](const RelocationEntry &R) {
        return R.Type == llvm::ELF::R_X86_64_64 && R.SymbolName == "target";
      });
  ASSERT_NE(Reloc, Img.Relocations.end());
  const va_t Place = Text->VA + Reloc->Address;
  const auto Target =
      std::find_if(Img.Symbols.begin(), Img.Symbols.end(), [](const Symbol &S) {
        return S.Name == "target" && S.IsFunc;
      });
  ASSERT_NE(Target, Img.Symbols.end());
  ASSERT_NE(Img.readVA(Place, sizeof(uint64_t)), nullptr);
  EXPECT_EQ(readLE<uint64_t>(Img.readVA(Place, sizeof(uint64_t))),
            Target->Addr);
  EXPECT_EQ(Img.CodePtrRelocSlots.count(Place), 0u);
  EXPECT_EQ(Img.DataPtrRelocSlots.count(Place), 0u);
  EXPECT_EQ(Img.CodeRefTargets.count(Target->Addr), 1u);

  RunResult LLVM = liftToLLVMIRUnopt(Object);
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string_view Body =
      functionBody(LLVM.out, "return_target_immediate");
  ASSERT_FALSE(Body.empty()) << LLVM.out;
  EXPECT_NE(Body.find("ptrtoint (ptr @target to i64)"), std::string_view::npos)
      << Body;
  EXPECT_EQ(Body.find("@__nd_codeptr_"), std::string_view::npos) << Body;
}

TEST_F(NativePointerRelocationBoundary,
       ObjectUnrelocatedImmediateKeepsScalarRoleDespiteMappedValue) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "object fixtures require Clang's GNU-style driver";
  for (Arch TargetArch : {Arch::X86, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<int>(TargetArch));
    const bool IsA64 = TargetArch == Arch::AArch64;
    const char *Triple =
        IsA64 ? "aarch64-unknown-linux-gnu" : "i386-unknown-linux-gnu";
    const fs::path Source = tmpFile("i386_immediate_roles.s");
    const fs::path Object = tmpFile("i386_immediate_roles.o");
    {
      std::ofstream OS(Source);
      ASSERT_TRUE(OS);
      OS << R"(
.text
.globl returns_scalar
.type returns_scalar,@function
returns_scalar:
)";
      OS << (IsA64 ? "  mov w0, #119\n" : "  mov $119, %eax\n");
      OS << R"(
  ret
.size returns_scalar, .-returns_scalar
.globl returns_address
.type returns_address,@function
returns_address:
)";
      OS << (IsA64 ? "  adrp x0, storage\n  add x0, x0, :lo12:storage\n"
                   : "  mov $storage, %eax\n");
      OS << R"(
  ret
.size returns_address, .-returns_address
.section .rodata,"a",@progbits
.globl storage
.type storage,@object
storage:
  .space 256
.size storage, .-storage
)";
    }
    RunResult Compile =
        exec(NEVERD_TEST_CLANG,
             {"-target", Triple, "-c", Source.string(), "-o", Object.string()});
    ASSERT_EQ(Compile.exitCode, 0) << Compile.err;
    auto Loaded = loadBinary(Object);
    ASSERT_TRUE(static_cast<bool>(Loaded))
        << llvm::toString(Loaded.takeError());
    const BinaryImage &Original = *Loaded;
    ASSERT_TRUE(Original.ObjectRelocationWriteBytes);
    ASSERT_NE(Original.getSegmentFor(119), nullptr);

    for (unsigned Variant = 0; Variant != (IsA64 ? 3u : 4u); ++Variant) {
      SCOPED_TRACE(Variant);
      BinaryImage Image = Original;
      const char *Name = Variant == 3 ? "returns_address" : "returns_scalar";
      const auto Symbol = std::find_if(
          Image.Symbols.begin(), Image.Symbols.end(),
          [&](const neverd::Symbol &S) { return S.Name == Name && S.IsFunc; });
      ASSERT_NE(Symbol, Image.Symbols.end());
      if (Variant == 1)
        Image.ObjectRelocationWriteBytes.reset();
      if (Variant == 2)
        Image.ObjectRelocationWriteBytes->insert(Symbol->Addr + 2);
      Decoder Dec;
      ASSERT_TRUE(Dec.init(TargetArch));
      LowFunc Function = CFGBuilder().build(Image, Dec, Symbol->Addr, Name);
      ASSERT_FALSE(Function.Blocks.empty());
      bool SawImmediate = false;
      for (const auto &Block : Function.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Addr == Symbol->Addr && Op.Opcode == NdOp::COPY &&
              Op.NumInputs == 1 && Op.Inputs[0].isConst()) {
            SawImmediate = true;
            EXPECT_EQ(Op.Inputs[0].Provenance,
                      Variant == 0   ? ConstantAddressProvenance::Scalar
                      : Variant == 3 ? ConstantAddressProvenance::DataAddress
                                     : ConstantAddressProvenance::Unknown);
          }
      EXPECT_TRUE(SawImmediate);
    }
    RunResult LLVM = liftToLLVMIRUnopt(Object);
    ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
    const std::string_view ScalarBody =
        functionBody(LLVM.out, "returns_scalar");
    ASSERT_FALSE(ScalarBody.empty());
    EXPECT_NE(ScalarBody.find("119"), std::string_view::npos) << ScalarBody;
    EXPECT_EQ(ScalarBody.find("ptrtoint (ptr @"), std::string_view::npos)
        << ScalarBody;
    EXPECT_TRUE(std::regex_search(std::string(ScalarBody),
                                  std::regex(R"(ret i(32|64) 119\b)")))
        << ScalarBody;

    // Packed relocation sections are not decoded on the ET_REL route. Their
    // presence must prevent a complete write certificate, even if ordinary
    // REL/RELA sections are absent after replacing this section's type.
    std::ifstream Input(Object, std::ios::binary);
    ASSERT_TRUE(Input);
    const std::vector<uint8_t> OriginalBytes(
        (std::istreambuf_iterator<char>(Input)),
        std::istreambuf_iterator<char>());
    for (uint32_t PackedType :
         {llvm::ELF::SHT_RELR, llvm::ELF::SHT_ANDROID_REL,
          llvm::ELF::SHT_ANDROID_RELA, llvm::ELF::SHT_ANDROID_RELR,
          llvm::ELF::SHT_AARCH64_AUTH_RELR}) {
      SCOPED_TRACE(PackedType);
      auto Bytes = OriginalBytes;
      auto ReplaceSectionType = [&]<typename ELFT>() {
        using Ehdr = typename ELFT::Ehdr;
        using Shdr = typename ELFT::Shdr;
        ASSERT_GE(Bytes.size(), sizeof(Ehdr));
        const auto Header = readLE<Ehdr>(Bytes.data());
        bool Replaced = false;
        for (size_t I = 0; I < Header.e_shnum; ++I) {
          const size_t Offset = Header.e_shoff + I * Header.e_shentsize;
          ASSERT_TRUE(rangeInBounds(Offset, sizeof(Shdr), Bytes.size()));
          auto Section = readLE<Shdr>(Bytes.data() + Offset);
          if (Section.sh_type != llvm::ELF::SHT_REL &&
              Section.sh_type != llvm::ELF::SHT_RELA)
            continue;
          Section.sh_type = PackedType;
          writeLE(Bytes.data() + Offset, Section);
          Replaced = true;
        }
        ASSERT_TRUE(Replaced);
      };
      if (IsA64)
        ReplaceSectionType.template operator()<llvm::object::ELF64LE>();
      else
        ReplaceSectionType.template operator()<llvm::object::ELF32LE>();
      ASSERT_FALSE(HasFatalFailure());
      const auto PackedObject = tmpFile("packed_immediate_roles.o");
      {
        std::ofstream Output(PackedObject, std::ios::binary);
        Output.write(reinterpret_cast<const char *>(Bytes.data()),
                     static_cast<std::streamsize>(Bytes.size()));
        ASSERT_TRUE(Output);
      }
      auto Packed = loadBinary(PackedObject);
      ASSERT_TRUE(static_cast<bool>(Packed))
          << llvm::toString(Packed.takeError());
      EXPECT_FALSE(Packed->ObjectRelocationWriteBytes);
    }

    // An unsupported writer prevents a negative relocation certificate, even
    // when its encoded value happens to equal a mapped data address.
    {
      std::ofstream OS(Source, std::ios::app);
      ASSERT_TRUE(OS);
      OS << (IsA64 ? ".reloc returns_scalar, R_AARCH64_MOVW_UABS_G0, storage\n"
                   : ".reloc returns_scalar+1, R_386_TLS_TPOFF, storage\n");
    }
    Compile = exec(NEVERD_TEST_CLANG, {"-target", Triple, "-c", Source.string(),
                                       "-o", Object.string()});
    ASSERT_EQ(Compile.exitCode, 0) << Compile.err;
    auto Unsupported = loadBinary(Object);
    ASSERT_TRUE(static_cast<bool>(Unsupported))
        << llvm::toString(Unsupported.takeError());
    EXPECT_FALSE(Unsupported->ObjectRelocationWriteBytes);
  }
}

TEST_F(NativePointerRelocationBoundary,
       ELFRelocatableZeroVAPointerTablePreservesSwitchAndParameterLoad) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target ELF fixtures require Clang's GNU-style "
                    "driver";

  const fs::path Source = tmpFile("elf_zero_va_pointer_table.s");
  const fs::path Object = tmpFile("elf_zero_va_pointer_table.o");
  {
    std::ofstream OS(Source);
    ASSERT_TRUE(OS) << Source;
    OS << R"(
.section .rodata,"a",@progbits
.p2align 3
.globl zero_va_table
.type zero_va_table,@object
zero_va_table:
  .quad .Lcase0
  .quad .Lcase1
  .quad .Lcase2
.size zero_va_table, .-zero_va_table

.section .mytext,"ax",@progbits
.globl dispatch_zero_va_table
.type dispatch_zero_va_table,@function
dispatch_zero_va_table:
  cmp $2, %edi
  ja .Ldefault
  mov %edi, %eax
  jmp *zero_va_table(,%rax,8)
.Lcase0:
  mov $10, %eax
  ret
.Lcase1:
  mov $20, %eax
  ret
.Lcase2:
  mov $30, %eax
  ret
.Ldefault:
  mov $-1, %eax
  ret
.size dispatch_zero_va_table, .-dispatch_zero_va_table

.globl load_parameter_beside_zero_va_table
.type load_parameter_beside_zero_va_table,@function
load_parameter_beside_zero_va_table:
  mov (%rdi), %rax
  ret
.size load_parameter_beside_zero_va_table, .-load_parameter_beside_zero_va_table
)";
  }

  RunResult Compile =
      exec(NEVERD_TEST_CLANG, {"-target", "x86_64-unknown-linux-gnu", "-c",
                               Source.string(), "-o", Object.string()});
  if (Compile.exitCode != 0)
    GTEST_SKIP() << "clang cannot emit the ELF x86-64 fixture: " << Compile.err;

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  ASSERT_EQ(Img.Format, BinaryFormat::ELF);
  ASSERT_EQ(Img.Arch, Arch::X64);
  ASSERT_TRUE(Img.IsRelocatable);
  const Section *Table = Img.getSectionByName(".rodata");
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->VA, 0u);
  ASSERT_EQ(Table->Size, 3u * sizeof(uint64_t));
  for (va_t Slot : {va_t(0), va_t(8), va_t(16)}) {
    EXPECT_EQ(Img.CodePtrRelocSlots.count(Slot), 1u);
    EXPECT_TRUE(Img.hasRelocationProvenanceAt(Slot));
  }

  RunResult LLVM = liftToLLVMIRUnopt(Object);
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  EXPECT_EQ(LLVM.err.find("refusing stale-address fallback"), std::string::npos)
      << LLVM.err;

  const std::string_view Dispatch =
      functionBody(LLVM.out, "dispatch_zero_va_table");
  ASSERT_FALSE(Dispatch.empty()) << LLVM.out;
  // The public selector witness is the exact 32-bit `%edi` occurrence.  Its
  // zero extension belongs to address formation, not to the switch domain,
  // so lowering should preserve the source selector width.
  EXPECT_NE(Dispatch.find("switch i32"), std::string_view::npos) << Dispatch;
  EXPECT_NE(Dispatch.find("i32 0, label"), std::string_view::npos) << Dispatch;
  EXPECT_NE(Dispatch.find("i32 1, label"), std::string_view::npos) << Dispatch;
  EXPECT_NE(Dispatch.find("i32 2, label"), std::string_view::npos) << Dispatch;
  EXPECT_EQ(Dispatch.find("No predecessors"), std::string_view::npos)
      << Dispatch;

  const std::string_view ParameterLoad =
      functionBody(LLVM.out, "load_parameter_beside_zero_va_table");
  ASSERT_FALSE(ParameterLoad.empty()) << LLVM.out;
  EXPECT_NE(ParameterLoad.find("ptrtoint ptr %arg0"), std::string_view::npos)
      << ParameterLoad;
  EXPECT_NE(ParameterLoad.find("load"), std::string_view::npos)
      << ParameterLoad;
  EXPECT_EQ(ParameterLoad.find("@__nd_codeptr_"), std::string_view::npos)
      << ParameterLoad;
}

TEST_F(NativePointerRelocationBoundary,
       PEBaseRelocationsClassifyLocalDataPointerSlots) {
  struct Case {
    const char *Name;
    Arch TargetArch;
    uint32_t PointerSize;
  };
  for (const Case &C : {Case{"test_pe_pointer_reloc_x64.exe", Arch::X64, 8},
                        Case{"test_pe_pointer_reloc_x86.exe", Arch::X86, 4}}) {
    SCOPED_TRACE(C.Name);
    const fs::path Path = fixture(C.Name);
    if (!fs::exists(Path))
      GTEST_SKIP() << C.Name << " not built";

    auto ImgOrErr = loadBinary(Path);
    ASSERT_TRUE(static_cast<bool>(ImgOrErr))
        << llvm::toString(ImgOrErr.takeError());
    const BinaryImage &Img = *ImgOrErr;
    ASSERT_EQ(Img.Format, BinaryFormat::COFF);
    ASSERT_EQ(Img.Arch, C.TargetArch);
    ASSERT_EQ(Img.getPointerSize(), C.PointerSize);

    const Section *Table = Img.getSectionByName(".rdata");
    ASSERT_NE(Table, nullptr);
    const va_t Slot0 = Table->VA;
    const va_t Slot1 = Slot0 + C.PointerSize;
    const va_t Target0 = Slot0 + 2 * C.PointerSize;
    const va_t Target1 = Target0 + sizeof(uint32_t);

    ASSERT_NE(Img.readVA(Slot0, 2 * C.PointerSize), nullptr);
    EXPECT_EQ(readPtr(Img.readVA(Slot0, C.PointerSize), C.PointerSize == 8),
              Target0);
    EXPECT_EQ(readPtr(Img.readVA(Slot1, C.PointerSize), C.PointerSize == 8),
              Target1);
    EXPECT_TRUE(hasBaseRelocation(Img, Slot0));
    EXPECT_TRUE(hasBaseRelocation(Img, Slot1));
    EXPECT_TRUE(Img.hasRelocationProvenanceAt(Slot0));
    EXPECT_TRUE(Img.hasRelocationProvenanceAt(Slot1));
    EXPECT_EQ(Img.DataPtrRelocSlots.count(Slot0), 1u);
    EXPECT_EQ(Img.DataPtrRelocSlots.count(Slot1), 1u);
    EXPECT_EQ(Img.RelocDataAddrs.count(Target0), 1u);
    EXPECT_EQ(Img.RelocDataAddrs.count(Target1), 1u);
  }
}

TEST_F(NativePointerRelocationBoundary,
       ELFDynamicRelativeRelocationsAreAppliedAndClassified) {
  for (const char *Name :
       {"test_elf_pointer_reloc_x64", "test_elf_pointer_relr_x64",
        "test_elf_pointer_android_relr_x64",
        "test_elf_pointer_android_packed_x64"}) {
    SCOPED_TRACE(Name);
    const fs::path Path = fixture(Name);
    if (!fs::exists(Path))
      GTEST_SKIP() << Name << " not built";

    auto ImgOrErr = loadBinary(Path);
    ASSERT_TRUE(static_cast<bool>(ImgOrErr))
        << llvm::toString(ImgOrErr.takeError());
    const BinaryImage &Img = *ImgOrErr;
    ASSERT_EQ(Img.Format, BinaryFormat::ELF);
    ASSERT_EQ(Img.Arch, Arch::X64);
    ASSERT_FALSE(Img.IsRelocatable);

    const Section *Table = Img.getSectionByName(".data.rel.ro");
    const Section *Values = Img.getSectionByName(".rodata");
    ASSERT_NE(Table, nullptr);
    ASSERT_NE(Values, nullptr);
    const va_t Slot0 = Table->VA;
    const va_t Slot1 = Slot0 + sizeof(uint64_t);
    const va_t Target0 = Values->VA;
    const va_t Target1 = Target0 + sizeof(uint32_t);

    ASSERT_NE(Img.readVA(Slot0, 2 * sizeof(uint64_t)), nullptr);
    EXPECT_EQ(readLE<uint64_t>(Img.readVA(Slot0, sizeof(uint64_t))), Target0);
    EXPECT_EQ(readLE<uint64_t>(Img.readVA(Slot1, sizeof(uint64_t))), Target1);
    EXPECT_TRUE(hasBaseRelocation(Img, Slot0));
    EXPECT_TRUE(hasBaseRelocation(Img, Slot1));
    EXPECT_TRUE(Img.hasRelocationProvenanceAt(Slot0));
    EXPECT_TRUE(Img.hasRelocationProvenanceAt(Slot1));
    EXPECT_EQ(Img.DataPtrRelocSlots.count(Slot0), 1u);
    EXPECT_EQ(Img.DataPtrRelocSlots.count(Slot1), 1u);
    EXPECT_EQ(Img.RelocDataAddrs.count(Target0), 1u);
    EXPECT_EQ(Img.RelocDataAddrs.count(Target1), 1u);

    if (std::string(Name) == "test_elf_pointer_reloc_x64" ||
        std::string(Name) == "test_elf_pointer_android_packed_x64") {
      for (const auto &[Slot, Target] :
           {std::pair{Slot0, Target0}, std::pair{Slot1, Target1}}) {
        auto It = std::find_if(
            Img.Relocations.begin(), Img.Relocations.end(),
            [&](const RelocationEntry &R) { return R.Address == Slot; });
        ASSERT_NE(It, Img.Relocations.end());
        EXPECT_TRUE(It->HasExplicitAddend);
        EXPECT_EQ(static_cast<uint64_t>(It->Addend), Target);
      }
    }
  }
}

TEST_F(NativePointerRelocationBoundary,
       ELFRelocatableLookupIgnoresUnmappedSectionAddressAliases) {
  const fs::path Path = fixture("test_elf_pointer_reloc_arm32.o");
  ASSERT_TRUE(fs::exists(Path));
  auto ImgOrErr = loadBinary(Path);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  ASSERT_EQ(Img.Format, BinaryFormat::ELF);
  ASSERT_EQ(Img.Arch, Arch::ARM);
  ASSERT_TRUE(Img.IsRelocatable);

  const Section *Table = Img.getSectionByName(".data.rel.ro");
  const Section *StringTable = Img.getSectionByName(".strtab");
  ASSERT_NE(Table, nullptr);
  ASSERT_NE(StringTable, nullptr);
  ASSERT_TRUE(Table->isReadable());
  ASSERT_FALSE(StringTable->isReadable());

  // ET_REL metadata sections retain VA zero.  This fixture deliberately uses
  // long symbol names so .strtab numerically covers the synthesized table VA;
  // a mapped-address lookup must nevertheless return the SHF_ALLOC table.
  ASSERT_TRUE(StringTable->contains(Table->VA));
  for (unsigned I = 0; I < 3; ++I) {
    const va_t Slot = Table->VA + I * sizeof(uint32_t);
    EXPECT_EQ(Img.getSectionFor(Slot), Table);
    EXPECT_EQ(Img.CodePtrRelocSlots.count(Slot), 1u);
    EXPECT_TRUE(Img.hasRelocationProvenanceAt(Slot));
  }
}

TEST_F(NativePointerRelocationBoundary,
       LiftedPEAndELFUseRelocatablePointerMirrors) {
  for (const char *Name :
       {"test_pe_pointer_reloc_x64.exe", "test_elf_pointer_reloc_x64",
        "test_pe_pointer_reloc_x86.exe", "test_elf_pointer_relr_x64",
        "test_elf_pointer_android_relr_x64",
        "test_elf_pointer_android_packed_x64"}) {
    const fs::path Path = fixture(Name);
    if (!fs::exists(Path))
      GTEST_SKIP() << Name << " not built";
    RunResult R = liftToLLVMIR(Path);
    ASSERT_EQ(R.exitCode, 0) << Name << ": " << R.err;
    EXPECT_NE(R.out.find("@__nd_codeptr_"), std::string::npos)
        << Name << " retained a raw pointer-table byte array:\n"
        << R.out;
    EXPECT_NE(R.out.find("ptrtoint"), std::string::npos) << Name;
  }
}

TEST_F(NativePointerRelocationBoundary,
       RematerializedTableBaseRecurrenceLiftsAcrossELFAndPE) {
  struct Case {
    const char *Name;
    BinaryFormat Format;
    Arch TargetArch;
    const char *TableSection;
  };
  for (const Case &C : {
           Case{"test_rematerialized_table_base_a64_elf", BinaryFormat::ELF,
                Arch::AArch64, ".data.rel.ro"},
           Case{"test_rematerialized_table_base_x64_elf", BinaryFormat::ELF,
                Arch::X64, ".data.rel.ro"},
           Case{"test_rematerialized_table_base_a64_pe.exe", BinaryFormat::COFF,
                Arch::AArch64, ".rdata"},
           Case{"test_rematerialized_table_base_x64_pe.exe", BinaryFormat::COFF,
                Arch::X64, ".rdata"},
       }) {
    SCOPED_TRACE(C.Name);
    const fs::path Path = fixture(C.Name);
    if (!fs::exists(Path))
      GTEST_SKIP() << C.Name << " not built";

    auto ImgOrErr = loadBinary(Path);
    ASSERT_TRUE(static_cast<bool>(ImgOrErr))
        << llvm::toString(ImgOrErr.takeError());
    const BinaryImage &Img = *ImgOrErr;
    ASSERT_EQ(Img.Format, C.Format);
    ASSERT_EQ(Img.Arch, C.TargetArch);
    ASSERT_EQ(Img.getPointerSize(), 8u);

    const Section *Table = Img.getSectionByName(C.TableSection);
    ASSERT_NE(Table, nullptr);
    ASSERT_TRUE(Table->isReadable());
    ASSERT_FALSE(Table->isExecutable());
    if (C.Format == BinaryFormat::ELF) {
      // These fixtures are bare static PIEs: the kernel maps their writable
      // table, but no dynamic loader applies the GNU_RELRO header.
      ASSERT_TRUE(Img.ELFMetadata);
      ASSERT_TRUE(Img.ELFMetadata->Interpreter.empty());
      ASSERT_NE(Img.Entry, 0u);
      EXPECT_FALSE(Img.readOnlyAfterRelocations(Table->VA, Table->Size));
      EXPECT_TRUE(isRuntimeWritableAddress(Img, Table->VA));
    } else {
      EXPECT_TRUE(Img.readOnlyAfterRelocations(Table->VA, Table->Size));
    }

    const va_t Slot0 = Table->VA;
    const va_t Slot1 = Slot0 + Img.getPointerSize();
    const uint8_t *SlotBytes = Img.readVA(Slot0, 2 * Img.getPointerSize());
    ASSERT_NE(SlotBytes, nullptr);
    const va_t Target0 = readPtr(SlotBytes, /*Is64=*/true);
    const va_t Target1 =
        readPtr(SlotBytes + Img.getPointerSize(), /*Is64=*/true);
    EXPECT_EQ(Target0, Target1);
    EXPECT_NE(Img.getSectionFor(Target0), nullptr);
    EXPECT_TRUE(Img.hasRelocationProvenanceAt(Slot0));
    EXPECT_TRUE(Img.hasRelocationProvenanceAt(Slot1));
    EXPECT_EQ(Img.DataPtrRelocSlots.count(Slot0), 1u);
    EXPECT_EQ(Img.DataPtrRelocSlots.count(Slot1), 1u);
    EXPECT_EQ(Img.RelocDataAddrs.count(Target0), 1u);

    RunResult R = liftToLLVMIRUnopt(Path);
    ASSERT_EQ(R.exitCode, 0) << R.err;
    EXPECT_EQ(R.err.find("refusing stale-address fallback"), std::string::npos)
        << R.err;
    if (C.Format == BinaryFormat::ELF)
      EXPECT_NE(R.out.find("@probe("), std::string::npos) << R.out;
    EXPECT_NE(R.out.find("@__nd_codeptr_"), std::string::npos) << R.out;
    EXPECT_NE(R.out.find("getelementptr"), std::string::npos) << R.out;
  }
}

TEST_F(NativePointerRelocationBoundary,
       ReentrantFeasibleEdgePreservesRelocatableAddressRelations) {
  struct Case {
    const char *Name;
    BinaryFormat Format;
  };
  unsigned TestedCases = 0;
  for (const Case &C : {
#if defined(__APPLE__)
           Case{"test_reentrant_feasible_phi_a64_macho", BinaryFormat::MachO},
#endif
           Case{"test_reentrant_feasible_phi_a64_elf", BinaryFormat::ELF},
           Case{"test_reentrant_feasible_phi_a64_pe.exe", BinaryFormat::COFF},
       }) {
    SCOPED_TRACE(C.Name);
    const fs::path Path = fixture(C.Name);
    if (!fs::exists(Path))
      continue;
    ++TestedCases;

    auto ImgOrErr = loadBinary(Path);
    ASSERT_TRUE(static_cast<bool>(ImgOrErr))
        << llvm::toString(ImgOrErr.takeError());
    const BinaryImage &Img = *ImgOrErr;
    ASSERT_EQ(Img.Format, C.Format);
    ASSERT_EQ(Img.Arch, Arch::AArch64);
    ASSERT_EQ(Img.getPointerSize(), 8u);

    RunResult Med = liftToMedIR(Path);
    ASSERT_EQ(Med.exitCode, 0) << Med.err;
    EXPECT_EQ(Med.err.find("ambiguous reachable read-only table-base PHI"),
              std::string::npos)
        << Med.err;
    // Re-materializing the same base may legitimately fold a trivial PHI.
    // The selected table address must still reach its observable loads.
    EXPECT_NE(Med.out.find("SELECT X8"), std::string::npos) << Med.out;
    EXPECT_TRUE(std::regex_search(
        Med.out, std::regex(R"(block 0 succs=\[[0-9]+,[0-9]+\])")))
        << Med.out;
    RunResult LLVM = liftToLLVMIRUnopt(Path);
    ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
    EXPECT_EQ(LLVM.err.find("refusing stale-address fallback"),
              std::string::npos)
        << LLVM.err;
    auto lineHasTwoRelocatableOperands = [&](std::string_view Opcode) {
      size_t LineStart = 0;
      while (LineStart < LLVM.out.size()) {
        size_t LineEnd = LLVM.out.find('\n', LineStart);
        if (LineEnd == std::string::npos)
          LineEnd = LLVM.out.size();
        std::string_view Line(LLVM.out.data() + LineStart, LineEnd - LineStart);
        if (Line.find(Opcode) != std::string_view::npos) {
          const size_t First = Line.find("ptrtoint");
          if (First != std::string_view::npos &&
              Line.find("ptrtoint", First + 1) != std::string_view::npos)
            return true;
        }
        LineStart = LineEnd + 1;
      }
      return false;
    };
    EXPECT_TRUE(lineHasTwoRelocatableOperands("sub")) << LLVM.out;
    EXPECT_TRUE(lineHasTwoRelocatableOperands("icmp")) << LLVM.out;

#if defined(__APPLE__) && defined(__aarch64__)
    if (C.Format == BinaryFormat::MachO)
      for (unsigned Attempt = 0; Attempt < 3; ++Attempt) {
        RunResult Native = exec(Path.string(), {});
        EXPECT_EQ(Native.exitCode, 7) << Native.err;
      }
#endif
  }
  if (TestedCases == 0)
    GTEST_SKIP() << "cross-format fixtures not built";
}

TEST_F(NativePointerRelocationBoundary,
       BoundedMixedPointerTableWalkUsesOnlyRuntimeReachableSlots) {
  const fs::path Path = fixture("test_bounded_mixed_pointer_table_a64_macho");
#if !defined(__APPLE__)
  if (!fs::exists(Path))
    GTEST_SKIP() << "AArch64 Mach-O fixture requires an Apple toolchain or LLD";
#endif
  ASSERT_TRUE(fs::exists(Path));

  auto ImgOrErr = loadBinary(Path);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  ASSERT_EQ(Img.Format, BinaryFormat::MachO);
  ASSERT_EQ(Img.Arch, Arch::AArch64);
  ASSERT_EQ(Img.getPointerSize(), 8u);
  const Section *Table = Img.getSectionByName("__const");
  ASSERT_NE(Table, nullptr);
  ASSERT_GE(Table->Size, 72u);
  EXPECT_EQ(Img.CodePtrRelocSlots.count(Table->VA + 8), 1u);
  EXPECT_EQ(Img.CodePtrRelocSlots.count(Table->VA + 32), 1u);
  EXPECT_EQ(Img.DataPtrRelocSlots.count(Table->VA + 56), 1u);

#if defined(__APPLE__) && defined(__aarch64__)
  for (unsigned Attempt = 0; Attempt < 3; ++Attempt) {
    RunResult Native = exec(Path.string(), {});
    EXPECT_EQ(Native.exitCode, 0) << Native.err;
  }
#endif

  RunResult Med = liftToMedIR(Path);
  ASSERT_EQ(Med.exitCode, 0) << Med.err;
  EXPECT_NE(Med.out.find("PHI X23"), std::string::npos) << Med.out;
  EXPECT_NE(Med.out.find("INT_LESS"), std::string::npos) << Med.out;
  EXPECT_NE(Med.out.find("INDIR_CALL"), std::string::npos) << Med.out;

  RunResult LLVM = liftToLLVMIRUnopt(Path);
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  EXPECT_EQ(LLVM.err.find("has no complete code-slot role"), std::string::npos)
      << LLVM.err;
  EXPECT_NE(LLVM.out.find("@__nd_codeptr_"), std::string::npos) << LLVM.out;
  EXPECT_NE(LLVM.out.find("getelementptr i8, ptr @__nd_codeptr_"),
            std::string::npos)
      << LLVM.out;
}

TEST_F(NativePointerRelocationBoundary,
       ACoalescedUnwindRowLeavesNeighbourFunctionsOutsideTheDispatcher) {
  // The linker writes one compact unwind row for the three leaves, the
  // dispatcher and main, whose recipes are equal.  The dispatcher's `br`
  // through a table of the leaves' addresses is a tail call: the linker's
  // function starts make them functions of their own, not labels of the
  // dispatcher's that the shared row would otherwise put in its code.
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target Mach-O fixtures require Clang's GNU-style "
                    "driver";

  const fs::path Path = fixture("test_coalesced_tail_table_a64_macho");
#if !defined(__APPLE__)
  if (!fs::exists(Path))
    GTEST_SKIP() << "AArch64 Mach-O fixture requires an Apple toolchain or LLD";
#endif
  ASSERT_TRUE(fs::exists(Path));

  const RunResult Decompiled = decompileToHighC(Path);
  ASSERT_EQ(Decompiled.exitCode, 0) << Decompiled.err;
  std::ifstream Input(tmpFile("decompiled_high.c"));
  const std::string Source((std::istreambuf_iterator<char>(Input)), {});
  ASSERT_FALSE(Source.empty());
  EXPECT_EQ(Source.find("indirect targets not proved"), std::string::npos)
      << Source;
  // The definition, past the prototype: the line that opens its body.
  size_t Dispatch = Source.find(" dispatch(");
  for (; Dispatch != std::string::npos;
       Dispatch = Source.find(" dispatch(", Dispatch + 1)) {
    const size_t Line = Source.find('\n', Dispatch);
    if (Line != std::string::npos && Line >= 2 &&
        Source.compare(Line - 2, 2, " {") == 0)
      break;
  }
  ASSERT_NE(Dispatch, std::string::npos) << Source;
  const size_t End = Source.find("\n}", Dispatch);
  ASSERT_NE(End, std::string::npos);
  const std::string Body = Source.substr(Dispatch, End - Dispatch);
  EXPECT_NE(Body.find("return"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Body;
}

TEST_F(NativePointerRelocationBoundary,
       ScalarSelectIndexCycleRemainsNumericTableOffset) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target Mach-O fixtures require Clang's GNU-style "
                    "driver";

  const fs::path Path = fixture("test_scalar_index_cycle_a64_macho");
#if !defined(__APPLE__)
  if (!fs::exists(Path))
    GTEST_SKIP() << "AArch64 Mach-O fixture requires an Apple toolchain or LLD";
#endif
  ASSERT_TRUE(fs::exists(Path));

  auto ImgOrErr = loadBinary(Path);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  ASSERT_EQ(Img.Format, BinaryFormat::MachO);
  ASSERT_EQ(Img.Arch, Arch::AArch64);
  ASSERT_EQ(Img.getPointerSize(), 8u);
  const Section *Tables = Img.getSectionByName("__const");
  ASSERT_NE(Tables, nullptr);
  ASSERT_EQ(Tables->Size, 64u);
  EXPECT_TRUE(Tables->isReadable());
  EXPECT_FALSE(Tables->isWritable());
  EXPECT_TRUE(Tables->isExecutable());
  EXPECT_FALSE(Img.isCodeAddress(Tables->VA));
  EXPECT_TRUE(Img.hasObjectDataProvenance(Tables->VA));

#if defined(__APPLE__) && defined(__aarch64__)
  for (unsigned Attempt = 0; Attempt < 3; ++Attempt) {
    RunResult Native = exec(Path.string(), {});
    EXPECT_EQ(Native.exitCode, 0) << Native.err;
  }
#endif

  RunResult Med = liftToMedIR(Path);
  ASSERT_EQ(Med.exitCode, 0) << Med.err;
  // X13 always holds table_a, so its redundant PHI may disappear. X28 is
  // the live numeric index cycle; both table reads contribute to the result.
  EXPECT_NE(Med.out.find("PHI X28."), std::string::npos) << Med.out;
  EXPECT_NE(Med.out.find("SELECT X28."), std::string::npos) << Med.out;

  RunResult LLVM = liftToLLVMIRUnopt(Path);
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  EXPECT_EQ(LLVM.err.find("refusing stale-address fallback"), std::string::npos)
      << LLVM.err;
  const std::string_view Probe = functionBody(LLVM.out, "probe");
  ASSERT_FALSE(Probe.empty()) << LLVM.out;
  EXPECT_NE(Probe.find("ptr @__nd_data_"), std::string_view::npos) << Probe;

  const fs::path LLVMPath = tmpFile("scalar_index_cycle_a64_macho.ll");
  const fs::path LLVMObject = tmpFile("scalar_index_cycle_a64_macho.o");
  const size_t ModuleStart = LLVM.out.find("; ModuleID");
  ASSERT_NE(ModuleStart, std::string::npos) << LLVM.out;
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(
      llvm::StringRef(LLVM.out).drop_front(ModuleStart), Diagnostic, Context);
  ASSERT_NE(Module, nullptr) << Diagnostic.getMessage().str();
  const auto *LiftedProbe = Module->getFunction("probe");
  ASSERT_NE(LiftedProbe, nullptr);

  // Register-offset loads own their scale instead of expanding it into a
  // separate shift. Both indices must remain numeric recurrences: a table or
  // frame address, argument, load or unknown value cannot initialize them.
  llvm::SmallPtrSet<const llvm::Value *, 16> Seen;
  const auto NumericIndex = [&](auto &&Self, const llvm::Value *Value) -> bool {
    if (const auto *C = llvm::dyn_cast<llvm::ConstantInt>(Value))
      return C->isZero() || C->isOne() || C->equalsInt(3);
    if (!Seen.insert(Value).second)
      return true;
    const auto *I = llvm::dyn_cast<llvm::Instruction>(Value);
    if (!I || !I->getType()->isIntegerTy())
      return false;
    switch (I->getOpcode()) {
    case llvm::Instruction::PHI:
    case llvm::Instruction::Select:
    case llvm::Instruction::ICmp:
    case llvm::Instruction::Add:
    case llvm::Instruction::ZExt:
    case llvm::Instruction::Trunc:
      return llvm::all_of(I->operands(),
                          [&](const auto &U) { return Self(Self, U.get()); });
    default:
      return false;
    }
  };
  unsigned Loads = 0;
  bool ZeroIndex = false, OneIndex = false;
  for (const auto &Block : *LiftedProbe)
    for (const auto &I : Block) {
      const auto *Call = llvm::dyn_cast<llvm::CallBase>(&I);
      if (!Call)
        continue;
      const auto *Asm =
          llvm::dyn_cast<llvm::InlineAsm>(Call->getCalledOperand());
      if (!Asm ||
          Asm->getAsmString().find("neverd.address.load") == std::string::npos)
        continue;
      ++Loads;
      ASSERT_EQ(Call->arg_size(), 3u);
      const auto *Index = llvm::dyn_cast<llvm::PHINode>(Call->getArgOperand(1));
      ASSERT_NE(Index, nullptr) << Probe;
      EXPECT_TRUE(Index->getType()->isIntegerTy(64));
      Seen.clear();
      EXPECT_TRUE(NumericIndex(NumericIndex, Index)) << Probe;
      for (const auto &Input : Index->incoming_values())
        if (const auto *C = llvm::dyn_cast<llvm::ConstantInt>(Input.get())) {
          ZeroIndex |= C->isZero();
          OneIndex |= C->isOne();
        }
    }
  EXPECT_EQ(Loads, 2u);
  EXPECT_TRUE(ZeroIndex);
  EXPECT_TRUE(OneIndex);
  {
    std::ofstream OS(LLVMPath);
    ASSERT_TRUE(OS) << LLVMPath;
    OS << std::string_view(LLVM.out).substr(ModuleStart);
  }
#if defined(__APPLE__)
  const fs::path IntrinsicShim =
      tmpFile("scalar_index_cycle_a64_macho_intrinsics.s");
  const fs::path RebuiltPath = tmpFile("scalar_index_cycle_a64_macho.rebuilt");
  {
    std::ofstream OS(IntrinsicShim);
    ASSERT_TRUE(OS) << IntrinsicShim;
    OS << ".text\n"
          ".globl _llvm.returnaddress.p0\n"
          "_llvm.returnaddress.p0:\n"
          "  mov x0, x30\n"
          "  ret\n";
  }
  const auto SDK =
      exec("/usr/bin/xcrun", {"--sdk", "macosx", "--show-sdk-path"});
  ASSERT_EQ(SDK.exitCode, 0) << SDK.err;
  const auto Sysroot = llvm::StringRef(SDK.out).trim().str();
  ASSERT_FALSE(Sysroot.empty());
#endif
  for (const char *Optimization : {"-O0", "-O2"}) {
    SCOPED_TRACE(Optimization);
    RunResult Object =
        exec(NEVERD_TEST_CLANG,
             {Optimization, "-target", "arm64-apple-macos14", "-c",
              LLVMPath.string(), "-o", LLVMObject.string()});
    ASSERT_EQ(Object.exitCode, 0) << Object.err;
#if defined(__APPLE__)
    RunResult Compile =
        exec(NEVERD_TEST_CLANG,
             {"-target", "arm64-apple-macos14", "-isysroot", Sysroot,
              LLVMObject.string(), IntrinsicShim.string(), "-o",
              RebuiltPath.string()});
    ASSERT_EQ(Compile.exitCode, 0) << Compile.err;
#if defined(__aarch64__)
    for (unsigned Attempt = 0; Attempt < 5; ++Attempt) {
      RunResult Rebuilt = exec(RebuiltPath.string(), {});
      EXPECT_EQ(Rebuilt.exitCode, 0) << Rebuilt.err;
    }
#endif
#endif
  }
}

TEST_F(NativePointerRelocationBoundary,
       WritablePointerTableInductionLiftsAcrossFormatsAndArchitectures) {
  struct Case {
    const char *Name;
    BinaryFormat Format;
    Arch TargetArch;
    const char *TableSection;
  };
  for (const Case &C : {
#if defined(__APPLE__)
           Case{"test_writable_pointer_table_induction_a64_macho",
                BinaryFormat::MachO, Arch::AArch64, "__data"},
           Case{"test_writable_pointer_table_induction_x64_macho",
                BinaryFormat::MachO, Arch::X64, "__data"},
#endif
           Case{"test_writable_pointer_table_induction_a64_elf",
                BinaryFormat::ELF, Arch::AArch64, ".data"},
           Case{"test_writable_pointer_table_induction_x64_elf",
                BinaryFormat::ELF, Arch::X64, ".data"},
           Case{"test_writable_pointer_table_induction_a64_pe.exe",
                BinaryFormat::COFF, Arch::AArch64, ".data"},
           Case{"test_writable_pointer_table_induction_x64_pe.exe",
                BinaryFormat::COFF, Arch::X64, ".data"},
       }) {
    SCOPED_TRACE(C.Name);
    const fs::path Path = fixture(C.Name);
    if (!fs::exists(Path))
      GTEST_SKIP() << C.Name << " not built";

    auto ImgOrErr = loadBinary(Path);
    ASSERT_TRUE(static_cast<bool>(ImgOrErr))
        << llvm::toString(ImgOrErr.takeError());
    const BinaryImage &Img = *ImgOrErr;
    ASSERT_EQ(Img.Format, C.Format);
    ASSERT_EQ(Img.Arch, C.TargetArch);
    ASSERT_EQ(Img.getPointerSize(), 8u);

    const Section *Table = Img.getSectionByName(C.TableSection);
    ASSERT_NE(Table, nullptr);
    ASSERT_TRUE(Table->isReadable());
    ASSERT_TRUE(Table->isWritable());
    ASSERT_FALSE(Table->isExecutable());
    const va_t Slot0 = Table->VA;
    const va_t Slot1 = Slot0 + Img.getPointerSize();
    const uint8_t *Slots = Img.readVA(Slot0, 2 * Img.getPointerSize());
    ASSERT_NE(Slots, nullptr);
    const va_t Target0 = readPtr(Slots, /*Is64=*/true);
    const va_t Target1 = readPtr(Slots + Img.getPointerSize(), /*Is64=*/true);
    ASSERT_NE(Target0, Target1);
    ASSERT_NE(Img.getSectionFor(Target0), nullptr);
    ASSERT_NE(Img.getSectionFor(Target1), nullptr);
    ASSERT_NE(Img.readVA(Target0, sizeof(uint32_t)), nullptr);
    ASSERT_NE(Img.readVA(Target1, sizeof(uint32_t)), nullptr);
    EXPECT_EQ(readLE<uint32_t>(Img.readVA(Target0, sizeof(uint32_t))), 3u);
    EXPECT_EQ(readLE<uint32_t>(Img.readVA(Target1, sizeof(uint32_t))), 4u);
    EXPECT_TRUE(Img.hasRelocationProvenanceAt(Slot0));
    EXPECT_TRUE(Img.hasRelocationProvenanceAt(Slot1));
    EXPECT_EQ(Img.DataPtrRelocSlots.count(Slot0), 1u);
    EXPECT_EQ(Img.DataPtrRelocSlots.count(Slot1), 1u);

    RunResult Med = liftToMedIR(Path);
    ASSERT_EQ(Med.exitCode, 0) << Med.err;
    EXPECT_NE(Med.out.find("PHI"), std::string::npos) << Med.out;
    EXPECT_NE(Med.out.find("INT_ADD"), std::string::npos) << Med.out;

    RunResult LLVM = liftToLLVMIRUnopt(Path);
    ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
    EXPECT_EQ(LLVM.err.find("refusing stale-address fallback"),
              std::string::npos)
        << LLVM.err;
    EXPECT_NE(LLVM.out.find("@__nd_codeptr_"), std::string::npos) << LLVM.out;
    EXPECT_NE(LLVM.out.find("%cptsel"), std::string::npos) << LLVM.out;

#if defined(__APPLE__) && defined(__aarch64__)
    if (C.Format == BinaryFormat::MachO && C.TargetArch == Arch::AArch64)
      for (unsigned Attempt = 0; Attempt < 3; ++Attempt) {
        RunResult Native = exec(Path.string(), {});
        EXPECT_EQ(Native.exitCode, 7) << Native.err;
      }
#endif
  }
}

TEST_F(NativePointerRelocationBoundary,
       MinGWPointerTableAmongCodeMirrorsItsFunction) {
  // GNU ld keeps __CTOR_LIST__, a -1-headed list of constructors, in .text.
  // The loader's fixtures, for x86-64 and i386, keep such a table there and
  // read it through .data.  The code segment mirrors as a pointer table, so
  // the table's entry names the function rather than its original address.
  const fs::path Fixtures =
      fs::path(TEST_SOURCE_DIR).parent_path() / "loader" / "fixtures";
  for (const char *Name : {"mingw_text_data.exe", "mingw_text_data32.exe"}) {
    SCOPED_TRACE(Name);
    RunResult LLVM = liftToLLVMIRUnopt(Fixtures / Name);
    ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
    EXPECT_EQ(LLVM.err.find("refusing stale-address fallback"),
              std::string::npos)
        << LLVM.err;
    EXPECT_TRUE(std::regex_search(
        LLVM.out, std::regex(R"(@__nd_codeptr_[0-9A-Fa-f]+ = internal )"
                             R"(constant [^\n]*ptrtoint \(ptr @_?twice to )"
                             R"(i(32|64)\))")))
        << LLVM.out;
  }
}

TEST_F(NativePointerRelocationBoundary,
       MinGWPointerTableAmongCodeTooLargeToMirrorIsRefused) {
  // Past the embedding limit a code segment has no pointer-table mirror, and
  // a raw copy of the table would keep its entry's original address.
  if (!exec("x86_64-w64-mingw32-gcc", {"--version"}).ok())
    GTEST_SKIP() << "the oversized fixture needs the MinGW compiler";
  const fs::path Fixture = fs::path(TEST_SOURCE_DIR).parent_path() / "loader" /
                           "fixtures" / "mingw_text_data.c";
  const fs::path Source = tmpFile("mingw_big_text.c");
  const fs::path Exe = tmpFile("mingw_big_text.exe");
  {
    std::ofstream OS(Source);
    ASSERT_TRUE(OS) << Source;
    OS << "#include \"" << Fixture.string() << "\"\n"
       << "__attribute__((section(\".text$zz\"), used))\n"
       << "static const unsigned char pad[1200000] = {1};\n";
  }
  RunResult Built =
      exec("x86_64-w64-mingw32-gcc",
           {"-O1", "-nostdlib", "-Wl,-e,entry", "-Wl,--no-insert-timestamp",
            Source.string(), "-o", Exe.string()});
  ASSERT_TRUE(Built.ok()) << Built.err;

  // The lifted module leaves out the function that reads the table and keeps
  // the rest.
  RunResult LLVM = liftToLLVMIRUnopt(Exe);
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  EXPECT_NE(notLiftedNote(LLVM.out, "call_second")
                .find("among code holds a relocated pointer its code "
                      "segment cannot mirror; refusing stale-address "
                      "fallback"),
            std::string::npos)
      << LLVM.out;
  EXPECT_FALSE(definesLLVMFunction(LLVM.out, "call_second")) << LLVM.out;
  EXPECT_TRUE(definesLLVMFunction(LLVM.out, "entry")) << LLVM.out;
}

TEST_F(NativePointerRelocationBoundary, MinGWProgramWholeModuleLLVMCCompiles) {
  // A MinGW program links the runtime's start-up code, its own stdio
  // helpers and copies of library routines (atexit), TLS data among .data
  // and SEH-guarded start-up code, and calls the C library and the Windows
  // API through their import table.  Its whole-module LLVM C compiles.
  if (!exec("x86_64-w64-mingw32-gcc", {"--version"}).ok())
    GTEST_SKIP() << "the program needs the MinGW compiler";
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "compiling the program's C needs Clang's GNU driver";
  std::string Sysroot;
  ASSERT_TRUE(mingwSysroot(Sysroot));
  const fs::path Source = tmpFile("mingw_program.c");
  const fs::path Exe = tmpFile("mingw_program.exe");
  {
    std::ofstream OS(Source);
    ASSERT_TRUE(OS) << Source;
    OS << R"c(#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void farewell(void) { fputs("bye\n", stderr); }
int main(int argc, char **argv) {
  atexit(farewell);
  char *copy = malloc(strlen(argv[0]) + 1);
  strcpy(copy, argv[0]);
  printf("%s %d\n", copy, argc);
  free(copy);
  return 0;
}
)c";
  }
  RunResult Built =
      exec("x86_64-w64-mingw32-gcc", {"-O2", "-Wl,--no-insert-timestamp",
                                      Source.string(), "-o", Exe.string()});
  ASSERT_TRUE(Built.ok()) << Built.err;

  RunResult C = decompileToC(Exe);
  ASSERT_TRUE(C.ok()) << C.err;
  {
    std::ifstream Input(tmpFile("decompiled.c"));
    const std::string Text((std::istreambuf_iterator<char>(Input)), {});
    EXPECT_EQ(Text.find("neverd.not-decompiled:"), std::string::npos)
        << "a compiling partial unit still omitted a runtime function";
  }
  RunResult Syntax =
      exec(NEVERD_TEST_CLANG,
           {"--target=x86_64-w64-mingw32", Sysroot, "-fms-extensions",
            "-fsyntax-only", "-w", tmpFile("decompiled.c").string()});
  EXPECT_TRUE(Syntax.ok()) << Syntax.err;
  for (const char *Level : {"-O0", "-O2"}) {
    const auto Object =
        exec(NEVERD_TEST_CLANG,
             {"--target=x86_64-w64-mingw32", Sysroot, "-fms-extensions", Level,
              "-c", "-w", tmpFile("decompiled.c").string(), "-o",
              tmpFile("mingw-c.obj").string()});
    EXPECT_TRUE(Object.ok()) << Level << '\n' << Object.err;
  }
}

TEST_F(NativePointerRelocationBoundary,
       AReturnConvertsToTheTypeItsSignatureSpells) {
  // An MSVC program's SetUnhandledExceptionFilter returns the
  // LPTOP_LEVEL_EXCEPTION_FILTER its unit defines, whose LONG is int32_t.
  // Its return converted the import's result to the type's expansion as
  // the import's declaration spells it, whose LONG is long: C's pointers to
  // functions returning int and long do not convert to each other.
  if (!exec("x86_64-w64-mingw32-gcc", {"--version"}).ok())
    GTEST_SKIP() << "needs the MinGW headers";
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "compiling the program's C needs Clang's GNU driver";
  std::string Sysroot;
  ASSERT_TRUE(mingwSysroot(Sysroot));
  const fs::path Program = fs::path(__FILE__).parent_path().parent_path() /
                           ".." / "Inputs" / "source-patch" /
                           "native-processes" / "x64-original.exe";
  ASSERT_TRUE(fs::is_regular_file(Program)) << Program;
  const fs::path CFile = tmpFile("filter_return.c");
  const RunResult C =
      exec(ndBin(), {"decompile", "-o", CFile.string(), Program.string()});
  ASSERT_TRUE(C.ok()) << C.err;
  std::ifstream Input(CFile);
  const std::string Text((std::istreambuf_iterator<char>(Input)), {});
  ASSERT_NE(Text.find("LPTOP_LEVEL_EXCEPTION_FILTER "
                      "SetUnhandledExceptionFilter("),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("return (LPTOP_LEVEL_EXCEPTION_FILTER)"),
            std::string::npos)
      << Text;
  const RunResult Syntax =
      exec(NEVERD_TEST_CLANG,
           {"--target=x86_64-w64-mingw32", Sysroot, "-fms-extensions",
            "-fsyntax-only", "-w", CFile.string()});
  EXPECT_TRUE(Syntax.ok()) << Syntax.err;
}

TEST_F(NativePointerRelocationBoundary, AnI386X87ValueConvertsAtEitherSize) {
  // An x87 value's bits travel in an unsigned _BitInt(80) and compute as a
  // long double, which i386 MinGW gives 16 and 12 bytes: no
  // __builtin_bit_cast converts between them there.  They convert through
  // a union where the value is used, with no helper function.
  if (!exec("i686-w64-mingw32-gcc", {"--version"}).ok())
    GTEST_SKIP() << "needs the i686 MinGW compiler";
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "compiling the program's C needs Clang's GNU driver";
  std::string Sysroot;
  ASSERT_TRUE(mingwSysroot(Sysroot, "i686-w64-mingw32-gcc"));
  const fs::path Source = tmpFile("x87_value.c");
  {
    std::ofstream Out(Source);
    ASSERT_TRUE(Out);
    Out << "__attribute__((noinline)) long double twice(const long double "
           "*p) {\n"
           "  return *p * 2;\n"
           "}\n"
           "__attribute__((noinline)) void store(long double *p, long double "
           "v) {\n"
           "  *p = v + 1;\n"
           "}\n"
           "int main(int argc, char **argv) {\n"
           "  long double x = argc, y;\n"
           "  store(&y, twice(&x));\n"
           "  return (int)y;\n"
           "}\n";
  }
  const fs::path Program = tmpFile("x87_value.exe");
  const RunResult Built = exec(
      "i686-w64-mingw32-gcc", {"-O2", "-o", Program.string(), Source.string()});
  ASSERT_TRUE(Built.ok()) << Built.err;
  const fs::path CFile = tmpFile("x87_value_decompiled.c");
  const RunResult C =
      exec(ndBin(), {"decompile", "-o", CFile.string(), Program.string()});
  ASSERT_TRUE(C.ok()) << C.err;
  std::ifstream Input(CFile);
  const std::string Text((std::istreambuf_iterator<char>(Input)), {});
  EXPECT_NE(Text.find("}).value"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("__builtin_bit_cast(long double"), std::string::npos)
      << Text;
  EXPECT_EQ(Text.find("__builtin_bit_cast(unsigned _BitInt(80)"),
            std::string::npos)
      << Text;
  EXPECT_EQ(Text.find("neverd_x87_value"), std::string::npos) << Text;
  const RunResult Syntax =
      exec(NEVERD_TEST_CLANG,
           {"--target=i686-w64-mingw32", Sysroot, "-fms-extensions",
            "-fsyntax-only", "-w", CFile.string()});
  EXPECT_TRUE(Syntax.ok()) << Syntax.err;
}

TEST_F(NativePointerRelocationBoundary,
       AnUnprototypedPointerResultConvertsToAnInteger) {
  // The program's debug information gives GetProcAddress its FARPROC, a
  // pointer to an unprototyped function, which C spells but HighC's own
  // types do not. The local that takes the address and an integer as well
  // took the call's result unconverted.
  if (!exec("x86_64-w64-mingw32-gcc", {"--version"}).ok())
    GTEST_SKIP() << "needs the MinGW compiler and headers";
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "compiling the program's C needs Clang's GNU driver";
  std::string Sysroot;
  ASSERT_TRUE(mingwSysroot(Sysroot));
  const fs::path Source = tmpFile("proc_address.c");
  const fs::path Exe = tmpFile("proc_address.exe");
  {
    std::ofstream OS(Source);
    ASSERT_TRUE(OS) << Source;
    OS << R"c(#include <windows.h>
typedef int(__cdecl *rand_fn)(unsigned int *);
static int __cdecl own_rand(unsigned int *v) { *v = 4; return 0; }
static UINT_PTR chosen;
__declspec(noinline) int pick(unsigned int *v) {
  FARPROC p = GetProcAddress(GetModuleHandleW(L"msvcrt.dll"), "rand_s");
  if (p) {
    chosen = (UINT_PTR)p;
    return ((rand_fn)p)(v);
  }
  chosen = (UINT_PTR)own_rand;
  return own_rand(v);
}
int main(void) { unsigned int v; return pick(&v); }
)c";
  }
  const RunResult Built =
      exec("x86_64-w64-mingw32-gcc", {"-O2", "-g", "-Wl,--no-insert-timestamp",
                                      Source.string(), "-o", Exe.string()});
  ASSERT_TRUE(Built.ok()) << Built.err;
  const fs::path CFile = tmpFile("proc_address_decompiled.c");
  const RunResult C =
      exec(ndBin(), {"decompile", "-o", CFile.string(), Exe.string()});
  ASSERT_TRUE(C.ok()) << C.err;
  std::ifstream Input(CFile);
  const std::string Text((std::istreambuf_iterator<char>(Input)), {});
  EXPECT_NE(Text.find("(uintptr_t)(GetProcAddress("), std::string::npos)
      << Text;
  const RunResult Syntax =
      exec(NEVERD_TEST_CLANG,
           {"--target=x86_64-w64-mingw32", Sysroot, "-fms-extensions",
            "-fsyntax-only", "-w", CFile.string()});
  EXPECT_TRUE(Syntax.ok()) << Syntax.err;
}

TEST_F(NativePointerRelocationBoundary,
       CRTPrototypesAgreeWithTheirOwningHeaders) {
  if (!exec("x86_64-w64-mingw32-gcc", {"--version"}).ok())
    GTEST_SKIP() << "needs the MinGW compiler and headers";
  for (const char *Name :
       {"_set_invalid_parameter_handler", "__stdio_common_vfprintf",
        "__stdio_common_vsprintf", "__stdio_common_vsprintf_s",
        "__stdio_common_vsnprintf_s", "__stdio_common_vfscanf",
        "__stdio_common_vsscanf"}) {
    SCOPED_TRACE(Name);
    const auto *Prototype = libc::libcPrototype(Name, BinaryFormat::COFF);
    ASSERT_NE(Prototype, nullptr);
    ASSERT_FALSE(Prototype->Header.empty());
    const auto Source = tmpFile("crt_prototype.c");
    {
      std::ofstream Out(Source);
      ASSERT_TRUE(Out);
      Out << "#include <stdint.h>\n#include <" << Prototype->Header
          << ">\ntypedef " << Prototype->Return << " (*expected)(";
      for (unsigned I = 0; I < Prototype->ParamCount; ++I) {
        if (I)
          Out << ", ";
        Out << Prototype->Params[I];
      }
      // The real header supplies the independent declaration, including
      // its calling convention and nominal callback/locale pointer types.
      Out << ");\n_Static_assert(__builtin_types_compatible_p(__typeof__(&"
          << Name << "), expected), \"CRT prototype\");\n";
    }
    const auto Syntax = exec("x86_64-w64-mingw32-gcc",
                             {"-std=c11", "-fsyntax-only", "-Werror", "-D_UCRT",
                              "-D__MSVCRT_VERSION__=0xE00", Source.string()});
    EXPECT_TRUE(Syntax.ok()) << Syntax.err;
  }
}

TEST_F(NativePointerRelocationBoundary,
       CRTHeaderRecordReuseChecksTheActualRuntimeLayout) {
  if (!hasCrossTargetClang() ||
      !exec("x86_64-w64-mingw32-gcc", {"--version"}).ok())
    GTEST_SKIP() << "needs Clang and the MinGW headers";
  std::string Sysroot;
  ASSERT_TRUE(mingwSysroot(Sysroot));
  for (unsigned Variant = 0; Variant != 3; ++Variant) {
    SCOPED_TRACE(Variant);
    const bool UCRT = Variant == 1;
    types::TypeLibrary Library(types::DataModel::LLP64);
    std::string Declaration =
        UCRT ? "struct _iobuf { void *_Placeholder; };"
             : "struct _iobuf { char *_ptr; int _cnt; char *_base; "
               "int _flag, _file, _charbuf, _bufsiz; char *_tmpfname; };";
    if (Variant == 2)
      Declaration.replace(Declaration.find("char *_ptr"),
                          std::string("char *_ptr").size(),
                          "unsigned long long _ptr");
    ASSERT_TRUE(types::parseCTypes(Declaration, Library).ok());
    types::RenderOptions Options;
    Options.Asserts = true;
    Options.Spelling = types::BuiltinSpelling::Portable;
    const auto Rendered =
        types::renderEmbeddedC(Library, {Library.find("_iobuf")}, Options);
    const auto Source = tmpFile(UCRT ? "ucrt_record.c" : "msvcrt_record.c");
    {
      std::ofstream Out(Source);
      ASSERT_TRUE(Out);
      Out << "#include <stdio.h>\n"
          << Rendered.Text << "\nstruct _iobuf object;\n";
    }
    // A UCRT-configured MinGW installation redefines _UCRT from its default
    // __MSVCRT_VERSION__. Select both parts of the header contract explicitly.
    for (const bool HeaderUCRT : {false, true}) {
      SCOPED_TRACE(HeaderUCRT);
      const auto Syntax =
          exec(NEVERD_TEST_CLANG,
               {"--target=x86_64-w64-mingw32", Sysroot, "-fsyntax-only",
                HeaderUCRT ? "-D_UCRT" : "-U_UCRT",
                HeaderUCRT ? "-D__MSVCRT_VERSION__=0xE00"
                           : "-D__MSVCRT_VERSION__=0x700",
                Source.string()});
      if (HeaderUCRT == UCRT && Variant != 2)
        EXPECT_TRUE(Syntax.ok()) << Syntax.err;
      else {
        EXPECT_FALSE(Syntax.ok());
        EXPECT_EQ(Syntax.err.find("redefinition"), std::string::npos)
            << Syntax.err;
        EXPECT_NE(Syntax.err.find("static assertion failed"), std::string::npos)
            << Syntax.err;
      }
    }
  }
}

TEST_F(NativePointerRelocationBoundary,
       ALinkedELFsLoadSegmentsKeepTheirNamesAndRelroIsTheAddresss) {
  // A linked program's load segment holds many sections.  It keeps its
  // LOAD_n name, where it took the name of the last section in it (nc's
  // code was `.fini`), and whether bytes are read-only once relocated is
  // theirs: relocated constants and what PT_GNU_RELRO covers are, the
  // `.data` beside them in the same writable segment is not.
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "links an x86-64 Linux program with the host linker";
#else
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "needs Clang";
  const fs::path Source = tmpFile("relro_names.s");
  const fs::path Program = tmpFile("relro_names");
  {
    std::ofstream OS(Source);
    ASSERT_TRUE(OS) << Source;
    OS << R"(
.text
.globl neverd_test_start
neverd_test_start:
  mov table(%rip), %rax
  mov counter(%rip), %rax
  ret
.section .data.rel.ro,"aw",@progbits
.p2align 3
table:
  .quad neverd_test_start
.data
.p2align 3
counter:
  .quad 0
)";
  }
  for (bool Relro : {false, true}) {
    SCOPED_TRACE(Relro);
    const auto Linked =
        exec(NEVERD_TEST_CLANG,
             {"-nostdlib", "-pie", "-Wl,-e,neverd_test_start",
              Relro ? "-Wl,-z,relro" : "-Wl,-z,norelro", "-Wl,-z,now",
              Source.string(), "-o", Program.string()});
    ASSERT_EQ(Linked.exitCode, 0) << Linked.err;
    auto Img = loadBinary(Program);
    ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
    ASSERT_GE(Img->Segments.size(), 2u);
    for (const Segment &Seg : Img->Segments)
      EXPECT_TRUE(llvm::StringRef(Seg.Name).starts_with(kLoadSegmentPrefix))
          << Seg.Name;
    const auto section = [&](llvm::StringRef Name) -> const Section * {
      for (const Section &Sec : Img->Sections)
        if (Sec.Name == Name)
          return &Sec;
      return nullptr;
    };
    const Section *Table = section(".data.rel.ro");
    const Section *Dynamic = section(".dynamic");
    const Section *Data = section(".data");
    ASSERT_TRUE(Table && Dynamic && Data);
    // The relocated constants and the dynamic table share the writable
    // segment of .data.
    ASSERT_EQ(Img->getSegmentFor(Table->VA), Img->getSegmentFor(Data->VA));
    ASSERT_TRUE(Img->getSegmentFor(Data->VA)->isWritable());
    EXPECT_EQ(Img->readOnlyAfterRelocations(Table->VA, 8), Relro);
    EXPECT_EQ(isRuntimeWritableAddress(*Img, Table->VA), !Relro);
    EXPECT_EQ(Img->readOnlyAfterRelocations(Dynamic->VA, 8), Relro);
    EXPECT_FALSE(Img->readOnlyAfterRelocations(Data->VA, 8));
    EXPECT_TRUE(Img->readOnlyAfterRelocations(Img->Entry, 1));
  }
#endif
}

TEST_F(NativePointerRelocationBoundary,
       RelroWithoutACompleteProtectedPageRetainsNativeWrites) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "executes a public x86-64 Linux loader fixture";
#else
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "needs Clang";
  const auto Source = tmpFile("relro_tail.c");
  const auto Program = tmpFile("relro_tail");
  std::ofstream(Source)
      << "#include <stdint.h>\n"
         "uint32_t shared_value "
         "__attribute__((section(\".data.rel.ro\")))=17;\n"
         "__attribute__((noinline)) uint32_t read_value(void) {\n"
         "  return shared_value;\n}\n"
         "int main(void) { shared_value=43; return read_value()!=43; }\n";
  const auto Built =
      exec(NEVERD_TEST_CLANG,
           {"-O2", "-fno-pie", "-no-pie", "-Wl,-z,relro", "-Wl,-z,now",
            Source.string(), "-o", Program.string()});
  ASSERT_TRUE(Built.ok()) << Built.err;
  auto Full = loadBinary(Program);
  ASSERT_TRUE(static_cast<bool>(Full)) << llvm::toString(Full.takeError());
  const auto Symbol =
      std::find_if(Full->Symbols.begin(), Full->Symbols.end(),
                   [](const auto &S) { return S.Name == "shared_value"; });
  ASSERT_NE(Symbol, Full->Symbols.end());
  const va_t Address = Symbol->Addr;
  EXPECT_TRUE(Full->readOnlyAfterRelocations(Address, 4));
  std::ifstream Input(Program, std::ios::binary);
  ASSERT_TRUE(Input);
  std::vector<uint8_t> Bytes((std::istreambuf_iterator<char>(Input)),
                             std::istreambuf_iterator<char>());
  Input.close();
  ELFHeaderInfo Header;
  ASSERT_TRUE(validateELFHeaderTables(Bytes.data(), Bytes.size(), Header));
  unsigned Changed = 0;
  for (unsigned I = 0; I < Header.PhNum; ++I) {
    auto *At = Bytes.data() + Header.PhOff + uint64_t(I) * Header.PhEntSize;
    auto Fields = readELFPhdr(At, Header.Is64);
    if (Fields.Type != llvm::ELF::PT_GNU_RELRO)
      continue;
    ASSERT_GT(Fields.MemSz, 0u);
    ASSERT_GT(Fields.FileSz, 0u);
    ASSERT_EQ((Fields.VAddr + Fields.MemSz) % kPageSize4K, 0u);
    --Fields.MemSz;
    --Fields.FileSz;
    writeELFPhdr(At, Header.Is64, Fields);
    ++Changed;
  }
  ASSERT_EQ(Changed, 1u);
  const auto PartialProgram = tmpFile("relro_partial");
  ASSERT_TRUE(fs::copy_file(Program, PartialProgram));
  {
    std::ofstream Output(PartialProgram, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(Output);
    Output.write(reinterpret_cast<const char *>(Bytes.data()), Bytes.size());
  }
  // The native loader accepts this image and leaves the partial tail writable.
  EXPECT_TRUE(exec(PartialProgram.string(), {}).ok());
  auto Partial = loadBinary(PartialProgram);
  ASSERT_TRUE(static_cast<bool>(Partial))
      << llvm::toString(Partial.takeError());
  EXPECT_FALSE(Partial->readOnlyAfterRelocations(Address, 4));
  EXPECT_TRUE(isRuntimeWritableAddress(*Partial, Address));

  const auto StaticSource = tmpFile("static_relro.s");
  const auto StaticProgram = tmpFile("static_relro");
  std::ofstream(StaticSource) << R"asm(
.text
.globl _start, read_value
.type read_value,@function
read_value:
  mov shared_value(%rip), %eax
  ret
.size read_value, .-read_value
_start:
  movl $43, shared_value(%rip)
  call read_value
  xor %edi,%edi
  cmp $43,%eax
  setne %dil
  mov $60,%eax
  syscall
.section .data.rel.ro,"aw",@progbits
.globl shared_value
.type shared_value,@object
shared_value: .long 17
.size shared_value, 4
.section .note.GNU-stack,"",@progbits
)asm";
  const auto StaticBuilt = exec(
      NEVERD_TEST_CLANG, {"-nostdlib", "-static", "-Wl,-z,relro",
                          StaticSource.string(), "-o", StaticProgram.string()});
  ASSERT_TRUE(StaticBuilt.ok()) << StaticBuilt.err;
  EXPECT_TRUE(exec(StaticProgram.string(), {}).ok());
  auto Static = loadBinary(StaticProgram);
  ASSERT_TRUE(static_cast<bool>(Static)) << llvm::toString(Static.takeError());
  ASSERT_TRUE(Static->ELFMetadata);
  EXPECT_TRUE(Static->ELFMetadata->Interpreter.empty());
  ASSERT_TRUE(std::any_of(
      Static->ELFMetadata->ProgramHeaders.begin(),
      Static->ELFMetadata->ProgramHeaders.end(),
      [](const auto &PH) { return PH.Type == llvm::ELF::PT_GNU_RELRO; }));
  const auto StaticSymbol =
      std::find_if(Static->Symbols.begin(), Static->Symbols.end(),
                   [](const auto &S) { return S.Name == "shared_value"; });
  ASSERT_NE(StaticSymbol, Static->Symbols.end());
  EXPECT_FALSE(Static->readOnlyAfterRelocations(StaticSymbol->Addr, 4));
  EXPECT_TRUE(isRuntimeWritableAddress(*Static, StaticSymbol->Addr));
#endif
}

} // namespace

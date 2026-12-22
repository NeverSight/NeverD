//===- RecordCallContractTests.cpp - Header-declared record calls --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Compile linked ELF/PE import fixtures, then execute both C emitters against
/// independent host providers that observe arguments and hidden result writes.
///
//===----------------------------------------------------------------------===//

#include "../../../lib/backend/c/CRecordCall.h"
#include "../../../lib/backend/c/HeaderPrototype.h"
#include "../../HostCompiler.h"
#include "LocalTypesDebugContext.h"
#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/llvm/LLVMCallContract.h"
#include "neverd/backend/llvm/LLVMFloatingCall.h"
#include "neverd/debug/UserPrototype.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/libc/LibCFloatingArguments.h"
#include "neverd/libc/LibCRecordArguments.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/Loader.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/types/TypeParse.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"

#include <bit>
#include <fstream>
#include <stdexcept>
#include <utility>

using namespace neverd;

namespace {
class EmptyDebug final : public DebugContext {
public:
  std::optional<FunctionSym> resolveFunction(va_t) const override { return {}; }
  std::optional<VariableSym> resolveVariable(va_t, int64_t) const override {
    return {};
  }
  std::optional<TypeSym> resolveType(uint64_t) const override { return {}; }
  std::optional<SourceLoc> sourceLocation(va_t) const override { return {}; }
  std::vector<FunctionSym> allFunctions() const override { return {}; }
  bool hasInfo() const override { return false; }
};

TEST(RecordCallContract, HeaderRecordsUseTheirTargetsMachinePositions) {
  struct Target {
    types::HeaderLibrary Header;
    Arch Architecture;
    BinaryFormat Format;
    libc::LibCVariant Variant;
  };
  for (const auto &Target :
       {Target{types::HeaderLibrary::LinuxX64, Arch::X64, BinaryFormat::ELF,
               libc::LibCVariant::GNU},
        Target{types::HeaderLibrary::LinuxX86, Arch::X86, BinaryFormat::ELF,
               libc::LibCVariant::GNU},
        Target{types::HeaderLibrary::LinuxARM64, Arch::AArch64,
               BinaryFormat::ELF, libc::LibCVariant::GNU},
        Target{types::HeaderLibrary::MuslX64, Arch::X64, BinaryFormat::ELF,
               libc::LibCVariant::Musl},
        Target{types::HeaderLibrary::MacOSX64, Arch::X64, BinaryFormat::MachO,
               libc::LibCVariant::Darwin}}) {
    SCOPED_TRACE(types::headerLibraryName(Target.Header).str());
    const auto *Header = types::headerLibrary(Target.Header);
    ASSERT_NE(Header, nullptr);
    auto Types = std::make_shared<types::TypeLibrary>(Header->dataModel());
    Types->setRecordABI(Header->recordABI());
    types::mergeHeaderTypes(*Types, *Header);
    EmptyDebug Empty;
    sdk::LocalTypesDebugContext Debug(Empty, Types, {}, nullptr,
                                      {Target.Header});
    const auto Search = Debug.resolvePrototype("hsearch");
    ASSERT_TRUE(Search);
    const auto Entry = libc::recordCallArguments(*Search, Target.Architecture,
                                                 Target.Format, Target.Variant);
    ASSERT_TRUE(Entry);
    EXPECT_EQ(Entry->Positions, 3u);
    EXPECT_EQ(Entry->Registers, Target.Architecture == Arch::X86 ? 0u : 3u);
    EXPECT_EQ(Entry->Parameters[1].Pieces[0].Argument, 2u);
    if (const auto Cookie = Debug.resolvePrototype("fopencookie")) {
      const auto Layout = libc::recordCallArguments(
          *Cookie, Target.Architecture, Target.Format, Target.Variant);
      ASSERT_TRUE(Layout);
      const bool I386 = Target.Architecture == Arch::X86;
      const bool Indirect = Target.Architecture == Arch::AArch64;
      EXPECT_EQ(Layout->Positions, I386 ? 6u : Indirect ? 3u : 10u);
      EXPECT_EQ(Layout->Registers, I386 ? 0u : Indirect ? 3u : 2u);
      EXPECT_EQ(Layout->Parameters[2].Indirect, Indirect);
    }
  }
}

TEST(RecordCallContract, LLVMOperandsKeepPhysicalStackPieceLocations) {
  const auto *Header = types::headerLibrary(types::HeaderLibrary::LinuxX64);
  ASSERT_NE(Header, nullptr);
  auto Types = std::make_shared<types::TypeLibrary>(Header->dataModel());
  types::mergeHeaderTypes(*Types, *Header);
  EmptyDebug Empty;
  sdk::LocalTypesDebugContext Debug(Empty, Types, {}, nullptr,
                                    {types::HeaderLibrary::LinuxX64});
  const auto Cookie = Debug.resolvePrototype("fopencookie");
  ASSERT_TRUE(Cookie);
  const auto Layout = libc::recordCallArguments(
      *Cookie, Arch::X64, BinaryFormat::ELF, libc::LibCVariant::GNU);
  ASSERT_TRUE(Layout);
  ASSERT_EQ(Layout->Positions, 10u);
  for (unsigned Variant = 0; Variant != 10; ++Variant) {
    SCOPED_TRACE(Variant);
    llvm::LLVMContext Context;
    llvm::Module Module("record-call", Context);
    llvm::IRBuilder<> Builder(Context);
    const unsigned Registers = Variant == 2 || Variant == 8 ? 6 : 2;
    std::vector<llvm::Value *> Values;
    std::vector<llvm::Type *> Types;
    for (unsigned I = 0; I != Registers + 4; ++I) {
      auto *Type = Variant == 6 && I == Registers ? Builder.getInt32Ty()
                                                  : Builder.getInt64Ty();
      Values.push_back(llvm::ConstantInt::get(Type, 0x100 + I));
      Types.push_back(Type);
    }
    auto *Caller = llvm::Function::Create(
        llvm::FunctionType::get(Builder.getVoidTy(), false),
        llvm::GlobalValue::ExternalLinkage, "caller", Module);
    Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Caller));
    auto *Callee = llvm::Function::Create(
        llvm::FunctionType::get(Builder.getInt64Ty(), Types, false),
        llvm::GlobalValue::ExternalLinkage, "fopencookie", Module);
    auto *Call = Builder.CreateCall(Callee, Values);
    Builder.CreateRetVoid();
    std::vector<int64_t> Offsets = {0, 8, 16, 24};
    if (Variant == 1)
      Offsets = {16, 0, 24, 8};
    else if (Variant == 3)
      Offsets = {0, 8, 24, 32};
    else if (Variant == 4)
      Offsets = {0, 8, 8, 24};
    if (Variant < 8)
      setLLVMArgumentBanks(*Call, Registers, Variant == 7 ? 1 : 0, Offsets,
                           Variant == 5 ? 4 : 8);
    const auto Bound = bindLLVMIntegerCallArguments(*Call, *Layout, Arch::X64,
                                                    BinaryFormat::ELF);
    const bool Complete = Variant < 3 || Variant == 8;
    ASSERT_EQ(bool(Bound), Complete);
    if (!Complete)
      continue;
    EXPECT_EQ(Bound->Positions, Values.size());
    ASSERT_EQ(Bound->Parameters.size(), 3u);
    EXPECT_EQ(Bound->Parameters[0].Pieces[0].Argument, 0u);
    EXPECT_EQ(Bound->Parameters[1].Pieces[0].Argument, 1u);
    ASSERT_EQ(Bound->Parameters[2].Pieces.size(), 4u);
    const unsigned Reordered[] = {1, 3, 0, 2};
    for (unsigned I = 0; I != 4; ++I) {
      const auto &Piece = Bound->Parameters[2].Pieces[I];
      const unsigned Index = Registers + (Variant == 1 ? Reordered[I] : I);
      EXPECT_EQ(Piece.Offset, I * 8);
      EXPECT_EQ(Piece.Bytes, 8u);
      EXPECT_EQ(
          llvm::cast<llvm::ConstantInt>(Call->getArgOperand(Piece.Argument))
              ->getZExtValue(),
          0x100 + Index);
    }
  }
}

TEST(RecordCallContract, MIPSRecordSlicesRequireWholeGPRsAndExactStackSlots) {
  auto Record = NdType::makeStruct(
      {NdType::makeArray(NdType::makeInt(1, false), 10, 10)});
  ASSERT_TRUE(Record);
  Record->Passing = NdRecordPassing::ByValue;
  std::vector<TypeRef> Parameters(7, NdType::makeInt(8, false));
  Parameters.insert(Parameters.end(), {Record, NdType::makeInt(8, false)});
  for (Arch A :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    const auto Layout = integerCallArguments(A, BinaryFormat::ELF,
                                             NdType::makeInt(8), Parameters);
    ASSERT_TRUE(Layout);
    for (unsigned Variant = 0; Variant != 9; ++Variant) {
      SCOPED_TRACE(::testing::Message() << unsigned(A) << ':' << Variant);
      llvm::LLVMContext Context;
      llvm::Module Module("mips-record-call", Context);
      llvm::IRBuilder<> Builder(Context);
      std::vector<llvm::Type *> Types;
      std::vector<llvm::Value *> Values;
      const unsigned Count = Variant == 5 ? 9 : 10;
      for (unsigned I = 0; I != Count; ++I) {
        auto *Type = (Variant == 3 && I == 7) || (Variant == 4 && I == 8)
                         ? Builder.getInt32Ty()
                         : Builder.getInt64Ty();
        Types.push_back(Type);
        Values.push_back(
            llvm::ConstantInt::get(Type, 0x94716315f1e2d3c4ULL + I));
      }
      auto *Caller = llvm::Function::Create(
          llvm::FunctionType::get(Builder.getVoidTy(), false),
          llvm::GlobalValue::ExternalLinkage, "caller", Module);
      Builder.SetInsertPoint(
          llvm::BasicBlock::Create(Context, "entry", Caller));
      auto *Callee = llvm::Function::Create(
          llvm::FunctionType::get(Builder.getInt64Ty(), Types, false),
          llvm::GlobalValue::ExternalLinkage, "callee", Module);
      auto *Call = Builder.CreateCall(Callee, Values);
      Builder.CreateRetVoid();
      if (Variant && Variant != 3 && Variant != 5) {
        const std::vector<int64_t> Offsets =
            Variant == 2   ? std::vector<int64_t>{8, 0}
            : Variant == 6 ? std::vector<int64_t>{0, 0}
                           : std::vector<int64_t>{0, 8};
        setLLVMArgumentBanks(*Call, 8, Variant == 8 ? 1 : 0, Offsets,
                             Variant == 7 ? 4 : 8);
      }
      const auto Bound =
          bindLLVMIntegerCallArguments(*Call, *Layout, A, BinaryFormat::ELF);
      ASSERT_EQ(bool(Bound), Variant < 3);
      if (!Bound)
        continue;
      ASSERT_EQ(Bound->Parameters[7].Pieces.size(), 2u);
      const auto &Tail = Bound->Parameters[7].Pieces[1];
      EXPECT_EQ(Tail.Argument, Variant == 2 ? 9 : 8);
      EXPECT_EQ(Tail.Bytes, 2);
      EXPECT_EQ(Tail.CarrierBytes, 8);
      EXPECT_EQ(Tail.BitOffset, archLittleEndian(A) ? 0 : 48);
    }
  }
}

const char *Original = R"(
#define _GNU_SOURCE 1
#include <stdio.h>
#include <stdint.h>
#include <search.h>
#include <arpa/inet.h>
uintptr_t probe_cookie(void) {
  cookie_io_functions_t io = {
    (cookie_read_function_t *)(uintptr_t)0x1111222233334444ULL,
    (cookie_write_function_t *)(uintptr_t)0x5555666677778888ULL,
    (cookie_seek_function_t *)(uintptr_t)0x9999AAAABBBBCCCCULL,
    (cookie_close_function_t *)(uintptr_t)0xDDDDEEEEFFFF0000ULL
  };
  return (uintptr_t)fopencookie((void *)(uintptr_t)0x1122334455667788ULL,
                              (char *)(uintptr_t)0x13579BDF2468ACE0ULL, io);
}
int probe_entry(void) {
  ENTRY item = {(char *)(uintptr_t)0x1021324354657687ULL,
                (void *)(uintptr_t)0x98A9BACBDCEDFE0FULL};
  return hsearch_r(item, ENTER, (ENTRY **)(uintptr_t)0x8877665544332211ULL,
                   (struct hsearch_data *)(uintptr_t)0x1020304050607080ULL);
}
uintptr_t probe_search(void) {
  ENTRY item = {(char *)(uintptr_t)0x1234567890ABCDEFULL,
                (void *)(uintptr_t)0xFEDCBA0987654321ULL};
  return (uintptr_t)hsearch(item, FIND);
}
uintptr_t probe_inet(void) {
  struct in_addr address = {0x89ABCDEF};
  return (uintptr_t)inet_ntoa(address);
}
)";

// No supplied pointer is dereferenced or called. Every bit, including high
// pointer bits, the action, and the pointers after ENTRY are observable.
const char *Provider = R"(
#include <stdio.h>
#include <stdint.h>
#include <search.h>
#include <arpa/inet.h>
FILE *fopencookie(void *cookie, const char *mode, cookie_io_functions_t io) {
  return (uintptr_t)cookie == 0x1122334455667788ULL &&
         (uintptr_t)mode == 0x13579BDF2468ACE0ULL &&
         (uintptr_t)io.read == 0x1111222233334444ULL &&
         (uintptr_t)io.write == 0x5555666677778888ULL &&
         (uintptr_t)io.seek == 0x9999AAAABBBBCCCCULL &&
         (uintptr_t)io.close == 0xDDDDEEEEFFFF0000ULL
             ? (FILE *)(uintptr_t)0x12345678 : 0;
}
int hsearch_r(ENTRY item, ACTION action, ENTRY **out, struct hsearch_data *table) {
  return (uintptr_t)item.key == 0x1021324354657687ULL &&
         (uintptr_t)item.data == 0x98A9BACBDCEDFE0FULL && action == ENTER &&
         (uintptr_t)out == 0x8877665544332211ULL &&
         (uintptr_t)table == 0x1020304050607080ULL ? 37 : 0;
}
ENTRY *hsearch(ENTRY item, ACTION action) {
  return (uintptr_t)item.key == 0x1234567890ABCDEFULL &&
         (uintptr_t)item.data == 0xFEDCBA0987654321ULL && action == FIND
             ? (ENTRY *)(uintptr_t)0x23456789 : 0;
}
char *inet_ntoa(struct in_addr address) {
  return address.s_addr == 0x89ABCDEF ? (char *)(uintptr_t)0x3456789A : 0;
}
int main(void) {
  return (uintptr_t)probe_cookie() == 0x12345678 && probe_entry() == 37 &&
         (uintptr_t)probe_search() == 0x23456789 &&
         (uintptr_t)probe_inet() == 0x3456789A ? 0 : 1;
}
)";

void write(const std::string &Path, const std::string &Text) {
  std::ofstream Stream(Path);
  ASSERT_TRUE(Stream.good());
  Stream << Text;
}

bool execute(llvm::StringRef Program, std::vector<llvm::StringRef> Arguments,
             const std::string &ErrorPath) {
  const std::optional<llvm::StringRef> Redirects[] = {std::nullopt,
                                                      std::nullopt, ErrorPath};
  std::string Error;
  const int Status = llvm::sys::ExecuteAndWait(Program, Arguments, std::nullopt,
                                               Redirects, 60, 0, &Error);
  if (Status == 0)
    return true;
  const auto Log = llvm::MemoryBuffer::getFile(ErrorPath);
  ADD_FAILURE() << Error << '\n'
                << (Log ? (*Log)->getBuffer().str() : "") << '\n'
                << "exit status " << Status;
  return false;
}

TEST(RecordCallContract, PartialRecordCBridgesPreserveBitsAndEvaluateOnce) {
  // Run the actual shared C bridge on this host's byte order. The separate
  // MIPS GCC/Clang corpus owns execution under each target ABI and endianness.
  // A deliberately narrow uintptr_t catches accidental n32 word truncation.
  const Arch Target = std::endian::native == std::endian::little
                          ? Arch::MIPS64N32EL
                          : Arch::MIPS64N32;
  std::string Source =
      "typedef unsigned int uintptr_t;\n"
      "typedef unsigned long long uint64_t;\n"
      "static uint64_t words[16]; static unsigned counts[16];\n"
      "static uint64_t word(unsigned i) { ++counts[i]; return words[i]; }\n"
      "int main(void) { unsigned char bytes[128];\n"
      "for (unsigned i=0; i<128; ++i) bytes[i]=(unsigned char)(0x91+i*23);\n";
  for (uint16_t Bytes : {3, 5, 6, 7, 9, 10, 13, 15, 16, 17})
    for (unsigned Prefix : {0u, 7u, 8u}) {
      auto Record = NdType::makeStruct(
          {NdType::makeArray(NdType::makeInt(1, false), Bytes, Bytes)});
      ASSERT_TRUE(Record);
      Record->Passing = NdRecordPassing::ByValue;
      std::vector<TypeRef> Types(Prefix, NdType::makeInt(8, false));
      Types.push_back(Record);
      const auto Layout = integerCallArguments(Target, BinaryFormat::ELF,
                                               NdType::makeInt(8), Types);
      ASSERT_TRUE(Layout);
      const auto &Parameter = Layout->Parameters.back();
      const auto Text = c_detail::recordCallArgument(
          "struct R", Parameter, Target,
          [](const IntegerCallArgumentPiece &Piece) {
            return "word(" + std::to_string(Piece.Argument) + ")";
          });
      Source += "{ struct R { unsigned char data[" + std::to_string(Bytes) +
                "]; };\n"
                "for (unsigned i=0; i<16; ++i) counts[i]=0;\n"
                "__builtin_memcpy(words,bytes,sizeof words);\n"
                "struct R value = " +
                Text +
                ";\n"
                "for(unsigned i=0;i<" +
                std::to_string(Bytes) + ";++i) if(value.data[i]!=bytes[" +
                std::to_string(Prefix * 8) +
                "+i]) return 1;\n"
                "for(unsigned i=0;i<16;++i) if(counts[i] != (i >= " +
                std::to_string(Prefix) + " && i < " +
                std::to_string(Prefix + (Bytes + 7) / 8) + ")) return 2; }\n";
    }
  Source += "return 0; }\n";
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(
      llvm::sys::fs::createUniqueDirectory("neverd-record-slices", Directory));
  const auto Cleanup = llvm::make_scope_exit(
      [&] { llvm::sys::fs::remove_directories(Directory); });
  const auto Input = (Directory + "/bridge.c").str();
  const auto Product = (Directory + "/bridge").str();
  const auto Errors = (Directory + "/errors.txt").str();
  write(Input, Source);
  const std::string Compiler = NEVERD_TEST_CLANG;
  for (const char *Optimization : {"-O0", "-O2"}) {
    SCOPED_TRACE(Optimization);
    ASSERT_TRUE(execute(
        Compiler, {Compiler, "-std=gnu11", Optimization, Input, "-o", Product},
        Errors))
        << Source;
    ASSERT_TRUE(execute(Product, {Product}, Errors)) << Source;
  }
}

TEST(RecordCallContract, LinkedLibCRecordsExecuteThroughBothCEmitters) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "Native glibc x86-64 headers and execution are required";
#else
  const std::string Compiler = NEVERD_TEST_CLANG;
  // Generated C checks each record it names against the host's header. The
  // Linux header library describes a current glibc's FILE.
  if (!neverd::test::compilerAccepts(
          Compiler, "c",
          "#include <stdio.h>\n"
          "unsigned long long written(FILE *F) { return F->_total_written; }\n",
          {"-std=gnu11"}))
    GTEST_SKIP()
        << "this host's glibc headers predate the header library's FILE";
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(
      llvm::sys::fs::createUniqueDirectory("neverd-record-call", Directory));
  const auto Cleanup = llvm::make_scope_exit(
      [&] { llvm::sys::fs::remove_directories(Directory); });
  const std::string Root = Directory.str().str();
  const std::string Input = Root + "/original.c",
                    LibraryPath = Root + "/input.so",
                    Generated = Root + "/generated.c",
                    Oracle = Root + "/oracle.c", Product = Root + "/run",
                    Errors = Root + "/errors.txt";
  write(Input, Original);
  write(Oracle,
        std::string(
            "#define _GNU_SOURCE 1\n#include <stdint.h>\n"
            "uintptr_t probe_cookie(void); int probe_entry(void);\n"
            "uintptr_t probe_search(void); uintptr_t probe_inet(void);\n") +
            Provider);
  const auto *Header = types::headerLibrary(types::HeaderLibrary::LinuxX64);
  ASSERT_NE(Header, nullptr);
  auto Types = std::make_shared<types::TypeLibrary>(Header->dataModel());
  types::mergeHeaderTypes(*Types, *Header);
  for (const char *Optimization : {"-O0", "-O2"}) {
    SCOPED_TRACE(Optimization);
    ASSERT_TRUE(execute(
        Compiler,
        {Compiler, "-std=gnu11", Optimization, Input, Oracle, "-o", Product},
        Errors));
    ASSERT_TRUE(execute(Product, {Product}, Errors));
    std::vector<llvm::StringRef> Link = {
        Compiler,  "-std=gnu11", Optimization,  "-fPIC",
        "-shared", "-nostdlib",  "-fuse-ld=lld"};
    // Real PLT entries may start with a CET landing pad before the slot jump.
    if (llvm::StringRef(Optimization) == "-O2") {
      Link.push_back("-fcf-protection=branch");
      Link.push_back("-Wl,-z,force-ibt");
    }
    Link.insert(Link.end(), {Input, "-o", LibraryPath});
    ASSERT_TRUE(execute(Compiler, Link, Errors));
    auto Reader = Loader::create(LibraryPath);
    ASSERT_TRUE(bool(Reader));
    auto Loaded = Reader->load(LibraryPath);
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    BinaryImage Image = std::move(*Loaded);
    EmptyDebug Empty;
    sdk::LocalTypesDebugContext Debug(Empty, Types, {}, &Image,
                                      {types::HeaderLibrary::LinuxX64});
    for (bool Restricted : {false, true}) {
      SCOPED_TRACE(Restricted ? "selected functions" : "whole module");
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM ? "LLVM-C" : "HighC");
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.LiftMode = LLVM;
        Options.SourceProjection = LLVM;
        if (Restricted) {
          for (const auto &Symbol : Image.Symbols)
            if (llvm::StringRef(Symbol.Name).starts_with("probe_"))
              Options.OnlyFunctionEntries.insert(Symbol.Addr);
          ASSERT_EQ(Options.OnlyFunctionEntries.size(), 4u);
        }
        auto Result = Pipeline().run(Image, Context, Options, &Debug);
        ASSERT_TRUE(Result.Success) << Result.Error;
        EXPECT_FALSE(Result.CallPrototypeArguments.empty());
        EXPECT_TRUE(Result.CallUserPrototypes.empty());
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        COptions.RecordDefinitions = [&](const std::vector<TypeRef> &Records) {
          return Debug.definitions(Records);
        };
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        if (LLVM) {
          ASSERT_TRUE(Result.LlvmModule);
          ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                          &Debug, &Image));
        } else {
          ASSERT_TRUE(
              HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
        }
        // Exercise the HighC PLT entry with the original record ABI. Bind its
        // flat slot alias to the independently compiled provider and route
        // calls to the library name through the emitted entry. A compacted
        // register hole or an unspecified stack word now fails at runtime.
        std::string EntryBinding;
        std::string ProviderFile = Oracle;
        if (!Restricted && !LLVM) {
          for (const auto &F : Result.HighFuncs) {
            const auto *Import = Image.findImportStubAt(F.Entry);
            if (!Import || Import->Name != "fopencookie")
              continue;
            const std::string Entry =
                Import->Name + "_" + llvm::utohexstr(F.Entry);
            const std::string Slot =
                Entry + "_" + llvm::utohexstr(Import->IATAddr);
            ProviderFile = Root + "/slot-provider.c";
            write(ProviderFile,
                  "#define fopencookie " + Slot + "\n#include \"oracle.c\"\n");
            EntryBinding = "-Wl,--defsym=fopencookie=" + Entry;
            break;
          }
          ASSERT_FALSE(EntryBinding.empty());
        }
        write(Generated, Source);
        for (const char *COptimization : {"-O0", "-O2"}) {
          SCOPED_TRACE(COptimization);
          // Other uncalled import slots belong to the image linker.
          std::vector<llvm::StringRef> Args = {
              Compiler,
              "-std=gnu11",
              COptimization,
              "-fsanitize=address,undefined",
              "-Werror=int-conversion",
              "-Werror=incompatible-pointer-types",
              "-ffunction-sections",
              "-fuse-ld=lld",
              "-Wl,--gc-sections"};
          if (!EntryBinding.empty())
            Args.push_back(EntryBinding);
          Args.insert(Args.end(), {Generated, ProviderFile, "-o", Product});
          ASSERT_TRUE(execute(Compiler, Args, Errors)) << Source;
          ASSERT_TRUE(execute(Product, {Product}, Errors)) << Source;
        }
      }
    }
  }
#endif
}

// This original declaration has Microsoft's documented complex record ABI.
// It is also the independent host provider's header: no host _Complex ABI is
// substituted for the two-double Windows record.
constexpr const char *WindowsComplexHeader = R"(
#pragma once
typedef struct _C_double_complex { double _Val[2]; } _Dcomplex;
_Dcomplex cpow(_Dcomplex, _Dcomplex);
)";

class DeclaredHeaderDebug final : public NullDebugContext {
  const sdk::LocalTypesDebugContext &Inner;
  static std::optional<FunctionSym> asHeader(std::optional<FunctionSym> F) {
    if (F && (F->Name == "cpow" || F->Name == "fixture_hfa" ||
              F->Name == "fixture_pair" || F->Name == "fixture_bool_out")) {
      F->PrototypeFromHeader = true;
      F->PrototypeLibrary = "test-windows-header";
    }
    return F;
  }

public:
  explicit DeclaredHeaderDebug(const sdk::LocalTypesDebugContext &Context)
      : Inner(Context) {}
  std::optional<FunctionSym> resolveFunction(va_t Address) const override {
    return asHeader(Inner.resolveFunction(Address));
  }
  std::optional<FunctionSym>
  resolvePrototype(llvm::StringRef Name) const override {
    return asHeader(Inner.resolvePrototype(Name));
  }
};

TEST(RecordCallContract, Win64HeaderValueRecordsUseOneCopyPointerEach) {
  const auto Record = NdType::makeNamedRecord("Packet", 16);
  Record->Passing = NdRecordPassing::ByValue;
  FunctionSym Function;
  Function.Name = "consume";
  Function.PrototypeFromHeader = true;
  Function.ReturnType = NdType::makeInt(4);
  Function.Params = {{"first", Record}, {"second", Record}};
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  Options.RecordDefinitions = [](const auto &) { return CRecordDefinitions{}; };
  const auto Layout = c_library::standaloneIntegerRecord(Function, Options);
  ASSERT_TRUE(Layout);
  ASSERT_EQ(Layout->Parameters.size(), 2u);
  for (unsigned I = 0; I < Layout->Parameters.size(); ++I) {
    const auto &P = Layout->Parameters[I];
    EXPECT_TRUE(P.Indirect);
    ASSERT_EQ(P.Pieces.size(), 1u);
    EXPECT_EQ(P.Pieces.front().Argument, I);
    EXPECT_EQ(P.Pieces.front().Bytes, 8u);
  }
  for (auto Passing : {NdRecordPassing::Unknown, NdRecordPassing::ByReference,
                       NdRecordPassing::Microsoft}) {
    Record->Passing = Passing;
    EXPECT_FALSE(c_library::standaloneIntegerRecord(Function, Options));
  }
}

TEST(RecordCallContract, I386HighCImportsDeclareBooleanOutputPointers) {
  const std::string Header =
      "int __stdcall fixture_bool_out(unsigned short *key, _Bool *value);";
  auto Types = std::make_shared<types::TypeLibrary>(types::DataModel::ILP32);
  Types->setRecordABI(types::RecordABI::Microsoft);
  ASSERT_TRUE(types::parseCTypes(Header, *Types).ok());
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits32;
  Import Imported;
  Imported.Name = "fixture_bool_out";
  Imported.Module = "fixture.dll";
  Imported.IATAddr = 0x2000;
  Image.Imports.push_back(Imported);
  EmptyDebug Empty;
  sdk::LocalTypesDebugContext Local(Empty, Types, {}, &Image);
  DeclaredHeaderDebug Debug(Local);
  HighFunc Probe;
  Probe.Name = "probe";
  Probe.Entry = 0x1000;
  Probe.ReturnType = NdType::makeInt(4);
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = HighExpr::makeCall(
      Imported.Name, Imported.IATAddr,
      {HighExpr::makeConst(0x100, 4), HighExpr::makeConst(0x200, 4)});
  Return.RetVal->Type = Probe.ReturnType;
  Probe.Body.push_back(Return);
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(HighCEmitter().emit({Probe}, Out, Options, &Debug));
  Out.flush();
  source_call_execution_test::checkSyntax(
      Source + "\n" + Header,
      {"--target=i686-pc-windows-msvc", "-ffreestanding", "-std=gnu11"});
}

TEST(RecordCallContract, LocalFloatingDeclarationsRequireCompletePlatformABI) {
  FunctionSym Function;
  Function.Name = "fixture";
  Function.PrototypeLibrary = UserPrototypeLibrary.str();
  Function.ReturnType = NdType::makeFloat(8);
  Function.Params = {{"value", NdType::makeFloat(8)}};
  for (const auto Architecture : {Arch::X86, Arch::X64, Arch::AArch64})
    for (const auto Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      const auto Local =
          libc::floatingCallArguments(Function, Architecture, Format);
      ASSERT_TRUE(Local);
      auto Header = Function;
      Header.PrototypeLibrary = "test-header";
      Header.PrototypeFromHeader = true;
      EXPECT_EQ(Local,
                libc::floatingCallArguments(Header, Architecture, Format));
    }
  auto Record = NdType::makeStruct(
      {NdType::makeFloat(8), NdType::makeFloat(8), NdType::makeFloat(8)});
  Record->Passing = NdRecordPassing::ByValue;
  Function.ReturnType = Record;
  Function.Params = {{"value", Record}};
  // A local declaration may name a different API than the C library table.
  Function.Name = "memcpy";
  for (const auto Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    const auto Check = [&](const FunctionSym &Candidate, bool Accepted) {
      EXPECT_EQ(libc::floatingCallArguments(Candidate, Arch::AArch64, Format)
                    .has_value(),
                Accepted);
      const auto Layout = libc::recordCallArguments(
          Candidate, Arch::AArch64, Format, libc::LibCVariant::GNU);
      EXPECT_EQ(Layout.has_value(), Accepted);
      if (Layout) {
        ASSERT_EQ(Layout->Parameters.size(), 1u);
        EXPECT_EQ(Layout->Parameters[0].Pieces.size(), 3u);
        EXPECT_TRUE(Layout->FloatingResult);
      }
    };
    Check(Function, true);
    auto Unknown = Function;
    Unknown.PrototypeLibrary.clear();
    Check(Unknown, false);
    auto Variadic = Function;
    Variadic.IsVariadic = true;
    Check(Variadic, false);
    auto Foreign = Function;
    Foreign.PlatformConvention = false;
    Check(Foreign, false);
    auto Custom = Function;
    Custom.ParamEntryLocations.emplace_back();
    Check(Custom, false);
    for (const auto Convention :
         {DebugCallConv::Fastcall, DebugCallConv::Thiscall}) {
      auto NonOrdinary = Function;
      NonOrdinary.CallConv = Convention;
      Check(NonOrdinary, false);
    }
  }
}

struct CachedImportFixture {
  BinaryImage Image;
  LowFunc Function;
  std::map<va_t, FloatingCallArguments> Signatures;
  const NdVar Stack = NdVar::reg(a64reg::SP, 8);
  const NdVar Pointer = NdVar::reg(a64reg::X8, 8);
  const NdVar Address = NdVar::reg(a64reg::X19, 8);
  const NdVar Saved = NdVar::reg(a64reg::X20, 8);

  LowOp operation(NdOp Opcode, NdVar Output,
                  std::initializer_list<NdVar> Inputs) const {
    LowOp Op;
    Op.Opcode = Opcode;
    Op.Output = Output;
    for (const auto &Input : Inputs)
      Op.addInput(Input);
    return Op;
  }
  void renumber() {
    for (size_t I = 0; I < Function.Blocks[0].Ops.size(); ++I)
      Function.Blocks[0].Ops[I].Addr = Function.Entry + 4 * I;
  }
  explicit CachedImportFixture(BinaryFormat Format) {
    Image.Arch = Arch::AArch64;
    Image.Format = Format;
    Image.Bits = Bitness::Bits64;
    Import Imported;
    Imported.Name = "fixture_fp";
    Imported.Module = "fixture.dll";
    Imported.IATAddr = 0x2000;
    Image.Imports.push_back(Imported);
    const auto Float = NdType::makeFloat(4);
    const auto Signature =
        floatingCallArguments(Image.Arch, Image.abiFormat(), Float,
                              std::vector<TypeRef>{NdType::makePtr(), Float});
    EXPECT_TRUE(Signature);
    if (Signature)
      Signatures.emplace(0x2000, *Signature);
    Function.Entry = 0x1000;
    LowBlock Block;
    Block.Id = 0;
    Block.StartAddr = Function.Entry;
    Block.Ops = {
        operation(NdOp::INT_SUB, Stack, {Stack, NdVar::scalar(64, 8)}),
        operation(NdOp::LOAD, Pointer, {NdVar::cst(0x2000, 8)}),
        operation(NdOp::INT_ADD, Address, {Stack, NdVar::scalar(32, 8)}),
        operation(NdOp::STORE, {}, {Address, Pointer}),
        operation(NdOp::COPY, Saved, {Pointer}),
        operation(NdOp::INDIR_CALL, NdVar::reg(a64reg::X0, 8), {Pointer}),
        operation(NdOp::LOAD, Pointer, {Address}),
        operation(NdOp::INDIR_CALL, NdVar::reg(a64reg::X0, 8), {Pointer}),
        operation(NdOp::RETURN, {}, {NdVar::reg(a64reg::X30, 8)})};
    Function.Blocks.push_back(std::move(Block));
    renumber();
  }
  ImportedCallSlotFacts facts() const {
    return importedCallSlotFacts(Function, Image, Signatures);
  }
};

TEST(RecordCallContract, FixedImportsPreserveARegisterNotAnArbitraryReload) {
  for (const auto Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    SCOPED_TRACE(int(Format));
    CachedImportFixture F(Format);
    auto &Ops = F.Function.Blocks[0].Ops;
    const auto Facts = [&] {
      return importedCallSlotFacts(F.Function, F.Image, {}, nullptr,
                                   [](va_t VA) { return VA == 0x2000; });
    };
    // An integer ABI alone cannot authorize a private memory reload.
    const auto Reload = Facts();
    EXPECT_EQ(Reload.Calls.size(), 1u);
    EXPECT_TRUE(Reload.Reloads.empty());
    Ops[6] = F.operation(NdOp::COPY, F.Pointer, {F.Saved});
    F.renumber();
    const auto Preserved = Facts();
    ASSERT_EQ(Preserved.Calls.size(), 2u);
    EXPECT_EQ(Preserved.Calls.at({0, 7}), 0x2000u);
    EXPECT_TRUE(Preserved.Reloads.empty());
    // X8, unlike X20, may be overwritten by the first call.
    Ops[6].Inputs[0] = F.Pointer;
    EXPECT_EQ(Facts().Calls.size(), 1u);
    Ops[6].Inputs[0] = F.Saved;
    Ops.insert(Ops.begin() + 6,
               F.operation(NdOp::COPY, NdVar::reg(F.Saved.Offset, 4),
                           {NdVar::scalar(0, 4)}));
    F.renumber();
    EXPECT_EQ(Facts().Calls.size(), 1u);
    EXPECT_TRUE(importedCallSlotFacts(F.Function, F.Image, {}).Calls.empty());
  }
}

TEST(RecordCallContract, SparseStackInputDoesNotPromoteTheCallersRegisters) {
  // A leaf reads the ninth word and possibly the first. The caller supplies x
  // and x+89, not its own incoming registers in between. The two SysV stack
  // positions before the ninth word have no stores either.
  enum class Leaf { Named, Exported, InlineUnwind, ReadsMissing };
  auto Check = [](Arch A, size_t Split, std::vector<uint8_t> Bytes,
                  Leaf Kind = Leaf::Named) {
    SCOPED_TRACE(static_cast<int>(A));
    SCOPED_TRACE(static_cast<int>(Kind));
    BinaryImage Image;
    Image.Arch = A;
    Image.Format =
        Kind == Leaf::Exported ? BinaryFormat::COFF : BinaryFormat::ELF;
    Image.Bits = A == Arch::ARM ? Bitness::Bits32 : Bitness::Bits64;
    Image.Base = 0x1000;
    Image.Entry = Image.Base + Split;
    Segment Code;
    Code.VA = Image.Base;
    Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Code.Data = std::move(Bytes);
    Code.Size = Code.FileSz = Code.Data.size();
    auto Read = Symbol::makeFunc(Image.Base, Split);
    Read.Name = "observe";
    auto Send = Symbol::makeFunc(Image.Entry, Code.Size - Split);
    Send.Name = "fixture";
    Image.Symbols = {Send};
    if (Kind == Leaf::Exported) {
      // No typed symbol or unwind entry: it is a direct call into .text.
      Section Text;
      Text.Name = ".text";
      Text.VA = Code.VA;
      Text.Flags = Code.Flags;
      Text.Size = Text.FileSz = Code.Size;
      Image.Sections.push_back(Text);
      Image.Exports.push_back({"observe", 1, Image.Base});
    } else {
      Image.Symbols.push_back(Read);
    }
    if (Kind == Leaf::InlineUnwind) {
      // .ARM.exidx with just FINISH opcodes names the standard personality
      // even for a leaf with no frame and no local exception handling.
      ARMEHABIInfo Index;
      Index.Kind = ARMEHABIEntryKind::InlineCompact;
      Index.IndexWord = 0x80B0B0B0;
      Index.PersonalityIndex = 0;
      ExceptionFunction EH;
      EH.CodeRange = {Image.Base, Image.Entry};
      EH.Encoding = ExceptionEncoding::ARMEHABIInline;
      EH.Personality = ExceptionPersonality::AeabiUnwindCppPr0;
      EH.PersonalityName = getExceptionPersonalityName(EH.Personality);
      EH.ARMEHABI = std::move(Index);
      Image.ExceptionMetadata.Functions.push_back(std::move(EH));
      Image.ExceptionMetadata.rebuildIndex();
    }
    Image.Segments.push_back(std::move(Code));
    if (Kind == Leaf::Exported) {
      EXPECT_TRUE(Image.isFunctionEntryCandidateAt(Image.Base));
      EXPECT_FALSE(Image.hasAuthenticatedFunctionEntryAt(Image.Base));
    }
    for (bool Selected : {false, true})
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(Selected);
        SCOPED_TRACE(LLVM);
        PipelineOptions Opts;
        Opts.OnlyFunctionEntries = {Image.Entry};
        if (!Selected)
          Opts.OnlyFunctionEntries.insert(Image.Base);
        Opts.EmitDumpOutput = false;
        Opts.LiftMode = LLVM;
        Opts.SourceProjection = LLVM;
        llvm::LLVMContext Context;
        auto R = Pipeline().run(Image, Context, Opts);
        ASSERT_TRUE(R.Success) << R.Error;
        ASSERT_EQ(R.MedFuncs.size(), Selected ? 1u : 2u);
        for (const auto &F : R.MedFuncs)
          EXPECT_EQ(F.Params.size(), F.Entry == Image.Entry ? 1u : 9u);
        CEmitterOptions C;
        C.TheArch = A;
        C.Format = Image.Format;
        C.Image = &Image;
        std::string Text;
        llvm::raw_string_ostream Out(Text);
        if (LLVM) {
          ASSERT_TRUE(R.LlvmModule);
          ASSERT_TRUE(
              LLVMCEmitter().emit(*R.LlvmModule, Out, C, nullptr, &Image));
        } else {
          ASSERT_TRUE(HighCEmitter().emit(R.HighFuncs, Out, C));
        }
        if (Kind == Leaf::ReadsMissing) {
          EXPECT_NE(Text.find("__builtin_trap"), std::string::npos) << Text;
          continue;
        }
        EXPECT_EQ(Text.find("__builtin_trap"), std::string::npos) << Text;
        const auto Pos = Text.rfind(" fixture(");
        ASSERT_NE(Pos, std::string::npos) << Text;
        const auto Close = Text.find(')', Pos);
        ASSERT_NE(Close, std::string::npos) << Text;
        EXPECT_GT(Text.find(',', Pos), Close) << Text;
        if (!Selected)
          EXPECT_NE(Text.find("arg8"), std::string::npos) << Text;
        else if (!LLVM) {
          // In C23 a declaration with empty parentheses accepts no arguments.
          const auto Prototype = Text.find(" observe(");
          ASSERT_LT(Prototype, Pos) << Text;
          EXPECT_EQ(llvm::StringRef(Text)
                        .drop_front(Prototype)
                        .split(')')
                        .first.count(','),
                    8u)
              << Text;
        }
        const auto Call = Text.find("observe(", Close);
        ASSERT_NE(Call, std::string::npos) << Text;
        const llvm::StringRef Args =
            llvm::StringRef(Text).drop_front(Call).split(';').first;
        // A typed operand may contain another comma in a bit cast.
        unsigned Depth = 0, Arity = 1;
        for (char Ch : Args) {
          if (Ch == '(')
            ++Depth;
          else if (Ch == ')' && --Depth == 0)
            break;
          else if (Ch == ',' && Depth == 1)
            ++Arity;
        }
        EXPECT_EQ(Arity, 9u) << Text;
        // The writer may name a value used for more than one argument.
        const auto Last = Args.rsplit(',').second.trim(" )");
        if (!Last.contains("0x59")) {
          const auto Definition = llvm::StringRef(Text)
                                      .split((Last + " = ").str())
                                      .second.split(';')
                                      .first;
          EXPECT_TRUE(Definition.contains("0x59")) << Text;
        }
      }
  };
  // xor rdi, [rsp+24] into rax; caller stores rdi+89 at [rsp+16].
  Check(Arch::X64, 9, {0x48, 0x8b, 0x44, 0x24, 0x18, 0x48, 0x31, 0xf8, 0xc3,
                       0x48, 0x83, 0xec, 0x18, 0x48, 0x8d, 0x47, 0x59, 0x48,
                       0x89, 0x44, 0x24, 0x10, 0xe8, 0xe5, 0xff, 0xff, 0xff,
                       0x48, 0x83, 0xc0, 0x73, 0x48, 0x83, 0xc4, 0x18, 0xc3});
  // The eighth word at [rsp+16] is now read but still has no store.
  Check(Arch::X64, 11,
        {0x48, 0x8b, 0x44, 0x24, 0x18, 0x48, 0x33, 0x44, 0x24, 0x10,
         0xc3, 0x48, 0x83, 0xec, 0x18, 0x48, 0x8d, 0x47, 0x59, 0x48,
         0x89, 0x44, 0x24, 0x10, 0xe8, 0xe3, 0xff, 0xff, 0xff, 0x48,
         0x83, 0xc0, 0x73, 0x48, 0x83, 0xc4, 0x18, 0xc3},
        Leaf::ReadsMissing);
  // ldr x8, [sp]; eor x0, x8, x0. The caller sets no x1-x7.
  std::vector<uint8_t> A64 = {
      0xe8, 0x03, 0x40, 0xf9, 0x00, 0x01, 0x00, 0xca, 0xc0, 0x03, 0x5f,
      0xd6, 0xff, 0x83, 0x00, 0xd1, 0xfd, 0x7b, 0x01, 0xa9, 0xfd, 0x43,
      0x00, 0x91, 0x08, 0x64, 0x01, 0x91, 0xe8, 0x03, 0x00, 0xf9, 0xf8,
      0xff, 0xff, 0x97, 0xfd, 0x7b, 0x41, 0xa9, 0x00, 0xcc, 0x01, 0x91,
      0xff, 0x83, 0x00, 0x91, 0xc0, 0x03, 0x5f, 0xd6};
  Check(Arch::AArch64, 12, A64);
  Check(Arch::AArch64, 12, A64, Leaf::Exported);
  // eor x0, x8, #0x7f: no register inputs and not an identity call.
  A64[5] = 0x19;
  A64[6] = 0x40;
  A64[7] = 0xd2;
  Check(Arch::AArch64, 12, A64);
  // ldr r1, [sp,#16]; eor r0, r1, r0. r1 carries the caller's scratch.
  const std::vector<uint8_t> ArmCode = {
      0x10, 0x10, 0x9d, 0xe5, 0x00, 0x00, 0x21, 0xe0, 0x1e, 0xff, 0x2f,
      0xe1, 0x00, 0x48, 0x2d, 0xe9, 0x18, 0xd0, 0x4d, 0xe2, 0x59, 0x10,
      0x80, 0xe2, 0x10, 0x10, 0x8d, 0xe5, 0xf7, 0xff, 0xff, 0xeb, 0x73,
      0x00, 0x80, 0xe2, 0x18, 0xd0, 0x8d, 0xe2, 0x00, 0x88, 0xbd, 0xe8};
  Check(Arch::ARM, 12, ArmCode);
  Check(Arch::ARM, 12, ArmCode, Leaf::InlineUnwind);
}

TEST(RecordCallContract, ARegisterTransferMaySpillItsImportAndItsCount) {
  enum class Case {
    Adjacent,
    CrossesSpill,
    ByteWrite,
    CountChanged,
    SizeUnknown,
    RelocatableDelta,
    FullWidthAddress,
    StackReleased,
    NoContract
  };
  for (auto C :
       {Case::Adjacent, Case::CrossesSpill, Case::ByteWrite, Case::CountChanged,
        Case::SizeUnknown, Case::RelocatableDelta, Case::FullWidthAddress,
        Case::StackReleased, Case::NoContract}) {
    SCOPED_TRACE(static_cast<int>(C));
    CachedImportFixture F(BinaryFormat::COFF);
    auto &Import = F.Image.Imports.front();
    Import.Module = "ntoskrnl.exe";
    Import.Name = "RtlMoveMemory";
    auto &Ops = F.Function.Blocks[0].Ops;
    Ops.resize(4); // target saved at SP+32
    const auto Dest = NdVar::reg(a64reg::X0, 8);
    const auto Count = NdVar::reg(a64reg::X2, 8);
    const auto W2 = NdVar::reg(a64reg::X2, 4);
    const auto W9 = NdVar::reg(a64reg::X9, 4);
    const auto Add = [&](NdOp Op, NdVar Out,
                         std::initializer_list<NdVar> Args) {
      Ops.push_back(F.operation(Op, Out, Args));
    };
    // The two words live across both calls. The second length itself
    // depends on proving that the first destination missed its spill.
    if (C != Case::SizeUnknown)
      Add(NdOp::COPY, W9, {NdVar::scalar(8, 4)});
    Add(NdOp::INT_ZEXT, NdVar::reg(a64reg::X9, 8), {W9});
    Add(NdOp::COPY, W2, {W9});
    Add(NdOp::INT_ZEXT, Count, {W2});
    Add(NdOp::STORE, {}, {F.Stack, Count});
    const auto Delta = C == Case::RelocatableDelta   ? NdVar::dataAddress(24, 4)
                       : C == Case::FullWidthAddress ? NdVar::dataAddress(24, 8)
                                                     : NdVar::scalar(24, 4);
    Add(NdOp::INT_ADD, Dest, {F.Stack, Delta});
    Add(NdOp::INDIR_CALL, Dest, {F.Pointer});
    if (C == Case::ByteWrite)
      Add(NdOp::STORE, {}, {F.Address, NdVar::scalar(0, 1)});
    if (C == Case::CountChanged)
      Add(NdOp::STORE, {}, {F.Stack, NdVar::scalar(0, 1)});
    if (C == Case::StackReleased)
      Add(NdOp::INT_ADD, F.Stack, {F.Stack, NdVar::scalar(40, 8)});
    Add(NdOp::LOAD, F.Pointer, {F.Address});
    Add(NdOp::LOAD, Count, {F.Stack});
    Add(NdOp::INT_ADD, Dest,
        {F.Stack, NdVar::scalar(C == Case::CrossesSpill ? 25 : 24, 8)});
    Add(NdOp::INDIR_CALL, Dest, {F.Pointer});
    Add(NdOp::LOAD, F.Pointer, {F.Address});
    Add(NdOp::INDIR_CALL, Dest, {F.Pointer});
    F.renumber();
    const auto Facts = importedCallSlotFacts(
        F.Function, F.Image, {}, nullptr, [](va_t VA) { return VA == 0x2000; },
        [&](va_t VA) {
          return C != Case::NoContract && VA == 0x2000 ? 24u : 0u;
        });
    const unsigned Expected =
        C == Case::Adjacent                                  ? 3
        : C == Case::CrossesSpill || C == Case::CountChanged ? 2
                                                             : 1;
    EXPECT_EQ(Facts.Calls.size(), Expected);
    EXPECT_EQ(Facts.Reloads.size(), Expected - 1);
    for (const auto &[Position, Definition] : Facts.Reloads) {
      EXPECT_EQ(Definition.OperationIndex, 1u);
      EXPECT_EQ(Definition.Output, F.Pointer);
    }
  }
}

TEST(RecordCallContract, CachedImportsRequireUnchangedPrivateBytes) {
  for (const auto Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (unsigned Mutation = 0; Mutation < 14; ++Mutation) {
      SCOPED_TRACE(int(Format));
      SCOPED_TRACE(Mutation);
      CachedImportFixture F(Format);
      auto &Ops = F.Function.Blocks[0].Ops;
      switch (Mutation) {
      case 0:
        break;
      case 1:
        Ops[3].Inputs[1].Size = 4;
        break;
      case 2:
        Ops.insert(
            Ops.begin() + 6,
            F.operation(NdOp::STORE, {}, {F.Address, NdVar::scalar(0, 1)}));
        break;
      case 3:
        Ops.insert(
            Ops.begin() + 5,
            F.operation(NdOp::STORE, {}, {NdVar::cst(0x3000, 8), F.Stack}));
        break;
      case 4:
        Ops.insert(
            Ops.begin() + 5,
            F.operation(NdOp::COPY, NdVar::reg(a64reg::X0, 8), {F.Address}));
        break;
      case 5:
        Ops[5].Inputs[0] = NdVar::reg(a64reg::X9, 8);
        break;
      case 6:
        Ops[6] = F.operation(NdOp::COPY, NdVar::reg(a64reg::X9, 8),
                             {NdVar::scalar(0, 8)});
        break;
      case 7:
        Ops.insert(Ops.begin() + 6,
                   F.operation(NdOp::INT_ADD, F.Stack,
                               {F.Stack, NdVar::scalar(64, 8)}));
        Ops.insert(Ops.begin() + 7,
                   F.operation(NdOp::INT_SUB, F.Stack,
                               {F.Stack, NdVar::scalar(64, 8)}));
        break;
      case 8:
        Ops[1].Output.Size = 4;
        break;
      case 9:
        Ops[6].MemoryOrdering = NdMemoryOrdering::Acquire;
        break;
      case 10:
        F.Signatures.at(0x2000).Scalars[0].Register += 8;
        break;
      case 11:
        Ops[6] = F.operation(NdOp::COPY, F.Pointer, {F.Saved});
        break;
      case 12:
        Ops[6] = F.operation(NdOp::COPY, F.Pointer, {F.Saved});
        Ops.insert(Ops.begin() + 6,
                   F.operation(NdOp::COPY, NdVar::reg(a64reg::X20, 4),
                               {NdVar::scalar(0, 4)}));
        break;
      case 13:
        break;
      }
      F.renumber();
      if (Mutation == 13)
        Ops[7].Addr = Ops[5].Addr;
      const auto Facts = F.facts();
      const auto Last = Facts.Calls.find({0, Ops.size() - 2});
      if (Mutation == 0 || Mutation == 11) {
        ASSERT_NE(Last, Facts.Calls.end());
        EXPECT_EQ(Last->second, 0x2000u);
        EXPECT_EQ(Facts.Reloads.size(), Mutation == 0 ? 1u : 0u);
      } else {
        EXPECT_EQ(Last, Facts.Calls.end());
        EXPECT_TRUE(Facts.Reloads.empty());
      }
    }
}

TEST(RecordCallContract, CachedImportsInvalidateDenseStackArgumentsAndPadding) {
  for (const auto Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (unsigned Mutation = 0; Mutation < 5; ++Mutation) {
      SCOPED_TRACE(int(Format));
      SCOPED_TRACE(Mutation);
      CachedImportFixture F(Format);
      const auto Float = NdType::makeFloat(4);
      auto HFA = NdType::makeStruct({Float, Float});
      HFA->Passing = NdRecordPassing::ByValue;
      std::vector<TypeRef> Parameters(7, Float);
      Parameters.push_back(HFA);
      Parameters.push_back(Float);
      const auto Signature = floatingCallArguments(
          Arch::AArch64, F.Image.abiFormat(), Float, Parameters);
      ASSERT_TRUE(Signature);
      F.Signatures[0x2000] = *Signature;
      auto &Ops = F.Function.Blocks[0].Ops;
      const auto Argument = NdVar::reg(a64reg::X9, 8);
      Ops.insert(
          Ops.begin() + 5,
          {F.operation(NdOp::STORE, {},
                       {F.Stack, NdVar::scalar(0, Mutation == 3 ? 4 : 8)}),
           F.operation(NdOp::INT_ADD, Argument, {F.Stack, NdVar::scalar(8, 8)}),
           F.operation(NdOp::STORE, {}, {Argument, NdVar::scalar(0, 4)})});
      if (Mutation == 1 || Mutation == 2) {
        // Keep the pointer fully initialized until the call; only the callee's
        // right to overwrite its argument area/padding invalidates it.
        Ops[2].Inputs[1] = NdVar::scalar(Mutation == 1 ? 8 : 12, 8);
        Ops.insert(Ops.begin() + 8,
                   F.operation(NdOp::STORE, {}, {F.Address, F.Pointer}));
      }
      if (Mutation == 4)
        F.Signatures[0x2000].ParameterElements[7] = 1;
      F.renumber();
      const auto Facts = F.facts();
      const auto Last = Facts.Calls.find({0, Ops.size() - 2});
      if (!Mutation) {
        ASSERT_NE(Last, Facts.Calls.end());
        EXPECT_EQ(Last->second, 0x2000u);
      } else {
        EXPECT_EQ(Last, Facts.Calls.end());
      }
    }
}

TEST(RecordCallContract, CachedImportFrameQueriesShareTheirWorkBudget) {
  CachedImportFixture F(BinaryFormat::COFF);
  SourceFunctionTypeHint Hint;
  Hint.Origin = SourceFunctionTypeHint::OriginKind::ExplicitSource;
  Hint.ReturnType = NdType::makeFloat(4);
  Hint.Parameters = {{"pointer", NdType::makePtr()},
                     {"value", NdType::makeFloat(4)}};
  std::string Error;
  ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Arch::AArch64, Error)) << Error;
  NativeSourceCallContract Contract;
  Contract.Signature = &Hint;
  const NativeSourceCalls Calls{
      {*nativeSourceCallKey(F.Function.Blocks[0].Ops[5]), Contract}};
  size_t Remaining = 1;
  EXPECT_FALSE(sourceFrameLoadedDefinition(F.Function, Arch::AArch64, Calls, 0,
                                           6, BinaryFormat::COFF, &Remaining));
  EXPECT_EQ(Remaining, 0u);
  Remaining = limits::ir::kSourceFrameAnalysisRemaining;
  ASSERT_TRUE(sourceFrameLoadedDefinition(F.Function, Arch::AArch64, Calls, 0,
                                          6, BinaryFormat::COFF, &Remaining));
  EXPECT_LT(Remaining, limits::ir::kSourceFrameAnalysisRemaining);
}

TEST(RecordCallContract, HFAResultRecordsRequireTheExactDeclaredLayout) {
  auto Types = std::make_shared<types::TypeLibrary>(types::DataModel::LLP64);
  Types->setRecordABI(types::RecordABI::Microsoft);
  ASSERT_TRUE(types::parseCTypes("typedef struct HFA { double lane[3]; } HFA; "
                                 "HFA fixture_hfa(void);",
                                 *Types)
                  .ok());
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  Import Import;
  Import.Name = "fixture_hfa";
  Import.Module = "fixture.dll";
  Import.IATAddr = 0x2000;
  Image.Imports.push_back(Import);
  EmptyDebug Empty;
  sdk::LocalTypesDebugContext Context(Empty, Types, {}, &Image);
  DeclaredHeaderDebug Debug(Context);
  const auto Prototype = Debug.resolvePrototype("fixture_hfa");
  ASSERT_TRUE(Prototype);
  const auto Signature = libc::floatingCallArguments(*Prototype, Arch::AArch64,
                                                     BinaryFormat::COFF);
  ASSERT_TRUE(Signature);
  auto Call = HighExpr::makeCall("fixture_hfa", Import.IATAddr, {});
  Call->FloatingCallSignature =
      std::make_shared<FloatingCallArguments>(*Signature);
  HighFunc Function;
  Function.Entry = 0x1000;
  Function.Name = "consume_result";
  Function.ReturnType = NdType::makeFloat(8);
  auto Field = std::make_shared<HighExpr>();
  Field->Kind = ExprKind::Field;
  Field->Type = Function.ReturnType;
  Field->Operands = {Call};
  HighStmt Invoke;
  Invoke.Kind = StmtKind::Return;
  Invoke.RetVal = Field;
  Function.Body = {Invoke};
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  Options.Format = BinaryFormat::COFF;
  Options.Image = &Image;
  Options.RecordDefinitions = [&](const std::vector<TypeRef> &Records) {
    return Context.definitions(Records);
  };
  for (unsigned Mutation = 0; Mutation != 6; ++Mutation) {
    SCOPED_TRACE(Mutation);
    Call->Type = NdType::makeStruct(
        {NdType::makeFloat(8), NdType::makeFloat(8), NdType::makeFloat(8)});
    ASSERT_TRUE(Call->Type);
    Call->Type->RegisterReturnRecord = true;
    switch (Mutation) {
    case 1:
      Call->Type->RegisterReturnRecord = false;
      break;
    case 2:
      Call->Type->Fields[1] = NdType::makeInt(8, false);
      break;
    case 3:
      Call->Type->FieldOffsets[1] = 0;
      break;
    case 4:
      Call->Type->Alignment = 16;
      break;
    case 5:
      Call->Type->Size = 32;
      break;
    }
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    if (Mutation > 2)
      EXPECT_THROW(HighCEmitter().emit({Function}, Out, Options, &Debug),
                   std::invalid_argument);
    else if (Mutation)
      EXPECT_THROW(HighCEmitter().emit({Function}, Out, Options, &Debug),
                   std::runtime_error);
    else {
      EXPECT_TRUE(HighCEmitter().emit({Function}, Out, Options, &Debug));
      EXPECT_NE(Source.find("__neverd_result"), std::string::npos) << Source;
    }
  }
}

void checkFloatingRecordResult(bool IntegerCarrier) {
  for (auto Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (bool Header : {false, true})
      for (uint16_t Bytes : {4, 8}) {
        SCOPED_TRACE(static_cast<unsigned>(Format));
        SCOPED_TRACE(Header);
        SCOPED_TRACE(Bytes);
        const unsigned Count = Bytes == 4 ? 3 : 2;
        const std::string Scalar = Bytes == 4 ? "float" : "double";
        auto Types = std::make_shared<types::TypeLibrary>(
            Format == BinaryFormat::COFF ? types::DataModel::LLP64
                                         : types::DataModel::LP64);
        if (Format == BinaryFormat::COFF)
          Types->setRecordABI(types::RecordABI::Microsoft);
        ASSERT_TRUE(types::parseCTypes("typedef struct HFA { " + Scalar +
                                           " lane[" + std::to_string(Count) +
                                           "]; } HFA; HFA fixture_hfa(void);",
                                       *Types)
                        .ok());
        BinaryImage Image;
        Image.Arch = Arch::AArch64;
        Image.Format = Format;
        Image.Bits = Bitness::Bits64;
        Import Imported;
        Imported.Name = "fixture_hfa";
        Imported.IATAddr = 0x2000;
        Image.Imports.push_back(Imported);
        EmptyDebug Empty;
        sdk::LocalTypesDebugContext Context(Empty, Types, {}, &Image);
        DeclaredHeaderDebug HeaderDebug(Context);
        DebugContext &Debug =
            Header ? static_cast<DebugContext &>(HeaderDebug) : Context;
        const auto Prototype = Debug.resolvePrototype("fixture_hfa");
        ASSERT_TRUE(Prototype);
        const auto Signature =
            libc::floatingCallArguments(*Prototype, Image.Arch, Image.Format);
        ASSERT_TRUE(Signature);
        auto Call = HighExpr::makeCall(Imported.Name, Imported.IATAddr, {});
        Call->FloatingCallSignature =
            std::make_shared<FloatingCallArguments>(*Signature);
        Call->Type = IntegerCarrier ? NdType::makeInt(Bytes * Count, false)
                                    : NdType::makeStruct(std::vector<TypeRef>(
                                          Count, NdType::makeFloat(Bytes)));
        Call->Type->RegisterReturnRecord = !IntegerCarrier;
        HighFunc Function;
        Function.Entry = 0x1000;
        Function.Name = "consume_result";
        Function.ReturnType = Call->Type;
        HighStmt Return;
        Return.Kind = StmtKind::Return;
        if (IntegerCarrier) {
          // The enclosing expression must not pack an already packed result.
          Return.RetVal = Call;
        } else {
          MedVar Temp;
          Temp.Kind = MedVar::Temp;
          Temp.Id = 27;
          Temp.SSAVer = 1;
          Temp.Size = Call->Type->Size;
          auto Local = HighExpr::makeVar(Temp, Call->Type);
          HighStmt Assign;
          Assign.Kind = StmtKind::Assign;
          Assign.Dst = Local;
          Assign.Val = Call;
          Function.Body.push_back(Assign);
          // Read every field so forwarding cannot erase the local carrier.
          std::vector<ExprPtr> Fields;
          for (unsigned I = 0; I != Count; ++I)
            Fields.push_back(
                HighExpr::makeRecordField(Local, I * Bytes, Bytes));
          Return.RetVal = HighExpr::makeRecord(Call->Type, std::move(Fields));
        }
        Function.Body.push_back(Return);
        CEmitterOptions Options;
        Options.TheArch = Image.Arch;
        Options.Format = Image.Format;
        Options.Image = &Image;
        Options.RecordDefinitions = [&](const std::vector<TypeRef> &Records) {
          return Context.definitions(Records);
        };
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        ASSERT_TRUE(HighCEmitter().emit({Function}, Out, Options, &Debug));
        // The independent provider returns NaN payloads, signed zero and an
        // ordinary lane. Observe every byte and exactly one invocation.
        const std::string Word = Bytes == 4 ? "uint32_t" : "uint64_t";
        const std::string Bits =
            Bytes == 4 ? "0x7FC12345U, 0x80000000U, 0x3F800000U"
                       : "0x7FF8123456789ABCULL, 0x8000000000000000ULL";
        Source += "\nstatic unsigned calls;\nstruct HFA fixture_hfa(void) {\n"
                  "const " +
                  Word + " bits[] = {" + Bits +
                  "}; struct HFA value;\n"
                  "__builtin_memcpy(&value, bits, sizeof(value));\n"
                  "++calls; return value; }\nint main(void) {\n"
                  "const " +
                  Word + " expected[] = {" + Bits +
                  "}; __auto_type result = consume_result();\n"
                  "return calls != 1 || __builtin_memcmp(&result, expected, "
                  "sizeof(expected)); }\n";
        for (const char *Level : {"-O0", "-O2"})
          ASSERT_NO_FATAL_FAILURE(source_call_execution_test::compileAndRun(
              Source, {Level, "-fsanitize=undefined", "-fsanitize-trap=all",
                       "-Werror=uninitialized"}));
      }
}

TEST(RecordCallContract, FloatingRecordResultsKeepPhysicalLocals) {
  checkFloatingRecordResult(false);
}

TEST(RecordCallContract, FloatingRecordResultsKeepIntegerExpressionCarriers) {
  checkFloatingRecordResult(true);
}

TEST(RecordCallContract, StandaloneARM64HeaderRecordCallsPreserveObjectBytes) {
  const auto Header = types::HeaderLibrary::WindowsUserARM64;
  const auto *Library = types::headerLibrary(Header);
  ASSERT_NE(Library, nullptr);
  auto Types = std::make_shared<types::TypeLibrary>(Library->dataModel());
  Types->setRecordABI(Library->recordABI());
  types::mergeHeaderTypes(*Types, *Library);
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  Import Imported;
  Imported.Name = "MenuItemFromPoint";
  Imported.Module = "user32.dll";
  Imported.IATAddr = 0x2000;
  Image.Imports.push_back(Imported);
  EmptyDebug Empty;
  sdk::LocalTypesDebugContext Debug(Empty, Types, {}, &Image, {Header});
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  Options.RecordDefinitions = [&](const std::vector<TypeRef> &Records) {
    return Debug.definitions(Records);
  };
  constexpr uint64_t Packed = 0x7ABCDEF080000001ULL;
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM-C" : "HighC");
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    if (LLVM) {
      llvm::LLVMContext Context;
      llvm::Module Module("standalone-win32-record", Context);
      llvm::IRBuilder<> Builder(Context);
      auto *Word = Builder.getInt64Ty();
      auto *Callee = llvm::Function::Create(
          llvm::FunctionType::get(Word, {Word, Word, Word}, false),
          llvm::GlobalValue::ExternalLinkage, Imported.Name, Module);
      auto *Probe = llvm::Function::Create(llvm::FunctionType::get(Word, false),
                                           llvm::GlobalValue::ExternalLinkage,
                                           "point_probe", Module);
      Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Probe));
      auto *Call = Builder.CreateCall(Callee, {Builder.getInt64(0x12340),
                                               Builder.getInt64(0x56780),
                                               Builder.getInt64(Packed)});
      setLLVMArgumentBanks(*Call, 3, 0, {}, 8);
      Builder.CreateRet(Call);
      ASSERT_TRUE(LLVMCEmitter().emit(Module, Out, Options, &Debug, &Image));
    } else {
      HighFunc Probe;
      Probe.Name = "point_probe";
      Probe.Entry = 0x1000;
      Probe.ReturnType = NdType::makeInt(8, false);
      HighStmt Return;
      Return.Kind = StmtKind::Return;
      Return.RetVal = HighExpr::makeCall(Imported.Name, Imported.IATAddr,
                                         {HighExpr::makeConst(0x12340, 8),
                                          HighExpr::makeConst(0x56780, 8),
                                          HighExpr::makeConst(Packed, 8)});
      Return.RetVal->Type = Probe.ReturnType;
      Probe.Body.push_back(Return);
      ASSERT_TRUE(HighCEmitter().emit({Probe}, Out, Options, &Debug));
    }
    // Compiling the independent provider also checks the emitted prototype.
    // A negative INT result writes W0 and zeroes the upper half of X0.
    Source += R"(
int32_t MenuItemFromPoint(struct HWND__ *window, struct HMENU__ *menu,
                          struct tagPOINT pt) {
  return (uintptr_t)window == 0x12340 && (uintptr_t)menu == 0x56780 &&
         pt.x == -2147483647 && pt.y == 0x7abcdef0 ? -2 : 0;
}
int main(void) { return (uint64_t)point_probe() != UINT64_C(0xfffffffe); }
)";
    ASSERT_NO_FATAL_FAILURE(
        source_call_execution_test::compileAndRun(Source, {}));
  }
}

TEST(RecordCallContract, WindowsConsoleRecordAndTrailingPointerKeepTheirABI) {
  const auto Linker = llvm::sys::findProgramByName("lld-link");
  if (!Linker)
    GTEST_SKIP() << "lld-link is required for the PE import fixture";
  const std::string Compiler = NEVERD_TEST_CLANG;
  constexpr char Prototype[] =
      "int __stdcall ReadConsoleOutputCharacterW(void *, unsigned short *, "
      "unsigned long, struct _COORD, unsigned long *);\n";
  for (bool X86 : {true, false}) {
    const std::string Target = X86 ? "--target=i686-pc-windows-msvc"
                                   : "--target=x86_64-pc-windows-msvc";
    SCOPED_TRACE(Target);
    llvm::SmallString<128> Directory;
    ASSERT_FALSE(
        llvm::sys::fs::createUniqueDirectory("neverd-console", Directory));
    const auto Cleanup = llvm::make_scope_exit(
        [&] { llvm::sys::fs::remove_directories(Directory); });
    const auto Path = [&](llvm::StringRef Name) {
      return (Directory + "/" + Name).str();
    };
    const auto Input = Path("input.c"), Object = Path("input.obj"),
               DLL = Path("input.dll"), Def = Path("imports.def"),
               Lib = Path("kernel32.lib"), Errors = Path("errors.txt");
    write(Def, std::string("LIBRARY kernel32.dll\nEXPORTS\n") +
                   (X86 ? "_ReadConsoleOutputCharacterW@20 EXPORTAS " : "") +
                   "ReadConsoleOutputCharacterW\n");
    write(Input, std::string("struct _COORD { short X, Y; };\n"
                             "__declspec(dllimport) ") +
                     Prototype + R"(
__declspec(dllexport) int probe(void *h, unsigned short *buf, unsigned long n,
                                struct _COORD pt, unsigned long *written) {
  return ReadConsoleOutputCharacterW(h, buf, n, pt, written);
}
)");
    const std::string Definition = "/def:" + Def, ImportLibrary = "/out:" + Lib,
                      Product = "/out:" + DLL;
    ASSERT_TRUE(execute(*Linker,
                        {*Linker, "/lib", X86 ? "/machine:x86" : "/machine:x64",
                         Definition, ImportLibrary},
                        Errors));
    ASSERT_TRUE(execute(Compiler,
                        {Compiler, Target, "-O1", "-fno-optimize-sibling-calls",
                         "-c", Input, "-o", Object},
                        Errors));
    ASSERT_TRUE(execute(
        *Linker,
        {*Linker, "/dll", "/noentry", "/nodefaultlib", Product, Object, Lib},
        Errors));
    auto Reader = Loader::create(DLL);
    ASSERT_TRUE(bool(Reader));
    auto Loaded = Reader->load(DLL);
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    const auto Header = X86 ? types::HeaderLibrary::WindowsUserX86
                            : types::HeaderLibrary::WindowsUserX64;
    const auto *Library = types::headerLibrary(Header);
    ASSERT_NE(Library, nullptr);
    auto Types = std::make_shared<types::TypeLibrary>(Library->dataModel());
    Types->setRecordABI(Library->recordABI());
    types::mergeHeaderTypes(*Types, *Library);
    EmptyDebug Empty;
    sdk::LocalTypesDebugContext Debug(Empty, Types, {}, &*Loaded, {Header});
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM ? "LLVM-C" : "HighC");
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.LiftMode = Options.SourceProjection = LLVM;
      for (const auto &Symbol : Loaded->Exports)
        if (Symbol.Name == "probe")
          Options.OnlyFunctionEntries.insert(Symbol.Addr);
      ASSERT_EQ(Options.OnlyFunctionEntries.size(), 1u);
      auto Result = Pipeline().run(*Loaded, Context, Options, &Debug);
      ASSERT_TRUE(Result.Success) << Result.Error;
      CEmitterOptions COptions;
      COptions.TheArch = Loaded->Arch;
      COptions.Format = Loaded->Format;
      COptions.Image = &*Loaded;
      COptions.RecordDefinitions = [&](const std::vector<TypeRef> &Records) {
        return Debug.definitions(Records);
      };
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                        &Debug, &*Loaded));
      } else {
        ASSERT_TRUE(
            HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
      }
      // The compiler checks the record, the pointer that follows it and the
      // outer calling convention against the independent declaration.
      const auto Generated = Path("result.c");
      const auto Rebuilt = "/out:" + Path("result.dll");
      write(Generated, Source + "\n" + Prototype);
      ASSERT_TRUE(
          execute(Compiler,
                  {Compiler, Target, "-O2", "-Werror=ignored-attributes", "-c",
                   Generated, "-o", Object},
                  Errors))
          << Source;
      ASSERT_TRUE(execute(
          *Linker,
          {*Linker, "/dll", "/noentry", "/nodefaultlib", Rebuilt, Object, Lib},
          Errors));
    }
  }
}

TEST(RecordCallContract, ARM64RecordPairKeepsBothWordsAndItsLocatedStackTail) {
  constexpr uint64_t Words[] = {
      0x89abcdef01234567ULL, 0xfedcba9876543210ULL, 3, 4, 5, 6, 7, 8, 9};
  constexpr char Header[] = R"(
struct WordPair { unsigned long long a, b; };
int fixture_pair(struct WordPair p, int c, int d, int e, int f, int g, int h, int i);
)";
  auto Types = std::make_shared<types::TypeLibrary>(types::DataModel::LLP64);
  Types->setRecordABI(types::RecordABI::Microsoft);
  ASSERT_TRUE(types::parseCTypes(Header, *Types).ok());
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  Import Imported;
  Imported.Name = "fixture_pair";
  Imported.Module = "fixture.dll";
  Imported.IATAddr = 0x2000;
  Image.Imports.push_back(Imported);
  EmptyDebug Empty;
  sdk::LocalTypesDebugContext Local(Empty, Types, {}, &Image);
  DeclaredHeaderDebug Debug(Local);
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  Options.RecordDefinitions = [&](const std::vector<TypeRef> &Records) {
    return Local.definitions(Records);
  };
  for (bool LLVM : {false, true}) {
    for (bool Located : {false, true}) {
      SCOPED_TRACE(LLVM);
      SCOPED_TRACE(Located);
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      if (LLVM) {
        llvm::LLVMContext Context;
        llvm::Module Mod("record-pair", Context);
        llvm::IRBuilder<> Builder(Context);
        auto *Word = Builder.getInt64Ty();
        auto *Callee = llvm::Function::Create(
            llvm::FunctionType::get(
                Word, std::vector<llvm::Type *>(std::size(Words), Word), false),
            llvm::GlobalValue::ExternalLinkage, Imported.Name, Mod);
        auto *Probe = llvm::Function::Create(
            llvm::FunctionType::get(Word, false),
            llvm::GlobalValue::ExternalLinkage, "probe", Mod);
        Builder.SetInsertPoint(
            llvm::BasicBlock::Create(Context, "entry", Probe));
        std::vector<llvm::Value *> Args;
        for (auto Value : Words)
          Args.push_back(Builder.getInt64(Value));
        auto *Call = Builder.CreateCall(Callee, Args);
        setLLVMArgumentBanks(*Call, 8, 0, {Located ? 0 : 16}, 8);
        Builder.CreateRet(Call);
        ASSERT_TRUE(LLVMCEmitter().emit(Mod, Out, Options, &Debug, &Image));
      } else {
        HighFunc Probe;
        Probe.Name = "probe";
        Probe.Entry = 0x1000;
        Probe.ReturnType = NdType::makeInt(8, false);
        std::vector<ExprPtr> Args;
        for (auto Value : Words)
          Args.push_back(HighExpr::makeConst(Value, 8));
        HighStmt Return;
        Return.Kind = StmtKind::Return;
        Return.RetVal = HighExpr::makeCall(Imported.Name, Imported.IATAddr,
                                           std::move(Args));
        Return.RetVal->DenseIntegerStackArguments = Located;
        Return.RetVal->Type = Probe.ReturnType;
        Probe.Body.push_back(Return);
        ASSERT_TRUE(HighCEmitter().emit({Probe}, Out, Options, &Debug));
      }
      Out.flush();
      EXPECT_EQ(Source.find("fixture_pair(struct WordPair ") !=
                    std::string::npos,
                Located)
          << Source;
      if (!Located)
        continue;
      Source += R"(
int32_t fixture_pair(struct WordPair pair, int32_t c, int32_t d, int32_t e,
                     int32_t f, int32_t g, int32_t h, int32_t i) {
  return pair.a == UINT64_C(0x89abcdef01234567) &&
         pair.b == UINT64_C(0xfedcba9876543210) && c == 3 && d == 4 &&
         e == 5 && f == 6 && g == 7 && h == 8 && i == 9 ? -2 : 0;
}
int main(void) { return (uint64_t)probe() != UINT64_C(0xfffffffe); }
)";
      ASSERT_NO_FATAL_FAILURE(
          source_call_execution_test::compileAndRun(Source, {}));
    }
  }
}

TEST(RecordCallContract, WindowsRecordResultsPreserveEveryByte) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "Host execution of the generated C requires Linux x86-64";
#else
  for (const auto &[ARM64, Chain] :
       {std::pair{false, false}, {true, false}, {false, true}, {true, true}}) {
    SCOPED_TRACE(ARM64 ? "ARM64 HFA" : "x64 hidden result");
    SCOPED_TRACE(Chain ? "chained result" : "single call");
    const std::string Target = ARM64 ? "--target=aarch64-pc-windows-msvc"
                                     : "--target=x86_64-pc-windows-msvc";
    const std::string Compiler = NEVERD_TEST_CLANG;
    const auto Linker = llvm::sys::findProgramByName("lld-link");
    if (!Linker)
      GTEST_SKIP()
          << "lld-link is required to build the Windows import fixture";
    llvm::SmallString<128> Directory;
    ASSERT_FALSE(
        llvm::sys::fs::createUniqueDirectory("neverd-win-record", Directory));
    const auto Cleanup = llvm::make_scope_exit(
        [&] { llvm::sys::fs::remove_directories(Directory); });
    const std::string Root = Directory.str().str();
    const std::string Header = Root + "/complex.h", Input = Root + "/input.c",
                      ProviderPath = Root + "/provider.c",
                      Object = Root + "/input.obj",
                      ProviderObject = Root + "/provider.obj",
                      ImportLibrary = Root + "/provider.lib",
                      ProviderDLL = "/out:" + Root + "/provider.dll",
                      ImportOption = "/implib:" + ImportLibrary,
                      DLL = Root + "/input.dll", DLLOption = "/out:" + DLL,
                      Generated = Root + "/generated.c",
                      Product = Root + "/run", Include = "-I" + Root,
                      Errors = Root + "/errors.txt";
    write(Header, WindowsComplexHeader);
    write(ProviderPath, R"(
#include "complex.h"
int _fltused;
__declspec(dllexport) _Dcomplex cpow(_Dcomplex x, _Dcomplex y) { return x; }
)");
    std::string Fixture = ARM64 ? R"(
#include "complex.h"
int _fltused;
__declspec(dllexport) void record_probe(_Dcomplex *out, _Dcomplex x, _Dcomplex y) {
  *out = cpow(x, y);
}
)"
                                : R"(
#include "complex.h"
int _fltused;
__declspec(dllexport) _Dcomplex record_probe(_Dcomplex x, _Dcomplex y) {
  return cpow(x, y);
}
)";
    if (Chain)
      Fixture.replace(Fixture.find("cpow(x, y)"),
                      std::string("cpow(x, y)").size(), "cpow(cpow(x, y), y)");
    write(Input, Fixture);
    ASSERT_TRUE(execute(Compiler,
                        {Compiler, Target, "-O1", "-ffreestanding", "-c",
                         ProviderPath, "-o", ProviderObject},
                        Errors));
    ASSERT_TRUE(execute(*Linker,
                        {*Linker, "/dll", "/noentry", "/nodefaultlib",
                         ProviderDLL, ImportOption, ProviderObject},
                        Errors));
    auto Types = std::make_shared<types::TypeLibrary>(types::DataModel::LLP64);
    Types->setRecordABI(types::RecordABI::Microsoft);
    ASSERT_TRUE(types::parseCTypes(WindowsComplexHeader, *Types).ok());
    // The host provider observes the original bits, including signed zero and
    // NaN payloads. Sentinels prove the hidden buffer write is exactly 16
    // bytes.
    constexpr const char *Oracle = R"(
static unsigned calls;
_Dcomplex cpow(_Dcomplex x, _Dcomplex y) {
  uint64_t xb[2], yb[2], rb[2] = {0xFEDCBA9876543210ULL, 0x0123456789ABCDEFULL};
  __builtin_memcpy(xb, &x, 16); __builtin_memcpy(yb, &y, 16);
  if (xb[0] != (calls ? rb[0] : 0x7FF8123456789ABCULL) ||
      xb[1] != (calls ? rb[1] : 0x8000000000000000ULL) ||
      yb[0] != 0x3FF0000000000000ULL || yb[1] != 0xFFF8DEADBEEF0123ULL)
    __builtin_trap();
  ++calls;
  _Dcomplex r; __builtin_memcpy(&r, rb, 16); return r;
}
int main(void) {
  uint64_t x[2] = {0x7FF8123456789ABCULL, 0x8000000000000000ULL};
  uint64_t y[2] = {0x3FF0000000000000ULL, 0xFFF8DEADBEEF0123ULL};
  uint64_t out[4] = {0x1122334455667788ULL, 0, 0, 0x8877665544332211ULL};
  uintptr_t result = record_probe((uintptr_t)&out[1], x, y);
  return result != (uintptr_t)&out[1] || calls != EXPECTED_CALLS ||
      out[0] != 0x1122334455667788ULL || out[3] != 0x8877665544332211ULL ||
      out[1] != 0xFEDCBA9876543210ULL || out[2] != 0x0123456789ABCDEFULL;
}
)";
    for (const char *Optimization : {"-O0", "-O2"}) {
      SCOPED_TRACE(Optimization);
      ASSERT_TRUE(execute(Compiler,
                          {Compiler, Target, Optimization, "-ffreestanding",
                           "-fno-stack-protector", "-c", Input, "-o", Object},
                          Errors));
      ASSERT_TRUE(execute(*Linker,
                          {*Linker, "/dll", "/noentry", "/nodefaultlib",
                           DLLOption, Object, ImportLibrary},
                          Errors));
      auto Reader = Loader::create(DLL);
      ASSERT_TRUE(bool(Reader));
      auto Loaded = Reader->load(DLL);
      ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
      BinaryImage Image = std::move(*Loaded);
      EmptyDebug Empty;
      sdk::LocalTypesDebugContext Context(Empty, Types, {}, &Image);
      DeclaredHeaderDebug Debug(Context);
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM ? "LLVM-C" : "HighC");
        llvm::LLVMContext LLVMContext;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.LiftMode = LLVM;
        Options.SourceProjection = LLVM;
        for (const auto &Export : Image.Exports)
          if (Export.Name == "record_probe")
            Options.OnlyFunctionEntries.insert(Export.Addr);
        ASSERT_EQ(Options.OnlyFunctionEntries.size(), 1u);
        auto Result = Pipeline().run(Image, LLVMContext, Options, &Debug);
        ASSERT_TRUE(Result.Success) << Result.Error;
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        COptions.RecordDefinitions = [&](const std::vector<TypeRef> &Records) {
          return Context.definitions(Records);
        };
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        if (LLVM) {
          ASSERT_TRUE(Result.LlvmModule);
          ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                          &Debug, &Image));
        } else {
          ASSERT_TRUE(
              HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
        }
        std::string NativeOracle = Oracle;
        if (ARM64) {
          NativeOracle.resize(NativeOracle.find("int main(void)"));
          NativeOracle += R"(
int main(void) {
  uint64_t input[4] = {0x7FF8123456789ABCULL, 0x8000000000000000ULL,
                       0x3FF0000000000000ULL, 0xFFF8DEADBEEF0123ULL};
  typedef uint64_t carrier __attribute__((vector_size(16)));
  carrier vectors[4] = {{0,0},{0,0},{0,0},{0,0}};
  double scalars[4];
  for (unsigned i = 0; i < 4; ++i) {
    __builtin_memcpy(&vectors[i], &input[i], 8);
    __builtin_memcpy(&scalars[i], &input[i], 8);
  }
  uint64_t output[4] = {0x1122334455667788ULL, 0, 0, 0x8877665544332211ULL};
  record_probe()";
          NativeOracle += Source.find("record_probe(void*") == std::string::npos
                              ? "(uintptr_t)&output[1], "
                              : "(void*)&output[1], ";
          // Source projection can expose an HFA lane as a scalar double or
          // retain its machine vector carrier. Invoke the generated function
          // with its actual IR argument types; the independent bit oracle
          // below remains identical for both representations.
          const auto *Entry =
              LLVM ? Result.LlvmModule->getFunction("record_probe") : nullptr;
          if (LLVM) {
            ASSERT_NE(Entry, nullptr);
            ASSERT_EQ(Entry->arg_size(), 5u);
          }
          for (unsigned I = 0; I < 4; ++I) {
            if (I)
              NativeOracle += ", ";
            bool Vector = false;
            if (Entry) {
              const auto *Type = Entry->getFunctionType()->getParamType(I + 1);
              if (!Type->isDoubleTy()) {
                const auto *Carrier =
                    llvm::dyn_cast<llvm::FixedVectorType>(Type);
                ASSERT_NE(Carrier, nullptr);
                ASSERT_EQ(Carrier->getNumElements(), 2u);
                ASSERT_TRUE(Carrier->getElementType()->isIntegerTy(64));
                Vector = true;
              }
            }
            NativeOracle +=
                (Vector ? "vectors[" : "scalars[") + std::to_string(I) + "]";
          }
          NativeOracle += R"();
  return calls != EXPECTED_CALLS || output[1] != 0xFEDCBA9876543210ULL ||
         output[2] != 0x0123456789ABCDEFULL ||
         output[0] != 0x1122334455667788ULL || output[3] != 0x8877665544332211ULL;
}
)";
        }
        write(Generated, Source + "\n#define EXPECTED_CALLS " +
                             (Chain ? "2" : "1") + "\n" + NativeOracle);
        for (const char *COptimization : {"-O0", "-O2"}) {
          SCOPED_TRACE(COptimization);
          ASSERT_TRUE(execute(Compiler,
                              {Compiler, "-std=gnu11", COptimization,
                               "-fno-builtin", "-fsanitize=address,undefined",
                               Include, Generated, "-o", Product},
                              Errors))
              << Source;
          ASSERT_TRUE(execute(Product, {Product}, Errors)) << Source;
        }
      }
    }
  }
#endif
}

void checkWindowsStackedHFAs(bool ExecuteAArch64, bool ImportSlot,
                             bool LocalDeclaration = false,
                             bool HeaderCollision = false) {
#if !defined(__linux__)
  GTEST_SKIP() << "Execution of the generated C requires Linux";
#else
  SCOPED_TRACE(ImportSlot ? "import slot" : "import thunk");
  SCOPED_TRACE(LocalDeclaration ? "local declaration" : "header declaration");
  SCOPED_TRACE(HeaderCollision);
  std::string Emulator;
  if (ExecuteAArch64) {
#if !defined(__aarch64__)
    const auto QEMU = llvm::sys::findProgramByName("qemu-aarch64");
    if (!QEMU)
      GTEST_SKIP() << "AArch64 execution requires qemu-aarch64 on this host";
    Emulator = *QEMU;
#endif
  } else {
#if !defined(__x86_64__)
    GTEST_SKIP() << "The host sanitizer matrix requires Linux x86-64";
#endif
  }
  const std::string Compiler = NEVERD_TEST_CLANG;
  const auto Linker = llvm::sys::findProgramByName("lld-link");
  if (!Linker)
    GTEST_SKIP() << "lld-link is required for the linked ARM64 PE fixture";
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(
      llvm::sys::fs::createUniqueDirectory("neverd-stacked-hfa", Directory));
  const auto Cleanup = llvm::make_scope_exit(
      [&] { llvm::sys::fs::remove_directories(Directory); });
  const std::string Root = Directory.str().str();
  const std::string Header = Root + "/hfa.h", Input = Root + "/input.c",
                    Provider = Root + "/provider.c",
                    Object = Root + "/input.obj",
                    ProviderObject = Root + "/provider.obj",
                    ImportLibrary = Root + "/provider.lib",
                    ProviderDLL = "/out:" + Root + "/provider.dll",
                    ImportOption = "/implib:" + ImportLibrary,
                    DLL = Root + "/input.dll", DLLOption = "/out:" + DLL,
                    Generated = Root + "/generated.c",
                    Oracle = Root + "/oracle.c", Product = Root + "/run",
                    Include = "-I" + Root, Errors = Root + "/errors.txt";
  constexpr const char *Target = "--target=aarch64-pc-windows-msvc";
  const std::string NativeHeaders = Root + "/freestanding",
                    NativeInclude = "-I" + NativeHeaders,
                    NativeObject = Root + "/generated-arm64.obj",
                    Runtime = Root + "/runtime.c";
  ASSERT_FALSE(llvm::sys::fs::create_directory(NativeHeaders));
  // Clang supplies the freestanding integer/size headers. Declare the standard
  // byte operations without depending on a Windows CRT installation; the
  // emitted source itself is compiled unchanged for the input's native ABI.
  write(NativeHeaders + "/string.h",
        "#include <stddef.h>\n"
        "void *memcpy(void *, const void *, size_t);\n"
        "void *memmove(void *, const void *, size_t);\n"
        "void *memset(void *, int, size_t);\n");
  // Execute the C projection on AArch64 without a cross-installed libc.
  // This is a Linux process; it does not qualify the Windows runtime.
  if (ExecuteAArch64)
    write(Runtime, R"(
#include <stddef.h>
#include <stdint.h>
void *memcpy(void *d, const void *s, size_t n) {
  unsigned char *out = d;
  const unsigned char *in = s;
  for (size_t i = 0; i < n; ++i) out[i] = in[i];
  return d;
}
void *memmove(void *d, const void *s, size_t n) {
  unsigned char *out = d;
  const unsigned char *in = s;
  if ((uintptr_t)d < (uintptr_t)s)
    for (size_t i = 0; i < n; ++i) out[i] = in[i];
  else
    while (n) { --n; out[n] = in[n]; }
  return d;
}
void *memset(void *d, int value, size_t n) {
  unsigned char *out = d;
  for (size_t i = 0; i < n; ++i) out[i] = (unsigned char)value;
  return d;
}
extern int main(void);
void _start(void) {
  register long status __asm__("x0") = main();
  register long number __asm__("x8") = 93;
  __asm__ volatile("svc #0" : : "r"(status), "r"(number) : "memory");
  __builtin_unreachable();
}
)");
  for (bool Double : {false, true}) {
    for (unsigned Count : {1u, 2u, 3u, 4u}) {
      if (HeaderCollision && Count < 3)
        continue;
      SCOPED_TRACE(Count);
      SCOPED_TRACE(Double ? "double HFA" : "float HFA");
      const std::string Scalar = Double ? "double" : "float";
      const std::string Callee = HeaderCollision ? "memcpy" : "fixture_hfa";
      const std::string Declaration =
          "typedef struct HFA { " + Scalar + " lane[" + std::to_string(Count) +
          "]; } HFA;\nHFA " + Callee + "(" + Scalar + ", " + Scalar + ", " +
          Scalar + ", " + Scalar + ", " + Scalar + ", " + Scalar + ", " +
          Scalar + ", HFA, " + Scalar + ", unsigned, HFA);\n";
      std::string ImportDeclaration = Declaration;
      ImportDeclaration.insert(ImportDeclaration.find("HFA " + Callee + "("),
                               "HFA_IMPORT ");
      write(Header, "#ifndef HFA_IMPORT\n#define HFA_IMPORT\n#endif\n" +
                        ImportDeclaration);
      write(Provider,
            "#include \"hfa.h\"\nint _fltused;\n__declspec(dllexport) "
            "HFA " +
                Callee + "(" + Scalar + " a, " + Scalar + " b, " + Scalar +
                " c, " + Scalar + " d, " + Scalar + " e, " + Scalar + " f, " +
                Scalar + " g, HFA x, " + Scalar +
                " h, unsigned n, HFA y) { return x; }\n" +
                (HeaderCollision
                     ? "__declspec(dllexport) void *memset(void *p,int c,"
                       "unsigned long long n) { volatile unsigned char *b=p; "
                       "for(unsigned long long i=0;i<n;++i)b[i]=c;return p;}\n"
                     : ""));
      ASSERT_TRUE(execute(Compiler,
                          {Compiler, Target, "-O2", "-ffreestanding", "-c",
                           Provider, "-o", ProviderObject},
                          Errors));
      ASSERT_TRUE(execute(*Linker,
                          {*Linker, "/dll", "/noentry", "/nodefaultlib",
                           ProviderDLL, ImportOption, ProviderObject},
                          Errors));
      auto Types =
          std::make_shared<types::TypeLibrary>(types::DataModel::LLP64);
      Types->setRecordABI(types::RecordABI::Microsoft);
      ASSERT_TRUE(types::parseCTypes(Declaration, *Types).ok());
      const std::string Word = Double ? "unsigned long long" : "unsigned";
      const std::string X0 = Double ? "0x7FF8123456789ABCULL" : "0x7FC12345U";
      const std::string X1 = Double ? "0x8000000000000000ULL" : "0x80000000U";
      const std::string Y0 = Double ? "0x3FF0000000000000ULL" : "0x3F800000U";
      const std::string Y1 = Double ? "0xFFF8DEADBEEF0123ULL" : "0xFFC54321U";
      const std::string R0 = Double ? "0xFEDCBA9876543210ULL" : "0xBF123456U";
      const std::string R1 = Double ? "0x0123456789ABCDEFULL" : "0x40123456U";
      std::vector<std::string> X{X0, X1, Y1, R0}, Y{Y0, Y1, X0, R1},
          R{R0, R1, X1, Y0};
      const auto List = [&](const std::vector<std::string> &Values) {
        std::string Text;
        for (unsigned I = 0; I < Count; ++I)
          Text += (I ? ", " : "") + Values[I];
        return Text;
      };
      std::string Checks;
      for (unsigned I = 0; I < Count; ++I) {
        const auto Index = std::to_string(I);
        Checks += " || xb[" + Index + "] != (calls ? rb[" + Index +
                  "] : " + X[I] + ") || yb[" + Index + "] != " + Y[I];
      }
      write(Oracle,
            "#include \"hfa.h\"\nstatic unsigned calls;\nHFA " + Callee + "(" +
                Scalar + " a, " + Scalar + " b, " + Scalar + " c, " + Scalar +
                " d, " + Scalar + " e, " + Scalar + " f, " + Scalar +
                " g, HFA x, " + Scalar + " h, unsigned n, HFA y) {\n" + Word +
                " xb[" + std::to_string(Count) + "], yb[" +
                std::to_string(Count) + "], rb[] = {" + List(R) + "};\n" +
                "__builtin_memcpy(xb, &x, sizeof(x));\n" +
                "__builtin_memcpy(yb, &y, sizeof(y));\n" +
                "if (a != 1 || b != 2 || c != 3 || d != 4 || e != 5 || f != 6 "
                "|| g != 7 || " +
                "h != 9 || n != 0x12345678U" + Checks +
                ") __builtin_trap();\n" +
                "++calls; HFA r; __builtin_memcpy(&r, rb, sizeof(r)); return "
                "r; }\n" +
                "void *__imp_" + Callee + " = (void *)&" + Callee + ";\n" +
                "unsigned observed_calls(void) { return calls; }\n");
      for (bool Chain : {false, true}) {
        if (HeaderCollision && Chain)
          continue;
        SCOPED_TRACE(Chain);
        const std::string Call = Callee + "(1,2,3,4,5,6,7,x,9,0x12345678U,y)";
        write(Input,
              std::string(ImportSlot
                              ? "#define HFA_IMPORT __declspec(dllimport)\n"
                              : "") +
                  "#include \"hfa.h\"\nint _fltused;\n" +
                  (HeaderCollision
                       ? "__declspec(dllimport) void *memset(void *,int,"
                         "unsigned long long);\n"
                       : "") +
                  "__declspec(dllexport) void record_probe(HFA *out) {\n" +
                  (HeaderCollision ? "memset(out,0,sizeof(*out));\n" : "") +
                  Word + " xb[] = {" + List(X) + "}, yb[] = {" + List(Y) +
                  "}; HFA x,y; __builtin_memcpy(&x,xb,sizeof(x));\n" +
                  "__builtin_memcpy(&y,yb,sizeof(y));\n" +
                  (Chain ? "x = " + Call + ";\n" : "") + "*out = " + Call +
                  "; }\n");
        for (const char *Optimization : {"-O0", "-O2"}) {
          SCOPED_TRACE(Optimization);
          ASSERT_TRUE(
              execute(Compiler,
                      {Compiler, Target, Optimization, "-ffreestanding",
                       "-fno-stack-protector", "-c", Input, "-o", Object},
                      Errors));
          ASSERT_TRUE(execute(*Linker,
                              {*Linker, "/dll", "/noentry", "/nodefaultlib",
                               DLLOption, Object, ImportLibrary},
                              Errors));
          auto Reader = Loader::create(DLL);
          ASSERT_TRUE(bool(Reader));
          auto Loaded = Reader->load(DLL);
          ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
          BinaryImage Image = std::move(*Loaded);
          EmptyDebug Empty;
          sdk::LocalTypesDebugContext Context(Empty, Types, {}, &Image);
          DeclaredHeaderDebug HeaderDebug(Context);
          DebugContext &Debug = LocalDeclaration
                                    ? static_cast<DebugContext &>(Context)
                                    : HeaderDebug;
          for (bool LLVM : {false, true}) {
            SCOPED_TRACE(LLVM ? "LLVM-C" : "HighC");
            llvm::LLVMContext LLVMContext;
            PipelineOptions Options;
            Options.EmitDumpOutput = false;
            Options.LiftMode = LLVM;
            Options.SourceProjection = LLVM;
            for (const auto &Export : Image.Exports)
              if (Export.Name == "record_probe")
                Options.OnlyFunctionEntries.insert(Export.Addr);
            ASSERT_EQ(Options.OnlyFunctionEntries.size(), 1u);
            auto Result = Pipeline().run(Image, LLVMContext, Options, &Debug);
            ASSERT_TRUE(Result.Success) << Result.Error;
            unsigned BoundCalls = 0;
            for (const auto &Function : Result.MedFuncs)
              for (const auto &Block : Function.Blocks)
                for (const auto &Op : Block.Ops) {
                  if (!Op.ScalarCallSignature)
                    continue;
                  ++BoundCalls;
                  ASSERT_TRUE(
                      boundFloatingCallArguments(Op, Image.Arch, Image.Format));
                  auto Wrong = std::make_shared<FloatingCallArguments>(
                      *Op.ScalarCallSignature);
                  Wrong->Scalars[8].StackOffset += 4;
                  MedOp Broken = Op;
                  Broken.ScalarCallSignature = Wrong;
                  EXPECT_FALSE(boundFloatingCallArguments(Broken, Image.Arch,
                                                          Image.Format));
                  *Wrong = *Op.ScalarCallSignature;
                  Wrong->ParameterElements[7] = Count == 1 ? 2 : 1;
                  EXPECT_FALSE(boundFloatingCallArguments(Broken, Image.Arch,
                                                          Image.Format));
                }
            std::string Unbound;
            if (BoundCalls != (Chain ? 2u : 1u)) {
              llvm::raw_string_ostream Dump(Unbound);
              Pipeline::dumpLowIR(Result.LowFuncs, Dump);
              Pipeline::dumpMedIR(Result.MedFuncs, Dump);
            }
            ASSERT_EQ(BoundCalls, Chain ? 2u : 1u) << Unbound;
            CEmitterOptions COptions;
            COptions.TheArch = Image.Arch;
            COptions.Format = Image.Format;
            COptions.Image = &Image;
            COptions.RecordDefinitions =
                [&](const std::vector<TypeRef> &Records) {
                  return Context.definitions(Records);
                };
            std::string Source;
            llvm::raw_string_ostream Out(Source);
            if (LLVM) {
              ASSERT_TRUE(Result.LlvmModule);
              const auto *TargetFunction =
                  Result.LlvmModule->getFunction(Callee);
              ASSERT_NE(TargetFunction, nullptr);
              ASSERT_EQ(TargetFunction->arg_size(), 11u);
              EXPECT_TRUE(isAAPCS64HFAArray(
                  TargetFunction->getFunctionType()->getParamType(7)));
              EXPECT_TRUE(isAAPCS64HFAArray(
                  TargetFunction->getFunctionType()->getParamType(10)));
              ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, COptions,
                                              &Debug, &Image));
              std::string Selected;
              llvm::raw_string_ostream SelectedOut(Selected);
              const auto *Entry =
                  Result.LlvmModule->getFunction("record_probe");
              ASSERT_NE(Entry, nullptr);
              ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, SelectedOut,
                                              COptions, &Debug, &Image, Entry));
              const auto SelectedFile = Root + "/selected.c";
              write(SelectedFile, Selected);
              for (const char *COptimization : {"-O0", "-O2"})
                ASSERT_TRUE(
                    execute(Compiler,
                            {Compiler, Target, "-std=gnu11", COptimization,
                             "-Werror=strict-prototypes", "-ffreestanding",
                             "-fno-builtin", "-fno-strict-aliasing",
                             NativeInclude, "-fsyntax-only", SelectedFile},
                            Errors))
                    << Selected;
            } else {
              ASSERT_TRUE(
                  HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
            }
            const std::string Pointer =
                Source.find("record_probe(void*") == std::string::npos
                    ? "(uintptr_t)"
                    : "(void*)";
            std::string OutputChecks =
                "out[0] != 23 || out[" + std::to_string(Count + 1) + "] != 79";
            for (unsigned I = 0; I < Count; ++I)
              OutputChecks +=
                  " || out[" + std::to_string(I + 1) + "] != " + R[I];
            write(Generated,
                  Source +
                      "\nextern unsigned observed_calls(void);\nint main(void) "
                      "{\n" +
                      Word + " out[" + std::to_string(Count + 2) +
                      "] = {23}; out[" + std::to_string(Count + 1) +
                      "] = 79; record_probe(" + Pointer + "&out[1]);\n" +
                      "return observed_calls() != " + (Chain ? "2" : "1") +
                      " || " + OutputChecks + "; }\n");
            for (const char *COptimization : {"-O0", "-O2"}) {
              SCOPED_TRACE(COptimization);
              if (ExecuteAArch64) {
                ASSERT_TRUE(execute(
                    Compiler,
                    {Compiler, "--target=aarch64-linux-gnu", "-std=gnu11",
                     COptimization, "-ffreestanding", "-fno-builtin",
                     "-fno-strict-aliasing", "-fno-stack-protector",
                     "-nostdlib", "-static", "-fuse-ld=lld", "-Wl,-e,_start",
                     NativeInclude, Include, Generated, Oracle, Runtime, "-o",
                     Product},
                    Errors))
                    << Source;
                ASSERT_TRUE(
                    Emulator.empty()
                        ? execute(Product, {Product}, Errors)
                        : execute(Emulator, {Emulator, Product}, Errors))
                    << Source;
                continue;
              }
              ASSERT_TRUE(execute(
                  Compiler,
                  {Compiler, Target, "-std=gnu11", COptimization,
                   "-Werror=strict-prototypes", "-ffreestanding",
                   "-fno-builtin", "-fno-strict-aliasing", NativeInclude,
                   Include, "-c", Generated, "-o", NativeObject},
                  Errors))
                  << Source;
              // The synthetic API deliberately differs from libc memcpy.
              // Compile its alias without interposing it on the host runtime.
              if (HeaderCollision)
                continue;
              ASSERT_TRUE(execute(Compiler,
                                  {Compiler, "-std=gnu11", COptimization,
                                   "-fno-builtin", "-fno-strict-aliasing",
                                   "-fsanitize=address,undefined", Include,
                                   Generated, Oracle, "-o", Product},
                                  Errors))
                  << Source;
              ASSERT_TRUE(execute(Product, {Product}, Errors)) << Source;
            }
          }
        }
      }
    }
  }
#endif
}

TEST(RecordCallContract,
     WindowsStackedHFAsPreserveGroupsAndFollowingArguments) {
  checkWindowsStackedHFAs(false, false);
}

TEST(RecordCallContract, WindowsStackedHFAImportSlotsPreserveCompleteCalls) {
  checkWindowsStackedHFAs(false, true);
}

TEST(RecordCallContract, WindowsHFAProjectionsExecuteOnAArch64) {
  checkWindowsStackedHFAs(true, false);
}

TEST(RecordCallContract, WindowsHFAImportSlotProjectionsExecuteOnAArch64) {
  checkWindowsStackedHFAs(true, true);
}

TEST(RecordCallContract, LocalHFAImportSlotsPreserveCompleteCalls) {
  checkWindowsStackedHFAs(false, true, true);
}

TEST(RecordCallContract, LocalHFAImportSlotProjectionsExecuteOnAArch64) {
  checkWindowsStackedHFAs(true, true, true);
}

TEST(RecordCallContract, LocalHFADeclarationsSurviveCHeaderNameCollisions) {
  checkWindowsStackedHFAs(false, true, true, true);
}
} // namespace

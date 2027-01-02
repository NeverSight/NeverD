//===- SysVCallContractTests.cpp - System V call arguments and returns ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// The shapes of QtXml's QDomNode::save and QDomNode::isDocument (x86-64
// System V): a method passes its incoming `this` on in RDI without writing it,
// a virtual call takes the object a dominating block loaded into RDI, and a
// void method returns without writing RAX on one path while it tail-calls on
// the others.  Also xxd's: wrappers pass their arguments straight to a libc
// import, and end at a helper that never returns.  Mach-O images follow
// the same convention.
//
//===----------------------------------------------------------------------===//

#include "../../../lib/pipeline/PipelineCallAbiDetail.h"
#include "../../../lib/pipeline/PipelineLowIRDetail.h"
#include "LocalTypesDebugContext.h"
#include "PointerCallText.h"
#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/types/HeaderLibrary.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/BinaryFormat/MachO.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/Regex.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {
using namespace neverd;

constexpr va_t Text = 0x401000;

/// No debug information: the header library alone declares routines.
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
/// Debug information that lists Functions and nothing else.
class ListedFunctions final : public DebugContext {
public:
  std::vector<FunctionSym> Functions;
  std::optional<FunctionSym> resolveFunction(va_t Address) const override {
    for (const FunctionSym &Function : Functions)
      if (Function.Addr == Address)
        return Function;
    return {};
  }
  std::optional<VariableSym> resolveVariable(va_t, int64_t) const override {
    return {};
  }
  std::optional<TypeSym> resolveType(uint64_t) const override { return {}; }
  std::optional<SourceLoc> sourceLocation(va_t) const override { return {}; }
  std::vector<FunctionSym> allFunctions() const override { return Functions; }
  bool hasInfo() const override { return true; }
};
constexpr va_t IsDoc = Text;
constexpr va_t Save = Text + 0x40;
constexpr va_t Helper = Text + 0x80;
constexpr va_t Helper2 = Text + 0xA0;

void put(std::vector<uint8_t> &Code, va_t At, std::vector<uint8_t> Bytes) {
  std::copy(Bytes.begin(), Bytes.end(), Code.begin() + (At - Text));
}

uint8_t rel8(va_t From, va_t To) {
  return static_cast<uint8_t>(static_cast<int8_t>(To - From));
}

std::vector<uint8_t> rel32(va_t Next, va_t To) {
  const uint32_t Delta = static_cast<uint32_t>(To - Next);
  return {static_cast<uint8_t>(Delta), static_cast<uint8_t>(Delta >> 8),
          static_cast<uint8_t>(Delta >> 16), static_cast<uint8_t>(Delta >> 24)};
}

BinaryImage makeImage(BinaryFormat Format = BinaryFormat::ELF) {
  std::vector<uint8_t> Code(0xC0, 0xCC);
  // is_doc(node): rdi = node->impl; return impl && impl->vtbl[11](impl) == 9.
  put(Code, IsDoc, {0x48, 0x8B,
                    0x3F, // mov rdi, [rdi]
                    0x48, 0x85,
                    0xFF,                              // test rdi, rdi
                    0x74, rel8(IsDoc + 8, IsDoc + 29), // je none
                    0x48, 0x83,
                    0xEC, 0x08, // sub rsp, 8
                    0x48, 0x8B,
                    0x07, // mov rax, [rdi]
                    0xFF, 0x50,
                    0x58, // call [rax+0x58]
                    0x83, 0xF8,
                    0x09, // cmp eax, 9
                    0x0F, 0x94,
                    0xC0, // sete al
                    0x48, 0x83,
                    0xC4, 0x08, // add rsp, 8
                    0xC3,       // ret
                    0x31, 0xC0, // none: xor eax, eax
                    0xC3});     // ret
  // save(node): if (!node->impl) return; tail-call helper or helper2 with
  // node->impl after is_doc(node), which receives node untouched in RDI.
  std::vector<uint8_t> SaveCode = {0x48, 0x83,
                                   0x3F, 0x00, // cmp qword [rdi], 0
                                   0x74, rel8(Save + 6, Save + 37), // je done
                                   0x53,                            // push rbx
                                   0x48, 0x89,
                                   0xFB,  // mov rbx, rdi
                                   0xE8}; // call is_doc
  for (uint8_t B : rel32(Save + 15, IsDoc))
    SaveCode.push_back(B);
  for (uint8_t B : std::vector<uint8_t>{0x84, 0xC0, // test al, al
                                        0x74, rel8(Save + 19, Save + 28), 0x48,
                                        0x8B, 0x3B, // mov rdi, [rbx]
                                        0x5B,       // pop rbx
                                        0xE9})      // jmp helper
    SaveCode.push_back(B);
  for (uint8_t B : rel32(Save + 28, Helper))
    SaveCode.push_back(B);
  for (uint8_t B :
       std::vector<uint8_t>{0x48, 0x8B, 0x3B, // other: mov rdi,[rbx]
                            0x5B,             // pop rbx
                            0xE9})            // jmp helper2
    SaveCode.push_back(B);
  for (uint8_t B : rel32(Save + 37, Helper2))
    SaveCode.push_back(B);
  SaveCode.push_back(0xC3); // done: ret, RAX never written
  put(Code, Save, SaveCode);
  // helper(impl): impl->field8 = 1; helper2 stores 2.
  put(Code, Helper, {0xC7, 0x47, 0x08, 0x01, 0x00, 0x00, 0x00, 0xC3});
  put(Code, Helper2, {0xC7, 0x47, 0x08, 0x02, 0x00, 0x00, 0x00, 0xC3});

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = Format;
  Img.Base = 0x400000;
  Img.Entry = Save;
  Segment Seg;
  Seg.Name = ".text";
  Seg.VA = Text;
  Seg.Size = Code.size();
  Seg.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Seg.Data = std::move(Code);
  Img.Segments.push_back(std::move(Seg));
  const std::pair<va_t, uint64_t> Funcs[] = {
      {IsDoc, 32}, {Save, 38}, {Helper, 8}, {Helper2, 8}};
  const char *Names[] = {"is_doc", "save", "helper", "helper2"};
  for (unsigned I = 0; I < 4; ++I) {
    Symbol Function = Symbol::makeFunc(Funcs[I].first, Funcs[I].second);
    // A Mach-O symbol spells a C name with a leading underscore.
    Function.Name =
        (Format == BinaryFormat::MachO ? "_" : "") + std::string(Names[I]);
    Img.Symbols.push_back(std::move(Function));
    Img.KnownCodeRanges.push_back(
        {Funcs[I].first, Funcs[I].first + Funcs[I].second});
  }
  return Img;
}

std::string lift(BinaryFormat Format = BinaryFormat::ELF) {
  BinaryImage Img = makeImage(Format);
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  for (va_t Entry : {IsDoc, Save, Helper, Helper2})
    Opts.OnlyFunctionEntries.insert(Entry);
  auto Result = Pipeline().run(Img, Ctx, Opts);
  EXPECT_TRUE(Result.Success) << Result.Error;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
  return Source;
}

/// The text of function \p Name's definition.
std::string body(const std::string &Source, const std::string &Name) {
  // The definition's line starts unindented and opens the body; a
  // declaration's ends in ';', a call's is indented.
  size_t At = Source.find(" " + Name + "(");
  while (At != std::string::npos) {
    const size_t Begin = Source.rfind('\n', At) + 1;
    const size_t End = Source.find('\n', At);
    if (Source[Begin] != ' ' && End != std::string::npos &&
        Source[End - 1] == '{')
      break;
    At = Source.find(" " + Name + "(", At + 1);
  }
  if (At == std::string::npos)
    return {};
  const size_t Open = Source.find('{', At);
  const size_t Close = Source.find("\n}", Open);
  if (Open == std::string::npos || Close == std::string::npos)
    return {};
  return Source.substr(Source.rfind('\n', At) + 1,
                       Close + 2 - (Source.rfind('\n', At) + 1));
}

/// How many parameters the first declaration of function \p Name lists.
size_t declaredParameters(const std::string &Source, const std::string &Name) {
  const size_t At = Source.find(" " + Name + "(");
  if (At == std::string::npos)
    return 0;
  const size_t Open = At + Name.size() + 2;
  const std::string List = Source.substr(Open, Source.find(')', Open) - Open);
  if (List.empty() || List == "void")
    return 0;
  return static_cast<size_t>(std::count(List.begin(), List.end(), ',')) + 1;
}

void compileAndRun(const std::string &Source, bool NeedsCallerFrame = false) {
#ifdef NEVERD_TEST_CLANG
  const std::string Compiler = NEVERD_TEST_CLANG;
#else
  const auto Program = llvm::sys::findProgramByName("clang");
  ASSERT_TRUE(bool(Program)) << "clang is required for emitted C execution";
  const std::string Compiler = *Program;
#endif
  llvm::SmallString<128> Directory;
  ASSERT_FALSE(
      llvm::sys::fs::createUniqueDirectory("neverd-sysv-call", Directory));
  const llvm::scope_exit Cleanup(
      [&] { llvm::sys::fs::remove_directories(Directory); });
  llvm::SmallString<128> SourcePath(Directory), BinaryPath(Directory),
      ErrorPath(Directory);
  llvm::sys::path::append(SourcePath, "program.c");
  llvm::sys::path::append(BinaryPath, "program.exe");
  llvm::sys::path::append(ErrorPath, "program.err");
  std::error_code EC;
  {
    llvm::raw_fd_ostream Out(SourcePath, EC);
    ASSERT_FALSE(EC);
    Out << Source;
  }
  const std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, std::nullopt, ErrorPath.str()};
#ifdef _WIN32
  // Retain both sanitizers. The static ASan runtime cannot intercept some
  // current UCRT math prologues; Clang's own dynamic runtime supports them.
  // Keep that DLL beside this test's executable, without changing PATH or
  // copying runtime files into another test's temporary directory.
  llvm::SmallString<128> RuntimePath(Directory);
  llvm::sys::path::append(RuntimePath, "runtime.txt");
  const std::optional<llvm::StringRef> RuntimeRedirects[] = {
      std::nullopt, RuntimePath.str(), ErrorPath.str()};
  ASSERT_EQ(
      llvm::sys::ExecuteAndWait(
          Compiler,
          {Compiler,
           "-print-file-name=lib/windows/clang_rt.asan_dynamic-x86_64.dll"},
          std::nullopt, RuntimeRedirects, 30),
      0);
  auto Runtime = llvm::MemoryBuffer::getFile(RuntimePath);
  ASSERT_TRUE(bool(Runtime));
  llvm::SmallString<128> RuntimeCopy(Directory);
  llvm::sys::path::append(RuntimeCopy, "clang_rt.asan_dynamic-x86_64.dll");
  ASSERT_FALSE(
      llvm::sys::fs::copy_file((*Runtime)->getBuffer().trim(), RuntimeCopy));
#endif
  for (const char *Optimization : {"-O0", "-O2"}) {
    llvm::SmallVector<llvm::StringRef, 12> Arguments{
        Compiler,
        "-std=c11",
        Optimization,
        "-fsanitize=undefined,address",
        "-fno-sanitize-recover=undefined",
        "-Werror=uninitialized",
        "-Werror=return-type"};
#ifdef NEVERD_TEST_GETTEXT_INCLUDE
    Arguments.push_back("-I" NEVERD_TEST_GETTEXT_INCLUDE);
#endif
#if defined(__APPLE__) && defined(__aarch64__)
    // These x86-64 fixtures retain MXCSR and x86 floating-point helpers.
    // Compile for their ISA and execute with Rosetta on Apple Silicon.
    Arguments.push_back("-arch");
    Arguments.push_back("x86_64");
#endif
#ifdef _WIN32
    Arguments.push_back("-shared-libasan");
#endif
    std::string Error;
    int Result = source_call_execution_test::compileProgram(
        Arguments, SourcePath, BinaryPath, Redirects, 60, Error,
        NeedsCallerFrame);
    auto Errors = llvm::MemoryBuffer::getFile(ErrorPath);
    ASSERT_EQ(Result, 0) << Error
                         << (Errors ? (*Errors)->getBuffer().str() : "") << '\n'
                         << Source;
    Result = llvm::sys::ExecuteAndWait(BinaryPath, {BinaryPath}, std::nullopt,
                                       Redirects, 30, 0, &Error);
#if defined(__APPLE__) && defined(__aarch64__)
    if (Result == -1 &&
        llvm::StringRef(Error).contains("Bad CPU type in executable"))
      GTEST_SKIP() << "x86-64 execution requires an available Rosetta runtime";
#endif
    Errors = llvm::MemoryBuffer::getFile(ErrorPath);
    ASSERT_EQ(Result, 0) << Error
                         << (Errors ? (*Errors)->getBuffer().str() : "") << '\n'
                         << Source;
  }
}

TEST(SysVCallContract, PassThroughThisAndUndefinedReturnPathsStayFaithful) {
  const std::string Source = lift();
  const std::string SaveBody = body(Source, "save");
  const std::string IsDocBody = body(Source, "is_doc");
  ASSERT_FALSE(SaveBody.empty()) << Source;
  ASSERT_FALSE(IsDocBody.empty()) << Source;
  // A path that leaves RAX as the caller left it makes save void, and its
  // tail calls still run.
  EXPECT_EQ(SaveBody.rfind("void save(", 0), 0u) << SaveBody;
  EXPECT_EQ(SaveBody.find("unknown return value"), std::string::npos)
      << SaveBody;
  EXPECT_NE(SaveBody.find("helper("), std::string::npos) << SaveBody;
  EXPECT_NE(SaveBody.find("helper2("), std::string::npos) << SaveBody;
  // is_doc reads the RDI save never wrote: the call passes save's own node.
  EXPECT_EQ(SaveBody.find("is_doc()"), std::string::npos) << SaveBody;
  EXPECT_NE(SaveBody.find("is_doc("), std::string::npos) << SaveBody;
  // The virtual call takes the object the dominating block loaded into RDI.
  EXPECT_EQ(IsDocBody.find("+ 0x58)))()"), std::string::npos) << IsDocBody;
  compileAndRun(Source + R"(
static uint64_t document_type(void *self) { return self ? 9 : 0; }
static uint64_t element_type(void *self) { return self ? 1 : 0; }
struct impl {
  void **vtbl;
  int32_t field8;
};
int main(void) {
  void *document_vtbl[12] = {0}, *element_vtbl[12] = {0};
  document_vtbl[11] = (void *)document_type;
  element_vtbl[11] = (void *)element_type;
  struct impl document = {document_vtbl, 0}, element = {element_vtbl, 0};
  struct impl *documentNode = &document, *elementNode = &element, *null = 0;
  save(&documentNode);
  save(&elementNode);
  save(&null);
  return document.field8 == 1 && element.field8 == 2 ? 0 : 1;
}
)");
}

TEST(SysVCallContract, MachOCallsPassTheRegistersTheirCalleesRead) {
  // Apple's x86-64 convention is the System V one: is_doc reads the RDI save
  // never wrote, so the call passes save's own node there as on ELF.
  const std::string Source = lift(BinaryFormat::MachO);
  const std::string SaveBody = body(Source, "save");
  ASSERT_FALSE(SaveBody.empty()) << Source;
  EXPECT_EQ(SaveBody.find("is_doc()"), std::string::npos) << SaveBody;
  EXPECT_NE(SaveBody.find("is_doc("), std::string::npos) << SaveBody;
}

TEST(SysVCallContract, ALowByteWriteIsTheReturnValueOnEveryPath) {
  // is_small(c): al = 0, set to 1 only for 1 <= c <= 4.  A comparison chain
  // reaches one shared ret, where AL merges, and one fall-through ret that
  // returns the cleared AL directly.  RAX above AL is the caller's.
  constexpr va_t IsZero = 0x401000;
  std::vector<uint8_t> Code = {0x30, 0xC0,             // xor al, al
                               0x40, 0x84, 0xFF,       // test dil, dil
                               0x74, 0x25,             // je done
                               0x40, 0x80, 0xFF, 0x04, // cmp dil, 4
                               0x76, 0x1D,             // jbe set
                               0x40, 0x80, 0xFF, 0x10, // cmp dil, 0x10
                               0x74, 0x19,             // je done
                               0x40, 0x80, 0xFF, 0x18, // cmp dil, 0x18
                               0x74, 0x13,             // je done
                               0x40, 0x80, 0xFF, 0x4F, // cmp dil, 0x4f
                               0x76, 0x0D,             // jbe done
                               0x40, 0x80, 0xFF, 0x51, // cmp dil, 0x51
                               0x76, 0x07,             // jbe done
                               0x40, 0x80, 0xC7, 0x08, // add dil, 8
                               0xC3,                   // ret
                               0xB0, 0x01,             // set: mov al, 1
                               0xC3};                  // done: ret
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Img.Base = 0x400000;
  Img.Entry = IsZero;
  Segment Seg;
  Seg.Name = ".text";
  Seg.VA = IsZero;
  Seg.Size = Code.size();
  Seg.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Seg.Data = Code;
  Img.Segments.push_back(std::move(Seg));
  Symbol Function = Symbol::makeFunc(IsZero, Code.size());
  Function.Name = "is_zero";
  Img.Symbols.push_back(std::move(Function));
  Img.KnownCodeRanges.push_back({IsZero, IsZero + Code.size()});
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries.insert(IsZero);
  auto Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
  EXPECT_EQ(Source.find("unknown return value"), std::string::npos) << Source;
  compileAndRun(Source + R"(
int main(void) {
  for (int c = 0; c < 256; ++c)
    if ((uint8_t)is_zero(c) != (c >= 1 && c <= 4))
      return 1;
  return 0;
}
)");
}

/// An x86-64 ELF image with \p Code at Text, the given function symbols, and
/// the imports \p Imports bound to consecutive slots at 0x403000, each with
/// a PLT-style stub `jmp [slot]` at the address paired with it.
BinaryImage
makeImportImage(std::vector<uint8_t> Code,
                const std::vector<std::pair<va_t, const char *>> &Functions,
                const std::vector<std::pair<va_t, const char *>> &Imports) {
  constexpr va_t Got = 0x403000;
  for (size_t I = 0; I < Imports.size(); ++I) {
    const va_t Stub = Imports[I].first;
    std::vector<uint8_t> Jump = {0xFF, 0x25}; // jmp [rip + slot]
    for (uint8_t B : rel32(Stub + 6, Got + 8 * I))
      Jump.push_back(B);
    put(Code, Stub, Jump);
  }
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Img.Base = 0x400000;
  Img.Entry = Text;
  Segment Seg;
  Seg.Name = ".text";
  Seg.VA = Text;
  Seg.Size = Code.size();
  Seg.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Seg.Data = std::move(Code);
  Img.Segments.push_back(std::move(Seg));
  if (!Imports.empty()) {
    Segment GotSeg;
    GotSeg.Name = ".got";
    GotSeg.VA = Got;
    GotSeg.Size = GotSeg.FileSz = 8 * Imports.size();
    GotSeg.Data.resize(GotSeg.Size);
    GotSeg.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Img.Segments.push_back(std::move(GotSeg));
  }
  for (size_t I = 0; I < Imports.size(); ++I) {
    Import Imp;
    Imp.Module = "libc.so.6";
    Imp.Name = Imports[I].second;
    Imp.IATAddr = Got + 8 * I;
    Img.Imports.push_back(std::move(Imp));
    EXPECT_TRUE(Img.recordImportStub(Imports[I].first, I));
  }
  for (const auto &[Entry, Name] : Functions) {
    Symbol Function = Symbol::makeFunc(Entry);
    Function.Name = Name;
    Img.Symbols.push_back(std::move(Function));
  }
  return Img;
}

TEST(SysVCallContract, AFixedFailureCallDoesNotConsumeTheIncomingPointer) {
  enum Case {
    Fixed,
    Header,
    Returning,
    Unbound,
    WithArgument,
    Indirect,
    UserType,
    OtherType,
    Variadic,
    ExtraInput,
    NoProof,
    NoReturnOnly
  };
  constexpr va_t Reader = Text + 0x80, Stop = Text + 0x90;
  for (auto Kind :
       {Fixed, Header, Returning, Unbound, WithArgument, Indirect, UserType,
        OtherType, Variadic, ExtraInput, NoProof, NoReturnOnly}) {
    SCOPED_TRACE(static_cast<unsigned>(Kind));
    class Prototypes final : public NullDebugContext {
    public:
      Case Kind = Fixed;
      std::optional<FunctionSym>
      resolvePrototype(llvm::StringRef Name) const override {
        FunctionSym S;
        S.Name = Name.str();
        S.PrototypeFromHeader = true;
        if (Name == "read_text") {
          S.ReturnType = NdType::makeInt(4);
          S.Params = {{"text", NdType::makePtr(NdType::makeInt(1))}};
          return S;
        }
        if (Name != "__stack_chk_fail" ||
            (Kind != OtherType && Kind != Variadic && Kind != Header))
          return std::nullopt;
        S.ReturnType = NdType::makeVoid();
        S.IsVariadic = Kind == Variadic;
        if (Kind == OtherType)
          S.Params = {{"status", NdType::makeInt(4)}};
        return S;
      }
    } Debug;
    Debug.Kind = Kind;
    std::vector<std::pair<va_t, const char *>> Imports = {
        {Reader, "read_text"}};
    if (Kind != Unbound)
      Imports.emplace_back(Stop, Kind == WithArgument   ? "exit"
                                 : Kind == NoReturnOnly ? "some_fatal"
                                                        : "__stack_chk_fail");
    auto Img = makeImportImage(std::vector<uint8_t>(0xA0, 0xCC),
                               {{Text, "report"}}, Imports);
    MedVar P;
    P.Kind = MedVar::Param;
    P.Id = 0;
    P.RegOff = x86reg::RDI;
    P.Size = 8;
    P.TheArch = Arch::X64;
    PipelineResult R;
    auto &F = R.MedFuncs.emplace_back();
    F.Entry = Text;
    F.Params = {P};
    F.TypedParams = {{"arg0", NdType::makeInt(8)}};
    auto &Block = F.Blocks.emplace_back();
    Block.Id = 0;
    if (Kind != NoProof) {
      R.CallEntryIntegerArguments.try_emplace(Reader);
      auto &Use = Block.Ops.emplace_back();
      Use.Opcode = NdOp::CALL;
      Use.addInput(MedVar::makeConst(Reader, 8));
      Use.addInput(P);
    }
    auto &End = Block.Ops.emplace_back();
    End.Opcode = Kind == Indirect ? NdOp::INDIR_CALL : NdOp::CALL;
    End.addInput(MedVar::makeConst(Stop, 8));
    End.DoesNotReturn = Kind != Returning;
    if (Kind == ExtraInput)
      End.addInput(P);
    if (Kind == UserType)
      R.CallUserPrototypes.insert(Stop);
    refineSourcePointerParameters(Img, R, &Debug);
    const auto &T = F.TypedParams.front().Type;
    ASSERT_TRUE(T);
    if (Kind == Fixed || Kind == Header) {
      ASSERT_EQ(T->Kind, NdTypeKind::Ptr);
      ASSERT_TRUE(T->Pointee);
      EXPECT_EQ(T->Pointee->Size, 1u);
    } else {
      EXPECT_EQ(T->Kind, NdTypeKind::Int);
    }
    EXPECT_EQ(End.NumInputs, Kind == ExtraInput ? 2u : 1u);
    EXPECT_FALSE(End.ExactArguments);
  }
}

TEST(SysVCallContract, AStreamStaysTheHeadersFilePointer) {
  constexpr va_t Print = Text + 0x100, Format = Text + 0x1000;
  enum Call { Stream, Checked, Descriptor, User, OtherHeader };
  for (auto Kind : {Stream, Checked, Descriptor, User, OtherHeader}) {
    SCOPED_TRACE(int(Kind));
    const bool Fortified = Kind == Checked;
    const char *Name = Fortified            ? "__fprintf_chk"
                       : Kind == Descriptor ? "dprintf"
                                            : "fprintf";
    std::vector<uint8_t> Code = {0x53}; // push rbx
    if (Fortified)
      llvm::append_range(Code,
                         std::array<uint8_t, 5>{0xBE, 1, 0, 0, 0}); // mov esi,1
    llvm::append_range(
        Code, std::array<uint8_t, 3>{
                  0x48, 0x8D, static_cast<uint8_t>(Fortified ? 0x15 : 0x35)});
    llvm::append_range(
        Code, rel32(Text + Code.size() + 4, Format)); // lea rdx/rsi,[rip + fmt]
    llvm::append_range(Code,
                       std::array<uint8_t, 8>{
                           static_cast<uint8_t>(Fortified ? 0xB9 : 0xBA), 7, 0,
                           0, 0, 0x31, 0xC0, 0xE8}); // value, xor eax,eax; call
    llvm::append_range(Code, rel32(Text + Code.size() + 4, Print));
    Code.push_back(0x5B);
    Code.push_back(0xC3);
    Code.resize(0x120, 0xCC);
    auto Img = makeImportImage(std::move(Code), {{Text, "write_count"}},
                               {{Print, Name}});
    auto &Literal = Img.Segments.emplace_back();
    Literal.VA = Format;
    Literal.Name = ".rodata";
    Literal.Flags = SegmentFlags::Readable;
    Literal.Data = {'%', 'u', 0};
    Literal.Size = Literal.FileSz = Literal.Data.size();
    class Context final : public NullDebugContext {
    public:
      Call Mode = Stream;
      std::optional<FunctionSym>
      resolvePrototype(llvm::StringRef Name) const override {
        if ((Mode != User && Mode != OtherHeader) || Name != "fprintf")
          return std::nullopt;
        FunctionSym F;
        F.Name = Name.str();
        F.Params = {{"handle", NdType::makeInt(8)},
                    {"format", NdType::makePtr(NdType::makeInt(1))}};
        if (Mode == OtherHeader) {
          F.PrototypeFromHeader = true;
          F.Params.front().second = NdType::makePtr(NdType::makeInt(1));
        }
        F.ReturnType = NdType::makeInt(4);
        F.IsVariadic = true;
        return F;
      }
    } Debug;
    Debug.Mode = Kind;
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Ctx;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text};
      Options.LiftMode = Options.SourceProjection = LLVM;
      auto Result = Pipeline().run(Img, Ctx, Options, &Debug);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      const auto &F = Result.MedFuncs.front();
      ASSERT_FALSE(F.TypedParams.empty());
      const auto &T = F.TypedParams.front().Type;
      const bool File = T && T->Kind == NdTypeKind::Ptr && T->Pointee &&
                        T->Pointee->SourceName == "FILE";
      const bool Expected = Kind == Stream || Kind == Checked;
      EXPECT_EQ(File, Expected);
      if (!Expected)
        continue;
      CEmitterOptions Emit;
      Emit.TheArch = Img.Arch;
      Emit.Format = Img.Format;
      Emit.Image = &Img;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      ASSERT_TRUE(
          LLVM ? Result.LlvmModule &&
                     LLVMCEmitter().emit(*Result.LlvmModule, Out, Emit, &Debug,
                                         &Img)
               : HighCEmitter().emit(Result.HighFuncs, Out, Emit, &Debug));
      EXPECT_NE(Source.find("write_count(FILE"), std::string::npos) << Source;
      EXPECT_NE(Source.find("#include <stdio.h>"), std::string::npos);
      EXPECT_EQ(Source.find("typedef struct FILE"), std::string::npos);
      source_call_execution_test::checkPosixSyntax(Source);
    }
  }
}

TEST(SysVCallContract, TheMessageAndItsSubstitutionHaveSeparateEvidence) {
  enum Example {
    Register,
    Spill,
    DifferentFormat,
    NoOwner,
    UnknownFormat,
    Overwritten,
    Writable,
    IntegerUse,
    NoConversion,
    NullItem,
    ExtraValue,
    SplitFrame,
    HeaderFormat,
    OtherPrototype
  };
  for (Example Kind :
       {Register, Spill, DifferentFormat, NoOwner, UnknownFormat, Overwritten,
        Writable, IntegerUse, NoConversion, NullItem, ExtraValue, SplitFrame,
        HeaderFormat, OtherPrototype}) {
    SCOPED_TRACE(int(Kind));
    constexpr va_t Lookup = Text + 0x100;
    constexpr va_t Print = Text + 0x110;
    constexpr va_t Literal = Text + 0x1000;
    const bool Stack = Kind == Spill || Kind == Overwritten;
    std::vector<uint8_t> Code(0x120, 0xCC);
    std::vector<uint8_t> Body;
    auto Emit = [&](std::initializer_list<uint8_t> Bytes) {
      llvm::append_range(Body, Bytes);
    };
    auto Call = [&](va_t Target) {
      Emit({0xE8});
      llvm::append_range(Body, rel32(Text + Body.size() + 4, Target));
    };
    if (Stack) {
      Emit({0x55, 0x48, 0x89, 0xE5,         // push rbp; mov rbp, rsp
            0x48, 0x83, 0xEC, 0x20,         // sub rsp, 32
            0x48, 0x89, 0x7D, 0xF8,         // mov [rbp - 8], rdi
            0x48, 0x89, 0x75, 0xE8,         // mov [rbp - 24], rsi
            0x48, 0x83, 0x7D, 0xF8, 0x00}); // cmp qword [rbp - 8], 0
    } else {
      Emit({0x53, 0x48, 0x85, 0xFF}); // push rbx; test rdi, rdi
    }
    Emit({0x74, 0});
    size_t Branch = Body.size() - 1;
    if (Stack)
      Emit({0x48, 0x8B, 0x7D, 0xF8}); // mov rdi, [rbp - 8]
    else
      Emit({0x48, 0x89, 0xF3}); // mov rbx, rsi
    Call(Lookup);
    if (Kind == Overwritten)
      Emit({0xC6, 0x45, 0xEB, 1}); // mov byte [rbp - 21], 1
    if (Stack)
      Emit({0x48, 0x8B, 0x75, 0xE8}); // mov rsi, [rbp - 24]
    else if (Kind == IntegerUse)
      Emit({0x48, 0x8D, 0x73, 0x01}); // lea rsi, [rbx + 1]
    else
      Emit({0x48, 0x89, 0xDE});           // mov rsi, rbx
    Emit({0x48, 0x89, 0xC7, 0x31, 0xC0}); // mov rdi, rax; xor eax, eax
    Call(Print);
    Body[Branch] = rel8(Branch + 1, Body.size());
    Emit({static_cast<uint8_t>(Stack ? 0xC9 : 0x5B),
          0xC3}); // leave or pop rbx; ret
    put(Code, Text, Body);
    std::vector<std::pair<va_t, va_t>> Ranges;
    for (unsigned I = 0; I < 2; ++I) {
      va_t Caller = Text + 0x80 + I * 0x20;
      Body.resize(Caller - Text, 0xCC);
      Emit({0x48, 0x83, 0xEC, 8}); // sub rsp, 8
      if (!I || Kind != UnknownFormat) {
        Emit({0x48, 0x8D, 0x3D}); // lea rdi, [rip + message]
        llvm::append_range(Body,
                           rel32(Text + Body.size() + 4, Literal + I * 4));
      }
      if (Kind == NullItem && I)
        Emit({0x31, 0xF6}); // xor esi, esi
      if (Kind == ExtraValue && I)
        Emit({0xBE, 1, 0, 0, 0}); // mov esi,1
      Call(Text);
      Emit({0x48, 0x83, 0xC4, 8, 0xC3}); // add rsp,8; ret
      Ranges.emplace_back(Caller, Text + Body.size());
    }
    put(Code, Text, Body);
    auto Img = makeImportImage(std::move(Code), {{Text, "display"}},
                               {{Lookup, "gettext"}, {Print, "printf"}});
    for (auto [Begin, End] : Ranges) {
      if (Kind == NoOwner && Begin == Ranges.back().first)
        continue;
      auto &EH = Img.ExceptionMetadata.Functions.emplace_back();
      EH.Encoding = ExceptionEncoding::DwarfFDE;
      EH.CodeRange = {Begin, End};
    }
    if (Kind == SplitFrame) {
      auto &Other = Img.ExceptionMetadata.Functions.emplace_back();
      Other.Encoding = ExceptionEncoding::DwarfFDE;
      Other.CodeRange = {Ranges.back().first - 1, Ranges.back().second};
    }
    Img.ExceptionMetadata.rebuildIndex();
    Segment Messages;
    Messages.VA = Literal;
    Messages.Name = ".rodata";
    Messages.Flags = SegmentFlags::Readable;
    if (Kind == Writable)
      Messages.Flags = Messages.Flags | SegmentFlags::Writable;
    Messages.Data = {
        '%', 's', 0,
        0,   '%', static_cast<uint8_t>(Kind == DifferentFormat ? 'd' : 's'),
        0};
    if (Kind == NoConversion)
      Messages.Data[0] = '!';
    if (Kind == NoConversion || Kind == NullItem || Kind == ExtraValue)
      Messages.Data[4] = '!';
    Messages.Size = Messages.FileSz = Messages.Data.size();
    Img.Segments.push_back(std::move(Messages));
    class Prototypes final : public NullDebugContext {
    public:
      Example Kind = Register;
      std::optional<FunctionSym>
      resolvePrototype(llvm::StringRef Name) const override {
        if (Name != "printf" ||
            (Kind != HeaderFormat && Kind != OtherPrototype))
          return std::nullopt;
        FunctionSym S;
        S.Name = Name.str();
        S.ReturnType = NdType::makeInt(4);
        S.Params = {{"format", NdType::makePtr(NdType::makeInt(1))}};
        S.IsVariadic = true;
        S.PrototypeFromHeader = Kind == HeaderFormat;
        return S;
      }
    } Debug;
    Debug.Kind = Kind;
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Text};
    auto R = Pipeline().run(Img, Context, Options, &Debug);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 1u);
    const auto &F = R.MedFuncs.front();
    ASSERT_GE(F.TypedParams.size(), 2u);
    auto Character = [](const TypeRef &T) {
      return T && T->Kind == NdTypeKind::Ptr && T->Pointee &&
             T->Pointee->Kind == NdTypeKind::Int && T->Pointee->Size == 1;
    };
    if (Kind != Overwritten)
      EXPECT_TRUE(Character(F.TypedParams[0].Type));
    EXPECT_EQ(Character(F.TypedParams[1].Type),
              Kind == Register || Kind == Spill || Kind == NullItem ||
                  Kind == HeaderFormat);
  }
}

TEST(SysVCallContract, ADiscardedBoundIsNotTheResultOfACountedLoop) {
  enum Case {
    Direct,
    Forwarded,
    Read,
    Exposed,
    ForwardRead,
    ParentRead,
    Partial,
    NoParent,
    Ambiguous,
    Reload,
    Narrow,
    NoBackEdge,
    LowerBound,
    OtherSlot,
    NoUpdate,
    Indirect,
    DifferentLimit,
    Assigned
  };
  constexpr va_t Outer = Text, Wrapper = Text + 0x30, Counter = Text + 0x60,
                 Limit = Text + 0xC0;
  for (auto Kind :
       {Direct, Forwarded, Read, Exposed, ForwardRead, ParentRead, Partial,
        NoParent, Ambiguous, Reload, Narrow, NoBackEdge, LowerBound, OtherSlot,
        NoUpdate, Indirect, DifferentLimit, Assigned}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    std::vector<uint8_t> Code(0xD0, 0xCC);
    // int i=1; while (i <= limit) ++i; leave the comparison load in eax.
    std::vector<uint8_t> Body = {0x55, 0x48, 0x89, 0xE5, 0xC7, 0x45, 0xFC,
                                 1,    0,    0,    0,    0xEB, 4,    0x83,
                                 0x45, 0xFC, 1,    0x8B, 0x05};
    if (Kind == OtherSlot)
      Body[15] = 0xF8;
    if (Kind == NoUpdate)
      Body[16] = 0;
    if (Kind == Indirect) {
      Body.pop_back();
      Body.push_back(0x07); // mov eax,[rdi]
    } else
      llvm::append_range(Body, rel32(Counter + Body.size() + 4, Limit));
    if (Kind == DifferentLimit)
      llvm::append_range(
          Body, std::initializer_list<uint8_t>{0x89, 0xC1, 0x8B, 0x45, 0xF4});
    if (Kind == Narrow)
      Body.push_back(0x66);
    llvm::append_range(Body,
                       std::initializer_list<uint8_t>{0x39, 0x45, 0xFC, 0x7E});
    if (Kind == DifferentLimit)
      Body[Body.size() - 3] = 0x4D; // Compare ECX, return EAX.
    if (Kind == LowerBound)
      Body.back() = 0x7D; // While counter >= limit, not counter <= limit.
    Body.push_back(
        rel8(Counter + Body.size() + 1,
             Kind == NoBackEdge ? Counter + Body.size() + 2 : Counter + 13));
    if (Kind == NoBackEdge)
      Body.push_back(0x90);
    if (Kind == Reload) {
      Body.push_back(0x8B);
      Body.push_back(5);
      llvm::append_range(Body, rel32(Counter + Body.size() + 4, Limit));
    }
    if (Kind == Assigned)
      llvm::append_range(Body,
                         std::initializer_list<uint8_t>{0xB8, 1, 0, 0, 0});
    llvm::append_range(Body, std::initializer_list<uint8_t>{0x5D, 0xC3});
    put(Code, Counter, Body);
    put(Code, Limit, {5, 0, 0, 0});
    std::vector<std::pair<va_t, va_t>> Ranges;
    for (auto At : {Outer, Wrapper}) {
      if (At == Outer && Kind == NoParent)
        continue;
      Body = {0x55, 0x48, 0x89, 0xE5, 0xE8};
      llvm::append_range(Body, rel32(At + 9, At == Outer ? Wrapper : Counter));
      if ((At == Wrapper && (Kind == Read || Kind == ForwardRead)) ||
          (At == Outer && Kind == ParentRead))
        llvm::append_range(Body, std::initializer_list<uint8_t>{0x84, 0xC0});
      if (At == Outer && Kind == Partial)
        llvm::append_range(Body, std::initializer_list<uint8_t>{0xB0, 1});
      if (At == Outer || Kind == Direct || Kind == Read)
        llvm::append_range(Body,
                           std::initializer_list<uint8_t>{0xB8, 2, 0, 0, 0});
      llvm::append_range(Body,
                         std::initializer_list<uint8_t>{0x90, 0xC9, 0xC3});
      put(Code, At, Body);
      if (At != Outer || Kind != Ambiguous)
        Ranges.emplace_back(At, At + Body.size());
    }
    auto Img = makeImportImage(std::move(Code), {{Counter, "count"}}, {});
    if (Kind == Exposed)
      Img.Exports.emplace_back().Addr = Wrapper;
    for (auto [Begin, End] : Ranges) {
      auto &EH = Img.ExceptionMetadata.Functions.emplace_back();
      EH.Encoding = ExceptionEncoding::DwarfFDE;
      EH.CodeRange = {Begin, End};
    }
    Img.ExceptionMetadata.rebuildIndex();
    EmptyDebug Debug;
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Counter};
    const auto R = Pipeline().run(Img, Context, Options, &Debug);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 1u);
    EXPECT_EQ(R.MedFuncs.front().ReturnsNoValue,
              Kind == Direct || Kind == Forwarded);
  }
}

TEST(SysVCallContract, AGuardedDrainNeedsItsCallersToDiscardTheResult) {
  enum Case {
    Ignored,
    Observed,
    Uncalled,
    Exposed,
    Partial,
    Literal,
    Nonzero,
    Mixed,
    Spilled,
    OtherSlot,
    NarrowTest,
    Selected
  };
  constexpr va_t Guard = Text + 0x40, Drain = Text + 0x80, Step = Text + 0xC0;
  for (auto Kind : {Ignored, Observed, Uncalled, Exposed, Partial, Literal,
                    Nonzero, Mixed, Spilled, OtherSlot, NarrowTest, Selected}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    std::vector<uint8_t> Code(0x100, 0xCC);
    std::vector<uint8_t> Body = {0x55, 0x48, 0x89, 0xE5, 0x0F, 0xB6, 0x05};
    llvm::append_range(Body, rel32(Guard + 11, Text + 0xf0));
    llvm::append_range(
        Body, std::initializer_list<uint8_t>{0x84, 0xC0, 0x74, 5, 0xE8});
    llvm::append_range(Body, rel32(Guard + 20, Drain));
    llvm::append_range(Body, std::initializer_list<uint8_t>{0x5D, 0xC3});
    put(Code, Guard, Body);
    if (Kind == Literal)
      put(Code, Drain, {0x31, 0xC0, 0xC3});
    else {
      Body = {0x55, 0x48, 0x89, 0xE5, 0xE8};
      llvm::append_range(Body, rel32(Drain + 9, Step));
      if (Kind == Spilled || Kind == OtherSlot) {
        uint8_t Offset = Kind == Spilled ? 0xF8 : 0xF0;
        llvm::append_range(Body, std::initializer_list<uint8_t>{
                                     0x48, 0x89, 0x45, 0xF8, // mov [rbp-8],rax
                                     0x48, 0x83, 0x7D, Offset,
                                     0, // cmp [rbp+offset],0
                                     0x75, 0xF0, 0x5D, 0xC3});
      } else {
        uint8_t Jump = Kind == Nonzero ? 0x74 : 0x75;
        uint8_t Prefix = Kind == NarrowTest ? 0x90 : 0x48;
        llvm::append_range(
            Body, std::initializer_list<uint8_t>{Prefix, 0x85, 0xC0, Jump, 0xF6,
                                                 0x5D, 0xC3});
      }
      put(Code, Drain, Body);
    }
    put(Code, Step, {0x48, 0x89, 0xf8, 0xC3});
    std::vector<std::pair<va_t, va_t>> Ranges;
    if (Kind != Uncalled)
      for (unsigned I = 0; I < 2; ++I) {
        va_t Caller = Text + I * 0x20;
        Body = {0x55, 0xE8};
        llvm::append_range(Body, rel32(Caller + 6, Guard));
        if (Kind == Observed && I)
          llvm::append_range(Body, std::initializer_list<uint8_t>{0x84, 0xC0});
        if (Kind == Partial && I)
          llvm::append_range(Body, std::initializer_list<uint8_t>{0xB0, 1});
        else
          llvm::append_range(Body,
                             std::initializer_list<uint8_t>{0xB8, 1, 0, 0, 0});
        llvm::append_range(Body, std::initializer_list<uint8_t>{0x5D, 0xC3});
        put(Code, Caller, Body);
        if (Kind != Mixed || !I)
          Ranges.emplace_back(Caller, Caller + Body.size());
      }
    auto Img = makeImportImage(
        std::move(Code), {{Guard, "guard"}, {Drain, "drain"}, {Step, "step"}},
        {});
    if (Kind == Exposed)
      Img.Exports.emplace_back().Addr = Guard;
    for (auto [Begin, End] : Ranges) {
      auto &EH = Img.ExceptionMetadata.Functions.emplace_back();
      EH.Encoding = ExceptionEncoding::DwarfFDE;
      EH.CodeRange = {Begin, End};
    }
    Img.ExceptionMetadata.rebuildIndex();
    EmptyDebug Debug;
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Guard};
    if (Kind == Selected)
      Options.OnlyFunctionEntries.insert(Drain);
    const auto R = Pipeline().run(Img, Context, Options, &Debug);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), Kind == Selected ? 2u : 1u);
    const auto It = llvm::find_if(
        R.MedFuncs, [&](const MedFunc &F) { return F.Entry == Guard; });
    ASSERT_NE(It, R.MedFuncs.end());
    EXPECT_EQ(It->ReturnsNoValue,
              Kind == Ignored || Kind == Spilled || Kind == Selected);
  }
}

TEST(SysVCallContract, FrameArgumentsNeedAProducerAndACompatibleUse) {
  enum Change {
    Bound,
    WrongImport,
    DifferentRecord,
    PartialAlias,
    WrongField,
    NoInterpreter,
    WideRead,
    OtherUse,
    ChangedFlag,
    UnpairedStore,
    ChangedFrame,
    Patched,
    NoFrame,
    BadWriter,
    Spilled,
    SpillRewrite,
    Forwarded,
    ReusedAddress,
    PartialWriter,
    ProducerPatch,
    SecondCaller,
    ChangedObject,
    OtherLibrary,
    DynamicSymbol
  };
  for (auto K : {Bound,        WrongImport,   DifferentRecord, PartialAlias,
                 WrongField,   NoInterpreter, WideRead,        OtherUse,
                 ChangedFlag,  UnpairedStore, ChangedFrame,    Patched,
                 NoFrame,      BadWriter,     Spilled,         SpillRewrite,
                 Forwarded,    ReusedAddress, PartialWriter,   ProducerPatch,
                 SecondCaller, ChangedObject, OtherLibrary,    DynamicSymbol}) {
    SCOPED_TRACE(static_cast<int>(K));
    constexpr va_t Overwrite = Text + 0x118, Peer = Text + 0x140;
    constexpr va_t Inspect = Text + 0x90, Flag = Text + 0xc0,
                   Status = Text + 0x100;
    std::vector<uint8_t> Code(0x180, 0xcc), Body;
    auto Emit = [&](std::initializer_list<uint8_t> Bytes) {
      llvm::append_range(Body, Bytes);
    };
    auto Call = [&](va_t Target) {
      Emit({0xe8});
      llvm::append_range(Body, rel32(Text + Body.size() + 4, Target));
    };
    Emit({0x41, 0x54,                         // push r12
          0x48, 0x81, 0xec, 0xb0, 0,    0, 0, // sub rsp,176
          0x4c, 0x8d, 0x64, 0x24, 0x18,       // lea r12,[rsp+24]
          0xc6, 0x44, 0x24, 0xf,  0,          // mov byte [rsp+15],0
          0x4c, 0x89, 0xe6});                 // mov rsi,r12
    Call(Status);
    Emit({0x85, 0xc0, 0x75, 0}); // test eax,eax; jne done
    const size_t Jump = Body.size() - 1;
    if (K == PartialAlias)
      Emit({0x41, 0xb4, 0x11}); // mov r12b,17
    if (K == ChangedFrame)
      Emit({0x48, 0x83, 0xc4, 8});       // add rsp,8
    Emit({0x48, 0x8d, 0x54, 0x24, 0xf}); // lea rdx,[rsp+15]
    Call(Flag);
    if (K == UnpairedStore)
      Emit({0xc6, 0x44, 0x24, 0xf, 2}); // mov byte [rsp+15],2
    if (K == ChangedObject)
      Emit({0xc7, 0x44, 0x24, 0x30, 0, 0, 0, 0}); // mov dword [rsp+48],0
    Emit({0x0f, 0xb6, 0x54, 0x24, 0xf});          // movzx edx,byte [rsp+15]
    if (K == DifferentRecord)
      Emit({0x48, 0x8d, 0x74, 0x24, 0x20}); // lea rsi,[rsp+32]
    else
      Emit({0x4c, 0x89, 0xe6}); // mov rsi,r12
    Emit({0x31, 0xff});         // xor edi,edi
    Call(Inspect);
    if (K == ChangedFrame)
      Emit({0x48, 0x83, 0xec, 8}); // sub rsp,8
    Body[Jump] = static_cast<uint8_t>(Body.size() - Jump - 1);
    Emit({0x48, 0x81, 0xc4, 0xb0, 0, 0, 0, 0x41, 0x5c, 0xc3});
    put(Code, Text, Body);
    std::vector<uint8_t> Worker = {
        0xc6, 0x02, static_cast<uint8_t>(K == ChangedFlag ? 3 : 1), 0xc3};
    if (K == BadWriter)
      Worker = {0xc6, 0x02, 1, 0xc6, 0x02, 3, 0xc3};
    if (K == PartialWriter)
      Worker = {0x66, 0xc7, 0x02, 1, 0, 0xc3};
    if (K == Spilled || K == SpillRewrite || K == Forwarded ||
        K == ReusedAddress) {
      Worker = {0x48, 0x83, 0xec, 0x18,    // sub rsp,24
                0x48, 0x89, 0x54, 0x24, 8, // mov [rsp+8],rdx
                0xe8};
      llvm::append_range(Worker, rel32(Flag + Worker.size() + 4, Overwrite));
      llvm::append_range(
          Worker,
          std::vector<uint8_t>{
              0x85, 0xc0, 0x75,
              static_cast<uint8_t>(
                  8 + (K == SpillRewrite ? 5 : 0) +
                  (K == ReusedAddress ? 3 : 0))}); // test eax,eax; jne done
      if (K == SpillRewrite)
        llvm::append_range(Worker,
                           std::vector<uint8_t>{0xc6, 0x44, 0x24, 9, 0});
      llvm::append_range(Worker, std::vector<uint8_t>{0x48, 0x8b, 0x44, 0x24,
                                                      8, // mov rax,[rsp+8]
                                                      0xc6, 0x00,
                                                      1}); // mov byte [rax],1
      if (K == ReusedAddress)
        llvm::append_range(Worker, std::vector<uint8_t>{0xc6, 0x00, 7});
      llvm::append_range(Worker, std::vector<uint8_t>{0x31, 0xc0, 0x48, 0x83,
                                                      0xc4, 0x18, 0xc3});
    }
    put(Code, Flag, Worker);
    put(Code, Overwrite,
        {static_cast<uint8_t>(K == Forwarded ? 0x89 : 0x31),
         static_cast<uint8_t>(K == Forwarded ? 0xd0 : 0xd2), 0x31, 0xc0, 0xc3});
    if (K == SecondCaller) {
      std::vector<uint8_t> Other = {0xe8};
      llvm::append_range(Other, rel32(Peer + 5, Inspect));
      Other.push_back(0xc3);
      put(Code, Peer, Other);
    }
    std::vector<uint8_t> Use = {
        0x89,
        0xf8,
        0x85,
        0xff,
        0x75,
        7, // mov eax,edi; test edi,edi; jne done
        static_cast<uint8_t>(K == WideRead   ? 0x85
                             : K == OtherUse ? 0x38
                                             : 0x84),
        static_cast<uint8_t>(
            K == OtherUse ? 0xc2
                          : 0xd2), // test dl,dl or test edx,edx or cmp dl,al
        0x75,
        3,
        0x8b,
        0x46,
        static_cast<uint8_t>(K == WrongField ? 25 : 24),
        0xc3};
    put(Code, Inspect, Use);
    auto Img =
        makeImportImage(std::move(Code), {{Inspect, "inspect_mode"}},
                        {{Status, K == WrongImport ? "ftruncate" : "fstat"}});
    if (K == OtherLibrary || K == DynamicSymbol)
      Img.Imports.front().Module =
          K == OtherLibrary ? "libother.so" : kExternModule.str();
    Img.ELFMetadata.emplace();
    if (K != NoInterpreter)
      Img.ELFMetadata->Interpreter = "/lib64/ld-linux-x86-64.so.2";
    std::vector<std::pair<va_t, size_t>> Frames = {{Text, Body.size()},
                                                   {Flag, Worker.size()},
                                                   {Inspect, Use.size()},
                                                   {Overwrite, 5}};
    if (K == SecondCaller)
      Frames.push_back({Peer, 6});
    for (auto [Entry, Size] : Frames) {
      if (K == NoFrame && Entry == Text)
        continue;
      auto &EH = Img.ExceptionMetadata.Functions.emplace_back();
      EH.Encoding = ExceptionEncoding::DwarfFDE;
      EH.CodeRange = {Entry, Entry + Size};
    }
    if (K == ProducerPatch)
      Img.BytePatchRanges.emplace_back(Flag + 1, 1);
    if (K == Patched)
      Img.BytePatchRanges.emplace_back(Text + 1, 1);
    Img.ExceptionMetadata.rebuildIndex();
    EmptyDebug Debug;
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Inspect};
    auto R = Pipeline().run(Img, Context, Options, &Debug);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.HighFuncs.size(), 1u);
    const auto &P = R.HighFuncs.front().Params;
    ASSERT_EQ(P.size(), 3u);
    ASSERT_TRUE(P[1].Type);
    ASSERT_TRUE(P[2].Type);
    const auto Record = P[1].Type->Pointee;
    const bool StatusInput = Record && Record->Kind == NdTypeKind::Struct &&
                             Record->SourceName == "stat";
    const bool Caller =
        K != NoFrame && K != Patched && K != ChangedFrame && K != SecondCaller;
    EXPECT_EQ(StatusInput, Caller && K != OtherLibrary && K != ChangedObject &&
                               K != WrongImport && K != DifferentRecord &&
                               K != PartialAlias && K != WrongField &&
                               K != NoInterpreter);
    EXPECT_EQ(P[2].Type->SourceName == "_Bool",
              Caller && K != BadWriter && K != SpillRewrite && K != Forwarded &&
                  K != ReusedAddress && K != PartialWriter &&
                  K != ProducerPatch && K != WideRead && K != OtherUse &&
                  K != ChangedFlag && K != UnpairedStore);
    if (K == Bound) {
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      CEmitterOptions O;
      O.TheArch = Arch::X64;
      O.Format = BinaryFormat::ELF;
      ASSERT_TRUE(HighCEmitter().emit(R.HighFuncs, Out, O));
      EXPECT_NE(Source.find("struct stat"), std::string::npos) << Source;
      EXPECT_NE(Source.find(" + 0x18"), std::string::npos) << Source;
      EXPECT_NE(Source.find("_Bool"), std::string::npos) << Source;
    }
  }
}

TEST(SysVCallContract, ComparedByteNeedsCallerExtension) {
  enum Example {
    DistinctBytes,
    WideInput,
    UnknownInput,
    SameByte,
    ExtendInBody,
    Unobserved
  };
  for (Example Kind : {DistinctBytes, WideInput, UnknownInput, SameByte,
                       ExtendInBody, Unobserved}) {
    SCOPED_TRACE(int(Kind));
    constexpr va_t Compare = Text + 0x90;
    std::vector<uint8_t> Code(0xC0, 0xCC);
    std::vector<uint8_t> Body = {0x40, 0x38, 0x37,  // cmp [rdi],sil
                                 0x0F, 0x94, 0xC0,  // sete al
                                 0x0F, 0xB6, 0xC0}; // movzx eax,al
    if (Kind == ExtendInBody)
      llvm::append_range(Body, std::initializer_list<uint8_t>{
                                   0x40, 0x0F, 0xBE, 0xCE, // movsx ecx,sil
                                   0x01, 0xC8});           // add eax,ecx
    Body.push_back(0xC3);
    put(Code, Compare, Body);
    std::vector<std::pair<va_t, va_t>> Ranges;
    if (Kind != Unobserved)
      for (unsigned I = 0; I < 2; ++I) {
        va_t Caller = Text + 0x20 * I;
        Body = {0x48, 0x83, 0xEC, 8};
        if (!I || Kind != UnknownInput) {
          uint8_t Value = !I || Kind == SameByte ? 0x7C : 0xFD;
          uint8_t High = I && Kind == WideInput;
          llvm::append_range(
              Body, std::initializer_list<uint8_t>{0xBE, Value, High, 0, 0});
        }
        Body.push_back(0xE8);
        llvm::append_range(Body, rel32(Caller + Body.size() + 4, Compare));
        llvm::append_range(
            Body, std::initializer_list<uint8_t>{0x48, 0x83, 0xC4, 8, 0xC3});
        put(Code, Caller, Body);
        Ranges.emplace_back(Caller, Caller + Body.size());
      }
    auto Img =
        makeImportImage(std::move(Code), {{Compare, "compares_byte"}}, {});
    for (auto [Begin, End] : Ranges) {
      auto &EH = Img.ExceptionMetadata.Functions.emplace_back();
      EH.Encoding = ExceptionEncoding::DwarfFDE;
      EH.CodeRange = {Begin, End};
    }
    Img.ExceptionMetadata.rebuildIndex();
    EmptyDebug Debug;
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Compare};
    auto R = Pipeline().run(Img, Context, Options, &Debug);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.HighFuncs.size(), 1u);
    const auto &F = R.HighFuncs.front();
    ASSERT_EQ(F.Params.size(), 2u);
    ASSERT_TRUE(F.Params[1].Type);
    EXPECT_EQ(F.Params[1].Type->Kind, NdTypeKind::Int);
    EXPECT_EQ(F.Params[1].Type->Size, Kind == DistinctBytes ? 1u : 4u);
  }
}

TEST(SysVCallContract, LinuxSyscallImportsKeepTheirStackArgumentWhenRead) {
  class Declared final : public NullDebugContext {
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name != "syscall")
        return std::nullopt;
      FunctionSym Function;
      Function.Name = Name.str();
      Function.ReturnType = NdType::makeInt(8);
      Function.PrototypeFromHeader = true;
      for (unsigned I = 0; I < 7; ++I)
        Function.Params.push_back({"", NdType::makeInt(8)});
      return Function;
    }
  } Debug;
  struct Case {
    uint32_t Number;
    size_t Count;
    bool FreeBSD = false;
    bool WithoutOS = false;
    bool Declared = false;
    bool Indirect = false;
  };
  for (const auto &C :
       {Case{39, 1}, Case{3, 2}, Case{62, 3}, Case{0, 4}, Case{257, 5},
        Case{25, 6}, Case{9, 7}, Case{65535, 7}, Case{39, 7, true},
        Case{39, 7, false, true}, Case{39, 7, false, false, true},
        Case{39, 1, false, false, false, true},
        Case{9, 7, false, false, false, true}}) {
    SCOPED_TRACE(C.Number);
    SCOPED_TRACE(C.FreeBSD);
    SCOPED_TRACE(C.WithoutOS);
    SCOPED_TRACE(C.Declared);
    SCOPED_TRACE(C.Indirect);
    constexpr va_t Stub = Text + 0x80;
    std::vector<uint8_t> Code(0x90, 0xCC);
    std::vector<uint8_t> Wrapper{0x48, 0x83, 0xEC, 0x18, 0xBF};
    for (unsigned B = 0; B < 4; ++B)
      Wrapper.push_back(static_cast<uint8_t>(C.Number >> (B * 8)));
    const std::vector<uint8_t> Arguments{
        0xBE, 11,   0,    0,    0,           // esi = 11
        0xBA, 12,   0,    0,    0,           // edx = 12
        0xB9, 13,   0,    0,    0,           // ecx = 13
        0x41, 0xB8, 14,   0,    0,  0,       // r8d = 14
        0x41, 0xB9, 15,   0,    0,  0,       // r9d = 15
        0x48, 0xC7, 0x04, 0x24, 16, 0, 0, 0, // [rsp] = 16
        0x31, 0xC0};                         // no vector arguments
    Wrapper.insert(Wrapper.end(), Arguments.begin(), Arguments.end());
    if (C.Indirect)
      Wrapper.insert(Wrapper.end(), {0xFF, 0x15}); // call [GOT]
    else
      Wrapper.push_back(0xE8); // call stub
    const auto Relative =
        rel32(Text + Wrapper.size() + 4, C.Indirect ? 0x403000 : Stub);
    Wrapper.insert(Wrapper.end(), Relative.begin(), Relative.end());
    Wrapper.insert(Wrapper.end(), {0x48, 0x83, 0xC4, 0x18, 0xC3});
    put(Code, Text, Wrapper);
    auto Image =
        makeImportImage(Code, {{Text, "syscall_caller"}}, {{Stub, "syscall"}});
    ASSERT_TRUE(Image.recordImportStorageSlot(
        0x403000, "syscall", 0, ImportStorageEvidence::LoaderBind));
    if (!C.WithoutOS) {
      Image.ELFMetadata.emplace();
      Image.ELFMetadata->OSABI =
          C.FreeBSD ? llvm::ELF::ELFOSABI_FREEBSD : llvm::ELF::ELFOSABI_NONE;
    }
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.OnlyFunctionEntries = {Text};
      Options.LiftMode = LLVM;
      Options.SourceProjection = LLVM;
      auto Result = Pipeline().run(Image, Context, Options,
                                   C.Declared ? &Debug : nullptr);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      if (LLVM) {
        const auto &Calls = Result.MedFuncs.front().CallInfos;
        ASSERT_EQ(Calls.size(), 1u);
        ASSERT_EQ(Calls.front().Args.size(), C.Count);
        for (size_t I = 0; I < C.Count; ++I) {
          EXPECT_TRUE(Calls.front().Args[I].isConst());
          EXPECT_EQ(Calls.front().Args[I].ConstVal, I ? 10 + I : C.Number);
        }
        ASSERT_TRUE(Result.LlvmModule);
        const auto *Caller = Result.LlvmModule->getFunction("syscall_caller");
        ASSERT_NE(Caller, nullptr);
        const llvm::CallBase *Call = nullptr;
        for (const auto &Block : *Caller)
          for (const auto &I : Block)
            if (const auto *Each = llvm::dyn_cast<llvm::CallBase>(&I);
                Each && ((Each->getCalledFunction() &&
                          Each->getCalledFunction()->getName() == "syscall") ||
                         (C.Indirect && !Each->getCalledFunction())))
              Call = Each;
        std::string IR;
        llvm::raw_string_ostream IRStream(IR);
        Caller->print(IRStream);
        ASSERT_NE(Call, nullptr) << IR;
        EXPECT_EQ(Call->arg_size(), C.Count);
      }
      if (!LLVM || C.Number == 9) {
        // System V HighC gathers its own register/stack setup, so inspect
        // the emitted call as well as the LLVM route's MedCallInfo.
        CEmitterOptions EmitOptions;
        EmitOptions.TheArch = Image.Arch;
        EmitOptions.Format = Image.Format;
        EmitOptions.Image = &Image;
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        ASSERT_TRUE(
            LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Out, EmitOptions,
                                       nullptr, &Image)
                 : HighCEmitter().emit(Result.HighFuncs, Out, EmitOptions));
        const auto Caller = body(Source, "syscall_caller");
        const auto Call = Caller.find("syscall(");
        ASSERT_NE(Call, std::string::npos) << Source;
        size_t Count = 1;
        unsigned Depth = 1;
        for (size_t I = Call + 8; I < Caller.size() && Depth; ++I) {
          if (Caller[I] == '(')
            ++Depth;
          else if (Caller[I] == ')')
            --Depth;
          else if (Caller[I] == ',' && Depth == 1)
            ++Count;
        }
        EXPECT_EQ(Depth, 0u) << Caller;
        EXPECT_EQ(Count, C.Count) << Caller;
        if (C.Number == 9) {
          source_call_execution_test::checkPosixSyntax(Source);
          // This is host scalar-C execution with an independent provider,
          // not native x64 execution or an actual kernel call.
          // The module may place an import-cell global between a forward
          // declaration and the definition. Execute the definition alone;
          // the complete module is syntax-checked above.
          const auto Definition = Caller.rfind("syscall_caller(");
          const auto DefinitionLine = Caller.rfind('\n', Definition);
          const auto ExecutableCaller = Caller.substr(
              DefinitionLine == std::string::npos ? 0 : DefinitionLine + 1);
          const std::string Program =
              R"(
#include <stdint.h>
#include <stdarg.h>
static int64_t observed_syscall(int64_t number, ...) {
  if (number != 9) return -1;
  va_list ap;
  va_start(ap, number);
  int64_t result = 0;
  for (int i = 0; i < 6; ++i)
    result += (i + 1) * va_arg(ap, int64_t);
  va_end(ap);
  return result;
}
#define WORD(x) ((void)sizeof(char[sizeof(x) == sizeof(int64_t) ? 1 : -1]), (x))
#define syscall(n, a, b, c, d, e, f) \
  observed_syscall(n, WORD(a), WORD(b), WORD(c), WORD(d), WORD(e), WORD(f))
)" + ExecutableCaller +
              "\nint main(void) { return syscall_caller() != 301; }\n";
          for (const char *Optimization : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(
                Program, {Optimization, "-fsanitize=undefined",
                          "-fno-sanitize-recover=undefined"});
        }
      }
    }
  }
}

/// HighC for the functions at \p Entries of \p Img.
std::string liftEntries(const BinaryImage &Img, std::set<va_t> Entries) {
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = std::move(Entries);
  auto Result = Pipeline().run(Img, Ctx, Opts);
  EXPECT_TRUE(Result.Success) << Result.Error;
  if (const auto *Root = std::getenv("NEVERD_ISA_REGRESSION_ARTIFACT_DIR")) {
    llvm::SmallString<128> Directory(Root);
    llvm::sys::path::append(
        Directory,
        testing::UnitTest::GetInstance()->current_test_info()->name());
    EXPECT_FALSE(llvm::sys::fs::create_directories(Directory));
    llvm::SmallString<128> Path(Directory);
    llvm::sys::path::append(Path, "call-return-med.txt");
    std::error_code Error;
    llvm::raw_fd_ostream Dump(Path, Error);
    EXPECT_FALSE(Error);
    if (!Error)
      Pipeline::dumpMedIR(Result.MedFuncs, Dump);
  }
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
  return Source;
}

/// The C of a run over every function of \p Img, by HighC or the LLVM route,
/// or the reason the run fails.
std::string liftWhole(const BinaryImage &Img, bool LLVM = false) {
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.LiftMode = Opts.SourceProjection = LLVM;
  std::string Source;
  try {
    auto Result = Pipeline().run(Img, Ctx, Opts);
    if (!Result.Success)
      return Result.Error;
    llvm::raw_string_ostream OS(Source);
    CEmitterOptions Options;
    Options.TheArch = Img.Arch;
    Options.Format = Img.Format;
    Options.Image = &Img;
    EXPECT_TRUE(LLVM ? Result.LlvmModule &&
                           LLVMCEmitter().emit(*Result.LlvmModule, OS, Options,
                                               nullptr, &Img)
                     : HighCEmitter().emit(Result.HighFuncs, OS, Options));
  } catch (const std::exception &Error) {
    return std::string(Error.what());
  }
  return Source;
}

/// LLVM C for the functions at \p Entries of \p Img, lifted for source.
std::string liftLLVMCEntries(const BinaryImage &Img, std::set<va_t> Entries) {
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.LiftMode = Opts.SourceProjection = true;
  Opts.OnlyFunctionEntries = std::move(Entries);
  auto Result = Pipeline().run(Img, Ctx, Opts);
  EXPECT_TRUE(Result.Success) << Result.Error;
  if (!Result.LlvmModule)
    return {};
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  EXPECT_TRUE(
      LLVMCEmitter().emit(*Result.LlvmModule, OS, Options, nullptr, &Img));
  return Source;
}

TEST(SysVCallContract, FrameStorageKeepsTheResidueWithoutOutgoingHomes) {
  // 72 bytes of fixed allocation. The two observed words start at +4 and
  // +40; the callee receives +12 and also observes its low address bits.
  constexpr va_t Read = Text + 0x20;
  std::vector<uint8_t> Code(0x2C, 0xCC);
  std::vector<uint8_t> Caller = {0x48, 0x83, 0xEC, 0x48, // sub rsp,72
                                 0x89, 0x7C, 0x24, 0x04, // mov [rsp+4],edi
                                 0x8D, 0x47, 0x15,       // lea eax,[rdi+21]
                                 0x89, 0x44, 0x24, 0x28, // mov [rsp+40],eax
                                 0x48, 0x8D, 0x7C, 0x24,
                                 0x0C, // lea rdi,[rsp+12]
                                 0xE8};
  for (uint8_t B : rel32(Text + Caller.size() + 4, Read))
    Caller.push_back(B);
  Caller.insert(Caller.end(), {0x48, 0x83, 0xC4, 0x48, 0xC3});
  put(Code, Text, std::move(Caller));
  put(Code, Read,
      {0x8B, 0x47, 0xF8,   // mov eax,[rdi-8]
       0x03, 0x47, 0x1C,   // add eax,[rdi+28]
       0x83, 0xE7, 0x0F,   // and edi,15
       0x01, 0xF8, 0xC3}); // add eax,edi; ret
  for (const auto Format : {BinaryFormat::ELF, BinaryFormat::MachO}) {
    const bool Mac = Format == BinaryFormat::MachO;
    auto Img = makeImportImage(Code,
                               {{Text, Mac ? "_take_local" : "take_local"},
                                {Read, Mac ? "_read_words" : "read_words"}},
                               {});
    Img.Format = Format;
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(Mac);
      SCOPED_TRACE(LLVM);
      const auto Source = liftWhole(Img, LLVM);
      EXPECT_NE(Source.find("gap0[4]"), std::string::npos) << Source;
      EXPECT_NE(Source.find("_Alignas(16)"), std::string::npos) << Source;
      compileAndRun(Source + R"(
int main(void) { return take_local(17) != 17 * 2 + 21 + 12; }
)");
    }
  }
}

TEST(SysVCallContract, PassThroughArgumentsReachAPrototypedImport) {
  // wrap(s, f) returns fputs(s, f) + 1 and fwd(s, f) tail-jumps to fputs,
  // both without writing RDI or RSI.  The prototype says fputs reads both,
  // so they are the functions' own parameters, and the stub passes them on.
  constexpr va_t Wrap = Text, Fwd = Text + 0x20, Stub = Text + 0x40;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> WrapCode = {0x48, 0x83, 0xEC, 0x08, // sub rsp, 8
                                   0xE8};                  // call fputs
  for (uint8_t B : rel32(Wrap + 9, Stub))
    WrapCode.push_back(B);
  for (uint8_t B : {0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                    0x83, 0xC0, 0x01,       // add eax, 1
                    0xC3})                  // ret
    WrapCode.push_back(B);
  put(Code, Wrap, WrapCode);
  std::vector<uint8_t> FwdCode = {0xE9}; // jmp fputs
  for (uint8_t B : rel32(Fwd + 5, Stub))
    FwdCode.push_back(B);
  put(Code, Fwd, FwdCode);
  const BinaryImage Img = makeImportImage(
      Code, {{Wrap, "wrap"}, {Fwd, "fwd"}, {Stub, "fputs_stub"}},
      {{Stub, "fputs"}});
  const std::string Source = liftEntries(Img, {Wrap, Fwd, Stub});
  for (const char *Name : {"wrap", "fwd", "fputs_stub"}) {
    SCOPED_TRACE(Name);
    const std::string Body = body(Source, Name);
    ASSERT_FALSE(Body.empty()) << Source;
    EXPECT_NE(
        Body.find("fputs((void *)(uintptr_t)arg0, (void *)(uintptr_t)arg1)"),
        std::string::npos)
        << Body;
    EXPECT_EQ(Body.find("unknown value"), std::string::npos) << Body;
  }
}

TEST(SysVCallContract, ArgumentsPassedOnToAnUnknownCallReachIt) {
  // check(p, code, a, b, c) calls p->db->auth(p->db->arg, code, a, b, c,
  // p->ctx), as sqlite3AuthCheck calls the authorizer: it loads the first and
  // the sixth argument and leaves RSI, RDX, RCX and R8 as its caller set
  // them.  Its summary read RDI alone, so the moves that set the other four
  // in each caller were dead before call recovery made them check's
  // parameters, and the call passed four unknown values.
  constexpr va_t Check = Text, User = Text + 0x40;
  std::vector<uint8_t> Code(0x80, 0xCC);
  put(Code, Check, {0x49, 0x89,
                    0xF9, // mov r9, rdi
                    0x48, 0x8B,
                    0x3F, // mov rdi, [rdi]
                    0x4C, 0x8B,
                    0x97, 0x10,
                    0x02, 0x00,
                    0x00, // mov r10, [rdi+0x210]
                    0x4D, 0x85,
                    0xD2,                               // test r10, r10
                    0x74, rel8(Check + 18, Check + 44), // je none
                    0x48, 0x83,
                    0xEC, 0x08, // sub rsp, 8
                    0x48, 0x8B,
                    0xBF, 0x18,
                    0x02, 0x00,
                    0x00, // mov rdi, [rdi+0x218]
                    0x4D, 0x8B,
                    0x89, 0x78,
                    0x01, 0x00,
                    0x00, // mov r9, [r9+0x178]
                    0x41, 0xFF,
                    0xD2, // call r10
                    0x48, 0x83,
                    0xC4, 0x08, // add rsp, 8
                    0xC3,       // ret
                    0x31, 0xC0, // none: xor eax, eax
                    0xC3});     // ret
  std::vector<uint8_t> UserCode = {0xBE, 0x1A, 0x00, 0x00, 0x00, // mov esi, 26
                                   0xBA, 0x02, 0x00, 0x00, 0x00, // mov edx, 2
                                   0xB9, 0x03, 0x00, 0x00, 0x00, // mov ecx, 3
                                   0x41, 0xB8, 0x04, 0x00, 0x00,
                                   0x00,  // mov r8d, 4
                                   0xE8}; // call check
  for (uint8_t B : rel32(User + 26, Check))
    UserCode.push_back(B);
  UserCode.push_back(0xC3); // ret
  put(Code, User, UserCode);
  const BinaryImage Img =
      makeImportImage(Code, {{Check, "check"}, {User, "user"}}, {});
  const std::string Source = liftEntries(Img, {Check, User});
  const std::string Body = body(Source, "user");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(Body.find("check("), std::string::npos) << Body;
  EXPECT_NE(Body.find(", 0x1A, 2, 3, 4)"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Body;
}

TEST(SysVCallContract, AFloatArgumentReachesTheCalleeThatReadsIt) {
  // twice(x) = x + x; quadruple(x) doubles twice(x), passing x on in xmm0
  // without touching it. The alignment `push rax` reads all of rax: it is no
  // variadic call's count of vector arguments.
  constexpr va_t Twice = Text, Quadruple = Text + 0x10;
  std::vector<uint8_t> Code(0x20, 0xCC);
  put(Code, Twice,
      {0xF2, 0x0F, 0x58, 0xC0,                 // addsd xmm0, xmm0
       0xC3});                                 // ret
  std::vector<uint8_t> QuadrupleCode = {0x50,  // push rax
                                        0xE8}; // call twice
  for (uint8_t B : rel32(Quadruple + 6, Twice))
    QuadrupleCode.push_back(B);
  for (uint8_t B : {0xF2, 0x0F, 0x58, 0xC0, // addsd xmm0, xmm0
                    0x59,                   // pop rcx
                    0xC3})                  // ret
    QuadrupleCode.push_back(B);
  put(Code, Quadruple, QuadrupleCode);
  const BinaryImage Img =
      makeImportImage(Code, {{Twice, "twice"}, {Quadruple, "quadruple"}}, {});
  const std::string Source = liftEntries(Img, {Twice, Quadruple});
  EXPECT_NE(Source.find("double twice(double arg0)"), std::string::npos)
      << Source;
  const std::string Body = body(Source, "quadruple");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(Body.find("double quadruple(double arg0)"), std::string::npos)
      << Body;
  EXPECT_NE(Body.find("twice(arg0)"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("unknown"), std::string::npos) << Body;
  compileAndRun(Source + R"(
int main(void) {
  return quadruple(1.5) == 6.0 && quadruple(-0.25) == -1.0 ? 0 : 1;
}
)");
}

TEST(SysVCallContract, PushedStackArgumentsReachTheCalleeThatReadsThem) {
  // ten(a, ..., j) reads its six register arguments and its four stack
  // arguments, the last in its own order: ((g * 10 + h) * 10 + i) * 10 + j.
  // caller(x) pushes j, i, h and then x as g, each at the stack pointer it
  // is made with, and passes x on in rdi.
  constexpr va_t Ten = Text, Caller = Text + 0x40;
  std::vector<uint8_t> Code(0x80, 0xCC);
  put(Code, Ten, {0x48, 0x8B, 0x44, 0x24, 0x08, // mov rax, [rsp+8]
                  0x48, 0x6B, 0xC0, 0x0A,       // imul rax, rax, 10
                  0x48, 0x03, 0x44, 0x24, 0x10, // add rax, [rsp+16]
                  0x48, 0x6B, 0xC0, 0x0A,       // imul rax, rax, 10
                  0x48, 0x03, 0x44, 0x24, 0x18, // add rax, [rsp+24]
                  0x48, 0x6B, 0xC0, 0x0A,       // imul rax, rax, 10
                  0x48, 0x03, 0x44, 0x24, 0x20, // add rax, [rsp+32]
                  0x48, 0x01, 0xF8,             // add rax, rdi
                  0x48, 0x01, 0xF0,             // add rax, rsi
                  0x48, 0x01, 0xD0,             // add rax, rdx
                  0x48, 0x01, 0xC8,             // add rax, rcx
                  0x4C, 0x01, 0xC0,             // add rax, r8
                  0x4C, 0x01, 0xC8,             // add rax, r9
                  0xC3});                       // ret
  std::vector<uint8_t> CallerCode = {
      0x6A, 0x04,                         // push 4
      0x6A, 0x03,                         // push 3
      0x6A, 0x02,                         // push 2
      0x57,                               // push rdi
      0xBE, 0x0A, 0x00, 0x00, 0x00,       // mov esi, 10
      0xBA, 0x14, 0x00, 0x00, 0x00,       // mov edx, 20
      0xB9, 0x1E, 0x00, 0x00, 0x00,       // mov ecx, 30
      0x41, 0xB8, 0x28, 0x00, 0x00, 0x00, // mov r8d, 40
      0x41, 0xB9, 0x32, 0x00, 0x00, 0x00, // mov r9d, 50
      0xE8};                              // call ten
  for (uint8_t B : rel32(Caller + CallerCode.size() + 4, Ten))
    CallerCode.push_back(B);
  for (uint8_t B : {0x48, 0x83, 0xC4, 0x20, // add rsp, 32
                    0xC3})                  // ret
    CallerCode.push_back(B);
  put(Code, Caller, CallerCode);
  const BinaryImage Img =
      makeImportImage(Code, {{Ten, "ten"}, {Caller, "caller"}}, {});
  const std::string Source = liftEntries(Img, {Ten, Caller});
  const std::string Body = body(Source, "caller");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(Body.find("ten(arg0, 10, 0x14, 0x1E, 0x28, 0x32, arg0, 2, 3, 4)"),
            std::string::npos)
      << Body;
  EXPECT_EQ(Body.find("unknown"), std::string::npos) << Body;
  compileAndRun(Source + R"(
int main(void) {
  return caller(5) == 1001 * 5 + 384 && caller(-7) == 1001 * -7 + 384 ? 0 : 1;
}
)");
}

TEST(SysVCallContract, PushedArgumentsAfterAStackJoinKeepEverySlot) {
  // The branch leaves RSP at different entry offsets. All five pushes after
  // that join still have exact distances from the eventual call SP.
  constexpr va_t Eleven = Text, Caller = Text + 0x60;
  std::vector<uint8_t> Code(0xC0, 0xCC);
  put(Code, Eleven,
      {0x48, 0x8B, 0x44, 0x24, 0x08, // mov rax, [rsp+8]
       0x48, 0x6B, 0xC0, 0x0A,       // imul rax, rax, 10
       0x48, 0x03, 0x44, 0x24, 0x10, // add rax, [rsp+16]
       0x48, 0x6B, 0xC0, 0x0A, 0x48, 0x03, 0x44, 0x24, 0x18, 0x48, 0x6B,
       0xC0, 0x0A, 0x48, 0x03, 0x44, 0x24, 0x20, 0x48, 0x6B, 0xC0, 0x0A,
       0x48, 0x03, 0x44, 0x24, 0x28, 0x48, 0x01, 0xF8, // add rax, rdi
       0x48, 0x01, 0xF0,                               // add rax, rsi
       0x48, 0x01, 0xD0,                               // add rax, rdx
       0x48, 0x01, 0xC8,                               // add rax, rcx
       0x4C, 0x01, 0xC0,                               // add rax, r8
       0x4C, 0x01, 0xC8,                               // add rax, r9
       0xC3});
  std::vector<uint8_t> CallerCode = {
      0x55, 0x48, 0x89, 0xE5,             // push rbp; mov rbp, rsp
      0x85, 0xFF, 0x74, 0x06,             // test edi, edi; je other
      0x48, 0x83, 0xEC, 0x08,             // sub rsp, 8
      0xEB, 0x04,                         // jmp joined
      0x48, 0x83, 0xEC, 0x18,             // other: sub rsp, 24
      0x6A, 0x05, 0x6A, 0x04,             // joined: push 5; push 4
      0x6A, 0x03, 0x6A, 0x02,             // push 3; push 2
      0x6A, 0x01,                         // push 1
      0xBE, 0x02, 0x00, 0x00, 0x00,       // mov esi, 2
      0xBA, 0x03, 0x00, 0x00, 0x00,       // mov edx, 3
      0xB9, 0x04, 0x00, 0x00, 0x00,       // mov ecx, 4
      0x41, 0xB8, 0x05, 0x00, 0x00, 0x00, // mov r8d, 5
      0x41, 0xB9, 0x06, 0x00, 0x00, 0x00, // mov r9d, 6
      0xBF, 0x01, 0x00, 0x00, 0x00,       // mov edi, 1
      0xE8};
  for (uint8_t B : rel32(Caller + CallerCode.size() + 4, Eleven))
    CallerCode.push_back(B);
  for (uint8_t B : {0x48, 0x89, 0xEC, 0x5D, 0xC3}) // mov rsp, rbp; pop; ret
    CallerCode.push_back(B);
  put(Code, Caller, CallerCode);
  for (BinaryFormat Format : {BinaryFormat::ELF, BinaryFormat::MachO}) {
    SCOPED_TRACE(static_cast<unsigned>(Format));
    BinaryImage Img =
        makeImportImage(Code, {{Eleven, "eleven"}, {Caller, "caller"}}, {});
    Img.Format = Format;
    if (Format == BinaryFormat::MachO)
      for (auto &Symbol : Img.Symbols)
        Symbol.Name = "_" + Symbol.Name;
    const std::string Source = liftEntries(Img, {Eleven, Caller});
    const std::string Body = body(Source, "caller");
    EXPECT_EQ(Body.find("unknown"), std::string::npos) << Body;
    compileAndRun(Source + R"(
int main(void) {
  return caller(0) == 12366 && caller(1) == 12366 && caller(-7) == 12366
             ? 0 : 1;
}
)");
  }
}

TEST(SysVCallContract, OpaqueVariadicVectorsKeepTheSimdBank) {
  constexpr va_t Stub = Text + 0x40;
  for (uint8_t Vectors : {0, 1, 2}) {
    SCOPED_TRACE(Vectors);
    std::vector<uint8_t> Code(0x50, 0xCC);
    std::vector<uint8_t> Words{
        0xF3, 0x0F,    0x6F, 0x06,       // movdqu xmm0, [rsi]
        0xF3, 0x0F,    0x6F, 0x4E, 0x10, // movdqu xmm1, [rsi+16]
        0xBE, 0x07,    0x00, 0x00, 0x00, // mov esi, 7
        0xB8, Vectors, 0x00, 0x00,
        0x00,  // mov eax, count (vector argument upper bound)
        0xE9}; // jmp printf
    const auto Displacement = rel32(Text + Words.size() + 4, Stub);
    Words.insert(Words.end(), Displacement.begin(), Displacement.end());
    put(Code, Text, Words);
    for (BinaryFormat Format : {BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(Format));
      auto Image = makeImportImage(
          Code, {{Text, "opaque_vector_call"}, {Stub, "printf_stub"}},
          {{Stub, "printf"}});
      Image.Format = Format;
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.EmitDumpOutput = false;
        Options.OnlyFunctionEntries = {Text};
        Options.LiftMode = LLVM;
        Options.SourceProjection = LLVM;
        auto Result = Pipeline().run(Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        ASSERT_EQ(Result.MedFuncs.size(), 1u);
        std::string Operations;
        for (const auto &Block : Result.MedFuncs.front().Blocks)
          for (const auto &Op : Block.Ops) {
            Operations += std::string(ndOpName(Op.Opcode)) + " ";
            for (unsigned I = 0; I < Op.NumInputs; ++I)
              Operations += Op.Inputs[I].display() + " ";
            Operations += "\n";
          }
        if (LLVM) {
          ASSERT_EQ(Result.MedFuncs.front().CallInfos.size(), 1u) << Operations;
          const auto &Call = Result.MedFuncs.front().CallInfos.front();
          ASSERT_EQ(Call.IntegerRegisterArgCount, 2);
          ASSERT_EQ(Call.FloatingRegisterArgCount, Vectors);
          ASSERT_EQ(Call.Args.size(), 2u + Vectors);
          EXPECT_EQ(Call.VarArgFixedCount, 1);
          for (unsigned I = 2; I < Call.Args.size(); ++I)
            EXPECT_EQ(Call.Args[I].Size, 16);
        }
        CEmitterOptions COptions;
        COptions.TheArch = Image.Arch;
        COptions.Format = Image.Format;
        COptions.Image = &Image;
        std::string Source;
        llvm::raw_string_ostream Output(Source);
        if (LLVM) {
          ASSERT_TRUE(Result.LlvmModule);
          bool Found = false;
          for (const auto &Function : *Result.LlvmModule)
            for (const auto &Block : Function)
              for (const auto &Instruction : Block)
                if (const auto *C =
                        llvm::dyn_cast<llvm::CallBase>(&Instruction);
                    C && C->getCalledFunction() &&
                    C->getCalledFunction()->getName() == "printf") {
                  Found = true;
                  ASSERT_EQ(C->arg_size(), 2u + Vectors);
                  for (unsigned I = 2; I < C->arg_size(); ++I) {
                    EXPECT_TRUE(C->getArgOperand(I)->getType()->isVectorTy());
                    EXPECT_EQ(C->getArgOperand(I)
                                  ->getType()
                                  ->getPrimitiveSizeInBits(),
                              128u);
                  }
                }
          EXPECT_TRUE(Found);
          ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Output, COptions,
                                          nullptr, &Image));
        } else {
          ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, COptions));
        }
        if (Vectors)
          EXPECT_NE(Source.find("vector_size(16)"), std::string::npos)
              << Source;
        EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
        source_call_execution_test::checkSyntax(Source);
      }
    }
  }
}

TEST(SysVCallContract, AFloatArgumentReachesAPrototypedImport) {
  // twice_sin(x) = 2 * sin(x + x): math.h declares sin's double parameter,
  // so the sum in xmm0 is its argument and x the function's own parameter.
  constexpr va_t TwiceSin = Text, Stub = Text + 0x20;
  std::vector<uint8_t> Code(0x30, 0xCC);
  std::vector<uint8_t> TwiceSinCode = {0x48, 0x83, 0xEC, 0x08, // sub rsp, 8
                                       0xF2, 0x0F, 0x58,
                                       0xC0,  // addsd xmm0, xmm0
                                       0xE8}; // call sin
  for (uint8_t B : rel32(TwiceSin + 13, Stub))
    TwiceSinCode.push_back(B);
  for (uint8_t B : {0xF2, 0x0F, 0x58, 0xC0, // addsd xmm0, xmm0
                    0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                    0xC3})                  // ret
    TwiceSinCode.push_back(B);
  put(Code, TwiceSin, TwiceSinCode);
  const BinaryImage Img = makeImportImage(
      Code, {{TwiceSin, "twice_sin"}, {Stub, "sin_stub"}}, {{Stub, "sin"}});
  const std::string Source = liftEntries(Img, {TwiceSin, Stub});
  const std::string Body = body(Source, "twice_sin");
  ASSERT_FALSE(Body.empty());
  EXPECT_NE(Body.find("double twice_sin(double arg0)"), std::string::npos)
      << Body;
  EXPECT_NE(Body.find("sin("), std::string::npos) << Body;
  EXPECT_EQ(Body.find("unknown"), std::string::npos) << Body;
  // A declared double import must receive the sum and its result must feed
  // the second operation. Execute a known independent implementation so
  // explicit FP state temporaries cannot hide a stale ABI value.
  compileAndRun("#include <immintrin.h>\n#include <math.h>\n"
                "#define sin neverd_test_sine\ndouble sin(double);\n" +
                Source + R"(
double sin(double value) {
  _mm_setcsr(0x3f81);
  return value * value;
}
int main(void) {
  uint32_t saved = _mm_getcsr();
  _mm_setcsr(0x1f80);
  double first = twice_sin(1.5);
  uint32_t first_state = _mm_getcsr();
  _mm_setcsr(0x1f80);
  double second = twice_sin(-0.25);
  uint32_t second_state = _mm_getcsr();
  _mm_setcsr(saved);
  return first == 18.0 && second == 0.5 &&
         first_state == 0x3f81 && second_state == 0x3f81 ? 0 : 1;
}
)");
}

TEST(SysVCallContract, AScalarMathImportWithAnIntegerArgumentKeepsItsReturn) {
  constexpr va_t Wrap = Text, Stub = Text + 0x20;
  std::vector<uint8_t> Code(0x30, 0xCC);
  std::vector<uint8_t> WrapCode = {0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
                                   0xBF, 0x02, 0x00, 0x00, 0x00, // mov edi, 2
                                   0xE8};                        // call ldexp
  for (uint8_t B : rel32(Wrap + WrapCode.size() + 4, Stub))
    WrapCode.push_back(B);
  for (uint8_t B : {0xF2, 0x0F, 0x58, 0xC0, // addsd xmm0, xmm0
                    0x48, 0x83, 0xC4, 0x08, 0xC3})
    WrapCode.push_back(B);
  put(Code, Wrap, WrapCode);
  const BinaryImage Img =
      makeImportImage(Code, {{Wrap, "twice_ldexp"}}, {{Stub, "ldexp"}});
  const std::string Source = liftEntries(Img, {Wrap});
  compileAndRun("#include <math.h>\n#define ldexp neverd_test_ldexp\n"
                "double ldexp(double, int);\n" +
                Source + R"(
double ldexp(double value, int exponent) {
  return exponent == 2 ? value * 4.0 : -100.0;
}
int main(void) {
  return twice_ldexp(1.5) == 12.0 && twice_ldexp(-0.25) == -2.0 ? 0 : 1;
}
)");
}

TEST(SysVCallContract, MathImportsTakeAndReturnWhatTheirHeadersDeclare) {
  // float twice_sinf(float x) { return 2 * sinf(x); }
  // long next(double x) { return lrint(x) + 1; }
  // double both(double x) { double s, c; sincos(x, &s, &c); return s - c; }
  // double scaled(double x, int n) { return ldexp(x, n); }
  // Each routine is one no header describes here: its arity row says which
  // bank each argument and the result are in, and how wide a float is.
  constexpr va_t Sinf = Text + 0xC0, Lrint = Text + 0xD0, Sincos = Text + 0xE0,
                 Ldexp = Text + 0xF0;
  constexpr va_t Twice = Text, Next = Text + 0x20, Both = Text + 0x40,
                 Scaled = Text + 0x80;
  std::vector<uint8_t> Code(0x100, 0xCC);
  const auto Function = [&](va_t At, std::vector<uint8_t> Before, va_t Callee,
                            std::initializer_list<uint8_t> After) {
    Before.push_back(0xE8);
    for (uint8_t B : rel32(At + Before.size() + 4, Callee))
      Before.push_back(B);
    Before.insert(Before.end(), After);
    put(Code, At, Before);
  };
  // sub rsp, 8; call sinf; addss xmm0, xmm0; add rsp, 8; ret
  Function(Twice, {0x48, 0x83, 0xEC, 0x08}, Sinf,
           {0xF3, 0x0F, 0x58, 0xC0, 0x48, 0x83, 0xC4, 0x08, 0xC3});
  // sub rsp, 8; call lrint; add rax, 1; add rsp, 8; ret
  Function(Next, {0x48, 0x83, 0xEC, 0x08}, Lrint,
           {0x48, 0x83, 0xC0, 0x01, 0x48, 0x83, 0xC4, 0x08, 0xC3});
  // sub rsp, 0x18; mov rdi, rsp; lea rsi, [rsp+8]; call sincos
  // movsd xmm0, [rsp]; subsd xmm0, [rsp+8]; add rsp, 0x18; ret
  Function(
      Both,
      {0x48, 0x83, 0xEC, 0x18, 0x48, 0x89, 0xE7, 0x48, 0x8D, 0x74, 0x24, 0x08},
      Sincos,
      {0xF2, 0x0F, 0x10, 0x04, 0x24, 0xF2, 0x0F, 0x5C, 0x44, 0x24, 0x08, 0x48,
       0x83, 0xC4, 0x18, 0xC3});
  // sub rsp, 8; call ldexp; add rsp, 8; ret
  Function(Scaled, {0x48, 0x83, 0xEC, 0x08}, Ldexp,
           {0x48, 0x83, 0xC4, 0x08, 0xC3});
  const BinaryImage Img = makeImportImage(
      Code,
      {{Twice, "twice_sinf"},
       {Next, "next_lrint"},
       {Both, "both"},
       {Scaled, "scaled"}},
      {{Sinf, "sinf"}, {Lrint, "lrint"}, {Sincos, "sincos"}, {Ldexp, "ldexp"}});
  const std::set<va_t> Entries = {Twice, Next, Both, Scaled};
  for (const bool LLVMC : {false, true}) {
    SCOPED_TRACE(LLVMC ? "LLVM C" : "HighC");
    const std::string Source =
        LLVMC ? liftLLVMCEntries(Img, Entries) : liftEntries(Img, Entries);
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    compileAndRun(R"(#define _GNU_SOURCE 1
#include <math.h>
#define sinf neverd_test_sinf
#define lrint neverd_test_lrint
#define sincos neverd_test_sincos
#define ldexp neverd_test_ldexp
float sinf(float);
long lrint(double);
void sincos(double, double *, double *);
double ldexp(double, int);
)" + Source + R"(
float sinf(float value) { return value == 1.5f ? 4.5f : -100.0f; }
long lrint(double value) { return value == 2.5 ? 0x700000001 : -100; }
void sincos(double value, double *sine, double *cosine) {
  *sine = value * 3;
  *cosine = value;
}
double ldexp(double value, int exponent) {
  return exponent == 3 ? value * 8 : -100.0;
}
/* Each is called as its source declares it. The registers are the same. */
__attribute__((no_sanitize("function"))) int main(void) {
  return ((float (*)(float))twice_sinf)(1.5f) != 9.0f ||
         ((long (*)(double))next_lrint)(2.5) != 0x700000002 ||
         ((double (*)(double))both)(2.0) != 4.0 ||
         ((double (*)(double, int))scaled)(1.5, 3) != 12.0;
}
)");
  }
}

TEST(SysVCallContract, ASecondMixedMathCallKeepsItsArgumentOrder) {
  // Two wrappers share an import. The declaration exists by the second call.
  // Carry the input and result as bits so both C views have integer boundaries.
  constexpr va_t First = Text, Second = Text + 0x20, Stub = Text + 0x40;
  std::vector<uint8_t> Code(0x50, 0xCC);
  auto Wrap = [&](va_t At, uint8_t Exponent) {
    std::vector<uint8_t> Body = {
        0x48, 0x83,     0xEC, 0x08,       // sub rsp, 8
        0x66, 0x48,     0x0F, 0x6E, 0xC7, // movq xmm0, rdi
        0xBF, Exponent, 0,    0,    0,    // mov edi, n
        0xE8};                            // call ldexp
    for (uint8_t B : rel32(At + Body.size() + 4, Stub))
      Body.push_back(B);
    for (uint8_t B : {0x66, 0x48, 0x0F, 0x7E, 0xC0, // movq rax, xmm0
                      0x48, 0x83, 0xC4, 0x08, 0xC3})
      Body.push_back(B);
    put(Code, At, Body);
  };
  Wrap(First, 2);
  Wrap(Second, 3);
  const BinaryImage Img =
      makeImportImage(Code, {{First, "scale_first"}, {Second, "scale_next"}},
                      {{Stub, "ldexp"}});
  for (const auto &Source : {liftEntries(Img, {First, Second}),
                             liftLLVMCEntries(Img, {First, Second})}) {
    compileAndRun("#include <math.h>\n#define ldexp neverd_test_ldexp\n"
                  "double ldexp(double, int);\n" +
                  Source + R"(
double ldexp(double value, int exponent) {
  if (exponent == 2) return value * 4.0;
  if (exponent == 3) return value * 8.0;
  return -100.0;
}
int main(void) {
  return scale_first(__builtin_bit_cast(uint64_t, 1.5)) ==
             __builtin_bit_cast(uint64_t, 6.0) &&
         scale_next(__builtin_bit_cast(uint64_t, 0.25)) ==
             __builtin_bit_cast(uint64_t, 2.0) ? 0 : 1;
}
)");
  }
}

TEST(SysVCallContract, VoidFloatingImportsKeepTheirCallEffects) {
  constexpr va_t Stub = Text + 0x40;
  class Header : public NullDebugContext {
  public:
    uint16_t Bytes = 4;
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name != "fixture_void_fp")
        return std::nullopt;
      FunctionSym Function;
      Function.Name = Name.str();
      Function.ReturnType = NdType::makeVoid();
      Function.Params = {{"value", NdType::makeFloat(Bytes)}};
      Function.PrototypeFromHeader = true;
      return Function;
    }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      auto Function = Address == Stub || Address == 0x403000
                          ? resolvePrototype("fixture_void_fp")
                          : std::nullopt;
      if (Function)
        Function->Addr = Address;
      return Function;
    }
  } Debug;
  for (bool Double : {false, true}) {
    Debug.Bytes = Double ? 8 : 4;
    std::vector<uint8_t> Code(0x50, 0xCC);
    std::vector<uint8_t> Wrapper = {0x48, 0x83, 0xEC, 0x08}; // sub rsp, 8
    if (Double)
      Wrapper.insert(Wrapper.end(),
                     {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0xF8, 0x3F, 0x66, 0x48,
                      0x0F, 0x6E, 0xC0}); // xmm0 = double 1.5
    else
      Wrapper.insert(Wrapper.end(), {0xB8, 0, 0, 0xC0, 0x3F, 0x66, 0x0F, 0x6E,
                                     0xC0}); // xmm0 = float 1.5
    Wrapper.push_back(0xE8);
    const auto Relative = rel32(Text + Wrapper.size() + 4, Stub);
    Wrapper.insert(Wrapper.end(), Relative.begin(), Relative.end());
    Wrapper.insert(Wrapper.end(), {0xB8, 17, 0, 0, 0, // mov eax, 17
                                   0x48, 0x83, 0xC4, 0x08, 0xC3});
    put(Code, Text, Wrapper);
    const auto Image = makeImportImage(Code, {{Text, "observe_call"}},
                                       {{Stub, "fixture_void_fp"}});
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Text};
    auto Result = Pipeline().run(Image, Context, Options, &Debug);
    ASSERT_TRUE(Result.Success) << Result.Error;
    CEmitterOptions COptions;
    COptions.TheArch = Image.Arch;
    COptions.Format = Image.Format;
    COptions.Image = &Image;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, COptions, &Debug));
    Source += Double ? "\ntypedef double real;\n" : "\ntypedef float real;\n";
    // This recovered body contains no x86 machine-state helpers, so its C
    // scalar contract can execute on the host without an x86 runtime.
    for (const char *Optimization : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Source + R"(
static real seen;
void fixture_void_fp(real value) { seen = value; }
int main(void) {
  return observe_call() != 17 || seen != (real)1.5;
}
)",
                                                {Optimization});
  }
}

TEST(SysVCallContract, ALocalMathNameDoesNotOverrideMixedReturnEvidence) {
  for (const auto &[Name, Imported] : {std::pair{"sin", false},
                                       {"custom", true},
                                       {"cpow", true},
                                       {"sinl", true}}) {
    SCOPED_TRACE(Name);
    constexpr va_t Stub = Text + 0x20;
    BinaryImage Img = makeImportImage(
        std::vector<uint8_t>(0x30, 0xCC), {{Stub, Name}},
        Imported ? std::vector<std::pair<va_t, const char *>>{{Stub, Name}}
                 : std::vector<std::pair<va_t, const char *>>{});
    LowFunc Low;
    Low.Entry = Text;
    Low.Name = "mixed_caller";
    LowBlock Block;
    Block.Id = 0;
    Block.StartAddr = Text;
    Block.EndAddr = Text + 16;
    LowOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Output = NdVar::reg(x86reg::RAX, 8);
    Call.addInput(NdVar::cst(Stub, 8));
    Call.Addr = Text;
    Block.Ops.push_back(Call);
    for (const auto &[Address, Register] :
         {std::pair<uint64_t, uint64_t>{0x404000, x86reg::RAX},
          {0x404008, x86reg::XMM0}}) {
      LowOp Store;
      Store.Opcode = NdOp::STORE;
      Store.addInput(NdVar::cst(Address, 8));
      Store.addInput(NdVar::reg(Register, 8));
      Store.Addr = Text + 4;
      Block.Ops.push_back(Store);
    }
    LowOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.addInput(NdVar::reg(x86reg::RAX, 8));
    Return.Addr = Text + 12;
    Block.Ops.push_back(Return);
    Low.Blocks.push_back(Block);
    LowToMedConverter Converter;
    Converter.setBinaryImage(&Img);
    const auto Med = Converter.convert(Low, Arch::X64);
    unsigned Calls = 0;
    for (const auto &B : Med.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Opcode == NdOp::CALL) {
          ++Calls;
          EXPECT_EQ(Op.Output.Kind, MedVar::Temp);
          EXPECT_EQ(Op.Output.Size, 16);
        }
    EXPECT_EQ(Calls, 1U);
  }
}

TEST(SysVCallContract, AReadOfASlotBoundToAFunctionIsTheFunctionsAddress) {
  // pick() returns what the GOT slot of ext_work holds, as code built
  // without a PLT takes a function's address. The loader binds the slot to
  // that function when the image loads, so the read is its address, not
  // the bytes the file holds there.
  constexpr va_t Pick = Text, Stub = Text + 0x10, Slot = 0x403000;
  std::vector<uint8_t> Code(0x20, 0xCC);
  std::vector<uint8_t> PickCode = {0x48, 0x8B, 0x05}; // mov rax, [rip+slot]
  for (uint8_t B : rel32(Pick + 7, Slot))
    PickCode.push_back(B);
  PickCode.push_back(0xC3); // ret
  put(Code, Pick, PickCode);
  BinaryImage Img = makeImportImage(
      Code, {{Pick, "pick"}, {Stub, "ext_work_stub"}}, {{Stub, "ext_work"}});
  ELFRelocationSymbol Function;
  Function.SectionIndex = llvm::ELF::SHN_UNDEF;
  Function.Binding = llvm::ELF::STB_GLOBAL;
  Function.Type = llvm::ELF::STT_FUNC;
  Function.Name = "ext_work";
  RelocationEntry Binding;
  Binding.Address = Slot;
  Binding.Type = llvm::ELF::R_X86_64_GLOB_DAT;
  Binding.HasExplicitAddend = true;
  Binding.SymbolName = "ext_work";
  Binding.ELF = ELFRelocationProvenance{};
  Binding.ELF->Symbol = Function;
  Img.Relocations.push_back(Binding);
  const char *Harness = R"(
int harness_work(int) __asm__("ext_work");
int harness_work(int value) { return value + 1; }
int main(void) {
  int (*work)(int) = (int (*)(int))(uintptr_t)pick();
  return work == harness_work && work(41) == 42 ? 0 : 1;
}
)";
  // A slot the program can write stays storage, which starts at the
  // function's address; one no write reaches after loading reads as it.
  for (bool ReadOnlyAfterLoading : {false, true}) {
    SCOPED_TRACE(ReadOnlyAfterLoading);
    if (ReadOnlyAfterLoading) {
      // PT_GNU_RELRO up to a page boundary of every supported page size,
      // which a dynamic loader protects once it has relocated the image.
      constexpr uint64_t RelroBytes = 0x410000 - Slot;
      Img.ELFMetadata.emplace();
      Img.ELFMetadata->Type = llvm::ELF::ET_DYN;
      Img.ELFMetadata->Interpreter = "/lib64/ld-linux-x86-64.so.2";
      Img.ELFMetadata->ProgramHeaders.push_back(
          {llvm::ELF::PT_GNU_RELRO, 0, 0, Slot, RelroBytes, RelroBytes, 1});
    }
    const std::string Source = liftEntries(Img, {Pick});
    const std::string Body = body(Source, "pick");
    ASSERT_FALSE(Body.empty());
    EXPECT_NE(Source.find("neverd_code_ext_work[] __asm__(\"ext_work\")"),
              std::string::npos)
        << Source;
    EXPECT_EQ(Body.find("neverd_code_ext_work") != std::string::npos,
              ReadOnlyAfterLoading)
        << Body;
    compileAndRun(Source + Harness);
  }
  // A weak function's address is null where no module defines it, which the
  // declaration says, so the unit reads what the loader would bind.
  Img.Relocations.front().ELF->Symbol->Binding = llvm::ELF::STB_WEAK;
  const std::string Weak = liftEntries(Img, {Pick});
  EXPECT_NE(Weak.find("__asm__(\"ext_work\") __attribute__((weak))"),
            std::string::npos)
      << Weak;
#ifdef __ELF__
  // An ELF link leaves a weak symbol nothing defines at null.
  compileAndRun(Weak + "int main(void) { return pick() != 0; }\n");
#endif
}

TEST(SysVCallContract, ACallerReturnsTheFloatItsImportReturns) {
  // sin_twice(x) = sin(x + x): the result sin leaves in xmm0 is the one
  // sin_twice returns, though no instruction of its own writes it.
  constexpr va_t SinTwice = Text, Stub = Text + 0x20;
  std::vector<uint8_t> Code(0x30, 0xCC);
  std::vector<uint8_t> SinTwiceCode = {0x48, 0x83, 0xEC, 0x08, // sub rsp, 8
                                       0xF2, 0x0F, 0x58,
                                       0xC0,  // addsd xmm0, xmm0
                                       0xE8}; // call sin
  for (uint8_t B : rel32(SinTwice + 13, Stub))
    SinTwiceCode.push_back(B);
  for (uint8_t B : {0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                    0xC3})                  // ret
    SinTwiceCode.push_back(B);
  put(Code, SinTwice, SinTwiceCode);
  const BinaryImage Img = makeImportImage(
      Code, {{SinTwice, "sin_twice"}, {Stub, "sin_stub"}}, {{Stub, "sin"}});
  const std::string Source = liftEntries(Img, {SinTwice, Stub});
  const std::string Body = body(Source, "sin_twice");
  ASSERT_FALSE(Body.empty());
  EXPECT_NE(Body.find("double sin_twice(double arg0)"), std::string::npos)
      << Body;
  EXPECT_NE(Body.find("return sin("), std::string::npos) << Body;
  EXPECT_EQ(Body.find("unknown"), std::string::npos) << Body;
  compileAndRun("#include <math.h>\n#define sin neverd_test_sine\n"
                "double sin(double);\n" +
                Source + R"(
double sin(double value) { return value + 0.5; }
int main(void) {
  return sin_twice(1.5) == 3.5 && sin_twice(-0.25) == 0.0 ? 0 : 1;
}
)");
}

TEST(SysVCallContract, AForwarderReturnsTheFloatItsCalleeReturns) {
  // forward(x) = twice(x) passes x on and returns twice's result in xmm0,
  // writing neither itself.
  constexpr va_t Twice = Text, Forward = Text + 0x10;
  std::vector<uint8_t> Code(0x20, 0xCC);
  put(Code, Twice,
      {0xF2, 0x0F, 0x58, 0xC0,               // addsd xmm0, xmm0
       0xC3});                               // ret
  std::vector<uint8_t> ForwardCode = {0x50,  // push rax
                                      0xE8}; // call twice
  for (uint8_t B : rel32(Forward + 6, Twice))
    ForwardCode.push_back(B);
  for (uint8_t B : {0x59,  // pop rcx
                    0xC3}) // ret
    ForwardCode.push_back(B);
  put(Code, Forward, ForwardCode);
  const BinaryImage Img =
      makeImportImage(Code, {{Twice, "twice"}, {Forward, "forward"}}, {});
  const std::string Source = liftEntries(Img, {Twice, Forward});
  const std::string Body = body(Source, "forward");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(Body.find("double forward(double arg0)"), std::string::npos)
      << Body;
  EXPECT_NE(Body.find("twice(arg0)"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("unknown"), std::string::npos) << Body;
  compileAndRun(Source + R"(
int main(void) {
  return forward(1.5) == 3.0 && forward(-0.25) == -0.5 ? 0 : 1;
}
)");
}

/// Map \p Bytes read-only at \p At in \p Img, where a constant format lives.
void addReadOnlyData(BinaryImage &Img, va_t At, const std::string &Bytes) {
  Segment Data;
  Data.Name = ".rodata";
  Data.VA = At;
  Data.Size = Data.FileSz = Bytes.size() + 1;
  Data.Data.assign(Bytes.begin(), Bytes.end());
  Data.Data.push_back(0);
  Data.Flags = SegmentFlags::Readable;
  Img.Segments.push_back(std::move(Data));
}

TEST(SysVCallContract, AFormatNamesTheArgumentsAFormattedCallPasses) {
  // show(a, s, x, b, f) = printf("%d %s %f %d %f\n", a, s, x, b, f): x stays
  // in xmm0 and f widens into xmm1, and AL counts the two doubles.  pass(...)
  // calls show with its own arguments: show reads xmm0 only by passing it on.
  constexpr va_t Show = Text, Pass = Text + 0x30, Stub = Text + 0x40;
  constexpr va_t Format = 0x402000;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> ShowCode = {0x89, 0xD1,             // mov ecx, edx
                                   0x48, 0x89, 0xF2,       // mov rdx, rsi
                                   0x89, 0xFE,             // mov esi, edi
                                   0xF3, 0x0F, 0x5A, 0xC9, // cvtss2sd xmm1
                                   0x48, 0x8D, 0x3D};      // lea rdi, [fmt]
  for (uint8_t B : rel32(Show + 18, Format))
    ShowCode.push_back(B);
  for (uint8_t B : {0xB0, 0x02, // mov al, 2
                    0xE9})      // jmp printf
    ShowCode.push_back(B);
  for (uint8_t B : rel32(Show + 25, Stub))
    ShowCode.push_back(B);
  put(Code, Show, ShowCode);
  std::vector<uint8_t> PassCode = {0x50,  // push rax
                                   0xE8}; // call show
  for (uint8_t B : rel32(Pass + 6, Show))
    PassCode.push_back(B);
  for (uint8_t B : {0x59,  // pop rcx
                    0xC3}) // ret
    PassCode.push_back(B);
  put(Code, Pass, PassCode);
  BinaryImage Img = makeImportImage(
      Code, {{Show, "show"}, {Pass, "pass"}, {Stub, "printf_stub"}},
      {{Stub, "printf"}});
  addReadOnlyData(Img, Format, "%d %s %f %d %f\n");
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = {Show, Pass, Stub};
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  // show reads a, s and b, x by passing it on, and the low lane of f.
  const auto Reads = Result.CallEntryReadGPRs.find(Show);
  ASSERT_NE(Reads, Result.CallEntryReadGPRs.end());
  EXPECT_EQ(Reads->second[x86reg::RDI / 8], 4);
  EXPECT_EQ(Reads->second[x86reg::RSI / 8], 8);
  EXPECT_EQ(Reads->second[x86reg::RDX / 8], 4);
  EXPECT_EQ(Reads->second[kX64VectorFamilyBase], 8);
  EXPECT_EQ(Reads->second[kX64VectorFamilyBase + 1], 4);
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
  const std::string ShowBody = body(Source, "show");
  ASSERT_FALSE(ShowBody.empty()) << Source;
  // show leaves the floating environment alone, so its CVTSS2SD is C's
  // widening of the float, and that double is the final variadic argument.
  EXPECT_NE(ShowBody.find("printf(\"%d %s %f %d %f\\n\", arg0, (void*)arg1, "
                          "arg3, arg2, (double)arg4)"),
            std::string::npos)
      << ShowBody;
  const std::string PassBody = body(Source, "pass");
  ASSERT_FALSE(PassBody.empty()) << Source;
  EXPECT_NE(PassBody.find("show(arg0, arg1, arg2, arg3, arg4)"),
            std::string::npos)
      << PassBody;
  EXPECT_EQ(Source.find("unknown"), std::string::npos) << Source;
}

TEST(SysVCallContract, AnEarlierBodyReadsASharedCallAsTheBodiesBeforeItLeft) {
  // late() = printf("%d %d\n", a, b), its call at Shared; early(x, s) takes s
  // for the format and jumps to Shared, so its own body holds that call too.
  // A summary reads the formatted calls of the functions before it and its
  // own: early's call is an ordinary one, with late after it in the run or
  // not, even though the run's own summaries are computed in parallel.
  constexpr va_t Early = Text, Late = Text + 0x20, Stub = Text + 0x40;
  constexpr va_t Shared = Late + 9, Format = 0x402000;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> EarlyCode = {0x48, 0x89, 0xF7, // mov rdi, rsi
                                    0xE9};            // jmp Shared
  for (uint8_t B : rel32(Early + 8, Shared))
    EarlyCode.push_back(B);
  put(Code, Early, EarlyCode);
  std::vector<uint8_t> LateCode = {0x48, 0x8D, 0x3D}; // lea rdi, [fmt]
  for (uint8_t B : rel32(Late + 7, Format))
    LateCode.push_back(B);
  for (uint8_t B : {0x31, 0xC0, // xor eax, eax
                    0xE8})      // call printf
    LateCode.push_back(B);
  for (uint8_t B : rel32(Late + 14, Stub))
    LateCode.push_back(B);
  LateCode.push_back(0xC3); // ret
  put(Code, Late, LateCode);
  const auto EntryReads = [&](std::set<va_t> Entries) {
    BinaryImage Img = makeImportImage(
        Code, {{Early, "early"}, {Late, "late"}, {Stub, "printf_stub"}},
        {{Stub, "printf"}});
    addReadOnlyData(Img, Format, "%d %d\n");
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    Opts.OnlyFunctionEntries = std::move(Entries);
    const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
    EXPECT_TRUE(Result.Success) << Result.Error;
    return Result.CallEntryReadGPRs;
  };
  const auto Alone = EntryReads({Early, Stub});
  const auto Both = EntryReads({Early, Late, Stub});
  ASSERT_TRUE(Alone.count(Early));
  ASSERT_TRUE(Both.count(Early) && Both.count(Late));
  // late's call reads the two integers its format names.
  EXPECT_EQ(Both.at(Late)[x86reg::RSI / 8], 4);
  EXPECT_EQ(Both.at(Late)[x86reg::RDX / 8], 4);
  EXPECT_EQ(Both.at(Early), Alone.at(Early));
}

TEST(SysVCallContract, AFormattedCallFormatsTheValuesItPasses) {
  // fmt_show(buf, n, a, x) = snprintf(buf, n, "%d %.2f", a, x): the
  // recompiled call writes what the original does.
  constexpr va_t FmtShow = Text, Stub = Text + 0x20, Format = 0x402000;
  std::vector<uint8_t> Code(0x30, 0xCC);
  std::vector<uint8_t> FmtShowCode = {0x89, 0xD1,        // mov ecx, edx
                                      0x48, 0x8D, 0x15}; // lea rdx, [fmt]
  for (uint8_t B : rel32(FmtShow + 9, Format))
    FmtShowCode.push_back(B);
  for (uint8_t B : {0xB0, 0x01, // mov al, 1
                    0xE9})      // jmp snprintf
    FmtShowCode.push_back(B);
  for (uint8_t B : rel32(FmtShow + 16, Stub))
    FmtShowCode.push_back(B);
  put(Code, FmtShow, FmtShowCode);
  BinaryImage Img =
      makeImportImage(Code, {{FmtShow, "fmt_show"}, {Stub, "snprintf_stub"}},
                      {{Stub, "snprintf"}});
  addReadOnlyData(Img, Format, "%d %.2f");
  const std::string Source = liftEntries(Img, {FmtShow});
  const std::string Body = body(Source, "fmt_show");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(Body.find("\"%d %.2f\", arg2, arg3)"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("unknown"), std::string::npos) << Body;
  compileAndRun(Source + R"(
#include <string.h>
int main(void) {
  char Text[32];
  fmt_show((int64_t)(uintptr_t)Text, sizeof Text, 42, 3.25);
  return strcmp(Text, "42 3.25") == 0 ? 0 : 1;
}
)");
}

TEST(SysVCallContract, AFormatNamesTheStackWordsAFormattedCallPasses) {
  // fmt_five(buf, n, a, b, c, d) = snprintf(buf, n, "%ld %ld %ld %ld %ld",
  // a, b, c, d, a): the format names five arguments, of which d and a go
  // in stack words. The call passes all five, where it passed the three in
  // registers alone.
  constexpr va_t FmtFive = Text, Stub = Text + 0x30, Format = 0x402000;
  std::vector<uint8_t> Code(0x40, 0xCC);
  std::vector<uint8_t> FmtFiveCode = {0x48, 0x83, 0xEC, 0x08, // sub rsp, 8
                                      0x52,                   // push rdx
                                      0x41, 0x51,             // push r9
                                      0x4D, 0x89, 0xC1,       // mov r9, r8
                                      0x49, 0x89, 0xC8,       // mov r8, rcx
                                      0x48, 0x89, 0xD1,       // mov rcx, rdx
                                      0x48, 0x8D, 0x15};      // lea rdx, [fmt]
  for (uint8_t B : rel32(FmtFive + 23, Format))
    FmtFiveCode.push_back(B);
  for (uint8_t B : {0x31, 0xC0, // xor eax, eax
                    0xE8})      // call snprintf
    FmtFiveCode.push_back(B);
  for (uint8_t B : rel32(FmtFive + 30, Stub))
    FmtFiveCode.push_back(B);
  for (uint8_t B : {0x48, 0x83, 0xC4, 0x18, // add rsp, 0x18
                    0xC3})                  // ret
    FmtFiveCode.push_back(B);
  put(Code, FmtFive, FmtFiveCode);
  BinaryImage Img =
      makeImportImage(Code, {{FmtFive, "fmt_five"}, {Stub, "snprintf_stub"}},
                      {{Stub, "snprintf"}});
  addReadOnlyData(Img, Format, "%ld %ld %ld %ld %ld");
  const std::string Source = liftEntries(Img, {FmtFive});
  const std::string Body = body(Source, "fmt_five");
  ASSERT_FALSE(Body.empty()) << Source;
  // The pushed registers themselves, not the words they were pushed to.
  EXPECT_EQ(Body.find("var_"), std::string::npos) << Body;
  const size_t Call = Body.find("\"%ld %ld %ld %ld %ld\", ");
  ASSERT_NE(Call, std::string::npos) << Body;
  const llvm::StringRef Passed = llvm::StringRef(Body).substr(Call).take_until(
      [](char C) { return C == ';'; });
  EXPECT_EQ(Passed.count(','), 5u) << Body;
  EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("unknown"), std::string::npos) << Body;
  compileAndRun(Source + R"(
#include <string.h>
int main(void) {
  char Text[32];
  fmt_five((int64_t)(uintptr_t)Text, sizeof Text, 1, 2, 3, 4);
  return strcmp(Text, "1 2 3 4 1") == 0 ? 0 : 1;
}
)");
}

TEST(SysVCallContract, AFormatReachesItsCallInAFunctionAnotherRootEnters) {
  // fmt_show(buf, n, a, x) = snprintf(buf, n, "%d %.2f", a, x), the format
  // set one block before the call, as C++ code that may throw at the call
  // has it, in a function a second root enters: a block of its own whose
  // address the function takes. The format still reaches the call; read
  // block by block, the call took its arguments from the ordinary scan.
  constexpr va_t FmtShow = Text, Stub = Text + 0x40, Format = 0x402000;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> FmtShowCode = {0x48, 0x8D, 0x05}; // lea rax, [other]
  for (uint8_t B : rel32(FmtShow + 7, FmtShow + 0x24))
    FmtShowCode.push_back(B);
  for (uint8_t B : {0x48, 0x89, 0x07,  // mov [rdi], rax
                    0x89, 0xD1,        // mov ecx, edx
                    0x48, 0x8D, 0x15}) // lea rdx, [fmt]
    FmtShowCode.push_back(B);
  for (uint8_t B : rel32(FmtShow + 19, Format))
    FmtShowCode.push_back(B);
  for (uint8_t B : {0xEB, 0x00, // jmp +0: the call begins a block
                    0xB0, 0x01, // mov al, 1
                    0xE9})      // jmp snprintf
    FmtShowCode.push_back(B);
  for (uint8_t B : rel32(FmtShow + 28, Stub))
    FmtShowCode.push_back(B);
  put(Code, FmtShow, FmtShowCode);
  put(Code, FmtShow + 0x24, {0x31, 0xC0, 0xC3}); // xor eax, eax; ret
  BinaryImage Img =
      makeImportImage(Code, {{FmtShow, "fmt_show"}, {Stub, "snprintf_stub"}},
                      {{Stub, "snprintf"}});
  addReadOnlyData(Img, Format, "%d %.2f");
  const std::string Source = liftEntries(Img, {FmtShow});
  const std::string Body = body(Source, "fmt_show");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(Body.find("\"%d %.2f\", arg2, arg3)"), std::string::npos) << Body;
}

TEST(SysVCallContract, ADoubleAFormatNamesInAStackWordIsItsBits) {
  // fmt_nine(buf, n, x0 .. x7) = snprintf(buf, n, "%.1f ... %.1f", x0 ..
  // x7, x0): the ninth double finds the vector registers full and goes in a
  // stack word.
  constexpr va_t FmtNine = Text, Stub = Text + 0x30, Format = 0x402000;
  std::vector<uint8_t> Code(0x40, 0xCC);
  std::vector<uint8_t> FmtNineCode = {0x48, 0x83, 0xEC, 0x18, // sub rsp, 0x18
                                      0xF2, 0x0F, 0x11, 0x04,
                                      0x24,              // movsd [rsp], xmm0
                                      0x48, 0x8D, 0x15}; // lea rdx, [fmt]
  for (uint8_t B : rel32(FmtNine + 16, Format))
    FmtNineCode.push_back(B);
  for (uint8_t B : {0xB0, 0x08, // mov al, 8
                    0xE8})      // call snprintf
    FmtNineCode.push_back(B);
  for (uint8_t B : rel32(FmtNine + 23, Stub))
    FmtNineCode.push_back(B);
  for (uint8_t B : {0x48, 0x83, 0xC4, 0x18, // add rsp, 0x18
                    0xC3})                  // ret
    FmtNineCode.push_back(B);
  put(Code, FmtNine, FmtNineCode);
  BinaryImage Img =
      makeImportImage(Code, {{FmtNine, "fmt_nine"}, {Stub, "snprintf_stub"}},
                      {{Stub, "snprintf"}});
  addReadOnlyData(Img, Format, "%.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f");
  const std::string Source = liftEntries(Img, {FmtNine});
  const std::string Body = body(Source, "fmt_nine");
  ASSERT_FALSE(Body.empty()) << Source;
  const size_t Call = Body.find("%.1f\", ");
  ASSERT_NE(Call, std::string::npos) << Body;
  const llvm::StringRef Passed = llvm::StringRef(Body).substr(Call).take_until(
      [](char C) { return C == ';'; });
  EXPECT_EQ(Passed.count(','), 9u) << Body;
  EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Body;
  // The stored double itself, not the word it was stored to.
  EXPECT_EQ(Body.find("var_"), std::string::npos) << Body;
  compileAndRun(Source + R"(
#include <string.h>
int main(void) {
  char Text[64];
  fmt_nine((int64_t)(uintptr_t)Text, sizeof Text, 1.5, 2.5, 3.5, 4.5, 5.5,
           6.5, 7.5, 8.5);
  return strcmp(Text, "1.5 2.5 3.5 4.5 5.5 6.5 7.5 8.5 1.5") == 0 ? 0 : 1;
}
)");
}

TEST(SysVCallContract, ASharedCallTakesTheFormatAnotherBodyGivesIt) {
  // b(x) = printf("%d", x) loads the format and calls; a jumps straight to
  // that call with its own registers, a(f, x) = printf(f, x).  A run that
  // lifts b before a makes the call they share a formatted one, which reads
  // the value after the format, for a too.  a's facts, kept from a run that
  // reached a alone, read an ordinary call and must not stand in for it.
  constexpr va_t B = Text, Call = B + 7, A = Text + 0x10, Q = Text + 0x20,
                 R = Text + 0x30, Stub = Text + 0x40, Format = 0x402000;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> BCode = {0x48, 0x8D, 0x3D}; // lea rdi, [fmt]
  for (uint8_t Byte : rel32(Call, Format))
    BCode.push_back(Byte);
  BCode.push_back(0xE8); // call printf
  for (uint8_t Byte : rel32(Call + 5, Stub))
    BCode.push_back(Byte);
  BCode.push_back(0xC3); // ret
  put(Code, B, BCode);
  std::vector<uint8_t> ACode = {0xE9}; // jmp to b's call
  for (uint8_t Byte : rel32(A + 5, Call))
    ACode.push_back(Byte);
  put(Code, A, ACode);
  std::vector<uint8_t> QCode = {0xE8}; // call b
  for (uint8_t Byte : rel32(Q + 5, B))
    QCode.push_back(Byte);
  QCode.push_back(0xE8); // call a
  for (uint8_t Byte : rel32(Q + 10, A))
    QCode.push_back(Byte);
  QCode.push_back(0xC3); // ret
  put(Code, Q, QCode);
  std::vector<uint8_t> RCode = {0xE8}; // call a
  for (uint8_t Byte : rel32(R + 5, A))
    RCode.push_back(Byte);
  RCode.push_back(0xC3); // ret
  put(Code, R, RCode);
  BinaryImage Img = makeImportImage(
      Code, {{B, "b"}, {A, "a"}, {Q, "q"}, {R, "r"}}, {{Stub, "printf"}});
  addReadOnlyData(Img, Format, "%d");
  const auto Run = [&](va_t Entry, PipelineAnalysisCache *Cache) {
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    Opts.OnlyFunctionEntries = {Entry};
    Opts.AnalysisCache = Cache;
    return Pipeline().run(Img, Ctx, Opts);
  };
  PipelineAnalysisCache Cache;
  for (va_t Root : {R, Q}) {
    SCOPED_TRACE(Root);
    const PipelineResult Kept = Run(Root, &Cache), Cold = Run(Root, nullptr);
    EXPECT_EQ(Kept.CallEntryReadGPRs, Cold.CallEntryReadGPRs);
    EXPECT_EQ(Kept.CallMayWriteGPRs, Cold.CallMayWriteGPRs);
    EXPECT_EQ(Kept.CallEntryStackArgs, Cold.CallEntryStackArgs);
  }
}

TEST(SysVCallContract, AProgramsOwnErrReturnsToTheCodeAfterItsCall) {
  // gawk takes its C library from libc.so.6 and defines its own err, which
  // returns: its warning saves a global, sets it, calls err and restores it.
  // The CFG keeps the code after the call, but by err's name alone both C
  // writers dropped the restoring store.
  constexpr va_t Warn = Text, Err = Text + 0x40, Global = 0x404000;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> WarnCode = {0x53, 0x8B, 0x1D}; // push rbx; mov ebx,
  const auto Rip = [&](va_t Target) {                 //   [rip + Target]
    for (uint8_t B : rel32(Warn + WarnCode.size() + 4, Target))
      WarnCode.push_back(B);
  };
  Rip(Global);
  WarnCode.insert(WarnCode.end(), {0x89, 0x3D}); // mov [rip + Global], edi
  Rip(Global);
  WarnCode.push_back(0xE8); // call err
  Rip(Err);
  WarnCode.insert(WarnCode.end(), {0x89, 0x1D}); // mov [rip + Global], ebx
  Rip(Global);
  WarnCode.insert(WarnCode.end(), {0x5B, 0xC3}); // pop rbx; ret
  put(Code, Warn, WarnCode);
  // err counts its calls in the global's second word, so no consumer may
  // drop the call as one that does nothing.
  std::vector<uint8_t> ErrCode = {0xC7, 0x05}; // mov dword [rip + Global+4],
  for (uint8_t B : rel32(Err + 10, Global + 4))
    ErrCode.push_back(B);
  ErrCode.insert(ErrCode.end(), {0x01, 0x00, 0x00, 0x00, 0xC3}); // 1; ret
  put(Code, Err, ErrCode);
  BinaryImage Img =
      makeImportImage(Code, {{Warn, "warn_saved"}, {Err, "err"}}, {});
  Img.DynInfo.NeededLibs = {"libc.so.6"};
  // gawk exports its err, which keeps the name in LLVM's module.
  Export Exported;
  Exported.Name = "err";
  Exported.Addr = Err;
  Img.Exports.push_back(Exported);
  Segment Data;
  Data.Name = ".data";
  Data.VA = Global;
  Data.Size = Data.FileSz = 8;
  Data.Data.assign(8, 0);
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Img.Segments.push_back(std::move(Data));
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.LiftMode = LLVM;
    Options.SourceProjection = LLVM;
    const auto Result = Pipeline().run(Img, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    CEmitterOptions Emit;
    Emit.TheArch = Img.Arch;
    Emit.Format = Img.Format;
    Emit.Image = &Img;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(
        LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, OS, Emit, nullptr, &Img)
             : HighCEmitter().emit(Result.HighFuncs, OS, Emit));
    OS.flush();
    const std::string Body = body(Source, "warn_saved");
    ASSERT_FALSE(Body.empty()) << Source;
    const size_t Call = Body.find("err");
    ASSERT_NE(Call, std::string::npos) << Body;
    EXPECT_NE(Body.find(" = ", Call), std::string::npos) << Body;
  }
}

TEST(SysVCallContract, AVariadicImportsFixedArgumentsReachItFromAJoin) {
  // wrap(flag) picks the format in either arm of an `if` and calls
  // __fprintf_chk(0, 2, fmt) after the join: the format reaches the call as
  // the value of EDX on both paths, not as a value the call site never set.
  constexpr va_t Wrap = Text, Stub = Text + 0x40;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> WrapCode = {
      0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
      0x85, 0xFF,                   // test edi, edi
      0x74, 0x07,                   // je L1
      0xBA, 0x11, 0x11, 0x00, 0x00, // mov edx, 0x1111
      0xEB, 0x05,                   // jmp L2
      0xBA, 0x22, 0x22, 0x00, 0x00, // L1: mov edx, 0x2222
      0xBE, 0x02, 0x00, 0x00, 0x00, // L2: mov esi, 2
      0x31, 0xFF,                   // xor edi, edi
      0x31, 0xC0,                   // xor eax, eax
      0xE8};                        // call __fprintf_chk
  for (uint8_t B : rel32(Wrap + WrapCode.size() + 4, Stub))
    WrapCode.push_back(B);
  for (uint8_t B : {0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                    0xC3})                  // ret
    WrapCode.push_back(B);
  put(Code, Wrap, WrapCode);
  const BinaryImage Img =
      makeImportImage(Code, {{Wrap, "wrap"}}, {{Stub, "__fprintf_chk"}});
  const std::string Source = liftEntries(Img, {Wrap});
  const std::string Body = body(Source, "wrap");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(Body.find("__fprintf_chk("), std::string::npos) << Body;
  EXPECT_EQ(Body.find("unknown value"), std::string::npos) << Body;
}

TEST(SysVCallContract, ACallTwoPathsShareTakesTheArgumentsBothFormatsName) {
  // report(flag, n, s, c) prints n with "%lu%c" in one arm and s with
  // "%s%c" in the other, and both arms jump to one __fprintf_chk call, as
  // sed's cross-jumped calls do.  Each arm sets the format and its two
  // arguments; the call passes them all whichever arm ran.  Where the formats
  // name different arguments, each arm makes the call its own describes.
  constexpr va_t Report = Text, Stub = Text + 0x40, First = 0x402000,
                 Second = 0x402010;
  const auto Lift = [&](const char *FirstFormat, const char *SecondFormat) {
    std::vector<uint8_t> Code(0x50, 0xCC);
    std::vector<uint8_t> ReportCode = {0x48, 0x83, 0xEC, 0x08, // sub rsp, 8
                                       0x85, 0xFF,             // test edi, edi
                                       0x74, 0x10,             // je L1
                                       0x44, 0x0F, 0xBE, 0xC1, // movsx r8d, cl
                                       0x48, 0x89, 0xF1,       // mov rcx, rsi
                                       0x48, 0x8D, 0x15}; // lea rdx, [first]
    for (uint8_t B : rel32(Report + 22, First))
      ReportCode.push_back(B);
    for (uint8_t B : {0xEB, 0x0E,             // jmp L2
                      0x44, 0x0F, 0xBE, 0xC1, // L1: movsx r8d, cl
                      0x48, 0x89, 0xD1,       // mov rcx, rdx
                      0x48, 0x8D, 0x15})      // lea rdx, [second]
      ReportCode.push_back(B);
    for (uint8_t B : rel32(Report + 38, Second))
      ReportCode.push_back(B);
    for (uint8_t B : {0xBE, 0x02, 0x00, 0x00, 0x00, // L2: mov esi, 2
                      0x31, 0xFF,                   // xor edi, edi
                      0x31, 0xC0,                   // xor eax, eax
                      0xE8})                        // call __fprintf_chk
      ReportCode.push_back(B);
    for (uint8_t B : rel32(Report + 52, Stub))
      ReportCode.push_back(B);
    for (uint8_t B : {0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                      0xC3})                  // ret
      ReportCode.push_back(B);
    put(Code, Report, ReportCode);
    BinaryImage Img =
        makeImportImage(Code, {{Report, "report"}}, {{Stub, "__fprintf_chk"}});
    addReadOnlyData(Img, First, FirstFormat);
    addReadOnlyData(Img, Second, SecondFormat);
    const std::string Source = liftEntries(Img, {Report});
    return body(Source, "report");
  };
  const llvm::Regex FiveArguments(
      "__fprintf_chk\\([^,]+, 2, [^,]+, [^,]+, [^,]+\\);");
  const std::string Shared = Lift("%lu%c", "%s%c");
  ASSERT_FALSE(Shared.empty());
  EXPECT_TRUE(FiveArguments.match(Shared)) << Shared;
  const std::string Different = Lift("%lu%c", "%s");
  ASSERT_FALSE(Different.empty());
  const llvm::Regex FourArguments(
      "__fprintf_chk\\([^,]+, 2, \"%s\", [^,]+\\);");
  EXPECT_TRUE(FiveArguments.match(Different)) << Different;
  EXPECT_TRUE(FourArguments.match(Different)) << Different;
  EXPECT_EQ(llvm::StringRef(Different).count("__fprintf_chk("), 2u)
      << Different;
}

TEST(SysVCallContract, AFormatACatalogTranslatesNamesItsMessagesArguments) {
  // say(n, who) = printf(gettext("%d of %s\n"), n, who), with RCX left
  // holding n as well. What the catalog returns has the conversions of the
  // message it was passed, so the call passes the two the message names and
  // not the register after them. A lookup of a message the function is
  // handed says nothing, and neither do two messages that name different
  // arguments or of which one is handed in, nor a translation the format
  // register held before another value replaced it.
  constexpr va_t Say = Text, Lookup = Text + 0x40, Print = Text + 0x48,
                 Message = 0x402000, Other = 0x402010;
  enum class Passed {
    Constant,
    Given,
    TwoAlike,
    TwoDifferent,
    OneOfTwoGiven,
    Replaced
  };
  const auto Lift = [&](Passed Kind) {
    const bool Plural = Kind == Passed::TwoAlike ||
                        Kind == Passed::TwoDifferent ||
                        Kind == Passed::OneOfTwoGiven;
    std::vector<uint8_t> Code(0x50, 0xCC);
    std::vector<uint8_t> SayCode = {0x53,                   // push rbx
                                    0x41, 0x54,             // push r12
                                    0x48, 0x83, 0xEC, 0x08, // sub rsp, 8
                                    0x89, 0xFB,             // mov ebx, edi
                                    0x49, 0x89, 0xF4};      // mov r12, rsi
    if (Kind == Passed::Given) {
      // mov rdi, rsi, and four bytes of nop
      for (uint8_t B : {0x48, 0x89, 0xF7, 0x0F, 0x1F, 0x40, 0x00})
        SayCode.push_back(B);
    } else {
      for (uint8_t B : {0x48, 0x8D, 0x3D}) // lea rdi, [message]
        SayCode.push_back(B);
      for (uint8_t B : rel32(Say + 19, Message))
        SayCode.push_back(B);
    }
    if (Kind == Passed::OneOfTwoGiven) {
      // mov rsi, r12, and four bytes of nop
      for (uint8_t B : {0x4C, 0x89, 0xE6, 0x0F, 0x1F, 0x40, 0x00})
        SayCode.push_back(B);
    } else if (Plural) {
      for (uint8_t B : {0x48, 0x8D, 0x35}) // lea rsi, [other]
        SayCode.push_back(B);
      for (uint8_t B : rel32(Say + 26, Other))
        SayCode.push_back(B);
    }
    if (Plural)
      for (uint8_t B : {0x48, 0x63, 0xD3}) // movsxd rdx, ebx
        SayCode.push_back(B);
    va_t AfterLookup = Say + (Plural ? 34 : 24);
    SayCode.push_back(0xE8); // call the lookup
    for (uint8_t B : rel32(AfterLookup, Lookup))
      SayCode.push_back(B);
    for (uint8_t B : {0x48, 0x89, 0xC7}) // mov rdi, rax
      SayCode.push_back(B);
    if (Kind == Passed::Replaced) {
      for (uint8_t B : {0x4C, 0x89, 0xE7}) // mov rdi, r12
        SayCode.push_back(B);
      AfterLookup += 3;
    }
    for (uint8_t B : {0x89, 0xDE,       // mov esi, ebx
                      0x4C, 0x89, 0xE2, // mov rdx, r12
                      0x89, 0xD9,       // mov ecx, ebx
                      0x31, 0xC0,       // xor eax, eax
                      0xE8})            // call printf
      SayCode.push_back(B);
    for (uint8_t B : rel32(AfterLookup + 17, Print))
      SayCode.push_back(B);
    for (uint8_t B : {0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                      0x41, 0x5C,             // pop r12
                      0x5B,                   // pop rbx
                      0xC3})                  // ret
      SayCode.push_back(B);
    put(Code, Say, SayCode);
    BinaryImage Img = makeImportImage(
        Code, {{Say, "say"}},
        {{Lookup, Plural ? "ngettext" : "gettext"}, {Print, "printf"}});
    addReadOnlyData(Img, Message, "%d of %s\n");
    addReadOnlyData(Img, Other,
                    Kind == Passed::TwoDifferent ? "%s of them\n"
                                                 : "%d of %s!\n");
    return liftEntries(Img, {Say});
  };
  const llvm::Regex TwoArguments("printf\\([^,;]+, [^,;]+, [^,;]+\\);");
  for (const Passed Kind : {Passed::Constant, Passed::TwoAlike}) {
    SCOPED_TRACE(int(Kind));
    const std::string Source = Lift(Kind);
    const std::string Body = body(Source, "say");
    ASSERT_FALSE(Body.empty()) << Source;
    EXPECT_TRUE(TwoArguments.match(Body)) << Body;
    compileAndRun(Source + R"C(
int main(void) { return say(3, (int64_t)(uintptr_t)"seven") < 11; }
)C");
  }
  for (const Passed Kind : {Passed::Given, Passed::TwoDifferent,
                            Passed::OneOfTwoGiven, Passed::Replaced}) {
    SCOPED_TRACE(int(Kind));
    const std::string Body = body(Lift(Kind), "say");
    ASSERT_FALSE(Body.empty());
    EXPECT_NE(Body.find("printf("), std::string::npos) << Body;
    EXPECT_FALSE(TwoArguments.match(Body)) << Body;
  }
}

TEST(SysVCallContract, EachPathToASharedCallPassesWhatItsFormatNames) {
  // pick(buf, v, kind) = sprintf(buf, "...", v[0..5]) where kind is not
  // zero, and sprintf(buf, "...", v[0..4]) where it is. The compiler merged
  // the two calls: each path sets its format up and pushes the words the
  // other does not, then both push v[4] and call. No one argument list is
  // that call's, and the ordinary scan passed what the shared block set up
  // alone. Each path has its call again.
  constexpr va_t Pick = Text, Stub = Text + 0x80, Six = Text + 0x1000,
                 Five = Text + 0x1040;
  const std::vector<uint8_t> TwoPaths = {
      0x4C, 0x8B, 0x56, 0x20, 0x4C, 0x8B, 0x5E, 0x28, 0x48, 0x8B, 0x4E, 0x08,
      0x4C, 0x8B, 0x46, 0x10, 0x4C, 0x8B, 0x4E, 0x18, 0x48, 0x89, 0xD0, 0x48,
      0x8B, 0x16, 0x48, 0x85, 0xC0, 0x74, 0x0F, 0x48, 0x8D, 0x35, 0xDA, 0x0F,
      0x00, 0x00, 0x48, 0x83, 0xEC, 0x08, 0x41, 0x53, 0xEB, 0x0B, 0x48, 0x8D,
      0x35, 0x0B, 0x10, 0x00, 0x00, 0x48, 0x83, 0xEC, 0x10, 0x41, 0x52, 0x31,
      0xC0, 0xE8, 0x3E, 0x00, 0x00, 0x00, 0x48, 0x83, 0xC4, 0x18, 0xC3};
  const std::vector<uint8_t> ThreePaths = {
      0x4C, 0x8B, 0x56, 0x20, 0x4C, 0x8B, 0x5E, 0x28, 0x48, 0x8B, 0x4E, 0x08,
      0x4C, 0x8B, 0x46, 0x10, 0x4C, 0x8B, 0x4E, 0x18, 0x48, 0x89, 0xD0, 0x48,
      0x8B, 0x16, 0x48, 0x85, 0xC0, 0x74, 0x21, 0x48, 0x83, 0xF8, 0x01, 0x74,
      0x0C, 0x48, 0x8B, 0x76, 0x30, 0x48, 0x83, 0xEC, 0x08, 0x41, 0x53, 0xEB,
      0x1A, 0x48, 0x8D, 0x35, 0xC8, 0x0F, 0x00, 0x00, 0x48, 0x83, 0xEC, 0x08,
      0x41, 0x53, 0xEB, 0x0B, 0x48, 0x8D, 0x35, 0xF9, 0x0F, 0x00, 0x00, 0x48,
      0x83, 0xEC, 0x10, 0x41, 0x52, 0x31, 0xC0, 0xE8, 0x2C, 0x00, 0x00, 0x00,
      0x48, 0x83, 0xC4, 0x18, 0xC3};
  const auto Image = [&](const std::vector<uint8_t> &PickCode,
                         const char *First, const char *Second) {
    std::vector<uint8_t> Code(0x90, 0xCC);
    put(Code, Pick, PickCode);
    BinaryImage Img =
        makeImportImage(Code, {{Pick, "pick"}}, {{Stub, "sprintf"}});
    addReadOnlyData(Img, Six, First);
    addReadOnlyData(Img, Five, Second);
    return Img;
  };
  const auto Lift = [&](const std::vector<uint8_t> &PickCode, const char *First,
                        const char *Second) {
    return liftEntries(Image(PickCode, First, Second), {Pick});
  };
  // The calls of \p Body with \p Format, and what each passes after it.
  const auto Arguments = [](llvm::StringRef Body, llvm::StringRef Format) {
    std::vector<size_t> Counts;
    for (size_t At = Body.find(Format); At != llvm::StringRef::npos;
         At = Body.find(Format, At + 1))
      Counts.push_back(Body.substr(At)
                           .take_until([](char C) { return C == ';'; })
                           .count(','));
    return Counts;
  };
  constexpr const char *SixLongs = "%ld %ld %ld %ld %ld %ld.",
                       *FiveLongs = "%ld %ld %ld %ld %ld!";
  const auto PickImage = Image(TwoPaths, SixLongs, FiveLongs);
  for (bool Source : {false, true}) {
    SCOPED_TRACE(Source);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Pick};
    Options.LiftMode = true;
    Options.SourceProjection = Source;
    auto Result = Pipeline().run(PickImage, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    const auto &Calls = Result.MedFuncs.front().CallInfos;
    if (!Source) {
      EXPECT_EQ(Calls.size(), 1u);
      continue;
    }
    std::vector<size_t> Counts;
    for (const auto &Call : Calls)
      Counts.push_back(Call.Args.size());
    llvm::sort(Counts);
    EXPECT_EQ(Counts, (std::vector<size_t>{7, 8}));
  }
  const std::string Two = Lift(TwoPaths, SixLongs, FiveLongs);
  const std::string Body = body(Two, "pick");
  ASSERT_FALSE(Body.empty()) << Two;
  EXPECT_EQ(Arguments(Body, SixLongs), std::vector<size_t>{6}) << Body;
  EXPECT_EQ(Arguments(Body, FiveLongs), std::vector<size_t>{5}) << Body;
  EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Body;
  compileAndRun(Two + R"(
#include <string.h>
int main(void) {
  char Text[64];
  int64_t Values[6] = {1, 2, 3, 4, 5, 6};
  pick((int64_t)(uintptr_t)Text, Values, 1);
  if (strcmp(Text, "1 2 3 4 5 6."))
    return 1;
  pick((int64_t)(uintptr_t)Text, Values, 0);
  return strcmp(Text, "1 2 3 4 5!") ? 2 : 0;
}
)");
  // Two formats that name the same places need no call of their own, though
  // one reads an `int` where the other reads a `long`: the place is passed
  // whole, and the `int` is its low bytes.
  const std::string Alike =
      Lift(TwoPaths, "%ld %d %ld %ld %ld.", "%ld %ld %ld %ld %d!");
  const std::string One = body(Alike, "pick");
  ASSERT_FALSE(One.empty()) << Alike;
  EXPECT_EQ(llvm::StringRef(One).count("sprintf("), 1u) << One;
  compileAndRun(Alike + R"(
#include <string.h>
int main(void) {
  char Text[64];
  int64_t Values[6] = {1, (5ll << 32) + 2, 3, 4, (7ll << 32) + 5, 6};
  pick((int64_t)(uintptr_t)Text, Values, 1);
  if (strcmp(Text, "1 2 3 4 30064771077."))
    return 1;
  pick((int64_t)(uintptr_t)Text, Values, 0);
  return strcmp(Text, "1 21474836482 3 4 5!") ? 2 : 0;
}
)");
  // A third path takes its format from the caller, which says nothing of
  // the call: a path with a format of its own still leaves with it.
  const std::string Three = Lift(ThreePaths, SixLongs, FiveLongs);
  const std::string Given = body(Three, "pick");
  ASSERT_FALSE(Given.empty()) << Three;
  EXPECT_EQ(Arguments(Given, SixLongs), std::vector<size_t>{6}) << Given;
}

TEST(SysVCallContract, ASharedCallIsBoundOnlyWhereEveryPathThatStaysAgrees) {
  // Three blocks lead to one call. Each sets the format's register: to a
  // string that names two arguments, to one that names one, and to a
  // constant or to what the caller passed. Where the caller passed it, the
  // second block falls through to the call instead of jumping to it.
  constexpr va_t Stub = Text + 0x80, First = 0x402000, Second = First + 0x20;
  for (const bool Given : {false, true}) {
    SCOPED_TRACE(Given);
    BinaryImage Img = makeImportImage(std::vector<uint8_t>(0x90, 0xCC),
                                      {{Text, "report"}}, {{Stub, "printf"}});
    addReadOnlyData(Img, First, "%s %s");
    addReadOnlyData(Img, Second, "%s");
    const auto Op = [](va_t Addr, NdOp Opcode, NdVar Output, NdVar Input) {
      LowOp Result;
      Result.Opcode = Opcode;
      Result.Addr = Addr;
      Result.Output = Output;
      Result.addInput(Input);
      return Result;
    };
    LowFunc F;
    F.Entry = Text;
    F.Blocks.resize(5);
    for (int I = 0; I < 5; ++I) {
      F.Blocks[I].Id = I;
      F.Blocks[I].StartAddr = Text + I * 0x10;
    }
    LowBlock &Call = F.Blocks[4];
    for (int I : {1, 2, 3}) {
      LowBlock &Path = F.Blocks[I];
      F.Blocks[0].Succs.push_back(I);
      Path.Preds = {0};
      Path.Succs = {4};
      Call.Preds.push_back(I);
      const NdVar Format = I == 1             ? NdVar::cst(First, 8)
                           : I == 2 || !Given ? NdVar::cst(Second, 8)
                                              : NdVar::reg(x86reg::RSI, 8);
      Path.Ops = {
          Op(Path.StartAddr, NdOp::COPY, NdVar::reg(x86reg::RDI, 8), Format)};
      if (!Given || I != 2)
        Path.Ops.push_back(Op(Path.StartAddr + 7, NdOp::BRANCH, {},
                              NdVar::cst(Call.StartAddr, 8)));
    }
    Call.Ops = {Op(Call.StartAddr, NdOp::COPY, NdVar::reg(x86reg::RAX, 4),
                   NdVar::cst(0, 4)),
                Op(Call.StartAddr + 2, NdOp::CALL, NdVar::reg(x86reg::RAX, 8),
                   NdVar::cst(Stub, 8))};
    std::map<va_t, FormattedCall> Calls;
    std::vector<SharedFormattedCall> Shared;
    pipeline_detail::collectFormattedCalls(Img, F, Calls, &Shared);
    EXPECT_TRUE(Calls.empty());
    ASSERT_EQ(Shared.size(), 1u);
    EXPECT_EQ(Shared[0].Call, Call.StartAddr + 2);
    // One path stays with the shared call and the others leave with theirs.
    // A path that does not jump cannot leave, and neither does one whose
    // format nothing is known of: the call the two share is no format's.
    ASSERT_EQ(Shared[0].Copies.size(), Given ? 1u : 2u);
    EXPECT_EQ(Shared[0].Kept.has_value(), !Given);
    if (!Given)
      EXPECT_EQ(Shared[0].Kept->Arguments.size(), 3u);
    std::map<va_t, FormattedCall> Own;
    const std::optional<LowFunc> Apart =
        pipeline_detail::projectSharedFormattedCalls(F, Shared, Own);
    ASSERT_TRUE(Apart.has_value());
    EXPECT_EQ(Own.count(Call.StartAddr + 2), Given ? 0u : 1u);
    EXPECT_EQ(Own.size(), Given ? 1u : 3u);
    // Each path that left makes the call at its own jump and ends there, as
    // the shared block does.
    ASSERT_EQ(Apart->Blocks.size(), 5u);
    EXPECT_EQ(Apart->Blocks[4].Preds.size(), Given ? 2u : 1u);
    for (const auto &[Jump, Passed] : Shared[0].Copies) {
      const auto Path =
          llvm::find_if(Apart->Blocks, [&](const LowBlock &Block) {
            return Block.Id != 4 && Block.Ops.size() &&
                   Block.Ops.back().Addr == Jump;
          });
      ASSERT_NE(Path, Apart->Blocks.end());
      EXPECT_EQ(Path->Ops.back().Opcode, NdOp::CALL);
      EXPECT_TRUE(Path->Succs.empty());
    }
  }
}

// void ensure(int n) { if (size < n) size = n; }
// label(buf, n, who) { ensure(n);
//   return sprintf(buf, "%ld %s %ld %s %ld", n, who, n, who, n); }
// The fifth value goes in a stack word, and the compiler pushes RAX under it to
// keep the stack aligned: whatever ensure left there. \p WritesRAX has ensure
// store through EAX, and \p PopsRAX pops the word into RAX before the return
// instead of RCX.
std::string liftAlignedLabel(bool WritesRAX, bool PopsRAX) {
  constexpr va_t Ensure = Text, Label = Text + 0x10, Stub = Text + 0x80,
                 Format = Text + 0x1000, Size = Text + 0x3000;
  std::vector<uint8_t> Code(0x90, 0xCC);
  put(Code, Ensure,
      WritesRAX
          ? std::vector<uint8_t>{0x39, 0x3D, 0xFA, 0x2F, 0x00, 0x00, 0x7D, 0x07,
                                 0x97, 0x89, 0x05, 0xF1, 0x2F, 0x00, 0x00, 0xC3}
          : std::vector<uint8_t>{0x39, 0x3D, 0xFA, 0x2F, 0x00, 0x00, 0x7D, 0x06,
                                 0x89, 0x3D, 0xF2, 0x2F, 0x00, 0x00, 0xC3});
  const uint8_t Release = PopsRAX ? 0x58 : 0x59;
  put(Code, Label,
      {0x53, 0x41, 0x54,    0x41, 0x55, 0x48, 0x89, 0xFB, 0x49, 0x89, 0xF4,
       0x49, 0x89, 0xD5,    0x0F, 0x1F, 0x00, 0x89, 0xF7, 0xE8, 0xD8, 0xFF,
       0xFF, 0xFF, 0x50,    0x41, 0x54, 0x48, 0x89, 0xDF, 0x48, 0x8D, 0x35,
       0xCB, 0x0F, 0x00,    0x00, 0x4C, 0x89, 0xE2, 0x4C, 0x89, 0xE9, 0x4D,
       0x89, 0xE0, 0x4D,    0x89, 0xE9, 0x31, 0xC0, 0xE8, 0x38, 0x00, 0x00,
       0x00, 0x5A, Release, 0x41, 0x5D, 0x41, 0x5C, 0x5B, 0xC3});
  BinaryImage Img = makeImportImage(
      Code, {{Ensure, "ensure"}, {Label, "label"}}, {{Stub, "sprintf"}});
  addReadOnlyData(Img, Format, "%ld %s %ld %s %ld");
  Segment Data;
  Data.Name = ".data";
  Data.VA = Size;
  Data.Size = Data.FileSz = 8;
  Data.Data.assign(8, 0);
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Img.Segments.push_back(std::move(Data));
  return liftEntries(Img, {Ensure, Label});
}

TEST(SysVCallContract, AWordPushedToAlignTheStackReadsNoResult) {
  // The format names five values and the `pop` after the call discards the
  // word, so nothing reads it and ensure returns nothing, on its early return
  // too.
  for (bool WritesRAX : {false, true}) {
    SCOPED_TRACE(WritesRAX);
    const std::string Source = liftAlignedLabel(WritesRAX, /*PopsRAX=*/false);
    EXPECT_NE(Source.find("void ensure("), std::string::npos) << Source;
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    compileAndRun(Source + R"C(
#include <string.h>
int main(void) {
  char Text[64];
  label((uintptr_t)Text, 7, (uintptr_t)"x");
  return strcmp(Text, "7 x 7 x 7") ? 1 : 0;
}
)C");
  }
  // `pop rax` before the return takes the word: it is ensure's result.
  const std::string ReadBack =
      liftAlignedLabel(/*WritesRAX=*/true, /*PopsRAX=*/true);
  EXPECT_EQ(ReadBack.find("void ensure("), std::string::npos) << ReadBack;
}

TEST(SysVCallContract, APushedRegisterNothingSetFailsWhereItIsReturned) {
  // ensure never writes RAX, so the word `pop rax` returns is what label was
  // entered with. No convention defines that: it must not read as a value,
  // nor as a variable no statement sets.
  const std::string Source =
      liftAlignedLabel(/*WritesRAX=*/false, /*PopsRAX=*/true);
  EXPECT_NE(Source.find("void ensure("), std::string::npos) << Source;
  EXPECT_NE(Source.find("__builtin_trap"), std::string::npos) << Source;
}

TEST(SysVCallContract, ALocalInAPushedWordIsNotTheRegisterPushed) {
  // void get(long *p) { *p = 42; }
  // long filled(void) { long x; get(&x); return x; }
  // `push rax` makes the room for x, so the word filled hands back is what get
  // wrote there. loaded is the same function as clang -O2 ends it.
  // long indexed(long i) { long x[1]; x[i] = 5; return x[0]; }
  // stepped only aligns the stack, and another push and pop in between move
  // the stack pointer: it hands back the RAX it was entered with, no value.
  constexpr va_t Get = Text, Helper = Text + 0x10, Filled = Text + 0x20,
                 Loaded = Text + 0x30, Stepped = Text + 0x40,
                 Indexed = Text + 0x50;
  std::vector<uint8_t> Code(0x60, 0xCC);
  put(Code, Get, {0x48, 0xC7, 0x07, 0x2A, 0x00, 0x00, 0x00, 0xC3});
  put(Code, Helper, {0xC3});
  put(Code, Filled,
      {0x50,                         // push rax
       0x48, 0x89, 0xE7,             // mov rdi, rsp
       0xE8, 0xD7, 0xFF, 0xFF, 0xFF, // call get
       0x58, 0xC3});                 // pop rax; ret
  put(Code, Loaded,
      {0x50, 0x48, 0x89, 0xE7, 0xE8, 0xC7, 0xFF, 0xFF, 0xFF, 0x48, 0x8B, 0x04,
       0x24,         // mov rax, [rsp]
       0x59, 0xC3}); // pop rcx; ret
  put(Code, Stepped,
      {0x50, 0x6A, 0x01, 0x5E, // push rax; push 1; pop rsi
       0xE8, 0xC7, 0xFF, 0xFF, 0xFF, 0x58, 0xC3});
  put(Code, Indexed,
      {0x50,                                           // push rax
       0x48, 0xC7, 0x04, 0xFC, 0x05, 0x00, 0x00, 0x00, // mov [rsp+rdi*8], 5
       0x58, 0xC3});                                   // pop rax; ret
  const BinaryImage Img = makeImportImage(Code,
                                          {{Get, "get"},
                                           {Helper, "helper"},
                                           {Filled, "filled"},
                                           {Loaded, "loaded"},
                                           {Stepped, "stepped"},
                                           {Indexed, "indexed"}},
                                          {});
  const std::string Source =
      liftEntries(Img, {Get, Helper, Filled, Loaded, Stepped});
  EXPECT_NE(Source.find("void stepped("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  compileAndRun(Source + R"C(
int main(void) { return filled() != 42 || loaded() != 42; }
)C");
  const std::string Element = liftEntries(Img, {Indexed});
  EXPECT_NE(Element.find(" indexed("), std::string::npos) << Element;
  EXPECT_EQ(Element.find("void indexed("), std::string::npos) << Element;
}

TEST(SysVCallContract, MachOConstantFormatMustFitTheReadOnlyDataSection) {
  // Linked Mach-O sections inherit __TEXT's execute permission. Only the
  // format and one integer reach printf, even if later registers are live.
  constexpr va_t Stub = Text + 0x80, Format = 0x402000;
  auto Img = makeImportImage(std::vector<uint8_t>(0x90, 0xCC),
                             {{Text, "report"}}, {{Stub, "_printf"}});
  Img.Format = BinaryFormat::MachO;
  addReadOnlyData(Img, Format, "+%d\n");
  Segment &Data = Img.Segments.back();
  Data.Name = "__TEXT";
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Section Strings;
  Strings.Name = "__cstring";
  Strings.SegmentName = Data.Name;
  Strings.VA = Format;
  Strings.Size = Data.Size;
  Strings.Flags = Data.Flags;
  Strings.Type = llvm::MachO::S_CSTRING_LITERALS;
  Img.Sections.push_back(Strings);
  LowFunc F;
  F.Entry = Text;
  F.Blocks.resize(1);
  auto &Block = F.Blocks.front();
  Block.Id = 0;
  Block.StartAddr = Text;
  LowOp Load, Call;
  Load.Opcode = NdOp::COPY;
  Load.Output = NdVar::reg(x86reg::RDI, 8);
  Load.addInput(NdVar::cst(Format, 8));
  Call.Opcode = NdOp::CALL;
  Call.Addr = Text + 7;
  Call.addInput(NdVar::cst(Stub, 8));
  Block.Ops = {Load, Call};
  auto Bind = [&] {
    std::map<va_t, FormattedCall> Calls;
    pipeline_detail::collectFormattedCalls(Img, F, Calls);
    return Calls;
  };
  const auto Calls = Bind();
  ASSERT_EQ(Calls.count(Call.Addr), 1u);
  const auto &Args = Calls.at(Call.Addr).Arguments;
  ASSERT_EQ(Args.size(), 2u);
  EXPECT_EQ(Args[1].Register, x86reg::RSI);
  EXPECT_EQ(Args[1].Bytes, 4);
  auto &Section = Img.Sections.back();
  Section.Type |= llvm::MachO::S_ATTR_SOME_INSTRUCTIONS;
  EXPECT_TRUE(Bind().empty());
  Section = Strings;
  Section.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  EXPECT_TRUE(Bind().empty());
  Section = Strings;
  --Section.Size; // The terminator is outside the section.
  EXPECT_TRUE(Bind().empty());
}

TEST(SysVCallContract, JoinedFormatsRequireCompleteCompatibleReachingValues) {
  constexpr va_t Stub = Text + 0x80, First = 0x402000, Second = First + 0x20;
  for (const auto Format : {BinaryFormat::ELF, BinaryFormat::MachO})
    for (bool Reverse : {false, true})
      for (unsigned Case = 0; Case < 15; ++Case) {
        SCOPED_TRACE(static_cast<int>(Format));
        SCOPED_TRACE(Reverse);
        SCOPED_TRACE(Case);
        BinaryImage Img =
            makeImportImage(std::vector<uint8_t>(0x90, 0xCC),
                            {{Text, "report"}}, {{Stub, "printf"}});
        Img.Format = Format;
        if (Format == BinaryFormat::MachO)
          Img.Imports.front().Name = "_printf";
        addReadOnlyData(Img, First,
                        Case == 1    ? "%p%c"
                        : Case >= 11 ? "%f%c"
                                     : "%llu%c");
        const char *Other = Case == 2   ? "%s"
                            : Case == 3 ? "%f%c"
                            : Case == 4 ? "%n%c"
                                        : "%s%c";
        addReadOnlyData(Img, Second, Case >= 11 ? "%f%c" : Other);
        auto Op = [](NdOp Code, NdVar Output,
                     std::initializer_list<NdVar> Inputs) {
          LowOp O;
          O.Opcode = Code;
          O.Output = Output;
          for (const auto &Input : Inputs)
            O.addInput(Input);
          return O;
        };
        LowFunc F;
        F.Entry = Text;
        F.Blocks.resize(4);
        for (int I = 0; I < 4; ++I) {
          F.Blocks[I].Id = I;
          F.Blocks[I].StartAddr = Text + 0x10 * I;
        }
        F.Blocks[0].Succs = {1, 2};
        for (int I : {1, 2}) {
          auto &B = F.Blocks[I];
          B.Preds = {0};
          B.Succs = {3};
          B.Ops = {Op(NdOp::COPY, NdVar::reg(x86reg::RDI, 8),
                      {NdVar::cst(I == 1 ? First : Second, 8)})};
        }
        auto &Join = F.Blocks[3];
        Join.Preds = Reverse ? std::vector<int>{2, 1} : std::vector<int>{1, 2};
        Join.Ops = {
            Op(NdOp::COPY, NdVar::reg(x86reg::RAX, 4), {NdVar::cst(0, 4)}),
            Op(NdOp::CALL, {}, {NdVar::cst(Stub, 8)})};
        Join.Ops.back().Addr = Join.StartAddr;
        if (Case == 5)
          F.Blocks[2].Ops.clear();
        if (Case == 6)
          F.Blocks[2].Ops.push_back(
              Op(NdOp::COPY, NdVar::reg(x86reg::RDI, 1), {NdVar::cst(0, 1)}));
        if (Case == 7)
          F.Blocks[2].Ops.push_back(
              Op(NdOp::CALL, {}, {NdVar::cst(Stub + 0x10, 8)}));
        if (Case == 8)
          Join.Preds.push_back(99);
        if (Case == 9) {
          ExceptionalEdge Edge;
          Edge.BlockId = 0;
          Join.ExceptionalPreds.push_back(Edge);
        }
        if (Case == 10)
          F.OrdinaryModuleAnalysisRoots.insert(Join.StartAddr);
        if (Case >= 11) {
          // The vector count reaches the call from its predecessors too.
          // A zero AL cannot supply the double the format names.
          for (int I : {1, 2}) {
            const unsigned Count = Case == 11 || (Case == 13 && I == 2) ? 0
                                   : Case == 14 && I == 2               ? 257
                                                                        : 1;
            F.Blocks[I].Ops.push_back(Op(NdOp::COPY, NdVar::reg(x86reg::RAX, 4),
                                         {NdVar::cst(Count, 4)}));
          }
          Join.Ops.erase(Join.Ops.begin());
        }
        if (Reverse)
          std::swap(F.Blocks[1], F.Blocks[2]);
        std::map<va_t, FormattedCall> Calls;
        pipeline_detail::collectFormattedCalls(Img, F, Calls);
        const bool Floating = Case == 12 || Case == 14;
        if (Case >= 2 && !Floating) {
          EXPECT_TRUE(Calls.empty());
          continue;
        }
        ASSERT_EQ(Calls.size(), 1u);
        const auto &Arguments = Calls.begin()->second.Arguments;
        ASSERT_EQ(Arguments.size(), 3u);
        EXPECT_EQ(Arguments[1].Register, Floating ? x86reg::XMM0 : x86reg::RSI);
        EXPECT_EQ(Arguments[1].Bytes, 8);
        EXPECT_EQ(Arguments[1].Floating, Floating);
        EXPECT_EQ(Arguments[1].Pointer, Case == 1);
        EXPECT_EQ(Arguments[2].Register, Floating ? x86reg::RSI : x86reg::RDX);
        EXPECT_EQ(Arguments[2].Bytes, 4);
      }
}

TEST(SysVCallContract, JoinedFormatsKeepEntryValuesAndProofLimitsUnknown) {
  constexpr va_t Stub = Text + 0x400, Format = 0x402000;
  for (unsigned Case = 0; Case < 4; ++Case) {
    SCOPED_TRACE(Case);
    auto Img = makeImportImage(std::vector<uint8_t>(0x410, 0xCC),
                               {{Text, "report"}}, {{Stub, "printf"}});
    addReadOnlyData(Img, Format, "%d%c");
    auto Copy = [](va_t Address) {
      LowOp O;
      O.Opcode = NdOp::COPY;
      O.Output = NdVar::reg(x86reg::RDI, 8);
      O.addInput(NdVar::cst(Address, 8));
      return O;
    };
    auto Call = [&](va_t Address) {
      LowOp O;
      O.Opcode = NdOp::CALL;
      O.Addr = Address;
      O.addInput(NdVar::cst(Stub, 8));
      return O;
    };
    LowFunc F;
    F.Entry = Text;
    auto Initialize = [&](unsigned Count) {
      F.Blocks.resize(Count);
      for (unsigned I = 0; I < Count; ++I) {
        F.Blocks[I].Id = I;
        F.Blocks[I].StartAddr = Text + 0x10 * I;
      }
    };
    if (Case == 0) {
      // A real initialization reaches the loop on its first iteration.
      Initialize(4);
      F.Blocks[0].Ops = {Copy(Format)};
      F.Blocks[0].Succs = {1};
      F.Blocks[1].Preds = {0, 2};
      F.Blocks[1].Succs = {2, 3};
      F.Blocks[2].Preds = {1};
      F.Blocks[2].Succs = {1};
      F.Blocks[3].Preds = {1};
      F.Blocks[3].Ops = {Call(F.Blocks[3].StartAddr)};
    } else if (Case == 1) {
      // A backedge cannot initialize a format on entry to the function.
      Initialize(2);
      F.Blocks[0].Preds = {1};
      F.Blocks[0].Succs = {1};
      F.Blocks[0].Ops = {Call(Text)};
      F.Blocks[1].Preds = {0};
      F.Blocks[1].Succs = {0};
      F.Blocks[1].Ops = {Copy(Format)};
    } else if (Case == 2) {
      // More alternatives than the bounded set retains prove no format.
      Initialize(7);
      for (int I = 1; I <= 5; ++I) {
        const va_t Address = Format + 0x20 * I;
        addReadOnlyData(Img, Address, "%d%c");
        F.Blocks[0].Succs.push_back(I);
        F.Blocks[I].Preds = {0};
        F.Blocks[I].Succs = {6};
        F.Blocks[I].Ops = {Copy(Address)};
        F.Blocks[6].Preds.push_back(I);
      }
      F.Blocks[6].Ops = {Call(F.Blocks[6].StartAddr)};
    } else {
      // An early call becomes known, but the reverse-ordered long sibling
      // path exhausts the fixed-point budget. Publish no partial result.
      Initialize(18);
      F.Blocks[0].Ops = {Copy(Format)};
      F.Blocks[0].Succs = {1, 3};
      F.Blocks[1].Preds = {0};
      F.Blocks[1].Succs = {2};
      F.Blocks[2].Preds = {1};
      F.Blocks[2].Ops = {Call(F.Blocks[2].StartAddr)};
      for (int I = 3; I < 18; ++I) {
        F.Blocks[I].Preds = {I == 3 ? 0 : I - 1};
        if (I + 1 < 18)
          F.Blocks[I].Succs = {I + 1};
      }
      std::reverse(F.Blocks.begin() + 1, F.Blocks.end());
    }
    std::map<va_t, FormattedCall> Calls;
    pipeline_detail::collectFormattedCalls(Img, F, Calls);
    EXPECT_EQ(Calls.size(), Case == 0 ? 1u : 0u);
  }
}

TEST(SysVCallContract, AJoinedFormatPrintsEveryArgumentOnBothPaths) {
  // report(buf, size, flag, n, s, c) shares one snprintf after choosing
  // "%llu%c" or "%s%c". Compile and execute both arms with a number whose
  // upper word is nonzero and a real string pointer.
  constexpr va_t Stub = Text + 0x40, First = 0x402000, Second = First + 0x20;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> Report = {0x48, 0x83, 0xEC, 0x08, // sub rsp, 8
                                 0x85, 0xD2,             // test edx, edx
                                 0x74, 0x0D,             // je string
                                 0x45, 0x0F, 0xBE, 0xC1, // movsx r8d, r9b
                                 0x48, 0x8D, 0x15};      // lea rdx, [first]
  for (uint8_t B : rel32(Text + 19, First))
    Report.push_back(B);
  for (uint8_t B : {0xEB, 0x0E,             // jmp call
                    0x4C, 0x89, 0xC1,       // string: mov rcx, r8
                    0x45, 0x0F, 0xBE, 0xC1, // movsx r8d, r9b
                    0x48, 0x8D, 0x15})      // lea rdx, [second]
    Report.push_back(B);
  for (uint8_t B : rel32(Text + 35, Second))
    Report.push_back(B);
  for (uint8_t B : {0x31, 0xC0, 0xE8}) // xor eax, eax; call snprintf
    Report.push_back(B);
  for (uint8_t B : rel32(Text + 42, Stub))
    Report.push_back(B);
  for (uint8_t B : {0x48, 0x83, 0xC4, 0x08, 0xC3})
    Report.push_back(B);
  put(Code, Text, Report);
  auto Img =
      makeImportImage(Code, {{Text, "joined_report"}}, {{Stub, "snprintf"}});
  addReadOnlyData(Img, First, "%llu%c");
  addReadOnlyData(Img, Second, "%s%c");
  const auto Source = liftEntries(Img, {Text});
  compileAndRun(Source + R"c(
#include <string.h>
int main(void) {
  char Buffer[64];
  if (joined_report((int64_t)(uintptr_t)Buffer, sizeof Buffer, 1,
                    UINT64_C(4294967303), (int64_t)(uintptr_t)"joined", '!') != 11 ||
      strcmp(Buffer, "4294967303!")) return 1;
  if (joined_report((int64_t)(uintptr_t)Buffer, sizeof Buffer, 0,
                    UINT64_C(4294967303), (int64_t)(uintptr_t)"joined", '?') != 7 ||
      strcmp(Buffer, "joined?")) return 2;
  return 0;
}
)c");
}

TEST(SysVCallContract, PassingALocalByAddressKeepsItsInitializerOffTheList) {
  // Initialise a local at the call SP, then pass either its address or a
  // disjoint address. The latter leaves a separate candidate stack word.
  for (const std::vector<uint8_t> &Store : std::vector<std::vector<uint8_t>>{
           {0xC6, 4, 0x24, 87},               // byte
           {0x66, 0xC7, 4, 0x24, 87, 0},      // word
           {0xC7, 4, 0x24, 87, 0, 0, 0},      // dword
           {0x48, 0xC7, 4, 0x24, 87, 0, 0, 0} // qword
       }) {
    SCOPED_TRACE(Store.size());
    for (uint8_t Offset : {0, 8}) {
      SCOPED_TRACE(unsigned(Offset));
      std::vector<uint8_t> Code = {0x48, 0x83, 0xEC, 24}; // sub rsp,24
      Code.insert(Code.end(), Store.begin(), Store.end());
      Code.insert(Code.end(),
                  {
                      0x48, 0x89, 0xF8,               // mov rax,rdi
                      0x48, 0x8B, 0x78, 8,            // mov rdi,[rax+8]
                      0x48, 0x8D, 0x74, 0x24, Offset, // lea rsi,[rsp+off]
                      0xBA, 1,    0,    0,    0,      // mov edx,1
                      0xB9, 2,    0,    0,    0,      // mov ecx,2
                      0xFF, 0x10,                     // call [rax]
                      0x48, 0x83, 0xC4, 24,   0xC3    // add rsp,24; ret
                  });
      const auto Image = makeImportImage(Code, {{Text, "send_item"}}, {});
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        const auto Source = liftWhole(Image, LLVM);
        const auto Caller = body(Source, "send_item");
        ASSERT_FALSE(Caller.empty()) << Source;
        EXPECT_EQ(pointer_call_text_test::pointerCallArguments(Caller),
                  Offset ? 5 : 4)
            << Caller;
        EXPECT_EQ(Caller.find("__builtin_trap"), std::string::npos) << Caller;
        if (!Offset && Store.front() == 0xC6)
          compileAndRun(Source + R"c(
static uint64_t receive_item(uint64_t context, uint64_t address,
                             uint64_t count, uint64_t kind) {
  return context == 31 && count == 1 && kind == 2 &&
         *(const uint8_t *)(uintptr_t)address == 87;
}
int main(void) {
  uint64_t table[] = {(uintptr_t)receive_item, 31};
  return send_item(table) != 1;
}
)c");
      }
    }
  }
}

TEST(SysVCallContract, ACallbackTakesTheLengthComputedAcrossALoop) {
  // Two arguments are set right before the call. An otherwise unused
  // counter in ECX also passes the string in RDX below it. A countdown
  // that controls the scan gives no such evidence.
  for (bool Length : {false, true}) {
    SCOPED_TRACE(Length);
    const uint8_t Start = Length ? 1 : 17;
    const uint8_t Exit = Length ? 7 : 9, Back = Length ? 0xF3 : 0xF1;
    std::vector<uint8_t> Code = {0x48, 0x83,  0xEC, 8,    // sub rsp,8
                                 0x48, 0x89,  0xF8,       // mov rax,rdi
                                 0x48, 0x89,  0xF2,       // mov rdx,rsi
                                 0xB9, Start, 0,    0, 0, // mov ecx,count
                                 0x4C, 0x8D,  0x52, 1,    // lea r10,[rdx+1]
                                 0x41, 0x80,  0x3A, 0, // loop: cmp byte [r10],0
                                 0x74, Exit};          // je finish
    if (Length)
      Code.insert(Code.end(), {0xFF, 0xC1}); // inc ecx
    else
      Code.insert(Code.end(), {0xFF, 0xC9, 0x74, 5}); // dec ecx; je finish
    Code.insert(Code.end(), {
                                0x49, 0xFF, 0xC2,    // inc r10
                                0xEB, Back,          // jmp loop
                                0x48, 0x8B, 0x78, 8, // finish: mov rdi,[rax+8]
                                0xBE, 7,    0,    0, 0,   // mov esi,7
                                0xFF, 0x10,               // call [rax]
                                0x48, 0x83, 0xC4, 8, 0xC3 // add rsp,8; ret
                            });
    const auto Image = makeImportImage(Code, {{Text, "scan_item"}}, {});
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      const auto Source = liftWhole(Image, LLVM);
      const auto Caller = body(Source, "scan_item");
      ASSERT_FALSE(Caller.empty()) << Source;
      ASSERT_EQ(pointer_call_text_test::pointerCallArguments(Caller),
                Length ? 4 : 2)
          << Caller;
      EXPECT_EQ(Caller.find("__builtin_trap"), std::string::npos) << Caller;
      if (Length)
        compileAndRun(Source + R"c(
static const char *expected;
static uint64_t visit_item(uint64_t context, uint64_t kind,
                           uint64_t text, uint64_t length) {
  return context == 31 && kind == 7 && text == (uintptr_t)expected
             ? length : 0;
}
int main(void) {
  uint64_t table[] = {(uintptr_t)visit_item, 31};
  char a[] = "x", b[] = "longer";
  expected = a;
  if (scan_item(table, (uintptr_t)a) != 1) return 1;
  expected = b;
  return scan_item(table, (uintptr_t)b) != 6;
}
)c");
    }
  }
}

TEST(SysVCallContract, AJoinedLoadForTheOtherExitIsNotAParameter) {
  // Either field may be returned instead of making the call. R8 joins
  // at the test but neither path computes a fifth callback argument.
  const std::vector<uint8_t> Code = {
      0x85, 0xD2,               // test edx,edx
      0x74, 6,                  // je left
      0x4C, 0x8B, 0x47, 16,     // mov r8,[rdi+16]
      0xEB, 4,                  // jmp both
      0x4C, 0x8B, 0x47, 24,     // left: mov r8,[rdi+24]
      0x85, 0xF6,               // both: test esi,esi
      0x74, 30,                 // je done
      0x48, 0x83, 0xEC, 8,      // sub rsp,8
      0x48, 0x89, 0xF8,         // mov rax,rdi
      0x48, 0x8B, 0x78, 8,      // mov rdi,[rax+8]
      0xBE, 11,   0,    0,   0, // mov esi,11
      0xBA, 13,   0,    0,   0, // mov edx,13
      0x31, 0xC9,               // xor ecx,ecx
      0xFF, 0x10,               // call [rax]
      0x48, 0x83, 0xC4, 8,      // add rsp,8
      0xC3,                     // ret
      0x4C, 0x89, 0xC0, 0xC3    // done: mov rax,r8 and return
  };
  const auto Image = makeImportImage(Code, {{Text, "visit_or_read"}}, {});
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const auto Source = liftWhole(Image, LLVM);
    const auto Caller = body(Source, "visit_or_read");
    ASSERT_FALSE(Caller.empty()) << Source;
    EXPECT_EQ(pointer_call_text_test::pointerCallArguments(Caller), 4)
        << Caller;
  }
}

TEST(SysVCallContract, ATableBaseDoesNotBridgeAClobberedArgument) {
  // One edge calls a hook that can change RDX. The other sets EDX.
  // RCX used to index the callback table does not establish four
  // arguments. A separate setup of ECX still fixes the earlier slots.
  for (bool Fourth : {false, true}) {
    SCOPED_TRACE(Fourth);
    std::vector<uint8_t> Code = {
        0x53,                   // push rbx
        0x48, 0x89, 0xFB,       // mov rbx,rdi
        0x85, 0xF6,             // test esi,esi
        0x74, 7,                // je hook
        0xBA, 42,   0,    0, 0, // mov edx,42
        0xEB, 3,                // jmp join
        0xFF, 0x53, 16,         // hook: call [rbx+16]
        0x48, 0x8B, 0x7B, 8,    // join: mov rdi,[rbx+8]
        0xBE, 13,   0,    0, 0, // mov esi,13
        0x8B, 0x43, 24          // mov eax,[rbx+24]
    };
    if (Fourth)
      Code.insert(Code.end(), {0x4C, 0x8B, 0x13,         // mov r10,[rbx]
                               0xB9, 23, 0, 0, 0,        // mov ecx,23
                               0x41, 0xFF, 0x14, 0xC2}); // call [r10+8*rax]
    else
      Code.insert(Code.end(), {0x48, 0x8B, 0x0B,   // mov rcx,[rbx]
                               0xFF, 0x14, 0xC1}); // call [rcx+8*rax]
    Code.insert(Code.end(), {0x5B, 0xC3});         // pop rbx and return
    auto Image = makeImportImage(Code, {{Text, "visit_slot"}}, {});
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      const auto Source = liftWhole(Image, LLVM);
      const auto Caller = body(Source, "visit_slot");
      const auto Hook = Caller.find("(*)(");
      ASSERT_NE(Hook, std::string::npos) << Source;
      const auto AfterHook = Caller.substr(Hook + sizeof("(*)(") - 1);
      ASSERT_EQ(pointer_call_text_test::pointerCallArguments(AfterHook),
                Fourth ? 4 : 2)
          << Caller;
      if (!Fourth)
        compileAndRun(Source + R"c(
static unsigned seen;
static uint64_t mark(void) { ++seen; return 0; }
static uint64_t visit(uint64_t a, uint64_t b) { return 3*a + b; }
int main(void) {
  uint64_t callbacks[] = {0, (uintptr_t)visit};
  uint64_t slot[] = {(uintptr_t)callbacks, 11, (uintptr_t)mark, 1};
  if (visit_slot(slot, 1) != 46 || seen != 0) return 1;
  return visit_slot(slot, 0) != 46 || seen != 1;
}
)c");
    }
  }
}

TEST(SysVCallContract, AVariadicImportTakesTheParameterPassedThroughToIt) {
  // reader(path, flags) opens path with flags & 3 and writer(path, flags)
  // creates it with a mode, as less and gzip do.  Each reads ESI itself, so
  // RDI is the parameter before it, which the body never reads: the entry
  // holds no copy of it, yet it reaches open as it entered.  open is
  // variadic, so no prototype says what its stub reads.  less's unit called
  // open() with no argument.
  constexpr va_t Reader = Text, Writer = Text + 0x20, Stub = Text + 0x40;
  std::vector<uint8_t> Code(0x50, 0xCC);
  auto Define = [&](va_t At, std::vector<uint8_t> Setup) {
    std::vector<uint8_t> Bytes = {0x48, 0x83, 0xEC, 0x08}; // sub rsp, 8
    Bytes.insert(Bytes.end(), Setup.begin(), Setup.end());
    Bytes.push_back(0xE8); // call open
    for (uint8_t B : rel32(At + Bytes.size() + 4, Stub))
      Bytes.push_back(B);
    for (uint8_t B : {0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                      0xC3})                  // ret
      Bytes.push_back(B);
    put(Code, At, Bytes);
  };
  Define(Reader, {0x83, 0xE6, 0x03,             // and esi, 3
                  0x31, 0xC0});                 // xor eax, eax
  Define(Writer, {0x83, 0xCE, 0x41,             // or esi, O_CREAT | O_WRONLY
                  0xBA, 0xA4, 0x01, 0x00, 0x00, // mov edx, 0644
                  0x31, 0xC0});                 // xor eax, eax
  const BinaryImage Img = makeImportImage(
      Code, {{Reader, "reader"}, {Writer, "writer"}}, {{Stub, "open"}});
  const std::string Source = liftEntries(Img, {Reader, Writer});
  const std::string Read = body(Source, "reader");
  const std::string Write = body(Source, "writer");
  ASSERT_FALSE(Read.empty()) << Source;
  ASSERT_FALSE(Write.empty()) << Source;
  EXPECT_EQ(Read.find("open()"), std::string::npos) << Read;
  EXPECT_TRUE(llvm::Regex("open\\([^,]*arg0[^,]*, [^,]*arg1").match(Read))
      << Read;
  // Variadic constants retain the complete machine-word carrier.
  EXPECT_TRUE(llvm::Regex("open\\([^,]*arg0[^,]*, [^,]*arg1[^,]*, "
                          "\\(uint64_t\\)0x1A4\\)")
                  .match(Write))
      << Write;
  EXPECT_EQ(Source.find("unknown value"), std::string::npos) << Source;
}

TEST(SysVCallContract, AMachOVariadicImportTakesItsFixedParameters) {
  // Go's darwin libc trampolines jump to the stub of `_fcntl`, which Mach-O
  // spells with one more underscore than C's `fcntl`. The tables name the
  // routine by its C name: its two fixed parameters reach it, where the
  // trampoline called fcntl() with no argument. When the loader pairs the
  // trampoline with the import, a tail jump also preserves an optional
  // operand without reading one on commands that take none.
  constexpr va_t Trampoline = Text, Stub = Text + 0x40;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> Jump = {0xE9}; // jmp fcntl
  for (uint8_t B : rel32(Trampoline + 5, Stub))
    Jump.push_back(B);
  put(Code, Trampoline, Jump);
  for (bool Paired : {false, true}) {
    SCOPED_TRACE(Paired);
    BinaryImage Img = makeImportImage(Code, {{Trampoline, "_fcntl_trampoline"}},
                                      {{Stub, "_fcntl"}});
    Img.Format = BinaryFormat::MachO;
    if (Paired)
      pairVariadicImportJumps(Img);
    EXPECT_EQ(Img.findImportStubAt(Trampoline) != nullptr, Paired);
    const std::string Source = liftEntries(Img, {Trampoline});
    const std::string Forward = body(Source, "fcntl_trampoline");
    ASSERT_FALSE(Forward.empty()) << Source;
    EXPECT_EQ(Forward.find("fcntl()"), std::string::npos) << Forward;
    if (Paired) {
      EXPECT_NE(Forward.find("__attribute__((naked)) int fcntl_trampoline("
                             "int arg0, int arg1, ...)"),
                std::string::npos)
          << Forward;
      EXPECT_NE(Forward.find("__asm__(\"jmp _fcntl\");"), std::string::npos)
          << Forward;
      EXPECT_EQ(Forward.find("va_arg("), std::string::npos) << Forward;
    } else {
      EXPECT_TRUE(
          llvm::Regex("fcntl\\([^,]*arg0[^,]*, [^,]*arg1").match(Forward))
          << Forward;
    }
  }
}

TEST(SysVCallContract, AVariadicImportReadsTheParametersPassedOnToIt) {
  // grep opens a file `xor ecx, ecx; xor eax, eax; call openat`, passing
  // its dirfd, path and flags on untouched and reading none of them, and
  // logs `mov esi, 7; xor eax, eax; call printf` with its format.  A
  // variadic import reads its fixed parameters, which are then the
  // functions' own, and the arguments a call sets after them follow them:
  // its unit called openat() in a function of no parameter.
  constexpr va_t Opener = Text, Logger = Text + 0x20, OpenAt = Text + 0x40,
                 Printf = Text + 0x50;
  std::vector<uint8_t> Code(0x60, 0xCC);
  auto Define = [&](va_t At, std::vector<uint8_t> Setup, va_t Callee) {
    std::vector<uint8_t> Bytes = {0x48, 0x83, 0xEC, 0x08}; // sub rsp, 8
    Bytes.insert(Bytes.end(), Setup.begin(), Setup.end());
    Bytes.push_back(0xE8); // call
    for (uint8_t B : rel32(At + Bytes.size() + 4, Callee))
      Bytes.push_back(B);
    for (uint8_t B : {0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                      0xC3})                  // ret
      Bytes.push_back(B);
    put(Code, At, Bytes);
  };
  Define(Opener,
         {0x31, 0xC9,  // xor ecx, ecx
          0x31, 0xC0}, // xor eax, eax
         OpenAt);
  Define(Logger,
         {0xBE, 0x07, 0x00, 0x00, 0x00, // mov esi, 7
          0x31, 0xC0},                  // xor eax, eax
         Printf);
  const BinaryImage Img =
      makeImportImage(Code, {{Opener, "opener"}, {Logger, "logger"}},
                      {{OpenAt, "openat"}, {Printf, "printf"}});
  const std::string Source = liftEntries(Img, {Opener, Logger});
  const std::string Open = body(Source, "opener");
  const std::string Log = body(Source, "logger");
  ASSERT_FALSE(Open.empty()) << Source;
  ASSERT_FALSE(Log.empty()) << Source;
  EXPECT_TRUE(
      llvm::Regex("opener\\([^)]*arg0, [^)]*arg1, [^)]*arg2\\)").match(Open))
      << Open;
  EXPECT_TRUE(llvm::Regex("openat\\([^,]*arg0[^,]*, [^,]*arg1[^,]*, "
                          "[^,]*arg2[^,]*, \\(uint64_t\\)0\\)")
                  .match(Open))
      << Open;
  EXPECT_TRUE(
      llvm::Regex("printf\\([^,]*arg0[^,]*, \\(uint64_t\\)7\\)").match(Log))
      << Log;
  EXPECT_EQ(Source.find("unknown value"), std::string::npos) << Source;
}

TEST(SysVCallContract, AJumpThroughALoadedSlotPassesTheArgumentsSetBefore) {
  // GCC's register_tm_clones: RDI and RSI are set and tested, RAX is
  // loaded from the GOT slot of _ITM_registerTMCloneTable and tested, and
  // `jmp rax` alone in its block passes the arguments set two blocks up.
  constexpr va_t Wrap = Text, Slot = 0x403000;
  std::vector<uint8_t> Code(0x60, 0xCC);
  std::vector<uint8_t> WrapCode = {0x48, 0x8D, 0x3D}; // lea rdi, [rip+data]
  for (uint8_t B : rel32(Wrap + 7, Text + 0x50))
    WrapCode.push_back(B);
  for (uint8_t B : {0xBE, 0x08, 0x00, 0x00, 0x00, // mov esi, 8
                    0x85, 0xF6,                   // test esi, esi
                    0x74, 0x10,                   // je done
                    0x48, 0x8B, 0x05})            // mov rax, [rip+slot]
    WrapCode.push_back(B);
  for (uint8_t B : rel32(Wrap + 23, Slot))
    WrapCode.push_back(B);
  for (uint8_t B : {0x48, 0x85, 0xC0, // test rax, rax
                    0x74, 0x02,       // je done
                    0xFF, 0xE0,       // jmp rax
                    0xC3})            // done: ret
    WrapCode.push_back(B);
  put(Code, Wrap, WrapCode);
  BinaryImage Img = makeImportImage(Code, {{Wrap, "wrap"}}, {});
  Segment Got;
  Got.Name = ".got";
  Got.VA = Slot;
  Got.Size = Got.FileSz = 8;
  Got.Data.resize(8);
  Got.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Img.Segments.push_back(std::move(Got));
  ASSERT_TRUE(Img.recordImportStorageSlot(Slot, "_ITM_registerTMCloneTable", 0,
                                          ImportStorageEvidence::LoaderBind));
  const std::string Source = liftEntries(Img, {Wrap});
  const std::string Body = body(Source, "wrap");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(Body.find("_ITM_registerTMCloneTable("), std::string::npos) << Body;
  EXPECT_EQ(Body.find("unknown value"), std::string::npos) << Body;
  // The jump through the import's GOT slot reaches a void routine, so the
  // wrapper returns nothing either, like GCC's register_tm_clones.
  EXPECT_NE(Source.find("void wrap(void)"), std::string::npos) << Source;
}

TEST(SysVCallContract, ACallThroughALoaderBoundSlotPassesThePrototype) {
  // Built with -fno-plt, wrap(s, f) calls fputs through the GOT slot that a
  // GLOB_DAT relocation binds, which no import directory entry lists.
  constexpr va_t Wrap = Text, Slot = 0x403000;
  std::vector<uint8_t> Code(0x20, 0xCC);
  std::vector<uint8_t> WrapCode = {0x48, 0x83, 0xEC, 0x08, // sub rsp, 8
                                   0xFF, 0x15};            // call [rip+slot]
  for (uint8_t B : rel32(Wrap + 10, Slot))
    WrapCode.push_back(B);
  for (uint8_t B : {0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                    0xC3})                  // ret
    WrapCode.push_back(B);
  put(Code, Wrap, WrapCode);
  BinaryImage Img = makeImportImage(Code, {{Wrap, "wrap"}}, {});
  Segment Got;
  Got.Name = ".got";
  Got.VA = Slot;
  Got.Size = Got.FileSz = 8;
  Got.Data.resize(8);
  Got.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Img.Segments.push_back(std::move(Got));
  ASSERT_TRUE(Img.recordImportStorageSlot(Slot, "fputs", 0,
                                          ImportStorageEvidence::LoaderBind));
  const std::string Source = liftEntries(Img, {Wrap});
  const std::string Body = body(Source, "wrap");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(
      Body.find("fputs((void *)(uintptr_t)arg0, (void *)(uintptr_t)arg1)"),
      std::string::npos)
      << Body;
  EXPECT_EQ(Body.find("unknown value"), std::string::npos) << Body;
}

TEST(SysVCallContract, APLTEntryOfItsOwnRoutinePassesTheRoutinesArguments) {
  // A shared object defines g(x) { return 2 * x + 1; } and reaches it through
  // its PLT entry, `f: jmp g@plt`, as it does a preemptible g.  The loader
  // relocates g's slot to g itself, so f and the entry pass x on, to g.
  constexpr va_t G = Text, F = Text + 0x10, Stub = Text + 0x20;
  std::vector<uint8_t> Code(0x30, 0xCC);
  put(Code, G, {0x8D, 0x44, 0x3F, 0x01, 0xC3}); // lea eax, [rdi+rdi+1]; ret
  std::vector<uint8_t> Jump = {0xE9};           // jmp stub
  for (uint8_t B : rel32(F + 5, Stub))
    Jump.push_back(B);
  put(Code, F, Jump);
  BinaryImage Img = makeImportImage(Code, {{G, "g"}, {F, "f"}}, {{Stub, "g"}});
  constexpr va_t Slot = 0x403000;
  for (unsigned B = 0; B < 8; ++B)
    Img.Segments.back().Data[B] = static_cast<uint8_t>(G >> (8 * B));
  Img.CodePtrRelocSlots.insert(Slot);
  for (const std::set<va_t> &Entries :
       {std::set<va_t>{G, F, Stub}, std::set<va_t>{F}}) {
    SCOPED_TRACE(Entries.size());
    const std::string Source = liftEntries(Img, Entries);
    const std::string Caller = body(Source, "f");
    ASSERT_FALSE(Caller.empty()) << Source;
    EXPECT_NE(Caller.find("f(int64_t arg0)"), std::string::npos) << Caller;
    EXPECT_TRUE(llvm::Regex("[^[:alnum:]_]g\\(arg0\\)").match(Caller))
        << Caller;
    EXPECT_FALSE(llvm::Regex("[^[:alnum:]_]g_[[:xdigit:]]+\\(").match(Source))
        << Source;
  }
  const std::string Source = liftEntries(Img, {G, Stub});
  const std::string Entry = body(Source, "sub_401020");
  ASSERT_FALSE(Entry.empty()) << Source;
  EXPECT_NE(Entry.find("sub_401020(int64_t arg0)"), std::string::npos) << Entry;
  EXPECT_TRUE(llvm::Regex("[^[:alnum:]_]g\\(arg0\\)").match(Entry)) << Entry;
}

TEST(SysVCallContract, AnArgumentOnlyTheCallSiteScanReadsKeepsItsValue) {
  // parse(o): s = o->text + 1 in RDI, tested by a load through it; the call
  // to an import with no prototype in the next block passes it on.  Only
  // the call site's register scan reads that RDI, after the uses were
  // counted, so its value must still print.
  constexpr va_t Parse = Text, Stub = Text + 0x30;
  std::vector<uint8_t> Code(0x40, 0xCC);
  std::vector<uint8_t> ParseCode = {0x48, 0x8B, 0x47, 0x10, // mov rax, [rdi+16]
                                    0x48, 0x8D, 0x78, 0x01, // lea rdi, [rax+1]
                                    0x80, 0x3F, 0x2D, // cmp byte [rdi], '-'
                                    0x74, 0x08,       // je minus
                                    0x31, 0xF6,       // xor esi, esi
                                    0xE8};            // call parse_num
  for (uint8_t B : rel32(Parse + 20, Stub))
    ParseCode.push_back(B);
  for (uint8_t B : {0xC3,                         // ret
                    0xB8, 0x01, 0x00, 0x00, 0x00, // minus: mov eax, 1
                    0xC3})                        // ret
    ParseCode.push_back(B);
  put(Code, Parse, ParseCode);
  const BinaryImage Img =
      makeImportImage(Code, {{Parse, "parse"}}, {{Stub, "parse_num"}});
  const std::string Source = liftEntries(Img, {Parse});
  const std::string Body = body(Source, "parse");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(Body.find("parse_num("), std::string::npos) << Body;
  EXPECT_EQ(Body.find("unknown register"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("unknown value"), std::string::npos) << Body;
}

TEST(SysVCallContract, ARegisterTheCalleeLeavesAloneIsNoReturnedField) {
  // add(a, b): rdx = b; eax = inc(a); return eax + edx.  inc never writes
  // RDX, so GCC keeps b there across the call; EDX after it is b, not a
  // second eightbyte that inc returns.
  constexpr va_t Add = Text, Inc = Text + 0x10;
  std::vector<uint8_t> Code(0x20, 0xCC);
  std::vector<uint8_t> AddCode = {0x48, 0x89, 0xF2, // mov rdx, rsi
                                  0xE8};            // call inc
  for (uint8_t B : rel32(Add + 8, Inc))
    AddCode.push_back(B);
  for (uint8_t B : {0x01, 0xD0, // add eax, edx
                    0xC3})      // ret
    AddCode.push_back(B);
  put(Code, Add, AddCode);
  put(Code, Inc,
      {0x8D, 0x47, 0x01, // lea eax, [rdi+1]
       0xC3});           // ret
  const BinaryImage Img =
      makeImportImage(Code, {{Add, "add"}, {Inc, "inc"}}, {});
  const std::string Source = liftEntries(Img, {Add, Inc});
  const std::string Body = body(Source, "add");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_EQ(Body.find(">> 0x20"), std::string::npos) << Body;
  compileAndRun(Source + R"(
int main(void) {
  return (uint32_t)add(5, 7) == 13 && (uint32_t)add(-3, 40) == 38 ? 0 : 1;
}
)");
}

TEST(SysVCallContract, ACallThatEndsItsFunctionDoesNotReturn) {
  // pfatal(name) calls error(2, 0, NULL, name): error returns only for a
  // zero status, so GCC places nothing after the call, and pfatal's sized
  // symbol ends with it.  What follows the 2-byte no-op is next's code.
  constexpr va_t PFatal = Text, Next = Text + 0x13, ErrorStub = Text + 0x30;
  std::vector<uint8_t> Code(0x40, 0xCC);
  std::vector<uint8_t> PFatalCode = {0x48, 0x89, 0xF9, // mov rcx, rdi
                                     0xBF, 0x02, 0x00, 0x00, 0x00, // mov edi, 2
                                     0x31, 0xF6, // xor esi, esi
                                     0x31, 0xD2, // xor edx, edx
                                     0xE8};      // call error
  for (uint8_t B : rel32(PFatal + 17, ErrorStub))
    PFatalCode.push_back(B);
  PFatalCode.push_back(0x66); // xchg ax, ax
  PFatalCode.push_back(0x90);
  put(Code, PFatal, PFatalCode);
  put(Code, Next,
      {0x48, 0x8D, 0x47, 0x01, // lea rax, [rdi+1]
       0xC3});                 // ret
  BinaryImage Img = makeImportImage(Code, {{PFatal, "pfatal"}, {Next, "next"}},
                                    {{ErrorStub, "error"}});
  Img.Symbols.front().Size = 17;
  ASSERT_EQ(PFatal + static_cast<va_t>(PFatalCode.size()), Next);
  const std::string Source = liftEntries(Img, {PFatal});
  const std::string Body = body(Source, "pfatal");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(Body.find("error("), std::string::npos) << Body;
  EXPECT_EQ(Body.find("next("), std::string::npos) << Body;
  EXPECT_EQ(Body.find("unknown value"), std::string::npos) << Body;
}

TEST(SysVCallContract, AVariadicPrologueSpillReadsNoParameter) {
  // A variadic panic(fmt, ...) spills RSI..R9 to its register save area
  // around `test al, al`, and the vector registers in the block that test
  // branches around: GCC without a frame pointer, which first pushes and pops
  // RAX, GCC with a frame pointer off RBP (sed, patch),
  // GCC and Clang without one off RSP, and Clang -O0 where the branch over
  // the vector spills rejoins, beside a home slot for RDI.  wrapper(s) calls
  // panic("%s", s) and caller(x) calls wrapper(x).  Decompiling caller alone
  // summarizes the other two as its callees, the way the GUI does: the spills
  // of registers wrapper never sets are no parameters of wrapper, so caller
  // passes it exactly one argument.
  const std::vector<std::vector<uint8_t>> Prologues = {
      // A compact prologue addresses the same frame through a register
      // holding the save area's base and through the stack pointer.
      {0x48, 0x89, 0xFB,                          // mov rbx, rdi
       0x48, 0x81, 0xEC, 0xD8, 0x00, 0x00, 0x00,  // sub rsp, 0xd8
       0x48, 0x8D, 0x7C, 0x24, 0x20,              // lea rdi, [rsp+0x20]
       0x48, 0x89, 0x77, 0x08,                    // mov [rdi+8], rsi
       0x48, 0x89, 0x57, 0x10,                    // mov [rdi+0x10], rdx
       0x48, 0x89, 0x4F, 0x18,                    // mov [rdi+0x18], rcx
       0x4C, 0x89, 0x47, 0x20,                    // mov [rdi+0x20], r8
       0x4C, 0x89, 0x4C, 0x24, 0x48,              // mov [rsp+0x48], r9
       0x84, 0xC0,                                // test al, al
       0x74, 0x09,                                // je spilled
       0x0F, 0x29, 0x47, 0x30,                    // movaps [rdi+0x30], xmm0
       0x0F, 0x29, 0x4C, 0x24, 0x60},             // movaps [rsp+0x60], xmm1
      {0xF3, 0x0F, 0x1E, 0xFA,                    // endbr64
       0x50,                                      // push rax
       0x58,                                      // pop rax
       0x48, 0x89, 0xFB,                          // mov rbx, rdi
       0x48, 0x81, 0xEC, 0xD8, 0x00, 0x00, 0x00,  // sub rsp, 0xd8
       0x48, 0x89, 0x74, 0x24, 0x28,              // mov [rsp+0x28], rsi
       0x48, 0x89, 0x54, 0x24, 0x30,              // mov [rsp+0x30], rdx
       0x48, 0x89, 0x4C, 0x24, 0x38,              // mov [rsp+0x38], rcx
       0x4C, 0x89, 0x44, 0x24, 0x40,              // mov [rsp+0x40], r8
       0x4C, 0x89, 0x4C, 0x24, 0x48,              // mov [rsp+0x48], r9
       0x84, 0xC0,                                // test al, al
       0x74, 0x0A,                                // je spilled
       0x0F, 0x29, 0x44, 0x24, 0x50,              // movaps [rsp+0x50], xmm0
       0x0F, 0x29, 0x4C, 0x24, 0x60},             // movaps [rsp+0x60], xmm1
      {0xF3, 0x0F, 0x1E, 0xFA,                    // endbr64
       0x55,                                      // push rbp
       0x48, 0x89, 0xE5,                          // mov rbp, rsp
       0x53,                                      // push rbx
       0x48, 0x89, 0xFB,                          // mov rbx, rdi
       0x48, 0x81, 0xEC, 0xD8, 0x00, 0x00, 0x00,  // sub rsp, 0xd8
       0x48, 0x89, 0xB5, 0x48, 0xFF, 0xFF, 0xFF,  // mov [rbp-0xb8], rsi
       0x48, 0x89, 0x95, 0x50, 0xFF, 0xFF, 0xFF,  // mov [rbp-0xb0], rdx
       0x48, 0x89, 0x8D, 0x58, 0xFF, 0xFF, 0xFF,  // mov [rbp-0xa8], rcx
       0x4C, 0x89, 0x85, 0x60, 0xFF, 0xFF, 0xFF,  // mov [rbp-0xa0], r8
       0x4C, 0x89, 0x8D, 0x68, 0xFF, 0xFF, 0xFF,  // mov [rbp-0x98], r9
       0x84, 0xC0,                                // test al, al
       0x74, 0x07,                                // je spilled
       0x0F, 0x29, 0x85, 0x70, 0xFF, 0xFF, 0xFF}, // movaps [rbp-0x90], xmm0
      {0xF3, 0x0F, 0x1E, 0xFA,                    // endbr64
       0x53,                                      // push rbx
       0x48, 0x89, 0xFB,                          // mov rbx, rdi
       0x48, 0x81, 0xEC, 0xD0, 0x00, 0x00, 0x00,  // sub rsp, 0xd0
       0x48, 0x89, 0x74, 0x24, 0x28,              // mov [rsp+0x28], rsi
       0x48, 0x89, 0x54, 0x24, 0x30,              // mov [rsp+0x30], rdx
       0x48, 0x89, 0x4C, 0x24, 0x38,              // mov [rsp+0x38], rcx
       0x4C, 0x89, 0x44, 0x24, 0x40,              // mov [rsp+0x40], r8
       0x4C, 0x89, 0x4C, 0x24, 0x48,              // mov [rsp+0x48], r9
       0x84, 0xC0,                                // test al, al
       0x74, 0x05,                                // je spilled
       0x0F, 0x29, 0x44, 0x24, 0x50},             // movaps [rsp+0x50], xmm0
      {0x55,                                      // push rbp
       0x48, 0x89, 0xE5,                          // mov rbp, rsp
       0x48, 0x81, 0xEC, 0xD0, 0x00, 0x00, 0x00,  // sub rsp, 0xd0
       0x84, 0xC0,                                // test al, al
       0x74, 0x07,                                // je spilled
       0x0F, 0x29, 0x85, 0x60, 0xFF, 0xFF, 0xFF,  // movaps [rbp-0xa0], xmm0
       0x4C, 0x89, 0x8D, 0x58, 0xFF, 0xFF, 0xFF,  // spilled: mov [rbp-0xa8], r9
       0x4C, 0x89, 0x85, 0x50, 0xFF, 0xFF, 0xFF,  // mov [rbp-0xb0], r8
       0x48, 0x89, 0x8D, 0x48, 0xFF, 0xFF, 0xFF,  // mov [rbp-0xb8], rcx
       0x48, 0x89, 0x95, 0x40, 0xFF, 0xFF, 0xFF,  // mov [rbp-0xc0], rdx
       0x48, 0x89, 0xB5, 0x38, 0xFF, 0xFF, 0xFF,  // mov [rbp-0xc8], rsi
       0x48, 0x89, 0x7D, 0xF8,                    // mov [rbp-0x8], rdi
       0x48, 0x8B, 0x5D, 0xF8}};                  // mov rbx, [rbp-0x8]
  constexpr va_t Panic = Text, Wrapper = Text + 0x60, Caller = Text + 0x80,
                 ExitStub = Text + 0xA0;
  for (const std::vector<uint8_t> &Prologue : Prologues) {
    SCOPED_TRACE(Prologue.size());
    std::vector<uint8_t> Code(0xB0, 0xCC);
    std::vector<uint8_t> PanicCode = Prologue;
    for (uint8_t B : {0x48, 0x89, 0xDF, // mov rdi, rbx
                      0xE8})            // call exit
      PanicCode.push_back(B);
    for (uint8_t B : rel32(Panic + PanicCode.size() + 4, ExitStub))
      PanicCode.push_back(B);
    ASSERT_LE(PanicCode.size(), Wrapper - Panic);
    put(Code, Panic, PanicCode);
    std::vector<uint8_t> WrapperCode = {0x48, 0x89, 0xFE, // mov rsi, rdi
                                        0x31, 0xC0,       // xor eax, eax
                                        0xBF, 0x00, 0x20,
                                        0x40, 0x00, // mov edi, fmt
                                        0xE8};      // call panic
    for (uint8_t B : rel32(Wrapper + 15, Panic))
      WrapperCode.push_back(B);
    put(Code, Wrapper, WrapperCode);
    std::vector<uint8_t> CallerCode = {0x48, 0x83, 0xEC, 0x08, // sub rsp, 8
                                       0xE8};                  // call wrapper
    for (uint8_t B : rel32(Caller + 9, Wrapper))
      CallerCode.push_back(B);
    for (uint8_t B : {0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                      0xC3})                  // ret
      CallerCode.push_back(B);
    put(Code, Caller, CallerCode);
    const BinaryImage Img = makeImportImage(
        Code, {{Panic, "panic"}, {Wrapper, "wrapper"}, {Caller, "caller"}},
        {{ExitStub, "exit"}});
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    Opts.OnlyFunctionEntries = {Caller};
    const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
    ASSERT_TRUE(Result.Success) << Result.Error;
    const auto Saved = Result.CallVariadicFrom.find(Panic);
    ASSERT_NE(Saved, Result.CallVariadicFrom.end());
    EXPECT_EQ(Saved->second, 1);
    for (const va_t Entry : {Panic, Wrapper}) {
      const auto Reads = Result.CallEntryReadGPRs.find(Entry);
      ASSERT_NE(Reads, Result.CallEntryReadGPRs.end()) << std::hex << Entry;
      for (const uint64_t Spilled :
           {x86reg::RSI, x86reg::RDX, x86reg::RCX, x86reg::R8, x86reg::R9})
        EXPECT_EQ(Reads->second[Spilled / 8], 0)
            << std::hex << Entry << " reads " << Spilled;
      EXPECT_EQ(Reads->second[x86reg::RDI / 8], 8) << std::hex << Entry;
      for (unsigned Vector = 0; Vector < 2; ++Vector)
        EXPECT_EQ(Reads->second[kX64VectorFamilyBase + Vector], 0)
            << std::hex << Entry << " reads xmm" << Vector;
    }
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    CEmitterOptions Options;
    Options.TheArch = Img.Arch;
    Options.Format = Img.Format;
    Options.Image = &Img;
    ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
    const std::string Body = body(Source, "caller");
    ASSERT_FALSE(Body.empty()) << Source;
    EXPECT_NE(Body.find("wrapper(arg0)"), std::string::npos) << Body;
    EXPECT_EQ(Body.find("unknown"), std::string::npos) << Body;
  }
}

enum class ListCase {
  Intact,
  WrongCount,
  WrongOverflow,
  WrongSave,
  MissingWord,
  PartialOverwrite,
  ThroughArgument,
  OnlyOffsets,
  Overlap,
  Reordered
};

static std::vector<uint8_t> integerListBody(ListCase K) {
  std::vector<uint8_t> Code = {0x48, 0x83, 0xec, 0x58,        // sub rsp, 88
                               0x48, 0x89, 0x4c, 0x24, 0x38,  // [rsp+56] = rcx
                               0x4c, 0x89, 0x44, 0x24, 0x40,  // [rsp+64] = r8
                               0x4c, 0x89, 0x4c, 0x24, 0x48}; // [rsp+72] = r9
  if (K == ListCase::MissingWord)
    Code[13] = 0x50;
  if (K == ListCase::PartialOverwrite)
    llvm::append_range(Code, std::array<uint8_t, 5>{0xc6, 0x44, 0x24, 0x39, 0});
  const std::vector<uint8_t> Start = {
      0x48,
      0x8d,
      0x44,
      0x24,
      uint8_t(K == ListCase::WrongOverflow ? 0x68 : 0x60), // entry SP+8
      0xc7,
      0x04,
      0x24,
      uint8_t(K == ListCase::WrongCount ? 0x10 : 0x18),
      0,
      0,
      0, // gp_offset
      0x48,
      0x89,
      0x44,
      0x24,
      0x08, // overflow_arg_area
      0x48,
      0x8d,
      0x44,
      0x24,
      uint8_t(K == ListCase::WrongSave ? 0x28 : 0x20), // register base
      0x48,
      0x89,
      0x44,
      uint8_t(K == ListCase::ThroughArgument ? 0x27 : 0x24),
      0x10}; // reg_save_area
  if (K == ListCase::Reordered) {
    Code.insert(Code.end(), Start.begin(), Start.begin() + 5);
    Code.insert(Code.end(), Start.begin() + 12, Start.begin() + 17);
    Code.insert(Code.end(), Start.begin() + 5, Start.begin() + 12);
    Code.insert(Code.end(), Start.begin() + 17, Start.end());
  } else
    llvm::append_range(Code, Start);
  if (K == ListCase::Overlap) {
    // Move all saves and the register base down by 16 bytes. The
    // relative offsets still agree but the list now aliases the area.
    for (unsigned Offset : {8u, 13u, 18u, 40u})
      Code[Offset] -= 16;
  }
  if (K == ListCase::OnlyOffsets)
    Code.resize(Code.size() - 5);
  llvm::append_range(Code,
                     std::array<uint8_t, 11>{0x89, 0xd0, 0x01, 0xf8, 0x01,
                                             0xf0, // edx + edi + esi
                                             0x48, 0x83, 0xc4, 0x58, 0xc3});
  return Code;
}

TEST(SysVCallContract, AnIntegerListIdentifiesItsRegisterSaveArea) {
  for (ListCase K :
       {ListCase::Intact, ListCase::WrongCount, ListCase::WrongOverflow,
        ListCase::WrongSave, ListCase::MissingWord, ListCase::PartialOverwrite,
        ListCase::ThroughArgument, ListCase::OnlyOffsets, ListCase::Overlap,
        ListCase::Reordered}) {
    SCOPED_TRACE(int(K));
    const auto Img = makeImportImage(integerListBody(K), {{Text, "args"}}, {});
    llvm::LLVMContext Ctx;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Text};
    const auto R = Pipeline().run(Img, Ctx, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    const auto It = R.CallEntryReadGPRs.find(Text);
    ASSERT_NE(It, R.CallEntryReadGPRs.end());
    EXPECT_NE(It->second[x86reg::RDX / 8], 0);
    if (K != ListCase::Intact) {
      EXPECT_FALSE(R.CallVariadicFrom.count(Text));
      EXPECT_NE(It->second[x86reg::R9 / 8], 0);
      continue;
    }
    EXPECT_EQ(It->second[x86reg::RCX / 8], 0);
    EXPECT_EQ(It->second[x86reg::R8 / 8], 0);
    EXPECT_EQ(It->second[x86reg::R9 / 8], 0);
    const auto First = R.CallVariadicFrom.find(Text);
    ASSERT_NE(First, R.CallVariadicFrom.end());
    EXPECT_EQ(First->second, 3);
  }
}

TEST(SysVCallContract, ALocalPLTJumpPreservesAnOpenIntegerSuffix) {
  constexpr va_t Stub = Text + 0x40, Target = Text + 0x80, Slot = 0x403000;
  enum class Case {
    Local,
    NoRelocation,
    DataConflict,
    NoPLT,
    PatchedSlot,
    Incomplete
  };
  for (Case K : {Case::Local, Case::NoRelocation, Case::DataConflict,
                 Case::NoPLT, Case::PatchedSlot, Case::Incomplete}) {
    SCOPED_TRACE(int(K));
    std::vector<uint8_t> Code(0x100, 0xcc);
    put(Code, Text,
        {0xbf, 1, 0, 0,    0, 0xbe, 2, 0, 0,    0,    0xba, 3,
         0,    0, 0, 0xb9, 9, 0,    0, 0, 0x31, 0xc0, 0xe8}); // four integer
                                                              // arguments, no
                                                              // vectors
    put(Code, Text + 23, rel32(Text + 27, Stub));
    put(Code, Text + 27, {0xc3});
    put(Code, Stub,
        {0xf3, 0x0f, 0x1e, 0xfa, 0xf2, 0xff,
         0x25}); // endbr64; bnd jmp [rip+...]
    put(Code, Stub + 7, rel32(Stub + 11, Slot));
    put(Code, Target,
        integerListBody(K == Case::Incomplete ? ListCase::OnlyOffsets
                                              : ListCase::Intact));
    auto Img = makeImportImage(std::move(Code),
                               {{Text, "caller"}, {Target, "read_words"}}, {});
    auto AddCode = [&](const char *Name, va_t VA, size_t Size) {
      auto &Sec = Img.Sections.emplace_back();
      Sec.Name = Name;
      Sec.VA = VA;
      Sec.Size = Sec.FileSz = Size;
      Sec.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    };
    AddCode(".text", Text, Stub - Text);
    AddCode(K == Case::NoPLT ? ".text" : ".plt.got", Stub, 16);
    AddCode(".text.words", Target, 0x80);
    if (K == Case::PatchedSlot)
      Img.BytePatchRanges.emplace_back(Slot, 1);
    auto &Got = Img.Segments.emplace_back();
    Got.VA = Slot;
    Got.Size = Got.FileSz = 8;
    Got.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Got.Name = ".got";
    for (unsigned I = 0; I < 8; ++I)
      Got.Data.push_back(uint8_t(Target >> (8 * I)));
    if (K != Case::NoRelocation)
      Img.CodePtrRelocSlots.insert(Slot);
    if (K == Case::DataConflict)
      Img.DataPtrRelocSlots.insert(Slot);
    ASSERT_TRUE(Img.isCodeAddress(Target));
    ASSERT_TRUE(Img.isCodeRange(Stub, 11));
    ASSERT_FALSE(Img.findImportAt(Stub));
    llvm::LLVMContext Ctx;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Text, Target};
    const auto R = Pipeline().run(Img, Ctx, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    if (K != Case::Local) {
      EXPECT_FALSE(R.CallVariadicFrom.count(Stub));
      continue;
    }
    const auto It = R.CallVariadicFrom.find(Target);
    ASSERT_NE(It, R.CallVariadicFrom.end());
    EXPECT_EQ(It->second, 3);
    const auto Via = R.CallVariadicFrom.find(Stub);
    EXPECT_NE(Via, R.CallVariadicFrom.end());
    if (Via != R.CallVariadicFrom.end())
      EXPECT_EQ(Via->second, 3);
    ASSERT_EQ(R.MedFuncs.size(), 2u);
    ASSERT_EQ(R.MedFuncs.front().Entry, Text);
    ASSERT_EQ(R.MedFuncs.front().CallInfos.size(), 1u);
    const auto &Call = R.MedFuncs.front().CallInfos.front();
    // A GP offset is not a declaration of a total number of named
    // arguments. Keep the real target and the caller's fourth word.
    EXPECT_EQ(Call.TargetAddr, Stub);
    ASSERT_EQ(Call.Args.size(), 4u);
    ASSERT_TRUE(Call.Args.back().isConst());
    EXPECT_EQ(Call.Args.back().ConstVal, 9u);
  }
}

TEST(SysVCallContract, AProbedStackStillHasARegisterSaveArea) {
  enum class Case { Probe, ClobberAL, OtherStore };
  for (auto Kind : {Case::Probe, Case::ClobberAL, Case::OtherStore}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    const bool Clobber = Kind == Case::ClobberAL;
    std::vector<uint8_t> Code = {
        0x4C, 0x8D, 0x9C, 0x24, 0x00, 0xE0, 0xFF, 0xFF, // lea r11, [rsp-0x2000]
        0x48, 0x81, 0xEC, 0,    0x10, 0,    0,          // page: sub rsp, 0x1000
        0x48, 0x83, 0x0C, 0x24, 0};                     // or qword [rsp], 0
    if (Kind == Case::OtherStore)
      Code[Code.size() - 2] = 0x27; // or qword [rdi], 0 (SIB base rdi)
    if (Clobber) {
      Code.push_back(0x31);
      Code.push_back(0xC0); // xor eax, eax
    }
    const std::vector<uint8_t> Tail = {
        0x4C, 0x39,
        0xDC,                                 // cmp rsp, r11
        0x75, uint8_t(Clobber ? 0xED : 0xEF), // jne page
        0x48, 0x81,
        0xEC, 0xD8,
        0,    0,
        0, // sub rsp, 0xd8
        0x4C, 0x89,
        0x44, 0x24,
        0x40, // mov [rsp+0x40], r8
        0x4C, 0x89,
        0x4C, 0x24,
        0x48,       // mov [rsp+0x48], r9
        0x84, 0xC0, // test al, al
        0x74, 0x05, // je done
        0x0F, 0x29,
        0x44, 0x24,
        0x50, // movaps [rsp+0x50], xmm0
        0x48, 0x89,
        0xC8, // done: mov rax, rcx
        0x48, 0x81,
        0xC4, 0xD8,
        0x20, 0,
        0,    0xC3}; // add rsp, 0x20d8; ret
    llvm::append_range(Code, Tail);
    const auto Img = makeImportImage(std::move(Code), {{Text, "record"}}, {});
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    Opts.OnlyFunctionEntries = {Text};
    const auto Result = Pipeline().run(Img, Ctx, Opts);
    ASSERT_TRUE(Result.Success) << Result.Error;
    const auto Reads = Result.CallEntryReadGPRs.find(Text);
    ASSERT_NE(Reads, Result.CallEntryReadGPRs.end());
    EXPECT_EQ(Reads->second[x86reg::RCX / 8], 8);
    if (Kind != Case::Probe) {
      EXPECT_FALSE(Result.CallVariadicFrom.count(Text));
      EXPECT_EQ(Reads->second[x86reg::R9 / 8], 8);
      continue;
    }
    EXPECT_EQ(Reads->second[x86reg::R8 / 8], 0);
    EXPECT_EQ(Reads->second[x86reg::R9 / 8], 0);
    EXPECT_EQ(Reads->second[kX64VectorFamilyBase], 0);
    const auto First = Result.CallVariadicFrom.find(Text);
    ASSERT_NE(First, Result.CallVariadicFrom.end());
    EXPECT_EQ(First->second, 4);
  }
}

TEST(SysVCallContract, StoresThroughAnArgumentAreNoRegisterSaveArea) {
  // Adjacent integer words and a conditional vector go to the caller's
  // buffer. These stores consume the incoming registers even if an AL
  // check and a later whole-word read look like a variadic prologue.
  const std::vector<uint8_t> Code = {
      0x4C, 0x89, 0x07,       // mov [rdi], r8
      0x4C, 0x89, 0x4F, 0x08, // mov [rdi+8], r9
      0x84, 0xC0,             // test al, al
      0x74, 0x04,             // je done
      0x0F, 0x11, 0x47, 0x10, // movups [rdi+16], xmm0
      0x48, 0x85, 0xC0,       // done: test rax, rax
      0x48, 0x89, 0xF8,       // mov rax, rdi
      0xC3};                  // ret
  // A register once used for the frame may be repurposed before these
  // stores. Neither a replacement nor a variable index proves a slot.
  const std::vector<std::vector<uint8_t>> Bases = {
      {},
      {0x48, 0x8D, 0x7C, 0x24, 0xC0, // lea rdi, [rsp-64]
       0x48, 0x89, 0xF7},            // mov rdi, rsi
      {0x48, 0x8D, 0x7C, 0x24, 0xC0, // lea rdi, [rsp-64]
       0x89, 0xF7},                  // mov edi, esi
      {0x48, 0x8D, 0x7C, 0x24, 0xC0, // lea rdi, [rsp-64]
       0x48, 0x01, 0xF7}};           // add rdi, rsi
  for (auto Bytes : Bases) {
    SCOPED_TRACE(Bytes.size());
    llvm::append_range(Bytes, Code);
    const auto Img =
        makeImportImage(std::move(Bytes), {{Text, "save_words"}}, {});
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    Opts.OnlyFunctionEntries = {Text};
    const auto Result = Pipeline().run(Img, Ctx, Opts);
    ASSERT_TRUE(Result.Success) << Result.Error;
    EXPECT_FALSE(Result.CallVariadicFrom.count(Text));
    const auto Reads = Result.CallEntryReadGPRs.find(Text);
    ASSERT_NE(Reads, Result.CallEntryReadGPRs.end());
    EXPECT_EQ(Reads->second[x86reg::R8 / 8], 8);
    EXPECT_EQ(Reads->second[x86reg::R9 / 8], 8);
    EXPECT_EQ(Reads->second[kX64VectorFamilyBase], 16);
  }
}

TEST(SysVCallContract, ACopyOfEaxAfterSeteIsNoVectorCount) {
  // is_slash(c) is `c == '/'`: GCC sets AL with sete and copies the whole of
  // EAX, so the summary reads RAX's upper bytes as well.  Only a read of
  // exactly AL is a variadic prologue's vector count, so the call still
  // passes is_slash's one parameter, not the RSI the caller left set.
  constexpr va_t IsSlash = Text, Caller = Text + 0x20;
  std::vector<uint8_t> Code(0x40, 0xCC);
  put(Code, IsSlash,
      {0x83, 0xFF, 0x2F, // cmp edi, '/'
       0x0F, 0x94, 0xC0, // sete al
       0x89, 0xC2,       // mov edx, eax
       0x89, 0xD0,       // mov eax, edx
       0xC3});           // ret
  std::vector<uint8_t> CallerCode = {
      0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
      0xBE, 0x03, 0x00, 0x00, 0x00, // mov esi, 3
      0xBF, 0x5C, 0x00, 0x00, 0x00, // mov edi, '\\'
      0xE8};                        // call is_slash
  for (uint8_t B : rel32(Caller + CallerCode.size() + 4, IsSlash))
    CallerCode.push_back(B);
  for (uint8_t B : {0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                    0xC3})                  // ret
    CallerCode.push_back(B);
  put(Code, Caller, CallerCode);
  const BinaryImage Img =
      makeImportImage(Code, {{IsSlash, "is_slash"}, {Caller, "caller"}}, {});
  const std::string Source = liftEntries(Img, {Caller});
  const std::string Body = body(Source, "caller");
  ASSERT_FALSE(Body.empty()) << Source;
  const size_t Call = Body.find("is_slash(");
  ASSERT_NE(Call, std::string::npos) << Body;
  const std::string Line = Body.substr(Call, Body.find('\n', Call) - Call);
  EXPECT_EQ(Line.find(','), std::string::npos) << Line;
}

TEST(SysVCallContract, ADoubleAVariadicCallPassesOnIsAParameter) {
  // note(fmt, ...) tests AL and saves the vector registers for va_arg, and
  // each forwarder loads its format into RDI and AL with the doubles it
  // passes: two jump to note and one calls it, passing on its own XMM0
  // untouched (`long gd(double x){return logv("y", x);}`), and one sets
  // XMM1 before AL counts two.  AL counts what the call passes, so each
  // reads XMM0 at entry, a double, as its parameter, and caller passes it
  // the double it computes.  A forwarder that leaves AL alone passes no
  // count of its own, and its XMM0 stays no argument.
  constexpr va_t Note = Text, Jumps = Text + 0x40, Calls = Text + 0x60,
                 Sets = Text + 0x80, Unset = Text + 0xA0, Caller = Text + 0xC0,
                 Through = Text + 0xE0;
  std::vector<uint8_t> Code(0xF0, 0xCC);
  const std::vector<uint8_t> NoteCode = {
      0x48, 0x81, 0xEC, 0xD8, 0x00, 0x00, 0x00, // sub rsp, 0xd8
      0x48, 0x89, 0x74, 0x24, 0x28,             // mov [rsp+0x28], rsi
      0x48, 0x89, 0x54, 0x24, 0x30,             // mov [rsp+0x30], rdx
      0x48, 0x89, 0x4C, 0x24, 0x38,             // mov [rsp+0x38], rcx
      0x4C, 0x89, 0x44, 0x24, 0x40,             // mov [rsp+0x40], r8
      0x4C, 0x89, 0x4C, 0x24, 0x48,             // mov [rsp+0x48], r9
      0x84, 0xC0,                               // test al, al
      0x74, 0x0A,                               // je spilled
      0x0F, 0x29, 0x44, 0x24, 0x50,             // movaps [rsp+0x50], xmm0
      0x0F, 0x29, 0x4C, 0x24, 0x60,             // movaps [rsp+0x60], xmm1
      0x31, 0xC0,                               // spilled: xor eax, eax
      0x48, 0x81, 0xC4, 0xD8, 0x00, 0x00, 0x00, // add rsp, 0xd8
      0xC3};                                    // ret
  put(Code, Note, NoteCode);
  // mov edi, fmt; the count and other setup; jmp or call note.
  auto Forwarder = [&](va_t At, std::vector<uint8_t> Setup, bool Call) {
    std::vector<uint8_t> Bytes;
    if (Call)
      Bytes = {0x48, 0x83, 0xEC, 0x08}; // sub rsp, 8
    for (uint8_t B : {0xBF, 0x00, 0x20, 0x40, 0x00})
      Bytes.push_back(B);
    llvm::append_range(Bytes, Setup);
    Bytes.push_back(Call ? 0xE8 : 0xE9);
    for (uint8_t B : rel32(At + Bytes.size() + 4, Note))
      Bytes.push_back(B);
    if (Call)
      for (uint8_t B : {0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                        0xC3})                  // ret
        Bytes.push_back(B);
    put(Code, At, Bytes);
  };
  const std::vector<uint8_t> CountsOne = {0xB0, 0x01}; // mov al, 1
  Forwarder(Jumps, CountsOne, false);
  Forwarder(Calls, CountsOne, true);
  Forwarder(Sets,
            {0x0F, 0x57, 0xC9, // xorps xmm1, xmm1
             0xB0, 0x02},      // mov al, 2
            false);
  Forwarder(Unset, {}, false);
  std::vector<uint8_t> CallerCode = {
      0x48, 0x83, 0xEC, 0x08, // sub rsp, 8
      0xF2, 0x0F, 0x2A, 0xC7, // cvtsi2sd xmm0, edi
      0xE8};                  // call jumps
  for (uint8_t B : rel32(Caller + CallerCode.size() + 4, Jumps))
    CallerCode.push_back(B);
  for (uint8_t B : {0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                    0xC3})                  // ret
    CallerCode.push_back(B);
  put(Code, Caller, CallerCode);
  put(Code, Through, {0x53, 0xFF, 0xD7, 0x5B, 0xC3}); // call rdi
  const BinaryImage Img = makeImportImage(Code,
                                          {{Note, "note"},
                                           {Jumps, "jumps"},
                                           {Calls, "calls"},
                                           {Sets, "sets"},
                                           {Unset, "unset"},
                                           {Through, "through"},
                                           {Caller, "caller"}},
                                          {});
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = {Jumps, Calls, Sets, Unset, Caller};
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  const std::pair<va_t, bool> Forwarders[] = {
      {Jumps, true}, {Calls, true}, {Sets, true}, {Unset, false}};
  for (const auto &[Entry, Passed] : Forwarders) {
    SCOPED_TRACE(Entry);
    const auto Reads = Result.CallEntryReadGPRs.find(Entry);
    ASSERT_NE(Reads, Result.CallEntryReadGPRs.end());
    EXPECT_EQ(Reads->second[kX64VectorFamilyBase], Passed ? 8 : 0);
    EXPECT_EQ(Reads->second[kX64VectorFamilyBase + 1], 0);
    const auto Func = llvm::find_if(
        Result.MedFuncs, [&](const MedFunc &F) { return F.Entry == Entry; });
    ASSERT_NE(Func, Result.MedFuncs.end());
    auto Takes = [&](uint64_t Register) {
      return llvm::any_of(
          Func->Params, [&](const MedVar &P) { return P.RegOff == Register; });
    };
    EXPECT_EQ(Takes(x86reg::XMM0), Passed);
    EXPECT_FALSE(Takes(x86reg::XMM1));
  }
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
  EXPECT_NE(Source.find("jumps(double arg0)"), std::string::npos) << Source;
  const std::string Body = body(Source, "caller");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_EQ(Body.find("jumps()"), std::string::npos) << Body;
  EXPECT_NE(Body.find("jumps("), std::string::npos) << Body;

  // An unrelated indirect call asks for module-wide argument recovery.
  // The omitted prologue still takes only the vectors counted by AL.
  const auto Mixed =
      liftEntries(Img, {Jumps, Calls, Sets, Unset, Caller, Through});
  EXPECT_NE(Mixed.find("jumps(double arg0)"), std::string::npos) << Mixed;
}

TEST(SysVCallContract, GuardedScratchArgumentInSelectedAndOmittedCallees) {
  constexpr va_t Relay = Text + 0x40, Caller = Text + 0x50;
  for (const uint8_t DirectTag : {0, 64}) {
    SCOPED_TRACE(static_cast<unsigned>(DirectTag));
    std::vector<uint8_t> Code(0x60, 0xCC);
    put(Code, Text, {0x85, 0xFF,                      // test edi, edi
                     0x74, 0x0C,                      // je direct
                     0xBA, 129,       0,   0, 0,      // edx = 129
                     0xB9, 65,        0,   0, 0,      // ecx = 65
                     0xEB, 0x0A,                      // jmp pick
                     0xB8, 2,         0,   0, 0,      // direct: eax = 2
                     0xB9, DirectTag, 0,   0, 0,      // ecx = tag
                     0xF7, 0xC1,      64,  0, 0, 0,   // pick: test ecx, 64
                     0x74, 0x02,                      // je shift
                     0x89, 0xD0,                      // mov eax, edx
                     0xD3, 0xE0,                      // shift: shl eax, cl
                     0x01, 0xF0,      0xC3});         // add eax, esi; ret
    put(Code, Relay, {0xE9, 0xBB, 0xFF, 0xFF, 0xFF}); // jmp choose_inputs
    put(Code, Caller,
        {0x48, 0x83, 0xEC, 8,                     // sub rsp, 8
         0xE8, 0xE7, 0xFF, 0xFF, 0xFF,            // call relay_inputs
         0x48, 0x83, 0xC4, 8, 0xFF, 0xC0, 0xC3}); // add rsp, 8; inc eax; ret
    const auto Image = makeImportImage(Code,
                                       {{Text, "choose_inputs"},
                                        {Relay, "relay_inputs"},
                                        {Caller, "call_inputs"}},
                                       {});
    for (bool CallerOnly : {false, true}) {
      SCOPED_TRACE(CallerOnly);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      if (CallerOnly)
        Options.OnlyFunctionEntries = {Caller};
      const auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      for (va_t Entry : {Text, Relay, Caller}) {
        SCOPED_TRACE(Entry);
        const auto Reads = Result.CallEntryReadGPRs.find(Entry);
        ASSERT_NE(Reads, Result.CallEntryReadGPRs.end());
        EXPECT_NE(Reads->second[x86reg::RDI / 8], 0);
        EXPECT_NE(Reads->second[x86reg::RSI / 8], 0);
        EXPECT_EQ(Reads->second[x86reg::RDX / 8], DirectTag ? 4 : 0);
      }
      for (const MedFunc &F : Result.MedFuncs) {
        if (F.Entry == Text || F.Entry == Relay || F.Entry == Caller)
          EXPECT_EQ(llvm::any_of(F.Params,
                                 [](const MedVar &P) {
                                   return P.RegOff == x86reg::RDX;
                                 }),
                    DirectTag != 0)
              << F.Name;
      }
    }
  }
}

TEST(SysVCallContract, LatchCanExposeIncomingScratchOnAnOddTrip) {
  for (const uint8_t Toggle : {2, 66}) {
    SCOPED_TRACE(static_cast<unsigned>(Toggle));
    const std::vector<uint8_t> Code{
        0xB8, 7,    0,      0,    0,                // eax = 7
        0x85, 0xFF, 0x74,   12,                     // test edi, edi; je direct
        0xBA, 129,  0,      0,    0,                // edx = 129
        0xB9, 65,   0,      0,    0,    0xEB, 7,    // ecx = 65; jmp pick
        0xB8, 2,    0,      0,    0,    0x31, 0xC9, // direct: eax = 2; ecx = 0
        0x41, 0x89, 0xF0,                           // pick: mov r8d, esi
        0x41, 0x83, 0xE0,   3,    0x74, 8,          // and r8d, 3; jz select
        0x83, 0xF1, Toggle,                         // again: xor ecx, toggle
        0x41, 0xFF, 0xC8,   0x75, 0xF8,             // dec r8d; jnz again
        0xF7, 0xC1, 64,     0,    0,    0,          // select: test ecx, 64
        0x74, 2,    0x89,   0xD0,                   // je shift; mov eax, edx
        0xD3, 0xE0, 0xC3};                          // shift: shl eax, cl; ret
    const auto Image = makeImportImage(Code, {{Text, "loop_inputs"}}, {});
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.LiftMode = LLVM;
      Options.SourceProjection = LLVM;
      const auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      const auto Reads = Result.CallEntryReadGPRs.find(Text);
      ASSERT_NE(Reads, Result.CallEntryReadGPRs.end());
      EXPECT_EQ(Reads->second[x86reg::RDX / 8], Toggle == 66 ? 4 : 0);
      CEmitterOptions Emit;
      Emit.TheArch = Image.Arch;
      Emit.Format = Image.Format;
      Emit.Image = &Image;
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, OS, Emit,
                                             nullptr, &Image)
                       : HighCEmitter().emit(Result.HighFuncs, OS, Emit));
      // On one trip, toggling bit six makes the direct arm read incoming EDX
      // and the scratch arm use its untouched EAX. Two trips restore the tag.
      const std::string Calls =
          Toggle == 66
              ? "loop_inputs(0,1,19)!=76 || loop_inputs(0,1,31)!=124 || "
                "loop_inputs(1,1,19)!=56 || loop_inputs(0,2,31)!=2"
              : "loop_inputs(0,1)!=8 || loop_inputs(1,1)!=1032 || "
                "loop_inputs(0,2)!=2 || loop_inputs(1,0)!=258";
      compileAndRun(Source + "\nint main(void) { return " + Calls + "; }\n");
    }
  }
}

TEST(SysVCallContract, UnwrittenAccumulatorTrapsOnlyWhenSelectedAfterTheLatch) {
  constexpr va_t Caller = Text + 0x80;
  std::vector<uint8_t> Code(0x92, 0xCC);
  put(Code, Text,
      {0x81, 0xFE, 1,    1,    0,    0,    0x74,
       0x21,                                   // cmp esi, 257; je bare
       0x48, 0x85, 0xFF, 0x74, 14,             // test rdi, rdi; je direct
       0x48, 0xC7, 0xC2, 4,    0,    0,    0,  // rdx = 4
       0xB9, 65,   2,    0,    0,    0xEB, 15, // ecx = 577; jmp head
       0x48, 0xC7, 0xC0, 1,    0,    0,    0,  // direct: rax = 1
       0xB9, 0,    2,    0,    0,    0xEB, 1,
       0xC3, // ecx = 512; jmp head; bare: ret
       0xF7, 0xC6, 1,    0,    0,    0,    0x74,
       0x35, // head: test esi, 1; jz pick
       0xF7, 0xC1, 0,    2,    0,    0,    0x75,
       16, // test ecx, 512; jnz update
       0xF7, 0xC1, 0,    1,    0,    0,    0x74,
       0x25, // test ecx, 256; jz pick
       0xF7, 0xC6, 2,    0,    0,    0,    0x74,
       0x1D, // test esi, 2; jz pick
       0xF7, 0xC1, 64,   0,    0,    0,    0x75,
       6,                               // update: test ecx, 64; jnz scratch
       0x48, 0x83, 0xF0, 2,    0xEB, 4, // xor rax, 2; jmp latch
       0x48, 0x83, 0xF2, 2,             // scratch: xor rdx, 2
       0x81, 0xE9, 0,    1,    0,    0, // latch: sub ecx, 256
       0x83, 0xF1, 66,   0xEB, 0xC3,    // xor ecx, 66; jmp head
       0xF7, 0xC1, 64,   0,    0,    0,    0x74,
       5,                                    // pick: test ecx, 64; jz shift
       0x48, 0x89, 0xD0, 0xEB, 0,            // mov rax, rdx; jmp shift
       0x48, 0xD3, 0xE0,                     // shift: shl rax, cl
       0x25, 0xFF, 1,    0,    0,    0xC3}); // and eax, 511; ret
  put(Code, Caller,
      {0x48, 0x83, 0xEC, 8, 0xE8, 0x77, 0xFF, 0xFF, 0xFF, // call choose_result
       0x48, 0x83, 0xC4, 8, 0x48, 0x83, 0xC0, 1,
       0xC3}); // restore rsp; ++rax; ret
  const auto Image = makeImportImage(
      Code, {{Text, "choose_result"}, {Caller, "observe_result"}}, {});
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.LiftMode = LLVM;
    Options.SourceProjection = LLVM;
    auto Result = Pipeline().run(Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    CEmitterOptions Emit;
    Emit.TheArch = Image.Arch;
    Emit.Format = Image.Format;
    Emit.Image = &Image;
    std::string Source(
        "#include <stdlib.h>\nstatic int expect_missing;\n"
        "#define __builtin_trap() _Exit(expect_missing ? 0 : 3)\n");
    llvm::raw_string_ostream OS(Source);
    if (LLVM) {
      ASSERT_TRUE(Result.LlvmModule);
      const auto Optimization =
          Pipeline::optimizeOrPromoteModule(*Result.LlvmModule);
      ASSERT_TRUE(Optimization.Diagnostic.empty()) << Optimization.Diagnostic;
      ASSERT_TRUE(
          LLVMCEmitter().emit(*Result.LlvmModule, OS, Emit, nullptr, &Image));
    } else {
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Emit));
    }
    // With two trips, the scratch arm updates the missing RAX and then
    // returns RDX. With just one trip it actually returns the missing bits.
    compileAndRun(Source + R"(
int main(void) {
    if (observe_result(1,0,19) != 9 || observe_result(1,3,19) != 13 ||
        observe_result(0,1,19) != 77 || observe_result(0,1,31) != 125 ||
        observe_result(0,3,19) != 4) return 1;
    expect_missing = 1;
    (void)observe_result(1,1,19);
    return 2;
}
)");
  }
}

TEST(SysVCallContract, GccSplitVaStartMarksTheFunctionVariadic) {
  // fatal(fmt, ...) as GCC builds it: va_start stores gp_offset and fp_offset
  // as two 32-bit constants where Clang stores one 64-bit word.  Either marks
  // the variadic prologue, whose register save area holds what va_arg reads:
  // the integer registers, and in the vector ones the doubles a floating
  // vararg is promoted to, never a whole vector.
  constexpr va_t Fatal = Text, VprintfStub = Text + 0x100,
                 ExitStub = Text + 0x110;
  std::vector<uint8_t> Code(0x120, 0xCC);
  std::vector<uint8_t> FatalCode = {
      0x55,                                     // push rbp
      0x48, 0x89, 0xE5,                         // mov rbp, rsp
      0x48, 0x81, 0xEC, 0xD0, 0x00, 0x00, 0x00, // sub rsp, 0xd0
      0x48, 0x89, 0xB5, 0x58, 0xFF, 0xFF, 0xFF, // mov [rbp-0xa8], rsi
      0x48, 0x89, 0x95, 0x60, 0xFF, 0xFF, 0xFF, // mov [rbp-0xa0], rdx
      0x48, 0x89, 0x8D, 0x68, 0xFF, 0xFF, 0xFF, // mov [rbp-0x98], rcx
      0x4C, 0x89, 0x85, 0x70, 0xFF, 0xFF, 0xFF, // mov [rbp-0x90], r8
      0x4C, 0x89, 0x8D, 0x78, 0xFF, 0xFF, 0xFF, // mov [rbp-0x88], r9
      0x84, 0xC0,                               // test al, al
      0x74, 0x04,                               // je spilled
      0x0F, 0x29, 0x45, 0x80,                   // movaps [rbp-0x80], xmm0
      0x48, 0x8D, 0x45, 0x10,                   // spilled: lea rax, [rbp+0x10]
      0x48, 0x89, 0x85, 0x38, 0xFF, 0xFF, 0xFF, // mov [rbp-0xc8], rax
      0x48, 0x8D, 0x85, 0x50, 0xFF, 0xFF, 0xFF, // lea rax, [rbp-0xb0]
      0x48, 0x89, 0x85, 0x40, 0xFF, 0xFF, 0xFF, // mov [rbp-0xc0], rax
      0xC7, 0x85, 0x30, 0xFF, 0xFF, 0xFF,       // mov dword [rbp-0xd0],
      0x08, 0x00, 0x00, 0x00,                   //   8 (gp_offset)
      0xC7, 0x85, 0x34, 0xFF, 0xFF, 0xFF,       // mov dword [rbp-0xcc],
      0x30, 0x00, 0x00, 0x00,                   //   0x30 (fp_offset)
      0x48, 0x8D, 0xB5, 0x30, 0xFF, 0xFF, 0xFF, // lea rsi, [rbp-0xd0]
      0xE8};                                    // call vprintf
  for (uint8_t B : rel32(Fatal + FatalCode.size() + 4, VprintfStub))
    FatalCode.push_back(B);
  for (uint8_t B : {0xBF, 0x02, 0x00, 0x00, 0x00, // mov edi, 2
                    0xE8})                        // call exit
    FatalCode.push_back(B);
  for (uint8_t B : rel32(Fatal + FatalCode.size() + 4, ExitStub))
    FatalCode.push_back(B);
  ASSERT_LE(FatalCode.size(), VprintfStub - Fatal);
  put(Code, Fatal, FatalCode);
  const BinaryImage Img = makeImportImage(
      Code, {{Fatal, "fatal"}}, {{VprintfStub, "vprintf"}, {ExitStub, "exit"}});
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = {Fatal};
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  const auto F = std::find_if(
      Result.MedFuncs.begin(), Result.MedFuncs.end(),
      [&](const MedFunc &Function) { return Function.Entry == Fatal; });
  ASSERT_NE(F, Result.MedFuncs.end());
  EXPECT_TRUE(F->IsVariadic);
  for (const MedVar &Param : F->Params) {
    if (Param.RegOff < x86reg::VectorBase) {
      EXPECT_LE(Param.Size, 8u);
      continue;
    }
    const auto Scalar = F->FPParamScalarBytes.find(Param.RegOff);
    ASSERT_NE(Scalar, F->FPParamScalarBytes.end())
        << "vector save-area slot as a vector parameter";
    EXPECT_EQ(Scalar->second, sizeof(double));
  }
}

TEST(SysVCallContract, AColdFragmentCallingAbortThroughItsStubNeverReturns) {
  // check(x) jumps to its cold fragment, which calls abort through the PLT
  // stub that function discovery also lists as a function.  The stub's
  // import never returns, so neither does the fragment, and check's jump to
  // it hands back no value.
  constexpr va_t Check = Text, Cold = Text + 0x40, AbortStub = Text + 0x100;
  std::vector<uint8_t> Code(0x110, 0xCC);
  std::vector<uint8_t> CheckCode = {0x85, 0xFF,  // test edi, edi
                                    0x0F, 0x88}; // js cold
  for (uint8_t B : rel32(Check + CheckCode.size() + 4, Cold))
    CheckCode.push_back(B);
  for (uint8_t B : {0x8D, 0x04, 0x7F, // lea eax, [rdi + rdi*2]
                    0xC3})            // ret
    CheckCode.push_back(B);
  put(Code, Check, CheckCode);
  std::vector<uint8_t> ColdCode = {0xE8}; // call abort
  for (uint8_t B : rel32(Cold + 5, AbortStub))
    ColdCode.push_back(B);
  put(Code, Cold, ColdCode);
  const BinaryImage Img = makeImportImage(
      Code, {{Check, "check"}, {Cold, "check_cold"}}, {{AbortStub, "abort"}});
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = {Check, Cold, AbortStub};
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  auto Find = [&](va_t Entry) {
    return std::find_if(
        Result.MedFuncs.begin(), Result.MedFuncs.end(),
        [&](const MedFunc &Function) { return Function.Entry == Entry; });
  };
  const auto Fragment = Find(Cold);
  ASSERT_NE(Fragment, Result.MedFuncs.end());
  EXPECT_TRUE(Fragment->DoesNotReturn);
  const auto Caller = Find(Check);
  ASSERT_NE(Caller, Result.MedFuncs.end());
  bool SawJump = false;
  for (const MedBlock &Block : Caller->Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst() &&
          Op.Inputs[0].ConstVal == Cold) {
        SawJump = true;
        EXPECT_TRUE(Op.DoesNotReturn);
      }
  EXPECT_TRUE(SawJump);
}

TEST(SysVCallContract, AByteSetAfterACallReadsNoSecondResult) {
  // g calls f, which clobbers EDX, then compares two flags it sets in DL and
  // AL.  `setne dl` keeps what f left in the rest of RDX, but nothing reads
  // those bytes, so f returns one register and no record of two.
  constexpr va_t G = Text, F = Text + 0x40;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> GCode = {0x53,             // push rbx
                                0x48, 0x89, 0xFB, // mov rbx, rdi
                                0xE8};            // call f
  for (uint8_t B : rel32(G + GCode.size() + 4, F))
    GCode.push_back(B);
  for (uint8_t B : {0x80, 0x3B, 0x00, // cmp byte [rbx], 0
                    0x0F, 0x95, 0xC2, // setne dl
                    0x83, 0xF8, 0x07, // cmp eax, 7
                    0x0F, 0x94, 0xC0, // sete al
                    0x38, 0xD0,       // cmp al, dl
                    0x0F, 0x94, 0xC0, // sete al
                    0x0F, 0xB6, 0xC0, // movzx eax, al
                    0x5B,             // pop rbx
                    0xC3})            // ret
    GCode.push_back(B);
  put(Code, G, GCode);
  put(Code, F,
      {0x89, 0xFA,       // mov edx, edi
       0x8D, 0x04, 0x52, // lea eax, [rdx + rdx*2]
       0xC3});           // ret
  const BinaryImage Img = makeImportImage(Code, {{G, "g"}, {F, "f"}}, {});
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = {G, F};
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  const auto Callee = std::find_if(
      Result.MedFuncs.begin(), Result.MedFuncs.end(),
      [&](const MedFunc &Function) { return Function.Entry == F; });
  ASSERT_NE(Callee, Result.MedFuncs.end());
  EXPECT_TRUE(Callee->MultiReturn.empty());
}

TEST(SysVCallContract, AStringCompareLeavesNoSecondResultInRDX) {
  // same(a, b) returns `a && strcmp(a, b) != 0` the way GCC returns a bool:
  // EDX is zero, or `setne dl` over what strcmp left in RDX, and EDX moves
  // whole into EAX.  strcmp declares an int, so RDX holds no second field of
  // its result and its stub returns one register; same returns the one byte
  // both paths define, which no byte strcmp left in RDX reaches.
  constexpr va_t Same = Text, StrcmpStub = Text + 0x40;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> SameCode = {0x31, 0xD2,       // xor edx, edx
                                   0x48, 0x85, 0xFF, // test rdi, rdi
                                   0x74, 0x0A,       // je done
                                   0xE8};            // call strcmp
  for (uint8_t B : rel32(Same + 12, StrcmpStub))
    SameCode.push_back(B);
  for (uint8_t B : {0x85, 0xC0,       // test eax, eax
                    0x0F, 0x95, 0xC2, // setne dl
                    0x89, 0xD0,       // done: mov eax, edx
                    0xC3})            // ret
    SameCode.push_back(B);
  put(Code, Same, SameCode);
  const BinaryImage Img =
      makeImportImage(Code, {{Same, "same"}}, {{StrcmpStub, "strcmp"}});
  const std::string Source = liftEntries(Img, {Same, StrcmpStub});
  EXPECT_EQ(Source.find("unknown"), std::string::npos) << Source;
  EXPECT_NE(Source.find("int8_t same("), std::string::npos) << Source;
}

TEST(SysVCallContract, AWholeRegisterArgumentKeepsItsHighBytes) {
  // ntfscp's parse_options passes a string to an import no declaration
  // describes with `lea rdi, [rip + s]` while EDI is live: the lifter syncs
  // EDI with the address's low bytes, and the call took that sync for its
  // argument, printing `(int32_t)("parse_options")`.  The call reads all of
  // RDI.
  constexpr va_t Name = Text, Str = Text + 0x20, LogStub = Text + 0x40;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> NameCode = {0x53,              // push rbx
                                   0x48, 0x8D, 0x3D}; // lea rdi, [rip + str]
  for (uint8_t B : rel32(Name + 8, Str))
    NameCode.push_back(B);
  for (uint8_t B : {0x89, 0xFB, // mov ebx, edi
                    0xE8})      // call log_name
    NameCode.push_back(B);
  for (uint8_t B : rel32(Name + 15, LogStub))
    NameCode.push_back(B);
  for (uint8_t B : {0x89, 0xD8, // mov eax, ebx
                    0x5B,       // pop rbx
                    0xC3})      // ret
    NameCode.push_back(B);
  put(Code, Name, NameCode);
  put(Code, Str, {'h', 'i', 0});
  const BinaryImage Img =
      makeImportImage(Code, {{Name, "name"}}, {{LogStub, "log_name"}});
  const std::string Source = liftEntries(Img, {Name});
  const std::string Body = body(Source, "name");
  const size_t Call = Body.find("log_name(");
  ASSERT_NE(Call, std::string::npos) << Source;
  const std::string Line = Body.substr(Call, Body.find('\n', Call) - Call);
  EXPECT_EQ(Line.find("int32_t"), std::string::npos) << Body;
}

TEST(SysVCallContract, APaddingPushAfterAPointerCallReadsNoSecondResult) {
  // ntfscp's utils_set_locale passes setlocale's result as the one stack
  // argument of a variadic call, which GCC aligns with a `push rdx` between
  // the call's register setup: a read of what setlocale left in RDX.
  // setlocale declares a pointer, so RDX holds no second field of its
  // result, and the call returns that one register.
  constexpr va_t Setup = Text, SetlocaleStub = Text + 0x40,
                 LogStub = Text + 0x48;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> SetupCode = {0x48, 0x83, 0xEC, 0x08, // sub rsp, 8
                                    0x31, 0xF6,             // xor esi, esi
                                    0xBF, 0x06, 0x00, 0x00, 0x00, // mov edi, 6
                                    0xE8}; // call setlocale
  for (uint8_t B : rel32(Setup + 16, SetlocaleStub))
    SetupCode.push_back(B);
  for (uint8_t B : {0xB9, 0x80, 0x00, 0x00, 0x00,       // mov ecx, 0x80
                    0xBE, 0x34, 0x12, 0x00, 0x00,       // mov esi, 0x1234
                    0x41, 0xB9, 0x78, 0x56, 0x00, 0x00, // mov r9d, 0x5678
                    0x52,                               // push rdx
                    0x45, 0x31, 0xC0,                   // xor r8d, r8d
                    0xBA, 0x8C, 0x00, 0x00, 0x00,       // mov edx, 0x8c
                    0xBF, 0xBC, 0x9A, 0x00, 0x00,       // mov edi, 0x9abc
                    0x50,                               // push rax
                    0x31, 0xC0,                         // xor eax, eax
                    0xE8})                              // call log_it
    SetupCode.push_back(B);
  for (uint8_t B : rel32(Setup + 54, LogStub))
    SetupCode.push_back(B);
  for (uint8_t B : {0x59,                   // pop rcx
                    0x5E,                   // pop rsi
                    0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                    0xC3})                  // ret
    SetupCode.push_back(B);
  put(Code, Setup, SetupCode);
  const BinaryImage Img =
      makeImportImage(Code, {{Setup, "setup"}},
                      {{SetlocaleStub, "setlocale"}, {LogStub, "log_it"}});
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = {Setup};
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  const auto Caller = std::find_if(
      Result.MedFuncs.begin(), Result.MedFuncs.end(),
      [&](const MedFunc &Function) { return Function.Entry == Setup; });
  ASSERT_NE(Caller, Result.MedFuncs.end());
  const MedOp *Call = nullptr;
  for (const MedBlock &Block : Caller->Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Opcode == NdOp::CALL && Op.NumInputs >= 1 &&
          Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal == SetlocaleStub)
        Call = &Op;
  ASSERT_NE(Call, nullptr);
  EXPECT_EQ(Call->Output.Kind, MedVar::Reg);
  EXPECT_EQ(Call->Output.Size, 8);
}

TEST(SysVCallContract, ATailCallLeavesNoRegisterOfTheCallersOwn) {
  // g adds RDX to what f returns in RAX, so f returns the pair.  f sets
  // EDX to 11 and tail-jumps to an import no declaration describes: RDX
  // then holds what the import leaves there, not 11.  Nothing forwards the
  // pair such an import returns yet, so HighC must refuse the failed
  // conversion instead of emitting the old trap-stub fallback.
  constexpr va_t F = Text, G = Text + 0x20, Stub = Text + 0x40;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> FCode = {0xBA, 0x0B, 0x00, 0x00, 0x00, // mov edx, 11
                                0xE9};                        // jmp stub
  for (uint8_t B : rel32(F + 10, Stub))
    FCode.push_back(B);
  put(Code, F, FCode);
  std::vector<uint8_t> GCode = {0xE8}; // call f
  for (uint8_t B : rel32(G + 5, F))
    GCode.push_back(B);
  for (uint8_t B : {0x48, 0x01, 0xD0, // add rax, rdx
                    0xC3})            // ret
    GCode.push_back(B);
  put(Code, G, GCode);
  const BinaryImage Img = makeImportImage(Code, {{F, "f"}, {G, "g"}},
                                          {{Stub, "neverd_pair_source"}});
  try {
    (void)liftEntries(Img, {F, G, Stub});
    FAIL() << "an unproved high return register must refuse source emission";
  } catch (const std::invalid_argument &Error) {
    EXPECT_EQ(std::string(Error.what()),
              "HighIR conversion failed: cannot recover the high register "
              "of a wide integer return");
  }
}

TEST(SysVCallContract, AByteSetAfterAFloatCallLeavesNoUnknownBytes) {
  // later(a, b) returns `a && difftime(a, b) >= 0` the way GCC returns a
  // bool: EAX is zero, or `setbe al` over what difftime, which returns a
  // double, left in RAX.  later returns the one byte both paths define.
  constexpr va_t Later = Text, DifftimeStub = Text + 0x40;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> LaterCode = {0x31, 0xC0,       // xor eax, eax
                                    0x48, 0x85, 0xFF, // test rdi, rdi
                                    0x74, 0x10,       // je done
                                    0xE8};            // call difftime
  for (uint8_t B : rel32(Later + 12, DifftimeStub))
    LaterCode.push_back(B);
  for (uint8_t B : {0x66, 0x0F, 0xEF, 0xC9, // pxor xmm1, xmm1
                    0x66, 0x0F, 0x2F, 0xC8, // comisd xmm1, xmm0
                    0x0F, 0x96, 0xC0,       // setbe al
                    0xC3})                  // done: ret
    LaterCode.push_back(B);
  put(Code, Later, LaterCode);
  const BinaryImage Img =
      makeImportImage(Code, {{Later, "later"}}, {{DifftimeStub, "difftime"}});
  const std::string Source = liftEntries(Img, {Later, DifftimeStub});
  EXPECT_EQ(Source.find("unknown"), std::string::npos) << Source;
  EXPECT_NE(Source.find("int8_t later("), std::string::npos) << Source;
}

TEST(SysVCallContract, ABoolCallersTestIsNoFloatALeftoverReturns) {
  // f(s) parses s with strtod and returns whether the value is positive,
  // like find's get_relative_timestamp: EAX is 1 or 0 at the shared
  // epilogue, where XMM0 still holds the value or its square.  g tests AL
  // after the call, so f returns that integer and no double.
  constexpr va_t F = Text, G = Text + 0x30, StrtodStub = Text + 0x40;
  std::vector<uint8_t> Code(0x50, 0xCC);
  std::vector<uint8_t> FCode = {0x53,  // push rbx
                                0xE8}; // call strtod
  for (uint8_t B : rel32(F + 6, StrtodStub))
    FCode.push_back(B);
  for (uint8_t B : {0x66, 0x0F, 0xEF, 0xC9,       // pxor xmm1, xmm1
                    0x66, 0x0F, 0x2F, 0xC1,       // comisd xmm0, xmm1
                    0x76, 0x0B,                   // jbe false
                    0xF2, 0x0F, 0x59, 0xC0,       // mulsd xmm0, xmm0
                    0xB8, 0x01, 0x00, 0x00, 0x00, // mov eax, 1
                    0xEB, 0x02,                   // jmp done
                    0x31, 0xC0,                   // false: xor eax, eax
                    0x5B,                         // done: pop rbx
                    0xC3})                        // ret
    FCode.push_back(B);
  put(Code, F, FCode);
  std::vector<uint8_t> GCode = {0xE8}; // call f
  for (uint8_t B : rel32(G + 5, F))
    GCode.push_back(B);
  for (uint8_t B : {0x84, 0xC0,       // test al, al
                    0x0F, 0x94, 0xC0, // sete al
                    0x0F, 0xB6, 0xC0, // movzx eax, al
                    0xC3})            // ret
    GCode.push_back(B);
  put(Code, G, GCode);
  const BinaryImage Img =
      makeImportImage(Code, {{F, "f"}, {G, "g"}}, {{StrtodStub, "strtod"}});
  const std::string Source = liftEntries(Img, {F, G, StrtodStub});
  EXPECT_EQ(Source.find("unknown"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("double f("), std::string::npos) << Source;
}

TEST(SysVCallContract, AnAlignmentPushIsNoStackArgument) {
  // die() calls the variadic panic("out of memory") and never returns, so
  // it aligns the stack for the call with a push of RAX (Clang) or a push,
  // pop and `sub rsp, 8` (GCC) instead of a frame.  RAX's incoming value is
  // undefined: the slot it lands in at the call passes nothing.
  constexpr va_t Panic = Text, Die = Text + 0x60, Through = Text + 0x80,
                 ExitStub = Text + 0xA0;
  const std::vector<std::vector<uint8_t>> Alignments = {
      {0x50},                    // push rax
      {0x50, 0x58,               // push rax; pop rax
       0x48, 0x83, 0xEC, 0x08}}; // sub rsp, 8
  for (const std::vector<uint8_t> &Alignment : Alignments) {
    SCOPED_TRACE(Alignment.size());
    std::vector<uint8_t> Code(0xB0, 0xCC);
    std::vector<uint8_t> PanicCode = {
        0x48, 0x81, 0xEC, 0xD8, 0x00, 0x00, 0x00, // sub rsp, 0xd8
        0x48, 0x89, 0x74, 0x24, 0x28,             // mov [rsp+0x28], rsi
        0x48, 0x89, 0x54, 0x24, 0x30,             // mov [rsp+0x30], rdx
        0x48, 0x89, 0x4C, 0x24, 0x38,             // mov [rsp+0x38], rcx
        0x4C, 0x89, 0x44, 0x24, 0x40,             // mov [rsp+0x40], r8
        0x4C, 0x89, 0x4C, 0x24, 0x48,             // mov [rsp+0x48], r9
        0x84, 0xC0,                               // test al, al
        0x74, 0x05,                               // je spilled
        0x0F, 0x29, 0x44, 0x24, 0x50,             // movaps [rsp+0x50], xmm0
        0xE8};                                    // spilled: call exit
    for (uint8_t B : rel32(Panic + PanicCode.size() + 4, ExitStub))
      PanicCode.push_back(B);
    put(Code, Panic, PanicCode);
    std::vector<uint8_t> DieCode = {0xBF, 0x00, 0x20,
                                    0x40, 0x00,  // mov edi, fmt
                                    0x31, 0xC0}; // xor eax, eax
    DieCode.insert(DieCode.begin(), Alignment.begin(), Alignment.end());
    DieCode.push_back(0xE8); // call panic
    for (uint8_t B : rel32(Die + DieCode.size() + 4, Panic))
      DieCode.push_back(B);
    put(Code, Die, DieCode);
    put(Code, Through, {0x53, 0xFF, 0xD7, 0x5B, 0xC3}); // call rdi
    const BinaryImage Img = makeImportImage(
        Code, {{Panic, "panic"}, {Die, "die"}, {Through, "through"}},
        {{ExitStub, "exit"}});
    for (const auto &Source :
         {liftEntries(Img, {Die}), liftEntries(Img, {Die, Through})}) {
      const std::string Body = body(Source, "die");
      ASSERT_FALSE(Body.empty()) << Source;
      const size_t Call = Body.find("panic(");
      ASSERT_NE(Call, std::string::npos) << Body;
      const std::string Line = Body.substr(Call, Body.find('\n', Call) - Call);
      EXPECT_EQ(Line.find(','), std::string::npos) << Line;
      EXPECT_EQ(Body.find("unknown"), std::string::npos) << Body;
    }
  }
}

TEST(SysVCallContract, ErrorCheckingWrapperEndsAtItsExitHelper) {
  // xxd's shape: put(s, f) returns fputs(s, f) unless it fails, then calls
  // die(3), which ends in exit.  GCC aligns the next function with no-ops,
  // and the bytes after them are another function's, not put's.
  constexpr va_t Die = Text, Put = Text + 0x20, Next = Text + 0x40,
                 FputsStub = Text + 0x60, ExitStub = Text + 0x70;
  std::vector<uint8_t> Code(0x80, 0xCC);
  std::vector<uint8_t> DieCode = {0x48, 0x83, 0xEC, 0x08, // sub rsp, 8
                                  0xE8};                  // call exit
  for (uint8_t B : rel32(Die + 9, ExitStub))
    DieCode.push_back(B);
  put(Code, Die, DieCode);
  std::vector<uint8_t> PutCode = {0x55,             // push rbp
                                  0x48, 0x89, 0xE5, // mov rbp, rsp
                                  0xE8};            // call fputs
  for (uint8_t B : rel32(Put + 9, FputsStub))
    PutCode.push_back(B);
  for (uint8_t B : {0x83, 0xF8, 0xFF,             // cmp eax, -1
                    0x74, 0x02,                   // je fail
                    0x5D,                         // pop rbp
                    0xC3,                         // ret
                    0xBF, 0x03, 0x00, 0x00, 0x00, // fail: mov edi, 3
                    0xE8})                        // call die
    PutCode.push_back(B);
  for (uint8_t B : rel32(Put + 26, Die))
    PutCode.push_back(B);
  // nop word ptr [rax+rax*1+0x0] up to Next.
  for (uint8_t B : {0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00})
    PutCode.push_back(B);
  put(Code, Put, PutCode);
  // next(a, b, c): a function that reads three argument registers.
  put(Code, Next,
      {0x48, 0x8D, 0x04, 0x37, // lea rax, [rdi+rsi]
       0x48, 0x01, 0xD0,       // add rax, rdx
       0xC3});                 // ret
  const BinaryImage Img =
      makeImportImage(Code, {{Die, "die"}, {Put, "put"}, {Next, "next"}},
                      {{FputsStub, "fputs"}, {ExitStub, "exit"}});
  ASSERT_EQ(Put + static_cast<va_t>(PutCode.size()), Next);
  const std::string Source = liftEntries(Img, {Put});
  const std::string Body = body(Source, "put");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(
      Body.find("fputs((void *)(uintptr_t)arg0, (void *)(uintptr_t)arg1)"),
      std::string::npos)
      << Body;
  EXPECT_NE(Body.find("die((uint64_t)3)"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("next("), std::string::npos) << Body;
  EXPECT_EQ(Body.find("unknown value"), std::string::npos) << Body;
}

// release(p): `test rdi, rdi; je done; mov rax, [rdi]; mov qword [rdi], 0;
// done: ret`.  As sqlite3_free does, it returns without writing RAX where
// its argument is null.
constexpr uint8_t ReleaseCode[] = {0x48, 0x85, 0xFF, 0x74, 0x0A, 0x48,
                                   0x8B, 0x07, 0x48, 0xC7, 0x07, 0x00,
                                   0x00, 0x00, 0x00, 0xC3};

/// \p Code after ReleaseCode, which it calls at Text.
std::vector<uint8_t> afterRelease(std::initializer_list<uint8_t> Code) {
  std::vector<uint8_t> All(std::begin(ReleaseCode), std::end(ReleaseCode));
  All.insert(All.end(), Code);
  return All;
}

TEST(SysVCallContract, AFunctionAndTheWrapperThatHandsItsResultBackRun) {
  // drop(o): `mov rdi, [rdi+8]; jmp release`, as sqlite3BtreeClearCursor
  // ends in sqlite3_free.  The wrapper returns a value only if release
  // does, and release's result is read only if the wrapper returns one:
  // neither does, and a null argument is no trap.
  // user(o): `call drop; call release; xor eax, eax; ret`.
  constexpr va_t Release = Text, Drop = Text + 0x10, User = Text + 0x20;
  const BinaryImage Img = makeImportImage(
      afterRelease({0x48, 0x8B, 0x7F, 0x08, // drop: mov rdi, [rdi+8]
                    0xEB, 0xEA,             // jmp release
                    0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
                    0x53,                         // user: push rbx
                    0x48, 0x89, 0xFB,             // mov rbx, rdi
                    0xE8, 0xE7, 0xFF, 0xFF, 0xFF, // call drop
                    0x48, 0x89, 0xDF,             // mov rdi, rbx
                    0xE8, 0xCF, 0xFF, 0xFF, 0xFF, // call release
                    0x31, 0xC0,                   // xor eax, eax
                    0x5B,                         // pop rbx
                    0xC3}),                       // ret
      {{Release, "release"}, {Drop, "drop"}, {User, "user"}}, {});
  const std::string Source = liftEntries(Img, {Release, Drop, User});
  EXPECT_NE(Source.find("\nvoid release("), std::string::npos) << Source;
  EXPECT_NE(Source.find("\nvoid drop("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  SCOPED_TRACE(Source);
  compileAndRun(Source + R"(
int main(void) {
  int64_t cell = 7;
  struct { int64_t first; void *owned; } o = {9, 0};
  drop(&o);
  if (o.first != 9)
    return 1;
  o.owned = &cell;
  drop(&o);
  if (cell != 0)
    return 2;
  cell = 3;
  if (user((int64_t)(intptr_t)&o) != 0 || cell != 0 || o.first != 0)
    return 3;
  return 0;
}
)");
}

TEST(SysVCallContract, TheBytesACallThatReturnsNothingLeftReachNoValue) {
  // both(p, a, b): `xor ebx, ebx; test esi, esi; sete bl; call release;
  // test r12d, r12d; setne al; and ebx, eax; mov eax, ebx`.  EAX above AL is
  // what release left; EBX holds a zero-extended flag, so the AND reads AL
  // alone.  mark(p, q, a): `call release; test r12d, r12d; setne al;
  // shl eax, 6; mov [rbx], al; xor eax, eax`: the shift moves nothing down
  // into AL.
  // Neither reads a result of release, which returns none.
  constexpr va_t Release = Text, Both = Text + 0x10, Mark = Text + 0x40;
  const BinaryImage Img = makeImportImage(
      afterRelease({0x53,                         // both: push rbx
                    0x41, 0x54,                   // push r12
                    0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
                    0x41, 0x89, 0xD4,             // mov r12d, edx
                    0x31, 0xDB,                   // xor ebx, ebx
                    0x85, 0xF6,                   // test esi, esi
                    0x0F, 0x94, 0xC3,             // sete bl
                    0xE8, 0xDA, 0xFF, 0xFF, 0xFF, // call release
                    0x45, 0x85, 0xE4,             // test r12d, r12d
                    0x0F, 0x95, 0xC0,             // setne al
                    0x21, 0xC3,                   // and ebx, eax
                    0x89, 0xD8,                   // mov eax, ebx
                    0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
                    0x41, 0x5C,                   // pop r12
                    0x5B,                         // pop rbx
                    0xC3,                         // ret
                    0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
                    0x53,                         // mark: push rbx
                    0x41, 0x54,                   // push r12
                    0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
                    0x48, 0x89, 0xF3,             // mov rbx, rsi
                    0x41, 0x89, 0xD4,             // mov r12d, edx
                    0xE8, 0xAE, 0xFF, 0xFF, 0xFF, // call release
                    0x45, 0x85, 0xE4,             // test r12d, r12d
                    0x0F, 0x95, 0xC0,             // setne al
                    0xC1, 0xE0, 0x06,             // shl eax, 6
                    0x88, 0x03,                   // mov [rbx], al
                    0x31, 0xC0,                   // xor eax, eax
                    0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
                    0x41, 0x5C,                   // pop r12
                    0x5B,                         // pop rbx
                    0xC3}),                       // ret
      {{Release, "release"}, {Both, "both"}, {Mark, "mark"}}, {});
  const std::string Source = liftEntries(Img, {Release, Both, Mark});
  EXPECT_NE(Source.find("\nvoid release("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  SCOPED_TRACE(Source);
  compileAndRun(Source + R"(
int main(void) {
  int64_t cell = 5;
  unsigned char flag = 0xFF;
  if (both((int64_t)(intptr_t)&cell, 0, 3) != 1 || cell != 0)
    return 1;
  if (both(0, 0, 0) != 0 || both(0, 2, 5) != 0 || both(0, 0, 1) != 1)
    return 2;
  mark(0, &flag, 1);
  if (flag != 0x40)
    return 3;
  mark(0, &flag, 0);
  return flag;
}
)");
}

TEST(SysVCallContract, AConstantTheCodeHeldIsNoResult) {
  // reset(p): `test rdi, rdi; je done; xor eax, eax; mov [rdi], ax;
  // mov qword [rdi+8], 0; done: ret`, as sqlite3DeleteColumnNames: the zero
  // in EAX is what the store needed, beside a path that never wrote RAX.
  // finish(p, f): `test esi, esi; je tail; mov eax, 1; mov [rdi+16], eax;
  // ret; tail: jmp release`, as sqlite3ExprAttachSubtrees: a function that
  // meant to return the one would not hand back what release left.
  constexpr va_t Reset = Text, Release = Text + 0x20, Finish = Text + 0x30,
                 User = Text + 0x40;
  const std::vector<uint8_t> Code = {
      0x48, 0x85, 0xFF,                               // reset: test rdi, rdi
      0x74, 0x0D,                                     // je done
      0x31, 0xC0,                                     // xor eax, eax
      0x66, 0x89, 0x07,                               // mov [rdi], ax
      0x48, 0xC7, 0x47, 0x08, 0x00, 0x00, 0x00, 0x00, // mov qword [rdi+8], 0
      0xC3,                                           // done: ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0x48, 0x85, 0xFF, // release: test rdi, rdi
      0x74, 0x0A,                                     // je done
      0x48, 0x8B, 0x07,                               // mov rax, [rdi]
      0x48, 0xC7, 0x07, 0x00, 0x00, 0x00, 0x00,       // mov qword [rdi], 0
      0xC3,                                           // done: ret
      0x85, 0xF6,                                     // finish: test esi, esi
      0x74, 0x09,                                     // je tail
      0xB8, 0x01, 0x00, 0x00, 0x00,                   // mov eax, 1
      0x89, 0x47, 0x10,                               // mov [rdi+16], eax
      0xC3,                                           // ret
      0xEB, 0xE1,                                     // tail: jmp release
      0xCC,
      0x53,                         // user: push rbx
      0x48, 0x89, 0xFB,             // mov rbx, rdi
      0xE8, 0xB7, 0xFF, 0xFF, 0xFF, // call reset
      0x48, 0x89, 0xDF,             // mov rdi, rbx
      0xBE, 0x01, 0x00, 0x00, 0x00, // mov esi, 1
      0xE8, 0xDA, 0xFF, 0xFF, 0xFF, // call finish
      0x48, 0x89, 0xDF,             // mov rdi, rbx
      0x31, 0xF6,                   // xor esi, esi
      0xE8, 0xD0, 0xFF, 0xFF, 0xFF, // call finish
      0x31, 0xC0,                   // xor eax, eax
      0x5B,                         // pop rbx
      0xC3};                        // ret
  const BinaryImage Img = makeImportImage(Code,
                                          {{Reset, "reset"},
                                           {Release, "release"},
                                           {Finish, "finish"},
                                           {User, "user"}},
                                          {});
  const std::string Source = liftEntries(Img, {Reset, Release, Finish, User});
  EXPECT_NE(Source.find("\nvoid reset("), std::string::npos) << Source;
  EXPECT_NE(Source.find("\nvoid finish("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  SCOPED_TRACE(Source);
  compileAndRun(Source + R"(
int main(void) {
  struct { int64_t first; int64_t second; int32_t third; } o = {0x71111,
                                                                0x2222, 3};
  reset(0);
  finish(0, 0);
  if (user((int64_t)(intptr_t)&o) != 0)
    return 1;
  return o.first == 0 && o.second == 0 && o.third == 1 ? 0 : 2;
}
)");
}

TEST(SysVCallContract, AFloatResultReadsNoIntegerItsFunctionHandsBack) {
  // measure(p): `movsd xmm0, [rdi+8]; ...; mov rdi, [rdi]; call release;
  // movsd xmm0, [rsp+8]; ret`, as sqlite3_column_double ends in
  // sqlite3_mutex_leave: it returns XMM0, and RAX is as release left it.
  // whole(p) reads the double.  release still returns no value.
  constexpr va_t Release = Text, Measure = Text + 0x10, Whole = Text + 0x40;
  const BinaryImage Img = makeImportImage(
      afterRelease(
          {0x53,                               // measure: push rbx
           0x48, 0x83, 0xEC, 0x10,             // sub rsp, 16
           0xF2, 0x0F, 0x10, 0x47, 0x08,       // movsd xmm0, [rdi+8]
           0xF2, 0x0F, 0x11, 0x44, 0x24, 0x08, // movsd [rsp+8], xmm0
           0x48, 0x8B, 0x3F,                   // mov rdi, [rdi]
           0xE8, 0xD8, 0xFF, 0xFF, 0xFF,       // call release
           0xF2, 0x0F, 0x10, 0x44, 0x24, 0x08, // movsd xmm0, [rsp+8]
           0x48, 0x83, 0xC4, 0x10,             // add rsp, 16
           0x5B,                               // pop rbx
           0xC3,                               // ret
           0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
           0xCC, 0xCC, 0xCC, 0xCC, 0x48, 0x83, 0xEC, 0x08, // whole: sub rsp, 8
           0xE8, 0xC7, 0xFF, 0xFF, 0xFF,                   // call measure
           0xF2, 0x0F, 0x2C, 0xC0, // cvttsd2si eax, xmm0
           0x48, 0x83, 0xC4, 0x08, // add rsp, 8
           0xC3}),                 // ret
      {{Release, "release"}, {Measure, "measure"}, {Whole, "whole"}}, {});
  const std::string Source = liftEntries(Img, {Release, Measure, Whole});
  EXPECT_NE(Source.find("\nvoid release("), std::string::npos) << Source;
  EXPECT_NE(Source.find("\ndouble measure("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  SCOPED_TRACE(Source);
  compileAndRun(Source + R"(
int main(void) {
  int64_t cell = 6;
  struct { void *owned; double value; } o = {0, 42.5};
  if (whole((int64_t)(intptr_t)&o) != 42)
    return 1;
  o.owned = &cell;
  return whole((int64_t)(intptr_t)&o) == 42 && cell == 0 ? 0 : 2;
}
)");
}

TEST(SysVCallContract, OnlyCallersTellARecordHandedBackFromADouble) {
  // bump(n, d) doubles the double of the `{long, double}` its call of make
  // returns and hands the long back in RAX; fold(d) doubles the double its
  // call of square returns.  They are the same instructions, and nothing in
  // fold but what its callers read shows that RAX is as square left it.
  constexpr va_t Make = Text, Bump = Text + 0x10, Reader = Text + 0x30,
                 Run = Text + 0x50, Square = Text + 0x70, Fold = Text + 0x80,
                 Single = Text + 0xA0, Runs = Text + 0xC0;
  std::vector<uint8_t> Code(0xE0, 0xCC);
  put(Code, Make,
      {0x48, 0x8D, 0x47, 0x05, // lea rax, [rdi+5]
       0xF2, 0x0F, 0x58, 0xC0, // addsd xmm0, xmm0
       0xC3});                 // ret
  put(Code, Bump,
      {0x48, 0x83, 0xEC, 0x08,                     // sub rsp, 8
       0xE8, 0xE7, 0xFF, 0xFF, 0xFF,               // call make
       0xF2, 0x0F, 0x58, 0xC0,                     // addsd xmm0, xmm0
       0x48, 0x83, 0xC4, 0x08,                     // add rsp, 8
       0xC3});                                     // ret
  put(Code, Reader, {0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
                     0xE8, 0xD7, 0xFF, 0xFF, 0xFF, // call bump
                     0x0F, 0x57, 0xC9,             // xorps xmm1, xmm1
                     0xF2, 0x48, 0x0F, 0x2A, 0xC8, // cvtsi2sd xmm1, rax
                     0xF2, 0x0F, 0x5C, 0xC1,       // subsd xmm0, xmm1
                     0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
                     0xC3});                       // ret
  put(Code, Run, {0x48, 0x83, 0xEC, 0x08,          // sub rsp, 8
                  0x0F, 0x57, 0xC0,                // xorps xmm0, xmm0
                  0xF2, 0x48, 0x0F, 0x2A, 0xC7,    // cvtsi2sd xmm0, rdi
                  0xE8, 0xCF, 0xFF, 0xFF, 0xFF,    // call reader
                  0xF2, 0x48, 0x0F, 0x2C, 0xC0,    // cvttsd2si rax, xmm0
                  0x48, 0x83, 0xC4, 0x08,          // add rsp, 8
                  0xC3});                          // ret
  put(Code, Square,
      {0xF2, 0x0F, 0x59, 0xC0, // mulsd xmm0, xmm0
       0xC3});                 // ret
  put(Code, Fold,
      {0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
       0xE8, 0xE7, 0xFF, 0xFF, 0xFF, // call square
       0xF2, 0x0F, 0x58, 0xC0,       // addsd xmm0, xmm0
       0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
       0xC3});                       // ret
  put(Code, Single,
      {0x48, 0x83, 0xEC, 0x08,                   // sub rsp, 8
       0xE8, 0xD7, 0xFF, 0xFF, 0xFF,             // call fold
       0xF2, 0x0F, 0x58, 0xC0,                   // addsd xmm0, xmm0
       0x48, 0x83, 0xC4, 0x08,                   // add rsp, 8
       0xC3});                                   // ret
  put(Code, Runs, {0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
                   0x0F, 0x57, 0xC0,             // xorps xmm0, xmm0
                   0xF2, 0x48, 0x0F, 0x2A, 0xC7, // cvtsi2sd xmm0, rdi
                   0xE8, 0xCF, 0xFF, 0xFF, 0xFF, // call single
                   0xF2, 0x48, 0x0F, 0x2C, 0xC0, // cvttsd2si rax, xmm0
                   0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
                   0xC3});                       // ret
  const BinaryImage Img = makeImportImage(std::move(Code),
                                          {{Make, "make"},
                                           {Bump, "bump"},
                                           {Reader, "reader"},
                                           {Run, "run"},
                                           {Square, "square"},
                                           {Fold, "fold"},
                                           {Single, "single"},
                                           {Runs, "runs"}},
                                          {});
  const std::set<va_t> Entries = {Make,   Bump, Reader, Run,
                                  Square, Fold, Single, Runs};
  const std::string High = liftEntries(Img, Entries);
  for (const char *Name : {"make", "bump"})
    EXPECT_NE(
        High.find(std::string("\nstruct nd_record_r2_u64_d_e ") + Name + "("),
        std::string::npos)
        << Name << "\n"
        << High;
  for (const char *Name : {"square", "fold", "single", "reader"})
    EXPECT_NE(High.find(std::string("\ndouble ") + Name + "("),
              std::string::npos)
        << Name << "\n"
        << High;
  for (const std::string &Source : {High, liftLLVMCEntries(Img, Entries)}) {
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    SCOPED_TRACE(Source);
    compileAndRun(Source + R"(
int main(void) { return run(4) == 7 && runs(3) == 36 ? 0 : 1; }
)");
  }
}

TEST(SysVCallContract, ACallThatKeepsADoubleLeavesItToTheRecord) {
  // both(n, d) doubles d, calls count, which writes RAX alone, and returns
  // the two: the double is no result of count's, which its body shows.
  constexpr va_t Count = Text, Both = Text + 0x10, Reader = Text + 0x30,
                 Run = Text + 0x50;
  std::vector<uint8_t> Code(0x70, 0xCC);
  put(Code, Count,
      {0x48, 0x8D, 0x04, 0x7F, // lea rax, [rdi+rdi*2]
       0xC3});                 // ret
  put(Code, Both,
      {0x48, 0x83, 0xEC, 0x08,                     // sub rsp, 8
       0xF2, 0x0F, 0x58, 0xC0,                     // addsd xmm0, xmm0
       0xE8, 0xE3, 0xFF, 0xFF, 0xFF,               // call count
       0x48, 0x83, 0xC4, 0x08,                     // add rsp, 8
       0xC3});                                     // ret
  put(Code, Reader, {0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
                     0xE8, 0xD7, 0xFF, 0xFF, 0xFF, // call both
                     0x0F, 0x57, 0xC9,             // xorps xmm1, xmm1
                     0xF2, 0x48, 0x0F, 0x2A, 0xC8, // cvtsi2sd xmm1, rax
                     0xF2, 0x0F, 0x5C, 0xC1,       // subsd xmm0, xmm1
                     0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
                     0xC3});                       // ret
  put(Code, Run, {0x48, 0x83, 0xEC, 0x08,          // sub rsp, 8
                  0x0F, 0x57, 0xC0,                // xorps xmm0, xmm0
                  0xF2, 0x48, 0x0F, 0x2A, 0xC7,    // cvtsi2sd xmm0, rdi
                  0xE8, 0xCF, 0xFF, 0xFF, 0xFF,    // call reader
                  0xF2, 0x48, 0x0F, 0x2C, 0xC0,    // cvttsd2si rax, xmm0
                  0x48, 0x83, 0xC4, 0x08,          // add rsp, 8
                  0xC3});                          // ret
  const BinaryImage Img = makeImportImage(
      std::move(Code),
      {{Count, "count"}, {Both, "both"}, {Reader, "reader"}, {Run, "run"}}, {});
  const std::set<va_t> Entries = {Count, Both, Reader, Run};
  const std::string High = liftEntries(Img, Entries);
  EXPECT_NE(High.find("\nstruct nd_record_r2_u64_d_e both("), std::string::npos)
      << High;
  EXPECT_EQ(High.find(" count(double"), std::string::npos) << High;
  EXPECT_EQ(High.find("nd_record_r2_u64_d_e count("), std::string::npos)
      << High;
  for (const std::string &Source : {High, liftLLVMCEntries(Img, Entries)}) {
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    SCOPED_TRACE(Source);
    compileAndRun(Source + R"(
int main(void) { return run(4) == -4 ? 0 : 1; }
)");
  }
}

TEST(SysVCallContract, AnIntegerNothingElseReadsIsPartOfTheRecord) {
  // split(n, p, d) stores the double of make's record and hands the long
  // back; store(p, text) stores the double parse returns.  Neither's callers
  // are in the image, so what tells them apart is that make computes RAX for
  // nothing it does itself, while parse leaves there what atof did.
  constexpr va_t Make = Text, Split = Text + 0x10, Parse = Text + 0x20,
                 Store = Text + 0x40, Atof = Text + 0x60;
  std::vector<uint8_t> Code(0x70, 0xCC);
  put(Code, Make,
      {0x48, 0x8D, 0x47, 0x05, // lea rax, [rdi+5]
       0xF2, 0x0F, 0x58, 0xC0, // addsd xmm0, xmm0
       0xC3});                 // ret
  put(Code, Split,
      {0x53,                         // push rbx
       0x48, 0x89, 0xF3,             // mov rbx, rsi
       0xE8, 0xE7, 0xFF, 0xFF, 0xFF, // call make
       0xF2, 0x0F, 0x11, 0x03,       // movsd [rbx], xmm0
       0x5B,                         // pop rbx
       0xC3});                       // ret
  put(Code, Parse,
      {0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
       0xE8, 0x37, 0x00, 0x00, 0x00, // call atof
       0xF2, 0x0F, 0x58, 0xC0,       // addsd xmm0, xmm0
       0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
       0xC3});                       // ret
  put(Code, Store,
      {0x53,                         // push rbx
       0x48, 0x89, 0xFB,             // mov rbx, rdi
       0x48, 0x89, 0xF7,             // mov rdi, rsi
       0xE8, 0xD4, 0xFF, 0xFF, 0xFF, // call parse
       0xF2, 0x0F, 0x11, 0x03,       // movsd [rbx], xmm0
       0x5B,                         // pop rbx
       0xC3});                       // ret
  const BinaryImage Img = makeImportImage(
      std::move(Code),
      {{Make, "make"}, {Split, "split"}, {Parse, "parse"}, {Store, "store"}},
      {{Atof, "atof"}});
  const std::set<va_t> Entries = {Make, Split, Parse, Store};
  const std::string High = liftEntries(Img, Entries);
  EXPECT_NE(High.find("\nstruct nd_record_r2_u64_d_e make("), std::string::npos)
      << High;
  EXPECT_NE(High.find("\ndouble parse("), std::string::npos) << High;
  EXPECT_EQ(High.find("__builtin_trap"), std::string::npos) << High;
  EXPECT_EQ(liftLLVMCEntries(Img, Entries).find("__builtin_trap"),
            std::string::npos);
  SCOPED_TRACE(High);
  compileAndRun(High + R"(
int main(void) {
  char text[] = "2.25";
  double value = 0, parsed = 0;
  if ((int64_t)split(4, (void *)&value, 1.5) != 9 || value != 3.0)
    return 1;
  store((void *)&parsed, (intptr_t)text);
  return parsed == 4.5 ? 0 : 2;
}
)");
}

TEST(SysVCallContract, AFloatMadeFromTheIntegerLeavesNoRecord) {
  // half(bits) adds to its integer in EAX and moves the sum to XMM0, the
  // float it returns.  store(bits, p) keeps that float and returns nothing,
  // with EAX as half left it: a use the function has for its integer is no
  // result its callers read.
  constexpr va_t Half = Text, Store = Text + 0x10;
  std::vector<uint8_t> Code(0x20, 0xCC);
  put(Code, Half,
      {0x89, 0xF8,             // mov eax, edi
       0x83, 0xC0, 0x05,       // add eax, 5
       0x66, 0x0F, 0x6E, 0xC0, // movd xmm0, eax
       0xC3});                 // ret
  put(Code, Store,
      {0x53,                         // push rbx
       0x48, 0x89, 0xF3,             // mov rbx, rsi
       0xE8, 0xE7, 0xFF, 0xFF, 0xFF, // call half
       0xF3, 0x0F, 0x11, 0x03,       // movss [rbx], xmm0
       0x5B,                         // pop rbx
       0xC3});                       // ret
  const BinaryImage Img =
      makeImportImage(std::move(Code), {{Half, "half"}, {Store, "store"}}, {});
  const std::set<va_t> Entries = {Half, Store};
  const std::string High = liftEntries(Img, Entries);
  EXPECT_NE(High.find("\nfloat half("), std::string::npos) << High;
  EXPECT_EQ(High.find("nd_record"), std::string::npos) << High;
  EXPECT_EQ(High.find("__builtin_trap"), std::string::npos) << High;
  EXPECT_EQ(liftLLVMCEntries(Img, Entries).find("__builtin_trap"),
            std::string::npos);
  SCOPED_TRACE(High);
  compileAndRun(High + R"(
int main(void) {
  float value = 0;
  store(0x40200000 - 5, (void *)&value);
  return value == 2.5f ? 0 : 1;
}
)");
}

TEST(SysVCallContract, AWayThatSetsNoFloatReadsNoneOfItsCall) {
  // pick(p) returns `{1, p[1]}`, or `{0}` where check(p) says there is none:
  // that way out leaves in XMM0 what the call of check did.  first(p) is pick
  // with a call that clears a vector, and ends that way as AVX code does.
  // use and use_first read the float only where EAX is not zero, so nobody
  // reads what the other way leaves, and it is zero.  late(p, q) joins q's
  // double with what the call of wipe left, and tests the same way before it
  // reads.  None of check, wipe and clear returns a float.
  //
  // loose(p) reads the float untested, and hand(p) returns it alone, for
  // use_hand to read: beside either, what pick leaves may be read.
  constexpr va_t Check = Text, Pick = Text + 0x10, Use = Text + 0x30,
                 Wipe = Text + 0x60, Late = Text + 0x70, Clear = Text + 0xA0,
                 First = Text + 0xB0, UseFirst = Text + 0xD0,
                 Free = Text + 0x100, Loose = Text + 0x110, Hand = Text + 0x130,
                 UseHand = Text + 0x140;
  using Functions = std::vector<std::pair<va_t, const char *>>;
  const auto Image = [&](const Functions &Readers) {
    std::vector<uint8_t> Code(0x160, 0xCC);
    put(Code, Check,
        {0x31, 0xC0,                               // xor eax, eax
         0x83, 0x3F, 0x00,                         // cmp dword [rdi], 0
         0x0F, 0x95, 0xC0,                         // setne al
         0xC3});                                   // ret
    put(Code, Pick, {0x53,                         // push rbx
                     0x48, 0x89, 0xFB,             // mov rbx, rdi
                     0xE8, 0xE7, 0xFF, 0xFF, 0xFF, // call check
                     0x84, 0xC0,                   // test al, al
                     0x74, 0x0C,                   // je +12
                     0xF2, 0x0F, 0x10, 0x43, 0x08, // movsd xmm0, [rbx+8]
                     0xB8, 0x01, 0x00, 0x00, 0x00, // mov eax, 1
                     0x5B, 0xC3,                   // pop rbx; ret
                     0x31, 0xC0,                   // xor eax, eax
                     0x5B, 0xC3});                 // pop rbx; ret
    put(Code, Wipe,
        {0x48, 0x83, 0xEC, 0x08,                   // sub rsp, 8
         0xE8, 0x97, 0x00, 0x00, 0x00,             // call free
         0x48, 0x83, 0xC4, 0x08,                   // add rsp, 8
         0xC3});                                   // ret
    put(Code, Late, {0x53,                         // push rbx
                     0x83, 0x3E, 0x00,             // cmp dword [rsi], 0
                     0x74, 0x0C,                   // je +12
                     0xF2, 0x0F, 0x10, 0x46, 0x08, // movsd xmm0, [rsi+8]
                     0xBB, 0x01, 0x00, 0x00, 0x00, // mov ebx, 1
                     0xEB, 0x07,                   // jmp +7
                     0xE8, 0xD9, 0xFF, 0xFF, 0xFF, // call wipe
                     0x31, 0xDB,                   // xor ebx, ebx
                     0x85, 0xDB,                   // test ebx, ebx
                     0x74, 0x07,                   // je +7
                     0xF2, 0x48, 0x0F, 0x2C, 0xC0, // cvttsd2si rax, xmm0
                     0x5B, 0xC3,                   // pop rbx; ret
                     0x48, 0xC7, 0xC0, 0xFF, 0xFF, 0xFF, 0xFF, // mov rax, -1
                     0x5B, 0xC3});                             // pop rbx; ret
    put(Code, Clear,
        {0xC5, 0xF9, 0xEF, 0xC0,                    // vpxor xmm0, xmm0, xmm0
         0xC5, 0xFE, 0x7F, 0x07,                    // vmovdqu [rdi], ymm0
         0xC5, 0xF8, 0x77,                          // vzeroupper
         0xC3});                                    // ret
    put(Code, First, {0x53,                         // push rbx
                      0x83, 0x3F, 0x00,             // cmp dword [rdi], 0
                      0x74, 0x0C,                   // je +12
                      0xF2, 0x0F, 0x10, 0x47, 0x08, // movsd xmm0, [rdi+8]
                      0xB8, 0x01, 0x00, 0x00, 0x00, // mov eax, 1
                      0x5B, 0xC3,                   // pop rbx; ret
                      0xE8, 0xD9, 0xFF, 0xFF, 0xFF, // call clear
                      0xC5, 0xF8, 0x77,             // vzeroupper
                      0x31, 0xC0,                   // xor eax, eax
                      0x5B, 0xC3});                 // pop rbx; ret
    for (const va_t At : {Use, UseFirst})
      put(Code, At, {0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
                     0xE8, 0xD7, 0xFF, 0xFF, 0xFF, // call pick or first
                     0x85, 0xC0,                   // test eax, eax
                     0x74, 0x0A,                   // je +10
                     0xF2, 0x48, 0x0F, 0x2C, 0xC0, // cvttsd2si rax, xmm0
                     0x48, 0x83, 0xC4, 0x08, 0xC3, // add rsp, 8; ret
                     0x48, 0xC7, 0xC0, 0xFF, 0xFF, 0xFF, 0xFF, // mov rax, -1
                     0x48, 0x83, 0xC4, 0x08, 0xC3}); // add rsp, 8; ret
    Functions Named = {{Check, "check"}, {Pick, "pick"},
                       {Use, "use"},     {Wipe, "wipe"},
                       {Late, "late"},   {Clear, "clear"},
                       {First, "first"}, {UseFirst, "use_first"}};
    for (const auto &[At, Name] : Readers) {
      const va_t Callee = At == UseHand ? Hand : Pick;
      put(Code, At, {0x48, 0x83, 0xEC, 0x08, 0xE8}); // sub rsp, 8; call
      put(Code, At + 5, rel32(At + 9, Callee));
      if (At == Hand)
        put(Code, At + 9, {0x48, 0x83, 0xC4, 0x08, 0xC3}); // add rsp, 8; ret
      else
        put(Code, At + 9,
            {0xF2, 0x48, 0x0F, 0x2C, 0xC0,   // cvttsd2si rax, xmm0
             0x48, 0x83, 0xC4, 0x08, 0xC3}); // add rsp, 8; ret
      Named.emplace_back(At, Name);
    }
    return makeImportImage(std::move(Code), Named, {{Free, "free"}});
  };
  for (const bool LLVM : {false, true}) {
    const std::string Source = liftWhole(Image({}), LLVM);
    SCOPED_TRACE(Source);
    for (const char *Name : {"pick", "first"}) {
      EXPECT_FALSE(body(Source, Name).empty()) << Name;
      EXPECT_EQ(body(Source, Name).find("__builtin_trap"), std::string::npos)
          << Name;
    }
    for (const char *Name : {"check", "wipe", "clear"})
      for (const char *Type : {"double ", "float ", "_e "})
        EXPECT_EQ(Source.find(std::string(Type) + Name + "("),
                  std::string::npos)
            << Type << Name;
    compileAndRun(Source +
                  (LLVM ? "#define AT(p) ((uint64_t)(p))\n"
                        : "#define AT(p) ((void *)(p))\n") +
                  R"(
struct item { int set; double value; double more[3]; };
int main(void) {
  struct item some = {1, 42.5, {7, 7, 7}}, none = {0, 13.5, {7, 7, 7}};
  if (use(AT(&some)) != 42 || use(AT(&none)) != -1)
    return 1;
  if (late(0, (void *)&some) != 42 || late(0, (void *)&none) != -1)
    return 2;
  if (use_first(AT(&some)) != 42 || some.more[0] != 7)
    return 3;
  return use_first(AT(&none)) == -1 && none.value == 0 ? 0 : 4;
}
)");
  }
  for (const Functions &Readers :
       {Functions{{Loose, "loose"}},
        Functions{{Hand, "hand"}, {UseHand, "use_hand"}}}) {
    SCOPED_TRACE(Readers.front().second);
    const std::string High = liftWhole(Image(Readers));
    EXPECT_NE(High.find("cannot recover a field"), std::string::npos) << High;
    const std::string Lifted = liftWhole(Image(Readers), /*LLVM=*/true);
    EXPECT_NE(body(Lifted, "pick").find("__builtin_trap"), std::string::npos)
        << Lifted;
    EXPECT_EQ(body(Lifted, "first").find("__builtin_trap"), std::string::npos)
        << Lifted;
  }
}

TEST(SysVCallContract, ARegisterThatCopiesOrClearsMemoryHoldsNoResult) {
  // moved(p, q) copies 16 bytes through XMM0 and clean(p, q, r) clears them,
  // and each returns whether it found something.  choose(p, q, r) returns
  // {2, p[1] * 2} or, where one of them found nothing, {1} with whatever that
  // one left in XMM0.  Neither returns a float, so neither may fail over it.
  constexpr va_t Moved = Text, Clean = Text + 0x20, Choose = Text + 0x40,
                 Twice = Text + 0xA0;
  std::vector<uint8_t> Code(0xD0, 0xCC);
  put(Code, Moved,
      {0x0F, 0x10, 0x07, // movups xmm0, [rdi]
       0x0F, 0x11, 0x06, // movups [rsi], xmm0
       0x83, 0x3F, 0x00, // cmp dword [rdi], 0
       0x0F, 0x95, 0xC0, // setne al
       0x0F, 0xB6, 0xC0, // movzx eax, al
       0xC3});           // ret
  put(Code, Clean,
      {0x31, 0xC0,                                 // xor eax, eax
       0x48, 0x85, 0xD2,                           // test rdx, rdx
       0x74, 0x0B,                                 // je +11
       0x0F, 0x57, 0xC0,                           // xorps xmm0, xmm0
       0x0F, 0x11, 0x06,                           // movups [rsi], xmm0
       0xB8, 0x01, 0x00, 0x00, 0x00,               // mov eax, 1
       0xC3});                                     // ret
  put(Code, Choose, {0x53,                         // push rbx
                     0x41, 0x54,                   // push r12
                     0x41, 0x55,                   // push r13
                     0x48, 0x89, 0xFB,             // mov rbx, rdi
                     0x49, 0x89, 0xF4,             // mov r12, rsi
                     0x49, 0x89, 0xD5,             // mov r13, rdx
                     0xE8, 0xAD, 0xFF, 0xFF, 0xFF, // call moved
                     0x85, 0xC0,                   // test eax, eax
                     0x74, 0x22,                   // je +34
                     0x48, 0x89, 0xDF,             // mov rdi, rbx
                     0x4C, 0x89, 0xE6,             // mov rsi, r12
                     0x4C, 0x89, 0xEA,             // mov rdx, r13
                     0xE8, 0xBB, 0xFF, 0xFF, 0xFF, // call clean
                     0x85, 0xC0,                   // test eax, eax
                     0x74, 0x10,                   // je +16
                     0xF3, 0x0F, 0x10, 0x43, 0x04, // movss xmm0, [rbx+4]
                     0xF3, 0x0F, 0x58, 0xC0,       // addss xmm0, xmm0
                     0xB8, 0x02, 0x00, 0x00, 0x00, // mov eax, 2
                     0xEB, 0x05,                   // jmp +5
                     0xB8, 0x01, 0x00, 0x00, 0x00, // mov eax, 1
                     0x41, 0x5D,                   // pop r13
                     0x41, 0x5C,                   // pop r12
                     0x5B,                         // pop rbx
                     0xC3});                       // ret
  put(Code, Twice, {0x48, 0x83, 0xEC, 0x08,        // sub rsp, 8
                    0xE8, 0x97, 0xFF, 0xFF, 0xFF,  // call choose
                    0x48, 0x83, 0xF8, 0x02,        // cmp rax, 2
                    0x75, 0x06,                    // jne +6
                    0xF3, 0x0F, 0x2C, 0xC0,        // cvttss2si eax, xmm0
                    0xEB, 0x05,                    // jmp +5
                    0xB8, 0xFF, 0xFF, 0xFF, 0xFF,  // mov eax, -1
                    0x48, 0x83, 0xC4, 0x08,        // add rsp, 8
                    0xC3});                        // ret
  const BinaryImage Img = makeImportImage(std::move(Code),
                                          {{Moved, "moved"},
                                           {Clean, "clean"},
                                           {Choose, "choose"},
                                           {Twice, "twice"}},
                                          {});
  for (const bool LLVM : {false, true}) {
    const std::string Source = liftWhole(Img, LLVM);
    SCOPED_TRACE(Source);
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos);
    for (const char *Name : {"moved", "clean"})
      for (const char *Type : {"double ", "float ", "_e "})
        EXPECT_EQ(Source.find(std::string(Type) + Name + "("),
                  std::string::npos)
            << Type << Name;
    compileAndRun(Source + R"(
struct item { int set; float value; long rest; };
int main(void) {
  struct item some = {1, 21.25f, 5}, none = {0, 3.5f, 6}, to = {9, 9, 9};
  const intptr_t from = (intptr_t)&some, nil = (intptr_t)&none,
                 out = (intptr_t)&to;
  if ((int)twice(from, out, 0) != -1 || to.set != 1 || to.rest != 5)
    return 1;
  if ((int)twice(from, out, 1) != 42 || to.set != 0 || to.rest != 0)
    return 2;
  return (int)twice(nil, out, 1) == -1 && to.rest == 6 ? 0 : 3;
}
)");
  }
}

TEST(SysVCallContract, ACallThroughAKeptRegisterTakesItsRoutinesContract) {
  // mark(n, scale) returns {n & 1, n * *scale}.  pair calls it twice through
  // RBX, which the first call keeps, the second time from R8: both are calls
  // of mark, and both results are its record.
  constexpr va_t Mark = Text, Pair = Text + 0x20, Both = Text + 0x60;
  std::vector<uint8_t> Code(0x80, 0xCC);
  put(Code, Mark,
      {0x89, 0xF8,                         // mov eax, edi
       0x83, 0xE0, 0x01,                   // and eax, 1
       0xF2, 0x48, 0x0F, 0x2A, 0xC7,       // cvtsi2sd xmm0, rdi
       0xF2, 0x0F, 0x59, 0x06,             // mulsd xmm0, [rsi]
       0xC3});                             // ret
  put(Code, Pair, {0x53,                   // push rbx
                   0x41, 0x54,             // push r12
                   0x41, 0x55,             // push r13
                   0x41, 0x56,             // push r14
                   0x48, 0x83, 0xEC, 0x08, // sub rsp, 8
                   0x49, 0x89, 0xF4,       // mov r12, rsi
                   0x49, 0x89, 0xD5,       // mov r13, rdx
                   0x48, 0x8D, 0x1D, 0xC8, 0xFF, 0xFF, 0xFF, // lea rbx, [mark]
                   0x48, 0x89, 0xD6,                         // mov rsi, rdx
                   0xFF, 0xD3,                               // call rbx
                   0x49, 0x89, 0xC6,                         // mov r14, rax
                   0x49, 0x89, 0xD8,                         // mov r8, rbx
                   0x4C, 0x89, 0xE7,                         // mov rdi, r12
                   0x4C, 0x89, 0xEE,                         // mov rsi, r13
                   0x41, 0xFF, 0xD0,                         // call r8
                   0x48, 0x01, 0xC0,                         // add rax, rax
                   0x4C, 0x09, 0xF0,                         // or rax, r14
                   0x48, 0x83, 0xC4, 0x08,                   // add rsp, 8
                   0x41, 0x5E,                               // pop r14
                   0x41, 0x5D,                               // pop r13
                   0x41, 0x5C,                               // pop r12
                   0x5B,                                     // pop rbx
                   0xC3});                                   // ret
  put(Code, Both, {0x48, 0x83, 0xEC, 0x08,                   // sub rsp, 8
                   0xE8, 0x97, 0xFF, 0xFF, 0xFF,             // call mark
                   0xF2, 0x48, 0x0F, 0x2C, 0xC8, // cvttsd2si rcx, xmm0
                   0x48, 0x01, 0xC8,             // add rax, rcx
                   0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
                   0xC3});                       // ret
  const BinaryImage Img = makeImportImage(
      std::move(Code), {{Mark, "mark"}, {Pair, "pair"}, {Both, "both"}}, {});
  for (const bool LLVM : {false, true}) {
    const std::string Source = liftWhole(Img, LLVM);
    SCOPED_TRACE(Source);
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos);
    compileAndRun(Source + R"(
int main(void) {
  double half = 0.5;
  const intptr_t scale = (intptr_t)&half;
  if (pair(4, 7, scale) != 2 || pair(5, 8, scale) != 1 ||
      pair(5, 7, scale) != 3)
    return 1;
  return both(9, scale) == 5 ? 0 : 2;
}
)");
  }
}

TEST(SysVCallContract, ASignFlipOfAConversionTakesNoFloat) {
  // scale(out, m, e, neg) scales (double)m by out[1] one way or the other and
  // flips its sign with the 16-byte mask at out[2].  The conversions keep
  // whatever the caller left above the low lane, the mask covers it, and the
  // store reads the low lane alone: nobody passes scale a float, and what fill
  // leaves in XMM0 is no result of fill.
  constexpr va_t Scale = Text, Fill = Text + 0x30, Both = Text + 0x40;
  std::vector<uint8_t> Code(0x70, 0xCC);
  put(Code, Scale, {0x85, 0xD2,                   // test edx, edx
                    0x78, 0x0C,                   // js +12
                    0xF2, 0x48, 0x0F, 0x2A, 0xC6, // cvtsi2sd xmm0, rsi
                    0xF2, 0x0F, 0x59, 0x47, 0x08, // mulsd xmm0, [rdi+8]
                    0xEB, 0x0A,                   // jmp +10
                    0xF2, 0x48, 0x0F, 0x2A, 0xC6, // cvtsi2sd xmm0, rsi
                    0xF2, 0x0F, 0x5E, 0x47, 0x08, // divsd xmm0, [rdi+8]
                    0x85, 0xC9,                   // test ecx, ecx
                    0x74, 0x05,                   // je +5
                    0x66, 0x0F, 0x57, 0x47, 0x10, // xorpd xmm0, [rdi+16]
                    0xF2, 0x0F, 0x11, 0x07,       // movsd [rdi], xmm0
                    0xC3});                       // ret
  put(Code, Fill,
      {0x0F, 0x57, 0xC0, // xorps xmm0, xmm0
       0x0F, 0x11, 0x07, // movups [rdi], xmm0
       0xC3});           // ret
  put(Code, Both,
      {0x53,                         // push rbx
       0x48, 0x89, 0xFB,             // mov rbx, rdi
       0x48, 0x89, 0xF7,             // mov rdi, rsi
       0xE8, 0xE4, 0xFF, 0xFF, 0xFF, // call fill
       0x48, 0x89, 0xDF,             // mov rdi, rbx
       0xBE, 0x06, 0x00, 0x00, 0x00, // mov esi, 6
       0xBA, 0x01, 0x00, 0x00, 0x00, // mov edx, 1
       0xB9, 0x01, 0x00, 0x00, 0x00, // mov ecx, 1
       0xE8, 0x9D, 0xFF, 0xFF, 0xFF, // call scale
       0x5B,                         // pop rbx
       0xC3});                       // ret
  const BinaryImage Img = makeImportImage(
      std::move(Code), {{Scale, "scale"}, {Fill, "fill"}, {Both, "both"}}, {});
  const std::set<va_t> Entries = {Scale, Fill, Both};
  const std::string High = liftEntries(Img, Entries);
  EXPECT_NE(High.find(" scale(void* arg0, int64_t arg1, int32_t arg2, "
                      "int32_t arg3) {"),
            std::string::npos)
      << High;
  EXPECT_NE(High.find("\nvoid fill("), std::string::npos) << High;
  for (const std::string &Source : {High, liftLLVMCEntries(Img, Entries)}) {
    SCOPED_TRACE(Source);
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos);
    compileAndRun(Source + R"(
int main(void) {
  _Alignas(16) double value[4] = {0, 2.5, -0.0, 0}, zeroed[2] = {1, 1};
  both((intptr_t)value, (intptr_t)zeroed);
  if (value[0] != -15.0 || zeroed[0] != 0 || zeroed[1] != 0)
    return 1;
  scale((void *)value, 10, -1, 0);
  return value[0] == 4.0 ? 0 : 2;
}
)");
  }
}

TEST(SysVCallContract, ADeclaredIntegerResultIsNoFloat) {
  // count(text) returns atoi(text) + 1 and passes take({flag, value}) a pair
  // with no value: XMM0 holds what atoi left there, which C declares to be
  // nothing.  The integer is atoi's result all the same.
  constexpr va_t Count = Text, Take = Text + 0x20, Atoi = Text + 0x30,
                 Last = Text + 0x40;
  std::vector<uint8_t> Code(0x50, 0xCC);
  put(Code, Count, {0x53,                         // push rbx
                    0xE8, 0x2A, 0x00, 0x00, 0x00, // call atoi
                    0x89, 0xC3,                   // mov ebx, eax
                    0x31, 0xFF,                   // xor edi, edi
                    0xE8, 0x11, 0x00, 0x00, 0x00, // call take
                    0x8D, 0x43, 0x01,             // lea eax, [rbx+1]
                    0x5B,                         // pop rbx
                    0xC3});                       // ret
  put(Code, Take,
      {0x85, 0xFF,                                     // test edi, edi
       0x74, 0x08,                                     // je +8
       0xF2, 0x0F, 0x11, 0x05, 0x14, 0x00, 0x00, 0x00, // movsd [last], xmm0
       0xC3});                                         // ret
  put(Code, Last, {0, 0, 0, 0, 0, 0, 0, 0});
  const BinaryImage Img = makeImportImage(
      std::move(Code), {{Count, "count"}, {Take, "take"}}, {{Atoi, "atoi"}});
  const std::set<va_t> Entries = {Count, Take};
  const std::string High = liftEntries(Img, Entries);
  EXPECT_NE(High.find("\nint32_t count("), std::string::npos) << High;
  EXPECT_NE(High.find("= (uint32_t)(atoi("), std::string::npos) << High;
  const std::string Optimized = liftLLVMCEntries(Img, Entries);
  EXPECT_NE(Optimized.find("= atoi("), std::string::npos) << Optimized;
}

TEST(SysVCallContract, AnUpperLaneACallLeavesIsNoFloatResult) {
  // scaled(text): `call atoi; cvtsi2sd xmm0, eax; addsd xmm0, xmm0`.  The
  // conversion writes the low lane and keeps what the call left above it,
  // which nothing reads: atoi returns an int, and scaled a double.
  constexpr va_t Scaled = Text, Run = Text + 0x20, Atoi = Text + 0x40;
  std::vector<uint8_t> Code(0x50, 0xCC);
  put(Code, Scaled, {0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
                     0xE8, 0x37, 0x00, 0x00, 0x00, // call atoi
                     0xF2, 0x0F, 0x2A, 0xC0,       // cvtsi2sd xmm0, eax
                     0xF2, 0x0F, 0x58, 0xC0,       // addsd xmm0, xmm0
                     0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
                     0xC3});                       // ret
  put(Code, Run,
      {0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
       0xE8, 0xD7, 0xFF, 0xFF, 0xFF, // call scaled
       0xF2, 0x0F, 0x2C, 0xC0,       // cvttsd2si eax, xmm0
       0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
       0xC3});                       // ret
  const BinaryImage Img = makeImportImage(
      std::move(Code), {{Scaled, "scaled"}, {Run, "run"}}, {{Atoi, "atoi"}});
  const std::set<va_t> Entries = {Scaled, Run};
  const std::string High = liftEntries(Img, Entries);
  EXPECT_NE(High.find("\ndouble scaled("), std::string::npos) << High;
  EXPECT_EQ(High.find("__builtin_trap"), std::string::npos) << High;
  EXPECT_EQ(liftLLVMCEntries(Img, Entries).find("__builtin_trap"),
            std::string::npos);
  SCOPED_TRACE(High);
  compileAndRun(High + R"(
int main(void) {
  char text[] = "15";
  return run((intptr_t)text) == 30 ? 0 : 1;
}
)");
}

TEST(SysVCallContract, ARecordReadByHalvesIsHandedBackWhole) {
  // part(n, d) compares the low half of the long make returns, adds to the
  // double and hands both back; whole reads all of the long.  The upper half
  // is no zero for part's having read the lower one alone.
  constexpr va_t Make = Text, Part = Text + 0x10, Whole = Text + 0x30;
  std::vector<uint8_t> Code(0x50, 0xCC);
  put(Code, Make,
      {0x48, 0x89, 0xF8,                          // mov rax, rdi
       0x48, 0xC1, 0xE0, 0x21,                    // shl rax, 33
       0x48, 0x83, 0xC8, 0x05,                    // or rax, 5
       0xF2, 0x0F, 0x58, 0xC0,                    // addsd xmm0, xmm0
       0xC3});                                    // ret
  put(Code, Part, {0x48, 0x83, 0xEC, 0x08,        // sub rsp, 8
                   0xE8, 0xE7, 0xFF, 0xFF, 0xFF,  // call make
                   0x83, 0xF8, 0x03,              // cmp eax, 3
                   0x7E, 0x04,                    // jle +4
                   0xF2, 0x0F, 0x58, 0xC0,        // addsd xmm0, xmm0
                   0x48, 0x83, 0xC4, 0x08,        // add rsp, 8
                   0xC3});                        // ret
  put(Code, Whole, {0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
                    0xE8, 0xD7, 0xFF, 0xFF, 0xFF, // call part
                    0x0F, 0x57, 0xC9,             // xorps xmm1, xmm1
                    0xF2, 0x48, 0x0F, 0x2A, 0xC8, // cvtsi2sd xmm1, rax
                    0xF2, 0x0F, 0x58, 0xC1,       // addsd xmm0, xmm1
                    0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
                    0xC3});                       // ret
  const BinaryImage Img = makeImportImage(
      std::move(Code), {{Make, "make"}, {Part, "part"}, {Whole, "whole"}}, {});
  const std::set<va_t> Entries = {Make, Part, Whole};
  const std::string High = liftEntries(Img, Entries);
  EXPECT_EQ(High.find("__builtin_trap"), std::string::npos) << High;
  EXPECT_EQ(liftLLVMCEntries(Img, Entries).find("__builtin_trap"),
            std::string::npos);
  SCOPED_TRACE(High);
  compileAndRun(High + R"(
int main(void) { return whole(2, 1.5) == 17179869195.0 ? 0 : 1; }
)");
}

TEST(SysVCallContract, AnUndescribedImportKeepsBothItsResultRegisters) {
  // twice() = 2 * outside().  Nothing says whether outside returns a double
  // or a record of a long and one, and both leave the double in XMM0: a
  // declaration that returns the record reads it there either way, where one
  // that returns an integer of 16 bytes would not.
  constexpr va_t Twice = Text, Outside = Text + 0x20;
  std::vector<uint8_t> Code(0x30, 0xCC);
  put(Code, Twice,
      {0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
       0xE8, 0x17, 0x00, 0x00, 0x00, // call outside
       0xF2, 0x0F, 0x58, 0xC0,       // addsd xmm0, xmm0
       0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
       0xC3});                       // ret
  const BinaryImage Img = makeImportImage(std::move(Code), {{Twice, "twice"}},
                                          {{Outside, "outside"}});
  EXPECT_EQ(liftLLVMCEntries(Img, {Twice}).find("uint64_t outside("),
            std::string::npos);
  const std::string High = liftEntries(Img, {Twice});
  EXPECT_EQ(High.find("__builtin_trap"), std::string::npos) << High;
  SCOPED_TRACE(High);
  compileAndRun(High + R"(
#define SYMBOL_PREFIX_(prefix) #prefix
#define SYMBOL_PREFIX(prefix) SYMBOL_PREFIX_(prefix)
double nd_test_outside(void)
    __asm__(SYMBOL_PREFIX(__USER_LABEL_PREFIX__) "outside");
double nd_test_outside(void) { return 4.5; }
int main(void) { return twice() == 9 ? 0 : 1; }
)");
}

TEST(SysVCallContract, ARecordsFloatIsAsWideAsItsFunctionComputes) {
  // pair(p, n) returns `{long, float[2]}`, both floats loaded into XMM0, and
  // lone(p, n) `{long, float}`, whose load leaves the upper half zero.  low
  // and after read the first float only; a caller the image does not show
  // may read pair's second one.
  constexpr va_t Pair = Text, Low = Text + 0x10, Lone = Text + 0x30,
                 After = Text + 0x40, Run = Text + 0x60;
  std::vector<uint8_t> Code(0x90, 0xCC);
  put(Code, Pair,
      {0x48, 0x63, 0xC6,                        // movsxd rax, esi
       0xF2, 0x0F, 0x10, 0x07,                  // movsd xmm0, [rdi]
       0xC3});                                  // ret
  put(Code, Low, {0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
                  0xE8, 0xE7, 0xFF, 0xFF, 0xFF, // call pair
                  0x0F, 0x57, 0xC9,             // xorps xmm1, xmm1
                  0xF3, 0x48, 0x0F, 0x2A, 0xC8, // cvtsi2ss xmm1, rax
                  0xF3, 0x0F, 0x58, 0xC1,       // addss xmm0, xmm1
                  0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
                  0xC3});                       // ret
  put(Code, Lone,
      {0x48, 0x63, 0xC6,                          // movsxd rax, esi
       0xF3, 0x0F, 0x10, 0x07,                    // movss xmm0, [rdi]
       0xC3});                                    // ret
  put(Code, After, {0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
                    0xE8, 0xE7, 0xFF, 0xFF, 0xFF, // call lone
                    0x0F, 0x57, 0xC9,             // xorps xmm1, xmm1
                    0xF3, 0x48, 0x0F, 0x2A, 0xC8, // cvtsi2ss xmm1, rax
                    0xF3, 0x0F, 0x58, 0xC1,       // addss xmm0, xmm1
                    0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
                    0xC3});                       // ret
  put(Code, Run,
      {0x53,                         // push rbx
       0x48, 0x89, 0xFB,             // mov rbx, rdi
       0xE8, 0xA7, 0xFF, 0xFF, 0xFF, // call low
       0xF3, 0x0F, 0x2C, 0xC0,       // cvttss2si eax, xmm0
       0x48, 0x89, 0xDF,             // mov rdi, rbx
       0x89, 0xC3,                   // mov ebx, eax
       0xBE, 0x07, 0x00, 0x00, 0x00, // mov esi, 7
       0xE8, 0xC4, 0xFF, 0xFF, 0xFF, // call after
       0xF3, 0x0F, 0x2C, 0xC0,       // cvttss2si eax, xmm0
       0x01, 0xD8,                   // add eax, ebx
       0x5B,                         // pop rbx
       0xC3});                       // ret
  const BinaryImage Img = makeImportImage(std::move(Code),
                                          {{Pair, "pair"},
                                           {Low, "low"},
                                           {Lone, "lone"},
                                           {After, "after"},
                                           {Run, "run"}},
                                          {});
  const std::set<va_t> Entries = {Pair, Low, Lone, After, Run};
  const std::string High = liftEntries(Img, Entries);
  EXPECT_NE(High.find("\nstruct nd_record_r2_u64_d_e pair("), std::string::npos)
      << High;
  EXPECT_NE(High.find("\nstruct nd_record_r2_u64_f_e lone("), std::string::npos)
      << High;
  for (const char *Name : {"low", "after"})
    EXPECT_NE(High.find(std::string("\nfloat ") + Name + "("),
              std::string::npos)
        << Name << "\n"
        << High;
  for (const std::string &Source : {High, liftLLVMCEntries(Img, Entries)}) {
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    SCOPED_TRACE(Source);
    compileAndRun(Source + R"(
int main(void) {
  float values[2] = {2.5f, 64.0f};
  return run((int64_t)(intptr_t)values, 20) == 22 + 9 ? 0 : 1;
}
)");
  }
}

TEST(SysVCallContract, ADoubleCopiedToItsResultRegisterLeavesTheRest) {
  // blend(n, d) adds in XMM1 and copies the register: the lane above the sum
  // is what XMM1 held on entry, which is no part of the double it returns.
  constexpr va_t Blend = Text;
  std::vector<uint8_t> Code(0x10, 0xCC);
  put(Code, Blend,
      {0xF2, 0x48, 0x0F, 0x2A, 0xCF, // cvtsi2sd xmm1, rdi
       0xF2, 0x0F, 0x58, 0xC8,       // addsd xmm1, xmm0
       0x66, 0x0F, 0x28, 0xC1,       // movapd xmm0, xmm1
       0xC3});                       // ret
  const BinaryImage Img =
      makeImportImage(std::move(Code), {{Blend, "blend"}}, {});
  const std::string High = liftEntries(Img, {Blend});
  EXPECT_EQ(High.find("__builtin_trap"), std::string::npos) << High;
  {
    SCOPED_TRACE(High);
    compileAndRun(High + R"(
int main(void) { return blend(5, 2.5) == 7.5 ? 0 : 1; }
)");
  }
  // The LLVM route passes and returns the whole register.
  const std::string Lanes = liftLLVMCEntries(Img, {Blend});
  EXPECT_EQ(Lanes.find("__builtin_trap"), std::string::npos) << Lanes;
  SCOPED_TRACE(Lanes);
  compileAndRun(Lanes + R"(
typedef uint64_t lanes __attribute__((vector_size(16)));
int main(void) {
  union { double d[2]; lanes v; } in = {{2.5, 0}}, out;
  out.v = (lanes)blend(5, in.v);
  return out.d[0] == 7.5 ? 0 : 1;
}
)");
}

TEST(SysVCallContract, ACalleeThatLeavesForUnknownCodeStillReadsItsArguments) {
  // size(db, p): `cmp rsi, [rdi+8]; jae other; mov eax, 0x80; ret; other:
  // mov rax, [rdi+0x18]; mov rdi, rsi; jmp rax`, as sqlite3DbMallocSize
  // reads both its arguments before it jumps to the allocator's routine.
  // What that routine reads is unknown, so size has no summary of its entry
  // reads; it reads RDI and RSI for certain.  note(db, p) calls it with
  // both as they came, and drop(db, p) jumps to note the same way: each
  // passes both on.
  constexpr va_t Size = Text, Note = Text + 0x20, Drop = Text + 0x30;
  const std::vector<uint8_t> Code = {
      0x48, 0x3B, 0x77, 0x08,       // size: cmp rsi, [rdi+8]
      0x73, 0x06,                   // jae other
      0xB8, 0x80, 0x00, 0x00, 0x00, // mov eax, 0x80
      0xC3,                         // ret
      0x48, 0x8B, 0x47, 0x18,       // other: mov rax, [rdi+0x18]
      0x48, 0x89, 0xF7,             // mov rdi, rsi
      0xFF, 0xE0,                   // jmp rax
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0x53,                         // note: push rbx
      0x48, 0x89, 0xFB,             // mov rbx, rdi
      0xE8, 0xD7, 0xFF, 0xFF, 0xFF, // call size
      0x01, 0x43, 0x10,             // add [rbx+16], eax
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0x48, 0x85, 0xFF, // drop: test rdi, rdi
      0x74, 0x02,                   // je done
      0xEB, 0xE9,                   // jmp note
      0xC3};                        // done: ret
  const BinaryImage Img = makeImportImage(
      Code, {{Size, "size"}, {Note, "note"}, {Drop, "drop"}}, {});
  const std::string Source = liftEntries(Img, {Size, Note, Drop});
  const std::string Dropping = body(Source, "drop");
  ASSERT_FALSE(Dropping.empty()) << Source;
  EXPECT_NE(Dropping.find("arg1"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  SCOPED_TRACE(Source);
  compileAndRun(Source + R"(
static uint64_t seven(void *p) { return p ? 7 : 0; }
int main(void) {
  struct {
    int64_t first;
    uint64_t limit;
    int32_t count;
    int32_t pad;
    void *measure;
  } db = {0, 100, 0, 0, (void *)seven};
  drop(0, 0);
  drop(&db, 5);
  if (db.count != 0x80)
    return 1;
  drop(&db, 200);
  return db.count == 0x87 ? 0 : 2;
}
)");
}

TEST(SysVCallContract,
     AnIntegerItsCallersReadIsTheResultBesideAReloadedDouble) {
  // classify(i, r) returns what is_odd(i) returned where that is not zero,
  // and otherwise -1 or 2 by how i compares with r, which it reloads into
  // XMM0 to convert: as sqlite3IntFloatCompare does.  At its one `ret` the
  // integer register merges a call's result, which a branch tested, with
  // two constants, and the vector register a double the body read: the
  // body alone reads as returning the double.  order(i, r) tests EAX after
  // the call and nothing reads XMM0, so the integer is the result.
  constexpr va_t IsOdd = Text, Classify = Text + 0x10, Order = Text + 0x50;
  const std::vector<uint8_t> Code = {
      0x89, 0xF8,       // is_odd: mov eax, edi
      0x83, 0xE0, 0x01, // and eax, 1
      0xC3,             // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                               // classify: push rbx
      0x48, 0x83, 0xEC, 0x10,             // sub rsp, 16
      0xF2, 0x0F, 0x11, 0x44, 0x24, 0x08, // movsd [rsp+8], xmm0
      0x48, 0x89, 0xFB,                   // mov rbx, rdi
      0xE8, 0xDD, 0xFF, 0xFF, 0xFF,       // call is_odd
      0x85, 0xC0,                         // test eax, eax
      0x75, 0x1A,                         // jne done
      0xF2, 0x0F, 0x10, 0x44, 0x24, 0x08, // movsd xmm0, [rsp+8]
      0xF2, 0x48, 0x0F, 0x2C, 0xD0,       // cvttsd2si rdx, xmm0
      0xB8, 0xFF, 0xFF, 0xFF, 0xFF,       // mov eax, -1
      0x48, 0x39, 0xD3,                   // cmp rbx, rdx
      0x7C, 0x05,                         // jl done
      0xB8, 0x02, 0x00, 0x00, 0x00,       // mov eax, 2
      0x48, 0x83, 0xC4, 0x10,             // done: add rsp, 16
      0x5B,                               // pop rbx
      0xC3,                               // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x83, 0xEC, 0x08,                               // order: sub rsp, 8
      0xE8, 0xB7, 0xFF, 0xFF, 0xFF,                         // call classify
      0x85, 0xC0,                                           // test eax, eax
      0x0F, 0x9F, 0xC0,                                     // setg al
      0x0F, 0xB6, 0xC0,                                     // movzx eax, al
      0x48, 0x83, 0xC4, 0x08,                               // add rsp, 8
      0xC3};                                                // ret
  const BinaryImage Img = makeImportImage(
      Code, {{IsOdd, "is_odd"}, {Classify, "classify"}, {Order, "order"}}, {});
  const std::string Source = liftEntries(Img, {IsOdd, Classify, Order});
  EXPECT_EQ(Source.find("\ndouble classify("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  SCOPED_TRACE(Source);
  compileAndRun(Source + R"(
int main(void) {
  /* odd: is_odd's 1; even below r: -1; even at or above r: 2 */
  return order(3, 9.0) == 1 && order(4, 9.0) == 0 && order(10, 9.0) == 1 ? 0
                                                                         : 1;
}
)");
}

TEST(SysVCallContract, AFloatReadThroughAWrapperKeepsItsFunctionFloat) {
  // pair leaves n + 1 in RAX and 2x in XMM0.  count tests the integer;
  // pass only jumps to pair, handing back what it leaves; twice reads the
  // double after calling pass.  That read is one of pair's double, so pair
  // returns the record of the two, and count finds its integer there.
  constexpr va_t Pair = Text, Count = Text + 0x10, Pass = Text + 0x30,
                 Twice = Text + 0x40;
  const std::vector<uint8_t> Code = {
      0x48, 0x8D, 0x47, 0x01,                   // pair: lea rax, [rdi+1]
      0xF2, 0x0F, 0x58, 0xC0,                   // addsd xmm0, xmm0
      0xC3,                                     // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x83, 0xEC, 0x08,                   // count: sub rsp, 8
      0xE8, 0xE7, 0xFF, 0xFF, 0xFF,             // call pair
      0x48, 0x85, 0xC0,                         // test rax, rax
      0x0F, 0x95, 0xC0,                         // setne al
      0x0F, 0xB6, 0xC0,                         // movzx eax, al
      0x48, 0x83, 0xC4, 0x08,                   // add rsp, 8
      0xC3,                                     // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0xEB, 0xCE,                                           // pass: jmp pair
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,             // padding
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,             // padding
      0x48, 0x83, 0xEC, 0x08,                               // twice: sub rsp, 8
      0xE8, 0xE7, 0xFF, 0xFF, 0xFF,                         // call pass
      0xF2, 0x48, 0x0F, 0x2C, 0xC0, // cvttsd2si rax, xmm0
      0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
      0xC3};                        // ret
  const BinaryImage Img = makeImportImage(
      Code,
      {{Pair, "pair"}, {Count, "count"}, {Pass, "pass"}, {Twice, "twice"}}, {});
  const std::string Source = liftEntries(Img, {Pair, Count, Pass, Twice});
  EXPECT_NE(Source.find("\nstruct nd_record_r2_u64_d_e pair("),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("\ndouble pass("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  SCOPED_TRACE(Source);
  compileAndRun(Source + R"(
int main(void) {
  if (count(3, 2.75) != 1 || count(-1, 2.75) != 0)
    return 1;
  return twice(3, 2.75) == 5 ? 0 : 2;
}
)");
}

TEST(SysVCallContract, AFloatALoadOrAMoveLeavesIsTheResultItsCallersRead) {
  // value(p, flag) loads *p into XMM0, then EAX takes the 1 it stores
  // through flag, as lua_tonumberx does; check(p) hands value's double back
  // after reloading the flag into EAX, as luaL_checknumber does; twice(p)
  // reads check's double.  bits(kind, payload) masks the kind into EAX,
  // then moves the payload's bits into XMM0, as jq's jv_number_value does,
  // and flips their sign by a mask where the kind is negative; half reads
  // them.  No floating operation makes a value: the callers'
  // reads show the doubles, and neither caller reads the integer.
  constexpr va_t Value = Text, Check = Text + 0x20, Twice = Text + 0x40,
                 Bits = Text + 0x60, Half = Text + 0x80;
  const std::vector<uint8_t> Code = {
      0xF2, 0x0F, 0x10, 0x07,       // value: movsd xmm0, [rdi]
      0xB8, 0x01, 0x00, 0x00, 0x00, // mov eax, 1
      0x89, 0x06,                   // mov [rsi], eax
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x83, 0xEC, 0x18,       // check: sub rsp, 24
      0x48, 0x8D, 0x74, 0x24, 0x0C, // lea rsi, [rsp+12]
      0xE8, 0xD2, 0xFF, 0xFF, 0xFF, // call value
      0x8B, 0x44, 0x24, 0x0C,       // mov eax, [rsp+12]
      0x48, 0x83, 0xC4, 0x18,       // add rsp, 24
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x83, 0xEC, 0x08,                               // twice: sub rsp, 8
      0xE8, 0xD7, 0xFF, 0xFF, 0xFF,                         // call check
      0xF2, 0x0F, 0x58, 0xC0,                               // addsd xmm0, xmm0
      0xF2, 0x0F, 0x2C, 0xC0, // cvttsd2si eax, xmm0
      0x48, 0x83, 0xC4, 0x08, // add rsp, 8
      0xC3,                   // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x89, 0xF8,                   // bits: mov eax, edi
      0x83, 0xE0, 0x0F,             // and eax, 15
      0x66, 0x48, 0x0F, 0x6E, 0xC6, // movq xmm0, rsi
      0x85, 0xFF,                   // test edi, edi
      0x79, 0x0D,                   // jns done
      0x66, 0x0F, 0x76, 0xC9,       // pcmpeqd xmm1, xmm1
      0x66, 0x0F, 0x73, 0xF1, 0x3F, // psllq xmm1, 63
      0x66, 0x0F, 0x57, 0xC1,       // xorpd xmm0, xmm1
      0xC3,                         // done: ret
      0xCC, 0xCC, 0xCC, 0xCC,       // padding
      0x48, 0x83, 0xEC, 0x08,       // half: sub rsp, 8
      0xE8, 0xD7, 0xFF, 0xFF, 0xFF, // call bits
      0xF2, 0x0F, 0x2C, 0xC0,       // cvttsd2si eax, xmm0
      0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
      0xC3};                        // ret
  const BinaryImage Img = makeImportImage(Code,
                                          {{Value, "value"},
                                           {Check, "check"},
                                           {Twice, "twice"},
                                           {Bits, "bits"},
                                           {Half, "half"}},
                                          {});
  const std::string Source =
      liftEntries(Img, {Value, Check, Twice, Bits, Half});
  EXPECT_NE(Source.find("\ndouble value("), std::string::npos) << Source;
  EXPECT_NE(Source.find("\ndouble check("), std::string::npos) << Source;
  EXPECT_NE(Source.find("\ndouble bits("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  SCOPED_TRACE(Source);
  compileAndRun(Source + R"(
int main(void) {
  double d = 2.75, h = 7.5;
  long long payload;
  __builtin_memcpy(&payload, &h, sizeof payload);
  return twice((int64_t)(intptr_t)&d) == 5 && half(4, payload) == 7 &&
                 half(-4, payload) == -7
             ? 0
             : 1;
}
)");
}

TEST(SysVCallContract, AFloatLoadStaysNoResultWhereCallersShowOtherwise) {
  // pair loads *p into XMM0 and sets EAX to 1: ireader tests the integer,
  // freader reads the double.  mixed loads *p and sets EAX, but where q is
  // 0 it returns after calling ext, an import that leaves XMM0 as it likes;
  // helper, which calls ext and returns 3, holds what ext left too.  inner
  // loads *p and sets EAX; outer only jumps to it, so reader, which tests
  // outer's EAX, reads inner's integer, though xreader reads its double.  None
  // of them returns a double.
  constexpr va_t Pair = Text, IReader = Text + 0x10, FReader = Text + 0x30,
                 Helper = Text + 0x50, Mixed = Text + 0x70,
                 UseMixed = Text + 0x90, Inner = Text + 0xB0,
                 Outer = Text + 0xC0, Reader = Text + 0xD0,
                 XReader = Text + 0xF0, Ext = Text + 0x110;
  const std::vector<uint8_t> Code = {
      0xF2, 0x0F, 0x10, 0x07,             // pair: movsd xmm0, [rdi]
      0xB8, 0x01, 0x00, 0x00, 0x00,       // mov eax, 1
      0xC3,                               // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x83, 0xEC, 0x08,             // ireader: sub rsp, 8
      0xE8, 0xE7, 0xFF, 0xFF, 0xFF,       // call pair
      0x85, 0xC0,                         // test eax, eax
      0x0F, 0x95, 0xC0,                   // setne al
      0x0F, 0xB6, 0xC0,                   // movzx eax, al
      0x48, 0x83, 0xC4, 0x08,             // add rsp, 8
      0xC3,                               // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x83, 0xEC, 0x08,       // freader: sub rsp, 8
      0xE8, 0xC7, 0xFF, 0xFF, 0xFF, // call pair
      0xF2, 0x0F, 0x2C, 0xC0,       // cvttsd2si eax, xmm0
      0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC,       // padding
      0x48, 0x83, 0xEC, 0x08,       // helper: sub rsp, 8
      0xE8, 0xB7, 0x00, 0x00, 0x00, // call ext
      0xB8, 0x03, 0x00, 0x00, 0x00, // mov eax, 3
      0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC,             // padding
      0xF2, 0x0F, 0x10, 0x07,       // mixed: movsd xmm0, [rdi]
      0xB8, 0x01, 0x00, 0x00, 0x00, // mov eax, 1
      0x48, 0x85, 0xF6,             // test rsi, rsi
      0x74, 0x01,                   // je call_ext
      0xC3,                         // ret
      0x48, 0x83, 0xEC, 0x08,       // call_ext: sub rsp, 8
      0xE8, 0x88, 0x00, 0x00, 0x00, // call ext
      0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC,             // padding
      0x48, 0x83, 0xEC, 0x08,       // use_mixed: sub rsp, 8
      0xE8, 0xD7, 0xFF, 0xFF, 0xFF, // call mixed
      0xF2, 0x0F, 0x2C, 0xC0,       // cvttsd2si eax, xmm0
      0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC,             // padding
      0xF2, 0x0F, 0x10, 0x07,             // inner: movsd xmm0, [rdi]
      0xB8, 0x01, 0x00, 0x00, 0x00,       // mov eax, 1
      0xC3,                               // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0xEB, 0xEE,                         // outer: jmp inner
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC,       // padding
      0x48, 0x83, 0xEC, 0x08,       // reader: sub rsp, 8
      0xE8, 0xE7, 0xFF, 0xFF, 0xFF, // call outer
      0x85, 0xC0,                   // test eax, eax
      0x0F, 0x95, 0xC0,             // setne al
      0x0F, 0xB6, 0xC0,             // movzx eax, al
      0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x83, 0xEC, 0x08,       // xreader: sub rsp, 8
      0xE8, 0xB7, 0xFF, 0xFF, 0xFF, // call inner
      0xF2, 0x0F, 0x2C, 0xC0,       // cvttsd2si eax, xmm0
      0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC,              // padding
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC}; // ext's stub
  const BinaryImage Img = makeImportImage(Code,
                                          {{Pair, "pair"},
                                           {IReader, "ireader"},
                                           {FReader, "freader"},
                                           {Helper, "helper"},
                                           {Mixed, "mixed"},
                                           {UseMixed, "use_mixed"},
                                           {Inner, "inner"},
                                           {Outer, "outer"},
                                           {Reader, "reader"},
                                           {XReader, "xreader"}},
                                          {{Ext, "ext"}});
  const std::string Source =
      liftEntries(Img, {Pair, IReader, FReader, Helper, Mixed, UseMixed, Inner,
                        Outer, Reader, XReader});
  EXPECT_EQ(Source.find("\ndouble pair("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("\ndouble helper("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("\ndouble mixed("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("\ndouble inner("), std::string::npos) << Source;
}

TEST(SysVCallContract, AnAlignmentPushReadsNoArgumentItsSlotHides) {
  // aligned pushes R8 to keep its stack aligned for the call and drops the
  // slot after it, as GCC does: nothing reads the slot, so R8 is no
  // parameter, and neither are RSI..RCX, which only R8's position made ones.
  // popped pops it back into R8 just before it returns, where nothing reads
  // it, so R8 is none of its parameters either.  Each other function's slot
  // may be read, so R8 stays its parameter: escaped hands its address to
  // sink, stored writes
  // it through RDI, xchged swaps it into memory, chained passes it to viar10
  // in R10 and returned returns it; stacked and ordered call seven, which
  // reads the slot as its first stack argument.  ordered pushes on its
  // longer path, so a single pass over its blocks runs the call before it
  // meets the push.  merged pushes at one of two depths, the second met
  // later, and reads the slot the deeper push fills; joined calls seven at
  // either of two depths, from one of which the slot is seven's argument.
  constexpr va_t Helper = Text, Seven = Text + 0x10, Sink = Text + 0x20,
                 Aligned = Text + 0x30, Popped = Text + 0x40,
                 Escaped = Text + 0x50, Stacked = Text + 0x70,
                 Stored = Text + 0x80, ViaR10 = Text + 0x90,
                 Chained = Text + 0xA0, Ordered = Text + 0xC0,
                 Merged = Text + 0xE0, Joined = Text + 0x110,
                 Returned = Text + 0x130, Xchged = Text + 0x140;
  const std::vector<uint8_t> Code = {
      0x89, 0xF8, // helper: mov eax,edi
      0xC3,       // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC,                         // padding
      0x48, 0x8B, 0x44, 0x24, 0x08, // seven: mov rax,[rsp+0x8]
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x8B, 0x07, // sink: mov rax,[rdi]
      0xC3,             // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC,                               // padding
      0x41, 0x50,                         // aligned: push r8
      0xE8, 0xC9, 0xFF, 0xFF, 0xFF,       // call helper
      0x48, 0x83, 0xC4, 0x08,             // add rsp,0x8
      0xC3,                               // ret
      0xCC, 0xCC, 0xCC, 0xCC,             // padding
      0x41, 0x50,                         // popped: push r8
      0xE8, 0xB9, 0xFF, 0xFF, 0xFF,       // call helper
      0x41, 0x58,                         // pop r8
      0xC3,                               // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x41, 0x50,                         // escaped: push r8
      0x48, 0x89, 0xE7,                   // mov rdi,rsp
      0xE8, 0xC6, 0xFF, 0xFF, 0xFF,       // call sink
      0x48, 0x83, 0xC4, 0x08,             // add rsp,0x8
      0xC3,                               // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x41, 0x50,                   // stacked: push r8
      0xE8, 0x99, 0xFF, 0xFF, 0xFF, // call seven
      0x48, 0x83, 0xC4, 0x08,       // add rsp,0x8
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC,       // padding
      0x41, 0x50,                   // stored: push r8
      0x48, 0x89, 0x27,             // mov [rdi],rsp
      0xE8, 0x76, 0xFF, 0xFF, 0xFF, // call helper
      0x48, 0x83, 0xC4, 0x08,       // add rsp,0x8
      0xC3,                         // ret
      0xCC,                         // padding
      0x49, 0x8B, 0x02,             // viar10: mov rax,[r10]
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC,                         // padding
      0x41, 0x50,                   // chained: push r8
      0x49, 0x89, 0xE2,             // mov r10,rsp
      0xE8, 0xE6, 0xFF, 0xFF, 0xFF, // call viar10
      0x48, 0x83, 0xC4, 0x08,       // add rsp,0x8
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x85, 0xFF,                   // ordered: test edi,edi
      0x74, 0x0C,                   // je ordered+0x10
      0xEB, 0x14,                   // jmp ordered+0x1a
      0xE8, 0x45, 0xFF, 0xFF, 0xFF, // call seven
      0x48, 0x83, 0xC4, 0x08,       // add rsp,0x8
      0xC3,                         // ret
      0x48, 0x83, 0xEC, 0x08,       // sub rsp,0x8
      0xEB, 0xF0,                   // jmp ordered+0x6
      0x41, 0x50,                   // push r8
      0xEB, 0xEC,                   // jmp ordered+0x6
      0xEB, 0xFA,                   // jmp ordered+0x16
      0xCC, 0xCC, 0xCC, 0xCC,       // padding
      0x55,                         // merged: push rbp
      0x48, 0x89, 0xE5,             // mov rbp,rsp
      0x85, 0xFF,                   // test edi,edi
      0x74, 0x03,                   // je merged+0xb
      0x53,                         // push rbx
      0xEB, 0x0B,                   // jmp merged+0x16
      0x41, 0x50,                   // push r8
      0x48, 0x8B, 0x45, 0xF0,       // mov rax,[rbp-0x10]
      0x48, 0x89, 0xEC,             // mov rsp,rbp
      0x5D,                         // pop rbp
      0xC3,                         // ret
      0xEB, 0x00,                   // jmp merged+0x18
      0xEB, 0xF1,                   // jmp merged+0xb
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x55,                                     // joined: push rbp
      0x48, 0x89, 0xE5,                         // mov rbp,rsp
      0x41, 0x50,                               // push r8
      0x85, 0xFF,                               // test edi,edi
      0x74, 0x03,                               // je joined+0xd
      0x53,                                     // push rbx
      0xEB, 0x0A,                               // jmp joined+0x17
      0xE8, 0xEE, 0xFE, 0xFF, 0xFF,             // call seven
      0x48, 0x89, 0xEC,                         // mov rsp,rbp
      0x5D,                                     // pop rbp
      0xC3,                                     // ret
      0xEB, 0xF4,                               // jmp joined+0xd
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x41, 0x50,                               // returned: push r8
      0x48, 0x89, 0xE0,                         // mov rax,rsp
      0x48, 0x83, 0xC4, 0x08,                   // add rsp,0x8
      0xC3,                                     // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,       // padding
      0x41, 0x50,                               // xchged: push r8
      0x48, 0x89, 0xE0,                         // mov rax,rsp
      0x48, 0x87, 0x07,                         // xchg [rdi],rax
      0xE8, 0xB3, 0xFE, 0xFF, 0xFF,             // call helper
      0x48, 0x83, 0xC4, 0x08,                   // add rsp,0x8
      0xC3                                      // ret
  };
  const BinaryImage Img = makeImportImage(Code,
                                          {{Helper, "helper"},
                                           {Seven, "seven"},
                                           {Sink, "sink"},
                                           {Aligned, "aligned"},
                                           {Popped, "popped"},
                                           {Escaped, "escaped"},
                                           {Stacked, "stacked"},
                                           {Stored, "stored"},
                                           {ViaR10, "viar10"},
                                           {Chained, "chained"},
                                           {Ordered, "ordered"},
                                           {Merged, "merged"},
                                           {Joined, "joined"},
                                           {Returned, "returned"},
                                           {Xchged, "xchged"}},
                                          {});
  const std::string Source = liftEntries(
      Img, {Helper, Seven, Sink, Aligned, Popped, Escaped, Stacked, Stored,
            ViaR10, Chained, Ordered, Merged, Joined, Returned, Xchged});
  // An unread alignment push should keep only the argument of helper.
  // In contrast, an observed R8 stays the fifth argument even if the
  // function does not read the preceding four.
  EXPECT_EQ(declaredParameters(Source, "aligned"), 1u) << Source;
  EXPECT_EQ(declaredParameters(Source, "popped"), 1u) << Source;
  EXPECT_EQ(declaredParameters(Source, "escaped"), 5u) << Source;
  EXPECT_EQ(declaredParameters(Source, "stacked"), 5u) << Source;
  EXPECT_EQ(declaredParameters(Source, "stored"), 5u) << Source;
  EXPECT_EQ(declaredParameters(Source, "chained"), 5u) << Source;
  EXPECT_EQ(declaredParameters(Source, "ordered"), 5u) << Source;
  EXPECT_EQ(declaredParameters(Source, "merged"), 5u) << Source;
  EXPECT_EQ(declaredParameters(Source, "joined"), 5u) << Source;
  EXPECT_EQ(declaredParameters(Source, "returned"), 5u) << Source;
  EXPECT_EQ(declaredParameters(Source, "xchged"), 5u) << Source;
  compileAndRun(liftEntries(Img, {Seven, Sink, Escaped, Stacked}) + R"(
int main(void) {
  return escaped(1, 2, 3, 4, 53) != 53 || stacked(5, 6, 7, 8, 97) != 97;
}
)");
}

TEST(SysVCallContract, AnAlignmentSlotPoppedBeforeReturningReadsNothing) {
  // save(ls, c) pushes RDX to align its call to helper and pops the slot
  // into RAX before it returns, as GCC does where it returns no value (lua's
  // `save`): the popped value goes nowhere, so save neither returns RDX nor
  // takes it.  outer(ls, c) calls save between a push of RCX and a pop of
  // that slot into RDX, and takes only what it passes on.
  constexpr va_t Helper = Text, Save = Text + 0x10, Outer = Text + 0x20;
  std::vector<uint8_t> Code(0x30, 0xCC);
  put(Code, Helper, {0x89, 0xF8, 0xC3}); // mov eax, edi; ret
  // push rdx; mov [rdi], esi; call helper; pop rax; ret.
  std::vector<uint8_t> S = {0x52, 0x89, 0x37, 0xE8};
  for (uint8_t B : rel32(Save + 0x08, Helper))
    S.push_back(B);
  S.insert(S.end(), {0x58, 0xC3});
  put(Code, Save, S);
  // push rcx; call save; pop rdx; ret.
  std::vector<uint8_t> O = {0x51, 0xE8};
  for (uint8_t B : rel32(Outer + 0x06, Save))
    O.push_back(B);
  O.insert(O.end(), {0x5A, 0xC3});
  put(Code, Outer, O);
  const BinaryImage Img = makeImportImage(
      Code, {{Helper, "helper"}, {Save, "save"}, {Outer, "outer"}}, {});
  const std::string Source = liftEntries(Img, {Helper, Save, Outer});
  EXPECT_EQ(declaredParameters(Source, "save"), 2u) << Source;
  EXPECT_EQ(declaredParameters(Source, "outer"), 2u) << Source;
}

TEST(SysVCallContract, AJumpCanPassOnARegisterPoppedAfterACall) {
  constexpr va_t Inc = Text, One = Text + 0x10, Two = Text + 0x20,
                 Four = Text + 0x30, Align = Text + 0x40, Same = Text + 0x50,
                 Other = Text + 0x60;
  std::vector<uint8_t> Code(0x70, 0xcc);
  put(Code, Inc, {0x8d, 0x47, 1, 0xc3});     // eax = edi + 1
  put(Code, One, {0x8d, 0x47, 3, 0xc3});     // eax = edi + 3
  put(Code, Two, {0x8d, 0x04, 0x37, 0xc3});  // eax = edi + esi
  put(Code, Four, {0x8d, 0x04, 0x0f, 0xc3}); // eax = edi + ecx
  auto Wrapper = [&](va_t At, uint8_t Pop, va_t Target) {
    std::vector<uint8_t> Body{0x51, 0xe8}; // push rcx, call inc
    for (uint8_t B : rel32(At + 6, Inc))
      Body.push_back(B);
    Body.insert(Body.end(), {0x89, 0xc7, Pop, 0xe9}); // mov edi, eax, pop, jmp
    for (uint8_t B : rel32(At + 14, Target))
      Body.push_back(B);
    put(Code, At, Body);
  };
  Wrapper(Align, 0x59, One); // RCX used only for alignment
  Wrapper(Same, 0x59, Four); // RCX is passed to the last routine
  Wrapper(Other, 0x5e, Two); // the saved RCX is passed in RSI
  const auto Img = makeImportImage(Code,
                                   {{Inc, "increment"},
                                    {One, "one_arg"},
                                    {Two, "two_args"},
                                    {Four, "four_args"},
                                    {Align, "align_only"},
                                    {Same, "pass_saved"},
                                    {Other, "pass_other"}},
                                   {});
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const auto Source = liftWhole(Img, LLVM);
    ASSERT_EQ(declaredParameters(Source, "align_only"), 1u) << Source;
    ASSERT_EQ(declaredParameters(Source, "pass_saved"), 4u) << Source;
    ASSERT_EQ(declaredParameters(Source, "pass_other"), 4u) << Source;
    ASSERT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    compileAndRun(Source + R"(
int main(void) {
  if (align_only(11) != 15) return 1;
  if (pass_saved(11, 7, 3, 23) != 35) return 2;
  if (pass_other(11, 7, 3, 23) != 35) return 3;
  return 0;
}
)");
  }
}

TEST(SysVCallContract, APartialWriteLeavesOtherBytesOfAPoppedArgument) {
  constexpr va_t Low = Text, High = Text + 0x10, Half = Text + 0x20,
                 Byte = Text + 0x30, Dword = Text + 0x40;
  std::vector<uint8_t> Code(0x50, 0xcc);
  // push rcx, pop rdx. A later read of RDX still sees whatever part of
  // RCX the write to DL, DH or DX did not replace.
  put(Code, Low, {0x51, 0x5a, 0xb2, 35, 0x48, 0x89, 0xd0, 0xc3});
  put(Code, High, {0x51, 0x5a, 0xb6, 35, 0x48, 0x89, 0xd0, 0xc3});
  put(Code, Half, {0x51, 0x5a, 0x66, 0xba, 35, 0, 0x48, 0x89, 0xd0, 0xc3});
  // movzx eax, dl reads only the new byte. A write to EDX replaces all
  // eight bytes of RDX, including the four it clears.
  put(Code, Byte, {0x51, 0x5a, 0xb2, 35, 0x0f, 0xb6, 0xc2, 0xc3});
  put(Code, Dword, {0x51, 0x5a, 0xba, 35, 0, 0, 0, 0x48, 0x89, 0xd0, 0xc3});
  const BinaryImage Img = makeImportImage(Code,
                                          {{Low, "replace_low"},
                                           {High, "replace_high"},
                                           {Half, "replace_half"},
                                           {Byte, "new_byte"},
                                           {Dword, "new_word"}},
                                          {});
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const std::string Source = liftWhole(Img, LLVM);
    ASSERT_EQ(declaredParameters(Source, "replace_low"), 4u) << Source;
    ASSERT_EQ(declaredParameters(Source, "replace_high"), 4u) << Source;
    ASSERT_EQ(declaredParameters(Source, "replace_half"), 4u) << Source;
    ASSERT_EQ(declaredParameters(Source, "new_byte"), 0u) << Source;
    ASSERT_EQ(declaredParameters(Source, "new_word"), 0u) << Source;
    ASSERT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    compileAndRun(Source + R"(
int main(void) {
  const uint64_t value = 0x123456789abcdef0ULL;
  if (replace_low(0, 0, 0, value) != 0x123456789abcde23ULL) return 1;
  if (replace_high(0, 0, 0, value) != 0x123456789abc23f0ULL) return 2;
  if (replace_half(0, 0, 0, value) != 0x123456789abc0023ULL) return 3;
  return new_byte() != 35 || new_word() != 35;
}
)");
  }
}

TEST(SysVCallContract, APushedArgumentReachesOnlyAnImportThatMayReadIt) {
  // pushkill pushes R8 to align its call to kill, whose prototype fixes
  // two register arguments and no stack ones: R8 is no parameter.
  // pushprintf pushes R8, sets every argument register, and calls printf
  // with the slot as its eighth argument; a variadic import reads as many as
  // its caller passes, which no count bounds, so R8 stays a parameter.
  constexpr va_t PushKill = Text, PushPrintf = Text + 0x10, Kill = Text + 0x40,
                 Printf = Text + 0x50;
  const std::vector<uint8_t> Code = {
      0x41, 0x50,                   // pushkill: push r8
      0xE8, 0x39, 0x00, 0x00, 0x00, // call kill
      0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC,       // padding
      0x41, 0x50,                   // pushprintf: push r8
      0x31, 0xFF,                   // xor edi, edi
      0x31, 0xF6,                   // xor esi, esi
      0x31, 0xD2,                   // xor edx, edx
      0x31, 0xC9,                   // xor ecx, ecx
      0x45, 0x31, 0xC0,             // xor r8d, r8d
      0x45, 0x31, 0xC9,             // xor r9d, r9d
      0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
      0xE8, 0x27, 0x00, 0x00, 0x00, // call printf
      0x48, 0x83, 0xC4, 0x10,       // add rsp, 16
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // kill's stub (makeImportImage)
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC // printf's stub (makeImportImage)
  };
  const BinaryImage Img = makeImportImage(
      Code, {{PushKill, "pushkill"}, {PushPrintf, "pushprintf"}},
      {{Kill, "kill"}, {Printf, "printf"}});
  const std::string Source = liftEntries(Img, {PushKill, PushPrintf});
  EXPECT_EQ(declaredParameters(Source, "pushkill"), 2u) << Source;
  EXPECT_EQ(declaredParameters(Source, "pushprintf"), 5u) << Source;
}

TEST(SysVCallContract, AnAndReadsNoByteItsOtherOperandMasks) {
  // masked writes DL with `sete`, then ANDs EDX into EAX, which `xor` and
  // `sete al` leave 0 or 1: EDX's upper bytes as entered reach no result,
  // so RDX is no parameter, and caller, which jumps to masked, passes
  // nothing in it.  constmask masks EDX with the constant 1.  RDX stays a
  // parameter where EAX holds EDI over the zero `xor` gave it (unmasked),
  // where the operation is an OR (ored), and where the mask keeps DH
  // (gapped: 0xff00).  entrymask masks EDI as it came, which its definition
  // types whole: callmask still passes the 0x1234 it sets.  wordmask keeps
  // DH as it came, which `sete dl` did not write: callword still passes the
  // whole 0x12345678.
  constexpr va_t Masked = Text, ConstMask = Text + 0x20, Unmasked = Text + 0x30,
                 Ored = Text + 0x40, Gapped = Text + 0x60, Caller = Text + 0x70,
                 EntryMask = Text + 0x80, CallMask = Text + 0x90,
                 WordMask = Text + 0xA0, CallWord = Text + 0xB0;
  const std::vector<uint8_t> Code = {
      0x48, 0x39, 0xFE, // masked: cmp rsi,rdi
      0x0F, 0x94, 0xC2, // sete dl
      0x31, 0xC0,       // xor eax,eax
      0x83, 0xFF, 0x0F, // cmp edi,0xf
      0x0F, 0x94, 0xC0, // sete al
      0x21, 0xD0,       // and eax,edx
      0xC3,             // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x39, 0xFE,             // constmask: cmp rsi,rdi
      0x0F, 0x94, 0xC2,             // sete dl
      0x83, 0xE2, 0x01,             // and edx,0x1
      0x89, 0xD0,                   // mov eax,edx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC,       // padding
      0x48, 0x39, 0xFE,             // unmasked: cmp rsi,rdi
      0x0F, 0x94, 0xC2,             // sete dl
      0x31, 0xC0,                   // xor eax,eax
      0x89, 0xF8,                   // mov eax,edi
      0x21, 0xD0,                   // and eax,edx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC,             // padding
      0x48, 0x39, 0xFE,             // ored: cmp rsi,rdi
      0x0F, 0x94, 0xC2,             // sete dl
      0x31, 0xC0,                   // xor eax,eax
      0x83, 0xFF, 0x0F,             // cmp edi,0xf
      0x0F, 0x94, 0xC0,             // sete al
      0x09, 0xD0,                   // or eax,edx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x39, 0xFE,             // gapped: cmp rsi,rdi
      0x0F, 0x94, 0xC2,             // sete dl
      0xB8, 0x00, 0xFF, 0x00, 0x00, // mov eax,0xff00
      0x21, 0xD0,                   // and eax,edx
      0xC3,                         // ret
      0xCC, 0xCC,                   // padding
      0xBE, 0x02, 0x00, 0x00, 0x00, // caller: mov esi,0x2
      0xBF, 0x0F, 0x00, 0x00, 0x00, // mov edi,0xf
      0xEB, 0x84,                   // jmp masked
      0xCC, 0xCC, 0xCC, 0xCC,       // padding
      0x83, 0xE7, 0x0F,             // entrymask: and edi,0xf
      0x89, 0xF8,                   // mov eax,edi
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0xBF, 0x34, 0x12, 0x00, 0x00, // callmask: mov edi,0x1234
      0xEB, 0xE9,                   // jmp entrymask
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x39, 0xFE,                   // wordmask: cmp rsi,rdi
      0x0F, 0x94, 0xC2,                   // sete dl
      0x81, 0xE2, 0xFF, 0xFF, 0x00, 0x00, // and edx,0xffff
      0x89, 0xD0,                         // mov eax,edx
      0xC3,                               // ret
      0xCC,                               // padding
      0xBA, 0x78, 0x56, 0x34, 0x12,       // callword: mov edx,0x12345678
      0xEB, 0xE9                          // jmp wordmask
  };
  const BinaryImage Img = makeImportImage(Code,
                                          {{Masked, "masked"},
                                           {ConstMask, "constmask"},
                                           {Unmasked, "unmasked"},
                                           {Ored, "ored"},
                                           {Gapped, "gapped"},
                                           {Caller, "caller"},
                                           {EntryMask, "entrymask"},
                                           {CallMask, "callmask"},
                                           {WordMask, "wordmask"},
                                           {CallWord, "callword"}},
                                          {});
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Masked,   ConstMask, Unmasked,  Ored,
                                   Gapped,   Caller,    EntryMask, CallMask,
                                   WordMask, CallWord};
    Options.LiftMode = LLVM;
    Options.SourceProjection = LLVM;
    auto Result = Pipeline().run(Img, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    CEmitterOptions EmitOptions;
    EmitOptions.TheArch = Img.Arch;
    EmitOptions.Format = Img.Format;
    EmitOptions.Image = &Img;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Out, EmitOptions,
                                           nullptr, &Img)
                     : HighCEmitter().emit(Result.HighFuncs, Out, EmitOptions));
    EXPECT_EQ(declaredParameters(Source, "masked"), 2u) << Source;
    EXPECT_EQ(declaredParameters(Source, "constmask"), 2u) << Source;
    EXPECT_EQ(declaredParameters(Source, "caller"), 0u) << Source;
    EXPECT_EQ(declaredParameters(Source, "unmasked"), 3u) << Source;
    EXPECT_EQ(declaredParameters(Source, "ored"), 3u) << Source;
    EXPECT_EQ(declaredParameters(Source, "gapped"), 3u) << Source;
    // A small tail callee can be inlined even before source emission.
    // Check the complete immediate where the call or its AND consumes it.
    const auto HasInput = [&](va_t Address, va_t Target, uint64_t Value) {
      for (const auto &Func : Result.MedFuncs) {
        if (Func.Entry != Address)
          continue;
        for (const auto &Block : Func.Blocks)
          for (const auto &Op : Block.Ops) {
            if (Op.Dead || Op.NumInputs < 2)
              continue;
            const auto &First = Op.Inputs[0];
            const auto &Last = Op.Inputs[Op.NumInputs - 1];
            if (Op.Opcode == NdOp::CALL && First.isConst() &&
                First.ConstVal == Target && Last.isConst() &&
                Last.ConstVal == Value)
              return true;
            if (Op.Opcode == NdOp::INT_AND && Target == EntryMask &&
                First.isConst() && Last.isConst() &&
                ((First.ConstVal == Value && Last.ConstVal == 15) ||
                 (Last.ConstVal == Value && First.ConstVal == 15)))
              return true;
          }
      }
      return false;
    };
    EXPECT_TRUE(HasInput(CallMask, EntryMask, 0x1234));
    EXPECT_TRUE(HasInput(CallWord, WordMask, 0x12345678));
    EXPECT_EQ(declaredParameters(Source, "callmask"), 0u) << Source;
    EXPECT_EQ(declaredParameters(Source, "callword"), 2u) << Source;
    compileAndRun(Source + R"(
int main(void) {
  if (callmask() != 4 || entrymask(0x123a) != 10)
    return 1;
  if (callword(3, 3) != 0x5601 || callword(3, 5) != 0x5600)
    return 2;
  return masked(15, 15) != 1 || masked(15, 2) != 0 || caller() != 0;
}
)");
    // The bytes masked away leave no trace in the body.
    const std::string Body = body(Source, "masked");
    EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Source;
    EXPECT_EQ(Body.find("unknown"), std::string::npos) << Source;
  }
}

TEST(SysVCallContract, OnlyTheLocalByteOfTheSumAndMoveReachesTheReturn) {
  constexpr va_t Sum = Text, Pick = Text + 0x20, Wide = Text + 0x40;
  std::vector<uint8_t> Code(0x60, 0xCC);
  put(Code, Sum,
      {0x40, 0x88, 0xfa,       // mov dl, dil
       0x8d, 0x72, 5,          // lea esi, [rdx + 5]
       0x40, 0x0f, 0xb6, 0xc6, // movzx eax, sil
       0xc3});
  put(Code, Pick, {0x85, 0xff,             // test edi, edi
                   0x74, 5,                // jz zero
                   0x41, 0xb1, 29,         // mov r9b, 29
                   0xeb, 3,                // jmp copy
                   0x41, 0xb1, 249,        // zero: mov r9b, 249
                   0x44, 0x89, 0xce,       // copy: mov esi, r9d
                   0x40, 0x0f, 0xb6, 0xc6, // movzx eax, sil
                   0xc3});
  put(Code, Wide,
      {0x40, 0x88, 0xfa, // mov dl, dil
       0x8d, 0x72, 5,    // lea esi, [rdx + 5]
       0x89, 0xf0,       // mov eax, esi
       0xc3});
  const BinaryImage Img = makeImportImage(
      Code, {{Sum, "byte_sum"}, {Pick, "pick_byte"}, {Wide, "wide_sum"}}, {});
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const std::string Source = liftWhole(Img, LLVM);
    ASSERT_EQ(declaredParameters(Source, "byte_sum"), 1u) << Source;
    ASSERT_EQ(declaredParameters(Source, "pick_byte"), 1u) << Source;
    ASSERT_EQ(declaredParameters(Source, "wide_sum"), 3u) << Source;
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    compileAndRun(Source + R"(
int main(void) {
  for (unsigned x = 0; x < 256; ++x) {
    if (byte_sum(x) != ((x + 5) & 255)) return 1;
    if (pick_byte(x) != (x ? 29 : 249)) return 2;
    if ((unsigned)wide_sum(x, 0, 0x123456ff) != 0x12345600 + x + 5) return 3;
  }
  return 0;
}
)");
  }
}

TEST(SysVCallContract, AConditionByteCopiedThroughASavedRegister) {
  // SETNE merges its byte with the old high bytes of R9. A copy to EBX
  // followed by a read of BL does not observe those bytes. Returning EBX
  // whole needs them. Skipping the SETNE needs the old low byte instead.
  constexpr va_t Byte = Text, Whole = Text + 0x20, Skip = Text + 0x40;
  std::vector<uint8_t> Code(0x60, 0xCC);
  put(Code, Byte,
      {0x53,                   // push rbx
       0x85, 0xff,             // test edi, edi
       0x41, 0x0f, 0x95, 0xc1, // setne r9b
       0x44, 0x89, 0xcb,       // mov ebx, r9d
       0x0f, 0xb6, 0xc3,       // movzx eax, bl
       0x5b, 0xc3});           // pop rbx, ret
  put(Code, Whole,
      {0x53, 0x85, 0xff, 0x41, 0x0f, 0x95, 0xc1, 0x44, 0x89, 0xcb, 0x89,
       0xd8, // mov eax, ebx
       0x5b, 0xc3});
  put(Code, Skip,
      {0x53, 0x85, 0xff, 0x74, 0x04, // jz copy
       0x41, 0x0f, 0x95, 0xc1, 0x44, 0x89, 0xcb, 0x0f, 0xb6, 0xc3, 0x5b, 0xc3});
  const BinaryImage Img = makeImportImage(
      Code, {{Byte, "flag_byte"}, {Whole, "flag_word"}, {Skip, "old_byte"}},
      {});
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const std::string Source = liftWhole(Img, LLVM);
    ASSERT_EQ(declaredParameters(Source, "flag_byte"), 1u) << Source;
    ASSERT_EQ(declaredParameters(Source, "flag_word"), 6u) << Source;
    ASSERT_EQ(declaredParameters(Source, "old_byte"), 6u) << Source;
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    compileAndRun(Source + R"(
int main(void) {
  for (unsigned x = 0; x < 256; ++x) {
    if (flag_byte(x) != (x != 0)) return 1;
    if ((unsigned)flag_word(x, 0, 0, 0, 0, 0x123456ab) !=
        (0x12345600u | (x != 0))) return 2;
    if (old_byte(x, 0, 0, 0, 0, 0x123456ab) != (x ? 1 : 0xab)) return 3;
  }
  return 0;
}
)");
  }
}

TEST(SysVCallContract, ABitwiseChangeCanExposeTheOtherBytesThroughItsFlags) {
  constexpr va_t Byte = Text, Word = Text + 0x20, Sign = Text + 0x40,
                 Zero = Text + 0x60, Update = Text + 0x80, Read = Text + 0xa0,
                 Join = Text + 0xc0, Test = Text + 0xe0;
  std::vector<uint8_t> Code(0x100, 0xcc);
  // The same OR can be observed through the low byte, the full result or
  // the sign flag. Only the first of these is independent of incoming ECX.
  for (const auto At : {Byte, Word, Sign})
    put(Code, At,
        {0x40, 0x88, 0xf9,                       // mov cl, dil
         0x83, 0xc9, 0x40});                     // or ecx, 64
  put(Code, Byte + 6, {0x0f, 0xb6, 0xc1, 0xc3}); // movzx eax, cl
  put(Code, Word + 6, {0x89, 0xc8, 0xc3});       // mov eax, ecx
  put(Code, Sign + 6,
      {0x0f, 0x98, 0xc0,         // sets al
       0x0f, 0xb6, 0xc0, 0xc3}); // movzx eax, al
  put(Code, Zero,
      {0x40, 0x88, 0xf9,         // mov cl, dil
       0x83, 0xf1, 0x40,         // xor ecx, 64
       0x0f, 0x94, 0xc0,         // sete al
       0x0f, 0xb6, 0xc0, 0xc3}); // movzx eax, al
  // The callee preserves RCX. Only CL is stored after the call.
  put(Code, Update, {0x53, 0x48, 0x89, 0xfb,    // push rbx, mov rbx, rdi
                     0xe8, 0x17, 0,    0,    0, // call read_word
                     0x8a, 0x4b, 8,             // mov cl, [rbx + 8]
                     0x83, 0xc9, 0x40,          // or ecx, 64
                     0x88, 0x4b, 8,             // mov [rbx + 8], cl
                     0x5b, 0xc3});
  put(Code, Read, {0x8b, 7, 0x01, 0xf0, 0xc3}); // eax = [rdi] + esi
  // The reader of CL or SF can be in a common epilogue.
  for (const auto At : {Join, Test})
    put(Code, At,
        {0x85, 0xf6, 0x75, 4,                     // test esi, esi; jne clear
         0xb1, 5, 0xeb, 6,                        // mov cl, 5; jmp done
         0x40, 0x88, 0xf9,                        // clear: mov cl, dil
         0x83, 0xe1, 0xbf});                      // and ecx, -65
  put(Code, Join + 14, {0x0f, 0xb6, 0xc1, 0xc3}); // movzx eax, cl
  put(Code, Test + 14, {0x0f, 0x98, 0xc0, 0x0f, 0xb6, 0xc0, 0xc3}); // sets al
  const BinaryImage Img = makeImportImage(Code,
                                          {{Byte, "mark_byte"},
                                           {Word, "mark_word"},
                                           {Sign, "sign_bit"},
                                           {Zero, "xor_dword_zero"},
                                           {Update, "update_byte"},
                                           {Read, "read_word"},
                                           {Join, "clear_byte"},
                                           {Test, "test_sign"}},
                                          {});
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const std::string Source = liftWhole(Img, LLVM);
    ASSERT_EQ(declaredParameters(Source, "mark_byte"), 1u) << Source;
    ASSERT_EQ(declaredParameters(Source, "mark_word"), 4u) << Source;
    ASSERT_EQ(declaredParameters(Source, "sign_bit"), 4u) << Source;
    ASSERT_EQ(declaredParameters(Source, "xor_dword_zero"), 4u) << Source;
    ASSERT_EQ(declaredParameters(Source, "update_byte"), 2u) << Source;
    ASSERT_EQ(declaredParameters(Source, "clear_byte"), 2u) << Source;
    ASSERT_EQ(declaredParameters(Source, "test_sign"), 4u) << Source;
    ASSERT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    compileAndRun(Source + R"(
int main(void) {
  for (unsigned x = 0; x < 256; ++x) {
    unsigned data[3] = {11, 19, x};
    if (mark_byte(x) != (x | 64)) return 1;
    if ((unsigned)mark_word(x, 0, 0, 0x12345678) !=
        (0x12345600u | x | 64)) return 2;
    if (sign_bit(x, 0, 0, 0) || !sign_bit(x, 0, 0, 0x80000000u)) return 3;
    if (xor_dword_zero(x, 0, 0, 0) != (x == 64) ||
        xor_dword_zero(x, 0, 0, 0x100)) return 4;
    if (update_byte(data, 7) != 18 || data[2] != (x | 64)) return 5;
    if (clear_byte(x, 0) != 5 || clear_byte(x, 1) != (x & ~64u)) return 6;
    if (test_sign(x, 0, 0, 0x80000000u) || test_sign(x, 1, 0, 0) ||
        !test_sign(x, 1, 0, 0x80000000u)) return 7;
  }
  return 0;
}
)");
  }
}

TEST(SysVCallContract, AnAndOfAComparisonReadsNoUnsetByteOfItsOtherOperand) {
  // bodymask and bodyor write CL with `sete` after a call to getpid, which
  // may leave anything in the rest of RCX, then combine ECX with EDX, which
  // `xor` and `sete dl` leave 0 or 1, and store all four bytes.  The AND
  // reads only ECX's lowest bit, so bodymask stores no unknown value; the
  // OR stores RCX's upper bytes, which stay unknown, as does bodyandor's AND
  // with the 0 or 1 ORed with a parameter, any of whose bits may be set.
  // tailmask passes such an AND on to abs, an int, with no unknown byte.
  constexpr va_t BodyMask = Text, BodyOr = Text + 0x40, Getpid = Text + 0x80,
                 BodyAndOr = Text + 0xC0, TailMask = Text + 0x100,
                 Abs = Text + 0x140;
  const std::vector<uint8_t> Code = {
      0x53,                         // bodymask: push rbx
      0x41, 0x54,                   // push r12
      0x48, 0x83, 0xEC, 0x08,       // sub rsp,0x8
      0x89, 0xFB,                   // mov ebx,edi
      0x49, 0x89, 0xF4,             // mov r12,rsi
      0xE8, 0x6F, 0x00, 0x00, 0x00, // call getpid
      0x85, 0xC0,                   // test eax,eax
      0x0F, 0x94, 0xC1,             // sete cl
      0x31, 0xD2,                   // xor edx,edx
      0x80, 0xFB, 0x0A,             // cmp bl,0xa
      0x0F, 0x94, 0xC2,             // sete dl
      0x21, 0xCA,                   // and edx,ecx
      0x41, 0x89, 0x14, 0x24,       // mov DWORD PTR [r12],edx
      0x48, 0x83, 0xC4, 0x08,       // add rsp,0x8
      0x41, 0x5C,                   // pop r12
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                                           // bodyor: push rbx
      0x41, 0x54,                                     // push r12
      0x48, 0x83, 0xEC, 0x08,                         // sub rsp,0x8
      0x89, 0xFB,                                     // mov ebx,edi
      0x49, 0x89, 0xF4,                               // mov r12,rsi
      0xE8, 0x2F, 0x00, 0x00, 0x00,                   // call getpid
      0x85, 0xC0,                                     // test eax,eax
      0x0F, 0x94, 0xC1,                               // sete cl
      0x31, 0xD2,                                     // xor edx,edx
      0x80, 0xFB, 0x0A,                               // cmp bl,0xa
      0x0F, 0x94, 0xC2,                               // sete dl
      0x09, 0xCA,                                     // or edx,ecx
      0x41, 0x89, 0x14, 0x24,                         // mov DWORD PTR [r12],edx
      0x48, 0x83, 0xC4, 0x08,                         // add rsp,0x8
      0x41, 0x5C,                                     // pop r12
      0x5B,                                           // pop rbx
      0xC3,                                           // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC,       // getpid's stub
                                    // (makeImportImage),
                                    // padding
      0x53,                         // bodyandor: push rbx
      0x41, 0x54,                   // push r12
      0x41, 0x55,                   // push r13
      0x89, 0xFB,                   // mov ebx,edi
      0x49, 0x89, 0xF4,             // mov r12,rsi
      0x41, 0x89, 0xD5,             // mov r13d,edx
      0xE8, 0xAE, 0xFF, 0xFF, 0xFF, // call getpid
      0x85, 0xC0,                   // test eax,eax
      0x0F, 0x94, 0xC1,             // sete cl
      0x31, 0xD2,                   // xor edx,edx
      0x80, 0xFB, 0x0A,             // cmp bl,0xa
      0x0F, 0x94, 0xC2,             // sete dl
      0x44, 0x09, 0xEA,             // or edx,r13d
      0x21, 0xCA,                   // and edx,ecx
      0x41, 0x89, 0x14, 0x24,       // mov DWORD PTR [r12],edx
      0x41, 0x5D,                   // pop r13
      0x41, 0x5C,                   // pop r12
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                               // tailmask: push rbx
      0x89, 0xFB,                         // mov ebx,edi
      0xE8, 0x78, 0xFF, 0xFF, 0xFF,       // call getpid
      0x83, 0xFB, 0x01,                   // cmp ebx,0x1
      0x0F, 0x94, 0xC2,                   // sete dl
      0x31, 0xFF,                         // xor edi,edi
      0x85, 0xC0,                         // test eax,eax
      0x40, 0x0F, 0x9F, 0xC7,             // setg dil
      0x21, 0xD7,                         // and edi,edx
      0x5B,                               // pop rbx
      0xEB, 0x25,                         // jmp abs
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC,                              // padding
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC // abs's stub (makeImportImage)
  };
  const BinaryImage Img = makeImportImage(Code,
                                          {{BodyMask, "bodymask"},
                                           {BodyOr, "bodyor"},
                                           {BodyAndOr, "bodyandor"},
                                           {TailMask, "tailmask"}},
                                          {{Getpid, "getpid"}, {Abs, "abs"}});
  const std::string Source =
      liftEntries(Img, {BodyMask, BodyOr, BodyAndOr, TailMask});
  const std::string Masked = body(Source, "bodymask");
  const std::string Ored = body(Source, "bodyor");
  ASSERT_FALSE(Masked.empty()) << Source;
  ASSERT_FALSE(Ored.empty()) << Source;
  EXPECT_EQ(Masked.find("__builtin_trap"), std::string::npos) << Source;
  EXPECT_NE(Ored.find("__builtin_trap"), std::string::npos) << Source;
  EXPECT_NE(body(Source, "bodyandor").find("__builtin_trap"), std::string::npos)
      << Source;
  EXPECT_EQ(body(Source, "tailmask").find("__builtin_trap"), std::string::npos)
      << Source;
}

TEST(SysVCallContract, AnUnknownArgumentItsCalleeNeverReadsPassesZero) {
  // glob_pattern_p is declared as glibc's, `(const char *, int)`, and reads
  // only its pattern, as bash's own does; callglob calls it after getpid,
  // which leaves nothing known in ESI.  The unknown quote flag reaches
  // nothing and passes as zero.  fnmatch reads its flags, which callfn
  // leaves unknown as well: that operand stays the unknown value.
  // callframe passes the RBP it was entered with, which nothing defines, as
  // the flag: that passes as zero too.
  constexpr va_t GlobPatternP = Text, Fnmatch = Text + 0x10,
                 CallGlob = Text + 0x20, CallFn = Text + 0x40,
                 CallFrame = Text + 0x70, Getpid = Text + 0x90;
  const std::vector<uint8_t> Code = {
      0x0F, 0xB6, 0x07, // glob_pattern_p: movzx eax,BYTE PTR [rdi]
      0xC3,             // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, // padding
      0x89, 0xD0, // fnmatch: mov eax,edx
      0x03, 0x07, // add eax,DWORD PTR [rdi]
      0x03, 0x06, // add eax,DWORD PTR [rsi]
      0xC3,       // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                         // callglob: push rbx
      0x48, 0x89, 0xFB,             // mov rbx,rdi
      0xE8, 0x67, 0x00, 0x00, 0x00, // call getpid
      0x48, 0x89, 0xDF,             // mov rdi,rbx
      0xE8, 0xCF, 0xFF, 0xFF, 0xFF, // call glob_pattern_p
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC,             // padding
      0x53,                         // callfn: push rbx
      0x41, 0x54,                   // push r12
      0x48, 0x83, 0xEC, 0x08,       // sub rsp,0x8
      0x48, 0x89, 0xFB,             // mov rbx,rdi
      0x49, 0x89, 0xF4,             // mov r12,rsi
      0xE8, 0x3E, 0x00, 0x00, 0x00, // call getpid
      0x48, 0x89, 0xDF,             // mov rdi,rbx
      0x4C, 0x89, 0xE6,             // mov rsi,r12
      0xE8, 0xB3, 0xFF, 0xFF, 0xFF, // call fnmatch
      0x48, 0x83, 0xC4, 0x08,       // add rsp,0x8
      0x41, 0x5C,                   // pop r12
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC,                         // padding
      0x53,                         // callframe: push rbx
      0x48, 0x89, 0xFB,             // mov rbx,rdi
      0xE8, 0x17, 0x00, 0x00, 0x00, // call getpid
      0x48, 0x89, 0xDF,             // mov rdi,rbx
      0x48, 0x89, 0xEE,             // mov rsi,rbp
      0xE8, 0x7C, 0xFF, 0xFF, 0xFF, // call glob_pattern_p
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC // getpid's stub (makeImportImage)
  };
  const BinaryImage Img = makeImportImage(Code,
                                          {{GlobPatternP, "glob_pattern_p"},
                                           {Fnmatch, "fnmatch"},
                                           {CallGlob, "callglob"},
                                           {CallFn, "callfn"},
                                           {CallFrame, "callframe"}},
                                          {{Getpid, "getpid"}});
  const auto *Header = types::headerLibrary(types::HeaderLibrary::LinuxX64);
  ASSERT_NE(Header, nullptr);
  auto Types = std::make_shared<types::TypeLibrary>(Header->dataModel());
  types::mergeHeaderTypes(*Types, *Header);
  EmptyDebug Empty;
  sdk::LocalTypesDebugContext Debug(
      Empty, Types,
      {{GlobPatternP, "int glob_pattern_p(const char *pattern, int quote)"}},
      nullptr, {types::HeaderLibrary::LinuxX64});
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.EmitDumpOutput = false;
  Options.OnlyFunctionEntries = {GlobPatternP, Fnmatch, CallGlob, CallFn,
                                 CallFrame};
  auto Result = Pipeline().run(Img, Context, Options, &Debug);
  ASSERT_TRUE(Result.Success) << Result.Error;
  CEmitterOptions EmitOptions;
  EmitOptions.TheArch = Img.Arch;
  EmitOptions.Format = Img.Format;
  EmitOptions.Image = &Img;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, EmitOptions));
  const std::string Glob = body(Source, "callglob");
  const std::string Fn = body(Source, "callfn");
  ASSERT_FALSE(Glob.empty()) << Source;
  ASSERT_FALSE(Fn.empty()) << Source;
  EXPECT_EQ(Glob.find("__builtin_trap"), std::string::npos) << Source;
  EXPECT_NE(Glob.find(", 0)"), std::string::npos) << Source;
  EXPECT_NE(Fn.find("__builtin_trap"), std::string::npos) << Source;
  EXPECT_EQ(body(Source, "callframe").find("__builtin_trap"), std::string::npos)
      << Source;
}

TEST(SysVCallContract, AStackProtectedForwarderReturnsItsCalleesPair) {
  // guarded returns pairof(a, b), whose RAX:RDX pair reader reads whole, but
  // checks its stack protector's canary between the call and the return,
  // which then lies in another block.  It forwards the pair all the same.
  // zeroed returns lowonly(a) with RDX zeroed after the check: it forwards
  // no pair, so lowonly, which sets RAX alone, takes no pair from it.
  constexpr va_t PairOf = Text, Guarded = Text + 0x10, Reader = Text + 0x50,
                 LowOnly = Text + 0x60, Zeroed = Text + 0x70,
                 Reader2 = Text + 0xB0, ChkFail = Text + 0xC0;
  const std::vector<uint8_t> Code = {
      0x48, 0x89, 0xF8, // pairof: mov rax,rdi
      0x48, 0x89, 0xF2, // mov rdx,rsi
      0xC3,             // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x55,                                                 // guarded: push rbp
      0x48, 0x89, 0xE5,                                     // mov rbp,rsp
      0x48, 0x83, 0xEC, 0x10,                               // sub rsp,0x10
      0x64, 0x48, 0x8B, 0x04, 0x25, 0x28, 0x00,             // mov rax,fs:0x28
      0x00, 0x00,                                           //
      0x48, 0x89, 0x45, 0xF8,                               // mov [rbp-0x8],rax
      0x31, 0xC0,                                           // xor eax,eax
      0xE8, 0xD4, 0xFF, 0xFF, 0xFF,                         // call pairof
      0x48, 0x8B, 0x4D, 0xF8,                               // mov rcx,[rbp-0x8]
      0x64, 0x48, 0x2B, 0x0C, 0x25, 0x28, 0x00,             // sub rcx,fs:0x28
      0x00, 0x00,                                           //
      0x75, 0x02,                   // jne 3d <guarded+0x2d>
      0xC9,                         // leave
      0xC3,                         // ret
      0xE8, 0x7E, 0x00, 0x00, 0x00, // call chkfail
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                         // reader: push rbx
      0xE8, 0xBA, 0xFF, 0xFF, 0xFF, // call guarded
      0x48, 0x01, 0xD0,             // add rax,rdx
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x89, 0xF8,             // lowonly: mov rax,rdi
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC,                         // padding
      0x55,                                     // zeroed: push rbp
      0x48, 0x89, 0xE5,                         // mov rbp,rsp
      0x48, 0x83, 0xEC, 0x10,                   // sub rsp,0x10
      0x64, 0x48, 0x8B, 0x04, 0x25, 0x28, 0x00, // mov rax,fs:0x28
      0x00, 0x00,                               //
      0x48, 0x89, 0x45, 0xF8,                   // mov [rbp-0x8],rax
      0x31, 0xC0,                               // xor eax,eax
      0xE8, 0xD4, 0xFF, 0xFF, 0xFF,             // call lowonly
      0x48, 0x8B, 0x4D, 0xF8,                   // mov rcx,[rbp-0x8]
      0x64, 0x48, 0x2B, 0x0C, 0x25, 0x28, 0x00, // sub rcx,fs:0x28
      0x00, 0x00,                               //
      0x75, 0x04,                               // jne 9f <zeroed+0x2f>
      0x31, 0xD2,                               // xor edx,edx
      0xC9,                                     // leave
      0xC3,                                     // ret
      0xE8, 0x1C, 0x00, 0x00, 0x00,             // call chkfail
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC,                  // padding
      0x53,                              // reader2: push rbx
      0xE8, 0xBA, 0xFF, 0xFF, 0xFF,      // call zeroed
      0x48, 0x01, 0xD0,                  // add rax,rdx
      0x5B,                              // pop rbx
      0xC3,                              // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC,      // padding
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC // __stack_chk_fail's stub
                                         // (makeImportImage)
  };
  const BinaryImage Img = makeImportImage(Code,
                                          {{PairOf, "pairof"},
                                           {Guarded, "guarded"},
                                           {Reader, "reader"},
                                           {LowOnly, "lowonly"},
                                           {Zeroed, "zeroed"},
                                           {Reader2, "reader2"}},
                                          {{ChkFail, "__stack_chk_fail"}});
  const std::string Source =
      liftEntries(Img, {PairOf, Guarded, Reader, LowOnly, Zeroed, Reader2});
  EXPECT_EQ(Source.find("not-decompiled: guarded"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("__int128 guarded("), std::string::npos) << Source;
  EXPECT_NE(Source.find("= pairof("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__int128 lowonly("), std::string::npos) << Source;
}

TEST(SysVCallContract, AForwarderReadsItsCalleesPairBeforeReturningIt) {
  // marked stores through pairof's RAX between the call and the return of
  // the pair; viewtail reads RDX and then EDX before it tail-calls pairof,
  // so the call clobbers a narrower view of RDX too.  Both forward the pair
  // whole.
  constexpr va_t PairOf = Text, Marked = Text + 0x10, ViewTail = Text + 0x30,
                 Reader = Text + 0x50;
  const std::vector<uint8_t> Code = {
      0x48, 0x8B, 0x07,                               // pairof: mov rax,[rdi]
      0x48, 0x8B, 0x57, 0x08,                         // mov rdx,[rdi+0x8]
      0xC3,                                           // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                                           // marked: push rbx
      0x48, 0x89, 0xD3,                               // mov rbx,rdx
      0xE8, 0xE7, 0xFF, 0xFF, 0xFF,                   // call pairof
      0x48, 0x89, 0x58, 0x08,                         // mov [rax+0x8],rbx
      0x5B,                                           // pop rbx
      0xC3,                                           // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x85, 0xD2,                               // viewtail: test rdx,rdx
      0x74, 0x06,                                     // je viewtail+0xb
      0x85, 0xD2,                                     // test edx,edx
      0x74, 0x02,                                     // je viewtail+0xb
      0xEB, 0xC5,                                     // jmp pairof
      0x31, 0xC0,                                     // xor eax,eax
      0x31, 0xD2,                                     // xor edx,edx
      0xC3,                                           // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                                     // reader: push rbx
      0xE8, 0xBA, 0xFF, 0xFF, 0xFF,             // call marked
      0x48, 0x8D, 0x1C, 0x10,                   // lea rbx,[rax+rdx*1]
      0xE8, 0xD1, 0xFF, 0xFF, 0xFF,             // call viewtail
      0x48, 0x01, 0xD0,                         // add rax,rdx
      0x48, 0x01, 0xD8,                         // add rax,rbx
      0x5B,                                     // pop rbx
      0xC3                                      // ret
  };
  const BinaryImage Img = makeImportImage(Code,
                                          {{PairOf, "pairof"},
                                           {Marked, "marked"},
                                           {ViewTail, "viewtail"},
                                           {Reader, "reader"}},
                                          {});
  const std::string Source =
      liftEntries(Img, {PairOf, Marked, ViewTail, Reader});
  for (const char *Name : {"marked", "viewtail"}) {
    const std::string Body = body(Source, Name);
    ASSERT_FALSE(Body.empty()) << Name << "\n" << Source;
    EXPECT_NE(Body.find("= pairof("), std::string::npos) << Name << "\n"
                                                         << Source;
    EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Name << "\n"
                                                              << Source;
  }
  EXPECT_NE(Source.find("__int128 marked("), std::string::npos) << Source;
  EXPECT_NE(Source.find("__int128 viewtail("), std::string::npos) << Source;
}

TEST(SysVCallContract, AForwarderKeepsItsCalleesPairPastAThreadPointerRead) {
  // tlsret keeps pairof's RAX in RBX across a thread-local counter's
  // increment, whose thread pointer it reads into RAX, and returns the pair:
  // the RETURN reads the call's own RAX past that write, and RDX is the
  // call's, so tlsret forwards pairof's pair.  tlszero does the same with
  // lowonly, but zeroes EDX after the call, so it forwards no pair and
  // lowonly, which sets RAX alone, takes none.
  constexpr va_t PairOf = Text, TlsRet = Text + 0x10, Reader = Text + 0x30,
                 LowOnly = Text + 0x40, TlsZero = Text + 0x50,
                 Reader2 = Text + 0x70;
  const std::vector<uint8_t> Code = {
      0x48, 0x89, 0xF8, // pairof: mov rax,rdi
      0x48, 0x89, 0xF2, // mov rdx,rsi
      0xC3,             // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                                                 // tlsret: push rbx
      0xE8, 0xEA, 0xFF, 0xFF, 0xFF,                         // call pairof
      0x48, 0x89, 0xC3,                                     // mov rbx,rax
      0x64, 0x48, 0x8B, 0x04, 0x25, 0x00, 0x00,             // mov rax,fs:0x0
      0x00, 0x00,                                           //
      0x48, 0xFF, 0x40, 0x10,       // inc qword [rax+0x10]
      0x48, 0x89, 0xD8,             // mov rax,rbx
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                         // reader: push rbx
      0xE8, 0xDA, 0xFF, 0xFF, 0xFF, // call tlsret
      0x48, 0x01, 0xD0,             // add rax,rdx
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x89, 0xF8,             // lowonly: mov rax,rdi
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC,                         // padding
      0x53,                                     // tlszero: push rbx
      0xE8, 0xEA, 0xFF, 0xFF, 0xFF,             // call lowonly
      0x48, 0x89, 0xC3,                         // mov rbx,rax
      0x64, 0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, // mov rax,fs:0x0
      0x00, 0x00,                               //
      0x48, 0xFF, 0x40, 0x10,                   // inc qword [rax+0x10]
      0x48, 0x89, 0xD8,                         // mov rax,rbx
      0x31, 0xD2,                               // xor edx,edx
      0x5B,                                     // pop rbx
      0xC3,                                     // ret
      0xCC, 0xCC, 0xCC,                         // padding
      0x53,                                     // reader2: push rbx
      0xE8, 0xDA, 0xFF, 0xFF, 0xFF,             // call tlszero
      0x48, 0x01, 0xD0,                         // add rax,rdx
      0x5B,                                     // pop rbx
      0xC3                                      // ret
  };
  const BinaryImage Img = makeImportImage(Code,
                                          {{PairOf, "pairof"},
                                           {TlsRet, "tlsret"},
                                           {Reader, "reader"},
                                           {LowOnly, "lowonly"},
                                           {TlsZero, "tlszero"},
                                           {Reader2, "reader2"}},
                                          {});
  const std::string Source =
      liftEntries(Img, {PairOf, TlsRet, Reader, LowOnly, TlsZero, Reader2});
  EXPECT_EQ(Source.find("not-decompiled: tlsret"), std::string::npos) << Source;
  EXPECT_NE(Source.find("__int128 tlsret("), std::string::npos) << Source;
  const std::string Body = body(Source, "tlsret");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(Body.find("= pairof("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__int128 lowonly("), std::string::npos) << Source;
}

TEST(SysVCallContract, APairReadOnlyPastItsCallsBlockIsItsCallees) {
  // joined keeps pairof's pair in R14:R15 and reads nullpair's RAX:RDX only
  // after a join, where they reach it through PHIs; reader shows both
  // callees return their pairs.  cmp4's operands are nullpair's pair and
  // then pairof's, as the join passes them.
  constexpr va_t PairOf = Text, NullPair = Text + 0x10, Cmp4 = Text + 0x20,
                 Joined = Text + 0x40, Reader = Text + 0x90;
  const std::vector<uint8_t> Code = {
      0x48, 0x8B, 0x07,                               // pairof: mov rax,[rdi]
      0x48, 0x8B, 0x57, 0x08,                         // mov rdx,[rdi+0x8]
      0xC3,                                           // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x8B, 0x47, 0x10,                   // nullpair: mov rax,[rdi+0x10]
      0x48, 0x8B, 0x57, 0x18,                   // mov rdx,[rdi+0x18]
      0xC3,                                     // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x89, 0xF8,                         // cmp4: mov rax,rdi
      0x48, 0x29, 0xD0,                         // sub rax,rdx
      0x48, 0xC1, 0xE0, 0x04,                   // shl rax,0x4
      0x48, 0x29, 0xCE,                         // sub rsi,rcx
      0x48, 0x01, 0xF0,                         // add rax,rsi
      0xC3,                                     // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x41, 0x56,                               // joined: push r14
      0x41, 0x57,                               // push r15
      0x53,                                     // push rbx
      0x48, 0x89, 0xFB,                         // mov rbx,rdi
      0x85, 0xF6,                               // test esi,esi
      0x74, 0x15,                               // je joined+0x21
      0xE8, 0xAF, 0xFF, 0xFF, 0xFF,             // call pairof
      0x49, 0x89, 0xC6,                         // mov r14,rax
      0x49, 0x89, 0xD7,                         // mov r15,rdx
      0x48, 0x89, 0xDF,                         // mov rdi,rbx
      0xE8, 0xB1, 0xFF, 0xFF, 0xFF,             // call nullpair
      0xEB, 0x16,                               // jmp joined+0x37
      0x41, 0xBE, 0x05, 0x00, 0x00, 0x00,       // mov r14d,0x5
      0x41, 0xBF, 0x06, 0x00, 0x00, 0x00,       // mov r15d,0x6
      0xB8, 0x07, 0x00, 0x00, 0x00,             // mov eax,0x7
      0xBA, 0x08, 0x00, 0x00, 0x00,             // mov edx,0x8
      0x48, 0x89, 0xD6,                         // mov rsi,rdx
      0x4C, 0x89, 0xF9,                         // mov rcx,r15
      0x4C, 0x89, 0xF2,                         // mov rdx,r14
      0x48, 0x89, 0xC7,                         // mov rdi,rax
      0xE8, 0x98, 0xFF, 0xFF, 0xFF,             // call cmp4
      0x5B,                                     // pop rbx
      0x41, 0x5F,                               // pop r15
      0x41, 0x5E,                               // pop r14
      0xC3,                                     // ret
      0xCC, 0xCC,                               // padding
      0x53,                                     // reader: push rbx
      0x48, 0x89, 0xFB,                         // mov rbx,rdi
      0xE8, 0x67, 0xFF, 0xFF, 0xFF,             // call pairof
      0x48, 0x01, 0xD0,                         // add rax,rdx
      0x48, 0x89, 0xDF,                         // mov rdi,rbx
      0x48, 0x89, 0xC3,                         // mov rbx,rax
      0xE8, 0x69, 0xFF, 0xFF, 0xFF,             // call nullpair
      0x48, 0x01, 0xD0,                         // add rax,rdx
      0x48, 0x01, 0xD8,                         // add rax,rbx
      0x5B,                                     // pop rbx
      0xC3                                      // ret
  };
  const BinaryImage Img = makeImportImage(Code,
                                          {{PairOf, "pairof"},
                                           {NullPair, "nullpair"},
                                           {Cmp4, "cmp4"},
                                           {Joined, "joined"},
                                           {Reader, "reader"}},
                                          {});
  const std::string Source =
      liftEntries(Img, {PairOf, NullPair, Cmp4, Joined, Reader});
  const std::string Body = body(Source, "joined");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(Body.find("= nullpair("), std::string::npos) << Source;
  EXPECT_NE(Body.find("= pairof("), std::string::npos) << Source;
  EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Source;
}

TEST(SysVCallContract, ACallReadWiderThanItsRecordsFieldKeepsItsResult) {
  // reader shows small returns its record in EAX and RDX; storer stores all
  // of RAX after its call and reads RDX past the call's block.  That call
  // stays as it is: no field covers the eight bytes storer reads, which
  // still read the call's result rather than nothing at all.
  constexpr va_t Small = Text, Reader = Text + 0x10, Storer = Text + 0x20;
  const std::vector<uint8_t> Code = {
      0x8B, 0x07,             // small: mov eax,DWORD PTR [rdi]
      0x48, 0x8B, 0x57, 0x08, // mov rdx,[rdi+0x8]
      0xC3,                   // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0xE8, 0xEB, 0xFF, 0xFF, 0xFF, // reader: call small
      0x89, 0xC1,                   // mov ecx,eax
      0x48, 0x01, 0xD1,             // add rcx,rdx
      0x48, 0x89, 0xC8,             // mov rax,rcx
      0xC3,                         // ret
      0xCC, 0xCC,                   // padding
      0x53,                         // storer: push rbx
      0x48, 0x89, 0xF3,             // mov rbx,rsi
      0xE8, 0xD7, 0xFF, 0xFF, 0xFF, // call small
      0x48, 0x89, 0x03,             // mov [rbx],rax
      0x48, 0x85, 0xDB,             // test rbx,rbx
      0x74, 0x04,                   // je storer+0x15
      0x48, 0x89, 0x53, 0x08,       // mov [rbx+0x8],rdx
      0x5B,                         // pop rbx
      0xC3                          // ret
  };
  const BinaryImage Img = makeImportImage(
      Code, {{Small, "small"}, {Reader, "reader"}, {Storer, "storer"}}, {});
  const std::string Source = liftEntries(Img, {Small, Reader, Storer});
  const std::string Body = body(Source, "storer");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(Body.find("small("), std::string::npos) << Source;
  EXPECT_EQ(Body.find("has no definition"), std::string::npos) << Source;
}

TEST(SysVCallContract, AByteWrittenAfterACallIsAllAFunctionReturns) {
  // Each function calls g (or scratch), then writes AL before it returns:
  // a byte load, a `sete`, and a load after the calls of two paths join.
  // The bytes above AL are what the call left, which no function returns:
  // each returns a byte, and nothing reads a call's result, so scratch,
  // which uses RAX for an address on one path and tail-calls voidee on the
  // other, returns nothing either.
  constexpr va_t G = Text, Voidee = Text + 0x10, Scratch = Text + 0x20,
                 LoadByte = Text + 0x40, SetByte = Text + 0x50,
                 Joined = Text + 0x70;
  const std::vector<uint8_t> Code = {
      0x48, 0x8D, 0x47, 0x01, // g: lea rax,[rdi+0x1]
      0xC3,                   // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC,                               // padding
      0xC7, 0x07, 0x01, 0x00, 0x00, 0x00, // voidee: mov [rdi], 1
      0xC3,                               // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x85, 0xF6,             // scratch: test esi,esi
      0x74, 0x07,             // je scratch+0xb
      0x48, 0x8D, 0x47, 0x08, // lea rax,[rdi+0x8]
      0x89, 0x30,             // mov DWORD PTR [rax],esi
      0xC3,                   // ret
      0xEB, 0xE3,             // jmp voidee
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                         // loadbyte: push rbx
      0x48, 0x89, 0xF3,             // mov rbx,rsi
      0xE8, 0xB7, 0xFF, 0xFF, 0xFF, // call g
      0x8A, 0x03,                   // mov al,BYTE PTR [rbx]
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC,             // padding
      0x53,                         // setbyte: push rbx
      0x48, 0x89, 0xF3,             // mov rbx,rsi
      0xE8, 0xA7, 0xFF, 0xFF, 0xFF, // call g
      0x48, 0x83, 0xFB, 0x07,       // cmp rbx,0x7
      0x0F, 0x94, 0xC0,             // sete al
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC,       // padding
      0x53,                         // joined: push rbx
      0x48, 0x89, 0xF3,             // mov rbx,rsi
      0x85, 0xD2,                   // test edx,edx
      0x74, 0x07,                   // je joined+0xf
      0xE8, 0x83, 0xFF, 0xFF, 0xFF, // call g
      0xEB, 0x07,                   // jmp joined+0x16
      0x89, 0xD6,                   // mov esi,edx
      0xE8, 0x9A, 0xFF, 0xFF, 0xFF, // call scratch
      0x8A, 0x03,                   // mov al,BYTE PTR [rbx]
      0x5B,                         // pop rbx
      0xC3                          // ret
  };
  const BinaryImage Img = makeImportImage(Code,
                                          {{G, "g"},
                                           {Voidee, "voidee"},
                                           {Scratch, "scratch"},
                                           {LoadByte, "loadbyte"},
                                           {SetByte, "setbyte"},
                                           {Joined, "joined"}},
                                          {});
  const std::string Source =
      liftEntries(Img, {G, Voidee, Scratch, LoadByte, SetByte, Joined});
  for (const char *Name : {"loadbyte", "setbyte", "joined"}) {
    EXPECT_NE(Source.find(std::string("int8_t ") + Name + "("),
              std::string::npos)
        << Name << "\n"
        << Source;
    const std::string Body = body(Source, Name);
    ASSERT_FALSE(Body.empty()) << Name << "\n" << Source;
    EXPECT_EQ(Body.find(" = g("), std::string::npos) << Name << "\n" << Source;
  }
  EXPECT_NE(Source.find("void scratch("), std::string::npos) << Source;
}

TEST(SysVCallContract, AProbeLoopAllocatesTheFrameItsExitProves) {
  // big allocates 16 KiB a page at a time, as GCC's stack clash protection
  // does, until RSP equals R11, then passes a local below the pages to
  // outparam and returns it: RSP at the call lies below the local.
  constexpr va_t OutParam = Text, Big = Text + 0x10;
  const std::vector<uint8_t> Code = {
      0xC7, 0x07, 0x07, 0x00, 0x00, 0x00, // outparam: mov DWORD PTR [rdi],0x7
      0xC3,                               // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x55,                                                 // big: push rbp
      0x48, 0x89, 0xE5,                                     // mov rbp,rsp
      0x4C, 0x8D, 0x9C, 0x24, 0x00, 0xC0, 0xFF, // lea r11,[rsp-0x4000]
      0xFF,                                     //
      0x48, 0x81, 0xEC, 0x00, 0x10, 0x00, 0x00, // sub rsp,0x1000
      0x48, 0x83, 0x0C, 0x24, 0x00,             // or [rsp],0x0
      0x4C, 0x39, 0xDC,                         // cmp rsp,r11
      0x75, 0xEF,                               // jne 1c <big+0xc>
      0x48, 0x83, 0xEC, 0x20,                   // sub rsp,0x20
      0x48, 0x8D, 0xBD, 0xF0, 0xBF, 0xFF, 0xFF, // lea rdi,[rbp-0x4010]
      0xE8, 0xC3, 0xFF, 0xFF, 0xFF,             // call outparam
      0x8B, 0x85, 0xF0, 0xBF, 0xFF, 0xFF, // mov eax,DWORD PTR [rbp-0x4010]
      0xC9,                               // leave
      0xC3                                // ret
  };
  const BinaryImage Img =
      makeImportImage(Code, {{OutParam, "outparam"}, {Big, "big"}}, {});
  const std::string Source = liftEntries(Img, {OutParam, Big});
  EXPECT_EQ(Source.find("not-decompiled: big"), std::string::npos) << Source;
  const std::string Body = body(Source, "big");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(Body.find("outparam("), std::string::npos) << Source;
  EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Source;
}

TEST(SysVCallContract, AnUnknownCallReadsNoRegisterAboveItsLastArgument) {
  // lam calls (*ctx)->obj->vtbl[1](obj), as DMD's TypeInfo lambda does: its
  // setup writes RCX, RDI and RDX, and reads each again for the next load or
  // the target.  None of them shows an argument above RDI, so the call reads
  // no RSI lam left as it came, and lam and outer, which calls it, take one
  // parameter each.  early makes such a call in a later block, through the
  // RDI it came in: a register the function reads anyway is still the
  // argument it passes.  twice's first call takes RSI as it came, below the
  // RDX it sets, so RSI is its parameter, which its other call, setting only
  // RDI, keeps.  both reads its RSI itself and passes it to a call through
  // the vtable it loads into RDX.  spcopy's RDX holds the RSP it came in,
  // as Go's asmcgocall passes its stack: another register's value is set.
  constexpr va_t Lam = Text, Outer = Text + 0x20, Early = Text + 0x40,
                 Twice = Text + 0x60, Both = Text + 0x80, SpCopy = Text + 0xA0;
  const std::vector<uint8_t> Code = {
      0x53,                   // lam: push rbx
      0x48, 0x89, 0xF8,       // mov rax,rdi
      0x48, 0x8B, 0x08,       // mov rcx,[rax]
      0x48, 0x8B, 0x79, 0x10, // mov rdi,[rcx+0x10]
      0x48, 0x8B, 0x17,       // mov rdx,[rdi]
      0xFF, 0x52, 0x08,       // call [rdx+0x8]
      0x5B,                   // pop rbx
      0xC3,                   // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC,                               // padding
      0x53,                                                 // outer: push rbx
      0x48, 0x83, 0xEC, 0x10,                               // sub rsp,0x10
      0x48, 0x89, 0x3C, 0x24,                               // mov [rsp],rdi
      0x48, 0x89, 0xE7,                                     // mov rdi,rsp
      0xE8, 0xCF, 0xFF, 0xFF, 0xFF,                         // call lam
      0x48, 0x83, 0xC4, 0x10,                               // add rsp,0x10
      0x5B,                                                 // pop rbx
      0xC3,                                                 // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                                                 // early: push rbx
      0x48, 0x85, 0xFF,                                     // test rdi,rdi
      0x74, 0x06,                                           // je early+0xc
      0x48, 0x8B, 0x07,                                     // mov rax,[rdi]
      0xFF, 0x50, 0x08,                                     // call [rax+0x8]
      0x5B,                                                 // pop rbx
      0xC3,                                                 // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                                                 // twice: push rbx
      0x48, 0x85, 0xFF,                                     // test rdi,rdi
      0x74, 0x09,                                           // je twice+0xf
      0xBA, 0x07, 0x00, 0x00, 0x00,                         // mov edx,0x7
      0xFF, 0x17,                                           // call [rdi]
      0x5B,                                                 // pop rbx
      0xC3,                                                 // ret
      0x48, 0x8B, 0x01,                                     // mov rax,[rcx]
      0x48, 0x89, 0xCF,                                     // mov rdi,rcx
      0xFF, 0x50, 0x08,                                     // call [rax+0x8]
      0x5B,                                                 // pop rbx
      0xC3,                                                 // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,                   // padding
      0x53,                                                 // both: push rbx
      0x48, 0x89, 0xF3,                                     // mov rbx,rsi
      0x48, 0x8B, 0x17,                                     // mov rdx,[rdi]
      0xFF, 0x52, 0x08,                                     // call [rdx+0x8]
      0x48, 0x01, 0xD8,                                     // add rax,rbx
      0x5B,                                                 // pop rbx
      0xC3,                                                 // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x89, 0xE2,                               // spcopy: mov rdx,rsp
      0x53,                                           // push rbx
      0x48, 0x89, 0xF3,                               // mov rbx,rsi
      0x48, 0x8B, 0x02,                               // mov rax,[rdx]
      0x48, 0x8B, 0x0F,                               // mov rcx,[rdi]
      0xFF, 0x51, 0x08,                               // call [rcx+0x8]
      0x48, 0x01, 0xD8,                               // add rax,rbx
      0x5B,                                           // pop rbx
      0xC3                                            // ret
  };
  const BinaryImage Img = makeImportImage(Code,
                                          {{Lam, "lam"},
                                           {Outer, "outer"},
                                           {Early, "early"},
                                           {Twice, "twice"},
                                           {Both, "both"},
                                           {SpCopy, "spcopy"}},
                                          {});
  const std::string Source =
      liftEntries(Img, {Lam, Outer, Early, Twice, Both, SpCopy});
  for (const char *Name : {"lam", "outer"}) {
    const std::string Body = body(Source, Name);
    ASSERT_FALSE(Body.empty()) << Name << Source;
    EXPECT_EQ(Body.substr(0, Body.find('{')).find("arg1"), std::string::npos)
        << Name << Source;
  }
  EXPECT_NE(body(Source, "early").find(")(arg0)"), std::string::npos) << Source;
  const std::string TwiceBody = body(Source, "twice");
  EXPECT_NE(TwiceBody.substr(0, TwiceBody.find('{')).find("arg1"),
            std::string::npos)
      << Source;
  EXPECT_EQ(TwiceBody.find("__builtin_trap"), std::string::npos) << Source;
  EXPECT_NE(body(Source, "both").find(", arg1"), std::string::npos) << Source;
  EXPECT_NE(
      body(Source, "spcopy").find("arg1, (uintptr_t)&stack_storage.var_0"),
      std::string::npos)
      << Source;
  // MedIR's calls, which the LLVM route reads as they are, pass the same.
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.EmitDumpOutput = false;
  Options.OnlyFunctionEntries = {Early, Both, SpCopy};
  const auto Result = Pipeline().run(Img, Context, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  const auto Arguments = [&](va_t Entry) {
    for (const MedFunc &Function : Result.MedFuncs)
      if (Function.Entry == Entry)
        for (const MedBlock &Block : Function.Blocks)
          for (size_t I = 0; I < Block.Ops.size(); ++I)
            if (Block.Ops[I].Opcode == NdOp::INDIR_CALL)
              if (const MedCallInfo *Call =
                      Function.findCall(Block.Id, static_cast<int>(I)))
                return static_cast<int>(Call->Args.size());
    return -1;
  };
  EXPECT_EQ(Arguments(Early), 1);
  EXPECT_GE(Arguments(Both), 2);
  EXPECT_GE(Arguments(SpCopy), 3);
}

TEST(SysVCallContract, AVariadicCallPassesTheRegistersItLoads) {
  // vfmt saves the integer argument registers and, where AL is nonzero, the
  // vector ones for its va_list.  twoints sets RDI and RSI with AL zero, and
  // onedouble passes its double with AL one: each call passes those and no
  // unset register past them as a zero.  stackints passes two arguments on
  // the stack after the integer registers with AL zero: none in a vector
  // register.
  // through's indirect call makes the image's calls recover their arguments
  // module-wide, as jq's do.
  constexpr va_t VSink = Text, VFmt = Text + 0x10, TwoInts = Text + 0xA0,
                 OneDouble = Text + 0xC0, Through = Text + 0xE0,
                 StackInts = Text + 0x100;
  const std::vector<uint8_t> Code = {
      0x48, 0x8B, 0x46, 0x10, // vsink: mov rax,[rsi+0x10]
      0xC3,                   // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC,                                     // padding
      0x55,                                     // vfmt: push rbp
      0x48, 0x89, 0xE5,                         // mov rbp,rsp
      0x48, 0x81, 0xEC, 0xD0, 0x00, 0x00, 0x00, // sub rsp,0xd0
      0x48, 0x89, 0xB5, 0x58, 0xFF, 0xFF, 0xFF, // mov [rbp-0xa8],rsi
      0x48, 0x89, 0x95, 0x60, 0xFF, 0xFF, 0xFF, // mov [rbp-0xa0],rdx
      0x48, 0x89, 0x8D, 0x68, 0xFF, 0xFF, 0xFF, // mov [rbp-0x98],rcx
      0x4C, 0x89, 0x85, 0x70, 0xFF, 0xFF, 0xFF, // mov [rbp-0x90],r8
      0x4C, 0x89, 0x8D, 0x78, 0xFF, 0xFF, 0xFF, // mov [rbp-0x88],r9
      0x84, 0xC0,                               // test al,al
      0x74, 0x20,                               // je vfmt+0x52
      0x0F, 0x29, 0x45, 0x80, // movaps XMMWORD PTR [rbp-0x80],xmm0
      0x0F, 0x29, 0x4D, 0x90, // movaps XMMWORD PTR [rbp-0x70],xmm1
      0x0F, 0x29, 0x55, 0xA0, // movaps XMMWORD PTR [rbp-0x60],xmm2
      0x0F, 0x29, 0x5D, 0xB0, // movaps XMMWORD PTR [rbp-0x50],xmm3
      0x0F, 0x29, 0x65, 0xC0, // movaps XMMWORD PTR [rbp-0x40],xmm4
      0x0F, 0x29, 0x6D, 0xD0, // movaps XMMWORD PTR [rbp-0x30],xmm5
      0x0F, 0x29, 0x75, 0xE0, // movaps XMMWORD PTR [rbp-0x20],xmm6
      0x0F, 0x29, 0x7D, 0xF0, // movaps XMMWORD PTR [rbp-0x10],xmm7
      0x90, 0x90, 0x90,       // optionally test rax,rax
      0xC7, 0x85, 0x30, 0xFF, 0xFF, 0xFF, 0x08, // mov DWORD PTR
                                                // [rbp-0xd0],0x8
      0x00, 0x00, 0x00,                         //
      0xC7, 0x85, 0x34, 0xFF, 0xFF, 0xFF, 0x30, // mov DWORD PTR
                                                // [rbp-0xcc],0x30
      0x00, 0x00, 0x00,                         //
      0x48, 0x8D, 0x45, 0x10,                   // lea rax,[rbp+0x10]
      0x48, 0x89, 0x85, 0x38, 0xFF, 0xFF, 0xFF, // mov [rbp-0xc8],rax
      0x48, 0x8D, 0x85, 0x50, 0xFF, 0xFF, 0xFF, // lea rax,[rbp-0xb0]
      0x48, 0x89, 0x85, 0x40, 0xFF, 0xFF, 0xFF, // mov [rbp-0xc0],rax
      0x48, 0x8D, 0xB5, 0x30, 0xFF, 0xFF, 0xFF, // lea rsi,[rbp-0xd0]
      0xE8, 0x62, 0xFF, 0xFF, 0xFF,             // call vsink
      0xC9,                                     // leave
      0xC3,                                     // ret
      0x53,                                     // twoints: push rbx
      0x48, 0x89, 0xFE,                         // mov rsi,rdi
      0x31, 0xC0,                               // xor eax,eax
      0xE8, 0x65, 0xFF, 0xFF, 0xFF,             // call vfmt
      0x48, 0x83, 0xC0, 0x01,                   // add rax,0x1
      0x5B,                                     // pop rbx
      0xC3,                                     // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC,             // padding
      0x53,                         // onedouble: push rbx
      0xB8, 0x01, 0x00, 0x00, 0x00, // mov eax,0x1
      0xE8, 0x45, 0xFF, 0xFF, 0xFF, // call vfmt
      0x48, 0x83, 0xC0, 0x01,       // add rax,0x1
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, // padding
      0x53,             // through: push rbx
      0xFF, 0xD7,       // call rdi
      0x5B,             // pop rbx
      0xC3,             // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC,             // padding
      0x53,                         // stackints: push rbx
      0x48, 0x89, 0xFE,             // mov rsi,rdi
      0x48, 0x89, 0xFA,             // mov rdx,rdi
      0x48, 0x89, 0xF9,             // mov rcx,rdi
      0x49, 0x89, 0xF8,             // mov r8,rdi
      0x49, 0x89, 0xF9,             // mov r9,rdi
      0x6A, 0x08,                   // push 0x8
      0x6A, 0x07,                   // push 0x7
      0x31, 0xC0,                   // xor eax,eax
      0xE8, 0xF5, 0xFE, 0xFF, 0xFF, // call vfmt
      0x48, 0x83, 0xC4, 0x10,       // add rsp,0x10
      0x48, 0x83, 0xC0, 0x01,       // add rax,0x1
      0x5B,                         // pop rbx
      0xC3                          // ret
  };
  // A later wide read hides the byte-sized AL test in the entry-read
  // summary. The actual va_start still establishes both register banks.
  for (bool Wide : {false, true}) {
    SCOPED_TRACE(Wide);
    auto Bytes = Code;
    if (Wide)
      put(Bytes, VFmt + 0x52, {0x48, 0x85, 0xC0});
    const BinaryImage Img = makeImportImage(std::move(Bytes),
                                            {{VSink, "vsink"},
                                             {VFmt, "vfmt"},
                                             {TwoInts, "twoints"},
                                             {OneDouble, "onedouble"},
                                             {Through, "through"},
                                             {StackInts, "stackints"}},
                                            {});
    const std::string Source =
        liftEntries(Img, {VSink, VFmt, TwoInts, OneDouble, Through, StackInts});
    const std::string Two = body(Source, "twoints");
    ASSERT_FALSE(Two.empty()) << Source;
    EXPECT_NE(Two.find("vfmt(arg0, arg0)"), std::string::npos) << Source;
    const std::string One = body(Source, "onedouble");
    ASSERT_FALSE(One.empty()) << Source;
    EXPECT_NE(One.find("vfmt("), std::string::npos) << Source;
    EXPECT_EQ(One.find("0.0"), std::string::npos) << Source;
    const std::string Stack = body(Source, "stackints");
    ASSERT_FALSE(Stack.empty()) << Source;
    EXPECT_NE(Stack.find("vfmt("), std::string::npos) << Source;
    EXPECT_EQ(Stack.find("0.0"), std::string::npos) << Source;
  }

  // A direct-only caller converts a low word to double, then hands the
  // original incoming integer to the named parameter in its entirety.
  auto Direct = Code;
  put(Direct, VFmt + 0x52, {0x48, 0x85, 0xC0});
  put(Direct, VSink + 4, {0x48, 0x31, 0xF8, 0xC3}); // xor rax,rdi; ret
  put(Direct, Through,
      {0x53,                   // push rbx
       0x48, 0x89, 0xFB,       // mov rbx,rdi
       0x0F, 0x57, 0xC0,       // xorps xmm0,xmm0
       0xF2, 0x0F, 0x2A, 0xC3, // cvtsi2sd xmm0,ebx
       0xB0, 0x01,             // mov al,1
       0xE8});                 // call vfmt
  put(Direct, Through + 14, rel32(Through + 18, VFmt));
  put(Direct, Through + 18, {0x5B, 0xC3}); // pop rbx; ret
  const auto Standalone = makeImportImage(
      std::move(Direct),
      {{VSink, "vsink"}, {VFmt, "vfmt"}, {Through, "scaled"}}, {});
  const std::string DirectC = liftEntries(Standalone, {VSink, VFmt, Through});
  const auto Scaled = body(DirectC, "scaled");
  EXPECT_NE(DirectC.find("scaled(int64_t arg0)"), std::string::npos) << DirectC;
  EXPECT_NE(Scaled.find("vfmt(arg0, (double)((int32_t)arg0))"),
            std::string::npos)
      << DirectC;
}

TEST(SysVCallContract, AnIndirectCallsPairReadPastItsBlockIsItsResult) {
  // equalnames calls a->name() and b->name() through their objects, each
  // returning a slice in RAX:RDX, compares the lengths and, in the block the
  // branch leads to, passes the second slice's RDX to same: that is the
  // second call's result, not what it clobbered.
  constexpr va_t Same = Text, EqualNames = Text + 0x10;
  const std::vector<uint8_t> Code = {
      0x8B, 0x07, // same: mov eax,DWORD PTR [rdi]
      0x2B, 0x06, // sub eax,DWORD PTR [rsi]
      0xC3,       // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x41, 0x54,                   // equalnames: push r12
      0x41, 0x56,                   // push r14
      0x41, 0x57,                   // push r15
      0x49, 0x89, 0xF4,             // mov r12,rsi
      0xFF, 0x17,                   // call [rdi]
      0x49, 0x89, 0xC6,             // mov r14,rax
      0x49, 0x89, 0xD7,             // mov r15,rdx
      0x4C, 0x89, 0xE7,             // mov rdi,r12
      0x41, 0xFF, 0x14, 0x24,       // call [r12]
      0x4C, 0x39, 0xF0,             // cmp rax,r14
      0x75, 0x15,                   // jne 42 <equalnames+0x32>
      0x4C, 0x89, 0xFF,             // mov rdi,r15
      0x48, 0x89, 0xD6,             // mov rsi,rdx
      0x4C, 0x89, 0xF2,             // mov rdx,r14
      0xE8, 0xC5, 0xFF, 0xFF, 0xFF, // call same
      0x41, 0x5F,                   // pop r15
      0x41, 0x5E,                   // pop r14
      0x41, 0x5C,                   // pop r12
      0xC3,                         // ret
      0x31, 0xC0,                   // xor eax,eax
      0x41, 0x5F,                   // pop r15
      0x41, 0x5E,                   // pop r14
      0x41, 0x5C,                   // pop r12
      0xC3                          // ret
  };
  const BinaryImage Img =
      makeImportImage(Code, {{Same, "same"}, {EqualNames, "equalnames"}}, {});
  const std::string Source = liftEntries(Img, {Same, EqualNames});
  const std::string Body = body(Source, "equalnames");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(Body.find("same("), std::string::npos) << Source;
  EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Source;
}

TEST(SysVCallContract, AVectorLaneMergedPastACallIsNoFieldOfIt) {
  // spread calls count, which returns calloc's pointer in RAX and, through
  // the import call, leaves XMM0 unknown; in the block the pointer's test
  // leads to, spread merges a word into XMM0's low lane with pinsrw, as
  // sqlite3EndTable does after sqlite3ResultSetOfSelect: XMM0's other lanes
  // are read, but they are no second field of count's result.
  constexpr va_t Count = Text, Spread = Text + 0x20, Calloc = Text + 0x40;
  const std::vector<uint8_t> Code = {
      0x53,                         // count: push rbx
      0xBF, 0x01, 0x00, 0x00, 0x00, // mov edi,0x1
      0xBE, 0x68, 0x00, 0x00, 0x00, // mov esi,0x68
      0xE8, 0x30, 0x00, 0x00, 0x00, // call calloc_stub
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                               // spread: push rbx
      0x48, 0x89, 0xF3,                   // mov rbx,rsi
      0xE8, 0xD7, 0xFF, 0xFF, 0xFF,       // call count
      0x48, 0x85, 0xC0,                   // test rax,rax
      0x74, 0x0F,                         // je spread+0x1d
      0x66, 0x0F, 0xC4, 0x40, 0x06, 0x00, // pinsrw xmm0,WORD PTR [rax+0x6],0x0
      0xF2, 0x0F, 0x70, 0xC0, 0x00,       // pshuflw xmm0,xmm0,0x0
      0x66, 0x0F, 0x7E, 0x03,             // movd DWORD PTR [rbx],xmm0
      0x5B,                               // pop rbx
      0xC3,                               // ret
      0xCC,                               // padding
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC // calloc_stub: padding
  };
  const BinaryImage Img = makeImportImage(
      Code, {{Count, "count"}, {Spread, "spread"}}, {{Calloc, "calloc"}});
  const std::string Source = liftEntries(Img, {Count, Spread});
  const std::string Body = body(Source, "count");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_EQ(Body.substr(0, Body.find('{')).find("nd_record"), std::string::npos)
      << Source;
  EXPECT_EQ(Source.find("cannot recover"), std::string::npos) << Source;
}

TEST(SysVCallContract, AFieldReadPastItsBlockReachesTheLoopThatWalksIt) {
  // walk calls pair, tests the length it returns in the call's block and
  // reads the pointer a block later, where the loop that walks it begins: the
  // loop's join takes the pointer the call returned there, no unknown value.
  constexpr va_t Pair = Text, Walk = Text + 0x10;
  const std::vector<uint8_t> Code = {
      0x48, 0x89, 0xF8,                                     // pair: mov rax,rdi
      0x48, 0x89, 0xF2,                                     // mov rdx,rsi
      0xC3,                                                 // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                                                 // walk: push rbx
      0xE8, 0xEA, 0xFF, 0xFF, 0xFF,                         // call pair
      0x31, 0xC9,                                           // xor ecx,ecx
      0x48, 0x85, 0xD2,                                     // test rdx,rdx
      0x74, 0x10,                                           // je walk+0x1d
      0x48, 0x01, 0xC2,                                     // add rdx,rax
      0x0F, 0xB6, 0x30, // movzx esi,BYTE PTR [rax]
      0x01, 0xF1,       // add ecx,esi
      0x48, 0xFF, 0xC0, // inc rax
      0x48, 0x39, 0xD0, // cmp rax,rdx
      0x75, 0xF3,       // jne walk+0x10
      0x89, 0xC8,       // mov eax,ecx
      0x5B,             // pop rbx
      0xC3              // ret
  };
  const BinaryImage Img =
      makeImportImage(Code, {{Pair, "pair"}, {Walk, "walk"}}, {});
  const std::string Source = liftEntries(Img, {Pair, Walk});
  const std::string Body = body(Source, "walk");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Source;
}

TEST(SysVCallContract, AnAlignmentPushPastACallIsNoFieldOfIt) {
  // report calls bucket, which returns an index in EAX and leaves the size it
  // rounded in RDX, and where it reports, pushes RDX to align the stack above
  // printf's stack argument, as gawk does past its bucket search: the push
  // stores whatever RDX holds and reads no second field of bucket's result.
  constexpr va_t Bucket = Text, Report = Text + 0x20, Printf = Text + 0x70;
  const std::vector<uint8_t> Code = {
      0x48, 0x8D, 0x57, 0x07, // bucket: lea rdx,[rdi+0x7]
      0x48, 0xC1, 0xEA, 0x03, // shr rdx,0x3
      0x89, 0xD0,             // mov eax,edx
      0x83, 0xE0, 0x0F,       // and eax,0xf
      0xC3,                   // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                                           // report: push rbx
      0x48, 0x89, 0xF3,                               // mov rbx,rsi
      0xE8, 0xD7, 0xFF, 0xFF, 0xFF,                   // call bucket
      0x85, 0xDB,                                     // test ebx,ebx
      0x74, 0x2D,                                     // je report+0x3a
      0x52,                                           // push rdx
      0x50,                                           // push rax
      0xBF, 0x00, 0x11, 0x40, 0x00,                   // mov edi,0x401100
      0xBE, 0x01, 0x00, 0x00, 0x00,                   // mov esi,0x1
      0xBA, 0x02, 0x00, 0x00, 0x00,                   // mov edx,0x2
      0xB9, 0x03, 0x00, 0x00, 0x00,                   // mov ecx,0x3
      0x41, 0xB8, 0x04, 0x00, 0x00, 0x00,             // mov r8d,0x4
      0x41, 0xB9, 0x05, 0x00, 0x00, 0x00,             // mov r9d,0x5
      0x31, 0xC0,                                     // xor eax,eax
      0xE8, 0x1A, 0x00, 0x00, 0x00,                   // call printf_stub
      0x48, 0x83, 0xC4, 0x10,                         // add rsp,0x10
      0x5B,                                           // pop rbx
      0xC3,                                           // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC // printf_stub: padding
  };
  const BinaryImage Img = makeImportImage(
      Code, {{Bucket, "bucket"}, {Report, "report"}}, {{Printf, "printf"}});
  const std::string Source = liftEntries(Img, {Bucket, Report});
  const std::string Body = body(Source, "bucket");
  ASSERT_FALSE(Body.empty()) << Source;
  const std::string Signature = Body.substr(0, Body.find('{'));
  EXPECT_EQ(Signature.find("nd_record"), std::string::npos) << Source;
  EXPECT_EQ(Signature.find("__int128"), std::string::npos) << Source;
}

TEST(SysVCallContract, ANoneThatLeavesRDXIsReadOnlyPastItsTest) {
  // optslice returns an Option<&[u8]>: (p + 8, *p), or None where *p is 0,
  // which sets RAX to zero and leaves RDX as it came.  uses, uses2 and uses3
  // read the slice's length only past `test rax, rax` (uses2 joins the
  // length with None's zero pointer, and RDX with a zero nothing reads;
  // uses3 joins RDX, from the edge where the pointer is set, with a zero), so
  // no caller reads what None leaves in RDX, and None returns zero there.
  // Where bad returns the length untested, swapped returns it where the
  // pointer is null (a join takes it from that edge), late reads it past the
  // join of both edges, taken hands optslice's address on, fwd returns the
  // pair on to
  // fwduse, which stores both halves, code no function holds (hidden) calls
  // optslice, or data, an export another module binds to or the image's
  // entry holds its address, a read of it may follow, and optslice keeps no
  // value there.
  constexpr va_t Start = Text, Hidden = Text + 0x01, OptSlice = Text + 0x10,
                 Uses = Text + 0x30, Bad = Text + 0x50, Taken = Text + 0x70,
                 Fwd = Text + 0x80, FwdUse = Text + 0x90, Uses2 = Text + 0xB0,
                 Uses3 = Text + 0xD0, Swapped = Text + 0xF0,
                 Late = Text + 0x110;
  const std::vector<uint8_t> Code = {
      0xC3,                         // start: ret
      0x48, 0x89, 0xF7,             // hidden: mov rdi,rsi
      0xE8, 0x07, 0x00, 0x00, 0x00, // call optslice
      0x48, 0x89, 0xD0,             // mov rax,rdx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC,             // padding
      0x48, 0x8B, 0x0F,             // optslice: mov rcx,[rdi]
      0x48, 0x85, 0xC9,             // test rcx,rcx
      0x74, 0x08,                   // je optslice+0x10
      0x48, 0x8D, 0x47, 0x08,       // lea rax,[rdi+0x8]
      0x48, 0x89, 0xCA,             // mov rdx,rcx
      0xC3,                         // ret
      0x31, 0xC0,                   // xor eax,eax
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC,                         // padding
      0x53,                         // uses: push rbx
      0xE8, 0xDA, 0xFF, 0xFF, 0xFF, // call optslice
      0x48, 0x85, 0xC0,             // test rax,rax
      0x74, 0x05,                   // je uses+0x10
      0x48, 0x89, 0xD0,             // mov rax,rdx
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0x31, 0xC0,                   // xor eax,eax
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC,                         // padding
      0x53,                         // bad: push rbx
      0xE8, 0xBA, 0xFF, 0xFF, 0xFF, // call optslice
      0x48, 0x89, 0xD0,             // mov rax,rdx
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x8D, 0x05, 0x99, 0xFF, 0xFF, 0xFF,             // taken: lea
                                                // rax,[rip+0xffffffffffffff99]
                                                // # 10 <optslice>
      0xC3,                                           // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                                           // fwd: push rbx
      0xE8, 0x8A, 0xFF, 0xFF, 0xFF,                   // call optslice
      0x5B,                                           // pop rbx
      0xC3,                                           // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                                           // fwduse: push rbx
      0x48, 0x89, 0xFB,                               // mov rbx,rdi
      0xE8, 0xE7, 0xFF, 0xFF, 0xFF,                   // call fwd
      0x48, 0x89, 0x03,                               // mov [rbx],rax
      0x48, 0x89, 0x53, 0x08,                         // mov [rbx+0x8],rdx
      0x5B,                                           // pop rbx
      0xC3,                                           // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC,                   // padding
      0x53,                         // uses2: push rbx
      0xE8, 0x5A, 0xFF, 0xFF, 0xFF, // call optslice
      0x48, 0x85, 0xC0,             // test rax,rax
      0x74, 0x05,                   // je uses2+0x10
      0x48, 0x89, 0xD0,             // mov rax,rdx
      0xEB, 0x02,                   // jmp uses2+0x12
      0x31, 0xD2,                   // xor edx,edx
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC,                         // padding
      0x53,                         // uses3: push rbx
      0xE8, 0x3A, 0xFF, 0xFF, 0xFF, // call optslice
      0x48, 0x85, 0xC0,             // test rax,rax
      0x75, 0x02,                   // jne dd <uses3+0xd>
      0x31, 0xD2,                   // xor edx,edx
      0x48, 0x89, 0xD0,             // mov rax,rdx
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC,                   // padding
      0x53,                         // swapped: push rbx
      0xE8, 0x1A, 0xFF, 0xFF, 0xFF, // call optslice
      0x48, 0x89, 0xD1,             // mov rcx,rdx
      0x48, 0x85, 0xC0,             // test rax,rax
      0x74, 0x02,                   // je swapped+0x10
      0x31, 0xC9,                   // xor ecx,ecx
      0x48, 0x89, 0xC8,             // mov rax,rcx
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC,                         // padding
      0x53,                         // late: push rbx
      0xE8, 0xFA, 0xFE, 0xFF, 0xFF, // call optslice
      0x48, 0x85, 0xC0,             // test rax,rax
      0x74, 0x01,                   // je late+0xc
      0x90,                         // nop
      0x48, 0x89, 0xD0,             // mov rax,rdx
      0x5B,                         // pop rbx
      0xC3                          // ret
  };
  using Functions = std::vector<std::pair<va_t, const char *>>;
  enum class Escape { None, Data, Bytes, Export, StaticSymbol, Entry };
  // The C of a run over all the functions of an image that holds the code
  // of start, optslice and the uses functions, \p Named's, and that of
  // \p Unnamed, which no symbol names, where \p How hands optslice's address
  // out, by HighC or the LLVM route, or the reason the run fails.
  const auto Whole = [&](Functions Named, std::vector<va_t> Unnamed = {},
                         Escape How = Escape::None, bool LLVM = false) {
    Named.insert(Named.begin(), {{Start, "start"},
                                 {OptSlice, "optslice"},
                                 {Uses, "uses"},
                                 {Uses2, "uses2"},
                                 {Uses3, "uses3"}});
    const std::vector<va_t> Entries = {Start, Hidden, OptSlice, Uses,
                                       Bad,   Taken,  Fwd,      FwdUse,
                                       Uses2, Uses3,  Swapped,  Late};
    std::vector<uint8_t> Bytes(Code.size(), 0xCC);
    for (size_t I = 0; I < Entries.size(); ++I) {
      const auto Names = [&](const std::pair<va_t, const char *> &Function) {
        return Function.first == Entries[I];
      };
      if (!llvm::is_contained(Unnamed, Entries[I]) &&
          llvm::none_of(Named, Names))
        continue;
      const size_t From = Entries[I] - Text;
      const size_t To =
          I + 1 < Entries.size() ? Entries[I + 1] - Text : Code.size();
      std::copy(Code.begin() + From, Code.begin() + To, Bytes.begin() + From);
    }
    BinaryImage Img = makeImportImage(Bytes, Named, {});
    if (How == Escape::Data || How == Escape::Bytes) {
      // An image at its link-time addresses needs no relocation there; in
      // one a loader moves, the bytes are no pointer without one (a
      // relocation's own addend).
      Img.LoadsAtLinkAddress = How == Escape::Data;
      Segment Data;
      Data.Name = ".data";
      Data.VA = 0x404000;
      for (unsigned Byte = 0; Byte < 8; ++Byte)
        Data.Data.push_back(static_cast<uint8_t>(OptSlice >> (8 * Byte)));
      Data.Size = Data.FileSz = Data.Data.size();
      Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
      Img.Segments.push_back(std::move(Data));
    }
    if (How == Escape::Export || How == Escape::StaticSymbol)
      Img.Exports.push_back(
          {"optslice", 0, OptSlice, How == Escape::StaticSymbol});
    if (How == Escape::Entry)
      Img.Entry = OptSlice;
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    Opts.LiftMode = Opts.SourceProjection = LLVM;
    std::string Source;
    try {
      auto Result = Pipeline().run(Img, Ctx, Opts);
      if (!Result.Success)
        return Result.Error;
      llvm::raw_string_ostream OS(Source);
      CEmitterOptions Options;
      Options.TheArch = Img.Arch;
      Options.Format = Img.Format;
      Options.Image = &Img;
      EXPECT_TRUE(LLVM ? Result.LlvmModule &&
                             LLVMCEmitter().emit(*Result.LlvmModule, OS,
                                                 Options, nullptr, &Img)
                       : HighCEmitter().emit(Result.HighFuncs, OS, Options));
    } catch (const std::exception &Error) {
      return std::string(Error.what());
    }
    return Source;
  };
  const auto Refused = [](const std::string &Source) {
    return Source.find("cannot recover the high register") != std::string::npos;
  };
  const std::string Kept = Whole({});
  ASSERT_FALSE(body(Kept, "optslice").empty()) << Kept;
  EXPECT_EQ(body(Kept, "uses").find("__builtin_trap"), std::string::npos)
      << Kept;
  EXPECT_EQ(body(Kept, "uses2").find("__builtin_trap"), std::string::npos)
      << Kept;
  for (const Functions &Readers :
       {Functions{{Bad, "bad"}}, Functions{{Swapped, "swapped"}},
        Functions{{Late, "late"}}, Functions{{Taken, "taken"}},
        Functions{{Fwd, "fwd"}, {FwdUse, "fwduse"}}}) {
    SCOPED_TRACE(Readers.front().second);
    const std::string Source = Whole(Readers);
    EXPECT_TRUE(Refused(Source)) << Source;
  }
  const std::string Unconverted = Whole({}, {Hidden});
  EXPECT_TRUE(Refused(Unconverted)) << Unconverted;
  for (const Escape How : {Escape::Data, Escape::Export, Escape::Entry}) {
    SCOPED_TRACE(static_cast<int>(How));
    const std::string Source = Whole({}, {}, How);
    EXPECT_TRUE(Refused(Source)) << Source;
  }
  // A global only the static symbol table names is no export others call,
  // nor are an address's bytes a pointer in an image a loader moves.
  for (const Escape How : {Escape::StaticSymbol, Escape::Bytes}) {
    SCOPED_TRACE(static_cast<int>(How));
    const std::string Source = Whole({}, {}, How);
    EXPECT_FALSE(body(Source, "optslice").empty()) << Source;
  }
  // The LLVM route gives the half zero on the same terms, and elsewhere
  // marks it as no recovered value.
  const std::string Lifted = Whole({}, {}, Escape::None, /*LLVM=*/true);
  const std::string LiftedBody = body(Lifted, "optslice");
  ASSERT_FALSE(LiftedBody.empty()) << Lifted;
  EXPECT_EQ(LiftedBody.find("__builtin_trap"), std::string::npos) << Lifted;
  const std::string LiftedBad = Whole({{Bad, "bad"}}, {}, Escape::None, true);
  EXPECT_NE(body(LiftedBad, "optslice").find("__builtin_trap"),
            std::string::npos)
      << LiftedBad;
}

TEST(SysVCallContract, ANoneJoinedWithTheSliceIsReadOnlyPastItsTest) {
  // optjoin returns an Option<&[u8]> through one ret: (p + 8, *p), or None,
  // whose path sets RAX to zero and leaves RDX as it came.  usesj reads the
  // length only past `test rax, rax`, so RDX on None's path is zero rather
  // than an unknown value; where badj reads it untested, it stays unknown.
  // optodd and opttwo leave RDX on two paths, which give RAX zero and p, or
  // zero and one, so a caller testing RAX still reads it on one of them.
  constexpr va_t Start = Text, OptJoin = Text + 0x10, UsesJ = Text + 0x30,
                 BadJ = Text + 0x50, OptOdd = Text + 0x70,
                 UsesOdd = Text + 0x90, OptTwo = Text + 0xB0,
                 UsesTwo = Text + 0xD0;
  const std::vector<uint8_t> Code = {
      0xC3, // start: ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x8B, 0x0F,       // optjoin: mov rcx,[rdi]
      0x31, 0xC0,             // xor eax,eax
      0x48, 0x85, 0xC9,       // test rcx,rcx
      0x74, 0x07,             // je optjoin+0x11
      0x48, 0x8D, 0x47, 0x08, // lea rax,[rdi+0x8]
      0x48, 0x89, 0xCA,       // mov rdx,rcx
      0xC3,                   // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC,             // padding
      0x53,                         // usesj: push rbx
      0xE8, 0xDA, 0xFF, 0xFF, 0xFF, // call optjoin
      0x48, 0x85, 0xC0,             // test rax,rax
      0x74, 0x05,                   // je usesj+0x10
      0x48, 0x89, 0xD0,             // mov rax,rdx
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0x31, 0xC0,                   // xor eax,eax
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC,                         // padding
      0x53,                         // badj: push rbx
      0xE8, 0xBA, 0xFF, 0xFF, 0xFF, // call optjoin
      0x48, 0x89, 0xD0,             // mov rax,rdx
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x8B, 0x0F,             // optodd: mov rcx,[rdi]
      0x31, 0xC0,                   // xor eax,eax
      0x48, 0x85, 0xC9,             // test rcx,rcx
      0x74, 0x10,                   // je optodd+0x1a
      0x48, 0x89, 0xF8,             // mov rax,rdi
      0x48, 0x83, 0xF9, 0x01,       // cmp rcx,0x1
      0x74, 0x07,                   // je optodd+0x1a
      0x48, 0x8D, 0x47, 0x08,       // lea rax,[rdi+0x8]
      0x48, 0x89, 0xCA,             // mov rdx,rcx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                         // usesodd: push rbx
      0xE8, 0xDA, 0xFF, 0xFF, 0xFF, // call optodd
      0x48, 0x85, 0xC0,             // test rax,rax
      0x74, 0x03,                   // je usesodd+0xe
      0x48, 0x89, 0xD0,             // mov rax,rdx
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x8B, 0x0F,             // opttwo: mov rcx,[rdi]
      0x31, 0xC0,                   // xor eax,eax
      0x48, 0x85, 0xC9,             // test rcx,rcx
      0x74, 0x12,                   // je opttwo+0x1c
      0xB8, 0x01, 0x00, 0x00, 0x00, // mov eax,0x1
      0x48, 0x83, 0xF9, 0x01,       // cmp rcx,0x1
      0x74, 0x07,                   // je opttwo+0x1c
      0x48, 0x8D, 0x47, 0x08,       // lea rax,[rdi+0x8]
      0x48, 0x89, 0xCA,             // mov rdx,rcx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC,             // padding
      0x53,                         // usestwo: push rbx
      0xE8, 0xDA, 0xFF, 0xFF, 0xFF, // call opttwo
      0x48, 0x85, 0xC0,             // test rax,rax
      0x74, 0x03,                   // je usestwo+0xe
      0x48, 0x89, 0xD0,             // mov rax,rdx
      0x5B,                         // pop rbx
      0xC3                          // ret
  };
  const auto Whole = [&](std::vector<std::pair<va_t, const char *>> Named) {
    Named.insert(Named.begin(),
                 {{Start, "start"}, {OptJoin, "optjoin"}, {UsesJ, "usesj"}});
    std::vector<uint8_t> Bytes = Code;
    for (const va_t Extra : {BadJ, OptOdd, UsesOdd, OptTwo, UsesTwo})
      if (llvm::none_of(Named, [&](const std::pair<va_t, const char *> &F) {
            return F.first == Extra;
          }))
        std::fill(Bytes.begin() + (Extra - Text),
                  Bytes.begin() +
                      std::min<size_t>(Extra - Text + 0x20, Bytes.size()),
                  0xCC);
    const BinaryImage Img = makeImportImage(Bytes, Named, {});
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    std::string Source;
    try {
      auto Result = Pipeline().run(Img, Ctx, Opts);
      if (!Result.Success)
        return Result.Error;
      llvm::raw_string_ostream OS(Source);
      CEmitterOptions Options;
      Options.TheArch = Img.Arch;
      Options.Format = Img.Format;
      Options.Image = &Img;
      EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
    } catch (const std::exception &Error) {
      return std::string(Error.what());
    }
    return Source;
  };
  const std::string Kept = Whole({});
  const std::string Body = body(Kept, "optjoin");
  ASSERT_FALSE(Body.empty()) << Kept;
  EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Kept;
  EXPECT_EQ(body(Kept, "usesj").find("__builtin_trap"), std::string::npos)
      << Kept;
  const std::string Read = Whole({{BadJ, "badj"}});
  EXPECT_NE(body(Read, "optjoin").find("__builtin_trap"), std::string::npos)
      << Read;
  for (const auto &[Callee, Caller] :
       {std::pair{std::pair{OptOdd, "optodd"}, std::pair{UsesOdd, "usesodd"}},
        std::pair{std::pair{OptTwo, "opttwo"},
                  std::pair{UsesTwo, "usestwo"}}}) {
    SCOPED_TRACE(Callee.second);
    const std::string Source = Whole({Callee, Caller});
    EXPECT_NE(body(Source, Callee.second).find("__builtin_trap"),
              std::string::npos)
        << Source;
  }
}

TEST(SysVCallContract, AFlagTestedByABitOrAHalfACallLeftIsUnread) {
  // optbyte returns an Option<u8> as an AL flag and a DL value, and leaves
  // RDX as it came where p is null; usebyte reads DL only past `test al, 1`.
  // grow returns Ok as RAX -1 with RDX as inner left it, and usegrow reads
  // RDX only where RAX is not -1.  Neither unknown half is read, and each is
  // zero; where badbyte reads DL with the flag clear, optbyte's stays unknown.
  constexpr va_t Start = Text, OptByte = Text + 0x10, UseByte = Text + 0x30,
                 BadByte = Text + 0x50, Grow = Text + 0x70, Inner = Text + 0xA0,
                 UseGrow = Text + 0xB0;
  const std::vector<uint8_t> Code = {
      0xC3, // start: ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC,             // padding
      0x48, 0x85, 0xFF,                         // optbyte: test rdi,rdi
      0x74, 0x0E,                               // je optbyte+0x13
      0x48, 0x8B, 0x17,                         // mov rdx,QWORD PTR [rdi]
      0x48, 0x81, 0xFA, 0x00, 0x01, 0x00, 0x00, // cmp rdx,0x100
      0x0F, 0x92, 0xC0,                         // setb al
      0xC3,                                     // ret
      0x31, 0xC0,                               // xor eax,eax
      0xC3,                                     // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                         // usebyte: push rbx
      0xE8, 0xDA, 0xFF, 0xFF, 0xFF, // call optbyte
      0xA8, 0x01,                   // test al,0x1
      0x74, 0x05,                   // je usebyte+0xf
      0x0F, 0xB6, 0xC2,             // movzx eax,dl
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xB8, 0xFF, 0x00, 0x00, 0x00, // mov eax,0xff
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                         // badbyte: push rbx
      0xE8, 0xBA, 0xFF, 0xFF, 0xFF, // call optbyte
      0xA8, 0x01,                   // test al,0x1
      0x75, 0x05,                   // jne badbyte+0xf
      0x0F, 0xB6, 0xC2,             // movzx eax,dl
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xB8, 0xFF, 0x00, 0x00, 0x00, // mov eax,0xff
      0x5B,                         // pop rbx
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                                     // grow: push rbx
      0x48, 0x89, 0xFB,                         // mov rbx,rdi
      0xE8, 0x27, 0x00, 0x00, 0x00,             // call inner
      0x80, 0x3B, 0x00,                         // cmp BYTE PTR [rbx],0x0
      0x74, 0x0A,                               // je grow+0x18
      0x48, 0x8B, 0x43, 0x08,                   // mov rax,QWORD PTR [rbx+0x8]
      0x48, 0x8B, 0x53, 0x10,                   // mov rdx,QWORD PTR [rbx+0x10]
      0x5B,                                     // pop rbx
      0xC3,                                     // ret
      0x48, 0xC7, 0xC0, 0xFF, 0xFF, 0xFF, 0xFF, // mov rax,0xffffffffffffffff
      0x5B,                                     // pop rbx
      0xC3,                                     // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x8D, 0x14, 0x7F,       // inner: lea rdx,[rdi+rdi*2]
      0x88, 0x17,                   // mov BYTE PTR [rdi],dl
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x53,                                                 // usegrow: push rbx
      0xE8, 0xBA, 0xFF, 0xFF, 0xFF,                         // call grow
      0x48, 0x83, 0xF8, 0xFF, // cmp rax,0xffffffffffffffff
      0x74, 0x05,             // je usegrow+0x11
      0x48, 0x89, 0xD0,       // mov rax,rdx
      0x5B,                   // pop rbx
      0xC3,                   // ret
      0x31, 0xC0,             // xor eax,eax
      0x5B,                   // pop rbx
      0xC3                    // ret
  };
  const auto Whole = [&](std::vector<std::pair<va_t, const char *>> Named) {
    Named.insert(Named.begin(), {{Start, "start"},
                                 {OptByte, "optbyte"},
                                 {UseByte, "usebyte"},
                                 {Grow, "grow"},
                                 {Inner, "inner"},
                                 {UseGrow, "usegrow"}});
    std::vector<uint8_t> Bytes = Code;
    if (llvm::none_of(Named, [&](const std::pair<va_t, const char *> &F) {
          return F.first == BadByte;
        }))
      std::fill(Bytes.begin() + (BadByte - Text), Bytes.begin() + (Grow - Text),
                0xCC);
    const BinaryImage Img = makeImportImage(Bytes, Named, {});
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    std::string Source;
    try {
      auto Result = Pipeline().run(Img, Ctx, Opts);
      if (!Result.Success)
        return Result.Error;
      llvm::raw_string_ostream OS(Source);
      CEmitterOptions Options;
      Options.TheArch = Img.Arch;
      Options.Format = Img.Format;
      Options.Image = &Img;
      EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
    } catch (const std::exception &Error) {
      return std::string(Error.what());
    }
    return Source;
  };
  const std::string Kept = Whole({});
  for (const char *Name : {"optbyte", "usebyte", "grow", "usegrow"}) {
    SCOPED_TRACE(Name);
    const std::string Body = body(Kept, Name);
    ASSERT_FALSE(Body.empty()) << Kept;
    EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Kept;
  }
  const std::string Read = Whole({{BadByte, "badbyte"}});
  EXPECT_TRUE(Read.find("cannot recover") != std::string::npos ||
              body(Read, "optbyte").find("__builtin_trap") != std::string::npos)
      << Read;
}

TEST(SysVCallContract, ACallAfterAPairEndsTheReadsOfWhatItClobbers) {
  // handsback passes pairof's RAX:RDX pair to takes2 and returns takes2's
  // RAX from another block; afterlen calls malloc in a later block and then
  // reads RDX, which malloc clobbers.  Neither reads pairof's pair there.
  constexpr va_t PairOf = Text, Takes2 = Text + 0x10, HandsBack = Text + 0x20,
                 AfterLen = Text + 0x50, MallocStub = Text + 0x80;
  const std::vector<uint8_t> Code =
      {
          0x48, 0x89, 0xF8, // pairof: mov rax,rdi
          0x48, 0x89, 0xF2, // mov rdx,rsi
          0xC3,             // ret
          0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
          0x48, 0x8D, 0x04, 0x37, // takes2: lea rax,[rdi+rsi*1]
          0xC3,                   // ret
          0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
          0xCC, 0xCC,                   // padding
          0x53,                         // handsback: push rbx
          0x48, 0x89, 0xD3,             // mov rbx,rdx
          0xE8, 0xD7, 0xFF, 0xFF, 0xFF, // call pairof
          0x48, 0x89, 0xC7,             // mov rdi,rax
          0x48, 0x89, 0xD6,             // mov rsi,rdx
          0xE8, 0xDC, 0xFF, 0xFF, 0xFF, // call takes2
          0x48, 0x85, 0xDB,             // test rbx,rbx
          0x74, 0x02,                   // je handsback+0x1b
          0x5B,                         // pop rbx
          0xC3,                         // ret
          0xB8, 0x07, 0x00, 0x00, 0x00, // mov eax,0x7
          0x5B,                         // pop rbx
          0xC3,                         // ret
          0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
          0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
          0x53,                         // afterlen: push rbx
          0xE8, 0xAA, 0xFF, 0xFF, 0xFF, // call pairof
          0x48, 0x89, 0xC3,             // mov rbx,rax
          0x48, 0x89, 0xD7,             // mov rdi,rdx
          0x48, 0x85, 0xDB,             // test rbx,rbx
          0x74, 0x0A,                   // je afterlen+0x1b
          0xE8, 0x1A, 0x00, 0x00, 0x00, // call lenstub
          0x48, 0x01, 0xD0,             // add rax,rdx
          0x5B,                         // pop rbx
          0xC3,                         // ret
          0x31, 0xC0,                   // xor eax,eax
          0x5B,                         // pop rbx
          0xC3,                         // ret
          0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
          0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
          0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC // malloc's stub (makeImportImage)
      };
  const BinaryImage Img = makeImportImage(Code,
                                          {{PairOf, "pairof"},
                                           {Takes2, "takes2"},
                                           {HandsBack, "handsback"},
                                           {AfterLen, "afterlen"}},
                                          {{MallocStub, "malloc"}});
  const std::string Source =
      liftEntries(Img, {PairOf, Takes2, HandsBack, AfterLen});
  const std::string Hands = body(Source, "handsback");
  const size_t Assign = Hands.find(" = takes2(");
  ASSERT_NE(Assign, std::string::npos) << Source;
  const size_t Name = Hands.find_last_of(" \n", Assign - 1) + 1;
  EXPECT_NE(Hands.find("return " + Hands.substr(Name, Assign - Name) + ";"),
            std::string::npos)
      << Source;
  const std::string After = body(Source, "afterlen");
  const size_t Call = After.find("malloc(");
  ASSERT_NE(Call, std::string::npos) << Source;
  const size_t Return = After.find("return", Call);
  ASSERT_NE(Return, std::string::npos) << Source;
  // What malloc left in RDX is no value this code computed.
  EXPECT_NE(After.substr(Return, After.find(';', Return) - Return)
                .find("__builtin_trap()"),
            std::string::npos)
      << Source;
}

TEST(SysVCallContract, ADoubleOnlyAMathImportReadsIsTheResult) {
  // value loads *p into XMM0, then EAX takes the flag it stores; check
  // hands value's double back after reloading the flag into EAX, as lua's
  // luaL_checknumber does; sinner passes check's double to sin, whose
  // header declares one double parameter and nothing else, while the C
  // library tables leave it to the math library.  That argument is the
  // only read of check's result, on either route.
  constexpr va_t Value = Text, Check = Text + 0x20, Sinner = Text + 0x40,
                 Sin = Text + 0x60;
  const std::vector<uint8_t> Code = {
      0xF2, 0x0F, 0x10, 0x07,       // value: movsd xmm0, [rdi]
      0xB8, 0x01, 0x00, 0x00, 0x00, // mov eax, 1
      0x89, 0x06,                   // mov [rsi], eax
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x83, 0xEC, 0x18,       // check: sub rsp, 24
      0x48, 0x8D, 0x74, 0x24, 0x0C, // lea rsi, [rsp+12]
      0xE8, 0xD2, 0xFF, 0xFF, 0xFF, // call value
      0x8B, 0x44, 0x24, 0x0C,       // mov eax, [rsp+12]
      0x48, 0x83, 0xC4, 0x18,       // add rsp, 24
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x83, 0xEC, 0x08,       // sinner: sub rsp, 8
      0xE8, 0xD7, 0xFF, 0xFF, 0xFF, // call check
      0xE8, 0x12, 0x00, 0x00, 0x00, // call sin
      0xF2, 0x0F, 0x2C, 0xC0,       // cvttsd2si eax, xmm0
      0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC};                  // sin's stub
  const BinaryImage Img = makeImportImage(
      Code, {{Value, "value"}, {Check, "check"}, {Sinner, "sinner"}},
      {{Sin, "sin"}});
  const auto *Header = types::headerLibrary(types::HeaderLibrary::LinuxX64);
  ASSERT_NE(Header, nullptr);
  auto Types = std::make_shared<types::TypeLibrary>(Header->dataModel());
  types::mergeHeaderTypes(*Types, *Header);
  EmptyDebug Empty;
  sdk::LocalTypesDebugContext Debug(Empty, Types, {}, nullptr,
                                    {types::HeaderLibrary::LinuxX64});
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Value, Check, Sinner};
    Options.LiftMode = LLVM;
    Options.SourceProjection = LLVM;
    auto Result = Pipeline().run(Img, Context, Options, &Debug);
    ASSERT_TRUE(Result.Success) << Result.Error;
    CEmitterOptions EmitOptions;
    EmitOptions.TheArch = Img.Arch;
    EmitOptions.Format = Img.Format;
    EmitOptions.Image = &Img;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Result.LlvmModule, Out, EmitOptions,
                                           nullptr, &Img)
                     : HighCEmitter().emit(Result.HighFuncs, Out, EmitOptions));
    const std::string Caller = body(Source, "sinner");
    ASSERT_FALSE(Caller.empty()) << Source;
    // The argument sin takes is what check returned: no trap, and no zero
    // standing for the result of a call that returns nothing.
    EXPECT_EQ(Caller.find("__builtin_trap"), std::string::npos) << Source;
    EXPECT_EQ(Caller.find(")0)"), std::string::npos) << Source;
    EXPECT_EQ(Source.find("\nvoid check("), std::string::npos) << Source;
  }
}

TEST(SysVCallContract, AnIntegerAJoinHandsBackKeepsItsFunctionNoFloat) {
  // inner loads *p into XMM0 and sets EAX to 1.  outer returns inner(p)
  // where c is set and 0 otherwise, through one shared return, so its
  // result is a join of inner's integer and the zero; reader tests outer's
  // EAX, which reads inner's integer, though xreader reads its double.
  constexpr va_t Inner = Text, Outer = Text + 0x10, Reader = Text + 0x30,
                 XReader = Text + 0x50;
  const std::vector<uint8_t> Code = {
      0xF2, 0x0F, 0x10, 0x07,             // inner: movsd xmm0, [rdi]
      0xB8, 0x01, 0x00, 0x00, 0x00,       // mov eax, 1
      0xC3,                               // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x83, 0xEC, 0x08,             // outer: sub rsp, 8
      0x31, 0xC0,                         // xor eax, eax
      0x85, 0xF6,                         // test esi, esi
      0x74, 0x05,                         // je done
      0xE8, 0xE1, 0xFF, 0xFF, 0xFF,       // call inner
      0x48, 0x83, 0xC4, 0x08,             // done: add rsp, 8
      0xC3,                               // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC,                         // padding
      0x48, 0x83, 0xEC, 0x08,       // reader: sub rsp, 8
      0xE8, 0xD7, 0xFF, 0xFF, 0xFF, // call outer
      0x85, 0xC0,                   // test eax, eax
      0x0F, 0x95, 0xC0,             // setne al
      0x0F, 0xB6, 0xC0,             // movzx eax, al
      0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x83, 0xEC, 0x08,       // xreader: sub rsp, 8
      0xE8, 0xA7, 0xFF, 0xFF, 0xFF, // call inner
      0xF2, 0x0F, 0x2C, 0xC0,       // cvttsd2si eax, xmm0
      0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
      0xC3};                        // ret
  const BinaryImage Img = makeImportImage(Code,
                                          {{Inner, "inner"},
                                           {Outer, "outer"},
                                           {Reader, "reader"},
                                           {XReader, "xreader"}},
                                          {});
  const std::string Source = liftEntries(Img, {Inner, Outer, Reader, XReader});
  EXPECT_EQ(Source.find("\ndouble inner("), std::string::npos) << Source;
}

TEST(SysVCallContract, AReturnAfterAnImportCallHoldsNoEarlierFloat) {
  // mixed loads *p into XMM0 and returns it, but where q is 0 it returns
  // after calling ext, an import that leaves XMM0 as it likes; use reads
  // the double.  The load types mixed `double`; the return after the call
  // is no copy of the load, which ext may have overwritten.
  constexpr va_t Mixed = Text, Use = Text + 0x20, Ext = Text + 0x40;
  const std::vector<uint8_t> Code = {
      0xF2, 0x0F, 0x10, 0x07,       // mixed: movsd xmm0, [rdi]
      0x48, 0x85, 0xF6,             // test rsi, rsi
      0x74, 0x01,                   // je call_ext
      0xC3,                         // ret
      0x48, 0x83, 0xEC, 0x08,       // call_ext: sub rsp, 8
      0xE8, 0x2D, 0x00, 0x00, 0x00, // call ext
      0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
      0xC3,                         // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x83, 0xEC, 0x08,                         // use: sub rsp, 8
      0xE8, 0xD7, 0xFF, 0xFF, 0xFF,                   // call mixed
      0xF2, 0x0F, 0x2C, 0xC0,                         // cvttsd2si eax, xmm0
      0x48, 0x83, 0xC4, 0x08,                         // add rsp, 8
      0xC3,                                           // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,  // padding
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC}; // ext's stub
  const BinaryImage Img =
      makeImportImage(Code, {{Mixed, "mixed"}, {Use, "use"}}, {{Ext, "ext"}});
  const std::string Source = liftEntries(Img, {Mixed, Use});
  const std::string Body = body(Source, "mixed");
  ASSERT_FALSE(Body.empty()) << Source;
  const size_t Call = Body.rfind("ext(");
  ASSERT_NE(Call, std::string::npos) << Body;
  const size_t Return = Body.find("return", Call);
  ASSERT_NE(Return, std::string::npos) << Body;
  const size_t End = Body.find(';', Return);
  const std::string AfterCall = Body.substr(Return, End - Return);
  const size_t First = Body.find("return");
  const std::string Loaded = Body.substr(First, Body.find(';', First) - First);
  EXPECT_NE(AfterCall, Loaded) << Body;
}

TEST(SysVCallContract, WhatAStackProtectorCheckLeavesIsNoResult) {
  // half(v) and bump(p) are protected as GCC protects them: each keeps the
  // thread's guard in its frame and, before it returns, loads that copy
  // into RAX and subtracts the live guard, leaving for __stack_chk_fail
  // where they differ.  The difference is no value: GCC makes it in RAX
  // where the function returns none there.  half returns the double it
  // left in XMM0 and bump returns nothing.
  constexpr va_t Half = Text, Bump = Text + 0x40, Fail = Text + 0x100;
  std::vector<uint8_t> Code(0x110, 0xCC);
  put(Code, Half,
      {0x55,                                                 // push rbp
       0x48, 0x89, 0xE5,                                     // mov rbp, rsp
       0x48, 0x83, 0xEC, 0x10,                               // sub rsp, 0x10
       0x64, 0x48, 0x8B, 0x04, 0x25, 0x28, 0x00, 0x00, 0x00, // mov rax, fs:0x28
       0x48, 0x89, 0x45, 0xF8,                               // mov [rbp-8], rax
       0xF2, 0x48, 0x0F, 0x2A, 0xC7, // cvtsi2sd xmm0, rdi
       0xF2, 0x0F, 0x11, 0x45, 0xF0, // movsd [rbp-0x10], xmm0
       0xF2, 0x0F, 0x10, 0x45, 0xF0, // movsd xmm0, [rbp-0x10]
       0x48, 0x8B, 0x45, 0xF8,       // mov rax, [rbp-8]
       0x64, 0x48, 0x2B, 0x04, 0x25, 0x28, 0x00, 0x00, 0x00, // sub rax, fs:0x28
       0x75, 0x02,                                           // jne fail
       0xC9,                                                 // leave
       0xC3,                                                 // ret
       0xE8, 0xC6, 0x00, 0x00, 0x00}); // call __stack_chk_fail
  put(Code, Bump,
      {0x55,                                                 // push rbp
       0x48, 0x89, 0xE5,                                     // mov rbp, rsp
       0x48, 0x83, 0xEC, 0x10,                               // sub rsp, 0x10
       0x64, 0x48, 0x8B, 0x04, 0x25, 0x28, 0x00, 0x00, 0x00, // mov rax, fs:0x28
       0x48, 0x89, 0x45, 0xF8,                               // mov [rbp-8], rax
       0x48, 0x83, 0x07, 0x01,                               // add [rdi], 1
       0x48, 0x8B, 0x45, 0xF8,                               // mov rax, [rbp-8]
       0x64, 0x48, 0x2B, 0x04, 0x25, 0x28, 0x00, 0x00, 0x00, // sub rax, fs:0x28
       0x75, 0x02,                                           // jne fail
       0xC9,                                                 // leave
       0xC3,                                                 // ret
       0xE8, 0x91, 0x00, 0x00, 0x00}); // call __stack_chk_fail
  put(Code, Fail, {0xC3});             // the stub
  const BinaryImage Img = makeImportImage(
      Code, {{Half, "half"}, {Bump, "bump"}}, {{Fail, "__stack_chk_fail"}});
  const std::string Source = liftEntries(Img, {Half, Bump});
  EXPECT_NE(Source.find("\ndouble half("), std::string::npos) << Source;
  EXPECT_NE(Source.find("\nvoid bump("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
}

TEST(SysVCallContract, AJumpToAFloatFunctionAfterAFloatWriteReturnsItsResult) {
  // value(p, fn) loads a double into XMM0, returns it where p[0] is zero,
  // and otherwise jumps to conv, which returns a double and calls through
  // fn, so no summary lists its arguments: as sqlite3VdbeRealValue jumps to
  // memRealValue.  The caller's SSA holds XMM0 by then, so the jump's
  // result takes the value it has for the register after the call, and the
  // return must read that same value.
  constexpr va_t Conv = Text, Value = Text + 0x10;
  std::vector<uint8_t> Code(0x30, 0xCC);
  put(Code, Conv,
      {0x48, 0x83, 0xEC, 0x08, // sub rsp, 8
       0xFF, 0xD6,             // call rsi
       0xF2, 0x0F, 0x58, 0xC0, // addsd xmm0, xmm0
       0x48, 0x83, 0xC4, 0x08, // add rsp, 8
       0xC3});                 // ret
  put(Code, Value,
      {0x48, 0x8B, 0x07,             // mov rax, [rdi]
       0xF2, 0x0F, 0x10, 0x47, 0x08, // movsd xmm0, [rdi+8]
       0x48, 0x85, 0xC0,             // test rax, rax
       0x75, 0x01,                   // jne convert
       0xC3,                         // ret
       0x48, 0x89, 0xC7,             // convert: mov rdi, rax
       0xEB, 0xDD});                 // jmp conv
  const BinaryImage Img =
      makeImportImage(Code, {{Conv, "conv"}, {Value, "value"}}, {});
  const std::string Source = liftEntries(Img, {Conv, Value});
  EXPECT_NE(Source.find("\ndouble value("), std::string::npos) << Source;
  const std::string Body = body(Source, "value");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Body;
  EXPECT_NE(Body.find("return conv("), std::string::npos) << Body;
}

TEST(SysVCallContract, AReturnThatHoldsACalleesLeftoverReturnsNoFloat) {
  // step's body ends with a double in XMM0 and is typed as returning it.
  // either jumps to step on one path and on the other returns after
  // calling twice, which computes through XMM0 and returns an integer: at
  // that return XMM0 holds what twice left.  A function that returns a
  // float holds one at every return, so either returns none, as sqlite's
  // sumStep, which ends in kahanBabuskaNeumaierStep on one path only.
  constexpr va_t Step = Text, Twice = Text + 0x10, Either = Text + 0x30;
  std::vector<uint8_t> Code(0x50, 0xCC);
  put(Code, Step,
      {0xF2, 0x0F, 0x58, 0x07, // addsd xmm0, [rdi]
       0xF2, 0x0F, 0x11, 0x07, // movsd [rdi], xmm0
       0xC3});                 // ret
  put(Code, Twice,
      {0xF2, 0x48, 0x0F, 0x2A, 0x07,               // cvtsi2sd xmm0, [rdi]
       0xF2, 0x0F, 0x58, 0xC0,                     // addsd xmm0, xmm0
       0xF2, 0x48, 0x0F, 0x2C, 0xC0,               // cvttsd2si rax, xmm0
       0x48, 0x89, 0x07,                           // mov [rdi], rax
       0xC3});                                     // ret
  put(Code, Either, {0x48, 0x85, 0xD2,             // test rdx, rdx
                     0x74, 0x02,                   // je count
                     0xEB, 0xC9,                   // jmp step
                     0x48, 0x83, 0xEC, 0x08,       // count: sub rsp, 8
                     0x48, 0x89, 0xF7,             // mov rdi, rsi
                     0xE8, 0xCD, 0xFF, 0xFF, 0xFF, // call twice
                     0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
                     0xC3});                       // ret
  const BinaryImage Img = makeImportImage(
      Code, {{Step, "step"}, {Twice, "twice"}, {Either, "either"}}, {});
  const std::string Source = liftEntries(Img, {Step, Twice, Either});
  EXPECT_EQ(Source.find("\ndouble either("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  SCOPED_TRACE(Source);
  compileAndRun(Source + R"(
int main(void) {
  double sum = 1.5;
  int64_t n = 3;
  either((int64_t)&sum, (int64_t)&n, 1, 2.0);
  if (sum != 3.5 || n != 3)
    return 1;
  either((int64_t)&sum, (int64_t)&n, 0, 2.0);
  return sum == 3.5 && n == 6 ? 0 : 2;
}
)");
}

TEST(SysVCallContract, ARegisterACalleeNeverWritesKeepsTheCallersValue) {
  // step(sum, v) and scale(x) write XMM0 and never RAX.  A compiler that
  // has their bodies in view keeps a value in RAX across a call to them
  // (GCC's -fipa-ra, as sqlite's kahanBabuskaNeumaierStepInt64 does): both
  // adds the high part of v, then the low part it left in RAX; mix adds n,
  // which it left there, to what scale returns.  The integer after the
  // call is the caller's, not a result, and the double scale leaves is one,
  // also where wrap only hands it back.
  constexpr va_t Step = Text, Both = Text + 0x10, Scale = Text + 0x40,
                 Mix = Text + 0x50, Wrap = Text + 0x70;
  const std::vector<uint8_t> Code = {
      0xF2, 0x0F, 0x58, 0x07,                   // step: addsd xmm0, [rdi]
      0xF2, 0x0F, 0x11, 0x07,                   // movsd [rdi], xmm0
      0xC3,                                     // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, // padding
      0x48, 0x83, 0xEC, 0x08,                   // both: sub rsp, 8
      0x48, 0x89, 0xF0,                         // mov rax, rsi
      0x25, 0xFF, 0x3F, 0x00, 0x00,             // and eax, 0x3fff
      0x48, 0x29, 0xC6,                         // sub rsi, rax
      0x66, 0x0F, 0xEF, 0xC0,                   // pxor xmm0, xmm0
      0xF2, 0x48, 0x0F, 0x2A, 0xC6,             // cvtsi2sd xmm0, rsi
      0xE8, 0xD3, 0xFF, 0xFF, 0xFF,             // call step
      0x66, 0x0F, 0xEF, 0xC0,                   // pxor xmm0, xmm0
      0xF2, 0x48, 0x0F, 0x2A, 0xC0,             // cvtsi2sd xmm0, rax
      0x48, 0x83, 0xC4, 0x08,                   // add rsp, 8
      0xEB, 0xC4,                               // jmp step
      0xCC, 0xCC, 0xCC, 0xCC,                   // padding
      0xF2, 0x0F, 0x58, 0xC0,                   // scale: addsd xmm0, xmm0
      0xC3,                                     // ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,       // padding
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC,             // padding
      0x48, 0x83, 0xEC, 0x08,                   // mix: sub rsp, 8
      0x48, 0x89, 0xF8,                         // mov rax, rdi
      0xE8, 0xE4, 0xFF, 0xFF, 0xFF,             // call scale
      0x66, 0x0F, 0xEF, 0xC9,                   // pxor xmm1, xmm1
      0xF2, 0x48, 0x0F, 0x2A, 0xC8,             // cvtsi2sd xmm1, rax
      0xF2, 0x0F, 0x58, 0xC1,                   // addsd xmm0, xmm1
      0x48, 0x83, 0xC4, 0x08,                   // add rsp, 8
      0xC3,                                     // ret
      0xCC, 0xCC,                               // padding
      0x48, 0x83, 0xEC, 0x08,                   // wrap: sub rsp, 8
      0xE8, 0xC7, 0xFF, 0xFF, 0xFF,             // call scale
      0x48, 0x83, 0xC4, 0x08,                   // add rsp, 8
      0xC3};                                    // ret
  const BinaryImage Img = makeImportImage(Code,
                                          {{Step, "step"},
                                           {Both, "both"},
                                           {Scale, "scale"},
                                           {Mix, "mix"},
                                           {Wrap, "wrap"}},
                                          {});
  const std::string Source = liftEntries(Img, {Step, Both, Scale, Mix, Wrap});
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  EXPECT_NE(Source.find("\ndouble scale(double"), std::string::npos) << Source;
  EXPECT_NE(Source.find("\ndouble wrap(double"), std::string::npos) << Source;
  SCOPED_TRACE(Source);
  compileAndRun(Source + R"(
int main(void) {
  double sum = 0.5;
  /* 0x12345 = 0x10000 + 0x2345: the high part, then the low one */
  both((int64_t)&sum, 0x12345);
  if (sum != 74565.5)
    return 1;
  if (mix(3, 1.25) != 5.5)
    return 2;
  return wrap(2.5) == 5.0 ? 0 : 3;
}
)");
}

TEST(SysVCallContract, AValueKeptAcrossACallNeedsNoOtherReader) {
  // turn(p) swaps two words through XMM0 and never writes RAX.  pick keeps
  // its index there across the call and chosen what either of its arms set
  // across two calls: nothing reads the value before the call, and the
  // return is in a block of its own.
  constexpr va_t Turn = Text, Pick = Text + 0x10, Chosen = Text + 0x30;
  std::vector<uint8_t> Code(0x60, 0xCC);
  put(Code, Turn,
      {0xF3, 0x0F, 0x6F, 0x07,       // movdqu xmm0, [rdi]
       0x66, 0x0F, 0xC6, 0xC0, 0x01, // shufpd xmm0, xmm0, 1
       0x0F, 0x11, 0x07,             // movups [rdi], xmm0
       0xC3});                       // ret
  put(Code, Pick,
      {0x53,                         // push rbx
       0x48, 0x89, 0xFB,             // mov rbx, rdi
       0x89, 0xF0,                   // mov eax, esi
       0xE8, 0xE5, 0xFF, 0xFF, 0xFF, // call turn
       0x83, 0xE0, 0x01,             // and eax, 1
       0x48, 0x8B, 0x04, 0xC3,       // mov rax, [rbx+rax*8]
       0x48, 0x85, 0xC0,             // test rax, rax
       0x75, 0x05,                   // jne done
       0xB8, 0x07, 0x00, 0x00, 0x00, // mov eax, 7
       0x5B,                         // done: pop rbx
       0xC3});                       // ret
  put(Code, Chosen,
      {0x53,                         // push rbx
       0x48, 0x89, 0xFB,             // mov rbx, rdi
       0x48, 0x85, 0xF6,             // test rsi, rsi
       0x78, 0x06,                   // js five
       0x48, 0x8D, 0x46, 0x08,       // lea rax, [rsi+8]
       0xEB, 0x05,                   // jmp joined
       0xB8, 0x05, 0x00, 0x00, 0x00, // five: mov eax, 5
       0xE8, 0xB7, 0xFF, 0xFF, 0xFF, // joined: call turn
       0xE8, 0xB2, 0xFF, 0xFF, 0xFF, // call turn
       0x48, 0x85, 0xD2,             // test rdx, rdx
       0x74, 0x03,                   // je last
       0x48, 0x03, 0x03,             // add rax, [rbx]
       0x48, 0x01, 0xD0,             // last: add rax, rdx
       0x5B,                         // pop rbx
       0xC3});                       // ret
  const BinaryImage Img = makeImportImage(
      Code, {{Turn, "turn"}, {Pick, "pick"}, {Chosen, "chosen"}}, {});
  for (const bool LLVMC : {false, true}) {
    const std::string Source = LLVMC
                                   ? liftLLVMCEntries(Img, {Turn, Pick, Chosen})
                                   : liftEntries(Img, {Turn, Pick, Chosen});
    SCOPED_TRACE(Source);
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos);
    compileAndRun(Source + R"(
int main(void) {
  uint64_t words[2] = {11, 0};
  if (pick((void *)words, 1) != 11 || pick((void *)words, 1) != 7)
    return 1;
  if (pick((void *)words, 3) != 11)
    return 2;
  words[0] = 100;
  words[1] = 200;
  if (chosen((void *)words, 4, 0) != 12 || chosen((void *)words, 4, 3) != 115)
    return 3;
  if (chosen((void *)words, -4, 3) != 108 || chosen((void *)words, -4, 0) != 5)
    return 4;
  return words[0] == 100 && words[1] == 200 ? 0 : 5;
}
)");
  }
}

TEST(SysVCallContract, TheVectorCountSetBeforeABranchReachesTheVariadicCall) {
  // report(ctx, fmt, ...) is variadic as GCC builds sqlite3ErrorMsg: it
  // tests AL, saves the eight vector registers for va_arg and calls through
  // a pointer of ctx, so no summary says what it reads.  check clears EAX
  // once, as the result of the path that returns and as the count of the
  // call in the block the branch selects, the way GCC compiles
  // sqlite3ExprCheckHeight.  tested passes the EAX a `test eax, eax; je`
  // has just found zero.  Neither call passes a vector register, so check
  // and tested take two integers, and run and runs, which call them, have
  // no double to pass.
  constexpr va_t Report = Text, Check = Text + 0xA0, Run = Text + 0xD0,
                 Tested = Text + 0xF0, Runs = Text + 0x110;
  std::vector<uint8_t> Code(0x130, 0xCC);
  put(Code, Report,
      {0x55,                                     // push rbp
       0x48, 0x89, 0xE5,                         // mov rbp, rsp
       0x41, 0x54,                               // push r12
       0x49, 0x89, 0xFC,                         // mov r12, rdi
       0x53,                                     // push rbx
       0x48, 0x81, 0xEC, 0xE0, 0x00, 0x00, 0x00, // sub rsp, 0xe0
       0x48, 0x89, 0x95, 0x50, 0xFF, 0xFF, 0xFF, // mov [rbp-0xb0], rdx
       0x48, 0x89, 0x8D, 0x58, 0xFF, 0xFF, 0xFF, // mov [rbp-0xa8], rcx
       0x4C, 0x89, 0x85, 0x60, 0xFF, 0xFF, 0xFF, // mov [rbp-0xa0], r8
       0x4C, 0x89, 0x8D, 0x68, 0xFF, 0xFF, 0xFF, // mov [rbp-0x98], r9
       0x84, 0xC0,                               // test al, al
       0x74, 0x23,                               // je spilled
       0x0F, 0x29, 0x85, 0x70, 0xFF, 0xFF, 0xFF, // movaps [rbp-0x90], xmm0
       0x0F, 0x29, 0x4D, 0x80,                   // movaps [rbp-0x80], xmm1
       0x0F, 0x29, 0x55, 0x90,                   // movaps [rbp-0x70], xmm2
       0x0F, 0x29, 0x5D, 0xA0,                   // movaps [rbp-0x60], xmm3
       0x0F, 0x29, 0x65, 0xB0,                   // movaps [rbp-0x50], xmm4
       0x0F, 0x29, 0x6D, 0xC0,                   // movaps [rbp-0x40], xmm5
       0x0F, 0x29, 0x75, 0xD0,                   // movaps [rbp-0x30], xmm6
       0x0F, 0x29, 0x7D, 0xE0,                   // movaps [rbp-0x20], xmm7
       0x48, 0x8D, 0x45, 0x10,                   // spilled: lea rax, [rbp+0x10]
       0x48, 0x8D, 0x95, 0x20, 0xFF, 0xFF, 0xFF, // lea rdx, [rbp-0xe0]
       0xC7, 0x85, 0x20, 0xFF, 0xFF, 0xFF, 0x10,
       0x00, 0x00, 0x00,                         // mov dword [rbp-0xe0], 0x10
       0x48, 0x89, 0x85, 0x28, 0xFF, 0xFF, 0xFF, // mov [rbp-0xd8], rax
       0x48, 0x8D, 0x85, 0x40, 0xFF, 0xFF, 0xFF, // lea rax, [rbp-0xc0]
       0xC7, 0x85, 0x24, 0xFF, 0xFF, 0xFF, 0x30,
       0x00, 0x00, 0x00,                         // mov dword [rbp-0xdc], 0x30
       0x48, 0x89, 0x85, 0x30, 0xFF, 0xFF, 0xFF, // mov [rbp-0xd0], rax
       0x48, 0x89, 0xF7,                         // mov rdi, rsi
       0x48, 0x89, 0xD6,                         // mov rsi, rdx
       0x41, 0xFF, 0x14, 0x24,                   // call [r12]
       0x48, 0x81, 0xC4, 0xE0, 0x00, 0x00, 0x00, // add rsp, 0xe0
       0x5B,                                     // pop rbx
       0x41, 0x5C,                               // pop r12
       0x5D,                                     // pop rbp
       0xC3});                                   // ret
  put(Code, Check, {0x31, 0xC0,                  // xor eax, eax
                    0x48, 0x83, 0xFE, 0x07,      // cmp rsi, 0x7
                    0x7F, 0x01,                  // jg report_it
                    0xC3,                        // ret
                    0x55,                        // report_it: push rbp
                    0x48, 0x89, 0xF2,            // mov rdx, rsi
                    0x48, 0x8D, 0x35, 0x00, 0x10, 0x00, 0x00, // lea rsi, [fmt]
                    0x48, 0x89, 0xE5,                         // mov rbp, rsp
                    0xE8, 0x44, 0xFF, 0xFF, 0xFF,             // call report
                    0xB8, 0x01, 0x00, 0x00, 0x00,             // mov eax, 0x1
                    0x5D,                                     // pop rbp
                    0xC3});                                   // ret
  put(Code, Run,
      {0x48, 0x83, 0xEC, 0x08,       // sub rsp, 0x8
       0xE8, 0xC7, 0xFF, 0xFF, 0xFF, // call check
       0x48, 0x83, 0xC0, 0x01,       // add rax, 0x1
       0x48, 0x83, 0xC4, 0x08,       // add rsp, 0x8
       0xC3});                       // ret
  put(Code, Tested, {0x89, 0xF0,     // mov eax, esi
                     0x85, 0xC0,     // test eax, eax
                     0x74, 0x01,     // je report_it
                     0xC3,           // ret
                     0x55,           // report_it: push rbp
                     0x48, 0x8D, 0x35, 0x00, 0x10, 0x00, 0x00, // lea rsi, [fmt]
                     0x48, 0x89, 0xE5,                         // mov rbp, rsp
                     0xE8, 0xF9, 0xFE, 0xFF, 0xFF,             // call report
                     0xB8, 0x01, 0x00, 0x00, 0x00,             // mov eax, 1
                     0x5D,                                     // pop rbp
                     0xC3});                                   // ret
  put(Code, Runs,
      {0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
       0xE8, 0xD7, 0xFF, 0xFF, 0xFF, // call tested
       0x48, 0x83, 0xC0, 0x01,       // add rax, 1
       0x48, 0x83, 0xC4, 0x08,       // add rsp, 8
       0xC3});                       // ret
  const BinaryImage Img = makeImportImage(Code,
                                          {{Report, "report"},
                                           {Check, "check"},
                                           {Run, "run"},
                                           {Tested, "tested"},
                                           {Runs, "runs"}},
                                          {});
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries = {Report, Check, Run, Tested, Runs};
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  for (const va_t Entry : {Check, Tested}) {
    SCOPED_TRACE(Entry);
    const auto Func = llvm::find_if(
        Result.MedFuncs, [&](const MedFunc &F) { return F.Entry == Entry; });
    ASSERT_NE(Func, Result.MedFuncs.end());
    EXPECT_FALSE(llvm::any_of(Func->Params, [](const MedVar &P) {
      return P.RegOff >= x86reg::VectorBase;
    }));
  }
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
  for (const char *Name : {"check", "run", "tested", "runs"}) {
    SCOPED_TRACE(Name);
    const std::string Body = body(Source, Name);
    ASSERT_FALSE(Body.empty()) << Source;
    EXPECT_EQ(Body.find("double"), std::string::npos) << Body;
    EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Body;
  }
}

TEST(SysVCallContract, AFrameBeyondWhatAStackPointerMayMoveIsRefused) {
  // big reserves 32 MiB with one `sub rsp`, as Go's reflect call
  // trampolines from runtime.call16777216 up do, copies its first stack
  // argument to the frame's bottom, passes that slot's address to an import
  // and returns what the slot holds: its frame's bound follows its stack
  // pointer, so it converts with a frame that holds the slot.  huge moves its
  // stack pointer by almost 2 GiB, further than a stack pointer may move: no
  // stage follows a frame that large, so it is refused by name, not read with a
  // stack pointer nothing tracks.  edge, whose frame is just inside the
  // ordinary bound, converts.
  constexpr va_t Big = Text, Edge = Text + 0x30, Huge = Text + 0x50,
                 ExtStub = Text + 0x70;
  std::vector<uint8_t> Code(0x80, 0xCC);
  std::vector<uint8_t> BigCode = {
      0x55,                                     // push rbp
      0x48, 0x89, 0xE5,                         // mov rbp, rsp
      0x48, 0x81, 0xEC, 0x00, 0x00, 0x00, 0x02, // sub rsp, 0x2000000
      0x48, 0x8B, 0x84, 0x24, 0x10, 0x00, 0x00,
      0x02,                   // mov rax, [rsp+0x2000010]
      0x48, 0x89, 0x04, 0x24, // mov [rsp], rax
      0x48, 0x89, 0xE7,       // mov rdi, rsp
      0xE8};                  // call ext
  for (uint8_t B : rel32(Big + BigCode.size() + 4, ExtStub))
    BigCode.push_back(B);
  BigCode.insert(BigCode.end(), {0x48, 0x8B, 0x04, 0x24, // mov rax, [rsp]
                                 0x48, 0x81, 0xC4, 0x00, 0x00, 0x00,
                                 0x02,   // add rsp, 0x2000000
                                 0x5D,   // pop rbp
                                 0xC3}); // ret
  put(Code, Big, BigCode);
  put(Code, Edge,
      {0x55,                                     // push rbp
       0x48, 0x89, 0xE5,                         // mov rbp, rsp
       0x48, 0x81, 0xEC, 0xF0, 0xFF, 0xFF, 0x00, // sub rsp, 0xfffff0
       0x48, 0x89, 0x7C, 0x24, 0x08,             // mov [rsp+8], rdi
       0x48, 0x8B, 0x44, 0x24, 0x08,             // mov rax, [rsp+8]
       0x48, 0x81, 0xC4, 0xF0, 0xFF, 0xFF, 0x00, // add rsp, 0xfffff0
       0x5D,                                     // pop rbp
       0xC3});                                   // ret
  put(Code, Huge,
      {0x55,                                     // push rbp
       0x48, 0x89, 0xE5,                         // mov rbp, rsp
       0x48, 0x81, 0xEC, 0xF0, 0xFF, 0xFF, 0x7F, // sub rsp, 0x7ffffff0
       0x48, 0x89, 0x3C, 0x24,                   // mov [rsp], rdi
       0x48, 0x81, 0xC4, 0xF0, 0xFF, 0xFF, 0x7F, // add rsp, 0x7ffffff0
       0x5D,                                     // pop rbp
       0xC3});                                   // ret
  const BinaryImage Img =
      makeImportImage(Code, {{Big, "big"}, {Edge, "edge"}, {Huge, "huge"}},
                      {{ExtStub, "neverd_ext"}});
  for (const auto &[Entry, Converts] :
       {std::pair{Big, true}, std::pair{Edge, true}, std::pair{Huge, false}}) {
    SCOPED_TRACE(Entry);
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    Opts.OnlyFunctionEntries = {Entry, ExtStub};
    const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
    EXPECT_EQ(Result.Success, Converts) << Result.Error;
    if (!Converts)
      EXPECT_NE(Result.Error.find("Stack frame larger than"), std::string::npos)
          << Result.Error;
  }
  const std::string Source = liftEntries(Img, {Big, ExtStub});
  const std::string Body = body(Source, "big");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_NE(Body.find("neverd_ext("), std::string::npos) << Body;
  EXPECT_NE(Body.find("stack_storage.var_m2000008 = arg6;"), std::string::npos)
      << Body;
  EXPECT_NE(Body.find("neverd_ext((uintptr_t)&stack_storage.var_m2000008"),
            std::string::npos)
      << Body;
  EXPECT_NE(Body.find("return stack_storage.var_m2000008;"), std::string::npos)
      << Body;
  EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Body;
}

TEST(SysVCallContract, TheFramePointerAFunctionOnlyStoresIsItsCallersFrame) {
  // keep_frame(buf) stores the RBP and the stack pointer it was entered
  // with, as Go's gosave, mcall and morestack keep them in the goroutine's
  // gobuf.  RBP is no parameter, and the function reads it no other way:
  // it is the caller's frame, which C reads with
  // __builtin_frame_address(1), on both C routes.
  const std::vector<uint8_t> Code = {0x48, 0x89, 0x2F, // mov [rdi], rbp
                                     0x48, 0x8D, 0x44, 0x24,
                                     0x08,                   // lea rax, [rsp+8]
                                     0x48, 0x89, 0x47, 0x08, // mov [rdi+8], rax
                                     0xC3};                  // ret
  const BinaryImage Img = makeImportImage(Code, {{Text, "keep_frame"}}, {});
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const std::string Source =
        LLVM ? liftLLVMCEntries(Img, {Text}) : liftEntries(Img, {Text});
    EXPECT_NE(Source.find("__builtin_frame_address(1)"), std::string::npos)
        << Source;
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    SCOPED_TRACE(Source);
    compileAndRun(Source + R"(
int main(void) {
  uint64_t kept[2] = {0, 0};
  /* A real call: inlined, the function would have no caller of its own. */
  __typeof__(keep_frame) *volatile call = keep_frame;
  call((void *)kept);
  return kept[0] == (uintptr_t)__builtin_frame_address(0) ? 0 : 1;
}
)",
                  /*NeedsCallerFrame=*/true);
  }
}

TEST(SysVCallContract, APublishedFrameRecordKeepsItsCallersFrame) {
  // publish_record(cell) saves the RBP it was entered with, stores the
  // address of that save in *cell, and calls consume(cell), which reads the
  // saved word back through it, as Go's pointer wrappers publish their
  // frame record in the panic's argp.  The save is read: both routes keep
  // it, and it holds the caller's frame, not missing machine state.
  constexpr va_t Consume = Text + 0x10;
  std::vector<uint8_t> Code = {0x55,             // push rbp
                               0x48, 0x89, 0x27, // mov [rdi], rsp
                               0xE8};            // call consume
  for (uint8_t B : rel32(Text + 9, Consume))
    Code.push_back(B);
  Code.insert(Code.end(), {0x5D, 0xC3}); // pop rbp; ret
  Code.resize(Consume - Text, 0xCC);
  Code.insert(Code.end(), {0x48, 0x8B, 0x07,       // mov rax, [rdi]
                           0x48, 0x8B, 0x00,       // mov rax, [rax]
                           0x48, 0x89, 0x47, 0x08, // mov [rdi+8], rax
                           0xC3});                 // ret
  const BinaryImage Img = makeImportImage(
      Code, {{Text, "publish_record"}, {Consume, "consume"}}, {});
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const std::string Source = LLVM ? liftLLVMCEntries(Img, {Text, Consume})
                                    : liftEntries(Img, {Text, Consume});
    const std::string Body = body(Source, "publish_record");
    ASSERT_FALSE(Body.empty()) << Source;
    EXPECT_NE(Body.find("__builtin_frame_address(1)"), std::string::npos)
        << Body;
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    SCOPED_TRACE(Source);
    compileAndRun(Source + R"(
int main(void) {
  uint64_t cell[2] = {0, 0};
  /* A real call: inlined, the function would have no caller of its own. */
  __typeof__(publish_record) *volatile call = publish_record;
  call((void *)cell);
  return cell[1] == (uintptr_t)__builtin_frame_address(0) ? 0 : 1;
}
)",
                  /*NeedsCallerFrame=*/true);
  }
}

TEST(SysVCallContract, HighCLeavesAHandedOnCalleeSaveToTheABI) {
  // publish_save(cell) saves the RBX it was entered with and stores the
  // address of that save in *cell, as x86 C++ exception handling keeps the
  // stack pointer after its register saves in SavedESP.  What reads the
  // slot back restores the caller's RBX, which C keeps on its own: HighC
  // leaves the save out rather than store an unknown register.
  const std::vector<uint8_t> Code = {0x53,             // push rbx
                                     0x48, 0x89, 0x27, // mov [rdi], rsp
                                     0x5B,             // pop rbx
                                     0xC3};            // ret
  const BinaryImage Img = makeImportImage(Code, {{Text, "publish_save"}}, {});
  const std::string Source = liftEntries(Img, {Text});
  const std::string Body = body(Source, "publish_save");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Body;
  EXPECT_NE(Body.find("*(int64_t *)arg0 = "), std::string::npos) << Body;
}

TEST(SysVCallContract, AFrameRecordPassedToACallKeepsItsCallersFrame) {
  // pass_record() saves the RBP it was entered with, points RBP at that
  // save and hands it to walk(record), which returns the saved word, as a
  // backtrace helper given __builtin_frame_address(0) walks the frames.
  // Handing the record to a call makes its saved word observable: both
  // routes keep the save, which holds the caller's frame.
  constexpr va_t Walk = Text + 0x10;
  std::vector<uint8_t> Code = {0x55,             // push rbp
                               0x48, 0x89, 0xE5, // mov rbp, rsp
                               0x48, 0x89, 0xEF, // mov rdi, rbp
                               0xE8};            // call walk
  for (uint8_t B : rel32(Text + 12, Walk))
    Code.push_back(B);
  Code.insert(Code.end(), {0x5D, 0xC3}); // pop rbp; ret
  Code.resize(Walk - Text, 0xCC);
  Code.insert(Code.end(), {0x48, 0x8B, 0x07, // mov rax, [rdi]
                           0xC3});           // ret
  const BinaryImage Img =
      makeImportImage(Code, {{Text, "pass_record"}, {Walk, "walk"}}, {});
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    const std::string Source = LLVM ? liftLLVMCEntries(Img, {Text, Walk})
                                    : liftEntries(Img, {Text, Walk});
    const std::string Body = body(Source, "pass_record");
    ASSERT_FALSE(Body.empty()) << Source;
    EXPECT_NE(Body.find("__builtin_frame_address(1)"), std::string::npos)
        << Body;
    EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
    SCOPED_TRACE(Source);
    compileAndRun(Source + R"(
int main(void) {
  /* A real call: inlined, the function would have no caller of its own. */
  __typeof__(pass_record) *volatile call = pass_record;
  return (uintptr_t)call() == (uintptr_t)__builtin_frame_address(0) ? 0 : 1;
}
)",
                  /*NeedsCallerFrame=*/true);
  }
}

TEST(SysVCallContract, AFunctionThatOnlyStoresItsRegistersSavesAContext) {
  // save_all(buf) stores the registers it was entered with, as a signal
  // trampoline or Go's asyncPreempt and panicBounds keep the register
  // file of the code they interrupt.  No caller gives a function a value
  // in RAX: one that only stores it, and other caller-saved registers
  // with it, saves a context.  RCX, RDX, RSI and R8 would carry arguments
  // and stay parameters.  The registers no parameter carries are read
  // from the machine, RBP as the caller's frame.
  const std::vector<uint8_t> Code = {
      0x48, 0x89, 0x07,                   // mov [rdi], rax
      0x48, 0x89, 0x4F, 0x08,             // mov [rdi+8], rcx
      0x48, 0x89, 0x57, 0x10,             // mov [rdi+0x10], rdx
      0x48, 0x89, 0x5F, 0x18,             // mov [rdi+0x18], rbx
      0x48, 0x89, 0x6F, 0x20,             // mov [rdi+0x20], rbp
      0x48, 0x89, 0x77, 0x28,             // mov [rdi+0x28], rsi
      0x4C, 0x89, 0x47, 0x30,             // mov [rdi+0x30], r8
      0x4C, 0x89, 0x57, 0x38,             // mov [rdi+0x38], r10
      0x4C, 0x89, 0x5F, 0x40,             // mov [rdi+0x40], r11
      0x4C, 0x89, 0x67, 0x48,             // mov [rdi+0x48], r12
      0xF3, 0x44, 0x0F, 0x7F, 0x47, 0x50, // movdqu [rdi+0x50], xmm8
      0xC3};                              // ret
  const BinaryImage Img = makeImportImage(Code, {{Text, "save_all"}}, {});
  const std::string Source = liftEntries(Img, {Text});
  EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
  SCOPED_TRACE(Source);
  // A C prologue could overwrite the interrupted state. The naked entry
  // saves each register before the call and the body reads that snapshot.
  const auto Entry = Source.find("__attribute__((naked)) void save_all(");
  ASSERT_NE(Entry, std::string::npos);
  const auto Invoke = Source.find("call __neverd_interrupted_save_all", Entry);
  ASSERT_NE(Invoke, std::string::npos);
  for (const std::string Reg :
       {"rax", "r10", "r11", "rbx", "r12", "xmm8"}) {
    SCOPED_TRACE(Reg);
    const auto Save = (Reg == "xmm8" ? "movdqu {%%" : "mov{q %%") + Reg + ", ";
    EXPECT_LT(Source.find(Save, Entry), Invoke);
    EXPECT_NE(Source.find("__neverd_entry->" + Reg, Invoke), std::string::npos);
  }
  EXPECT_NE(Source.find("__builtin_frame_address(1)", Invoke),
            std::string::npos);
  // What the scratch registers hold is the machine's; the parameters and
  // the caller's frame are what the caller gave.
  compileAndRun(Source + R"(
int main(void) {
  _Alignas(16) uint64_t kept[12] = {0};
  __typeof__(save_all) *volatile call = save_all;
  call((void *)kept, 1, 2, 3, 4);
  return kept[1] == 3 && kept[2] == 2 && kept[5] == 1 && kept[6] == 4 &&
                 kept[4] == (uintptr_t)__builtin_frame_address(0)
             ? 0
             : 1;
}
)",
                /*NeedsCallerFrame=*/true);
}

TEST(SysVCallContract, FourStoredArgumentsAreNoContextSave) {
  // set4(obj, a, b, c, d) stores its four arguments, as any constructor
  // does, and R10, which holds nothing it was given.  Four caller-saved
  // registers are stored, but not RAX: the function keeps no register
  // file, and R10 stays a value nothing defines.
  const std::vector<uint8_t> Code = {
      0x48, 0x89, 0x37,       // mov [rdi], rsi
      0x48, 0x89, 0x57, 0x08, // mov [rdi+8], rdx
      0x48, 0x89, 0x4F, 0x10, // mov [rdi+0x10], rcx
      0x4C, 0x89, 0x47, 0x18, // mov [rdi+0x18], r8
      0x4C, 0x89, 0x57, 0x20, // mov [rdi+0x20], r10
      0xC3};                  // ret
  const BinaryImage Img = makeImportImage(Code, {{Text, "set4"}}, {});
  const std::string Source = liftEntries(Img, {Text});
  EXPECT_EQ(Source.find("%%r10"), std::string::npos) << Source;
  EXPECT_NE(Source.find("__builtin_trap"), std::string::npos) << Source;
}

TEST(SysVCallContract, ADarwinThreadLocalCallKeepsTheRegistersItsThunkKeeps) {
  // current_id(_, bias) returns *ID + bias for a thread-local variable ID:
  // `mov rcx, rsi; lea rdi, [desc]; call [rdi]; mov rax, [rax]; add rax, rcx;
  // ret`.  The descriptor's thunk, which dyld points at tlv_get_addr, returns
  // the variable's address and keeps RCX.  Each other variant changes one
  // fact that makes the call such a thunk's.
  constexpr va_t Vars = 0x600000;
  constexpr va_t Other = Vars + 24;
  constexpr va_t Consume = Vars + 48;
  constexpr va_t Clear = Text + 0x40;
  constexpr va_t PassId = Text + 0x48;
  enum class Variant {
    Kept,
    RegularSection,
    OtherImport,
    KeyField,
    OtherDescriptor,
    CallBetween,
    TailJump
  };
  const auto Decompile = [&](Variant V, bool LLVM = false) {
    std::vector<uint8_t> Code(0x80, 0xCC);
    std::vector<uint8_t> Body = {0x48, 0x89, 0xF1}; // mov rcx, rsi
    const auto Lea = [&](uint8_t ModRM, va_t Target) {
      Body.insert(Body.end(), {0x48, 0x8D, ModRM}); // lea r, [rip+disp32]
      for (uint8_t B : rel32(Text + Body.size() + 4, Target))
        Body.push_back(B);
    };
    if (V == Variant::OtherDescriptor) {
      Lea(0x3D, Other);                      // lea rdi, [other]
      Lea(0x05, Vars);                       // lea rax, [desc]
      Body.insert(Body.end(), {0xFF, 0x10}); // call [rax]
    } else {
      Lea(0x3D, V == Variant::KeyField ? Vars + 8 : Vars); // lea rdi, [desc]
      if (V == Variant::CallBetween) {
        Body.push_back(0xE8); // call clear, which writes EDI
        for (uint8_t B : rel32(Text + Body.size() + 4, Clear))
          Body.push_back(B);
      }
      if (V == Variant::TailJump)
        Body.insert(Body.end(), {0xFF, 0x27}); // jmp [rdi]
      Body.insert(Body.end(), {0xFF, 0x17});   // call [rdi]
    }
    Body.insert(Body.end(), {0x48, 0x8B, 0x00, // mov rax, [rax]
                             0x48, 0x01, 0xC8, // add rax, rcx
                             0xC3});           // ret
    put(Code, Text, Body);
    put(Code, Clear, {0x31, 0xFF, 0xC3}); // xor edi, edi; ret
    // pass_id() sets a later call's second argument before the thunk's call:
    // `mov esi, 7; lea rdi, [desc]; call [rdi]; mov rdi, rax;
    // call [consume]; ret`.
    std::vector<uint8_t> Pass = {0xBE, 0x07, 0x00, 0x00, 0x00, // mov esi, 7
                                 0x48, 0x8D, 0x3D}; // lea rdi, [desc]
    for (uint8_t B : rel32(PassId + 12, Vars))
      Pass.push_back(B);
    Pass.insert(Pass.end(), {0xFF, 0x17,       // call [rdi]
                             0x48, 0x89, 0xC7, // mov rdi, rax
                             0xFF, 0x15});     // call [rip+consume]
    for (uint8_t B : rel32(PassId + 23, Consume))
      Pass.push_back(B);
    Pass.push_back(0xC3); // ret
    put(Code, PassId, Pass);
    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::MachO;
    Img.Base = 0x400000;
    Segment TextSeg;
    TextSeg.Name = "__TEXT";
    TextSeg.VA = Text;
    TextSeg.Size = TextSeg.FileSz = Code.size();
    TextSeg.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    TextSeg.Data = std::move(Code);
    Img.Segments.push_back(std::move(TextSeg));
    Segment Data;
    Data.Name = "__DATA";
    Data.VA = Vars;
    Data.Size = Data.FileSz = 56;
    Data.Data.assign(56, 0);
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Img.Segments.push_back(std::move(Data));
    // Two descriptors (thunk, key, offset) in the image's thread-local
    // variable section.
    Section Thread;
    Thread.Name = "__thread_vars";
    Thread.SegmentName = "__DATA";
    Thread.VA = Vars;
    Thread.Size = 48;
    Thread.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Thread.Type = V == Variant::RegularSection
                      ? llvm::MachO::S_REGULAR
                      : llvm::MachO::S_THREAD_LOCAL_VARIABLES;
    Img.Sections.push_back(std::move(Thread));
    // Where the descriptors lie in a regular section, the image's
    // thread-local variables are elsewhere.
    if (V == Variant::RegularSection) {
      Section Elsewhere;
      Elsewhere.Name = "__thread_vars";
      Elsewhere.SegmentName = "__DATA";
      Elsewhere.VA = Vars + 0x100;
      Elsewhere.Size = 24;
      Elsewhere.Type = llvm::MachO::S_THREAD_LOCAL_VARIABLES;
      Img.Sections.push_back(std::move(Elsewhere));
    }
    for (const va_t Slot : {Vars, Other, Vars + 8}) {
      if (Slot == Vars + 8 && V != Variant::KeyField)
        continue;
      EXPECT_TRUE(Img.recordDyldBindSlot(
          Slot,
          V == Variant::OtherImport && Slot == Vars ? "_pthread_self"
                                                    : "__tlv_bootstrap",
          0, "/usr/lib/libSystem.B.dylib", false));
    }
    EXPECT_TRUE(Img.recordDyldBindSlot(Consume, "_neverd_test_consume", 0,
                                       "/usr/lib/libSystem.B.dylib", false));
    for (const auto &[Entry, Size, Name] :
         {std::tuple<va_t, uint64_t, const char *>{Text, 0x20, "_current_id"},
          {Clear, 3, "_clear"},
          {PassId, 24, "_pass_id"}}) {
      Symbol Function = Symbol::makeFunc(Entry, Size);
      Function.Name = Name;
      Img.Symbols.push_back(std::move(Function));
      Img.KnownCodeRanges.push_back({Entry, Entry + Size});
    }
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    Opts.LiftMode = Opts.SourceProjection = LLVM;
    Opts.OnlyFunctionEntries = {Text, Clear, PassId};
    auto Result = Pipeline().run(Img, Ctx, Opts);
    EXPECT_TRUE(Result.Success) << Result.Error;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    CEmitterOptions Options;
    Options.TheArch = Img.Arch;
    Options.Format = Img.Format;
    Options.Image = &Img;
    EXPECT_TRUE(LLVM ? Result.LlvmModule &&
                           LLVMCEmitter().emit(*Result.LlvmModule, OS, Options,
                                               nullptr, &Img)
                     : HighCEmitter().emit(Result.HighFuncs, OS, Options));
    return Source;
  };
  const std::string Kept = Decompile(Variant::Kept);
  const std::string KeptBody = body(Kept, "current_id");
  ASSERT_FALSE(KeptBody.empty()) << Kept;
  EXPECT_NE(KeptBody.find("neverd_tlv_address("), std::string::npos) << Kept;
  EXPECT_EQ(KeptBody.find("__builtin_trap"), std::string::npos) << Kept;
  EXPECT_NE(Kept.find("static inline uint64_t neverd_tlv_address("),
            std::string::npos)
      << Kept;
  // The bias arrives in RSI and stays in RCX across the call.
  EXPECT_EQ(declaredParameters(Kept, "current_id"), 2u) << Kept;
  // The argument set up before the thunk's call reaches the next call.
  const std::string PassBody = body(Kept, "pass_id");
  EXPECT_NE(PassBody.find("neverd_tlv_address("), std::string::npos) << Kept;
  const size_t Consumed = PassBody.find("neverd_test_consume(");
  ASSERT_NE(Consumed, std::string::npos) << Kept;
  EXPECT_NE(PassBody.substr(Consumed, PassBody.find(';', Consumed) - Consumed)
                .find("7)"),
            std::string::npos)
      << Kept;
  const std::string Lifted = Decompile(Variant::Kept, /*LLVM=*/true);
  const std::string LiftedBody = body(Lifted, "current_id");
  ASSERT_FALSE(LiftedBody.empty()) << Lifted;
  EXPECT_EQ(LiftedBody.find("__builtin_trap"), std::string::npos) << Lifted;
  // The LLVM route calls the thunk dyld installs, through the helper, never
  // the `__tlv_bootstrap` the descriptor's word binds on disk.
  EXPECT_NE(LiftedBody.find("neverd_tlv_address("), std::string::npos)
      << Lifted;
  EXPECT_EQ(LiftedBody.find("_tlv_bootstrap"), std::string::npos) << Lifted;
  for (const Variant V :
       {Variant::RegularSection, Variant::OtherImport, Variant::KeyField,
        Variant::OtherDescriptor, Variant::CallBetween, Variant::TailJump}) {
    SCOPED_TRACE(static_cast<int>(V));
    const std::string Source = Decompile(V);
    const std::string Body = body(Source, "current_id");
    ASSERT_FALSE(Body.empty()) << Source;
    EXPECT_EQ(Body.find("neverd_tlv_address"), std::string::npos) << Source;
  }
}

TEST(SysVCallContract, AWayThatLeavesOnlyACallsLeftoverSetsNoArgument) {
  // pick(flag, x) computes RDI from x on one side of a branch and calls
  // another import on the other; after the join it loads a constant into
  // RDX, compares it and branches to a call of an import nothing describes,
  // as gawk calls `mpfr_set_erangeflag`.  That import takes nothing, since a
  // compiler sets each argument on every way to its call.  both(flag, x)
  // computes RDI on each side, and forward(a, x) leaves its own RDI on one,
  // so each of their calls passes RDI.  cross(flag, x) sets RDI on each side
  // and RSI on one only, as two cross-jumped calls of a variadic routine of
  // different arity do, each loading its count of vector registers into AL:
  // the call keeps RSI.  These three call an import of their own, which no
  // call shows of fixed arity, so what pick's call leaves bounds none of
  // them (fixedArityBounds).
  constexpr va_t Pick = Text, Both = Text + 0x40, Forward = Text + 0x80;
  constexpr va_t Cross = Text + 0xC0;
  constexpr va_t FlagStub = Text + 0x100, OtherStub = Text + 0x108;
  constexpr va_t KeepStub = Text + 0x110;
  std::vector<uint8_t> Code(0x120, 0xCC);
  // The join: movabs rdx, C; cmp rbx, rdx; je call; xor eax, eax; pop rbx;
  // ret; call: call the import; xor eax, eax; pop rbx; ret.
  const auto Join = [&](std::vector<uint8_t> &Body, va_t Start, va_t Import) {
    Body.insert(Body.end(), {0x48, 0xBA, 0x03, 0x00, 0x00,
                             0x00, 0x00, 0x00, 0x00, 0x80, // movabs rdx, C
                             0x48, 0x39, 0xD3,             // cmp rbx, rdx
                             0x74, 0x04,                   // je call
                             0x31, 0xC0, 0x5B, 0xC3, 0xE8});
    for (uint8_t B : rel32(Start + Body.size() + 4, Import))
      Body.push_back(B);
    Body.insert(Body.end(), {0x31, 0xC0, 0x5B, 0xC3});
  };
  // push rbx; mov rbx, rsi; test edi, edi (or esi in forward).
  std::vector<uint8_t> P = {0x53, 0x48, 0x89, 0xF3,
                            0x85, 0xFF, 0x74, 0x06, // je other
                            0x48, 0x8D, 0x7B, 0x08, // lea rdi, [rbx+8]
                            0xEB, 0x05,             // jmp join
                            0xE8};                  // other: call other
  for (uint8_t B : rel32(Pick + 0x13, OtherStub))
    P.push_back(B);
  Join(P, Pick, FlagStub);
  put(Code, Pick, P);
  std::vector<uint8_t> B2 = {0x53, 0x48, 0x89, 0xF3,
                             0x85, 0xFF, 0x74, 0x06,  // je second
                             0x48, 0x8D, 0x7B, 0x08,  // lea rdi, [rbx+8]
                             0xEB, 0x04,              // jmp join
                             0x48, 0x8D, 0x7B, 0x10}; // second: lea rdi, ...
  Join(B2, Both, KeepStub);
  put(Code, Both, B2);
  std::vector<uint8_t> F = {0x53, 0x48, 0x89, 0xF3,
                            0x85, 0xF6, 0x74, 0x04,  // je join
                            0x48, 0x8D, 0x7B, 0x08}; // lea rdi, [rbx+8]
  Join(F, Forward, KeepStub);
  put(Code, Forward, F);
  std::vector<uint8_t> C = {0x53, 0x48, 0x89, 0xF3, 0x85,
                            0xFF, 0x74, 0x0E,             // je other
                            0xBE, 0x07, 0x00, 0x00, 0x00, // mov esi, 7
                            0xBF, 0x01, 0x00, 0x00, 0x00, // mov edi, 1
                            0x31, 0xC0,                   // xor eax, eax
                            0xEB, 0x0C,                   // jmp join
                            0xE8};                        // other: call other
  for (uint8_t B : rel32(Cross + 0x1B, OtherStub))
    C.push_back(B);
  C.insert(C.end(), {0x31, 0xC0,                     // xor eax, eax
                     0xBF, 0x02, 0x00, 0x00, 0x00}); // mov edi, 2
  Join(C, Cross, KeepStub);
  put(Code, Cross, C);
  const BinaryImage Img = makeImportImage(
      std::move(Code),
      {{Pick, "pick"}, {Both, "both"}, {Forward, "forward"}, {Cross, "cross"}},
      {{FlagStub, "neverd_flag_import"},
       {OtherStub, "neverd_other_import"},
       {KeepStub, "neverd_keep_import"}});
  // The stub's jump through its slot is an indirect call, which makes the
  // run recover its calls' arguments as a run of the whole image does.
  const std::string Source =
      liftEntries(Img, {Pick, Both, Forward, Cross, FlagStub});
  const std::string Picked = body(Source, "pick");
  ASSERT_FALSE(Picked.empty()) << Source;
  EXPECT_NE(Picked.find("neverd_flag_import()"), std::string::npos) << Source;
  EXPECT_EQ(Picked.find("__builtin_trap"), std::string::npos) << Source;
  for (const char *Name : {"both", "forward", "cross"}) {
    const std::string Body = body(Source, Name);
    ASSERT_FALSE(Body.empty()) << Source;
    EXPECT_NE(Body.find("neverd_keep_import("), std::string::npos) << Source;
    EXPECT_EQ(Body.find("neverd_keep_import()"), std::string::npos) << Source;
  }
  const std::string Crossed = body(Source, "cross");
  const size_t Call = Crossed.find("neverd_keep_import(");
  ASSERT_NE(Call, std::string::npos) << Source;
  EXPECT_NE(
      Crossed.substr(Call, Crossed.find(';', Call) - Call).find("_known ?"),
      std::string::npos)
      << Source;
}

/// Adds a data word the loader starts at \p Routine at \p Slot: a
/// function-pointer variable (collectPointerVariableCallees).
void addPointerVariable(BinaryImage &Img, va_t Slot, va_t Routine) {
  Segment Data;
  Data.Name = ".data";
  Data.VA = Slot;
  Data.Size = Data.FileSz = 8;
  Data.Data.resize(8);
  for (unsigned B = 0; B < 8; ++B)
    Data.Data[B] = static_cast<uint8_t>(Routine >> (8 * B));
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Img.Segments.push_back(std::move(Data));
  Img.CodePtrRelocSlots.insert(Slot);
}

/// How many arguments the call through a cast function pointer in \p Body
/// passes, counted at its top level; -1 where \p Body makes no such call.
int castCallArguments(const std::string &Body) {
  const size_t Cast = Body.find("(*)())");
  if (Cast == std::string::npos)
    return -1;
  const size_t Call = Body.find(")(", Cast + 6);
  if (Call == std::string::npos)
    return -1;
  if (Body.compare(Call + 1, 2, "()") == 0)
    return 0;
  int Depth = 0, Commas = 0;
  for (size_t I = Call + 1; I < Body.size(); ++I) {
    if (Body[I] == '(')
      ++Depth;
    else if (Body[I] == ')' && --Depth == 0)
      break;
    else if (Body[I] == ',' && Depth == 1)
      ++Commas;
  }
  return Commas + 1;
}

/// How many arguments the first call \p Body makes to \p Callee passes,
/// counted at its top level; -1 where \p Body makes no such call.
int callArguments(const std::string &Body, const std::string &Callee) {
  const std::string Open = Callee + "(";
  const size_t At = Body.find(Open);
  if (At == std::string::npos)
    return -1;
  int Depth = 0, Count = 0;
  for (size_t I = At + Open.size() - 1; I < Body.size(); ++I) {
    const char Ch = Body[I];
    if (Ch == '(' && Depth++ == 0 && Body[I + 1] != ')')
      Count = 1;
    else if (Ch == ')' && --Depth == 0)
      return Count;
    else if (Ch == ',' && Depth == 1)
      ++Count;
  }
  return -1;
}

TEST(SysVCallContract, ACallThroughAFunctionPointerTakesWhatItsRoutineTakes) {
  // A pointer variable starts at twice, which takes a double alone, as
  // gawk's `make_number` starts at `r_make_number`.  caller converts its
  // parameter into XMM1 on one way and calls an import on the other, which
  // leaves XMM1 holding whatever it left, then calls through the pointer
  // with a double in XMM0: the call passes that double alone, not XMM1.
  constexpr va_t Twice = Text, Caller = Text + 0x10, OtherStub = Text + 0x60;
  constexpr va_t Slot = 0x404000;
  std::vector<uint8_t> Code(0x70, 0xCC);
  put(Code, Twice, {0xF2, 0x0F, 0x58, 0xC0, 0xC3}); // addsd xmm0, xmm0; ret
  std::vector<uint8_t> C = {0x53,                   // push rbx
                            0x48, 0x89, 0xF3,       // mov rbx, rsi
                            0x85, 0xFF,             // test edi, edi
                            0x74, 0x06,             // je other
                            0xF2, 0x0F, 0x2A, 0xCF, // cvtsi2sd xmm1, edi
                            0xEB, 0x05,             // jmp join
                            0xE8};                  // other: call other
  for (uint8_t B : rel32(Caller + C.size() + 4, OtherStub))
    C.push_back(B);
  C.insert(C.end(), {0xF2, 0x0F, 0x10, 0x03, // join: movsd xmm0, [rbx]
                     0xFF, 0x15});           // call [slot]
  for (uint8_t B : rel32(Caller + C.size() + 4, Slot))
    C.push_back(B);
  C.insert(C.end(), {0x5B,   // pop rbx
                     0xC3}); // ret
  put(Code, Caller, C);
  BinaryImage Img =
      makeImportImage(std::move(Code), {{Twice, "twice"}, {Caller, "caller"}},
                      {{OtherStub, "neverd_other_import"}});
  addPointerVariable(Img, Slot, Twice);
  const std::string Source = liftEntries(Img, {Twice, Caller});
  const std::string Body = body(Source, "caller");
  ASSERT_FALSE(Body.empty()) << Source;
  EXPECT_EQ(Body.find("_known ?"), std::string::npos) << Source;
  EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Source;
  EXPECT_EQ(castCallArguments(Body), 1) << Source;
}

TEST(SysVCallContract,
     ACallThroughAChangedVariablePassesTheFloatsItsCallerSets) {
  // The variable starts at a routine that ignores its arguments, and the
  // program may put another there: caller passes it the two doubles it loads
  // into XMM0 and XMM1.
  constexpr va_t Ignores = Text, Caller = Text + 0x10, Slot = 0x404000;
  std::vector<uint8_t> Code(0x40, 0xCC);
  put(Code, Ignores, {0x31, 0xC0, 0xC3});                 // xor eax, eax; ret
  std::vector<uint8_t> C = {0x48, 0x83, 0xEC, 0x08,       // sub rsp, 8
                            0xF2, 0x0F, 0x10, 0x07,       // movsd xmm0, [rdi]
                            0xF2, 0x0F, 0x10, 0x4F, 0x08, // movsd xmm1, [rdi+8]
                            0xFF, 0x15};                  // call [slot]
  for (uint8_t B : rel32(Caller + C.size() + 4, Slot))
    C.push_back(B);
  C.insert(C.end(), {0x48, 0x83, 0xC4, 0x08, 0xC3}); // add rsp, 8; ret
  put(Code, Caller, C);
  BinaryImage Img = makeImportImage(
      std::move(Code), {{Ignores, "ignores"}, {Caller, "caller"}}, {});
  addPointerVariable(Img, Slot, Ignores);
  const std::string Source = liftEntries(Img, {Ignores, Caller});
  EXPECT_EQ(castCallArguments(body(Source, "caller")), 2) << Source;
}

TEST(SysVCallContract, WhatServedSomethingElseProvesNoArgumentBelowIt) {
  // The variable starts at a routine of one argument.  RCX set for the call
  // alone is its fourth, so RSI and RDX hold two that the caller hands on.
  // An address in RCX that the caller loaded through, as a switch loads
  // through its table's, proves neither, and unset registers are passed to
  // nobody.  Right behind the first argument such a register may be another.
  constexpr va_t Reads = Text, ForCall = Text + 0x10, Passing = Text + 0x30,
                 Behind = Text + 0x50, Slot = 0x404000;
  std::vector<uint8_t> Code(0x80, 0xCC);
  put(Code, Reads, {0x8D, 0x47, 0x01, 0xC3}); // lea eax, [rdi+1]; ret
  const auto Calls = [&](va_t At, const std::vector<uint8_t> &Setup) {
    std::vector<uint8_t> C = {0x48, 0x83, 0xEC, 0x08}; // sub rsp, 8
    C.insert(C.end(), Setup.begin(), Setup.end());
    C.insert(C.end(), {0xFF, 0x15}); // call [slot]
    for (uint8_t B : rel32(At + C.size() + 4, Slot))
      C.push_back(B);
    C.insert(C.end(), {0x48, 0x83, 0xC4, 0x08, 0xC3}); // add rsp, 8; ret
    put(Code, At, C);
  };
  Calls(ForCall, {0xB9, 5, 0, 0, 0}); // mov ecx, 5
  // lea rcx, [rdi+8]; mov edi, [rcx]
  Calls(Passing, {0x48, 0x8D, 0x4F, 0x08, 0x8B, 0x39});
  // mov esi, [rdi]; mov [rdi+8], esi
  Calls(Behind, {0x8B, 0x37, 0x89, 0x77, 0x08});
  BinaryImage Img = makeImportImage(std::move(Code),
                                    {{Reads, "reads"},
                                     {ForCall, "for_call"},
                                     {Passing, "passing"},
                                     {Behind, "behind"}},
                                    {});
  addPointerVariable(Img, Slot, Reads);
  const std::string Source =
      liftEntries(Img, {Reads, ForCall, Passing, Behind});
  EXPECT_EQ(castCallArguments(body(Source, "for_call")), 4) << Source;
  EXPECT_EQ(castCallArguments(body(Source, "passing")), 1) << Source;
  EXPECT_EQ(castCallArguments(body(Source, "behind")), 2) << Source;
}

TEST(SysVCallContract, ACallThroughTheSlotOfItsOwnRoutinePassesItsArguments) {
  // -fno-plt code calls a preemptible routine of its own through its GOT
  // slot, which the loader alone fills: g(x) takes one argument, whatever the
  // caller sets in passing.
  constexpr va_t G = Text, F = Text + 0x10, Stub = Text + 0x30;
  constexpr va_t Slot = 0x403000;
  std::vector<uint8_t> Code(0x40, 0xCC);
  put(Code, G, {0x8D, 0x44, 0x3F, 0x01, 0xC3}); // lea eax, [rdi+rdi+1]; ret
  std::vector<uint8_t> Call = {0x48, 0x83, 0xEC, 0x08,    // sub rsp, 8
                               0xBE, 5,    0,    0,    0, // mov esi, 5
                               0xFF, 0x15};               // call [slot]
  for (uint8_t B : rel32(F + Call.size() + 4, Slot))
    Call.push_back(B);
  Call.insert(Call.end(), {0x48, 0x83, 0xC4, 0x08, 0xC3}); // add rsp, 8; ret
  put(Code, F, Call);
  BinaryImage Img = makeImportImage(Code, {{G, "g"}, {F, "f"}}, {{Stub, "g"}});
  for (unsigned B = 0; B < 8; ++B)
    Img.Segments.back().Data[B] = static_cast<uint8_t>(G >> (8 * B));
  Img.CodePtrRelocSlots.insert(Slot);
  const std::string Source = liftEntries(Img, {G, F});
  const std::string Caller = body(Source, "f");
  ASSERT_FALSE(Caller.empty()) << Source;
  EXPECT_NE(Caller.find("(arg0)"), std::string::npos) << Caller;
  EXPECT_EQ(Caller.find("5)"), std::string::npos) << Caller;
}

TEST(SysVCallContract, AFunctionDebugInformationPlacesOutsideTheCodeIsNone) {
  // DWARF keeps the subprogram of a function the linker dropped
  // (--gc-sections) at a low_pc of zero, as the Rust probes' memchr `detect`
  // and `find_sse2`: debug information alone places it where the image holds
  // no code, so the run takes no function there and notes none it could not
  // decompile.  The function it lists in the code is the run's.
  std::vector<uint8_t> Code(0x10, 0xCC);
  put(Code, Text, {0x31, 0xC0, 0xC3}); // xor eax, eax; ret
  const BinaryImage Img = makeImportImage(Code, {{Text, "real"}}, {});
  ListedFunctions Debug;
  FunctionSym Dropped, Real;
  Dropped.Name = "dropped";
  Dropped.Size = 0x10;
  Real.Name = "real";
  Real.Addr = Text;
  Real.Size = 3;
  Debug.Functions = {Dropped, Real};
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts, &Debug);
  ASSERT_TRUE(Result.Success) << Result.Error;
  bool SawReal = false;
  for (const PipelineFunctionAudit &Audit : Result.FunctionAudits) {
    EXPECT_NE(Audit.Entry, 0u) << Audit.Name;
    SawReal |= Audit.Entry == Text;
  }
  EXPECT_TRUE(SawReal);
}

TEST(SysVCallContract, EveryCallOfAFixedArityCalleeTakesWhatOneShows) {
  // narrow(obj, flag) sets RSI on one way and calls another import on the
  // other, then loads EAX from memory and calls an import nothing describes:
  // a value no compiler knew in AL shows that import of fixed arity, and
  // RSI, which one way leaves holding a leftover, none of its arguments.
  // wide(obj) sets RDI, RSI and RDX on its one way before its own call of
  // the import, which therefore passes RDI alone too.  narrow_open and
  // wide_open do the same with a second import, but load zero into AL
  // before each call, as calls of a variadic routine do: nothing shows that
  // import of fixed arity, so wide_open keeps its three arguments.
  constexpr va_t Narrow = Text, Wide = Text + 0x40, NarrowOpen = Text + 0x80;
  constexpr va_t WideOpen = Text + 0xC0, TargetStub = Text + 0x100;
  constexpr va_t OtherStub = Text + 0x108, OpenStub = Text + 0x110;
  std::vector<uint8_t> Code(0x120, 0xCC);
  const auto Call = [&](std::vector<uint8_t> &Body, va_t Start, va_t To) {
    Body.push_back(0xE8);
    for (uint8_t B : rel32(Start + Body.size() + 4, To))
      Body.push_back(B);
  };
  // push rbx; mov rbx, rdi; test esi, esi; je other; mov esi, 7; jmp join;
  // other: call other; join: (AL), mov rdi, rbx; call callee; xor eax, eax;
  // pop rbx; ret.
  const auto NarrowBody = [&](va_t Start, va_t Callee,
                              std::initializer_list<uint8_t> SetAL) {
    std::vector<uint8_t> Body = {0x53, 0x48, 0x89, 0xFB, 0x85, 0xF6, 0x74, 0x07,
                                 0xBE, 0x07, 0x00, 0x00, 0x00, 0xEB, 0x05};
    Call(Body, Start, OtherStub);
    Body.insert(Body.end(), SetAL);
    Body.insert(Body.end(), {0x48, 0x89, 0xDF});
    Call(Body, Start, Callee);
    Body.insert(Body.end(), {0x31, 0xC0, 0x5B, 0xC3});
    return Body;
  };
  // push rbx; mov rbx, rdi; mov esi, 1; mov edx, 2; (AL), mov rdi, rbx;
  // call callee; xor eax, eax; pop rbx; ret.
  const auto WideBody = [&](va_t Start, va_t Callee,
                            std::initializer_list<uint8_t> SetAL) {
    std::vector<uint8_t> Body = {0x53, 0x48, 0x89, 0xFB, 0xBE, 0x01, 0x00,
                                 0x00, 0x00, 0xBA, 0x02, 0x00, 0x00, 0x00};
    Body.insert(Body.end(), SetAL);
    Body.insert(Body.end(), {0x48, 0x89, 0xDF});
    Call(Body, Start, Callee);
    Body.insert(Body.end(), {0x31, 0xC0, 0x5B, 0xC3});
    return Body;
  };
  const std::initializer_list<uint8_t> Load = {0x8B, 0x43,
                                               0x10}; // mov eax, [rbx+0x10]
  const std::initializer_list<uint8_t> Zero = {0x31, 0xC0}; // xor eax, eax
  put(Code, Narrow, NarrowBody(Narrow, TargetStub, Load));
  put(Code, Wide, WideBody(Wide, TargetStub, Load));
  put(Code, NarrowOpen, NarrowBody(NarrowOpen, OpenStub, Zero));
  put(Code, WideOpen, WideBody(WideOpen, OpenStub, Zero));
  const BinaryImage Img = makeImportImage(std::move(Code),
                                          {{Narrow, "narrow"},
                                           {Wide, "wide"},
                                           {NarrowOpen, "narrow_open"},
                                           {WideOpen, "wide_open"}},
                                          {{TargetStub, "neverd_target_import"},
                                           {OtherStub, "neverd_other_import"},
                                           {OpenStub, "neverd_open_import"}});
  // The stub's jump through its slot is an indirect call, which makes the
  // run recover its calls' arguments as a run of the whole image does.
  const std::string Source =
      liftEntries(Img, {Narrow, Wide, NarrowOpen, WideOpen, TargetStub});
  // The arguments \p Name's body passes \p Callee.
  const auto Arguments = [&](const char *Name, const char *Callee) {
    return callArguments(body(Source, Name), Callee);
  };
  EXPECT_EQ(Arguments("narrow", "neverd_target_import"), 1) << Source;
  EXPECT_EQ(Arguments("wide", "neverd_target_import"), 1) << Source;
  EXPECT_EQ(Arguments("narrow_open", "neverd_open_import"), 2) << Source;
  EXPECT_EQ(Arguments("wide_open", "neverd_open_import"), 3) << Source;
}

TEST(SysVCallContract, AForwarderThroughItsArgumentTakesWhatItsCallersPass) {
  // forward is sqlite's `sqlite3OsRead`, `mov rax,[rdi]; jmp [rax+0x10]`: it
  // reads only RDI, but passes every argument register on to the routine it
  // loads, so it takes what its callers pass.  one sets four and passes the
  // address of the local it reads after the call, which only the routine
  // writes.  two sets four after a call of an import, which leaves R8 and
  // R9 holding its leftovers.  three sets five: no call passes past what
  // two leaves, as for a callee nothing describes, so forward takes four.
  // wrapper loads RDI and jumps to forward, passing on the three it was
  // entered with after it, which it then takes.  sets_one loads its routine
  // as forward does but sets ESI itself first: nothing shows that it passes
  // on the registers past it, so it keeps the argument it reads, though
  // four, its caller, sets four.  forward2's calls, five's after an import's
  // call and six's of five registers, each load zero into AL, as calls of a
  // variadic routine do: nothing shows its routine of fixed arity, so the
  // leftover five passes in R8 ends no call, and it takes five.  maybe
  // jumps through the pointer it loads only where it is set, returning zero
  // where not (sqlite's `sqlite3OsDelete`), and takes the three seven sets
  // after an import's call.  middle calls forward and returns one more,
  // passing on the three it was entered with after RDI, and outer calls
  // middle with all four it was entered with: the read summary of middle
  // counts only the RDI it reads, as forward's own reads were unknown to
  // the summary's solve, but each takes four.  eight passes forward3 the
  // ESI it reads itself, its parameter, between RDI and RDX, which it sets:
  // forward3 takes three.  stacked jumps through a word its caller pushed;
  // on System V a record passed by value lies on the stack beside any
  // number of registers, so that word shows none of them: nine, which sets
  // two for it, takes none itself.  called calls the routine it loads and
  // returns at once, where forward jumps, and takes the three ten sets.
  constexpr va_t Forward = Text, One = Text + 0x20, Two = Text + 0x60;
  constexpr va_t Three = Text + 0xA0, Wrapper = Text + 0xE0;
  constexpr va_t OtherStub = Text + 0x100, SetsOne = Text + 0x110;
  constexpr va_t Four = Text + 0x120, Forward2 = Text + 0x150;
  constexpr va_t Five = Text + 0x160, Six = Text + 0x190, Maybe = Text + 0x1C0;
  constexpr va_t Seven = Text + 0x1D0, Middle = Text + 0x200;
  constexpr va_t Outer = Text + 0x220, Forward3 = Text + 0x240;
  constexpr va_t Eight = Text + 0x250, Stacked = Text + 0x270;
  constexpr va_t Nine = Text + 0x280, Called = Text + 0x2A0;
  constexpr va_t Ten = Text + 0x2B0;
  std::vector<uint8_t> Code(0x2E0, 0xCC);
  const auto Call = [&](std::vector<uint8_t> &Body, va_t Start, uint8_t Op,
                        va_t To) {
    Body.push_back(Op);
    for (uint8_t B : rel32(Start + Body.size() + 4, To))
      Body.push_back(B);
  };
  put(Code, Forward,
      {0x48, 0x8B, 0x07,   // mov rax, [rdi]
       0xFF, 0x60, 0x10}); // jmp [rax+0x10]
  std::vector<uint8_t> OneBody = {
      0x48, 0x83, 0xEC, 0x18,        // sub rsp, 0x18
      0x48, 0x8B, 0x7F, 0x08,        // mov rdi, [rdi+8]
      0xBE, 0x05, 0x00, 0x00, 0x00,  // mov esi, 5
      0x48, 0x8D, 0x54, 0x24, 0x08,  // lea rdx, [rsp+8]
      0xB9, 0x03, 0x00, 0x00, 0x00}; // mov ecx, 3
  Call(OneBody, One, 0xE8, Forward); // call forward
  OneBody.insert(OneBody.end(),
                 {0x48, 0x8B, 0x44, 0x24, 0x08, // mov rax, [rsp+8]
                  0x48, 0x83, 0xC4, 0x18,       // add rsp, 0x18
                  0xC3});                       // ret
  put(Code, One, OneBody);
  std::vector<uint8_t> TwoBody = {0x53,                        // push rbx
                                  0x48, 0x89, 0xFB};           // mov rbx, rdi
  Call(TwoBody, Two, 0xE8, OtherStub);                         // call other
  TwoBody.insert(TwoBody.end(), {0x48, 0x8B, 0x3B,             // mov rdi, [rbx]
                                 0xBE, 0x01, 0x00, 0x00, 0x00, // mov esi, 1
                                 0xBA, 0x02, 0x00, 0x00, 0x00, // mov edx, 2
                                 0xB9, 0x03, 0x00, 0x00, 0x00}); // mov ecx, 3
  Call(TwoBody, Two, 0xE8, Forward);                             // call forward
  TwoBody.insert(TwoBody.end(), {0x5B,                           // pop rbx
                                 0xC3});                         // ret
  put(Code, Two, TwoBody);
  std::vector<uint8_t> ThreeBody = {
      0x48, 0x83, 0xEC, 0x08,              // sub rsp, 8
      0x48, 0x8B, 0x7F, 0x10,              // mov rdi, [rdi+0x10]
      0xBE, 0x07, 0x00, 0x00, 0x00,        // mov esi, 7
      0xBA, 0x08, 0x00, 0x00, 0x00,        // mov edx, 8
      0xB9, 0x09, 0x00, 0x00, 0x00,        // mov ecx, 9
      0x41, 0xB8, 0x0A, 0x00, 0x00, 0x00}; // mov r8d, 10
  Call(ThreeBody, Three, 0xE8, Forward);   // call forward
  ThreeBody.insert(ThreeBody.end(), {0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                                     0xC3});                 // ret
  put(Code, Three, ThreeBody);
  std::vector<uint8_t> WrapperBody = {0x48, 0x8B, 0x7F,
                                      0x18}; // mov rdi, [rdi+0x18]
  Call(WrapperBody, Wrapper, 0xE9, Forward); // jmp forward
  put(Code, Wrapper, WrapperBody);
  put(Code, SetsOne,
      {0x48, 0x8B, 0x07,             // mov rax, [rdi]
       0xBE, 0x01, 0x00, 0x00, 0x00, // mov esi, 1
       0xFF, 0x60, 0x10});           // jmp [rax+0x10]
  std::vector<uint8_t> FourBody = {
      0x48, 0x83, 0xEC, 0x08,          // sub rsp, 8
      0x48, 0x8B, 0x7F, 0x20,          // mov rdi, [rdi+0x20]
      0xBE, 0x07, 0x00, 0x00, 0x00,    // mov esi, 7
      0xBA, 0x08, 0x00, 0x00, 0x00,    // mov edx, 8
      0xB9, 0x09, 0x00, 0x00, 0x00};   // mov ecx, 9
  Call(FourBody, Four, 0xE8, SetsOne); // call sets_one
  FourBody.insert(FourBody.end(), {0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                                   0xC3});                 // ret
  put(Code, Four, FourBody);
  put(Code, Forward2,
      {0x48, 0x8B, 0x07,                              // mov rax, [rdi]
       0xFF, 0x60, 0x18});                            // jmp [rax+0x18]
  std::vector<uint8_t> FiveBody = {0x53,              // push rbx
                                   0x48, 0x89, 0xFB}; // mov rbx, rdi
  Call(FiveBody, Five, 0xE8, OtherStub);              // call other
  FiveBody.insert(FiveBody.end(), {0x48, 0x8B, 0x3B,  // mov rdi, [rbx]
                                   0xBE, 0x01, 0x00, 0x00, 0x00, // mov esi, 1
                                   0xBA, 0x02, 0x00, 0x00, 0x00, // mov edx, 2
                                   0xB9, 0x03, 0x00, 0x00, 0x00, // mov ecx, 3
                                   0x31, 0xC0});                 // xor eax, eax
  Call(FiveBody, Five, 0xE8, Forward2);    // call forward2
  FiveBody.insert(FiveBody.end(), {0x5B,   // pop rbx
                                   0xC3}); // ret
  put(Code, Five, FiveBody);
  std::vector<uint8_t> SixBody = {0x48, 0x83, 0xEC, 0x08, // sub rsp, 8
                                  0x48, 0x8B, 0x7F, 0x10, // mov rdi, [rdi+0x10]
                                  0xBE, 0x07, 0x00, 0x00, 0x00, // mov esi, 7
                                  0xBA, 0x08, 0x00, 0x00, 0x00, // mov edx, 8
                                  0xB9, 0x09, 0x00, 0x00, 0x00, // mov ecx, 9
                                  0x41, 0xB8, 0x0A, 0x00, 0x00,
                                  0x00,                  // mov r8d, 10
                                  0x31, 0xC0};           // xor eax, eax
  Call(SixBody, Six, 0xE8, Forward2);                    // call forward2
  SixBody.insert(SixBody.end(), {0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                                 0xC3});                 // ret
  put(Code, Six, SixBody);
  put(Code, Maybe,
      {0x48, 0x8B, 0x47, 0x28,                         // mov rax, [rdi+0x28]
       0x48, 0x85, 0xC0,                               // test rax, rax
       0x74, 0x02,                                     // je zero
       0xFF, 0xE0,                                     // jmp rax
       0x31, 0xC0,                                     // zero: xor eax, eax
       0xC3});                                         // ret
  std::vector<uint8_t> SevenBody = {0x53,              // push rbx
                                    0x48, 0x89, 0xFB}; // mov rbx, rdi
  Call(SevenBody, Seven, 0xE8, OtherStub);             // call other
  SevenBody.insert(SevenBody.end(),
                   {0x48, 0x8B, 0x3B,               // mov rdi, [rbx]
                    0xBE, 0x01, 0x00, 0x00, 0x00,   // mov esi, 1
                    0xBA, 0x02, 0x00, 0x00, 0x00}); // mov edx, 2
  Call(SevenBody, Seven, 0xE8, Maybe);              // call maybe
  SevenBody.insert(SevenBody.end(), {0x5B,          // pop rbx
                                     0xC3});        // ret
  put(Code, Seven, SevenBody);
  std::vector<uint8_t> MiddleBody = {
      0x48, 0x83, 0xEC, 0x08,                            // sub rsp, 8
      0x48, 0x8B, 0x7F, 0x08};                           // mov rdi, [rdi+8]
  Call(MiddleBody, Middle, 0xE8, Forward);               // call forward
  MiddleBody.insert(MiddleBody.end(), {0x83, 0xC0, 0x01, // add eax, 1
                                       0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                                       0xC3});                 // ret
  put(Code, Middle, MiddleBody);
  std::vector<uint8_t> OuterBody = {0x48, 0x83, 0xEC, 0x08}; // sub rsp, 8
  Call(OuterBody, Outer, 0xE8, Middle);                      // call middle
  OuterBody.insert(OuterBody.end(), {0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                                     0xC3});                 // ret
  put(Code, Outer, OuterBody);
  put(Code, Forward3,
      {0x48, 0x8B, 0x07,                              // mov rax, [rdi]
       0xFF, 0x60, 0x20});                            // jmp [rax+0x20]
  std::vector<uint8_t> EightBody = {0x53,             // push rbx
                                    0x89, 0xF3,       // mov ebx, esi
                                    0x48, 0x8B, 0x3F, // mov rdi, [rdi]
                                    0xBA, 0x02, 0x00, 0x00, 0x00}; // mov edx, 2
  Call(EightBody, Eight, 0xE8, Forward3);        // call forward3
  EightBody.insert(EightBody.end(), {0x01, 0xD8, // add eax, ebx
                                     0x5B,       // pop rbx
                                     0xC3});     // ret
  put(Code, Eight, EightBody);
  put(Code, Stacked,
      {0x48, 0x8B, 0x44, 0x24, 0x08,                  // mov rax, [rsp+8]
       0xFF, 0xE0});                                  // jmp rax
  std::vector<uint8_t> NineBody = {0x48, 0x8D, 0x05}; // lea rax, [rip+other]
  for (uint8_t B : rel32(Nine + 7, OtherStub))
    NineBody.push_back(B);
  NineBody.insert(NineBody.end(), {0x50,                           // push rax
                                   0xBF, 0x01, 0x00, 0x00, 0x00,   // mov edi, 1
                                   0xBE, 0x02, 0x00, 0x00, 0x00}); // mov esi, 2
  Call(NineBody, Nine, 0xE8, Stacked);                     // call stacked
  NineBody.insert(NineBody.end(), {0x48, 0x83, 0xC4, 0x08, // add rsp, 8
                                   0xC3});                 // ret
  put(Code, Nine, NineBody);
  put(Code, Called,
      {0x48, 0x83, 0xEC, 0x08,                            // sub rsp, 8
       0xFF, 0x57, 0x08,                                  // call [rdi+8]
       0x48, 0x83, 0xC4, 0x08,                            // add rsp, 8
       0xC3});                                            // ret
  std::vector<uint8_t> TenBody = {0x48, 0x83, 0xEC, 0x08, // sub rsp, 8
                                  0x48, 0x8B, 0x7F, 0x30, // mov rdi, [rdi+0x30]
                                  0xBE, 0x07, 0x00, 0x00, 0x00,  // mov esi, 7
                                  0xBA, 0x08, 0x00, 0x00, 0x00}; // mov edx, 8
  Call(TenBody, Ten, 0xE8, Called);                              // call called
  TenBody.insert(TenBody.end(), {0x48, 0x83, 0xC4, 0x08,         // add rsp, 8
                                 0xC3});                         // ret
  put(Code, Ten, TenBody);
  const BinaryImage Img = makeImportImage(
      std::move(Code), {{Forward, "forward"},   {One, "one"},
                        {Two, "two"},           {Three, "three"},
                        {Wrapper, "wrapper"},   {SetsOne, "sets_one"},
                        {Four, "four"},         {Forward2, "forward2"},
                        {Five, "five"},         {Six, "six"},
                        {Maybe, "maybe"},       {Seven, "seven"},
                        {Middle, "middle"},     {Outer, "outer"},
                        {Forward3, "forward3"}, {Eight, "eight"},
                        {Stacked, "stacked"},   {Nine, "nine"},
                        {Called, "called"},     {Ten, "ten"}},
      {{OtherStub, "neverd_other_import"}});
  const std::string Source = liftEntries(
      Img, {Forward, One,      Two,   Three,   Wrapper, OtherStub, SetsOne,
            Four,    Forward2, Five,  Six,     Maybe,   Seven,     Middle,
            Outer,   Forward3, Eight, Stacked, Nine,    Called,    Ten});
  EXPECT_EQ(declaredParameters(Source, "forward"), 4u) << Source;
  // Its call passes them all on.
  EXPECT_NE(body(Source, "forward").find("arg0, arg1, arg2, arg3);"),
            std::string::npos)
      << Source;
  for (const char *Caller : {"one", "two", "three", "wrapper"})
    EXPECT_EQ(callArguments(body(Source, Caller), "forward"), 4)
        << Caller << "\n"
        << Source;
  // The local one reads back is what the routine writes through the address
  // one passes it.
  EXPECT_NE(body(Source, "one").find("&"), std::string::npos) << Source;
  EXPECT_EQ(declaredParameters(Source, "wrapper"), 4u) << Source;
  EXPECT_EQ(declaredParameters(Source, "sets_one"), 1u) << Source;
  // Its call passes the ESI it sets.
  EXPECT_NE(body(Source, "sets_one").find("arg0, (uint64_t)1)"),
            std::string::npos)
      << Source;
  EXPECT_EQ(declaredParameters(Source, "forward2"), 5u) << Source;
  for (const char *Caller : {"five", "six"})
    EXPECT_EQ(callArguments(body(Source, Caller), "forward2"), 5)
        << Caller << "\n"
        << Source;
  EXPECT_EQ(declaredParameters(Source, "maybe"), 3u) << Source;
  EXPECT_EQ(callArguments(body(Source, "seven"), "maybe"), 3) << Source;
  EXPECT_EQ(declaredParameters(Source, "middle"), 4u) << Source;
  EXPECT_EQ(callArguments(body(Source, "outer"), "middle"), 4) << Source;
  EXPECT_EQ(declaredParameters(Source, "outer"), 4u) << Source;
  EXPECT_EQ(body(Source, "outer").find("__builtin_trap"), std::string::npos)
      << Source;
  EXPECT_EQ(declaredParameters(Source, "forward3"), 3u) << Source;
  EXPECT_EQ(callArguments(body(Source, "eight"), "forward3"), 3) << Source;
  EXPECT_EQ(declaredParameters(Source, "called"), 3u) << Source;
  EXPECT_NE(body(Source, "called").find("arg0, arg1, arg2);"),
            std::string::npos)
      << Source;
  EXPECT_EQ(callArguments(body(Source, "ten"), "called"), 3) << Source;
  EXPECT_EQ(declaredParameters(Source, "nine"), 0u) << Source;
  EXPECT_NE(body(Source, "nine").find("stacked(1, 2,"), std::string::npos)
      << Source;
}

TEST(SysVCallContract, AWayThatLeavesOnlyLeftoversSetsNoPointerArgument) {
  // dispatch(obj, flag) calls one import or another, then loads RDX for a
  // store and, where a flag says, calls through the pointer obj holds, as
  // gawk's init_vars calls `(*vp->assign)()`: every way into that call
  // leaves RDI and RSI holding only what a call left there, so the pointer
  // takes no argument, and RDX, set in the block before, is none either.
  // keep(obj, flag) passes obj in RDI on one way, so its call keeps its
  // arguments.
  constexpr va_t Dispatch = Text, Keep = Text + 0x40;
  constexpr va_t FirstStub = Text + 0x100, SecondStub = Text + 0x108;
  std::vector<uint8_t> Code(0x120, 0xCC);
  // join: mov rdx, [rbx+0x20]; mov [rbx+8], rdx; mov rax, [rbx+0x28];
  // cmp byte [rbx+0x30], 0; je done; call rax; done: xor eax, eax;
  // pop rbx; ret.
  const std::vector<uint8_t> Join = {
      0x48, 0x8B, 0x53, 0x20, 0x48, 0x89, 0x53, 0x08, 0x48, 0x8B, 0x43, 0x28,
      0x80, 0x7B, 0x30, 0x00, 0x74, 0x02, 0xFF, 0xD0, 0x31, 0xC0, 0x5B, 0xC3};
  // push rbx; mov rbx, rdi; test esi, esi; je second; call first; jmp join;
  // second: call second.
  std::vector<uint8_t> D = {0x53, 0x48, 0x89, 0xFB, 0x85,
                            0xF6, 0x74, 0x07, 0xE8};
  for (uint8_t B : rel32(Dispatch + 0x0D, FirstStub))
    D.push_back(B);
  D.insert(D.end(), {0xEB, 0x05, 0xE8});
  for (uint8_t B : rel32(Dispatch + 0x14, SecondStub))
    D.push_back(B);
  D.insert(D.end(), Join.begin(), Join.end());
  put(Code, Dispatch, D);
  // push rbx; mov rbx, rdi; test esi, esi; je second; mov rdi, rbx;
  // jmp join; second: call second.
  std::vector<uint8_t> K = {0x53, 0x48, 0x89, 0xFB, 0x85, 0xF6, 0x74,
                            0x05, 0x48, 0x89, 0xDF, 0xEB, 0x05, 0xE8};
  for (uint8_t B : rel32(Keep + 0x12, SecondStub))
    K.push_back(B);
  K.insert(K.end(), Join.begin(), Join.end());
  put(Code, Keep, K);
  const BinaryImage Img =
      makeImportImage(std::move(Code), {{Dispatch, "dispatch"}, {Keep, "keep"}},
                      {{FirstStub, "neverd_first_import"},
                       {SecondStub, "neverd_second_import"}});
  const std::string Source = liftEntries(Img, {Dispatch, Keep});
  const std::string Dispatched = body(Source, "dispatch");
  ASSERT_FALSE(Dispatched.empty()) << Source;
  EXPECT_EQ(Dispatched.find("__builtin_trap"), std::string::npos) << Source;
  EXPECT_NE(Dispatched.find("))();"), std::string::npos) << Source;
  const std::string Kept = body(Source, "keep");
  ASSERT_FALSE(Kept.empty()) << Source;
  EXPECT_EQ(Kept.find("))();"), std::string::npos) << Source;
}

TEST(SysVCallContract, AnOptionalTableIndexNeedsItsOwnArgumentSetup) {
  // visit((i & 8) ? &table[i & 7] : 0, i). GCC uses RDX only as the
  // scaled index on the non-null path. On the null path reading it as a
  // third operand would trap. The other callers supply a third word or
  // use the incoming RDX in their test, then forward it on the null path.
  constexpr va_t Both = Text + 0x40, Forward = Text + 0x80;
  constexpr va_t Stub = Text + 0xC0, Table = 0x402000;
  std::vector<uint8_t> Code(0xE0, 0xCC);
  for (va_t Entry : {Text, Both, Forward}) {
    // mov rsi,rdi; xor edi,edi
    std::vector<uint8_t> B = {0x48, 0x89, 0xFE, 0x31, 0xFF};
    if (Entry == Both)
      B.insert(B.end(), {0xBA, 17, 0, 0, 0}); // mov edx,17
    if (Entry == Forward)
      B.insert(B.end(), {0xF6, 0xC2, 8}); // test dl,8
    else
      B.insert(B.end(), {0x40, 0xF6, 0xC6, 8}); // test sil,8
    // je join; mov rdx,rsi; lea rax,[rip+table]
    B.insert(B.end(), {0x74, 17, 0x48, 0x89, 0xF2, 0x48, 0x8D, 0x05});
    for (uint8_t Byte : rel32(Entry + B.size() + 4, Table))
      B.push_back(Byte);
    // and edx,7; lea rdi,[rax+rdx*4]; join: jmp visit@PLT
    B.insert(B.end(), {0x83, 0xE2, 7, 0x48, 0x8D, 0x3C, 0x90, 0xE9});
    for (uint8_t Byte : rel32(Entry + B.size() + 4, Stub))
      B.push_back(Byte);
    put(Code, Entry, B);
  }
  auto Img = makeImportImage(
      std::move(Code),
      {{Text, "pick"}, {Both, "both_paths"}, {Forward, "forward_word"}},
      {{Stub, "neverd_visit"}});
  addReadOnlyData(Img, Table, std::string(32, 'A'));
  for (const auto Entry : {Text, Both, Forward}) {
    SCOPED_TRACE(Entry);
    llvm::LLVMContext Ctx;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {Entry, Stub};
    auto Result = Pipeline().run(Img, Ctx, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    const auto Caller = llvm::find_if(
        Result.MedFuncs, [&](const auto &Func) { return Func.Entry == Entry; });
    ASSERT_NE(Caller, Result.MedFuncs.end());
    const auto &Calls = Caller->CallInfos;
    ASSERT_EQ(Calls.size(), 1u);
    EXPECT_EQ(Calls.front().Args.size(), Entry == Text ? 2u : 3u);
  }
  for (const auto &Source : {liftWhole(Img), liftWhole(Img, /*LLVM=*/true)}) {
    const auto Caller = body(Source, "pick");
    EXPECT_NE(Caller.find("neverd_visit("), std::string::npos) << Source;
    EXPECT_EQ(Caller.find("__builtin_trap"), std::string::npos) << Caller;
  }
}

TEST(SysVCallContract, ACallThatLoadsNoVectorCountTakesWhatEveryWaySets) {
  // Each function sets RSI on one way and calls another import on the
  // other, then calls an import nothing describes with RDI set.  fixed()
  // loads EAX from memory before that call, and mixed() loads 1 into it on
  // the first way and leaves the other import's result on the second: some
  // way leaves in AL a value no compiler knew, so no count of vector
  // registers, and the callee is of fixed arity, which a compiler passes
  // each of its arguments on every way: RSI is none.  cross() loads a
  // different count on each way, as two cross-jumped calls of a variadic
  // routine do; zero() enters the call on each way by the edge a test
  // proves EAX zero, which GCC passes as the count; entry() leaves on one
  // way the AL it was entered with and loads zero on the other.  Each of
  // their calls keeps RSI.  Those three call an import of their own, which
  // no call shows of fixed arity, so what fixed() and mixed() leave bounds
  // none of them (fixedArityBounds).
  constexpr va_t Fixed = Text, Cross = Text + 0x40, Zero = Text + 0x80;
  constexpr va_t Entry = Text + 0xC0, Mixed = Text + 0x100;
  constexpr va_t TargetStub = Text + 0x140, OtherStub = Text + 0x148;
  constexpr va_t KeepStub = Text + 0x150;
  std::vector<uint8_t> Code(0x160, 0xCC);
  // push rbx; mov rbx, rdi; test esi, esi; je other (+Skip).
  const auto Prologue = [](uint8_t Skip) {
    return std::vector<uint8_t>{0x53, 0x48, 0x89, 0xFB, 0x85, 0xF6, 0x74, Skip};
  };
  const auto Call = [&](std::vector<uint8_t> &Body, va_t Start, va_t To) {
    Body.push_back(0xE8);
    for (uint8_t B : rel32(Start + Body.size() + 4, To))
      Body.push_back(B);
  };
  // mov rdi, rbx; call the import; xor eax, eax; pop rbx; ret.
  const auto Finish = [&](std::vector<uint8_t> &Body, va_t Start, va_t Import) {
    Body.insert(Body.end(), {0x48, 0x89, 0xDF});
    Call(Body, Start, Import);
    Body.insert(Body.end(), {0x31, 0xC0, 0x5B, 0xC3});
  };
  // mov esi, 7; jmp join; other: call other.
  std::vector<uint8_t> F = Prologue(0x07);
  F.insert(F.end(), {0xBE, 0x07, 0x00, 0x00, 0x00, 0xEB, 0x05});
  Call(F, Fixed, OtherStub);
  F.insert(F.end(), {0x8B, 0x43, 0x10}); // mov eax, [rbx+0x10]
  Finish(F, Fixed, TargetStub);
  put(Code, Fixed, F);
  // mov esi, 7; mov eax, 1; jmp join; other: call other; xor eax, eax.
  std::vector<uint8_t> C = Prologue(0x0C);
  C.insert(C.end(), {0xBE, 0x07, 0x00, 0x00, 0x00, 0xB8, 0x01, 0x00, 0x00, 0x00,
                     0xEB, 0x07});
  Call(C, Cross, OtherStub);
  C.insert(C.end(), {0x31, 0xC0});
  Finish(C, Cross, KeepStub);
  put(Code, Cross, C);
  // mov esi, 7; mov eax, 1; jmp join; other: call other.
  std::vector<uint8_t> M = Prologue(0x0C);
  M.insert(M.end(), {0xBE, 0x07, 0x00, 0x00, 0x00, 0xB8, 0x01, 0x00, 0x00, 0x00,
                     0xEB, 0x05});
  Call(M, Mixed, OtherStub);
  Finish(M, Mixed, TargetStub);
  put(Code, Mixed, M);
  // mov esi, 7; mov eax, [rbx+0x10]; test eax, eax; je call; xor eax, eax;
  // pop rbx; ret; other: call other; test eax, eax; je call; xor eax, eax;
  // pop rbx; ret; call: the call.
  std::vector<uint8_t> Z = Prologue(0x10);
  Z.insert(Z.end(), {0xBE, 0x07, 0x00, 0x00, 0x00, 0x8B, 0x43, 0x10, 0x85, 0xC0,
                     0x74, 0x11, 0x31, 0xC0, 0x5B, 0xC3});
  Call(Z, Zero, OtherStub);
  Z.insert(Z.end(), {0x85, 0xC0, 0x74, 0x04, 0x31, 0xC0, 0x5B, 0xC3});
  Finish(Z, Zero, KeepStub);
  put(Code, Zero, Z);
  // mov esi, 7; jmp join; other: call other; xor eax, eax.
  std::vector<uint8_t> E = Prologue(0x07);
  E.insert(E.end(), {0xBE, 0x07, 0x00, 0x00, 0x00, 0xEB, 0x07});
  Call(E, Entry, OtherStub);
  E.insert(E.end(), {0x31, 0xC0});
  Finish(E, Entry, KeepStub);
  put(Code, Entry, E);
  const BinaryImage Img = makeImportImage(std::move(Code),
                                          {{Fixed, "fixed"},
                                           {Cross, "cross"},
                                           {Zero, "zero"},
                                           {Entry, "entry"},
                                           {Mixed, "mixed"}},
                                          {{TargetStub, "neverd_target_import"},
                                           {OtherStub, "neverd_other_import"},
                                           {KeepStub, "neverd_keep_import"}});
  // The stub's jump through its slot is an indirect call, which makes the
  // run recover its calls' arguments as a run of the whole image does.
  const std::string Source =
      liftEntries(Img, {Fixed, Cross, Zero, Entry, Mixed, TargetStub});
  // The arguments of the call of \p Callee in \p Name's body.
  const auto Arguments = [&](const char *Name,
                             const char *Callee = "neverd_keep_import") -> int {
    const std::string Body = body(Source, Name);
    const size_t At = Body.find(std::string(Callee) + "(");
    if (At == std::string::npos)
      return -1;
    int Depth = 0, Count = 0;
    for (size_t I = At + strlen(Callee); I < Body.size(); ++I) {
      const char Ch = Body[I];
      if (Ch == '(' && Depth++ == 0 && Body[I + 1] != ')')
        Count = 1;
      else if (Ch == ')' && --Depth == 0)
        return Count;
      else if (Ch == ',' && Depth == 1)
        ++Count;
    }
    return -1;
  };
  for (const char *Name : {"fixed", "mixed"}) {
    EXPECT_EQ(Arguments(Name, "neverd_target_import"), 1) << Name << "\n"
                                                          << Source;
    EXPECT_EQ(body(Source, Name).find("__builtin_trap"), std::string::npos)
        << Name << "\n"
        << Source;
  }
  for (const char *Name : {"cross", "zero", "entry"})
    EXPECT_EQ(Arguments(Name), 2) << Name << "\n" << Source;
}

} // namespace

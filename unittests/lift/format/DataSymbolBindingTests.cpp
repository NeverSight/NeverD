//===- DataSymbolBindingTests.cpp - Named dynamic data pointers -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "../../HostCompiler.h"
#include "../core/PointerCallText.h"
#include "NeverDLiftFixture.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/loader/DataSymbolBinding.h"
#include "neverd/object/ELFLayout.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <cctype>
#include <cstring>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace neverd;
using pointer_call_text_test::pointerCallArguments;
namespace {
#if defined(__linux__) && defined(__x86_64__)
constexpr bool CanRunX64ELF = true;
#else
constexpr bool CanRunX64ELF = false;
#endif

class DataSymbolBindingTest : public NeverDLiftTest {
protected:
  fs::path library(llvm::StringRef Target, bool Relro = true,
                   bool StandardIO = false, bool Sectionless = false,
                   bool LoopCall = false) {
    auto Source = tmpFile(Target.str() + ".c");
    auto Object = tmpFile(Target.str() + ".o");
    auto Library = tmpFile(Target.str() + ".so");
    std::ofstream Out(Source);
    Out << "extern int shared_counter; int counter_def = 5;\n"
           "int bump(void) { return ++shared_counter; }\n"
           "int readdef(void) { return counter_def; }\n";
    if (StandardIO)
      Out << "#include <stdio.h>\n"
             "int put(const char *s) { return fputs(s, stdout); }\n";
    if (LoopCall)
      Out << "extern int abs(int);\n"
             "__attribute__((no_builtin(\"abs\"))) int call_loop(void) {\n"
             "  int result=0;\n"
             "  for(int i=0;i<4;++i) result += abs(shared_counter+i);\n"
             "  return result;\n}\n";
    Out.close();
    auto Compile =
        exec(NEVERD_TEST_CLANG, {"--target=" + Target.str(), "-fPIC", "-O1",
                                 "-c", Source.string(), "-o", Object.string()});
    EXPECT_TRUE(Compile.ok()) << Compile.err;
    // A portable immutable slot must fit the largest supported Arm page,
    // including when this cross-target fixture is built on an x86 host.
    const auto Page = std::to_string(kELFArmMaxProtectionPageSize);
    auto Link = exec("ld.lld",
                     {"-shared", "-z", Relro ? "relro" : "norelro", "-z",
                      "max-page-size=" + Page, "-z", "common-page-size=" + Page,
                      Object.string(), "-o", Library.string()});
    EXPECT_TRUE(Link.ok()) << Link.err;
    if (Sectionless) {
      std::ifstream Input(Library, std::ios::binary);
      std::vector<char> Bytes(std::istreambuf_iterator<char>(Input), {});
      Input.close();
      auto Strip = [&]<typename Header>() {
        Header H;
        std::memcpy(&H, Bytes.data(), sizeof(H));
        H.e_shoff = 0;
        H.e_shnum = 0;
        H.e_shstrndx = 0;
        std::memcpy(Bytes.data(), &H, sizeof(H));
      };
      if (Bytes[llvm::ELF::EI_CLASS] == llvm::ELF::ELFCLASS64)
        Strip.template operator()<llvm::ELF::Elf64_Ehdr>();
      else
        Strip.template operator()<llvm::ELF::Elf32_Ehdr>();
      std::ofstream Output(Library, std::ios::binary | std::ios::trunc);
      Output.write(Bytes.data(), Bytes.size());
    }
    return Library;
  }

  /// The shared library \p Name built from \p Code for \p Target, linked
  /// against the libraries \p Inputs names.
  fs::path sharedLibrary(llvm::StringRef Target, llvm::StringRef Name,
                         llvm::StringRef Code,
                         std::vector<std::string> Inputs = {}) {
    auto Source = tmpFile(Target.str() + "-" + Name.str() + ".c");
    auto Object = tmpFile(Target.str() + "-" + Name.str() + ".o");
    auto Library = tmpFile(Target.str() + "-" + Name.str() + ".so");
    std::ofstream(Source) << Code.str();
    auto Compile =
        exec(NEVERD_TEST_CLANG,
             {"--target=" + Target.str(), "-fPIC", "-O1", "-fno-builtin", "-c",
              Source.string(), "-o", Object.string()});
    EXPECT_TRUE(Compile.ok()) << Compile.err;
    Inputs.insert(Inputs.begin(), Object.string());
    Inputs.insert(Inputs.begin(), "-shared");
    Inputs.push_back("-o");
    Inputs.push_back(Library.string());
    auto Link = exec("ld.lld", Inputs);
    EXPECT_TRUE(Link.ok()) << Link.err;
    return Library;
  }

  // Pointer variables a library starts at `pick`, which a second library
  // defines, so the dynamic symbol is an undefined function.  The calls are
  // not tail calls, and neither passes an argument: what they test is which
  // function they reach.
  fs::path hookLibrary(llvm::StringRef Target) {
    const auto Pick =
        sharedLibrary(Target, "pick", "int pick(void) { return 5; }\n");
    return sharedLibrary(
        Target, "hook",
        "int pick(void);\n"
        "static int (*hook)(void) = pick;\n"
        "static int (*volatile spare)(void) = pick;\n"
        "int call_hook(void) { return hook() + 1; }\n"
        "int call_spare(void) { return spare() + 1; }\n"
        "void set_hooks(int (*f)(void)) { hook = f; spare = f; }\n",
        {Pick.string()});
  }

  // Pointer variables a library starts at routines the prototype list knows
  // (a stub library stands in for libc) and at one of its own functions, each
  // called with the arguments its caller received; `plain` starts at a
  // routine nothing describes.
  fs::path argumentLibrary(llvm::StringRef Target) {
    const auto Stub = sharedLibrary(
        Target, "cstub",
        "int puts(const char *s) { return s ? 1 : 0; }\n"
        "int strcmp(const char *a, const char *b) { return a != b; }\n"
        "void exit(int code) { for (;;) (void)code; }\n"
        "int plain_target(int v) { return -v; }\n");
    return sharedLibrary(
        Target, "arguments",
        "int puts(const char *);\n"
        "int strcmp(const char *, const char *);\n"
        "void exit(int);\n"
        "int plain_target(int);\n"
        "static void (*volatile sink)(int) = exit;\n"
        "static int (*volatile put)(const char *) = puts;\n"
        "static int (*volatile cmp)(const char *, const char *) = strcmp;\n"
        "static int (*volatile plain)(int) = plain_target;\n"
        "static __attribute__((noinline)) int add2(int a, int b) {\n"
        "  return a + 3 * b;\n"
        "}\n"
        "static int (*volatile local_hook)(int, int) = add2;\n"
        "static __attribute__((noinline)) int take4(int a, int b, int c,\n"
        "                                           void *p) {\n"
        "  return a + b + c + (p != 0);\n"
        "}\n"
        "static int (*self_hook)(int, int, int, void *) = take4;\n"
        "__attribute__((noinline)) void die(int code) { sink(code); }\n"
        "__attribute__((noinline)) int say(const char *s) { return put(s); }\n"
        "__attribute__((noinline)) int same(const char *a, const char *b) {\n"
        "  return cmp(a, b) == 0;\n"
        "}\n"
        "__attribute__((noinline)) int tail_local(int a, int b) {\n"
        "  return local_hook(a, b);\n"
        "}\n"
        "__attribute__((noinline)) int call_local(int a, int b) {\n"
        "  return local_hook(a, b) + 1;\n"
        "}\n"
        "__attribute__((noinline)) int call_plain(int v) {\n"
        "  return plain(v) + 1;\n"
        "}\n"
        "__attribute__((noinline)) int call_self(int a, int b, int c) {\n"
        "  return self_hook(a, b, c, (void *)self_hook) + 1;\n"
        "}\n"
        "void set_hooks(int (*f)(int, int)) { local_hook = f; }\n"
        "void set_self(int (*f)(int, int, int, void *)) { self_hook = f; }\n",
        {Stub.string()});
  }

  // Variadic calls made after a join of two calls, which leave their scratch
  // registers behind: to a routine of the library whose save area starts
  // past its named parameter, to an import nothing describes, and as a tail
  // call that sets every argument register.
  fs::path variadicLibrary(llvm::StringRef Target) {
    const auto Stub =
        sharedLibrary(Target, "vstub",
                      "int puts(const char *s) { return s != 0; }\n"
                      "int vprintf(const char *f, __builtin_va_list ap) {\n"
                      "  (void)ap;\n"
                      "  return f != 0;\n"
                      "}\n"
                      "int hook(const char *s) { return s == 0; }\n"
                      "int ext_note(const char *f, ...) { return f != 0; }\n");
    return sharedLibrary(
        Target, "variadic",
        "int puts(const char *);\n"
        "int vprintf(const char *, __builtin_va_list);\n"
        "int hook(const char *);\n"
        "int ext_note(const char *, ...);\n"
        "__attribute__((noinline, visibility(\"hidden\")))\n"
        "int note(const char *fmt, ...) {\n"
        "  __builtin_va_list ap;\n"
        "  __builtin_va_start(ap, fmt);\n"
        "  int n = vprintf(fmt, ap);\n"
        "  __builtin_va_end(ap);\n"
        "  return n;\n"
        "}\n"
        "__attribute__((noinline)) int fmt_only(int c, const char *s) {\n"
        "  if (c) puts(s); else hook(s);\n"
        "  return note(\"plain\\n\");\n"
        "}\n"
        "__attribute__((noinline)) int fmt_one(int c, const char *s) {\n"
        "  if (c) puts(s); else hook(s);\n"
        "  return note(\"%d\\n\", c);\n"
        "}\n"
        "__attribute__((noinline)) int fmt_import(int c, const char *s) {\n"
        "  if (c) puts(s); else hook(s);\n"
        "  return ext_note(\"plain\\n\");\n"
        "}\n"
        "__attribute__((noinline)) int fwd3(int c) {\n"
        "  return note(\"%d %d %d\\n\", c, c + 1, c + 2);\n"
        "}\n",
        {Stub.string()});
  }

  // A routine that reads four argument registers, and callers that declare
  // it with one, so a call sets only the first: after another call, after a
  // join of two calls, and in a destructor that runs on both a normal and an
  // exceptional path.  The routine has a unit of its own, where the callers'
  // compiler cannot see that it reads the others and set them.
  fs::path leftoverLibrary(llvm::StringRef Target) {
    const std::string Prefix = Target.str() + "-leftover";
    const auto Callee = tmpFile(Prefix + "-reads4.c");
    const auto Callers = tmpFile(Prefix + "-callers.cpp");
    const auto CalleeObject = tmpFile(Prefix + "-reads4.o");
    const auto CallersObject = tmpFile(Prefix + "-callers.o");
    const auto Library = tmpFile(Prefix + ".so");
    std::ofstream(Callee) << "volatile long Sink;\n"
                             "__attribute__((visibility(\"hidden\")))\n"
                             "long reads4(long a, long b, long c, long d) {\n"
                             "  Sink = a + b + c + d;\n"
                             "  return Sink;\n"
                             "}\n";
    std::ofstream(Callers)
        << "extern \"C\" {\n"
           "__attribute__((visibility(\"hidden\"))) long reads4(long);\n"
           "void step(int);\n"
           "void other(int);\n"
           "void thrower(int);\n"
           "__attribute__((noinline)) long after_call(long v) {\n"
           "  step(1);\n"
           "  return reads4(v) + 1;\n"
           "}\n"
           "__attribute__((noinline)) long after_branch(int c, long v) {\n"
           "  if (c)\n"
           "    step(1);\n"
           "  else\n"
           "    other(2);\n"
           "  return reads4(v) + 1;\n"
           "}\n"
           "}\n"
           "struct Guard {\n"
           "  long V;\n"
           "  ~Guard() { reads4(V); }\n"
           "};\n"
           "extern \"C\" __attribute__((noinline)) long guarded(long v) {\n"
           "  Guard G{v};\n"
           "  thrower(1);\n"
           "  return 0;\n"
           "}\n";
    for (const auto &[Source, Object] :
         {std::pair{Callee, CalleeObject}, std::pair{Callers, CallersObject}}) {
      auto Compile =
          exec(NEVERD_TEST_CLANG,
               {"--target=" + Target.str(), "-fPIC", "-O1", "-fexceptions",
                "-c", Source.string(), "-o", Object.string()});
      EXPECT_TRUE(Compile.ok()) << Compile.err;
    }
    auto Link = exec("ld.lld", {"-shared", CallersObject.string(),
                                CalleeObject.string(), "-o", Library.string()});
    EXPECT_TRUE(Link.ok()) << Link.err;
    return Library;
  }

  // An image's own copy of the unwinder's _Unwind_Resume, whose body reads
  // argument registers no caller sets, and a routine that calls it after
  // another call.  libgcc's saves the exception-data registers as it enters
  // for the __builtin_eh_return that ends it (x0-x3, RAX and RDX); LLVM
  // libunwind's passes them on to __unw_getcontext, which stores them all.
  fs::path unwinderLibrary(llvm::StringRef Target) {
    if (Target.starts_with("aarch64"))
      return assembledLibrary(Target, "unwinder", R"(.text
.globl _Unwind_Resume
.hidden _Unwind_Resume
.type _Unwind_Resume,%function
_Unwind_Resume:
  stp x29, x30, [sp, #-64]!
  mov x29, sp
  stp x19, x20, [sp, #16]
  stp x0, x1, [sp, #32]
  stp x2, x3, [sp, #48]
  mov x19, x0
  add x1, x29, #64
  bl install
  mov x4, x0
  ldp x0, x1, [sp, #32]
  ldp x2, x3, [sp, #48]
  ldp x19, x20, [sp, #16]
  ldp x29, x30, [sp], #64
  add sp, sp, x4
  ret
.size _Unwind_Resume, .-_Unwind_Resume
.globl resume_after
.type resume_after,%function
resume_after:
  stp x29, x30, [sp, #-32]!
  mov x29, sp
  str x19, [sp, #16]
  mov x19, x0
  mov w0, #1
  bl step
  mov x0, x19
  bl _Unwind_Resume
.size resume_after, .-resume_after
)");
    if (Target.starts_with("armv7"))
      return assembledLibrary(Target, "unwinder", R"(.syntax unified
.arm
.text
.globl __unw_getcontext
.hidden __unw_getcontext
.type __unw_getcontext,%function
__unw_getcontext:
  stm r0, {r0-r12}
  str sp, [r0, #52]
  str lr, [r0, #56]
  str lr, [r0, #60]
  mov r0, #0
  bx lr
.size __unw_getcontext, .-__unw_getcontext
.globl _Unwind_Resume
.hidden _Unwind_Resume
.type _Unwind_Resume,%function
_Unwind_Resume:
  push {r4, lr}
  sub sp, sp, #64
  mov r4, r0
  mov r0, sp
  bl __unw_getcontext
  mov r0, r4
  mov r1, sp
  bl phase2
  add sp, sp, #64
  pop {r4, pc}
.size _Unwind_Resume, .-_Unwind_Resume
.globl resume_after
.type resume_after,%function
resume_after:
  push {r4, lr}
  mov r4, r0
  mov r0, #1
  bl step
  mov r0, r4
  bl _Unwind_Resume
  pop {r4, pc}
.size resume_after, .-resume_after
)");
    return sharedLibrary(
        Target, "unwinder",
        "long install(void *exc, void *frame);\n"
        "void step(int);\n"
        "__attribute__((noinline, visibility(\"hidden\")))\n"
        "void _Unwind_Resume(void *exc) {\n"
        "  __builtin_unwind_init();\n"
        "  long offset = install(exc, __builtin_frame_address(0));\n"
        "  __builtin_eh_return(offset, __builtin_return_address(0));\n"
        "}\n"
        "__attribute__((noinline)) void resume_after(void *exc) {\n"
        "  step(1);\n"
        "  _Unwind_Resume(exc);\n"
        "}\n");
  }

  /// The shared library \p Name assembled from \p Assembly for \p Target,
  /// linked with \p LinkFlags too.
  fs::path assembledLibrary(llvm::StringRef Target, llvm::StringRef Name,
                            llvm::StringRef Assembly,
                            std::vector<std::string> LinkFlags = {}) {
    auto Source = tmpFile(Target.str() + "-" + Name.str() + ".s");
    auto Object = tmpFile(Target.str() + "-" + Name.str() + ".o");
    auto Library = tmpFile(Target.str() + "-" + Name.str() + ".so");
    std::ofstream(Source) << Assembly.str();
    auto Assemble =
        exec(NEVERD_TEST_CLANG, {"--target=" + Target.str(), "-c",
                                 Source.string(), "-o", Object.string()});
    EXPECT_TRUE(Assemble.ok()) << Assemble.err;
    LinkFlags.insert(LinkFlags.end(),
                     {"-shared", Object.string(), "-o", Library.string()});
    auto Link = exec("ld.lld", LinkFlags);
    EXPECT_TRUE(Link.ok()) << Link.err;
    return Library;
  }

  /// The definition of \p Name in \p C, through its last statement.
  static std::string functionBody(const std::string &C,
                                  const std::string &Name) {
    const std::string Needle = " " + Name + "(";
    for (size_t At = C.find(Needle); At != std::string::npos;
         At = C.find(Needle, At + 1)) {
      const size_t Close = C.find(')', At);
      if (Close != std::string::npos && C.compare(Close, 3, ") {") == 0)
        return C.substr(At, C.find("\n}", Close) - At);
    }
    return {};
  }

  /// The parameter names of the definition \p Body begins with.
  static std::vector<std::string> parameterNames(const std::string &Body) {
    const size_t Open = Body.find('(');
    const size_t Close = Body.find(')');
    llvm::SmallVector<llvm::StringRef> Parts;
    llvm::StringRef(Body).slice(Open + 1, Close).split(Parts, ',');
    std::vector<std::string> Names;
    for (llvm::StringRef Part : Parts) {
      Part = Part.trim();
      if (!Part.empty() && Part != "void")
        Names.push_back(Part.rsplit(' ').second.ltrim('*').str());
    }
    return Names;
  }

  /// How many arguments each call of \p Callee in \p Body passes, in order.
  static std::vector<int> callArgumentCounts(const std::string &Body,
                                             const std::string &Callee) {
    std::vector<int> Counts;
    for (size_t At = Body.find(Callee + "("); At != std::string::npos;
         At = Body.find(Callee + "(", At + 1)) {
      if (At > 0 && (std::isalnum(static_cast<unsigned char>(Body[At - 1])) ||
                     Body[At - 1] == '_'))
        continue;
      int Depth = 0, Count = 0;
      bool Quoted = false, Any = false;
      for (size_t I = At + Callee.size(); I < Body.size(); ++I) {
        const char C = Body[I];
        if (Quoted) {
          if (C == '\\')
            ++I;
          else if (C == '"')
            Quoted = false;
          continue;
        }
        if (C == '"')
          Quoted = true;
        else if (C == '(' && ++Depth == 1)
          continue;
        else if (C == ')' && --Depth == 0) {
          Counts.push_back(Any ? Count + 1 : 0);
          break;
        } else if (C == ',' && Depth == 1)
          ++Count;
        if (Depth >= 1 && !std::isspace(static_cast<unsigned char>(C)))
          Any = true;
      }
    }
    return Counts;
  }

  std::string source(const BinaryImage &Image, bool LLVM,
                     std::initializer_list<const char *> Functions,
                     bool Only = false) {
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.SourceProjection = LLVM;
    Options.LiftMode = LLVM;
    Options.EmitDumpOutput = false;
    for (const auto *Name : Functions) {
      auto *Symbol = Image.findSymbol(Name);
      EXPECT_NE(Symbol, nullptr);
      if (Symbol)
        Options.OnlyFunctionEntries.insert(Symbol->Addr);
    }
    auto Result = Pipeline().run(Image, Context, Options);
    EXPECT_TRUE(Result.Success) << Result.Error;
    CEmitterOptions Emit;
    Emit.TheArch = Image.Arch;
    Emit.Format = Image.Format;
    Emit.Image = &Image;
    Emit.EmitIncludes = Image.Arch == Arch::X64;
    std::string C = Emit.EmitIncludes ? "" : "#include <stdint.h>\n";
    llvm::raw_string_ostream OS(C);
    if (LLVM) {
      EXPECT_NE(Result.LlvmModule, nullptr);
      if (Result.LlvmModule) {
        const llvm::Function *Function = nullptr;
        if (Only)
          for (const auto &F : *Result.LlvmModule)
            if (!F.isDeclaration()) {
              Function = &F;
              break;
            }
        EXPECT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, OS, Emit, nullptr,
                                        &Image, Function));
      }
    } else {
      EXPECT_EQ(Result.HighFuncs.size(), Functions.size());
      EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Emit));
    }
    return C;
  }
};

TEST_F(DataSymbolBindingTest, PICObjectsKeepTheirIdentityAcrossArchitectures) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  for (const char *Target : {"x86_64-linux-gnu", "i386-linux-gnu",
                             "armv7-linux-gnueabi", "aarch64-linux-gnu"}) {
    SCOPED_TRACE(Target);
    for (bool Sectionless : {false, true}) {
      SCOPED_TRACE(Sectionless);
      auto Loaded = loadBinary(library(Target, true, false, Sectionless));
      ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
      const auto Bindings = collectDataSymbolBindings(*Loaded);
      ASSERT_EQ(Bindings.size(), 2u);
      for (const auto &[Slot, Binding] : Bindings) {
        EXPECT_TRUE(Binding.Immutable);
        EXPECT_EQ(Binding.Definition.has_value(),
                  Binding.Name == "counter_def");
      }
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        const auto C = source(*Loaded, LLVM, {"bump", "readdef"});
        EXPECT_NE(C.find("shared_counter"), std::string::npos) << C;
        // LLVM may fold a private rebuilt definition whose only use is a read.
        EXPECT_TRUE(C.find("counter_def") != std::string::npos ||
                    (LLVM && C.find("return 5;") != std::string::npos))
            << C;
        EXPECT_EQ(C.find("unknown value"), std::string::npos) << C;
        const auto Output =
            tmpFile(std::string(Target) + (LLVM ? "-llvm.c" : "-high.c"));
        std::ofstream(Output) << C;
        const auto Compile = exec(
            NEVERD_TEST_CLANG,
            {"--target=" + std::string(Target), "-ffreestanding",
             "-fno-strict-aliasing", "-Werror=implicit-function-declaration",
             "-c", Output.string(), "-o", Output.string() + ".o"});
        if (!Compile.ok() && neverd::test::lacksCrossHeaders(Compile.err))
          GTEST_SKIP() << "no headers for " << Target << ": " << Compile.err;
        EXPECT_TRUE(Compile.ok()) << Compile.err << C;
      }
    }
  }
}

TEST_F(DataSymbolBindingTest, ExternalDataRunsAndDoesNotConflictWithHeaders) {
  if (!CanRunX64ELF)
    GTEST_SKIP() << "ELF stdio linkage execution requires a Linux x64 host";
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  auto Loaded = loadBinary(library("x86_64-linux-gnu", true, true));
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  const auto Harness = tmpFile("harness.c");
  std::ofstream(Harness)
      << "int shared_counter=40; int bump(void); int put(const char*);\n"
         "int main(void) { if(bump()!=41 || shared_counter!=41) return 1;"
         "return put(\"data-binding\\n\")<0; }\n";
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const auto C = source(*Loaded, LLVM, {"bump", "put"});
    const auto Output = tmpFile(LLVM ? "llvm.c" : "high.c");
    std::ofstream(Output) << "#include <stdio.h>\n" << C;
    const auto Program = tmpFile(LLVM ? "llvm" : "high");
    auto Compile =
        exec(NEVERD_TEST_CLANG, {"-O2", "-fno-strict-aliasing", Output.string(),
                                 Harness.string(), "-o", Program.string()});
    ASSERT_TRUE(Compile.ok()) << Compile.err << C;
    const auto Run = exec(Program.string(), {});
    EXPECT_TRUE(Run.ok()) << Run.err;
    EXPECT_EQ(Run.out, "data-binding\n");
  }
  // Single-function LLVM C exports need the same declarations as a module.
  const auto Single = source(*Loaded, true, {"bump"}, true);
  EXPECT_NE(Single.find("extern unsigned char neverd_data_shared_counter[]"),
            std::string::npos)
      << Single;
}

TEST_F(DataSymbolBindingTest, PICLoopCallsKeepTheirStackArguments) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  auto Loaded = loadBinary(library("i386-linux-gnu", true, false, false, true));
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  const auto C = source(*Loaded, false, {"call_loop"});
  EXPECT_NE(C.find("shared_counter"), std::string::npos) << C;
  EXPECT_NE(C.find("abs("), std::string::npos) << C;
  EXPECT_EQ(C.find("unknown value"), std::string::npos) << C;
  EXPECT_EQ(C.find("__builtin_trap"), std::string::npos) << C;
  // PIC loads can populate the shared definition index before the loop's
  // stack PHIs are visited. The abs prototype verifies that its pushed
  // argument survives either lookup order.
  const auto Output = tmpFile("pic-loop.c");
  std::ofstream(Output) << "extern int abs(int);\n" << C;
  const auto Compile =
      exec(NEVERD_TEST_CLANG, {"--target=i386-linux-gnu", "-ffreestanding",
                               "-Werror=implicit-function-declaration", "-c",
                               Output.string(), "-o", Output.string() + ".o"});
  EXPECT_TRUE(Compile.ok()) << Compile.err << C;
}

TEST_F(DataSymbolBindingTest, WritableSlotsRetainStorageAndSymbolInitializer) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  for (const char *Target : {"x86_64-linux-gnu", "i386-linux-gnu",
                             "armv7-linux-gnueabi", "aarch64-linux-gnu"}) {
    SCOPED_TRACE(Target);
    auto Loaded = loadBinary(library(Target, false));
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    for (const auto &[Slot, Binding] : collectDataSymbolBindings(*Loaded))
      EXPECT_FALSE(Binding.Immutable);
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      const auto C = source(*Loaded, LLVM, {"bump", "readdef"});
      if (!LLVM) {
        EXPECT_NE(C.find("got_shared_counter"), std::string::npos) << C;
        EXPECT_NE(C.find("= (uintptr_t)neverd_data_shared_counter"),
                  std::string::npos)
            << C;
      }
      const auto Output = tmpFile(LLVM ? "writable-llvm.c" : "writable-high.c");
      std::ofstream(Output) << C
                            << "\nint shared_counter=40;\n"
                               "int main(void){ return bump()!=41 || "
                               "shared_counter!=41 || readdef()!=5; }\n";
      const auto Program = tmpFile(LLVM ? "writable-llvm" : "writable-high");
      std::vector<std::string> Args = {"--target=" + std::string(Target),
                                       "-O2",
                                       "-ffreestanding",
                                       "-fno-strict-aliasing",
                                       Output.string(),
                                       "-o",
                                       Program.string()};
      const bool RunNative = CanRunX64ELF && Loaded->Arch == Arch::X64;
      if (!RunNative)
        Args.push_back("-c");
      else {
        Args.push_back("-fsanitize=undefined");
        Args.push_back("-fno-sanitize-recover=undefined");
      }
      auto Compile = exec(NEVERD_TEST_CLANG, Args);
      if (!Compile.ok() && neverd::test::lacksCrossHeaders(Compile.err))
        GTEST_SKIP() << "no headers for this target: " << Compile.err;
      ASSERT_TRUE(Compile.ok()) << Compile.err << C;
      if (RunNative)
        EXPECT_TRUE(exec(Program.string(), {}).ok());
    }
  }
}

TEST_F(DataSymbolBindingTest, PointerVariablesStartAtExternalFunctions) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  for (const char *Target : {"x86_64-linux-gnu", "i386-linux-gnu",
                             "armv7-linux-gnueabi", "aarch64-linux-gnu"}) {
    SCOPED_TRACE(Target);
    auto Loaded = loadBinary(hookLibrary(Target));
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    // The variables hold `pick` without being its import slots.
    const auto Pointers = collectExternalFunctionPointers(*Loaded);
    ASSERT_EQ(Pointers.size(), 2u);
    const auto Imports = Loaded->collectImportStorageSlots();
    for (const auto &[Slot, Name] : Pointers) {
      EXPECT_EQ(Name, "pick");
      EXPECT_EQ(Imports.Slots.count(Slot), 0u);
    }
    // Each call goes through what the variable holds then: `pick` at first,
    // and the function stored there afterwards.
    const auto C =
        source(*Loaded, true, {"call_hook", "call_spare", "set_hooks"});
    EXPECT_EQ(C.find("__builtin_trap"), std::string::npos) << C;
    const auto Output = tmpFile(std::string(Target) + "-hooks.c");
    std::ofstream(Output) << C;
    const auto Program = tmpFile(std::string(Target) + "-hooks");
    std::vector<std::string> Args = {"--target=" + std::string(Target), "-O2",
                                     "-ffreestanding", "-fno-strict-aliasing",
                                     Output.string()};
    const bool RunNative = CanRunX64ELF && Loaded->Arch == Arch::X64;
    if (RunNative) {
      const auto Harness = tmpFile("hooks-main.c");
      std::ofstream(Harness)
          << "int call_hook(void); int call_spare(void);\n"
             "void set_hooks(int (*)(void));\n"
             "int pick(void) { return 5; }\n"
             "static int other(void) { return 41; }\n"
             "int main(void) {\n"
             "  if (call_hook() != 6 || call_spare() != 6)\n"
             "    return 1;\n"
             "  set_hooks(other);\n"
             "  return call_hook() != 42 || call_spare() != 42;\n"
             "}\n";
      Args.push_back(Harness.string());
    } else {
      Args.push_back("-c");
    }
    Args.push_back("-o");
    Args.push_back(Program.string());
    auto Compile = exec(NEVERD_TEST_CLANG, Args);
    EXPECT_TRUE(Compile.ok()) << Compile.err << C;
    if (RunNative && Compile.ok())
      EXPECT_TRUE(exec(Program.string(), {}).ok()) << C;
  }
}

// Position-independent code takes a function's address from the GOT slot
// the loader binds to it. The slot holds that address once the image is
// loaded, and null for a weak function no module defines: never the zero
// the file holds there, which a rebuilt `return work;` returned before. A
// slot the program can write stays storage that starts at the address.
TEST_F(DataSymbolBindingTest, BoundSlotsHoldTheAddressesOfExternalFunctions) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  const auto Page = std::to_string(kELFArmMaxProtectionPageSize);
  for (const char *Target : {"x86_64-linux-gnu", "i386-linux-gnu",
                             "armv7-linux-gnueabi", "aarch64-linux-gnu"}) {
    SCOPED_TRACE(Target);
    // A second library defines both, so the dynamic symbols are functions.
    const auto Work = sharedLibrary(Target, "work",
                                    "int work(int v) { return v + 1; }\n"
                                    "int spare(int v) { return v; }\n");
    for (bool Relro : {true, false}) {
      SCOPED_TRACE(Relro);
      const std::string Name = Relro ? "taker" : "taker-writable";
      auto Loaded = loadBinary(sharedLibrary(
          Target, Name,
          "int work(int);\n"
          "extern int spare(int) __attribute__((weak));\n"
          "typedef int (*fn)(int);\n"
          "fn take(void) { return work; }\n"
          // The call comes first: a compiler that met only its declaration
          // would take the test below for decided.
          "int use_spare(int v) { return spare(v) + 1; }\n"
          "int has_spare(void) { return spare != 0; }\n",
          {"-z", Relro ? "relro" : "norelro", "-z", "max-page-size=" + Page,
           "-z", "common-page-size=" + Page, Work.string()}));
      ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
      unsigned Functions = 0;
      for (const auto &[Slot, Binding] : collectDataSymbolBindings(*Loaded)) {
        if (!Binding.Function)
          continue;
        ++Functions;
        EXPECT_EQ(Binding.Immutable, Relro) << Binding.Name;
        EXPECT_EQ(Binding.Weak, Binding.Name == "spare") << Binding.Name;
        EXPECT_FALSE(Binding.Definition) << Binding.Name;
      }
      EXPECT_EQ(Functions, 2u);
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        const auto C =
            source(*Loaded, LLVM, {"take", "use_spare", "has_spare"});
        EXPECT_EQ(C.find("__builtin_trap"), std::string::npos) << C;
        // LLVM C leaves writable image storage to the rest of the image,
        // which a part of it cannot stand in for: that text is compiled.
        const bool Whole = !LLVM || Relro;
        // Each declaration of the weak symbol says it is weak.
        if (Whole)
          EXPECT_NE(C.find("__attribute__((weak))"), std::string::npos) << C;
        const auto Output =
            tmpFile(std::string(Target) + "-" + Name + (LLVM ? "-l.c" : ".c"));
        std::ofstream(Output) << C;
        const auto Program = tmpFile(Output.stem().string());
        std::vector<std::string> Args = {
            "--target=" + std::string(Target), "-O2", "-ffreestanding",
            "-fno-strict-aliasing", Output.string()};
        const bool RunNative =
            Whole && CanRunX64ELF && Loaded->Arch == Arch::X64;
        if (RunNative) {
          // The harness defines work and leaves spare to no one.
          const auto Harness = tmpFile("taker-main.c");
          std::ofstream(Harness)
              << "typedef int (*fn)(int);\n"
                 "fn take(void); int has_spare(void); int use_spare(int);\n"
                 "int work(int v) { return v + 1; }\n"
                 "int main(int argc, char **argv) {\n"
                 "  (void)argv;\n"
                 "  if (take() != work || take()(41) != 42 || has_spare())\n"
                 "    return 1;\n"
                 "  return argc > 8 ? use_spare(argc) : 0;\n"
                 "}\n";
          Args.push_back(Harness.string());
        } else {
          Args.push_back("-c");
        }
        Args.push_back("-o");
        Args.push_back(Program.string());
        const auto Compile = exec(NEVERD_TEST_CLANG, Args);
        if (!Compile.ok() && neverd::test::lacksCrossHeaders(Compile.err))
          GTEST_SKIP() << "no headers for " << Target << ": " << Compile.err;
        EXPECT_TRUE(Compile.ok()) << Compile.err << C;
        if (RunNative && Compile.ok())
          EXPECT_TRUE(exec(Program.string(), {}).ok()) << C;
      }
    }
  }
}

// Position-independent code reaches a library's exported function pointer,
// or a table of them, through the GOT: the cell holds the variable's
// address, which the call loads its target from. The call names the
// variable as every other load of the cell does. Before, it printed the
// cell's own address, one of the original image that no rebuilt program
// has: `(**(void ***)(0x3FD8))()`.
TEST_F(DataSymbolBindingTest, CallsThroughExportedPointerVariablesNameThem) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  const auto Page = std::to_string(kELFArmMaxProtectionPageSize);
  for (const char *Target : {"x86_64-linux-gnu", "i386-linux-gnu",
                             "armv7-linux-gnueabi", "aarch64-linux-gnu"}) {
    SCOPED_TRACE(Target);
    // Neither call passes an argument: what they test is the function they
    // reach, through the variable and through the table's member.
    auto Loaded = loadBinary(sharedLibrary(
        Target, "exported-hook",
        "int first(void) { return 5; }\n"
        "int (*hook)(void) = first;\n"
        "struct ops { int pad; int (*run)(void); } table = { 0, first };\n"
        "int call_hook(void) { return hook() + 1; }\n"
        "int call_table(void) { return table.run() + 2; }\n"
        "void set_hooks(int (*f)(void)) { hook = f; table.run = f; }\n",
        {"-z", "relro", "-z", "max-page-size=" + Page, "-z",
         "common-page-size=" + Page}));
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    const auto C = source(*Loaded, false,
                          {"first", "call_hook", "call_table", "set_hooks"});
    EXPECT_EQ(C.find("__builtin_trap"), std::string::npos) << C;
    // No call dereferences a number: each names an object the unit defines.
    for (const char *Raw : {"*)(0x", "*)((uintptr_t)(*(void **)(0x"})
      EXPECT_EQ(C.find(Raw), std::string::npos) << Raw << '\n' << C;
    const auto Output = tmpFile(std::string(Target) + "-exported-hook.c");
    std::ofstream(Output) << C;
    const auto Program = tmpFile(std::string(Target) + "-exported-hook");
    std::vector<std::string> Args = {"--target=" + std::string(Target), "-O2",
                                     "-ffreestanding", "-fno-strict-aliasing",
                                     Output.string()};
    const bool RunNative = CanRunX64ELF && Loaded->Arch == Arch::X64;
    if (RunNative) {
      const auto Harness = tmpFile("exported-hook-main.c");
      std::ofstream(Harness)
          << "int call_hook(void); int call_table(void);\n"
             "void set_hooks(int (*)(void));\n"
             "static int other(void) { return 41; }\n"
             "int main(void) {\n"
             "  if (call_hook() != 6 || call_table() != 7)\n"
             "    return 1;\n"
             "  set_hooks(other);\n"
             "  return call_hook() != 42 || call_table() != 43;\n"
             "}\n";
      Args.push_back(Harness.string());
    } else {
      Args.push_back("-c");
    }
    Args.push_back("-o");
    Args.push_back(Program.string());
    const auto Compile = exec(NEVERD_TEST_CLANG, Args);
    if (!Compile.ok() && neverd::test::lacksCrossHeaders(Compile.err))
      GTEST_SKIP() << "no headers for " << Target << ": " << Compile.err;
    EXPECT_TRUE(Compile.ok()) << Compile.err << C;
    if (RunNative && Compile.ok())
      EXPECT_TRUE(exec(Program.string(), {}).ok()) << C;
  }
}

// A call through an exported function pointer passes the arguments of the
// routine the pointer starts at, as one through a pointer the code addresses
// directly does. Position-independent code loads the pointer's address from
// the GOT first, and the call then reads its target at that address:
// `mov rax, [rip + hook@GOTPCREL]; call [rax]`. Before, no walk from the
// call reached the variable past that first load, and a caller that only
// passes its own arguments on took none: `int call_hook(void)`.
TEST_F(DataSymbolBindingTest,
       CallsThroughExportedPointerVariablesPassArguments) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  const auto Page = std::to_string(kELFArmMaxProtectionPageSize);
  for (const char *Target : {"x86_64-linux-gnu", "i386-linux-gnu",
                             "armv7-linux-gnueabi", "aarch64-linux-gnu"}) {
    SCOPED_TRACE(Target);
    auto Loaded = loadBinary(sharedLibrary(
        Target, "exported-args",
        "int add3(int a, int b) { return a + 3 * b; }\n"
        "int (*hook)(int, int) = add3;\n"
        "struct ops { int pad; int (*run)(int, int); } table = { 0, add3 };\n"
        "__attribute__((noinline)) int call_hook(int a, int b) {\n"
        "  return hook(a, b) + 1;\n"
        "}\n"
        "__attribute__((noinline)) int call_table(int a, int b) {\n"
        "  return table.run(a, b) + 2;\n"
        "}\n"
        "void set_hooks(int (*f)(int, int)) { hook = f; table.run = f; }\n"
        // Their callers pass what the two take, as their summaries say
        // before any body is lifted: by a call and by a tail call, each
        // through the library's own stub of the exported function.
        "int outer(int a, int b) {\n"
        "  return call_hook(a, b) + call_table(b, a);\n"
        "}\n"
        "int outer_tail(int a, int b) { return call_hook(b, a); }\n"
        // The routine this pointer starts at ignores its second parameter;
        // one stored there later reads it, so the call passes what its
        // caller set for it, never a zero.
        "int ends(int a, int unused, int c) { (void)unused; return a + c; }\n"
        "int (*hook3)(int, int, int) = ends;\n"
        "__attribute__((noinline)) int call_hook3(int a, int b, int c) {\n"
        "  return hook3(a, b + 1, c) + 1;\n"
        "}\n"
        "void set_hook3(int (*f)(int, int, int)) { hook3 = f; }\n",
        {"-z", "relro", "-z", "max-page-size=" + Page, "-z",
         "common-page-size=" + Page}));
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    // The loader names the cells the three variables' addresses come from,
    // as a walk of the image's bindings now derives them.
    EXPECT_EQ(Loaded->BoundObjectCells.size(), 3u);
    std::map<va_t, va_t> Derived;
    for (const auto &[Cell, Binding] : collectDataSymbolBindings(*Loaded))
      if (Binding.Immutable && Binding.Definition && !Binding.Addend)
        Derived.emplace(Cell, *Binding.Definition);
    EXPECT_EQ(Loaded->BoundObjectCells, Derived);
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      const auto C =
          source(*Loaded, LLVM,
                 {"add3", "call_hook", "call_table", "set_hooks", "outer",
                  "outer_tail", "ends", "call_hook3", "set_hook3"});
      EXPECT_EQ(C.find("__builtin_trap"), std::string::npos) << C;
      // Each caller takes two parameters and passes them on in order.
      for (const char *Name : {"call_hook", "call_table"}) {
        SCOPED_TRACE(Name);
        const std::string Body = functionBody(C, Name);
        ASSERT_FALSE(Body.empty()) << C;
        const std::vector<std::string> Parameters = parameterNames(Body);
        ASSERT_EQ(Parameters.size(), 2u) << Body;
        EXPECT_NE(Body.find("(" + llvm::join(Parameters, ", ") + ")"),
                  std::string::npos)
            << Body;
      }
      // Their callers take two parameters as well, which the summary of
      // each forwarder told them before its body was lifted. The compiler
      // below holds every call to the forwarders' prototypes.
      for (const char *Name : {"outer", "outer_tail"}) {
        SCOPED_TRACE(Name);
        const std::string Body = functionBody(C, Name);
        ASSERT_FALSE(Body.empty()) << C;
        EXPECT_EQ(parameterNames(Body).size(), 2u) << Body;
        EXPECT_NE(Body.find("call_hook("), std::string::npos) << Body;
      }
      const auto Output =
          tmpFile(std::string(Target) +
                  (LLVM ? "-exported-args-l.c" : "-exported-args.c"));
      std::ofstream(Output) << C;
      const auto Program = tmpFile(Output.stem().string());
      std::vector<std::string> Args = {"--target=" + std::string(Target), "-O2",
                                       "-ffreestanding", "-fno-strict-aliasing",
                                       Output.string()};
      // LLVM C leaves the variables' writable storage to the rest of the
      // image: HighC's text is the whole program the harness runs.
      const bool RunNative = !LLVM && CanRunX64ELF && Loaded->Arch == Arch::X64;
      if (RunNative) {
        const auto Harness = tmpFile("exported-args-main.c");
        std::ofstream(Harness)
            << "int call_hook(int, int); int call_table(int, int);\n"
               "void set_hooks(int (*)(int, int));\n"
               "int call_hook3(int, int, int);\n"
               "void set_hook3(int (*)(int, int, int));\n"
               "int outer(int, int); int outer_tail(int, int);\n"
               "static int other(int a, int b) { return a - b; }\n"
               "static int middle(int a, int b, int c) {\n"
               "  (void)a; (void)c; return b;\n"
               "}\n"
               "int main(void) {\n"
               "  if (call_hook(1, 2) != 8 || call_table(4, 5) != 21 ||\n"
               "      outer(1, 2) != 15 || outer_tail(1, 2) != 6)\n"
               "    return 1;\n"
               "  set_hooks(other);\n"
               "  if (call_hook(9, 2) != 8 || call_table(9, 2) != 9 ||\n"
               "      outer(9, 2) != 3 || outer_tail(9, 2) != -6)\n"
               "    return 2;\n"
               "  if (call_hook3(1, 5, 9) != 11)\n"
               "    return 3;\n"
               "  set_hook3(middle);\n"
               "  return call_hook3(1, 5, 9) != 7 ? 4 : 0;\n"
               "}\n";
        Args.push_back(Harness.string());
      } else {
        Args.push_back("-c");
      }
      Args.push_back("-o");
      Args.push_back(Program.string());
      const auto Compile = exec(NEVERD_TEST_CLANG, Args);
      if (!Compile.ok() && neverd::test::lacksCrossHeaders(Compile.err))
        GTEST_SKIP() << "no headers for " << Target << ": " << Compile.err;
      EXPECT_TRUE(Compile.ok()) << Compile.err << C;
      if (RunNative && Compile.ok())
        EXPECT_TRUE(exec(Program.string(), {}).ok()) << C;
    }
  }
}

// A variable, a table or a record a library initializes with the address
// of another module's object or function is a data word an absolute
// relocation binds: `int *vp = &shared;`. Its file bytes are zero, or the
// addend alone, and HighC defined it so: every read through the rebuilt
// variable dereferenced null. Each word starts at its symbol's address now,
// with the addend, and at null where a weak symbol has no definition.
TEST_F(DataSymbolBindingTest, DataWordsStartAtTheSymbolsTheyAreBoundTo) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  const auto Page = std::to_string(kELFArmMaxProtectionPageSize);
  for (const char *Target : {"x86_64-linux-gnu", "i386-linux-gnu",
                             "armv7-linux-gnueabi", "aarch64-linux-gnu"}) {
    SCOPED_TRACE(Target);
    // A second library defines them, so each symbol has its kind.
    const auto Shared = sharedLibrary(Target, "shared",
                                      "int shared_counter = 7;\n"
                                      "int shared_table[4] = {1, 2, 3, 4};\n"
                                      "int weak_object = 9;\n"
                                      "int twice(int v) { return 2 * v; }\n");
    auto Loaded = loadBinary(sharedLibrary(
        Target, "words",
        "extern int shared_counter, shared_table[4];\n"
        "extern int weak_object __attribute__((weak));\n"
        "int twice(int);\n"
        "int *vp = &shared_counter;\n"
        "int *third = &shared_table[2];\n"
        "int *wp = &weak_object;\n"
        "int *tbl[3] = {&shared_counter, &shared_table[1], 0};\n"
        "struct ops { int (*call)(int); int *data; };\n"
        "struct ops ops = {twice, &shared_counter};\n"
        // Words no write reaches once the image is relocated: a constant
        // table, and a constant another definition may replace, so the
        // code loads it where it stands.
        "int *const ctbl[2] = {&shared_counter, &shared_table[3]};\n"
        "__attribute__((weak, visibility(\"hidden\")))\n"
        "int *const cp = &shared_counter;\n"
        "int read_v(void) { return *vp; }\n"
        "int read_third(void) { return *third; }\n"
        "int has_weak(void) { return wp != 0; }\n"
        "int read_tbl(int i) { return *tbl[i]; }\n"
        "int call_ops(int v) { return ops.call(v) + *ops.data; }\n"
        "int read_ctbl(int i) { return *ctbl[i]; }\n"
        "int read_c(void) { return *cp; }\n",
        {"-z", "relro", "-z", "max-page-size=" + Page, "-z",
         "common-page-size=" + Page, Shared.string()}));
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    // Ten words: vp, third, wp, two of tbl and the two of ops, which the
    // program can write, and the two of ctbl and cp, which it cannot.
    std::map<std::string, int64_t> Addends;
    unsigned Words = 0, Weak = 0, Functions = 0, Immutable = 0;
    for (const auto &[Slot, Binding] : collectDataSymbolBindings(*Loaded)) {
      if (!Binding.Word)
        continue;
      ++Words;
      Weak += Binding.Weak;
      Functions += Binding.Function;
      Immutable += Binding.Immutable;
      if (Binding.Addend)
        Addends[Binding.Name] += Binding.Addend;
    }
    EXPECT_EQ(Words, 10u);
    EXPECT_EQ(Weak, 1u);
    EXPECT_EQ(Functions, 1u);
    EXPECT_EQ(Immutable, 3u);
    // `&shared_table[2]`, `[1]` and `[3]`: from a REL record's own bytes on
    // the two 32-bit targets.
    EXPECT_EQ(Addends, (std::map<std::string, int64_t>{{"shared_table", 24}}));
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      const auto C = source(*Loaded, LLVM,
                            {"read_v", "read_third", "has_weak", "read_tbl",
                             "call_ops", "read_ctbl", "read_c"});
      EXPECT_EQ(C.find("__builtin_trap"), std::string::npos) << C;
      const auto Output =
          tmpFile(std::string(Target) + (LLVM ? "-words-l.c" : "-words.c"));
      std::ofstream(Output) << C;
      const auto Program = tmpFile(Output.stem().string());
      std::vector<std::string> Args = {"--target=" + std::string(Target), "-O2",
                                       "-ffreestanding", "-fno-strict-aliasing",
                                       Output.string()};
      // LLVM C leaves the variables' writable storage to the rest of the
      // image: HighC's text is the whole program the harness runs.
      const bool RunNative = !LLVM && CanRunX64ELF && Loaded->Arch == Arch::X64;
      if (RunNative) {
        EXPECT_NE(C.find("__asm__(\"weak_object\") __attribute__((weak))"),
                  std::string::npos)
            << C;
        // The harness defines what the words name, and leaves the weak
        // object to no one.
        const auto Harness = tmpFile("words-main.c");
        std::ofstream(Harness)
            << "int shared_counter = 7; int shared_table[4] = {1, 2, 3, 4};\n"
               "int twice(int v) { return 2 * v; }\n"
               "int read_v(void); int read_third(void); int has_weak(void);\n"
               "int read_tbl(int); int call_ops(int);\n"
               "int read_ctbl(int); int read_c(void);\n"
               "int main(void) {\n"
               "  if (read_v() != 7 || read_third() != 3 || has_weak())\n"
               "    return 1;\n"
               "  if (read_tbl(0) != 7 || read_tbl(1) != 2)\n"
               "    return 2;\n"
               "  if (call_ops(5) != 17)\n"
               "    return 3;\n"
               "  return read_ctbl(0) != 7 || read_ctbl(1) != 4 ||\n"
               "         read_c() != 7 ? 4 : 0;\n"
               "}\n";
        Args.push_back(Harness.string());
      } else {
        Args.push_back("-c");
      }
      Args.push_back("-o");
      Args.push_back(Program.string());
      const auto Compile = exec(NEVERD_TEST_CLANG, Args);
      if (!Compile.ok() && neverd::test::lacksCrossHeaders(Compile.err))
        GTEST_SKIP() << "no headers for " << Target << ": " << Compile.err;
      EXPECT_TRUE(Compile.ok()) << Compile.err << C;
      if (RunNative && Compile.ok())
        EXPECT_TRUE(exec(Program.string(), {}).ok()) << C;
    }
  }
}

// The loader moves a shared library, so its code computes the addresses it
// uses, and a plain number stands for a size or a flag. Here it is the offset
// of a string, returned and added to a pointer: neither names the string.
TEST_F(DataSymbolBindingTest, NumbersOfAMovedLibraryAreNumbers) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  auto Loaded = loadBinary(assembledLibrary(
      "x86_64-linux-gnu", "numbers",
      ".text\n.globl flags, name, tenth, after\n"
      ".type flags,@function\nflags: movl $0x5000, %eax\n ret\n"
      ".size flags, .-flags\n"
      ".type name,@function\nname: leaq text(%rip), %rax\n ret\n"
      ".size name, .-name\n"
      ".type tenth,@function\ntenth: movzbl 0x5000(%rdi), %eax\n ret\n"
      ".size tenth, .-tenth\n"
      ".type after,@function\nafter: leaq 0x5000(%rdi), %rax\n ret\n"
      ".size after, .-after\n"
      ".section .names,\"a\",@progbits\ntext: .asciz \"named\"\n",
      {"--section-start=.names=0x5000"}));
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  ASSERT_FALSE(Loaded->LoadsAtLinkAddress);
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const auto C = source(*Loaded, LLVM, {"flags", "name", "tenth", "after"});
    for (const char *Name : {"flags", "tenth", "after"}) {
      const std::string Body = functionBody(C, Name);
      EXPECT_TRUE(llvm::StringRef(Body).contains("20480") ||
                  llvm::StringRef(Body).contains_insensitive("0x5000"))
          << C;
      EXPECT_FALSE(llvm::StringRef(Body).contains("named")) << C;
    }
    if (!CanRunX64ELF)
      continue;
    const auto Output = tmpFile(LLVM ? "numbers-l.c" : "numbers-h.c");
    std::ofstream(Output) << C;
    const auto Harness = tmpFile("numbers-main.c");
    std::ofstream(Harness)
        << "static unsigned char room[0x5001];\n"
           "long flags(void); long name(void);\n"
           "long tenth(void *); long after(void *);\n"
           "int main(void) {\n"
           "  room[0x5000] = 10;\n"
           "  if ((int)flags() != 0x5000 || (int)tenth(room) != 10) return 1;\n"
           "  if (after(room) != (long)room + 0x5000) return 2;\n"
           "  return __builtin_strcmp((const char *)name(), \"named\") != 0;\n"
           "}\n";
    const auto Program = tmpFile(LLVM ? "numbers-l" : "numbers-h");
    const auto Compile =
        exec(NEVERD_TEST_CLANG, {"-O2", "-fno-strict-aliasing", Output.string(),
                                 Harness.string(), "-o", Program.string()});
    ASSERT_TRUE(Compile.ok()) << Compile.err << C;
    EXPECT_TRUE(exec(Program.string(), {}).ok()) << C;
  }
}

// A type_info begins with the address of its kind's virtual table, which the
// C++ runtime defines: an absolute relocation, `vtable for
// __cxxabiv1::__class_type_info + 16`, over a word the file leaves zero. A
// class in an anonymous namespace has a type_info of the image's own, which
// the rebuilt program defines from those bytes. Before, its first word stayed
// zero, and `dynamic_cast` through it called a method of a null table.
TEST_F(DataSymbolBindingTest, TypeInfoStartsAtItsRuntimeVirtualTable) {
#if defined(__GLIBCXX__)
  if (!CanRunX64ELF)
    GTEST_SKIP() << "runs a rebuilt Linux x64 program";
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires Clang";
  const auto Source = tmpFile("rtti.cpp");
  std::ofstream(Source)
      << "namespace {\n"
         "struct Base { virtual int id() const { return 1; }\n"
         "              virtual ~Base() {} };\n"
         "struct Derived : Base { int id() const override { return 2; } };\n"
         "}\n"
         "extern \"C\" int which(int n) {\n"
         "  Base *b = n ? static_cast<Base *>(new Derived) : new Base;\n"
         "  Derived *d = dynamic_cast<Derived *>(b);\n"
         "  int r = b->id() + (d ? 10 : 0);\n"
         "  delete b;\n"
         "  return r;\n"
         "}\n";
  const auto Library = tmpFile("librtti.so");
  const auto Build =
      exec(NEVERD_TEST_CLANG, {"--driver-mode=g++", "-O1", "-fPIC", "-shared",
                               Source.string(), "-o", Library.string()});
  if (!Build.ok())
    GTEST_SKIP() << "no C++ library to build against: " << Build.err;
  auto Loaded = loadBinary(Library);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  // One word for each of the two type_infos, past the table's two leading
  // words to its first method.
  unsigned Tables = 0;
  for (const auto &[Slot, Binding] : collectDataSymbolBindings(*Loaded))
    if (Binding.Word &&
        llvm::StringRef(Binding.Name).starts_with("_ZTVN10__cxxabiv1")) {
      ++Tables;
      EXPECT_EQ(Binding.Addend, 16) << Binding.Name;
      EXPECT_FALSE(Binding.Function) << Binding.Name;
    }
  EXPECT_EQ(Tables, 2u);
  // The whole image, as a program that links against the runtime it used.
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.EmitDumpOutput = false;
  auto Result = Pipeline().run(*Loaded, Context, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  CEmitterOptions Emit;
  Emit.TheArch = Loaded->Arch;
  Emit.Format = Loaded->Format;
  Emit.Image = &*Loaded;
  Emit.EmitIncludes = true;
  std::string C;
  llvm::raw_string_ostream OS(C);
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Emit));
  EXPECT_NE(C.find("__class_type_infoE + (uintptr_t)(16))"), std::string::npos)
      << C;
  const auto Output = tmpFile("rtti.c");
  std::ofstream(Output) << C;
  const auto Object = tmpFile("rtti.o");
  const auto Compile =
      exec(NEVERD_TEST_CLANG, {"-O1", "-fno-strict-aliasing", "-c",
                               Output.string(), "-o", Object.string()});
  ASSERT_TRUE(Compile.ok()) << Compile.err << C;
  const auto Main = tmpFile("rtti-main.cpp");
  std::ofstream(Main)
      << "extern \"C\" int which(int);\n"
         "int main() { return which(0) == 1 && which(1) == 12 ? 0 : 1; }\n";
  const auto Program = tmpFile("rtti-run");
  const auto Link =
      exec(NEVERD_TEST_CLANG, {"--driver-mode=g++", Main.string(),
                               Object.string(), "-o", Program.string()});
  ASSERT_TRUE(Link.ok()) << Link.err << C;
  EXPECT_TRUE(exec(Program.string(), {}).ok()) << C;
#else
  GTEST_SKIP() << "requires a host built against libstdc++";
#endif
}

// Callers read the two registers a callee returns in different ways: as one
// integer of both, or as a record of two narrower members. A unit declares a
// callee it does not define once, as the pair of registers, and each call
// builds the record it reads from that pair. Before, the callee took one
// caller's record as its return type: the others no longer compiled, and a
// record of two narrow members is one C returns in the first register alone,
// so the caller that read it so got the second member from the wrong place.
TEST_F(DataSymbolBindingTest, CallersBuildTheirRecordsFromTheRegisterPair) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  const char *Target = "x86_64-linux-gnu";
  const auto Pair = sharedLibrary(
      Target, "pair",
      "struct pair { long a; long b; };\n"
      "struct pair make(long v) { struct pair p = {v, v + 1}; return p; }\n");
  auto Loaded = loadBinary(sharedLibrary(
      Target, "readers",
      "struct pair { long a; long b; };\n"
      "struct pair make(long);\n"
      "long whole(long v) { struct pair p = make(v + 1); return p.a + p.b; }\n"
      "long whole2(long v) { struct pair p = make(v + 2); return p.a - p.b; }\n"
      "int narrow(long v) {\n"
      "  struct pair p = make(v + 3);\n"
      "  return (signed char)p.a + (int)p.b;\n"
      "}\n",
      {Pair.string()}));
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.EmitDumpOutput = false;
  for (const char *Name : {"whole", "whole2", "narrow"}) {
    const auto *Symbol = Loaded->findSymbol(Name);
    ASSERT_NE(Symbol, nullptr) << Name;
    Options.OnlyFunctionEntries.insert(Symbol->Addr);
  }
  auto Result = Pipeline().run(*Loaded, Context, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  ASSERT_EQ(Result.HighFuncs.size(), 3u);
  CEmitterOptions Emit;
  Emit.TheArch = Loaded->Arch;
  Emit.Format = Loaded->Format;
  Emit.Image = &*Loaded;
  Emit.EmitIncludes = true;
  // Plain C, as a whole program's file is written.
  Emit.StructuredExceptionSyntax = false;
  std::vector<CEmitterOptions::RefusedDefinition> Refused;
  Emit.RefusedDefinitions = &Refused;
  std::string C;
  llvm::raw_string_ostream OS(C);
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Emit));
  // Every caller is kept, and the callee returns the pair to all of them.
  EXPECT_TRUE(Refused.empty()) << C;
  EXPECT_NE(C.find("extern unsigned __int128 make("), std::string::npos) << C;
  for (const char *Kept : {"whole(", "whole2(", "narrow("})
    EXPECT_NE(C.find(Kept), std::string::npos) << Kept << '\n' << C;
  // The rebuilt callers run against the callee they were built for.
  const auto Output = tmpFile("readers.c");
  std::ofstream(Output) << C;
  const auto Program = tmpFile("readers");
  std::vector<std::string> Args = {"-O2", "-fno-strict-aliasing",
                                   Output.string()};
  if (CanRunX64ELF) {
    const auto Harness = tmpFile("readers-main.c");
    std::ofstream(Harness)
        << "struct pair { long a; long b; };\n"
           "struct pair make(long v) { struct pair p = {v, v + 1}; return p; "
           "}\n"
           "long whole(long); long whole2(long); int narrow(long);\n"
           "int main(void) {\n"
           "  return whole(3) != 9 || whole2(3) != -1 || narrow(3) != 13;\n"
           "}\n";
    Args.push_back(Harness.string());
  } else {
    Args.push_back("--target=" + std::string(Target));
    Args.push_back("-ffreestanding");
    Args.push_back("-c");
  }
  Args.push_back("-o");
  Args.push_back(Program.string());
  const auto Compile = exec(NEVERD_TEST_CLANG, Args);
  EXPECT_TRUE(Compile.ok()) << Compile.err << C;
  if (CanRunX64ELF && Compile.ok())
    EXPECT_TRUE(exec(Program.string(), {}).ok()) << C;
}

// Callers of a function the unit defines read different widths of the
// registers it returns in: one tests the low byte of the first, another all
// four bytes of it. The definition took the widths of whichever caller the
// pipeline met last, so the others read a record it does not return: they
// were left out of the unit or did not compile, and the ones kept were not
// the ones that matched. The function now returns in each register what the
// widest reads of it, every call takes that record, and each caller keeps
// its own view of it.
TEST_F(DataSymbolBindingTest, CallersOfADefinedCalleeReadTheRecordItReturns) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  const char *Target = "x86_64-linux-gnu";
  struct Case {
    const char *Name;
    const char *Code;
    std::vector<const char *> Functions;
    const char *Harness;
  };
  // Hidden callees: their callers call them, not their PLT entries.
  const Case Cases[] = {
      // Every reading joins to the whole pair.
      {"joined",
       "struct pair { long tag; long value; };\n"
       "__attribute__((noinline, visibility(\"hidden\")))\n"
       "struct pair make(long v) {\n"
       "  struct pair p = {v & 1, v + 7};\n"
       "  return p;\n"
       "}\n"
       "long byte_reader(long v) {\n"
       "  struct pair p = make(v);\n"
       "  return (signed char)p.tag ? p.value : -1;\n"
       "}\n"
       "long word_reader(long v) {\n"
       "  struct pair p = make(v + 2);\n"
       "  return (int)p.tag == 1 ? (int)p.value : -2;\n"
       "}\n"
       "long word_reader2(long v) {\n"
       "  struct pair p = make(v + 4);\n"
       "  return (int)p.tag == 1 ? (int)p.value * 3 : -3;\n"
       "}\n",
       {"make", "byte_reader", "word_reader", "word_reader2"},
       "long byte_reader(long); long word_reader(long);\n"
       "long word_reader2(long);\n"
       "int main(void) {\n"
       "  return byte_reader(3) != 10 || byte_reader(4) != -1 ||\n"
       "         word_reader(3) != 12 || word_reader(4) != -2 ||\n"
       "         word_reader2(3) != 42 || word_reader2(4) != -3;\n"
       "}\n"},
      // The second register stays four bytes, so the function returns a
      // record, and the caller that reads only its tag reads the result
      // once: the call is printed where the read is.
      {"tagged",
       "struct pair { long tag; int value; };\n"
       "__attribute__((noinline, visibility(\"hidden\")))\n"
       "struct pair make(long v) {\n"
       "  struct pair p = {v & 1, (int)v + 7};\n"
       "  return p;\n"
       "}\n"
       "long byte_reader(long v) {\n"
       "  struct pair p = make(v);\n"
       "  return (signed char)p.tag ? p.value : -1;\n"
       "}\n"
       "long whole_reader(long v) {\n"
       "  struct pair p = make(v + 2);\n"
       "  return p.tag + p.value;\n"
       "}\n"
       "long tag_only(long v) { return make(v + 6).tag * 5; }\n",
       {"make", "byte_reader", "whole_reader", "tag_only"},
       "long byte_reader(long); long whole_reader(long); long tag_only(long);\n"
       "int main(void) {\n"
       "  return byte_reader(3) != 10 || byte_reader(4) != -1 ||\n"
       "         whole_reader(3) != 13 || whole_reader(4) != 13 ||\n"
       "         tag_only(3) != 5 || tag_only(4) != 0;\n"
       "}\n"}};
  for (const Case &Each : Cases) {
    SCOPED_TRACE(Each.Name);
    auto Loaded = loadBinary(sharedLibrary(Target, Each.Name, Each.Code));
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    for (const char *Name : Each.Functions) {
      const auto *Symbol = Loaded->findSymbol(Name);
      ASSERT_NE(Symbol, nullptr) << Name;
      Options.OnlyFunctionEntries.insert(Symbol->Addr);
    }
    auto Result = Pipeline().run(*Loaded, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.HighFuncs.size(), Each.Functions.size());
    CEmitterOptions Emit;
    Emit.TheArch = Loaded->Arch;
    Emit.Format = Loaded->Format;
    Emit.Image = &*Loaded;
    Emit.EmitIncludes = true;
    Emit.StructuredExceptionSyntax = false;
    std::vector<CEmitterOptions::RefusedDefinition> Refused;
    Emit.RefusedDefinitions = &Refused;
    std::string C;
    llvm::raw_string_ostream OS(C);
    ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Emit));
    EXPECT_TRUE(Refused.empty()) << C;
    for (const char *Kept : Each.Functions)
      EXPECT_NE(C.find(std::string(Kept) + "("), std::string::npos)
          << Kept << '\n'
          << C;
    const auto Output = tmpFile(std::string(Each.Name) + ".c");
    std::ofstream(Output) << C;
    const auto Program = tmpFile(Each.Name);
    std::vector<std::string> Args = {"-O2", "-fno-strict-aliasing",
                                     Output.string()};
    if (CanRunX64ELF) {
      const auto Harness = tmpFile(std::string(Each.Name) + "-main.c");
      std::ofstream(Harness) << Each.Harness;
      Args.push_back(Harness.string());
    } else {
      Args.push_back("--target=" + std::string(Target));
      Args.push_back("-ffreestanding");
      Args.push_back("-c");
    }
    Args.push_back("-o");
    Args.push_back(Program.string());
    const auto Compile = exec(NEVERD_TEST_CLANG, Args);
    EXPECT_TRUE(Compile.ok()) << Compile.err << C;
    if (CanRunX64ELF && Compile.ok())
      EXPECT_TRUE(exec(Program.string(), {}).ok()) << C;
  }
  // The LLVM route gave the function an aggregate of one caller's widths
  // and each call its own: the module failed verification (`zext i64 to
  // i40`), and with it the whole unit.
  auto Loaded = loadBinary(sharedLibrary(Target, "tagged-llvm", Cases[1].Code));
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  const std::string LLVMC =
      source(*Loaded, /*LLVM=*/true,
             {"make", "byte_reader", "whole_reader", "tag_only"});
  const auto Output = tmpFile("tagged-llvm.c");
  std::ofstream(Output) << LLVMC;
  const auto Program = tmpFile("tagged-llvm");
  std::vector<std::string> Args = {"-O2", "-fno-strict-aliasing", "-w",
                                   Output.string()};
  if (CanRunX64ELF) {
    const auto Harness = tmpFile("tagged-llvm-main.c");
    std::ofstream(Harness) << Cases[1].Harness;
    Args.push_back(Harness.string());
  } else {
    Args.push_back("--target=" + std::string(Target));
    Args.push_back("-ffreestanding");
    Args.push_back("-c");
  }
  Args.push_back("-o");
  Args.push_back(Program.string());
  const auto Compile = exec(NEVERD_TEST_CLANG, Args);
  EXPECT_TRUE(Compile.ok()) << Compile.err << LLVMC;
  if (CanRunX64ELF && Compile.ok())
    EXPECT_TRUE(exec(Program.string(), {}).ok()) << LLVMC;
}

// A caller that reads only the first register of a callee's result reads the
// low half of the pair. The callee had kept the record its other callers
// read, which no integer converts from: the caller did not compile.
TEST_F(DataSymbolBindingTest, ACallerOfOneRegisterReadsTheLowHalfOfThePair) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  const char *Target = "x86_64-linux-gnu";
  const char *Callee = "struct tagged { long tag; long value; };\n"
                       "struct tagged make(long v) {\n"
                       "  struct tagged t = {v & 1, v + 7};\n"
                       "  return t;\n"
                       "}\n";
  const auto Library = sharedLibrary(Target, "tagged", Callee);
  auto Loaded = loadBinary(sharedLibrary(
      Target, "tagreaders",
      "struct tagged { long tag; long value; };\n"
      "struct tagged make(long);\n"
      "long both(long v) {\n"
      "  struct tagged t = make(v + 1);\n"
      "  return (signed char)t.tag ? t.value : -t.value;\n"
      "}\n"
      "long first(long v) { return make(v + 3).tag * 5; }\n"
      "void *firstp(long v) { return (void *)make(v + 4).tag; }\n",
      {Library.string()}));
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.EmitDumpOutput = false;
  for (const char *Name : {"both", "first", "firstp"}) {
    const auto *Symbol = Loaded->findSymbol(Name);
    ASSERT_NE(Symbol, nullptr) << Name;
    Options.OnlyFunctionEntries.insert(Symbol->Addr);
  }
  auto Result = Pipeline().run(*Loaded, Context, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  ASSERT_EQ(Result.HighFuncs.size(), 3u);
  CEmitterOptions Emit;
  Emit.TheArch = Loaded->Arch;
  Emit.Format = Loaded->Format;
  Emit.Image = &*Loaded;
  Emit.EmitIncludes = true;
  Emit.StructuredExceptionSyntax = false;
  std::vector<CEmitterOptions::RefusedDefinition> Refused;
  Emit.RefusedDefinitions = &Refused;
  std::string C;
  llvm::raw_string_ostream OS(C);
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Emit));
  EXPECT_TRUE(Refused.empty()) << C;
  // The one record its callers read fills the pair as C returns it, and
  // would have stayed the callee's had no caller read one register.
  EXPECT_NE(C.find("nd_record_r2_u8_u64_e"), std::string::npos) << C;
  EXPECT_NE(C.find("extern unsigned __int128 make("), std::string::npos) << C;
  const auto Output = tmpFile("tagreaders.c");
  std::ofstream(Output) << C;
  const auto Program = tmpFile("tagreaders");
  std::vector<std::string> Args = {"-O2", "-fno-strict-aliasing",
                                   Output.string()};
  if (CanRunX64ELF) {
    const auto Harness = tmpFile("tagreaders-main.c");
    std::ofstream(Harness)
        << Callee
        << "long both(long); long first(long); void *firstp(long);\n"
           "int main(void) {\n"
           "  return both(2) != 10 || both(3) != -11 || first(0) != 5 ||\n"
           "         first(1) != 0 || firstp(1) != (void *)1;\n"
           "}\n";
    Args.push_back(Harness.string());
  } else {
    Args.push_back("--target=" + std::string(Target));
    Args.push_back("-ffreestanding");
    Args.push_back("-c");
  }
  Args.push_back("-o");
  Args.push_back(Program.string());
  const auto Compile = exec(NEVERD_TEST_CLANG, Args);
  EXPECT_TRUE(Compile.ok()) << Compile.err << C;
  if (CanRunX64ELF && Compile.ok())
    EXPECT_TRUE(exec(Program.string(), {}).ok()) << C;
}

// The record a call reads of a register pair is built from the pair at the
// width of the target's registers, on every target whose C returns a double
// word in its two result registers. The one record every caller reads stays
// the callee's where C returns it in those registers as it is: each member
// in a word of its own, on a target that returns records in registers.
// Win64 returns `__int128` through a pointer: its callers keep one record,
// and the one that reads another is left out.
TEST_F(DataSymbolBindingTest, RegisterRecordsAreBuiltFromThePairOfEachTarget) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  struct Case {
    Arch TheArch;
    BinaryFormat Format;
    const char *Target;
    const char *Declaration;
    const char *SecondRegister;
    // Whether C returns a record of a byte and a word in the pair.
    bool RecordsFillThePair;
  };
  for (const Case &Each :
       {Case{Arch::X64, BinaryFormat::ELF, "x86_64-linux-gnu",
             "extern unsigned __int128 shared(", "(__neverd_pair >> 64)", true},
        Case{Arch::AArch64, BinaryFormat::ELF, "aarch64-linux-gnu",
             "extern unsigned __int128 shared(", "(__neverd_pair >> 64)", true},
        Case{Arch::X86, BinaryFormat::ELF, "i386-linux-gnu",
             "extern uint64_t shared(", "(__neverd_pair >> 32)", false},
        Case{Arch::X86, BinaryFormat::COFF, "i686-windows-msvc",
             "extern uint64_t shared(", "(__neverd_pair >> 32)", true},
        Case{Arch::ARM, BinaryFormat::ELF, "armv7-linux-gnueabi",
             "extern uint64_t shared(", "(__neverd_pair >> 32)", false},
        Case{Arch::X64, BinaryFormat::COFF, "x86_64-windows-msvc", nullptr,
             nullptr, false}}) {
    SCOPED_TRACE(Each.Target);
    const uint16_t PointerBytes =
        Each.TheArch == Arch::X64 || Each.TheArch == Arch::AArch64 ? 8 : 4;
    const auto Reader = [&](va_t Entry, const char *Name, uint16_t First,
                            uint16_t Second) {
      HighFunc Function;
      Function.Entry = Entry;
      Function.Name = Name;
      TypeRef Record = NdType::makeStruct(
          {NdType::makeInt(First, false), NdType::makeInt(Second, false)},
          PointerBytes);
      Record->RegisterReturnRecord = true;
      HighStmt Call;
      Call.Kind = StmtKind::Call;
      Call.Addr = Entry;
      Call.CallExpr = HighExpr::makeCall("shared", 0x2000, {});
      Call.CallExpr->Type = Record;
      Function.Body.push_back(std::move(Call));
      return Function;
    };
    std::vector<CEmitterOptions::RefusedDefinition> Refused;
    const auto Emitted = [&](const std::vector<HighFunc> &Functions) {
      CEmitterOptions Emit;
      Emit.TheArch = Each.TheArch;
      Emit.Format = Each.Format;
      Emit.EmitIncludes = true;
      Emit.StructuredExceptionSyntax = false;
      Refused.clear();
      Emit.RefusedDefinitions = &Refused;
      std::string C;
      llvm::raw_string_ostream OS(C);
      EXPECT_TRUE(HighCEmitter().emit(Functions, OS, Emit));
      return C;
    };
    const auto Compiles = [&](const char *Name, const std::string &C) {
      const auto Output = tmpFile(std::string(Name) + "-" + Each.Target + ".c");
      std::ofstream(Output) << C;
      const auto Compile =
          exec(NEVERD_TEST_CLANG,
               {"--target=" + std::string(Each.Target), "-ffreestanding",
                "-fsyntax-only", Output.string()});
      EXPECT_TRUE(Compile.ok()) << Compile.err << C;
    };
    // Callers that read the pair as different records.
    const std::string Mixed =
        Emitted({Reader(0x1200, "tagged", 1, PointerBytes),
                 Reader(0x1300, "tagged2", 1, PointerBytes),
                 Reader(0x1400, "counted", 2, 2)});
    if (!Each.Declaration) {
      ASSERT_EQ(Refused.size(), 1u) << Mixed;
      EXPECT_EQ(Refused.front().Name, "counted");
      EXPECT_EQ(Mixed.find("__neverd_pair"), std::string::npos) << Mixed;
      continue;
    }
    EXPECT_TRUE(Refused.empty()) << Mixed;
    EXPECT_NE(Mixed.find(Each.Declaration), std::string::npos) << Mixed;
    EXPECT_NE(Mixed.find(Each.SecondRegister), std::string::npos) << Mixed;
    for (const char *Kept : {"tagged(", "tagged2(", "counted("})
      EXPECT_NE(Mixed.find(Kept), std::string::npos) << Kept << '\n' << Mixed;
    Compiles("mixed", Mixed);
    // One record whose members each fill a word of their own.
    const std::string Own =
        Emitted({Reader(0x1200, "tagged", 1, PointerBytes),
                 Reader(0x1300, "tagged2", 1, PointerBytes)});
    EXPECT_TRUE(Refused.empty()) << Own;
    EXPECT_EQ(Own.find(Each.Declaration) == std::string::npos,
              Each.RecordsFillThePair)
        << Own;
    EXPECT_EQ(Own.find("__neverd_pair") == std::string::npos,
              Each.RecordsFillThePair)
        << Own;
    Compiles("own", Own);
    // One record C packs into the first register, or returns through a
    // pointer.
    const std::string Packed = Emitted(
        {Reader(0x1200, "counted", 2, 2), Reader(0x1300, "counted2", 2, 2)});
    EXPECT_TRUE(Refused.empty()) << Packed;
    EXPECT_NE(Packed.find(Each.Declaration), std::string::npos) << Packed;
    EXPECT_NE(Packed.find(Each.SecondRegister), std::string::npos) << Packed;
    Compiles("packed", Packed);
  }
}

// A weak reference to a routine a header declares keeps its null test. The
// header's declaration does not say the address may be null, so each view
// says it: HighC tests a weak alias of the symbol, and LLVM C declares the
// routine again, weak. Before, LLVM emission took the test for decided from
// the declaration the call had made.
TEST_F(DataSymbolBindingTest, WeakReferencesToHeaderRoutinesStayWeak) {
  if (!CanRunX64ELF)
    GTEST_SKIP() << "header linkage requires a Linux x64 host";
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  const char *Target = "x86_64-linux-gnu";
  const auto Page = std::to_string(kELFArmMaxProtectionPageSize);
  const auto Stub = sharedLibrary(
      Target, "putstub", "int puts(const char *s) { return s != 0; }\n");
  auto Loaded = loadBinary(
      sharedLibrary(Target, "weakputs",
                    "extern int puts(const char *) __attribute__((weak));\n"
                    "int say(const char *s) { return puts ? puts(s) : -1; }\n",
                    {"-z", "relro", "-z", "max-page-size=" + Page, "-z",
                     "common-page-size=" + Page, Stub.string()}));
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const auto C = source(*Loaded, LLVM, {"say"});
    EXPECT_NE(C.find(LLVM
                         ? "extern __typeof__(puts) puts __attribute__((weak));"
                         : "__asm__(\"puts\") __attribute__((weak));"),
              std::string::npos)
        << C;
    const auto Output = tmpFile(LLVM ? "weakputs-l.c" : "weakputs.c");
    std::ofstream(Output) << C;
    const auto Compile = exec(NEVERD_TEST_CLANG,
                              {"-O2", "-fno-strict-aliasing",
                               "-Werror=implicit-function-declaration", "-c",
                               Output.string(), "-o", Output.string() + ".o"});
    EXPECT_TRUE(Compile.ok()) << Compile.err << C;
  }
}

// A call through a function-pointer variable passes the arguments of the
// routine the variable starts at: a prototyped routine of another module, or
// one of this image's.  Its caller takes them as parameters and passes them on
// in order, in tail calls too, and no register that only holds a saved value,
// the return address or the call target is passed.
TEST_F(DataSymbolBindingTest, CallsThroughPointerVariablesPassTheirArguments) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  const std::pair<const char *, size_t> Passing[] = {{"die", 1},
                                                     {"say", 1},
                                                     {"same", 2},
                                                     {"tail_local", 2},
                                                     {"call_local", 2}};
  for (const char *Target : {"x86_64-linux-gnu", "i386-linux-gnu",
                             "armv7-linux-gnueabi", "aarch64-linux-gnu"}) {
    SCOPED_TRACE(Target);
    auto Loaded = loadBinary(argumentLibrary(Target));
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      const auto C =
          source(*Loaded, LLVM,
                 {"die", "say", "same", "tail_local", "call_local",
                  "call_plain", "call_self", "set_hooks", "set_self"});
      for (const auto &[Name, Count] : Passing) {
        SCOPED_TRACE(Name);
        const std::string Body = functionBody(C, Name);
        ASSERT_FALSE(Body.empty()) << C;
        const std::vector<std::string> Parameters = parameterNames(Body);
        ASSERT_EQ(Parameters.size(), Count) << Body;
        EXPECT_NE(Body.find("(" + llvm::join(Parameters, ", ") + ")"),
                  std::string::npos)
            << Body;
      }
      // `call_self` passes the variable it calls through as the fourth
      // argument, which the routine takes, though it holds the target too.
      const std::string Self = functionBody(C, "call_self");
      ASSERT_FALSE(Self.empty()) << C;
      EXPECT_NE(Self.find("(" + llvm::join(parameterNames(Self), ", ") + ", "),
                std::string::npos)
          << Self;
      // Nothing describes `plain`'s routine; its call invents no argument.
      const std::string Plain = functionBody(C, "call_plain");
      ASSERT_FALSE(Plain.empty()) << C;
      EXPECT_EQ(Plain.find("(0)"), std::string::npos) << Plain;
      EXPECT_EQ(Plain.find("return_address"), std::string::npos) << Plain;
    }
  }
}

// A hook often starts at a routine that ignores its arguments, and a program
// installs another that reads them, so the calls pass what their callers set.
// A pointer only the loader writes keeps the routine it starts at, where the
// convention's calls take their arguments from it.
TEST_F(DataSymbolBindingTest, CallsThroughAHookPassWhatItsFirstRoutineIgnores) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  for (const char *Target : {"x86_64-linux-gnu", "i386-linux-gnu",
                             "armv7-linux-gnueabi", "aarch64-linux-gnu"}) {
    SCOPED_TRACE(Target);
    auto Loaded = loadBinary(sharedLibrary(
        Target, "ignores",
        "static __attribute__((noinline)) int idle(int a, int b, int c) {\n"
        "  return 7;\n"
        "}\n"
        "static int (*hook)(int, int, int) = idle;\n"
        "static int (*const volatile fixed)(int, int, int) = idle;\n"
        "static __attribute__((noinline)) int first(int a, int b, int c) {\n"
        "  return a;\n"
        "}\n"
        "static int (*lead)(int, int, int) = first;\n"
        "int swapped(int a, int b) { return hook(b, a, 9) + 1; }\n"
        "int kept(int a, int b) { return hook(a, b, 9) + 1; }\n"
        "int sealed(int a, int b) { return fixed(b, a, 9) + 1; }\n"
        "int led(int a, int b) { return lead(b, a, 9) + 1; }\n"
        "void set_hook(int (*f)(int, int, int)) { hook = f, lead = f; }\n"));
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      const auto C =
          source(*Loaded, LLVM,
                 {"idle", "swapped", "kept", "sealed", "led", "set_hook"});
      // Whether the call in \p Name passes the two arguments, in the order
      // given, and 9, whatever casts they carry.
      const auto Passes = [&](const std::string &Name, bool Swapped) {
        static const std::regex Casts(R"(\(u?int[0-9]+_t\)|[() ])");
        const std::string Body = functionBody(C, Name);
        const auto Names = parameterNames(Body);
        if (Names.size() != 2) {
          ADD_FAILURE() << Name << "\n" << C;
          return false;
        }
        const std::string Call = std::regex_replace(Body, Casts, "");
        return llvm::StringRef(Call).contains(Names[Swapped] + "," +
                                              Names[!Swapped] + ",9") &&
               !llvm::StringRef(Call).contains(",9,");
      };
      EXPECT_TRUE(Passes("swapped", true)) << C;
      EXPECT_TRUE(Passes("kept", false)) << C;
      EXPECT_TRUE(Passes("led", true)) << C;
      // Only these conventions say what `idle` takes.  HighIR takes the words
      // of an i386 call from the stack itself.
      if (!llvm::StringRef(Target).starts_with("x86_64") &&
          !(LLVM && llvm::StringRef(Target).starts_with("i386")))
        continue;
      const std::string Sealed = functionBody(C, "sealed");
      EXPECT_FALSE(Sealed.empty()) << C;
      EXPECT_EQ(Sealed.find("9)"), std::string::npos) << C;
    }
  }
}

// The same of a routine's floating arguments: a call passes each scalar its
// caller sets for it, and no vector register the caller only copies memory
// through.
TEST_F(DataSymbolBindingTest, CallsThroughAHookPassTheFloatsTheirCallerSets) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  for (const char *Target : {"x86_64-linux-gnu", "aarch64-linux-gnu"}) {
    SCOPED_TRACE(Target);
    auto Loaded = loadBinary(sharedLibrary(
        Target, "floats",
        "static __attribute__((noinline)) double idle(double a, double b) {\n"
        "  return 7;\n"
        "}\n"
        "static double (*hook)(double, double) = idle;\n"
        "struct four { long a, b, c, d; };\n"
        "double reals(const double *p) { return hook(p[1], p[0]) + 1; }\n"
        "double copies(struct four *d, const struct four *s) {\n"
        "  *d = *s;\n"
        "  return ((double (*)(int))hook)(9) + 1;\n"
        "}\n"
        "void set_hook(double (*f)(double, double)) { hook = f; }\n"));
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      const auto C = source(*Loaded, LLVM, {"reals", "copies", "set_hook"});
      // The pointer the function was given may still lie in its register.
      EXPECT_GE(pointerCallArguments(functionBody(C, "reals")), 2) << C;
      EXPECT_LE(pointerCallArguments(functionBody(C, "copies")), 2) << C;
    }
  }
}

// LLVM declares a callee nothing describes from the module's calls.  Where
// they pass it different numbers of arguments, a declaration made from the
// first call's would cut a longer later call's.
TEST_F(DataSymbolBindingTest, UndescribedCalleesKeepEveryCallsArguments) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  for (const char *Target : {"x86_64-linux-gnu", "i386-linux-gnu"}) {
    SCOPED_TRACE(Target);
    const auto Stub =
        sharedLibrary(Target, "nstub",
                      "int ext_note(const char *f, ...) { return f != 0; }\n");
    auto Loaded = loadBinary(
        sharedLibrary(Target, "twice",
                      "int ext_note(const char *, ...);\n"
                      "__attribute__((noinline)) int twice(int c) {\n"
                      "  ext_note(\"start\\n\");\n"
                      "  return ext_note(\"%d %d\\n\", c, c + 1);\n"
                      "}\n",
                      {Stub.string()}));
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    const auto C = source(*Loaded, /*LLVM=*/true, {"twice"});
    const std::string Body = functionBody(C, "twice");
    ASSERT_FALSE(Body.empty()) << C;
    EXPECT_EQ(callArgumentCounts(Body, "ext_note"), (std::vector<int>{1, 3}))
        << Body;
  }
}

// A variadic call passes what its caller sets, past its callee's named
// parameters: never a register that only holds what earlier calls left in it
// (which HighC would trap on before the call), nor, in a tail call, the
// caller's own incoming stack, for which a variadic routine's open arity
// says nothing.
TEST_F(DataSymbolBindingTest, VariadicCallsPassOnlyWhatTheirCallerSets) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  const std::tuple<const char *, const char *, int> Calls[] = {
      {"fmt_only", "note", 1},
      {"fmt_one", "note", 2},
      {"fmt_import", "ext_note", 1},
      {"fwd3", "note", 4}};
  for (const char *Target : {"x86_64-linux-gnu", "i386-linux-gnu",
                             "armv7-linux-gnueabi", "aarch64-linux-gnu"}) {
    SCOPED_TRACE(Target);
    auto Loaded = loadBinary(variadicLibrary(Target));
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      const auto C =
          source(*Loaded, LLVM, {"fmt_only", "fmt_one", "fmt_import", "fwd3"});
      for (const auto &[Caller, Callee, Count] : Calls) {
        SCOPED_TRACE(Caller);
        const std::string Body = functionBody(C, Caller);
        ASSERT_FALSE(Body.empty()) << C;
        // Structuring may copy the tail call into each branch.
        const std::vector<int> Counts = callArgumentCounts(Body, Callee);
        EXPECT_FALSE(Counts.empty()) << Body;
        for (int Passed : Counts)
          EXPECT_EQ(Passed, Count) << Body;
        EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Body;
      }
    }
  }
}

// A variadic callee says nothing of the stack slots past its named
// parameters.  Where a register below them holds only what an earlier call
// left, they hold no argument either, but what -O0 code spilled there
// before the call (`str x0, [sp]`).
TEST_F(DataSymbolBindingTest, VariadicCallsTakeNoSpillAboveAnUnsetRegister) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  auto Loaded = loadBinary(assembledLibrary("aarch64-linux-gnu", "vspill",
                                            R"(.text
.globl note
.hidden note
.type note,%function
note:
  sub sp, sp, #288
  stp x29, x30, [sp, #256]
  str x28, [sp, #272]
  add x29, sp, #256
  mov x8, #-56
  mov x9, sp
  sub x10, x29, #120
  movk x8, #65408, lsl #32
  add x9, x9, #128
  stp x1, x2, [x29, #-120]
  stp x9, x8, [x29, #-16]
  add x8, x10, #56
  add x9, x29, #32
  stp x9, x8, [x29, #-32]
  sub x1, x29, #64
  stp x3, x4, [x29, #-104]
  stp q0, q1, [sp]
  ldur q0, [x29, #-32]
  ldur q1, [x29, #-16]
  stp x5, x6, [x29, #-88]
  stur x7, [x29, #-72]
  stp q2, q3, [sp, #32]
  stp q4, q5, [sp, #64]
  stp q6, q7, [sp, #96]
  stp q0, q1, [x29, #-64]
  bl vreport
  ldp x29, x30, [sp, #256]
  ldr x28, [sp, #272]
  add sp, sp, #288
  ret
.size note, .-note
.globl open_or_note
.type open_or_note,%function
open_or_note:
  sub sp, sp, #0x40
  stp x29, x30, [sp, #48]
  add x29, sp, #0x30
  adrp x9, fmt
  add x9, x9, :lo12:fmt
  stur x0, [x29, #-8]
  ldur x0, [x29, #-8]
  str x9, [sp, #24]
  bl openit
  stur x0, [x29, #-16]
  ldur x8, [x29, #-16]
  cbnz x8, 1f
  mov w0, #-1
  ldur x1, [x29, #-8]
  str x1, [sp, #8]
  bl errstr
  ldr x1, [sp, #24]
  str x0, [sp]
  mov x0, x1
  ldr x1, [sp, #8]
  ldr x2, [sp]
  bl note
1:
  ldur x0, [x29, #-16]
  ldp x29, x30, [sp, #48]
  add sp, sp, #0x40
  ret
.size open_or_note, .-open_or_note
.section .rodata
fmt:
  .asciz "Can't open '%s': %s"
)"));
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const auto C = source(*Loaded, LLVM, {"note", "open_or_note"});
    const std::string Note = functionBody(C, "note");
    ASSERT_FALSE(Note.empty()) << C;
    // LLVM C spells the variadic tail `...`, which names no parameter.
    EXPECT_LE(
        llvm::count_if(parameterNames(Note),
                       [](const std::string &Name) { return !Name.empty(); }),
        8)
        << Note;
    const std::string Caller = functionBody(C, "open_or_note");
    ASSERT_FALSE(Caller.empty()) << C;
    const std::vector<int> Counts = callArgumentCounts(Caller, "note");
    EXPECT_FALSE(Counts.empty()) << Caller;
    for (int Passed : Counts)
      EXPECT_LE(Passed, 8) << Caller;
  }
}

// A call passes no register an earlier call may have changed as its caller's
// incoming value, though its callee reads it: the register holds what that
// call left, and the caller takes no parameter for it.  An exception landing
// pad, which the unwinder enters with the caller-saved registers
// unspecified, holds none of them either.
TEST_F(DataSymbolBindingTest, CallsTakeNoIncomingRegisterAnEarlierCallChanged) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  const std::pair<const char *, size_t> Callers[] = {
      {"after_call", 1}, {"after_branch", 2}, {"guarded", 1}};
  for (const char *Target : {"x86_64-linux-gnu", "i386-linux-gnu",
                             "armv7-linux-gnueabi", "aarch64-linux-gnu"}) {
    SCOPED_TRACE(Target);
    auto Loaded = loadBinary(leftoverLibrary(Target));
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      const auto C =
          source(*Loaded, LLVM, {"after_call", "after_branch", "guarded"});
      for (const auto &[Caller, Params] : Callers) {
        SCOPED_TRACE(Caller);
        const std::string Body = functionBody(C, Caller);
        ASSERT_FALSE(Body.empty()) << C;
        EXPECT_EQ(parameterNames(Body).size(), Params) << Body;
      }
    }
  }
}

// An image's copy of a routine of the Itanium C++ ABI's runtime or unwinder
// takes the parameters the ABI declares, however its body reads argument
// registers: what _Unwind_Resume saves or passes on of them carries no
// argument of its callers.
TEST_F(DataSymbolBindingTest, ItaniumRuntimeCopiesTakeTheirDeclaredParameters) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  for (const char *Target :
       {"x86_64-linux-gnu", "armv7-linux-gnueabi", "aarch64-linux-gnu"}) {
    SCOPED_TRACE(Target);
    auto Loaded = loadBinary(unwinderLibrary(Target));
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      const auto C = source(*Loaded, LLVM, {"_Unwind_Resume", "resume_after"});
      const std::string Resume = functionBody(C, "_Unwind_Resume");
      ASSERT_FALSE(Resume.empty()) << C;
      EXPECT_EQ(parameterNames(Resume).size(), 1u) << Resume;
      const std::string Caller = functionBody(C, "resume_after");
      ASSERT_FALSE(Caller.empty()) << C;
      EXPECT_EQ(callArgumentCounts(Caller, "_Unwind_Resume"),
                (std::vector<int>{1}))
          << Caller;
    }
  }
}

// A call whose first argument register holds only its target passes nothing
// there: neither the table slot the target was loaded through, as a C++
// vtable call's object would be, nor a stale write left before the loads.
// Nor does a call take its caller's prologue saves above a gap in its
// outgoing stores as arguments.
TEST_F(DataSymbolBindingTest, IndirectCallsPassNoTargetOrSavedRegisters) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  auto Loaded = loadBinary(assembledLibrary("armv7-linux-gnueabi", "targets",
                                            R"(.syntax unified
.arm
.text
.globl call_table
.type call_table,%function
call_table:
  push {r4, lr}
  ldr r0, .Lslot0
.Lpc0:
  add r0, pc, r0
  ldr r0, [r0]
  ldr r0, [r0, #24]
  blx r0
  pop {r4, pc}
.Lslot0:
  .word table_ptr - (.Lpc0 + 8)
.size call_table, .-call_table
.globl call_spills
.type call_spills,%function
call_spills:
  push {r4, r6, r7, lr}
  add r7, sp, #8
  sub sp, sp, #24
  mov r2, r1
  mov r3, r0
  str r0, [sp, #20]
  add r0, sp, #16
  strb r1, [r0]
  ldr r1, .Lslot1
.Lpc1:
  add r1, pc, r1
  ldr r1, [r1]
  str r0, [sp, #8]
  str r3, [sp, #4]
  str r2, [sp]
  blx r1
  add sp, sp, #24
  pop {r4, r6, r7, pc}
.Lslot1:
  .word hook - (.Lpc1 + 8)
.size call_spills, .-call_spills
.globl target_fn
.type target_fn,%function
target_fn:
  mov r0, #7
  bx lr
.size target_fn, .-target_fn
.data
.p2align 2
.globl table_ptr
.hidden table_ptr
table_ptr:
  .word ops
ops:
  .word 0, 0, 0, 0, 0, 0, target_fn
.globl hook
.hidden hook
hook:
  .word target_fn
)"));
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const auto C = source(*Loaded, LLVM, {"call_table", "call_spills"});
    const std::string Table = functionBody(C, "call_table");
    ASSERT_FALSE(Table.empty()) << C;
    EXPECT_NE(Table.find("))()"), std::string::npos) << Table;
    const std::string Spills = functionBody(C, "call_spills");
    ASSERT_FALSE(Spills.empty()) << C;
    EXPECT_EQ(Spills.find("__builtin_trap"), std::string::npos) << Spills;
    EXPECT_EQ(Spills.find("unknown register"), std::string::npos) << Spills;
  }
}

// On the host the rebuilt calls reach the routines with their arguments.
TEST_F(DataSymbolBindingTest, PointerVariableCallsRunWithTheirArguments) {
  if (!CanRunX64ELF)
    GTEST_SKIP() << "ELF stdio linkage execution requires a Linux x64 host";
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  auto Loaded = loadBinary(argumentLibrary("x86_64-linux-gnu"));
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  // The program links `add2` and `take4`, which `local_hook` and `self_hook`
  // start at, too.
  const auto C = source(*Loaded, true,
                        {"die", "say", "same", "tail_local", "call_local",
                         "call_plain", "set_hooks", "add2", "take4"});
  const auto Output = tmpFile("arguments-llvm.c");
  std::ofstream(Output) << C;
  const auto Harness = tmpFile("arguments-main.c");
  std::ofstream(Harness)
      << "#include <stdio.h>\n"
         "int say(const char *); int same(const char *, const char *);\n"
         "int tail_local(int, int); int call_local(int, int);\n"
         "int call_plain(int); void set_hooks(int (*)(int, int));\n"
         "void die(int);\n"
         "int plain_target(int v) { return -v; }\n"
         "static int product(int a, int b) { return a * b; }\n"
         "int main(void) {\n"
         "  if (say(\"through put\") < 0) return 1;\n"
         "  if (!same(\"x\", \"x\") || same(\"x\", \"y\")) return 2;\n"
         "  if (tail_local(2, 5) != 17 || call_local(2, 5) != 18) return 3;\n"
         "  if (call_plain(4) != -3) return 4;\n"
         "  set_hooks(product);\n"
         "  if (tail_local(2, 5) != 10 || call_local(2, 5) != 11) return 5;\n"
         "  fflush(stdout);\n"
         "  die(7);\n"
         "  return 6;\n"
         "}\n";
  const auto Program = tmpFile("arguments");
  auto Compile =
      exec(NEVERD_TEST_CLANG, {"-O2", "-fno-strict-aliasing", Output.string(),
                               Harness.string(), "-o", Program.string()});
  ASSERT_TRUE(Compile.ok()) << Compile.err << C;
  const auto Run = exec(Program.string(), {});
  EXPECT_EQ(Run.exitCode, 7) << Run.err << C;
  EXPECT_EQ(Run.out, "through put\n");
}

TEST_F(DataSymbolBindingTest, OpaqueAliasesKeepByteLoadAndStoreSemantics) {
  if (!CanRunX64ELF)
    GTEST_SKIP() << "ELF alias linkage execution requires a Linux x64 host";
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires Clang";
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
@stored_byte = external global i8, !neverd.data-symbol !0
define i8 @bump_byte() {
  %value = load i8, ptr @stored_byte
  %next = add i8 %value, 1
  store i8 %next, ptr @stored_byte
  ret i8 %next
}
!0 = !{}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  CEmitterOptions Emit;
  Emit.PreserveLLVMFunctionTypes = true;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Emit));
  const auto File = tmpFile("byte.c");
  std::ofstream(File)
      << Source
      << "\nunsigned char stored_byte=255;\n"
         "int main(void){return bump_byte()!=0 || stored_byte!=0;}\n";
  const auto Program = tmpFile("byte");
  auto Compile =
      exec(NEVERD_TEST_CLANG,
           {"-O2", "-fsanitize=undefined", "-fno-sanitize-recover=undefined",
            File.string(), "-o", Program.string()});
  ASSERT_TRUE(Compile.ok()) << Compile.err << Source;
  EXPECT_TRUE(exec(Program.string(), {}).ok());
}

TEST(DataSymbolBindings, BionicProtectsTheDeclaredRelroTail) {
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Entry = 0x10000;
  Segment Data;
  Data.VA = 0x190000;
  Data.Size = 0x30000;
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Image.Segments.push_back(Data);
  Image.ELFMetadata.emplace();
  auto &ELF = *Image.ELFMetadata;
  ELF.Type = llvm::ELF::ET_DYN;
  ELF.ProgramHeaders.push_back(
      {llvm::ELF::PT_GNU_RELRO, 0, 0, Data.VA, 0x28aa8, 0x28aa8, 0x10000});
  // The Android arm64 Go defer fixture stores a funcval in the final
  // partial 64 KiB granule. Only an identified loader may guarantee it.
  for (const char *Path :
       {"/system/bin/linker64", "/apex/com.android.runtime/bin/linker64"}) {
    ELF.Interpreter = Path;
    EXPECT_TRUE(Image.readOnlyAfterRelocations(0x1b5960, 8));
    EXPECT_TRUE(Image.readOnlyAfterRelocations(0x1b8aa0, 8));
    EXPECT_FALSE(Image.readOnlyAfterRelocations(0x1b8aa1, 8));
    EXPECT_FALSE(Image.readOnlyAfterRelocations(0x1b8aa8, 1));
  }
  for (const char *Path :
       {"", "/lib/ld-linux-aarch64.so.1", "/system/bin/linker64.extra"}) {
    ELF.Interpreter = Path;
    EXPECT_FALSE(Image.readOnlyAfterRelocations(0x1b5960, 8));
  }
  ELF.Interpreter = "/system/bin/linker64";
  ELF.ProgramHeaders.clear();
  EXPECT_FALSE(Image.readOnlyAfterRelocations(0x1b5960, 8));
}

TEST(DataSymbolBindings, ExactSymbolKindAddendAndPermissionsOwnTheBinding) {
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Segment Data;
  Data.VA = 0x10000 - 8;
  Data.Size = 32;
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Data.Data.assign(Data.Size, 0xa5); // File bytes are not a RELA addend.
  Image.Segments.push_back(Data);
  RelocationEntry Relocation;
  Relocation.Address = Data.VA;
  Relocation.Type = llvm::ELF::R_AARCH64_GLOB_DAT;
  Relocation.Addend = -8;
  Relocation.HasExplicitAddend = true;
  Relocation.SymbolName =
      "wrong_name"; // The exact r_sym record is authoritative.
  Relocation.ELF.emplace();
  auto &Symbol = Relocation.ELF->Symbol.emplace();
  Symbol.Name = "weak_data";
  Symbol.Binding = llvm::ELF::STB_WEAK;
  Symbol.Type = llvm::ELF::STT_OBJECT;
  Image.Relocations.push_back(Relocation);
  auto Binding = [&] { return collectDataSymbolBindings(Image).at(Data.VA); };
  EXPECT_EQ(Binding().Name, "weak_data");
  EXPECT_TRUE(Binding().Weak);
  EXPECT_FALSE(Binding().Definition);
  EXPECT_EQ(Binding().Addend, -8);
  EXPECT_FALSE(Binding().Immutable);
  Image.ELFMetadata.emplace();
  Image.ELFMetadata->Type = llvm::ELF::ET_DYN;
  Image.ELFMetadata->ProgramHeaders.push_back(
      {llvm::ELF::PT_GNU_RELRO, 0, 0, Data.VA, 7, 7, 1});
  EXPECT_FALSE(Binding().Immutable); // A partial pointer is not read-only.
  Image.ELFMetadata->ProgramHeaders.back().MemorySize = 8;
  EXPECT_TRUE(Binding().Immutable);
  for (unsigned Kind : {llvm::ELF::STT_GNU_IFUNC, llvm::ELF::STT_TLS}) {
    Image.Relocations[0].ELF->Symbol->Type = Kind;
    EXPECT_TRUE(collectDataSymbolBindings(Image).empty());
  }
  // A function another module defines binds its address, and says it is
  // one; a function the image defines is code the image owns.
  Image.Relocations[0].ELF->Symbol->Type = llvm::ELF::STT_FUNC;
  EXPECT_TRUE(Binding().Function);
  EXPECT_TRUE(Binding().Weak);
  EXPECT_EQ(Binding().Addend, -8);
  EXPECT_TRUE(Binding().Immutable);
  Image.Relocations[0].ELF->Symbol->SectionIndex = 1;
  Image.Relocations[0].ELF->Symbol->Value = Data.VA + 16;
  EXPECT_TRUE(collectDataSymbolBindings(Image).empty());
  Image.Relocations[0].ELF->Symbol->SectionIndex = llvm::ELF::SHN_UNDEF;
  Image.Relocations[0].ELF->Symbol->Value = 0;
  Image.Relocations[0].ELF->Symbol->Type = llvm::ELF::STT_NOTYPE;
  EXPECT_EQ(Binding().Name, "weak_data");
  EXPECT_FALSE(Binding().Function);
  Image.Relocations[0].HasExplicitAddend = false;
  EXPECT_TRUE(collectDataSymbolBindings(Image).empty());
  Image.Arch = Arch::X64;
  Image.Relocations[0].Type = llvm::ELF::R_X86_64_GLOB_DAT;
  EXPECT_EQ(Binding().Addend, 0); // x86 GLOB_DAT ignores the in-place bytes.
  Image.Relocations.push_back(Image.Relocations[0]);
  Image.Relocations.back().ELF->Symbol->Name = "conflicting_data";
  EXPECT_THROW(collectDataSymbolBindings(Image), std::invalid_argument);
}

// A GNU-linked PowerPC image binds its GOT slots with R_PPC_GLOB_DAT and
// R_PPC64_GLOB_DAT, each the symbol's address plus the addend. Before, the
// relocation had no symbol-value policy, and one such slot refused every
// function of the image.
TEST(DataSymbolBindings, PowerPCGlobDatSlotsBindTheirSymbols) {
  for (const Arch Target :
       {Arch::PPC32, Arch::PPC32LE, Arch::PPC64, Arch::PPC64LE,
        Arch::PPC64ELFv1, Arch::PPC64LEELFv1}) {
    SCOPED_TRACE(static_cast<int>(Target));
    const bool Is64 = Target != Arch::PPC32 && Target != Arch::PPC32LE;
    BinaryImage Image;
    Image.Format = BinaryFormat::ELF;
    Image.Arch = Target;
    Image.Bits = Is64 ? Bitness::Bits64 : Bitness::Bits32;
    Segment Data;
    Data.VA = 0x20000;
    Data.Size = 16;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Data.assign(Data.Size, 0);
    Image.Segments.push_back(Data);
    const struct {
      va_t Slot;
      const char *Name;
      uint8_t Type;
      int64_t Addend;
    } Slots[] = {{Data.VA, "shared_counter", llvm::ELF::STT_OBJECT, 4},
                 {Data.VA + 8, "ext_fn", llvm::ELF::STT_FUNC, 0}};
    for (const auto &Slot : Slots) {
      RelocationEntry Relocation;
      Relocation.Address = Slot.Slot;
      // Two enumerations: a conditional between them needs one type.
      Relocation.Type = Is64 ? uint32_t(llvm::ELF::R_PPC64_GLOB_DAT)
                             : uint32_t(llvm::ELF::R_PPC_GLOB_DAT);
      Relocation.Addend = Slot.Addend;
      Relocation.HasExplicitAddend = true;
      Relocation.SymbolName = Slot.Name;
      Relocation.ELF.emplace();
      auto &Symbol = Relocation.ELF->Symbol.emplace();
      Symbol.Name = Slot.Name;
      Symbol.Binding = llvm::ELF::STB_GLOBAL;
      Symbol.Type = Slot.Type;
      Image.Relocations.push_back(Relocation);
    }
    const auto Bindings = collectDataSymbolBindings(Image);
    ASSERT_EQ(Bindings.size(), 2u);
    EXPECT_EQ(Bindings.at(Data.VA).Name, "shared_counter");
    EXPECT_EQ(Bindings.at(Data.VA).Addend, 4);
    EXPECT_FALSE(Bindings.at(Data.VA).Function);
    EXPECT_EQ(Bindings.at(Data.VA + 8).Name, "ext_fn");
    EXPECT_TRUE(Bindings.at(Data.VA + 8).Function);
  }
}

// An absolute relocation binds the data word it relocates to a symbol the
// image leaves undefined, whatever the symbol's kind. A field of an
// instruction, a word the image's own relocation resolved and a word two
// relocations name differently are no such word, and none refuses the image.
TEST(DataSymbolBindings, AbsoluteRelocationsBindTheWordsTheyRelocate) {
  using namespace llvm::ELF;
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Segment Text;
  Text.VA = 0x1000;
  Text.Size = 16;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0x90);
  Image.Segments.push_back(Text);
  Segment Data;
  Data.VA = 0x20000;
  Data.Size = 64;
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Data.Data.assign(Data.Size, 0);
  Image.Segments.push_back(Data);
  const auto Bind = [&](va_t Address, const char *Name, uint8_t Type,
                        uint8_t Binding = STB_GLOBAL, int64_t Addend = 0,
                        bool Defined = false) {
    RelocationEntry Relocation;
    Relocation.Address = Address;
    Relocation.Type = R_X86_64_64;
    Relocation.Addend = Addend;
    Relocation.HasExplicitAddend = true;
    Relocation.SymbolName = Name;
    Relocation.ELF.emplace();
    auto &Symbol = Relocation.ELF->Symbol.emplace();
    Symbol.Name = Name;
    Symbol.Binding = Binding;
    Symbol.Type = Type;
    Symbol.SectionIndex = Defined ? 2 : SHN_UNDEF;
    Symbol.Value = Defined ? Data.VA + 60 : 0;
    Image.Relocations.push_back(Relocation);
  };
  Bind(Data.VA, "shared", STT_OBJECT);
  Bind(Data.VA + 8, "table", STT_OBJECT, STB_GLOBAL, 8);
  Bind(Data.VA + 16, "weak_function", STT_FUNC, STB_WEAK);
  Bind(Data.VA + 24, "function", STT_FUNC);
  Bind(Data.VA + 32, "untyped", STT_NOTYPE);
  Bind(Text.VA + 8, "in_code", STT_OBJECT);
  Bind(Data.VA + 40, "own", STT_OBJECT, STB_GLOBAL, 0, /*Defined=*/true);
  Bind(Data.VA + 48, "first", STT_OBJECT);
  Bind(Data.VA + 48, "second", STT_OBJECT);
  Bind(Data.VA + 56, "resolved", STT_OBJECT);
  Image.DataPtrRelocSlots.insert(Data.VA + 56);
  const auto Bindings = collectDataSymbolBindings(Image);
  ASSERT_EQ(Bindings.size(), 5u);
  for (const auto &[Slot, Binding] : Bindings) {
    EXPECT_TRUE(Binding.Word) << Binding.Name;
    EXPECT_FALSE(Binding.Immutable) << Binding.Name;
  }
  EXPECT_EQ(Bindings.at(Data.VA).Name, "shared");
  EXPECT_EQ(Bindings.at(Data.VA + 8).Addend, 8);
  EXPECT_TRUE(Bindings.at(Data.VA + 16).Function);
  EXPECT_TRUE(Bindings.at(Data.VA + 16).Weak);
  EXPECT_TRUE(Bindings.at(Data.VA + 24).Function);
  EXPECT_FALSE(Bindings.at(Data.VA + 24).Weak);
  EXPECT_FALSE(Bindings.at(Data.VA + 32).Function);
  // The strong function's word is a pointer variable's too, which LLVM
  // emission keeps as callable storage (collectExternalFunctionPointers).
  EXPECT_EQ(collectExternalFunctionPointers(Image).count(Data.VA + 24), 1u);

  // A REL record's addend is the word's own bytes: `&table[-2]` on i386.
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Relocations.clear();
  Image.DataPtrRelocSlots.clear();
  Bind(Data.VA + 8, "table", STT_OBJECT);
  Image.Relocations.back().Type = R_386_32;
  Image.Relocations.back().HasExplicitAddend = false;
  const uint8_t MinusEight[] = {0xf8, 0xff, 0xff, 0xff};
  std::copy(std::begin(MinusEight), std::end(MinusEight),
            Image.Segments[1].Data.begin() + 8);
  const auto Stored = collectDataSymbolBindings(Image);
  ASSERT_EQ(Stored.size(), 1u);
  EXPECT_EQ(Stored.at(Data.VA + 8).Addend, -8);
}

TEST(DataSymbolBindings, AMachODataImportBindsItsNonLazyPointerSlot) {
  // `throw 42` loads `__ZTIi` from its __got slot. The loader records a data
  // import, which no stub calls, by that slot; a function import's address is
  // its stub, so the slot it shares is no data binding.
  BinaryImage Image;
  Image.Format = BinaryFormat::MachO;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Segment Text;
  Text.VA = 0x100000000;
  Text.Size = 0x100;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0);
  Image.Segments.push_back(Text);
  Segment Got;
  Got.VA = 0x10000C000;
  Got.Size = 16;
  Got.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Got.Data.assign(Got.Size, 0x5a); // dyld's bind data, not an address.
  Image.Segments.push_back(Got);
  Image.ImportPtrSlots[Got.VA] = "__ZTIi";
  Image.ImportPtrSlots[Got.VA + 8] = "___cxa_throw";
  Image.Imports.push_back({"/usr/lib/libc++.1.dylib", "__ZTIi", 0, Got.VA});
  Image.Imports.push_back(
      {"/usr/lib/libc++.1.dylib", "___cxa_throw", 0, Text.VA + 0x80});
  const auto Bindings = collectDataSymbolBindings(Image);
  ASSERT_EQ(Bindings.size(), 1u);
  EXPECT_EQ(Bindings.at(Got.VA).Name, "__ZTIi");
  EXPECT_FALSE(Bindings.at(Got.VA).Definition);
  // A slot the pointer table names another symbol for binds nothing.
  Image.ImportPtrSlots[Got.VA] = "__ZTIl";
  EXPECT_TRUE(collectDataSymbolBindings(Image).empty());
  // A function the unwind information takes the address of, as the
  // personality routine, has no type to bind it as data by.
  Image.ImportPtrSlots[Got.VA] = "___gxx_personality_v0";
  Image.Imports[0].Name = "___gxx_personality_v0";
  EXPECT_TRUE(collectDataSymbolBindings(Image).empty());
  // An object a C library header declares does.
  Image.ImportPtrSlots[Got.VA] = "_stderr";
  Image.Imports[0].Name = "_stderr";
  EXPECT_EQ(collectDataSymbolBindings(Image).at(Got.VA).Name, "_stderr");
  // The guard is external storage even when no C header declares it. The
  // failure routine is code, and an ambiguous slot proves neither.
  Image.ImportPtrSlots[Got.VA] = Image.Imports[0].Name = "___stack_chk_fail";
  EXPECT_TRUE(collectDataSymbolBindings(Image).empty());
  Image.ImportPtrSlots[Got.VA] = Image.Imports[0].Name = "___stack_chk_guard";
  const auto Guard = collectDataSymbolBindings(Image);
  ASSERT_TRUE(Guard.contains(Got.VA));
  EXPECT_EQ(Guard.at(Got.VA).Name, "___stack_chk_guard");
  EXPECT_FALSE(Guard.at(Got.VA).Definition);
  Image.ConflictingImportStorageSlots.insert(Got.VA);
  EXPECT_TRUE(collectDataSymbolBindings(Image).empty());
}

TEST(DataSymbolBindings, ExternalFunctionPointersNeedAnExactAbsoluteSymbol) {
  struct Target {
    Arch TheArch;
    Bitness Bits;
    uint32_t Absolute;
    uint32_t Binding;
    bool Rela;
  };
  for (const Target &T :
       {Target{Arch::X64, Bitness::Bits64, llvm::ELF::R_X86_64_64,
               llvm::ELF::R_X86_64_GLOB_DAT, true},
        Target{Arch::X86, Bitness::Bits32, llvm::ELF::R_386_32,
               llvm::ELF::R_386_GLOB_DAT, false},
        Target{Arch::ARM, Bitness::Bits32, llvm::ELF::R_ARM_ABS32,
               llvm::ELF::R_ARM_GLOB_DAT, false},
        Target{Arch::AArch64, Bitness::Bits64, llvm::ELF::R_AARCH64_ABS64,
               llvm::ELF::R_AARCH64_GLOB_DAT, true}}) {
    SCOPED_TRACE(static_cast<int>(T.TheArch));
    BinaryImage Image;
    Image.Format = BinaryFormat::ELF;
    Image.Arch = T.TheArch;
    Image.Bits = T.Bits;
    Segment Data;
    Data.VA = 0x4000;
    Data.Size = 16;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Data.assign(Data.Size, 0);
    Image.Segments.push_back(Data);
    RelocationEntry Relocation;
    Relocation.Address = Data.VA;
    Relocation.Type = T.Absolute;
    Relocation.HasExplicitAddend = T.Rela;
    Relocation.ELF.emplace();
    auto &Symbol = Relocation.ELF->Symbol.emplace();
    Symbol.Name = "exit";
    Symbol.Binding = llvm::ELF::STB_GLOBAL;
    Symbol.Type = llvm::ELF::STT_FUNC;
    Image.Relocations.push_back(Relocation);
    auto &Record = Image.Relocations[0];
    auto &Word = Image.Segments[0].Data;
    const std::map<va_t, std::string> Exit{{Data.VA, "exit"}};
    EXPECT_EQ(collectExternalFunctionPointers(Image), Exit);

    // An addend points past the entry: RELA states it, REL keeps it in the
    // word.
    if (T.Rela)
      Record.Addend = 8;
    else
      Word[0] = 8;
    EXPECT_TRUE(collectExternalFunctionPointers(Image).empty());
    Record.Addend = 0;
    Word[0] = 0;
    if (T.Rela) {
      Word[0] = 0xa5; // RELA ignores the file's bytes.
      EXPECT_EQ(collectExternalFunctionPointers(Image), Exit);
      Word[0] = 0;
    }

    // A GOT binding is import storage, not a pointer variable.
    Record.Type = T.Binding;
    EXPECT_TRUE(collectExternalFunctionPointers(Image).empty());
    Record.Type = T.Absolute;

    // Data, untyped symbols, weak functions the loader may leave null, and
    // functions the file defines are not external functions.
    for (unsigned Type : {llvm::ELF::STT_OBJECT, llvm::ELF::STT_NOTYPE}) {
      Record.ELF->Symbol->Type = Type;
      EXPECT_TRUE(collectExternalFunctionPointers(Image).empty());
    }
    Record.ELF->Symbol->Type = llvm::ELF::STT_FUNC;
    Record.ELF->Symbol->Binding = llvm::ELF::STB_WEAK;
    EXPECT_TRUE(collectExternalFunctionPointers(Image).empty());
    Record.ELF->Symbol->Binding = llvm::ELF::STB_GLOBAL;
    Record.ELF->Symbol->SectionIndex = 1;
    EXPECT_TRUE(collectExternalFunctionPointers(Image).empty());
    Record.ELF->Symbol->SectionIndex = llvm::ELF::SHN_UNDEF;
    EXPECT_EQ(collectExternalFunctionPointers(Image), Exit);

    // A word two relocations start at different functions is no one's.
    RelocationEntry Abort = Record;
    Abort.ELF->Symbol->Name = "abort";
    Image.Relocations.push_back(std::move(Abort));
    EXPECT_TRUE(collectExternalFunctionPointers(Image).empty());
    Image.Relocations.pop_back();

    // A relocatable object's relocations are not the dynamic loader's.
    Image.IsRelocatable = true;
    EXPECT_TRUE(collectExternalFunctionPointers(Image).empty());
  }
}

// The objects C translated from part of a program names by their symbols:
// the type_info, its name, the virtual table and the VTT of a type with
// external linkage, and an object the dynamic loader copied (the loader
// tells MIPS copy relocations), each with the extent its symbol states.  A
// local class's and an anonymous namespace's have one of their own in each
// object that uses them.
TEST(DataSymbolBindings, MachOAndCOFFIdentitiesTakeTheirABIExtents) {
  // Mach-O and COFF symbols state no extent. `throw E(1)` takes the address
  // of __ZTI1E, a type_info the linker made local (weak private external)
  // that the program's rest defines too: the ABI gives it the virtual table
  // pointer and the name every type_info begins with, and the type's name
  // its bytes to the NUL. A virtual table spans to the next symbol of its
  // section: each single-function C unit defined its own `__ZTV4Base`
  // before, and Mach-O's linker refused the duplicates.
  for (const BinaryFormat Format :
       {BinaryFormat::MachO, BinaryFormat::COFF, BinaryFormat::ELF}) {
    SCOPED_TRACE(static_cast<int>(Format));
    const bool MachO = Format == BinaryFormat::MachO;
    BinaryImage Image;
    Image.Format = Format;
    Image.Arch = MachO ? Arch::AArch64 : Arch::X64;
    Image.Bits = Bitness::Bits64;
    Segment Const;
    Const.VA = 0x100004000;
    Const.Size = 0x40;
    Const.Flags = SegmentFlags::Readable;
    Const.Data.assign(Const.Size, 0);
    Const.Data[0x30] = '1';
    Const.Data[0x31] = 'E';
    Image.Segments.push_back(Const);
    const std::string Prefix = MachO ? "_" : "";
    const auto Object = [&](const std::string &Name, va_t Addr) {
      Symbol Sym;
      Sym.Name = Prefix + Name;
      Sym.Addr = Addr;
      Image.Symbols.push_back(Sym);
    };
    Object("_ZTI1E", Const.VA);
    Object("_ZTV1B", Const.VA + 0x10);
    Object("_ZTIN12_GLOBAL__N_11AE", Const.VA + 0x20);
    Object("_ZTS1E", Const.VA + 0x30);
    std::map<va_t, std::pair<std::string, uint64_t>> Linked;
    for (const auto &[Addr, Linkage] : collectLinkedDataObjects(Image))
      Linked.emplace(Addr, std::pair{Linkage.Name, Linkage.Bytes});
    // An ELF symbol states its extent; one that states none is left out.
    if (Format == BinaryFormat::ELF) {
      EXPECT_TRUE(Linked.empty());
      continue;
    }
    const std::map<va_t, std::pair<std::string, uint64_t>> Expected{
        {Const.VA, {Prefix + "_ZTI1E", 16}},
        {Const.VA + 0x10, {Prefix + "_ZTV1B", 16}},
        {Const.VA + 0x30, {Prefix + "_ZTS1E", 3}}};
    EXPECT_EQ(Linked, Expected);
  }
}

TEST(DataSymbolBindings, PartialUnitsLinkABIIdentitiesAndCopiedObjects) {
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::MIPS32;
  Image.Bits = Bitness::Bits32;
  const auto Object = [&](const char *Name, va_t Addr, uint64_t Bytes) {
    Symbol Sym;
    Sym.Name = Name;
    Sym.Addr = Addr;
    Image.Symbols.push_back(Sym);
    if (Bytes)
      Image.ExactDataObjects.push_back(ExactDataObjectExtent{
          Addr, Bytes, ExactDataObjectEvidence::ELFObjectSymbol,
          ExactDataObjectPrecision::Storage});
  };
  Object("_ZTI1E", 0x3d98, 16);
  Object("_ZTS1E", 0x2004, 3);
  Object("_ZTV1B", 0x3d00, 24);
  Object("_ZTT1D", 0x3d40, 16);
  Object("_ZTIZ4mainE1L", 0x3e00, 16);
  Object("_ZTIN12_GLOBAL__N_11AE", 0x3e10, 16);
  Object("counter", 0x4010, 4);
  Object("_ZTI1F", 0x3e20, 0);
  RelocationEntry Copy;
  Copy.Address = 0x4040;
  Copy.Type = llvm::ELF::R_MIPS_COPY;
  Copy.ELF.emplace();
  auto &Copied = Copy.ELF->Symbol.emplace();
  Copied.Name = "shared_counter";
  Copied.Binding = llvm::ELF::STB_GLOBAL;
  Copied.Type = llvm::ELF::STT_OBJECT;
  Image.Relocations.push_back(Copy);
  Image.ExactDataObjects.push_back(
      ExactDataObjectExtent{0x4040, 4, ExactDataObjectEvidence::ELFObjectSymbol,
                            ExactDataObjectPrecision::Storage});

  std::map<va_t, std::pair<std::string, uint64_t>> Linked;
  for (const auto &[Addr, Linkage] : collectLinkedDataObjects(Image))
    Linked.emplace(Addr, std::pair{Linkage.Name, Linkage.Bytes});
  const std::map<va_t, std::pair<std::string, uint64_t>> Expected{
      {0x2004, {"_ZTS1E", 3}},
      {0x3d00, {"_ZTV1B", 24}},
      {0x3d40, {"_ZTT1D", 16}},
      {0x3d98, {"_ZTI1E", 16}},
      {0x4040, {"shared_counter", 4}}};
  EXPECT_EQ(Linked, Expected);

  // Mach-O spells each symbol with an underscore first.
  EXPECT_TRUE(isExternalItaniumIdentitySymbol("__ZTI1E"));
  EXPECT_FALSE(isExternalItaniumIdentitySymbol("_ZN1E3getEv"));
  EXPECT_FALSE(isExternalItaniumIdentitySymbol("__ZTIZ4mainE1L"));

  // A relocatable object's objects are its own until it is linked.
  Image.IsRelocatable = true;
  EXPECT_TRUE(collectLinkedDataObjects(Image).empty());
}

// The linked objects are the image's, so a caller that writes one function's
// unit after another keeps them, and both writers take the ones it keeps. A
// unit without such a caller finds the same. An object a C library header
// declares, as `stdout` the loader copied, is the header's either way.
TEST(DataSymbolBindings, AFunctionsUnitTakesTheLinkedObjectsItsCallerKeeps) {
  constexpr va_t Counter = 0x4010, Stream = 0x4020;
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::MIPS64EL;
  Image.Bits = Bitness::Bits64;
  Segment Data;
  Data.VA = 0x4000;
  Data.Size = 0x40;
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Data.Data.assign(Data.Size, 0);
  Image.Segments.push_back(Data);
  const auto Copied = [&](const char *Name, va_t Addr, uint64_t Bytes) {
    RelocationEntry Copy;
    Copy.Address = Addr;
    Copy.Type = llvm::ELF::R_MIPS_COPY;
    auto &Object = Copy.ELF.emplace().Symbol.emplace();
    Object.Name = Name;
    Object.Binding = llvm::ELF::STB_GLOBAL;
    Object.Type = llvm::ELF::STT_OBJECT;
    Image.Relocations.push_back(std::move(Copy));
    Image.ExactDataObjects.push_back(ExactDataObjectExtent{
        Addr, Bytes, ExactDataObjectEvidence::ELFObjectSymbol,
        ExactDataObjectPrecision::Storage});
  };
  Copied("shared_counter", Counter, 4);
  Copied("stdout", Stream, 8);
  using Objects = std::map<va_t, LinkedDataObject>;
  const Objects Kept = collectLinkedDataObjects(Image);
  ASSERT_EQ(Kept.size(), 2u);

  HighFunc High;
  High.Name = "reads";
  High.Entry = 0x1000;
  High.ReturnType = NdType::makeInt(8, false);
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal =
      HighExpr::makeBinop(NdOp::INT_ADD,
                          HighExpr::makeLoad(HighExpr::makeConst(Counter, 8),
                                             NdType::makeInt(8, false)),
                          HighExpr::makeLoad(HighExpr::makeConst(Stream, 8),
                                             NdType::makeInt(8, false)));
  High.Body.push_back(std::move(Return));
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  const auto Module = llvm::parseAssemblyString(R"(
@__nd_data_4000.image = external global [64 x i8], !neverd.source.image-storage !0
define i64 @reads() {
  %counter = load i64, ptr getelementptr (i8, ptr @__nd_data_4000.image, i64 16)
  %stream = load i64, ptr getelementptr (i8, ptr @__nd_data_4000.image, i64 32)
  %sum = add i64 %counter, %stream
  ret i64 %sum
}
!0 = !{}
)",
                                                Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();

  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
    unsigned Asked = 0;
    const auto Unit = [&](const Objects *Lent) {
      CEmitterOptions Options;
      Options.TheArch = Image.Arch;
      Options.Format = Image.Format;
      Options.Image = &Image;
      if (Lent)
        Options.ReadLinkedObjects = [&Asked, Lent]() -> const Objects & {
          ++Asked;
          return *Lent;
        };
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      EXPECT_TRUE(LLVM ? LLVMCEmitter().emit(*Module, OS, Options, nullptr,
                                             &Image,
                                             Module->getFunction("reads"))
                       : HighCEmitter().emit({High}, OS, Options));
      return Source;
    };
    const std::string Found = Unit(nullptr);
    EXPECT_NE(Found.find("neverd_data_shared_counter"), std::string::npos)
        << Found;
    EXPECT_EQ(Found.find("neverd_data_stdout"), std::string::npos) << Found;
    EXPECT_EQ(Unit(&Kept), Found);
    EXPECT_NE(Asked, 0u);
    const Objects None;
    const std::string Without = Unit(&None);
    EXPECT_EQ(Without.find("neverd_data_shared_counter"), std::string::npos)
        << Without;
  }
}

// A GOT slot that a RELATIVE relocation starts at a function the library
// defines, which the linker leaves for an unrelaxed `call *f@GOTPCREL(%rip)`
// (as Rust's and -fno-plt calls of their own routines are), is read-only once
// relocated: a call through it calls that function, as CFG construction
// already sees it.  caller takes the two halves pairfn returns in RAX:RDX;
// passes calls readsrsi, which reads RSI, without setting RSI, so it takes
// the value its caller passes there; nests keeps its second argument in R8
// across a call of wraps, whose register summary holds only what pairfn,
// called through the slot, writes.  Linked with `-z norelro`, the slot
// stays writable and the calls stay calls through it.
TEST_F(DataSymbolBindingTest,
       ACallThroughARelocatedReadOnlySlotCallsItsTarget) {
  if (!CanRunX64ELF)
    GTEST_SKIP() << "ELF execution requires a Linux x64 host";
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  static constexpr const char *Assembly = R"(.intel_syntax noprefix
.text
.globl pairfn
.hidden pairfn
.type pairfn,@function
pairfn:
  mov rax, rdi
  lea rdx, [rdi+1]
  ret
.globl readsrsi
.hidden readsrsi
.type readsrsi,@function
readsrsi:
  lea rax, [rsi+rdi]
  ret
.globl wraps
.hidden wraps
.type wraps,@function
wraps:
  push rbx
  call qword ptr [rip + pairfn@GOTPCREL]
  pop rbx
  ret
.globl caller
.type caller,@function
caller:
  push rbx
  call qword ptr [rip + pairfn@GOTPCREL]
  add rax, rdx
  pop rbx
  ret
.globl passes
.type passes,@function
passes:
  push rbx
  mov edi, 1
  call qword ptr [rip + readsrsi@GOTPCREL]
  pop rbx
  ret
.globl nests
.type nests,@function
nests:
  push rbx
  mov r8, rsi
  call wraps
  add rax, r8
  pop rbx
  ret
)";
  const auto Harness = tmpFile("gotcall-main.c");
  std::ofstream(Harness) << "long caller(long);\nlong passes(long, long);\n"
                            "long nests(long, long);\n"
                            "int main(void) {\n"
                            "  return caller(5) != 11 || passes(0, 41) != 42 "
                            "|| nests(3, 4) != 7;\n"
                            "}\n";
  for (const bool Relro : {true, false}) {
    SCOPED_TRACE(Relro);
    const std::string Name = Relro ? "gotcall" : "gotcall-norelro";
    auto Loaded = loadBinary(
        assembledLibrary("x86_64-linux-gnu", Name, Assembly,
                         {"--no-relax", "-z", Relro ? "relro" : "norelro"}));
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    const auto &Slots = Loaded->ConstantCodeSlots;
    ASSERT_EQ(Slots.size(), Relro ? 2u : 0u);
    if (Relro) {
      for (const char *TargetName : {"pairfn", "readsrsi"}) {
        const auto *Target = Loaded->findSymbol(TargetName);
        ASSERT_NE(Target, nullptr);
        EXPECT_EQ(std::count_if(Slots.begin(), Slots.end(),
                                [&](const auto &Slot) {
                                  return Slot.second == Target->Addr;
                                }),
                  1);
      }
    }
    for (const bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      const auto C =
          source(*Loaded, LLVM,
                 {"pairfn", "readsrsi", "wraps", "caller", "passes", "nests"});
      EXPECT_EQ(functionBody(C, "caller").find("pairfn(") != std::string::npos,
                Relro)
          << C;
      EXPECT_EQ(functionBody(C, "passes").find("readsrsi(") !=
                    std::string::npos,
                Relro)
          << C;
      if (!Relro)
        continue;
      for (const char *Caller : {"passes", "nests"})
        EXPECT_EQ(functionBody(C, Caller).find("__builtin_trap"),
                  std::string::npos)
            << Caller << C;
      const auto Output = tmpFile(Name + (LLVM ? "-llvm.c" : "-high.c"));
      std::ofstream(Output) << C;
      const auto Program = tmpFile(Name + (LLVM ? "-llvm" : "-high"));
      auto Compile = exec(NEVERD_TEST_CLANG,
                          {"-O2", "-fno-strict-aliasing", Output.string(),
                           Harness.string(), "-o", Program.string()});
      ASSERT_TRUE(Compile.ok()) << Compile.err << C;
      const auto Run = exec(Program.string(), {});
      EXPECT_TRUE(Run.ok()) << Run.err << C;
    }
  }
}

// `static const struct ops` holds the library's own routines, and the code
// loads each into a register before it calls it.  Nothing changes the slots
// once the loader is done, so each call is one of its routine and returns what
// that does: a struct in two registers, of either kind or one of each, or in
// memory, an `__int128`, a double and a float.  Called as a pointer nothing
// describes, all of them returned RAX.
TEST_F(DataSymbolBindingTest, CallsThroughConstantPointersReturnTheirResults) {
  if (!CanRunX64ELF)
    GTEST_SKIP() << "ELF execution requires a Linux x64 host";
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  static constexpr const char *Code = R"(
#define NI static __attribute__((noinline))
typedef struct { long a, b; } pair_t;
typedef struct { double a, b; } reals_t;
typedef struct { long a; double b; } mixed_t;
typedef struct { long a, b, c; } big_t;
NI pair_t pair(long v) { return (pair_t){v + 1, v * 5}; }
NI reals_t reals(double v) { return (reals_t){v + 1, v * 5}; }
NI mixed_t mixed(long v) { return (mixed_t){v + 1, (double)v * 2}; }
NI big_t big(long v) { return (big_t){v + 1, v * 5, v - 9}; }
NI __int128 wide(long v) { return ((__int128)v << 70) + 7; }
NI double half(double v) { return v / 2; }
NI float times(float v, int k) { return v * k; }
static const struct {
  pair_t (*volatile pair)(long);
  reals_t (*volatile reals)(double);
  mixed_t (*volatile mixed)(long);
  big_t (*volatile big)(long);
  __int128 (*volatile wide)(long);
  double (*volatile half)(double);
  float (*volatile times)(float, int);
} ops = {pair, reals, mixed, big, wide, half, times};
long do_pair(long v) { pair_t p = ops.pair(v); return p.a * 100 + p.b; }
double do_reals(double v) { reals_t p = ops.reals(v); return p.a * 100 + p.b; }
double do_mixed(long v) { mixed_t p = ops.mixed(v); return p.a * 100 + p.b; }
long do_big(long v) { big_t p = ops.big(v); return p.a * 100 + p.b * 10 + p.c; }
long do_wide(long v) { __int128 p = ops.wide(v); return (long)(p >> 64) + (long)p; }
double do_half(double v) { return ops.half(v) + 1; }
float do_times(float v, int k) { return ops.times(v, k) + 1; }
long tail_first(long v) { return ops.pair(v).a; }
double tail_half(double v) { return ops.half(v); }
)";
  const auto Harness = tmpFile("constptr-main.c");
  std::ofstream(Harness) << R"(
#include <stdio.h>
long do_pair(long);
double do_reals(double);
double do_mixed(long);
long do_big(long);
long do_wide(long);
double do_half(double);
float do_times(float, int);
long tail_first(long);
double tail_half(double);
int main(void) {
  printf("%ld %.2f %.2f %ld %ld\n", do_pair(3), do_reals(2.5), do_mixed(6),
         do_big(4), do_wide(3));
  printf("%.2f %.2f %ld %.2f\n", do_half(5), do_times(1.5f, 3), tail_first(4),
         tail_half(9));
}
)";
  static constexpr std::pair<const char *, const char *> Calls[] = {
      {"do_pair", "pair("},   {"do_reals", "reals("},  {"do_mixed", "mixed("},
      {"do_big", "big("},     {"do_wide", "wide("},    {"do_half", "half("},
      {"do_times", "times("}, {"tail_first", "pair("}, {"tail_half", "half("}};
  const auto Library = sharedLibrary("x86_64-linux-gnu", "constptr", Code);
  auto Loaded = loadBinary(Library);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  const auto Build = [&](const std::string &Input, const std::string &Name) {
    const auto Program = tmpFile(Name);
    auto Compile =
        exec(NEVERD_TEST_CLANG, {"-O2", "-fno-strict-aliasing", Input,
                                 Harness.string(), "-o", Program.string()});
    EXPECT_TRUE(Compile.ok()) << Compile.err;
    const auto Run = exec(Program.string(), {});
    EXPECT_TRUE(Run.ok()) << Name << Run.err;
    return Run.out;
  };
  const auto Original = tmpFile("constptr-original.c");
  std::ofstream(Original) << Code;
  const std::string Expected = Build(Original.string(), "constptr-original");
  EXPECT_FALSE(Expected.empty());
  for (const bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const auto C =
        source(*Loaded, LLVM,
               {"pair", "reals", "mixed", "big", "wide", "half", "times",
                "do_pair", "do_reals", "do_mixed", "do_big", "do_wide",
                "do_half", "do_times", "tail_first", "tail_half"});
    for (const auto &[Caller, Routine] : Calls) {
      // A vector type of a parameter has parentheses of its own.
      const std::string Name = " " + std::string(Caller) + "(";
      size_t At = C.find(Name), Open;
      while (At != std::string::npos &&
             C[(Open = C.find_first_of("{;", At))] == ';')
        At = C.find(Name, Open);
      ASSERT_NE(At, std::string::npos) << Caller << C;
      EXPECT_NE(C.substr(Open, C.find("\n}", Open) - Open).find(Routine),
                std::string::npos)
          << Caller << C;
    }
    const std::string Name = LLVM ? "constptr-llvm" : "constptr-high";
    const auto Output = tmpFile(Name + ".c");
    std::ofstream(Output) << C;
    EXPECT_EQ(Build(Output.string(), Name), Expected) << C;
  }
}

// FILD of an integer lowers to integer operations that build the binary80
// exponent as 0x403E minus the leading zeros. In a shared library whose first,
// read-only segment at VA 0 spans 0x403E, that bias is still a number: LLVM C
// read it as an address into the library's own bytes.
TEST_F(DataSymbolBindingTest, IntegerX87LoadsKeepTheirExponentBias) {
  if (!CanRunX64ELF)
    GTEST_SKIP() << "ELF execution requires a Linux x64 host";
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  const auto Library =
      sharedLibrary("x86_64-linux-gnu", "widen",
                    "const unsigned char blob[0x5000] = {1, 2, 3};\n"
                    "long double widen(long x) { return x; }\n");
  auto Loaded = loadBinary(Library);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  const Segment *Seg = Loaded->getSegmentFor(0x403e);
  ASSERT_NE(Seg, nullptr);
  ASSERT_EQ(Seg->VA, 0u);
  const auto Harness = tmpFile("widen-main.c");
  std::ofstream(Harness)
      << "long double widen(long x);\n"
         "int main(void) {\n"
         "  return widen(0) != 0.0L || widen(-5) != -5.0L ||\n"
         "         widen(1L << 40) != 1099511627776.0L;\n"
         "}\n";
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const auto C = source(*Loaded, LLVM, {"widen"});
    EXPECT_EQ(C.find("unk_0"), std::string::npos) << C;
    const auto Output = tmpFile(LLVM ? "widen-llvm.c" : "widen-high.c");
    std::ofstream(Output) << C;
    const auto Program = tmpFile(LLVM ? "widen-llvm" : "widen-high");
    auto Compile =
        exec(NEVERD_TEST_CLANG, {"-O2", "-fno-strict-aliasing", Output.string(),
                                 Harness.string(), "-o", Program.string()});
    ASSERT_TRUE(Compile.ok()) << Compile.err << C;
    const auto Run = exec(Program.string(), {});
    EXPECT_TRUE(Run.ok()) << Run.err << C;
  }
}
} // namespace

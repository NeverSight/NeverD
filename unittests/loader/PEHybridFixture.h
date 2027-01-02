//===- PEHybridFixture.h - ARM64EC and ARM64X images -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Hybrid PE images, built from C by Clang for ARM64EC, native ARM64 and
/// x64 and linked by lld-link, with a load configuration and CHPE metadata
/// written here from the layouts in LLVM's Object/COFF.h. Tests skip where
/// Clang or lld-link is missing.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_LOADER_PEHYBRIDFIXTURE_H
#define NEVERD_UNITTESTS_LOADER_PEHYBRIDFIXTURE_H

#include "gtest/gtest.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"

#include <fstream>
#include <optional>
#include <string>
#include <vector>

namespace neverd::test {

constexpr const char *EC = R"c(
__declspec(dllexport) int add_ec(int a, int b) { return a + b * 3; }
__declspec(dllexport) long long mix_ec(long long a, int s) {
  return (a << (s & 15)) ^ (a >> 3);
}
)c";

constexpr const char *Native = R"c(
__declspec(dllexport) int add_native(int a, int b) { return a - b * 5; }
)c";

// One name an ARM64X image's native view and its x64 view both export,
// each for code of its own.
constexpr const char *SharedNative = R"c(
__declspec(dllexport) int shared_name(int a) { return a * 11; }
)c";

constexpr const char *SharedEC = R"c(
__declspec(dllexport) int shared_name(int a) { return a * 13; }
)c";

// The entry of an image that has one, under which discovery verifies the
// starts its exports name.
constexpr const char *Entry = R"c(
int dll_main(void *module, unsigned reason, void *reserved) { return 1; }
)c";

// ARM64EC code that calls the image's own x64 code, which lld-link reaches
// through a call checker and the function's exit thunk.
constexpr const char *ToX64 = R"c(
int framed_x64(int a, int b);
__declspec(dllexport) int to_x64(int a, int b) { return framed_x64(a, b); }
)c";

constexpr const char *Calls = R"c(
__declspec(dllimport) int ext_twice(int);
__declspec(dllexport) int call_ext(int a) { return ext_twice(a + 1) * 2; }
typedef int (*fn)(int);
__declspec(dllexport) int call_ptr(fn f, int a) { return f(a) + 7; }
)c";

// A variadic call of six arguments, which ARM64EC passes in four registers
// and on the stack through x4, and the C runtime's printf it calls, with
// the stack probe and copy its exit thunk needs.
constexpr const char *Variadic = R"c(
__declspec(dllimport) int printf(const char *, ...);
__declspec(dllexport) int six(int a, int b, int c, int d, int e) {
  return printf("%d %d %d %d %d\n", a, b, c, d, e) + 1;
}
)c";

constexpr const char *Runtime = R"def(
LIBRARY msvcrt
EXPORTS
  printf
)def";

constexpr const char *RuntimeStubs = R"c(
void __chkstk_arm64ec(void) {}
void *memcpy(void *d, const void *s, unsigned long long n) {
  char *o = d;
  const char *i = s;
  while (n--)
    *o++ = *i++;
  return d;
}
)c";

// x64 code linked into an ARM64EC image: a function with a frame, whose
// unwind record is x64's, and that its export enters directly.
constexpr const char *X64Part = R"c(
__declspec(noinline) int helper64(int *p) { return p[0] + p[1]; }
__declspec(dllexport) int framed_x64(int a, int b) {
  int buf[8];
  for (int i = 0; i < 8; i++)
    buf[i] = a * i + b;
  return helper64(buf) + helper64(buf + 2);
}
)c";

constexpr const char *Library = R"def(
LIBRARY ext
EXPORTS
  ext_twice
)def";

// The pointers the system fills for ARM64EC code, zero here as the images
// are only read, and the helper lld-link's import thunks call.
constexpr const char *Helpers = R"c(
void __icall_helper_arm64ec(void) {}
void *__os_arm64x_dispatch_ret;
void *__os_arm64x_dispatch_call_no_redirect;
void *__os_arm64x_dispatch_fptr;
void *__os_arm64x_check_call;
void *__os_arm64x_check_icall;
void *__os_arm64x_check_icall_cfg;
)c";

// CHPE metadata, version 2, whose fields lld-link fills through the symbols
// it defines for a hybrid image, with the call checkers' slots in the words
// for them as a C runtime puts them there, and a load configuration of 0x138
// bytes whose CHPEMetadataPointer, at 0xc8, names it.
constexpr const char *Metadata = R"s(
        .section .rdata,"dr"
        .globl __chpe_metadata
        .p2align 3
__chpe_metadata:
        .word 2
        .rva __hybrid_code_map
        .word __hybrid_code_map_count
        .rva __x64_code_ranges_to_entry_points
        .rva __arm64x_redirection_metadata
        .rva __os_arm64x_dispatch_call_no_redirect
        .rva __os_arm64x_dispatch_ret
        .rva __os_arm64x_check_call
        .rva __os_arm64x_check_icall
        .rva __os_arm64x_check_icall_cfg
        .word 0
        .rva __hybrid_auxiliary_iat
        .word __x64_code_ranges_to_entry_points_count
        .word __arm64x_redirection_metadata_count
        .word 0
        .word 0
        .rva __arm64x_extra_rfe_table
        .word __arm64x_extra_rfe_table_size
        .rva __os_arm64x_dispatch_fptr
        .rva __hybrid_auxiliary_iat_copy
        .rva __hybrid_auxiliary_delayload_iat
        .rva __hybrid_auxiliary_delayload_iat_copy
        .word __hybrid_image_info_bitfield
        .globl _load_config_used
        .p2align 3
_load_config_used:
        .word 0x138
        .fill 196, 1, 0
        .xword __chpe_metadata
        .fill 104, 1, 0
)s";

constexpr const char *NativeLoadConfig = R"s(
        .section .rdata,"dr"
        .globl _load_config_used
        .p2align 3
_load_config_used:
        .word 0x138
        .fill 308, 1, 0
)s";

class PEHybridFixture : public ::testing::Test {
protected:
  void SetUp() override {
#ifdef NEVERD_TEST_CLANG
    Clang = NEVERD_TEST_CLANG;
#endif
    if (Clang.empty())
      GTEST_SKIP() << "Clang is unavailable";
    llvm::SmallString<128> Beside(llvm::sys::path::parent_path(Clang));
    llvm::sys::path::append(Beside, "lld-link");
    if (llvm::sys::fs::can_execute(Beside))
      Linker = std::string(Beside);
    else if (auto Found = llvm::sys::findProgramByName("lld-link"))
      Linker = *Found;
    if (Linker.empty())
      GTEST_SKIP() << "lld-link is unavailable";
    if (!linkerSupportsArm64EC(Linker))
      GTEST_SKIP() << "lld-link >= 20 is required for ARM64EC/ARM64X fixtures";
    llvm::SmallString<128> Made;
    ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("pe-hybrid", Made));
    Directory = std::string(Made);
  }
  void TearDown() override {
    if (!Directory.empty())
      llvm::sys::fs::remove_directories(Directory);
  }

  std::string path(llvm::StringRef Name) const {
    llvm::SmallString<128> P(Directory);
    llvm::sys::path::append(P, Name);
    return std::string(P);
  }

  static bool linkerSupportsArm64EC(llvm::StringRef LinkerPath) {
    llvm::SmallString<128> OutFile;
    if (llvm::sys::fs::createTemporaryFile("lld-ver", "txt", OutFile))
      return true;
    const llvm::StringRef Argv[] = {LinkerPath, "--version"};
    const std::optional<llvm::StringRef> Redirects[] = {
        std::nullopt, llvm::StringRef(OutFile), llvm::StringRef(OutFile)};
    const int Status =
        llvm::sys::ExecuteAndWait(LinkerPath, Argv, std::nullopt, Redirects, 30);
    std::string Output;
    if (auto Buf = llvm::MemoryBuffer::getFile(OutFile))
      Output = (*Buf)->getBuffer().str();
    llvm::sys::fs::remove(OutFile);
    if (Status != 0)
      return false;
    // Parse "LLD <major>." (e.g. "Debian LLD 19.1.7" or "LLD 20.1.0").
    // ARM64EC/ARM64X linker-synthesized CHPE symbols require LLD >= 20.
    const size_t Pos = Output.find("LLD ");
    if (Pos == std::string::npos)
      return true;
    unsigned Major = 0;
    size_t I = Pos + 4;
    while (I < Output.size() && Output[I] >= '0' && Output[I] <= '9') {
      Major = Major * 10 + unsigned(Output[I] - '0');
      ++I;
    }
    return Major == 0 || Major >= 20;
  }

  bool run(llvm::StringRef Program, llvm::ArrayRef<std::string> Args) {
    llvm::SmallVector<llvm::StringRef, 16> Argv{Program};
    for (const std::string &A : Args)
      Argv.push_back(A);
    std::string Failure;
    const int Status = llvm::sys::ExecuteAndWait(Program, Argv, std::nullopt,
                                                 {}, 120, 0, &Failure);
    if (Status != 0)
      ADD_FAILURE() << Program.str() << " failed: " << Failure;
    return Status == 0;
  }

  /// Compiles \p Text, named \p Name, for \p Target into an object.
  std::optional<std::string> compile(llvm::StringRef Name, llvm::StringRef Text,
                                     llvm::StringRef Target) {
    const std::string Source = path(Name);
    std::ofstream(Source) << Text.str();
    const std::string Object = Source + ".obj";
    if (!run(Clang,
             {"--target=" + Target.str(), "-O2", "-c", Source, "-o", Object}))
      return std::nullopt;
    return Object;
  }

  /// Links a DLL for \p Machine of the objects, entered at \p Start where
  /// one is named.
  std::optional<std::string> link(llvm::StringRef Name, llvm::StringRef Machine,
                                  llvm::ArrayRef<std::string> Objects,
                                  llvm::StringRef Start = {}) {
    std::vector<std::string> Args{"-machine:" + Machine.str(), "-dll",
                                  Start.empty() ? std::string("-noentry")
                                                : "-entry:" + Start.str(),
                                  "-out:" + path(Name)};
    llvm::append_range(Args, Objects);
    if (!run(Linker, Args))
      return std::nullopt;
    return path(Name);
  }

  std::optional<std::string> ecImage() {
    const auto Code = compile("ec.c", EC, "arm64ec-pc-windows-msvc");
    const auto Pointers =
        compile("helpers.c", Helpers, "arm64ec-pc-windows-msvc");
    const auto Chpe = compile("chpe.s", Metadata, "arm64ec-pc-windows-msvc");
    if (!Code || !Pointers || !Chpe)
      return std::nullopt;
    return link("ec.dll", "arm64ec", {*Code, *Pointers, *Chpe});
  }

  std::optional<std::string> callingImage() {
    const auto Code = compile("calls.c", Calls, "arm64ec-pc-windows-msvc");
    const auto Pointers =
        compile("helpers.c", Helpers, "arm64ec-pc-windows-msvc");
    const auto Chpe = compile("chpe.s", Metadata, "arm64ec-pc-windows-msvc");
    const std::string Definitions = path("ext.def");
    std::ofstream(Definitions) << Library;
    if (!Code || !Pointers || !Chpe ||
        !run(Linker, {"-lib", "-machine:arm64ec", "-def:" + Definitions,
                      "-out:" + path("ext.lib")}))
      return std::nullopt;
    return link("calls.dll", "arm64ec",
                {*Code, *Pointers, *Chpe, path("ext.lib")});
  }

  /// An ARM64EC image whose code makes a variadic call.
  std::optional<std::string> variadicImage() {
    const auto Code =
        compile("variadic.c", Variadic, "arm64ec-pc-windows-msvc");
    const auto Pointers =
        compile("helpers.c", Helpers, "arm64ec-pc-windows-msvc");
    const auto Stubs =
        compile("stubs.c", RuntimeStubs, "arm64ec-pc-windows-msvc");
    const auto Chpe = compile("chpe.s", Metadata, "arm64ec-pc-windows-msvc");
    const std::string Definitions = path("msvcrt.def");
    std::ofstream(Definitions) << Runtime;
    if (!Code || !Pointers || !Stubs || !Chpe ||
        !run(Linker, {"-lib", "-machine:arm64ec", "-def:" + Definitions,
                      "-out:" + path("msvcrt.lib")}))
      return std::nullopt;
    return link("variadic.dll", "arm64ec",
                {*Code, *Pointers, *Stubs, *Chpe, path("msvcrt.lib")});
  }

  /// An ARM64EC image with an entry, whose exports discovery verifies.
  std::optional<std::string> enteredImage() {
    const auto Code = compile("ec.c", EC, "arm64ec-pc-windows-msvc");
    const auto Start = compile("entry.c", Entry, "arm64ec-pc-windows-msvc");
    const auto Pointers =
        compile("helpers.c", Helpers, "arm64ec-pc-windows-msvc");
    const auto Chpe = compile("chpe.s", Metadata, "arm64ec-pc-windows-msvc");
    if (!Code || !Start || !Pointers || !Chpe)
      return std::nullopt;
    return link("entered.dll", "arm64ec", {*Code, *Start, *Pointers, *Chpe},
                "dll_main");
  }

  /// An ARM64EC image whose ARM64EC code calls its own x64 code.
  std::optional<std::string> callingX64Image() {
    const auto Code = compile("to_x64.c", ToX64, "arm64ec-pc-windows-msvc");
    const auto X64 = compile("x64.c", X64Part, "x86_64-pc-windows-msvc");
    const auto Pointers =
        compile("helpers.c", Helpers, "arm64ec-pc-windows-msvc");
    const auto Chpe = compile("chpe.s", Metadata, "arm64ec-pc-windows-msvc");
    if (!Code || !X64 || !Pointers || !Chpe)
      return std::nullopt;
    return link("to_x64.dll", "arm64ec", {*Code, *X64, *Pointers, *Chpe});
  }

  /// An ARM64EC image with x64 code of its own.
  std::optional<std::string> mixedImage() {
    const auto Code = compile("ec.c", EC, "arm64ec-pc-windows-msvc");
    const auto X64 = compile("x64.c", X64Part, "x86_64-pc-windows-msvc");
    const auto Pointers =
        compile("helpers.c", Helpers, "arm64ec-pc-windows-msvc");
    const auto Chpe = compile("chpe.s", Metadata, "arm64ec-pc-windows-msvc");
    if (!Code || !X64 || !Pointers || !Chpe)
      return std::nullopt;
    return link("mixed.dll", "arm64ec", {*Code, *X64, *Pointers, *Chpe});
  }

  std::optional<std::string> hybridImage() {
    const auto Code = compile("ec.c", EC, "arm64ec-pc-windows-msvc");
    const auto Own = compile("native.c", Native, "aarch64-pc-windows-msvc");
    const auto Pointers =
        compile("helpers.c", Helpers, "arm64ec-pc-windows-msvc");
    const auto Chpe = compile("chpe.s", Metadata, "arm64ec-pc-windows-msvc");
    const auto Config =
        compile("lc.s", NativeLoadConfig, "aarch64-pc-windows-msvc");
    if (!Code || !Own || !Pointers || !Chpe || !Config)
      return std::nullopt;
    return link("x.dll", "arm64x", {*Code, *Own, *Pointers, *Chpe, *Config});
  }

  /// An ARM64X image whose two views export the same name.
  std::optional<std::string> sharedNameImage() {
    const auto Code =
        compile("shared_ec.c", SharedEC, "arm64ec-pc-windows-msvc");
    const auto Own =
        compile("shared_native.c", SharedNative, "aarch64-pc-windows-msvc");
    const auto Pointers =
        compile("helpers.c", Helpers, "arm64ec-pc-windows-msvc");
    const auto Chpe = compile("chpe.s", Metadata, "arm64ec-pc-windows-msvc");
    const auto Config =
        compile("lc.s", NativeLoadConfig, "aarch64-pc-windows-msvc");
    if (!Code || !Own || !Pointers || !Chpe || !Config)
      return std::nullopt;
    return link("shared.dll", "arm64x",
                {*Code, *Own, *Pointers, *Chpe, *Config});
  }

  std::string Clang, Linker, Directory;
};

} // namespace neverd::test

#endif // NEVERD_UNITTESTS_LOADER_PEHYBRIDFIXTURE_H

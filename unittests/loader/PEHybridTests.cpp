//===- PEHybridTests.cpp - ARM64EC and ARM64X images ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Hybrid PE images, built from C by Clang for ARM64EC and native ARM64 and
/// linked by lld-link, with a load configuration and CHPE metadata written
/// here from the layouts in LLVM's Object/COFF.h: an ARM64EC image, whose
/// header says AMD64, and an ARM64X image, which holds a native view and an
/// x64 one. The loader reads both as AArch64 code, keeps its x64 code out,
/// and exports each function at the ARM64EC code its x64 thunk leads to.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/loader/COFF/COFFLoader.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/Object/COFF.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"

#include <fstream>
#include <optional>
#include <string>

using namespace neverd;

namespace {

constexpr const char *EC = R"c(
__declspec(dllexport) int add_ec(int a, int b) { return a + b * 3; }
__declspec(dllexport) long long mix_ec(long long a, int s) {
  return (a << (s & 15)) ^ (a >> 3);
}
)c";

constexpr const char *Native = R"c(
__declspec(dllexport) int add_native(int a, int b) { return a - b * 5; }
)c";

constexpr const char *Calls = R"c(
__declspec(dllimport) int ext_twice(int);
__declspec(dllexport) int call_ext(int a) { return ext_twice(a + 1) * 2; }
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
void *__os_arm64x_dispatch_call;
void *__os_arm64x_dispatch_icall;
void *__os_arm64x_dispatch_icall_cfg;
void *__os_arm64x_dispatch_fptr;
void *__os_arm64x_check_icall;
void *__os_arm64x_check_icall_cfg;
)c";

// CHPE metadata, version 2, whose fields lld-link fills through the symbols
// it defines for a hybrid image, and a load configuration of 0x138 bytes
// whose CHPEMetadataPointer, at 0xc8, names it.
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
        .rva __os_arm64x_dispatch_call
        .rva __os_arm64x_dispatch_icall
        .rva __os_arm64x_dispatch_icall_cfg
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

class PEHybrid : public ::testing::Test {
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

  /// Links a DLL for \p Machine of the objects.
  std::optional<std::string> link(llvm::StringRef Name, llvm::StringRef Machine,
                                  llvm::ArrayRef<std::string> Objects) {
    std::vector<std::string> Args{"-machine:" + Machine.str(), "-dll",
                                  "-noentry", "-out:" + path(Name)};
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

  std::string Clang, Linker, Directory;
};

const Export *exportNamed(const BinaryImage &Image, llvm::StringRef Name) {
  for (const Export &E : Image.Exports)
    if (E.Name == Name)
      return &E;
  return nullptr;
}

const HybridCodeRange *rangeAt(const BinaryImage &Image, va_t Address) {
  for (const HybridCodeRange &Range : Image.HybridCodeRanges)
    if (Address >= Range.Start && Address < Range.End)
      return &Range;
  return nullptr;
}

// An ARM64EC image says AMD64 in its header; its code is ARM64EC code but
// for the x64 thunks x64 callers enter it through. Each export names its
// thunk, which leads to the function's ARM64EC code.
TEST_F(PEHybrid, AnARM64ECImageIsAArch64CodeWithoutItsX64Code) {
  const auto Path = ecImage();
  ASSERT_TRUE(Path);
  COFFLoader Loader;
  auto Image = Loader.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Arch, Arch::AArch64);
  EXPECT_EQ(Image->HybridMachine, llvm::COFF::IMAGE_FILE_MACHINE_ARM64EC);
  ASSERT_FALSE(Image->HybridRedirections.empty());
  const auto Thunk =
      llvm::find_if(Image->HybridCodeRanges, [](const HybridCodeRange &Range) {
        return Range.Kind == HybridCodeKind::Amd64;
      });
  ASSERT_NE(Thunk, Image->HybridCodeRanges.end());
  EXPECT_FALSE(Image->isCodeAddress(Thunk->Start));
  EXPECT_FALSE(Image->isCodeRange(Thunk->Start, 4));
  for (const char *Name : {"add_ec", "mix_ec"}) {
    const Export *E = exportNamed(*Image, Name);
    ASSERT_TRUE(E) << Name;
    const HybridCodeRange *Range = rangeAt(*Image, E->Addr);
    ASSERT_TRUE(Range) << Name;
    EXPECT_EQ(Range->Kind, HybridCodeKind::Arm64EC) << Name;
    EXPECT_TRUE(Image->isCodeAddress(E->Addr)) << Name;
  }
}

// An ARM64X image holds a native view, whose export table its own header
// names, and an x64 one, whose export table its dynamic value relocations
// name: the loader exports the functions of both, the x64 view's at their
// ARM64EC code.
TEST_F(PEHybrid, AnARM64XImageExportsTheFunctionsOfBothViews) {
  const auto Path = hybridImage();
  ASSERT_TRUE(Path);
  COFFLoader Loader;
  auto Image = Loader.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Arch, Arch::AArch64);
  EXPECT_EQ(Image->HybridMachine, llvm::COFF::IMAGE_FILE_MACHINE_ARM64X);
  const Export *Own = exportNamed(*Image, "add_native");
  ASSERT_TRUE(Own);
  ASSERT_TRUE(rangeAt(*Image, Own->Addr));
  EXPECT_EQ(rangeAt(*Image, Own->Addr)->Kind, HybridCodeKind::Arm64);
  for (const char *Name : {"add_ec", "mix_ec"}) {
    const Export *E = exportNamed(*Image, Name);
    ASSERT_TRUE(E) << Name;
    ASSERT_TRUE(rangeAt(*Image, E->Addr)) << Name;
    EXPECT_EQ(rangeAt(*Image, E->Addr)->Kind, HybridCodeKind::Arm64EC) << Name;
  }
}

// ARM64EC code calls an import through the auxiliary IAT, which mirrors
// the IAT: its slot is the import of the IAT slot it mirrors.
TEST_F(PEHybrid, ACallThroughTheAuxiliaryIATIsACallOfTheImport) {
  const auto Path = callingImage();
  ASSERT_TRUE(Path);
  COFFLoader Loader;
  auto Image = Loader.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  ASSERT_EQ(Image->HybridAuxiliaryImportSlots.size(), 1u);
  const auto [Mirror, Slot] = Image->HybridAuxiliaryImportSlots.front();
  EXPECT_NE(Mirror, Slot);
  const Import *Imp = Image->findImportAt(Mirror);
  ASSERT_TRUE(Imp);
  EXPECT_EQ(Imp->Name, "ext_twice");
  EXPECT_EQ(Imp->IATAddr, Slot);
  const auto Names = Image->getImportAddressNames();
  ASSERT_TRUE(Names.count(Mirror));
  EXPECT_EQ(Names.at(Mirror), "ext_twice");
}

// A code map that names code for a machine of no known kind is malformed:
// the load says so rather than guess what the range holds.
TEST_F(PEHybrid, ACodeMapOfNoKnownMachineIsRefused) {
  const auto Path = ecImage();
  ASSERT_TRUE(Path);
  auto Buffer = llvm::MemoryBuffer::getFile(*Path);
  ASSERT_TRUE(static_cast<bool>(Buffer));
  std::string Bytes((*Buffer)->getBuffer());
  {
    auto Obj = llvm::object::COFFObjectFile::create(
        llvm::MemoryBufferRef(Bytes, "ec.dll"));
    ASSERT_TRUE(static_cast<bool>(Obj)) << llvm::toString(Obj.takeError());
    const llvm::object::chpe_metadata *Chpe = (*Obj)->getCHPEMetadata();
    ASSERT_TRUE(Chpe);
    ASSERT_GT(uint32_t(Chpe->CodeMapCount), 0u);
    uintptr_t Entry = 0;
    ASSERT_FALSE(static_cast<bool>((*Obj)->getRvaPtr(Chpe->CodeMap, Entry)));
    // The first range's start, whose two low bits name its machine.
    Bytes[Entry - reinterpret_cast<uintptr_t>(Bytes.data())] |= 3;
  }
  COFFLoader Loader;
  auto Image =
      Loader.loadBuffer(llvm::MemoryBufferRef(Bytes, "patched-ec.dll"));
  ASSERT_FALSE(static_cast<bool>(Image));
  EXPECT_NE(llvm::toString(Image.takeError()).find("no known kind"),
            std::string::npos);
}

} // namespace
